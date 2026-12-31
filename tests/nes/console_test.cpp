#include "neasant/apu/apu.h"
#include "neasant/nes/board.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// The console as a config value and the seam a board's sound enters the output by. The
// config field and its default, the console read back and standing outside the state, the
// output stage it selects and nothing else of the machine changed by it; every board's
// audio level, 0 on each; the mixer with a negative term down to a sample's least, and
// the term in a sample under the Famicom's stage; the Famicom's one high-pass driven a
// cycle at a time from rest, every expected answer its whole-number step applied cycle by
// cycle, with the figure its corner gives beside it; and the machine as a Famicom, silent
// from power-on until a program moves a level, with the stage in a snapshot, across a
// reset, at a rate of 0 and on two machines run differently. A cycle below is a call
// counted from a chip's first, or a machine cycle counted from power-on. The Famicom's
// step is 2179 of 16 777 216 (apu.cpp); its time constant is 7699.5 cycles, 4.30 ms.

namespace {

using neasant::ApuFilter;
using neasant::ApuInputs;
using neasant::ApuState;
using neasant::apuDecimate;
using neasant::apuFilter;
using neasant::apuMix;
using neasant::apuReset;
using neasant::Axrom;
using neasant::Bnrom;
using neasant::Board;
using neasant::boardAudioLevel;
using neasant::Cnrom;
using neasant::ColorDreams;
using neasant::Console;
using neasant::consoleClock;
using neasant::Cprom;
using neasant::Gxrom;
using neasant::Mmc1;
using neasant::Mmc2;
using neasant::Mmc3;
using neasant::Mmc4;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesEvent;
using neasant::NesState;
using neasant::Nrom;
using neasant::Region;
using neasant::Uxrom;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::placeProgram;

using Bytes = std::vector<std::uint8_t>;
using Frames = std::vector<std::int16_t>;

constexpr std::int64_t kOne = std::int64_t{1} << 24;

// ---- The chip ----

// A chip whose output stage is at rest, both filters at 0, so a level given to it is a
// step from 0.
ApuState atRest() {
  ApuState state{};
  state.filter = ApuFilter{.highPass = 0, .lowPass = 0};
  return state;
}

// A chip with every channel's level set by hand and its output stage set to rest. The
// triangle, which stands at 15 at power-on, is at the level the case names.
ApuState levels(std::uint8_t pulse1, std::uint8_t pulse2, std::uint8_t triangle,
                std::uint8_t noise, std::uint8_t dmc) {
  ApuState state = atRest();
  state.pulse[0].output = pulse1;
  state.pulse[1].output = pulse2;
  state.triangle.output = triangle;
  state.noise.output = noise;
  state.dmc.output = dmc;
  return state;
}

// Gives the stage `level` for `cycles` cycles as `console`'s and answers its last answer.
std::int16_t held(ApuState& state, std::int16_t level, long cycles, Console console) {
  std::int16_t answer = 0;
  for (long cycle = 0; cycle < cycles; ++cycle) answer = apuFilter(state, level, console);
  return answer;
}

// The level the high-pass holds, rounded to the nearest whole number as the stage rounds
// it.
std::int64_t highPassLevel(const ApuFilter& filter) {
  return (filter.highPass + kOne / 2) >> 24;
}

// ---- The machine ----

// One picture with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// A program that writes no register: the mixer's level stays 8074, the triangle's 15
// alone.
// JMP $8000
const Bytes kIdleProgram{0x4C, 0x00, 0x80};

// The DMC's level loaded with 127: the write lands in machine cycle 12 and takes the
// mixer's level from 8074 to 22 325.
// LDA #$7F; STA $4011; JMP $8005
const Bytes kLevelProgram{0xA9, 0x7F, 0x8D, 0x11, 0x40, 0x4C, 0x05, 0x80};

// A 16 KB NROM image with 8 KB of CHR ROM, the program at $8000 and every vector there.
Bytes idleImage() {
  Bytes image = authoredImage(inesHeader({}), 16384, 8192);
  placeProgram(image, 0, kIdleProgram);
  return image;
}

// A 16 KB NROM image with 8 KB of CHR ROM, the program at $8000 and every vector there.
Bytes levelImage() {
  Bytes image = authoredImage(inesHeader({}), 16384, 8192);
  placeProgram(image, 0, kLevelProgram);
  return image;
}

NesConfig famicom(const Bytes& image) {
  return NesConfig{.rom = image, .console = Console::Famicom};
}

void stepCycles(Nes& machine, long cycles) {
  for (long i = 0; i < cycles; ++i) machine.step();
}

// ---- ConsoleConfig ----

// A machine is an NES unless the config says otherwise, and the chip's inputs name the
// NES's output stage by default.
TEST(ConsoleConfig, TheDefaultIsTheNes) {
  EXPECT_EQ(NesConfig{}.console, Console::Nes);
  EXPECT_EQ(ApuInputs{}.console, Console::Nes);
  const Bytes image = idleImage();
  const Nes machine(NesConfig{.rom = image});
  EXPECT_EQ(machine.console(), Console::Nes);
}

// The console is the machine's identity, read back from it and named nowhere in the
// state: an idle Famicom and an idle NES hold equal states before the first cycle and
// after the reset sequence's seven, both stages standing on the 8074 the DACs start at,
// but for the PPU's warm-up window, open on the NES and closed on the Famicom (NESdev
// wiki, "Errata", Reset; "PPU power up state").
TEST(ConsoleConfig, AFamicomIsBuiltFromTheFieldAndStandsOutsideTheState) {
  const Bytes image = idleImage();
  Nes fc(famicom(image));
  Nes nes(NesConfig{.rom = image});
  EXPECT_EQ(fc.console(), Console::Famicom);
  EXPECT_FALSE(fc.state().ppu.warmingUp);
  EXPECT_TRUE(nes.state().ppu.warmingUp);
  NesState expected = nes.state();
  expected.ppu.warmingUp = false;
  EXPECT_EQ(fc.state(), expected);
  stepCycles(fc, 7);
  stepCycles(nes, 7);
  expected = nes.state();
  expected.ppu.warmingUp = false;
  EXPECT_EQ(fc.state(), expected);
}

// The two consoles run the same machine and differ in the output stage and the PPU's
// warm-up alone: after a step of the DMC's level, the states differ only in the stage's
// levels, the steps the conversion to samples holds and the warm-up window, the program
// writing no PPU port. A
// state taken on a Famicom is accepted by an NES of the same cartridge, which stays an
// NES.
TEST(ConsoleConfig, TheConsoleChangesTheOutputStageAndTheWarmUpAndNothingElse) {
  const Bytes image = levelImage();
  Nes nes(NesConfig{.rom = image});
  Nes fc(famicom(image));
  stepCycles(nes, 1000);
  stepCycles(fc, 1000);
  EXPECT_NE(fc.state(), nes.state());
  NesState patched = fc.state();
  patched.apu.filter = nes.state().apu.filter;
  patched.apu.decimator = nes.state().apu.decimator;
  patched.ppu.warmingUp = nes.state().ppu.warmingUp;
  EXPECT_EQ(patched, nes.state());
  EXPECT_NO_THROW(nes.restore(fc.state()));
  EXPECT_EQ(nes.console(), Console::Nes);
}

// ---- AudioLevel ----

// Each board without sound hardware answers 0, alone and through the variant; a board
// with sound answers its level in its own test.
TEST(AudioLevel, NromAnswersZero) {
  const Nrom board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, Mmc1AnswersZero) {
  const Mmc1 board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, UxromAnswersZero) {
  const Uxrom board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, CnromAnswersZero) {
  const Cnrom board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

// The MMC3's struct carries TxSROM, TQROM, the four-screen boards and the MMC6 too.
TEST(AudioLevel, Mmc3AnswersZero) {
  const Mmc3 board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, AxromAnswersZero) {
  const Axrom board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, Mmc2AnswersZero) {
  const Mmc2 board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, Mmc4AnswersZero) {
  const Mmc4 board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, ColorDreamsAnswersZero) {
  const ColorDreams board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, CpromAnswersZero) {
  const Cprom board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, BnromAnswersZero) {
  const Bnrom board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, GxromAnswersZero) {
  const Gxrom board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

TEST(AudioLevel, NesEventAnswersZero) {
  const NesEvent board{};
  EXPECT_EQ(audioLevel(board), 0);
  EXPECT_EQ(boardAudioLevel(Board{board}), 0);
}

// ---- ConsoleMix ----

// The cartridge's level adds to the chip's, positive the way the DACs rise. The chip's
// own level is 0 or above and the term at least -32 768, so the sum reaches a sample's
// least only from the term and is held at the top.
TEST(ConsoleMix, ANegativeTermReachesASamplesLeast) {
  const ApuState silence = levels(0, 0, 0, 0, 0);
  const ApuState powerOn = levels(0, 0, 15, 0, 0);
  const ApuState full = levels(15, 15, 15, 15, 127);
  EXPECT_EQ(apuMix(powerOn, 0), 8074);
  EXPECT_EQ(apuMix(full, 0), 32767);
  EXPECT_EQ(apuMix(silence, -32768), -32768);
  EXPECT_EQ(apuMix(powerOn, -32768), -24694);
  EXPECT_EQ(apuMix(full, -32768), -1);
  EXPECT_EQ(apuMix(powerOn, -8074), 0);
  EXPECT_EQ(apuMix(silence, 32767), 32767);
  EXPECT_EQ(apuMix(powerOn, 32767), 32767);
}

// A term of -700 from rest through the Famicom's one high-pass, a step at call 1 that the
// high-pass takes away a 7699-cycle time constant at a time: the first sample, at call
// 38, stands 15 periods ahead of it and is 0; the 16th, at call 597, holds the step's
// midpoint, S(0) of it, within −380 and −300, and the 17th, a period on, S(1), within −800
// and −700. The low-pass stands still.
TEST(ConsoleMix, TheTermIsMixedIntoASampleUnderTheFamicomsStage) {
  ApuState state = levels(0, 0, 0, 0, 0);
  constexpr ApuInputs kTerm{.audioRate = 48000, .expansion = -700, .console = Console::Famicom};
  std::vector<long> calls;
  std::vector<std::int16_t> samples;
  for (long call = 1; call <= 634; ++call) {
    if (const std::optional<std::int16_t> sample = apuDecimate(state, kTerm)) {
      calls.push_back(call);
      samples.push_back(*sample);
    }
  }
  ASSERT_EQ(samples.size(), 17u);
  EXPECT_EQ(calls[0], 38);
  EXPECT_EQ(samples[0], 0);
  EXPECT_EQ(calls[15], 597);
  EXPECT_EQ(samples[15], -350);
  EXPECT_EQ(samples[16], -758);
  EXPECT_EQ(state.filter.lowPass, 0);
}

// ---- FamicomFilter ----

// At power-on the high-pass holds the 8074 the DACs start at, so the stage answers 0
// while that level stands and neither field moves.
TEST(FamicomFilter, PowerOnHoldsTheLevelTheDacsStartAt) {
  ApuState state{};
  for (int cycle = 1; cycle <= 100; ++cycle) {
    ASSERT_EQ(apuFilter(state, 8074, Console::Famicom), 0) << "cycle " << cycle;
  }
  EXPECT_EQ(state.filter, ApuFilter{});
}

// From rest, one cycle at 16 384: the high-pass holds 16 384 times its step, 2.13 of a
// level, rounded to 2, and its answer is the stage's; the low-pass is not run.
TEST(FamicomFilter, OneCycleMovesTheHighPassAlone) {
  ApuState state = atRest();
  EXPECT_EQ(apuFilter(state, 16384, Console::Famicom), 16382);
  EXPECT_EQ(state.filter.highPass, 35700736);
  EXPECT_EQ(state.filter.lowPass, 0);
}

// A step of 16 384 from rest passes whole and is taken away with a time constant of 7699
// cycles: 16 384 / e after 7699 and 16 384 / e^2 after 15 398, each rounded level
// 16 384 (1 - e^(-n s')) with s' = 1.298 869 55 x 10^-4.
TEST(FamicomFilter, AStepPassesWholeAndIsTakenAwayOverFourMilliseconds) {
  ApuState state = atRest();
  EXPECT_EQ(held(state, 16384, 1, Console::Famicom), 16382) << "cycle 1";
  EXPECT_EQ(held(state, 16384, 1, Console::Famicom), 16380) << "cycle 2";
  EXPECT_EQ(held(state, 16384, 1, Console::Famicom), 16378) << "cycle 3";
  EXPECT_EQ(held(state, 16384, 17, Console::Famicom), 16341) << "cycle 20";
  EXPECT_EQ(held(state, 16384, 80, Console::Famicom), 16173) << "cycle 100";
  EXPECT_EQ(held(state, 16384, 7599, Console::Famicom), 6027) << "cycle 7699";
  EXPECT_EQ(held(state, 16384, 7699, Console::Famicom), 2217) << "cycle 15398";
}

// A level that stands is taken away whole: the rounded level reaches 16 384 near cycle
// 80 048, and the high-pass stops within 7699 units of the level it is given, the most
// a floored step of 2179 / 16 777 216 leaves.
TEST(FamicomFilter, AStandingLevelSettlesToZero) {
  ApuState state = atRest();
  EXPECT_EQ(held(state, 16384, 79000, Console::Famicom), 1) << "cycle 79000";
  EXPECT_EQ(held(state, 16384, 2000, Console::Famicom), 0) << "cycle 81000";
  for (long cycle = 81001; cycle <= 100000; ++cycle) {
    ASSERT_EQ(apuFilter(state, 16384, Console::Famicom), 0) << "cycle " << cycle;
  }
  EXPECT_GT(state.filter.highPass, 274869518336);
  EXPECT_LT(state.filter.highPass, 274877906944);
  EXPECT_EQ(state.filter.lowPass, 0);
  held(state, 16384, 50000, Console::Famicom);
  EXPECT_GE(state.filter.highPass, 274877899245);
  EXPECT_LE(state.filter.highPass, 274877906943);
  EXPECT_EQ(state.filter.lowPass, 0);
}

// The level falling back to 0 passes as the same step downward, and the high-pass,
// closing from above, reaches 0 itself.
TEST(FamicomFilter, AFallMirrorsARise) {
  ApuState state = atRest();
  ASSERT_EQ(held(state, 16384, 150000, Console::Famicom), 0);
  EXPECT_EQ(held(state, 0, 1, Console::Famicom), -16382) << "cycle 1";
  EXPECT_EQ(held(state, 0, 1, Console::Famicom), -16380) << "cycle 2";
  EXPECT_EQ(held(state, 0, 1, Console::Famicom), -16378) << "cycle 3";
  EXPECT_EQ(held(state, 0, 7696, Console::Famicom), -6027) << "cycle 7699";
  EXPECT_EQ(held(state, 0, 150000 - 7699, Console::Famicom), 0) << "cycle 150000";
  EXPECT_EQ(state.filter.highPass, 0);
}

// A cartridge's level can take the mixer's from one end of a sample's range to the other,
// a step of 65 535: the stage's answer is held at the range's ends until the high-pass
// has risen half the way, near cycle 5336.
TEST(FamicomFilter, TheAnswerIsHeldWithinASample) {
  ApuState rising = atRest();
  ASSERT_EQ(held(rising, -32768, 100000, Console::Famicom), 0);
  for (int cycle = 1; cycle <= 5000; ++cycle) {
    ASSERT_EQ(apuFilter(rising, 32767, Console::Famicom), 32767) << "cycle " << cycle;
  }

  ApuState falling = atRest();
  ASSERT_EQ(held(falling, 32767, 100000, Console::Famicom), 0);
  for (int cycle = 1; cycle <= 5000; ++cycle) {
    ASSERT_EQ(apuFilter(falling, -32768, Console::Famicom), -32768) << "cycle " << cycle;
  }
}

// The stage's capacitor stands outside the chip, so the reset line leaves it where it is.
TEST(FamicomFilter, ResetKeepsTheStage) {
  ApuState state = atRest();
  held(state, 18817, 20, Console::Famicom);
  EXPECT_EQ(highPassLevel(state.filter), 49);
  EXPECT_EQ(state.filter.lowPass, 0);
  const ApuFilter before = state.filter;
  apuReset(state);
  EXPECT_EQ(state.filter, before);
}

// ---- FamicomMachine ----

// The mixer's level is 8074 from the first cycle and the stage is settled on it at
// power-on, so a Famicom running a program that writes no register is silent, its board
// adding nothing.
TEST(FamicomMachine, AnIdleMachineIsSilentFromPowerOn) {
  const Bytes image = idleImage();
  Nes machine(famicom(image));
  machine.run(2 * kFrame);
  const Frames frames = machine.takeFrames();
  ASSERT_EQ(frames.size(), 1597u);
  for (std::size_t frame = 0; frame < frames.size(); ++frame) {
    ASSERT_EQ(frames[frame], 0) << "frame " << frame;
  }
  EXPECT_EQ(machine.state().apu.filter, ApuFilter{});
  EXPECT_EQ(boardAudioLevel(machine.state().board), 0);
}

// The DMC's write in cycle 12 is a step of 14 251 through the one high-pass, 0.32 periods
// into the first, and frame i holds the output at i − 15 periods from power-on: frames 0
// and 1 stand 15 periods ahead of it, within 3 of 0; frame 15 is S(−0.32) of it, within
// 2550 and 3050, and frames 16 and 17 S(0.68) and S(1.68), within 14 200 and 15 000 and
// 13 500 and 14 300. An NES queues frames whose edge its low-pass has rounded for the same
// program.
TEST(FamicomMachine, AStepPassesThroughTheOneFilter) {
  const Bytes image = levelImage();
  Nes machine(famicom(image));
  stepCycles(machine, 37);
  EXPECT_TRUE(machine.takeFrames().empty());
  stepCycles(machine, 663);
  const Frames frames = machine.takeFrames();
  ASSERT_EQ(frames.size(), 18u);
  EXPECT_GE(frames[0], -3);
  EXPECT_LE(frames[0], 3);
  EXPECT_GE(frames[1], -3);
  EXPECT_LE(frames[1], 3);
  EXPECT_EQ(frames[15], 2795);
  EXPECT_EQ(frames[16], 14601);
  EXPECT_EQ(frames[17], 13846);
}

// The stage is in the state value: 988 cycles after the step the high-pass holds 8074 and
// 1716 of the 14 251, and a Famicom restored from the snapshot makes the frames that
// follow it. The first two frames stand ahead of the step, within 3 of 0.
TEST(FamicomMachine, ASnapshotCarriesTheStage) {
  const Bytes image = levelImage();
  Nes machine(famicom(image));
  stepCycles(machine, 1000);
  const NesState snapshot = machine.state();
  EXPECT_EQ(snapshot.apu.filter.lowPass, 0);
  EXPECT_EQ(highPassLevel(snapshot.apu.filter), 9790);
  const Frames opening = machine.takeFrames();
  ASSERT_EQ(opening.size(), 26u);
  EXPECT_GE(opening[0], -3);
  EXPECT_LE(opening[0], 3);
  EXPECT_GE(opening[1], -3);
  EXPECT_LE(opening[1], 3);

  Nes restored(famicom(image));
  restored.restore(snapshot);
  stepCycles(machine, 5000);
  stepCycles(restored, 5000);
  const Frames following = machine.takeFrames();
  ASSERT_EQ(following.size(), 134u);
  EXPECT_EQ(restored.takeFrames(), following);
}

// The reset button leaves the Famicom's stage as it is, a fading step included.
TEST(FamicomMachine, ResetLeavesTheStageWhereItStands) {
  const Bytes image = levelImage();
  Nes machine(famicom(image));
  stepCycles(machine, 1000);
  const ApuFilter before = machine.state().apu.filter;
  EXPECT_NE(before, ApuFilter{});
  machine.reset();
  EXPECT_EQ(machine.state().apu.filter, before);
}

// A Famicom built with an audioRate of 0 has no output, and its stage stays as power-on
// set it whatever the program writes.
TEST(FamicomMachine, ARateOfZeroLeavesTheStageAsPowerOnSetIt) {
  const Bytes image = levelImage();
  NesConfig config = famicom(image);
  config.audioRate = 0;
  Nes machine(config);
  machine.run(kFrame);
  EXPECT_EQ(machine.state().apu.filter, ApuFilter{});
}

// The frames depend on the cycles run and not on how the runs are cut or when they are
// drained, on a Famicom as on an NES.
TEST(FamicomMachine, TwoMachinesRunDifferentlyAgree) {
  const Bytes image = levelImage();
  Nes a(famicom(image));
  Frames joined;
  std::vector<std::size_t> sizes;
  for (int picture = 0; picture < 3; ++picture) {
    a.run(kFrame);
    const Frames frames = a.takeFrames();
    sizes.push_back(frames.size());
    joined.insert(joined.end(), frames.begin(), frames.end());
  }
  EXPECT_EQ(sizes, (std::vector<std::size_t>{798, 799, 799}));
  ASSERT_EQ(joined.size(), 2396u);

  Nes b(famicom(image));
  stepCycles(b, 1000);
  b.run(3 * kFrame - 12000);
  EXPECT_EQ(b.takeFrames(), joined);
  EXPECT_EQ(b.state(), a.state());
}

}  // namespace
