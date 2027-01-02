#pragma once

#include "ElapsedTime.h"

class CloudRetryDelay {
public:
  bool ready(uint32_t now) const {
    return !waiting_ || hasElapsed(now, failedAt_, delayMs_);
  }

  void failed(uint32_t now, uint32_t delayMs) {
    failedAt_ = now;
    delayMs_ = delayMs;
    waiting_ = true;
  }

  void reset() {
    waiting_ = false;
  }

private:
  uint32_t failedAt_ = 0;
  uint32_t delayMs_ = 0;
  bool waiting_ = false;
};
