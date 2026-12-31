#pragma once

// Irem's 74161 board, mapper 77: the board of Napoleon Senki. One latch, loaded by a write
// anywhere in $8000-$FFFF, selects a 32 KB PRG ROM bank over $8000-$FFFF in its low nibble and
// a 2 KB CHR ROM bank at $0000-$07FF in its high nibble; the ROM, enabled by /ROMSEL alone,
// drives its byte onto the data lines with the CPU's, so the latch takes the AND of the two.
// The board's 8 KB of CHR RAM answers $0800-$27FF, the two nametables at $2000-$27FF inside
// it; the console's RAM answers $2800-$2FFF; $3000-$3FFF reaches nothing. The board carries no
// PRG RAM and has no interrupt and no sound (NESdev wiki, "INES Mapper 077": Registers, CHR
// Setup, Hardware).

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

struct Irem74161 {
  // Bits 3-0 of the latch: the 32 KB bank at $8000-$FFFF, holding the bits the cartridge's PRG
  // ROM has banks for (NESdev wiki, "INES Mapper 077", Registers: "P = PRG Reg (32k @ $8000)").
  // 0 at power-on; a reset leaves it, no reset line reaching the board (NESdev wiki,
  // "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bits 7-4 of the latch: the 2 KB CHR ROM bank at $0000-$07FF, holding the bits the
  // cartridge's CHR ROM has banks for (NESdev wiki, "INES Mapper 077", Registers: "C = CHR Reg
  // (2k @ $0000)"). 0 at power-on.
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Irem74161&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the selected 32 KB bank, and a write there loads the latch
// with the data lines ANDed with the ROM's byte at that address. Every other address,
// $6000-$7FFF among them, is nobody's on this board and answers false with `data` untouched.
bool cpuCycle(Irem74161& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. $0000-$07FF is the selected 2 KB bank of CHR ROM, a write
// changing nothing; $0800-$27FF is the board's 8 KB of CHR RAM in address order, a read
// driving the byte and a write landing, the console's RAM disabled; $2800-$2FFF enables the
// console's RAM with CIRAM A10 from PPU A10; $3000-$3FFF reaches nothing. Answers true for
// $0000-$27FF, false above. A presentation with neither strobe low, an address alone, moves
// the CIRAM lines and reads and writes nothing.
bool ppuAccess(Irem74161& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the board is wired for: FourScreen, two nametables in its own RAM and two in
// the console's. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Irem74161&, const Cartridge&) noexcept;

// The board's IRQ output: the 74161 board has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Irem74161&) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the 74161 board has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Irem74161&) noexcept;

}  // namespace neasant
