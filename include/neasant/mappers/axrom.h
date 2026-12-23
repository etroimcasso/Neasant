#pragma once

// AxROM, mapper 7: the board with one register over its PRG ROM and its nametables.
// Its PRG ROM is 32 KB banks, one to eight of them, one at a time over $8000-$FFFF as
// bits 2-0 of the register select; bit 4 selects which kilobyte of the console's
// nametable RAM every nametable reaches, the lower or the upper; a write anywhere in
// $8000-$FFFF loads the register, and on a board with bus conflicts the ROM's byte at
// that address drives the data lines with the CPU's, so the register takes the AND of
// the two. Its CHR is 8 KB of RAM over the pattern tables, and it carries no PRG RAM
// (NESdev wiki, "AxROM": the infobox, Board types, Overview, Banks, Registers,
// Hardware; "Mirroring", Single-Screen; "NES 2.0 submappers", 007). The register is
// the board's one piece of state, kept as its two destinations.

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Axrom {
  // Bits 2-0 of the bank select register: the 32 KB bank at $8000-$FFFF, holding the
  // bits the cartridge's PRG ROM has banks for (NESdev wiki, "AxROM", Registers and
  // Board types: one bit on the 64 KB board, two on 128 KB, three on 256 KB). 0 at
  // power-on; a reset leaves it, no reset line reaching the board (NESdev wiki,
  // "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  // Bit 4 of the register: the kilobyte of the console's nametable RAM every nametable
  // reaches, false the lower and true the upper, driven onto CIRAM A10 on every PPU
  // presentation (NESdev wiki, "AxROM", Registers: "Select 1 KB VRAM page for all 4
  // nametables"; "Mirroring", Single-Screen: "AxROM latches PRG D4"). false at
  // power-on; a reset leaves it.
  bool upperPage = false;
  [[nodiscard]] bool operator==(const Axrom&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the byte of the selected bank, and a write there loads the
// register with the data lines, ANDed with the ROM's byte at that address when the
// cartridge's submapper is 2 and taken whole under 0 and 1. Every other address,
// $6000-$7FFF among them, is nobody's on this board and answers false with `data`
// untouched.
bool cpuCycle(Axrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 the page the register selects on every address — and answers
// the pattern tables, $0000-$1FFF, from the CHR RAM: true for those addresses, false
// above them. A presentation with neither strobe low, an address alone, moves the
// CIRAM lines and reads and writes nothing.
bool ppuAccess(Axrom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the register holds: SingleScreenLower while bit 4 is clear and
// SingleScreenUpper while it is set. The cartridge's own mirroring value is not
// consulted.
[[nodiscard]] Mirroring mirroring(const Axrom& board, const Cartridge&) noexcept;

// The board's IRQ output: AxROM has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Axrom&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): AxROM has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Axrom&) noexcept;

}  // namespace neasant
