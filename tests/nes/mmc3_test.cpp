#include "neasant/mappers/mmc3.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"
#include "rom_harness.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#ifndef NEASANT_NES_TEST_ROMS
#define NEASANT_NES_TEST_ROMS ""
#endif

// MMC3 on the pins and on the machine, and blargg's MMC3 programs run on it. Each case names
// the NESdev wiki page and section it is read from, "MMC3", "TxROM", "NES 2.0 submappers",
// "Mirroring", "iNES" and "Cartridge connector", or the program's source file.

namespace {

using neasant::Board;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Mmc3;
using neasant::Nes;
using neasant::NesConfig;
using neasant::PpuPins;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::loadRom;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;
using neasant::nes_tests::Report;
using neasant::nes_tests::ReportWindow;
using neasant::nes_tests::RomResult;
using neasant::nes_tests::runUntilResult;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;

constexpr std::size_t kUnit = 16384;     // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;   // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;   // the MMC3's PRG bank
constexpr std::size_t kChrBank = 1024;   // the MMC3's CHR bank

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The frames a program may run before its report counts as missing.
constexpr std::uint64_t kGuardFrames = 3600;

Cartridge cartridgeFrom(const Header& header, std::size_t prgBytes, std::size_t chrBytes,
                        const CartridgeOverrides& overrides = {}) {
  const Bytes image = authoredImage(header, prgBytes, chrBytes);
  return makeCartridge(image, overrides);
}

// The message boardFor refuses a cartridge with.
std::string boardRefusal(const Cartridge& cartridge) {
  try {
    (void)boardFor(cartridge);
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return "(accepted)";
}

// A CPU read on the pins with the data lines holding $5A beforehand, so a read the board
// leaves alone shows it.
CpuAnswer readCpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
                  std::span<std::uint8_t> prgRam) {
  CpuPins pins{.address = address, .data = 0x5A};
  const bool decoded = boardCpuCycle(board, cartridge, pins, prgRam);
  return {decoded, pins.data};
}

bool writeCpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
              std::uint8_t value, std::span<std::uint8_t> prgRam) {
  CpuPins pins{.address = address, .data = value, .write = true};
  return boardCpuCycle(board, cartridge, pins, prgRam);
}

std::pair<bool, PpuPins> readPpu(Board& board, const Cartridge& cartridge,
                                 std::uint16_t address, std::span<std::uint8_t> chrRam) {
  PpuPins pins{.address = address, .data = 0x5A, .read = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, chrRam);
  return {answered, pins};
}

std::pair<bool, PpuPins> writePpu(Board& board, const Cartridge& cartridge,
                                  std::uint16_t address, std::uint8_t value,
                                  std::span<std::uint8_t> chrRam) {
  PpuPins pins{.address = address, .data = value, .write = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, chrRam);
  return {answered, pins};
}

// An address alone on the PPU's lines, with neither strobe low, as the chip presents it
// when the lines change.
PpuPins presentPpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
                   std::span<std::uint8_t> chrRam = {}) {
  PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
  (void)boardPpuAccess(board, cartridge, pins, chrRam);
  return pins;
}

// The byte a pattern-table read of the CHR ROM answers.
std::uint8_t chrByte(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  Bytes chrRam;
  return readPpu(board, cartridge, address, chrRam).second.data;
}

bool required(const char* variable) {
  const char* raw = std::getenv(variable);
  return raw != nullptr && std::string(raw) == "1";
}

// Loads `relative` from the clone into `image`, or leaves it empty after skipping or
// failing the case: the case skips naming NEASANT_NES_TEST_ROMS when it is unset and the
// file when it is absent, and either is a failure instead when NEASANT_REQUIRE_NES_TEST_ROMS
// is 1.
void loadOrSkip(const std::string& relative, std::optional<Bytes>& image) {
  image.reset();
  const std::string dir = NEASANT_NES_TEST_ROMS;
  if (dir.empty()) {
    if (required("NEASANT_REQUIRE_NES_TEST_ROMS")) {
      ADD_FAILURE() << relative
                    << ": NEASANT_NES_TEST_ROMS is unset and NEASANT_REQUIRE_NES_TEST_ROMS is 1";
      return;
    }
    GTEST_SKIP() << relative << ": set NEASANT_NES_TEST_ROMS to run it";
  }
  const std::string path = dir + "/" + relative;
  image = loadRom(path);
  if (!image) {
    if (required("NEASANT_REQUIRE_NES_TEST_ROMS")) {
      ADD_FAILURE() << path << " is absent and NEASANT_REQUIRE_NES_TEST_ROMS is 1";
      return;
    }
    GTEST_SKIP() << path << " is absent";
  }
}

// An iNES header naming mapper 4 with `prgUnits` of 16 KB and `chrUnits` of 8 KB, byte 8
// zero, horizontal unless `vertical`: the library's shape.
Header mmc3Header(std::uint8_t prgUnits, std::uint8_t chrUnits, bool vertical = false,
                  bool battery = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = 4,
                     .verticalMirroring = vertical,
                     .battery = battery});
}

// A NES 2.0 header naming mapper 4 with the submapper and the two RAM shifts named.
Header mmc3Nes2Header(std::uint16_t prgUnits, std::uint16_t chrUnits, std::uint8_t submapper,
                      std::uint8_t prgRamShift = 0, std::uint8_t chrRamShift = 0) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = chrUnits,
                     .mapper = 4,
                     .submapper = submapper,
                     .prgRamShift = prgRamShift,
                     .chrRamShift = chrRamShift});
}

// An image under `header` with every bank marked: 8 KB PRG bank `b` holds $10 + b at its
// offset 0 and $80 + b at its offset $1FFF, the last bank's left to the vectors when they
// are kept; 1 KB CHR bank `k` holds `k` at its offset 0 and `k` ^ $FF at its offset $3FF.
Bytes markedImage(const Header& header, std::size_t prgBanks, std::size_t chrBanks,
                  std::uint16_t entry = 0x8000, bool keepVectors = false) {
  Bytes image = authoredImage(header, prgBanks * kPrgBank, chrBanks * kChrBank, entry);
  for (std::size_t b = 0; b < prgBanks; ++b) {
    prgAt(image, b * kPrgBank) = static_cast<std::uint8_t>(0x10 + b);
    if (!keepVectors || b + 1 < prgBanks) {
      prgAt(image, b * kPrgBank + 0x1FFF) = static_cast<std::uint8_t>(0x80 + b);
    }
  }
  const std::size_t chr = 16 + prgBanks * kPrgBank;
  for (std::size_t k = 0; k < chrBanks; ++k) {
    image[chr + k * kChrBank] = static_cast<std::uint8_t>(k);
    image[chr + k * kChrBank + 0x3FF] = static_cast<std::uint8_t>(k ^ 0xFF);
  }
  return image;
}

// The chip as the board holds it.
const Mmc3& mmc3Of(const Board& board) {
  return std::get<Mmc3>(board);
}

// `n` CPU cycles on the pins, each a read of $0000, which the board leaves alone.
void cycles(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam, int n) {
  for (int i = 0; i < n; ++i) (void)readCpu(board, cartridge, 0x0000, prgRam);
}

