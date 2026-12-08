// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_LINUX_NVENC_H264_FACTORY_H_
#define LIB_WEBRTC_LINUX_NVENC_H264_FACTORY_H_

#include <memory>

#include "api/video_codecs/video_encoder_factory.h"

namespace webrtc {

// Wraps `builtin`: H.264 uses NVENC when the driver is present and falls back
// to the builtin OpenH264 encoder when it is not or when the session fails.
std::unique_ptr<VideoEncoderFactory> CreateNvencH264EncoderFactory(
    std::unique_ptr<VideoEncoderFactory> builtin);

}  // namespace webrtc

#endif  // LIB_WEBRTC_LINUX_NVENC_H264_FACTORY_H_
