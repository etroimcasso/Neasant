#include "neasant/mappers/mmc3.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"
#include "rom_harness.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#ifndef NEASANT_NES_TEST_ROMS
#define NEASANT_NES_TEST_ROMS ""
#endif

// The MMC3's wirings on the pins and on the machine: TxSROM, TQROM, the four-screen boards
// and the MMC6. Each case names the NESdev wiki page and section it is read from, "INES
// Mapper 118", "INES Mapper 119", "TxROM", "MMC6", "MMC3", "NES 2.0 submappers",
// "Mirroring", "iNES" and "NES 2.0", or the program's source file.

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
using neasant::SaveObserver;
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
using Lines = std::array<bool, 4>;

constexpr std::size_t kUnit = 16384;     // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;   // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;   // the MMC3's PRG bank
constexpr std::size_t kChrBank = 1024;   // the MMC3's CHR bank

constexpr bool T = true;
constexpr bool F = false;

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The frames a program may run before its report counts as missing.
constexpr std::uint64_t kGuardFrames = 3600;

// The message a mirroring of Other is refused with on every board ("Mirroring", Other).
const std::string kOtherRefusal =
    "a mirroring of Other is a board's own arrangement, made by a register per nametable "
    "(TxSROM), not one the config names; name horizontal, vertical, a single screen or four "
    "screens";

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

// The CIRAM A10 line a read of each of $2000, $2400, $2800 and $2C00 drives, each read left
// to the console's RAM with CIRAM enabled.
Lines linesAt(Board& board, const Cartridge& cartridge) {
  Lines lines{};
  Bytes chrRam;
  const std::array<std::uint16_t, 4> addresses{0x2000, 0x2400, 0x2800, 0x2C00};
  for (std::size_t i = 0; i < addresses.size(); ++i) {
    const auto [answered, pins] = readPpu(board, cartridge, addresses[i], chrRam);
    EXPECT_FALSE(answered) << addresses[i];
    EXPECT_TRUE(pins.ciramEnable) << addresses[i];
    lines[i] = pins.ciramA10;
  }
  return lines;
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

// An iNES header naming `mapper` with `prgUnits` of 16 KB and `chrUnits` of 8 KB, byte 8
// zero, horizontal unless `vertical`, flags 6 bit 3 as `fourScreen`: the library's shape.
Header boardHeader(std::uint8_t mapper, std::uint8_t prgUnits, std::uint8_t chrUnits,
                   bool vertical = false, bool battery = false, bool fourScreen = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = mapper,
                     .verticalMirroring = vertical,
                     .battery = battery,
                     .alternativeNametables = fourScreen});
}

// A NES 2.0 header naming `mapper` and `submapper` with the three RAM shifts named.
Header boardNes2Header(std::uint16_t mapper, std::uint16_t prgUnits, std::uint16_t chrUnits,
                       std::uint8_t submapper, std::uint8_t prgRamShift = 0,
                       std::uint8_t chrRamShift = 0, std::uint8_t prgNvramShift = 0,
                       bool battery = false, bool fourScreen = false) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = chrUnits,
                     .mapper = mapper,
                     .submapper = submapper,
                     .battery = battery,
                     .alternativeNametables = fourScreen,
                     .prgRamShift = prgRamShift,
                     .prgNvramShift = prgNvramShift,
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
// `program` at $E000, the last bank's offset 0, the reset, NMI and IRQ vectors there.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000, true);
  placeProgram(image, (prgBanks - 1) * kPrgBank, program);
  return image;
}

// Runs a program from the clone from power-on until it reports at $6000, under `submapper`,
// the report caught on the bus by a window observer. Nothing when the case skipped or
// failed for want of the file.
std::optional<RomResult> runProgram(const std::string& relative, std::uint8_t submapper) {
  std::optional<Bytes> image;
  loadOrSkip(relative, image);
  if (!image) return std::nullopt;
  Nes machine(NesConfig{.rom = *image, .submapper = submapper});
  ReportWindow window;
  machine.setObserver(&window);
  return runUntilResult(machine, Report::Memory, kGuardFrames, window.bytes);
}

// A save observer counting its reports and keeping the last bytes it was handed.
class SaveCount final : public SaveObserver {
 public:
  void changed(std::span<const std::uint8_t> save) override {
    ++reports;
    last.assign(save.begin(), save.end());
  }
  int reports = 0;
  Bytes last;
};

// ---- Program pieces for the machine cases ----

// Waits two vertical blanks past the PPU's warm-up: SEI, then BIT $2002 / BPL twice.
const Bytes kPreamble{0x78, 0x2C, 0x02, 0x20, 0x10, 0xFB, 0x2C, 0x02, 0x20, 0x10, 0xFB};

// Writes `value` to PPU address `high`:00 through $2006 and $2007 (15 bytes).
Bytes ppuWrite(std::uint8_t high, std::uint8_t value) {
  return {0xA9, high, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20,
          0xA9, value, 0x8D, 0x07, 0x20};
}

// Reads PPU address `high`:00 through $2007, the buffer primed by one read, into zero page
// `zp` (18 bytes).
Bytes ppuRead(std::uint8_t high, std::uint8_t zp) {
  return {0xA9, high, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20,
          0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, zp};
}

// Names bank register `which` through $8000 and loads `value` through $8001 (10 bytes).
Bytes bankWrite(std::uint8_t which, std::uint8_t value) {
  return {0xA9, which, 0x8D, 0x00, 0x80, 0xA9, value, 0x8D, 0x01, 0x80};
}

Bytes joined(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
  return out;
}

// Case 15's program: the four nametables written $11, $22, $33, $44 through $2006/$2007,
// each read back into $00-$03, then a loop at $E08F (143 bytes before it).
Bytes fourNametablesProgram() {
  return joined({kPreamble, ppuWrite(0x20, 0x11), ppuWrite(0x24, 0x22), ppuWrite(0x28, 0x33),
                 ppuWrite(0x2C, 0x44), ppuRead(0x20, 0x00), ppuRead(0x24, 0x01),
                 ppuRead(0x28, 0x02), ppuRead(0x2C, 0x03), {0x4C, 0x8F, 0xE0}});
}

