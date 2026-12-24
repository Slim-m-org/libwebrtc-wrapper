// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/same_monitor_capturer.h"

#include <algorithm>
#include <cstdint>
#include <map>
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
  std::wstring mode = L"1920x1080 at 0,0";
};

// As in webrtc's patched DxgiDuplicatorController.
struct Missing {
  int64_t look_at_ms;
  int64_t wait_ms = 3000;
};

struct Desktop {
  std::vector<Screen> screens;
  // Whether Windows tells the paths, and the device ids.
  bool readable = true;
  bool has_paths = true;
  bool has_ids = true;
  int reads = 0;
  bool select_works = true;
  // A screen that Windows lists but does not use now.
  std::wstring inactive = L"";

  // The monitors that DXGI cannot duplicate now.
  std::wstring without_dxgi = L"";
  // What webrtc's DXGI controller, one for all capturers, found when it last
  // looked, and when it looks next for each name it does not have.
  std::optional<std::vector<Screen>> loaded = std::nullopt;
  std::map<std::wstring, Missing> missing = {};
  int reloads = 0;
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
  std::vector<std::wstring> ScreenNames() const override {
    std::vector<std::wstring> names;
    for (const Screen& screen : desktop_->screens) {
      if (screen.name != desktop_->inactive) {
        names.push_back(screen.name);
      }
    }
    return names;
  }
  std::wstring StateOf(const std::wstring& name) const override {
    const std::optional<int> index = IndexOf(name);
    if (!index) {
      return std::wstring();
    }
    std::wstring state = desktop_->screens[*index].mode;
    for (const std::wstring& id : DeviceIdsOf(name)) {
      state += id;
    }
    return state;
  }

 private:
  Desktop* const desktop_;
};

// Both capture by name, whatever monitor is behind it.
class FakeCapturer : public webrtc::DesktopCapturer {
 public:
  explicit FakeCapturer(Desktop* desktop) : desktop_(desktop) {}

  void Start(Callback* callback) override { callback_ = callback; }

 protected:
  void Send(wchar_t monitor, uint32_t capturer_id) {
    auto frame =
        std::make_unique<webrtc::BasicDesktopFrame>(webrtc::DesktopSize(1, 1));
    frame->data()[0] = static_cast<uint8_t>(monitor);
    frame->set_capturer_id(capturer_id);
    callback_->OnCaptureResult(Result::SUCCESS, std::move(frame));
  }
  void Fail() { callback_->OnCaptureResult(Result::ERROR_TEMPORARY, nullptr); }

  bool Select(SourceId id) {
    if (id >= static_cast<SourceId>(desktop_->screens.size())) {
      return false;
    }
    name_ = desktop_->screens[id < 0 ? 0 : id].name;
    return true;
  }

  // The first monitor called |name_| in |screens|, or 0.
  wchar_t Find(const std::vector<Screen>& screens) const {
    for (const Screen& screen : screens) {
      if (screen.name == name_ && !screen.monitors.empty()) {
        return screen.monitors[0];
      }
    }
    return 0;
  }

  const std::wstring& name() const { return name_; }

  Desktop* const desktop_;

 private:
  Callback* callback_ = nullptr;
  std::wstring name_;
};

class FakeGdi : public FakeCapturer {
 public:
  using FakeCapturer::FakeCapturer;

  bool SelectSource(SourceId id) override {
    return desktop_->select_works && Select(id);
  }
  void CaptureFrame() override {
    const wchar_t monitor = Find(desktop_->screens);
    monitor ? Send(monitor, webrtc::DesktopCapturerId::kScreenCapturerWinGdi)
            : Fail();
  }
};

// As the patched ScreenCapturerWinDirectx and its controller. Goes on with a
// monitor under its old name until the controller looks again.
class FakeDxgi : public FakeCapturer {
 public:
  using FakeCapturer::FakeCapturer;

  bool SelectSource(SourceId id) override {
    return Select(id) && name() != desktop_->inactive;
  }
  void CaptureFrame() override {
    if (!desktop_->loaded) {
      Load();
    }
    const wchar_t monitor = Find(*desktop_->loaded);
    if (monitor) {
      desktop_->missing.erase(name());
    }
    if (monitor && IsAvailable(monitor)) {
      Send(monitor, webrtc::DesktopCapturerId::kScreenCapturerWinDirectx);
      return;
    }
    const int64_t now = webrtc::TimeMillis();
    if (monitor) {
      desktop_->loaded.reset();
    } else if (Missing& missing =
                   desktop_->missing.try_emplace(name(), Missing{now})
                       .first->second;
               now >= missing.look_at_ms) {
      missing.look_at_ms = now + missing.wait_ms;
      missing.wait_ms = std::min<int64_t>(2 * missing.wait_ms, 60000);
      desktop_->loaded.reset();
    }
    Fail();
  }

