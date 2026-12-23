#pragma once

// CNROM, mapper 3: the board with one latch over its CHR ROM. Its PRG ROM is 16 KB,
// repeated across $8000-$FFFF, or 32 KB; its CHR is 8 KB banks of ROM, one to sixteen of
// them, one at a time over the pattern tables as the latch selects; a write
// anywhere in $8000-$FFFF loads the latch, and on a board with bus conflicts the ROM's
// byte at that address drives the data lines with the CPU's, so the latch takes the
// AND of the two. Its nametable arrangement is fixed by a solder pad. Namco's board
// adds 2 KB of PRG RAM at $6000-$7FFF (NESdev wiki, "CNROM": the infobox, Banks,
// Registers, Hardware, Solder Pad Configuration; "NES 2.0 submappers", 003). The latch
// is the board's one piece of state.

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Cnrom {
  // The bank select latch: the 8 KB bank of CHR ROM over the pattern tables, holding
  // the bits the cartridge's CHR has banks for: bits 1-0 on the board with up to 32 KB
  // and bits 3-0 on the oversize board (NESdev wiki, "CNROM", Registers). The two bits
  // that drive the security diodes on the 32 KB board are not kept: "Emulators need
  // not emulate the functionality of security diodes" (Hardware, Security diodes). 0 at
  // power-on; a reset leaves it, no reset line reaching the board (NESdev wiki,
  // "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  [[nodiscard]] bool operator==(const Cnrom&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the PRG ROM byte, the 16 KB board's repeated, a write there
// loads the latch with the data lines ANDed with the ROM's byte at that address unless
// the cartridge's submapper is 1, and on a cartridge carrying Namco's 2 KB of PRG RAM
// a read of $6000-$7FFF drives the RAM byte and a write lands, the 2 KB repeated
// through the window. Every other address, and the window on every other cartridge, is
// nobody's on this board and answers false with `data` untouched.
bool cpuCycle(Cnrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 from PPU A11 under horizontal mirroring and PPU A10 under
// vertical — and answers the pattern tables, $0000-$1FFF, from the CHR ROM bank the
// latch selects: true for those addresses, false above them. A write to the ROM
// changes nothing. A presentation with neither strobe low, an address alone, moves the
// CIRAM lines and reads and writes nothing.
bool ppuAccess(Cnrom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Cnrom&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: CNROM has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Cnrom&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): CNROM has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Cnrom&) noexcept;

}  // namespace neasant
