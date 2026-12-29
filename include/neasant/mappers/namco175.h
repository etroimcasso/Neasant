#pragma once

// Namco 175 and 340, mapper 210: the chips of Namco's 110F0B and CS000x boards, each banking the
// PRG ROM in three 8 KB windows under the ROM's last bank and selecting each of the eight 1 KB
// pattern-table pages from a register of its own, with no IRQ, no sound, no nametable from CHR
// and none of the 163's chip RAM. The 175 enables the 8 KB of PRG RAM at $6000-$7FFF, or the
// 2 KB repeated through it, by one register and takes its nametable arrangement from a solder
// pad; the 340 carries no RAM and selects the arrangement, a single screen, vertical or
// horizontal, in the top two bits of its first PRG select. Which chip a board is: submapper 1
// the 175 and 2 the 340; under submapper 0 the 175 when the header's battery bit is set or a NES
// 2.0 header names PRG RAM, and the 340 otherwise (NESdev wiki, "INES Mapper 210": the
// infoboxes, the comparison table, Banks, Registers, Notes; "NES 2.0 submappers", 210).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Namco175 {
  // The eight CHR select registers, $8000 to $BFFF, one per $800 of address, each the 1 KB CHR
  // ROM bank of the pattern-table page its position names, $0000 to $1C00; a bank above the
  // ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 210", CHR Select and
  // its table). 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 8> chrBanks{};
  // The three PRG select registers, $E000, $E800 and $F000, bits 5-0: the 8 KB PRG ROM bank at
  // $8000-$9FFF, at $A000-$BFFF and at $C000-$DFFF; $E000-$FFFF is the ROM's last bank. A bank
  // above the ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 210", Banks,
  // PRG Select 1, 2 and 3). 0 at power-on.
  std::array<std::uint8_t, 3> prgBanks{};
  // $E000 bits 7-6 as written: on the 340 the nametable arrangement, 0 the lower single screen,
  // 1 vertical, 2 the upper single screen and 3 horizontal; on the 175 held and driving nothing,
  // its arrangement being a solder pad's (NESdev wiki, "INES Mapper 210", PRG Select 1: "Namco
  // 340 only: Select mirroring"; the 175's infobox: "H or V fixed"). 0 at power-on: a 340 shows
  // the lower single screen until the first write.
  std::uint8_t arrangement = 0;
  // $C000 bit 0 on the 175: set, the PRG RAM at $6000-$7FFF is read and written, repeated
  // through the window when it is 2 KB; clear, the window is nobody's. The 340 has no such
  // register: the write lands nowhere and the field stays false (NESdev wiki, "INES Mapper 210",
  // External PRG RAM enable: "Namco 175 only"; Banks: "mirrored if smaller than 8 KB"). False at
  // power-on.
  bool prgRamEnabled = false;
  [[nodiscard]] bool operator==(const Namco175&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the three selects' banks at $8000, $A000 and
// $C000 and the ROM's last 8 KB bank at $E000; a write to $8000-$FFFF lands in the register
// address bits 15-11 name, $8000 to $BFFF the eight CHR selects, $C000 the RAM enable on a 175,
// $E000, $E800 and $F000 the PRG selects with the arrangement bits in the first, and
// $C800-$DFFF and $F800-$FFFF nowhere; on a 175 that carries PRG RAM, $6000-$7FFF reads and
// writes it while the enable is set. Every other address, and the window otherwise, is nobody's
// on this board and answers false with `data` untouched.
bool cpuCycle(Namco175& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF with A10 as the arrangement says, the register's on a 340 and the cartridge's on a
// 175, and answers the pattern tables from the 1 KB CHR ROM banks the eight registers select:
// true for $0000-$1FFF, false otherwise. A write to the ROM changes nothing; a presentation with
// neither strobe low, an address alone, moves the lines and nothing else.
bool ppuAccess(Namco175& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board drives: on a 340 the one $E000 bits 7-6 name, SingleScreenLower,
// Vertical, SingleScreenUpper or Horizontal; on a 175 the cartridge's own, Horizontal or
// Vertical, the solder pad's.
[[nodiscard]] Mirroring mirroring(const Namco175& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: neither chip has one, so false.
[[nodiscard]] bool irqAsserted(const Namco175&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): neither chip has any, so 0.
[[nodiscard]] std::int16_t audioLevel(const Namco175&) noexcept;

}  // namespace neasant
