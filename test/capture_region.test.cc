// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/capture_region.h"

#include "test/gtest.h"

namespace {

using libwebrtc_capture::CaptureRegion;
using libwebrtc_capture::ComputeCaptureRegion;
using libwebrtc_capture::StrideFitsRegion;

TEST(CaptureRegionTest, UnsetSizeTakesWholeFrame) {
  CaptureRegion r = ComputeCaptureRegion(1920, 1080, 0, 0, 0, 0);
  EXPECT_EQ(r.width, 1920);
  EXPECT_EQ(r.height, 1080);
}

TEST(CaptureRegionTest, RequestedSizeLargerThanShrunkFrameIsClamped) {
  // The screen went from 2560x1440 to 1280x720 after the share started.
  CaptureRegion r = ComputeCaptureRegion(1280, 720, 0, 0, 2560, 1440);
  EXPECT_EQ(r.width, 1280);
  EXPECT_EQ(r.height, 720);
}

TEST(CaptureRegionTest, SameAreaDifferentSidesGivesNewSides) {
  CaptureRegion a = ComputeCaptureRegion(1920, 1080, 0, 0, 0, 0);
  CaptureRegion b = ComputeCaptureRegion(1080, 1920, 0, 0, 0, 0);
  EXPECT_EQ(a.width * a.height, b.width * b.height);
  EXPECT_NE(a.width, b.width);
}

TEST(CaptureRegionTest, OffsetShrinksRemainingSize) {
  CaptureRegion r = ComputeCaptureRegion(100, 50, 30, 10, 0, 0);
  EXPECT_EQ(r.x, 30);
  EXPECT_EQ(r.y, 10);
  EXPECT_EQ(r.width, 70);
  EXPECT_EQ(r.height, 40);
}

TEST(CaptureRegionTest, CropBeyondFrameIsEmpty) {
  EXPECT_TRUE(ComputeCaptureRegion(100, 50, 100, 0, 10, 10).Empty());
  EXPECT_TRUE(ComputeCaptureRegion(100, 50, 500, 500, 10, 10).Empty());
  EXPECT_TRUE(ComputeCaptureRegion(100, 50, 0, 50, 10, 10).Empty());
}

TEST(CaptureRegionTest, HugeOffsetDoesNotOverflow) {
  EXPECT_TRUE(ComputeCaptureRegion(100, 50, 0xFFFFFFFFLL, 0, 0, 0).Empty());
}

TEST(CaptureRegionTest, ZeroOrNegativeFrameIsEmpty) {
  EXPECT_TRUE(ComputeCaptureRegion(0, 0, 0, 0, 0, 0).Empty());
  EXPECT_TRUE(ComputeCaptureRegion(0, 100, 0, 0, 10, 10).Empty());
  EXPECT_TRUE(ComputeCaptureRegion(-4, 100, 0, 0, 0, 0).Empty());
}

TEST(CaptureRegionTest, OddSizesAreKept) {
  CaptureRegion r = ComputeCaptureRegion(1281, 721, 1, 1, 0, 0);
  EXPECT_EQ(r.width, 1280);
  EXPECT_EQ(r.height, 720);
  r = ComputeCaptureRegion(1281, 721, 0, 0, 0, 0);
  EXPECT_EQ(r.width, 1281);
  EXPECT_EQ(r.height, 721);
}

TEST(CaptureRegionTest, WindowRectBoundsTheRegionButNeverGrowsIt) {
  CaptureRegion r = ComputeCaptureRegion(800, 600, 0, 0, 0, 0, 640, 480);
  EXPECT_EQ(r.width, 640);
  EXPECT_EQ(r.height, 480);
  r = ComputeCaptureRegion(400, 300, 0, 0, 0, 0, 640, 480);
  EXPECT_EQ(r.width, 400);
  EXPECT_EQ(r.height, 300);
}

TEST(CaptureRegionTest, StrideMustHoldTheRegion) {
  CaptureRegion r = ComputeCaptureRegion(100, 50, 10, 0, 0, 0);
  EXPECT_TRUE(StrideFitsRegion(400, r, 4));
  EXPECT_TRUE(StrideFitsRegion(512, r, 4));
  EXPECT_FALSE(StrideFitsRegion(399, r, 4));
  EXPECT_FALSE(StrideFitsRegion(-1, r, 4));
}

}  // namespace
