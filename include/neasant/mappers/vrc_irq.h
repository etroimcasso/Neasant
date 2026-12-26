#pragma once

// The interrupt unit Konami's VRC4, VRC6 and VRC7 share: an 8-bit counter that counts up from a
// latch's value, every CPU cycle or once a scanline's worth of cycles through a prescaler that
// divides by 114, 114 and 113 in turn, and raises the board's IRQ output when it passes $FF,
// reloading from the latch. Three registers drive it, the latch, a control byte and an
// acknowledge, at the addresses each board's page gives. Each board's struct holds one as a
// field and clocks and writes it inside its own presentation (NESdev wiki, "VRC IRQ": Overview,
// IRQ Latch, IRQ Control, IRQ Acknowledge, Operation).

#include <cstdint>

namespace neasant {

struct VrcIrq {
  // The reload value: the counter takes it when it passes $FF and when the control register is
  // written with its enable bit set. The VRC4 writes it in two nibbles, the VRC6 and VRC7 whole
  // (NESdev wiki, "VRC IRQ", IRQ Latch). 0 at power-on, a value the page does not give.
  std::uint8_t latch = 0;
  // The control register's bit 0: the value the enable takes on a write to the acknowledge
  // register, so a handler's acknowledge leaves the unit running or stops it (NESdev wiki, "VRC
  // IRQ", IRQ Control, IRQ Acknowledge). False at power-on.
  bool enableAfterAcknowledge = false;
  // The control register's bit 1: while clear neither the prescaler nor the counter moves
  // (NESdev wiki, "VRC IRQ", IRQ Control, Operation). False at power-on.
  bool enabled = false;
  // The control register's bit 2: set, the counter is clocked every CPU cycle; clear, through
  // the prescaler, once a scanline's worth of cycles (NESdev wiki, "VRC IRQ", IRQ Control,
  // Operation). False at power-on.
  bool cycleMode = false;
  // The counter: one more at each clock, and at $FF the latch's value with the IRQ raised
  // (NESdev wiki, "VRC IRQ", Operation). 0 at power-on.
  std::uint8_t counter = 0;
  // The scanline prescaler in the page's form: 3 less every CPU cycle while enabled in scanline
  // mode, and at 0 or below 341 more with the counter clocked, so the clocks fall 114, 114 and
  // 113 cycles apart in turn; any write to the control register sets it to 341 (NESdev wiki,
  // "VRC IRQ", IRQ Control, Operation). 341 at power-on, the value a control write gives it.
  std::int16_t prescaler = 341;
  // The IRQ output: raised when the counter passes $FF, held until a write to the control or
  // the acknowledge register (NESdev wiki, "VRC IRQ", IRQ Control, IRQ Acknowledge, Operation).
  // False at power-on.
  bool pending = false;
  [[nodiscard]] bool operator==(const VrcIrq&) const noexcept = default;
};

}  // namespace neasant
