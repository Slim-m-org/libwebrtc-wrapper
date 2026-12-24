// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

// Drives webrtc's own capturer, as patched by
// patches/hdr_screen_capture.patch, with made up monitors.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libwebrtc/src/win/hdr/hdr_display.h"
#include "libwebrtc/test/fake_dxgi_monitor.h"
#include "modules/desktop_capture/desktop_capture_options.h"
#include "modules/desktop_capture/desktop_capturer.h"
#include "modules/desktop_capture/desktop_frame.h"
#include "modules/desktop_capture/shared_desktop_frame.h"
#include "modules/desktop_capture/win/d3d_device.h"
#include "modules/desktop_capture/win/dxgi_context.h"
#include "modules/desktop_capture/win/dxgi_duplicator_controller.h"
#include "modules/desktop_capture/win/dxgi_output_duplicator.h"
#include "modules/desktop_capture/win/screen_capturer_win_directx.h"
#include "modules/desktop_capture/win/screen_capture_utils.h"
#include "rtc_base/system_time.h"
#include "rtc_base/time_utils.h"
#include "src/monitor_list.h"
#include "src/same_monitor_capturer.h"
#include "test/gtest.h"

namespace {

using fake_dxgi::FakeAdapter;
using fake_dxgi::FakeOutput;
using fake_dxgi::kHeight;
using fake_dxgi::kWidth;
using fake_dxgi::Monitor;
using libwebrtc_capture::SdrWhiteLevel;
using Microsoft::WRL::ComPtr;

// Failures count at most once in this time.
constexpr int kFailureIntervalMs = 1050;

// After this long in 8 bits scRGB gets another chance, the first time.
constexpr int kHdrRetryMs = 61000;

// The time webrtc sees, which a test can move on.
class TestClock : public webrtc::ClockInterface {
 public:
  TestClock() { webrtc::SetClockForTesting(this); }
  ~TestClock() override { webrtc::SetClockForTesting(nullptr); }
  int64_t TimeNanos() const override {
    return webrtc::SystemTimeNanos() + passed_ms_ * 1000000;
  }
  void Pass(int ms) { passed_ms_ += ms; }

 private:
  int64_t passed_ms_ = 0;
};

// The blue of one pixel in the first line.
int BlueAt(const webrtc::DesktopFrame& frame, int x) {
  return frame.data()[x * webrtc::DesktopFrame::kBytesPerPixel];
}

std::unique_ptr<webrtc::SharedDesktopFrame> NewFrame() {
  return webrtc::SharedDesktopFrame::Wrap(
      std::make_unique<webrtc::BasicDesktopFrame>(
          webrtc::DesktopSize(kWidth, kHeight)));
}

class HdrScreenCaptureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    devices_ = webrtc::D3dDevice::EnumDevices();
    ASSERT_FALSE(devices_.empty());
    frame_ = NewFrame();
    SdrWhiteLevel::SetForTesting(200.0f);
    // The patch remembers failures by name, which must not cross tests.
    const std::string test =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    monitor_.name = std::wstring(test.begin(), test.end()).substr(0, 31);
  }
  void TearDown() override { SdrWhiteLevel::SetForTesting(std::nullopt); }

  void Start() {
    duplicator_.reset();
    context_ = {};
    output_.Attach(new FakeOutput(&monitor_));
    duplicator_ = std::make_unique<webrtc::DxgiOutputDuplicator>(
        devices_[0], output_, fake_dxgi::DescribeMonitor(monitor_));
    ASSERT_TRUE(duplicator_->Initialize());
    duplicator_->Setup(&context_);
  }

  bool Capture() { return CaptureTo(&context_, frame_.get()); }

  // Lets scRGB capture wait for a first frame in vain until it is given up.
  void WaitInVain() {
    for (int failure = 1; failure <= 3; ++failure) {
      Start();
      EXPECT_TRUE(Capture()) << failure;
      clock_.Pass(410);
      EXPECT_FALSE(Capture()) << failure;
      clock_.Pass(kFailureIntervalMs);
    }
  }

  bool CaptureTo(webrtc::DxgiOutputContext* context,
                 webrtc::SharedDesktopFrame* frame) {
    return duplicator_->Duplicate(context, webrtc::DesktopVector(), frame);
  }

  int BlueAt(int x) const { return ::BlueAt(*frame_, x); }

  TestClock clock_;
  Monitor monitor_;
  std::vector<webrtc::D3dDevice> devices_;
  ComPtr<IDXGIOutput1> output_;
  webrtc::DxgiOutputContext context_;
  std::unique_ptr<webrtc::DxgiOutputDuplicator> duplicator_;
  std::unique_ptr<webrtc::SharedDesktopFrame> frame_;
};

