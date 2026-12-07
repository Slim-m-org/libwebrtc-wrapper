// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/linux/nvenc/nvenc_session.h"

#include <dlfcn.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <mutex>

#include "src/linux/nvenc/nvEncodeAPI.h"

namespace libwebrtc_nvenc {

namespace {

typedef int CuResult;
typedef void* CuContext;
typedef int CuDevice;
typedef CuResult (*CuInitFn)(unsigned flags);
typedef CuResult (*CuDeviceGetFn)(CuDevice*, int);
typedef CuResult (*CuCtxCreateFn)(CuContext*, unsigned flags, CuDevice);
typedef CuResult (*CuCtxDestroyFn)(CuContext);
typedef CuResult (*CuCtxPushFn)(CuContext);
typedef CuResult (*CuCtxPopFn)(CuContext*);
typedef NVENCSTATUS(NVENCAPI* NvGetMaxVersionFn)(uint32_t*);
typedef NVENCSTATUS(NVENCAPI* NvCreateInstanceFn)(NV_ENCODE_API_FUNCTION_LIST*);

struct Drivers {
  void* cuda = nullptr;
  void* nvenc = nullptr;
  CuInitFn cu_init = nullptr;
  CuDeviceGetFn cu_device_get = nullptr;
  CuCtxCreateFn cu_ctx_create = nullptr;
  CuCtxDestroyFn cu_ctx_destroy = nullptr;
  CuCtxPushFn cu_ctx_push = nullptr;
  CuCtxPopFn cu_ctx_pop = nullptr;
  NV_ENCODE_API_FUNCTION_LIST api;
  bool ok = false;
  std::string error;
};

const Drivers& LoadDrivers() {
  static Drivers* d = [] {
    auto* d = new Drivers();
    memset(&d->api, 0, sizeof(d->api));
    d->cuda = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
    d->nvenc = dlopen("libnvidia-encode.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!d->cuda || !d->nvenc) {
      d->error = "NVIDIA driver libraries not found";
      return d;
    }
    d->cu_init = (CuInitFn)dlsym(d->cuda, "cuInit");
    d->cu_device_get = (CuDeviceGetFn)dlsym(d->cuda, "cuDeviceGet");
    d->cu_ctx_create = (CuCtxCreateFn)dlsym(d->cuda, "cuCtxCreate_v2");
    d->cu_ctx_destroy = (CuCtxDestroyFn)dlsym(d->cuda, "cuCtxDestroy_v2");
    d->cu_ctx_push = (CuCtxPushFn)dlsym(d->cuda, "cuCtxPushCurrent_v2");
    d->cu_ctx_pop = (CuCtxPopFn)dlsym(d->cuda, "cuCtxPopCurrent_v2");
    auto max_version =
        (NvGetMaxVersionFn)dlsym(d->nvenc, "NvEncodeAPIGetMaxSupportedVersion");
    auto create =
        (NvCreateInstanceFn)dlsym(d->nvenc, "NvEncodeAPICreateInstance");
    if (!d->cu_init || !d->cu_device_get || !d->cu_ctx_create ||
        !d->cu_ctx_destroy || !d->cu_ctx_push || !d->cu_ctx_pop ||
        !max_version || !create) {
      d->error = "NVIDIA driver symbols missing";
      return d;
    }
    uint32_t v = 0;
    if (max_version(&v) != NV_ENC_SUCCESS ||
        v < ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION)) {
      d->error = "NVENC driver is older than API 12.2";
      return d;
    }
    d->api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (create(&d->api) != NV_ENC_SUCCESS) {
      d->error = "NvEncodeAPICreateInstance failed";
      return d;
    }
    d->ok = true;
    return d;
  }();
  return *d;
}

class CtxScope {
 public:
  CtxScope(const Drivers& d, CuContext ctx) : d_(d), ok_(d.cu_ctx_push(ctx) == 0) {}
  ~CtxScope() {
    if (ok_) {
      CuContext c;
      d_.cu_ctx_pop(&c);
    }
  }
  bool ok() const { return ok_; }

