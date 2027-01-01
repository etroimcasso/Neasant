#pragma once

// The board of mapper 87, which the NESdev wiki names J87: Jaleco's JF-0x boards and JF-10,
// Taito's FC-009 and Konami's MF4034 and 30xxA. Its PRG ROM is 16 KB, the same bank at $8000
// and $C000, or 32 KB unbanked; its CHR is 8 KB banks of ROM, one to four, one at a time over
// the pattern tables as a register written at $6000-$7FFF selects, the register's bit 0 the
// bank's high bit and its bit 1 the low. No ROM answers at $6000-$7FFF, so a write there meets
// no bus conflict and a read answers nothing; solder pads fix horizontal or vertical
// mirroring; the board carries no PRG RAM and has no interrupt and no sound (NESdev wiki,
// "INES Mapper 087": the infobox, the lead, Banks, Bank Select).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Mapper87 {
  // The 8 KB CHR ROM bank over the pattern tables: the register's bit 0 as the bank's bit 1
  // and its bit 1 as the bank's bit 0, holding the bits the cartridge's CHR ROM has banks for
  // (NESdev wiki, "INES Mapper 087", Bank Select: "xxxx xxLH", "High CHR bit", "Low CHR bit").
  // 0 at power-on; a reset leaves it, no reset line reaching the board (NESdev wiki,
  // "Cartridge connector", the pin list).
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Mapper87&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the PRG ROM byte, the 16 KB board's repeated; a write there lands
// nowhere; a write to $6000-$7FFF loads the register with the data lines' bits 1-0. A read of
// $6000-$7FFF, and every address below, is nobody's on this board and answers false with
// `data` untouched.
bool cpuCycle(Mapper87& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical, and
// answers the pattern tables, $0000-$1FFF, from the CHR ROM bank the register selects: true
// for those addresses, false above them. A write to the ROM changes nothing. A presentation
// with neither strobe low, an address alone, moves the CIRAM lines and reads and writes
// nothing.
bool ppuAccess(Mapper87& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Mapper87&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the board has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Mapper87&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the board has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Mapper87&) noexcept;

}  // namespace neasant
