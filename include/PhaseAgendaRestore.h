#pragma once

#include <stdint.h>

class PhaseAgendaRestore {
public:
  bool observe(bool phaseFault, bool inputsValid,
               bool local, bool agenda, uint32_t operatorRevision) {
    if (state_ == CANCELLED) {
      if (!phaseFault) {
        state_ = IDLE;
      }
      return false;
    }

    if (state_ != IDLE &&
        ((inputsValid && local) || operatorRevision != operatorRevision_)) {
      state_ = CANCELLED;
      return false;
    }

    if (state_ == RESTORED) {
      if (inputsValid && phaseFault) {
        state_ = WAITING;
      } else if (!phaseFault) {
        state_ = IDLE;
      }
      return false;
    }

    if (state_ == IDLE && phaseFault && inputsValid && local) {
      state_ = CANCELLED;
      return false;
    }

    if (state_ == IDLE && phaseFault && inputsValid && !local) {
      if (!agenda) {
        state_ = CANCELLED;
        return false;
      }
      state_ = WAITING;
      operatorRevision_ = operatorRevision;
    }

    return state_ == WAITING && inputsValid && !local && !phaseFault;
  }

  bool restored() const { return state_ == RESTORED; }
  bool cancelled() const { return state_ == CANCELLED; }
  void markRestored() { state_ = RESTORED; }
  void cancel() { state_ = CANCELLED; }

private:
  enum State { IDLE, WAITING, RESTORED, CANCELLED };
  State state_ = IDLE;
  uint32_t operatorRevision_ = 0;
};
