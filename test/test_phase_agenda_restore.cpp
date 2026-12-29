#include "PhaseAgendaRestore.h"

#include <assert.h>

int main() {
  PhaseAgendaRestore restore;
  assert(!restore.observe(true, true, true, false, true, 0));
  assert(!restore.observe(true, false, false, false, false, 0));
  assert(restore.observe(true, false, true, false, false, 0));
  restore.markRestored();
  assert(restore.restored());
  assert(!restore.observe(true, false, true, false, true, 0));
  assert(restore.restored());
  assert(!restore.observe(false, false, true, false, true, 0));
  assert(!restore.restored());

  assert(!restore.observe(true, true, true, false, false, 1));
  assert(!restore.observe(false, false, true, false, false, 1));

  assert(!restore.observe(true, false, true, false, true, 2));
  assert(!restore.observe(true, true, true, false, false, 2));
  assert(restore.observe(true, false, true, false, false, 2));
  restore.markRestored();
  assert(!restore.observe(true, true, true, false, true, 2));
  assert(!restore.restored());
  assert(restore.observe(true, false, true, false, false, 2));

  assert(!restore.observe(true, true, true, false, false, 3));
  assert(restore.cancelled());
  assert(!restore.observe(true, false, true, false, true, 3));
  assert(!restore.observe(false, false, true, false, true, 3));

  assert(!restore.observe(true, true, true, false, true, 4));
  assert(!restore.observe(true, true, true, true, false, 4));
  assert(restore.cancelled());
  assert(!restore.observe(true, false, true, false, true, 4));
  assert(!restore.observe(false, false, true, false, true, 4));

  assert(!restore.observe(true, true, true, false, true, 5));
  assert(restore.observe(true, false, true, false, false, 5));
  restore.markRestored();
  assert(!restore.observe(true, false, true, true, true, 5));
  assert(restore.cancelled());
  assert(!restore.observe(false, false, true, false, false, 5));

  assert(!restore.observe(true, false, true, false, true, 6));
  assert(!restore.observe(false, false, true, false, false, 6));
  assert(!restore.observe(false, false, true, false, false, 6));

  assert(!restore.observe(true, true, true, true, true, 7));
  assert(restore.cancelled());
  assert(!restore.observe(true, true, true, false, true, 7));
  assert(!restore.observe(false, false, true, false, false, 7));

  assert(!restore.observe(true, true, true, false, true, 8));
  assert(restore.observe(true, false, true, false, false, 8));
  restore.markRestored();
  assert(!restore.observe(true, false, true, false, true, 9));
  assert(restore.cancelled());
  return 0;
}
