// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_WMF_H264_SESSION_H_
#define LIB_WEBRTC_WIN_WMF_H264_SESSION_H_

#include <windows.h>

#include <oleauto.h>
#include <strmif.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "api/video/i420_buffer.h"

namespace libwebrtc_wmf_h264 {

enum class Profile { kBaseline, kMain, kHigh };

// One Media Foundation H.264 encoder MFT: hardware first (NVENC, AMF,
// QuickSync through their MFTs), optionally the Microsoft software MFT.
class WmfH264Session {
 public:
  struct Packet {
    std::vector<uint8_t> data;  // Annex B, SPS/PPS in front of every IDR.
    int64_t pts = 0;            // The sample time given to Encode().
    bool key = false;
  };

  WmfH264Session() = default;
  ~WmfH264Session() { Close(); }
  WmfH264Session(const WmfH264Session&) = delete;
  WmfH264Session& operator=(const WmfH264Session&) = delete;

  // Opens a small session and encodes real frames to learn whether an
  // encoder works here: true only once a keyframe packet came out.
  static bool Probe(bool allow_software, std::string* name, std::string* error);

  bool Open(int width, int height, uint32_t fps, uint32_t bitrate_bps,
            Profile profile, bool allow_software, std::string* error);
  void Close();
  bool is_open() const { return encoder_ != nullptr; }
  bool hardware() const { return hardware_; }
  const std::string& name() const { return name_; }

  // Feeds one frame; finished packets are appended to `out` (possibly none
  // yet, possibly frames from earlier calls).
  bool Encode(const webrtc::I420BufferInterface& frame, int64_t pts,
              bool force_key, std::vector<Packet>* out, std::string* error);
  bool SetRates(uint32_t bitrate_bps, uint32_t fps);

  // Tells Close() that the MFT stopped answering, so it is released without
  // the FLUSH / END_OF_STREAM round trips that could block on it.
  void MarkUnresponsive() { unresponsive_ = true; }

 private:
  bool OpenWith(IMFActivate* activate, int width, int height, uint32_t fps,
                uint32_t bitrate_bps, Profile profile, std::string* error);
  bool ConfigureTypes(int width, int height, uint32_t fps, uint32_t bitrate_bps,
                      Profile profile, std::string* error);
  void ConfigureCodecApi(uint32_t bitrate_bps, uint32_t fps,
                         const char* phase);
  void NoteCodecApi(const char* name, HRESULT hr, const char* phase);
  void LogSummary() const;
  bool SelfTest(std::string* error);
  void CaptureSequenceHeader();
  HRESULT PumpEvent(std::vector<Packet>* out);
  HRESULT ProcessOutputOnce(std::vector<Packet>* out);
  bool PollFor(int timeout_ms, bool want_packet, std::vector<Packet>* out,
               std::string* error);
  bool WaitForInputRequest(std::vector<Packet>* out, std::string* error);
  void ResetEncoder();
  HRESULT SetU32(const GUID& key, ULONG value);
  HRESULT SetBool(const GUID& key, bool value);

  Microsoft::WRL::ComPtr<IMFTransform> encoder_;
  Microsoft::WRL::ComPtr<IMFMediaEventGenerator> events_;
  Microsoft::WRL::ComPtr<ICodecAPI> codec_api_;
  std::string name_;
  std::vector<uint8_t> header_;
  int width_ = 0;
  int height_ = 0;
  uint32_t fps_ = 30;
  DWORD input_id_ = 0;
  DWORD output_id_ = 0;
  int pending_inputs_ = 0;
  bool async_ = false;
  bool hardware_ = false;
  bool streaming_ = false;
  bool unresponsive_ = false;
  int64_t frames_in_ = 0;
  int64_t packets_out_ = 0;
  int64_t keyframes_ = 0;
  ULONGLONG first_input_tick_ = 0;
  DWORD com_thread_id_ = 0;
  std::set<std::string> codec_api_failed_;
  bool mf_started_ = false;
  bool com_started_ = false;
};

}  // namespace libwebrtc_wmf_h264

#endif  // LIB_WEBRTC_WIN_WMF_H264_SESSION_H_
