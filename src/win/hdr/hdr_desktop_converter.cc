// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "libwebrtc/src/win/hdr/hdr_desktop_converter.h"

#include <d3dcompiler.h>

#include <cstdio>
#include <string>

#include "libwebrtc/src/hdr_tone_map.h"

namespace libwebrtc_capture {

namespace {

using Microsoft::WRL::ComPtr;

constexpr char kVertexShader[] = R"(
float4 main(uint id : SV_VertexID) : SV_Position {
  return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";

constexpr char kPixelShaderMain[] = R"(
Texture2D<float4> desktop : register(t0);
cbuffer Constants : register(b0) {
  float scale;
  float3 unused;
};
float4 main(float4 position : SV_Position) : SV_Target {
  float4 c = desktop.Load(int3(position.xy, 0));
  float r = HdrLight(c.r, scale);
  float g = HdrLight(c.g, scale);
  float b = HdrLight(c.b, scale);
  float peak = HdrPeak(r, g, b);
  return float4(SrgbEncode(HdrToneMap(r, peak)),
                SrgbEncode(HdrToneMap(g, peak)),
                SrgbEncode(HdrToneMap(b, peak)), 1.0);
}
)";

struct Constants {
  float scale;
  float unused[3];
};

std::string Failure(const char* what, HRESULT hr) {
  char text[96];
  std::snprintf(text, sizeof(text), "%s failed (0x%08lX)", what,
                static_cast<unsigned long>(hr));
  return text;
}

// Part of Windows since 8.1, and loaded by hand so nothing else depends on it.
pD3DCompile LoadCompiler() {
  static const pD3DCompile compile = [] {
    const HMODULE library = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr,
                                           LOAD_LIBRARY_SEARCH_SYSTEM32);
    return library ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(
                         GetProcAddress(library, "D3DCompile")))
                   : nullptr;
  }();
  return compile;
}

// Shader bytecode, or why there is none.
struct Shader {
  ComPtr<ID3DBlob> code;
  HRESULT result = E_FAIL;
};

Shader Compile(const std::string& source, const char* target) {
  Shader shader;
  const pD3DCompile compile = LoadCompiler();
  if (!compile) {
    shader.result = HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    return shader;
  }
  ComPtr<ID3DBlob> messages;
  shader.result =
      compile(source.data(), source.size(), nullptr, nullptr, nullptr, "main",
              target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader.code,
              &messages);
  return shader;
}

// Kept for good: every display mode change builds new converters.
const Shader& VertexShader() {
  static const auto* const shader =
      new Shader(Compile(kVertexShader, "vs_4_0"));
  return *shader;
}

const Shader& PixelShader() {
  static const auto* const shader = new Shader(Compile(
      std::string(hdr_math::kHdrMathHlsl) + kPixelShaderMain, "ps_4_0"));
  return *shader;
}

}  // namespace

// static
std::unique_ptr<HdrDesktopConverter> HdrDesktopConverter::Create(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    std::string* error) {
  std::unique_ptr<HdrDesktopConverter> converter(
      new HdrDesktopConverter(device, context));
  if (!converter->Initialize(error)) {
    return nullptr;
  }
  return converter;
}

HdrDesktopConverter::HdrDesktopConverter(ID3D11Device* device,
                                         ID3D11DeviceContext* context)
    : device_(device), context_(context) {}

HdrDesktopConverter::~HdrDesktopConverter() = default;

bool HdrDesktopConverter::Initialize(std::string* error) {
  if (device_->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_0) {
    *error = "the GPU is below Direct3D 10";
    return false;
  }
  const Shader& vertex = VertexShader();
  HRESULT hr = vertex.result;
  if (SUCCEEDED(hr)) {
    hr = device_->CreateVertexShader(vertex.code->GetBufferPointer(),
                                     vertex.code->GetBufferSize(), nullptr,
                                     &vertex_shader_);
  }
  if (FAILED(hr)) {
    *error = Failure("vertex shader", hr);
    return false;
  }
  const Shader& pixel = PixelShader();
  hr = pixel.result;
  if (SUCCEEDED(hr)) {
    hr = device_->CreatePixelShader(pixel.code->GetBufferPointer(),
                                    pixel.code->GetBufferSize(), nullptr,
                                    &pixel_shader_);
  }
  if (FAILED(hr)) {
    *error = Failure("pixel shader", hr);
    return false;
  }

  D3D11_BUFFER_DESC buffer = {};
  buffer.ByteWidth = sizeof(Constants);
  buffer.Usage = D3D11_USAGE_DEFAULT;
  buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  hr = device_->CreateBuffer(&buffer, nullptr, &constants_);
  if (FAILED(hr)) {
    *error = Failure("CreateBuffer", hr);
    return false;
  }

  D3D11_RASTERIZER_DESC rasterizer = {};
  rasterizer.FillMode = D3D11_FILL_SOLID;
  rasterizer.CullMode = D3D11_CULL_NONE;
  rasterizer.DepthClipEnable = TRUE;
  hr = device_->CreateRasterizerState(&rasterizer, &rasterizer_);
  if (FAILED(hr)) {
    *error = Failure("CreateRasterizerState", hr);
    return false;
  }
  return true;
}

bool HdrDesktopConverter::PrepareTarget(UINT width, UINT height) {
  if (target_view_ && width_ == width && height_ == height) {
    return true;
  }
  target_view_.Reset();
  target_.Reset();
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &target_)) ||
      FAILED(device_->CreateRenderTargetView(target_.Get(), nullptr,
                                             &target_view_))) {
    return false;
  }
  width_ = width;
  height_ = height;
  return true;
}

ID3D11Texture2D* HdrDesktopConverter::Convert(ID3D11Texture2D* scrgb,
                                              float sdr_white_nits) {
  D3D11_TEXTURE2D_DESC desc = {};
  scrgb->GetDesc(&desc);
  ComPtr<ID3D11ShaderResourceView> source;
  if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
      !PrepareTarget(desc.Width, desc.Height) ||
      FAILED(device_->CreateShaderResourceView(scrgb, nullptr, &source))) {
    return nullptr;
  }

  const Constants constants = {ScRgbToSdrScale(sdr_white_nits), {}};
  context_->UpdateSubresource(constants_.Get(), 0, nullptr, &constants, 0, 0);

  const D3D11_VIEWPORT viewport = {0.0f,
                                   0.0f,
                                   static_cast<float>(desc.Width),
                                   static_cast<float>(desc.Height),
                                   0.0f,
                                   1.0f};
  context_->IASetInputLayout(nullptr);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(vertex_shader_.Get(), nullptr, 0);
  context_->PSSetShader(pixel_shader_.Get(), nullptr, 0);
  context_->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
  context_->PSSetShaderResources(0, 1, source.GetAddressOf());
  context_->RSSetState(rasterizer_.Get());
  context_->RSSetViewports(1, &viewport);
  context_->OMSetRenderTargets(1, target_view_.GetAddressOf(), nullptr);
  context_->Draw(3, 0);

  // A view left bound would keep the desktop image alive after ReleaseFrame.
  ID3D11ShaderResourceView* const no_source = nullptr;
  context_->PSSetShaderResources(0, 1, &no_source);
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  return device_->GetDeviceRemovedReason() == S_OK ? target_.Get() : nullptr;
}

}  // namespace libwebrtc_capture