// Case 16's program: R0 ← 0 and R1 ← $80, $2000 ← $11 and $2800 ← $33, $2400 into $00 and
// $2C00 into $01; then R0 ← $80 and R1 ← 0, $2000 into $02 and $2800 into $03; a loop at
// $E099 (153 bytes before it).
Bytes txsromProgram() {
  return joined({kPreamble, bankWrite(0, 0x00), bankWrite(1, 0x80), ppuWrite(0x20, 0x11),
                 ppuWrite(0x28, 0x33), ppuRead(0x24, 0x00), ppuRead(0x2C, 0x01),
                 bankWrite(0, 0x80), bankWrite(1, 0x00), ppuRead(0x20, 0x02),
                 ppuRead(0x28, 0x03), {0x4C, 0x99, 0xE0}});
}

// Case 17's program: R2 ← $40 (the RAM's bank 0 at $1000), $1000 ← $77, $1000 into $00;
// R2 ← 1 (the ROM's bank 1), $1000 into $01, $1000 ← $66, $1000 into $02; a loop at $E073
// (115 bytes before it).
Bytes tqromProgram() {
  return joined({kPreamble, bankWrite(2, 0x40), ppuWrite(0x10, 0x77), ppuRead(0x10, 0x00),
                 bankWrite(2, 0x01), ppuRead(0x10, 0x01), ppuWrite(0x10, 0x66),
                 ppuRead(0x10, 0x02), {0x4C, 0x73, 0xE0}});
}

// Case 18's program: the MMC6's RAM enabled ($8000 ← $20), its first half readable and
// writable ($A001 ← $30), $7000 ← $5A and $71FF ← $A5, a loop at $E015.
const Bytes kMmc6SaveProgram{0x78, 0xA9, 0x20, 0x8D, 0x00, 0x80, 0xA9, 0x30,
                             0x8D, 0x01, 0xA0, 0xA9, 0x5A, 0x8D, 0x00, 0x70,
                             0xA9, 0xA5, 0x8D, 0xFF, 0x71, 0x4C, 0x15, 0xE0};

std::array<std::uint8_t, 4> zeroPage(const Nes& machine) {
  return {machine.state().ram[0], machine.state().ram[1], machine.state().ram[2],
          machine.state().ram[3]};
}

// ---- TxsromBoard ----

TEST(TxsromBoard, BoardForRefusalsAndShapes) {
  // "INES Mapper 118"; "TxROM", the table; "Mirroring", Other.
  for (const auto& [header, prg, chr] :
       {std::tuple{boardHeader(118, 8, 16), 8 * kUnit, 16 * kChrUnit},
        std::tuple{boardHeader(118, 8, 16, true), 8 * kUnit, 16 * kChrUnit},
        std::tuple{boardHeader(118, 16, 16), 16 * kUnit, 16 * kChrUnit},
        std::tuple{boardHeader(118, 8, 32), 8 * kUnit, 32 * kChrUnit},
        std::tuple{boardHeader(118, 8, 1), 8 * kUnit, kChrUnit}}) {
    const Cartridge c = cartridgeFrom(header, prg, chr);
    EXPECT_EQ(c.prgRamBytes, 8192u);
    EXPECT_EQ(mmc3Of(boardFor(c)), Mmc3{});
  }
  const Cartridge withRam =
      cartridgeFrom(boardNes2Header(118, 8, 16, 0, 7), 8 * kUnit, 16 * kChrUnit);
  EXPECT_EQ(withRam.prgRamBytes, 8192u);
  EXPECT_EQ(mmc3Of(boardFor(withRam)), Mmc3{});
  const Cartridge noRam = cartridgeFrom(boardNes2Header(118, 8, 16, 0), 8 * kUnit, 16 * kChrUnit);
  EXPECT_EQ(noRam.prgRamBytes, 0u);
  EXPECT_EQ(mmc3Of(boardFor(noRam)), Mmc3{});

  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(118, 3, 16), 3 * kUnit, 16 * kChrUnit)),
            "TxSROM carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
            "header declares 49152 bytes");
  const std::string chr = "TxSROM carries 8 to 256 KB of CHR ROM and no CHR RAM, bit 7 of each "
                          "bank selecting a nametable; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(118, 8, 0), 8 * kUnit, 0)),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(118, 8, 3), 8 * kUnit, 3 * kChrUnit)),
            chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 118, .prgRamUnits = 2}),
                8 * kUnit, 16 * kChrUnit)),
            "TxSROM carries 8 KB of PRG RAM on TKSROM or none on TLSROM; the header declares "
            "16384 bytes");
  const std::string fourScreen =
      "TxSROM has no four-screen RAM; its CHR bank registers select the nametables";
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(118, 8, 16, false, false, true), 8 * kUnit,
                                       16 * kChrUnit)),
            fourScreen);
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(118, 8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::FourScreen})),
            fourScreen);
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(118, 8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::SingleScreenUpper})),
            "TxSROM's nametables follow its CHR bank registers, not a single-screen value in "
            "the config");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(118, 8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::Other})),
            kOtherRefusal);
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({}), kUnit, kChrUnit,
                                       {.mirroring = Mirroring::Other})),
            kOtherRefusal);
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(4, 8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::Other})),
            kOtherRefusal);
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardNes2Header(118, 8, 16, 1), 8 * kUnit, 16 * kChrUnit)),
            "no submapper of mapper 118 is defined; the header names 1");

  const std::string unbuilt =
      boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kUnit, kChrUnit));
  EXPECT_NE(unbuilt.find("118 (TxSROM)"), std::string::npos) << unbuilt;
  EXPECT_NE(unbuilt.find("119 (TQROM)"), std::string::npos) << unbuilt;
}

