// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_WMF_H264_FACTORY_H_
#define LIB_WEBRTC_WIN_WMF_H264_FACTORY_H_

#include <memory>
#include <string>

#include "api/video_codecs/video_encoder_factory.h"

namespace webrtc {

// Adds hardware H.264 encoding through Media Foundation (NVENC, AMF and
// QuickSync via their MFTs) on top of the builtin factory, falling back to
// OpenH264 when no encoder works.
std::unique_ptr<VideoEncoderFactory> CreateWmfH264EncoderFactory(
    std::unique_ptr<VideoEncoderFactory> builtin);

// True when a hardware MFT opens; |name| gets its friendly name.
bool ProbeHardwareH264(std::string* name);

}  // namespace webrtc

#endif  // LIB_WEBRTC_WIN_WMF_H264_FACTORY_H_
