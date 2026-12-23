// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "libwebrtc/src/win/hdr/hdr_desktop_converter.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "src/hdr_tone_map.h"
#include "test/gtest.h"

namespace {

using libwebrtc_capture::HdrDesktopConverter;
using libwebrtc_capture::RgbFloat;
using libwebrtc_capture::ScRgbToSrgb;
using Microsoft::WRL::ComPtr;

// Rounds to nearest, for the ordinary half floats this test needs.
uint16_t ToHalf(float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  const uint16_t sign = static_cast<uint16_t>((bits >> 16) & 0x8000);
  const float size = std::fabs(value);
  if (size < 6.103515625e-05f) {
    return static_cast<uint16_t>(sign | std::lround(size * 16777216.0f));
  }
  std::memcpy(&bits, &size, sizeof(bits));
  return static_cast<uint16_t>(sign | ((bits - 0x38000000u + 0x1000u) >> 13));
}

int ToByte(float c) {
  return static_cast<int>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f));
}

// Runs the real shader on Windows' software renderer, so no GPU is needed.
class HdrDesktopConverterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device_, nullptr, &context_));
    std::string error;
    converter_ =
        HdrDesktopConverter::Create(device_.Get(), context_.Get(), &error);
    ASSERT_TRUE(converter_) << error;
  }

  void ExpectSameAsTheFormula(UINT width, UINT height, float white_nits) {
    std::vector<RgbFloat> pixels(width * height);
    std::vector<uint16_t> halves;
    for (UINT i = 0; i < pixels.size(); ++i) {
      // Neutral ramp, colours, light above white, and colours outside sRGB.
      const float t = static_cast<float>(i) / pixels.size() * 8.0f;
      pixels[i] = {t, i % 3 ? t * 0.25f : t, i % 5 ? t * 0.1f : t};
      if (i % 17 == 0) {
        pixels[i].g = -pixels[i].g;
      }
      for (float c : {pixels[i].r, pixels[i].g, pixels[i].b, 1.0f}) {
        halves.push_back(ToHalf(c));
      }
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data = {halves.data(), width * 8, 0};
    ComPtr<ID3D11Texture2D> desktop;
    ASSERT_HRESULT_SUCCEEDED(
        device_->CreateTexture2D(&desc, &data, &desktop));

    ID3D11Texture2D* converted =
        converter_->Convert(desktop.Get(), white_nits);
    ASSERT_NE(converted, nullptr);

    converted->GetDesc(&desc);
    EXPECT_EQ(desc.Width, width);
    EXPECT_EQ(desc.Height, height);
    EXPECT_EQ(desc.Format, DXGI_FORMAT_B8G8R8A8_UNORM);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stage;
    ASSERT_HRESULT_SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &stage));
    context_->CopyResource(stage.Get(), converted);
    D3D11_MAPPED_SUBRESOURCE map = {};
    ASSERT_HRESULT_SUCCEEDED(
        context_->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &map));
    int worst = 0;
    for (UINT i = 0; i < pixels.size(); ++i) {
      const uint8_t* bgra = static_cast<const uint8_t*>(map.pData) +
                            (i / width) * map.RowPitch + (i % width) * 4;
      const RgbFloat want = ScRgbToSrgb(pixels[i], white_nits);
      worst = std::max({worst, std::abs(bgra[2] - ToByte(want.r)),
                        std::abs(bgra[1] - ToByte(want.g)),
                        std::abs(bgra[0] - ToByte(want.b))});
      EXPECT_EQ(bgra[3], 255);
    }
    context_->Unmap(stage.Get(), 0);
    // One step for rounding between half floats and the GPU's own pow.
    EXPECT_LE(worst, 1);
  }

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  std::unique_ptr<HdrDesktopConverter> converter_;
};

TEST_F(HdrDesktopConverterTest, DrawsWhatTheFormulaSays) {
  for (float white : {80.0f, 200.0f, 480.0f}) {
    ExpectSameAsTheFormula(256, 64, white);
  }
}

TEST_F(HdrDesktopConverterTest, FollowsAChangeOfSize) {
  ExpectSameAsTheFormula(64, 32, 200.0f);
  ExpectSameAsTheFormula(33, 71, 200.0f);
}

TEST_F(HdrDesktopConverterTest, RefusesAnEightBitImage) {
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = 8;
  desc.Height = 8;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> image;
  ASSERT_HRESULT_SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &image));
  EXPECT_EQ(converter_->Convert(image.Get(), 200.0f), nullptr);
}

}  // namespace
