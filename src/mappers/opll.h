#pragma once

// The VRC7 sound core's rules: the reset the board's control register gives, a write through the
// data port into the register the address port selected, one cycle of the chip's 3.579545 MHz
// clock, and the level its six carriers put out. The core's fields are the public struct's
// (neasant/mappers/vrc7.h); nothing here holds state (NESdev wiki, "VRC7 audio"; Yamaha, "YM2413
// Application Manual", III-1 to III-4).

#include "neasant/mappers/vrc7.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace neasant::boards {

// The chip's clocks a sample (NESdev wiki, "VRC7 audio", Channels; Yamaha, "YM2413 Application
// Manual", III-1-6: fsam = fM / 72).
inline constexpr std::uint8_t kOpllClocksPerSample = 72;

// The phase's 18 bits (Yamaha, "YM2413 Application Manual", III-1-6: ΔP = fmus × 2^18 / fsam).
inline constexpr std::uint32_t kOpllPhaseMask = (1u << 18) - 1;

// Table III-1's multiplying factors doubled, so that MUL 0's ½ is whole; the increment is the
// F-number times 2^block times this over 4 (NESdev wiki, "VRC7 audio", the multiplier table;
// Yamaha, "YM2413 Application Manual", Table III-1, III-1-6: ΔP = 2^B × F' × MUL).
inline constexpr std::array<std::uint8_t, 16> kOpllMultiplier{1,  2,  4,  6,  8,  10, 12, 14,
                                                              16, 18, 20, 20, 24, 24, 30, 30};

// The deduction from 8 × block, in units of 0.375 dB, by the F-number's top four bits: the
// attenuation at 3 dB per octave is 8 × block less this, 0 where that is negative. Every cell of
// the manual's table is that difference; the 1.5 dB/oct setting halves it and the 6 dB/oct
// setting doubles it (Yamaha, "YM2413 Application Manual", Table III-5 and its notes).
inline constexpr std::array<std::uint8_t, 16> kOpllKeyScaleLevel{64, 32, 24, 19, 16, 13, 11, 9,
                                                                 8,  6,  5,  4,  3,  2,  1,  0};

// The units a rate clock moves the envelope, by the rate's low two bits and the clock's place in
// its group of four: 4, 5, 6 and 7 units a group. The four RM 14 rows of the manual's table,
// 2.55, 2.05, 1.71 and 1.47 ms for the 48 dB, are 128 units at one, 1.25, 1.5 and 1.75 units a
// sample (Yamaha, "YM2413 Application Manual", Table III-7).
inline constexpr std::array<std::array<std::uint8_t, 4>, 4> kOpllRateUnits{{
    {1, 1, 1, 1},
    {1, 1, 1, 2},
    {1, 2, 1, 2},
    {1, 2, 2, 2},
}};

// The first quarter of a sine wave over 1024 entries, entry i being 255 × sin(π i / 512) rounded
// to the nearest whole number, 0 at 0 and 255 at 256; the other three quarters are read from it
// by symmetry. 255 is the top of the chip's 9-bit DAC (Yamaha, "YM2413 Application Manual", I-3:
// the sine table; VI-5: "Resolution 9 Bit").
inline constexpr std::array<std::uint8_t, 257> kOpllSineQuarter{
    0,   2,   3,   5,   6,   8,   9,   11,  13,  14,  16,  17,  19,  20,  22,  23,  25,  27,  28,
    30,  31,  33,  34,  36,  37,  39,  41,  42,  44,  45,  47,  48,  50,  51,  53,  54,  56,  57,
    59,  60,  62,  63,  65,  67,  68,  70,  71,  73,  74,  76,  77,  79,  80,  81,  83,  84,  86,
    87,  89,  90,  92,  93,  95,  96,  98,  99,  100, 102, 103, 105, 106, 108, 109, 110, 112, 113,
    115, 116, 117, 119, 120, 122, 123, 124, 126, 127, 128, 130, 131, 132, 134, 135, 136, 138, 139,
    140, 142, 143, 144, 146, 147, 148, 149, 151, 152, 153, 154, 156, 157, 158, 159, 161, 162, 163,
    164, 165, 167, 168, 169, 170, 171, 172, 174, 175, 176, 177, 178, 179, 180, 181, 183, 184, 185,
    186, 187, 188, 189, 190, 191, 192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 202, 203, 204,
    205, 206, 207, 208, 208, 209, 210, 211, 212, 213, 214, 215, 215, 216, 217, 218, 219, 220, 220,
    221, 222, 223, 223, 224, 225, 226, 226, 227, 228, 228, 229, 230, 231, 231, 232, 232, 233, 234,
    234, 235, 236, 236, 237, 237, 238, 238, 239, 240, 240, 241, 241, 242, 242, 243, 243, 244, 244,
    244, 245, 245, 246, 246, 247, 247, 247, 248, 248, 248, 249, 249, 249, 250, 250, 250, 251, 251,
    251, 252, 252, 252, 252, 252, 253, 253, 253, 253, 253, 254, 254, 254, 254, 254, 254, 254, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
};