// Names bank register `which` with its mode bits through $8000 and loads it through $8001.
void select(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam,
            std::uint8_t which, std::uint8_t value) {
  (void)writeCpu(board, cartridge, 0x8000, which, prgRam);
  (void)writeCpu(board, cartridge, 0x8001, value, prgRam);
}

// Writes `latch` to $C000, then $C001, $E000 and $E001: the latch, a reload, the output
// acknowledged and enabled.
void arm(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam,
         std::uint8_t latch) {
  (void)writeCpu(board, cartridge, 0xC000, latch, prgRam);
  (void)writeCpu(board, cartridge, 0xC001, 0, prgRam);
  (void)writeCpu(board, cartridge, 0xE000, 0, prgRam);
  (void)writeCpu(board, cartridge, 0xE001, 0, prgRam);
}

// Writes $E000 then $E001: the pending interrupt acknowledged and the output enabled again.
void acknowledge(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam) {
  (void)writeCpu(board, cartridge, 0xE000, 0, prgRam);
  (void)writeCpu(board, cartridge, 0xE001, 0, prgRam);
}

// One clock of the counter through the pins: A12 low, three CPU cycles, A12 high.
void clockByA12(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam,
                std::span<std::uint8_t> chrRam = {}) {
  (void)presentPpu(board, cartridge, 0x0000, chrRam);
  cycles(board, cartridge, prgRam, 3);
  (void)presentPpu(board, cartridge, 0x1000, chrRam);
}

// A machine image of `prgBanks` 8 KB banks with every bank marked and its vectors kept:
// `program` at $E000, the last bank's offset 0, the reset vector there, NMI at `nmi` and
// IRQ at `irq`, and the two handlers at the last bank's offsets $100 and $200.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program,
                   std::uint16_t nmi = 0xE000, std::uint16_t irq = 0xE000,
                   const Bytes& atE100 = {}, const Bytes& atE200 = {}) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000, true);
  const std::size_t last = (prgBanks - 1) * kPrgBank;
  placeProgram(image, last, program);
  placeProgram(image, last + 0x100, atE100);
  placeProgram(image, last + 0x200, atE200);
  prgAt(image, last + 0x1FFA) = static_cast<std::uint8_t>(nmi & 0xFF);
  prgAt(image, last + 0x1FFB) = static_cast<std::uint8_t>(nmi >> 8);
  prgAt(image, last + 0x1FFE) = static_cast<std::uint8_t>(irq & 0xFF);
  prgAt(image, last + 0x1FFF) = static_cast<std::uint8_t>(irq >> 8);
  return image;
}

// Runs a program from the clone from power-on until it reports, under `submapper` when one
// is named: a memory report caught on the bus by a window observer, the chip's power-on
// state leaving the PRG RAM disabled, or the text on the screen. Nothing when the case
// skipped or failed for want of the file.
std::optional<RomResult> runProgram(const std::string& relative, Report report,
                                    std::optional<std::uint8_t> submapper = std::nullopt) {
  std::optional<Bytes> image;
  loadOrSkip(relative, image);
  if (!image) return std::nullopt;
  Nes machine(NesConfig{.rom = *image, .submapper = submapper});
  ReportWindow window;
  if (report == Report::Memory) {
    machine.setObserver(&window);
    return runUntilResult(machine, report, kGuardFrames, window.bytes);
  }
  return runUntilResult(machine, report, kGuardFrames);
}

// Runs the program as runProgram does and requires a pass.
void expectPass(const std::string& relative, Report report,
                std::optional<std::uint8_t> submapper = std::nullopt) {
  const std::optional<RomResult> result = runProgram(relative, report, submapper);
  if (!result) return;
  EXPECT_TRUE(result->reported) << relative << " did not report within " << kGuardFrames
                                << " frames\n--- text ---\n" << result->text << "\n------------";
  if (!result->reported) return;
  EXPECT_TRUE(result->passed) << relative << " reports a failure after " << result->frames
                              << " frames\n--- text ---\n" << result->text << "\n------------";
}

// Runs the program as runProgram does and requires the failure `expected` names.
void expectFailure(const std::string& relative, Report report,
                   std::optional<std::uint8_t> submapper, const std::string& expected) {
  const std::optional<RomResult> result = runProgram(relative, report, submapper);
  if (!result) return;
  ASSERT_TRUE(result->reported) << relative << " did not report within " << kGuardFrames
                                << " frames";
  EXPECT_FALSE(result->passed) << relative << "\n--- text ---\n" << result->text;
  EXPECT_NE(result->text.find(expected), std::string::npos)
      << relative << "\n--- text ---\n" << result->text << "\n------------";
}

// ---- Mmc3Board ----

TEST(Mmc3Board, BoardForRefusals) {
  // NESdev wiki, "MMC3": the infobox, Banks, Bank data, iNES Mapper 004 and MMC6; "TxROM",
  // the board table; "NES 2.0 submappers", 004; "iNES", Flags 8.
  const std::string prgRom = "MMC3 carries a power of two from 16 KB to 512 KB of PRG ROM in "
                             "8 KB banks; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(3, 1), 3 * kUnit, kChrUnit)),
            prgRom + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(0, 1), 0, kChrUnit)), prgRom + "0 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(64, 1), 64 * kUnit, kChrUnit)),
            prgRom + "1048576 bytes");

  const std::string chr = "MMC3 carries 8 to 256 KB of CHR ROM, or 8 KB of CHR RAM, in 1 KB "
                          "banks; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 3), 8 * kUnit, 3 * kChrUnit)),
            chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 64), 8 * kUnit, 64 * kChrUnit)),
            chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 1), 8 * kUnit, kChrUnit,
                                       {.chrRamBytes = std::size_t{8192}})),
            chr + "8192 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 0), 8 * kUnit, 0,
                                       {.chrRamBytes = std::size_t{16384}})),
            chr + "0 bytes of CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 0, 0), 8 * kUnit, 0)),
            chr + "0 bytes of CHR ROM and 0 of CHR RAM");

  const std::string prgRam = "MMC3 carries 8 KB of PRG RAM or none; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 4, .prgRamUnits = 2}),
                8 * kUnit, 16 * kChrUnit)),
            prgRam + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 16, 0, 5), 8 * kUnit, 16 * kChrUnit)),
            prgRam + "2048 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.prgRamBytes = std::size_t{4096}})),
            prgRam + "4096 bytes");

  const std::string fourScreen = "MMC3's four-screen boards (TR1ROM and TVROM) are not built";
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8,
                                                   .chrUnits = 8,
                                                   .mapper = 4,
                                                   .alternativeNametables = true}),
                                       8 * kUnit, 8 * kChrUnit)),
            fourScreen);
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::FourScreen})),
            fourScreen);
  const std::string singleScreen =
      "MMC3 has no single-screen wiring; its nametable register selects the two arrangements";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::SingleScreenLower})),
            singleScreen);
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::SingleScreenUpper})),
            singleScreen);

  const std::string mmc6 = "submapper 1 of mapper 4 is the MMC6, which is not built";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 16, 1), 8 * kUnit, 16 * kChrUnit)),
            mmc6);
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.submapper = std::uint8_t{1}})),
            mmc6);
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 16, 3), 8 * kUnit, 16 * kChrUnit)),
            "submapper 3 of mapper 4 is Acclaim's MC-ACC, which is not built");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 16, 5), 8 * kUnit, 16 * kChrUnit)),
            "submapper 5 of mapper 4 is the T9552 scrambling chip, which is not built");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 16, 6), 8 * kUnit, 16 * kChrUnit)),
            "submapper 6 is not one of mapper 4's");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 16, 15), 8 * kUnit, 16 * kChrUnit)),
            "submapper 15 is not one of mapper 4's");

  const std::string unbuilt =
      boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kUnit, kChrUnit));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255 is not built; the boards built are 0 (NROM)"))
      << unbuilt;
  EXPECT_NE(unbuilt.find("4 (MMC3)"), std::string::npos) << unbuilt;
}

