// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/win/wmf_h264/wmf_h264_session.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "rtc_base/logging.h"
#include "rtc_base/string_utils.h"
#include "third_party/libyuv/include/libyuv/convert.h"
#include "src/win/wmf_h264/wmf_h264_health.h"
#include "third_party/libyuv/include/libyuv/convert_from.h"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "strmiids.lib")

namespace libwebrtc_wmf_h264 {

namespace {

using Microsoft::WRL::ComPtr;

constexpr int kInputWaitMs = 250;
// Once an input request timed out, later frames fail fast instead of paying
// the full wait on the encoder queue every time.
constexpr int kInputWaitAfterTimeoutMs = 20;
constexpr int kOutputWaitMs = 12;
// Not a multiple of 16 in height, like the 960x540 simulcast layer.
constexpr int kProbeWidth = 640;
constexpr int kProbeHeight = 360;
constexpr int kProbeMaxFrames = 30;
constexpr int kProbeBudgetMs = 1500;
constexpr int kProbeDrainMs = 100;

std::string HrStr(HRESULT hr) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
  return std::string(buf);
}

void SetError(std::string* error, const std::string& text) {
  if (error) *error = text;
}

// Hardware MFTs first; the software MFT only when explicitly asked for.
UINT32 EnumerateEncoders(bool software, IMFActivate*** list) {
  MFT_REGISTER_TYPE_INFO input = {MFMediaType_Video, MFVideoFormat_NV12};
  MFT_REGISTER_TYPE_INFO output = {MFMediaType_Video, MFVideoFormat_H264};
  UINT32 flags = (software ? MFT_ENUM_FLAG_SYNCMFT : MFT_ENUM_FLAG_HARDWARE) |
                 MFT_ENUM_FLAG_SORTANDFILTER;
  UINT32 count = 0;
  *list = nullptr;
  if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, &input, &output, list,
                       &count))) {
    return 0;
  }
  return count;
}

void FreeActivates(IMFActivate** list, UINT32 count) {
  if (!list) return;
  for (UINT32 i = 0; i < count; ++i) {
    if (list[i]) list[i]->Release();
  }
  CoTaskMemFree(list);
}

std::string FriendlyName(IMFActivate* activate) {
  LPWSTR name = nullptr;
  UINT32 len = 0;
  std::string out;
  if (SUCCEEDED(activate->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute,
                                             &name, &len)) &&
      name) {
    out = webrtc::ToUtf8(name, len);
    CoTaskMemFree(name);
  }
  return out;
}

// Start code positions and NAL types of an Annex B buffer.
void ScanNals(const uint8_t* data, size_t size, bool* has_idr, bool* has_sps) {
  *has_idr = false;
  *has_sps = false;
  for (size_t i = 0; i + 3 < size; ++i) {
    if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
      uint8_t type = data[i + 3] & 0x1f;
      if (type == 5) *has_idr = true;
      if (type == 7) *has_sps = true;
      i += 2;
    }
  }
}

}  // namespace

HRESULT WmfH264Session::SetU32(const GUID& key, ULONG value) {
  if (!codec_api_) return E_NOINTERFACE;
  VARIANT var;
  VariantInit(&var);
  var.vt = VT_UI4;
  var.ulVal = value;
  return codec_api_->SetValue(&key, &var);
}

HRESULT WmfH264Session::SetBool(const GUID& key, bool value) {
  if (!codec_api_) return E_NOINTERFACE;
  VARIANT var;
  VariantInit(&var);
  var.vt = VT_BOOL;
  var.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
  return codec_api_->SetValue(&key, &var);
}

bool WmfH264Session::Probe(bool allow_software, std::string* name,
                           std::string* error) {
  WmfH264Session session;
  if (!session.Open(kProbeWidth, kProbeHeight, 30, 1000000, Profile::kBaseline,
                    allow_software, error)) {
    return false;
  }
  if (name) *name = session.name();
  return session.SelfTest(error);
}