// The amplitude at an attenuation of a units of 0.375 dB, in 256ths of full scale: 256 ×
// 10^(−0.375 a / 20) rounded to the nearest whole number, 256 at 0 and 1 at 127; an attenuation
// of 128 or more is silence, the floor of the chip's 9-bit DAC (Yamaha, "YM2413 Application
// Manual", III-3: the 48 dB range on a logarithmic scale; Table III-3: the 0.75 dB step; VI-5).
inline constexpr std::array<std::uint16_t, 128> kOpllAmplitude{
    256, 245, 235, 225, 215, 206, 198, 189, 181, 174, 166, 159, 152, 146, 140, 134,
    128, 123, 118, 113, 108, 103, 99,  95,  91,  87,  83,  80,  76,  73,  70,  67,
    64,  62,  59,  56,  54,  52,  50,  48,  46,  44,  42,  40,  38,  37,  35,  34,
    32,  31,  30,  28,  27,  26,  25,  24,  23,  22,  21,  20,  19,  18,  18,  17,
    16,  15,  15,  14,  14,  13,  12,  12,  11,  11,  10,  10,  10,  9,   9,   8,
    8,   8,   7,   7,   7,   7,   6,   6,   6,   5,   5,   5,   5,   5,   4,   4,
    4,   4,   4,   4,   3,   3,   3,   3,   3,   3,   3,   3,   2,   2,   2,   2,
    2,   2,   2,   2,   2,   2,   2,   2,   1,   1,   1,   1,   1,   1,   1,   1,
};

// The attenuation at which an operator is silent, the end of the envelope's 128 steps (Yamaha,
// "YM2413 Application Manual", III-3: "Its dynamic range is 48 dB").
inline constexpr std::uint8_t kOpllSilence = 128;

// The vibrato's eight steps of 1024 samples, a cycle of 8192 samples, 6.07 Hz at the chip's
// 49 716 Hz sample rate: the manual's 6.4 Hz is 7768 samples, 7.6 of the steps the page's test
// bit makes "1024x faster" (Yamaha, "YM2413 Application Manual", III-1-2 VIB; NESdev wiki, "VRC7
// audio", Test Register $0F, bit 3).
inline constexpr std::uint16_t kOpllVibratoSteps = 8;
inline constexpr std::uint16_t kOpllVibratoCycle = 8192;

// The tremolo's 210 steps of 64 samples, a cycle of 13 440 samples: the manual's 3.7 Hz is
// 49 716 / 3.7 = 13 437 samples, 210 of the steps the page's test bit makes "64x faster" (Yamaha,
// "YM2413 Application Manual", III-1-2 AM; NESdev wiki, "VRC7 audio", Test Register $0F, bit 3).
inline constexpr std::uint16_t kOpllTremoloSteps = 210;
inline constexpr std::uint16_t kOpllTremoloCycle = 13440;

// The mixer's units a DAC unit: the 2A03's one pulse at 15 through the mixer's curve, 4895, over
// the 255 of a channel's full output (NESdev wiki, "APU Mixer"; "VRC7 audio", the lead).
inline constexpr int kOpllLevelStep = 19;