TEST(Mmc3Board, BoardForAcceptsEveryShape) {
  // NESdev wiki, "MMC3", the infobox; "TxROM", the board table; "NES 2.0", bytes 8, 10 and
  // 11; blargg's two suites' headers: 32 KB with 8 KB of CHR ROM, and 16 KB with CHR RAM.
  const std::vector<Cartridge> shapes{
      cartridgeFrom(mmc3Header(2, 1), 2 * kUnit, kChrUnit),
      cartridgeFrom(mmc3Header(1, 0), kUnit, 0),
      cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit),
      cartridgeFrom(mmc3Header(16, 16), 16 * kUnit, 16 * kChrUnit),
      cartridgeFrom(mmc3Header(32, 32, false, true), 32 * kUnit, 32 * kChrUnit),
      cartridgeFrom(mmc3Header(8, 2), 8 * kUnit, 2 * kChrUnit),
      cartridgeFrom(mmc3Header(8, 4), 8 * kUnit, 4 * kChrUnit),
      cartridgeFrom(mmc3Header(8, 8), 8 * kUnit, 8 * kChrUnit),
      cartridgeFrom(mmc3Header(8, 32), 8 * kUnit, 32 * kChrUnit),
      cartridgeFrom(mmc3Header(32, 0), 32 * kUnit, 0),
      cartridgeFrom(mmc3Header(8, 8, true), 8 * kUnit, 8 * kChrUnit),
      cartridgeFrom(inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 4, .prgRamUnits = 1}),
                    8 * kUnit, 16 * kChrUnit),
      cartridgeFrom(mmc3Nes2Header(8, 16, 0), 8 * kUnit, 16 * kChrUnit),
      cartridgeFrom(mmc3Nes2Header(8, 16, 2), 8 * kUnit, 16 * kChrUnit),
      cartridgeFrom(mmc3Nes2Header(8, 16, 4), 8 * kUnit, 16 * kChrUnit),
      cartridgeFrom(mmc3Nes2Header(8, 16, 0, 7), 8 * kUnit, 16 * kChrUnit),
      cartridgeFrom(nes2Header({.prgSize = 8,
                                .chrSize = 16,
                                .mapper = 4,
                                .battery = true,
                                .prgNvramShift = 7}),
                    8 * kUnit, 16 * kChrUnit),
      cartridgeFrom(mmc3Nes2Header(8, 0, 0, 0, 7), 8 * kUnit, 0),
      cartridgeFrom(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 4,
                                .alternativeNametables = true}),
                    8 * kUnit, 16 * kChrUnit, {.mirroring = Mirroring::Horizontal}),
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Mmc3>(board));
    EXPECT_EQ(mmc3Of(board), Mmc3{});
  }
}

TEST(Mmc3Board, PowerOnMapsBankZeroAndFixesTheLastTwo) {
  // NESdev wiki, "MMC3", Banks; PRG Banks, the table's (-1) and (-2); the power-on note:
  // "the reset vector must point into $E000-$FFFF"; "Cartridge connector", the pin list.
  const Bytes image = markedImage(mmc3Header(8, 16), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(mmc3Of(board), Mmc3{});
  EXPECT_FALSE(boardIrqAsserted(board));
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0x9FFF, prgRam), (CpuAnswer{true, 0x80}));
  EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1E}));
  EXPECT_EQ(readCpu(board, c, 0xDFFF, prgRam), (CpuAnswer{true, 0x8E}));
  EXPECT_EQ(readCpu(board, c, 0xE000, prgRam), (CpuAnswer{true, 0x1F}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x8F}));
  EXPECT_EQ(chrByte(board, c, 0x0000), 0);
  EXPECT_EQ(chrByte(board, c, 0x03FF), 0xFF);
  EXPECT_EQ(chrByte(board, c, 0x0400), 1);
  EXPECT_EQ(chrByte(board, c, 0x0800), 0);
  EXPECT_EQ(chrByte(board, c, 0x0C00), 1);
  EXPECT_EQ(chrByte(board, c, 0x1000), 0);
  EXPECT_EQ(chrByte(board, c, 0x1400), 0);
  EXPECT_EQ(chrByte(board, c, 0x1800), 0);
  EXPECT_EQ(chrByte(board, c, 0x1C00), 0);
}

TEST(Mmc3Board, TheTwoPortsLoadEachRegisterWithTheBitsItKeeps) {
  // NESdev wiki, "MMC3", Registers: "even addresses select the low register and odd
  // addresses the high register"; Bank select; Bank data: "R6 and R7 will ignore the top
  // two bits, as the MMC3 has only 6 PRG ROM address lines. R0 and R1 ignore the bottom
  // bit"; the infobox: Bus conflicts No.
  const Bytes image = markedImage(mmc3Header(8, 16), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  select(board, c, prgRam, 6, 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam).second, 0x15);
  EXPECT_EQ(mmc3Of(board).banks[6], 5);
  select(board, c, prgRam, 7, 9);
  EXPECT_EQ(readCpu(board, c, 0xA000, prgRam).second, 0x19);
  select(board, c, prgRam, 0, 0x11);
  EXPECT_EQ(mmc3Of(board).banks[0], 0x10);
  EXPECT_EQ(chrByte(board, c, 0x0000), 0x10);
  EXPECT_EQ(chrByte(board, c, 0x0400), 0x11);
  select(board, c, prgRam, 1, 0x22);
  EXPECT_EQ(chrByte(board, c, 0x0800), 0x22);
  EXPECT_EQ(chrByte(board, c, 0x0C00), 0x23);
  select(board, c, prgRam, 2, 0x33);
  EXPECT_EQ(chrByte(board, c, 0x1000), 0x33);
  select(board, c, prgRam, 3, 0x44);
  EXPECT_EQ(chrByte(board, c, 0x1400), 0x44);
  select(board, c, prgRam, 4, 0x55);
  EXPECT_EQ(chrByte(board, c, 0x1800), 0x55);
  select(board, c, prgRam, 5, 0x66);
  EXPECT_EQ(chrByte(board, c, 0x1C00), 0x66);
  select(board, c, prgRam, 6, 0xC5);
  EXPECT_EQ(mmc3Of(board).banks[6], 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam).second, 0x15);
  EXPECT_TRUE(writeCpu(board, c, 0x9FFE, 2, prgRam));
  EXPECT_TRUE(writeCpu(board, c, 0x9FFF, 0x77, prgRam));
  EXPECT_EQ(chrByte(board, c, 0x1000), 0x77);
  EXPECT_TRUE(writeCpu(board, c, 0x8002, 3, prgRam));
  EXPECT_TRUE(writeCpu(board, c, 0x8003, 0x12, prgRam));
  EXPECT_EQ(chrByte(board, c, 0x1400), 0x12);
  EXPECT_EQ(c.prgRom[0], 0x10);
  EXPECT_EQ(c.prgRom[1], 0x00);
}

