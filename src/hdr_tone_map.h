// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_HDR_TONE_MAP_H_
#define LIB_WEBRTC_HDR_TONE_MAP_H_

#include <cmath>

// Turns its argument into C++ and into HLSL text, so the tests check the very
// lines the GPU runs. Only what both languages share may be used inside.
#define LIBWEBRTC_HDR_CPP_AND_HLSL(name, ...) \
  __VA_ARGS__                                 \
  inline constexpr char name[] = #__VA_ARGS__;

namespace libwebrtc_capture {

// On an HDR monitor Windows composes in scRGB: linear light, 1.0 is 80 nits.
inline constexpr float kScRgbUnitNits = 80.0f;

// What to multiply scRGB by so that ordinary (SDR) white becomes 1.0.
inline float ScRgbToSdrScale(float sdr_white_nits) {
  return sdr_white_nits > 0.0f ? kScRgbUnitNits / sdr_white_nits : 1.0f;
}

namespace hdr_math {

using std::pow;

// HdrLight: linear light where 1.0 is ordinary white, bounded to 10000 nits.
// HdrToneMap: ordinary colours pass unchanged. Above white, all channels shrink
// together, which keeps the hue, and fade towards white as they get brighter.
// SrgbEncode: linear light to the sRGB curve.
// clang-format off
LIBWEBRTC_HDR_CPP_AND_HLSL(kHdrMathHlsl,
  inline float HdrLight(float c, float scale) {
    float light = c > 0.0f ? c * scale : 0.0f;
    return light < 125.0f ? light : 125.0f;
  }

  inline float HdrPeak(float r, float g, float b) {
    float rg = r > g ? r : g;
    return rg > b ? rg : b;
  }

  inline float HdrToneMap(float light, float peak) {
    float over = peak > 1.0f ? peak - 1.0f : 0.0f;
    float hue = light / (1.0f + over);
    return hue + (1.0f - hue) * (over / (over + 4.0f));
  }

  inline float SrgbEncode(float c) {
    return c <= 0.0031308f ? c * 12.92f
                           : 1.055f * pow(c, 1.0f / 2.4f) - 0.055f;
  }
)
// clang-format on

}  // namespace hdr_math

struct RgbFloat {
  float r;
  float g;
  float b;
};

// One scRGB pixel to sRGB in 0..1, as the shader does it.
inline RgbFloat ScRgbToSrgb(const RgbFloat& scrgb, float sdr_white_nits) {
  const float scale = ScRgbToSdrScale(sdr_white_nits);
  const float r = hdr_math::HdrLight(scrgb.r, scale);
  const float g = hdr_math::HdrLight(scrgb.g, scale);
  const float b = hdr_math::HdrLight(scrgb.b, scale);
  const float peak = hdr_math::HdrPeak(r, g, b);
  return {hdr_math::SrgbEncode(hdr_math::HdrToneMap(r, peak)),
          hdr_math::SrgbEncode(hdr_math::HdrToneMap(g, peak)),
          hdr_math::SrgbEncode(hdr_math::HdrToneMap(b, peak))};
}

}  // namespace libwebrtc_capture

#undef LIBWEBRTC_HDR_CPP_AND_HLSL

#endif  // LIB_WEBRTC_HDR_TONE_MAP_H_
