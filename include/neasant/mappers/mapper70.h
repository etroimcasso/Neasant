#pragma once

// The board of mappers 70 and 152: Family Trainer's, Kamen Rider Club's and Space Shadow's
// latch, and the same latch wired for one screen on Arkanoid II's and Gegege no Kitarou 2's
// board. A write anywhere in $8000-$FFFF loads the latch, and the ROM, enabled by /ROMSEL
// alone, drives its byte onto the data lines with the CPU's, so the latch takes the AND of
// the two. Bits 6-4 select the 16 KB PRG ROM bank at $8000-$BFFF under the ROM's last bank,
// fixed at $C000-$FFFF, and bits 3-0 select the 8 KB CHR ROM bank over the pattern tables. Bit
// 7 goes by the wiring: on mapper 70's board it is the PRG bank's fourth bit, PRG A17, and the
// nametable arrangement is fixed by the board; on mapper 152's board it is CIRAM A10, the
// lower or the upper single screen. The header names the wiring: mapper 152 is the one-screen
// board, and so is mapper 70 with the alternative-nametables bit set, the mark an iNES header
// uses for the one-screen board under mapper 70. The board carries no PRG RAM and has no
// interrupt and no sound (NESdev wiki, "INES Mapper 070": Registers, PRG Setup, the note;
// "INES Mapper 152": Registers, PRG Setup).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Mapper70 {
  // Bits 6-4 of the latch: the low three bits of the 16 KB PRG ROM bank at $8000-$BFFF, kept
  // whole, the window reading the bank the ROM's lines give; $C000-$FFFF is the ROM's last bank
  // (NESdev wiki, "INES Mapper 070", Registers: "PPPP CCCC", PRG Setup; "INES Mapper 152",
  // Registers: "MPPP CCCC"). 0 at power-on; a reset leaves it, no reset line reaching the board
  // (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bit 7 of the latch. On mapper 70's board it is the PRG bank's bit 3, PRG A17, which a 256 KB
  // ROM has and a smaller one leaves unconnected; on the one-screen board, mapper 152's or
  // mapper 70's under the header's alternative-nametables bit, it is CIRAM A10, false the lower
  // kilobyte of the console's nametable RAM for every nametable and true the upper, driven on
  // every PPU presentation (NESdev wiki, "INES Mapper 070", Registers: the fourth P bit, the
  // note; "INES Mapper 152", Registers: "M = Mirroring: 0 = 1ScA, 1 = 1ScB"; "Mirroring",
  // Single-Screen). False at power-on.
  bool bit7 = false;
  // Bits 3-0 of the latch: the 8 KB CHR ROM bank over the pattern tables, kept whole, the window
  // reading the bank the ROM's lines give (NESdev wiki, "INES Mapper 070" and "INES Mapper 152",
  // Registers: "C = Selects 8k CHR @ $0000"). 0 at power-on.
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Mapper70&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$BFFF drives the byte of the selected bank and a read of $C000-$FFFF the last bank's;
// a write to $8000-$FFFF loads the latch with the data lines ANDed with the ROM's byte at that
// address. Every other address, $6000-$7FFF among them, is nobody's on this board and answers
// false with `data` untouched.
bool cpuCycle(Mapper70& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF, with A10 the screen the latch's bit 7 selects on the one-screen board and from
// PPU A11 under horizontal mirroring or PPU A10 under vertical on mapper 70's board, and
// answers the pattern tables from the 8 KB CHR ROM bank the latch selects: true for
// $0000-$1FFF, false above. A write to the ROM changes nothing. A presentation with neither
// strobe low, an address alone, moves the CIRAM lines and reads and writes nothing.
bool ppuAccess(Mapper70& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board gives: on the one-screen board SingleScreenLower while the latch's
// bit 7 is clear and SingleScreenUpper while it is set, the cartridge's own mirroring value not
// consulted; on mapper 70's board the mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Mapper70& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the board has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Mapper70&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the board has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Mapper70&) noexcept;

}  // namespace neasant
