#pragma once

// Sunsoft FME-7, 5A and 5B, mapper 69: Sunsoft's JLROM, JSROM and NES-BTR boards. The chip is
// written through two ports, a command number at $8000-$9FFF and then the command's parameter
// at $A000-$BFFF, whose write invokes it. Commands $0-$7 each select a 1 KB CHR ROM bank for one
// of the eight pattern-table windows; command $8 maps an 8 KB bank of PRG ROM at $6000-$7FFF,
// or a page of PRG RAM when its bit 6 is set and its bit 7 enables the RAM; commands $9-$B map
// 8 KB PRG ROM banks at $8000, $A000 and $C000, the ROM's last bank standing at $E000; command
// $C drives CIRAM A10; commands $D-$F run a 16-bit counter that counts CPU cycles down while
// enabled and raises the IRQ output when it passes from $0000 to $FFFF, every write to command
// $D acknowledging it. The 5B adds a sound generator written through $C000-$DFFF and
// $E000-$FFFF, built when the image has Gimmick!'s shape, 256 KB of PRG ROM and 128 KB of CHR
// ROM under vertical mirroring; on the FME-7 and the 5A a write to those ranges lands nowhere.
// The generator is the YM2149 with its SEL pin low on the CPU clock: three square-wave tones
// with 12-bit periods, a noise generator on a 17-bit shift register, an envelope generator of
// 32 levels in ten shapes, a mixer register that gates each channel's tone and noise, and each
// channel's level through a logarithmic DAC, 1.5 dB a step, the three summed into the
// console's output on a Famicom (NESdev wiki, "Sunsoft FME-7": the infobox, Differences
// between FME-7, 5A and 5B, Banks, Registers, Commands, IRQ Operation; "Sunsoft 5B audio",
// Registers, Sound, Tone, Noise, Envelope, Output; Yamaha, YM2149 data sheet, Description of
// Functions).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Fme7 {
  // The command register, $8000-$9FFF bits 3-0: the command the next write to the parameter
  // register invokes (NESdev wiki, "Sunsoft FME-7", Command Register). 0 at power-on, a value
  // the page does not give.
  std::uint8_t command = 0;
  // The eight CHR bank registers, commands $0-$7: the 1 KB bank at one pattern-table window
  // each, from $0000 upward; a bank above the ROM's count wraps as the address lines give
  // (NESdev wiki, "Sunsoft FME-7", CHR Bank 0-7). 0 at power-on.
  std::array<std::uint8_t, 8> chrBanks{};
  // Command $8 as written: bits 5-0 the 8 KB bank at $6000-$7FFF, bit 6 selecting PRG RAM in
  // place of PRG ROM, bit 7 enabling the RAM; with RAM selected and disabled the window is open
  // bus. The bank bits select the RAM's page as they select the ROM's (NESdev wiki, "Sunsoft
  // FME-7", PRG Bank 0). 0 at power-on: ROM bank 0.
  std::uint8_t prgBank0 = 0;
  // Commands $9, $A and $B, bits 5-0: the 8 KB banks at $8000, $A000 and $C000; $E000-$FFFF is
  // the ROM's last bank (NESdev wiki, "Sunsoft FME-7", PRG Bank 1-3, Banks). 0 at power-on.
  std::array<std::uint8_t, 3> prgBanks{};
  // Command $C bits 1-0: CIRAM A10 from PPU A10 (0), from PPU A11 (1), held low (2) or held
  // high (3) (NESdev wiki, "Sunsoft FME-7", Nametable Arrangement). 0 at power-on.
  std::uint8_t nametable = 0;
  // Command $D bit 0: whether the counter's pass from $0000 to $FFFF raises the IRQ output
  // (NESdev wiki, "Sunsoft FME-7", IRQ Control). False at power-on.
  bool irqEnabled = false;
  // Command $D bit 7: whether the counter counts down (NESdev wiki, "Sunsoft FME-7", IRQ
  // Control). False at power-on.
  bool counterEnabled = false;
  // The 16-bit counter, set directly by command $E (its low byte) and command $F (its high
  // byte), with no reload value: down by one every CPU cycle while enabled (NESdev wiki,
  // "Sunsoft FME-7", IRQ Counter Low Byte, IRQ Counter High Byte, IRQ Operation). 0 at
  // power-on.
  std::uint16_t counter = 0;
  // The IRQ output: raised when the counter passes from $0000 to $FFFF with the IRQ enabled,
  // held until a write to command $D (NESdev wiki, "Sunsoft FME-7", IRQ Operation, IRQ
  // Control). False at power-on.
  bool irq = false;
  // The 5B's register select, $C000-$DFFF as written: bits 3-0 the sound register the next
  // write to $E000-$FFFF lands in, bits 7-4 holding those writes off while any is set (NESdev
  // wiki, "Sunsoft 5B audio", Audio Register Select). 0 at power-on. No write reaches it on the
  // FME-7 or the 5A.
  std::uint8_t audioSelect = 0;
  // The 5B's sixteen sound registers as written through the data port, each holding the bits
  // its row of the page's table names: $0-$5 the three tones' 12-bit periods, a low byte and
  // four high bits each; $6 the noise period, five bits; $7 the mixer, six bits, a set bit
  // disabling a channel's tone (bits 2-0, channels A, B and C) or its noise (bits 5-3); $8-$A
  // each channel's level, bits 3-0 the volume and bit 4 selecting the envelope's level in its
  // place; $B and $C the envelope's 16-bit period; $D the envelope's shape, four bits; $E and
  // $F, the chip's I/O ports, hold nothing (NESdev wiki, "Sunsoft 5B audio", Internal audio
  // registers; YM2149 data sheet, Table 3). 0 at power-on, the chip's reset state (the data
  // sheet, RESET).
  std::array<std::uint8_t, 16> registers{};
  // CPU cycles counted toward the generator's clocks, 0 to 31: every 16th cycle steps the three
  // tone counters and the envelope's counter, every 32nd the noise's, the YM2149's rates with
  // SEL low on the CPU clock (NESdev wiki, "Sunsoft 5B audio", Sound, Tone, Noise, Envelope; the
  // data sheet, SEL and the frequency formulas). 0 at power-on, a phase no document gives.
  std::uint8_t audioDivider = 0;
  // Each tone's counter: one more at each of its steps, and when it reaches the channel's
  // period, 0 counting as 1, the output flips and the counter returns to 0, so each half of the
  // square wave is 16 times the period in CPU cycles (NESdev wiki, "Sunsoft 5B audio", Tone,
  // the counter form). 0 at power-on.
  std::array<std::uint16_t, 3> toneCounters{};
  // Each tone's level, the square wave's high half while set. Low at power-on, a value no
  // document gives.
  std::array<bool, 3> toneOutputs{};
  // The noise's counter: one more at each of its steps, the register shifting and the counter
  // returning to 0 when it reaches the noise period, 0 counting as 1 (NESdev wiki, "Sunsoft 5B
  // audio", Noise). 0 at power-on.
  std::uint8_t noiseCounter = 0;
  // The noise generator's 17-bit shift register; its bit 0 is the noise level. A shift moves
  // every bit down one and puts bit 0 exclusive-or bit 3 into bit 16, the page's taps at bits
  // 16 and 13 with the register's bits numbered from the output end (NESdev wiki, "Sunsoft 5B
  // audio", Noise). 1 at power-on, a value no document gives: the least that is not the
  // all-zero state the register never leaves.
  std::uint32_t noise = 1;
  // The envelope's counter: one more at each of its steps, the level moving and the counter
  // returning to 0 when it reaches the envelope period, 0 counting as 1; a write to register $D
  // returns it to 0 (NESdev wiki, "Sunsoft 5B audio", Envelope, Period and Shape). 0 at
  // power-on.
  std::uint16_t envelopeCounter = 0;
  // The envelope's level, 0 to 31, a channel's level while its register's bit 4 is set: a ramp
  // of 32 steps from 31 down or from 0 up as register $D's attack bit says, and at the ramp's
  // end held at 0 with the continue bit clear, held where it is or at the other end with the
  // hold bit, reversed with the alternate bit, or restarted (NESdev wiki, "Sunsoft 5B audio",
  // Envelope, Shape and its table; the data sheet, Table 4). 0 at power-on.
  std::uint8_t envelopeLevel = 0;
  // The ramp's direction, up while set: a write to register $D sets it from the attack bit, and
  // the alternate bit reverses it at a ramp's end. False at power-on.
  bool envelopeRising = false;
  // Whether the envelope has stopped at a ramp's end, the level standing until a write to
  // register $D. False at power-on.
  bool envelopeHolding = false;
  [[nodiscard]] bool operator==(const Fme7&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the counter. Before the access the counter
// moves: down by one while enabled, raising the IRQ output when it passes from $0000 to $FFFF
// with the IRQ enabled. Then the access. Answers true when the board decodes the address: a
// read of $8000-$FFFF drives the byte of the bank the window's register names, the ROM's last
// bank at $E000; a write to $8000-$9FFF loads the command register and a write to $A000-$BFFF
// invokes the command with the byte written, command $D acknowledging the IRQ whatever its
// bits; a write to $C000-$FFFF lands in the sound ports on a board with the 5B and nowhere on
// the other two; at $6000-$7FFF a read drives the ROM bank or the RAM page command $8 names
// and a write lands in the RAM page, the window answering false, open bus, while RAM is
// selected and disabled or selected on a cartridge carrying none. Every other address is
// nobody's on this board and answers false with `data` untouched. Every cycle moves the
// counter, whatever its address.
bool cpuCycle(Fme7& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as command $C says, and answers the pattern tables from the 1 KB CHR ROM
// bank each window's register names: true for $0000-$1FFF, false above. A write to the ROM
// changes nothing; a presentation with neither strobe low, an address alone, moves the lines
// and nothing else.
bool ppuAccess(Fme7& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement command $C holds: Vertical, Horizontal, or one of the two single screens.
// The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Fme7& board, const Cartridge&) noexcept;

// The board's IRQ output: the counter's, held from its pass through $0000 until a write to
// command $D.
[[nodiscard]] bool irqAsserted(const Fme7& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): on the 5B the three channels' levels summed, a channel's
// level the logarithmic DAC's value for its 5-bit level, 10 922 at 31 and 0.8414 of the level
// above at each step down to 73 at 2, 0 at 1 and 0, while the channel's tone and noise, each
// counted high when its mixer bit disables it, are both high, and 0 otherwise; a volume v is
// level 2v + 1 and volume 0 is level 0. The three at their top sum to 32 766, the 2A03's own
// full scale, the figure taken for the page's "very loud". The FME-7 and the 5A, whose
// registers no write reaches, answer 0 (NESdev wiki, "Sunsoft 5B audio", Tone, Envelope,
// Output; YM2149 data sheet, Level control, D-A Convertor and Fig. 1).
[[nodiscard]] std::int16_t audioLevel(const Fme7& board) noexcept;

}  // namespace neasant