TEST_F(HdrScreenCaptureTest, SdrIsAsBefore) {
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 0);
  EXPECT_EQ(BlueAt(0), 255);
  EXPECT_EQ(BlueAt(1), 10);
}

TEST_F(HdrScreenCaptureTest, HdrShowsOrdinaryColours) {
  monitor_.hdr = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  EXPECT_EQ(monitor_.eight_bit_requests, 0);
  EXPECT_EQ(BlueAt(0), 255);
  EXPECT_NEAR(BlueAt(1), 149, 1);
}

TEST_F(HdrScreenCaptureTest, SdrComposedInScRgb) {
  monitor_.sdr_in_scrgb = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  EXPECT_EQ(monitor_.live, 1);
  // 1.0 is white here whatever the SDR white level says.
  EXPECT_NEAR(BlueAt(1), 225, 1);
}

TEST_F(HdrScreenCaptureTest, RefusedScRgbIsEightBit) {
  monitor_.hdr = true;
  monitor_.refuse_scrgb = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  EXPECT_EQ(monitor_.live, 1);
  EXPECT_EQ(BlueAt(1), 10);
}

TEST_F(HdrScreenCaptureTest, WrongScRgbSizeIsEightBit) {
  monitor_.hdr = true;
  monitor_.wrong_scrgb_size = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.live, 1);
  EXPECT_EQ(BlueAt(1), 10);
}

TEST_F(HdrScreenCaptureTest, SdrAppInFullScreen) {
  monitor_.hdr = true;
  monitor_.sdr_app_full_screen = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  EXPECT_EQ(BlueAt(1), 10);
}

TEST_F(HdrScreenCaptureTest, FailuresEndInEightBit) {
  monitor_.hdr = true;
  monitor_.unreadable_scrgb = true;
  for (int failure = 1; failure <= 3; ++failure) {
    Start();
    EXPECT_FALSE(Capture()) << failure;
    // Several at once are one failure, so only the third round ends in 8 bits.
    Start();
    EXPECT_EQ(Capture(), failure == 3) << failure;
    if (failure == 2) {
      // An 8 bit image in between proves nothing about HDR.
      monitor_.sdr_app_full_screen = true;
      Start();
      EXPECT_TRUE(Capture());
      monitor_.sdr_app_full_screen = false;
    }
    clock_.Pass(kFailureIntervalMs);
  }
  monitor_.scrgb_requests = 0;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 0);
  EXPECT_EQ(BlueAt(1), 10);

  // Another monitor has its own count.
  duplicator_.reset();
  monitor_.name = L"FailuresOfAnother";
  monitor_.unreadable_scrgb = false;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_NEAR(BlueAt(1), 149, 1);
}

TEST_F(HdrScreenCaptureTest, SilenceEndsInEightBit) {
  monitor_.hdr = true;
  monitor_.silent_scrgb = true;
  ASSERT_NO_FATAL_FAILURE(WaitInVain());
  // It stays that way when the capture starts anew.
  for (int i = 0; i < 2; ++i) {
    Start();
    ASSERT_TRUE(Capture());
    EXPECT_EQ(BlueAt(1), 10);
  }
}

TEST_F(HdrScreenCaptureTest, SleepIsNoFailure) {
  monitor_.hdr = true;
  monitor_.asleep = true;
  ASSERT_NO_FATAL_FAILURE(WaitInVain());
  monitor_.scrgb_requests = 0;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 0);
  monitor_.asleep = false;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_NEAR(BlueAt(1), 149, 1);
}

