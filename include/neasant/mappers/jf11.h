#pragma once

// Jaleco's JF-11 and JF-14 boards, mapper 140: GNROM's banking with the register at
// $6000-$7FFF. The register holds the 32 KB PRG ROM bank over $8000-$FFFF in its bits 5-4 and
// the 8 KB CHR ROM bank over the pattern tables in its bits 3-0. No ROM answers at
// $6000-$7FFF, so a write there meets no bus conflict and a read answers nothing; the board
// carries no PRG RAM, has no interrupt and no sound, and its nametable arrangement is fixed
// (NESdev wiki, "INES Mapper 140": the lead, Disch's notes; "GxROM", Solder pad config).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Jf11 {
  // Bits 5-4 of the register: the 32 KB bank at $8000-$FFFF, holding the bits the cartridge's
  // PRG ROM has banks for (NESdev wiki, "INES Mapper 140", Disch's notes: "P = Selects 32k PRG
  // @ $8000"). 0 at power-on; a reset leaves it, no reset line reaching the board (NESdev wiki,
  // "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bits 3-0 of the register: the 8 KB CHR ROM bank over the pattern tables, holding the bits
  // the cartridge's CHR ROM has banks for (NESdev wiki, "INES Mapper 140", Disch's notes: "C =
  // Selects 8k CHR @ $0000"). 0 at power-on.
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Jf11&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the selected 32 KB bank, a write there lands nowhere, and a
// write to $6000-$7FFF loads the register with the data lines. A read of $6000-$7FFF, and
// every address below, is nobody's on this board and answers false with `data` untouched.
bool cpuCycle(Jf11& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical, and
// answers the pattern tables, $0000-$1FFF, from the CHR ROM bank the register selects: true
// for those addresses, false above them. A write to the ROM changes nothing. A presentation
// with neither strobe low, an address alone, moves the CIRAM lines and reads and writes
// nothing.
bool ppuAccess(Jf11& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Jf11&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the JF-11 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Jf11&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the JF-11 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Jf11&) noexcept;

}  // namespace neasant
