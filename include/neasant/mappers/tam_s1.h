#pragma once

// Irem TAM-S1, mapper 97: the board of Kaiketsu Yanchamaru. One register, written anywhere in
// $8000-$BFFF, selects a 16 KB PRG ROM bank at $C000-$FFFF in its bits 4-0 under the ROM's
// last bank fixed at $8000-$BFFF, and drives CIRAM A10 from PPU A11 or PPU A10 by its bit 7.
// The chip has no bus conflicts, 8 KB of CHR over the pattern tables, no PRG RAM, no interrupt
// and no sound (NESdev wiki, "INES Mapper 097": Registers, PRG Setup).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct TamS1 {
  // Bits 4-0 of the register: the 16 KB bank at $C000-$FFFF; $8000-$BFFF is the ROM's last
  // bank. A bank above the ROM's count wraps as the address lines give (NESdev wiki, "INES
  // Mapper 097", Registers: "P = PRG Reg (16k @ $C000)", PRG Setup). 0 at power-on; a reset
  // leaves it, no reset line reaching the board (NESdev wiki, "Cartridge connector", the pin
  // list).
  std::uint8_t prgBank = 0;
  // Bit 7 of the register: clear, CIRAM A10 follows PPU A11, horizontal mirroring; set, PPU
  // A10, vertical (NESdev wiki, "INES Mapper 097", Registers: "M = Mirroring: %0 = Horz (PPU
  // A11), %1 = Vert (PPU A10)"). False at power-on.
  bool verticalMirroring = false;
  [[nodiscard]] bool operator==(const TamS1&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$BFFF drives the byte of the ROM's last bank and a read of $C000-$FFFF the selected
// bank's; a write to $8000-$BFFF loads the register with the data lines, bits 4-0 and 7, and a
// write to $C000-$FFFF lands nowhere. Every other address, $6000-$7FFF among them, is nobody's
// on this board and answers false with `data` untouched.
bool cpuCycle(TamS1& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the register's bit 7 says, and answers the pattern tables,
// $0000-$1FFF, from the CHR RAM or ROM: true for those addresses, false above them. A
// presentation with neither strobe low, an address alone, moves the lines and reads and
// writes nothing.
bool ppuAccess(TamS1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the register's bit 7 holds, Horizontal or Vertical. The cartridge's own
// mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const TamS1& board, const Cartridge&) noexcept;

// The board's IRQ output: the TAM-S1 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const TamS1&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the TAM-S1 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const TamS1&) noexcept;

}  // namespace neasant
