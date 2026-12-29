#include "authored_image.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "player/display.h"
#include "player/sound.h"
#include "player/user_files.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

// The player's files and sound. PlayerFiles: the store rooted at a directory of the case's
// own, a name refused where it could leave the store, a write made whole through a sibling
// and read back, the save named for the image's file name alone, the mapping taken in its
// order. PlayerSave: the cartridge's save through the machine on an authored battery
// cartridge, a kept file loaded before the first instruction and not written back, a file
// of another size left alone, a frame's report held and written at the flush after it,
// the latest of several reports written once, the same bytes not written again, a disk
// that refuses kept and not thrown, the close's last write. PlayerSound: the most frames a step yields and the queue's bound, against
// the machine's own drains. Every figure is derived from the NTSC clock, 236 250 000 / 11
// Hz over 357 368 master cycles a frame (clock.h), and the machine's own comments (nes.h).

namespace {

using neasant::consoleClock;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::placeProgram;
using neasant::player::CartridgeSave;
using neasant::player::chooseConfigPath;
using neasant::player::consoleFrameRate;
using neasant::player::FrameRate;
using neasant::player::kDefaultPadConfigName;
using neasant::player::kFrameBytes;
using neasant::player::kMasterCyclesPerMachineCycle;
using neasant::player::kQueueBoundParts;
using neasant::player::kSaveExtension;
using neasant::player::kSavesDir;
using neasant::player::mostFramesIn;
using neasant::player::pacedSampleRate;
using neasant::player::queueBoundBytes;
using neasant::player::UserFiles;

namespace fs = std::filesystem;

// One NTSC frame in master cycles, 341 x 262 dots x 4 (clock.h).
constexpr std::uint64_t kFrame = 357368u;
// The save an iNES header with byte 8 at 0 and the battery bit declares: the 8 KB of PRG
// RAM the header rule infers (cartridge.h), which the battery makes the save
// (Nes::saveDataSize, nes.h).
constexpr std::size_t kSaveBytes = 8192u;

// LDA #vv; STA $6000; JMP $8005: one store into the save, then a loop on the jump.
[[nodiscard]] std::vector<std::uint8_t> storesOnce(std::uint8_t value) {
  return {0xA9, value, 0x8D, 0x00, 0x60, 0x4C, 0x05, 0x80};
}

// INC $6000; JMP $8000: the save's first byte counting for as long as the machine runs.
const std::vector<std::uint8_t> kCounts = {0xEE, 0x00, 0x60, 0x4C, 0x00, 0x80};

// A 16 KB NROM image with 8 KB of CHR ROM and the battery bit, `program` at $8000 and
// every vector pointing there.
[[nodiscard]] std::vector<std::uint8_t> imageWith(const std::vector<std::uint8_t>& program) {
  std::vector<std::uint8_t> image = authoredImage(inesHeader({.battery = true}), 16384, 8192);
  placeProgram(image, 0, program);
  return image;
}

[[nodiscard]] std::vector<std::uint8_t> bytesOf(std::size_t count, std::uint8_t value) {
  return std::vector<std::uint8_t>(count, value);
}

[[nodiscard]] std::ptrdiff_t entriesIn(const fs::path& directory) {
  return std::distance(fs::directory_iterator(directory), fs::directory_iterator{});
}

// A store rooted at a directory named for the case, removed before and after it. The name
// carries the case because the suite's cases run in processes of their own, and a shared
// directory would be one case deleting another's files.
class PlayerFiles : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() /
           (std::string("neasant-player-files-") +
            ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::error_code ignored;
    fs::remove_all(dir_, ignored);
  }
  void TearDown() override {
    std::error_code ignored;
    fs::remove_all(dir_, ignored);
  }
  [[nodiscard]] UserFiles store() const { return UserFiles(dir_); }

  fs::path dir_;
};

class PlayerSave : public PlayerFiles {};

// ---- the store -------------------------------------------------------------------------