TEST(TxsromBoard, Bit7OfABankRegisterDrivesCiramA10ForItsSlot) {
  // "INES Mapper 118", Registers, Bank data and Mirroring; "TxROM", the last page;
  // "Mirroring", Single-Screen and Other.
  const Bytes image = markedImage(boardHeader(118, 8, 16), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(8192);

  EXPECT_EQ(linesAt(board, c), (Lines{F, F, F, F}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenLower);
  select(board, c, prgRam, 0, 0x80);
  EXPECT_EQ(linesAt(board, c), (Lines{T, T, F, F}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  EXPECT_EQ(chrByte(board, c, 0x0000), 0);  // bit 7 reaches no line of 128 banks
  select(board, c, prgRam, 1, 0x80);
  EXPECT_EQ(linesAt(board, c), (Lines{T, T, T, T}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenUpper);
  select(board, c, prgRam, 0, 0x00);
  EXPECT_EQ(linesAt(board, c), (Lines{F, F, T, T}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);

  // The register at $A000 is bypassed.
  (void)writeCpu(board, c, 0xA000, 1, prgRam);
  EXPECT_EQ(linesAt(board, c), (Lines{F, F, T, T}));
  EXPECT_EQ(mmc3Of(board).nametable, 1);

  // $3000-$3FFF reaches slots 4-7: R2 and R3 without the inversion.
  select(board, c, prgRam, 2, 0x80);
  Bytes chrRam;
  EXPECT_FALSE(readPpu(board, c, 0x2000, chrRam).second.ciramA10);
  EXPECT_TRUE(readPpu(board, c, 0x3000, chrRam).second.ciramA10);
  EXPECT_FALSE(readPpu(board, c, 0x3400, chrRam).second.ciramA10);

  // The 1 KB mode: R2-R5 for the four nametables.
  select(board, c, prgRam, 0x82, 0x80);
  select(board, c, prgRam, 0x83, 0x00);
  select(board, c, prgRam, 0x84, 0x80);
  select(board, c, prgRam, 0x85, 0x00);
  EXPECT_EQ(linesAt(board, c), (Lines{T, F, T, F}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  select(board, c, prgRam, 0x83, 0x80);
  EXPECT_EQ(linesAt(board, c), (Lines{T, T, T, F}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Other);
  select(board, c, prgRam, 0x82, 0x00);
  select(board, c, prgRam, 0x85, 0x80);
  EXPECT_EQ(linesAt(board, c), (Lines{F, T, T, T}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Other);
  select(board, c, prgRam, 0x84, 0x00);
  EXPECT_EQ(linesAt(board, c), (Lines{F, T, F, T}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  select(board, c, prgRam, 0x83, 0x00);
  select(board, c, prgRam, 0x84, 0x80);
  EXPECT_EQ(linesAt(board, c), (Lines{F, F, T, T}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  select(board, c, prgRam, 0x83, 0x80);
  select(board, c, prgRam, 0x85, 0x00);
  EXPECT_EQ(linesAt(board, c), (Lines{F, T, T, F}));  // the diagonal
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Other);

  // 256 KB: bit 7 reaches the ROM and the nametable together.
  const Bytes large = markedImage(boardHeader(118, 8, 32), 16, 256);
  const Cartridge l = makeCartridge(large);
  Board wide = boardFor(l);
  select(wide, l, prgRam, 0, 0x80);
  EXPECT_EQ(chrByte(wide, l, 0x0000), 0x80);
  EXPECT_EQ(chrByte(wide, l, 0x0400), 0x81);
  EXPECT_TRUE(linesAt(wide, l)[0]);
}

TEST(TxsromBoard, TheBanksTheWindowAndTheCounterAreTheMmc3s) {
  // "TxROM", the table; "INES Mapper 118": the mirroring configuration is the one difference.
  const Bytes image = markedImage(boardHeader(118, 8, 16), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(8192);
  select(board, c, prgRam, 6, 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  (void)writeCpu(board, c, 0xA001, 0x80, prgRam);
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  arm(board, c, prgRam, 1);
  clockByA12(board, c, prgRam);
  clockByA12(board, c, prgRam);
  EXPECT_TRUE(boardIrqAsserted(board));
}

// ---- TqromBoard ----

TEST(TqromBoard, BoardForRefusalsAndShapes) {
  // "INES Mapper 119", Hardware; "TxROM", the table; "NES 2.0", byte 11.
  const Cartridge pinBot = cartridgeFrom(boardHeader(119, 8, 8), 8 * kUnit, 8 * kChrUnit);
  EXPECT_EQ(pinBot.chrRom.size(), 65536u);
  EXPECT_EQ(pinBot.chrRamBytes, 8192u);
  EXPECT_EQ(mmc3Of(boardFor(pinBot)), Mmc3{});
  for (const Cartridge& c :
       {cartridgeFrom(boardHeader(119, 8, 16), 8 * kUnit, 16 * kChrUnit),
        cartridgeFrom(boardHeader(119, 8, 1), 8 * kUnit, kChrUnit),
        cartridgeFrom(boardNes2Header(119, 8, 8, 0, 0, 7), 8 * kUnit, 8 * kChrUnit),
        cartridgeFrom(boardHeader(119, 8, 8), 8 * kUnit, 8 * kChrUnit,
                      {.chrRamBytes = std::size_t{8192}})}) {
    EXPECT_EQ(c.chrRamBytes, 8192u);
    EXPECT_EQ(mmc3Of(boardFor(c)), Mmc3{});
  }
  const Cartridge overridden = cartridgeFrom(boardHeader(4, 8, 8), 8 * kUnit, 8 * kChrUnit,
                                             {.mapper = std::uint16_t{119}});
  EXPECT_EQ(overridden.chrRamBytes, 8192u);
  EXPECT_EQ(mmc3Of(boardFor(overridden)), Mmc3{});

  const std::string chr = "TQROM carries 8 to 128 KB of CHR ROM beside 8 KB of CHR RAM, bit 6 "
                          "of each bank selecting between them; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardNes2Header(119, 8, 8, 0), 8 * kUnit, 8 * kChrUnit)),
            chr + "65536 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(119, 8, 8), 8 * kUnit, 8 * kChrUnit,
                                       {.chrRamBytes = std::size_t{0}})),
            chr + "65536 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(119, 8, 8), 8 * kUnit, 8 * kChrUnit,
                                       {.chrRamBytes = std::size_t{16384}})),
            chr + "65536 bytes of CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(119, 8, 32), 8 * kUnit, 32 * kChrUnit)),
            chr + "262144 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(119, 8, 0), 8 * kUnit, 0)),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(119, 3, 8), 3 * kUnit, 8 * kChrUnit)),
            "TQROM carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
            "header declares 49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 8, .mapper = 119, .prgRamUnits = 2}),
                8 * kUnit, 8 * kChrUnit)),
            "TQROM carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(119, 8, 8, false, false, true), 8 * kUnit,
                                       8 * kChrUnit)),
            "TQROM has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(119, 8, 8), 8 * kUnit, 8 * kChrUnit,
                                       {.mirroring = Mirroring::SingleScreenLower})),
            "TQROM has no single-screen wiring; its nametable register selects the two "
            "arrangements");
  EXPECT_EQ(
      boardRefusal(cartridgeFrom(boardNes2Header(119, 8, 8, 4, 0, 7), 8 * kUnit, 8 * kChrUnit)),
      "no submapper of mapper 119 is defined; the header names 4");
}

TEST(TqromBoard, Bit6OfABankRegisterSelectsTheRamForItsSlot) {
  // "INES Mapper 119", Bank data, the bit 7 note and Hardware; "TxROM", the last page.
  const Bytes image = markedImage(boardHeader(119, 8, 8), 16, 64);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(8192);
  Bytes chrRam(8192);

  select(board, c, prgRam, 2, 0x01);
  EXPECT_EQ(chrByte(board, c, 0x1000), 1);
  select(board, c, prgRam, 2, 0x41);
  auto [answered, pins] = readPpu(board, c, 0x1000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0);
  EXPECT_TRUE(writePpu(board, c, 0x1000, 0xAA, chrRam).first);
  EXPECT_EQ(chrRam[1024], 0xAA);
  EXPECT_EQ(readPpu(board, c, 0x1000, chrRam).second.data, 0xAA);
  (void)writePpu(board, c, 0x13FF, 0xBB, chrRam);
  EXPECT_EQ(chrRam[2047], 0xBB);

  // The ROM's bank: a write changes nothing.
  select(board, c, prgRam, 2, 0x01);
  EXPECT_TRUE(writePpu(board, c, 0x1000, 0xCC, chrRam).first);
  EXPECT_EQ(c.chrRom[1024], 1);
  EXPECT_EQ(chrByte(board, c, 0x1000), 1);
  EXPECT_EQ(chrRam[1024], 0xAA);

  // R0's pair: the odd slot one bank above.
  select(board, c, prgRam, 0, 0x46);
  (void)writePpu(board, c, 0x0000, 0x11, chrRam);
  EXPECT_EQ(chrRam[6144], 0x11);
  (void)writePpu(board, c, 0x0400, 0x22, chrRam);
  EXPECT_EQ(chrRam[7168], 0x22);

  // Bits 2-0 reach the RAM.
  select(board, c, prgRam, 2, 0x4F);
  EXPECT_EQ(readPpu(board, c, 0x1000, chrRam).second.data, 0x22);
  select(board, c, prgRam, 2, 0x7F);
  EXPECT_EQ(readPpu(board, c, 0x1000, chrRam).second.data, 0x22);
  // The inversion.
  select(board, c, prgRam, 0x82, 0x41);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0xAA);
  // Bit 7 reaches no line of a 64 KB ROM and nothing of the RAM.
  select(board, c, prgRam, 2, 0x81);
  EXPECT_EQ(chrByte(board, c, 0x1000), 1);
  select(board, c, prgRam, 2, 0xC1);
  EXPECT_EQ(readPpu(board, c, 0x1000, chrRam).second.data, 0xAA);

  // On 128 KB bit 7 is the ROM's next line: bank 65.
  const Bytes large = markedImage(boardHeader(119, 8, 16), 16, 128);
  const Cartridge l = makeCartridge(large);
  Board wide = boardFor(l);
  select(wide, l, prgRam, 2, 0x81);
  EXPECT_EQ(chrByte(wide, l, 0x1000), 0x41);
}

TEST(TqromBoard, TheRestIsTheMmc3sAndNoPrgRamIsDecoded) {
  // "TxROM", the table: no PRG RAM; "INES Mapper 119": "see MMC3 for a full description".
  const Bytes image = markedImage(boardHeader(119, 8, 8), 16, 64);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(8192);
  EXPECT_EQ(linesAt(board, c), (Lines{F, T, F, T}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  (void)writeCpu(board, c, 0xA000, 1, prgRam);
  EXPECT_EQ(linesAt(board, c), (Lines{F, F, T, T}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  (void)writeCpu(board, c, 0xA001, 0x80, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0);
  select(board, c, prgRam, 6, 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  arm(board, c, prgRam, 1);
  clockByA12(board, c, prgRam);
  clockByA12(board, c, prgRam);
  EXPECT_TRUE(boardIrqAsserted(board));
}

// ---- FourScreenBoard ----

TEST(FourScreenBoard, BoardForBuildsTheFourScreenBoards) {
  // "TxROM", the table and Various notes; "MMC3", Nametable arrangement; "NES 2.0
  // submappers", 004: 1 and 2.
  for (const Cartridge& c :
       {cartridgeFrom(boardHeader(4, 8, 8, false, false, true), 8 * kUnit, 8 * kChrUnit),
        cartridgeFrom(boardHeader(4, 4, 8, false, false, true), 4 * kUnit, 8 * kChrUnit),
        cartridgeFrom(boardHeader(4, 16, 16, false, true, true), 16 * kUnit, 16 * kChrUnit),
        cartridgeFrom(boardHeader(4, 8, 16, false, false, true), 8 * kUnit, 16 * kChrUnit),
        cartridgeFrom(boardHeader(4, 8, 16), 8 * kUnit, 16 * kChrUnit,
                      {.mirroring = Mirroring::FourScreen}),
        cartridgeFrom(boardNes2Header(4, 8, 8, 0, 0, 0, 0, false, true), 8 * kUnit,
                      8 * kChrUnit),
        cartridgeFrom(boardNes2Header(4, 8, 8, 4, 0, 0, 0, false, true), 8 * kUnit,
                      8 * kChrUnit)}) {
    const Board board = boardFor(c);
    EXPECT_EQ(mmc3Of(board), Mmc3{});
    EXPECT_EQ(boardMirroring(board, c), Mirroring::FourScreen);
  }
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardNes2Header(4, 8, 8, 1, 4, 0, 0, false, true),
                                       8 * kUnit, 8 * kChrUnit)),
            "the MMC6's board (HKROM) has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardNes2Header(4, 8, 8, 2, 0, 0, 0, false, true),
                                       8 * kUnit, 8 * kChrUnit)),
            "submapper 2 of mapper 4 is a board with solder pads (TEROM, TFROM), which has no "
            "four-screen RAM");
}

TEST(FourScreenBoard, EveryNametableIsTheBoardsOwn) {
  // "TxROM", Various notes; "Mirroring", 4-Screen.
  const Bytes image = markedImage(boardHeader(4, 8, 8, false, false, true), 16, 64);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes chrRam;
  Bytes prgRam(8192);

  const auto [answered, pins] = readPpu(board, c, 0x2000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_FALSE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_EQ(pins.data, 0);

  const std::array<std::pair<std::uint16_t, std::uint8_t>, 5> writes{
      {{0x2000, 0x11}, {0x2400, 0x22}, {0x2800, 0x33}, {0x2C00, 0x44}, {0x2FFF, 0x55}}};
  for (const auto& [address, value] : writes) {
    EXPECT_TRUE(writePpu(board, c, address, value, chrRam).first) << address;
    EXPECT_EQ(mmc3Of(board).fourScreenRam[address & 0xFFFu], value) << address;
  }
  for (const auto& [address, value] : writes) {
    EXPECT_EQ(readPpu(board, c, address, chrRam).second.data, value) << address;
  }
  // $3000-$3FFF repeats the 4 KB.
  EXPECT_EQ(readPpu(board, c, 0x3000, chrRam).second.data, 0x11);
  EXPECT_EQ(readPpu(board, c, 0x3C00, chrRam).second.data, 0x44);
  EXPECT_EQ(readPpu(board, c, 0x3F00, chrRam).second.data, 0);
  EXPECT_EQ(readPpu(board, c, 0x3FFF, chrRam).second.data, 0x55);

  // An address alone moves nothing and the lines stay disabled.
  const Mmc3 before = mmc3Of(board);
  const PpuPins alone = presentPpu(board, c, 0x2000);
  EXPECT_EQ(mmc3Of(board).fourScreenRam, before.fourScreenRam);
  EXPECT_FALSE(alone.ciramEnable);
  EXPECT_FALSE(alone.ciramA10);

  // The pattern tables are the ROM's.
  select(board, c, prgRam, 2, 3);
  const auto [patternAnswered, pattern] = readPpu(board, c, 0x1000, chrRam);
  EXPECT_TRUE(patternAnswered);
  EXPECT_FALSE(pattern.ciramEnable);
  EXPECT_EQ(pattern.data, 3);

  // The register at $A000 reaches nothing.
  (void)writeCpu(board, c, 0xA000, 1, prgRam);
  const PpuPins after = readPpu(board, c, 0x2400, chrRam).second;
  EXPECT_FALSE(after.ciramEnable);
  EXPECT_FALSE(after.ciramA10);
  EXPECT_EQ(boardMirroring(board, c), Mirroring::FourScreen);
}

TEST(FourScreenBoard, TheRamIsSeededAndCarriedInTheValue) {
  // Z4; D8: every RAM is filled from the seed at power-on.
  const std::array<std::uint8_t, 2> seed{0xA5, 0x5A};
  const Header gauntlet = boardHeader(4, 8, 8, false, false, true);
  const Cartridge c = cartridgeFrom(gauntlet, 8 * kUnit, 8 * kChrUnit);
  const Board seeded = boardFor(c, seed);
  EXPECT_EQ(mmc3Of(seeded).fourScreenRam[0], 0xA5);
  EXPECT_EQ(mmc3Of(seeded).fourScreenRam[1], 0x5A);
  EXPECT_EQ(mmc3Of(seeded).fourScreenRam[4094], 0xA5);
  EXPECT_EQ(mmc3Of(seeded).fourScreenRam[4095], 0x5A);
  const Board other = boardFor(cartridgeFrom(boardHeader(4, 8, 16), 8 * kUnit, 16 * kChrUnit), seed);
  EXPECT_EQ(mmc3Of(other).fourScreenRam, mmc3Of(seeded).fourScreenRam);
  EXPECT_EQ(mmc3Of(boardFor(c)), Mmc3{});
  Mmc3 changed{};
  changed.fourScreenRam[7] = 1;
  EXPECT_NE(changed, Mmc3{});

  const Bytes image = authoredImage(gauntlet, 8 * kUnit, 8 * kChrUnit);
  Nes a(NesConfig{.rom = image, .ramSeed = seed});
  EXPECT_EQ(mmc3Of(a.state().board).fourScreenRam[0], 0xA5);
  EXPECT_EQ(a.state().ppu.ciram[0], 0xA5);
  Nes b(NesConfig{.rom = image});
  EXPECT_EQ(mmc3Of(b.state().board).fourScreenRam[0], 0);
  b.restore(a.state());
  EXPECT_EQ(b.state(), a.state());
}

// ---- Mmc6Board ----

TEST(Mmc6Board, BoardForRefusalsAndShapes) {
  // "MMC6", the infobox and Banks; "NES 2.0 submappers", 004: 1; "iNES", Flags 8.
  const Cartridge startropics =
      cartridgeFrom(boardNes2Header(4, 16, 32, 1, 0, 0, 4, true), 16 * kUnit, 32 * kChrUnit);
  EXPECT_EQ(startropics.prgRamBytes, 1024u);
  EXPECT_TRUE(startropics.battery);
  EXPECT_EQ(mmc3Of(boardFor(startropics)), Mmc3{});
  const Cartridge volatileRam =
      cartridgeFrom(boardNes2Header(4, 8, 16, 1, 4), 8 * kUnit, 16 * kChrUnit);
  EXPECT_EQ(volatileRam.prgRamBytes, 1024u);
  EXPECT_EQ(mmc3Of(boardFor(volatileRam)), Mmc3{});
  const Cartridge ines = cartridgeFrom(boardHeader(4, 16, 32, false, true), 16 * kUnit,
                                       32 * kChrUnit, {.submapper = std::uint8_t{1}});
  EXPECT_EQ(ines.prgRamBytes, 8192u);
  EXPECT_EQ(mmc3Of(boardFor(ines)), Mmc3{});

  const std::string prgRam = "the MMC6 carries 1 KB of PRG RAM inside the chip, or the 8 KB an "
                             "iNES header infers; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardNes2Header(4, 8, 16, 1), 8 * kUnit, 16 * kChrUnit)),
            prgRam + "0 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(4, 16, 32, false, true), 16 * kUnit,
                                       32 * kChrUnit,
                                       {.submapper = std::uint8_t{1},
                                        .prgRamBytes = std::size_t{2048}})),
            prgRam + "2048 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(boardHeader(4, 16, 32, false, true), 16 * kUnit,
                                       32 * kChrUnit,
                                       {.submapper = std::uint8_t{1},
                                        .prgRamBytes = std::size_t{0}})),
            prgRam + "0 bytes");
}

