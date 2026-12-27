#include "golmar_uno.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cinttypes>

namespace esphome {
namespace golmar_uno {

static const char *const TAG = "golmar_uno";

// The handset stops ringing after 45 s and hangs up after 90 s
static constexpr uint32_t RING_TIMEOUT_MS = 45000;
static constexpr uint32_t CALL_LIMIT_MS = 90000;
// The panel howls if it opens the audio before our load is on the line, or after it is gone
static constexpr uint32_t TALK_SETTLE_MS = 300;
static constexpr uint32_t BUS_IDLE_MS = 20;
static constexpr uint32_t RETRY_MS = 100;
static constexpr uint8_t MAX_ATTEMPTS = 3;

void GolmarUnoComponent::setup() {
  if (this->talk_pin_ != nullptr) {
    this->talk_pin_->setup();
    this->talk_pin_->digital_write(false);
  }

#ifdef USE_BINARY_SENSOR
  if (this->calling_alert_binary_sensor_ != nullptr) {
    this->calling_alert_binary_sensor_->publish_state(false);
  }
#endif

#ifdef USE_LOCK
  if (this->door_lock_ != nullptr) {
    this->door_lock_->publish_state(lock::LockState::LOCK_STATE_LOCKED);
  }
#endif
}

void GolmarUnoComponent::loop() {
  uint8_t byte;
  while (this->available() && this->read_byte(&byte)) {
    this->last_rx_ms_ = millis();
    std::copy(this->frame_.begin() + 1, this->frame_.end(), this->frame_.begin());
    this->frame_.back() = byte;
    this->handle_frame_();
  }
}

void GolmarUnoComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "Golmar UNO:");
  ESP_LOGCONFIG(TAG, "  Intercom ID: 0x%02X", this->intercom_id_);
  ESP_LOGCONFIG(TAG, "  Concierge ID: 0x%02X", this->concierge_id_);
  ESP_LOGCONFIG(TAG, "  Call Alert Duration: %" PRIu32 "ms", this->call_alert_duration_ms_);
  ESP_LOGCONFIG(TAG, "  Unlock Timeout: %" PRIu32 "ms", this->unlock_timeout_ms_);
  ESP_LOGCONFIG(TAG, "  Command Delay: %" PRIu32 "ms", this->command_delay_ms_);
  LOG_PIN("  Talk Pin: ", this->talk_pin_);
#ifdef USE_BINARY_SENSOR
  LOG_BINARY_SENSOR("  ", "Incoming Call", this->calling_alert_binary_sensor_);
#endif
#ifdef USE_BUTTON
  LOG_BUTTON("  ", "Unlock Door", this->unlock_door_button_);
#endif
#ifdef USE_SWITCH
  LOG_SWITCH("  ", "Unlock Door", this->unlock_door_switch_);
#endif
#ifdef USE_LOCK
  LOG_LOCK("  ", "Door Lock", this->door_lock_);
#endif
}

void GolmarUnoComponent::handle_frame_() {
  // The bus is a shared line, so our own frames come back too; the call state tells them apart
  if (this->frame_[0] != NO_ADDRESS || this->frame_[1] != NO_ADDRESS)
    return;
  const uint8_t address = this->frame_[2];
  const uint8_t command = this->frame_[3];

  if (address == NO_ADDRESS && command == CLEAR_BUS_COMMAND) {
    if (this->call_state_ != CallState::IDLE) {
      ESP_LOGD(TAG, "Call ended by the panel");
      this->end_call_();
    }
  } else if (address == this->intercom_id_ && command == INTERCOM_CALL_COMMAND) {
    this->on_incoming_call_();
  } else if (address == this->intercom_id_ && command == INTERCOM_ANSWER_COMMAND) {
    if (this->call_state_ == CallState::RINGING) {
      ESP_LOGD(TAG, "Call answered by another handset");
      this->end_call_();
    }
  } else if (address == this->intercom_id_ && command == CONFIRM_COMMAND &&
             this->call_state_ == CallState::ANSWERING) {
    this->on_answer_confirm_();
  } else if (address == this->intercom_id_ && command == CONFIRM_COMMAND &&
             this->unlock_state_ == UnlockState::WAITING_IN_CALL_CONFIRM) {
    this->on_in_call_unlock_confirm_();
  } else if (address == this->concierge_id_ && command == CONFIRM_COMMAND) {
    this->on_concierge_confirm();
  } else {
    return;
  }
  this->frame_.fill(0xFF);
}

