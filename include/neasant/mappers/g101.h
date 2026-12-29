#pragma once

// Irem G-101, mapper 32: the board of Image Fight, Major League, Kaiketsu Yanchamaru 2 and
// Perman. Two registers select 8 KB PRG ROM banks, one at $8000-$9FFF and one at $A000-$BFFF,
// under the ROM's last two banks fixed at $C000 and $E000; a mode bit swaps the first select
// with the second-last bank, so the select stands at $C000-$DFFF and the fixed bank at
// $8000-$9FFF; eight registers select 1 KB CHR ROM banks over the pattern tables; a mirroring
// bit drives CIRAM A10 from PPU A10 or PPU A11. Major League's board, submapper 1, ties CIRAM
// A10 high and disconnects the mode and mirroring register. The board's 8 KB of PRG RAM, which
// the chip does not decode, answers $6000-$7FFF on its own: Image Fight keeps its map there. The
// chip has no interrupt and no sound (NESdev wiki, "INES Mapper 032": Banks, Registers, Notes;
// "NES 2.0 submappers", 032).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct G101 {
  // The two PRG select registers, bits 4-0: $8000-$8FFF's the 8 KB bank at $8000-$9FFF, or at
  // $C000-$DFFF under the mode bit; $A000-$AFFF's the bank at $A000-$BFFF. A bank above the
  // ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 032", PRG Select 0,
  // PRG Select 1). 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 2> prgBanks{};
  // $9000-$9FFF bit 1: clear, the first select's bank stands at $8000-$9FFF and the ROM's
  // second-last bank at $C000-$DFFF; set, the other way about. Held clear on Major League's
  // board, submapper 1, whose register is disconnected (NESdev wiki, "INES Mapper 032",
  // Mirroring Control, PRG Mode; Notes). False at power-on.
  bool prgMode = false;
  // $9000-$9FFF bit 0: clear, CIRAM A10 follows PPU A10, vertical mirroring; set, PPU A11,
  // horizontal. Held clear on submapper 1, where CIRAM A10 is tied high whatever the bit
  // (NESdev wiki, "INES Mapper 032", Mirroring Control, PRG Mode; Notes). False at power-on.
  bool horizontalMirroring = false;
  // The eight CHR bank registers, $B000-$B007 by address bits 2-0, one per 1 KB window from
  // $0000 upward, the byte whole. A bank above the ROM's count wraps as the address lines give
  // (NESdev wiki, "INES Mapper 032", CHR-ROM Bank Select and its table). 0 at power-on.
  std::array<std::uint8_t, 8> chrBanks{};
  [[nodiscard]] bool operator==(const G101&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the two selects' banks and the ROM's last
// two, laid as the mode bit says; a write to $8000-$FFFF lands in the register address bits
// 15-12 name, $8 and $A the two selects, $9 the mode and mirroring bits on every board but
// Major League's, $B the CHR register address bits 2-0 name, nothing else of the address
// counting, and $C to $F nothing; at $6000-$7FFF the board's PRG RAM when the cartridge carries
// it, a read answered and a write landing. Every other address, and that window on a cartridge
// with no RAM, is nobody's on this board and answers false with `data` untouched.
bool cpuCycle(G101& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the mirroring bit says, or high on submapper 1, and answers the
// pattern tables from the 1 KB CHR ROM bank each window's register names: true for
// $0000-$1FFF, false above. A write to the ROM changes nothing; a presentation with neither
// strobe low, an address alone, moves the lines and nothing else.
bool ppuAccess(G101& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board drives: on submapper 1 the upper single screen, CIRAM A10 tied
// high; otherwise the mirroring bit's, Vertical or Horizontal. The cartridge's own mirroring
// value is not consulted.
[[nodiscard]] Mirroring mirroring(const G101& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the G-101 has none, so false.
[[nodiscard]] bool irqAsserted(const G101&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the G-101 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const G101&) noexcept;

}  // namespace neasant
