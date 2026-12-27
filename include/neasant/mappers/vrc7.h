#pragma once

// Konami VRC7, mapper 85: the board of Lagrange Point (352402, the chip reading the CPU's
// address line 4 as its register line) and of Tiny Toon Adventures 2 (353429, line 3). Three
// registers select 8 KB PRG ROM banks at $8000, $A000 and $C000 under the ROM's last bank,
// fixed at $E000; eight registers select 1 KB banks of CHR ROM, or of CHR RAM where the
// cartridge carries it in the ROM's place; one control register holds the nametable
// arrangement, the sound reset and the PRG RAM enable. The interrupt unit is the one the VRC4
// and VRC6 share, its latch written whole. The chip's sound, mixed into the console's output on
// a Famicom: an FM synthesis core derived from the Yamaha YM2413, reached through an address
// port and a data port the chip takes a write at only after its wait, six channels of two
// operators, each a phase accumulator of 18 bits stepped once a sample by the F-number, octave
// and multiplier, an envelope of attack, decay, sustain and release in 128 steps of 0.375 dB at
// the key-scaled rate, and a sine read through the envelope's and the total level's
// attenuation, the modulator bending the carrier's phase and its own through the feedback; a
// tremolo and a vibrato oscillator; fifteen fixed patches and one written through eight
// registers; a sample of all six every 72 chip clocks summed into the level (NESdev wiki,
// "VRC7": the infobox, Banks, Registers, the PRG and CHR selects, Nametable Arrangement Control,
// IRQ Control; "VRC7 audio": Audio Reset, Audio Register Select, Audio Register Write, Internal
// Audio Registers, Custom Patch, Channels, Test Register $0F, Internal patch set; "VRC IRQ";
// Yamaha, "YM2413 Application Manual", II-3, II-4, Table II-2, III-1 to III-4, Tables III-1 to
// III-7).

#include "neasant/mappers/vrc_irq.h"
#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

// The stage an operator's envelope is in: Attack falling toward 0 dB, Decay rising toward the
// sustain level, Sustain holding there, Release rising toward silence, and Silent at the range's
// end with no output (Yamaha, "YM2413 Application Manual", III-3: "Attack stops and decay begins
// at 0 dB. Decay changes to sustain as soon as the sustain level is reached. Sustain will change
// to release when the key is released").
enum class OpllStage : std::uint8_t { Attack, Decay, Sustain, Release, Silent };

// The chip's sixteen instruments as the eight patch bytes each, in the custom patch's layout:
// instrument 0 is the eight registers $00-$07 and stands here as zeros; instruments 1 to 15 are
// the fixed set read from the chip's ROM (NESdev wiki, "VRC7 audio", Internal patch set: the
// table of bytes 00 to 07, Buzzy Bell to Sweep).
inline constexpr std::array<std::array<std::uint8_t, 8>, 16> kOpllPatches{{
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // the custom patch, registers $00-$07
    {0x03, 0x21, 0x05, 0x06, 0xE8, 0x81, 0x42, 0x27},  // Buzzy Bell
    {0x13, 0x41, 0x14, 0x0D, 0xD8, 0xF6, 0x23, 0x12},  // Guitar
    {0x11, 0x11, 0x08, 0x08, 0xFA, 0xB2, 0x20, 0x12},  // Wurly
    {0x31, 0x61, 0x0C, 0x07, 0xA8, 0x64, 0x61, 0x27},  // Flute
    {0x32, 0x21, 0x1E, 0x06, 0xE1, 0x76, 0x01, 0x28},  // Clarinet
    {0x02, 0x01, 0x06, 0x00, 0xA3, 0xE2, 0xF4, 0xF4},  // Synth
    {0x21, 0x61, 0x1D, 0x07, 0x82, 0x81, 0x11, 0x07},  // Trumpet
    {0x23, 0x21, 0x22, 0x17, 0xA2, 0x72, 0x01, 0x17},  // Organ
    {0x35, 0x11, 0x25, 0x00, 0x40, 0x73, 0x72, 0x01},  // Bells
    {0xB5, 0x01, 0x0F, 0x0F, 0xA8, 0xA5, 0x51, 0x02},  // Vibes
    {0x17, 0xC1, 0x24, 0x07, 0xF8, 0xF8, 0x22, 0x12},  // Vibraphone
    {0x71, 0x23, 0x11, 0x06, 0x65, 0x74, 0x18, 0x16},  // Tutti
    {0x01, 0x02, 0xD3, 0x05, 0xC9, 0x95, 0x03, 0x02},  // Fretless
    {0x61, 0x63, 0x0C, 0x00, 0x94, 0xC0, 0x33, 0xF6},  // Synth Bass
    {0x21, 0x72, 0x0D, 0x00, 0xC1, 0xD5, 0x56, 0x06},  // Sweep
}};

