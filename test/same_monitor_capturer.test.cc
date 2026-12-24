// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/same_monitor_capturer.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "modules/desktop_capture/desktop_capture_types.h"
#include "modules/desktop_capture/desktop_frame.h"
#include "modules/desktop_capture/fallback_desktop_capturer_wrapper.h"
#include "rtc_base/time_utils.h"
#include "test/gtest.h"

namespace {

using libwebrtc::SameMonitorCapturer;
using libwebrtc_capture::ActiveMonitor;
using libwebrtc_capture::MonitorList;

constexpr int kPaused = -1;

class ManualClock : public webrtc::ClockInterface {
 public:
  ManualClock() { webrtc::SetClockForTesting(this); }
  ~ManualClock() override { webrtc::SetClockForTesting(nullptr); }
  int64_t TimeNanos() const override { return now_ms_ * 1000000; }
  void Pass(int ms) { now_ms_ += ms; }

 private:
  int64_t now_ms_ = 1000;
};

// One \\.\DISPLAYn and the monitors behind it, each named by one letter.
struct Screen {
  std::wstring name;
  std::wstring monitors;
  std::wstring mode = L"";
};

struct Desktop {
  std::vector<Screen> screens;
  // Whether Windows tells the paths, and the device ids.
  bool readable = true;
  bool has_paths = true;
  bool has_ids = true;
  int reads = 0;
  int capturers = 0;
  bool select_works = true;
  bool dxgi_ready = true;
};

class FakeMonitors : public MonitorList {
 public:
  explicit FakeMonitors(Desktop* desktop) : desktop_(desktop) {}

  std::wstring NameOf(int index) const override {
    return index < static_cast<int>(desktop_->screens.size())
               ? desktop_->screens[index].name
               : std::wstring();
  }
  std::optional<int> IndexOf(const std::wstring& name) const override {
    for (size_t i = 0; i < desktop_->screens.size(); ++i) {
      if (desktop_->screens[i].name == name) {
        return static_cast<int>(i);
      }
    }
    return std::nullopt;
  }
  std::optional<std::vector<ActiveMonitor>> Active() const override {
    ++desktop_->reads;
    if (!desktop_->readable) {
      return std::nullopt;
    }
    std::vector<ActiveMonitor> result;
    for (const Screen& screen : desktop_->screens) {
      for (wchar_t monitor : screen.monitors) {
        result.push_back({screen.name, desktop_->has_paths
                                           ? std::wstring(1, monitor)
                                           : std::wstring()});
      }
    }
    return result;
  }
  std::vector<std::wstring> DeviceIdsOf(
      const std::wstring& name) const override {
    std::vector<std::wstring> ids;
    const std::optional<int> index = IndexOf(name);
    if (index && desktop_->has_ids) {
      for (wchar_t monitor : desktop_->screens[*index].monitors) {
        ids.push_back(std::wstring(L"id ") + monitor);
      }
    }
    return ids;
  }
  int ScreenCount() const override {
    return static_cast<int>(desktop_->screens.size());
  }
  std::wstring StateOf(const std::wstring& name) const override {
    const std::optional<int> index = IndexOf(name);
    return index ? L"state " + desktop_->screens[*index].monitors +
                       desktop_->screens[*index].mode
                 : std::wstring();
  }

 private:
  Desktop* const desktop_;
};

// Captures by name, as webrtc does, whatever monitor is behind it. Fails like
// webrtc's two capturers when that is missing.
class FakeCapturer : public webrtc::DesktopCapturer {
 public:
  FakeCapturer(Desktop* desktop, uint32_t id) : desktop_(desktop), id_(id) {}

  void Start(Callback* callback) override { callback_ = callback; }
  bool SelectSource(SourceId id) override {
    if (!desktop_->select_works || (IsDxgi() && !desktop_->dxgi_ready) ||
        id >= static_cast<SourceId>(desktop_->screens.size())) {
      return false;
    }
    name_ = id < 0 ? desktop_->screens[0].name : desktop_->screens[id].name;
    return true;
  }
  void CaptureFrame() override {
    for (const Screen& screen : desktop_->screens) {
      if (screen.name == name_ && !screen.monitors.empty()) {
        if (IsDxgi() && !desktop_->dxgi_ready) {
          break;
        }
        auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
            webrtc::DesktopSize(1, 1));
        frame->data()[0] = static_cast<uint8_t>(screen.monitors[0]);
        frame->set_capturer_id(id_);
        callback_->OnCaptureResult(Result::SUCCESS, std::move(frame));
        return;
      }
    }
    const bool dead = IsDxgi() && desktop_->dxgi_ready;
    callback_->OnCaptureResult(
        dead ? Result::ERROR_PERMANENT : Result::ERROR_TEMPORARY, nullptr);
  }

