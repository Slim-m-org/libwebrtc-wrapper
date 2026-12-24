// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_TEST_FAKE_DXGI_MONITOR_H_
#define LIB_WEBRTC_TEST_FAKE_DXGI_MONITOR_H_

#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace fake_dxgi {

using Microsoft::WRL::ComPtr;

constexpr int kWidth = 64;
constexpr int kHeight = 32;

// What a made up monitor does, and what was asked of it. Its image is white in
// the first pixel and one other colour everywhere else.
struct Monitor {
  std::wstring name;
  int left = 0;
  uint8_t blue = 10;

  bool hdr = false;
  bool sdr_in_scrgb = false;
  bool portrait = false;
  bool moving = false;
  bool sdr_app_full_screen = false;

  bool asleep = false;
  bool lost = false;
  bool refuse_all = false;
  bool refuse_scrgb = false;
  bool wrong_scrgb_size = false;
  bool unreadable_scrgb = false;
  bool silent_scrgb = false;

  int live = 0;
  int eight_bit_requests = 0;
  int scrgb_requests = 0;
};

// Reference counting and the methods no capturer calls, for the fakes.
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
    desc->ModeDesc.Format = monitor_->hdr || monitor_->sdr_in_scrgb
                                ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (scrgb_ && monitor_->wrong_scrgb_size) {
      desc->ModeDesc.Width = 2 * kWidth;
    }
    desc->Rotation = monitor_->portrait ? DXGI_MODE_ROTATION_ROTATE90
                                        : DXGI_MODE_ROTATION_IDENTITY;
  }
  HRESULT STDMETHODCALLTYPE AcquireNextFrame(UINT,
                                             DXGI_OUTDUPL_FRAME_INFO* info,
                                             IDXGIResource** out) override {
    if (monitor_->lost) {
      return DXGI_ERROR_ACCESS_LOST;
    }
    if ((sent_ && !monitor_->moving) || monitor_->asleep ||
        (scrgb_ && monitor_->silent_scrgb)) {
      return DXGI_ERROR_WAIT_TIMEOUT;
    }
    sent_ = true;
    *info = {};
    info->AccumulatedFrames = 1;
    const bool float_image = scrgb_ && !monitor_->sdr_app_full_screen;
    // Half floats: 0x4100 is 2.5, ordinary white at 200 nits, 0x3A06 is 0.753.
    std::vector<uint16_t> light = {0x4100, 0x4100, 0x4100, 0x3C00};
    std::vector<uint8_t> bytes = {255, 255, 255, 255};
    for (int i = 1; i < kWidth * kHeight; ++i) {
      light.insert(light.end(), {0x3A06, 0x3A06, 0x3A06, 0x3C00});
      bytes.insert(bytes.end(), {monitor_->blue, 20, 30, 255});
    }
    // Windows leaves turning the image to the app.
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = monitor_->portrait ? kHeight : kWidth;
    desc.Height = monitor_->portrait ? kWidth : kHeight;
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
        desc.Width * (float_image ? 8 : 4), 0};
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

inline DXGI_OUTPUT_DESC DescribeMonitor(const Monitor& monitor) {
  DXGI_OUTPUT_DESC desc = {};
  monitor.name.copy(desc.DeviceName, std::size(desc.DeviceName) - 1);
  desc.DesktopCoordinates = {monitor.left, 0, monitor.left + kWidth, kHeight};
  desc.AttachedToDesktop = TRUE;
  return desc;
}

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
    desc->ColorSpace = monitor_->hdr
                           ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                           : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DuplicateOutput(
      IUnknown* device,
      IDXGIOutputDuplication** out) override {
    ++monitor_->eight_bit_requests;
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

  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_OUTPUT_DESC* desc) override {
    *desc = DescribeMonitor(*monitor_);
    return S_OK;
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
  HRESULT STDMETHODCALLTYPE
  GetFrameStatistics(DXGI_FRAME_STATISTICS*) override {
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
    if (monitor_->refuse_all) {
      return E_ACCESSDENIED;
    }
    // As Windows: a process gets one duplication of an output at a time.
    if (monitor_->live > 0) {
      return E_INVALIDARG;
    }
    *out = new FakeDuplication(monitor_, device, scrgb);
    return S_OK;
  }

  Monitor* const monitor_;
};

class FakeAdapter : public FakeDxgiObject<IDXGIAdapter> {
 public:
  explicit FakeAdapter(std::vector<Monitor*> monitors)
      : monitors_(std::move(monitors)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE EnumOutputs(UINT index,
                                        IDXGIOutput** out) override {
    if (index >= monitors_.size()) {
      return DXGI_ERROR_NOT_FOUND;
    }
    *out = new FakeOutput(monitors_[index]);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID,
                                                  LARGE_INTEGER*) override {
    return E_NOTIMPL;
  }

 private:
  const std::vector<Monitor*> monitors_;
};

}  // namespace fake_dxgi

#endif  // LIB_WEBRTC_TEST_FAKE_DXGI_MONITOR_H_
