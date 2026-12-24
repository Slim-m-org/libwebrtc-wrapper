// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_DISPLAY_MONITORS_H_
#define LIB_WEBRTC_WIN_DISPLAY_MONITORS_H_

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

#include "libwebrtc/src/monitor_list.h"

namespace libwebrtc_capture {

// One monitor that shows a part of the desktop. Monitors that are duplicated
// have the same |gdi_name|.
struct DisplayPath {
  std::wstring gdi_name;
  LUID adapter;
  UINT32 target_id;
};

// Nothing when Windows will not list them.
std::optional<std::vector<DisplayPath>> ActiveDisplayPaths();

// The monitors of this computer.
class DisplayMonitors : public MonitorList {
 public:
  std::wstring NameOf(int index) const override;
  std::optional<int> IndexOf(const std::wstring& gdi_name) const override;
  std::optional<std::vector<ActiveMonitor>> Active() const override;
  std::vector<std::wstring> DeviceIdsOf(
      const std::wstring& gdi_name) const override;
  std::wstring StateOf(const std::wstring& gdi_name) const override;
  std::vector<std::wstring> ScreenNames() const override;
};

}  // namespace libwebrtc_capture

#endif  // LIB_WEBRTC_WIN_DISPLAY_MONITORS_H_