TEST_F(PlayerFiles, TheRootIsTheDirectoryHandedInAndNothingIsMade) {
  const UserFiles files = store();
  EXPECT_EQ(files.root(), dir_);
  EXPECT_FALSE(fs::exists(dir_)) << "a store is made by its first write, not by itself";
}

TEST_F(PlayerFiles, ANameIsAPathUnderTheRoot) {
  const UserFiles files = store();
  EXPECT_EQ(files.pathFor("saves/game.sav"), dir_ / "saves" / "game.sav");
  EXPECT_EQ(files.pathFor(kDefaultPadConfigName), dir_ / "config" / "input" / "default.nespad");
  EXPECT_EQ(files.saves(), dir_ / "saves");
  EXPECT_EQ(files.configInput(), dir_ / "config" / "input");
  EXPECT_EQ(std::string(kSavesDir), "saves");
  EXPECT_EQ(std::string(kSaveExtension), ".sav");
  EXPECT_FALSE(fs::exists(dir_)) << "naming a file touches no disk";
}

TEST_F(PlayerFiles, ANameThatCouldLeaveTheStoreIsRefusedNamingWhy) {
  const UserFiles files = store();
  struct Refused {
    std::string name;
    std::string why;
  };
  const Refused refused[] = {
      {"", "it names nothing"},
      {"/etc/x", "it begins at a root"},
      {"\\x", "it begins at a root"},
      {"saves\\x.sav", "a separator here is /"},
      {"c:x", "it carries a drive"},
      {"../x.sav", "it climbs out of the store"},
      {"saves/../../x.sav", "it climbs out of the store"},
  };
  for (const Refused& each : refused) {
    try {
      (void)files.pathFor(each.name);
      ADD_FAILURE() << "\"" << each.name << "\" was not refused";
    } catch (const std::invalid_argument& error) {
      EXPECT_EQ(std::string(error.what()),
                "a file kept here cannot be named \"" + each.name + "\": " + each.why);
    }
  }
  // A `.` component stays inside the store.
  EXPECT_NO_THROW((void)files.pathFor("saves/./x.sav"));
}

TEST_F(PlayerFiles, AWriteMakesTheDirectoriesAndIsReadBackWhole) {
  const UserFiles files = store();
  files.write("saves/a.sav", std::vector<std::uint8_t>{1, 2, 3});
  EXPECT_TRUE(fs::is_directory(dir_ / "saves"));
  EXPECT_EQ(files.read("saves/a.sav"), (std::vector<std::uint8_t>{1, 2, 3}));
  EXPECT_TRUE(files.exists("saves/a.sav"));
}

TEST_F(PlayerFiles, AWriteLeavesNoSiblingAndReplacesWhole) {
  const UserFiles files = store();
  files.write("saves/a.sav", std::vector<std::uint8_t>{1, 2, 3});
  EXPECT_EQ(entriesIn(dir_ / "saves"), 1) << "the sibling was renamed into place";
  // Three bytes then one: the second write replaces the file whole, not its first byte.
  files.write("saves/a.sav", std::vector<std::uint8_t>{9});
  EXPECT_EQ(files.read("saves/a.sav"), (std::vector<std::uint8_t>{9}));
  EXPECT_EQ(entriesIn(dir_ / "saves"), 1);
}

TEST_F(PlayerFiles, AWriteThatCannotBeStagedLeavesTheKeptFileAlone) {
  const UserFiles files = store();
  files.write("saves/a.sav", std::vector<std::uint8_t>{1, 2, 3});
  // A directory where the sibling would go: the sibling cannot be opened for writing.
  fs::create_directories(files.pathFor("saves/a.sav.writing/held"));
  EXPECT_THROW(files.write("saves/a.sav", std::vector<std::uint8_t>{9, 9, 9, 9}), std::runtime_error);
  EXPECT_EQ(files.read("saves/a.sav"), (std::vector<std::uint8_t>{1, 2, 3}));
}

