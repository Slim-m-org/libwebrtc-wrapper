// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

// Drives webrtc's own DxgiOutputDuplicator, as patched by
// patches/hdr_screen_capture.patch, with a made up monitor.

#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "modules/desktop_capture/desktop_frame.h"
#include "modules/desktop_capture/shared_desktop_frame.h"
#include "modules/desktop_capture/win/d3d_device.h"
#include "modules/desktop_capture/win/dxgi_context.h"
#include "modules/desktop_capture/win/dxgi_output_duplicator.h"
#include "test/gtest.h"

namespace {

using Microsoft::WRL::ComPtr;

constexpr int kWidth = 64;
constexpr int kHeight = 32;

// What the made up monitor does, and what was asked of it.
struct Monitor {
  bool hdr = false;
  bool refuse_scrgb = false;
  bool unreadable_scrgb = false;
  bool sdr_app_full_screen = false;
  int live = 0;
  int scrgb_requests = 0;
};

// Reference counting and the methods no capturer calls, for the two fakes.
template <typename Interface>
class FakeDxgiObject : public Interface {
 public:
  virtual ~FakeDxgiObject() = default;
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --references_;
    if (left == 0) {
      delete this;
    }
    return left;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT,
                                           const void*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,
                                                    const IUnknown*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override {
    return E_NOTIMPL;
  }

