#pragma once

// Sunsoft-3, mapper 67: the board of Fantasy Zone II and Mito Koumon II. The chip maps a 16 KB
// PRG ROM bank at $8000-$BFFF under the ROM's last bank at $C000-$FFFF, four 2 KB CHR ROM
// banks over the pattern tables, and drives CIRAM A10 from a register; a 16-bit counter loaded
// in two writes, the high byte then the low, counts CPU cycles down while enabled and, passing
// from $0000 to $FFFF, raises the IRQ output and stops, and a write with address bit 11 clear
// acknowledges it. Every register is decoded from address bits 15 to 11; the board decodes no
// PRG RAM (NESdev wiki, "INES Mapper 067": Overview, Banks, Registers, IRQ Operation).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Sunsoft3 {
  // The four CHR bank registers, $8800, $9800, $A800 and $B800, six bits each: the 2 KB bank
  // at one pattern-table window, from $0000 upward; a bank above the ROM's count wraps as the
  // address lines give (NESdev wiki, "INES Mapper 067", CHR bank 0…3). 0 at power-on, a value
  // the page does not give.
  std::array<std::uint8_t, 4> chrBanks{};
  // $F800 bits 3-0: the 16 KB bank at $8000-$BFFF; $C000-$FFFF is the ROM's last bank. Bit 4
  // is a latch the page calls present and unused, and is not kept (NESdev wiki, "INES Mapper
  // 067", PRG bank). 0 at power-on.
  std::uint8_t prgBank = 0;
  // $E800 bits 1-0: CIRAM A10 from PPU A10 (0), from PPU A11 (1), held low (2) or held high
  // (3) (NESdev wiki, "INES Mapper 067", Mirroring). 0 at power-on.
  std::uint8_t nametable = 0;
  // The 16-bit counter: $C800 sets its high byte on one write and its low byte on the next,
  // directly, with no reload value; down by one every CPU cycle while counting (NESdev wiki,
  // "INES Mapper 067", IRQ load, IRQ Operation). 0 at power-on.
  std::uint16_t counter = 0;
  // Which byte the next write to $C800 sets: the high byte while false, the low byte while
  // true; every write to $D800 clears it (NESdev wiki, "INES Mapper 067", IRQ load, IRQ
  // enable). False at power-on.
  bool lowByteNext = false;
  // $D800 bit 4: whether the counter counts; the chip clears it when the counter passes from
  // $0000 to $FFFF (NESdev wiki, "INES Mapper 067", IRQ enable: the mapper "asserts an IRQ and
  // pauses itself"). False at power-on.
  bool counting = false;
  // The IRQ output: raised when the counter passes from $0000 to $FFFF, held until a write to
  // $8000-$FFFF with address bit 11 clear; a write to $D800 leaves it (NESdev wiki, "INES
  // Mapper 067", Interrupt Acknowledge, IRQ enable). False at power-on.
  bool irq = false;
  [[nodiscard]] bool operator==(const Sunsoft3&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the counter. Before the access the counter
// moves: down by one while counting, and on its pass from $0000 to $FFFF the IRQ output rises
// and counting stops. Then the access. Answers true when the board decodes the address: a read
// of $8000-$BFFF drives the byte of the bank $F800 names and a read of $C000-$FFFF the last
// bank's; a write to $8000-$FFFF with address bit 11 clear acknowledges the IRQ, and with bit
// 11 set lands in the register address bits 14-12 select, $8800-$BFFF the four CHR banks,
// $C800 the counter's high or low byte, $D800 the counting bit with the byte toggle cleared,
// $E800 the arrangement, $F800 the PRG bank. Every address below $8000 is nobody's on this
// board and answers false with `data` untouched: the page lists the PRG RAM as unused. Every
// cycle moves the counter, whatever its address.
bool cpuCycle(Sunsoft3& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as $E800 says, and answers the pattern tables from the 2 KB CHR ROM bank
// each window's register names: true for $0000-$1FFF, false above. A write to the ROM changes
// nothing; a presentation with neither strobe low moves the lines and nothing else.
bool ppuAccess(Sunsoft3& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement $E800 holds: Vertical, Horizontal, or one of the two single screens. The
// cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Sunsoft3& board, const Cartridge&) noexcept;

// The board's IRQ output: the counter's, held from its pass through $0000 until a write with
// address bit 11 clear.
[[nodiscard]] bool irqAsserted(const Sunsoft3& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the Sunsoft-3 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Sunsoft3&) noexcept;

}  // namespace neasant