// One of a channel's two operators, the modulator or the carrier: a phase accumulator, an
// envelope and the sample it put out last (Yamaha, "YM2413 Application Manual", I-3: the phase
// generator, the envelope generator and the sine table; III-2; III-3; III-4). Silent at
// power-on with its attenuation at the range's end.
struct OpllOperator {
  // The phase, 18 bits, wrapping at 2^18 for one cycle of the operator's wave; it takes its
  // increment once a sample and is set to 0 by a key-on (Yamaha, "YM2413 Application Manual",
  // III-1-6: ΔP = fmus × 2^18 / fsam; III-2). 0 at power-on.
  std::uint32_t phase = 0;
  // The envelope's stage. Silent at power-on.
  OpllStage stage = OpllStage::Silent;
  // The envelope's level as an attenuation in units of 0.375 dB, 0 full and 128 silent, the
  // 48 dB range in 128 steps; it falls through the attack and rises through the decay and the
  // release at the rate's clocks (Yamaha, "YM2413 Application Manual", III-3: "Its dynamic range
  // is 48 dB"; Table III-7). 128 at power-on.
  std::uint8_t attenuation = 128;
  // The sample the operator put out last, −255 to 255, the chip's 9-bit DAC range: the
  // modulator's bends the carrier's phase and, through the feedback, its own; the carrier's is
  // the channel's output (Yamaha, "YM2413 Application Manual", III-4; VI-5: "Resolution 9 Bit").
  // 0 at power-on.
  std::int16_t output = 0;
  [[nodiscard]] bool operator==(const OpllOperator&) const noexcept = default;
};

// One of the chip's six channels, registers $1X, $2X and $3X: the note, the key, the instrument
// and the volume, and its two operators (NESdev wiki, "VRC7 audio", Channels). Every field 0 or
// false at power-on, the operators silent.
struct OpllChannel {
  // The 9-bit F-number, $1X the low eight bits and $2X bit 0 the ninth: the frequency within the
  // octave (NESdev wiki, "VRC7 audio", Channels; Yamaha, "YM2413 Application Manual", III-1-6).
  // 0 at power-on.
  std::uint16_t fnum = 0;
  // $2X bits 3-1: the octave, doubling the increment at each step (NESdev wiki, "VRC7 audio",
  // Channels: F = 49716 Hz × freq / 2^(19 − octave); Yamaha, "YM2413 Application Manual",
  // III-1-6: BLOCK). 0 at power-on.
  std::uint8_t block = 0;
  // $2X bit 4 as written last: a write that sets it keys the note on, the operators' envelopes
  // into their attack from phase 0, and a write that clears it keys the note off, the carrier
  // into its release and the modulator too unless its sustain bit is set; a write that leaves it
  // moves nothing (NESdev wiki, "VRC7 audio", Channels: the trigger bit and its two edges, the
  // modulator's sustain bit). False at power-on.
  bool key = false;
  // $2X bit 5: set, an operator released by a key-off runs its release at rate 5 in place of the
  // patch's (NESdev wiki, "VRC7 audio", Channels: "overrides the normal release value for the
  // patch with a value of $5"; Yamaha, "YM2413 Application Manual", III-1-6: SUS). False at
  // power-on.
  bool sustain = false;
  // $3X bits 7-4: the patch, 0 the eight custom registers and 1 to 15 the fixed set (NESdev
  // wiki, "VRC7 audio", Channels, Internal patch set). 0 at power-on.
  std::uint8_t instrument = 0;
  // $3X bits 3-0: the carrier's attenuation in steps of 3 dB, 0 the loudest and 15 the quietest,
  // which still sounds (NESdev wiki, "VRC7 audio", Channels: "There is no silent volume value";
  // Yamaha, "YM2413 Application Manual", III-1-8). 0 at power-on.
  std::uint8_t volume = 0;
  // The first slot, whose output bends the carrier's phase (Yamaha, "YM2413 Application
  // Manual", II-5: "the No. 1 slot handles the modulating waves").
  OpllOperator modulator{};
  // The second slot, whose output is the channel's (Yamaha, "YM2413 Application Manual", II-5:
  // "the No. 2 slot the carrier").
  OpllOperator carrier{};
  [[nodiscard]] bool operator==(const OpllChannel&) const noexcept = default;
};

