#pragma once

// UxROM, mapper 2: the board with one register. Its PRG ROM is 16 KB banks, a power of
// two of them, the last fixed at $C000-$FFFF and any one of them at $8000-$BFFF as the
// register selects; a write anywhere in $8000-$FFFF loads the register, and on a board
// with bus conflicts the ROM's byte at that address drives the data lines with the
// CPU's, so the register takes the AND of the two. Its CHR is 8 KB of RAM or ROM over
// the pattern tables; its nametable mirroring is fixed by a solder pad (NESdev wiki,
// "UxROM": Banks, Solder pad config, Registers and Hardware). The register is the
// board's one piece of state.

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Uxrom {
  // The bank select register: the 16 KB bank at $8000-$BFFF, holding the bits the
  // cartridge's PRG ROM has banks for (NESdev wiki, "UxROM", Registers: UNROM's register
  // holds bits 2-0 and UOROM's bits 3-0). 0 at power-on; a reset leaves it, no reset line
  // reaching the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  [[nodiscard]] bool operator==(const Uxrom&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$BFFF drives the byte of the selected bank, a read of $C000-$FFFF the byte of
// the last bank, a write to $8000-$FFFF loads the register with the data lines ANDed
// with the ROM's byte at that address unless the cartridge's submapper is 1, a read of
// $6000-$7FFF drives the PRG RAM byte when the cartridge has RAM, and a write to that
// RAM lands. Every other address is nobody's on this board and answers false with `data`
// untouched.
bool cpuCycle(Uxrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical —
// and answers the pattern tables, $0000-$1FFF, from the CHR RAM or ROM: true for those
// addresses, false above them. A presentation with neither strobe low, an address alone,
// moves the CIRAM lines and reads and writes nothing.
bool ppuAccess(Uxrom&, const Cartridge& cartridge, PpuPins& pins, std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Uxrom&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: UxROM has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Uxrom&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): UxROM has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Uxrom&) noexcept;

}  // namespace neasant