TEST(Mmc6Board, Bit5OfTheBankSelectEnablesTheRamAndHoldsTheProtectRegisterAtZero) {
  // "MMC6", Bank select and Hardware: "the mapper continuously sets $A001 to $00"; "MMC3",
  // Bank select.
  const Bytes image = markedImage(boardNes2Header(4, 8, 16, 1, 4), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(1024);
  const CpuAnswer open{false, 0x5A};

  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), open);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), open);
  (void)writeCpu(board, c, 0xA001, 0xF0, prgRam);
  EXPECT_EQ(mmc3Of(board).prgRamProtect, 0);
  (void)writeCpu(board, c, 0x8000, 0x20, prgRam);
  EXPECT_EQ(mmc3Of(board).bankSelect, 0x20);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), open);  // neither half readable
  (void)writeCpu(board, c, 0xA001, 0xF0, prgRam);
  EXPECT_EQ(mmc3Of(board).prgRamProtect, 0xF0);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), (CpuAnswer{true, 0x00}));
  EXPECT_TRUE(writeCpu(board, c, 0x7000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0x41);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(readCpu(board, c, 0x6FFF, prgRam), open);

  (void)writeCpu(board, c, 0x8000, 0x00, prgRam);
  EXPECT_EQ(mmc3Of(board).prgRamProtect, 0);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), open);
  (void)writeCpu(board, c, 0x8000, 0x26, prgRam);
  EXPECT_EQ(mmc3Of(board).prgRamProtect, 0);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), open);
  (void)writeCpu(board, c, 0xA001, 0xF0, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), (CpuAnswer{true, 0x41}));  // the byte kept
  EXPECT_EQ(readCpu(board, c, 0x6FFF, prgRam), open);

  // On the MMC3 bit 5 does nothing.
  const Cartridge m = cartridgeFrom(boardHeader(4, 8, 16), 8 * kUnit, 16 * kChrUnit);
  Board mmc3 = boardFor(m);
  Bytes window(8192);
  (void)writeCpu(mmc3, m, 0x8000, 0x00, window);
  (void)writeCpu(mmc3, m, 0xA001, 0x80, window);
  EXPECT_EQ(readCpu(mmc3, m, 0x6000, window), (CpuAnswer{true, 0x00}));
}

