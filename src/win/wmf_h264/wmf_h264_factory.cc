// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/win/wmf_h264/wmf_h264_factory.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "api/environment/environment.h"
#include "api/video/encoded_image.h"
#include "api/video/video_frame.h"
#include "api/video_codecs/h264_profile_level_id.h"
#include "api/video_codecs/sdp_video_format.h"
#include "api/video_codecs/video_codec.h"
#include "api/video_codecs/video_encoder.h"
#include "api/video_codecs/video_encoder_software_fallback_wrapper.h"
#include "common_video/h264/h264_bitstream_parser.h"
#include "media/base/media_constants.h"
#include "media/engine/simulcast_encoder_adapter.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "rtc_base/logging.h"
#include "rtc_base/time_utils.h"
#include "src/win/wmf_h264/wmf_h264_health.h"
#include "src/win/wmf_h264/wmf_h264_session.h"

namespace webrtc {

namespace {

using libwebrtc_wmf_h264::EncodeHealth;
using libwebrtc_wmf_h264::Profile;
using libwebrtc_wmf_h264::WmfH264Session;

constexpr size_t kMaxPendingTimings = 64;
constexpr char kImplementationName[] = "MediaFoundation";

bool EnvIs(const char* name, const char* value) {
  const char* v = getenv(name);
  return v && strcmp(v, value) == 0;
}

bool HardwareH264Enabled() { return !EnvIs("LIBWEBRTC_HW_H264", "0"); }

// The Microsoft software MFT is slower than OpenH264, so it is for testing.
bool SoftwareMftAllowed() { return EnvIs("LIBWEBRTC_WMF_H264_SOFTWARE", "1"); }

class WmfH264Encoder : public VideoEncoder {
 public:
  explicit WmfH264Encoder(Profile profile) : profile_(profile) {}

