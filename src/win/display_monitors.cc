// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "libwebrtc/src/win/display_monitors.h"

namespace libwebrtc_capture {

namespace {

std::optional<std::vector<DISPLAYCONFIG_PATH_INFO>> QueryActivePaths() {
  // The setup can change between the two calls, which the second one reports.
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                    &mode_count) != ERROR_SUCCESS) {
      return std::nullopt;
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
      return std::nullopt;
    }
  }
  return std::nullopt;
}

std::wstring MonitorPathOf(const DisplayPath& path) {
  DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
  target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
  target.header.size = sizeof(target);
  target.header.adapterId = path.adapter;
  target.header.id = path.target_id;
  return DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS
             ? target.monitorDevicePath
             : std::wstring();
}

// |name| is null for the screens and a screen for its monitors.
std::optional<DISPLAY_DEVICEW> DeviceAt(const wchar_t* name,
                                        DWORD index,
                                        DWORD flags) {
  DISPLAY_DEVICEW device = {};
  device.cb = sizeof(device);
  if (!EnumDisplayDevicesW(name, index, &device, flags)) {
    return std::nullopt;
  }
  return device;
}

}  // namespace

std::optional<std::vector<DisplayPath>> ActiveDisplayPaths() {
  const std::optional<std::vector<DISPLAYCONFIG_PATH_INFO>> paths =
      QueryActivePaths();
  if (!paths) {
    return std::nullopt;
  }
  std::vector<DisplayPath> result;
  for (const DISPLAYCONFIG_PATH_INFO& path : *paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) {
      return std::nullopt;
    }
    result.push_back({source.viewGdiDeviceName, path.targetInfo.adapterId,
                      path.targetInfo.id});
  }
  return result;
}

std::wstring DisplayMonitors::NameOf(int index) const {
  const std::optional<DISPLAY_DEVICEW> screen =
      DeviceAt(nullptr, static_cast<DWORD>(index), 0);
  return screen ? screen->DeviceName : std::wstring();
}

std::optional<int> DisplayMonitors::IndexOf(
    const std::wstring& gdi_name) const {
  for (int index = 0;; ++index) {
    const std::wstring name = NameOf(index);
    if (name.empty()) {
      return std::nullopt;
    }
    if (name == gdi_name) {
      return index;
    }
  }
}

std::optional<std::vector<ActiveMonitor>> DisplayMonitors::Active() const {
  const std::optional<std::vector<DisplayPath>> paths = ActiveDisplayPaths();
  if (!paths) {
    return std::nullopt;
  }
  std::vector<ActiveMonitor> result;
  for (const DisplayPath& path : *paths) {
    result.push_back({path.gdi_name, MonitorPathOf(path)});
  }
  return result;
}

std::vector<std::wstring> DisplayMonitors::DeviceIdsOf(
    const std::wstring& gdi_name) const {
  std::vector<std::wstring> ids;
  for (DWORD i = 0;; ++i) {
    const std::optional<DISPLAY_DEVICEW> monitor =
        DeviceAt(gdi_name.c_str(), i, EDD_GET_DEVICE_INTERFACE_NAME);
    if (!monitor) {
      return ids;
    }
    if ((monitor->StateFlags & DISPLAY_DEVICE_ACTIVE) &&
        monitor->DeviceID[0] != L'\0') {
      ids.push_back(monitor->DeviceID);
    }
  }
}

std::vector<std::wstring> DisplayMonitors::ScreenNames() const {
  std::vector<std::wstring> names;
  for (DWORD i = 0;; ++i) {
    const std::optional<DISPLAY_DEVICEW> screen = DeviceAt(nullptr, i, 0);
    if (!screen) {
      return names;
    }
    if (screen->StateFlags & DISPLAY_DEVICE_ACTIVE) {
      names.push_back(screen->DeviceName);
    }
  }
}

std::wstring DisplayMonitors::StateOf(const std::wstring& gdi_name) const {
  std::wstring state;
  for (const std::wstring& id : DeviceIdsOf(gdi_name)) {
    state += id + L"\n";
  }
  DEVMODEW mode = {};
  mode.dmSize = sizeof(mode);
  if (EnumDisplaySettingsExW(gdi_name.c_str(), ENUM_CURRENT_SETTINGS, &mode,
                             0)) {
    state += std::to_wstring(mode.dmPosition.x) + L"," +
             std::to_wstring(mode.dmPosition.y) + L" " +
             std::to_wstring(mode.dmPelsWidth) + L"x" +
             std::to_wstring(mode.dmPelsHeight);
  }
  return state;
}

}  // namespace libwebrtc_capture
