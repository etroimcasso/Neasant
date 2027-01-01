#pragma once

// Jaleco's JF-13 board, mapper 86: the board of Moero!! Pro Yakyuu. A 74HC139 decodes writes
// to $6000-$7FFF into two 74HC174 registers. The register at $6000-$6FFF holds the 32 KB PRG
// ROM bank over $8000-$FFFF in its bits 5-4 and the 8 KB CHR ROM bank over the pattern tables
// in its bit 6 and bits 1-0. The register at $7000-$7FFF holds the µPD7756C speech IC's track
// in its bits 3-0, its /START line in bit 4 and its /RESET line in bit 5, held and driving
// nothing: the chip's samples are in a ROM inside it that no image carries. No ROM answers at
// $6000-$7FFF, so a write there meets no bus conflict and a read answers nothing; the board
// carries no PRG RAM, has no interrupt, and its nametable arrangement is fixed, its parts
// switching nothing (NESdev wiki, "INES Mapper 086": the lead, Hardware, PRG and CHR bank,
// Audio control).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Jf13 {
  // Bits 5-4 of the register at $6000-$6FFF: the 32 KB bank at $8000-$FFFF, holding the bits
  // the cartridge's PRG ROM has banks for (NESdev wiki, "INES Mapper 086", PRG and CHR bank:
  // "Select 32 KiB PRG bank at $8000"). 0 at power-on; a reset leaves it, no reset line
  // reaching the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bit 6 of the register over its bits 1-0, as bits 2-0 of the 8 KB CHR ROM bank over the
  // pattern tables, holding the bits the cartridge's CHR ROM has banks for (NESdev wiki, "INES
  // Mapper 086", PRG and CHR bank: "Select 8 KiB CHR bank at $0000"). 0 at power-on.
  std::uint8_t chrBank = 0;
  // Bits 3-0 of the register at $7000-$7FFF, the µPD7756C's track number; held and driving
  // nothing, the chip's samples being in a ROM inside it that no image carries (NESdev wiki,
  // "INES Mapper 086", Audio control: "Track number"). 0 at power-on.
  std::uint8_t speechTrack = 0;
  // Bit 4 of the register at $7000-$7FFF, the µPD7756C's /START line; held and driving nothing
  // (NESdev wiki, "INES Mapper 086", Audio control: "While 0 and no sound is currently playing,
  // start (or restart) sound specified in lower 4 bits"). False at power-on.
  bool speechStartLine = false;
  // Bit 5 of the register at $7000-$7FFF, the µPD7756C's /RESET line; held and driving nothing
  // (NESdev wiki, "INES Mapper 086", Audio control: "If 0 for at least 19µs=34cycles, the
  // µPD7756C is reset and sound playback stops"). False at power-on.
  bool speechResetLine = false;
  [[nodiscard]] bool operator==(const Jf13&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the selected 32 KB bank, a write there lands nowhere, a write
// to $6000-$6FFF loads the bank register with the data lines and a write to $7000-$7FFF the
// speech register. A read of $6000-$7FFF, and every address below, is nobody's on this board
// and answers false with `data` untouched.
bool cpuCycle(Jf13& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical, and
// answers the pattern tables, $0000-$1FFF, from the CHR ROM bank the select names: true for
// those addresses, false above them. A write to the ROM changes nothing. A presentation with
// neither strobe low, an address alone, moves the CIRAM lines and reads and writes nothing.
bool ppuAccess(Jf13& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Jf13&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the JF-13 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Jf13&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the speech IC's output is not built, so 0.
[[nodiscard]] std::int16_t audioLevel(const Jf13&) noexcept;

}  // namespace neasant