  int InitEncode(const VideoCodec* codec_settings,
                 const Settings& settings) override {
    if (!codec_settings || codec_settings->codecType != kVideoCodecH264) {
      return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
    }
    if (codec_settings->numberOfSimulcastStreams > 1) {
      return WEBRTC_VIDEO_CODEC_ERR_SIMULCAST_PARAMETERS_NOT_SUPPORTED;
    }
    session_.Close();
    timings_.clear();
    health_.Reset();
    fallback_requested_ = false;
    width_ = codec_settings->width;
    height_ = codec_settings->height;
    fps_ = std::max<uint32_t>(codec_settings->maxFramerate, 1);
    bitrate_bps_ =
        std::max<uint32_t>(codec_settings->startBitrate * 1000, 100000);
    std::string error;
    if (!session_.Open(width_, height_, fps_, bitrate_bps_, profile_,
                       SoftwareMftAllowed(), &error)) {
      RTC_LOG(LS_WARNING) << "WMF H.264 open failed: " << error;
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    first_frame_ = true;
    last_pts_ = 0;
    return WEBRTC_VIDEO_CODEC_OK;
  }

  int32_t RegisterEncodeCompleteCallback(
      EncodedImageCallback* callback) override {
    callback_ = callback;
    return WEBRTC_VIDEO_CODEC_OK;
  }

  int32_t Release() override {
    session_.Close();
    timings_.clear();
    return WEBRTC_VIDEO_CODEC_OK;
  }

  int32_t Encode(const VideoFrame& frame,
                 const std::vector<VideoFrameType>* frame_types) override {
    if (fallback_requested_) return WEBRTC_VIDEO_CODEC_FALLBACK_SOFTWARE;
    if (!session_.is_open() || !callback_) {
      return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
    }
    bool force_key = first_frame_;
    if (frame_types && !frame_types->empty()) {
      if ((*frame_types)[0] == VideoFrameType::kEmptyFrame) {
        return WEBRTC_VIDEO_CODEC_OK;
      }
      force_key |= (*frame_types)[0] == VideoFrameType::kVideoFrameKey;
    }
    scoped_refptr<I420BufferInterface> i420 =
        frame.video_frame_buffer()->ToI420();
    if (!i420 || i420->width() != width_ || i420->height() != height_) {
      return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
    }

    int64_t pts = std::max<int64_t>(frame.timestamp_us() * 10, last_pts_ + 1);
    last_pts_ = pts;
    Timing timing;
    timing.rtp_timestamp = frame.rtp_timestamp();
    timing.capture_time_ms = frame.timestamp_us() / 1000;
    timing.ntp_time_ms = frame.ntp_time_ms();
    timing.color_space = frame.color_space();
    timings_[pts] = timing;
    while (timings_.size() > kMaxPendingTimings) {
      timings_.erase(timings_.begin());
    }

    std::vector<WmfH264Session::Packet> packets;
    std::string error;
    if (!session_.Encode(*i420, pts, force_key, &packets, &error)) {
      RTC_LOG(LS_ERROR) << "WMF H.264 encode failed: " << error;
      timings_.erase(pts);
      health_.OnFailure();
      return CheckHealth(error, WEBRTC_VIDEO_CODEC_ERROR);
    }
    first_frame_ = false;
    health_.OnFrameAccepted(TimeMillis());
    health_.OnPackets(static_cast<int>(packets.size()), TimeMillis());
    for (const auto& packet : packets) Deliver(packet);
    return CheckHealth(std::string(), WEBRTC_VIDEO_CODEC_OK);
  }

  void SetRates(const RateControlParameters& parameters) override {
    if (!session_.is_open()) return;
    uint32_t bps = parameters.bitrate.get_sum_bps();
    uint32_t fps = static_cast<uint32_t>(parameters.framerate_fps);
    if (bps == 0 || fps == 0) return;
    if (!session_.SetRates(bps, fps)) {
      RTC_LOG(LS_WARNING) << "WMF H.264 rate change failed";
    }
  }

  EncoderInfo GetEncoderInfo() const override {
    EncoderInfo info;
    info.implementation_name = kImplementationName;
    if (!session_.name().empty()) {
      info.implementation_name += " (" + session_.name() + ")";
    }
    info.is_hardware_accelerated = session_.hardware();
    info.supports_native_handle = false;
    info.supports_simulcast = false;
    info.requested_resolution_alignment = 2;
    info.scaling_settings = VideoEncoder::ScalingSettings(24, 37);
    return info;
  }

 private:
  struct Timing {
    uint32_t rtp_timestamp = 0;
    int64_t capture_time_ms = 0;
    int64_t ntp_time_ms = 0;
    std::optional<ColorSpace> color_space;
  };

  // The software fallback wrapper only switches over on this return code.
  int CheckHealth(const std::string& last_error, int otherwise) {
    std::string reason = health_.Verdict(TimeMillis());
    if (reason.empty()) return otherwise;
    std::string detail =
        last_error.empty() ? "" : "; last error: " + last_error;
    RTC_LOG(LS_ERROR) << "WMF H.264 encoder " << session_.name()
                      << " is not usable, asking for the software encoder: "
                      << reason << detail;
    fallback_requested_ = true;
    session_.MarkUnresponsive();
    return WEBRTC_VIDEO_CODEC_FALLBACK_SOFTWARE;
  }

  void Deliver(const WmfH264Session::Packet& packet) {
    Timing timing;
    auto it = timings_.find(packet.pts);
    if (it != timings_.end()) {
      timing = it->second;
      timings_.erase(timings_.begin(), std::next(it));
    }
    EncodedImage image;
    image.SetEncodedData(
        EncodedImageBuffer::Create(packet.data.data(), packet.data.size()));
    image._encodedWidth = width_;
    image._encodedHeight = height_;
    image.SetRtpTimestamp(timing.rtp_timestamp);
    image.capture_time_ms_ = timing.capture_time_ms;
    image.ntp_time_ms_ = timing.ntp_time_ms;
    image.SetColorSpace(timing.color_space);
    image.set_frame_type(packet.key ? VideoFrameType::kVideoFrameKey
                                    : VideoFrameType::kVideoFrameDelta);
    image.set_end_of_temporal_unit(true);
    parser_.ParseBitstream(image);
    image.qp_ = parser_.GetLastSliceQp().value_or(-1);

    CodecSpecificInfo info;
    info.codecType = kVideoCodecH264;
    info.codecSpecific.H264.packetization_mode =
        H264PacketizationMode::NonInterleaved;
    info.codecSpecific.H264.temporal_idx = kNoTemporalIdx;
    info.codecSpecific.H264.idr_frame = packet.key;
    info.codecSpecific.H264.base_layer_sync = false;
    callback_->OnEncodedImage(image, &info);
  }

  Profile profile_;
  WmfH264Session session_;
  EncodedImageCallback* callback_ = nullptr;
  H264BitstreamParser parser_;
  std::map<int64_t, Timing> timings_;
  EncodeHealth health_;
  bool fallback_requested_ = false;
  int width_ = 0;
  int height_ = 0;
  uint32_t fps_ = 30;
  uint32_t bitrate_bps_ = 0;
  int64_t last_pts_ = 0;
  bool first_frame_ = true;
};

Profile ProfileOf(const SdpVideoFormat& format) {
  auto id = ParseSdpForH264ProfileLevelId(format.parameters);
  if (!id) return Profile::kBaseline;
  switch (id->profile) {
    case H264Profile::kProfileHigh:
    case H264Profile::kProfileConstrainedHigh:
      return Profile::kHigh;
    case H264Profile::kProfileMain:
      return Profile::kMain;
    default:
      return Profile::kBaseline;
  }
}

// The software encoder only speaks baseline, which any decoder of a higher
// profile also reads.
SdpVideoFormat BaselineLike(const SdpVideoFormat& format) {
  if (ProfileOf(format) == Profile::kBaseline) return format;
  SdpVideoFormat out = format;
  out.parameters[kH264FmtpProfileLevelId] = "42e01f";
  return out;
}

// One MFT session per simulcast layer; the adapter splits the layers.
class WmfLayerFactory : public VideoEncoderFactory {
 public:
  explicit WmfLayerFactory(const VideoEncoderFactory* builtin)
      : builtin_(builtin) {}
  std::vector<SdpVideoFormat> GetSupportedFormats() const override {
    return builtin_->GetSupportedFormats();
  }
  std::unique_ptr<VideoEncoder> Create(const Environment&,
                                       const SdpVideoFormat& format) override {
    return std::make_unique<WmfH264Encoder>(ProfileOf(format));
  }

