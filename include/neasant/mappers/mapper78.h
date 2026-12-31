#pragma once

// The board of Holy Diver and of Uchuusen: Cosmo Carrier, mapper 78. One latch, loaded by a
// write anywhere in $8000-$FFFF, selects a 16 KB PRG ROM bank at $8000-$BFFF in its bits 2-0
// and an 8 KB CHR ROM bank over the pattern tables in its bits 7-4, under the ROM's last 16 KB
// bank fixed at $C000-$FFFF; the ROM drives its byte onto the data lines with the CPU's, so
// the latch takes the AND of the two. Bit 3 reaches CIRAM A10 by one of two wirings: on
// Holy Diver's board it selects PPU A11 or PPU A10, horizontal or vertical mirroring; on
// Cosmo Carrier's it is the line itself, the lower or the upper single screen. The header
// names which board a cartridge is: submapper 3 is Holy Diver's and submapper 1 Cosmo
// Carrier's, and under submapper 0 the alternative-nametables bit set names Holy Diver's and
// clear Cosmo Carrier's. The board carries no PRG RAM and has no interrupt and no sound (NESdev
// wiki, "INES Mapper 078": Overview, Banks, Bank Select, Hardware; "NES 2.0 submappers", 078).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Mapper78 {
  // Bits 2-0 of the latch: the 16 KB bank at $8000-$BFFF, holding the bits the cartridge's PRG
  // ROM has banks for; $C000-$FFFF is the ROM's last bank (NESdev wiki, "INES Mapper 078",
  // Banks, Bank Select). 0 at power-on; a reset leaves it, no reset line reaching the board
  // (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bit 3 of the latch, driven onto CIRAM A10 through the board's wiring: on Holy Diver's board
  // clear is PPU A11 and set PPU A10, horizontal and vertical; on Cosmo Carrier's clear holds
  // the line low and set high, the lower and the upper single screen (NESdev wiki, "INES Mapper
  // 078", Bank Select: "Holy Diver: 0 = H, 1 = V. Cosmo Carrier: 0 = 1scA, 1 = 1scB",
  // Hardware). False at power-on.
  bool nametableBit = false;
  // Bits 7-4 of the latch: the 8 KB CHR ROM bank over $0000-$1FFF, holding the bits the
  // cartridge's CHR ROM has banks for (NESdev wiki, "INES Mapper 078", Bank Select). 0 at
  // power-on.
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Mapper78&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$BFFF drives the byte of the selected bank and a read of $C000-$FFFF the last bank's;
// a write to $8000-$FFFF loads the latch with the data lines ANDed with the ROM's byte at that
// address. Every other address, $6000-$7FFF among them, is nobody's on this board and answers
// false with `data` untouched.
bool cpuCycle(Mapper78& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the latch's bit 3 says through the cartridge's wiring, and answers the
// pattern tables from the selected 8 KB bank of CHR ROM: true for $0000-$1FFF, false above. A
// write to the ROM changes nothing; a presentation with neither strobe low, an address alone,
// moves the lines and nothing else.
bool ppuAccess(Mapper78& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the latch's bit 3 drives through the cartridge's wiring: Horizontal or
// Vertical on Holy Diver's board, SingleScreenLower or SingleScreenUpper on Cosmo Carrier's.
// The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Mapper78& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the board has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Mapper78&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the board has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Mapper78&) noexcept;

}  // namespace neasant
