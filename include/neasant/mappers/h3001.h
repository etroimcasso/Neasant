#pragma once

// Irem H3001, mapper 65: the board of Daiku no Gen San 2, Kaiketsu Yanchamaru 3 and Spartan
// X 2. Two registers select 8 KB PRG ROM banks: the first at $8000-$9FFF with the ROM's
// second-last bank at $C000-$DFFF, or the other way about under $9000 bit 7; the second at
// $A000-$BFFF; $E000-$FFFF is the ROM's last bank. Eight registers select 1 KB CHR ROM banks
// over the pattern tables. A register drives CIRAM A10 from PPU A10, from PPU A11 or holds it
// low. A 16-bit counter loaded from a reload value counts CPU cycles down while enabled,
// raises the IRQ output when it reaches zero and stops there; a write to $9003 or $9004
// acknowledges. The chip reads address bits 15-12 and 2-0 of a write to $8000-$BFFF; its two
// PRG registers power on at $00 and $01, which its games rely on. It has no sound (NESdev
// wiki, "INES Mapper 065": the lead, Registers, On Powerup, CHR Setup, IRQs).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct H3001 {
  // The two PRG select registers, the bytes written to $8000-$8007 and $A000-$A007: the first
  // the 8 KB bank at $8000-$9FFF, or at $C000-$DFFF under the layout bit; the second the bank
  // at $A000-$BFFF. A bank above the ROM's count wraps as the address lines give (NESdev wiki,
  // "INES Mapper 065", Registers). $00 and $01 at power-on (On Powerup: "Games do rely on this
  // and will crash otherwise").
  std::array<std::uint8_t, 2> prgBanks{0, 1};
  // $9000 bit 7: clear, the first select's bank stands at $8000-$9FFF and the ROM's
  // second-last bank at $C000-$DFFF; set, the other way about (NESdev wiki, "INES Mapper 065",
  // Registers: "$9000: [X... ....] PRG bank layout"). False at power-on.
  bool prgSwap = false;
  // $9001 bits 7-6: 0, CIRAM A10 follows PPU A10, vertical mirroring; 2, PPU A11, horizontal;
  // 1 or 3, held low, the lower single screen (NESdev wiki, "INES Mapper 065", Registers:
  // "$9001: [MM.. ....] Mirroring"). 0 at power-on.
  std::uint8_t nametable = 0;
  // The eight CHR bank registers, $B000-$B007 by address bits 2-0, one per 1 KB window from
  // $0000 upward, the byte whole. A bank above the ROM's count wraps as the address lines give
  // (NESdev wiki, "INES Mapper 065", Registers, CHR Setup). 0 at power-on.
  std::array<std::uint8_t, 8> chrBanks{};
  // $9003 bit 7: whether the counter counts (NESdev wiki, "INES Mapper 065", Registers:
  // "$9003: [E... ....] IRQ Enable"). False at power-on.
  bool irqEnabled = false;
  // The 16-bit down counter: loaded from the reload value by a write to $9004, down by one
  // every CPU cycle while enabled, standing at zero once it reaches it (NESdev wiki, "INES
  // Mapper 065", IRQs: "The counter stops at 0 -- it does not wrap and isn't automatically
  // reloaded"). 0 at power-on.
  std::uint16_t irqCounter = 0;
  // The reload value, $9005 its high byte and $9006 its low; a write to either leaves the
  // counter where it stands (NESdev wiki, "INES Mapper 065", IRQs: "$9006 and $9005 set the
  // reload value, but do not have any effect on the actual counter"). 0 at power-on.
  std::uint16_t irqReload = 0;
  // The IRQ output: raised when a decrement brings the counter to zero, held until a write to
  // $9003 or $9004 (NESdev wiki, "INES Mapper 065", IRQs: "Any write to $9003 or $9004 will
  // acknowledge the pending IRQ"); no reset line reaches the board (NESdev wiki, "Cartridge
  // connector", the pin list). False at power-on.
  bool irq = false;
  [[nodiscard]] bool operator==(const H3001&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the counter. Before the access the counter
// moves: down by one while enabled and above zero, raising the IRQ output on the step that
// reaches zero. Then the access. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the two selects' banks laid as the layout
// bit says and the ROM's last two; a write to $8000-$BFFF lands in the register address bits
// 15-12 and 2-0 name, nothing else of the address counting: $8xxx the first PRG select, $Axxx
// the second, $Bxx0-$Bxx7 the eight CHR registers, $9xx0 the layout bit, $9xx1 the mirroring,
// $9xx3 the enable, $9xx4 the reload of the counter, $9xx5 and $9xx6 the reload value's two
// bytes; $9xx2 and $9xx7 land nowhere, and so does a write to $C000-$FFFF. Every other
// address, $6000-$7FFF among them, is nobody's on this board and answers false with `data`
// untouched. Every cycle moves the counter, whatever its address.
bool cpuCycle(H3001& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the mirroring register says, and answers the pattern tables from the
// 1 KB CHR ROM bank each window's register names: true for $0000-$1FFF, false above. A write
// to the ROM changes nothing; a presentation with neither strobe low, an address alone, moves
// the lines and nothing else.
bool ppuAccess(H3001& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the mirroring register holds: Vertical, Horizontal or SingleScreenLower.
// The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const H3001& board, const Cartridge&) noexcept;

// The board's IRQ output: the counter's, held from its arrival at zero until a write to $9003
// or $9004.
[[nodiscard]] bool irqAsserted(const H3001& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the H3001 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const H3001&) noexcept;

}  // namespace neasant
