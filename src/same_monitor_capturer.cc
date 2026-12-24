// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/same_monitor_capturer.h"

#include <algorithm>
#include <cstdint>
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

// webrtc's capturer stays with GDI for good once DXGI fails to start or finds
// its monitor missing. DXGI is often not ready yet when Windows already lists
// a monitor again.
constexpr int kMaxRebuilds = 5;
constexpr int64_t kRebuildIntervalMs = 1000;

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

SameMonitorCapturer::SameMonitorCapturer(Factory create,
                                         std::unique_ptr<MonitorList> monitors)
    : create_(std::move(create)),
      monitors_(std::move(monitors)),
      capturer_(create_()) {}

SameMonitorCapturer::~SameMonitorCapturer() = default;

void SameMonitorCapturer::Start(webrtc::DesktopCapturer::Callback* callback) {
  callback_ = callback;
  capturer_->Start(this);
}

bool SameMonitorCapturer::GetSourceList(SourceList* sources) {
  return capturer_ && capturer_->GetSourceList(sources);
}

bool SameMonitorCapturer::SelectSource(SourceId id) {
  name_.clear();
  if (id != webrtc::kFullDesktopScreenId) {
    name_ = monitors_->NameOf(static_cast<int>(id));
    // Read before the monitors, so a change in between is noticed later.
    checked_state_ = monitors_->StateOf(name_);
    checked_ms_ = webrtc::TimeMillis();
    paths_ = PathsBehind(name_, monitors_->Active());
    device_ids_ = monitors_->DeviceIdsOf(name_);
    was_only_screen_ = monitors_->ScreenCount() == 1;
  }
  return capturer_ && capturer_->SelectSource(id);
}

void SameMonitorCapturer::CaptureFrame() {
  if (on_gdi_ && !paused_ && rebuilds_left_ > 0 &&
      webrtc::TimeMillis() - rebuild_wait_from_ms_ >= kRebuildIntervalMs) {
    --rebuilds_left_;
    RTC_LOG(LS_WARNING) << "Screen share tries DXGI again, "
                        << rebuilds_left_ << " tries left.";
    paused_ = !Rebuild();
  }
  if (paused_ && !Resume()) {
    callback_->OnCaptureResult(Result::ERROR_TEMPORARY, nullptr);
    return;
  }
  capturer_->CaptureFrame();
}

void SameMonitorCapturer::OnCaptureResult(
    webrtc::DesktopCapturer::Result result,
    std::unique_ptr<webrtc::DesktopFrame> frame) {
  // After the capture and not before, or a change during it would slip by.
  if (frame && !name_.empty() && !IsSameMonitor()) {
    RTC_LOG(LS_WARNING) << "Screen share paused: its monitor is gone, "
                        << monitors_->ScreenCount() << " screens now, "
                        << paths_.size() << " paths and " << device_ids_.size()
                        << " device ids known.";
    paused_ = true;
    callback_->OnCaptureResult(Result::ERROR_TEMPORARY, nullptr);
    return;
  }
  if (frame) {
    namespace DesktopCapturerId = webrtc::DesktopCapturerId;
    on_gdi_ = frame->capturer_id() == DesktopCapturerId::kScreenCapturerWinGdi;
    if (frame->capturer_id() == DesktopCapturerId::kScreenCapturerWinDirectx) {
      used_dxgi_ = true;
      rebuilds_left_ = 0;
    }
  } else if (!name_.empty() && monitors_->StateOf(name_) != checked_state_) {
    ExpectDxgiAgain();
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
    if (identified || !was_only_screen_ || monitors_->ScreenCount() != 1) {
      return false;
    }
  }
  // Windows may say later what it did not at the start.
  if (paths_.empty()) {
    paths_ = PathsBehind(name_, active);
  }
  if (device_ids_.empty()) {
    device_ids_ = monitors_->DeviceIdsOf(name_);
  }
  if (state != checked_state_) {
    checked_state_ = state;
    ExpectDxgiAgain();
  }
  return true;
}

bool SameMonitorCapturer::IsSameMonitor() {
  const int64_t now = webrtc::TimeMillis();
  const std::wstring state = monitors_->StateOf(name_);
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
  if (*name != name_ || !capturer_) {
    if (*name != name_) {
      name_ = *name;
      checked_state_ = monitors_->StateOf(name_);
      // Names may have moved on since the list was read: check the next frame.
      checked_ms_ = now - kCheckIntervalMs;
    }
    if (!Rebuild()) {
      return false;
    }
  }
  ExpectDxgiAgain();
  paused_ = false;
  RTC_LOG(LS_WARNING) << "Screen share goes on: its monitor is back.";
  return true;
}

std::optional<std::wstring> SameMonitorCapturer::FindMonitor() {
  const std::wstring state = monitors_->StateOf(name_);
  const ActiveMonitors active = monitors_->Active();
  if (IsStillThere(active, state)) {
    return name_;
  }
  for (int index = 0;; ++index) {
    const std::wstring name = monitors_->NameOf(index);
    if (name.empty()) {
      return std::nullopt;
    }
    if (Compare(name, active) == Match::kYes) {
      return name;
    }
  }
}

void SameMonitorCapturer::ExpectDxgiAgain() {
  if (used_dxgi_) {
    rebuilds_left_ = kMaxRebuilds;
    rebuild_wait_from_ms_ = webrtc::TimeMillis();
  }
}

bool SameMonitorCapturer::Rebuild() {
  on_gdi_ = false;
  rebuild_wait_from_ms_ = webrtc::TimeMillis();
  const std::optional<int> index = monitors_->IndexOf(name_);
  // The old one first, so that nothing remembered from before the change is
  // left in what the capturers share.
  capturer_.reset();
  if (!index) {
    return false;
  }
  capturer_ = create_();
  capturer_->Start(this);
  if (!capturer_->SelectSource(*index)) {
    // It would capture the whole desktop.
    RTC_LOG(LS_WARNING) << "Screen share cannot select screen " << *index;
    capturer_.reset();
    return false;
  }
  return true;
}

}  // namespace libwebrtc