bool WmfH264Session::SelfTest(std::string* error) {
  auto frame = webrtc::I420Buffer::Create(width_, height_);
  const int64_t frame_100ns = static_cast<int64_t>(10000000.0 / fps_);
  const ULONGLONG start = GetTickCount64();
  std::vector<Packet> packets;
  bool got_key = false;
  int fed = 0;
  for (; fed < kProbeMaxFrames && !got_key; ++fed) {
    FillMovingGradient(frame->MutableDataY(), frame->StrideY(),
                       frame->MutableDataU(), frame->StrideU(),
                       frame->MutableDataV(), frame->StrideV(), width_,
                       height_, fed);
    std::string encode_error;
    if (!Encode(*frame, fed * frame_100ns, fed == 0, &packets, &encode_error)) {
      SetError(error, name_ + " probe failed on frame " + std::to_string(fed) +
                          ": " + encode_error);
      return false;
    }
    for (const Packet& packet : packets) got_key |= packet.key;
    if (GetTickCount64() - start >= static_cast<ULONGLONG>(kProbeBudgetMs)) {
      ++fed;
      break;
    }
  }
  if (!got_key && async_) {
    std::string drain_error;
    PollFor(kProbeDrainMs, /*want_packet=*/true, &packets, &drain_error);
    for (const Packet& packet : packets) got_key |= packet.key;
  }
  if (!got_key) {
    unresponsive_ = true;
    SetError(error, name_ + " probe produced no keyframe after " +
                        std::to_string(fed) + " frames in " +
                        std::to_string(GetTickCount64() - start) + " ms (" +
                        std::to_string(packets_out_) + " packets)");
  }
  return got_key;
}

bool WmfH264Session::Open(int width, int height, uint32_t fps,
                          uint32_t bitrate_bps, Profile profile,
                          bool allow_software, std::string* error) {
  Close();
  if (width <= 0 || height <= 0 || (width & 1) != 0 || (height & 1) != 0) {
    SetError(error, "frame size " + std::to_string(width) + "x" +
                        std::to_string(height) + " is not even");
    return false;
  }
  HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  com_started_ = SUCCEEDED(com);
  com_thread_id_ = GetCurrentThreadId();
  if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
    SetError(error, "CoInitializeEx " + HrStr(com));
    return false;
  }
  HRESULT hr = MFStartup(MF_VERSION);
  if (FAILED(hr)) {
    SetError(error, "MFStartup " + HrStr(hr));
    Close();
    return false;
  }
  mf_started_ = true;

  std::string last_error = "no H.264 encoder MFT";
  for (bool software : {false, true}) {
    if (software && !allow_software) break;
    IMFActivate** list = nullptr;
    UINT32 count = EnumerateEncoders(software, &list);
    for (UINT32 i = 0; i < count; ++i) {
      std::string attempt_error;
      if (OpenWith(list[i], width, height, fps, bitrate_bps, profile,
                   &attempt_error)) {
        hardware_ = !software;
        FreeActivates(list, count);
        RTC_LOG(LS_INFO) << "WMF H.264 encoder " << name_ << " ("
                         << (hardware_ ? "hardware" : "software") << ") "
                         << width << "x" << height << " opened.";
        return true;
      }
      RTC_LOG(LS_WARNING) << "WMF H.264 encoder " << FriendlyName(list[i])
                          << " rejected: " << attempt_error;
      last_error = attempt_error;
    }
    FreeActivates(list, count);
  }
  SetError(error, last_error);
  Close();
  return false;
}

void WmfH264Session::ResetEncoder() {
  // These are blocking calls into the MFT and cannot be bounded from here, so
  // an MFT known to be wedged is released without them.
  if (encoder_ && streaming_ && !unresponsive_) {
    encoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
  }
  streaming_ = false;
  unresponsive_ = false;
  codec_api_failed_.clear();
  codec_api_.Reset();
  events_.Reset();
  encoder_.Reset();
  header_.clear();
  pending_inputs_ = 0;
  async_ = false;
  hardware_ = false;
}

void WmfH264Session::LogSummary() const {
  RTC_LOG(LS_INFO) << "WMF H.264 session closed: " << name_
                   << " frames_in=" << frames_in_
                   << " packets_out=" << packets_out_
                   << " keyframes=" << keyframes_;
}