TEST(Mmc6Board, TheProtectRegisterGatesTheTwoHalves) {
  // "MMC6", PRG RAM protect and Hardware; Z11.
  const Bytes image = markedImage(boardNes2Header(4, 8, 16, 1, 4), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(1024);
  const CpuAnswer open{false, 0x5A};
  (void)writeCpu(board, c, 0x8000, 0x20, prgRam);

  // $7000 half readable only.
  (void)writeCpu(board, c, 0xA001, 0x20, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), (CpuAnswer{true, 0x00}));
  EXPECT_EQ(readCpu(board, c, 0x7200, prgRam), (CpuAnswer{true, 0x00}));
  EXPECT_TRUE(writeCpu(board, c, 0x7000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0);
  (void)writeCpu(board, c, 0x7200, 0x42, prgRam);
  EXPECT_EQ(prgRam[0x200], 0);

  // $7000 half readable and writable.
  (void)writeCpu(board, c, 0xA001, 0x30, prgRam);
  (void)writeCpu(board, c, 0x7000, 0x41, prgRam);
  EXPECT_EQ(prgRam[0], 0x41);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(readCpu(board, c, 0x7200, prgRam), (CpuAnswer{true, 0x00}));
  (void)writeCpu(board, c, 0x7200, 0x42, prgRam);
  EXPECT_EQ(prgRam[0x200], 0);

  // $7200 half readable and writable: the other half reads zero; each half repeats.
  (void)writeCpu(board, c, 0xA001, 0xC0, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), (CpuAnswer{true, 0x00}));
  (void)writeCpu(board, c, 0x7200, 0x42, prgRam);
  EXPECT_EQ(prgRam[0x200], 0x42);
  EXPECT_EQ(readCpu(board, c, 0x7200, prgRam), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(readCpu(board, c, 0x7400, prgRam), (CpuAnswer{true, 0x00}));
  EXPECT_EQ(readCpu(board, c, 0x7600, prgRam), (CpuAnswer{true, 0x42}));
  (void)writeCpu(board, c, 0x7FFF, 0x43, prgRam);
  EXPECT_EQ(prgRam[0x3FF], 0x43);
  EXPECT_EQ(readCpu(board, c, 0x7FFF, prgRam), (CpuAnswer{true, 0x43}));

  // A write enable without its read enable: neither half readable, nothing decoded.
  (void)writeCpu(board, c, 0xA001, 0x40, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), open);
  EXPECT_EQ(readCpu(board, c, 0x7200, prgRam), open);
  EXPECT_FALSE(writeCpu(board, c, 0x7200, 0x44, prgRam));
  EXPECT_EQ(prgRam[0x200], 0x42);

  // Both halves readable, neither writable.
  (void)writeCpu(board, c, 0xA001, 0xA0, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(readCpu(board, c, 0x7200, prgRam), (CpuAnswer{true, 0x42}));
  (void)writeCpu(board, c, 0x7000, 0x45, prgRam);
  EXPECT_EQ(prgRam[0], 0x41);

  // The four low bits are not kept.
  (void)writeCpu(board, c, 0xA001, 0x0F, prgRam);
  EXPECT_EQ(mmc3Of(board).prgRamProtect, 0);
  EXPECT_EQ(readCpu(board, c, 0x7000, prgRam), open);

  // Under an iNES header the first kilobyte of the 8 KB is decoded.
  const Cartridge ines = cartridgeFrom(boardHeader(4, 8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.submapper = std::uint8_t{1}});
  Board inesBoard = boardFor(ines);
  Bytes large(8192);
  (void)writeCpu(inesBoard, ines, 0x8000, 0x20, large);
  (void)writeCpu(inesBoard, ines, 0xA001, 0xF0, large);
  (void)writeCpu(inesBoard, ines, 0x7400, 0x46, large);
  EXPECT_EQ(large[0], 0x46);
  EXPECT_EQ(large[0x400], 0);
}

TEST(Mmc6Board, TheCounterIsTheAlternateRevisions) {
  // "MMC3", IRQ Specifics: MMC6 "single IRQ on reload value $00"; blargg's mmc3_test,
  // 6-MMC6.s: "Tests MMC6-specific behavior"; "NES 2.0 submappers", 004.
  const auto run = [](const Header& header, std::size_t ram) {
    const Cartridge c = cartridgeFrom(header, 8 * kUnit, 16 * kChrUnit);
    Board board = boardFor(c);
    Bytes prgRam(ram);
    std::vector<bool> raised;
    arm(board, c, prgRam, 0);
    EXPECT_EQ(mmc3Of(board).irqCounter, 0x80);
    clockByA12(board, c, prgRam);
    EXPECT_EQ(mmc3Of(board).irqCounter, 0);
    raised.push_back(boardIrqAsserted(board));
    acknowledge(board, c, prgRam);
    EXPECT_FALSE(boardIrqAsserted(board));
    clockByA12(board, c, prgRam);
    EXPECT_EQ(mmc3Of(board).irqCounter, 0);
    raised.push_back(boardIrqAsserted(board));
    acknowledge(board, c, prgRam);
    arm(board, c, prgRam, 2);
    for (const std::uint8_t expected : std::initializer_list<std::uint8_t>{2, 1, 0}) {
      clockByA12(board, c, prgRam);
      EXPECT_EQ(mmc3Of(board).irqCounter, expected);
      raised.push_back(boardIrqAsserted(board));
    }
    return raised;
  };
  // The MMC6: the reload of zero after the counter reached zero raises nothing.
  EXPECT_EQ(run(boardNes2Header(4, 8, 16, 1, 4), 1024),
            (std::vector<bool>{true, false, false, false, true}));
  // The alternate revision likewise.
  EXPECT_EQ(run(boardNes2Header(4, 8, 16, 4), 0),
            (std::vector<bool>{true, false, false, false, true}));
  // The Sharp chip raises again.
  EXPECT_EQ(run(boardNes2Header(4, 8, 16, 0), 0),
            (std::vector<bool>{true, true, false, false, true}));
}

TEST(Mmc6Board, TheBanksAndTheLinesAreTheMmc3s) {
  // "MMC6", Banks: "see MMC3 for full details".
  const Bytes image = markedImage(boardNes2Header(4, 8, 16, 1, 4), 16, 128);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(1024);
  select(board, c, prgRam, 6, 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  (void)writeCpu(board, c, 0x8000, 0x46, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1E}));
  EXPECT_EQ(linesAt(board, c), (Lines{F, T, F, T}));
  (void)writeCpu(board, c, 0xA000, 1, prgRam);
  EXPECT_EQ(linesAt(board, c), (Lines{F, F, T, T}));
}

