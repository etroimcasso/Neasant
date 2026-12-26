#pragma once

// Konami VRC6, mappers 24 and 26: the board of Akumajou Densetsu (351951, mapper 24) and of
// Madara and Esper Dream 2 (351949A, mapper 26), the two wirings differing in which of the
// CPU's address lines 0 and 1 the chip reads as which register bit. One register selects a
// 16 KB PRG ROM bank at $8000-$BFFF and another an 8 KB bank at $C000-$DFFF under the ROM's
// last 8 KB bank, fixed at $E000; eight registers select 1 KB CHR ROM banks, laid over the
// pattern tables in one of four modes and over the nametables by the same mode, so that a
// nametable is a kilobyte of the console's RAM, chosen through CIRAM A10 by a mirroring mode
// or by a register's low bit, or a kilobyte of CHR ROM; one control register holds the two
// modes, the ROM nametables, the A10 rule and the PRG RAM enable. The interrupt unit is the one
// the VRC4 and VRC7 share, its latch written whole. The chip's sound, mixed into the console's
// output on a Famicom: two pulse channels with 12-bit dividers on the CPU clock, a 16-step
// duty generator and a mode bit that holds the output at the volume; a sawtooth channel whose
// 8-bit accumulator takes its rate on every second clock and clears on the fourteenth step;
// a frequency control that halts the three or shifts their periods; and a linear 6-bit DAC
// summing the two pulses' 4-bit levels and the saw's high 5 bits, reversed against the 2A03's
// output (NESdev wiki, "VRC6": the infobox, Banks, Registers, PPU Banking Style, CHR Select,
// Mirroring, IRQ control; "VRC6 audio": Registers, Pulse Channels, Sawtooth Channel, Output;
// "VRC IRQ").

#include "neasant/mappers/vrc_irq.h"
#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

// One of the VRC6's two pulse channels, $9000-$9002 or $A000-$A002 on mapper 24: a 12-bit
// divider on the CPU clock, a duty generator of sixteen steps and a volume (NESdev wiki, "VRC6
// audio", Pulse Control, Freq Low, Freq High, Pulse Channels). Every field is 0 or false at
// power-on but the step, values the page does not give.
struct Vrc6Pulse {
  // Bits 3-0 of the channel's first register: the level the channel puts out while it sounds
  // (NESdev wiki, "VRC6 audio", Pulse Control). 0 at power-on.
  std::uint8_t volume = 0;
  // Bits 6-4: the duty; the channel sounds while the generator's step is at or below it, duty + 1
  // of the sixteen steps (NESdev wiki, "VRC6 audio", Pulse Control, Pulse Channels and its
  // table). 0 at power-on.
  std::uint8_t duty = 0;
  // Bit 7: set, the channel sounds at its volume whatever the generator's step (NESdev wiki,
  // "VRC6 audio", Pulse Control: "Mode (1: ignore duty)"). False at power-on.
  bool mode = false;
  // The divider's 12-bit period, the second register its low eight bits and the third
  // register's bits 3-0 its high four; a step lasts period + 1 CPU cycles, sixteen steps a wave
  // (NESdev wiki, "VRC6 audio", Freq Low, Freq High, Pulse Channels: f = CPU / (16 × (t + 1))).
  // 0 at power-on.
  std::uint16_t period = 0;
  // The third register's bit 7: clear, the channel puts out 0 and its generator is held at its
  // first step; set, the generator runs from there (NESdev wiki, "VRC6 audio", Freq High, Pulse
  // Channels: "the duty cycle is immediately reset and halted; it will resume from the
  // beginning when E is once again set"). False at power-on.
  bool enabled = false;
  // The divider's count: down to 0 every CPU cycle, then back to the period, shifted right by
  // the frequency control's four or eight bits, with the generator clocked. It counts whether or
  // not the channel is enabled and stands while the halt bit is set (NESdev wiki, "VRC6 audio",
  // Pulse Channels, Frequency Control). 0 at power-on.
  std::uint16_t timer = 0;
  // The duty generator's step, 15 down to 0 and back to 15, one down at each clock while the
  // channel is enabled (NESdev wiki, "VRC6 audio", Pulse Channels: "16 steps, counting down from
  // 15 to 0"). 15 at power-on, the first step.
  std::uint8_t step = 15;
  [[nodiscard]] bool operator==(const Vrc6Pulse&) const noexcept = default;
};

