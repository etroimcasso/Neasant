#pragma once

// Konami VRC3, mapper 73: the board of Salamander. One register selects a 16 KB PRG ROM bank at
// $8000-$BFFF under the ROM's last bank, fixed at $C000-$FFFF; 8 KB of CHR RAM stands over the
// pattern tables, 8 KB of PRG RAM, when the cartridge carries it, at $6000-$7FFF, and a solder
// pad fixes the nametable arrangement. A 16-bit counter counts CPU cycles up from a latch
// written in four nibbles and, passing $FFFF, raises the IRQ output and reloads; in its 8-bit
// mode the low byte alone counts and reloads while the high byte stands. The control register's
// three bits are the VRC4's, enable after acknowledge, enable and mode, with no prescaler and no
// scanline mode; the acknowledge register copies the first into the second. Every register is
// decoded from address bits 14-12 (NESdev wiki, "VRC3": the infobox, Banks, Registers, IRQ
// Counter Operation).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Vrc3 {
  // $F000 bits 2-0: the 16 KB bank at $8000-$BFFF; $C000-$FFFF is the ROM's last bank. A bank
  // above the ROM's count wraps as the address lines give (NESdev wiki, "VRC3", Banks, PRG
  // Select). 0 at power-on, a value the page does not give.
  std::uint8_t prgBank = 0;
  // The 16-bit reload value, written a nibble at a time: $8000 its bits 3-0, $9000 bits 7-4,
  // $A000 bits 11-8, $B000 bits 15-12, each from the byte's bits 3-0 (NESdev wiki, "VRC3", IRQ
  // Latch 0 to IRQ Latch 3). 0 at power-on.
  std::uint16_t latch = 0;
  // The control register's bit 0: the value the enable takes on a write to the acknowledge
  // register (NESdev wiki, "VRC3", IRQ Control, IRQ Acknowledge). False at power-on.
  bool enableAfterAcknowledge = false;
  // The control register's bit 1: while clear the counter does not move (NESdev wiki, "VRC3",
  // IRQ Control, IRQ Counter Operation). False at power-on.
  bool enabled = false;
  // The control register's bit 2: set, the counter's low byte alone counts, trips at $FF and
  // reloads from the latch's low byte while the high byte stands; clear, all sixteen bits count
  // and trip at $FFFF (NESdev wiki, "VRC3", IRQ Control, IRQ Counter Operation). False at
  // power-on.
  bool eightBit = false;
  // The counter: one more every CPU cycle while enabled, and the latch's value after a trip or
  // after a control write with the enable bit set, which loads all sixteen bits in either mode
  // (NESdev wiki, "VRC3", IRQ Counter Operation). 0 at power-on.
  std::uint16_t counter = 0;
  // The IRQ output: raised when the counter passes $FFFF, or its low byte $FF in 8-bit mode,
  // held until a write to the control or the acknowledge register (NESdev wiki, "VRC3", IRQ
  // Control, IRQ Acknowledge, IRQ Counter Operation). False at power-on.
  bool pending = false;
  [[nodiscard]] bool operator==(const Vrc3&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the counter. Before the access the counter
// moves: while enabled, one more, and from $FFFF, or from a low byte of $FF in 8-bit mode, the
// latch's value with the IRQ output raised. Then the access. Answers true when the board
// decodes the address: a read of $8000-$BFFF drives the byte of the bank $F000 names and a read
// of $C000-$FFFF the last bank's; a write to $8000-$FFFF lands in the register address bits
// 14-12 select, $8 to $B the latch's four nibbles, $C the control register, $D the acknowledge,
// $F the PRG bank, $E nothing; $6000-$7FFF is the PRG RAM when the cartridge carries it. Every
// other address, and the window on a cartridge with no RAM, is nobody's on this board and
// answers false with `data` untouched. Every cycle moves the counter, whatever its address.
bool cpuCycle(Vrc3& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical, and
// answers the pattern tables from the 8 KB of CHR RAM: true for $0000-$1FFF, false above. A
// presentation with neither strobe low, an address alone, moves the lines and nothing else.
bool ppuAccess(Vrc3& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Vrc3& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the counter's, held from its trip until a write to the control or the
// acknowledge register.
[[nodiscard]] bool irqAsserted(const Vrc3& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the VRC3 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Vrc3&) noexcept;

}  // namespace neasant
