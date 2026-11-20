#include "io_homecontrol_cover.h"
#include "../io_homecontrol.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::io_homecontrol {

ESPHOME_LOG_TAG(TAG, "io_homecontrol.cover");

void IOHomecontrolCover::setup() {
  // Register with the hub
  this->parent_->register_cover(this);

  // Restore last known position from flash
  auto restore = this->restore_state_();
  if (restore.has_value()) {
    restore->apply(this);
  } else {
    // Default: assume open
    this->position = cover::COVER_OPEN;
    this->publish_state();
  }
}

void IOHomecontrolCover::loop() {
  if (this->current_operation == cover::COVER_OPERATION_IDLE || this->last_command_time_ == 0)
    return;
  if (millis() - this->last_command_time_ < this->operation_timeout_ms_)
    return;

  // No new command received within timeout — assume operation completed
  if (this->current_operation == cover::COVER_OPERATION_OPENING) {
    ESP_LOGI(TAG, "'%s' 0x%06X: operation timeout, assuming OPEN", LOG_STR_ARG(this->get_log_name()),
             this->get_primary_address());
    this->position = cover::COVER_OPEN;
  } else if (this->current_operation == cover::COVER_OPERATION_CLOSING) {
    ESP_LOGI(TAG, "'%s' 0x%06X: operation timeout, assuming CLOSED", LOG_STR_ARG(this->get_log_name()),
             this->get_primary_address());
    this->position = cover::COVER_CLOSED;
  }
  this->current_operation = cover::COVER_OPERATION_IDLE;
  this->last_command_time_ = 0;
  this->publish_state();
}

bool IOHomecontrolCover::has_address(uint32_t address) const {
  for (uint32_t addr : this->addresses_) {
    if (addr == address)
      return true;
  }
  return false;
}

void IOHomecontrolCover::dump_config() {
  LOG_COVER("", "io-homecontrol Cover", this);
  for (uint32_t addr : this->addresses_) {
    ESP_LOGCONFIG(TAG, "  Source Address: 0x%06X%s", addr,
                  addr == this->get_primary_address() ? LOG_STR_LITERAL(" (primary)") : LOG_STR_LITERAL(""));
  }
}

cover::CoverTraits IOHomecontrolCover::get_traits() {
  auto traits = cover::CoverTraits();
  traits.set_supports_stop(true);
  traits.set_supports_position(true);
  traits.set_supports_tilt(false);
  traits.set_supports_toggle(false);
  traits.set_is_assumed_state(true);
  return traits;
}

void IOHomecontrolCover::control(const cover::CoverCall &call) {
  if (call.get_stop()) {
    ESP_LOGI(TAG, "'%s' Sending STOP from 0x%06X", LOG_STR_ARG(this->get_log_name()), this->get_primary_address());
    this->parent_->send_execute(this->get_primary_address(), static_cast<uint16_t>(MainParam::STOP));
    this->current_operation = cover::COVER_OPERATION_IDLE;
    this->publish_state();
    return;
  }

  if (call.get_position().has_value()) {
    float pos = *call.get_position();

    if (pos >= cover::COVER_OPEN) {
      // Fully open
      ESP_LOGI(TAG, "'%s' Sending OPEN from 0x%06X", LOG_STR_ARG(this->get_log_name()), this->get_primary_address());
      this->parent_->send_execute(this->get_primary_address(), static_cast<uint16_t>(MainParam::OPEN));
      this->current_operation = cover::COVER_OPERATION_OPENING;
      this->position = cover::COVER_OPEN;
    } else if (pos <= cover::COVER_CLOSED) {
      // Fully closed
      ESP_LOGI(TAG, "'%s' Sending CLOSE from 0x%06X", LOG_STR_ARG(this->get_log_name()), this->get_primary_address());
      this->parent_->send_execute(this->get_primary_address(), static_cast<uint16_t>(MainParam::CLOSE));
      this->current_operation = cover::COVER_OPERATION_CLOSING;
      this->position = cover::COVER_CLOSED;
    } else {
      // Intermediate position
      // io-homecontrol: 0x0000 = fully open, 0xC800 = fully closed
      // ESPHome cover:  1.0 = fully open,    0.0 = fully closed
      // So we invert: param = (1.0 - pos) * 0xC800
      uint16_t main_param = static_cast<uint16_t>((1.0f - pos) * static_cast<uint16_t>(MainParam::CLOSE));
      ESP_LOGI(TAG, "'%s' Sending POSITION %.0f%% (param=0x%04X) from 0x%06X", LOG_STR_ARG(this->get_log_name()),
               pos * 100.0f, main_param, this->get_primary_address());
      this->parent_->send_execute(this->get_primary_address(), main_param);
      this->current_operation =
          (pos > this->position) ? cover::COVER_OPERATION_OPENING : cover::COVER_OPERATION_CLOSING;
      this->position = pos;
    }

    this->publish_state();
  }
}

void IOHomecontrolCover::update_from_sniffed(uint32_t source_address, uint16_t main_param) {
  // Convert io-homecontrol main_param to ESPHome cover position
  // io-homecontrol: 0x0000 = fully open, 0xC800 = fully closed
  // ESPHome cover:  1.0 = fully open,    0.0 = fully closed
  auto param = static_cast<MainParam>(main_param);

  if (param == MainParam::STOP || param == MainParam::MY_POS) {
    this->current_operation = cover::COVER_OPERATION_IDLE;
    this->last_command_time_ = 0;
  } else if (param == MainParam::OPEN) {
    this->position = cover::COVER_OPEN;
    this->current_operation = cover::COVER_OPERATION_OPENING;
    this->last_command_time_ = millis();
  } else if (param == MainParam::CLOSE) {
    this->position = cover::COVER_CLOSED;
    this->current_operation = cover::COVER_OPERATION_CLOSING;
    this->last_command_time_ = millis();
  } else if (main_param < static_cast<uint16_t>(MainParam::CLOSE)) {
    // Intermediate position: invert mapping
    float pos = 1.0f - (float) main_param / (float) static_cast<uint16_t>(MainParam::CLOSE);
    this->current_operation = (pos > this->position) ? cover::COVER_OPERATION_OPENING : cover::COVER_OPERATION_CLOSING;
    this->position = pos;
    this->last_command_time_ = millis();
  } else {
    return;  // Unknown param, don't update
  }

  ESP_LOGI(TAG, "'%s' Sniffed command from 0x%06X for 0x%06X: param=0x%04X -> position=%.0f%%",
           LOG_STR_ARG(this->get_log_name()), source_address, this->get_primary_address(), main_param,
           this->position * 100.0f);
  this->publish_state();
}

}  // namespace esphome::io_homecontrol
