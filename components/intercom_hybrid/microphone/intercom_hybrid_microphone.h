#pragma once

#ifdef USE_ESP32

#include "esphome/components/audio/audio.h"
#include "esphome/components/microphone/microphone.h"
#include "esphome/components/microphone/microphone_source.h"

#include "esphome/core/component.h"

#include "voice_filter.h"

#include <atomic>
#include <vector>

namespace esphome::intercom_hybrid {

/// @brief Microphone that removes our own TX from the audio line: out = line - k * reference.
/// The source must deliver two 16-bit channels: [line, reference]. The output is mono 16-bit at the source's sample
/// rate. Processing runs in the source microphone's data callback, so it needs no task or ring buffer of its own.
class IntercomHybridMicrophone final : public Component, public microphone::Microphone {
 public:
  explicit IntercomHybridMicrophone(microphone::MicrophoneSource *source) : source_(source) {}

  void setup() override;
  void loop() override;
  void dump_config() override;

  void start() override;
  void stop() override;

  /// @brief Echo ratio k; safe to change at any time, e.g. from a template number.
  void set_echo_ratio(float echo_ratio) { this->echo_ratio_.store(echo_ratio); }
  float get_echo_ratio() const { return this->echo_ratio_.load(); }
  void set_voice_filter(bool enabled) { this->voice_filter_enabled_ = enabled; }
  void set_output_gain(float gain) { this->output_gain_ = gain; }

 protected:
  /// @brief Subtracts the reference from the line and passes the result to the data callbacks. Source task only.
  void process_audio_(const microphone::AudioCapture &capture);

  microphone::MicrophoneSource *source_;
  // Reused for every chunk so processing does not allocate
  std::vector<uint8_t> output_buffer_;

  std::atomic<float> echo_ratio_{0.5f};

  VoiceFilter voice_filter_;
  float output_gain_{1.0f};
  bool voice_filter_enabled_{false};

  uint8_t active_listeners_{0};
  bool format_warned_{false};
};

}  // namespace esphome::intercom_hybrid

#endif  // USE_ESP32