void WmfH264Session::Close() {
  if (encoder_) LogSummary();
  ResetEncoder();
  name_.clear();
  if (mf_started_) {
    MFShutdown();
    mf_started_ = false;
  }
  if (com_started_) {
    // CoUninitialize balances only the thread that called CoInitializeEx.
    if (GetCurrentThreadId() == com_thread_id_) {
      CoUninitialize();
    } else {
      RTC_LOG(LS_WARNING) << "WMF H.264 session closed on another thread "
                             "than it opened on; COM stays initialized there.";
    }
    com_started_ = false;
  }
}

bool WmfH264Session::OpenWith(IMFActivate* activate, int width, int height,
                              uint32_t fps, uint32_t bitrate_bps,
                              Profile profile, std::string* error) {
  ResetEncoder();
  name_ = FriendlyName(activate);
  frames_in_ = 0;
  packets_out_ = 0;
  keyframes_ = 0;
  first_input_tick_ = 0;
  HRESULT hr = activate->ActivateObject(IID_PPV_ARGS(&encoder_));
  if (FAILED(hr)) {
    SetError(error, "ActivateObject " + HrStr(hr));
    ResetEncoder();
    return false;
  }
  ComPtr<IMFAttributes> attributes;
  if (SUCCEEDED(encoder_->GetAttributes(&attributes)) && attributes) {
    UINT32 is_async = 0;
    if (SUCCEEDED(attributes->GetUINT32(MF_TRANSFORM_ASYNC, &is_async)) &&
        is_async) {
      hr = attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
      if (FAILED(hr)) {
        SetError(error, "async unlock " + HrStr(hr));
        ResetEncoder();
        return false;
      }
      async_ = true;
      if (FAILED(encoder_.As(&events_))) {
        SetError(error, "no event generator");
        ResetEncoder();
        return false;
      }
    }
    hr = attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
    if (FAILED(hr)) {
      RTC_LOG(LS_WARNING) << "WMF H.264 " << name_
                          << " rejected MF_LOW_LATENCY: " << HrStr(hr);
    }
  }
  hr = encoder_.As(&codec_api_);
  if (FAILED(hr)) {
    RTC_LOG(LS_WARNING) << "WMF H.264 " << name_
                        << " has no ICodecAPI: " << HrStr(hr);
  }
  width_ = width;
  height_ = height;
  fps_ = std::max<uint32_t>(fps, 1);
  // Vendor MFTs may ignore or reject these once the media types are set, as
  // Chromium's encoder accelerator also sets them first.
  ConfigureCodecApi(bitrate_bps, fps_, "before types");
  if (!ConfigureTypes(width, height, fps_, bitrate_bps, profile, error)) {
    ResetEncoder();
    return false;
  }
  ConfigureCodecApi(bitrate_bps, fps_, "after types");
  encoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
  hr = encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  if (SUCCEEDED(hr)) {
    hr = encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  }
  if (FAILED(hr)) {
    SetError(error, "start streaming " + HrStr(hr));
    ResetEncoder();
    return false;
  }
  streaming_ = true;
  CaptureSequenceHeader();
  MFT_OUTPUT_STREAM_INFO out_info = {};
  bool provides =
      SUCCEEDED(encoder_->GetOutputStreamInfo(output_id_, &out_info)) &&
      (out_info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
  RTC_LOG(LS_INFO) << "WMF H.264 " << name_ << " mode="
                   << (async_ ? "async" : "sync")
                   << " provides_samples=" << provides
                   << " sequence_header_bytes=" << header_.size();
  return true;
}

bool WmfH264Session::ConfigureTypes(int width, int height, uint32_t fps,
                                    uint32_t bitrate_bps, Profile profile,
                                    std::string* error) {
  DWORD inputs = 0, outputs = 0;
  input_id_ = 0;
  output_id_ = 0;
  if (SUCCEEDED(encoder_->GetStreamCount(&inputs, &outputs)) && inputs > 0 &&
      outputs > 0) {
    std::vector<DWORD> in_ids(inputs), out_ids(outputs);
    if (SUCCEEDED(encoder_->GetStreamIDs(inputs, in_ids.data(), outputs,
                                         out_ids.data()))) {
      input_id_ = in_ids[0];
      output_id_ = out_ids[0];
    }
  }

  ComPtr<IMFMediaType> out_type;
  HRESULT hr = MFCreateMediaType(&out_type);
  if (FAILED(hr)) {
    SetError(error, "MFCreateMediaType " + HrStr(hr));
    return false;
  }
  out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
  MFSetAttributeSize(out_type.Get(), MF_MT_FRAME_SIZE, width, height);
  MFSetAttributeRatio(out_type.Get(), MF_MT_FRAME_RATE, fps, 1);
  MFSetAttributeRatio(out_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  out_type->SetUINT32(MF_MT_AVG_BITRATE, bitrate_bps);
  out_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  UINT32 mf_profile = eAVEncH264VProfile_Base;
  if (profile == Profile::kMain) mf_profile = eAVEncH264VProfile_Main;
  if (profile == Profile::kHigh) mf_profile = eAVEncH264VProfile_High;
  out_type->SetUINT32(MF_MT_MPEG2_PROFILE, mf_profile);
  hr = encoder_->SetOutputType(output_id_, out_type.Get(), 0);
  if (FAILED(hr)) {
    SetError(error, "SetOutputType " + HrStr(hr));
    return false;
  }

  ComPtr<IMFMediaType> in_type;
  hr = MFCreateMediaType(&in_type);
  if (FAILED(hr)) {
    SetError(error, "MFCreateMediaType " + HrStr(hr));
    return false;
  }
  in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  in_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  MFSetAttributeSize(in_type.Get(), MF_MT_FRAME_SIZE, width, height);
  MFSetAttributeRatio(in_type.Get(), MF_MT_FRAME_RATE, fps, 1);
  MFSetAttributeRatio(in_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  in_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  hr = encoder_->SetInputType(input_id_, in_type.Get(), 0);
  if (FAILED(hr)) {
    SetError(error, "SetInputType " + HrStr(hr));
    return false;
  }
  return true;
}

void WmfH264Session::NoteCodecApi(const char* name, HRESULT hr,
                                  const char* phase) {
  if (SUCCEEDED(hr) || !codec_api_failed_.insert(name).second) return;
  RTC_LOG(LS_WARNING) << "WMF H.264 " << name_ << " rejected codec api "
                      << name << " " << phase << ": " << HrStr(hr);
}

// Every value is best effort: an MFT that lacks one still encodes.
void WmfH264Session::ConfigureCodecApi(uint32_t bitrate_bps, uint32_t fps,
                                       const char* phase) {
  NoteCodecApi("LowLatencyMode", SetBool(CODECAPI_AVLowLatencyMode, true),
               phase);
  NoteCodecApi("CommonRealTime", SetBool(CODECAPI_AVEncCommonRealTime, true),
               phase);
  NoteCodecApi("RateControlMode",
               SetU32(CODECAPI_AVEncCommonRateControlMode,
                      eAVEncCommonRateControlMode_CBR),
               phase);
  NoteCodecApi("MeanBitRate",
               SetU32(CODECAPI_AVEncCommonMeanBitRate, bitrate_bps), phase);
  NoteCodecApi("BPictureCount",
               SetU32(CODECAPI_AVEncMPVDefaultBPictureCount, 0), phase);
  NoteCodecApi("GOPSize", SetU32(CODECAPI_AVEncMPVGOPSize, fps * 120), phase);
}

void WmfH264Session::CaptureSequenceHeader() {
  ComPtr<IMFMediaType> type;
  if (FAILED(encoder_->GetOutputCurrentType(output_id_, &type)) || !type) {
    return;
  }
  UINT32 size = 0;
  if (FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) ||
      size == 0) {
    return;
  }
  header_.resize(size);
  if (FAILED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header_.data(), size,
                           nullptr))) {
    header_.clear();
  }
}

