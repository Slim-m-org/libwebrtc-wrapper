// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_HDR_DISPLAY_H_
#define LIB_WEBRTC_WIN_HDR_DISPLAY_H_

#include <dxgi.h>
#include <windows.h>

#include <optional>
#include <string>

namespace libwebrtc_capture {

// Whether Windows drives this monitor in HDR right now.
bool IsHdrOutput(IDXGIOutput* output);

// Reads how bright one monitor shows ordinary white, which the user sets with
// the "SDR content brightness" slider and can move at any time.
class SdrWhiteLevel {
 public:
  // |gdi_name| is DXGI_OUTPUT_DESC::DeviceName, such as \\.\DISPLAY1.
  explicit SdrWhiteLevel(const std::wstring& gdi_name);

  // In nits; empty when Windows does not say.
  std::optional<float> Read() const;

  // Makes Read() return |nits| for every monitor until it gets nothing.
  static void SetForTesting(std::optional<float> nits);

 private:
  struct Target {
    LUID adapter;
    UINT32 id;
  };
  std::optional<Target> target_;
};

}  // namespace libwebrtc_capture

#endif  // LIB_WEBRTC_WIN_HDR_DISPLAY_H_
