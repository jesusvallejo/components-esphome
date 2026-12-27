#pragma once

#include "esphome/core/automation.h"
#include "golmar_uno.h"

namespace esphome {
namespace golmar_uno {

template<typename... Ts> class AnswerAction : public Action<Ts...>, public Parented<GolmarUnoComponent> {
 public:
  void play(const Ts &...x) override { this->parent_->answer(); }
};

template<typename... Ts> class HangUpAction : public Action<Ts...>, public Parented<GolmarUnoComponent> {
 public:
  void play(const Ts &...x) override { this->parent_->hang_up(); }
};

}  // namespace golmar_uno
}  // namespace esphome