// The VRC7's sound core, a derivative of the Yamaha YM2413 with six channels of two operators,
// the custom patch and a test register, written through the board's two ports and clocked twice
// a CPU cycle, a sample of all six channels every 72 clocks (NESdev wiki, "VRC7 audio": Internal
// Audio Registers, Channels, Test Register $0F; Yamaha, "YM2413 Application Manual", II-5, III-1
// to III-4). Every field 0 or false at power-on, the operators silent (the manual, III-1: "All
// registers are cleared to 0 by initialization").
struct Opll {
  // Registers $00-$07, the custom patch instrument 0 plays: $00 and $01 the modulator's and the
  // carrier's tremolo (bit 7), vibrato (bit 6), sustain (bit 5), key rate scaling (bit 4) and
  // multiplier (bits 3-0); $02 the modulator's key level scaling (bits 7-6) and total level
  // (bits 5-0); $03 the carrier's key level scaling (bits 7-6), the carrier's (bit 4) and the
  // modulator's (bit 3) half-wave rectification and the feedback (bits 2-0); $04 and $05 the
  // attack (bits 7-4) and decay (bits 3-0) rates; $06 and $07 the sustain level (bits 7-4) and
  // release rate (bits 3-0) (NESdev wiki, "VRC7 audio", Custom Patch and its table). 0 at
  // power-on.
  std::array<std::uint8_t, 8> patch{};
  // $0F bit 0: set, every operator sounds as if its envelope stood at 0 dB, the envelopes running
  // on underneath (NESdev wiki, "VRC7 audio", Test Register $0F, bit 0). False at power-on.
  bool testEnvelopes = false;
  // $0F bit 1: set, the tremolo and vibrato counters are held at 0 (NESdev wiki, "VRC7 audio",
  // Test Register $0F, bit 1). False at power-on.
  bool testLfoHold = false;
  // $0F bit 2: set, every operator's phase is held at 0, the envelopes running on (NESdev wiki,
  // "VRC7 audio", Test Register $0F, bit 2). False at power-on.
  bool testPhaseHold = false;
  // $0F bit 3: set, the tremolo and vibrato step at every sample, 64 and 1024 times their rate
  // (NESdev wiki, "VRC7 audio", Test Register $0F, bit 3). False at power-on.
  bool testLfoFast = false;
  // The six channels, registers $10-$15, $20-$25 and $30-$35 (NESdev wiki, "VRC7 audio",
  // Internal Audio Registers, Channels).
  std::array<OpllChannel, 6> channels{};
  // The chip's clocks since the last sample, 0 to 71: the 72nd makes the next sample of every
  // channel (NESdev wiki, "VRC7 audio", Channels: "72 internal clock cycles to update all of its
  // channels"; Yamaha, "YM2413 Application Manual", III-1-6: fsam = fM / 72). 0 at power-on.
  std::uint8_t clock = 0;
  // The samples made, in sixteen bits, which the envelope rates divide: a rate RM below 15
  // clocks on the samples where the counter's low 14 − RM bits are 0, the rate's low two bits
  // choosing how many units the clock moves from the next two bits of the counter (Yamaha,
  // "YM2413 Application Manual", Table III-7: the doubling per RM and the four RL rows at RM 14).
  // Read before the sample's own count is added. 0 at power-on.
  std::uint16_t sampleCounter = 0;
  // The vibrato oscillator's count of samples, 0 to 8191: its step is the count's bits 12-10,
  // eight steps a cycle of 6.07 Hz, a step every 1024 samples (Yamaha, "YM2413 Application
  // Manual", III-1-2: "The frequency is 6.4 Hz"; NESdev wiki, "VRC7 audio", Test Register $0F:
  // "vibrato is 1024x faster"). 0 at power-on; kept through the board's sound reset (NESdev
  // wiki, "VRC7 audio", Audio Reset: "not including vibrato LFO state").
  std::uint16_t vibrato = 0;
  // The tremolo oscillator's count of samples, 0 to 13 439: its step is the count over 64, 210
  // steps a cycle of 3.7 Hz (Yamaha, "YM2413 Application Manual", III-1-2: "The frequency is 3.7
  // Hz"; NESdev wiki, "VRC7 audio", Test Register $0F: "Tremolo is 64x faster"). 0 at power-on
  // and after the board's sound reset.
  std::uint16_t tremolo = 0;
  [[nodiscard]] bool operator==(const Opll&) const noexcept = default;
};

