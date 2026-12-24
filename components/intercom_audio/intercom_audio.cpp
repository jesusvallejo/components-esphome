#include "intercom_audio.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <lwip/sockets.h>

namespace esphome::intercom_audio {

static const char *const TAG = "intercom_audio";

static constexpr size_t STREAM_BUFFER_SIZE = 16 * 1024;  // ~0.5 s at 16 kHz

void IntercomAudio::setup() {
  this->buf_ = xStreamBufferCreate(STREAM_BUFFER_SIZE, 1);
  if (this->buf_ == nullptr) {
    this->mark_failed(LOG_STR("Not enough memory for the stream buffer"));
    return;
  }

#ifdef USE_INTERCOM_AUDIO_ADC
  adc_unit_t unit;
  if (adc_continuous_io_to_channel(this->gpio_, &unit, &this->channel_) != ESP_OK || unit != ADC_UNIT_1) {
    ESP_LOGE(TAG, "GPIO%d is not an ADC1 pin", this->gpio_);
    this->mark_failed();
    return;
  }
#endif

#ifdef USE_INTERCOM_AUDIO_MICROPHONE
  this->microphone_source_->add_data_callback([this](const microphone::AudioCapture &capture) {
    this->microphone_sample_rate_.store(capture.stream_info.get_sample_rate(), std::memory_order_relaxed);
    this->push_samples_(reinterpret_cast<const int16_t *>(capture.data.data()), capture.data.size() / sizeof(int16_t));
  });
#endif

#ifdef USE_INTERCOM_AUDIO_SPEAKER
  this->speaker_->set_audio_stream_info(audio::AudioStreamInfo(16, 1, this->udp_sample_rate_));
  xTaskCreate(udp_task, "ia_udp", 4096, this, 5, nullptr);
#endif

#ifdef USE_INTERCOM_AUDIO_ADC
  xTaskCreate(adc_task, "ia_adc", 4096, this, 6, nullptr);
#endif
  xTaskCreate(server_task, "ia_http", 4096, this, 3, nullptr);
}

void IntercomAudio::loop() {
#ifdef USE_INTERCOM_AUDIO_MICROPHONE
  // Capture while someone listens, or all the time when the level sensor needs it
  const bool want = this->streaming_ || this->level_sensor_ != nullptr;
  if (want && !this->microphone_started_) {
    this->microphone_source_->start();
    this->microphone_started_ = true;
  } else if (!want && this->microphone_started_) {
    this->microphone_source_->stop();
    this->microphone_started_ = false;
  }
#else
  this->disable_loop();
#endif
}

void IntercomAudio::push_samples_(const int16_t *pcm, size_t count) {
  for (size_t i = 0; i < count; i++) {
    const int32_t s = pcm[i];
    this->acc_min_ = std::min(this->acc_min_, s);
    this->acc_max_ = std::max(this->acc_max_, s);
    this->acc_sum_sq_ += static_cast<double>(s) * s;
  }
  this->acc_count_ += count;

  if (this->streaming_ && count) {
    const size_t bytes = count * sizeof(int16_t);
    const size_t sent = xStreamBufferSend(this->buf_, pcm, bytes, 0);
    this->stat_dropped_ += bytes - sent;
  }

  const uint32_t now = millis();
  if (now - this->acc_t0_ >= 1000) {
    this->stat_rate_ = this->acc_count_ * 1000ULL / (now - this->acc_t0_);
    this->stat_min_ = this->acc_min_;
    this->stat_max_ = this->acc_max_;
    this->stat_rms_ = this->acc_count_ ? static_cast<float>(std::sqrt(this->acc_sum_sq_ / this->acc_count_)) : 0.0f;
    this->acc_count_ = 0;
    this->acc_sum_sq_ = 0;
    this->acc_min_ = INT16_MAX;
    this->acc_max_ = INT16_MIN;
    this->acc_t0_ = now;
  }
}

uint32_t IntercomAudio::stream_sample_rate_() const {
#ifdef USE_INTERCOM_AUDIO_MICROPHONE
  const uint32_t rate = this->microphone_sample_rate_.load(std::memory_order_relaxed);
  if (rate != 0)
    return rate;
  return this->microphone_source_->get_audio_stream_info().get_sample_rate();
#else
  // Use the measured rate (rounded to 100 Hz) so playback pitch is right.
  const uint32_t measured = this->stat_rate_;
  return measured > 1000 ? (measured + 50) / 100 * 100 : this->sample_rate_;
#endif
}

// ------------------------------------------------------------------ ADC source (ESP32-C3 bench board)

#ifdef USE_INTERCOM_AUDIO_ADC

#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2
static constexpr adc_digi_output_format_t ADC_FORMAT = ADC_DIGI_OUTPUT_FORMAT_TYPE1;
static inline uint16_t adc_data(const adc_digi_output_data_t *p) { return p->type1.data; }
#else
static constexpr adc_digi_output_format_t ADC_FORMAT = ADC_DIGI_OUTPUT_FORMAT_TYPE2;
static inline uint16_t adc_data(const adc_digi_output_data_t *p) { return p->type2.data; }
#endif

static constexpr size_t FRAME_SAMPLES = 256;
static constexpr size_t FRAME_BYTES = FRAME_SAMPLES * SOC_ADC_DIGI_RESULT_BYTES;

void IntercomAudio::adc_task(void *arg) {
  auto *self = static_cast<IntercomAudio *>(arg);

  adc_continuous_handle_cfg_t hcfg = {};
  hcfg.max_store_buf_size = FRAME_BYTES * 4;
  hcfg.conv_frame_size = FRAME_BYTES;
  adc_digi_pattern_config_t pattern = {};
  pattern.atten = ADC_ATTEN_DB_12;  // ~0..2.5 V on the C3
  pattern.channel = self->channel_;
  pattern.unit = ADC_UNIT_1;
  pattern.bit_width = SOC_ADC_DIGI_MAX_BITWIDTH;
  adc_continuous_config_t cfg = {};
  cfg.pattern_num = 1;
  cfg.adc_pattern = &pattern;
  cfg.sample_freq_hz = self->sample_rate_;
  cfg.conv_mode = ADC_CONV_SINGLE_UNIT_1;
  cfg.format = ADC_FORMAT;
  if (adc_continuous_new_handle(&hcfg, &self->adc_) != ESP_OK || adc_continuous_config(self->adc_, &cfg) != ESP_OK ||
      adc_continuous_start(self->adc_) != ESP_OK) {
    ESP_LOGE(TAG, "ADC continuous setup failed");
    vTaskDelete(nullptr);
    return;
  }

  static uint8_t raw[FRAME_BYTES];
  static int16_t pcm[FRAME_SAMPLES];
  float x_prev = 2048, y_prev = 0;  // DC-blocking high-pass state

  for (;;) {
    uint32_t got = 0;
    if (adc_continuous_read(self->adc_, raw, FRAME_BYTES, &got, ADC_MAX_DELAY) != ESP_OK) {
      vTaskDelay(1);
      continue;
    }
    size_t n = 0;
    for (uint32_t i = 0; i + SOC_ADC_DIGI_RESULT_BYTES <= got; i += SOC_ADC_DIGI_RESULT_BYTES) {
      // y[n] = x[n] - x[n-1] + a*y[n-1]: removes the bias point (~10 Hz corner)
      const float x = adc_data(reinterpret_cast<adc_digi_output_data_t *>(&raw[i]));
      const float y = x - x_prev + 0.996f * y_prev;
      x_prev = x;
      y_prev = y;
      pcm[n++] = static_cast<int16_t>(std::max(-32768.0f, std::min(32767.0f, y * self->gain_)));
    }
    self->push_samples_(pcm, n);
  }
}

#endif  // USE_INTERCOM_AUDIO_ADC

// ------------------------------------------------------------------ UDP → speaker (audio out)

#ifdef USE_INTERCOM_AUDIO_SPEAKER

void IntercomAudio::udp_task(void *arg) {
  auto *self = static_cast<IntercomAudio *>(arg);

  const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(self->udp_port_);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (sock < 0 || bind(sock, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
    ESP_LOGE(TAG, "Cannot listen on UDP port %u", self->udp_port_);
    if (sock >= 0)
      close(sock);
    vTaskDelete(nullptr);
    return;
  }

  static uint8_t packet[1472];  // one Ethernet-sized datagram; go2rtc sends 640 bytes (20 ms)
  for (;;) {
    const int n = recv(sock, packet, sizeof(packet), 0);
    if (n <= 0)
      continue;
    const size_t len = static_cast<size_t>(n) & ~static_cast<size_t>(1);  // whole 16-bit samples only
    self->stat_udp_packets_++;
    // The speaker starts itself on the first write and stops after its own timeout once we go quiet
    const size_t written = self->speaker_->play(packet, len, pdMS_TO_TICKS(20));
    self->stat_udp_dropped_ += len - written;
  }
}

#endif  // USE_INTERCOM_AUDIO_SPEAKER

// ------------------------------------------------------------------ HTTP (audio in)

static bool send_all(int sock, const void *data, size_t len) {
  const auto *p = static_cast<const uint8_t *>(data);
  while (len) {
    const int r = send(sock, p, len, 0);
    if (r <= 0)
      return false;
    p += r;
    len -= r;
  }
  return true;
}

static bool send_str(int sock, const char *s) { return send_all(sock, s, strlen(s)); }

struct StreamArgs {
  IntercomAudio *self;
  int sock;
};

void IntercomAudio::stream_to(int sock) {
  int one = 1;
  setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  struct timeval tv = {.tv_sec = 3, .tv_usec = 0};  // drop clients that stop reading
  setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  const uint32_t rate = this->stream_sample_rate_();

  uint8_t h[44];
  auto le32 = [&](int o, uint32_t v) {
    h[o] = v;
    h[o + 1] = v >> 8;
    h[o + 2] = v >> 16;
    h[o + 3] = v >> 24;
  };
  auto le16 = [&](int o, uint16_t v) {
    h[o] = v;
    h[o + 1] = v >> 8;
  };
  memcpy(h, "RIFF", 4);
  le32(4, 0xFFFFFFFF);  // unknown length: streaming
  memcpy(h + 8, "WAVEfmt ", 8);
  le32(16, 16);
  le16(20, 1);  // PCM
  le16(22, 1);  // mono
  le32(24, rate);
  le32(28, rate * 2);
  le16(32, 2);
  le16(34, 16);
  memcpy(h + 36, "data", 4);
  le32(40, 0xFFFFFFFF);

  bool ok = send_str(sock, "HTTP/1.1 200 OK\r\nContent-Type: audio/wav\r\nCache-Control: no-cache\r\n"
                           "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n") &&
            send_all(sock, h, sizeof(h));

  xStreamBufferReset(this->buf_);
  this->streaming_ = true;
  this->enable_loop_soon_any_context();  // start the microphone, if any
  ESP_LOGI(TAG, "Audio client connected");

  static uint8_t chunk[2048];
  while (ok) {
    const size_t n = xStreamBufferReceive(this->buf_, chunk, sizeof(chunk), pdMS_TO_TICKS(500));
    if (n)
      ok = send_all(sock, chunk, n);
  }

  this->streaming_ = false;
  this->enable_loop_soon_any_context();  // stop the microphone, if no longer needed
  ESP_LOGI(TAG, "Audio client disconnected");
}

void IntercomAudio::server_task(void *arg) {
  auto *self = static_cast<IntercomAudio *>(arg);

  const int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  int one = 1;
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(self->port_);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(srv, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 || listen(srv, 2) != 0) {
    ESP_LOGE(TAG, "Cannot listen on port %u", self->port_);
    close(srv);
    vTaskDelete(nullptr);
    return;
  }

  for (;;) {
    const int sock = accept(srv, nullptr, nullptr);
    if (sock < 0) {
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char req[128] = {};
    recv(sock, req, sizeof(req) - 1, 0);  // first line is all we need

    if (strncmp(req, "GET /audio.wav", 14) == 0) {
      if (self->streaming_) {
        send_str(sock, "HTTP/1.1 503 Busy\r\nConnection: close\r\n\r\nalready streaming\n");
        close(sock);
      } else {
        // Stream from its own task so /status keeps answering meanwhile.
        auto *a = new StreamArgs{self, sock};
        xTaskCreate(
            [](void *p) {
              auto *a = static_cast<StreamArgs *>(p);
              a->self->stream_to(a->sock);
              close(a->sock);
              delete a;
              vTaskDelete(nullptr);
            },
            "ia_stream", 4096, a, 4, nullptr);
      }
    } else if (strncmp(req, "GET /status", 11) == 0) {
      char body[224];
      uint32_t udp_packets = 0, udp_dropped = 0;
#ifdef USE_INTERCOM_AUDIO_SPEAKER
      udp_packets = self->stat_udp_packets_;
      udp_dropped = self->stat_udp_dropped_;
#endif
      snprintf(body, sizeof(body),
               "{\"rate\":%" PRIu32 ",\"min\":%" PRId32 ",\"max\":%" PRId32
               ",\"rms\":%.1f,\"streaming\":%s,\"dropped\":%" PRIu32 ",\"udp_packets\":%" PRIu32
               ",\"udp_dropped\":%" PRIu32 "}",
               self->stat_rate_.load(), self->stat_min_.load(), self->stat_max_.load(), self->stat_rms_.load(),
               self->streaming_ ? "true" : "false", self->stat_dropped_.load(), udp_packets, udp_dropped);
      char hdr[128];
      snprintf(hdr, sizeof(hdr),
               "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %u\r\n"
               "Connection: close\r\n\r\n",
               static_cast<unsigned>(strlen(body)));
      send_str(sock, hdr);
      send_str(sock, body);
      close(sock);
    } else {
      send_str(sock, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
                     "<!DOCTYPE html><html><body style='font-family:sans-serif'>"
                     "<h3>Intercom audio</h3><audio controls src='/audio.wav'></audio><pre id=s></pre>"
                     "<script>setInterval(()=>fetch('/status').then(r=>r.text())"
                     ".then(t=>s.textContent=t),1000)</script></body></html>");
      close(sock);
    }
  }
}

// ------------------------------------------------------------------ ESPHome

void IntercomAudio::update() {
  if (this->level_sensor_ != nullptr)
    this->level_sensor_->publish_state(this->stat_rms_);
  ESP_LOGV(TAG, "rate=%" PRIu32 " min=%" PRId32 " max=%" PRId32 " rms=%.1f", this->stat_rate_.load(),
           this->stat_min_.load(), this->stat_max_.load(), this->stat_rms_.load());
}

void IntercomAudio::dump_config() {
  ESP_LOGCONFIG(TAG, "Intercom audio:");
#ifdef USE_INTERCOM_AUDIO_ADC
  ESP_LOGCONFIG(TAG,
                "  Source: GPIO%d (ADC1 channel %d)\n"
                "  Sample rate: %" PRIu32 " Hz, gain: %.1f",
                this->gpio_, static_cast<int>(this->channel_), this->sample_rate_, this->gain_);
#endif
#ifdef USE_INTERCOM_AUDIO_MICROPHONE
  ESP_LOGCONFIG(TAG, "  Source: microphone, %" PRIu32 " Hz",
                this->microphone_source_->get_audio_stream_info().get_sample_rate());
#endif
  ESP_LOGCONFIG(TAG, "  Stream: http://<device>:%u/audio.wav", this->port_);
#ifdef USE_INTERCOM_AUDIO_SPEAKER
  ESP_LOGCONFIG(TAG, "  Return audio: UDP port %u, s16le mono %" PRIu32 " Hz -> speaker", this->udp_port_,
                this->udp_sample_rate_);
#endif
  LOG_SENSOR("  ", "Level", this->level_sensor_);
}

}  // namespace esphome::intercom_audio