bool WmfH264Session::SetRates(uint32_t bitrate_bps, uint32_t fps) {
  if (!encoder_ || bitrate_bps == 0) return false;
  fps_ = std::max<uint32_t>(fps, 1);
  HRESULT hr = SetU32(CODECAPI_AVEncCommonMeanBitRate, bitrate_bps);
  NoteCodecApi("MeanBitRate", hr, "on rate change");
  return SUCCEEDED(hr);
}

HRESULT WmfH264Session::ProcessOutputOnce(std::vector<Packet>* out) {
  MFT_OUTPUT_STREAM_INFO info = {};
  HRESULT hr = encoder_->GetOutputStreamInfo(output_id_, &info);
  if (FAILED(hr)) return hr;
  bool provides = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;

  MFT_OUTPUT_DATA_BUFFER data = {};
  data.dwStreamID = output_id_;
  ComPtr<IMFSample> sample;
  if (!provides) {
    hr = MFCreateSample(&sample);
    if (FAILED(hr)) return hr;
    ComPtr<IMFMediaBuffer> buffer;
    DWORD size = std::max<DWORD>(info.cbSize,
                                 static_cast<DWORD>(width_ * height_ * 2));
    hr = MFCreateMemoryBuffer(size, &buffer);
    if (FAILED(hr)) return hr;
    sample->AddBuffer(buffer.Get());
    data.pSample = sample.Get();
  }

  DWORD status = 0;
  hr = encoder_->ProcessOutput(0, 1, &data, &status);
  ComPtr<IMFCollection> events;
  events.Attach(data.pEvents);
  if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
    // Failing here, not returning S_OK, keeps callers that loop on S_OK from
    // spinning on a stream change that never resolves.
    ComPtr<IMFMediaType> type;
    hr = encoder_->GetOutputAvailableType(output_id_, 0, &type);
    if (SUCCEEDED(hr)) hr = encoder_->SetOutputType(output_id_, type.Get(), 0);
    if (FAILED(hr)) {
      RTC_LOG(LS_WARNING) << "WMF H.264 " << name_
                          << " stream change failed: " << HrStr(hr);
      return hr;
    }
    CaptureSequenceHeader();
    return S_OK;
  }
  if (FAILED(hr)) return hr;
  if (provides) sample.Attach(data.pSample);
  if (!sample) return E_FAIL;

  ComPtr<IMFMediaBuffer> contiguous;
  hr = sample->ConvertToContiguousBuffer(&contiguous);
  if (FAILED(hr)) return hr;
  BYTE* bytes = nullptr;
  DWORD length = 0;
  hr = contiguous->Lock(&bytes, nullptr, &length);
  if (FAILED(hr)) return hr;

  Packet packet;
  bool has_idr = false, has_sps = false;
  ScanNals(bytes, length, &has_idr, &has_sps);
  packet.key = has_idr;
  if (has_idr && !has_sps && !header_.empty()) {
    packet.data = header_;
  }
  packet.data.insert(packet.data.end(), bytes, bytes + length);
  contiguous->Unlock();
  LONGLONG time = 0;
  sample->GetSampleTime(&time);
  packet.pts = time;
  if (length == 0) return S_OK;
  if (packets_out_++ == 0) {
    RTC_LOG(LS_INFO) << "WMF H.264 " << name_ << " first packet "
                     << (GetTickCount64() - first_input_tick_) << " ms after "
                     << frames_in_ << " frames in, key=" << has_idr;
  }
  if (has_idr) ++keyframes_;
  out->push_back(std::move(packet));
  return S_OK;
}

