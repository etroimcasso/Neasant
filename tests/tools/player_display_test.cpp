#include "neasant/nes/clock.h"
#include "player/display.h"
#include "player/run_options.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// The player's device-free layer. The display arithmetic: the console's rate as the exact
// ratio its clock makes, which displays a run is held to at and past one part in a
// hundred, the frames' deadlines on a held run against the machine's own deadline, the
// sample rate a held run tells its device, the pacing under each --vsync choice, the
// window's size at a scale, rates as thousandths and as text, and a run's length in
// master cycles. The command line: an image alone, every option read, --mute and
// --console among them, the six header overrides each read into its field with its edges
// and refusals, the console switch's two values and its refusal, the scale's two edges,
// the help, the built-in configuration and the user files' directory each answered as
// soon as it is asked for, the help naming every option, each refusal by its text and
// exit code, `--` ending the options, and the arguments read in order.
// A refusal prints the option list whole, then the program's name and what was wrong.
// Every figure is derived from the NTSC clock, 236 250 000 / 11 Hz over 357 368 master
// cycles a frame (clock.h), and the display rates named in each case.

namespace {

using neasant::Console;
using neasant::consoleClock;
using neasant::FrameDeadline;
using neasant::Mirroring;
using neasant::Region;
using neasant::player::consoleFrameRate;
using neasant::player::FramePace;
using neasant::player::FrameRate;
using neasant::player::helpText;
using neasant::player::isRate;
using neasant::player::kMaxMapper;
using neasant::player::kMaxRamBytes;
using neasant::player::kMaxScale;
using neasant::player::kMaxSeconds;
using neasant::player::locksTo;
using neasant::player::milliFps;
using neasant::player::pacedSampleRate;
using neasant::player::paceRun;
using neasant::player::Pacing;
using neasant::player::parseCommandLine;
using neasant::player::rateText;
using neasant::player::Refusal;
using neasant::player::Request;
using neasant::player::RunOptions;
using neasant::player::secondsToMasterCycles;
using neasant::player::usageText;
using neasant::player::Vsync;
using neasant::player::WindowSize;
using neasant::player::windowSize;

constexpr FrameRate kNtsc = consoleFrameRate(consoleClock(Region::Ntsc));
constexpr FrameRate kDisplay60 = {.numerator = 60u, .denominator = 1u};
constexpr FrameRate kDisplay5994 = {.numerator = 60000u, .denominator = 1001u};
constexpr FrameRate kDisplay595 = {.numerator = 119u, .denominator = 2u};
constexpr FrameRate kDisplay61 = {.numerator = 61u, .denominator = 1u};
constexpr FrameRate kDisplay50 = {.numerator = 50u, .denominator = 1u};
constexpr FrameRate kDisplay75 = {.numerator = 75u, .denominator = 1u};
constexpr FrameRate kDisplay100 = {.numerator = 100u, .denominator = 1u};
constexpr FrameRate kDisplay144 = {.numerator = 144u, .denominator = 1u};
constexpr FrameRate kNoRate = {};

// ---- the display -----------------------------------------------------------------------

TEST(PlayerDisplay, TheConsolesRateIsItsClockOverOneFrame) {
  // 236 250 000 / 11 Hz over 357 368 master cycles a frame: 236 250 000 / 3 931 048,
  // 60.0988 frames a second.
  EXPECT_EQ(kNtsc.numerator, 236250000u);
  EXPECT_EQ(kNtsc.denominator, 3931048u);
  EXPECT_TRUE(isRate(kNtsc));
  EXPECT_FALSE(isRate(kNoRate));
  EXPECT_FALSE(isRate(FrameRate{.numerator = 60u, .denominator = 0u}));
  EXPECT_FALSE(isRate(FrameRate{.numerator = 0u, .denominator = 1u}));
}

TEST(PlayerDisplay, ADisplayWithinOnePerCentOfTheConsoleIsLockedTo) {
  // 60 x 3 931 048 against 236 250 000: 387 120 apart, 38 712 000 under the hundredfold.
  EXPECT_TRUE(locksTo(kNtsc, kDisplay60));
  EXPECT_TRUE(locksTo(kNtsc, kDisplay5994)) << "59.94, 0.26 per cent under";
  EXPECT_TRUE(locksTo(kNtsc, kDisplay595)) << "59.5, 0.996 per cent under";
  EXPECT_TRUE(locksTo(kNtsc, kNtsc)) << "a display at the console's own rate";
  EXPECT_FALSE(locksTo(kNtsc, kDisplay61)) << "61, 1.5 per cent over";
  EXPECT_FALSE(locksTo(kNtsc, kDisplay50));
  EXPECT_FALSE(locksTo(kNtsc, kDisplay75));
  EXPECT_FALSE(locksTo(kNtsc, kDisplay100));
  EXPECT_FALSE(locksTo(kNtsc, kDisplay144));
  // A display nobody could read a rate from is never locked to, whichever way round.
  EXPECT_FALSE(locksTo(kNtsc, kNoRate));
  EXPECT_FALSE(locksTo(kNoRate, kDisplay60));
}

TEST(PlayerDisplay, TheLockedRateIsTheDisplaysOwn) {
  const Pacing pacing = paceRun(kNtsc, kDisplay60, Vsync::Auto);
  EXPECT_TRUE(pacing.locked);
  EXPECT_EQ(pacing.rate.numerator, 60u);
  EXPECT_EQ(pacing.rate.denominator, 1u);
  // A second of a 60.000 Hz display is sixty refreshes, so the first frame of a run held
  // to it is owed a sixtieth of a second in and not the console's own 16 639 356 ns.
  EXPECT_EQ(FramePace(pacing.rate).owedAt(1u), 16666666u);
  EXPECT_EQ(FrameDeadline(Region::Ntsc).owedAt(1u), 16639356u) << "the console's own";
  // And it stays the display's rate over a run: an hour of it is 216 000 refreshes.
  EXPECT_EQ(FramePace(pacing.rate).owedAt(216000u), 3600000000000u) << "an hour, exactly";
}

TEST(PlayerDisplay, TheConsolesOwnPaceIsTheMachinesDeadline) {
  // The console's rate through FramePace is the machine's FrameDeadline to the nanosecond:
  // 16 639 356 whole nanoseconds a frame and 145 000 000 / 236 250 000 of one left over.
  const FramePace pace(kNtsc);
  const FrameDeadline deadline(Region::Ntsc);
  EXPECT_EQ(pace.wholeNanos(), 16639356u);
  EXPECT_EQ(deadline.wholeNanos(), 16639356u);
  for (const std::uint64_t frames : {1u, 60u, 4693u, 100000u}) {
    EXPECT_EQ(pace.owedAt(frames), deadline.owedAt(frames)) << frames;
  }
  EXPECT_EQ(pace.owedAt(60u), 998361396u) << "sixty frames, 1.64 ms short of a second";
  EXPECT_EQ(pace.owedAt(4693u), 78088500588u);
}

TEST(PlayerDisplay, TheSampleRateFollowsTheLockedRate) {
  // 48 000 x 60.000 / 60.0988: the machine makes 48 000 samples a second of its own time,
  // and a second of its own time takes 60.0988 / 60.000 seconds of the display's, so the
  // device is told the stream arrives that much slower: 47 921.35, rounded to 47 921.
  EXPECT_EQ(pacedSampleRate(48000u, kNtsc, kDisplay60), 47921u);
  EXPECT_EQ(pacedSampleRate(48000u, kNtsc, kDisplay5994), 47873u) << "59.94: 47 873.2";
  EXPECT_EQ(pacedSampleRate(48000u, kNtsc, kDisplay595), 47522u) << "59.5: 47 521.8";
  // 44 100 is told as 44 027.74, rounded up to 44 028.
  EXPECT_EQ(pacedSampleRate(44100u, kNtsc, kDisplay60), 44028u);
  // A display faster than the console is the same arithmetic the other way: 48 720.08.
  EXPECT_EQ(pacedSampleRate(48000u, kNtsc, kDisplay61), 48720u);
  // A run held to the console's own rate, or to no rate, takes the rate the machine makes.
  EXPECT_EQ(pacedSampleRate(48000u, kNtsc, kNtsc), 48000u);
  EXPECT_EQ(pacedSampleRate(48000u, kNtsc, kNoRate), 48000u);
  EXPECT_EQ(pacedSampleRate(0u, kNtsc, kDisplay60), 0u) << "a machine making no samples";
}

TEST(PlayerDisplay, AnUnlockableDisplayKeepsTheConsolesRate) {
  const Pacing pacing = paceRun(kNtsc, kDisplay100, Vsync::Auto);
  EXPECT_FALSE(pacing.locked);
  EXPECT_EQ(pacing.rate.numerator, kNtsc.numerator);
  EXPECT_EQ(pacing.rate.denominator, kNtsc.denominator);
  EXPECT_EQ(FramePace(pacing.rate).owedAt(1u), FrameDeadline(Region::Ntsc).owedAt(1u));
  EXPECT_EQ(pacedSampleRate(48000u, kNtsc, pacing.rate), 48000u) << "and the sound is unchanged";
  // A display that could not be read leaves the run on the console's rate as well, even
  // when the run asks to be held.
  EXPECT_FALSE(paceRun(kNtsc, kNoRate, Vsync::Auto).locked);
  EXPECT_FALSE(paceRun(kNtsc, kNoRate, Vsync::On).locked);
  // The choice names the arrangement rather than asking for one: a display the band
  // refuses is held to when the run asks for it, and one the band takes is not when the
  // run asks it not to be.
  EXPECT_TRUE(paceRun(kNtsc, kDisplay144, Vsync::On).locked);
  EXPECT_EQ(paceRun(kNtsc, kDisplay144, Vsync::On).rate.numerator, 144u);
  EXPECT_FALSE(paceRun(kNtsc, kDisplay60, Vsync::Off).locked);
  EXPECT_EQ(paceRun(kNtsc, kDisplay60, Vsync::Off).rate.numerator, kNtsc.numerator);
}

TEST(PlayerDisplay, TheWindowIsThePicturesDotsTimesTheScale) {
  EXPECT_EQ(windowSize(256u, 240u, 3u), (WindowSize{.width = 768u, .height = 720u}));
  EXPECT_EQ(windowSize(256u, 240u, 1u), (WindowSize{.width = 256u, .height = 240u}));
  // The largest scale the parser accepts fills an int's width.
  EXPECT_EQ(windowSize(256u, 240u, kMaxScale), (WindowSize{.width = 2147483392u, .height = 2013265680u}));
  // The factor is the scale in both axes, odd or even, so a nearest-neighbour present
  // lands each dot on a whole block of pixels.
  for (const unsigned scale : {2u, 3u, 4u, 5u, 6u}) {
    const WindowSize window = windowSize(256u, 240u, scale);
    EXPECT_EQ(window.width, 256u * scale) << "scale " << scale;
    EXPECT_EQ(window.height, 240u * scale) << "scale " << scale;
  }
}

TEST(PlayerDisplay, ARateReadsInThousandths) {
  EXPECT_EQ(milliFps(kNtsc), 60098u) << "60.09848 rounded to the thousandth";
  EXPECT_EQ(milliFps(kDisplay60), 60000u);
  EXPECT_EQ(milliFps(kDisplay5994), 59940u);
  EXPECT_EQ(milliFps(kDisplay595), 59500u);
  EXPECT_EQ(milliFps(kNoRate), 0u);
  // A measured rate: frames in nanoseconds, the fraction dropped.
  EXPECT_EQ(milliFps(16639356u, 1u), 60098u) << "one console frame";
  EXPECT_EQ(milliFps(1000000000u, 60u), 60000u);
  EXPECT_EQ(milliFps(3600000000000u, 216000u), 60000u) << "an hour of a held run";
  EXPECT_EQ(milliFps(0u, 5u), 0u) << "no time";
  EXPECT_EQ(rateText(60098u), "60.098");
  EXPECT_EQ(rateText(60000u), "60.000");
  EXPECT_EQ(rateText(7u), "0.007");
  EXPECT_EQ(rateText(0u), "0.000");
}

TEST(PlayerDisplay, SecondsBecomeMasterCyclesRoundedUp) {
  const auto clock = consoleClock(Region::Ntsc);
  EXPECT_EQ(secondsToMasterCycles(0u, clock), 0u);
  EXPECT_EQ(secondsToMasterCycles(1u, clock), 21477273u) << "21 477 272.7 rounded up";
  EXPECT_EQ(secondsToMasterCycles(10u, clock), 214772728u) << "214 772 727.3 rounded up";
  EXPECT_EQ(secondsToMasterCycles(11u, clock), 236250000u) << "eleven seconds divide exactly";
  // The parser's bound is the last count that does not wrap.
  EXPECT_EQ(secondsToMasterCycles(kMaxSeconds, clock), 1676976733959545455u) << "(78 081 456 396 x 236 250 000 + 10) / 11";
  EXPECT_GT(secondsToMasterCycles(kMaxSeconds, clock), secondsToMasterCycles(kMaxSeconds - 1u, clock));
}

// ---- the command line ------------------------------------------------------------------

constexpr std::string_view kProgram = "nes_player";

std::variant<RunOptions, Request, Refusal> parse(const std::vector<const char*>& arguments) {
  const std::vector<std::string> list(arguments.begin(), arguments.end());
  return parseCommandLine(list, kProgram);
}

// The options a command line parsed to; a refusal or a request fails the case.
RunOptions optionsOf(const std::vector<const char*>& arguments) {
  const auto parsed = parse(arguments);
  const RunOptions* options = std::get_if<RunOptions>(&parsed);
  EXPECT_NE(options, nullptr);
  return options != nullptr ? *options : RunOptions{};
}

// The refusal a command line parsed to; options or a request fail the case.
Refusal refusalOf(const std::vector<const char*>& arguments) {
  const auto parsed = parse(arguments);
  const Refusal* refusal = std::get_if<Refusal>(&parsed);
  EXPECT_NE(refusal, nullptr);
  return refusal != nullptr ? *refusal : Refusal{};
}

// What the tool prints for a refusal: the option list, then the program's name and why.
std::string refusalText(std::string_view why) {
  return helpText(kProgram) + "\nnes_player: " + std::string(why) + "\n";
}

TEST(PlayerCommandLine, AnImageAloneRunsWithTheDefaults) {
  const RunOptions options = optionsOf({"game.nes"});
  EXPECT_EQ(options.image, "game.nes");
  EXPECT_EQ(options.palettePath, "");
  EXPECT_EQ(options.configPath, "");
  EXPECT_EQ(options.vsync, Vsync::Auto);
  EXPECT_EQ(options.seconds, 0u);
  EXPECT_EQ(options.scale, 3u);
  EXPECT_FALSE(options.quiet);
  EXPECT_FALSE(options.mute);
  EXPECT_FALSE(options.mapper.has_value());
  EXPECT_FALSE(options.submapper.has_value());
  EXPECT_FALSE(options.prgRamBytes.has_value());
  EXPECT_FALSE(options.chrRamBytes.has_value());
  EXPECT_FALSE(options.mirroring.has_value());
  EXPECT_FALSE(options.battery.has_value());
  EXPECT_EQ(options.console, Console::Nes);
}

TEST(PlayerCommandLine, EveryOptionIsRead) {
  const RunOptions options = optionsOf({"--scale", "4", "--palette", "own.pal", "--config", "own.nespad", "--vsync",
                                       "off", "--seconds", "10", "--mute", "--quiet", "--mapper", "118",
                                       "--submapper", "1", "--prg-ram", "1024", "--chr-ram", "0",
                                       "--mirroring", "4", "--battery", "on", "--console", "famicom",
                                       "game.nes"});
  EXPECT_EQ(options.image, "game.nes");
  EXPECT_EQ(options.palettePath, "own.pal");
  EXPECT_EQ(options.configPath, "own.nespad");
  EXPECT_EQ(options.vsync, Vsync::Off);
  EXPECT_EQ(options.seconds, 10u);
  EXPECT_EQ(options.scale, 4u);
  EXPECT_TRUE(options.quiet);
  EXPECT_TRUE(options.mute);
  EXPECT_EQ(options.mapper, std::uint16_t{118});
  EXPECT_EQ(options.submapper, std::uint8_t{1});
  EXPECT_EQ(options.prgRamBytes, std::size_t{1024});
  EXPECT_EQ(options.chrRamBytes, std::size_t{0});
  EXPECT_EQ(options.mirroring, Mirroring::FourScreen);
  EXPECT_EQ(options.battery, true);
  EXPECT_EQ(options.console, Console::Famicom);
  EXPECT_EQ(optionsOf({"game.nes", "--vsync", "on"}).vsync, Vsync::On);
  EXPECT_EQ(optionsOf({"game.nes", "--vsync", "auto"}).vsync, Vsync::Auto);
  // The image may come anywhere among the options.
  EXPECT_EQ(optionsOf({"--scale", "2", "game.nes", "--quiet"}).image, "game.nes");
}

TEST(PlayerCommandLine, TheScaleHasTwoEdges) {
  EXPECT_EQ(optionsOf({"game.nes", "--scale", "0"}).scale, 1u) << "0 reads as 1";
  EXPECT_EQ(optionsOf({"game.nes", "--scale", "1"}).scale, 1u);
  EXPECT_EQ(optionsOf({"game.nes", "--scale", "8388607"}).scale, kMaxScale);
  EXPECT_EQ(optionsOf({"game.nes", "--seconds", "78081456396"}).seconds, kMaxSeconds);
}

TEST(PlayerCommandLine, APrintRequestIsAnsweredAsSoonAsItIsRead) {
  // The help, the built-in configuration and the user files' directory: each is answered
  // where it is read, whatever follows it, and the first on the line is the one answered.
  struct Case {
    std::vector<const char*> arguments;
    Request request;
  };
  const Case cases[] = {
      {{"--help"}, Request::PrintHelp},
      {{"-h"}, Request::PrintHelp},
      {{"game.nes", "--help"}, Request::PrintHelp},
      {{"--help", "--bogus"}, Request::PrintHelp},
      {{"--scale", "4", "-h", "--scale", "x"}, Request::PrintHelp},
      {{"--help", "--default-config"}, Request::PrintHelp},
      {{"--default-config"}, Request::PrintDefaultConfig},
      {{"game.nes", "--default-config"}, Request::PrintDefaultConfig},
      {{"--default-config", "--bogus"}, Request::PrintDefaultConfig},
      {{"--default-config", "--help"}, Request::PrintDefaultConfig},
      {{"--user-files"}, Request::PrintUserFiles},
      {{"game.nes", "--user-files"}, Request::PrintUserFiles},
      {{"--user-files", "--bogus"}, Request::PrintUserFiles},
      {{"--user-files", "--help"}, Request::PrintUserFiles},
      {{"--help", "--user-files"}, Request::PrintHelp},
  };
  for (const Case& c : cases) {
    const auto parsed = parse(c.arguments);
    const Request* request = std::get_if<Request>(&parsed);
    ASSERT_NE(request, nullptr) << c.arguments[0];
    EXPECT_EQ(*request, c.request) << c.arguments[0];
  }
}

TEST(PlayerCommandLine, TheHelpNamesEveryOption) {
  const std::string help = helpText(kProgram);
  EXPECT_EQ(usageText(kProgram), "usage: nes_player <image> [options]\n");
  EXPECT_EQ(help.rfind(usageText(kProgram), 0u), 0u) << "the help opens with the usage line";
  for (const std::string_view option :
       {"--scale N", "--palette <file>", "--config <file>", "--vsync on|off|auto", "--seconds N", "--mute", "--quiet",
        "--default-config", "--user-files", "-h, --help", "\n  --  ", "(default 3)", "(default auto)",
        "--mapper N", "--submapper N", "--prg-ram BYTES", "--chr-ram BYTES", "--mirroring h|v|a|b|4",
        "--battery on|off", "--console nes|famicom", "(default nes)"}) {
    EXPECT_NE(help.find(option), std::string::npos) << option;
  }
}

TEST(PlayerCommandLine, ARefusalSaysWhyThenTheUsageAndNamesHelp) {
  struct Case {
    std::vector<const char*> arguments;
    std::string_view why;
  };
  const Case cases[] = {
      {{}, "no image: give the cartridge to play"},
      {{"--quiet"}, "no image: give the cartridge to play"},
      {{"--bogus", "game.nes"}, "`--bogus` is not an option"},
      {{"-x"}, "`-x` is not an option"},
      {{"a.nes", "b.nes"}, "`b.nes` is a second image after `a.nes`; give one, and put a path with spaces in quotes"},
      {{"game.nes", "--scale"}, "--scale needs a value"},
      {{"game.nes", "--palette"}, "--palette needs a value"},
      {{"game.nes", "--config"}, "--config needs a value"},
      {{"game.nes", "--vsync"}, "--vsync needs a value"},
      {{"game.nes", "--seconds"}, "--seconds needs a value"},
      {{"game.nes", "--scale", "x"}, "--scale needs a whole number from 0 to 8388607"},
      {{"game.nes", "--scale", "-1"}, "--scale needs a whole number from 0 to 8388607"},
      {{"game.nes", "--scale", " 3"}, "--scale needs a whole number from 0 to 8388607"},
      {{"game.nes", "--scale", "8388608"}, "--scale needs a whole number from 0 to 8388607"},
      {{"game.nes", "--seconds", "x"}, "--seconds needs a whole number up to 78081456396"},
      {{"game.nes", "--seconds", "78081456397"}, "--seconds needs a whole number up to 78081456396"},
      {{"game.nes", "--vsync", "maybe"}, "--vsync is on, off or auto, not `maybe`"},
      {{"game.nes", "--scale", "2", "--scale", "3"}, "--scale is given twice"},
      {{"game.nes", "--palette", "a.pal", "--palette", "b.pal"}, "--palette is given twice"},
      {{"game.nes", "--config", "a.nespad", "--config", "b.nespad"}, "--config is given twice"},
      {{"game.nes", "--vsync", "on", "--vsync", "off"}, "--vsync is given twice"},
      {{"game.nes", "--seconds", "1", "--seconds", "2"}, "--seconds is given twice"},
      {{"game.nes", "--quiet", "--quiet"}, "--quiet is given twice"},
      {{"game.nes", "--mute", "--mute"}, "--mute is given twice"},
      {{"game.nes", "--mapper"}, "--mapper needs a value"},
      {{"game.nes", "--submapper"}, "--submapper needs a value"},
      {{"game.nes", "--prg-ram"}, "--prg-ram needs a value"},
      {{"game.nes", "--chr-ram"}, "--chr-ram needs a value"},
      {{"game.nes", "--mirroring"}, "--mirroring needs a value"},
      {{"game.nes", "--battery"}, "--battery needs a value"},
      {{"game.nes", "--console"}, "--console needs a value"},
      {{"game.nes", "--mapper", "1", "--mapper", "2"}, "--mapper is given twice"},
      {{"game.nes", "--submapper", "1", "--submapper", "2"}, "--submapper is given twice"},
      {{"game.nes", "--prg-ram", "0", "--prg-ram", "8192"}, "--prg-ram is given twice"},
      {{"game.nes", "--chr-ram", "0", "--chr-ram", "8192"}, "--chr-ram is given twice"},
      {{"game.nes", "--mirroring", "h", "--mirroring", "v"}, "--mirroring is given twice"},
      {{"game.nes", "--battery", "on", "--battery", "off"}, "--battery is given twice"},
      {{"game.nes", "--console", "nes", "--console", "famicom"}, "--console is given twice"},
  };
  for (const Case& c : cases) {
    const Refusal refusal = refusalOf(c.arguments);
    EXPECT_EQ(refusal.text, refusalText(c.why)) << c.why;
    EXPECT_EQ(refusal.code, 2) << c.why;
  }
}

TEST(PlayerCommandLine, ADoubleDashEndsTheOptions) {
  EXPECT_EQ(optionsOf({"--", "--weird.nes"}).image, "--weird.nes");
  const RunOptions options = optionsOf({"--scale", "2", "--", "-h"});
  EXPECT_EQ(options.image, "-h");
  EXPECT_EQ(options.scale, 2u);
  EXPECT_EQ(refusalOf({"--", "a.nes", "b.nes"}).text, refusalText("`b.nes` is a second image after `a.nes`; give one, and put a path with spaces in quotes"));
  EXPECT_EQ(refusalOf({"--"}).text, refusalText("no image: give the cartridge to play"));
}

TEST(PlayerCommandLine, TheArgumentsAreReadInOrder) {
  // The first argument that settles the parse wins: a refusal before the help, the help
  // before a refusal, the first of two faults.
  EXPECT_EQ(refusalOf({"--scale", "x", "--help"}).text,
            refusalText("--scale needs a whole number from 0 to 8388607"));
  EXPECT_TRUE(std::holds_alternative<Request>(parse({"--help", "--scale", "x"})));
  EXPECT_EQ(refusalOf({"--bogus", "a.nes", "b.nes"}).text, refusalText("`--bogus` is not an option"));
  EXPECT_EQ(refusalOf({"game.nes", "--scale", "2", "--scale"}).text, refusalText("--scale is given twice"));
}

TEST(PlayerCommandLine, TheMapperSwitchReadsATwelveBitNumber) {
  EXPECT_EQ(optionsOf({"game.nes", "--mapper", "0"}).mapper, std::uint16_t{0});
  EXPECT_EQ(optionsOf({"game.nes", "--mapper", "4"}).mapper, std::uint16_t{4});
  EXPECT_EQ(optionsOf({"game.nes", "--mapper", "4095"}).mapper, kMaxMapper);
  for (const char* value : {"x", "-1", " 4", "4096"}) {
    EXPECT_EQ(refusalOf({"game.nes", "--mapper", value}).text,
              refusalText("--mapper needs a whole number from 0 to 4095"))
        << value;
  }
}

TEST(PlayerCommandLine, TheSubmapperSwitchReadsANibble) {
  EXPECT_EQ(optionsOf({"game.nes", "--submapper", "0"}).submapper, std::uint8_t{0});
  EXPECT_EQ(optionsOf({"game.nes", "--submapper", "1"}).submapper, std::uint8_t{1});
  EXPECT_EQ(optionsOf({"game.nes", "--submapper", "15"}).submapper, std::uint8_t{15});
  for (const char* value : {"16", "x"}) {
    EXPECT_EQ(refusalOf({"game.nes", "--submapper", value}).text,
              refusalText("--submapper needs a whole number from 0 to 15"))
        << value;
  }
}

TEST(PlayerCommandLine, ThePrgRamSwitchReadsBytes) {
  EXPECT_EQ(optionsOf({"game.nes", "--prg-ram", "0"}).prgRamBytes, std::size_t{0});
  EXPECT_EQ(optionsOf({"game.nes", "--prg-ram", "1024"}).prgRamBytes, std::size_t{1024});
  EXPECT_EQ(optionsOf({"game.nes", "--prg-ram", "8192"}).prgRamBytes, std::size_t{8192});
  EXPECT_EQ(optionsOf({"game.nes", "--prg-ram", "4194304"}).prgRamBytes, kMaxRamBytes);
  for (const char* value : {"x", "8k", "4194305"}) {
    EXPECT_EQ(refusalOf({"game.nes", "--prg-ram", value}).text,
              refusalText("--prg-ram needs a whole number of bytes up to 4194304"))
        << value;
  }
}

TEST(PlayerCommandLine, TheChrRamSwitchReadsBytes) {
  EXPECT_EQ(optionsOf({"game.nes", "--chr-ram", "0"}).chrRamBytes, std::size_t{0});
  EXPECT_EQ(optionsOf({"game.nes", "--chr-ram", "1024"}).chrRamBytes, std::size_t{1024});
  EXPECT_EQ(optionsOf({"game.nes", "--chr-ram", "8192"}).chrRamBytes, std::size_t{8192});
  EXPECT_EQ(optionsOf({"game.nes", "--chr-ram", "4194304"}).chrRamBytes, kMaxRamBytes);
  for (const char* value : {"x", "8k", "4194305"}) {
    EXPECT_EQ(refusalOf({"game.nes", "--chr-ram", value}).text,
              refusalText("--chr-ram needs a whole number of bytes up to 4194304"))
        << value;
  }
}

TEST(PlayerCommandLine, TheMirroringSwitchNamesTheFiveArrangements) {
  EXPECT_EQ(optionsOf({"game.nes", "--mirroring", "h"}).mirroring, Mirroring::Horizontal);
  EXPECT_EQ(optionsOf({"game.nes", "--mirroring", "v"}).mirroring, Mirroring::Vertical);
  EXPECT_EQ(optionsOf({"game.nes", "--mirroring", "a"}).mirroring, Mirroring::SingleScreenLower);
  EXPECT_EQ(optionsOf({"game.nes", "--mirroring", "b"}).mirroring, Mirroring::SingleScreenUpper);
  EXPECT_EQ(optionsOf({"game.nes", "--mirroring", "4"}).mirroring, Mirroring::FourScreen);
  for (const char* value : {"H", "horizontal", "o", "2"}) {
    EXPECT_EQ(refusalOf({"game.nes", "--mirroring", value}).text,
              refusalText("--mirroring is h, v, a, b or 4, not `" + std::string(value) + "`"))
        << value;
  }
}

TEST(PlayerCommandLine, TheBatterySwitchIsOnOrOff) {
  EXPECT_EQ(optionsOf({"game.nes", "--battery", "on"}).battery, true);
  EXPECT_EQ(optionsOf({"game.nes", "--battery", "off"}).battery, false);
  for (const char* value : {"yes", "On"}) {
    EXPECT_EQ(refusalOf({"game.nes", "--battery", value}).text,
              refusalText("--battery is on or off, not `" + std::string(value) + "`"))
        << value;
  }
}

TEST(PlayerCommandLine, TheConsoleSwitchIsNesOrFamicom) {
  EXPECT_EQ(optionsOf({"game.nes", "--console", "nes"}).console, Console::Nes);
  EXPECT_EQ(optionsOf({"game.nes", "--console", "famicom"}).console, Console::Famicom);
  for (const char* value : {"NES", "Famicom", "fc"}) {
    EXPECT_EQ(refusalOf({"game.nes", "--console", value}).text,
              refusalText("--console is nes or famicom, not `" + std::string(value) + "`"))
        << value;
  }
}

}  // namespace