TEST_F(PlayerFiles, ReadExistsAndRemoveAnswerForAMissingFile) {
  const UserFiles files = store();
  EXPECT_FALSE(files.read("saves/absent.sav").has_value());
  EXPECT_FALSE(files.exists("saves/absent.sav"));
  EXPECT_FALSE(files.remove("saves/absent.sav"));
  files.write("saves/absent.sav", std::vector<std::uint8_t>{7});
  EXPECT_TRUE(files.remove("saves/absent.sav"));
  EXPECT_FALSE(files.exists("saves/absent.sav"));
  EXPECT_FALSE(files.remove("saves/absent.sav")) << "nothing left to remove";
}

TEST_F(PlayerFiles, TheSaveIsNamedForTheImagesFileNameAlone) {
  EXPECT_EQ(UserFiles::saveNameFor("game.nes"), "saves/game.sav");
  EXPECT_EQ(UserFiles::saveNameFor("/somewhere/else/Super Mario Bros. (World).nes"),
            "saves/Super Mario Bros. (World).sav");
  EXPECT_EQ(UserFiles::saveNameFor("game"), "saves/game.sav") << "an image with no extension";
  EXPECT_EQ(UserFiles::saveNameFor("game.tar.nes"), "saves/game.tar.sav") << "the last one only";
  // The directory is dropped before the name is made, so an image reached by climbing
  // keeps its save in the save directory like any other.
  const std::string climbed = UserFiles::saveNameFor("../../x.nes");
  EXPECT_EQ(climbed, "saves/x.sav");
  EXPECT_EQ(store().pathFor(climbed), dir_ / "saves" / "x.sav");
}

TEST_F(PlayerFiles, TheConfigIsTheFlagThenTheStoresOwnThenTheBuiltIn) {
  const UserFiles files = store();
  EXPECT_EQ(chooseConfigPath("", &files), "") << "an empty store: the built-in text";
  files.write(kDefaultPadConfigName, std::vector<std::uint8_t>{'#', '\n'});
  EXPECT_EQ(chooseConfigPath("", &files), files.pathFor(kDefaultPadConfigName).string());
  EXPECT_EQ(chooseConfigPath("own.nespad", &files), "own.nespad") << "the flag before the store";
  EXPECT_EQ(chooseConfigPath("", nullptr), "") << "no store: the built-in text";
  EXPECT_EQ(chooseConfigPath("own.nespad", nullptr), "own.nespad");
  // A directory at the name is not a mapping.
  ASSERT_TRUE(files.remove(kDefaultPadConfigName));
  fs::create_directories(files.pathFor(kDefaultPadConfigName));
  EXPECT_EQ(chooseConfigPath("", &files), "");
}

// ---- the save through the machine ------------------------------------------------------

TEST_F(PlayerSave, AFreshStoreHasNoSaveAndNothingIsMadeLooking) {
  Nes m(NesConfig{.rom = imageWith(storesOnce(0x33))});
  EXPECT_EQ(m.saveDataSize(), kSaveBytes);
  CartridgeSave save(store(), UserFiles::saveNameFor("game.nes"));
  NesState state = m.state();
  std::size_t found = 99;
  std::size_t kept = 99;
  EXPECT_EQ(save.loadInto(state.prgRam, found, kept), CartridgeSave::Load::NoFile);
  EXPECT_EQ(found, 0u);
  EXPECT_EQ(kept, kSaveBytes);
  EXPECT_TRUE(std::all_of(state.prgRam.begin(), state.prgRam.end(), [](std::uint8_t b) { return b == 0; }))
      << "the power-on seed, all $00 (NesConfig::ramSeed)";
  EXPECT_FALSE(fs::exists(store().saves()));
  EXPECT_FALSE(fs::exists(dir_));
}

