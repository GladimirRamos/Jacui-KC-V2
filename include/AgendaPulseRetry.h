#pragma once

#include <stdint.h>

class AgendaPulseRetry {
public:
  static const uint32_t intervalMs = 60000UL;
  static const uint8_t maxAttempts = 10;

  void begin(uint32_t now) {
    if (!active_) {
      active_ = true;
      startedAt_ = now;
      lastAttemptAt_ = now;
      lastSlot_ = 0;
    }
  }

  void cancel() { active_ = false; }
  bool active() const { return active_; }

  bool expired(uint32_t now) const {
    return active_ && now - startedAt_ >= intervalMs * maxAttempts + 1000UL;
  }

  uint8_t dueSlot(uint32_t now) const {
    if (!active_ || expired(now)) {
      return 0;
    }
    if (now - lastAttemptAt_ < intervalMs) {
      return 0;
    }
    uint32_t slot = (now - startedAt_) / intervalMs;
    if (slot > maxAttempts) {
      slot = maxAttempts;
    }
    return slot > lastSlot_ ? static_cast<uint8_t>(slot) : 0;
  }

  void markAttempt(uint8_t slot, uint32_t now) {
    lastSlot_ = slot;
    lastAttemptAt_ = now;
  }

private:
  bool active_ = false;
  uint32_t startedAt_ = 0;
  uint32_t lastAttemptAt_ = 0;
  uint8_t lastSlot_ = 0;
};
