#include "AgendaPulseRetry.h"

#include <assert.h>
#include <stdint.h>

int main() {
  AgendaPulseRetry retry;
  assert(retry.dueSlot(60000) == 0);

  retry.begin(1000);
  retry.begin(5000);
  assert(retry.dueSlot(60999) == 0);
  assert(retry.dueSlot(61000) == 1);
  retry.markAttempt(1, 62000);
  assert(retry.dueSlot(121000) == 0);
  assert(retry.dueSlot(122000) == 2);

  retry.cancel();
  assert(retry.dueSlot(200000) == 0);

  retry.begin(0);
  assert(retry.dueSlot(179999) == 2);
  retry.markAttempt(2, 179999);
  assert(retry.dueSlot(180000) == 0);
  assert(retry.dueSlot(239999) == 3);
  retry.cancel();

  retry.begin(0);
  for (uint8_t slot = 1; slot <= 10; ++slot) {
    uint32_t now = static_cast<uint32_t>(slot) * 60000;
    assert(retry.dueSlot(now) == slot);
    retry.markAttempt(slot, now);
  }
  assert(retry.dueSlot(600999) == 0);
  assert(retry.expired(601000));
  assert(retry.dueSlot(601000) == 0);

  retry.cancel();
  retry.begin(UINT32_MAX - 1000);
  assert(retry.dueSlot(58999) == 1);
  return 0;
}