TEST(Mmc3Board, TheModeBitSwapsThePrgWindows) {
  // NESdev wiki, "MMC3", PRG Banks, the table; Bank select, bit 6; "Mirroring", Memory
  // Mirroring: a bank past the end repeats an earlier one.
  const Bytes image = markedImage(mmc3Header(8, 16), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  select(board, c, prgRam, 6, 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam).second, 0x15);
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam).second, 0x1E);
  ASSERT_TRUE(writeCpu(board, c, 0x8000, 0x46, prgRam));
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam).second, 0x1E);
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam).second, 0x15);
  EXPECT_EQ(readCpu(board, c, 0xA000, prgRam).second, 0x10);
  EXPECT_EQ(readCpu(board, c, 0xE000, prgRam).second, 0x1F);
  ASSERT_TRUE(writeCpu(board, c, 0x8000, 0x06, prgRam));
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam).second, 0x15);
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam).second, 0x1E);

  const Bytes small = markedImage(mmc3Header(2, 1), 4, 8);
  const Cartridge c32 = makeCartridge(small);
  Board board32 = boardFor(c32);
  Bytes prgRam32(c32.prgRamBytes);
  select(board32, c32, prgRam32, 6, 5);
  EXPECT_EQ(readCpu(board32, c32, 0x8000, prgRam32).second, 0x11);
  EXPECT_EQ(readCpu(board32, c32, 0xC000, prgRam32).second, 0x12);
  EXPECT_EQ(readCpu(board32, c32, 0xE000, prgRam32).second, 0x13);
  select(board32, c32, prgRam32, 7, 6);
  EXPECT_EQ(readCpu(board32, c32, 0xA000, prgRam32).second, 0x12);
}

TEST(Mmc3Board, TheInversionBitSwapsTheChrHalves) {
  // NESdev wiki, "MMC3", CHR Banks, the table; Bank select, bit 7.
  const Bytes image = markedImage(mmc3Header(8, 16), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  const std::array<std::uint8_t, 6> loads{0x10, 0x22, 0x33, 0x44, 0x55, 0x66};
  for (std::uint8_t r = 0; r < loads.size(); ++r) select(board, c, prgRam, r, loads[r]);
  ASSERT_TRUE(writeCpu(board, c, 0x8000, 0x80, prgRam));
  const std::array<std::uint16_t, 8> slots{0x0000, 0x0400, 0x0800, 0x0C00,
                                           0x1000, 0x1400, 0x1800, 0x1C00};
  const std::array<std::uint8_t, 8> inverted{0x33, 0x44, 0x55, 0x66, 0x10, 0x11, 0x22, 0x23};
  const std::array<std::uint8_t, 8> uninverted{0x10, 0x11, 0x22, 0x23, 0x33, 0x44, 0x55, 0x66};
  for (std::size_t i = 0; i < slots.size(); ++i) {
    EXPECT_EQ(chrByte(board, c, slots[i]), inverted[i]) << i;
  }
  ASSERT_TRUE(writeCpu(board, c, 0x8000, 0x00, prgRam));
  for (std::size_t i = 0; i < slots.size(); ++i) {
    EXPECT_EQ(chrByte(board, c, slots[i]), uninverted[i]) << i;
  }
}

TEST(Mmc3Board, TheChrBanksWrapAndChrRamIsBanked) {
  // NESdev wiki, "MMC3", Banks; "TxROM", the board table: TGROM's 8 KB of CHR RAM;
  // "Mirroring", Memory Mirroring.
  const Bytes small = markedImage(mmc3Header(8, 2), 16, 16);
  const Cartridge c16 = makeCartridge(small);
  Board board16 = boardFor(c16);
  Bytes prgRam16(c16.prgRamBytes);
  select(board16, c16, prgRam16, 2, 0x21);
  EXPECT_EQ(chrByte(board16, c16, 0x1000), 1);
  select(board16, c16, prgRam16, 0, 0x1E);
  EXPECT_EQ(chrByte(board16, c16, 0x0000), 14);
  EXPECT_EQ(chrByte(board16, c16, 0x0400), 15);

  const Cartridge ram = cartridgeFrom(mmc3Header(8, 0), 8 * kUnit, 0);
  Board ramBoard = boardFor(ram);
  Bytes prgRam(ram.prgRamBytes);
  Bytes chrRam(ram.chrRamBytes);
  ASSERT_EQ(chrRam.size(), 8192u);
  EXPECT_TRUE(writePpu(ramBoard, ram, 0x0000, 0xAA, chrRam).first);
  EXPECT_EQ(chrRam[0], 0xAA);
  select(ramBoard, ram, prgRam, 2, 0);
  EXPECT_EQ(readPpu(ramBoard, ram, 0x1000, chrRam).second.data, 0xAA);
  EXPECT_TRUE(writePpu(ramBoard, ram, 0x0400, 0xBB, chrRam).first);
  select(ramBoard, ram, prgRam, 2, 9);
  EXPECT_EQ(readPpu(ramBoard, ram, 0x1000, chrRam).second.data, 0xBB);
  EXPECT_TRUE(writePpu(ramBoard, ram, 0x1000, 0xCC, chrRam).first);
  EXPECT_EQ(chrRam[1024], 0xCC);

  const Bytes image = markedImage(mmc3Header(8, 16), 16, 128);
  const Cartridge rom = makeCartridge(image);
  Board romBoard = boardFor(rom);
  Bytes noChrRam;
  EXPECT_TRUE(writePpu(romBoard, rom, 0x0000, 0x99, noChrRam).first);
  EXPECT_EQ(rom.chrRom[0], 0);
  EXPECT_EQ(chrByte(romBoard, rom, 0x0000), 0);
}

TEST(Mmc3Board, ThePrgRamWindowFollowsTheProtectRegister) {
  // NESdev wiki, "MMC3", PRG RAM protect: bit 7 "PRG RAM chip enable (0: disable; 1:
  // enable)", bit 6 "Write protection (0: allow writes; 1: deny writes)", "Disabling PRG RAM
  // through bit 7 causes reads from the PRG RAM region to return open bus"; Banks; "iNES",
  // Flags 8.
  const Cartridge c = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_EQ(prgRam.size(), 8192u);
  const auto outsideIsNobodys = [&] {
    EXPECT_EQ(readCpu(board, c, 0x4020, prgRam), (CpuAnswer{false, 0x5A}));
    EXPECT_EQ(readCpu(board, c, 0x5FFF, prgRam), (CpuAnswer{false, 0x5A}));
  };
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0x00);
  outsideIsNobodys();
  ASSERT_TRUE(writeCpu(board, c, 0xA001, 0x80, prgRam));
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(writeCpu(board, c, 0x7FFF, 0x42, prgRam));
  EXPECT_EQ(prgRam[8191], 0x42);
  outsideIsNobodys();
  ASSERT_TRUE(writeCpu(board, c, 0xA001, 0xC0, prgRam));
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x43, prgRam));
  EXPECT_EQ(prgRam[0], 0x41);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  outsideIsNobodys();
  ASSERT_TRUE(writeCpu(board, c, 0xA001, 0x40, prgRam));
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  ASSERT_TRUE(writeCpu(board, c, 0xA001, 0xFF, prgRam));
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  outsideIsNobodys();

  const Cartridge none = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.prgRamBytes = std::size_t{0}});
  Board noneBoard = boardFor(none);
  Bytes noRam;
  ASSERT_TRUE(writeCpu(noneBoard, none, 0xA001, 0x80, noRam));
  EXPECT_EQ(readCpu(noneBoard, none, 0x6000, noRam), (CpuAnswer{false, 0x5A}));
}