 private:
  const Drivers& d_;
  bool ok_;
};

// The driver tears down 10 or more live sessions unreliably, so stay below it.
constexpr int kMaxLiveSessions = 8;
std::atomic<int> g_live_sessions{0};

}  // namespace

struct NvencState {
  CuContext cuda_ctx = nullptr;
  void* encoder = nullptr;
  NV_ENC_INPUT_PTR input = nullptr;
  NV_ENC_OUTPUT_PTR output = nullptr;
  NV_ENC_INITIALIZE_PARAMS init;
  NV_ENC_CONFIG config;
  int width = 0;
  int height = 0;
  int aligned_width = 0;
  int aligned_height = 0;
  int64_t frame_index = 0;
  bool opened = false;
};

NvencSession::NvencSession() : state_(new NvencState()) {}
NvencSession::~NvencSession() {
  Close();
  delete state_;
}

bool NvencSession::Probe(std::string* error) {
  static std::once_flag once;
  static bool result = false;
  static std::string probe_error;
  std::call_once(once, [] {
    NvencSession s;
    result = s.Open(256, 256, 30, 500000, 500000, Profile::kBaseline,
                    &probe_error);
    s.Close();
  });
  if (!result && error) *error = probe_error;
  return result;
}

bool NvencSession::Open(int width, int height, int fps, uint32_t bitrate_bps,
                        uint32_t max_bitrate_bps, Profile profile,
                        std::string* error) {
  Close();
  const Drivers& d = LoadDrivers();
  if (!d.ok) {
    *error = d.error;
    return false;
  }
  if (g_live_sessions.load() >= kMaxLiveSessions) {
    *error = "too many NVENC sessions";
    return false;
  }
  NvencState* s = state_;
  CuDevice dev = 0;
  if (d.cu_init(0) != 0 || d.cu_device_get(&dev, 0) != 0 ||
      d.cu_ctx_create(&s->cuda_ctx, 0, dev) != 0) {
    *error = "CUDA init failed";
    s->cuda_ctx = nullptr;
    return false;
  }
  CuContext popped;
  d.cu_ctx_pop(&popped);
  CtxScope scope(d, s->cuda_ctx);
  const auto& api = d.api;

  NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open = {};
  open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
  open.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
  open.device = s->cuda_ctx;
  open.apiVersion = NVENCAPI_VERSION;
  if (api.nvEncOpenEncodeSessionEx(&open, &s->encoder) != NV_ENC_SUCCESS) {
    *error = "nvEncOpenEncodeSessionEx failed";
    s->encoder = nullptr;
    Close();
    return false;
  }

  memset(&s->init, 0, sizeof(s->init));
  memset(&s->config, 0, sizeof(s->config));
  s->init.version = NV_ENC_INITIALIZE_PARAMS_VER;
  s->init.encodeGUID = NV_ENC_CODEC_H264_GUID;
  s->init.presetGUID = NV_ENC_PRESET_P4_GUID;
  s->init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
  s->init.encodeWidth = s->init.darWidth = width;
  s->init.encodeHeight = s->init.darHeight = height;
  s->init.frameRateNum = fps;
  s->init.frameRateDen = 1;
  s->init.enablePTD = 1;
  s->init.encodeConfig = &s->config;

  NV_ENC_PRESET_CONFIG preset = {};
  preset.version = NV_ENC_PRESET_CONFIG_VER;
  preset.presetCfg.version = NV_ENC_CONFIG_VER;
  if (api.nvEncGetEncodePresetConfigEx(s->encoder, s->init.encodeGUID,
                                       s->init.presetGUID,
                                       s->init.tuningInfo,
                                       &preset) != NV_ENC_SUCCESS) {
    *error = "nvEncGetEncodePresetConfigEx failed";
    Close();
    return false;
  }
  s->config = preset.presetCfg;
  s->config.version = NV_ENC_CONFIG_VER;
  s->config.profileGUID = profile == Profile::kHigh
                              ? NV_ENC_H264_PROFILE_HIGH_GUID
                              : profile == Profile::kMain
                                    ? NV_ENC_H264_PROFILE_MAIN_GUID
                                    : NV_ENC_H264_PROFILE_BASELINE_GUID;
  s->config.gopLength = NVENC_INFINITE_GOPLENGTH;
  s->config.frameIntervalP = 1;
  s->config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
  s->config.rcParams.averageBitRate = bitrate_bps;
  s->config.rcParams.maxBitRate = std::max(bitrate_bps, max_bitrate_bps);
  s->config.rcParams.vbvBufferSize = std::max<uint32_t>(bitrate_bps / std::max(fps, 1) * 3, 1);
  s->config.rcParams.vbvInitialDelay = s->config.rcParams.vbvBufferSize;
  auto& h264 = s->config.encodeCodecConfig.h264Config;
  h264.repeatSPSPPS = 1;
  h264.idrPeriod = NVENC_INFINITE_GOPLENGTH;
  h264.disableDeblockingFilterIDC = 0;
  h264.sliceMode = 0;
  h264.sliceModeData = 0;
  h264.maxNumRefFrames = 1;
  h264.entropyCodingMode = profile == Profile::kBaseline
                               ? NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC
                               : NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;

  if (api.nvEncInitializeEncoder(s->encoder, &s->init) != NV_ENC_SUCCESS) {
    *error = "nvEncInitializeEncoder failed";
    Close();
    return false;
  }

  s->width = width;
  s->height = height;
  s->aligned_width = (width + 31) & ~31;
  s->aligned_height = (height + 31) & ~31;
  NV_ENC_CREATE_INPUT_BUFFER in = {};
  in.version = NV_ENC_CREATE_INPUT_BUFFER_VER;
  in.width = s->aligned_width;
  in.height = s->aligned_height;
  in.bufferFmt = NV_ENC_BUFFER_FORMAT_IYUV;
  if (api.nvEncCreateInputBuffer(s->encoder, &in) != NV_ENC_SUCCESS) {
    *error = "nvEncCreateInputBuffer failed";
    Close();
    return false;
  }
  s->input = in.inputBuffer;
  NV_ENC_CREATE_BITSTREAM_BUFFER out = {};
  out.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
  if (api.nvEncCreateBitstreamBuffer(s->encoder, &out) != NV_ENC_SUCCESS) {
    *error = "nvEncCreateBitstreamBuffer failed";
    Close();
    return false;
  }
  s->output = out.bitstreamBuffer;
  s->opened = true;
  ++g_live_sessions;
  return true;
}

