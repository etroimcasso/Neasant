#pragma once

// Jaleco SS88006, mapper 18: the board of Magic John, Pizza Pop and a dozen more. The chip
// reads the CPU's address lines 12-14 and 0-1 and its data lines 0-3, so every register is a
// nibble at an address whose other bits do not count, and a bank number is two registers, the
// low nibble at an even address and the high part at the odd address above it. Three registers
// select 8 KB PRG ROM banks at $8000, $A000 and $C000 under the ROM's last bank, fixed at
// $E000; eight select 1 KB CHR ROM banks over the pattern tables; one enables the 8 KB of PRG
// RAM at $6000-$7FFF and allows writes to it; one selects the nametable arrangement, the two
// single screens among them. A 16-bit counter counts down every CPU cycle while enabled and
// raises the IRQ output when its counted part, 16, 12, 8 or 4 bits wide, passes from zero, the
// bits above standing; a reload value written in four nibbles is copied in whole by a write to
// the reload register, which also acknowledges the interrupt, as does a write to the control
// register. A last register drives the µPD7755 or µPD7756 speech IC a few boards carry; the
// board holds it and plays nothing, the IC's samples being in a ROM inside it that no image
// carries (NESdev wiki, "INES Mapper 018": the infobox, the lead, Banks, Registers, Disch's
// Notes).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Ss88006 {
  // The three PRG select registers, six bits each: the low four from $8000, $8002 and $9000 and
  // the high two from $8001, $8003 and $9001, the first's bank at $8000-$9FFF, the second's at
  // $A000-$BFFF, the third's at $C000-$DFFF; $E000-$FFFF is the ROM's last bank. A bank above
  // the ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 018", Banks, PRG
  // Select 0, PRG Select 1 and 2). 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 3> prgBanks{};
  // $9002 bit 0: whether $6000-$7FFF is the cartridge's PRG RAM; clear, the window is open bus
  // and takes no write (NESdev wiki, "INES Mapper 018", PRG RAM protect: "PRG RAM chip enable
  // (0: disable; 1: enable)"). False at power-on.
  bool prgRamEnabled = false;
  // $9002 bit 1: whether a write to the enabled window lands; clear, the write is taken and
  // changes nothing (NESdev wiki, "INES Mapper 018", PRG RAM protect: "Write protection (0:
  // deny writes; 1: allow writes)"). False at power-on.
  bool prgRamWritable = false;
  // The eight CHR bank registers, one per 1 KB window from $0000 upward, each two nibbles: the
  // low from $A000, $A002, $B000, $B002, $C000, $C002, $D000 and $D002 in turn, the high from
  // the address one above each. A bank above the ROM's count wraps as the address lines give
  // (NESdev wiki, "INES Mapper 018", CHR Select 0, CHR Selects 1…7 and its table). 0 at
  // power-on.
  std::array<std::uint8_t, 8> chrBanks{};
  // The 16-bit reload value, written a nibble at a time: $E000 its bits 3-0, $E001 bits 7-4,
  // $E002 bits 11-8, $E003 bits 15-12, each from the byte's bits 3-0 (NESdev wiki, "INES Mapper
  // 018", IRQ reload value). 0 at power-on.
  std::uint16_t irqReload = 0;
  // The counter: one less every CPU cycle while enabled, within the width the control register
  // sets, the bits above it standing; the reload value whole after a write to $F000 (NESdev
  // wiki, "INES Mapper 018", IRQ reload, IRQ counter size; Disch's Notes, IRQ). 0 at power-on.
  std::uint16_t irqCounter = 0;
  // $F001 bit 0: while clear the counter does not move (NESdev wiki, "INES Mapper 018", IRQ
  // counter size: "Enable counting"). False at power-on.
  bool irqEnabled = false;
  // $F001 bits 3-1, held as bits 2-0: bit 2 set, four bits count; else bit 1 set, eight; else
  // bit 0 set, twelve; none set, all sixteen. A borrow out of the counted part raises the IRQ
  // output and does not reach the bits above (NESdev wiki, "INES Mapper 018", IRQ counter size:
  // "F overrides E overrides T. If none are set, the counter is 16 bits wide"; Disch's Notes,
  // IRQ). 0 at power-on.
  std::uint8_t irqCounterSize = 0;
  // The IRQ output: raised when the counted part of the counter passes from 0 to all ones, held
  // until a write to $F000 or $F001 (NESdev wiki, "INES Mapper 018", IRQ reload, IRQ counter
  // size; Disch's Notes, IRQ). False at power-on.
  bool irqPending = false;
  // $F002 bits 1-0: CIRAM A10 from PPU A11 (0, horizontal), from PPU A10 (1, vertical), held
  // low (2) or held high (3) (NESdev wiki, "INES Mapper 018", Mirroring Control). 0 at
  // power-on.
  std::uint8_t nametable = 0;
  // $F003 as last written: the register that drives the speech IC's reset and start lines and
  // names its sample on the boards that carry one. The board holds it and drives nothing from
  // it, the IC's samples being in a ROM inside it that no image carries (NESdev wiki, "INES
  // Mapper 018", Expansion sound). 0 at power-on.
  std::uint8_t sound = 0;
  [[nodiscard]] bool operator==(const Ss88006&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the counter. Before the access the counter
// moves: while enabled, one less within its width, and from zero in that width to all ones
// there with the IRQ output raised, the bits above standing. Then the access. Answers true when
// the board decodes the address: a read of $8000-$FFFF drives the byte of the window's bank,
// the three selects' banks and the ROM's last; a write to $8000-$FFFF lands in the register
// address bits 14-12 and 1-0 name, nothing else of the address counting and the byte's bits 3-0
// alone read: $8 and $9 the three PRG selects' nibbles and the PRG RAM protect at $9002, $A to
// $D the CHR selects' nibbles, $E the reload value's four nibbles, $F the reload, the counter
// control, the nametable register and the sound register in turn; at $6000-$7FFF the PRG RAM
// while enabled, a read answered and a write landing while writable. Every other address, and
// the window while it is disabled or the cartridge carries no RAM, is nobody's on this board
// and answers false with `data` untouched. Every cycle moves the counter, whatever its address.
bool cpuCycle(Ss88006& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the nametable register says, and answers the pattern tables from the
// 1 KB CHR ROM bank each window's register names: true for $0000-$1FFF, false above. A write to
// the ROM changes nothing; a presentation with neither strobe low, an address alone, moves the
// lines and nothing else.
bool ppuAccess(Ss88006& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the nametable register holds: Horizontal, Vertical, or one of the two single
// screens. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Ss88006& board, const Cartridge&) noexcept;

// The board's IRQ output: the counter's, held from its pass through zero until a write to the
// reload or the control register.
[[nodiscard]] bool irqAsserted(const Ss88006& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the SS88006 drives none itself and the speech IC it can
// drive plays nothing here, so 0.
[[nodiscard]] std::int16_t audioLevel(const Ss88006&) noexcept;

}  // namespace neasant
