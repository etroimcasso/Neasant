#include "neasant/apu/apu.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// The output's conversion to samples: apuSample driven a cycle at a time with levels set
// by hand, every exact expectation derived from the conversion's construction (a step's
// rises summing to the level, the band-limited step's symmetry about its midpoint, the
// sample clock) and every other figure the band-limited step's value, pinned within the
// window its formula gives; and the machine, a triangle at timer period 0 leaving the
// samples at rest, a snapshot inside the window, a step's ripple and settling as a
// Famicom. A cycle below is a call counted from a decimator's first, or a machine cycle
// counted from power-on, whose first seven cycles are the reset sequence; a picture is
// 357 368 master cycles. S(x) below is the band-limited step x periods from its edge, the
// integral of sin(pi x) / (pi x) under the Blackman window of half-width 16 periods.

namespace {

using neasant::ApuDecimator;
using neasant::apuSample;
using neasant::Console;
using neasant::consoleClock;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::placeProgram;

using Bytes = std::vector<std::uint8_t>;
using Frames = std::vector<std::int16_t>;
using Levels = std::vector<std::int16_t>;

constexpr std::uint32_t kAt48000 = 48000;

// One level, whole, in the output's units of 1 / 2^32 of a level.
constexpr std::int64_t kWhole = std::int64_t{1} << 32;

// ---- The conversion ----

// A sample the conversion made: the call that completed it, the sample, and the output
// it was rounded from.
struct Made {
  long call = 0;
  std::int16_t sample = 0;
  std::int64_t output = 0;
};

// Drives `decimator` with one level a call, in order, at `rate`, and keeps each sample
// with the call that made it.
std::vector<Made> samplesOf(ApuDecimator& decimator, const Levels& levels, std::uint32_t rate) {
  std::vector<Made> made;
  long call = 0;
  for (const std::int16_t level : levels) {
    ++call;
    if (const std::optional<std::int16_t> sample = apuSample(decimator, level, rate)) {
      made.push_back(Made{.call = call, .sample = *sample, .output = decimator.output});
    }
  }
  return made;
}

// Level 16 384 from call 1 at 48 000 Hz, 2000 calls: a step at the first period's start,
// phase 0, so after the nth sample the output is 16 384 times S[128 n] times 65 536, the
// step's table entry at n periods from the window's start.
std::vector<Made> standingStep() {
  ApuDecimator decimator;
  return samplesOf(decimator, Levels(2000, 16384), kAt48000);
}

// ---- The machine ----

// One picture with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// A 16 KB NROM image with 8 KB of CHR ROM, `program` at $8000 and every vector there.
Bytes imageWith(const Bytes& program) {
  Bytes image = authoredImage(inesHeader({}), 16384, 8192);
  placeProgram(image, 0, program);
  return image;
}

NesConfig famicom(const Bytes& image) {
  return NesConfig{.rom = image, .console = Console::Famicom};
}

void stepCycles(Nes& machine, long cycles) {
  for (long i = 0; i < cycles; ++i) machine.step();
}

// The DMC's level loaded with 127: the write lands in machine cycle 12 and takes the
// mixer's level from 8074 to 22 325.
// LDA #$7F; STA $4011; JMP $8005
const Bytes kLevelProgram{0xA9, 0x7F, 0x8D, 0x11, 0x40, 0x4C, 0x05, 0x80};

// The mixer programs' beep (vol_shell.inc, short_tone): pulse 1 at a 50% duty, constant
// volume 15 and a period of $06F, 1792 CPU cycles a wave.
// LDA #$01; STA $4015; LDA #$BF; STA $4000; LDA #$7F; STA $4001; LDA #$6F; STA $4002;
// LDA #$00; STA $4003; JMP $8019
const Bytes kBeepProgram{0xA9, 0x01, 0x8D, 0x15, 0x40, 0xA9, 0xBF, 0x8D, 0x00, 0x40,
                         0xA9, 0x7F, 0x8D, 0x01, 0x40, 0xA9, 0x6F, 0x8D, 0x02, 0x40,
                         0xA9, 0x00, 0x8D, 0x03, 0x40, 0x4C, 0x19, 0x80};

// The triangle enabled, its linear counter's control flag set with a reload of 127, its
// timer period 0 and its length counter loaded with entry 0, ten, and halted: the $400B
// write lands in machine cycle 24, and from the first quarter-frame clock, which reloads
// the linear counter, the sequencer steps every CPU cycle (NESdev wiki, "APU Triangle":
// the sequencer is clocked while both counters are above 0; the control flag halts the
// length counter and keeps the reload flag set), a 32-cycle wave of 55 930 Hz.
// LDA #$04; STA $4015; LDA #$FF; STA $4008; LDA #$00; STA $400A; STA $400B; JMP $8012
const Bytes kUltrasonicTriangle{0xA9, 0x04, 0x8D, 0x15, 0x40, 0xA9, 0xFF, 0x8D, 0x08, 0x40,
                                0xA9, 0x00, 0x8D, 0x0A, 0x40, 0x8D, 0x0B, 0x40, 0x4C, 0x12,
                                0x80};

// ---- BandSample ----

// NESdev wiki, "CPU", Frequencies: a CPU cycle is 132 / 236 250 000 of a second, so at
// 48 000 Hz a sample is 39375 / 1056 cycles and the first N cycles make the whole part of
// 1056 N / 39375 samples. A level of 0 places no step, so every sample is 0; after 39 375
// cycles the count is whole again and 1056 is 32 times the 33 slots, so the conversion is
// back where it began.
TEST(BandSample, SamplesCompleteOnTheCyclesTheClockGives) {
  ApuDecimator decimator;
  const std::vector<Made> made = samplesOf(decimator, Levels(39375, 0), kAt48000);
  ASSERT_EQ(made.size(), 1056u);
  std::vector<long> calls;
  for (std::size_t k = 0; k < 10; ++k) calls.push_back(made[k].call);
  EXPECT_EQ(calls, (std::vector<long>{38, 75, 112, 150, 187, 224, 262, 299, 336, 373}));
  for (const Made& sample : made) EXPECT_EQ(sample.sample, 0) << "call " << sample.call;
  EXPECT_EQ(decimator, ApuDecimator{});
}

// A step of 16 384 at phase 0: the 16th sample stands at the step's midpoint, S[2048], so
// it is exactly half the level, and from the 32nd on the step's 33 rises have all been
// taken, so the level passes whole. Before the edge the samples ring below and above 0,
// the sign changing at each of S's zeros (−0.61, −1.56, −2.54, −3.53 and −4.52 periods);
// after it they ring about the level, and no sample leaves the band limit's ripple, 0.095
// of the level either side.
TEST(BandSample, AStandingLevelPassesWholeAndItsMidpointFallsSixteenPeriodsOn) {
  const std::vector<Made> made = standingStep();
  ASSERT_EQ(made.size(), 53u);
  EXPECT_EQ(made[15].sample, 8192);
  EXPECT_EQ(made[15].output, std::int64_t{1} << 45);
  for (std::size_t n = 32; n <= 53; ++n) EXPECT_EQ(made[n - 1].sample, 16384) << "sample " << n;
  EXPECT_EQ(made[31].output, std::int64_t{1} << 46);
  for (const Made& sample : made) {
    EXPECT_GE(sample.sample, -1700) << "call " << sample.call;
    EXPECT_LE(sample.sample, 18100) << "call " << sample.call;
  }
  EXPECT_LT(made[14].sample, 0);
  EXPECT_GT(made[13].sample, 0);
  EXPECT_LT(made[12].sample, 0);
  EXPECT_GT(made[11].sample, 0);
  EXPECT_LT(made[10].sample, 0);
  EXPECT_GT(made[9].sample, 0);
  EXPECT_GT(made[16].sample, 16384);
  EXPECT_LT(made[17].sample, 16384);
  EXPECT_GT(made[18].sample, 16384);
  EXPECT_LT(made[19].sample, 16384);
  // The 31 samples before the level stands whole, each 16 384 times S at n − 16 periods.
  const std::vector<std::int16_t> kRinging{
      0,     2,     -4,    9,     -16,   28,    -45,   70,    -104,  152,   -218,
      316,   -468,  745,   -1440, 8192,  17824, 15639, 16852, 16068, 16603, 16232,
      16488, 16314, 16429, 16356, 16400, 16375, 16388, 16382, 16384};
  std::vector<std::int16_t> ringing;
  for (std::size_t n = 1; n <= 31; ++n) ringing.push_back(made[n - 1].sample);
  EXPECT_EQ(ringing, kRinging);
}

// The same step read through the output: after the nth sample it is 16 384 times
// S[128 n] times 65 536, so S[128 n] is the output over 2^30 exactly, and the step's
// table is symmetric about its midpoint, S[i] + S[4096 − i] = 65 536, so the outputs after
// the nth and the (32 − n)th samples sum to the level whole. Each S[128 n] is pinned, the
// same on every platform: S(1) within 70 900 and 71 700, S(2) within 62 200 and 62 900,
// S(3) within 67 000 and 67 800, S(4) within 63 900 and 64 700, S(5) within 66 000 and
// 66 750, S(6) within 64 600 and 65 300, and from S(7) to S(15) within 420 of 65 536,
// the ideal step's ripple at 7 periods, 0.0144, under the window's 0.444 there.
TEST(BandSample, TheStepsShapeIsSymmetricAboutItsMidpoint) {
  const std::vector<Made> made = standingStep();
  ASSERT_GE(made.size(), 32u);
  std::vector<std::int64_t> step;
  for (std::size_t n = 1; n <= 31; ++n) {
    const std::int64_t output = made[n - 1].output;
    EXPECT_EQ(output % (std::int64_t{1} << 30), 0) << "sample " << n;
    step.push_back(output >> 30);
  }
  for (std::size_t n = 1; n <= 15; ++n) {
    EXPECT_EQ(made[n - 1].output + made[32 - n - 1].output, std::int64_t{1} << 46)
        << "samples " << n << " and " << 32 - n;
  }
  const std::vector<std::int64_t> kStep{
      -1,    7,     -17,   36,    -65,   112,   -180,  279,   -415,  607,   -874,
      1263,  -1872, 2980,  -5760, 32768, 71296, 62556, 67408, 64273, 66410, 64929,
      65951, 65257, 65716, 65424, 65601, 65500, 65553, 65529, 65537};
  EXPECT_EQ(step, kStep);
}

// A step placed half a period into a period, `elapsed` 118 125 000, phase 64 with no
// fraction: the samples stand half a period either side of the delayed midpoint in pairs,
// so the outputs after the kth and the (31 − k)th samples made sum to the level whole,
// and after the 33rd the level is whole. The two samples about the midpoint are 16 384
// times S(−½), 0.0637, within 900 and 1200, and S(½), within 15 200 and 15 500.
TEST(BandSample, AStepAtHalfAPeriodPairsItsSamplesAroundTheMidpoint) {
  ApuDecimator decimator{.elapsed = 118125000};
  const std::vector<Made> made = samplesOf(decimator, Levels(1300, 16384), kAt48000);
  ASSERT_GE(made.size(), 33u);
  for (std::size_t k = 0; k <= 15; ++k) {
    EXPECT_EQ(made[k].output + made[31 - k].output, std::int64_t{1} << 46)
        << "samples " << k << " and " << 31 - k;
  }
  EXPECT_EQ(made[32].output, std::int64_t{1} << 46);
  EXPECT_EQ(made[15].sample, 1052);
  EXPECT_EQ(made[16].sample, 15333);
}

// A step one cycle into a period, `elapsed` 6 336 000, lies 224 974 / 65 536 phases in:
// phase 3 and a fraction of 28 366. The two rows taken by the fraction still sum to the
// level, so after the 33rd sample it is whole; the 16th sample stands 0.0268 periods
// before the delayed midpoint, S there 0.473, within 7650 and 7850. A step on phase 3 with
// no fraction, `elapsed` 5 537 110, makes a 16th sample 0.0034 periods' worth of the step
// above it, within 30 and 90.
TEST(BandSample, AStepBetweenTwoPhasesIsInterpolatedAndStillSumsToTheLevel) {
  ApuDecimator between{.elapsed = 6336000};
  const std::vector<Made> made = samplesOf(between, Levels(1300, 16384), kAt48000);
  ASSERT_GE(made.size(), 33u);
  EXPECT_EQ(made[32].output, std::int64_t{1} << 46);
  EXPECT_NE(made[15].sample, 8192);
  EXPECT_EQ(made[15].sample, 7753);
  ApuDecimator onPhase{.elapsed = 5537110};
  const std::vector<Made> row = samplesOf(onPhase, Levels(1300, 16384), kAt48000);
  ASSERT_GE(row.size(), 16u);
  EXPECT_EQ(row[15].sample - made[15].sample, 55);
}

// The triangle's 32 levels as a centred staircase, (2 s − 15) 500 for the steps 15 down to
// 0 and 0 up to 15, a level a cycle: a 55 930 Hz wave, which at 48 000 Hz lies 1.165 rates
// up, beyond the band limit's stopband edge with every harmonic, so once the first step
// has passed whole, from the 34th sample on, nothing of it is left but the rounding.
TEST(BandSample, AnUltrasonicStaircaseLeavesNoTrace) {
  Levels levels;
  levels.reserve(100000);
  while (levels.size() < 100000) {
    for (int s = 15; s >= 0; --s) levels.push_back(static_cast<std::int16_t>((2 * s - 15) * 500));
    for (int s = 0; s <= 15; ++s) levels.push_back(static_cast<std::int16_t>((2 * s - 15) * 500));
  }
  levels.resize(100000);
  ApuDecimator decimator;
  const std::vector<Made> made = samplesOf(decimator, levels, kAt48000);
  ASSERT_GT(made.size(), 34u);
  for (std::size_t k = 33; k < made.size(); ++k) {
    EXPECT_GE(made[k].sample, -2) << "call " << made[k].call;
    EXPECT_LE(made[k].sample, 2) << "call " << made[k].call;
  }
}

// A square of ±4000 at the beep's period, 896 cycles a half, 998.8 Hz: the band passes its
// odd harmonics to the 19th whole and the 21st to 27th in part, 0.982 of its power, so the
// whole root of the mean square from the 34th sample on lies within 3900 and 4000; its
// edges ring by S(1) − 1, 0.0879 of the step of 8000 past the level, S's peak, which the
// samples' phases over 100 waves come near, so the greatest sample lies within 4650 and
// 4704 and the least within −4704 and −4650.
TEST(BandSample, ASquareInTheBandKeepsItsLevelAndRingsAtItsEdges) {
  Levels levels;
  levels.reserve(179200);
  for (int wave = 0; wave < 100; ++wave) {
    levels.insert(levels.end(), 896, 4000);
    levels.insert(levels.end(), 896, -4000);
  }
  ApuDecimator decimator;
  const std::vector<Made> made = samplesOf(decimator, levels, kAt48000);
  ASSERT_EQ(made.size(), 4805u);
  std::int64_t squares = 0;
  std::int16_t least = made[33].sample;
  std::int16_t greatest = made[33].sample;
  for (std::size_t k = 33; k < made.size(); ++k) {
    squares += std::int64_t{made[k].sample} * made[k].sample;
    least = std::min(least, made[k].sample);
    greatest = std::max(greatest, made[k].sample);
  }
  const auto count = static_cast<std::int64_t>(made.size() - 33);
  const std::int64_t meanSquare = squares / count;
  const auto root = static_cast<std::int64_t>(std::sqrt(static_cast<double>(meanSquare)));
  EXPECT_GE(root, 3900);
  EXPECT_LE(root, 4000);
  EXPECT_GE(greatest, 4650);
  EXPECT_LE(greatest, 4704);
  EXPECT_GE(least, -4704);
  EXPECT_LE(least, -4650);
}

// A step to a sample's top or bottom overshoots it by S(1) − 1 at the 17th sample, and the
// answer is held within a sample while the output runs past it.
TEST(BandSample, TheAnswerIsHeldWithinASample) {
  ApuDecimator up;
  const std::vector<Made> rising = samplesOf(up, Levels(700, 32767), kAt48000);
  ASSERT_GE(rising.size(), 17u);
  EXPECT_EQ(rising[16].sample, 32767);
  EXPECT_GT(rising[16].output, 32767 * kWhole);
  ApuDecimator down;
  const std::vector<Made> falling = samplesOf(down, Levels(700, -32768), kAt48000);
  ASSERT_GE(falling.size(), 17u);
  EXPECT_EQ(falling[16].sample, -32768);
  EXPECT_LT(falling[16].output, -32768 * kWhole);
}

// A rate of 0 makes no sample and leaves the conversion as it stands.
TEST(BandSample, ARateOfZeroAnswersNothingAndLeavesTheState) {
  ApuDecimator decimator{.elapsed = 100, .last = 5, .output = 9};
  decimator.pending[3] = 7;
  const ApuDecimator before = decimator;
  for (int call = 1; call <= 100; ++call) {
    EXPECT_FALSE(apuSample(decimator, 1000, 0)) << "call " << call;
  }
  EXPECT_EQ(decimator, before);
}

// At the CPU clock's 1 789 772 a cycle is 236 249 904 units of a period's 236 250 000
// (NESdev wiki, "CPU", Frequencies), so the first call makes no sample and every later
// one makes one, the time left over shrinking by 96 units a sample. A period is a cycle to
// within 96 parts in 236 million, so the step at call 1 stands at phase 0 and the samples
// on the table's whole periods: the 16th, made on call 17, is half the level, and from the
// 32nd on the level is whole.
TEST(BandSample, AtTheHighestRateASampleIsMadeEveryCycleSixteenCyclesBehind) {
  constexpr std::uint32_t kHighest = 1789772;
  ApuDecimator decimator;
  EXPECT_FALSE(apuSample(decimator, 16384, kHighest));
  EXPECT_EQ(decimator.elapsed, 236249904u);
  std::vector<std::int16_t> samples;
  for (long call = 2; call <= 100; ++call) {
    const std::optional<std::int16_t> sample = apuSample(decimator, 16384, kHighest);
    ASSERT_TRUE(sample) << "call " << call;
    samples.push_back(*sample);
    EXPECT_EQ(decimator.elapsed, 236249904u - 96u * static_cast<std::uint32_t>(call - 1))
        << "call " << call;
  }
  EXPECT_EQ(samples[15], 8192);
  for (std::size_t n = 32; n <= samples.size(); ++n) {
    EXPECT_EQ(samples[n - 1], 16384) << "sample " << n;
  }
}

// ---- BandMachine ----

// The triangle at timer period 0 steps its sequencer every CPU cycle once the first
// quarter-frame clock has loaded the linear counter, a 55 930 Hz wave. The output stage's
// high-pass takes the staircase's mean away within the first second, and the wave lies
// beyond the band, so a second's frames rest within 2 of 0 on a Famicom and on an NES.
TEST(BandMachine, AnUltrasonicTriangleIsSilentOnAFamicomAndAnNes) {
  const Bytes image = imageWith(kUltrasonicTriangle);
  for (const Console console : {Console::Famicom, Console::Nes}) {
    Nes machine(NesConfig{.rom = image, .console = console});
    for (int picture = 0; picture < 120; ++picture) {
      machine.run(kFrame);
      const Frames frames = machine.takeFrames();
      if (picture == 60) {
        const auto& triangle = machine.state().apu.triangle;
        EXPECT_EQ(triangle.period, 0);
        EXPECT_EQ(triangle.linear, 127);
        EXPECT_EQ(machine.state().apu.length[2].counter, 10);
        EXPECT_TRUE(machine.state().apu.length[2].halt);
        Nes probe = machine;
        for (int cycle = 0; cycle < 64; ++cycle) {
          const std::uint8_t before = probe.state().apu.triangle.step;
          probe.step();
          EXPECT_EQ(probe.state().apu.triangle.step, (before + 1) % 32) << "cycle " << cycle;
        }
      }
      if (picture < 60) continue;
      for (const std::int16_t frame : frames) {
        EXPECT_GE(frame, -2) << "picture " << picture;
        EXPECT_LE(frame, 2) << "picture " << picture;
      }
    }
  }
}

// The conversion's place is in the state: 1000 cycles of the beep make 26 samples, the
// 27th due on cycle 1007, and leave 1000 times 6 336 000 less 26 periods, 193 500 000
// units, with the beep's steps pending; a machine restored from the snapshot makes the
// same 134 frames over the next 5000 cycles.
TEST(BandMachine, ASnapshotInsideTheWindowResumesTheSamples) {
  const Bytes image = imageWith(kBeepProgram);
  Nes machine(NesConfig{.rom = image});
  stepCycles(machine, 1000);
  EXPECT_EQ(machine.takeFrames().size(), 26u);
  const ApuDecimator& decimator = machine.state().apu.decimator;
  EXPECT_EQ(decimator.next, 26);
  EXPECT_EQ(decimator.elapsed, 193500000u);
  EXPECT_NE(decimator.last, 0);
  EXPECT_TRUE(std::any_of(decimator.pending.begin(), decimator.pending.end(),
                          [](std::int64_t slot) { return slot != 0; }));
  const NesState snapshot = machine.state();
  Nes restored(NesConfig{.rom = image});
  restored.restore(snapshot);
  stepCycles(machine, 5000);
  stepCycles(restored, 5000);
  const Frames frames = machine.takeFrames();
  EXPECT_EQ(frames.size(), 134u);
  EXPECT_EQ(restored.takeFrames(), frames);
}

// The DMC's level written in machine cycle 12, 0.3218 periods into the first, is a step
// of 14 251 through the Famicom's one high-pass; frame i holds the output at i − 15
// periods from power-on. Frames 0 and 1 stand 15 periods ahead of the step, within 3 of
// 0; frames 11 to 15 ring by S's lobes before the edge, alternating in sign; frame 15,
// 0.32 periods before it, is S(−0.32) of the step, within 2550 and 3050; frames 16 and 17,
// S(0.68) and S(1.68) of it, within 14 200 and 15 000 and 13 500 and 14 300. From frame 32
// the frames follow the high-pass's decay 16 periods behind: frame 32, 622 cycles after
// the step, within 13 100 and 13 190, and frame 100, 3157 cycles after, within 9400 and
// 9520.
TEST(BandMachine, AStepRingsBeforeItsEdgeAndSettlesAfterIt) {
  const Bytes image = imageWith(kLevelProgram);
  Nes machine(famicom(image));
  stepCycles(machine, 4000);
  const Frames frames = machine.takeFrames();
  ASSERT_EQ(frames.size(), 107u);
  EXPECT_GE(frames[0], -3);
  EXPECT_LE(frames[0], 3);
  EXPECT_GE(frames[1], -3);
  EXPECT_LE(frames[1], 3);
  EXPECT_GT(frames[15], 0);
  EXPECT_LT(frames[14], 0);
  EXPECT_GT(frames[13], 0);
  EXPECT_LT(frames[12], 0);
  EXPECT_GT(frames[11], 0);
  EXPECT_EQ(frames[15], 2795);
  EXPECT_EQ(frames[16], 14601);
  EXPECT_EQ(frames[17], 13846);
  EXPECT_EQ(frames[32], 13144);
  EXPECT_EQ(frames[100], 9456);
}

}  // namespace
