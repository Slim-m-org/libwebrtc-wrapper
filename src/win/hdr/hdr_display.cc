// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "libwebrtc/src/win/hdr/hdr_display.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <vector>

namespace libwebrtc_capture {

namespace {

using Microsoft::WRL::ComPtr;

// The active display paths, or none when Windows cannot list them.
std::vector<DISPLAYCONFIG_PATH_INFO> ActivePaths() {
  // The setup can change between the two calls, which the second one reports.
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                    &mode_count) != ERROR_SUCCESS) {
      return {};
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    const LONG result =
        QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                           &mode_count, modes.data(), nullptr);
    if (result == ERROR_SUCCESS) {
      paths.resize(path_count);
      return paths;
    }
    if (result != ERROR_INSUFFICIENT_BUFFER) {
      return {};
    }
  }
  return {};
}

}  // namespace

bool IsHdrOutput(IDXGIOutput* output) {
  ComPtr<IDXGIOutput6> output6;
  DXGI_OUTPUT_DESC1 desc = {};
  return output && SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output6))) &&
         SUCCEEDED(output6->GetDesc1(&desc)) &&
         desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}

SdrWhiteLevel::SdrWhiteLevel(const std::wstring& gdi_name) {
  for (const DISPLAYCONFIG_PATH_INFO& path : ActivePaths()) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
        gdi_name == source.viewGdiDeviceName) {
      target_ = Target{path.targetInfo.adapterId, path.targetInfo.id};
      return;
    }
  }
}

std::optional<float> SdrWhiteLevel::Read() const {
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

}  // namespace libwebrtc_capture
