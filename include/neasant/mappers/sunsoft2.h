#pragma once

// Sunsoft-2, mappers 89 and 93: one chip on two boards. A write anywhere in $8000-$FFFF loads its
// register, and the ROM, enabled by /ROMSEL alone, drives its byte onto the data lines with the
// CPU's, so the register takes the AND of the two. On both boards bits 6-4 select the 16 KB PRG
// ROM bank at $8000-$BFFF under the ROM's last bank at $C000-$FFFF. On the Sunsoft-3 board,
// mapper 89, the board of Tenka no Goikenban: Mito Koumon, bit 7 and bits 2-0 select the 8 KB CHR
// ROM bank over the pattern tables and bit 3 selects which kilobyte of the console's nametable
// RAM every nametable reaches. On the Sunsoft-3R board, mapper 93, the board of Shanghai and
// Fantasy Zone, the CHR is 8 KB of RAM, unbanked, which the chip's CHR line 0 enables: while bit
// 0 is clear the RAM takes no write and answers no read, and the nametable arrangement is fixed
// by the board. Neither board carries PRG RAM or has an interrupt or sound (NESdev wiki, "INES
// Mapper 089": the lead, Registers, PRG Setup; "INES Mapper 093": the lead, Registers, PRG
// Setup).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Sunsoft2 {
  // Bits 6-4 of the register: the 16 KB PRG ROM bank at $8000-$BFFF, kept whole, the window
  // reading the bank the ROM's lines give; $C000-$FFFF is the ROM's last bank (NESdev wiki,
  // "INES Mapper 089" and "INES Mapper 093", Registers: the P field, PRG Setup). 0 at power-on;
  // a reset leaves it, no reset line reaching the board (NESdev wiki, "Cartridge connector", the
  // pin list).
  std::uint8_t prgBank = 0;
  // The chip's four CHR bank lines, kept whole: the register's bits 2-0 as lines 2-0 and its bit
  // 7 as line 3. On the Sunsoft-3 board they are the 8 KB CHR ROM bank over the pattern tables,
  // the window reading the bank the ROM's lines give; on the Sunsoft-3R board line 0 enables the
  // 8 KB of CHR RAM and lines 3-1 reach nothing (NESdev wiki, "INES Mapper 089", Registers: "C =
  // Select 8k CHR @ $0000"; "INES Mapper 093", the lead: "the CHR bank lines are still hooked up
  // to the RAM, explaining the RAM enable bit", Registers: "E = CHR RAM enable"). 0 at power-on:
  // on the Sunsoft-3R board the RAM is disabled until the first write.
  std::uint8_t chrLines = 0;
  // Bit 3 of the register. On the Sunsoft-3 board it is the kilobyte of the console's nametable
  // RAM every nametable reaches, false the lower and true the upper, driven onto CIRAM A10 on
  // every PPU presentation; on the Sunsoft-3R board the chip latches it and the board wires
  // nothing to it (NESdev wiki, "INES Mapper 089", Registers: "M = Mirroring: 0 = 1ScA, 1 =
  // 1ScB"; "INES Mapper 093", the lead: "fixed mirroring"; "Mirroring", Single-Screen). False at
  // power-on.
  bool upperScreen = false;
  [[nodiscard]] bool operator==(const Sunsoft2&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$BFFF drives the byte of the selected bank and a read of $C000-$FFFF the last bank's; a
// write to $8000-$FFFF loads the register with the data lines ANDed with the ROM's byte at that
// address. Every other address, $6000-$7FFF among them, is nobody's on this board and answers
// false with `data` untouched.
bool cpuCycle(Sunsoft2& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF, with A10 the screen the register selects on the Sunsoft-3 board and from PPU A11
// under horizontal mirroring or PPU A10 under vertical on the Sunsoft-3R board. On the Sunsoft-3
// board it answers the pattern tables from the 8 KB CHR ROM bank the lines select, a write to
// the ROM changing nothing; on the Sunsoft-3R board it answers them from the CHR RAM while line
// 0 is set, and while it is clear answers nothing, a read leaving the data lines as they are and
// a write landing nowhere. True for $0000-$1FFF answered, false above and false for the RAM
// disabled. A presentation with neither strobe low, an address alone, moves the CIRAM lines and
// reads and writes nothing.
bool ppuAccess(Sunsoft2& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board gives: on the Sunsoft-3 board SingleScreenLower while the register's
// bit 3 is clear and SingleScreenUpper while it is set, the cartridge's own mirroring value not
// consulted; on the Sunsoft-3R board the mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Sunsoft2& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the Sunsoft-2 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Sunsoft2&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the Sunsoft-2 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Sunsoft2&) noexcept;

}  // namespace neasant
