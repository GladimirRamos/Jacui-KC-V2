#include "PhaseLossDebounce.h"

#include <assert.h>
#include <stdint.h>

int main() {
  PhaseLossDebounce debounce;
  assert(debounce.update(true, 0));
  assert(debounce.update(true, 199));
  assert(debounce.update(false, 199));
  assert(debounce.update(true, 200));

  assert(debounce.update(false, 500));
  assert(debounce.update(false, 3499));
  assert(debounce.update(true, 3499));
  assert(debounce.update(false, 3500));
  assert(debounce.update(false, 6499));
  assert(!debounce.update(false, 6500));

  assert(debounce.update(true, 6600));
  assert(debounce.update(false, 6700));
  debounce.cancelPending();
  assert(debounce.update(false, 9700));
  assert(debounce.update(false, 12699));
  assert(!debounce.update(false, 12700));

  assert(debounce.update(true, UINT32_MAX - 100));
  assert(debounce.update(false, UINT32_MAX - 100));
  assert(debounce.update(false, 2898));
  assert(!debounce.update(false, 2899));
  return 0;
}
