#pragma once

#include <stdint.h>

inline bool hasElapsed(uint32_t now, uint32_t startedAt, uint32_t intervalMs) {
  return static_cast<uint32_t>(now - startedAt) >= intervalMs;
}