TEST_F(PlayerSave, AKeptSaveGoesIntoTheMachineBeforeItsFirstInstruction) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  std::vector<std::uint8_t> kept = bytesOf(kSaveBytes, 0x11);
  kept[7] = 0x42;
  files.write(name, kept);
  const fs::file_time_type writtenAt = fs::last_write_time(files.pathFor(name));

  // The program stores $11 at $6000, the byte the file already holds there.
  Nes m(NesConfig{.rom = imageWith(storesOnce(0x11))});
  CartridgeSave save(files, name);
  NesState state = m.state();
  std::size_t found = 0;
  std::size_t size = 0;
  ASSERT_EQ(save.loadInto(state.prgRam, found, size), CartridgeSave::Load::Loaded);
  EXPECT_EQ(found, kSaveBytes);
  EXPECT_EQ(size, kSaveBytes);
  m.restore(state);
  EXPECT_EQ(m.state().prgRam[7], 0x42) << "in the machine before anything has run";
  EXPECT_EQ(m.state().prgRam[0], 0x11);

  m.setSaveObserver(&save);
  m.run(kFrame);
  save.flush();
  EXPECT_EQ(m.state().prgRam[7], 0x42);
  // Whatever the frame's end reports, the bytes are the ones the file holds, so the flush
  // writes nothing.
  EXPECT_FALSE(save.wrote());
  EXPECT_EQ(fs::last_write_time(files.pathFor(name)), writtenAt);
  EXPECT_EQ(files.read(name), kept);
}

TEST_F(PlayerSave, AFileOfAnotherSizeIsLeftAloneAndTheMachineBootsOnItsSeed) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  files.write(name, bytesOf(100, 0x33));
  Nes m(NesConfig{.rom = imageWith(storesOnce(0x33))});
  CartridgeSave save(files, name);
  NesState state = m.state();
  std::size_t found = 0;
  std::size_t kept = 0;
  EXPECT_EQ(save.loadInto(state.prgRam, found, kept), CartridgeSave::Load::WrongSize);
  EXPECT_EQ(found, 100u);
  EXPECT_EQ(kept, kSaveBytes);
  EXPECT_EQ(state.prgRam.size(), kSaveBytes);
  EXPECT_TRUE(std::all_of(state.prgRam.begin(), state.prgRam.end(), [](std::uint8_t b) { return b == 0; }));
  EXPECT_EQ(files.read(name), bytesOf(100, 0x33)) << "a person's file is not overwritten on a guess";
}

TEST_F(PlayerSave, AFramesReportIsHeldAndWrittenAtTheFlushAfterIt) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  Nes m(NesConfig{.rom = imageWith(storesOnce(0x5A))});
  CartridgeSave save(files, name);
  NesState state = m.state();
  std::size_t found = 0;
  std::size_t kept = 0;
  ASSERT_EQ(save.loadInto(state.prgRam, found, kept), CartridgeSave::Load::NoFile);
  m.setSaveObserver(&save);
  // The first frame ends inside this run, at the cycle closing at master 357 372 under
  // alignment 0, and the store into $6000 was made long before it. The report is held:
  // no file until the flush.
  m.run(kFrame);
  EXPECT_FALSE(files.exists(name));
  EXPECT_FALSE(save.wrote());
  save.flush();
  ASSERT_TRUE(files.exists(name));
  const std::optional<std::vector<std::uint8_t>> written = files.read(name);
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(written->size(), kSaveBytes);
  EXPECT_EQ((*written)[0], 0x5A);
  EXPECT_EQ(*written, m.state().prgRam);
  EXPECT_TRUE(save.wrote());

  // A frame that changes nothing writes nothing at the next flush.
  const fs::file_time_type writtenAt = fs::last_write_time(files.pathFor(name));
  m.run(kFrame);
  save.flush();
  EXPECT_EQ(files.read(name), written);
  EXPECT_EQ(fs::last_write_time(files.pathFor(name)), writtenAt);
}

