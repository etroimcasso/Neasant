#pragma once

// Namco 108, mapper 206: the chip of Namco's 34xx boards and of Nintendo's DxROM, with Namco's
// 109, 118 and 119 and Tengen's MIMIC-1, which bank as it does; the MMC3's predecessor. Two
// ports at $8000-$9FFF, decoded by address bit 0 alone: a write to an even address names one of
// eight bank registers in its bits 2-0, with no mode bits above them, and a write to an odd
// address loads it. Two registers select 2 KB CHR ROM banks at $0000 and $0800 and four select
// 1 KB banks at $1000 to $1C00, never swapped; two select 8 KB PRG ROM banks at $8000 and $A000
// under the ROM's last two banks, fixed at $C000 and $E000. The nametable arrangement is a
// solder pad's, or the board carries four screens of nametable RAM of its own; the chip has no
// IRQ, no PRG RAM and no sound. Submapper 1 is the 3407, 3417 and 3451 boards, whose 32 KB of
// PRG ROM is wired to the CPU's own lines, unbanked. Three boards rewire the same chip's CHR
// outputs and take their own mapper numbers: NAMCOT-3446, mapper 76, where the four 1 KB
// registers select 2 KB banks at $0000, $0800, $1000 and $1800 over 128 KB of CHR and the two
// 2 KB registers reach nothing; mapper 88's board, where PPU A12 is the CHR ROM's A16, so
// $0000-$0FFF is banked within the ROM's first 64 KB and $1000-$1FFF within its second, a ROM of
// 64 KB or less banking as the 108's own; and NAMCOT-3425, mapper 95, where CHR A15, bit 5 of
// the register for the address's slot, is CIRAM A10, so the two 2 KB registers select each
// nametable's kilobyte, horizontal or a single screen (NESdev wiki, "INES Mapper 206": the
// infobox, the lead, Bank select, Bank data, Submappers, Variants; "INES Mapper 076"; "INES
// Mapper 088"; "INES Mapper 095"; "MMC3": Banks, Bank select, Bank data, MMC3-like chips
// variants; "NES 2.0 submappers", 206; "TxROM", Various notes).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Namco108 {
  // The bank select port, $8000-$9FFF even, bits 2-0: the bank register the next write to the
  // odd port loads; the five bits above them, the MMC3's modes, do not exist on this chip
  // (NESdev wiki, "INES Mapper 206", Bank select: "note the absence of any control bits in the
  // upper five bits"). 0 at power-on.
  std::uint8_t bankSelect = 0;
  // The eight bank registers R0-R7 as the bank data port loaded them: R0 and R1 the 2 KB CHR
  // banks at $0000 and $0800, bits 5-1 kept and bit 0 clear; R2-R5 the 1 KB CHR banks at $1000,
  // $1400, $1800 and $1C00, bits 5-0; R6 and R7 the 8 KB PRG banks at $8000 and $A000, bits 3-0;
  // on NAMCOT-3446 R2-R5 are the 2 KB banks, bits 5-0, and R0 and R1 reach nothing; on
  // NAMCOT-3425 bit 5 of R0 and of R1 also drives CIRAM A10 for the nametables in their slots
  // (NESdev wiki, "INES Mapper 206", Bank data: "Only bits 5-1 exist for the two 2 KiB CHR
  // banks, only bits 5-0 exist for the four 1 KiB CHR banks, and only bits 3-0 exist for the two
  // 8 KiB PRG banks"). 0 at power-on.
  std::array<std::uint8_t, 8> banks{};
  // The four-screen board's nametable RAM: on a cartridge naming four screens (bit 3 of the
  // header's byte 6, or FourScreen in the config) every presentation of $2000-$3FFF is answered
  // from it at the address's low twelve bits, with the console's 2 KB disabled and CIRAM A10
  // low. Filled from the config's RAM seed at power-on like every RAM, and carried unused on
  // every other cartridge (NESdev wiki, "INES Mapper 206", the lead: "one game uses 4-screen
  // nametables (Gauntlet, DRROM)"; "TxROM", Various notes: an 8 KB chip of which 4 KB is used,
  // the console's VRAM always disabled).
  std::array<std::uint8_t, 4096> fourScreenRam{};
  [[nodiscard]] bool operator==(const Namco108&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the two registers' banks at $8000 and $A000
// and the ROM's last two banks at $C000 and $E000, or under submapper 1 the ROM's four banks in
// address order, the registers loaded and reaching nothing; a write to $8000-$9FFF lands in the
// port address bit 0 names, the bank select or the bank data; a write to $A000-$FFFF lands
// nowhere. Every other address, $6000-$7FFF among them, is nobody's on this board and answers
// false with `data` untouched.
bool cpuCycle(Namco108& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF with A10 as the cartridge's arrangement says, or on a four-screen board disabled
// with A10 low, or on NAMCOT-3425 as bit 5 of the CHR bank register for the address's slot
// says, and answers the pattern tables from the 2 KB banks the first two registers name at
// $0000 and $0800 and the 1 KB banks the next four name at $1000 to $1C00, on NAMCOT-3446 the
// 2 KB banks the four 1 KB registers name at $0000 to $1800, and on mapper 88's board with PPU
// A12 as the ROM's A16: true for $0000-$1FFF; on a four-screen board true for $2000-$3FFF as
// well, answered from the board's own RAM; false otherwise. A write to the ROM changes nothing;
// a presentation with neither strobe low, an address alone, moves the lines and nothing else.
bool ppuAccess(Namco108& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board drives: FourScreen on a four-screen board; on NAMCOT-3425 the one
// the two 2 KB registers' bit 5 spell, a single screen when they agree and Horizontal when they
// differ; otherwise the cartridge's own, Horizontal or Vertical, the solder pad's.
[[nodiscard]] Mirroring mirroring(const Namco108& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the chip has none, so false.
[[nodiscard]] bool irqAsserted(const Namco108&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the Namco 108 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Namco108&) noexcept;

}  // namespace neasant
