#include "PhaseVoltageMonitor.h"

#include <assert.h>
#include <stdint.h>

int main() {
  PhaseVoltageMonitor phaseR;
  PhaseVoltageMonitor phaseS;
  PhaseVoltageMonitor phaseT;
  assert(phaseR.update(169.99f, 220, 220, 0));
  assert(phaseS.update(220, 169.99f, 220, 0));
  assert(phaseT.update(220, 220, 169.99f, 0));

  PhaseVoltageMonitor monitor;
  assert(!monitor.update(170, 170, 170, 0));
  assert(monitor.update(220, 220, 169, 2100));

  assert(monitor.update(220, 220, 220, 2200));
  assert(monitor.update(220, 190, 220, 32199));
  assert(monitor.update(220, 220, 220, 32200));
  assert(monitor.update(220, 220, 220, 62199));
  assert(!monitor.update(220, 220, 220, 62200));

  assert(monitor.update(100, 220, 220, 63000));
  assert(monitor.update(220, 220, 220, 66000));
  monitor.cancelPending();
  assert(monitor.detected());
  assert(monitor.update(220, 220, 220, 96000));
  assert(!monitor.update(220, 220, 220, 126000));

  assert(monitor.update(100, 220, 220, UINT32_MAX - 1100));
  assert(monitor.update(220, 220, 220, UINT32_MAX - 1000));
  assert(monitor.update(220, 220, 220, 28998));
  assert(!monitor.update(220, 220, 220, 28999));
  return 0;
}