TEST_F(PlayerSave, OfSeveralReportsTheLatestIsWrittenOnce) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  CartridgeSave save(files, name);
  // Nothing reported: a flush writes nothing.
  save.flush();
  EXPECT_FALSE(files.exists(name));
  // Three reports, as three frames of a save that moves every frame make, touch no disk.
  save.changed(bytesOf(kSaveBytes, 0x01));
  save.changed(bytesOf(kSaveBytes, 0x02));
  save.changed(bytesOf(kSaveBytes, 0x03));
  EXPECT_FALSE(files.exists(name));
  EXPECT_FALSE(save.wrote());
  // The flush writes the last of them.
  save.flush();
  EXPECT_EQ(files.read(name), bytesOf(kSaveBytes, 0x03));
  EXPECT_TRUE(save.wrote());
  // With the file gone, a second flush with nothing new reported brings nothing back.
  ASSERT_TRUE(files.remove(name));
  save.flush();
  EXPECT_FALSE(files.exists(name));
}

TEST_F(PlayerSave, AReportWithTheBytesTheFileHoldsWritesNothing) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  CartridgeSave save(files, name);
  const std::vector<std::uint8_t> first = bytesOf(kSaveBytes, 0x77);
  save.changed(first);
  save.flush();
  ASSERT_TRUE(files.exists(name));
  // With the file gone, the same bytes again are what the save last wrote, so nothing
  // brings the file back.
  ASSERT_TRUE(files.remove(name));
  save.changed(first);
  save.flush();
  EXPECT_FALSE(files.exists(name));
  std::vector<std::uint8_t> moved = first;
  moved[3] = 0x01;
  save.changed(moved);
  save.flush();
  EXPECT_EQ(files.read(name), moved);
}

TEST_F(PlayerSave, ADiskThatRefusesIsKeptNotThrown) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  // A directory, not empty, where the file goes: the sibling is written and cannot be
  // renamed over it.
  fs::create_directories(files.pathFor("saves/game.sav/held"));
  CartridgeSave save(files, name);
  save.changed(bytesOf(kSaveBytes, 0x77));
  EXPECT_NO_THROW(save.flush());
  EXPECT_FALSE(save.wrote());
  EXPECT_EQ(save.error().rfind("cannot put ", 0), 0u) << save.error();
  EXPECT_FALSE(fs::exists(dir_ / "saves" / "game.sav.writing")) << "the sibling is removed";
  // The first refusal is the one kept.
  const std::string first = save.error();
  save.changed(bytesOf(kSaveBytes, 0x78));
  save.flush();
  EXPECT_EQ(save.error(), first);
}

TEST_F(PlayerSave, AnEmptyReportKeepsNoFile) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  CartridgeSave save(files, name);
  save.changed({});
  save.flush();
  EXPECT_FALSE(files.exists(name));
  EXPECT_FALSE(save.wrote());
  // And after a save has been written, an empty report holds nothing: the flush after it
  // keeps no file.
  save.changed(bytesOf(kSaveBytes, 0x77));
  save.flush();
  ASSERT_TRUE(files.remove(name));
  save.changed({});
  save.flush();
  EXPECT_FALSE(files.exists(name));
}

TEST_F(PlayerSave, TheCloseWritesWhatTheLastFramesLeft) {
  const UserFiles files = store();
  const std::string name = UserFiles::saveNameFor("game.nes");
  Nes m(NesConfig{.rom = imageWith(kCounts)});
  CartridgeSave save(files, name);
  m.setSaveObserver(&save);
  // Half a frame, 178 684 master cycles, ends no frame, so the machine has reported
  // nothing though the count has moved.
  m.run(kFrame / 2u);
  EXPECT_FALSE(files.exists(name));
  // What the run's close does: the observer cleared, then its own report of the save as
  // it stands and a flush.
  m.setSaveObserver(nullptr);
  save.changed(m.state().prgRam);
  save.flush();
  EXPECT_EQ(files.read(name), m.state().prgRam);
  EXPECT_NE(m.state().prgRam[0], 0);
  EXPECT_TRUE(save.wrote());
}