struct Vrc7 {
  // The three PRG select registers, $8000, $8010 ($8008 on the board reading line 3) and $9000,
  // bits 5-0: the 8 KB bank at $8000-$9FFF, at $A000-$BFFF and at $C000-$DFFF; $E000-$FFFF is
  // the ROM's last bank. A bank above the ROM's count wraps as the address lines give (NESdev
  // wiki, "VRC7", Banks, PRG Select 0, PRG Select 1, PRG Select 2). 0 at power-on, a value the
  // page does not give.
  std::array<std::uint8_t, 3> prgBanks{};
  // The eight CHR select registers, $A000 to $D010 ($D008), one per 1 KB window from $0000
  // upward, the byte whole: a bank of the CHR ROM, or of the CHR RAM a cartridge carries in its
  // place, where the banking still works. A bank above the count wraps as the address lines give
  // (NESdev wiki, "VRC7", Banks, CHR Select 0…7). 0 at power-on.
  std::array<std::uint8_t, 8> chrBanks{};
  // $E000 bits 1-0: CIRAM A10 from PPU A10 (0), from PPU A11 (1), held low (2) or held high (3)
  // (NESdev wiki, "VRC7", Nametable Arrangement Control). 0 at power-on.
  std::uint8_t nametable = 0;
  // $E000 bit 6: set, the sound core is held in reset, silent, its registers cleared by the
  // write that set the bit and the two ports closed; clear, the core runs (NESdev wiki, "VRC7
  // audio", Audio Reset: "silence the expansion audio and clear its registers", "Writes to $9010
  // and $9030 are disregarded while this bit is set"; Yamaha, "YM2413 Application Manual", II-3,
  // IC: "Resets the system when the level is low, clearing OPLL Registers"). False at power-on.
  bool audioReset = false;
  // $E000 bit 7: whether $6000-$7FFF is the cartridge's PRG RAM; clear, the window is open bus
  // and takes no write (NESdev wiki, "VRC7", Banks, Nametable Arrangement Control: "PRG RAM
  // enable (1: enable PRG RAM, 0: protect)"). False at power-on.
  bool prgRamEnabled = false;
  // The sound core's register the address port, $9010 ($9008), selected last, the byte whole:
  // the one the data port's next byte lands in (NESdev wiki, "VRC7 audio", Audio Register
  // Select). 0 at power-on.
  std::uint8_t audioRegister = 0;
  // The CPU cycles left of the core's wait after a port write, 6 after the address port and 42
  // after the data port, one less at each cycle's start; a port write while it is above 0 lands
  // nowhere (NESdev wiki, "VRC7 audio", Audio Register Select, Audio Register Write; Yamaha,
  // "YM2413 Application Manual", Table II-2: 12 and 84 cycles of the chip's 3.579545 MHz clock,
  // two a CPU cycle). 0 at power-on.
  std::uint8_t audioBusy = 0;
  // The sound core: six channels of two operators on the chip's clock, two cycles a CPU cycle,
  // written through the two ports and read as the board's level (NESdev wiki, "VRC7 audio";
  // Yamaha, "YM2413 Application Manual"). Clocked on the board with the resonator alone, never on
  // Tiny Toon Adventures 2's (NESdev wiki, "VRC7", Registers: "the ceramic resonator necessary
  // for the sound hardware to work is missing").
  Opll opll{};
  // The interrupt unit, written through $E010 ($E008), the latch whole, $F000, the control byte,
  // and $F010 ($F008), the acknowledge (NESdev wiki, "VRC7", IRQ Control; "VRC IRQ").
  VrcIrq irq{};
  [[nodiscard]] bool operator==(const Vrc7&) const noexcept = default;
};

