#include "CloudRetryDelay.h"

#include <assert.h>
#include <stdint.h>

int main() {
  assert(!hasElapsed(30099, 100, 30000));
  assert(hasElapsed(30100, 100, 30000));
  assert(!hasElapsed(29898, UINT32_MAX - 100, 30000));
  assert(hasElapsed(29899, UINT32_MAX - 100, 30000));
  assert(!hasElapsed(50099, 100, 50000));
  assert(hasElapsed(50100, 100, 50000));
  assert(!hasElapsed(49898, UINT32_MAX - 100, 50000));
  assert(hasElapsed(49899, UINT32_MAX - 100, 50000));

  CloudRetryDelay retry;
  assert(retry.ready(0));
  retry.failed(100, 10000);
  assert(!retry.ready(100));
  assert(!retry.ready(10099));
  assert(retry.ready(10100));
  retry.failed(UINT32_MAX - 100, 10000);
  assert(!retry.ready(9898));
  assert(retry.ready(9899));
  retry.reset();
  assert(retry.ready(9900));
  return 0;
}
