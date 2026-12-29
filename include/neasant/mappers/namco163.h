#pragma once

// Namco 129 and 163, mapper 19: Namco's boards with the ASIC that banks the PRG ROM in three
// 8 KB windows under the ROM's last bank; selects each of the twelve 1 KB pages of the PPU's
// address space below $3000, the eight pattern-table pages and the four nametables, from a
// register of its own, a value of $E0 to $FF on a nametable, and on a pattern-table page while
// its table's bit in $E800 is clear, selecting the console's nametable RAM with the value's
// bit 0 as CIRAM A10 in place of a CHR bank; counts CPU cycles up in a 15-bit counter the
// program reads and writes directly, raising the IRQ output when the count reaches $7FFF and
// stopping there until a write to either half; write-protects the 8 KB of PRG RAM at
// $6000-$7FFF in four 2 KB windows by one register that is also the address port of the chip's
// 128 bytes of RAM, read and written through a data port with an increment that stops at $7F;
// and plays eight wavetable sound channels out of that RAM, each channel's eight bytes at the
// top of it holding an 18-bit frequency, a 24-bit phase, a wave length and address and a 4-bit
// volume, the last byte's bits 6-4 the count of channels enabled; one channel is updated every
// fifteenth CPU cycle, the enabled channels from the eighth down taking turns, and its output
// stands until the next, in series rather than mixed; $E000 bit 6 halts the unit and silences
// the output. The level is the submapper's band above the 2A03's loudest square: 11.0 dB under
// submapper 3, 16.0 under 4 and under 0, 18.0 under 5, and no sound under 1 and 2, a step of 77,
// 137 or 173 of the mixer's units for each unit of sample times volume. The 128 bytes follow the
// PRG RAM in the machine's state and are the save's tail on a cartridge with a battery (NESdev
// wiki, "INES Mapper 019": the infobox, Banks, Registers; "Namco 163 audio": Registers, Waveform,
// Channel Update, Frequency, Mixing; "NES 2.0 submappers", 019).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Namco163 {
  // The twelve CHR and nametable select registers, $8000 to $DFFF, one per $800 of address,
  // each the 1 KB bank of the PPU page its position names, $0000 to $2C00: a value of $00 to
  // $DF is a bank of the CHR ROM, or of the CHR RAM a cartridge carries in its place, wrapping
  // as the address lines give; a value of $E0 to $FF on a nametable page, and on a
  // pattern-table page while its table's bit in $E800 is clear, is the console's nametable RAM
  // with the value's bit 0 as CIRAM A10, even values the first kilobyte and odd the second
  // (NESdev wiki, "INES Mapper 019", CHR and NT Select, its table and note). 0 at power-on, a
  // value the page does not give: every page from CHR bank 0.
  std::array<std::uint8_t, 12> chrBanks{};
  // The three PRG select registers, $E000, $E800 and $F000, bits 5-0: the 8 KB PRG ROM bank at
  // $8000-$9FFF, at $A000-$BFFF and at $C000-$DFFF; $E000-$FFFF is the ROM's last bank. A bank
  // above the ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 019",
  // Banks, PRG Select 1, 2 and 3). 0 at power-on.
  std::array<std::uint8_t, 3> prgBanks{};
  // $E000 bit 6: set, the sound channels stop and the board's level is 0; clear, they run
  // (NESdev wiki, "INES Mapper 019", PRG Select 1 / Sound Control: "Halt audio generation";
  // "Namco 163 audio", Sound Enable). False at power-on: the chip "may power on with sound
  // enabled".
  bool soundHalted = false;
  // $E000 bit 7: the direction of the chip's pin 22, an input whose level reads back in bit 7
  // of $5800 while the bit is clear and an output held at ground while it is set. Every board
  // made ties the pin to ground, so the bit reads 0 either way and the field drives nothing
  // (NESdev wiki, "INES Mapper 019", PRG Select 1 / Sound Control; IRQ Counter and IRQ Enable:
  // "In all commercial boards, pin 22 is wired to GND"). False at power-on.
  bool pin22Output = false;
  // $E800 bits 6 and 7, for the pattern table at $0000-$0FFF and the one at $1000-$1FFF: set,
  // a select value of $E0 to $FF on that table's four pages is one of the last 32 banks of
  // CHR; clear, it is the console's nametable RAM (NESdev wiki, "INES Mapper 019", PRG Select
  // 2 / PPU Memory Selection). Both false at power-on.
  std::array<bool, 2> highValuesChr{};
  // $F000 bits 7 and 6 as written: the chip's pin 44 output for PPU $0000-$0FFF (bit 7) and
  // for $2000-$3FFF (bit 6), held; nothing on the boards built is driven from them, the page
  // naming no use of the pin but the debugging output a write of $3F selects, which the CHR
  // banks stand in for here (NESdev wiki, "INES Mapper 019", PRG Select 3). 0 at power-on.
  std::uint8_t pin44 = 0;
  // The 15-bit IRQ counter, $5000's byte and $5800's bits 6-0: up by one at the start of every
  // CPU cycle while enabled, stopping at $7FFF; both halves are read and written directly
  // (NESdev wiki, "INES Mapper 019", IRQ Counter and IRQ Enable, IRQ Operation: "direct access
  // to the counter itself"). 0 at power-on.
  std::uint16_t irqCounter = 0;
  // $5800 bit 7 as written: whether the counter counts (NESdev wiki, "INES Mapper 019", IRQ
  // Counter and IRQ Enable: "IRQ enable (0 = disabled, 1 = enabled)"). False at power-on.
  bool irqEnabled = false;
  // The IRQ output: raised when the count reaches $7FFF, held until a write to $5000-$5FFF; a
  // read of either half leaves it (NESdev wiki, "INES Mapper 019", IRQ Operation: "Upon
  // reaching $7FFF, an IRQ is asserted and the counter stops", "Writes to $5000 or $5800 will
  // acknowledge any pending IRQs, but not reads"). False at power-on.
  bool irq = false;
  // $F800 bit 7: set, the chip RAM address steps by one after each access through the data
  // port, stopping at $7F (NESdev wiki, "Namco 163 audio", Address Port). False at power-on.
  bool chipRamIncrement = false;
  // $F800 bits 6-0: the byte of the chip's 128 bytes the data port reads and writes next. The
  // same write's bits are the PRG RAM's write protect: a write lands in a 2 KB window of
  // $6000-$7FFF only while bit 7 is clear, bits 6-4 read %100 and the window's bit, bit 0 for
  // $6000-$67FF to bit 3 for $7800-$7FFF, is clear (NESdev wiki, "INES Mapper 019", Write
  // Protect for External RAM and Chip RAM Address Port; "Namco 163 audio", Address Port). 0 at
  // power-on: every window protected.
  std::uint8_t chipRamAddress = 0;
  // CPU cycles counted toward the next channel update, 0 to 14: one more at the start of every
  // presentation while the sound is not halted, and when the count would reach 15 a channel is
  // updated instead and the count returns to 0, so a channel is updated on every fifteenth
  // presentation (NESdev wiki, "Namco 163 audio", the lead and Channel Update: "It takes
  // exactly 15 CPU cycles to update and output one channel"). 0 at power-on, a phase the page
  // does not give: the first update falls on the fifteenth presentation.
  std::uint8_t soundCycle = 0;
  // The channel updated last, 0 to 7: channel 1 of the page, whose eight bytes are $40-$47 of
  // the chip RAM, is 0, and channel 8, $78-$7F, is 7. The next update takes the channel below
  // the last while that channel is enabled and channel 7 otherwise, so with C in $7F bits 6-4
  // the channels 7 down to 7 - C take turns (NESdev wiki, "Namco 163 audio", Sound RAM $7F:
  // "Enabled Channels (1+C)", "When C=0, only channel 8 enabled", "When C=1, channels 8 and 7
  // enabled"; Channel Update: "it will cycle between them"). 0 at power-on, so the first update
  // is channel 7's; the order within the cycle is a reading the page does not give.
  std::uint8_t soundChannel = 0;
  // The output held from the channel updated last, in the mixer's units (ApuInputs::expansion
  // in apu.h): the channel's 4-bit sample less 8, times its volume, times the step of the
  // cartridge's submapper (namco163.h's head comment), standing until the next update (NESdev
  // wiki, "Namco 163 audio", Channel Update: "The output will be held until the next channel
  // update"; "The sample value is biased by -8"). 0 at power-on, before the first update.
  std::int16_t soundOutput = 0;
  [[nodiscard]] bool operator==(const Namco163&) const noexcept = default;
};