// ---- the sound -------------------------------------------------------------------------

TEST(PlayerSound, AQuarterFrameYieldsAtMostTwoHundredFramesAtFortyEightThousand) {
  constexpr auto ntsc = consoleClock(Region::Ntsc);
  EXPECT_EQ(kMasterCyclesPerMachineCycle, 12u);
  EXPECT_EQ(ntsc.masterCyclesPerFrame / 4u, 89342u);
  // 89 342 master cycles is 7 446 machine cycles at most, each 12 x 11 x 48 000 units of a
  // sample's 236 250 000: 199.69 samples, so at most 200 wherever the decimator stands.
  EXPECT_EQ(mostFramesIn(89342u, 48000u, ntsc), 200u);
  // A whole frame, 29 781 cycles: 798.70, so 799.
  EXPECT_EQ(mostFramesIn(357368u, 48000u, ntsc), 799u);
  // At 44 100 Hz: 183.47, so 184.
  EXPECT_EQ(mostFramesIn(89342u, 44100u, ntsc), 184u);
  EXPECT_EQ(mostFramesIn(89342u, 0u, ntsc), 0u) << "a rate of 0 yields nothing";
  // At the CPU's own rate, 1 789 772 Hz, a sample a cycle: 7 445.997, so 7 446.
  EXPECT_EQ(mostFramesIn(89342u, 1789772u, ntsc), 7446u);
  EXPECT_EQ(mostFramesIn(0u, 48000u, ntsc), 0u);
  // One master cycle runs a whole machine cycle, which can complete a sample.
  EXPECT_EQ(mostFramesIn(1u, 48000u, ntsc), 1u);
}

TEST(PlayerSound, TheDrainsOfAMachineStayUnderTheBoundAndSumToTheDecimators) {
  Nes m(NesConfig{.rom = imageWith(storesOnce(0x33))});
  ASSERT_EQ(m.audioRate(), 48000u);
  constexpr auto ntsc = consoleClock(Region::Ntsc);
  std::vector<std::int16_t> buffer(mostFramesIn(89342u, 48000u, ntsc) + 1u);
  ASSERT_EQ(buffer.size(), 201u);
  std::size_t sum = 0;
  for (int step = 0; step < 40; ++step) {
    m.run(89342u);
    const std::size_t count = m.takeFrames(buffer);
    EXPECT_GE(count, 199u) << "step " << step;
    EXPECT_LE(count, 200u) << "step " << step;
    sum += count;
  }
  // 40 x 89 342 = 3 573 680 master cycles, 297 807 machine cycles with the overshoot, x
  // 6 336 000 = 1 886 905 152 000 units, whole part over 236 250 000: 7 986 samples
  // (apuDecimate, apu.h).
  EXPECT_EQ(sum, 7986u);
  EXPECT_EQ(m.takeFrames(buffer), 0u) << "nothing left in the machine's queue";
}

TEST(PlayerSound, TheQueueIsBoundedAtAQuarterOfASecond) {
  constexpr FrameRate ntsc = consoleFrameRate(consoleClock(Region::Ntsc));
  constexpr FrameRate display60 = {.numerator = 60u, .denominator = 1u};
  EXPECT_EQ(kFrameBytes, 2u);
  EXPECT_EQ(kQueueBoundParts, 4u);
  // 48 000 x 2 bytes / 4.
  EXPECT_EQ(queueBoundBytes(48000u), 24000);
  // 47 921 x 2 = 95 842, / 4 = 23 960 in whole bytes.
  EXPECT_EQ(queueBoundBytes(47921u), 23960);
  EXPECT_EQ(queueBoundBytes(pacedSampleRate(48000u, ntsc, display60)), 23960)
      << "a run held to a 60.000 Hz display";
  EXPECT_EQ(queueBoundBytes(0u), 0);
}

}  // namespace
