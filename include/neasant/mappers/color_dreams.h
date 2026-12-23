#pragma once

// Color Dreams, mapper 11: the board with one eight-bit register over its PRG ROM and
// its CHR ROM. Its PRG ROM is 32 KB banks, one to four of them, one at a time over
// $8000-$FFFF as bits 1-0 of the register select; its CHR is 8 KB banks of ROM, one to
// sixteen, one at a time over the pattern tables as bits 7-4 select; bits 3-2 drive the
// board's lockout defeat and reach no memory. A write anywhere in $8000-$FFFF loads the
// register, and on a board with bus conflicts the ROM's byte at that address drives the
// data lines with the CPU's, so the register takes the AND of the two. Its nametable
// arrangement is fixed by a solder pad, and it carries no PRG RAM (NESdev wiki, "Color
// Dreams": the infobox, the submappers, Banks, Registers, Hardware; "74377"; "NES 2.0
// submappers", 011). The register is the board's one piece of state, kept as its two
// bank fields.

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct ColorDreams {
  // Bits 1-0 of the bank select register: the 32 KB bank at $8000-$FFFF, holding the
  // bits the cartridge's PRG ROM has banks for (NESdev wiki, "Color Dreams", Registers
  // and the infobox: up to four banks). 0 at power-on; a reset leaves it, no reset line
  // reaching the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bits 7-4 of the register: the 8 KB bank of CHR ROM over the pattern tables, holding
  // the bits the cartridge's CHR ROM has banks for (Registers and the infobox: up to
  // sixteen banks). 0 at power-on; a reset leaves it.
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const ColorDreams&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the byte of the selected bank, and a write there loads the
// register with the data lines, ANDed with the ROM's byte at that address unless the
// cartridge's submapper is 1. Every other address, $6000-$7FFF among them, is nobody's
// on this board and answers false with `data` untouched.
bool cpuCycle(ColorDreams& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 from PPU A11 under horizontal mirroring and PPU A10 under
// vertical — and answers the pattern tables, $0000-$1FFF, from the CHR ROM bank the
// register selects: true for those addresses, false above them. A write to the ROM
// changes nothing. A presentation with neither strobe low, an address alone, moves the
// CIRAM lines and reads and writes nothing.
bool ppuAccess(ColorDreams& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const ColorDreams&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the Color Dreams board has none, so never asserted.
[[nodiscard]] bool irqAsserted(const ColorDreams&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the Color Dreams board has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const ColorDreams&) noexcept;

}  // namespace neasant
