#pragma once

#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/components/sensor/sensor.h"

#ifdef USE_INTERCOM_AUDIO_MICROPHONE
#include "esphome/components/microphone/microphone_source.h"
#endif
#ifdef USE_INTERCOM_AUDIO_SPEAKER
#include "esphome/components/speaker/speaker.h"
#endif
#ifdef USE_INTERCOM_AUDIO_ADC
#include <esp_adc/adc_continuous.h>
#endif

#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/stream_buffer.h>

namespace esphome::intercom_audio {

/// Two-way door audio for Home Assistant (through go2rtc).
///  - Audio in: serves the source as an endless 16-bit mono WAV stream at http://<device>:<port>/audio.wav
///    (one listener at a time). The source is an ADC1 pin or an ESPHome microphone.
///  - Audio out (optional): plays raw s16le mono PCM received on a UDP port on an ESPHome speaker.
/// Also publishes the RMS level of the audio in as a sensor.
class IntercomAudio : public PollingComponent {
 public:
  void set_port(uint16_t port) { this->port_ = port; }
#ifdef USE_INTERCOM_AUDIO_ADC
  void set_gpio(int gpio) { this->gpio_ = gpio; }
  void set_sample_rate(uint32_t rate) { this->sample_rate_ = rate; }
  void set_gain(float gain) { this->gain_ = gain; }
#endif
#ifdef USE_INTERCOM_AUDIO_MICROPHONE
  void set_microphone_source(microphone::MicrophoneSource *source) { this->microphone_source_ = source; }
#endif
#ifdef USE_INTERCOM_AUDIO_SPEAKER
  void set_speaker(speaker::Speaker *speaker) { this->speaker_ = speaker; }
  void set_udp_port(uint16_t port) { this->udp_port_ = port; }
  void set_udp_sample_rate(uint32_t rate) { this->udp_sample_rate_ = rate; }
#endif
  void set_level_sensor(sensor::Sensor *s) { this->level_sensor_ = s; }

  void setup() override;
  void loop() override;
  void update() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

 protected:
  /// Queues PCM for the HTTP client (if any) and updates the stats. Called from the audio source's task.
  void push_samples_(const int16_t *pcm, size_t count);
  /// Sample rate of the stream we serve: measured for the ADC, exact for a microphone.
  uint32_t stream_sample_rate_() const;

  static void server_task(void *arg);
  void stream_to(int sock);

  uint16_t port_{8080};
  sensor::Sensor *level_sensor_{nullptr};
  StreamBufferHandle_t buf_{nullptr};
  std::atomic<bool> streaming_{false};

#ifdef USE_INTERCOM_AUDIO_ADC
  static void adc_task(void *arg);
  int gpio_{3};
  uint32_t sample_rate_{16000};
  float gain_{16.0f};
  adc_continuous_handle_t adc_{nullptr};
  adc_channel_t channel_{};
#endif

#ifdef USE_INTERCOM_AUDIO_MICROPHONE
  microphone::MicrophoneSource *microphone_source_{nullptr};
  std::atomic<uint32_t> microphone_sample_rate_{0};
  bool microphone_started_{false};  // Main loop only
#endif

#ifdef USE_INTERCOM_AUDIO_SPEAKER
  static void udp_task(void *arg);
  speaker::Speaker *speaker_{nullptr};
  uint16_t udp_port_{8081};
  uint32_t udp_sample_rate_{16000};
  std::atomic<uint32_t> stat_udp_packets_{0};
  std::atomic<uint32_t> stat_udp_dropped_{0};
#endif

  // Stats, refreshed about once per second by the audio source's task
  std::atomic<uint32_t> stat_rate_{0};
  std::atomic<int32_t> stat_min_{0};
  std::atomic<int32_t> stat_max_{0};
  std::atomic<float> stat_rms_{0};
  std::atomic<uint32_t> stat_dropped_{0};
  // Accumulators for the stats, audio source's task only
  uint32_t acc_count_{0};
  uint32_t acc_t0_{0};
  int32_t acc_min_{INT16_MAX};
  int32_t acc_max_{INT16_MIN};
  double acc_sum_sq_{0};
};

}  // namespace esphome::intercom_audio
