#pragma once

// CPROM, mapper 13: the board with one register over its CHR RAM. Its PRG ROM is 32 KB,
// unbanked over $8000-$FFFF; its CHR is 16 KB of RAM in four 4 KB pages, the first page
// fixed over $0000-$0FFF and the page bits 1-0 of the register select over
// $1000-$1FFF. A write anywhere in $8000-$FFFF loads the register, and the ROM's byte
// at that address drives the data lines with the CPU's, so the register takes the AND
// of the two. Its nametables are wired vertical, and it carries no PRG RAM (NESdev
// wiki, "CPROM": Overview, Banks, Registers, Hardware; "74161", Latch Implementation).
// The register is the board's one piece of state.

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Cprom {
  // Bits 1-0 of the bank select register: the 4 KB page of CHR RAM over $1000-$1FFF,
  // page 0 being the page $0000-$0FFF always reaches (NESdev wiki, "CPROM", Banks and
  // Registers). 0 at power-on; a reset leaves it, no reset line reaching the board
  // (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Cprom&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the PRG ROM byte, and a write there loads the register with the
// data lines ANDed with the ROM's byte at that address. Every other address,
// $6000-$7FFF among them, is nobody's on this board and answers false with `data`
// untouched.
bool cpuCycle(Cprom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 from PPU A10, the vertical wiring — and answers the pattern
// tables from the CHR RAM, $0000-$0FFF from its first page and $1000-$1FFF from the page
// the register selects: true for those addresses, false above them. A presentation
// with neither strobe low, an address alone, moves the CIRAM lines and reads and writes
// nothing.
bool ppuAccess(Cprom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for: Vertical.
[[nodiscard]] Mirroring mirroring(const Cprom&, const Cartridge&) noexcept;

// The board's IRQ output: CPROM has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Cprom&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): CPROM has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Cprom&) noexcept;

}  // namespace neasant
