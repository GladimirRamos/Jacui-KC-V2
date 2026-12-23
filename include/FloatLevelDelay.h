#pragma once

#include <stdint.h>

class FloatLevelDelay {
public:
  bool update(bool condition, uint32_t now, bool &started) {
    started = condition && !active_;
    if (!condition) {
      reset();
      return false;
    }
    if (!active_) {
      active_ = true;
      startedAt_ = now;
    }
    if (now - startedAt_ >= 60000UL) {
      confirmed_ = true;
    }
    return confirmed_;
  }

  bool reset() {
    bool cancelled = active_ && !confirmed_;
    active_ = false;
    confirmed_ = false;
    return cancelled;
  }

private:
  bool active_ = false;
  bool confirmed_ = false;
  uint32_t startedAt_ = 0;
};
