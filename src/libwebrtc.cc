#include "libwebrtc.h"

#include "api/scoped_refptr.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/thread.h"
#include "rtc_field_trials.h"
#include "rtc_logging_impl.h"
#include "rtc_peerconnection_factory_impl.h"
#if defined(LIBWEBRTC_NVENC)
#include <string.h>

#include "src/linux/nvenc/nvenc_session.h"
#elif defined(LIBWEBRTC_WMF_H264)
#include <string.h>

#include <algorithm>
#include <string>

#include "src/win/wmf_h264/wmf_h264_factory.h"
#endif

namespace libwebrtc {

// Initialize static variable g_is_initialized to false.
static bool g_is_initialized = false;

// Initializes logging and SSL, if not initialized.
bool LibWebRTC::Initialize() {
  EnsureLoggingInitialized();
  if (!g_is_initialized) {
    webrtc::InitializeSSL();
    g_is_initialized = true;
  }
  return g_is_initialized;
}

// Applies the field trials before initializing SSL, so that everything created
// afterwards picks them up.
void LibWebRTC::InitializeWithFieldTrials(vector<string> field_trials) {
  // InitFieldTrials() logs, which would fix the default logging configuration.
  EnsureLoggingInitialized();
  RTCFieldTrials::InitFieldTrials(field_trials);
  Initialize();
}

// Stops and cleans up the threads and SSL.
void LibWebRTC::Terminate() {
  webrtc::ThreadManager::Instance()->SetCurrentThread(NULL);
  webrtc::CleanupSSL();

  // Resets the static variable g_is_initialized to false.
  g_is_initialized = false;
}

// Creates and returns an instance of RTCPeerConnectionFactory.
scoped_refptr<RTCPeerConnectionFactory>
LibWebRTC::CreateRTCPeerConnectionFactory() {
  scoped_refptr<RTCPeerConnectionFactory> rtc_peerconnection_factory =
      scoped_refptr<RTCPeerConnectionFactory>(
          new RefCountedObject<RTCPeerConnectionFactoryImpl>());
  return rtc_peerconnection_factory;
}

bool LibWebRTC::ProbeHardwareH264Encoder(char* name, int name_size) {
#if defined(LIBWEBRTC_NVENC)
  std::string error;
  if (name && name_size > 0 &&
      libwebrtc_nvenc::NvencSession::Probe(&error)) {
    strncpy(name, "NVENC", name_size - 1);
    name[name_size - 1] = '\0';
    return true;
  }
#elif defined(LIBWEBRTC_WMF_H264)
  std::string found;
  if (name && name_size > 0 && webrtc::ProbeHardwareH264(&found)) {
    const size_t n = std::min<size_t>(found.size(), name_size - 1);
    memcpy(name, found.data(), n);
    name[n] = '\0';
    return true;
  }
#endif
  if (name && name_size > 0) name[0] = '\0';
  return false;
}

}  // namespace libwebrtc
