#pragma once

// Sunsoft-1, mapper 184: the Sunsoft-K board of Atlantis no Nazo, Kanshakudama Nage Kantarou no
// Toukaidou Gojuusan Tsugi and The Wing of Madoola. Its PRG ROM is 16 KB, the same bank at $8000
// and $C000, or 32 KB unbanked; its CHR is 4 KB banks of ROM, two to eight of them, one over each
// pattern-table window as a register written at $6000-$7FFF selects: bits 2-0 the bank at
// $0000-$0FFF from any bank, and bits 5-4 the bank at $1000-$1FFF from banks 4 to 7, the bank's
// bit 2 held high by the board. No ROM answers at $6000-$7FFF, so a write there meets no bus
// conflict and a read answers nothing; the board carries no PRG RAM, has no interrupt and no
// sound, and its nametable arrangement is fixed (NESdev wiki, "INES Mapper 184": the lead,
// Register).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Sunsoft1 {
  // Bits 2-0 of the register: the 4 KB CHR ROM bank at $0000-$0FFF, kept whole, the window
  // reading the bank the ROM's lines give (NESdev wiki, "INES Mapper 184", Register: "Select 4k
  // CHR bank from $0000-0FFF"). 0 at power-on; a reset leaves it, no reset line reaching the
  // board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t lowerBank = 0;
  // Bits 5-4 of the register: the low two bits of the 4 KB CHR ROM bank at $1000-$1FFF, whose
  // bit 2 the board holds high, so the window reads banks 4 to 7 on a 32 KB ROM and the bank the
  // ROM's lines give on a smaller one; bit 6 of the written byte is not kept (NESdev wiki, "INES
  // Mapper 184", Register: "Select 4k CHR bank from $1000-1FFF; only banks 4-7 selectable"). 0
  // at power-on.
  std::uint8_t upperBank = 0;
  [[nodiscard]] bool operator==(const Sunsoft1&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the PRG ROM byte, the 16 KB board's repeated; a write there lands nowhere;
// a write to $6000-$7FFF loads the register with the data lines' bits 5-4 and 2-0. A read of
// $6000-$7FFF, and every address below, is nobody's on this board and answers false with
// `data` untouched.
bool cpuCycle(Sunsoft1& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical, and
// answers the pattern tables from the 4 KB CHR ROM bank each window's field names, the upper
// window's from banks 4 to 7: true for $0000-$1FFF, false above. A write to the ROM changes
// nothing. A presentation with neither strobe low, an address alone, moves the CIRAM lines and
// reads and writes nothing.
bool ppuAccess(Sunsoft1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Sunsoft1&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the Sunsoft-1 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Sunsoft1&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the Sunsoft-1 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Sunsoft1&) noexcept;

}  // namespace neasant
