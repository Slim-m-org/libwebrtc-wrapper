// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/linux/nvenc/nvenc_h264_factory.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>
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
#include "src/linux/nvenc/nvenc_session.h"

namespace webrtc {

namespace {

bool HardwareH264Enabled() {
  const char* v = getenv("LIBWEBRTC_HW_H264");
  return !(v && strcmp(v, "0") == 0);
}

class NvencH264Encoder : public VideoEncoder {
 public:
  explicit NvencH264Encoder(libwebrtc_nvenc::NvencSession::Profile profile)
      : profile_(profile) {}

  int InitEncode(const VideoCodec* codec_settings,
                 const Settings& settings) override {
    if (!codec_settings || codec_settings->codecType != kVideoCodecH264) {
      return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
    }
    if (codec_settings->numberOfSimulcastStreams > 1) {
      return WEBRTC_VIDEO_CODEC_ERR_SIMULCAST_PARAMETERS_NOT_SUPPORTED;
    }
    width_ = codec_settings->width;
    height_ = codec_settings->height;
    fps_ = std::max<uint32_t>(codec_settings->maxFramerate, 1);
    bitrate_bps_ = std::max<uint32_t>(codec_settings->startBitrate * 1000, 100000);
    max_bitrate_bps_ = codec_settings->maxBitrate * 1000;
    std::string error;
    if (!session_.Open(width_, height_, fps_, bitrate_bps_, max_bitrate_bps_,
                       profile_, &error)) {
      RTC_LOG(LS_WARNING) << "NVENC open failed: " << error;
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    opened_ = true;
    return WEBRTC_VIDEO_CODEC_OK;
  }

  int32_t RegisterEncodeCompleteCallback(
      EncodedImageCallback* callback) override {
    callback_ = callback;
    return WEBRTC_VIDEO_CODEC_OK;
  }

  int32_t Release() override {
    session_.Close();
    opened_ = false;
    return WEBRTC_VIDEO_CODEC_OK;
  }

  int32_t Encode(const VideoFrame& frame,
                 const std::vector<VideoFrameType>* frame_types) override {
    if (!opened_ || !callback_) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
    bool force_idr = force_idr_;
    if (frame_types && !frame_types->empty() &&
        (*frame_types)[0] == VideoFrameType::kVideoFrameKey) {
      force_idr = true;
    }
    if (frame_types && !frame_types->empty() &&
        (*frame_types)[0] == VideoFrameType::kEmptyFrame) {
      return WEBRTC_VIDEO_CODEC_OK;
    }
    scoped_refptr<I420BufferInterface> i420 =
        frame.video_frame_buffer()->ToI420();
    if (!i420 || i420->width() != width_ || i420->height() != height_) {
      return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
    }
    std::string error;
    bool is_key = false;
    if (!session_.Encode(i420->DataY(), i420->StrideY(), i420->DataU(),
                         i420->StrideU(), i420->DataV(), i420->StrideV(),
                         force_idr || first_frame_, &out_, &is_key, &error)) {
      RTC_LOG(LS_ERROR) << "NVENC encode failed: " << error;
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    force_idr_ = false;
    first_frame_ = false;
    if (out_.empty()) return WEBRTC_VIDEO_CODEC_OK;

    EncodedImage image;
    image.SetEncodedData(EncodedImageBuffer::Create(out_.data(), out_.size()));
    image._encodedWidth = width_;
    image._encodedHeight = height_;
    image.SetRtpTimestamp(frame.rtp_timestamp());
    image.SetColorSpace(frame.color_space());
    image.set_frame_type(is_key ? VideoFrameType::kVideoFrameKey
                                : VideoFrameType::kVideoFrameDelta);
    image.set_end_of_temporal_unit(true);
    parser_.ParseBitstream(image);
    image.qp_ = parser_.GetLastSliceQp().value_or(-1);

    CodecSpecificInfo info;
    info.codecType = kVideoCodecH264;
    info.codecSpecific.H264.packetization_mode =
        H264PacketizationMode::NonInterleaved;
    info.codecSpecific.H264.temporal_idx = kNoTemporalIdx;
    info.codecSpecific.H264.idr_frame = is_key;
    info.codecSpecific.H264.base_layer_sync = false;
    callback_->OnEncodedImage(image, &info);
    return WEBRTC_VIDEO_CODEC_OK;
  }

  void SetRates(const RateControlParameters& parameters) override {
    if (!opened_) return;
    uint32_t bps = parameters.bitrate.get_sum_bps();
    uint32_t fps = static_cast<uint32_t>(parameters.framerate_fps);
    if (bps == 0 || fps == 0) return;
    std::string error;
    if (!session_.SetRates(bps, bps, fps, &error)) {
      RTC_LOG(LS_WARNING) << "NVENC rate change failed: " << error;
    }
  }

  EncoderInfo GetEncoderInfo() const override {
    EncoderInfo info;
    info.implementation_name = "NVENC";
    info.is_hardware_accelerated = true;
    info.supports_native_handle = false;
    info.supports_simulcast = false;
    info.requested_resolution_alignment = 2;
    info.scaling_settings = VideoEncoder::ScalingSettings(24, 37);
    return info;
  }

 private:
  libwebrtc_nvenc::NvencSession::Profile profile_;
  libwebrtc_nvenc::NvencSession session_;
  EncodedImageCallback* callback_ = nullptr;
  H264BitstreamParser parser_;
  std::vector<uint8_t> out_;
  int width_ = 0;
  int height_ = 0;
  uint32_t fps_ = 30;
  uint32_t bitrate_bps_ = 0;
  uint32_t max_bitrate_bps_ = 0;
  bool opened_ = false;
  bool first_frame_ = true;
  bool force_idr_ = false;
};

// One NVENC session per simulcast layer; the adapter splits the layers.
libwebrtc_nvenc::NvencSession::Profile ProfileOf(const SdpVideoFormat& format) {
  using Profile = libwebrtc_nvenc::NvencSession::Profile;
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
  if (ProfileOf(format) == libwebrtc_nvenc::NvencSession::Profile::kBaseline) {
    return format;
  }
  SdpVideoFormat out = format;
  out.parameters[kH264FmtpProfileLevelId] = "42e01f";
  return out;
}

class NvencLayerFactory : public VideoEncoderFactory {
 public:
  explicit NvencLayerFactory(const VideoEncoderFactory* builtin)
      : builtin_(builtin) {}
  std::vector<SdpVideoFormat> GetSupportedFormats() const override {
    return builtin_->GetSupportedFormats();
  }
  std::unique_ptr<VideoEncoder> Create(const Environment&,
                                       const SdpVideoFormat& format) override {
    return std::make_unique<NvencH264Encoder>(ProfileOf(format));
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

class NvencH264EncoderFactory : public VideoEncoderFactory {
 public:
  explicit NvencH264EncoderFactory(std::unique_ptr<VideoEncoderFactory> builtin)
      : builtin_(std::move(builtin)), layer_factory_(builtin_.get()),
        fallback_factory_(builtin_.get()) {
    std::string error;
    available_ = HardwareH264Enabled() &&
                 libwebrtc_nvenc::NvencSession::Probe(&error);
    if (available_) {
      RTC_LOG(LS_INFO) << "NVENC H.264 encoder is available.";
    } else {
      RTC_LOG(LS_WARNING) << "NVENC H.264 encoder is not used: " << error;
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
  NvencLayerFactory layer_factory_;
  BaselineFallbackFactory fallback_factory_;
  bool available_ = false;
};

}  // namespace

std::unique_ptr<VideoEncoderFactory> CreateNvencH264EncoderFactory(
    std::unique_ptr<VideoEncoderFactory> builtin) {
  return std::make_unique<NvencH264EncoderFactory>(std::move(builtin));
}

}  // namespace webrtc
