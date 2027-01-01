#pragma once

// Taito X1-005, mapper 80 and mapper 207: under mapper 80 the board of Minelvaton Saga,
// Kyonsees 2, the Kyuukyoku Harikiri Stadium games, Mirai Shinwa Jarvas, Taito Grand Prix and
// Yamamura Misa Suspense, and under mapper 207 Fudou Myouou Den's board, which wires the chip's
// CHR A17 output to CIRAM A10 in place of its nametable output. Eleven write-only registers at
// $7EF0-$7EFF, answering at $7E70-$7E7F as well because the chip ignores address line 7: six
// CHR bank registers, two of 2 KB over $0000-$0FFF with the written byte's bit 0 ignored and
// four of 1 KB over $1000-$1FFF; a nametable register whose bit 0 drives CIRAM A10 from PPU A11
// or PPU A10 under mapper 80 and drives nothing under mapper 207, where bit 7 of the first 2 KB
// register drives CIRAM A10 for $2000-$27FF and bit 7 of the second for $2800-$2FFF; a RAM
// enable that opens the chip's 128 bytes of RAM to reads and writes while the byte written last
// is $A3, mirrored at $7EF9; and three PRG bank registers of six bits at $7EFA, $7EFC and
// $7EFE, each answering at the odd address above it, selecting 8 KB banks at $8000, $A000 and
// $C000 under the ROM's last bank fixed at $E000. The 128 bytes answer $7F00-$7FFF with
// address line 7 ignored, and are the cartridge's save when it carries a battery. The chip has
// no bus conflicts, no interrupt and no sound (NESdev wiki, "Taito X1-005": the infobox, the
// lead, Memory map, Registers, Notes; "INES Mapper 207": the lead, Registers, Mirroring).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct X1005 {
  // The six CHR bank registers, $7EF0-$7EF5 in turn: the first two the 2 KB banks at $0000 and
  // $0800, the byte kept whole and its bit 0 ignored at the access; the last four the 1 KB banks
  // at $1000, $1400, $1800 and $1C00. A bank above the ROM's count wraps as the address lines
  // give (NESdev wiki, "Taito X1-005", CHR bankings: "Bit 0 of written bank number is ignored
  // when switching 2K banks"). Under mapper 207 bit 7 of the first two, the chip's CHR A17
  // output for a 2 KB window, also drives CIRAM A10, the first register's for $2000-$27FF and
  // the second's for $2800-$2FFF (NESdev wiki, "INES Mapper 207", Registers, Mirroring). 0 at
  // power-on, a value the page does not give.
  std::array<std::uint8_t, 6> chrBanks{};
  // $7EF6 bit 0: set, CIRAM A10 follows PPU A10, vertical mirroring; clear, PPU A11,
  // horizontal. The page names the two as arrangements, "0: vertical (A11); 1: horizontal
  // (A10)" (NESdev wiki, "Taito X1-005", Nametable arrangement; "Mirroring", Horizontal and
  // Vertical). Under mapper 207 the register takes the write and drives no line (NESdev wiki,
  // "INES Mapper 207", Registers: $7EF6 "now ignored"). False at power-on.
  bool verticalMirroring = false;
  // Whether the byte written last to $7EF8, or to its mirror $7EF9, was $A3: the chip's 128
  // bytes answer reads and writes while it was, and nothing otherwise (NESdev wiki, "Taito
  // X1-005", Internal RAM permission: "Writing $A3 here enables reading and writing to internal
  // RAM, other values disable"). False at power-on.
  bool ramEnabled = false;
  // The three PRG bank registers, bits 5-0 of $7EFA, $7EFC and $7EFE, each also written at the
  // odd address above it: the 8 KB banks at $8000-$9FFF, $A000-$BFFF and $C000-$DFFF;
  // $E000-$FFFF is the ROM's last bank. A bank above the ROM's count wraps as the address lines
  // give (NESdev wiki, "Taito X1-005", PRG bankings, Memory map). 0 at power-on.
  std::array<std::uint8_t, 3> prgBanks{};
  [[nodiscard]] bool operator==(const X1005&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the three registers' banks and the ROM's
// last; a write there lands nowhere; a write to $7E70-$7E7F or $7EF0-$7EFF lands in the
// register address bits 3-0 name, $7EF7 in none; a read or a write of $7F00-$7FFF with the RAM
// enabled reaches the byte address bits 6-0 name in `prgRam`, the chip's 128 bytes. A read of a
// register, an access to the RAM while it is disabled, and every other address below $8000 are
// nobody's on this board and answer false with `data` untouched.
bool cpuCycle(X1005& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF, with A10 as the nametable register says under mapper 80 and, under mapper 207,
// bit 7 of the CHR register the address's bits 12-10 select, the first 2 KB register over
// $2000-$27FF, the second over $2800-$2FFF and the four 1 KB registers over $3000-$3FFF; and
// answers the pattern tables from the CHR ROM bank each window's register names, 2 KB below
// $1000 and 1 KB above: true for $0000-$1FFF, false above. A write to the ROM changes nothing;
// a presentation with neither strobe low, an address alone, moves the lines and nothing else.
bool ppuAccess(X1005& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the lines spell: under mapper 80 Vertical or Horizontal from the nametable
// register; under mapper 207 the lower single screen with bit 7 of both 2 KB registers clear,
// the upper with both set, and Horizontal with one set. The cartridge's own mirroring value is
// not consulted.
[[nodiscard]] Mirroring mirroring(const X1005& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the X1-005 has none, so false.
[[nodiscard]] bool irqAsserted(const X1005&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the X1-005 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const X1005&) noexcept;

}  // namespace neasant