bool NvencSession::Encode(const uint8_t* y, int y_stride, const uint8_t* u,
                          int u_stride, const uint8_t* v, int v_stride,
                          bool force_idr, std::vector<uint8_t>* out,
                          bool* is_key, std::string* error) {
  NvencState* s = state_;
  if (!s->opened) {
    *error = "session not open";
    return false;
  }
  const Drivers& d = LoadDrivers();
  const auto& api = d.api;
  CtxScope scope(d, s->cuda_ctx);
  if (!scope.ok()) {
    *error = "cuCtxPushCurrent failed";
    return false;
  }

  NV_ENC_LOCK_INPUT_BUFFER lock = {};
  lock.version = NV_ENC_LOCK_INPUT_BUFFER_VER;
  lock.inputBuffer = s->input;
  if (api.nvEncLockInputBuffer(s->encoder, &lock) != NV_ENC_SUCCESS) {
    *error = "nvEncLockInputBuffer failed";
    return false;
  }
  uint8_t* dst_y = static_cast<uint8_t*>(lock.bufferDataPtr);
  const int pitch = lock.pitch;
  uint8_t* dst_u = dst_y + static_cast<size_t>(pitch) * s->aligned_height;
  uint8_t* dst_v = dst_u + static_cast<size_t>(pitch / 2) * (s->aligned_height / 2);
  for (int r = 0; r < s->height; ++r)
    memcpy(dst_y + static_cast<size_t>(r) * pitch, y + static_cast<size_t>(r) * y_stride, s->width);
  const int cw = (s->width + 1) / 2, ch = (s->height + 1) / 2;
  for (int r = 0; r < ch; ++r) {
    memcpy(dst_u + static_cast<size_t>(r) * (pitch / 2), u + static_cast<size_t>(r) * u_stride, cw);
    memcpy(dst_v + static_cast<size_t>(r) * (pitch / 2), v + static_cast<size_t>(r) * v_stride, cw);
  }
  api.nvEncUnlockInputBuffer(s->encoder, s->input);

  NV_ENC_PIC_PARAMS pic = {};
  pic.version = NV_ENC_PIC_PARAMS_VER;
  pic.inputWidth = s->width;
  pic.inputHeight = s->height;
  pic.inputPitch = pitch;
  pic.inputBuffer = s->input;
  pic.outputBitstream = s->output;
  pic.bufferFmt = NV_ENC_BUFFER_FORMAT_IYUV;
  pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
  pic.inputTimeStamp = s->frame_index++;
  if (force_idr) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
  NVENCSTATUS st = api.nvEncEncodePicture(s->encoder, &pic);
  if (st != NV_ENC_SUCCESS) {
    *error = "nvEncEncodePicture failed";
    return false;
  }

  NV_ENC_LOCK_BITSTREAM bs = {};
  bs.version = NV_ENC_LOCK_BITSTREAM_VER;
  bs.outputBitstream = s->output;
  if (api.nvEncLockBitstream(s->encoder, &bs) != NV_ENC_SUCCESS) {
    *error = "nvEncLockBitstream failed";
    return false;
  }
  out->assign(static_cast<uint8_t*>(bs.bitstreamBufferPtr),
              static_cast<uint8_t*>(bs.bitstreamBufferPtr) + bs.bitstreamSizeInBytes);
  *is_key = bs.pictureType == NV_ENC_PIC_TYPE_IDR || bs.pictureType == NV_ENC_PIC_TYPE_I;
  api.nvEncUnlockBitstream(s->encoder, s->output);
  return true;
}

