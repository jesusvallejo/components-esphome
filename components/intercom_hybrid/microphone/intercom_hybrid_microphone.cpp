#include "intercom_hybrid_microphone.h"

#ifdef USE_ESP32

#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <cinttypes>
#include <cmath>

namespace esphome::intercom_hybrid {

static const char *const TAG = "intercom_hybrid.microphone";

// Output reserved up front for source chunks up to this long, so processing normally never allocates
static constexpr uint32_t BUFFER_DURATION_MS = 32;

void IntercomHybridMicrophone::setup() {
  const audio::AudioStreamInfo input_stream_info = this->source_->get_audio_stream_info();
  this->audio_stream_info_ = audio::AudioStreamInfo(16, 1, input_stream_info.get_sample_rate());
  this->output_buffer_.reserve(this->audio_stream_info_.ms_to_bytes(BUFFER_DURATION_MS));

  this->voice_filter_.setup(input_stream_info.get_sample_rate(), this->output_gain_);

  this->source_->add_data_callback([this](const microphone::AudioCapture &capture) { this->process_audio_(capture); });

  this->disable_loop();
}

void IntercomHybridMicrophone::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Intercom Hybrid Microphone:\n"
                "  Echo ratio (k): %.3f\n"
                "  Voice filter: %s\n"
                "  Output gain: %.1f\n"
                "  Sample rate: %" PRIu32 " Hz",
                this->get_echo_ratio(), YESNO(this->voice_filter_enabled_), this->output_gain_,
                this->audio_stream_info_.get_sample_rate());
}

void IntercomHybridMicrophone::start() {
  if (this->is_failed() || this->active_listeners_ == UINT8_MAX)
    return;
  ++this->active_listeners_;
  this->enable_loop();
}

void IntercomHybridMicrophone::stop() {
  if (this->active_listeners_ == 0)
    return;
  --this->active_listeners_;
  this->enable_loop();
}

void IntercomHybridMicrophone::loop() {
  if (this->active_listeners_ == 0) {
    if (this->state_ != microphone::STATE_STOPPED) {
      this->source_->stop();
      this->state_ = microphone::STATE_STOPPED;
    }
    this->disable_loop();
    return;
  }

  switch (this->state_) {
    case microphone::STATE_STOPPED:
      this->source_->start();
      this->state_ = microphone::STATE_STARTING;
      break;
    case microphone::STATE_STARTING:
      if (this->source_->is_running()) {
        this->state_ = microphone::STATE_RUNNING;
      }
      break;
    case microphone::STATE_RUNNING:
      // Follow the source if it restarts, e.g. after a driver error
      if (!this->source_->is_running()) {
        this->state_ = microphone::STATE_STARTING;
      }
      break;
    case microphone::STATE_STOPPING:
      break;
  }
}

void IntercomHybridMicrophone::process_audio_(const microphone::AudioCapture &capture) {
  const audio::AudioStreamInfo &input_stream_info = capture.stream_info;
  if (input_stream_info.get_bits_per_sample() != 16 || input_stream_info.get_channels() != 2) {
    if (!this->format_warned_) {
      ESP_LOGW(TAG, "Source must deliver 2 channels of 16 bits, got %u channels of %u bits",
               input_stream_info.get_channels(), input_stream_info.get_bits_per_sample());
      this->format_warned_ = true;
    }
    return;
  }
  if (input_stream_info.get_sample_rate() != this->audio_stream_info_.get_sample_rate()) {
    this->audio_stream_info_ = audio::AudioStreamInfo(16, 1, input_stream_info.get_sample_rate());
    this->voice_filter_.setup(input_stream_info.get_sample_rate(), this->output_gain_);
  }

  const uint32_t frames = input_stream_info.bytes_to_frames(capture.data.size());
  this->output_buffer_.resize(this->audio_stream_info_.frames_to_bytes(frames));

  const auto *input = reinterpret_cast<const int16_t *>(capture.data.data());
  auto *output = reinterpret_cast<int16_t *>(this->output_buffer_.data());
  const float k = this->echo_ratio_.load(std::memory_order_relaxed);
  for (uint32_t i = 0; i < frames; ++i) {
    const float line = input[2 * i];
    const float reference = input[2 * i + 1];
    const float clean = line - k * reference;
    const float out = this->voice_filter_enabled_ ? this->voice_filter_.process(clean) : clean * this->output_gain_;
    output[i] = static_cast<int16_t>(clamp<int32_t>(lroundf(out), INT16_MIN, INT16_MAX));
  }

  // Our own buffer, so muting can zero it in place
  this->publish_audio_(this->output_buffer_, this->audio_stream_info_, capture.capture_time_us);
}

}  // namespace esphome::intercom_hybrid

#endif  // USE_ESP32
