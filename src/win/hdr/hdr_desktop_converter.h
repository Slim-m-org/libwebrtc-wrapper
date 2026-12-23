// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_HDR_DESKTOP_CONVERTER_H_
#define LIB_WEBRTC_WIN_HDR_DESKTOP_CONVERTER_H_

#include <d3d11.h>
#include <wrl/client.h>

#include <memory>
#include <string>

namespace libwebrtc_capture {

// Draws an scRGB (R16G16B16A16_FLOAT) desktop image into an sRGB
// B8G8R8A8_UNORM one on the GPU. Used on the thread that owns |context|.
class HdrDesktopConverter {
 public:
  // Null when this GPU cannot do it; |error| then says why.
  static std::unique_ptr<HdrDesktopConverter> Create(
      ID3D11Device* device,
      ID3D11DeviceContext* context,
      std::string* error);
  ~HdrDesktopConverter();

  // Returns the converted image, valid until the next call, or null.
  // |sdr_white_nits| is what the monitor shows ordinary white at.
  ID3D11Texture2D* Convert(ID3D11Texture2D* scrgb, float sdr_white_nits);

 private:
  HdrDesktopConverter(ID3D11Device* device, ID3D11DeviceContext* context);

  bool Initialize(std::string* error);
  bool PrepareTarget(UINT width, UINT height);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> target_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_view_;
  UINT width_ = 0;
  UINT height_ = 0;
};

}  // namespace libwebrtc_capture

#endif  // LIB_WEBRTC_WIN_HDR_DESKTOP_CONVERTER_H_