TEST(Mmc3Board, TheCiramLinesFollowTheNametableRegister) {
  // NESdev wiki, "MMC3", Nametable arrangement; "Mirroring", Horizontal and Vertical;
  // "Cartridge connector", CIRAM A10 and CIRAM /CE; "NES 2.0 submappers", 004: 2, the
  // hard-wired boards.
  const std::array<std::uint16_t, 4> tables{0x2000, 0x2400, 0x2800, 0x2C00};
  const std::array<bool, 4> byA10{false, true, false, true};
  const std::array<bool, 4> byA11{false, false, true, true};
  const auto expectLines = [&](Board& board, const Cartridge& c, const std::array<bool, 4>& a10,
                               Mirroring named) {
    Bytes chrRam;
    for (std::size_t i = 0; i < tables.size(); ++i) {
      const auto [answered, pins] = readPpu(board, c, tables[i], chrRam);
      EXPECT_FALSE(answered) << i;
      EXPECT_TRUE(pins.ciramEnable) << i;
      EXPECT_EQ(pins.ciramA10, a10[i]) << i;
      EXPECT_EQ(pins.data, 0x5A) << i;
    }
    EXPECT_EQ(boardMirroring(board, c), named);
  };

  const Cartridge c = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  expectLines(board, c, byA10, Mirroring::Vertical);
  ASSERT_TRUE(writeCpu(board, c, 0xA000, 0x01, prgRam));
  expectLines(board, c, byA11, Mirroring::Horizontal);
  ASSERT_TRUE(writeCpu(board, c, 0xA000, 0xFE, prgRam));
  expectLines(board, c, byA10, Mirroring::Vertical);
  EXPECT_TRUE(readPpu(board, c, 0x3000, chrRam).second.ciramEnable);
  EXPECT_FALSE(readPpu(board, c, 0x1000, chrRam).second.ciramEnable);

  const Cartridge vertical = cartridgeFrom(mmc3Header(8, 16, true), 8 * kUnit, 16 * kChrUnit);
  Board verticalBoard = boardFor(vertical);
  expectLines(verticalBoard, vertical, byA10, Mirroring::Vertical);

  const Cartridge pad = cartridgeFrom(mmc3Nes2Header(8, 16, 2), 8 * kUnit, 16 * kChrUnit);
  Board padBoard = boardFor(pad);
  Bytes padRam(pad.prgRamBytes);
  expectLines(padBoard, pad, byA11, Mirroring::Horizontal);
  ASSERT_TRUE(writeCpu(padBoard, pad, 0xA000, 0x00, padRam));
  expectLines(padBoard, pad, byA11, Mirroring::Horizontal);
}

TEST(Mmc3Board, ARiseAfterThreeCyclesLowClocksTheCounter) {
  // NESdev wiki, "MMC3", IRQ Specifics: the counter is clocked "on a rising edge after the
  // line has remained low for three falling edges of M2", "on each rising edge of filtered
  // A12, no matter what caused it"; "Cartridge connector": the board sees every CPU cycle.
  const Cartridge c = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  (void)presentPpu(board, c, 0x1000);
  arm(board, c, prgRam, 5);
  (void)presentPpu(board, c, 0x0000);
  cycles(board, c, prgRam, 3);
  (void)presentPpu(board, c, 0x1000);
  EXPECT_EQ(mmc3Of(board).irqCounter, 5);  // the reload
  (void)presentPpu(board, c, 0x0000);
  cycles(board, c, prgRam, 2);
  (void)presentPpu(board, c, 0x1000);
  EXPECT_EQ(mmc3Of(board).irqCounter, 5);
  (void)presentPpu(board, c, 0x0000);
  cycles(board, c, prgRam, 3);
  (void)presentPpu(board, c, 0x1800);
  EXPECT_EQ(mmc3Of(board).irqCounter, 4);  // a rise on any address with bit 12
  (void)presentPpu(board, c, 0x1C00);
  EXPECT_EQ(mmc3Of(board).irqCounter, 4);  // high to high
  (void)presentPpu(board, c, 0x0000);
  (void)presentPpu(board, c, 0x1000);
  EXPECT_EQ(mmc3Of(board).irqCounter, 4);  // no cycle low
  (void)presentPpu(board, c, 0x0000);
  (void)readCpu(board, c, 0x2002, prgRam);
  (void)readCpu(board, c, 0x0000, prgRam);
  (void)readCpu(board, c, 0x8000, prgRam);
  (void)readPpu(board, c, 0x1000, chrRam);  // a strobe's presentation
  EXPECT_EQ(mmc3Of(board).irqCounter, 3);
  (void)presentPpu(board, c, 0x0000);
  EXPECT_EQ(mmc3Of(board).a12LowCycles, 0);
  cycles(board, c, prgRam, 7);
  EXPECT_EQ(mmc3Of(board).a12LowCycles, 3);
  (void)presentPpu(board, c, 0x1000);
  EXPECT_EQ(mmc3Of(board).irqCounter, 2);
}

TEST(Mmc3Board, TheCounterReloadsCountsDownAndRaisesTheOutput) {
  // NESdev wiki, "MMC3", IRQ Specifics: Counter operation, Important points ("$E000 and
  // $E001 leave it running"), the two behaviours at a reload of $00; IRQ disable; IRQ
  // enable; blargg's mmc3_test, 2-details tests 3-6.
  const Cartridge c = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  const auto clock = [&] { clockByA12(board, c, prgRam); };
  arm(board, c, prgRam, 2);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 2);
  EXPECT_FALSE(boardIrqAsserted(board));
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 1);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_TRUE(boardIrqAsserted(board));
  ASSERT_TRUE(writeCpu(board, c, 0xE000, 0, prgRam));
  EXPECT_FALSE(boardIrqAsserted(board));
  EXPECT_FALSE(mmc3Of(board).irqEnabled);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 2);  // the counter runs disabled
  clock();
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_FALSE(boardIrqAsserted(board));
  ASSERT_TRUE(writeCpu(board, c, 0xE001, 0, prgRam));
  EXPECT_FALSE(boardIrqAsserted(board));  // the enable raises nothing
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 2);
  ASSERT_TRUE(writeCpu(board, c, 0xC000, 0, prgRam));
  clock();
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_TRUE(boardIrqAsserted(board));
  acknowledge(board, c, prgRam);
  EXPECT_FALSE(boardIrqAsserted(board));
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);  // a reload of 0
  EXPECT_TRUE(boardIrqAsserted(board));    // raised again: every clock at zero
  acknowledge(board, c, prgRam);
  ASSERT_TRUE(writeCpu(board, c, 0xC001, 0, prgRam));
  EXPECT_EQ(mmc3Of(board).irqCounter, 0x80);
  EXPECT_FALSE(boardIrqAsserted(board));
}