 private:
  bool IsDxgi() const {
    return id_ == webrtc::DesktopCapturerId::kScreenCapturerWinDirectx;
  }

  Desktop* const desktop_;
  const uint32_t id_;
  Callback* callback_ = nullptr;
  std::wstring name_;
};

class SameMonitorCapturerTest : public ::testing::Test,
                                public webrtc::DesktopCapturer::Callback {
 protected:
  void Share(std::vector<Screen> screens, int index) {
    desktop_.screens = std::move(screens);
    capturer_ = std::make_unique<SameMonitorCapturer>(
        [this]() -> std::unique_ptr<webrtc::DesktopCapturer> {
          ++desktop_.capturers;
          return std::make_unique<webrtc::FallbackDesktopCapturerWrapper>(
              std::make_unique<FakeCapturer>(
                  &desktop_,
                  webrtc::DesktopCapturerId::kScreenCapturerWinDirectx),
              std::make_unique<FakeCapturer>(
                  &desktop_, webrtc::DesktopCapturerId::kScreenCapturerWinGdi));
        },
        std::make_unique<FakeMonitors>(&desktop_));
    ASSERT_TRUE(capturer_->SelectSource(index));
    capturer_->Start(this);
  }

  // The letter of the monitor that viewers get, or kPaused.
  int Capture() {
    seen_ = 0;
    capturer_->CaptureFrame();
    return seen_;
  }

  void OnCaptureResult(webrtc::DesktopCapturer::Result result,
                       std::unique_ptr<webrtc::DesktopFrame> frame) override {
    EXPECT_EQ(frame != nullptr,
              result == webrtc::DesktopCapturer::Result::SUCCESS);
    namespace DesktopCapturerId = webrtc::DesktopCapturerId;
    seen_ = frame ? frame->data()[0] : kPaused;
    from_dxgi_ = frame && frame->capturer_id() ==
                              DesktopCapturerId::kScreenCapturerWinDirectx;
  }

  ManualClock clock_;
  Desktop desktop_;
  std::unique_ptr<SameMonitorCapturer> capturer_;
  int seen_ = 0;
  bool from_dxgi_ = false;
};

TEST_F(SameMonitorCapturerTest, UndisturbedShareRarelyAsksForMonitors) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 1);
  desktop_.reads = 0;
  for (int i = 0; i < 60; ++i) {
    EXPECT_EQ(Capture(), 'B');
    clock_.Pass(16);
  }
  EXPECT_LE(desktop_.reads, 2);
  EXPECT_EQ(desktop_.capturers, 1);
}

TEST_F(SameMonitorCapturerTest, NameThatGoesToAnotherMonitorPauses) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}};
  for (int i = 0; i < 100; ++i) {
    EXPECT_EQ(Capture(), kPaused);
    clock_.Pass(33);
  }
  desktop_.screens = {{L"1", L"A"}, {L"2", L"B"}};
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
}

TEST_F(SameMonitorCapturerTest, FollowsTheMonitorToAnotherName) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
  EXPECT_EQ(desktop_.capturers, 2);
}

