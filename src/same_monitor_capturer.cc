// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/same_monitor_capturer.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "modules/desktop_capture/desktop_capture_types.h"
#include "rtc_base/logging.h"
#include "rtc_base/time_utils.h"

namespace libwebrtc {

namespace {

using libwebrtc_capture::ActiveMonitor;
using libwebrtc_capture::MonitorList;

// How often to ask Windows for the monitors themselves without a sign of a
// change, and while waiting for ours to come back.
constexpr int64_t kCheckIntervalMs = 500;

std::vector<std::wstring> PathsBehind(
    const std::wstring& name,
    const std::optional<std::vector<ActiveMonitor>>& active) {
  std::vector<std::wstring> paths;
  if (active) {
    for (const ActiveMonitor& monitor : *active) {
      if (monitor.gdi_name == name && !monitor.path.empty()) {
        paths.push_back(monitor.path);
      }
    }
  }
  return paths;
}

bool HaveCommon(const std::vector<std::wstring>& a,
                const std::vector<std::wstring>& b) {
  return std::find_first_of(a.begin(), a.end(), b.begin(), b.end()) != a.end();
}

}  // namespace

SameMonitorCapturer::SameMonitorCapturer(
    std::unique_ptr<webrtc::DesktopCapturer> capturer,
    std::unique_ptr<MonitorList> monitors,
    std::function<void()> reload)
    : capturer_(std::move(capturer)),
      monitors_(std::move(monitors)),
      reload_(std::move(reload)) {}

SameMonitorCapturer::~SameMonitorCapturer() = default;

void SameMonitorCapturer::Start(webrtc::DesktopCapturer::Callback* callback) {
  callback_ = callback;
  capturer_->Start(this);
}

bool SameMonitorCapturer::GetSourceList(SourceList* sources) {
  return capturer_->GetSourceList(sources);
}

bool SameMonitorCapturer::SelectSource(SourceId id) {
  name_.clear();
  if (id != webrtc::kFullDesktopScreenId) {
    name_ = monitors_->NameOf(static_cast<int>(id));
    device_ids_ = monitors_->DeviceIdsOf(name_);
    // Read before the monitors, so a change in between is noticed later.
    checked_state_ = State();
    checked_ms_ = webrtc::TimeMillis();
    paths_ = PathsBehind(name_, monitors_->Active());
    was_only_screen_ = monitors_->ScreenNames().size() == 1;
  }
  return capturer_->SelectSource(id);
}

void SameMonitorCapturer::CaptureFrame() {
  if (paused_ && !Resume()) {
    callback_->OnCaptureResult(Result::ERROR_TEMPORARY, nullptr);
    return;
  }
  capturer_->CaptureFrame();
}

void SameMonitorCapturer::OnCaptureResult(
    webrtc::DesktopCapturer::Result result,
    std::unique_ptr<webrtc::DesktopFrame> frame) {
  if (!name_.empty()) {
    // After the capture and not before, or a change during it would slip by.
    // Without a frame, the monitor may have gone on to another name.
    if (frame ? !IsSameMonitor() : State() != checked_state_) {
      RTC_LOG(LS_WARNING) << "Screen share paused: its monitor changed, "
                          << monitors_->ScreenNames().size()
                          << " screens now, " << paths_.size() << " paths and "
                          << device_ids_.size() << " device ids known.";
      paused_ = true;
      callback_->OnCaptureResult(Result::ERROR_TEMPORARY, nullptr);
      return;
    }
  }
  callback_->OnCaptureResult(result, std::move(frame));
}

SameMonitorCapturer::Match SameMonitorCapturer::Compare(
    const std::wstring& name,
    const ActiveMonitors& active) const {
  if (active && !paths_.empty()) {
    const std::vector<std::wstring> paths = PathsBehind(name, active);
    if (!paths.empty()) {
      return HaveCommon(paths, paths_) ? Match::kYes : Match::kNo;
    }
    if (std::none_of(active->begin(), active->end(),
                     [&name](const ActiveMonitor& monitor) {
                       return monitor.gdi_name == name;
                     })) {
      return Match::kNo;
    }
  }
  const std::vector<std::wstring> ids = monitors_->DeviceIdsOf(name);
  if (ids.empty() || device_ids_.empty()) {
    return Match::kUnknown;
  }
  return HaveCommon(ids, device_ids_) ? Match::kYes : Match::kNo;
}

bool SameMonitorCapturer::IsStillThere(const ActiveMonitors& active,
                                       const std::wstring& state) {
  const Match match = Compare(name_, active);
  if (match == Match::kNo) {
    return false;
  }
  if (match == Match::kUnknown && state != checked_state_) {
    const bool identified = !paths_.empty() || !device_ids_.empty();
    if (identified || !was_only_screen_ ||
        monitors_->ScreenNames() != std::vector<std::wstring>{name_}) {
      return false;
    }
  }
  // Windows may say later what it did not at the start.
  if (paths_.empty()) {
    paths_ = PathsBehind(name_, active);
  }
  checked_state_ = state;
  if (device_ids_.empty()) {
    device_ids_ = monitors_->DeviceIdsOf(name_);
    if (!device_ids_.empty()) {
      checked_state_ = State();
    }
  }
  return true;
}

bool SameMonitorCapturer::IsSameMonitor() {
  const int64_t now = webrtc::TimeMillis();
  const std::wstring state = State();
  if (state == checked_state_ && now - checked_ms_ < kCheckIntervalMs) {
    return true;
  }
  checked_ms_ = now;
  return IsStillThere(monitors_->Active(), state);
}

bool SameMonitorCapturer::Resume() {
  const int64_t now = webrtc::TimeMillis();
  if (now - checked_ms_ < kCheckIntervalMs) {
    return false;
  }
  checked_ms_ = now;

  const std::optional<std::wstring> name = FindMonitor();
  if (!name) {
    return false;
  }
  if (*name != name_) {
    name_ = *name;
    checked_state_ = State();
    // Names may have moved on since the list was read: check the next frame.
    checked_ms_ = now - kCheckIntervalMs;
  }
  // DXGI refuses a screen that is not in use, and then GDI would do the rest of
  // the share.
  const std::vector<std::wstring> names = monitors_->ScreenNames();
  const std::optional<int> index = monitors_->IndexOf(name_);
  if (!index || std::find(names.begin(), names.end(), name_) == names.end()) {
    return false;
  }
  reload_();
  // After a failed selection it would capture the whole desktop.
  if (!capturer_->SelectSource(*index)) {
    RTC_LOG(LS_WARNING) << "Screen share cannot select its monitor.";
    return false;
  }
  paused_ = false;
  RTC_LOG(LS_WARNING) << "Screen share goes on: its monitor is back.";
  return true;
}

std::optional<std::wstring> SameMonitorCapturer::FindMonitor() {
  const std::wstring state = State();
  const ActiveMonitors active = monitors_->Active();
  if (IsStillThere(active, state)) {
    return name_;
  }
  const std::vector<std::wstring> names = monitors_->ScreenNames();
  if (was_only_screen_ && names.size() == 1 && paths_.empty() &&
      device_ids_.empty()) {
    return names[0];
  }
  for (const std::wstring& name : names) {
    if (Compare(name, active) == Match::kYes) {
      return name;
    }
  }
  return std::nullopt;
}

std::wstring SameMonitorCapturer::State() {
  std::wstring state = monitors_->StateOf(name_);
  if (device_ids_.empty()) {
    const std::vector<std::wstring> names = monitors_->ScreenNames();
    if (names.size() > 1) {
      // From now on, a last screen left may be another one.
      was_only_screen_ = false;
    }
    for (const std::wstring& name : names) {
      state += L"\n" + name;
    }
  }
  return state;
}

}  // namespace libwebrtc