TEST(Mmc6Board, BlarggsMmc6ProgramPassesUnderSubmapper1) {
  // blargg's mmc3_test, 6-MMC6.s: "Tests MMC6-specific behavior".
  const std::string relative = "mmc3_test/6-MMC6.nes";
  const std::optional<RomResult> result = runProgram(relative, 1);
  if (!result) return;
  EXPECT_TRUE(result->reported) << relative << " did not report within " << kGuardFrames
                                << " frames\n--- text ---\n" << result->text << "\n------------";
  if (!result->reported) return;
  EXPECT_TRUE(result->passed) << relative << " reports a failure after " << result->frames
                              << " frames\n--- text ---\n" << result->text << "\n------------";
}

// ---- Mmc3BoardsMachine ----

TEST(Mmc3BoardsMachine, AProgramReachesFourNametablesThroughTheDataPort) {
  // "Mirroring", 4-Screen and Vertical; "PPU registers", PPUDATA's read buffer.
  const Bytes program = fourNametablesProgram();
  ASSERT_EQ(program.size(), 146u);
  Nes four(NesConfig{.rom = programImage(boardHeader(4, 8, 8, false, false, true), 16, program)});
  four.run(4 * kFrame);
  EXPECT_EQ(zeroPage(four), (std::array<std::uint8_t, 4>{0x11, 0x22, 0x33, 0x44}));
  EXPECT_TRUE(std::all_of(four.state().ppu.ciram.begin(), four.state().ppu.ciram.end(),
                          [](std::uint8_t byte) { return byte == 0; }));
  const Mmc3& chip = mmc3Of(four.state().board);
  EXPECT_EQ(chip.fourScreenRam[0x000], 0x11);
  EXPECT_EQ(chip.fourScreenRam[0x400], 0x22);
  EXPECT_EQ(chip.fourScreenRam[0x800], 0x33);
  EXPECT_EQ(chip.fourScreenRam[0xC00], 0x44);

  // The register's power-on arrangement, vertical, on the console's 2 KB.
  Nes two(NesConfig{.rom = programImage(boardHeader(4, 8, 8), 16, program)});
  two.run(4 * kFrame);
  EXPECT_EQ(zeroPage(two), (std::array<std::uint8_t, 4>{0x33, 0x44, 0x33, 0x44}));
  EXPECT_EQ(two.state().ppu.ciram[0x000], 0x33);
  EXPECT_EQ(two.state().ppu.ciram[0x400], 0x44);
  EXPECT_EQ(mmc3Of(two.state().board).fourScreenRam, Mmc3{}.fourScreenRam);
}

