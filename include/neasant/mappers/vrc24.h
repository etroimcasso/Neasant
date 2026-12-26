#pragma once

// Konami VRC2 and VRC4, mappers 21, 22, 23 and 25: one struct for the two chips, the chip and
// the board's wiring chosen by the mapper number and the submapper. Each chip selects two 8 KB
// PRG ROM banks under the ROM's last two banks, fixed; banks eight 1 KB CHR ROM windows through
// registers written in two nibbles; and drives CIRAM A10 from a register. Its registers are
// told apart by two of the CPU's address lines, a different pair on each printed circuit board,
// so a write's register is the pair's two bits and address bits 14-12, and nothing else of the
// address. The VRC4 adds a swap of the $8000 and $C000 windows, an enable for the PRG RAM, a
// ninth CHR register bit, the two single-screen arrangements and the interrupt unit it shares
// with the VRC6 and VRC7; the VRC2 instead holds one bit at $6000-$6FFF, a latch whose readback
// each board wires its own way, and on mapper 22 its CHR registers skip their lowest bit. Under
// submapper 0 the three mapper numbers that hold more than one board answer both of their
// address-line pairs at once as a VRC4, the page's reading; a NES 2.0 submapper names one board
// (NESdev wiki, "VRC2 and VRC4": the infobox, Variations, VRC2 vs VRC4, iNES mappers, Banks,
// Registers, Microwire interface; "NES 2.0 submappers", 021, 023, 025; "VRC IRQ").

#include "neasant/mappers/vrc_irq.h"
#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Vrc24 {
  // The two PRG select registers, bits 4-0: $8000-$8003's the 8 KB bank at $8000-$9FFF, or at
  // $C000-$DFFF under the VRC4's swap mode; $A000-$A003's the bank at $A000-$BFFF. A bank above
  // the ROM's count wraps as the address lines give (NESdev wiki, "VRC2 and VRC4", PRG Select 0,
  // PRG Select 1). 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 2> prgBanks{};
  // The VRC4's swap mode, bit 1 of its swap and RAM register: set, the first PRG select's bank
  // stands at $C000-$DFFF and the ROM's second-last bank at $8000-$9FFF; clear, the other way.
  // No write reaches it on the VRC2 (NESdev wiki, "VRC2 and VRC4", PRG Swap Mode, PRG RAM
  // Control). False at power-on.
  bool swapMode = false;
  // The VRC4's PRG RAM enable, bit 0 of the same register: whether $6000-$7FFF is the
  // cartridge's PRG RAM; clear, the window is open bus and takes no write. No write reaches it
  // on the VRC2 (NESdev wiki, "VRC2 and VRC4", PRG Swap Mode, PRG RAM Control). False at
  // power-on.
  bool prgRamEnabled = false;
  // The nametable register's bits 1-0 on the VRC4 and bit 0 alone on the VRC2: CIRAM A10 from
  // PPU A10 (0), from PPU A11 (1), held low (2) or held high (3) (NESdev wiki, "VRC2 and VRC4",
  // Nametable Arrangement). 0 at power-on.
  std::uint8_t nametable = 0;
  // The eight CHR bank registers, $B000-$EFFF, one per 1 KB window from $0000 upward, each
  // written as a low nibble, bits 3-0, and a high part, bits 8-4 on the VRC4 and bits 7-4 on the
  // VRC2; on mapper 22 the bank is the value shifted right by one. A bank above the ROM's count
  // wraps as the address lines give (NESdev wiki, "VRC2 and VRC4", CHR Selects). 0 at power-on.
  std::array<std::uint16_t, 8> chrBanks{};
  // The VRC2's one bit at $6000-$6FFF, taking bit 0 of every write there. A read answers it on
  // bit 0 over the open bus on the 350926 board (mapper 23, submapper 3), a 0 on the 351618
  // board (mapper 22), and nothing on the 351948 board (mapper 25, submapper 3), whose PRG RAM
  // answers the window; the VRC4 has no such bit (NESdev wiki, "VRC2 and VRC4", Microwire
  // interface). False at power-on.
  bool latch = false;
  // The VRC4's interrupt unit, written through $F000-$FFFF at the board's four register
  // addresses: the latch's low nibble, its high nibble, the control byte and the acknowledge, in
  // that order. No write reaches it on the VRC2 (NESdev wiki, "VRC2 and VRC4", IRQ Control;
  // "VRC IRQ").
  VrcIrq irq{};
  [[nodiscard]] bool operator==(const Vrc24&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the VRC4's interrupt unit. Before the access
// the unit moves, on a VRC4. Then the access. Answers true when the board decodes the address:
// a read of $8000-$FFFF drives the byte of the window's bank, the ROM's last two banks fixed at
// $C000 and $E000 or, under the swap, the second-last at $8000; a write to $8000-$FFFF lands in
// the register address bits 14-12 and the board's two address lines select, $8 and $A the two
// PRG selects whatever the lines, $9 the nametable register or on the VRC4 the swap and RAM
// register, $B-$E the CHR registers' two parts, $F on the VRC4 the interrupt unit's four
// registers and on the VRC2 nothing; at $6000-$7FFF on the VRC4 the PRG RAM while enabled, 2 KB
// repeated through $6000-$6FFF or 8 KB through the window, and on the VRC2 the latch's bit on a
// write to $6000-$6FFF and on a read what the board wires there. Every other address, and a
// window while it is disabled or wired to nothing, is nobody's on this board and answers false
// with `data` untouched. Every cycle moves the unit, whatever its address.
bool cpuCycle(Vrc24& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the nametable register says, and answers the pattern tables from the
// 1 KB CHR ROM bank each window's register names: true for $0000-$1FFF, false above. A write to
// the ROM changes nothing; a presentation with neither strobe low, an address alone, moves the
// lines and nothing else.
bool ppuAccess(Vrc24& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the nametable register holds: Vertical, Horizontal, or on the VRC4 one of the
// two single screens. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Vrc24& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: the interrupt unit's, held from the counter's pass through $FF until
// a write to the control or the acknowledge register; never raised on a VRC2.
[[nodiscard]] bool irqAsserted(const Vrc24& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the VRC2 and VRC4 have none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Vrc24&) noexcept;

}  // namespace neasant