struct Vrc6 {
  // $8000-$8003 bits 3-0: the 16 KB bank at $8000-$BFFF. A bank above the ROM's count wraps as
  // the address lines give (NESdev wiki, "VRC6", Banks, 16k PRG Select). 0 at power-on, a value
  // the page does not give.
  std::uint8_t prgBank16 = 0;
  // $C000-$C003 bits 4-0: the 8 KB bank at $C000-$DFFF; $E000-$FFFF is the ROM's last bank. A
  // bank above the ROM's count wraps as the address lines give (NESdev wiki, "VRC6", Banks, 8k
  // PRG Select). 0 at power-on.
  std::uint8_t prgBank8 = 0;
  // $B003 bits 1-0: how the eight CHR registers lie over the pattern tables, 0 eight 1 KB banks,
  // 1 four 2 KB banks, 2 and 3 four 1 KB banks under two 2 KB banks; with bit 2 it also names
  // each nametable's register, and with bits 3-2 and bit 5 the mirroring rule (NESdev wiki,
  // "VRC6", PPU Banking Style, CHR Select 0…7 and its two tables, Mirroring). 0 at power-on.
  std::uint8_t chrMode = 0;
  // $B003 bits 3-2: the mirroring, read with the banking mode and bit 5: under mode 0 CIRAM A10
  // follows PPU A10, PPU A11, 0 or 1 as the value counts 0 to 3, under mode 3 PPU A11, PPU A10,
  // 1 or 0, under modes 1 and 2 each nametable's register's low bit (NESdev wiki, "VRC6", PPU
  // Banking Style, Mirroring: Mode 0 to Mode 3). 0 at power-on.
  std::uint8_t mirroringMode = 0;
  // $B003 bit 4: set, each nametable is a kilobyte of CHR ROM from the register the mode names,
  // the console's RAM not reached; clear, the console's RAM (NESdev wiki, "VRC6", PPU Banking
  // Style). False at power-on.
  bool romNametables = false;
  // $B003 bit 5: set, a 2 KB pattern bank's A10 is PPU A10 and a nametable's A10 is the
  // mirroring rule's; clear, both are the register's low bit, a 2 KB bank then two copies of one
  // kilobyte (NESdev wiki, "VRC6", PPU Banking Style, CHR Select 0…7, Mirroring: Other). False
  // at power-on.
  bool a10FromMode = false;
  // $B003 bit 7: whether $6000-$7FFF is the cartridge's PRG RAM; clear, the window is open bus
  // and takes no write (NESdev wiki, "VRC6", PPU Banking Style, Banks). False at power-on.
  bool prgRamEnabled = false;
  // The eight CHR registers, R0 to R7 at $D000-$D003 and $E000-$E003: 1 KB bank numbers over the
  // pattern tables and the nametables as the mode lays them; in a 2 KB bank the low bit gives
  // way to PPU A10 while bit 5 is set. A bank above the ROM's count wraps as the address lines
  // give (NESdev wiki, "VRC6", CHR Select 0…7 and its two tables). 0 at power-on.
  std::array<std::uint8_t, 8> chrBanks{};
  // The two pulse channels, $9000-$9002 and $A000-$A002 (NESdev wiki, "VRC6 audio", Pulse
  // Channels).
  std::array<Vrc6Pulse, 2> pulse{};
  // $B000 bits 5-0: the amount the sawtooth's accumulator takes at each of its six adds; above
  // 42 the accumulator wraps (NESdev wiki, "VRC6 audio", Saw Accum Rate, Sawtooth Channel). 0 at
  // power-on.
  std::uint8_t sawRate = 0;
  // The sawtooth divider's 12-bit period, $B001 its low eight bits and $B002 bits 3-0 its high
  // four; a step lasts period + 1 CPU cycles, fourteen steps a wave (NESdev wiki, "VRC6 audio",
  // Freq Low, Freq High, Sawtooth Channel: f = CPU / (14 × (t + 1))). 0 at power-on.
  std::uint16_t sawPeriod = 0;
  // $B002 bit 7: clear, the channel puts out 0 and its step and accumulator are held at 0; set,
  // the generator runs from there (NESdev wiki, "VRC6 audio", Sawtooth Channel: "the accumulator
  // is forced to zero until E is again set", "Clearing E does not reset the frequency
  // divider"). False at power-on.
  bool sawEnabled = false;
  // The sawtooth divider's count: down to 0 every CPU cycle, then back to the period shifted by
  // the frequency control, with the generator clocked. It counts whether or not the channel is
  // enabled and stands while the halt bit is set (NESdev wiki, "VRC6 audio", Sawtooth Channel,
  // Frequency Control). 0 at power-on.
  std::uint16_t sawTimer = 0;
  // The generator's step, 0 to 13, one on at each clock while the channel is enabled: at steps
  // 2, 4, 6, 8, 10 and 12 the rate is added to the accumulator, at step 0 the accumulator is
  // cleared, at the odd steps nothing moves (NESdev wiki, "VRC6 audio", Sawtooth Channel and its
  // table: the accumulator reacts on every second clock, and on the seventh the accumulator is
  // reset). 0 at power-on.
  std::uint8_t sawStep = 0;
  // The 8-bit accumulator, whose high five bits are the channel's level (NESdev wiki, "VRC6
  // audio", Sawtooth Channel). 0 at power-on.
  std::uint8_t sawAccumulator = 0;
  // $9003 bit 0: set, the three dividers and generators stand where they are and each channel's
  // level stands (NESdev wiki, "VRC6 audio", Frequency Control: "halts all oscillators, stopping
  // them in their current state"). False at power-on.
  bool halt = false;
  // $9003 bit 1: set, a divider reloads with its period shifted right by four, sixteen times the
  // frequency; bit 2 overrides it (NESdev wiki, "VRC6 audio", Frequency Control). False at
  // power-on.
  bool frequency16x = false;
  // $9003 bit 2: set, a divider reloads with its period shifted right by eight, 256 times the
  // frequency (NESdev wiki, "VRC6 audio", Frequency Control). False at power-on.
  bool frequency256x = false;
  // The interrupt unit, written through $F000-$F002 on mapper 24: the latch whole, the control
  // byte and the acknowledge, in that order; on mapper 26 the last two the other way about
  // (NESdev wiki, "VRC6", IRQ control; "VRC IRQ").
  VrcIrq irq{};
  [[nodiscard]] bool operator==(const Vrc6&) const noexcept = default;
};