TEST(Mmc3BoardsMachine, TxsromsNametablesFollowTheBankRegisters) {
  // "INES Mapper 118", Registers: the 2 KB banks.
  const Bytes program = txsromProgram();
  ASSERT_EQ(program.size(), 156u);
  Nes m(NesConfig{.rom = programImage(boardHeader(118, 8, 16), 16, program)});
  m.run(4 * kFrame);
  EXPECT_EQ(zeroPage(m), (std::array<std::uint8_t, 4>{0x11, 0x33, 0x33, 0x11}));
  EXPECT_EQ(m.state().ppu.ciram[0x000], 0x11);
  EXPECT_EQ(m.state().ppu.ciram[0x400], 0x33);
}

TEST(Mmc3BoardsMachine, TqromsRamTakesTheDataPortsWritesAndItsRomDoesNot) {
  // "INES Mapper 119", Bank data.
  const Bytes program = tqromProgram();
  ASSERT_EQ(program.size(), 118u);
  Nes m(NesConfig{.rom = programImage(boardHeader(119, 8, 8), 16, program)});
  m.run(4 * kFrame);
  EXPECT_EQ(m.state().ram[0], 0x77);
  EXPECT_EQ(m.state().ram[1], 0x01);
  EXPECT_EQ(m.state().ram[2], 0x01);
  EXPECT_EQ(m.state().chrRam[0], 0x77);
}

