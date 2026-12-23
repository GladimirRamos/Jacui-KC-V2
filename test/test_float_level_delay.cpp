#include "FloatLevelDelay.h"

#include <assert.h>
#include <stdint.h>

int main() {
  FloatLevelDelay delay;
  bool started = false;
  assert(!delay.update(true, 0, started));
  assert(started);
  assert(!delay.update(true, 59999, started));
  assert(!started);
  assert(delay.update(true, 60000, started));
  assert(!started);

  assert(!delay.update(false, 60001, started));
  assert(!started);
  assert(!delay.update(true, 60002, started));
  assert(started);
  assert(!delay.update(true, 120001, started));
  assert(!started);
  assert(delay.update(true, 120002, started));
  assert(!started);

  assert(!delay.reset());
  assert(!delay.update(true, 130000, started));
  assert(started);
  assert(!delay.update(true, 189999, started));
  assert(delay.reset());
  assert(!delay.reset());
  assert(!delay.update(true, 190000, started));
  assert(started);
  assert(delay.reset());

  assert(!delay.update(true, UINT32_MAX - 1000, started));
  assert(started);
  assert(!delay.update(true, 58998, started));
  assert(!started);
  assert(delay.reset());
  assert(!delay.update(true, UINT32_MAX - 1000, started));
  assert(delay.update(true, 58999, started));
  assert(!started);
  assert(!delay.reset());
  return 0;
}
