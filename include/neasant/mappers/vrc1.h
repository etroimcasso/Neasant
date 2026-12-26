#pragma once

// Konami VRC1, mapper 75: the board of six Famicom cartridges by Konami and Jaleco. Three
// registers select 8 KB PRG ROM banks at $8000, $A000 and $C000 under the ROM's last bank, fixed
// at $E000; two registers select 4 KB CHR ROM banks over the two pattern tables, each bank a
// five-bit number whose low four bits one register holds and whose high bit the control
// register holds; the control register's low bit drives CIRAM A10, and on a cartridge wired for
// four screens of nametable RAM the bit is ignored and the board's own 4 KB answers. Every
// register is decoded from address bits 14-12; the board has no bus conflicts, no PRG RAM and no
// IRQ (NESdev wiki, "VRC1": the infobox, Banks, Registers; "Mirroring", 4-Screen).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Vrc1 {
  // The three PRG select registers, $8000, $A000 and $C000, bits 3-0: the 8 KB bank at
  // $8000-$9FFF, $A000-$BFFF and $C000-$DFFF in turn; $E000-$FFFF is the ROM's last bank. A bank
  // above the ROM's count wraps as the address lines give (NESdev wiki, "VRC1", Banks, PRG Select
  // 0, PRG Select 1, PRG Select 2). 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 3> prgBanks{};
  // Bit 0 of the control register at $9000: clear, CIRAM A10 follows PPU A10, the Vertical
  // value; set, PPU A11, the Horizontal value. Latched on every cartridge, and ignored on one
  // with four screens of nametable RAM (NESdev wiki, "VRC1", Mirroring Control, CHR bits). False
  // at power-on.
  bool horizontal = false;
  // The two 4 KB CHR bank numbers, five bits each: bits 3-0 from $E000 for the table at
  // $0000-$0FFF and from $F000 for the table at $1000-$1FFF, bit 4 from bit 1 and bit 2 of the
  // control register in turn. A bank above the ROM's count wraps as the address lines give
  // (NESdev wiki, "VRC1", CHR Select 0, CHR Select 1, Mirroring Control, CHR bits). 0 at
  // power-on.
  std::array<std::uint8_t, 2> chrBanks{};
  // The nametable RAM of a cartridge wired for four screens: every presentation of $2000-$3FFF
  // is answered from it at the address's low twelve bits, with the console's 2 KB disabled and
  // CIRAM A10 low. Filled from the config's RAM seed at power-on like every RAM, and carried
  // unused on every other cartridge (NESdev wiki, "VRC1", Mirroring Control, CHR bits: the
  // mirroring bit is ignored on a cartridge wired for four-screen VRAM; "Mirroring", 4-Screen: a
  // 6264 chip in place of the console's RAM, 4 KB of it used).
  std::array<std::uint8_t, 4096> fourScreenRam{};
  [[nodiscard]] bool operator==(const Vrc1&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the ROM's last bank at $E000; a write to
// $8000-$FFFF lands in the register address bits 14-12 select, $8, $A and $C the three PRG
// selects, $9 the control register, $E and $F the two CHR selects, $B and $D nothing. Every
// address below $8000 is nobody's on this board and answers false with `data` untouched: the
// board has no PRG RAM.
bool cpuCycle(Vrc1& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. On a cartridge with four screens, answers $2000-$3FFF from the
// board's own RAM with the console's RAM disabled; otherwise drives the CIRAM lines on every
// presentation, enabled for $2000-$3FFF and A10 as the control register's bit 0 says. Answers
// the pattern tables from the 4 KB CHR ROM bank each table's number names: true for
// $0000-$1FFF, and for $2000-$3FFF on a four-screen cartridge; false otherwise. A write to the
// ROM changes nothing; a presentation with neither strobe low, an address alone, moves the lines
// and nothing else.
bool ppuAccess(Vrc1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board drives: FourScreen on a cartridge wired for it, otherwise Vertical
// or Horizontal as the control register's bit 0 says. The cartridge's own horizontal or vertical
// value is not consulted.
[[nodiscard]] Mirroring mirroring(const Vrc1& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the VRC1 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Vrc1&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the VRC1 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Vrc1&) noexcept;

}  // namespace neasant