HRESULT WmfH264Session::PumpEvent(std::vector<Packet>* out) {
  ComPtr<IMFMediaEvent> event;
  HRESULT hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
  if (FAILED(hr)) return hr;
  MediaEventType type = MEUnknown;
  hr = event->GetType(&type);
  if (FAILED(hr)) return hr;
  switch (type) {
    case METransformNeedInput:
      ++pending_inputs_;
      unresponsive_ = false;
      return S_OK;
    case METransformHaveOutput:
      hr = ProcessOutputOnce(out);
      return hr == MF_E_TRANSFORM_NEED_MORE_INPUT ? S_OK : hr;
    case MEError: {
      HRESULT status = E_FAIL;
      event->GetStatus(&status);
      unresponsive_ = true;
      return FAILED(status) ? status : E_FAIL;
    }
    default:
      return S_OK;
  }
}

bool WmfH264Session::PollFor(int timeout_ms, bool want_packet,
                             std::vector<Packet>* out, std::string* error) {
  ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(timeout_ms);
  while (true) {
    HRESULT hr = PumpEvent(out);
    if (hr == MF_E_NO_EVENTS_AVAILABLE) {
      if (!want_packet || !out->empty() || GetTickCount64() >= deadline) {
        return true;
      }
      Sleep(1);
      continue;
    }
    if (FAILED(hr)) {
      SetError(error, "MFT event " + HrStr(hr));
      return false;
    }
  }
}