TEST(Mmc3Board, TheReloadFlagArmsOnceUntilTheNextClock) {
  // NESdev wiki, "MMC3", IRQ Specifics: $C001 sets the counter above 127 and the reload
  // flag, which, found set at a clock, "will be cleared and cannot be set again until the
  // next 'clock'", the $C001 reload glitch; $C000 "is used only at a reload"; blargg's
  // mmc3_test readme, MMC3 Operation.
  const Cartridge c = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  const auto clock = [&] { clockByA12(board, c, prgRam); };
  arm(board, c, prgRam, 5);
  clock();
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 4);
  ASSERT_TRUE(writeCpu(board, c, 0xC001, 0, prgRam));
  EXPECT_EQ(mmc3Of(board).irqCounter, 0x84);
  EXPECT_TRUE(mmc3Of(board).irqReload);
  EXPECT_FALSE(mmc3Of(board).irqReloadBlocked);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 5);
  EXPECT_FALSE(mmc3Of(board).irqReload);
  EXPECT_TRUE(mmc3Of(board).irqReloadBlocked);
  ASSERT_TRUE(writeCpu(board, c, 0xC001, 0, prgRam));
  EXPECT_EQ(mmc3Of(board).irqCounter, 0x85);
  EXPECT_FALSE(mmc3Of(board).irqReload);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0x84);
  EXPECT_FALSE(mmc3Of(board).irqReloadBlocked);
  ASSERT_TRUE(writeCpu(board, c, 0xC001, 0, prgRam));
  EXPECT_TRUE(mmc3Of(board).irqReload);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 5);
  ASSERT_TRUE(writeCpu(board, c, 0xC000, 9, prgRam));
  EXPECT_EQ(mmc3Of(board).irqCounter, 5);  // the latch changes nothing until a reload
}

TEST(Mmc3Board, TheAlternateRevisionRaisesTheOutputOnTheChangeToZero) {
  // NESdev wiki, "MMC3", IRQ Specifics: the alternate revision raises the IRQ "only when the
  // scanline counter changes (decrements) to zero from a non-zero value", a manual reload
  // fulfilling it; "NES 2.0 submappers", 004: 4; blargg's mmc3_test, 6-MMC6 tests 2 and 3.
  const Cartridge c = cartridgeFrom(mmc3Nes2Header(8, 16, 4), 8 * kUnit, 16 * kChrUnit);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  const auto clock = [&] { clockByA12(board, c, prgRam); };
  arm(board, c, prgRam, 0);
  EXPECT_EQ(mmc3Of(board).irqCounter, 0x80);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_TRUE(boardIrqAsserted(board));  // a change to zero
  acknowledge(board, c, prgRam);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_FALSE(boardIrqAsserted(board));  // no change
  ASSERT_TRUE(writeCpu(board, c, 0xC001, 0, prgRam));
  EXPECT_EQ(mmc3Of(board).irqCounter, 0x80);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_TRUE(boardIrqAsserted(board));
  acknowledge(board, c, prgRam);
  clock();  // the clock after a reload, which lets $C001 set the flag again
  EXPECT_FALSE(mmc3Of(board).irqReloadBlocked);
  EXPECT_FALSE(boardIrqAsserted(board));
  arm(board, c, prgRam, 1);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 1);
  EXPECT_FALSE(boardIrqAsserted(board));
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_TRUE(boardIrqAsserted(board));
  acknowledge(board, c, prgRam);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 1);
  clock();
  EXPECT_EQ(mmc3Of(board).irqCounter, 0);
  EXPECT_TRUE(boardIrqAsserted(board));
}

TEST(Mmc3Board, TheOutputHoldsUntilAcknowledged) {
  // NESdev wiki, "MMC3", IRQ disable: "disable MMC3 interrupts AND acknowledge any pending
  // interrupts"; the infobox: IRQ Yes; "Cartridge connector", /IRQ.
  const Cartridge c = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  arm(board, c, prgRam, 1);
  clockByA12(board, c, prgRam);
  clockByA12(board, c, prgRam);
  ASSERT_TRUE(boardIrqAsserted(board));
  for (int i = 0; i < 10; ++i) {
    clockByA12(board, c, prgRam);
    EXPECT_TRUE(boardIrqAsserted(board)) << i;  // a reload of 1 lowers nothing
  }
  (void)readCpu(board, c, 0x8000, prgRam);
  (void)readCpu(board, c, 0x6000, prgRam);
  EXPECT_TRUE(boardIrqAsserted(board));
  ASSERT_TRUE(writeCpu(board, c, 0xE001, 0, prgRam));
  EXPECT_TRUE(boardIrqAsserted(board));
  ASSERT_TRUE(writeCpu(board, c, 0xC001, 0, prgRam));
  EXPECT_TRUE(boardIrqAsserted(board));
  ASSERT_TRUE(writeCpu(board, c, 0xE000, 0, prgRam));
  EXPECT_FALSE(boardIrqAsserted(board));
  EXPECT_FALSE(neasant::irqAsserted(mmc3Of(board)));
}

TEST(Mmc3Board, TheRomIsNotWrittenAndTheRegistersTakeTheLinesWhole) {
  // NESdev wiki, "MMC3", the infobox: Bus conflicts No; Registers.
  Bytes image = markedImage(mmc3Header(8, 16), 16, 128);
  prgAt(image, 1) = 0x05;
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_TRUE(writeCpu(board, c, 0x8000, 6, prgRam));
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 3, prgRam));
  EXPECT_EQ(mmc3Of(board).banks[6], 3);
  EXPECT_EQ(c.prgRom[0], 0x10);
  EXPECT_EQ(c.prgRom[1], 0x05);
}

TEST(Mmc3Board, TheProgramsShapesBuildTheBoard) {
  // blargg's two 2013 suites carry 32 KB of PRG ROM with 8 KB of CHR ROM, vertical; the
  // 2005 suite 16 KB of PRG ROM with CHR RAM; "MMC3", PRG Banks: the two fixed windows are
  // the ROM's last two banks.
  const Cartridge suite2013 = cartridgeFrom(
      inesHeader({.prgUnits = 2, .chrUnits = 1, .mapper = 4, .verticalMirroring = true}),
      2 * kUnit, kChrUnit);
  EXPECT_TRUE(std::holds_alternative<Mmc3>(boardFor(suite2013)));

  const Bytes image = markedImage(inesHeader({.prgUnits = 1, .chrUnits = 0, .mapper = 4}), 2, 0);
  const Cartridge suite2005 = makeCartridge(image);
  Board board = boardFor(suite2005);
  ASSERT_TRUE(std::holds_alternative<Mmc3>(board));
  EXPECT_EQ(suite2005.prgRom.size(), 16384u);
  EXPECT_EQ(suite2005.chrRamBytes, 8192u);
  Bytes prgRam(suite2005.prgRamBytes);
  EXPECT_EQ(readCpu(board, suite2005, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, suite2005, 0xE000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(readCpu(board, suite2005, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
}

TEST(Mmc3Board, TheSixteenKbShapeAndSubmapperTwoAreTheDefaultsTaken) {
  // NESdev wiki, "MMC3", PRG Banks; "NES 2.0 submappers", 004: 2, hard-wired mirroring.
  EXPECT_TRUE(std::holds_alternative<Mmc3>(boardFor(cartridgeFrom(mmc3Header(1, 0), kUnit, 0))));
  EXPECT_TRUE(std::holds_alternative<Mmc3>(
      boardFor(cartridgeFrom(mmc3Nes2Header(8, 16, 2), 8 * kUnit, 16 * kChrUnit))));
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc3Nes2Header(8, 16, 2), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::SingleScreenLower})),
            "MMC3 has no single-screen wiring; its nametable register selects the two "
            "arrangements");
}