namespace opll_detail {

// The patch a channel plays: the eight custom registers for instrument 0, the fixed set's row
// otherwise (NESdev wiki, "VRC7 audio", Channels: "Register $3X selects the instrument patch";
// Internal patch set).
inline const std::array<std::uint8_t, 8>& patchOf(const Opll& core,
                                                  const OpllChannel& channel) noexcept {
  return channel.instrument == 0 ? core.patch : kOpllPatches[channel.instrument];
}

// The sine at `index`, 0 to 1023, from the first quarter by symmetry.
inline int sineAt(std::uint32_t index) noexcept {
  if (index <= 256) return kOpllSineQuarter[index];
  if (index < 512) return kOpllSineQuarter[512 - index];
  if (index <= 768) return -kOpllSineQuarter[index - 512];
  return -kOpllSineQuarter[1024 - index];
}

// A key-on: both operators into their attack from the attenuation they stand at, both phases
// from 0 (NESdev wiki, "VRC7 audio", Channels: "If the trigger bit changes from 0 to 1 (key-on),
// a new note begins"; Yamaha, "YM2413 Application Manual", III-3).
inline void keyOn(OpllChannel& channel) noexcept {
  for (OpllOperator* op : {&channel.modulator, &channel.carrier}) {
    op->stage = OpllStage::Attack;
    op->phase = 0;
  }
}

// A key-off: the carrier into its release from where it stands, and the modulator too unless its
// sustain bit is set (NESdev wiki, "VRC7 audio", Channels: "If it changes from 1 to 0 (key-off),
// it will begin the release portion of its envelope"; Custom Patch: "The modulator's sustain bit
// ($00 S) also disables the release section of its envelope", "The carrier does not behave this
// way: its envelope always enters release when the note is released").
inline void keyOff(const Opll& core, OpllChannel& channel) noexcept {
  if (channel.carrier.stage != OpllStage::Silent) channel.carrier.stage = OpllStage::Release;
  const bool modulatorSustains = (patchOf(core, channel)[0] & 0x20u) != 0;
  if (channel.modulator.stage != OpllStage::Silent && !modulatorSustains) {
    channel.modulator.stage = OpllStage::Release;
  }
}

// One sample of one operator, `slot` 0 the modulator and 1 the carrier, `bend` the carrier's
// phase offset from the modulator's output of this sample (0 for the modulator, whose own bend is
// the feedback).
inline void operatorSample(const Opll& core, const OpllChannel& channel, OpllOperator& op,
                           std::size_t slot, int bend) noexcept {
  const std::array<std::uint8_t, 8>& p = patchOf(core, channel);
  const std::uint8_t flags = p[slot];

  // The rate clock (Yamaha, "YM2413 Application Manual", III-1-2: "RATE = 4 × R + Rks", "when
  // R=0, RATE=0", Table III-2; Table III-7: a doubling of the clock per RM, the RL rows at RM 14,
  // RM 15 two units a sample; NESdev wiki, "VRC7 audio", Custom Patch and Channels: the release
  // "replaced with $5" under the channel's S bit).
  unsigned r = 0;
  switch (op.stage) {
    case OpllStage::Attack:
      r = p[4 + slot] >> 4;
      break;
    case OpllStage::Decay:
      r = p[4 + slot] & 0x0Fu;
      break;
    case OpllStage::Release:
      r = (!channel.key && channel.sustain) ? 5u : (p[6 + slot] & 0x0Fu);
      break;
    case OpllStage::Sustain:
    case OpllStage::Silent:
      break;
  }
  if (r != 0) {
    unsigned rks = static_cast<unsigned>(channel.block) * 2u + (channel.fnum >> 8);
    if ((flags & 0x10u) == 0) rks >>= 2;
    const unsigned rate = r * 4 + rks > 63 ? 63 : r * 4 + rks;
    const unsigned rm = rate >> 2;
    const unsigned rl = rate & 3u;
    const unsigned counter = core.sampleCounter;
    unsigned units = 0;
    if (rm == 15) {
      units = 2;
    } else if ((counter & ((1u << (14 - rm)) - 1)) == 0) {
      units = kOpllRateUnits[rl][(counter >> (14 - rm)) & 3u];
    }
    if (units != 0) {
      // The envelope's move (the manual, III-3: "the waveform rises exponentially during attack
      // time and varies linearly everywhere else. Attack stops and decay begins at 0 dB. Decay
      // changes to sustain as soon as the sustain level is reached"; III-1-5: the sustain level
      // in 3 dB steps, and with percussive tone the change from decay to release there; NESdev
      // wiki, "VRC7 audio", Custom Patch: "If the sustain bit is not set in $00/$01 S, release
      // begins immediately after decay").
      switch (op.stage) {
        case OpllStage::Attack:
          if (rm == 15) {
            op.attenuation = 0;
          } else {
            for (unsigned i = 0; i < units && op.attenuation != 0; ++i) {
              const unsigned a = op.attenuation;
              const unsigned step = a / 4 + 1;
              op.attenuation = static_cast<std::uint8_t>(a > step ? a - step : 0);
            }
          }
          if (op.attenuation == 0) op.stage = OpllStage::Decay;
          break;
        case OpllStage::Decay: {
          const unsigned sustainLevel = static_cast<unsigned>(p[6 + slot] >> 4) * 8u;
          if (op.attenuation >= sustainLevel) {
            op.stage = (flags & 0x20u) != 0 ? OpllStage::Sustain : OpllStage::Release;
          } else {
            const unsigned a = op.attenuation + units;
            op.attenuation = static_cast<std::uint8_t>(a > kOpllSilence ? kOpllSilence : a);
          }
          break;
        }
        case OpllStage::Release: {
          const unsigned a = op.attenuation + units;
          op.attenuation = static_cast<std::uint8_t>(a > kOpllSilence ? kOpllSilence : a);
          if (op.attenuation == kOpllSilence) op.stage = OpllStage::Silent;
          break;
        }
        case OpllStage::Sustain:
        case OpllStage::Silent:
          break;
      }
    }
  }

  // The output: the sine at the phase and the bend, through the envelope's attenuation, the
  // total level or the volume, the key level scaling and the tremolo (the manual, III-4: "the
  // operator calculates the value of SIN and multiplies it by the output of the envelope
  // generator"; III-1-3: the total level in 0.75 dB steps, the key level scaling and Table
  // III-4's field, Table III-5, the half-wave rectification bits; III-1-8: the volume in 3 dB
  // steps; III-1-2 AM; NESdev wiki, "VRC7 audio", Custom Patch).
  unsigned total = core.testEnvelopes ? 0u : op.attenuation;
  total += slot == 0 ? (p[2] & 0x3Fu) * 2u : static_cast<unsigned>(channel.volume) * 8u;
  const int scaled = 8 * channel.block - kOpllKeyScaleLevel[channel.fnum >> 5];
  const unsigned v = scaled > 0 ? static_cast<unsigned>(scaled) : 0u;
  switch ((slot == 0 ? p[2] : p[3]) >> 6) {
    case 1:
      total += v;
      break;
    case 2:
      total += v >> 1;
      break;
    case 3:
      total += v * 2;
      break;
    default:
      break;
  }
  if ((flags & 0x80u) != 0) {
    const unsigned t = core.tremolo / 64u;
    total += (t <= 104 ? t : 209 - t) >> 3;
  }
  if (total >= kOpllSilence || (op.stage == OpllStage::Silent && !core.testEnvelopes)) {
    op.output = 0;
  } else {
    const auto index =
        (static_cast<std::uint32_t>(static_cast<std::int32_t>(op.phase) + bend) & kOpllPhaseMask) >>
        8;
    int sine = sineAt(index);
    const bool rectified = (p[3] & (slot == 0 ? 0x08u : 0x10u)) != 0;
    if (rectified && sine < 0) sine = 0;
    op.output = static_cast<std::int16_t>((sine * kOpllAmplitude[total] + 128) >> 8);
  }

  // The phase (the manual, III-2: "The frequency data is combined with the output of a built-in
  // vibrato oscillator"; III-1-6: ΔP = 2^B × F' × MUL; III-1-2 VIB; NESdev wiki, "VRC7 audio",
  // Test Register $0F, bit 2).
  if (core.testPhaseHold) {
    op.phase = 0;
    return;
  }
  int f = channel.fnum;
  if ((flags & 0x40u) != 0) {
    const int d = channel.fnum >> 7;
    const std::array<int, kOpllVibratoSteps> offsets{0, d >> 1, d, d >> 1, 0, -(d >> 1), -d,
                                                     -(d >> 1)};
    f += offsets[core.vibrato >> 10];
  }
  const auto increment = (static_cast<std::uint32_t>(f) << channel.block) *
                         kOpllMultiplier[flags & 0x0Fu] >> 2;
  op.phase = (op.phase + increment) & kOpllPhaseMask;
}

}  // namespace opll_detail

