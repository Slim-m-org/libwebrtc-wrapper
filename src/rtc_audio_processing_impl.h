#ifndef LIB_WEBRTC_RTC_AUDIO_PROCESSING_IMPL_HXX
#define LIB_WEBRTC_RTC_AUDIO_PROCESSING_IMPL_HXX

#include <memory>

#include "api/audio/neural_residual_echo_estimator.h"
#include "modules/audio_processing/include/audio_processing.h"
#include "rtc_audio_processing.h"

namespace libwebrtc {

class CustomProcessingAdapter;

class RTCAudioProcessingImpl : public RTCAudioProcessing {
 public:
  // `neural_residual_echo_estimator` may be null. When set, the echo canceller
  // uses it to estimate the echo left after linear cancellation.
  explicit RTCAudioProcessingImpl(
      std::unique_ptr<webrtc::NeuralResidualEchoEstimator>
          neural_residual_echo_estimator = nullptr);
  ~RTCAudioProcessingImpl();
  void SetCapturePostProcessing(
      RTCAudioProcessing::CustomProcessing* capture_post_processing) override;

  void SetRenderPreProcessing(
      RTCAudioProcessing::CustomProcessing* render_pre_processing) override;

  virtual webrtc::scoped_refptr<webrtc::AudioProcessing> GetAudioProcessing() {
    return apm_;
  }

 private:
  CustomProcessingAdapter* capture_post_processor_;
  CustomProcessingAdapter* render_pre_processor_;
  webrtc::scoped_refptr<webrtc::AudioProcessing> apm_;
};

}  // namespace libwebrtc

#endif  // LIB_WEBRTC_RTC_AUDIO_PROCESSING_IMPL_HXX
