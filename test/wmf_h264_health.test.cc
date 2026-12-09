// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/win/wmf_h264/wmf_h264_health.h"

#include <vector>

#include "test/gtest.h"

namespace {

using libwebrtc_wmf_h264::EncodeHealth;
using libwebrtc_wmf_h264::FillMovingGradient;

TEST(WmfH264HealthTest, FreshEncoderIsHealthy) {
  EncodeHealth health;
  EXPECT_TRUE(health.Verdict(0).empty());
}

TEST(WmfH264HealthTest, ConsecutiveFailuresTrip) {
  EncodeHealth health;
  for (int i = 0; i < 4; ++i) health.OnFailure();
  EXPECT_TRUE(health.Verdict(0).empty());
  health.OnFailure();
  EXPECT_FALSE(health.Verdict(0).empty());
}

TEST(WmfH264HealthTest, AcceptedFrameResetsFailures) {
  EncodeHealth health;
  for (int i = 0; i < 4; ++i) health.OnFailure();
  health.OnFrameAccepted(10);
  health.OnPackets(1, 10);
  health.OnFailure();
  EXPECT_TRUE(health.Verdict(10).empty());
}

TEST(WmfH264HealthTest, SilentByFrameCount) {
  EncodeHealth health;
  for (int i = 0; i < 59; ++i) health.OnFrameAccepted(i);
  EXPECT_TRUE(health.Verdict(59).empty());
  health.OnFrameAccepted(59);
  EXPECT_FALSE(health.Verdict(60).empty());
}

TEST(WmfH264HealthTest, SilentByTime) {
  EncodeHealth health;
  for (int i = 0; i < 6; ++i) health.OnFrameAccepted(1000 + i * 100);
  EXPECT_TRUE(health.Verdict(1999).empty());
  EXPECT_FALSE(health.Verdict(3000).empty());
}

TEST(WmfH264HealthTest, FewFramesNeverTripTheTimeBound) {
  EncodeHealth health;
  health.OnFrameAccepted(0);
  EXPECT_TRUE(health.Verdict(60000).empty());
}

TEST(WmfH264HealthTest, AnyPacketEndsTheSilentCheck) {
  EncodeHealth health;
  for (int i = 0; i < 100; ++i) health.OnFrameAccepted(i);
  health.OnPackets(1, 100);
  EXPECT_TRUE(health.Verdict(101).empty());
}

TEST(WmfH264HealthTest, StallAfterOutputTrips) {
  EncodeHealth health;
  health.OnFrameAccepted(0);
  health.OnPackets(1, 0);
  for (int i = 1; i <= 5; ++i) health.OnFrameAccepted(i * 100);
  EXPECT_TRUE(health.Verdict(2999).empty());
  EXPECT_FALSE(health.Verdict(3000).empty());
}

TEST(WmfH264HealthTest, IdleSourceIsNotAStall) {
  EncodeHealth health;
  health.OnFrameAccepted(0);
  health.OnPackets(1, 0);
  EXPECT_TRUE(health.Verdict(600000).empty());
}

TEST(WmfH264HealthTest, ResetForgetsHistory) {
  EncodeHealth health;
  for (int i = 0; i < 100; ++i) health.OnFrameAccepted(i);
  health.Reset();
  EXPECT_TRUE(health.Verdict(100).empty());
  EXPECT_EQ(health.frames_fed(), 0);
}

TEST(WmfH264HealthTest, GradientMovesAndStaysInRange) {
  const int w = 8, h = 6;
  std::vector<uint8_t> y0(w * h), y1(w * h), u(16), v(16);
  FillMovingGradient(y0.data(), w, u.data(), w / 2, v.data(), w / 2, w, h, 0);
  FillMovingGradient(y1.data(), w, u.data(), w / 2, v.data(), w / 2, w, h, 1);
  EXPECT_NE(y0, y1);
  for (uint8_t p : y0) {
    EXPECT_GE(p, 16);
    EXPECT_LE(p, 235);
  }
}

}  // namespace