// The board's sound reset: every field to its power-on value but the vibrato oscillator's count,
// which stands (NESdev wiki, "VRC7 audio", Audio Reset: "clear its registers (including tremolo
// LFO state, but not including vibrato LFO state)"; Yamaha, "YM2413 Application Manual", II-3 IC,
// III-1: "All registers are cleared to 0 by initialization").
inline void opllReset(Opll& core) noexcept {
  const std::uint16_t vibrato = core.vibrato;
  core = Opll{};
  core.vibrato = vibrato;
}

// The data port's byte into the register the address port selected: $00-$07 the custom patch;
// $0F the four test bits from bits 3-0; $10-$15 the F-number's low eight bits; $20-$25 its ninth
// bit, the octave, the key and the sustain bit, the key's rise keying the note on and its fall
// keying it off; $30-$35 the instrument and the volume. Every other register takes nothing
// (NESdev wiki, "VRC7 audio", Internal Audio Registers: "Other register values are ignored,
// except $0F"; Custom Patch; Channels; Test Register $0F: "responds to the low 4 bits"; Rhythm
// Register $0E).
inline void opllWrite(Opll& core, std::uint8_t reg, std::uint8_t data) noexcept {
  if (reg <= 0x07) {
    core.patch[reg] = data;
    return;
  }
  if (reg == 0x0F) {
    core.testEnvelopes = (data & 0x01u) != 0;
    core.testLfoHold = (data & 0x02u) != 0;
    core.testPhaseHold = (data & 0x04u) != 0;
    core.testLfoFast = (data & 0x08u) != 0;
    return;
  }
  const unsigned group = reg >> 4;
  const unsigned index = reg & 0x0Fu;
  if (group < 1 || group > 3 || index > 5) return;
  OpllChannel& channel = core.channels[index];
  switch (group) {
    case 1:
      channel.fnum = static_cast<std::uint16_t>((channel.fnum & 0x100u) | data);
      break;
    case 2: {
      channel.fnum = static_cast<std::uint16_t>((channel.fnum & 0xFFu) | (data & 0x01u) << 8);
      channel.block = static_cast<std::uint8_t>((data >> 1) & 0x07u);
      channel.sustain = (data & 0x20u) != 0;
      const bool key = (data & 0x10u) != 0;
      if (key && !channel.key) opll_detail::keyOn(channel);
      if (!key && channel.key) opll_detail::keyOff(core, channel);
      channel.key = key;
      break;
    }
    default:
      channel.instrument = static_cast<std::uint8_t>(data >> 4);
      channel.volume = static_cast<std::uint8_t>(data & 0x0Fu);
      break;
  }
}

