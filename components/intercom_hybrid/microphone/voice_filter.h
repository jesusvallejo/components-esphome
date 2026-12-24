#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace esphome::intercom_hybrid {

/// @brief Makes the door panel's voice clearer: removes mains hum, cuts bass, lifts treble, then gain + limiter.
/// Plain C++ with no ESPHome dependencies, so it can be tested on a PC against a recording.
class VoiceFilter {
 public:
  void setup(uint32_t sample_rate, float gain) {
    this->gain_ = gain;
    this->mains_.assign(sample_rate / 50, 0.0f);  // one 50 Hz period
    this->pos_ = 0;
    this->envelope_ = 0.0f;
    this->release_ = std::exp(-1.0f / (0.2f * sample_rate));
    this->high_pass_1_.high_pass(sample_rate, 250.0f, 0.5412f);  // 4th order Butterworth
    this->high_pass_2_.high_pass(sample_rate, 250.0f, 1.3066f);
    this->treble_.high_pass(sample_rate, 1000.0f, 0.7071f);
    this->low_pass_.low_pass(sample_rate, 3800.0f, 0.7071f);
  }

  float process(float x) {
    // Running average of each point of the mains cycle (~0.4 s): only what repeats every 20 ms is removed
    float &mains = this->mains_[this->pos_];
    mains += 0.05f * (x - mains);
    x -= mains;
    if (++this->pos_ == this->mains_.size())
      this->pos_ = 0;

    x = this->high_pass_2_.process(this->high_pass_1_.process(x));
    x += 1.5f * this->treble_.process(x);
    x = this->low_pass_.process(x) * this->gain_;

    // Peak limiter: instant attack, 0.2 s release
    this->envelope_ = std::max(std::fabs(x), this->envelope_ * this->release_);
    return this->envelope_ > LIMIT ? x * (LIMIT / this->envelope_) : x;
  }

 protected:
  static constexpr float LIMIT = 28000.0f;

  struct Biquad {
    float b0{1}, b1{0}, b2{0}, a1{0}, a2{0}, z1{0}, z2{0};
    void high_pass(float rate, float freq, float q) { this->design_(rate, freq, q, true); }
    void low_pass(float rate, float freq, float q) { this->design_(rate, freq, q, false); }
    float process(float x) {
      const float y = this->b0 * x + this->z1;
      this->z1 = this->b1 * x - this->a1 * y + this->z2;
      this->z2 = this->b2 * x - this->a2 * y;
      return y;
    }

   protected:
    void design_(float rate, float freq, float q, bool high) {
      const float w = 2.0f * 3.14159265f * freq / rate;
      const float c = std::cos(w), alpha = std::sin(w) / (2.0f * q), a0 = 1.0f + alpha;
      const float edge = high ? (1.0f + c) : (1.0f - c);
      this->b0 = this->b2 = edge / 2.0f / a0;
      this->b1 = (high ? -edge : edge) / a0;
      this->a1 = -2.0f * c / a0;
      this->a2 = (1.0f - alpha) / a0;
      this->z1 = this->z2 = 0.0f;
    }
  };

  std::vector<float> mains_;
  size_t pos_{0};
  float gain_{1.0f};
  float envelope_{0.0f};
  float release_{0.0f};
  Biquad high_pass_1_, high_pass_2_, treble_, low_pass_;
};

}  // namespace esphome::intercom_hybrid
