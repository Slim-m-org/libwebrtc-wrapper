// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/hdr_tone_map.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include "test/gtest.h"

namespace {

using libwebrtc_capture::RgbFloat;
using libwebrtc_capture::ScRgbToSrgb;

constexpr float kWhiteLevels[] = {80.0f, 200.0f, 280.0f, 480.0f};

struct Rgb8 {
  int r;
  int g;
  int b;
  bool operator==(const Rgb8&) const = default;
};

int ToByte(float c) {
  return static_cast<int>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f));
}

float SrgbDecode(int byte) {
  const float c = byte / 255.0f;
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// The scRGB an app's ordinary sRGB pixel becomes on an HDR desktop.
RgbFloat Composed(const Rgb8& c, float white_nits) {
  const float gain = white_nits / 80.0f;
  return {SrgbDecode(c.r) * gain, SrgbDecode(c.g) * gain,
          SrgbDecode(c.b) * gain};
}

Rgb8 Captured(const RgbFloat& scrgb, float white_nits) {
  const RgbFloat out = ScRgbToSrgb(scrgb, white_nits);
  return {ToByte(out.r), ToByte(out.g), ToByte(out.b)};
}

TEST(HdrToneMapTest, OrdinaryWhiteIsFullWhite) {
  for (float white : kWhiteLevels) {
    EXPECT_EQ(Captured(Composed({255, 255, 255}, white), white),
              (Rgb8{255, 255, 255}));
  }
}

TEST(HdrToneMapTest, EveryGreyStaysWhereSdrCaptureHasIt) {
  for (float white : kWhiteLevels) {
    for (int v = 0; v < 256; ++v) {
      EXPECT_EQ(Captured(Composed({v, v, v}, white), white), (Rgb8{v, v, v}))
          << "at " << white << " nits";
    }
  }
}

TEST(HdrToneMapTest, OrdinaryColoursIncludingPrimariesAreUnchanged) {
  constexpr int kSteps[] = {0, 1, 14, 34, 76, 107, 128, 200, 254, 255};
  for (float white : kWhiteLevels) {
    for (int r : kSteps) {
      for (int g : kSteps) {
        for (int b : kSteps) {
          EXPECT_EQ(Captured(Composed({r, g, b}, white), white),
                    (Rgb8{r, g, b}));
        }
      }
    }
  }
}

// The colours of the reported picture: DXGI's own 8 bit copy keeps the light
// linear and cuts it at 80 nits, which is what the viewers saw.
TEST(HdrToneMapTest, TheReportedPictureIsTheRawEightBitCopy) {
  constexpr float kWhite = 280.0f;
  const Rgb8 badge{0x4c, 0x6b, 0x22};
  const RgbFloat composed = Composed(badge, kWhite);
  const Rgb8 raw{ToByte(composed.r), ToByte(composed.g), ToByte(composed.b)};
  EXPECT_EQ(raw, (Rgb8{65, 131, 14}));
  EXPECT_EQ(Captured(composed, kWhite), badge);
}

TEST(HdrToneMapTest, HighlightsRollOffWithoutAJumpOrACut) {
  for (float white : kWhiteLevels) {
    const float gain = white / 80.0f;
    float last = 0.0f;
    // An orange light from ordinary white up to 10000 nits.
    for (float peak = 1.0f; peak <= 10000.0f / white; peak += 0.05f) {
      const RgbFloat out =
          ScRgbToSrgb({peak * gain, 0.4f * peak * gain, 0.0f}, white);
      EXPECT_NEAR(out.r, 1.0f, 1e-4f);
      EXPECT_LT(out.g, 1.0f);
      EXPECT_GE(out.g, last);
      EXPECT_GE(out.g, out.b);
      if (last > 0.0f) {
        EXPECT_LT(out.g - last, 0.02f);
      }
      last = out.g;
    }
  }
}

TEST(HdrToneMapTest, BrightPrimaryKeepsItsHueInsteadOfCutting) {
  // Twice ordinary white: a per channel cut would turn this orange yellow.
  const RgbFloat out = ScRgbToSrgb({5.0f, 2.5f, 0.0f}, 200.0f);
  EXPECT_EQ(ToByte(out.r), 255);
  EXPECT_LT(ToByte(out.g), 210);
  EXPECT_LT(ToByte(out.b), 130);
}

TEST(HdrToneMapTest, OddInputStaysInRange) {
  constexpr float kInf = std::numeric_limits<float>::infinity();
  constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
  // Colours outside sRGB are negative in scRGB.
  for (const RgbFloat& in :
       {RgbFloat{-0.6f, 1.1f, -0.1f}, RgbFloat{kInf, 0.0f, 0.0f},
        RgbFloat{kNan, kNan, 1.0f}, RgbFloat{-kInf, kInf, kNan}}) {
    const RgbFloat out = ScRgbToSrgb(in, 200.0f);
    for (float c : {out.r, out.g, out.b}) {
      EXPECT_GE(c, 0.0f);
      EXPECT_LE(c, 1.0001f);
    }
  }
}

TEST(HdrToneMapTest, UnknownWhiteLevelLeavesTheLightAsItIs) {
  EXPECT_EQ(libwebrtc_capture::ScRgbToSdrScale(0.0f), 1.0f);
  EXPECT_EQ(libwebrtc_capture::ScRgbToSdrScale(80.0f), 1.0f);
  EXPECT_FLOAT_EQ(libwebrtc_capture::ScRgbToSdrScale(200.0f), 0.4f);
}

TEST(HdrToneMapTest, ShaderTextHoldsTheSameFunctions) {
  const std::string hlsl = libwebrtc_capture::hdr_math::kHdrMathHlsl;
  for (const char* name :
       {"HdrLight", "HdrPeak", "HdrToneMap", "SrgbEncode"}) {
    EXPECT_NE(hlsl.find(name), std::string::npos);
  }
}

}  // namespace