// One cycle of the chip's 3.579545 MHz clock: the 72nd since the last makes a sample of the six
// channels in order, each the modulator and then the carrier bent by the modulator's new output,
// and then the sample counter and the two oscillators move (NESdev wiki, "VRC7 audio", Channels:
// "it takes 72 internal clock cycles to update all of its channels"; Custom Patch: "the output
// of the modulator modulates its frequency", the feedback table; Test Register $0F, bits 1 and
// 3; Yamaha, "YM2413 Application Manual", I-3: F = A sin (ωct + I sin (ωmt)), feedback FM; II-5;
// Table III-6: the modulation index, 4π at FB 7 and half at each step down).
inline void opllClock(Opll& core) noexcept {
  core.clock = static_cast<std::uint8_t>(core.clock + 1);
  if (core.clock < kOpllClocksPerSample) return;
  core.clock = 0;
  for (OpllChannel& channel : core.channels) {
    // A full modulator output bends the carrier's phase by two cycles, 4π, at 2048 phase steps
    // a unit; the feedback bends the modulator by its output of the sample before, shifted right
    // by 7 − FB.
    const unsigned feedback = opll_detail::patchOf(core, channel)[3] & 0x07u;
    const int selfBend =
        feedback == 0 ? 0 : (channel.modulator.output * 2048) >> (7 - feedback);
    opll_detail::operatorSample(core, channel, channel.modulator, 0, selfBend);
    opll_detail::operatorSample(core, channel, channel.carrier, 1,
                                channel.modulator.output * 2048);
  }
  core.sampleCounter = static_cast<std::uint16_t>(core.sampleCounter + 1);
  if (core.testLfoHold) {
    core.vibrato = 0;
    core.tremolo = 0;
    return;
  }
  core.vibrato =
      static_cast<std::uint16_t>((core.vibrato + (core.testLfoFast ? 1024u : 1u)) % kOpllVibratoCycle);
  core.tremolo =
      static_cast<std::uint16_t>((core.tremolo + (core.testLfoFast ? 64u : 1u)) % kOpllTremoloCycle);
}

// The level the six carriers put out, summed, in the mixer's units: 19 a DAC unit, at most
// 6 × 255 × 19 = 29 070 either way; 0 from a core at power-on or cleared and not yet clocked
// (NESdev wiki, "VRC7 audio", Channels: the channels "output in series", "not audibly different
// from mixed output"; "APU Mixer").
[[nodiscard]] inline std::int16_t opllLevel(const Opll& core) noexcept {
  int sum = 0;
  for (const OpllChannel& channel : core.channels) sum += channel.carrier.output;
  return static_cast<std::int16_t>(sum * kOpllLevelStep);
}

}  // namespace neasant::boards
