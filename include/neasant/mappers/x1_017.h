#pragma once

// Taito X1-017, mapper 82: the board of Kyuukyoku Harikiri Koushien, Kyuukyoku Harikiri
// Stadium's Heisei Gannen Ban and its third game, and SD Keiji Blader. Sixteen write-only
// registers at $7EF0-$7EFF: six CHR bank registers, two of 2 KB with the written byte's bit 0
// ignored and four of 1 KB, over the two halves of the pattern tables in the order a mode
// register's bit 1 selects; the mode register's bit 0 driving CIRAM A10 from PPU A11 or PPU
// A10; three RAM enables, each opening one region of the chip's 5 KB of RAM at $6000-$67FF,
// $6800-$6FFF and $7000-$73FF while the byte written last to it is $CA, $69 or $84; three PRG
// bank registers at $7EFA, $7EFB and $7EFC whose bits 5-2 select 8 KB banks at $8000, $A000 and
// $C000 under the ROM's last bank fixed at $E000, the four bits iNES mapper 82 reads, 128 KB
// at most; and an interrupt unit, a latch at $7EFD, a control register at $7EFE and an
// acknowledge at $7EFF, counting CPU cycles down from a value the latch gives and raising the
// IRQ output at zero while the control register allows it. Pull-downs inside the chip hold
// every data line low that nothing drives, so a read the board and the console both leave
// alone answers 0, the disabled RAM, the registers and the 2A03's own undriven bits included;
// the machine asks the board through pullsDataLinesDown. The 5 KB are the cartridge's save when
// it carries a battery. The chip has no bus conflicts and no sound (NESdev wiki, "Taito
// X1-017": the infobox, the lead, Banks, Registers).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct X1017 {
  // The six CHR bank registers, $7EF0-$7EF5 in turn: the first two the 2 KB banks, the byte
  // kept whole and its bit 0 ignored at the access; the last four the 1 KB banks. The first two
  // cover $0000-$0FFF and the last four $1000-$1FFF with the mode register's bit 1 clear, and
  // the other way about with it set. A bank above the ROM's count wraps as the address lines
  // give (NESdev wiki, "Taito X1-017", CHR bankings, CHR mode / Nametable arrangement). 0 at
  // power-on, a value the page does not give.
  std::array<std::uint8_t, 6> chrBanks{};
  // $7EF6 bit 0: set, CIRAM A10 follows PPU A10, vertical mirroring; clear, PPU A11,
  // horizontal. The page names the two as arrangements, "0: vertical (A11); 1: horizontal
  // (A10)" (NESdev wiki, "Taito X1-017", CHR mode / Nametable arrangement; "Mirroring",
  // Horizontal and Vertical). False at power-on.
  bool verticalMirroring = false;
  // $7EF6 bit 1: set, the two 2 KB banks are at $1000-$1FFF and the four 1 KB banks at
  // $0000-$0FFF; clear, the 2 KB banks at $0000-$0FFF and the 1 KB banks above (NESdev wiki,
  // "Taito X1-017", CHR mode / Nametable arrangement: "CHR A12 inversion"). False at power-on.
  bool chrInverted = false;
  // Whether the byte written last to $7EF7, $7EF8 and $7EF9 was $CA, $69 and $84 in turn: each
  // opens one region of the chip's RAM, $6000-$67FF, $6800-$6FFF and $7000-$73FF, to reads and
  // writes while it was, and any other byte closes it (NESdev wiki, "Taito X1-017", PRG RAM
  // enable 0, 1 and 2). All false at power-on.
  std::array<bool, 3> ramEnabled{};
  // The three PRG bank registers, $7EFA, $7EFB and $7EFC, each kept as the four-bit bank its
  // bits 5-2 spell, bit 2 the ROM's A13 and bit 5 its A16, the other bits dropped: the 8 KB
  // banks at $8000-$9FFF, $A000-$BFFF and $C000-$DFFF; $E000-$FFFF is the ROM's last bank. A
  // bank above the ROM's count wraps as the address lines give (NESdev wiki, "Taito X1-017", PRG
  // Select 0/1/2, iNES Mapper 082: "xxDC BAxx"; bit 6 "is not connected to any ASIC pin"). 0 at
  // power-on.
  std::array<std::uint8_t, 3> prgBanks{};
  // $7EFD, the value the counter reloads from (NESdev wiki, "Taito X1-017", IRQ Latch). 0 at
  // power-on.
  std::uint8_t irqLatch = 0;
  // The counter, in CPU cycles: loaded with ([$7EFD]+2)×16, or 17 when the latch is 0, by a
  // control write that disables counting, and with ([$7EFD]+1)×16, or 1, by a write to $7EFF;
  // while counting is enabled it counts one down every CPU cycle, before the cycle's access, and
  // stops at zero (NESdev wiki, "Taito X1-017", IRQ Control, IRQ Acknowledge and reload: "up to
  // 4112 cycles in the future"). 0 at power-on.
  std::uint16_t irqCounter = 0;
  // $7EFE bit 0: counting enabled (NESdev wiki, "Taito X1-017", IRQ Control: "1: Enable
  // counting"). False at power-on.
  bool irqCounting = false;
  // $7EFE bit 1: the pending interrupt reaches the /IRQ output while set, and is held off it
  // while clear (NESdev wiki, "Taito X1-017", IRQ Control: "1: Enable asserting /IRQ, 0:
  // don't"; "It's possible to generate multiple IRQs in a row by toggling the "I" bit above
  // before acknowledging the interrupt"). False at power-on.
  bool irqOutputEnabled = false;
  // $7EFE bit 2, which the page leaves unexplained beyond that the counter moves only while it
  // is clear (NESdev wiki, "Taito X1-017", IRQ Control: "Unknown. Counting only works if this
  // bit is 0"). False at power-on.
  bool irqCountBlocked = false;
  // The pending interrupt: raised when the count reaches zero, cleared by a write to $7EFF and
  // by nothing else, a reset included (NESdev wiki, "Taito X1-017", IRQ Acknowledge and reload:
  // "Any write to this register will de-assert IRQ"; "Cartridge connector", the pin list: no
  // reset line). False at power-on.
  bool irqFlag = false;
  [[nodiscard]] bool operator==(const X1017&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the counter. Before the access the counter,
// while counting is enabled and not blocked and it stands above zero, counts one down, and the
// count that reaches zero raises the pending interrupt. Then the access. Answers true when the
// board decodes the address: a read of $8000-$FFFF drives the byte of the window's bank, the
// three registers' banks and the ROM's last; a write there lands nowhere; a write to
// $7EF0-$7EFF lands in the register address bits 3-0 name; a read or a write of $6000-$67FF,
// $6800-$6FFF or $7000-$73FF with its region enabled reaches the byte at the address's offset
// from $6000 in `prgRam`, the chip's 5 KB in address order. A read of a register, an access to
// a region while it is disabled, and every other address below $8000 are nobody's on this
// board and answer false with `data` untouched; on the machine such a read answers 0, the
// pull-downs' level (pullsDataLinesDown).
bool cpuCycle(X1017& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the mode register's bit 0 says, and answers the pattern tables from
// the CHR ROM bank each window's register names, the 2 KB registers over the half the mode
// register's bit 1 puts them in and the 1 KB registers over the other: true for $0000-$1FFF,
// false above. A write to the ROM changes nothing; a presentation with neither strobe low, an
// address alone, moves the lines and nothing else.
bool ppuAccess(X1017& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the mode register's bit 0 holds, Vertical or Horizontal. The cartridge's own
// mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const X1017& board, const Cartridge&) noexcept;

// The board's IRQ output: the pending interrupt while the control register's bit 1 allows it.
[[nodiscard]] bool irqAsserted(const X1017& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the X1-017 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const X1017&) noexcept;

// Whether the board holds every data line low that nothing drives: the X1-017 does, so a read
// the board and the console both leave alone answers 0 on the machine, the disabled RAM, the
// chip's registers and the 2A03's undriven bits included (NESdev wiki, "Taito X1-017", the
// lead: "there is no functional open bus in games that use this hardware"). True.
[[nodiscard]] bool pullsDataLinesDown(const X1017&) noexcept;

}  // namespace neasant