TEST(Mmc3Board, BoardIsAValue) {
  EXPECT_EQ(Mmc3{}, Mmc3{});
  EXPECT_NE((Mmc3{.irqLatch = 1}), Mmc3{});
  const Cartridge c = cartridgeFrom(mmc3Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  const Board a = boardFor(c);
  const Board b = a;
  EXPECT_EQ(a, b);
  EXPECT_TRUE(std::holds_alternative<Mmc3>(b));
}

// ---- Mmc3Machine ----

TEST(Mmc3Machine, AProgramBanksThroughTheWindows) {
  // NESdev wiki, "MMC3", Banks; PRG Banks, the table.
  const Bytes program{
      0xA9, 0x06, 0x8D, 0x00, 0x80,  // LDA #$06; STA $8000: R6 named, mode 0
      0xA9, 0x05, 0x8D, 0x01, 0x80,  // LDA #$05; STA $8001: R6 = 5
      0xAD, 0x00, 0x80, 0x85, 0x00,  // LDA $8000; STA $00
      0xA9, 0x46, 0x8D, 0x00, 0x80,  // LDA #$46; STA $8000: mode 1
      0xAD, 0x00, 0x80, 0x85, 0x01,  // LDA $8000; STA $01
      0xAD, 0x00, 0xC0, 0x85, 0x02,  // LDA $C000; STA $02
      0xA9, 0x07, 0x8D, 0x00, 0x80,  // LDA #$07; STA $8000: R7 named, mode 0
      0xA9, 0x09, 0x8D, 0x01, 0x80,  // LDA #$09; STA $8001: R7 = 9
      0xAD, 0x00, 0xA0, 0x85, 0x03,  // LDA $A000; STA $03
      0xAD, 0xFF, 0xDF, 0x85, 0x04,  // LDA $DFFF; STA $04
      0x4C, 0x32, 0xE0,              // JMP $E032
  };
  const Bytes image = programImage(mmc3Header(8, 1), 16, program);
  Nes m(NesConfig{.rom = image});
  m.run(kFrame);
  EXPECT_EQ(m.state().ram[0], 0x15);
  EXPECT_EQ(m.state().ram[1], 0x1E);
  EXPECT_EQ(m.state().ram[2], 0x15);
  EXPECT_EQ(m.state().ram[3], 0x19);
  EXPECT_EQ(m.state().ram[4], 0x8E);  // bank 14's last byte: $C000 is the second-last again
}

// The interrupt program: the APU's frame interrupt inhibited, so the board's is the only
// one on the line (NESdev wiki, "APU Frame Counter": the interrupt inhibit flag); two
// vertical blanks past the warm-up; latch 1, reload, enable; CLI, or a NOP in its place when
// `cli` is false; then a loop loading `v` with $0000 and $1010 through $2006, one clock an
// iteration. Its IRQ handler at $E100 counts at $10, acknowledges through $E000 and loops.
Bytes interruptImage(bool cli) {
  const Bytes program{
      0x78,                          // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,  // LDA #$40; STA $4017: the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0xA9, 0x01,                    // LDA #$01
      0x8D, 0x00, 0xC0,              // STA $C000
      0x8D, 0x01, 0xC0,              // STA $C001
      0x8D, 0x01, 0xE0,              // STA $E001
      static_cast<std::uint8_t>(cli ? 0x58 : 0xEA),  // CLI or NOP
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006 twice
      0xA9, 0x10, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #$10; STA $2006 twice
      0x4C, 0x1C, 0xE0,                                // JMP $E01C
  };
  const Bytes handler{0xE6, 0x10, 0x8D, 0x00, 0xE0, 0x4C, 0x05, 0xE1};  // INC; STA $E000; JMP
  return programImage(mmc3Header(8, 1), 16, program, 0xE000, 0xE100, handler);
}

TEST(Mmc3Machine, TheInterruptReachesTheCpuThroughTheAddressPort) {
  // NESdev wiki, "MMC3", IRQ Specifics: a $2006 write clocks the counter like any rise of
  // A12; "CPU interrupts": the IRQ line is a level the CPU samples at a cycle's end.
  const Bytes image = interruptImage(true);
  Nes m(NesConfig{.rom = image});
  m.run(4 * kFrame);
  const Mmc3& chip = mmc3Of(m.state().board);
  EXPECT_EQ(m.state().ram[0x10], 1);
  EXPECT_GE(m.state().cpu.pc, 0xE105);
  EXPECT_LE(m.state().cpu.pc, 0xE107);
  EXPECT_FALSE(chip.irqFlag);
  EXPECT_FALSE(chip.irqEnabled);
  EXPECT_EQ(chip.irqCounter, 0);
  EXPECT_EQ(chip.irqLatch, 1);
  EXPECT_FALSE(boardIrqAsserted(m.state().board));

  const Bytes masked = interruptImage(false);
  Nes n(NesConfig{.rom = masked});
  n.run(4 * kFrame);
  EXPECT_EQ(n.state().ram[0x10], 0);
  EXPECT_TRUE(mmc3Of(n.state().board).irqFlag);
  EXPECT_TRUE(boardIrqAsserted(n.state().board));
}

TEST(Mmc3Machine, TheSpriteFetchesClockTheCounterOnceALine) {
  // NESdev wiki, "MMC3", IRQ Specifics: with the sprites' patterns at $1000 and the
  // background's at $0000 the counter is clocked once a line; blargg's mmc3_test, 2-details
  // test 7: 241 clocks a frame; "APU Frame Counter": the interrupt inhibit flag keeps the
  // APU's interrupt off the line.
  const Bytes program{
      0x78,                          // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,  // LDA #$40; STA $4017: the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0xA9, 0x88, 0x8D, 0x00, 0x20,  // LDA #$88; STA $2000: NMI on, sprites at $1000
      0xA9, 0x18, 0x8D, 0x01, 0x20,  // LDA #$18; STA $2001: rendering on
      0xA9, 0x00,                    // LDA #0
      0x8D, 0x00, 0xC0,              // STA $C000
      0x8D, 0x01, 0xC0,              // STA $C001
      0x8D, 0x01, 0xE0,              // STA $E001
      0x58,                          // CLI
      0x4C, 0x26, 0xE0,              // JMP $E026
  };
  const Bytes nmi{
      0xE6, 0x20, 0xA5, 0x20, 0xC9, 0x01, 0xD0, 0x08,  // INC $20; LDA $20; CMP #1; BNE +8
      0xA5, 0x10, 0x85, 0x12, 0xA5, 0x11, 0x85, 0x13,  // the count to $12-$13
      0xA5, 0x20, 0xC9, 0x02, 0xD0, 0x0B,              // LDA $20; CMP #2; BNE +11
      0xA5, 0x10, 0x85, 0x14, 0xA5, 0x11, 0x85, 0x15,  // the count to $14-$15
      0x8D, 0x00, 0xE0,                                // STA $E000
      0x40,                                            // RTI
  };
  const Bytes irq{
      0xE6, 0x10, 0xD0, 0x02, 0xE6, 0x11,  // INC $10; BNE +2; INC $11
      0x8D, 0x00, 0xE0, 0x8D, 0x01, 0xE0,  // STA $E000; STA $E001
      0x40,                                // RTI
  };
  const Bytes image = programImage(mmc3Header(2, 1), 4, program, 0xE100, 0xE200, nmi, irq);
  Nes m(NesConfig{.rom = image});
  m.run(8 * kFrame);
  EXPECT_EQ(m.state().ram[0x12], 0xF1);
  EXPECT_EQ(m.state().ram[0x13], 0x00);
  EXPECT_EQ(m.state().ram[0x14], 0xE2);
  EXPECT_EQ(m.state().ram[0x15], 0x01);
  EXPECT_GE(m.state().ram[0x20], 2);
}

TEST(Mmc3Machine, ASnapshotCarriesTheChipAndAResetKeepsThePendingInterrupt) {
  // "Cartridge connector", the pin list: no reset line reaches the board, so the pending
  // interrupt stands across the console's reset until the program writes $E000.
  const Bytes image = interruptImage(false);
  const Cartridge cartridge = makeCartridge(image);
  Nes a(NesConfig{.rom = image});
  a.run(4 * kFrame);
  ASSERT_TRUE(mmc3Of(a.state().board).irqFlag);
  const neasant::NesState snapshot = a.state();

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(b.state(), a.state());
  EXPECT_TRUE(boardIrqAsserted(b.state().board));
  Board copy = b.state().board;
  Bytes prgRam(cartridge.prgRamBytes);
  EXPECT_EQ(readCpu(copy, cartridge, 0xE000, prgRam), (CpuAnswer{true, 0x78}));

  a.reset();
  EXPECT_EQ(mmc3Of(a.state().board), mmc3Of(snapshot.board));
  EXPECT_TRUE(boardIrqAsserted(a.state().board));

  // CNROM with 8 KB of CHR ROM and the 8 KB of PRG RAM byte 8 infers: the memories' sizes
  // match, and the board is what differs.
  const Bytes cnrom =
      authoredImage(inesHeader({.prgUnits = 2, .chrUnits = 1, .mapper = 3}), 2 * kUnit, kChrUnit);
  Nes n(NesConfig{.rom = cnrom});
  EXPECT_THROW(
      {
        try {
          n.restore(snapshot);
        } catch (const std::invalid_argument& refusal) {
          EXPECT_STREQ(refusal.what(),
                       "a snapshot of another cartridge: its board is not this machine's");
          throw;
        }
      },
      std::invalid_argument);
}

// ---- Mmc3Programs ----
//
// blargg's mmc3_test and mmc3_test_2 (2013) write their report at $6000 with the PRG RAM
// the chip leaves disabled at power-on, so it is caught on the bus; mmc3_irq_tests (2005)
// prints "PASSED" or "FAILED" on the screen. The alternate revision's programs run under
// submapper 4 (the readmes: 6-MMC6 and 6-MMC3_alt for the MMC6 and the alternate MMC3,
// 5.MMC3_rev_A for revision A).

TEST(Mmc3Programs, Test1Clocking) {
  expectPass("mmc3_test/1-clocking.nes", Report::Memory);
}

TEST(Mmc3Programs, Test2Details) {
  expectPass("mmc3_test/2-details.nes", Report::Memory);
}

TEST(Mmc3Programs, Test3A12Clocking) {
  expectPass("mmc3_test/3-A12_clocking.nes", Report::Memory);
}

TEST(Mmc3Programs, Test4ScanlineTiming) {
  expectPass("mmc3_test/4-scanline_timing.nes", Report::Memory);
}

TEST(Mmc3Programs, Test5Mmc3) {
  expectPass("mmc3_test/5-MMC3.nes", Report::Memory);
}

TEST(Mmc3Programs, Test6Mmc6UnderTheAlternateRevision) {
  expectPass("mmc3_test/6-MMC6.nes", Report::Memory, std::uint8_t{4});
}

TEST(Mmc3Programs, Suite2Test1Clocking) {
  expectPass("mmc3_test_2/rom_singles/1-clocking.nes", Report::Memory);
}

TEST(Mmc3Programs, Suite2Test2Details) {
  expectPass("mmc3_test_2/rom_singles/2-details.nes", Report::Memory);
}

TEST(Mmc3Programs, Suite2Test3A12Clocking) {
  expectPass("mmc3_test_2/rom_singles/3-A12_clocking.nes", Report::Memory);
}

TEST(Mmc3Programs, Suite2Test4ScanlineTiming) {
  expectPass("mmc3_test_2/rom_singles/4-scanline_timing.nes", Report::Memory);
}

TEST(Mmc3Programs, Suite2Test5Mmc3) {
  expectPass("mmc3_test_2/rom_singles/5-MMC3.nes", Report::Memory);
}

TEST(Mmc3Programs, Suite2Test6Mmc3AltUnderTheAlternateRevision) {
  expectPass("mmc3_test_2/rom_singles/6-MMC3_alt.nes", Report::Memory, std::uint8_t{4});
}

TEST(Mmc3Programs, IrqTest1Clocking) {
  expectPass("mmc3_irq_tests/1.Clocking.nes", Report::Screen);
}

TEST(Mmc3Programs, IrqTest2Details) {
  expectPass("mmc3_irq_tests/2.Details.nes", Report::Screen);
}

TEST(Mmc3Programs, IrqTest3A12Clocking) {
  expectPass("mmc3_irq_tests/3.A12_clocking.nes", Report::Screen);
}

TEST(Mmc3Programs, IrqTest4ScanlineTiming) {
  expectPass("mmc3_irq_tests/4.Scanline_timing.nes", Report::Screen);
}

TEST(Mmc3Programs, IrqTest5RevAUnderTheAlternateRevision) {
  expectPass("mmc3_irq_tests/5.MMC3_rev_A.nes", Report::Screen, std::uint8_t{4});
}

TEST(Mmc3Programs, IrqTest6RevB) {
  expectPass("mmc3_irq_tests/6.MMC3_rev_B.nes", Report::Screen);
}

TEST(Mmc3Programs, Test6Mmc6UnderTheDefaultFailsItsThirdTest) {
  // 6-MMC6.s, test 3: the counter reaching 0 on its own and reloading with 0 raises the
  // default revision's output, which the alternate revision does not.
  expectFailure("mmc3_test/6-MMC6.nes", Report::Memory, std::nullopt, "Failed #3");
}

TEST(Mmc3Programs, Test5Mmc3UnderTheAlternateRevisionFailsItsSecondTest) {
  // 5-MMC3.s, test 2: the second reload of 0 is no change to zero, so the alternate
  // revision raises nothing.
  expectFailure("mmc3_test/5-MMC3.nes", Report::Memory, std::uint8_t{4}, "Failed #2");
}

}  // namespace
