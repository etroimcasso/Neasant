#pragma once

// MMC3, mapper 4: Nintendo's TxROM boards. Eight bank registers sit behind two ports: a
// write to an even address in $8000-$9FFF names a register and sets the two bank modes, and a
// write to an odd address there loads it. Six registers bank the CHR in 1 KB units over the
// pattern tables, two of them as 2 KB pairs, with the two halves swappable; two bank the PRG
// ROM in 8 KB units at $8000 and $A000, or at $C000 and $A000, with the ROM's last two banks
// fixed in the other windows. A register at $A000 selects the nametable arrangement; one at
// $A001 enables the 8 KB of PRG RAM at $6000-$7FFF and protects it from writes. The scanline
// counter is clocked by PPU A12 rising after three falling edges of M2 with the line low, as it
// does once a line while the sprites' patterns are fetched from $1000 and the background's from
// $0000; it reloads from the latch at $C000 when it is zero or a write to $C001 asked for a
// reload, and otherwise counts down; it raises the IRQ output at zero while $E001 has enabled
// it, and holds the output until $E000 acknowledges it. Two revisions differ at a reload of
// zero, selected by the submapper, and the MMC6 counts as the alternate one. Four wirings
// share the struct: the four-screen boards, whose 4 KB of nametable RAM answers in place of
// the console's; TxSROM, mapper 118, where bit 7 of the CHR bank register for a nametable's
// slot drives CIRAM A10 and the register at $A000 is bypassed; TQROM, mapper 119, where bit 6
// of a CHR bank register selects 8 KB of CHR RAM over the ROM for its slot; and the MMC6,
// submapper 1, whose 1 KB of RAM at $7000-$7FFF is enabled by bit 5 of $8000 and read and
// written in two halves under the four high bits of $A001 (NESdev wiki, "MMC3": Banks,
// Registers, IRQ Specifics, Board wiring variants, iNES Mapper 004 and MMC6; "NES 2.0
// submappers", 004; "TxROM"; "INES Mapper 118"; "INES Mapper 119"; "MMC6"; blargg's
// mmc3_test, 6-MMC6.s).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Mmc3 {
  // The bank select register: bits 2-0 name the bank register the next write to $8001
  // loads; bit 6 swaps the PRG windows, $8000 switchable and $C000 the second-last bank
  // while clear and the other way while set; bit 7 swaps the CHR halves, the two 2 KB banks
  // at $0000 and the four 1 KB banks at $1000 while clear and the other way while set; bits
  // 4-3 do nothing; bit 5 enables the MMC6's RAM under submapper 1 and does nothing on the
  // MMC3 (NESdev wiki, "MMC3", Bank select; "MMC6", Bank select). 0 at power-on.
  std::uint8_t bankSelect = 0;
  // The eight bank registers R0-R7 as the bank data port loaded them: R0 and R1 the 2 KB
  // CHR banks, their bit 0 ignored and kept clear; R2-R5 the 1 KB CHR banks; R6 and R7 the
  // 8 KB PRG banks, keeping bits 5-0, the chip's six PRG ROM address lines; on TxSROM bit 7
  // of a CHR register also drives CIRAM A10 for the nametable in its slot, and on TQROM bit
  // 6 selects the CHR RAM (NESdev wiki, "MMC3", Bank data; "INES Mapper 118" and "INES Mapper
  // 119", Bank data). 0 at power-on.
  std::array<std::uint8_t, 8> banks{};
  // The nametable arrangement register's bit 0: clear, CIRAM A10 follows PPU A10, the
  // page's horizontal arrangement and the Vertical value; set, PPU A11, the Horizontal
  // value (NESdev wiki, "MMC3", Nametable arrangement). 0 at power-on. Bypassed on TxSROM
  // and on a four-screen board.
  std::uint8_t nametable = 0;
  // The PRG RAM protect register: on the MMC3 its bits 7 and 6, bit 7 enabling the RAM at
  // $6000-$7FFF, which is nobody's while it is clear, and bit 6 denying writes; on the MMC6
  // its bits 7-4, read and write enables for the half at $7200-$73FF (bits 7 and 6) and the
  // half at $7000-$71FF (bits 5 and 4), held at zero while bit 5 of the bank select is clear
  // (NESdev wiki, "MMC3", PRG RAM protect; "MMC6", PRG RAM protect and Hardware). 0 at
  // power-on, the window disabled.
  std::uint8_t prgRamProtect = 0;
  // The IRQ latch: the value the counter reloads with (NESdev wiki, "MMC3", IRQ latch).
  std::uint8_t irqLatch = 0;
  // The scanline counter, clocked by filtered A12 (NESdev wiki, "MMC3", IRQ Specifics).
  std::uint8_t irqCounter = 0;
  // The reload flag a write to $C001 sets: the next clock reloads the counter and clears
  // it (NESdev wiki, "MMC3", IRQ reload and IRQ Specifics).
  bool irqReload = false;
  // Whether the flag cannot be set: a clock that found it set leaves it so until the next
  // clock, and a write to $C001 in between sets only the counter's bit 7 (NESdev wiki,
  // "MMC3", IRQ Specifics: the flag "cannot be set again until the next clock"; blargg's
  // mmc3_test readme, MMC3 Operation).
  bool irqReloadBlocked = false;
  // Whether a write to $E001 has enabled the output since the last write to $E000 (NESdev
  // wiki, "MMC3", IRQ disable and IRQ enable).
  bool irqEnabled = false;
  // The pending interrupt, the /IRQ output: set by a clock as the submapper's revision has
  // it, cleared by a write to $E000 and by nothing else, a reset included (NESdev wiki,
  // "MMC3", IRQ disable: "acknowledge any pending interrupts"; "Cartridge connector", the
  // pin list: no reset line).
  bool irqFlag = false;
  // PPU A12 as the chip last presented it, and the CPU cycles presented while it has been
  // low, held at three: the filter clocks the counter on a rise after three (NESdev wiki,
  // "MMC3", IRQ Specifics: "a rising edge after the line has remained low for three falling
  // edges of M2").
  bool ppuA12 = false;
  std::uint8_t a12LowCycles = 0;
  // The four-screen boards' nametable RAM: on a cartridge naming four screens (bit 3 of the
  // header's byte 6, or FourScreen in the config) every presentation of $2000-$3FFF is
  // answered from it at the address's low twelve bits, with the console's 2 KB disabled and
  // CIRAM A10 low. Filled from the config's RAM seed at power-on like every RAM, and carried
  // unused on every other cartridge (NESdev wiki, "TxROM", Various notes: an 8 KB chip of
  // which 4 KB is used, the console's VRAM always disabled, the chip's CIRAM A10 going
  // nowhere; "MMC3", Nametable arrangement: the register has no effect with four-screen
  // VRAM).
  std::array<std::uint8_t, 4096> fourScreenRam{};
  [[nodiscard]] bool operator==(const Mmc3&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the 8 KB bank the window's register or fixed bank selects, a
// write there loads the register bits 14-13 and 0 of the address name; on the MMC3 a read of
// $6000-$7FFF drives the PRG RAM byte while the cartridge carries the RAM and bit 7 of the
// protect register enables it, and a write there lands unless bit 6 denies it; on the MMC6
// $7000-$7FFF is the chip's kilobyte in two 512-byte halves repeated, decoded while bit 5 of
// the bank select is set and either half's read enable is, a half with its read enable clear
// reading zero and taking no write, a write landing where both of a half's enables are set;
// TQROM decodes no PRG RAM. Every other address, and a window while it is disabled, is
// nobody's on this board and answers false with `data` untouched. Every cycle counts toward
// the A12 filter while A12 is low, whatever its address.
bool cpuCycle(Mmc3& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Runs the A12 filter on the address, clocking the counter on
// a rise after three CPU cycles low; drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 as the nametable register says, or on TxSROM as bit 7 of the CHR bank
// register for the address's slot says, or on a four-screen board disabled with A10 low — and
// answers the pattern tables, $0000-$1FFF, from the 1 KB CHR bank the registers select, ROM or
// RAM, on TQROM the RAM when bit 6 of the bank register is set: true for those addresses; on
// a four-screen board true for $2000-$3FFF as well, answered from the board's own RAM; false
// otherwise. A presentation with neither strobe low, an address alone, moves the filter and
// the lines and reads and writes nothing.
bool ppuAccess(Mmc3& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board drives: FourScreen on a four-screen board; on TxSROM the one the
// four nametables' kilobytes spell, a single screen when the four agree, Horizontal when the
// upper pair agree and the lower pair agree on the other kilobyte, Vertical when the left
// column and the right column do, and Other for the four patterns none of those names; on a
// cartridge of submapper 2 the one its solder pad fixes; otherwise the nametable register's,
// Vertical or Horizontal.
[[nodiscard]] Mirroring mirroring(const Mmc3& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the pending interrupt, held until a write to $E000.
[[nodiscard]] bool irqAsserted(const Mmc3& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the MMC3 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Mmc3&) noexcept;

}  // namespace neasant