TEST(Mmc3BoardsMachine, AnMmc6CartridgeKeepsItsSaveInItsKilobyte) {
  // "MMC6", Banks and PRG RAM protect; the machine page's save observer.
  const Bytes image = programImage(boardNes2Header(4, 16, 32, 1, 0, 0, 4, true), 32,
                                   kMmc6SaveProgram);
  Nes m(NesConfig{.rom = image});
  SaveCount saves;
  m.setSaveObserver(&saves);
  EXPECT_EQ(m.saveDataSize(), 1024u);
  m.run(kFrame);
  EXPECT_EQ(m.state().prgRam[0x000], 0x5A);
  EXPECT_EQ(m.state().prgRam[0x1FF], 0xA5);
  EXPECT_GE(saves.reports, 1);
  ASSERT_EQ(saves.last.size(), 1024u);
  EXPECT_EQ(saves.last[0], 0x5A);

  // An iNES image with the submapper named over it: the first kilobyte of 8 KB.
  const Bytes ines = programImage(boardHeader(4, 16, 32, false, true), 32, kMmc6SaveProgram);
  Nes named(NesConfig{.rom = ines, .submapper = std::uint8_t{1}});
  EXPECT_EQ(named.saveDataSize(), 8192u);
  named.run(kFrame);
  EXPECT_EQ(named.state().prgRam[0], 0x5A);
  // Under the default the MMC3's protect register keeps bits 7 and 6 of $30: none.
  Nes plain(NesConfig{.rom = ines});
  plain.run(kFrame);
  EXPECT_EQ(plain.state().prgRam[0], 0);
}

TEST(Mmc3BoardsMachine, TheConfigsOverridesBuildEachWiring) {
  // Z14; the overrides in cartridge.h, as the player's six switches pass them.
  Nes four(NesConfig{.rom = programImage(boardHeader(4, 8, 8), 16, fourNametablesProgram()),
                     .mirroring = Mirroring::FourScreen});
  four.run(4 * kFrame);
  EXPECT_EQ(zeroPage(four), (std::array<std::uint8_t, 4>{0x11, 0x22, 0x33, 0x44}));

  Nes txsrom(NesConfig{.rom = programImage(boardHeader(4, 8, 16), 16, txsromProgram()),
                       .mapper = std::uint16_t{118}});
  txsrom.run(4 * kFrame);
  EXPECT_EQ(zeroPage(txsrom), (std::array<std::uint8_t, 4>{0x11, 0x33, 0x33, 0x11}));

  const Bytes tqrom = programImage(boardHeader(4, 8, 8), 16, tqromProgram());
  Nes inferred(NesConfig{.rom = tqrom, .mapper = std::uint16_t{119}});
  inferred.run(4 * kFrame);
  EXPECT_EQ(inferred.state().ram[0], 0x77);
  Nes named(NesConfig{.rom = tqrom, .mapper = std::uint16_t{119},
                      .chrRamBytes = std::size_t{8192}});
  named.run(4 * kFrame);
  EXPECT_EQ(named.state().ram[0], 0x77);

  Nes mmc6(NesConfig{.rom = programImage(boardHeader(4, 16, 32, false, true), 32,
                                         kMmc6SaveProgram),
                     .submapper = std::uint8_t{1}});
  mmc6.run(2 * kFrame);
  EXPECT_EQ(mmc6.state().prgRam[0], 0x5A);

  const Bytes plain = authoredImage(boardHeader(4, 8, 16), 8 * kUnit, 16 * kChrUnit);
  EXPECT_EQ(Nes(NesConfig{.rom = plain, .battery = true}).saveDataSize(), 8192u);
  const Bytes dragonWars =
      authoredImage(boardHeader(4, 16, 16, false, true, true), 16 * kUnit, 16 * kChrUnit);
  EXPECT_EQ(Nes(NesConfig{.rom = dragonWars, .battery = false}).saveDataSize(), 0u);
  EXPECT_EQ(Nes(NesConfig{.rom = dragonWars, .prgRamBytes = std::size_t{0}}).saveDataSize(), 0u);

  EXPECT_THROW(
      {
        try {
          Nes refused(NesConfig{.rom = plain, .mirroring = Mirroring::Other});
        } catch (const std::invalid_argument& refusal) {
          EXPECT_EQ(std::string(refusal.what()), kOtherRefusal);
          throw;
        }
      },
      std::invalid_argument);
}

}  // namespace
