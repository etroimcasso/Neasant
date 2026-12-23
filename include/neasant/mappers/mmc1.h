#pragma once

// MMC1, mapper 1: Nintendo's SxROM boards. The chip is written through a serial port: a
// write to $8000-$FFFF with bit 7 set clears the port and fixes the last 16 KB bank at
// $C000; five writes with bit 7 clear carry one bit each, the low bit first, and the
// fifth lands the five in the register bits 14 and 13 of its address select, the
// control register, the two CHR bank registers or the PRG bank register. PRG ROM is 16
// KB banks, 32 KB at a time or one bank switched with the first or the last fixed; CHR
// is 4 KB banks, two at a time or one 8 KB pair; the nametable arrangement is one
// screen, the lower or the upper kilobyte, vertical or horizontal, as the control
// register says; PRG RAM at $6000-$7FFF is enabled while bit 4 of the PRG bank register
// is clear. A board wires the CHR registers' upper bits to other lines as its sizes
// need: the PRG RAM's address lines on SOROM, SXROM and SZROM, PRG ROM A18 on SUROM and
// SXROM, and on SNROM a second PRG RAM enable, which in 4 KB CHR mode follows the
// register PPU A12 selects while the chip fetches. A write on the cycle after a write
// is ignored but for its bit 7 (NESdev wiki, "MMC1": Banks, Interface,
// Consecutive-cycle writes, Registers, SxROM connection variants, Summary, ASIC
// Revisions; "NES 2.0 submappers", 001).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Mmc1 {
  // The serial port: the bits received since the port was last cleared, the first in
  // bit 0, and how many, 0 to 4; the fifth write lands all five in a register and
  // clears both (NESdev wiki, "MMC1", Interface and Load register).
  std::uint8_t shift = 0;
  std::uint8_t shiftCount = 0;
  // The control register: bits 1-0 the nametable arrangement (0 one screen, the lower
  // kilobyte; 1 one screen, the upper; 2 vertical, CIRAM A10 from PPU A10; 3 horizontal,
  // from PPU A11), bits 3-2 the PRG bank mode (0 and 1 switch 32 KB at $8000; 2 fixes
  // the first bank at $8000 and switches $C000; 3 fixes the last bank at $C000 and
  // switches $8000), bit 4 the CHR bank mode (0 one 8 KB bank, 1 two 4 KB banks). $0C at
  // power-on, the last bank fixed at $C000 as the page finds every revision powers on
  // (NESdev wiki, "MMC1", Control and its power-on note); a write with bit 7 set ORs
  // $0C into it.
  std::uint8_t control = 0x0C;
  // The two CHR bank registers, five bits each: the 4 KB bank at $0000 and at $1000, or
  // in 8 KB mode the first's even bank over both. The bits above the lines the CHR has
  // are the board's other lines: the PRG RAM's address on SOROM, SXROM and SZROM, PRG
  // ROM A18 on SUROM and SXROM, and on SNROM a second PRG RAM enable, bit 4 set
  // disabling it (NESdev wiki, "MMC1", CHR bank 0, CHR bank 1, SxROM connection
  // variants and Summary). 0 at power-on.
  std::uint8_t chrBank0 = 0;
  std::uint8_t chrBank1 = 0;
  // The PRG bank register: bits 3-0 the 16 KB bank, bit 4 the PRG RAM disable of the
  // MMC1B, set disabling it (NESdev wiki, "MMC1", PRG bank and ASIC Revisions). 0 at
  // power-on.
  std::uint8_t prgBank = 0;
  // Whether the previous CPU cycle was a write, to any address: a write to the port
  // on the cycle after a write is ignored, its bit 7 reset excepted (NESdev wiki,
  // "MMC1", Consecutive-cycle writes).
  bool wroteLastCycle = false;
  // PPU A12 as the chip last drove it, which selects the CHR bank register whose upper
  // bits reach the PRG RAM and PRG ROM lines in 4 KB CHR mode (NESdev wiki, "MMC1",
  // Summary: the two registers' bits "must be set to the same values, or the PRG-ROM
  // and/or RAM will be bankswitched/enabled as the PPU renders").
  bool ppuA12 = false;
  [[nodiscard]] bool operator==(const Mmc1&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the byte of the bank the mode and the registers select, a write
// there loads the serial port (ignored when the previous cycle was a write, unless bit 7
// is set, which clears the port and ORs $0C into control), a read of $6000-$7FFF drives
// the PRG RAM byte while the cartridge has RAM and the board enables it, and a write to
// that RAM lands. Every other address, and the RAM window while it is disabled, is
// nobody's on this board and answers false with `data` untouched. Every cycle moves
// the write flag, whatever its address.
bool cpuCycle(Mmc1& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Keeps PPU A12 as presented, drives the CIRAM lines on
// every presentation — enabled for $2000-$3FFF, A10 as the control register's
// arrangement says — and answers the pattern tables, $0000-$1FFF, from the CHR bank
// the registers select, ROM or RAM: true for those addresses, false above them. A
// presentation with neither strobe low, an address alone, moves the lines and A12 and
// reads and writes nothing.
bool ppuAccess(Mmc1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the control register holds: one of the two single-screen values,
// Vertical or Horizontal. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Mmc1& board, const Cartridge&) noexcept;

// The board's IRQ output: the MMC1 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Mmc1&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the MMC1 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Mmc1&) noexcept;

}  // namespace neasant