// The CPU's access on the pins, one cycle of the interrupt unit, one of the port wait and two of
// the sound core's clock. Before the access the unit moves, the wait counts down and the core
// takes its first clock; after the access the core takes its second; the core stands while the
// reset bit is set and on the board without the resonator. Answers true when the board decodes
// the address: a read of $8000-$FFFF drives the byte of the window's bank, the three selects'
// banks at $8000, $A000 and $C000 and the ROM's last 8 KB bank at $E000; a write to $8000-$FFFF
// lands in the register address bits 14-12 and the register line name, line 4 on the board
// reading it (submapper 2), line 3 on the other (submapper 1), either under submapper 0, nothing
// else of the address counting but line 5 at the sound ports: $8 the first two PRG selects, $9
// the third and, with the line set, the address port or with line 5 also set the data port, $A
// to $D the CHR selects, $E the control register and the unit's latch, $F the unit's control and
// acknowledge; a port write inside the wait, while the reset bit is set or on the board without
// the resonator lands nowhere; at $6000-$7FFF the PRG RAM while the control register's bit 7 is
// set. Every other address, and the window while the enable is clear or the cartridge carries no
// RAM, is nobody's on this board and answers false with `data` untouched. Every cycle moves the
// unit, the wait and the core, whatever its address.
bool cpuCycle(Vrc7& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the control register's arrangement says, and answers the pattern tables
// from the 1 KB bank each window's register names, of the CHR ROM or of the CHR RAM the
// cartridge carries in its place: true for $0000-$1FFF, false above. A write to the ROM changes
// nothing and a write to the RAM lands in its bank; a presentation with neither strobe low, an
// address alone, moves the lines and nothing else.
bool ppuAccess(Vrc7& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the control register's bits 1-0 hold: Vertical, Horizontal, or one of the two
// single screens. The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Vrc7& board, const Cartridge&) noexcept;

// The board's IRQ output: the interrupt unit's, held from the counter's pass through $FF until a
// write to the control or the acknowledge register.
[[nodiscard]] bool irqAsserted(const Vrc7& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the sound core's output as it stands after the cycle's second
// clock, 19 of the mixer's units for each unit of the six carriers' 9-bit outputs summed, a
// channel at its full 255 being the 2A03's one pulse at 15 through the mixer's curve, 0 from a
// core held in reset, never clocked, or playing nothing (NESdev wiki, "VRC7 audio"; "APU
// Mixer").
[[nodiscard]] std::int16_t audioLevel(const Vrc7& board) noexcept;

}  // namespace neasant
