// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_LINUX_NVENC_SESSION_H_
#define LIB_WEBRTC_LINUX_NVENC_SESSION_H_

#include <stdint.h>

#include <string>
#include <vector>

namespace libwebrtc_nvenc {

struct NvencState;

// One H.264 NVENC session fed with I420 frames. Loads the driver at runtime.
class NvencSession {
 public:
  NvencSession();
  ~NvencSession();
  NvencSession(const NvencSession&) = delete;
  NvencSession& operator=(const NvencSession&) = delete;

  // True when libcuda and libnvidia-encode load and a tiny session opens.
  static bool Probe(std::string* error);

  enum class Profile { kBaseline, kMain, kHigh };

  bool Open(int width, int height, int fps, uint32_t bitrate_bps,
            uint32_t max_bitrate_bps, Profile profile, std::string* error);
  bool Encode(const uint8_t* y, int y_stride, const uint8_t* u, int u_stride,
              const uint8_t* v, int v_stride, bool force_idr,
              std::vector<uint8_t>* out, bool* is_key, std::string* error);
  bool SetRates(uint32_t bitrate_bps, uint32_t max_bitrate_bps, int fps,
                std::string* error);
  void Close();

 private:
  NvencState* state_;
};

}  // namespace libwebrtc_nvenc

#endif  // LIB_WEBRTC_LINUX_NVENC_SESSION_H_