 private:
  bool IsAvailable(wchar_t monitor) const {
    for (const Screen& screen : desktop_->screens) {
      if (screen.monitors.find(monitor) != std::wstring::npos) {
        return desktop_->without_dxgi.find(monitor) == std::wstring::npos;
      }
    }
    return false;
  }
  void Load() {
    desktop_->loaded.emplace();
    for (const Screen& screen : desktop_->screens) {
      if (!screen.monitors.empty() && IsAvailable(screen.monitors[0])) {
        desktop_->loaded->push_back(screen);
      }
    }
  }
};

class SameMonitorCapturerTest : public ::testing::Test,
                                public webrtc::DesktopCapturer::Callback {
 protected:
  void Share(std::vector<Screen> screens, int index) {
    desktop_.screens = std::move(screens);
    capturer_ = std::make_unique<SameMonitorCapturer>(
        std::make_unique<webrtc::FallbackDesktopCapturerWrapper>(
            std::make_unique<FakeDxgi>(&desktop_),
            std::make_unique<FakeGdi>(&desktop_)),
        std::make_unique<FakeMonitors>(&desktop_), [this] {
          desktop_.loaded.reset();
          desktop_.missing.clear();
          ++desktop_.reloads;
        });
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
}

TEST_F(SameMonitorCapturerTest, NewModeOfTheSameMonitorGoesOn) {
  Share({{L"1", L"AB"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  // One of two duplicated monitors is unplugged, then a third joins.
  desktop_.screens = {{L"1", L"B"}};
  EXPECT_EQ(Capture(), 'B');
  desktop_.screens = {{L"1", L"BC"}};
  EXPECT_EQ(Capture(), 'B');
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
  Share({{L"1", L"A"}, {L"2", L"B", L"1280x1024 at 1920,0"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.readable = true;
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B", L"1280x1024 at 0,0"}, {L"2", L"A"}};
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
}

TEST_F(SameMonitorCapturerTest, OnlyScreenWithoutIdentityIsFollowed) {
  desktop_.readable = false;
  desktop_.has_ids = false;
  Share({{L"1", L"A"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
  }
  EXPECT_EQ(desktop_.reloads, 1);
}

TEST_F(SameMonitorCapturerTest, SecondScreenIsNotFollowedWhenTheOnlyOneGoes) {
  desktop_.readable = false;
  desktop_.has_ids = false;
  Share({{L"1", L"A"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"A"}, {L"2", L"B"}};
  EXPECT_EQ(Capture(), kPaused);
  desktop_.screens = {{L"2", L"B"}};
  for (int i = 0; i < 10; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), kPaused);
  }
  desktop_.screens = {{L"1", L"A"}};
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
}

TEST_F(SameMonitorCapturerTest, ScreenInactiveForAMomentKeepsDxgi) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"1", L"B"}, {L"2", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  desktop_.screens = {{L"1", L"A"}, {L"2", L"B"}};
  desktop_.inactive = L"1";
  clock_.Pass(500);
  EXPECT_EQ(Capture(), kPaused);
  desktop_.inactive = L"";
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
  EXPECT_TRUE(from_dxgi_);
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

TEST_F(SameMonitorCapturerTest, TakenOverScreenWithoutIdentityPauses) {
  desktop_.readable = false;
  desktop_.has_ids = false;
  Share({{L"1", L"A"}, {L"2", L"B", L"1920x1080 at 1920,0"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  // The second screen gets the name, the place and the size of the first.
  desktop_.screens = {{L"1", L"B"}};
  for (int i = 0; i < 5; ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(Capture(), kPaused);
    clock_.Pass(500);
  }
}

TEST_F(SameMonitorCapturerTest, FollowsTheMonitorWhenItsNameEnds) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  desktop_.screens = {{L"2", L"B"}, {L"3", L"A"}};
  EXPECT_EQ(Capture(), kPaused);
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
  EXPECT_TRUE(from_dxgi_);
}

TEST_F(SameMonitorCapturerTest, NewNameGetsDxgiOnceItIsReady) {
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  EXPECT_EQ(Capture(), 'A');
  EXPECT_TRUE(from_dxgi_);
  desktop_.screens = {{L"1", L"B"}, {L"3", L"A"}};
  desktop_.without_dxgi = L"A";
  EXPECT_EQ(Capture(), kPaused);
  for (int i = 0; i < 400; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
    EXPECT_FALSE(from_dxgi_);
  }
  desktop_.without_dxgi = L"";
  // It looks once a minute by now.
  for (int i = 0; i < 122; ++i) {
    SCOPED_TRACE(i);
    clock_.Pass(500);
    EXPECT_EQ(Capture(), 'A');
  }
  EXPECT_TRUE(from_dxgi_);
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
  clock_.Pass(500);
  EXPECT_EQ(Capture(), 'A');
  EXPECT_TRUE(from_dxgi_);
}

TEST_F(SameMonitorCapturerTest, MonitorWithoutDxgiStaysOnGdi) {
  desktop_.without_dxgi = L"A";
  Share({{L"1", L"A"}, {L"2", L"B"}}, 0);
  for (int i = 0; i < 100; ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(Capture(), 'A');
    EXPECT_FALSE(from_dxgi_);
    clock_.Pass(500);
  }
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
