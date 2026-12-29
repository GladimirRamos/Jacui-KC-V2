#pragma once

#include <stdint.h>

class PhaseVoltageMonitor {
public:
  bool update(float vR, float vS, float vT, uint32_t now) {
    if (!detected_) {
      detected_ = vR < 170.0f || vS < 170.0f || vT < 170.0f;
      pending_ = false;
    } else if (vR <= 190.0f || vS <= 190.0f || vT <= 190.0f) {
      pending_ = false;
    } else if (!pending_) {
      pending_ = true;
      startedAt_ = now;
    } else if (now - startedAt_ >= 30000UL) {
      detected_ = false;
      pending_ = false;
    }
    return detected_;
  }

  bool detected() const { return detected_; }
  void cancelPending() { pending_ = false; }

private:
  bool detected_ = false;
  bool pending_ = false;
  uint32_t startedAt_ = 0;
};
