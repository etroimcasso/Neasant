#pragma once

// Sunsoft-4, mapper 68: the board of After Burner, Maharaja and Nantettatte!! Baseball. The
// chip maps a 16 KB PRG ROM bank at $8000-$BFFF under the ROM's last bank at $C000-$FFFF, 8 KB
// of PRG RAM at $6000-$7FFF while $F000 bit 4 enables it, four 2 KB CHR ROM banks over the
// pattern tables, and, while $E000 bit 4 is set, two 1 KB CHR ROM banks from the ROM's last
// 128 KB in place of the console's two nametable kilobytes, laid out by the arrangement $E000
// bits 1-0 select for the console's RAM and the ROM alike. Nantettatte!! Baseball's licensing
// IC and external ROM are not built: an image naming them by submapper 1 is refused (NESdev
// wiki, "INES Mapper 068": Overview, Banks, Registers, Nametable Mirroring Behavior).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Sunsoft4 {
  // The four CHR bank registers, $8000, $9000, $A000 and $B000 by address bits 13-12: the 2 KB
  // bank at one pattern-table window, from $0000 upward; a bank above the ROM's count wraps as
  // the address lines give (NESdev wiki, "INES Mapper 068", CHR Pattern Table ROM bank 0 to 3).
  // 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 4> chrBanks{};
  // $C000 and $D000 bits 6-0: the 1 KB CHR ROM bank that stands in for the console's lower and
  // upper nametable kilobytes while $E000 bit 4 is set; the bank's bit 7 is read as 1, so it is
  // in the ROM's last 128 KB (NESdev wiki, "INES Mapper 068", CHR Nametable ROM bank 0 and 1). 0
  // at power-on.
  std::array<std::uint8_t, 2> nametableBanks{};
  // $E000 bits 1-0 and 4: CIRAM A10 from PPU A10 (0), from PPU A11 (1), held low (2) or held
  // high (3), and in bit 4 whether $2000-$3FFF is answered by the two ROM banks (set) or by the
  // console's RAM (clear) (NESdev wiki, "INES Mapper 068", Nametable control, Nametable
  // Mirroring Behavior). 0 at power-on.
  std::uint8_t nametableControl = 0;
  // $F000 bits 3-0 the 16 KB bank at $8000-$BFFF and bit 4 the PRG RAM enable; $C000-$FFFF is
  // the ROM's last bank (NESdev wiki, "INES Mapper 068", PRG-ROM bank). 0 at power-on: the RAM
  // disabled.
  std::uint8_t prgBank = 0;
  [[nodiscard]] bool operator==(const Sunsoft4&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$BFFF drives the byte of the bank $F000 names and a read of $C000-$FFFF the last
// bank's; a write to $8000-$FFFF lands in the register address bits 14-12 select; at
// $6000-$7FFF, while $F000 bit 4 is set and the cartridge carries RAM, a read drives the RAM's
// byte and a write lands in it. The window while the RAM is disabled, and every address below
// $6000, is nobody's on this board and answers false with `data` untouched: the page has a read
// there answer open bus on every game, and the licensing IC a write there reaches on one
// cartridge is not built.
bool cpuCycle(Sunsoft4& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives CIRAM A10 on every presentation as $E000 bits 1-0 say.
// With bit 4 clear, CIRAM is enabled for $2000-$3FFF and the board answers the pattern tables
// alone from the 2 KB CHR ROM bank each window's register names: true for $0000-$1FFF, false
// above. With bit 4 set, CIRAM is never enabled and an access to $2000-$3FFF is answered from
// the 1 KB ROM bank the arrangement's A10 selects, $C000's for the lower kilobyte and $D000's
// for the upper, the bank's bit 7 read as 1: true for every address. A write to the ROM changes
// nothing; a presentation with neither strobe low moves the lines and nothing else.
bool ppuAccess(Sunsoft4& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement $E000 bits 1-0 hold, under the ROM nametables as under the console's RAM:
// Vertical, Horizontal, or one of the two single screens. The cartridge's own mirroring value
// is not consulted.
[[nodiscard]] Mirroring mirroring(const Sunsoft4& board, const Cartridge&) noexcept;

// The board has no IRQ output: false.
[[nodiscard]] bool irqAsserted(const Sunsoft4&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the Sunsoft-4 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Sunsoft4&) noexcept;

}  // namespace neasant
