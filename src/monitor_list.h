// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_MONITOR_LIST_H_
#define LIB_WEBRTC_MONITOR_LIST_H_

#include <optional>
#include <string>
#include <vector>

namespace libwebrtc_capture {

// A physical monitor and the \\.\DISPLAYn that Windows calls it by for now.
struct ActiveMonitor {
  std::wstring gdi_name;
  // Stays with the monitor when Windows hands out the names anew. Empty for
  // some virtual displays.
  std::wstring path;
};

class MonitorList {
 public:
  virtual ~MonitorList() = default;

  // Translate between names and the ids webrtc gives to screens. The name is
  // empty when there is no such screen.
  virtual std::wstring NameOf(int index) const = 0;
  virtual std::optional<int> IndexOf(const std::wstring& gdi_name) const = 0;

  // The monitors in use, or nothing when Windows will not say, as in a remote
  // session. Too slow to ask for every frame.
  virtual std::optional<std::vector<ActiveMonitor>> Active() const = 0;

  // The rest is cheap and works in more sessions.

  // What the monitors behind |gdi_name| are called as devices.
  virtual std::vector<std::wstring> DeviceIdsOf(
      const std::wstring& gdi_name) const = 0;

  // Changes when |gdi_name| gets another monitor or mode.
  virtual std::wstring StateOf(const std::wstring& gdi_name) const = 0;

  // The names of the screens in use.
  virtual std::vector<std::wstring> ScreenNames() const = 0;
};

}  // namespace libwebrtc_capture

#endif  // LIB_WEBRTC_MONITOR_LIST_H_