// The CPU's access on the pins, one cycle of the interrupt unit and one of the three sound
// channels' dividers. Before the access the unit moves, then each divider unless the halt bit
// is set. Then the access. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the window's bank, the 16 KB bank at $8000, the 8 KB bank at
// $C000 and the ROM's last 8 KB bank at $E000; a write to $8000-$FFFF lands in the register
// address bits 14-12 and the two register lines name, on mapper 24 address lines 1 and 0 and
// on mapper 26 the same two the other way about, nothing else of the address counting: $8 the
// 16 KB select, $9 pulse 1 and the frequency control, $A pulse 2, $B the sawtooth and the
// control register, $C the 8 KB select, $D and $E the CHR registers, $F the unit's latch,
// control and acknowledge; at $6000-$7FFF the PRG RAM while the control register's bit 7 is
// set. Every other address, and the window while the enable is clear or the cartridge carries
// no RAM, is nobody's on this board and answers false with `data` untouched. Every cycle moves
// the unit and the dividers, whatever its address.
bool cpuCycle(Vrc6& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Answers the pattern tables from the 1 KB CHR ROM bank the
// mode's table and the register give, a 2 KB bank taking PPU A10 in its low bit while the
// control register's bit 5 is set and the register's low bit twice over while it is clear:
// true for $0000-$1FFF. For $2000-$3FFF drives the CIRAM lines, enabled with A10 as the
// mirroring rule says, and answers false; with the control register's bit 4 set it answers
// the nametable's kilobyte of CHR ROM from the register the mode names, its low bit the rule's
// A10, with the console's RAM disabled, $3000-$3FFF as $2000-$2FFF: true. A write to the ROM
// changes nothing; a presentation with neither strobe low, an address alone, moves the lines
// and nothing else.
bool ppuAccess(Vrc6& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the control register and the CHR registers spell over the four nametables,
// under ROM nametables as under the console's RAM: Vertical, Horizontal, one of the two single
// screens, or Other where the registers' low bits spell none of the four. The cartridge's own
// mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Vrc6& board, const Cartridge&) noexcept;

// The board's IRQ output: the interrupt unit's, held from the counter's pass through $FF until
// a write to the control or the acknowledge register.
[[nodiscard]] bool irqAsserted(const Vrc6& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): 326 below 0 for each step of the chip's 6-bit DAC, the
// steps being the two pulses' levels, each its volume while it is enabled and its generator's
// step is at or below its duty or its mode bit is set, plus the sawtooth accumulator's high
// five bits while it is enabled, 0 to 61 steps in all. The step is the 2A03's one pulse at its
// top volume through the mixer's curve, 4895, over the fifteen steps, the page's "roughly
// equivalent"; the sign is the page's "inverted" (NESdev wiki, "VRC6 audio", Pulse Channels,
// Sawtooth Channel, Output; "APU Mixer").
[[nodiscard]] std::int16_t audioLevel(const Vrc6& board) noexcept;

}  // namespace neasant