TEST_F(SameMonitorCapturerTest, NewModeOfTheSameMonitorGoesOn) {
  Share({{L"1", L"AB"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  // One of two duplicated monitors is unplugged, then a third joins.
  desktop_.screens = {{L"1", L"B"}};
  EXPECT_EQ(Capture(), 'B');
  desktop_.screens = {{L"1", L"BC"}};
  EXPECT_EQ(Capture(), 'B');
  EXPECT_EQ(desktop_.capturers, 1);
}

TEST_F(SameMonitorCapturerTest, FailedQueryDoesNotPause) {
  for (const bool has_ids : {true, false}) {
    SCOPED_TRACE(has_ids);
    desktop_ = {.has_ids = has_ids};
    Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
    EXPECT_EQ(Capture(), 'A');
    desktop_.readable = false;
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
  }
}

TEST_F(SameMonitorCapturerTest, DeviceIdStandsInForAMissingPath) {
  for (const bool readable : {true, false}) {
    SCOPED_TRACE(readable);
    desktop_ = {.readable = readable, .has_paths = false};
    Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
    EXPECT_EQ(Capture(), 'A');
    desktop_.screens[0].mode = L"resized";
    EXPECT_EQ(Capture(), 'A');
    desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
    EXPECT_EQ(Capture(), kPaused);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
  }
}

TEST_F(SameMonitorCapturerTest, PathUnreadableAtFirstIsLearned) {
  desktop_.readable = false;
  desktop_.has_ids = false;
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.readable = true;
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
}

TEST_F(SameMonitorCapturerTest, OnlyScreenWithoutIdentityGoesOnAtAChange) {
  desktop_.readable = false;
  desktop_.has_ids = false;
  Share({{L"1", L"A"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens[0].mode = L"resized";
  EXPECT_EQ(Capture(), 'A');
  EXPECT_EQ(desktop_.capturers, 1);
}

TEST_F(SameMonitorCapturerTest, OneOfSeveralWithoutIdentityPausesAtAChange) {
  desktop_.readable = false;
  desktop_.has_ids = false;
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}};
  EXPECT_EQ(Capture(), kPaused);
  clock_.Pass(500);
  EXPECT_EQ(Capture(), kPaused);
  // As it was when it was chosen.
  desktop_.screens = {{L"1", L"A"}, {L"2", L"B"}};
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
}

TEST_F(SameMonitorCapturerTest, SameNameKeepsTheCapturer) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  desktop_.screens = {{L"1", L"A"}, {L"2", L"B"}};
  desktop_.dxgi_ready = false;
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
  desktop_.dxgi_ready = true;
  EXPECT_EQ(Capture(), 'A');
  EXPECT_TRUE(from_dxgi_);
  EXPECT_EQ(desktop_.capturers, 1);
}

TEST_F(SameMonitorCapturerTest, NewCapturerTriesDxgiAgain) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  desktop_.dxgi_ready = false;
  for (int i = 0; i < 5; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
    EXPECT_FALSE(from_dxgi_);
  }
  desktop_.dxgi_ready = true;
  clock_.Pass(1000);
  EXPECT_EQ(Capture(), 'A');
  EXPECT_TRUE(from_dxgi_);
  const int capturers = desktop_.capturers;
  for (int i = 0; i < 20; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(1000);
    EXPECT_EQ(Capture(), 'A');
  }
  EXPECT_EQ(desktop_.capturers, capturers);
}

TEST_F(SameMonitorCapturerTest, StopsTryingWhenDxgiStaysAway) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  desktop_.dxgi_ready = false;
  for (int i = 0; i < 100; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
  }
  EXPECT_LE(desktop_.capturers, 7);
}

TEST_F(SameMonitorCapturerTest, MonitorBackUnderItsNameGetsDxgiAgain) {
  Share({{L"1", L"A"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens.clear();
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), kPaused);
  }
  desktop_.screens = {{L"1", L"A"}};
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
  }
  EXPECT_TRUE(from_dxgi_);
}

TEST_F(SameMonitorCapturerTest, ShortDxgiFailureKeepsTheCapturer) {
  Share({{L"1", L"A"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.dxgi_ready = false;
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
  }
  desktop_.dxgi_ready = true;
  EXPECT_EQ(Capture(), 'A');
  EXPECT_TRUE(from_dxgi_);
  EXPECT_EQ(desktop_.capturers, 1);
}

TEST_F(SameMonitorCapturerTest, FailedSelectionStaysPaused) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  desktop_.select_works = false;
  for (int i = 0; i < 5; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), kPaused);
  }
  desktop_.select_works = true;
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
}

TEST_F(SameMonitorCapturerTest, WholeDesktopHasNoMonitorToKeep) {
  Share({{L"1", L"A"}}, webrtc::kFullDesktopScreenId);
  desktop_.screens = {{L"1", L"B"}};
  EXPECT_EQ(Capture(), 'B');
}

}  // namespace