bool NvencSession::SetRates(uint32_t bitrate_bps, uint32_t max_bitrate_bps,
                            int fps, std::string* error) {
  NvencState* s = state_;
  if (!s->opened) return false;
  const Drivers& d = LoadDrivers();
  CtxScope scope(d, s->cuda_ctx);
  s->config.rcParams.averageBitRate = bitrate_bps;
  s->config.rcParams.maxBitRate = std::max(bitrate_bps, max_bitrate_bps);
  s->config.rcParams.vbvBufferSize = std::max<uint32_t>(bitrate_bps / std::max(fps, 1) * 3, 1);
  s->config.rcParams.vbvInitialDelay = s->config.rcParams.vbvBufferSize;
  s->init.frameRateNum = fps;
  s->init.frameRateDen = 1;
  NV_ENC_RECONFIGURE_PARAMS re = {};
  re.version = NV_ENC_RECONFIGURE_PARAMS_VER;
  re.reInitEncodeParams = s->init;
  re.reInitEncodeParams.encodeConfig = &s->config;
  if (d.api.nvEncReconfigureEncoder(s->encoder, &re) != NV_ENC_SUCCESS) {
    *error = "nvEncReconfigureEncoder failed";
    return false;
  }
  return true;
}

void NvencSession::Close() {
  NvencState* s = state_;
  const Drivers& d = LoadDrivers();
  if (!d.ok) return;
  if (s->encoder) {
    CtxScope scope(d, s->cuda_ctx);
    if (s->opened) {
      NV_ENC_PIC_PARAMS eos = {};
      eos.version = NV_ENC_PIC_PARAMS_VER;
      eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
      d.api.nvEncEncodePicture(s->encoder, &eos);
    }
    if (s->output) d.api.nvEncDestroyBitstreamBuffer(s->encoder, s->output);
    if (s->input) d.api.nvEncDestroyInputBuffer(s->encoder, s->input);
    d.api.nvEncDestroyEncoder(s->encoder);
  }
  if (s->cuda_ctx) d.cu_ctx_destroy(s->cuda_ctx);
  s->encoder = nullptr;
  s->output = nullptr;
  s->input = nullptr;
  s->cuda_ctx = nullptr;
  if (s->opened) --g_live_sessions;
  s->opened = false;
  s->frame_index = 0;
}

}  // namespace libwebrtc_nvenc
