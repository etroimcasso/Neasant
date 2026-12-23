#pragma once

// BNROM, mapper 34: the board with one register over its PRG ROM. Its PRG ROM is 32 KB
// banks, one to four of them, one at a time over $8000-$FFFF as bits 1-0 of the
// register select; a write anywhere in $8000-$FFFF loads the register, and the ROM's
// byte at that address drives the data lines with the CPU's, so the register takes the
// AND of the two. Its CHR is 8 KB, ROM or RAM, unbanked over the pattern tables; its
// nametable arrangement is fixed by a solder pad; it carries no PRG RAM (NESdev wiki,
// "INES Mapper 034": the opening, BNROM's infobox, Banks and Register; "NES 2.0
// submappers", 034). Mapper 34 also names the NINA-001 board, which boardFor refuses by
// its CHR size or its submapper. The register is the board's one piece of state.

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Bnrom {
  // Bits 1-0 of the bank select register: the 32 KB bank at $8000-$FFFF, holding the
  // bits the cartridge's PRG ROM has banks for (NESdev wiki, "INES Mapper 034", BNROM,
  // Register: PRG A16-A15). 0 at power-on; a reset leaves it, no reset line reaching
  // the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  [[nodiscard]] bool operator==(const Bnrom&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the byte of the selected bank, and a write there loads the
// register with the data lines ANDed with the ROM's byte at that address. Every other
// address, $6000-$7FFF among them, is nobody's on this board and answers false with
// `data` untouched.
bool cpuCycle(Bnrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 from PPU A11 under horizontal mirroring and PPU A10 under
// vertical — and answers the pattern tables, $0000-$1FFF, from the 8 KB of CHR, the
// ROM's byte or the RAM's: true for those addresses, false above them. A write lands in
// the RAM and changes nothing in a ROM. A presentation with neither strobe low, an
// address alone, moves the CIRAM lines and reads and writes nothing.
bool ppuAccess(Bnrom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Bnrom&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: BNROM has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Bnrom&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): BNROM has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Bnrom&) noexcept;

}  // namespace neasant