TEST_F(HdrScreenCaptureTest, WakeInEightBitHeals) {
  monitor_.hdr = true;
  monitor_.asleep = true;
  ASSERT_NO_FATAL_FAILURE(WaitInVain());
  Start();
  ASSERT_TRUE(Capture());
  monitor_.asleep = false;
  ASSERT_TRUE(Capture());
  EXPECT_EQ(BlueAt(1), 10);
  clock_.Pass(kHdrRetryMs);
  ASSERT_TRUE(Capture());
  EXPECT_NEAR(BlueAt(1), 149, 1);
  EXPECT_EQ(monitor_.live, 1);
}

TEST_F(HdrScreenCaptureTest, HdrRetriesGetRarer) {
  monitor_.hdr = true;
  monitor_.silent_scrgb = true;
  ASSERT_NO_FATAL_FAILURE(WaitInVain());
  Start();
  ASSERT_TRUE(Capture());
  monitor_.scrgb_requests = 0;

  clock_.Pass(kHdrRetryMs);
  EXPECT_TRUE(Capture());
  clock_.Pass(410);
  // One failure is enough this time.
  EXPECT_FALSE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(BlueAt(1), 10);

  clock_.Pass(kHdrRetryMs);
  EXPECT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  clock_.Pass(kHdrRetryMs);
  EXPECT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 2);
}

TEST_F(HdrScreenCaptureTest, LossesInEightBitProveNothing) {
  monitor_.hdr = true;
  monitor_.lost = true;
  for (int failure = 1; failure <= 4; ++failure) {
    Start();
    EXPECT_FALSE(Capture()) << failure;
    clock_.Pass(kFailureIntervalMs);
  }
  // The fourth attempt was in 8 bits.
  EXPECT_EQ(monitor_.scrgb_requests, 3);
  monitor_.lost = false;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_NEAR(BlueAt(1), 149, 1);
}

TEST_F(HdrScreenCaptureTest, StillnessIsNoFailure) {
  monitor_.hdr = true;
  // Nobody asked these for a frame.
  for (int i = 0; i < 4; ++i) {
    Start();
  }
  monitor_.scrgb_requests = 0;
  Start();
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(Capture());
    clock_.Pass(300);
  }
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  EXPECT_NEAR(BlueAt(1), 149, 1);
}

TEST_F(HdrScreenCaptureTest, MovedSliderRedraws) {
  monitor_.hdr = true;
  Start();
  // As a second share of the same monitor.
  webrtc::DxgiOutputContext other_context;
  const std::unique_ptr<webrtc::SharedDesktopFrame> other_frame = NewFrame();
  duplicator_->Setup(&other_context);
  ASSERT_TRUE(Capture());
  ASSERT_TRUE(CaptureTo(&other_context, other_frame.get()));
  EXPECT_NEAR(BlueAt(1), 149, 1);
  EXPECT_NEAR(::BlueAt(*other_frame, 1), 149, 1);

  SdrWhiteLevel::SetForTesting(400.0f);
  clock_.Pass(600);
  ASSERT_TRUE(Capture());
  ASSERT_TRUE(CaptureTo(&other_context, other_frame.get()));
  EXPECT_EQ(monitor_.scrgb_requests, 2);
  EXPECT_EQ(monitor_.live, 1);
  EXPECT_NEAR(BlueAt(0), 188, 1);
  EXPECT_NEAR(BlueAt(1), 108, 1);
  EXPECT_NEAR(::BlueAt(*other_frame, 1), 108, 1);
  duplicator_->Unregister(&other_context);
}

TEST_F(HdrScreenCaptureTest, PortraitMonitor) {
  monitor_.hdr = true;
  monitor_.portrait = true;
  Start();
  ASSERT_TRUE(Capture());
  // The first pixel of the image is the top right one of the desktop.
  EXPECT_EQ(BlueAt(kWidth - 1), 255);
  EXPECT_NEAR(BlueAt(0), 149, 1);
}

// The colour of the last captured monitor, or the error as a negative number.
struct Colour : public webrtc::DesktopCapturer::Callback {
  void OnCaptureResult(webrtc::DesktopCapturer::Result result,
                       std::unique_ptr<webrtc::DesktopFrame> frame) override {
    value = frame ? BlueAt(*frame, 1) : -static_cast<int>(result);
  }
  int value = 0;
};

// One share of a screen, as an app makes it.
class Share {
 public:
  Share()
      : capturer_(webrtc::DesktopCaptureOptions::CreateDefault()) {
    capturer_.Start(&colour_);
  }