void GolmarUnoComponent::on_incoming_call_() {
  ESP_LOGD(TAG, "Incoming call detected");
#ifdef USE_BINARY_SENSOR
  if (this->calling_alert_binary_sensor_ != nullptr) {
    this->calling_alert_binary_sensor_->publish_state(true);
    this->set_timeout("call_alert_off", this->call_alert_duration_ms_,
                      [this]() { this->calling_alert_binary_sensor_->publish_state(false); });
  }
#endif
  if (this->call_state_ != CallState::IDLE && this->call_state_ != CallState::RINGING)
    return;
  const bool new_call = this->call_state_ == CallState::IDLE;
  this->call_state_ = CallState::RINGING;
  this->set_timeout("ring_timeout", RING_TIMEOUT_MS, [this]() { this->end_call_(); });
  if (new_call)
    this->call_trigger_.trigger();
}

void GolmarUnoComponent::answer() {
  if (this->call_state_ != CallState::RINGING || this->is_unlock_in_progress()) {
    ESP_LOGW(TAG, "No incoming call to answer");
    return;
  }
  this->call_state_ = CallState::ANSWERING;
  this->answer_attempts_ = 0;
  this->cancel_timeout("ring_timeout");
  this->set_talk_(true);
  this->set_timeout("answer", TALK_SETTLE_MS, [this]() { this->send_answer_(); });
}

void GolmarUnoComponent::send_answer_() {
  if (millis() - this->last_rx_ms_ < BUS_IDLE_MS) {
    this->set_timeout("answer", BUS_IDLE_MS, [this]() { this->send_answer_(); });
    return;
  }
  if (this->answer_attempts_ == MAX_ATTEMPTS) {
    ESP_LOGW(TAG, "The panel did not confirm the answer");
    this->hang_up();
    return;
  }
  ++this->answer_attempts_;
  this->write_payload(INTERCOM_ADDRESS1, INTERCOM_ADDRESS2, this->intercom_id_, INTERCOM_ANSWER_COMMAND);
  this->set_timeout("answer", RETRY_MS, [this]() { this->send_answer_(); });
}

void GolmarUnoComponent::on_answer_confirm_() {
  ESP_LOGD(TAG, "Call answered");
  this->cancel_timeout("answer");
  this->call_state_ = CallState::IN_CALL;
  this->set_timeout("call_limit", CALL_LIMIT_MS, [this]() {
    ESP_LOGD(TAG, "Call time limit reached");
    this->hang_up();
  });
}

void GolmarUnoComponent::hang_up() {
  if (this->call_state_ == CallState::ANSWERING || this->call_state_ == CallState::IN_CALL)
    this->clear_bus();
  this->end_call_();
}

void GolmarUnoComponent::end_call_() {
  if (this->call_state_ == CallState::IDLE)
    return;
  this->call_state_ = CallState::IDLE;
  this->cancel_timeout("ring_timeout");
  this->cancel_timeout("answer");
  this->cancel_timeout("call_limit");
  this->release_line_();
  this->call_end_trigger_.trigger();
}

void GolmarUnoComponent::set_talk_(bool on) {
  this->cancel_timeout("talk_off");
  if (this->talk_pin_ != nullptr)
    this->talk_pin_->digital_write(on);
}

void GolmarUnoComponent::release_line_() {
  this->set_timeout("talk_off", TALK_SETTLE_MS, [this]() { this->set_talk_(false); });
}

void GolmarUnoComponent::on_concierge_confirm() {
  switch (this->unlock_state_) {
    case UnlockState::WAITING_CALL_CONFIRM:
      // First confirmation received - send unlock command
      this->cancel_timeout("unlock_call_timeout");
      this->unlock_state_ = UnlockState::WAITING_UNLOCK_CONFIRM;
      
      this->set_timeout("send_unlock_cmd", this->command_delay_ms_, [this]() {
        this->write_concierge_command(CONCIERGE_UNLOCK_COMMAND);
        
        // Set timeout for unlock confirmation
        this->set_timeout("unlock_confirm_timeout", this->unlock_timeout_ms_, [this]() {
          if (this->unlock_state_ == UnlockState::WAITING_UNLOCK_CONFIRM) {
            this->finish_unlock_sequence(false);
          }
        });
      });
      break;

    case UnlockState::WAITING_UNLOCK_CONFIRM:
      // Second confirmation received - door unlocked!
      this->cancel_timeout("unlock_confirm_timeout");
      this->finish_unlock_sequence(true);
      break;

    case UnlockState::WAITING_IN_CALL_CONFIRM:
    case UnlockState::IDLE:
      // Unexpected confirmation - ignore
      ESP_LOGD(TAG, "Unexpected concierge confirmation, ignoring");
      break;
  }
}

