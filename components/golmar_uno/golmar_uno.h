#pragma once

#include <array>

#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/hal.h"
#include "esphome/components/uart/uart.h"

#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif

#ifdef USE_BUTTON
#include "esphome/components/button/button.h"
#endif

#ifdef USE_SWITCH
#include "esphome/components/switch/switch.h"
#endif

#ifdef USE_LOCK
#include "esphome/components/lock/lock.h"
#endif

namespace esphome {
namespace golmar_uno {

/// Golmar UNO protocol payload size
static constexpr size_t PAYLOAD_SIZE = 4;

/// Static/fixed addresses and commands used by the Golmar UNO protocol
static constexpr uint8_t NO_ADDRESS = 0x00;
static constexpr uint8_t CLEAR_BUS_COMMAND = 0x11;
static constexpr uint8_t CONFIRM_COMMAND = 0x01;

static constexpr uint8_t INTERCOM_ADDRESS1 = NO_ADDRESS;
static constexpr uint8_t INTERCOM_ADDRESS2 = NO_ADDRESS;
static constexpr uint8_t INTERCOM_CALL_COMMAND = 0x37;
static constexpr uint8_t INTERCOM_ANSWER_COMMAND = 0x10;
static constexpr uint8_t INTERCOM_UNLOCK_COMMAND = 0x90;

static constexpr uint8_t CONCIERGE_ADDRESS1 = NO_ADDRESS;
static constexpr uint8_t CONCIERGE_ADDRESS2 = NO_ADDRESS;
static constexpr uint8_t CONCIERGE_CALL_COMMAND = 0x22;
static constexpr uint8_t CONCIERGE_UNLOCK_COMMAND = 0x90;

/// Default duration for call alert in milliseconds
static constexpr uint32_t DEFAULT_CALL_ALERT_DURATION_MS = 2000;
/// Minimum delay between commands in milliseconds (protocol requirement)
static constexpr uint32_t MIN_COMMAND_DELAY_MS = 500;
/// Default timeout for confirmation in milliseconds
static constexpr uint32_t DEFAULT_CONFIRMATION_TIMEOUT_MS = 1000;

/// Call state machine states
enum class CallState : uint8_t {
  IDLE,
  RINGING,    // the panel is calling this apartment
  ANSWERING,  // answer sent, waiting for the panel to confirm it
  IN_CALL,
};

/// Unlock sequence state machine states
enum class UnlockState : uint8_t {
  IDLE,
  WAITING_IN_CALL_CONFIRM,  // opened as a handset, the call goes on
  WAITING_CALL_CONFIRM,
  WAITING_UNLOCK_CONFIRM,
};

/**
 * @brief Main component class for Golmar UNO intercom system integration.
 *
 * This component communicates with Golmar UNO intercom systems via UART,
 * providing functionality to detect, answer and end calls, and to unlock doors.
 */
class GolmarUnoComponent : public Component, public uart::UARTDevice {
 public:
  /// @brief Unlock the door: as a handset during a call, which goes on, or else as the concierge.
  void unlock();

  /// @brief Answer the incoming call. Does nothing unless the panel is calling.
  void answer();

  /// @brief End the call. While it is still ringing, other handsets keep ringing.
  void hang_up();

  Trigger<> *get_call_trigger() { return &this->call_trigger_; }
  Trigger<> *get_call_end_trigger() { return &this->call_end_trigger_; }

  /// @brief Check if an unlock sequence is currently in progress.
  bool is_unlock_in_progress() const { return this->unlock_state_ != UnlockState::IDLE; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  void set_intercom_id(uint8_t intercom_id) { this->intercom_id_ = intercom_id; }
  void set_concierge_id(uint8_t concierge_id) { this->concierge_id_ = concierge_id; }
  void set_call_alert_duration(uint32_t duration_ms) { this->call_alert_duration_ms_ = duration_ms; }
  void set_unlock_timeout(uint32_t timeout_ms) { this->unlock_timeout_ms_ = timeout_ms; }
  void set_command_delay(uint32_t delay_ms) { this->command_delay_ms_ = delay_ms; }
  void set_talk_pin(GPIOPin *talk_pin) { this->talk_pin_ = talk_pin; }

#ifdef USE_BINARY_SENSOR
  void set_calling_alert_binary_sensor(binary_sensor::BinarySensor *sensor) {
    this->calling_alert_binary_sensor_ = sensor;
  }
#endif

#ifdef USE_BUTTON
  void set_unlock_door_button(button::Button *button) { this->unlock_door_button_ = button; }
#endif

#ifdef USE_SWITCH
  void set_unlock_door_switch(switch_::Switch *switch_) { this->unlock_door_switch_ = switch_; }
#endif

#ifdef USE_LOCK
  void set_door_lock(lock::Lock *lock) { this->door_lock_ = lock; }
#endif

 protected:
  /// @brief Handle the last four bytes received, if they are a frame we know.
  void handle_frame_();

  /// @brief Write a 4-byte payload to the UART bus.
  void write_payload(uint8_t address1, uint8_t address2, uint8_t address3, uint8_t command);

  /// @brief Send a command to the concierge using the configured concierge_id.
  void write_concierge_command(uint8_t command);

  /// @brief Clear the communication bus.
  void clear_bus();

  void on_incoming_call_();
  void on_answer_confirm_();

  /// @brief Send the answer frame, and again until the panel confirms it.
  void send_answer_();

  /// @brief Send the in-call unlock frame until the panel confirms it, or else unlock as the concierge.
  void send_in_call_unlock_();
  void on_in_call_unlock_confirm_();
  void unlock_as_concierge_();

  /// @brief Return to idle and run on_call_end.
  void end_call_();

  /// @brief Connect or release the audio line (talk_pin).
  void set_talk_(bool on);
  void release_line_();

  /// @brief Called when a concierge confirmation is received during unlock.
  void on_concierge_confirm();

  /// @brief Finish the unlock sequence, clear bus and reset state.
  void finish_unlock_sequence(bool success);

  /// @brief Called when communication error occurs (no confirmation received).
  void on_communication_error();

#ifdef USE_BINARY_SENSOR
  binary_sensor::BinarySensor *calling_alert_binary_sensor_{nullptr};
#endif

#ifdef USE_BUTTON
  button::Button *unlock_door_button_{nullptr};
#endif

#ifdef USE_SWITCH
  switch_::Switch *unlock_door_switch_{nullptr};
#endif

#ifdef USE_LOCK
  lock::Lock *door_lock_{nullptr};
#endif

  uint8_t intercom_id_{0};
  uint8_t concierge_id_{0};
  uint32_t call_alert_duration_ms_{DEFAULT_CALL_ALERT_DURATION_MS};
  uint32_t unlock_timeout_ms_{DEFAULT_CONFIRMATION_TIMEOUT_MS};
  uint32_t command_delay_ms_{MIN_COMMAND_DELAY_MS};

  /// Last bytes received, oldest first
  std::array<uint8_t, PAYLOAD_SIZE> frame_{0xFF, 0xFF, 0xFF, 0xFF};
  uint32_t last_rx_ms_{0};

  GPIOPin *talk_pin_{nullptr};
  Trigger<> call_trigger_;
  Trigger<> call_end_trigger_;
  uint8_t answer_attempts_{0};
  uint8_t unlock_attempts_{0};
  CallState call_state_{CallState::IDLE};

  /// Current state of the unlock sequence
  UnlockState unlock_state_{UnlockState::IDLE};
};

}  // namespace golmar_uno
}  // namespace esphome