// The CPU's access on the pins, one cycle of the counter and one of the sound unit's clock.
// Before the access the counter moves, up by one while enabled and below $7FFF, raising the IRQ
// output when the count reaches $7FFF, and one of the sound unit's: while the sound is not
// halted the count toward the next update moves, and on every fifteenth presentation one
// channel is updated from its eight bytes in the chip RAM, its 18-bit frequency added to its
// 24-bit phase modulo its length and the phase written back, its sample read at the phase's
// high byte plus its wave address, and its output held; then the access, so a byte written
// through the data port on an update's presentation is read at the channel's next update.
// Answers true when the board decodes the address: a read of $8000-$FFFF drives the byte of
// the window's bank, the three selects' banks at $8000, $A000 and $C000 and the ROM's last 8 KB
// bank at $E000; a write to $8000-$FFFF lands in the register address bits 15-11 name, $8000 to
// $DFFF the twelve CHR and nametable selects, $E000, $E800 and $F000 the PRG selects with the
// sound halt and pin 22 bits, the two table bits and the pin 44 bits, and $F800 the chip RAM's
// address port with its increment bit, which is also the PRG RAM's write protect; $4800-$4FFF
// reads or writes the chip RAM byte the address port names, the 128 bytes at the tail of
// `prgRam`, and steps the address when the increment bit is set; $5000-$57FF and $5800-$5FFF
// read and write the counter's two halves, the high half with the enable in bit 7 on a write
// and 0 in bit 7 on a read, a write to either acknowledging the IRQ; $6000-$7FFF reads the
// cartridge's PRG RAM when it carries any beside the chip's bytes, and a write there lands only
// in a window the protect bits enable. Every other address, and the window on a cartridge with
// no PRG RAM beside the chip's, is nobody's on this board and answers false with `data`
// untouched. Every cycle moves the counter and the sound unit, whatever its address.
bool cpuCycle(Namco163& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. On every presentation the board drives the CIRAM lines from the
// page's select register: enabled, with A10 the value's bit 0, when the value is $E0 to $FF on a
// nametable page, $2000-$3FFF read as $2000-$2FFF, or on a pattern-table page while its table's
// bit in $E800 is clear; disabled otherwise, the page answered from the 1 KB bank of CHR the
// value names, ROM or RAM. True for a page the board answers; false for one the console's RAM
// answers. A write to the ROM changes nothing and a write to the RAM lands in its bank; a
// presentation with neither strobe low, an address alone, moves the lines and nothing else.
bool ppuAccess(Namco163& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the four nametable registers spell: with each of $2000, $2400, $2800 and
// $2C00 on the console's RAM, a single screen when their four A10 bits agree, Horizontal when
// the upper pair agree and the lower pair agree on the other kilobyte, Vertical when the left
// column and the right column do, and Other for the four patterns none of those names; Other as
// well while any nametable comes from CHR. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Namco163& board, const Cartridge&) noexcept;

// The board's IRQ output: held from the count reaching $7FFF until a write to $5000-$5FFF.
[[nodiscard]] bool irqAsserted(const Namco163& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the output held from the channel updated last,
// `soundOutput`, in the submapper's step; 0 while the sound is halted and at power-on before the
// first update (NESdev wiki, "Namco 163 audio", Channel Update, Mixing; "INES Mapper 019", the
// submapper table; "APU Mixer").
[[nodiscard]] std::int16_t audioLevel(const Namco163& board) noexcept;

}  // namespace neasant
