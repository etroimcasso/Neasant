#pragma once

// MMC4, mapper 10: Nintendo's FJROM and FKROM boards. PRG ROM is 16 KB banks, one
// switched over $8000-$BFFF by the register at $A000 and the ROM's last fixed over
// $C000-$FFFF; 8 KB of PRG RAM is at $6000-$7FFF. CHR ROM is 4 KB banks, two over each
// pattern table under the four registers and the two latches the MMC2 has, a latch
// moving after a read of any byte of $0FD8-$0FDF or $0FE8-$0FEF for the table at $0000
// and of $1FD8-$1FDF or $1FE8-$1FEF for the table at $1000, so each table switches on
// every row of the tile whose fetch moves its latch, the tile itself drawn from the
// bank before the move. The register at $F000 selects vertical or horizontal mirroring
// (NESdev wiki, "MMC4": the infobox, Banks, Registers, Hardware; "MMC2", Registers,
// CHR banking and Variants).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Mmc4 {
  // Bits 3-0 of the register at $A000-$AFFF: the 16 KB PRG ROM bank at $8000-$BFFF
  // (NESdev wiki, "MMC4", PRG ROM bank select). A bank past the ROM's end reaches the
  // bank its low bits name (NESdev wiki, "Mirroring", Memory Mirroring). 0 at power-on;
  // a reset leaves it, no reset line reaching the board (NESdev wiki, "Cartridge
  // connector", the pin list).
  std::uint8_t prgBank = 0;
  // The four CHR bank registers, bits 4-0 of a write to $B000-$BFFF, $C000-$CFFF,
  // $D000-$DFFF or $E000-$EFFF: [table][latch] is the 4 KB bank pattern table `table`
  // reads through, 0 for $0000-$0FFF and 1 for $1000-$1FFF, while its latch holds $FD
  // (0) or $FE (1) (NESdev wiki, "MMC4", Registers; "MMC2", the four CHR ROM bank select
  // registers). A bank past the ROM's end reaches the bank its low bits name (NESdev
  // wiki, "Mirroring", Memory Mirroring). 0 at power-on; a reset leaves them.
  std::array<std::array<std::uint8_t, 2>, 2> chrBank{};
  // The two latches, one a pattern table: false is $FD and true $FE, selecting the
  // register the table reads through; latch 0 moves on a read of $0FD8-$0FDF or
  // $0FE8-$0FEF and latch 1 on a read of $1FD8-$1FDF or $1FE8-$1FEF, after the byte is
  // answered (NESdev wiki, "MMC4", Banks). Both $FD at power-on; a reset leaves them.
  std::array<bool, 2> latch{};
  // Bit 0 of the register at $F000-$FFFF: false vertical mirroring, CIRAM A10 from PPU
  // A10, and true horizontal, from PPU A11 (NESdev wiki, "MMC2", Mirroring; "MMC4",
  // Registers; "Mirroring", Horizontal and Vertical). false at power-on; a reset leaves
  // it.
  bool horizontal = false;
  [[nodiscard]] bool operator==(const Mmc4&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the byte of the switched bank or of the fixed last one, a write
// there loads the register bits 14-12 of the address select, $A000-$AFFF the PRG bank,
// $B000-$EFFF the four CHR banks in that order, $F000-$FFFF the mirroring, with
// $8000-$9FFF reaching no register; a read of $6000-$7FFF drives the PRG RAM byte while
// the cartridge carries RAM, and a write there lands. $4020-$5FFF, and the window on a
// cartridge with no RAM, is nobody's and answers false with `data` untouched.
bool cpuCycle(Mmc4& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 as the mirroring register says — and answers the pattern tables,
// $0000-$1FFF, from the bank the table's latch and registers select: true for those
// addresses, false above them. A read of $0FD8-$0FDF or $0FE8-$0FEF then sets latch 0
// to $FD or $FE, and a read of $1FD8-$1FDF or $1FE8-$1FEF sets latch 1 likewise, after
// the byte is answered from the bank in effect. A write lands nothing in the ROM and
// moves no latch; a presentation with neither strobe low, an address alone, moves the
// CIRAM lines and nothing else.
bool ppuAccess(Mmc4& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the mirroring register holds: Vertical while bit 0 is clear and
// Horizontal while it is set. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Mmc4& board, const Cartridge&) noexcept;

// The board's IRQ output: the MMC4 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Mmc4&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the MMC4 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Mmc4&) noexcept;

}  // namespace neasant
