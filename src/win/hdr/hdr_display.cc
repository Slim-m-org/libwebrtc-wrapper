// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "libwebrtc/src/win/hdr/hdr_display.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <vector>

#include "libwebrtc/src/win/display_monitors.h"

namespace libwebrtc_capture {

namespace {

using Microsoft::WRL::ComPtr;

std::optional<float> g_white_for_testing;

}  // namespace

bool IsHdrOutput(IDXGIOutput* output) {
  ComPtr<IDXGIOutput6> output6;
  DXGI_OUTPUT_DESC1 desc = {};
  return output && SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output6))) &&
         SUCCEEDED(output6->GetDesc1(&desc)) &&
         desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}

SdrWhiteLevel::SdrWhiteLevel(const std::wstring& gdi_name) {
  const std::optional<std::vector<DisplayPath>> paths = ActiveDisplayPaths();
  if (!paths) {
    return;
  }
  for (const DisplayPath& path : *paths) {
    if (path.gdi_name == gdi_name) {
      target_ = Target{path.adapter, path.target_id};
      return;
    }
  }
}

std::optional<float> SdrWhiteLevel::Read() const {
  if (g_white_for_testing) {
    return g_white_for_testing;
  }
  if (!target_) {
    return std::nullopt;
  }
  DISPLAYCONFIG_SDR_WHITE_LEVEL level = {};
  level.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
  level.header.size = sizeof(level);
  level.header.adapterId = target_->adapter;
  level.header.id = target_->id;
  if (DisplayConfigGetDeviceInfo(&level.header) != ERROR_SUCCESS ||
      level.SDRWhiteLevel == 0) {
    return std::nullopt;
  }
  // Windows counts in thousandths of 80 nits.
  return static_cast<float>(level.SDRWhiteLevel) * 80.0f / 1000.0f;
}

// static
void SdrWhiteLevel::SetForTesting(std::optional<float> nits) {
  g_white_for_testing = nits;
}

}  // namespace libwebrtc_capture