bool WmfH264Session::WaitForInputRequest(std::vector<Packet>* out,
                                         std::string* error) {
  const int wait_ms = unresponsive_ ? kInputWaitAfterTimeoutMs : kInputWaitMs;
  ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(wait_ms);
  while (pending_inputs_ == 0) {
    HRESULT hr = PumpEvent(out);
    if (hr == MF_E_NO_EVENTS_AVAILABLE) {
      if (GetTickCount64() >= deadline) {
        if (!unresponsive_) {
          RTC_LOG(LS_WARNING) << "WMF H.264 " << name_
                              << " did not ask for input within " << wait_ms
                              << " ms; further waits are shortened.";
        }
        unresponsive_ = true;
        SetError(error, "MFT never asked for input");
        return false;
      }
      Sleep(1);
    } else if (FAILED(hr)) {
      SetError(error, "MFT event " + HrStr(hr));
      return false;
    }
  }
  return true;
}

bool WmfH264Session::Encode(const webrtc::I420BufferInterface& frame,
                            int64_t pts, bool force_key,
                            std::vector<Packet>* out, std::string* error) {
  if (!encoder_) {
    SetError(error, "session closed");
    return false;
  }
  if (frame.width() != width_ || frame.height() != height_) {
    SetError(error, "frame size changed");
    return false;
  }
  if (force_key) {
    NoteCodecApi("ForceKeyFrame", SetU32(CODECAPI_AVEncVideoForceKeyFrame, 1),
                 "on encode");
  }
  if (async_ && !WaitForInputRequest(out, error)) return false;

  const DWORD nv12_size = static_cast<DWORD>(width_ * height_ * 3 / 2);
  ComPtr<IMFMediaBuffer> buffer;
  HRESULT hr = MFCreateMemoryBuffer(nv12_size, &buffer);
  if (FAILED(hr)) {
    SetError(error, "MFCreateMemoryBuffer " + HrStr(hr));
    return false;
  }
  BYTE* dst = nullptr;
  hr = buffer->Lock(&dst, nullptr, nullptr);
  if (FAILED(hr)) {
    SetError(error, "buffer lock " + HrStr(hr));
    return false;
  }
  libyuv::I420ToNV12(frame.DataY(), frame.StrideY(), frame.DataU(),
                     frame.StrideU(), frame.DataV(), frame.StrideV(), dst,
                     width_, dst + width_ * height_, width_, width_, height_);
  buffer->Unlock();
  buffer->SetCurrentLength(nv12_size);

  ComPtr<IMFSample> sample;
  hr = MFCreateSample(&sample);
  if (FAILED(hr)) {
    SetError(error, "MFCreateSample " + HrStr(hr));
    return false;
  }
  sample->AddBuffer(buffer.Get());
  sample->SetSampleTime(pts);
  sample->SetSampleDuration(static_cast<LONGLONG>(10000000.0 / fps_));

  hr = encoder_->ProcessInput(input_id_, sample.Get(), 0);
  if (hr == MF_E_NOTACCEPTING && !async_) {
    while (ProcessOutputOnce(out) == S_OK) {
    }
    hr = encoder_->ProcessInput(input_id_, sample.Get(), 0);
  }
  if (FAILED(hr)) {
    SetError(error, "ProcessInput " + HrStr(hr));
    return false;
  }

  if (frames_in_++ == 0) first_input_tick_ = GetTickCount64();
  if (async_) {
    --pending_inputs_;
    return PollFor(kOutputWaitMs, /*want_packet=*/true, out, error);
  }
  while (true) {
    hr = ProcessOutputOnce(out);
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
    if (FAILED(hr)) {
      SetError(error, "ProcessOutput " + HrStr(hr));
      return false;
    }
  }
}

}  // namespace libwebrtc_wmf_h264