 private:
  const VideoEncoderFactory* builtin_;
};

// Per-layer fallback to OpenH264 when a hardware session cannot be opened.
class BaselineFallbackFactory : public VideoEncoderFactory {
 public:
  explicit BaselineFallbackFactory(VideoEncoderFactory* builtin)
      : builtin_(builtin) {}
  std::vector<SdpVideoFormat> GetSupportedFormats() const override {
    return builtin_->GetSupportedFormats();
  }
  std::unique_ptr<VideoEncoder> Create(const Environment& env,
                                       const SdpVideoFormat& format) override {
    return builtin_->Create(env, BaselineLike(format));
  }

 private:
  VideoEncoderFactory* builtin_;
};

class WmfH264EncoderFactory : public VideoEncoderFactory {
 public:
  explicit WmfH264EncoderFactory(std::unique_ptr<VideoEncoderFactory> builtin)
      : builtin_(std::move(builtin)),
        layer_factory_(builtin_.get()),
        fallback_factory_(builtin_.get()) {
    std::string name, error;
    available_ = HardwareH264Enabled() &&
                 WmfH264Session::Probe(SoftwareMftAllowed(), &name, &error);
    if (available_) {
      RTC_LOG(LS_INFO) << "WMF H.264 encoder is available: " << name;
    } else {
      RTC_LOG(LS_WARNING) << "WMF H.264 encoder is not used: " << error;
    }
  }

  std::unique_ptr<VideoEncoder> Create(const Environment& env,
                                       const SdpVideoFormat& format) override {
    auto sw = builtin_->Create(env, BaselineLike(format));
    if (!available_ || !absl::EqualsIgnoreCase(format.name, kH264CodecName)) {
      return sw;
    }
    auto hw = std::make_unique<SimulcastEncoderAdapter>(
        env, &layer_factory_, &fallback_factory_, format);
    if (!sw) return hw;
    return CreateVideoEncoderSoftwareFallbackWrapper(env, std::move(sw),
                                                     std::move(hw), false);
  }

  std::vector<SdpVideoFormat> GetSupportedFormats() const override {
    auto formats = builtin_->GetSupportedFormats();
    if (!available_) return formats;
    for (const char* id : {"640c1f", "4d001f"}) {
      formats.push_back(SdpVideoFormat(
          kH264CodecName, {{kH264FmtpProfileLevelId, id},
                           {kH264FmtpLevelAsymmetryAllowed, "1"},
                           {kH264FmtpPacketizationMode, "1"}}));
    }
    return formats;
  }

  CodecSupport QueryCodecSupport(
      const SdpVideoFormat& format,
      std::optional<std::string> scalability_mode) const override {
    if (available_ && absl::EqualsIgnoreCase(format.name, kH264CodecName)) {
      return {.is_supported = scalability_mode.value_or("L1T1") == "L1T1",
              .is_power_efficient = true};
    }
    return builtin_->QueryCodecSupport(format, scalability_mode);
  }

 private:
  std::unique_ptr<VideoEncoderFactory> builtin_;
  WmfLayerFactory layer_factory_;
  BaselineFallbackFactory fallback_factory_;
  bool available_ = false;
};

}  // namespace

std::unique_ptr<VideoEncoderFactory> CreateWmfH264EncoderFactory(
    std::unique_ptr<VideoEncoderFactory> builtin) {
  return std::make_unique<WmfH264EncoderFactory>(std::move(builtin));
}

bool ProbeHardwareH264(std::string* name) {
  std::string error;
  return HardwareH264Enabled() &&
         libwebrtc_wmf_h264::WmfH264Session::Probe(false, name, &error);
}

}  // namespace webrtc