  bool Select(size_t index) {
    webrtc::DesktopCapturer::SourceList sources;
    return capturer_.GetSourceList(&sources) && index < sources.size() &&
           capturer_.SelectSource(sources[index].id);
  }

  bool SelectId(webrtc::DesktopCapturer::SourceId id) {
    return capturer_.SelectSource(id);
  }

  int Capture() {
    colour_.value = 0;
    capturer_.CaptureFrame();
    return colour_.value;
  }

 private:
  Colour colour_;
  webrtc::ScreenCapturerWinDirectx capturer_;
};

constexpr int kTemporaryError =
    -static_cast<int>(webrtc::DesktopCapturer::Result::ERROR_TEMPORARY);

class HdrTwoMonitorsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    devices_ = webrtc::D3dDevice::EnumDevices();
    ASSERT_FALSE(devices_.empty());
    left_.name = L"HdrTestLeft";
    left_.moving = true;
    right_.name = L"HdrTestRight";
    right_.moving = true;
    right_.left = kWidth;
    right_.blue = 40;
    ComPtr<IDXGIAdapter> adapter;
    adapter.Attach(new FakeAdapter({&left_, &right_}));
    webrtc::D3dDevice::SetAdapterForTesting(devices_[0], adapter);
  }
  void TearDown() override {
    if (!devices_.empty()) {
      webrtc::D3dDevice::SetAdapterForTesting(devices_[0], nullptr);
    }
  }

  std::vector<webrtc::D3dDevice> devices_;
  TestClock clock_;
  Monitor left_;
  Monitor right_;
};

TEST_F(HdrTwoMonitorsTest, LostMonitorIsNeverReplacedByTheOther) {
  Share left;
  Share right;
  ASSERT_TRUE(left.Select(0));
  ASSERT_TRUE(right.Select(1));
  EXPECT_EQ(left.Capture(), 10);
  EXPECT_EQ(right.Capture(), 40);

  left_.lost = true;
  left_.refuse_all = true;
  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(left.Capture(), kTemporaryError);
    EXPECT_EQ(right.Capture(), 40);
  }

  left_.lost = false;
  left_.refuse_all = false;
  clock_.Pass(3100);
  // The first one makes the controller look again.
  EXPECT_EQ(left.Capture(), kTemporaryError);
  EXPECT_EQ(left.Capture(), 10);
  EXPECT_EQ(right.Capture(), 40);
}

// A screen that Windows itself lists.
struct WindowsScreen {
  webrtc::DesktopCapturer::SourceId id;
  std::wstring name;
};

std::optional<WindowsScreen> FirstWindowsScreen() {
  webrtc::DesktopCapturer::SourceList screens;
  std::vector<std::string> names;
  if (!webrtc::GetScreenList(&screens, &names) || screens.empty()) {
    return std::nullopt;
  }
  return WindowsScreen{screens[0].id,
                       std::wstring(names[0].begin(), names[0].end())};
}

TEST_F(HdrTwoMonitorsTest, NeverDuplicatedScreenRarelyDisturbsTheOthers) {
  const std::optional<WindowsScreen> screen = FirstWindowsScreen();
  if (!screen) {
    GTEST_SKIP() << "This Windows has no screen.";
  }
  left_.name = screen->name;
  left_.refuse_all = true;
  Share left;
  Share right;
  ASSERT_TRUE(right.Select(0));
  EXPECT_EQ(right.Capture(), 40);
  ASSERT_TRUE(left.SelectId(screen->id));
  int interruptions = 0;
  for (int second = 0; second < 600; ++second) {
    SCOPED_TRACE(second);
    const int before = right_.eight_bit_requests;
    EXPECT_EQ(left.Capture(), kTemporaryError);
    EXPECT_EQ(right.Capture(), 40);
    interruptions += right_.eight_bit_requests > before ? 1 : 0;
    clock_.Pass(1000);
  }
  // At 0, 3, 9, 21, 45 and 93 seconds, then once a minute.
  EXPECT_EQ(interruptions, 14);
}

