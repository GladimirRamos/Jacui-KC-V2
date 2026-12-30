#include "PhaseAgendaRestore.h"

#include <assert.h>

int main() {
  PhaseAgendaRestore externalFirst;
  assert(!externalFirst.observe(true || false, true, false, true, 0));
  assert(!externalFirst.observe(false || true, true, false, false, 0));
  assert(externalFirst.observe(false || false, true, false, false, 0));

  PhaseAgendaRestore modbusFirst;
  assert(!modbusFirst.observe(false || true, true, false, true, 0));
  assert(!modbusFirst.observe(true || false, true, false, false, 0));
  assert(modbusFirst.observe(false || false, true, false, false, 0));

  PhaseAgendaRestore restore;
  // Either phase indication keeps the agenda suspended.
  assert(!restore.observe(true, true, false, true, 0));
  assert(!restore.observe(true, true, false, false, 0));
  assert(!restore.observe(false, false, false, false, 0));
  assert(restore.observe(false, true, false, false, 0));
  restore.markRestored();
  assert(restore.restored());
  assert(!restore.observe(true, true, false, true, 0));
  assert(!restore.restored());
  assert(!restore.observe(true, true, false, false, 0));
  assert(restore.observe(false, true, false, false, 0));
  restore.markRestored();
  assert(!restore.observe(false, true, false, true, 0));
  assert(!restore.restored());

  // A fault in manual mode must not enable agenda restoration.
  assert(!restore.observe(true, true, false, false, 1));
  assert(restore.cancelled());
  assert(!restore.observe(false, true, false, false, 1));

  // Operator commands and local mode cancel restoration.
  assert(!restore.observe(true, true, false, true, 2));
  assert(!restore.observe(true, true, false, false, 3));
  assert(restore.cancelled());
  assert(!restore.observe(false, true, false, false, 3));
  assert(!restore.observe(true, true, false, true, 4));
  assert(!restore.observe(true, true, true, false, 4));
  assert(restore.cancelled());
  assert(!restore.observe(false, true, false, false, 4));

  assert(!restore.observe(true, true, true, true, 5));
  assert(restore.cancelled());
  assert(!restore.observe(false, true, false, false, 5));
  return 0;
}
