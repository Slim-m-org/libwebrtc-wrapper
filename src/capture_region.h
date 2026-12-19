// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_CAPTURE_REGION_H_
#define LIB_WEBRTC_CAPTURE_REGION_H_

#include <algorithm>
#include <cstdint>

namespace libwebrtc_capture {

// The part of a captured frame to convert, always inside the frame.
struct CaptureRegion {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool Empty() const { return width <= 0 || height <= 0; }
};

// A zero requested size means "to the frame edge"; max_width and max_height
// (0 = none) bound the size further, as a window rectangle does.
inline CaptureRegion ComputeCaptureRegion(int frame_width,
                                          int frame_height,
                                          int64_t x,
                                          int64_t y,
                                          int64_t width,
                                          int64_t height,
                                          int64_t max_width = 0,
                                          int64_t max_height = 0) {
  CaptureRegion region;
  if (frame_width <= 0 || frame_height <= 0) {
    return region;
  }
  const int64_t left = std::clamp<int64_t>(x, 0, frame_width);
  const int64_t top = std::clamp<int64_t>(y, 0, frame_height);
  int64_t w = frame_width - left;
  int64_t h = frame_height - top;
  if (width > 0) w = std::min(w, width);
  if (height > 0) h = std::min(h, height);
  if (max_width > 0) w = std::min(w, max_width);
  if (max_height > 0) h = std::min(h, max_height);
  region.x = static_cast<int>(left);
  region.y = static_cast<int>(top);
  region.width = static_cast<int>(w);
  region.height = static_cast<int>(h);
  return region;
}

// Rows must hold the region's pixels, or a conversion would read past them.
inline bool StrideFitsRegion(int stride, const CaptureRegion& region,
                             int bytes_per_pixel) {
  return stride >= 0 && static_cast<int64_t>(stride) >=
                            static_cast<int64_t>(region.x + region.width) *
                                bytes_per_pixel;
}

}  // namespace libwebrtc_capture

#endif  // LIB_WEBRTC_CAPTURE_REGION_H_
