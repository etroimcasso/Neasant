#pragma once

// NES-EVENT, mapper 105: the MMC1 board of Nintendo World Championships 1990, with two
// 128 KB PRG ROM chips, 8 KB of CHR RAM, 8 KB of PRG RAM, four DIP switches and a 30-bit
// timer counting CPU cycles that raises an IRQ when its count reaches the value the
// switches set. The MMC1 is written through its serial port as on every SxROM board, and
// its control register, PRG bank register and PRG RAM enable keep their meanings; its CHR
// bank lines reach no CHR and are wired instead as the board's own register: bit 4 runs
// the timer while clear and holds it at zero while set, bit 3 selects the second chip
// under the MMC1's banking or the first chip in the 32 KB bank bits 2-1 select, and the
// first chip's first 32 KB stands at $8000-$FFFF until bit 4 has risen once since
// power-on, the MMC1's PRG A14 reaching both chips throughout (NESdev wiki, "NES-EVENT":
// the infobox, Parts, Register, Disch Notes and the two notes after them; "MMC1":
// Interface, Consecutive-cycle writes, Registers). The switches are the cartridge value's
// dipSwitches, the tournament setting below when none is stated.

#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>

namespace neasant {

// The DIP switches as the official tournament set them: switch C closed and the others
// open, so the timer raises its IRQ at a count of $28000000 (NESdev wiki, "NES-EVENT",
// Disch Notes, IRQ Counter). Bit 0 is switch A and bit 3 switch D, a set bit a closed
// switch; the four land in bits 28-25 of the count the IRQ is raised at, above a set
// bit 29.
inline constexpr std::uint8_t kNesEventTournamentSwitches = 0x04;

struct NesEvent {
  // The MMC1's serial port: the bits received since the port was last cleared, the
  // first in bit 0, and how many, 0 to 4; the fifth write lands all five in a register
  // and clears both (NESdev wiki, "MMC1", Interface and Load register).
  std::uint8_t shift = 0;
  std::uint8_t shiftCount = 0;
  // The MMC1's control register: bits 1-0 the nametable arrangement (0 one screen, the
  // lower kilobyte; 1 one screen, the upper; 2 vertical, CIRAM A10 from PPU A10; 3
  // horizontal, from PPU A11), bits 3-2 the PRG bank mode (0 and 1 place 32 KB at $8000;
  // 2 fixes the first bank at $8000 and switches $C000; 3 fixes the last bank at $C000
  // and switches $8000), bit 4 the CHR bank mode, which banks nothing on this board and
  // still selects which of the two registers below drives the board's lines while PPU
  // A12 is high (NESdev wiki, "NES-EVENT", Disch Notes: the $8000 map, and the first
  // note after them; "MMC1", Control). $0C at power-on, the last bank fixed at $C000 as
  // the MMC1 page finds every revision powers on; a write with bit 7 set ORs $0C into
  // it.
  std::uint8_t control = 0x0C;
  // The MMC1's two CHR bank registers, five bits each, wired as the board's register:
  // bit 4 the timer's reset line, bit 3 the chip select, bits 2-1 the first chip's 32 KB
  // bank, bit 0 nothing (NESdev wiki, "NES-EVENT", Register: the $A000 map; Disch Notes,
  // Registers). The first drives the lines in 8 KB CHR mode and while PPU A12 is low; in
  // 4 KB mode the second drives them while PPU A12 is high. 0 at power-on, so the timer
  // counts from power-on until the program's first write of a 1 to bit 4.
  std::uint8_t chrBank0 = 0;
  std::uint8_t chrBank1 = 0;
  // The MMC1's PRG bank register: bits 3-0 the 16 KB bank the MMC1's mode places, of
  // which the second chip has lines for bits 2-0 and the first chip for bit 0 alone,
  // and bit 4 the PRG RAM disable, set disabling it (NESdev wiki, "NES-EVENT", Disch
  // Notes: the $E000 map and PRG Setup, and the second note after them; "MMC1", PRG
  // bank). 0 at power-on.
  std::uint8_t prgBank = 0;
  // Whether the previous CPU cycle was a write, to any address: a write to the port on
  // the cycle after a write is ignored, its bit 7 reset excepted (NESdev wiki, "MMC1",
  // Consecutive-cycle writes).
  bool wroteLastCycle = false;
  // PPU A12 as the chip last drove it, which selects the CHR bank register that drives
  // the board's lines in 4 KB CHR mode (NESdev wiki, "NES-EVENT", the first note after
  // Disch Notes; "MMC1", Summary: the two registers' bits "must be set to the same
  // values, or the PRG-ROM and/or RAM will be bankswitched/enabled as the PPU renders").
  bool ppuA12 = false;
  // Whether PRG swapping is unlocked: false from power-on, the first chip's first 32 KB
  // at $8000-$FFFF whatever the registers hold, and true once the board's bit 4 has
  // been seen high after low, from which the registers select the banks (NESdev wiki,
  // "NES-EVENT", Register: the first 32 KB stands until the timer is started, "write 0
  // then 1 to bit 4", for the first time; Disch Notes, Powerup / Reset /
  // Initialization). No reset line reaches the board, so a reset leaves it (NESdev
  // wiki, "Cartridge connector", the pin list).
  bool unlocked = false;
  // The board's bit 4 as the previous CPU cycle sampled it, the level a rise is seen
  // against; low at power-on.
  bool timerHeld = false;
  // The timer: a 30-bit count of CPU cycles, up by one each cycle while the board's bit
  // 4 is clear and held at 0 while it is set (NESdev wiki, "NES-EVENT", Register: "a
  // 30-bit up counter clocked by M2"; Disch Notes, IRQ Counter). 0 at power-on.
  std::uint32_t timer = 0;
  // The IRQ: raised when the count reaches $20000000 with the switches in bits 28-25,
  // and held until bit 4 is set (NESdev wiki, "NES-EVENT", Register; Disch Notes, IRQ
  // Counter: "the pending IRQ is acknowledged"). False at power-on.
  bool irq = false;
  [[nodiscard]] bool operator==(const NesEvent&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the timer. Before the access the count
// moves: up by one while the board's bit 4 is clear, raising the IRQ when it reaches
// the switches' value, and to 0 with the IRQ cleared while the bit is set; a rise of the
// bit since the previous cycle unlocks PRG swapping. Then the access. Answers true when
// the board decodes the address: a read of $8000-$FFFF drives the byte of the chip and
// bank the lock, the board's register and the MMC1's mode select, a write there loads
// the serial port (ignored when the previous cycle was a write, unless bit 7 is set,
// which clears the port and ORs $0C into control), a read of $6000-$7FFF drives the PRG
// RAM byte while the cartridge has RAM and bit 4 of the PRG bank register is clear, and
// a write to that RAM lands. Every other address, and the RAM window while it is
// disabled, is nobody's on this board and answers false with `data` untouched. Every
// cycle moves the write flag and the timer, whatever its address.
bool cpuCycle(NesEvent& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Keeps PPU A12 as presented, drives the CIRAM lines on
// every presentation — enabled for $2000-$3FFF, A10 as the control register's
// arrangement says — and answers the pattern tables, $0000-$1FFF, from the 8 KB of CHR
// RAM, unbanked: true for those addresses, false above them. A presentation with
// neither strobe low, an address alone, moves the lines and A12 and reads and writes
// nothing.
bool ppuAccess(NesEvent& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the control register holds: one of the two single-screen values,
// Vertical or Horizontal. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const NesEvent& board, const Cartridge&) noexcept;

// The board's IRQ output: the timer's, held from the count it reached until the
// board's bit 4 is set.
[[nodiscard]] bool irqAsserted(const NesEvent& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): NES-EVENT has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const NesEvent&) noexcept;

}  // namespace neasant
