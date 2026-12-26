#pragma once

// The VRC IRQ unit's rules, shared by the boards that hold one: one CPU cycle of the unit, and
// the writes to its three registers, the VRC4's latch in two nibbles among them. The unit's
// fields are the public struct's (neasant/mappers/vrc_irq.h); nothing here holds state.

#include "neasant/mappers/vrc_irq.h"

#include <cstdint>

namespace neasant::boards {

// One CPU cycle: nothing while the enable is clear; in cycle mode a clock of the counter; in
// scanline mode 3 off the prescaler and, at 0 or below, 341 back on with a clock. A clock: a
// counter at $FF takes the latch and raises the IRQ, any other is one more (NESdev wiki, "VRC
// IRQ", Operation).
inline void vrcIrqCycle(VrcIrq& unit) noexcept {
  // "If IRQs are disabled ('E' bit clear), neither the prescaler nor IRQ counter gets clocked."
  if (!unit.enabled) return;
  if (!unit.cycleMode) {
    // "have the prescaler start at 341 and subtract 3 every CPU cycle. When it drops to or
    // below 0, increment it by 341 and clock the IRQ counter."
    unit.prescaler = static_cast<std::int16_t>(unit.prescaler - 3);
    if (unit.prescaler > 0) return;
    unit.prescaler = static_cast<std::int16_t>(unit.prescaler + 341);
  }
  // "If IRQ counter is $FF, reload IRQ counter with latch value 'L', trip IRQ; otherwise,
  // increment IRQ counter by 1".
  if (unit.counter == 0xFF) {
    unit.counter = unit.latch;
    unit.pending = true;
  } else {
    unit.counter = static_cast<std::uint8_t>(unit.counter + 1);
  }
}

// The latch written whole, the VRC6's and VRC7's form (NESdev wiki, "VRC IRQ", IRQ Latch).
inline void vrcIrqWriteLatch(VrcIrq& unit, std::uint8_t value) noexcept {
  unit.latch = value;
}

// The latch's low nibble from the byte's bits 3-0, the VRC4's first latch address (NESdev wiki,
// "VRC IRQ", IRQ Latch).
inline void vrcIrqWriteLatchLow(VrcIrq& unit, std::uint8_t value) noexcept {
  unit.latch = static_cast<std::uint8_t>((unit.latch & 0xF0u) | (value & 0x0Fu));
}

// The latch's high nibble from the byte's bits 3-0, the VRC4's second latch address (NESdev
// wiki, "VRC IRQ", IRQ Latch).
inline void vrcIrqWriteLatchHigh(VrcIrq& unit, std::uint8_t value) noexcept {
  unit.latch = static_cast<std::uint8_t>((unit.latch & 0x0Fu) | (value & 0x0Fu) << 4);
}

// The control register: bits 2-0 into the mode, the enable and the enable after acknowledge,
// the pending IRQ cleared, the prescaler set to 341, and with bit 1 set the counter reloaded
// from the latch (NESdev wiki, "VRC IRQ", IRQ Control).
inline void vrcIrqWriteControl(VrcIrq& unit, std::uint8_t value) noexcept {
  unit.enableAfterAcknowledge = (value & 0x01u) != 0;
  unit.enabled = (value & 0x02u) != 0;
  unit.cycleMode = (value & 0x04u) != 0;
  // "Any write to this register will acknowledge the pending IRQ and reset the prescaler. If
  // this register is written to with 'E' set, the IRQ counter is reloaded with the latch value.
  // If 'E' is clear, the IRQ counter remains unchanged."
  unit.pending = false;
  unit.prescaler = 341;
  if (unit.enabled) unit.counter = unit.latch;
}

// The acknowledge register: the pending IRQ cleared and the enable set from the enable after
// acknowledge; the counter and the prescaler stand (NESdev wiki, "VRC IRQ", IRQ Acknowledge).
inline void vrcIrqAcknowledge(VrcIrq& unit) noexcept {
  unit.pending = false;
  unit.enabled = unit.enableAfterAcknowledge;
}

}  // namespace neasant::boards
