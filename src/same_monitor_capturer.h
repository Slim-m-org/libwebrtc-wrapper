// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_SAME_MONITOR_CAPTURER_H_
#define LIB_WEBRTC_SAME_MONITOR_CAPTURER_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "modules/desktop_capture/desktop_capturer.h"
#include "modules/desktop_capture/desktop_frame.h"
#include "src/monitor_list.h"

namespace libwebrtc {

// Keeps a screen share on the physical monitor it was started for. Windows can
// give the \\.\DISPLAYn that webrtc captures by to another monitor, when one is
// unplugged or with Win+P. No frame gets past here unless its screen still
// belongs to that monitor. While the monitor is gone, captures end in
// ERROR_TEMPORARY; once it is back, under whatever name, they go on.
//
// A monitor is known by its path, else by its device id. Where Windows gives
// neither, a share goes on until something changes, and past that when there
// was and is only one screen.
//
// Has only what RTCDesktopCapturerImpl uses of webrtc::DesktopCapturer.
class SameMonitorCapturer final : public webrtc::DesktopCapturer,
                                  public webrtc::DesktopCapturer::Callback {
 public:
  using Factory = std::function<std::unique_ptr<webrtc::DesktopCapturer>()>;

  // |create| makes the capturer that does the work, once here and again when
  // the monitor comes back under another name.
  SameMonitorCapturer(
      Factory create,
      std::unique_ptr<libwebrtc_capture::MonitorList> monitors);
  ~SameMonitorCapturer() override;

  void Start(webrtc::DesktopCapturer::Callback* callback) override;
  void CaptureFrame() override;
  bool GetSourceList(SourceList* sources) override;
  bool SelectSource(SourceId id) override;

 private:
  void OnCaptureResult(webrtc::DesktopCapturer::Result result,
                       std::unique_ptr<webrtc::DesktopFrame> frame) override;

  using ActiveMonitors =
      std::optional<std::vector<libwebrtc_capture::ActiveMonitor>>;

  enum class Match { kYes, kNo, kUnknown };

  // Whether our monitor is behind |name|, by what is known of it.
  Match Compare(const std::wstring& name, const ActiveMonitors& active) const;

  // Whether it is still behind |name_|, which now has |state|.
  bool IsStillThere(const ActiveMonitors& active, const std::wstring& state);

  // Whether a frame just captured may be shown.
  bool IsSameMonitor();

  // Looks for the monitor and captures it again, if it is there.
  bool Resume();
  std::optional<std::wstring> FindMonitor();

  // Call when the monitor changed. If the share is on GDI after that though it
  // was on DXGI before, new capturers try DXGI again for some seconds.
  void ExpectDxgiAgain();

  // Replaces |capturer_| by a new one for |name_|, or by none.
  bool Rebuild();

  const Factory create_;
  const std::unique_ptr<libwebrtc_capture::MonitorList> monitors_;
  // Empty after a failed Rebuild(), and then |paused_| is set.
  std::unique_ptr<webrtc::DesktopCapturer> capturer_;
  webrtc::DesktopCapturer::Callback* callback_ = nullptr;

  // Empty until one screen is selected.
  std::wstring name_;
  // Several when the screen is duplicated; any of them shows what was chosen.
  std::vector<std::wstring> paths_;
  std::vector<std::wstring> device_ids_;
  bool was_only_screen_ = false;
  // What StateOf() said when |name_| was last found to be right.
  std::wstring checked_state_;
  int64_t checked_ms_ = 0;
  bool paused_ = false;

  // Whether this share ever got its frames from DXGI, and whether the last one
  // came from GDI instead.
  bool used_dxgi_ = false;
  bool on_gdi_ = false;
  int rebuilds_left_ = 0;
  int64_t rebuild_wait_from_ms_ = 0;
};

}  // namespace libwebrtc

#endif  // LIB_WEBRTC_SAME_MONITOR_CAPTURER_H_