TEST_F(HdrTwoMonitorsTest, ScreenIsSelectedBeforeItCanBeDuplicated) {
  const std::optional<WindowsScreen> screen = FirstWindowsScreen();
  if (!screen) {
    GTEST_SKIP() << "This Windows has no screen.";
  }
  left_.name = screen->name;
  left_.refuse_all = true;
  Share right;
  ASSERT_TRUE(right.Select(0));
  EXPECT_EQ(right.Capture(), 40);
  Share left;
  ASSERT_TRUE(left.SelectId(screen->id));
  EXPECT_EQ(left.Capture(), kTemporaryError);

  left_.refuse_all = false;
  int colour = 0;
  for (int second = 0; second < 5 && colour != 10; ++second) {
    clock_.Pass(1000);
    colour = left.Capture();
    EXPECT_EQ(right.Capture(), 40) << second;
  }
  EXPECT_EQ(colour, 10);
}

// The made up monitors as Windows would list them.
class FakeMonitorList : public libwebrtc_capture::MonitorList {
 public:
  FakeMonitorList(std::vector<const Monitor*> monitors, int first_id)
      : monitors_(std::move(monitors)), first_id_(first_id) {}

  std::wstring NameOf(int index) const override {
    return monitors_[index - first_id_]->name;
  }
  std::optional<int> IndexOf(const std::wstring& name) const override {
    for (size_t i = 0; i < monitors_.size(); ++i) {
      if (monitors_[i]->name == name) {
        return first_id_ + static_cast<int>(i);
      }
    }
    return std::nullopt;
  }
  std::optional<std::vector<libwebrtc_capture::ActiveMonitor>> Active()
      const override {
    std::vector<libwebrtc_capture::ActiveMonitor> result;
    for (const Monitor* monitor : monitors_) {
      result.push_back({monitor->name, std::to_wstring(monitor->blue)});
    }
    return result;
  }
  std::vector<std::wstring> DeviceIdsOf(const std::wstring&) const override {
    return {};
  }
  std::vector<std::wstring> ScreenNames() const override {
    std::vector<std::wstring> names;
    for (const Monitor* monitor : monitors_) {
      names.push_back(monitor->name);
    }
    return names;
  }
  std::wstring StateOf(const std::wstring& name) const override {
    const std::optional<int> index = IndexOf(name);
    return index ? std::to_wstring(monitors_[*index - first_id_]->blue)
                 : std::wstring();
  }

 private:
  const std::vector<const Monitor*> monitors_;
  const int first_id_;
};

TEST_F(HdrTwoMonitorsTest, SwappedNamesDoNotSwapTheShare) {
  Colour colour;
  webrtc::DesktopCapturer::SourceList sources;
  {
    webrtc::ScreenCapturerWinDirectx lister(
        webrtc::DesktopCaptureOptions::CreateDefault());
    ASSERT_TRUE(lister.GetSourceList(&sources));
  }
  ASSERT_EQ(sources.size(), 2u);
  libwebrtc::SameMonitorCapturer share(
      std::make_unique<webrtc::ScreenCapturerWinDirectx>(
          webrtc::DesktopCaptureOptions::CreateDefault()),
      std::make_unique<FakeMonitorList>(
          std::vector<const Monitor*>{&left_, &right_},
          static_cast<int>(sources[0].id)),
      [] { webrtc::DxgiDuplicatorController::Instance()->Reload(); });
  ASSERT_TRUE(share.SelectSource(sources[0].id));
  share.Start(&colour);
  share.CaptureFrame();
  EXPECT_EQ(colour.value, 10);

  std::swap(left_.name, right_.name);
  left_.lost = true;
  share.CaptureFrame();
  left_.lost = false;
  for (int i = 0; i < 10; ++i) {
    share.CaptureFrame();
    EXPECT_NE(colour.value, 40);
    clock_.Pass(100);
  }
  EXPECT_EQ(colour.value, 10);
}

TEST_F(HdrTwoMonitorsTest, HdrBesideSdr) {
  left_.hdr = true;
  SdrWhiteLevel::SetForTesting(200.0f);
  Share left;
  Share right;
  ASSERT_TRUE(left.Select(0));
  ASSERT_TRUE(right.Select(1));
  EXPECT_NEAR(left.Capture(), 149, 1);
  EXPECT_EQ(right.Capture(), 40);
  SdrWhiteLevel::SetForTesting(std::nullopt);
}

}  // namespace
