#pragma once

// Jaleco's JF-17 board, mapper 72, and mapper 92, the same latch with its PRG window moved. A
// 74161, loaded by a write anywhere in $8000-$FFFF, holds the data lines' bits 7-4; the ROM,
// enabled by /ROMSEL alone, drives its byte onto the lines with the CPU's, so the latch takes
// the AND of the two. A rise of bit 7 from the previous write copies the write's bits 3-0 into
// the 16 KB PRG bank select, and a rise of bit 6 copies them into the 8 KB CHR bank select,
// each a 74174 clocked by the latch. On mapper 72 the selected bank is at $8000-$BFFF under
// the ROM's last bank at $C000-$FFFF; on mapper 92 the ROM's first bank is at $8000-$BFFF and
// the selected bank at $C000-$FFFF. Bits 5 and 4 are the µPD7756C speech IC's /RESET and
// /START lines, held and driving nothing: the chip's samples are in a ROM inside it that no
// image carries. A cuttable trace fixes horizontal or vertical mirroring; the board carries no
// PRG RAM and has no interrupt (NESdev wiki, "INES Mapper 072": Overview, Registers, Hardware,
// Disch's notes; "INES Mapper 092", PRG Setup).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Jf17 {
  // The 16 KB PRG bank select, a 74174 loaded with the data lines' bits 3-0 when the latch's
  // bit 7 rises, holding the bits the cartridge's PRG ROM has banks for: the bank at
  // $8000-$BFFF on mapper 72 and at $C000-$FFFF on mapper 92 (NESdev wiki, "INES Mapper 072",
  // PRG Bank select, Hardware; "INES Mapper 092", PRG Setup). 0 at power-on; a reset leaves it,
  // no reset line reaching the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // The 8 KB CHR bank select, the other 74174, loaded with the data lines' bits 3-0 when the
  // latch's bit 6 rises, holding the bits the cartridge's CHR ROM has banks for (NESdev wiki,
  // "INES Mapper 072", CHR Bank select, Hardware). 0 at power-on.
  std::uint8_t chrBank = 0;
  // Bit 7 of the latch as the last write left it. The PRG select loads on a write that sets
  // the bit while it was clear and on no other (NESdev wiki, "INES Mapper 072", PRG Bank
  // select: "When a 1 is written after a 0 was previously written, load the bank specified by
  // D"). False at power-on.
  bool prgStrobe = false;
  // Bit 6 of the latch as the last write left it; the CHR select loads on its rise likewise
  // (NESdev wiki, "INES Mapper 072", CHR Bank select). False at power-on.
  bool chrStrobe = false;
  // Bit 5 of the latch, the µPD7756C's /RESET line, low holding the chip in reset. The line is
  // held and drives nothing: the chip's samples are in a ROM inside it that no image carries
  // (NESdev wiki, "INES Mapper 072", Audio playback control, Hardware). False at power-on.
  bool speechResetLine = false;
  // Bit 4 of the latch, the µPD7756C's /START line, which with the address lines' bits 4-0
  // would start a sample; held and driving nothing, as the reset line is (NESdev wiki, "INES
  // Mapper 072", Audio playback control). False at power-on.
  bool speechStartLine = false;
  [[nodiscard]] bool operator==(const Jf17&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the select's bank and the fixed bank laid
// out by the cartridge's mapper number; a write there loads the latch with the data lines
// ANDed with the ROM's byte at that address, each select loading the byte's bits 3-0 when its
// strobe rises. Every other address, $6000-$7FFF among them, is nobody's on this board and
// answers false with `data` untouched.
bool cpuCycle(Jf17& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical, and
// answers the pattern tables, $0000-$1FFF, from the CHR ROM bank the select names: true for
// those addresses, false above them. A write to the ROM changes nothing. A presentation with
// neither strobe low, an address alone, moves the CIRAM lines and reads and writes nothing.
bool ppuAccess(Jf17& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Jf17&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the JF-17 has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Jf17&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the speech IC's output is not built, so 0.
[[nodiscard]] std::int16_t audioLevel(const Jf17&) noexcept;

}  // namespace neasant
