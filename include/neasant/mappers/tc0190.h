#pragma once

// Taito TC0190, mapper 33: the board of Insector X, Operation Wolf, Power Blazer and the
// Bakushou!! Jinsei Gekijou games, and of Don Doko Don's TC0350 without its interrupt. Two
// registers select 8 KB PRG ROM banks at $8000-$9FFF and $A000-$BFFF under the ROM's last two
// banks, fixed at $C000 and $E000; two registers select 2 KB CHR ROM banks over $0000-$0FFF by
// their whole byte, reaching 512 KB, and four select 1 KB banks over $1000-$1FFF, reaching the
// first 256 KB; a bit of the first PRG register drives CIRAM A10 from PPU A10 or PPU A11. The
// chip reads address bits 13 and 1-0 of a write to $8000-$BFFF and nothing else of it; it has no
// interrupt and no sound (NESdev wiki, "INES Mapper 033": the lead, Disch's notes, the note on
// the 2 KB banks).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Tc0190 {
  // The two PRG select registers, bits 5-0 of $8000 and of $8001: the 8 KB bank at $8000-$9FFF
  // and the bank at $A000-$BFFF; $C000-$DFFF and $E000-$FFFF are the ROM's last two banks. A
  // bank above the ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 033",
  // Registers, PRG Setup). 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 2> prgBanks{};
  // $8000 bit 6: clear, CIRAM A10 follows PPU A10, vertical mirroring; set, PPU A11, horizontal
  // (NESdev wiki, "INES Mapper 033", Registers: "M = Mirroring (0=Vert, 1=Horz)"). False at
  // power-on.
  bool horizontalMirroring = false;
  // The six CHR bank registers, $8002, $8003 and $A000-$A003 in turn: the first two the 2 KB
  // banks at $0000 and $0800, the byte whole as a count of 2 KB; the last four the 1 KB banks
  // at $1000, $1400, $1800 and $1C00. A bank above the ROM's count wraps as the address lines
  // give (NESdev wiki, "INES Mapper 033", Registers, CHR Setup, the note on the 2 KB banks). 0
  // at power-on.
  std::array<std::uint8_t, 6> chrBanks{};
  [[nodiscard]] bool operator==(const Tc0190&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the two selects' banks and the ROM's last
// two; a write to $8000-$BFFF lands in the register address bits 13 and 1-0 name, nothing else
// of the address counting: $8000 the first PRG select with the mirroring bit, $8001 the second,
// $8002 and $8003 the 2 KB CHR registers, $A000-$A003 the 1 KB ones; a write to $C000-$FFFF
// lands nowhere. Every other address, $6000-$7FFF among them, is nobody's on this board and
// answers false with `data` untouched.
bool cpuCycle(Tc0190& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the mirroring bit says, and answers the pattern tables from the CHR
// ROM bank each window's register names, 2 KB below $1000 and 1 KB above: true for
// $0000-$1FFF, false above. A write to the ROM changes nothing; a presentation with neither
// strobe low, an address alone, moves the lines and nothing else.
bool ppuAccess(Tc0190& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the mirroring bit holds, Vertical or Horizontal. The cartridge's own
// mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Tc0190& board, const Cartridge&) noexcept;

// The board's IRQ output: the TC0190 has none, so false.
[[nodiscard]] bool irqAsserted(const Tc0190&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the TC0190 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Tc0190&) noexcept;

}  // namespace neasant