 private:
  ULONG references_ = 1;
};

class FakeDuplication : public FakeDxgiObject<IDXGIOutputDuplication> {
 public:
  FakeDuplication(Monitor* monitor, IUnknown* device, bool scrgb)
      : monitor_(monitor), scrgb_(scrgb) {
    ++monitor_->live;
    device->QueryInterface(IID_PPV_ARGS(&device_));
  }
  ~FakeDuplication() override { --monitor_->live; }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
    *out = nullptr;
    return E_NOINTERFACE;
  }
  void STDMETHODCALLTYPE GetDesc(DXGI_OUTDUPL_DESC* desc) override {
    *desc = {};
    desc->ModeDesc.Width = kWidth;
    desc->ModeDesc.Height = kHeight;
    // Windows names the format of the desktop here, not of the images.
    desc->ModeDesc.Format = monitor_->hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                          : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc->Rotation = DXGI_MODE_ROTATION_IDENTITY;
  }
  HRESULT STDMETHODCALLTYPE AcquireNextFrame(UINT,
                                             DXGI_OUTDUPL_FRAME_INFO* info,
                                             IDXGIResource** out) override {
    if (sent_) {
      return DXGI_ERROR_WAIT_TIMEOUT;
    }
    sent_ = true;
    *info = {};
    info->AccumulatedFrames = 1;
    const bool float_image = scrgb_ && !monitor_->sdr_app_full_screen;
    // Half floats: 0x4100 is 2.5, ordinary white at 200 nits, 0x3A06 is 0.753.
    std::vector<uint16_t> light;
    std::vector<uint8_t> bytes;
    for (int i = 0; i < kWidth * kHeight; ++i) {
      if (i % 2) {
        light.insert(light.end(), {0x4100, 0x4100, 0x4100, 0x3C00});
      } else {
        light.insert(light.end(), {0x3A06, 0x3A06, 0x3A06, 0x3C00});
      }
      bytes.insert(bytes.end(), {10, 20, 30, 255});
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = kWidth;
    desc.Height = kHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = float_image ? DXGI_FORMAT_R16G16B16A16_FLOAT
                              : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = float_image && monitor_->unreadable_scrgb
                         ? D3D11_BIND_RENDER_TARGET
                         : D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data = {
        float_image ? static_cast<const void*>(light.data()) : bytes.data(),
        static_cast<UINT>(kWidth * (float_image ? 8 : 4)), 0};
    ComPtr<ID3D11Texture2D> texture;
    device_->CreateTexture2D(&desc, &data, &texture);
    return texture->QueryInterface(IID_PPV_ARGS(out));
  }
  HRESULT STDMETHODCALLTYPE GetFrameDirtyRects(UINT, RECT*,
                                               UINT* size) override {
    *size = 0;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetFrameMoveRects(UINT, DXGI_OUTDUPL_MOVE_RECT*,
                                              UINT* size) override {
    *size = 0;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetFramePointerShape(
      UINT, void*, UINT*, DXGI_OUTDUPL_POINTER_SHAPE_INFO*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE MapDesktopSurface(DXGI_MAPPED_RECT*) override {
    return DXGI_ERROR_UNSUPPORTED;
  }
  HRESULT STDMETHODCALLTYPE UnMapDesktopSurface() override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE ReleaseFrame() override { return S_OK; }

 private:
  Monitor* const monitor_;
  const bool scrgb_;
  bool sent_ = false;
  ComPtr<ID3D11Device> device_;
};

class FakeOutput : public FakeDxgiObject<IDXGIOutput6> {
 public:
  explicit FakeOutput(Monitor* monitor) : monitor_(monitor) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
    AddRef();
    *out = static_cast<IDXGIOutput6*>(this);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_OUTPUT_DESC1* desc) override {
    *desc = {};
    desc->ColorSpace = monitor_->hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                     : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DuplicateOutput(
      IUnknown* device,
      IDXGIOutputDuplication** out) override {
    return Duplicate(device, false, out);
  }
  HRESULT STDMETHODCALLTYPE DuplicateOutput1(
      IUnknown* device,
      UINT,
      UINT,
      const DXGI_FORMAT*,
      IDXGIOutputDuplication** out) override {
    ++monitor_->scrgb_requests;
    return monitor_->refuse_scrgb ? DXGI_ERROR_UNSUPPORTED
                                  : Duplicate(device, true, out);
  }

  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_OUTPUT_DESC*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetDisplayModeList(DXGI_FORMAT, UINT, UINT*,
                                               DXGI_MODE_DESC*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE FindClosestMatchingMode(const DXGI_MODE_DESC*,
                                                    DXGI_MODE_DESC*,
                                                    IUnknown*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE WaitForVBlank() override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE TakeOwnership(IUnknown*, BOOL) override {
    return E_NOTIMPL;
  }
  void STDMETHODCALLTYPE ReleaseOwnership() override {}
  HRESULT STDMETHODCALLTYPE
  GetGammaControlCapabilities(DXGI_GAMMA_CONTROL_CAPABILITIES*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE
  SetGammaControl(const DXGI_GAMMA_CONTROL*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetGammaControl(DXGI_GAMMA_CONTROL*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE SetDisplaySurface(IDXGISurface*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData(IDXGISurface*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetDisplayModeList1(DXGI_FORMAT, UINT, UINT*,
                                                DXGI_MODE_DESC1*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE FindClosestMatchingMode1(const DXGI_MODE_DESC1*,
                                                     DXGI_MODE_DESC1*,
                                                     IUnknown*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData1(IDXGIResource*) override {
    return E_NOTIMPL;
  }
  BOOL STDMETHODCALLTYPE SupportsOverlays() override {
    return FALSE;
  }
  HRESULT STDMETHODCALLTYPE CheckOverlaySupport(DXGI_FORMAT, IUnknown*,
                                                UINT*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE
  CheckOverlayColorSpaceSupport(DXGI_FORMAT, DXGI_COLOR_SPACE_TYPE, IUnknown*,
                                UINT*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE
  CheckHardwareCompositionSupport(UINT*) override {
    return E_NOTIMPL;
  }

 private:
  HRESULT Duplicate(IUnknown* device,
                    bool scrgb,
                    IDXGIOutputDuplication** out) {
    // As Windows: a process gets one duplication of an output at a time.
    if (monitor_->live > 0) {
      return E_INVALIDARG;
    }
    *out = new FakeDuplication(monitor_, device, scrgb);
    return S_OK;
  }

  Monitor* const monitor_;
};

class HdrScreenCaptureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    devices_ = webrtc::D3dDevice::EnumDevices();
    ASSERT_FALSE(devices_.empty());
    frame_ = webrtc::SharedDesktopFrame::Wrap(
        std::make_unique<webrtc::BasicDesktopFrame>(
            webrtc::DesktopSize(kWidth, kHeight)));
    Start();
  }

  void Start() {
    duplicator_.reset();
    context_ = {};
    output_.Attach(new FakeOutput(&monitor_));
    DXGI_OUTPUT_DESC desc = {};
    desc.DesktopCoordinates = {0, 0, kWidth, kHeight};
    duplicator_ = std::make_unique<webrtc::DxgiOutputDuplicator>(
        devices_[0], output_, desc);
    ASSERT_TRUE(duplicator_->Initialize());
    duplicator_->Setup(&context_);
  }

  bool Capture() {
    return duplicator_->Duplicate(&context_, webrtc::DesktopVector(),
                                  frame_.get());
  }

  // One channel of one pixel, blue first.
  int At(int x, int channel) const {
    return frame_->data()[x * webrtc::DesktopFrame::kBytesPerPixel + channel];
  }

  Monitor monitor_;
  std::vector<webrtc::D3dDevice> devices_;
  ComPtr<IDXGIOutput1> output_;
  webrtc::DxgiOutputContext context_;
  std::unique_ptr<webrtc::DxgiOutputDuplicator> duplicator_;
  std::unique_ptr<webrtc::SharedDesktopFrame> frame_;
};

TEST_F(HdrScreenCaptureTest, SdrMonitorIsCapturedAsBefore) {
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 0);
  EXPECT_EQ(At(0, 0), 10);
  EXPECT_EQ(At(0, 1), 20);
  EXPECT_EQ(At(0, 2), 30);
}

TEST_F(HdrScreenCaptureTest, HdrMonitorShowsOrdinaryColours) {
  monitor_.hdr = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  EXPECT_EQ(monitor_.live, 1);
  for (int channel = 0; channel < 3; ++channel) {
    // No monitor of this name exists, so ordinary white is taken as 200 nits.
    EXPECT_NEAR(At(0, channel), 149, 1);
    EXPECT_EQ(At(1, channel), 255);
  }
}

TEST_F(HdrScreenCaptureTest, RefusedScRgbGoesBackToEightBits) {
  monitor_.hdr = true;
  monitor_.refuse_scrgb = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(monitor_.scrgb_requests, 1);
  EXPECT_EQ(monitor_.live, 1);
  EXPECT_EQ(At(0, 0), 10);
}

TEST_F(HdrScreenCaptureTest, FullScreenSdrAppPassesUnchanged) {
  monitor_.hdr = true;
  monitor_.sdr_app_full_screen = true;
  Start();
  ASSERT_TRUE(Capture());
  EXPECT_EQ(At(0, 0), 10);
  EXPECT_EQ(At(0, 2), 30);
}

// Keep this last: the process captures in 8 bits from here on.
TEST_F(HdrScreenCaptureTest, FailingConversionsEndInEightBits) {
  monitor_.hdr = true;
  monitor_.unreadable_scrgb = true;
  int failures = 0;
  // The controller builds a new duplicator after every failed frame.
  for (Start(); !Capture(); Start()) {
    ASSERT_LT(++failures, 10);
  }
  EXPECT_EQ(failures, 3);
  EXPECT_EQ(At(0, 0), 10);
}

}  // namespace
