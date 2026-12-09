// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_WMF_H264_HEALTH_H_
#define LIB_WEBRTC_WIN_WMF_H264_HEALTH_H_

#include <cstdint>
#include <string>

// Platform neutral helpers of the Media Foundation H.264 encoder, kept free of
// Windows headers so they build and test on any host.
namespace libwebrtc_wmf_h264 {

struct EncodeHealthLimits {
  int max_consecutive_failures = 5;
  // An encoder that never delivered a packet since InitEncode.
  int max_silent_frames = 60;
  int min_silent_frames_for_time = 5;
  int64_t max_silent_ms = 2000;
  // An encoder that delivered before but stopped while inputs are accepted.
  int min_stalled_frames = 5;
  int64_t max_stall_ms = 3000;
};

// Decides when a hardware encoder that keeps accepting frames (or keeps
// failing) should be replaced by the software encoder.
class EncodeHealth {
 public:
  explicit EncodeHealth(EncodeHealthLimits limits = EncodeHealthLimits())
      : limits_(limits) {}

  void Reset() { *this = EncodeHealth(limits_); }

  void OnFailure() { ++consecutive_failures_; }

  void OnFrameAccepted(int64_t now_ms) {
    consecutive_failures_ = 0;
    if (frames_fed_ == 0) first_input_ms_ = now_ms;
    ++frames_fed_;
    ++frames_since_output_;
  }

  void OnPackets(int count, int64_t now_ms) {
    if (count <= 0) return;
    packets_out_ += count;
    frames_since_output_ = 0;
    last_output_ms_ = now_ms;
  }

  // Empty while the encoder looks healthy, otherwise the reason to give up.
  std::string Verdict(int64_t now_ms) const {
    if (consecutive_failures_ >= limits_.max_consecutive_failures) {
      return std::to_string(consecutive_failures_) +
             " consecutive encode failures";
    }
    if (packets_out_ == 0) {
      int64_t silent_ms = now_ms - first_input_ms_;
      bool too_many = frames_fed_ >= limits_.max_silent_frames;
      bool too_long = frames_fed_ >= limits_.min_silent_frames_for_time &&
                      silent_ms >= limits_.max_silent_ms;
      if (too_many || too_long) {
        return "no packet after " + std::to_string(frames_fed_) +
               " frames in " + std::to_string(silent_ms) + " ms";
      }
      return std::string();
    }
    int64_t stall_ms = now_ms - last_output_ms_;
    if (frames_since_output_ >= limits_.min_stalled_frames &&
        stall_ms >= limits_.max_stall_ms) {
      return "no packet for " + std::to_string(stall_ms) + " ms while " +
             std::to_string(frames_since_output_) + " frames were accepted";
    }
    return std::string();
  }

  int consecutive_failures() const { return consecutive_failures_; }
  int64_t frames_fed() const { return frames_fed_; }
  int64_t packets_out() const { return packets_out_; }

 private:
  EncodeHealthLimits limits_;
  int consecutive_failures_ = 0;
  int64_t frames_fed_ = 0;
  int64_t packets_out_ = 0;
  int64_t frames_since_output_ = 0;
  int64_t first_input_ms_ = 0;
  int64_t last_output_ms_ = 0;
};

// A diagonal gradient that shifts every frame, so the encoder sees motion
// and has no reason to skip frames.
inline void FillMovingGradient(uint8_t* y, int stride_y, uint8_t* u,
                               int stride_u, uint8_t* v, int stride_v,
                               int width, int height, int frame_index) {
  const unsigned shift = static_cast<unsigned>(frame_index) * 7u;
  for (int row = 0; row < height; ++row) {
    for (int col = 0; col < width; ++col) {
      y[row * stride_y + col] =
          static_cast<uint8_t>(16u + ((col + 2 * row + shift) % 220u));
    }
  }
  for (int row = 0; row < (height + 1) / 2; ++row) {
    for (int col = 0; col < (width + 1) / 2; ++col) {
      u[row * stride_u + col] =
          static_cast<uint8_t>(64u + ((col + shift) % 128u));
      v[row * stride_v + col] =
          static_cast<uint8_t>(64u + ((row + shift) % 128u));
    }
  }
}

}  // namespace libwebrtc_wmf_h264

#endif  // LIB_WEBRTC_WIN_WMF_H264_HEALTH_H_
