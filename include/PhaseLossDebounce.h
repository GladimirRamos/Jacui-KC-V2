#pragma once

#include <stdint.h>

class PhaseLossDebounce {
public:
  bool update(bool phaseLoss, uint32_t now) {
    if (phaseLoss) {
      state_ = true;
      pending_ = false;
    } else if (!state_) {
      pending_ = false;
    } else if (!pending_) {
      pending_ = true;
      startedAt_ = now;
    } else if (now - startedAt_ >= 3000UL) {
      state_ = false;
      pending_ = false;
    }
    return state_;
  }

  void cancelPending() { pending_ = false; }

private:
  bool state_ = false;
  bool pending_ = false;
  uint32_t startedAt_ = 0;
};