void GolmarUnoComponent::write_payload(uint8_t address1, uint8_t address2,
                                        uint8_t address3, uint8_t command) {
  ESP_LOGV(TAG, "Writing payload: 0x%02X 0x%02X 0x%02X 0x%02X", address1, address2, address3, command);
  const std::array<uint8_t, PAYLOAD_SIZE> payload = {address1, address2, address3, command};
  this->write_array(payload.data(), payload.size());
}

void GolmarUnoComponent::write_concierge_command(uint8_t command) {
  ESP_LOGD(TAG, "Sending concierge command: 0x%02X", command);
  this->write_payload(CONCIERGE_ADDRESS1, CONCIERGE_ADDRESS2, this->concierge_id_, command);
}

void GolmarUnoComponent::clear_bus() {
  ESP_LOGD(TAG, "Clearing bus");
  this->write_payload(NO_ADDRESS, NO_ADDRESS, NO_ADDRESS, CLEAR_BUS_COMMAND);
}

void GolmarUnoComponent::finish_unlock_sequence(bool success) {
  this->unlock_state_ = UnlockState::IDLE;
  
  // Always clear the bus after unlock sequence completes
  this->set_timeout("cleanup_bus", this->command_delay_ms_, [this]() {
    this->clear_bus();
    this->release_line_();
  });

  if (success) {
    ESP_LOGI(TAG, "Door unlocked successfully");
#ifdef USE_LOCK
    if (this->door_lock_ != nullptr) {
      this->door_lock_->publish_state(lock::LockState::LOCK_STATE_UNLOCKED);
    }
#endif
  } else {
    this->on_communication_error();
  }
}

void GolmarUnoComponent::on_communication_error() {
  ESP_LOGE(TAG, "Communication error: No confirmation received");
#ifdef USE_LOCK
  if (this->door_lock_ != nullptr) {
    this->door_lock_->publish_state(lock::LockState::LOCK_STATE_JAMMED);
  }
#endif
}

void GolmarUnoComponent::unlock() {
  if (this->unlock_state_ != UnlockState::IDLE) {
    ESP_LOGW(TAG, "Unlock sequence already in progress, ignoring request");
    return;
  }

  ESP_LOGI(TAG, "Starting unlock sequence");

#ifdef USE_LOCK
  if (this->door_lock_ != nullptr) {
    this->door_lock_->publish_state(lock::LockState::LOCK_STATE_UNLOCKING);
  }
#endif

  if (this->call_state_ == CallState::IN_CALL) {
    this->unlock_state_ = UnlockState::WAITING_IN_CALL_CONFIRM;
    this->unlock_attempts_ = 0;
    this->send_in_call_unlock_();
  } else {
    this->unlock_as_concierge_();
  }
}

void GolmarUnoComponent::send_in_call_unlock_() {
  if (millis() - this->last_rx_ms_ < BUS_IDLE_MS) {
    this->set_timeout("in_call_unlock", BUS_IDLE_MS, [this]() { this->send_in_call_unlock_(); });
    return;
  }
  if (this->unlock_attempts_ == MAX_ATTEMPTS) {
    ESP_LOGW(TAG, "The panel did not confirm the in-call unlock, unlocking as the concierge");
    this->unlock_as_concierge_();
    return;
  }
  ++this->unlock_attempts_;
  this->write_payload(INTERCOM_ADDRESS1, INTERCOM_ADDRESS2, this->intercom_id_, INTERCOM_UNLOCK_COMMAND);
  this->set_timeout("in_call_unlock", RETRY_MS, [this]() { this->send_in_call_unlock_(); });
}

void GolmarUnoComponent::on_in_call_unlock_confirm_() {
  ESP_LOGI(TAG, "Door unlocked during the call");
  this->cancel_timeout("in_call_unlock");
  this->unlock_state_ = UnlockState::IDLE;
#ifdef USE_LOCK
  if (this->door_lock_ != nullptr) {
    this->door_lock_->publish_state(lock::LockState::LOCK_STATE_UNLOCKED);
  }
#endif
}

void GolmarUnoComponent::unlock_as_concierge_() {
  // Step 1: Clear the bus first, which also cuts any call. The panel opens its audio during the sequence
  this->end_call_();
  this->set_talk_(true);
  this->clear_bus();
  this->unlock_state_ = UnlockState::WAITING_CALL_CONFIRM;

  // Step 2: After clearing bus, send call command to concierge
  this->set_timeout("send_call_cmd", this->command_delay_ms_, [this]() {
    this->write_concierge_command(CONCIERGE_CALL_COMMAND);

    // Set timeout for call confirmation
    this->set_timeout("unlock_call_timeout", this->unlock_timeout_ms_, [this]() {
      if (this->unlock_state_ == UnlockState::WAITING_CALL_CONFIRM) {
        this->finish_unlock_sequence(false);
      }
    });
  });
}

}  // namespace golmar_uno
}  // namespace esphome
