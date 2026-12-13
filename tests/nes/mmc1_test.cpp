#include "neasant/mappers/mmc1.h"
#include "neasant/mappers/nrom.h"
#include "neasant/mappers/uxrom.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "authored_image.h"
#include "rom_harness.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#ifndef NEASANT_NES_TEST_ROMS
#define NEASANT_NES_TEST_ROMS ""
#endif

// MMC1 on the pins and on the machine, and two programs run on it. Each case names the
// NESdev wiki page and section it is read from, "MMC1", "NES 2.0 submappers",
// "Mirroring", "iNES" and "Cartridge connector", or the program's source file.

namespace {

using neasant::Board;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::BusAccess;
using neasant::BusObserver;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::dotEntry;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Mmc1;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::Nrom;
using neasant::PpuPins;
using neasant::Region;
using neasant::SaveObserver;
using neasant::Uxrom;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::chrAt;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::loadRom;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::PictureKeeper;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;

constexpr std::size_t kBank = 16384;
constexpr std::size_t kChrBank = 4096;

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The prefix every refusal of a mapper that is not built opens with.
constexpr std::string_view kNotBuilt = " is not built; the boards built are 0 (NROM)";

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

// A CPU read on the pins with the data lines holding $5A beforehand, so a read the
// board leaves alone shows it.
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

// The pattern byte a PPU read answers.
std::uint8_t chrByte(Board& board, const Cartridge& cartridge, std::uint16_t address,
                     std::span<std::uint8_t> chrRam) {
  return readPpu(board, cartridge, address, chrRam).second.data;
}

// An iNES header naming mapper 1 with `prgUnits` 16 KB banks and `chrUnits` 8 KB of CHR
// ROM (0 for CHR RAM), horizontal mirroring and byte 8 zero, the library's shape.
Header mmc1Header(std::uint8_t prgUnits, std::uint8_t chrUnits, bool battery = false) {
  return inesHeader({.prgUnits = prgUnits, .chrUnits = chrUnits, .mapper = 1, .battery = battery});
}

// An image under `header` of `banks` 16 KB PRG banks and `chrBanks4` 4 KB CHR ROM banks,
// each marked: PRG bank b holds $10 + b at its offset 0 and $40 + b at its offset $3FFF
// unless the vectors are kept; CHR bank k holds $60 + k at its offset 0 and $80 + k at its
// offset $FFF.
Bytes markedImage(const Header& header, std::size_t banks, std::size_t chrBanks4,
                  std::uint16_t entry = 0x8000, bool keepVectors = false) {
  Bytes image = authoredImage(header, banks * kBank, chrBanks4 * kChrBank, entry);
  for (std::size_t b = 0; b < banks; ++b) {
    prgAt(image, b * kBank) = static_cast<std::uint8_t>(0x10 + b);
    if (!keepVectors) prgAt(image, b * kBank + 0x3FFF) = static_cast<std::uint8_t>(0x40 + b);
  }
  for (std::size_t k = 0; k < chrBanks4; ++k) {
    chrAt(image, banks * kBank, k * kChrBank) = static_cast<std::uint8_t>(0x60 + k);
    chrAt(image, banks * kBank, k * kChrBank + 0xFFF) = static_cast<std::uint8_t>(0x80 + k);
  }
  return image;
}

// The MMC1 a board holds.
const Mmc1& mmc1Of(const Board& board) {
  return std::get<Mmc1>(board);
}

// The cycle the CPU spends between two stores, its next opcode fetch at the least: a read
// of $0000, which the board answers false, so the next write is not on the cycle after a
// write.
void tick(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam) {
  EXPECT_EQ(readCpu(board, cartridge, 0x0000, prgRam), (CpuAnswer{false, 0x5A}));
}

// One write to the serial port carrying `bit`, then a tick.
void writeBit(Board& board, const Cartridge& cartridge, std::uint16_t address, std::uint8_t bit,
              std::span<std::uint8_t> prgRam) {
  EXPECT_TRUE(writeCpu(board, cartridge, address, bit, prgRam));
  tick(board, cartridge, prgRam);
}

// The five writes that load `value` into the register `address` selects, bit 0 first
// (NESdev wiki, "MMC1", Interface).
void load(Board& board, const Cartridge& cartridge, std::uint16_t address, std::uint8_t value,
          std::span<std::uint8_t> prgRam) {
  for (unsigned bit = 0; bit < 5; ++bit) {
    writeBit(board, cartridge, address, static_cast<std::uint8_t>((value >> bit) & 1u), prgRam);
  }
}

// A write of $80 to $8000, then a tick (NESdev wiki, "MMC1", Load register).
void resetPort(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam) {
  EXPECT_TRUE(writeCpu(board, cartridge, 0x8000, 0x80, prgRam));
  tick(board, cartridge, prgRam);
}

// An address alone on the PPU's lines, with neither strobe low, as the chip presents it
// when the lines change.
PpuPins presentPpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
                   std::span<std::uint8_t> chrRam) {
  PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
  (void)boardPpuAccess(board, cartridge, pins, chrRam);
  return pins;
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

// An image of eight banks with its vectors kept and its program at $C100, in the fixed
// last bank's offset $100.
Bytes programImage(const Header& header, const Bytes& program) {
  Bytes image = markedImage(header, 8, 0, 0xC100, true);
  placeProgram(image, 7 * kBank + 0x100, program);
  return image;
}

// The program of NESdev wiki, "MMC1", Interface, its first example: bank 3 loaded into the
// PRG bank register five writes to $E000 with LSR between, its marker stored at $00, then
// 2 into CHR bank 0 through $A000, then the port reset through $8000, then a loop:
//   LDA #3; (STA $E000; LSR) x4; STA $E000; LDA $8000; STA $00;
//   LDA #2; (STA $A000; LSR) x4; STA $A000; LDA #$80; STA $8000; JMP $C134
Bytes loadingImage() {
  const Bytes program{0xA9, 0x03,
                      0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0, 0x4A,
                      0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0,
                      0xAD, 0x00, 0x80, 0x85, 0x00,
                      0xA9, 0x02,
                      0x8D, 0x00, 0xA0, 0x4A, 0x8D, 0x00, 0xA0, 0x4A, 0x8D, 0x00, 0xA0, 0x4A,
                      0x8D, 0x00, 0xA0, 0x4A, 0x8D, 0x00, 0xA0,
                      0xA9, 0x80, 0x8D, 0x00, 0x80,
                      0x4C, 0x34, 0xC1};
  return programImage(mmc1Header(8, 0), program);
}

// A bus observer counting the CPU's writes to $4016, the controllers' strobe.
struct StrobeCounter final : BusObserver {
  int writes = 0;
  void access(const BusAccess& access) override {
    if (access.write && access.address == 0x4016 &&
        access.source == neasant::AccessSource::Cpu) {
      ++writes;
    }
  }
};

// A save observer keeping the last save handed over and counting the reports.
struct SaveKeeper final : SaveObserver {
  int reports = 0;
  Bytes last;
  void changed(std::span<const std::uint8_t> save) override {
    ++reports;
    last.assign(save.begin(), save.end());
  }
};

// ---- Mmc1Board ----

TEST(Mmc1Board, BoardForRefusals) {
  // NESdev wiki, "MMC1": the infobox, the board table, SxROM connection variants, Summary
  // and SZROM; "NES 2.0 submappers", 001; "iNES", Flags 8; "NES 2.0", bytes 9-11.
  const std::string prgShape =
      "MMC1 carries 16 KB to 512 KB of PRG ROM in 16 KB banks; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(0, 1), 0, 8192)), prgShape + "0 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                nes2Header({.prgSize = 64, .chrSize = 0, .mapper = 1, .chrRamShift = 7}),
                64 * kBank, 0)),
            prgShape + "1048576 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                nes2Header({.prgSize = 0xF35, .chrSize = 0, .mapper = 1, .chrRamShift = 7}),
                24576, 0)),
            prgShape + "24576 bytes");

  const std::string chrShape =
      "MMC1 carries 8, 16, 32, 64 or 128 KB of CHR, ROM or RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(8, 32), 8 * kBank, 262144)),
            chrShape + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(8, 3), 8 * kBank, 24576)),
            chrShape + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(8, 1), 8 * kBank, 8192,
                                       {.chrRamBytes = std::size_t{8192}})),
            chrShape + "8192 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 1}),
                                       8 * kBank, 0)),
            chrShape + "0 bytes of CHR ROM and 0 of CHR RAM");

  const std::string ramShape = "MMC1's boards carry 0, 8, 16 or 32 KB of PRG RAM; the header "
                               "declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 1,
                                                   .prgRamShift = 6, .chrRamShift = 7}),
                                       8 * kBank, 0)),
            ramShape + "4096 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(8, 0), 8 * kBank, 0,
                                       {.prgRamBytes = std::size_t{3000}})),
            ramShape + "3000 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 1, .prgRamUnits = 3}),
                8 * kBank, 0)),
            ramShape + "24576 bytes");

  const std::string outer = "MMC1 banks 512 KB of PRG ROM through a CHR line, on a board with "
                            "8 KB of CHR; the header declares 16384 bytes of CHR ROM and 0 of "
                            "CHR RAM";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(32, 2), 32 * kBank, 16384)), outer);
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 32, .chrSize = 2, .mapper = 1}),
                                       32 * kBank, 16384)),
            outer);
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 2, .mapper = 1,
                                                   .prgRamShift = 9}),
                                       8 * kBank, 16384)),
            "MMC1 banks 32 KB of PRG RAM through two CHR lines, on a board with 8 KB of CHR; "
            "the header declares 16384 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 1,
                                                   .prgRamShift = 8}),
                                       8 * kBank, 131072)),
            "MMC1 banks 16 KB of PRG RAM through a CHR line, on a board with at most 64 KB of "
            "CHR; the header declares 131072 bytes of CHR ROM and 0 of CHR RAM");

  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(8, 0), 8 * kBank, 0,
                                       {.mirroring = Mirroring::FourScreen})),
            "MMC1 has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 1, .alternativeNametables = true}),
                8 * kBank, 0)),
            "MMC1 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");

  const auto submapper = [](std::uint8_t number) {
    return cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 1,
                                     .submapper = number, .chrRamShift = 7}),
                         8 * kBank, 0);
  };
  EXPECT_EQ(boardRefusal(submapper(3)),
            "submapper 3 of mapper 1 is the MMC1A, mapper 155, which is not built");
  EXPECT_EQ(boardRefusal(submapper(5)),
            "submapper 5 of mapper 1 (SEROM, SHROM and SH1ROM) carries 32 KB of PRG ROM "
            "unbanked; the header declares 131072 bytes");
  EXPECT_EQ(boardRefusal(submapper(6)), "submapper 6 of mapper 1 (2ME) is not built");
  EXPECT_EQ(boardRefusal(submapper(7)), "submapper 7 of mapper 1 (KS-7058) is not built");
  EXPECT_EQ(boardRefusal(submapper(8)), "submapper 8 is not one of mapper 1's");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc1Header(8, 0), 8 * kBank, 0,
                                       {.submapper = std::uint8_t{6}})),
            "submapper 6 of mapper 1 (2ME) is not built");

  const std::string mapper255 =
      boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kBank, 8192));
  EXPECT_TRUE(mapper255.starts_with("mapper 255" + std::string(kNotBuilt))) << mapper255;
  EXPECT_NE(mapper255.find("1 (MMC1)"), std::string::npos) << mapper255;
  const std::string mapper155 =
      boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 155}),
                                 8 * kBank, 0));
  EXPECT_TRUE(mapper155.starts_with("mapper 155" + std::string(kNotBuilt))) << mapper155;
}

TEST(Mmc1Board, BoardForAcceptsEveryShape) {
  // NESdev wiki, "MMC1", the board table and Summary; "NES 2.0 submappers", 001; the
  // library's mapper-1 shapes, the clone's one-bank demo and its five-bank build.
  const auto ines = [](std::uint8_t prg, std::uint8_t chr, bool battery = false) {
    return cartridgeFrom(mmc1Header(prg, chr, battery), prg * kBank, chr * std::size_t{8192});
  };
  const auto nes2 = [](std::uint16_t prg, std::uint16_t chr, std::uint8_t ramShift,
                       std::uint8_t submapper = 0) {
    return cartridgeFrom(nes2Header({.prgSize = prg, .chrSize = chr, .mapper = 1,
                                     .submapper = submapper, .prgRamShift = ramShift,
                                     .chrRamShift = static_cast<std::uint8_t>(chr == 0 ? 7 : 0)}),
                         prg * kBank, chr * std::size_t{8192});
  };
  const std::vector<Cartridge> shapes{
      ines(2, 2),  ines(2, 16), ines(4, 2),  ines(8, 0),  ines(8, 1),  ines(8, 4),
      ines(8, 16), ines(16, 0), ines(16, 8), ines(32, 0), ines(1, 0),  ines(5, 0),
      ines(8, 0, true),
      nes2(8, 0, 8),       // SOROM
      nes2(32, 0, 9),      // SXROM
      nes2(8, 8, 8),       // SZROM
      nes2(2, 4, 0, 5),    // SEROM, SHROM, SH1ROM
      nes2(8, 0, 7, 1),  nes2(8, 0, 7, 2), nes2(8, 0, 7, 4),
      nes2(8, 0, 0),       // no PRG RAM
      nes2(32, 0, 8),      // 512 KB with 16 KB of PRG RAM
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Mmc1>(board));
    EXPECT_EQ(mmc1Of(board), Mmc1{});
  }
}

TEST(Mmc1Board, PowerOnFixesTheLastBankWithEverythingElseClear) {
  // NESdev wiki, "MMC1", Control and its power-on note; Banks.
  const Mmc1 fresh{};
  EXPECT_EQ(fresh.shift, 0);
  EXPECT_EQ(fresh.shiftCount, 0);
  EXPECT_EQ(fresh.control, 0x0C);
  EXPECT_EQ(fresh.chrBank0, 0);
  EXPECT_EQ(fresh.chrBank1, 0);
  EXPECT_EQ(fresh.prgBank, 0);
  EXPECT_FALSE(fresh.wroteLastCycle);
  EXPECT_FALSE(fresh.ppuA12);

  const Bytes image = markedImage(mmc1Header(8, 16), 8, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x40}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x47}));
  EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x60);
  EXPECT_EQ(chrByte(board, c, 0x0FFF, chrRam), 0x80);
  EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x61);
  EXPECT_EQ(chrByte(board, c, 0x1FFF, chrRam), 0x81);
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenLower);
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  tick(board, c, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
}

TEST(Mmc1Board, FiveWritesLoadTheRegisterBitsFourteenAndThirteenSelect) {
  // NESdev wiki, "MMC1", Interface (both examples) and Load register.
  const Bytes image = markedImage(mmc1Header(8, 16), 8, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  load(board, c, 0x9FFF, 0x1E, prgRam);
  EXPECT_EQ(mmc1Of(board).control, 0x1E);
  EXPECT_EQ(mmc1Of(board).shift, 0);
  EXPECT_EQ(mmc1Of(board).shiftCount, 0);
  load(board, c, 0xBFFF, 0x15, prgRam);
  EXPECT_EQ(mmc1Of(board).chrBank0, 0x15);
  EXPECT_EQ(mmc1Of(board).shiftCount, 0);
  load(board, c, 0xDFFF, 0x0A, prgRam);
  EXPECT_EQ(mmc1Of(board).chrBank1, 0x0A);
  EXPECT_EQ(mmc1Of(board).shiftCount, 0);
  load(board, c, 0xF000, 0x06, prgRam);
  EXPECT_EQ(mmc1Of(board).prgBank, 6);
  EXPECT_EQ(mmc1Of(board).shift, 0);
  EXPECT_EQ(mmc1Of(board).shiftCount, 0);

  // $16's bits, low first, each at another address; the fifth address selects.
  writeBit(board, c, 0x8765, 0, prgRam);
  writeBit(board, c, 0xFACE, 1, prgRam);
  writeBit(board, c, 0xBA11, 1, prgRam);
  writeBit(board, c, 0xAD2E, 0, prgRam);
  writeBit(board, c, 0xEAD5, 1, prgRam);
  EXPECT_EQ(mmc1Of(board).prgBank, 0x16);
  EXPECT_EQ(mmc1Of(board).control, 0x1E);
  EXPECT_EQ(mmc1Of(board).chrBank1, 0x0A);

  for (int i = 0; i < 3; ++i) writeBit(board, c, 0x8000, 1, prgRam);
  EXPECT_EQ(mmc1Of(board).shift, 7);
  EXPECT_EQ(mmc1Of(board).shiftCount, 3);
  EXPECT_EQ(mmc1Of(board).control, 0x1E);
  writeBit(board, c, 0x8000, 0, prgRam);
  writeBit(board, c, 0x8000, 0, prgRam);
  EXPECT_EQ(mmc1Of(board).control, 0x07);
  EXPECT_EQ(mmc1Of(board).shiftCount, 0);
}

TEST(Mmc1Board, BitSevenClearsThePortAndFixesTheLastBank) {
  // NESdev wiki, "MMC1", Load register and Reset: "The CHR bank mode and nametable
  // arrangement are not altered".
  const Bytes image = markedImage(mmc1Header(8, 16), 8, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  load(board, c, 0xF000, 5, prgRam);
  load(board, c, 0x9FFF, 0x13, prgRam);
  writeBit(board, c, 0x8000, 1, prgRam);
  writeBit(board, c, 0x8000, 1, prgRam);
  resetPort(board, c, prgRam);
  EXPECT_EQ(mmc1Of(board).shift, 0);
  EXPECT_EQ(mmc1Of(board).shiftCount, 0);
  EXPECT_EQ(mmc1Of(board).control, 0x1F);
  EXPECT_EQ(mmc1Of(board).prgBank, 5);
  EXPECT_EQ(mmc1Of(board).chrBank0, 0);
  EXPECT_EQ(mmc1Of(board).chrBank1, 0);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  EXPECT_TRUE(writeCpu(board, c, 0xE000, 0xFF, prgRam));
  EXPECT_EQ(mmc1Of(board).control, 0x1F);
}

TEST(Mmc1Board, AWriteOnTheCycleAfterAWriteIsIgnoredButItsResetIsNot) {
  // NESdev wiki, "MMC1", Consecutive-cycle writes, including "even if that first write
  // does not target the serial port".
  const Bytes image = markedImage(mmc1Header(8, 0), 8, 0);
  const Cartridge c = makeCartridge(image);
  Bytes prgRam(c.prgRamBytes);

  Board a = boardFor(c);
  EXPECT_TRUE(writeCpu(a, c, 0x8000, 1, prgRam));
  EXPECT_TRUE(mmc1Of(a).wroteLastCycle);
  EXPECT_EQ(mmc1Of(a).shiftCount, 1);
  EXPECT_TRUE(writeCpu(a, c, 0x8000, 1, prgRam));
  EXPECT_EQ(mmc1Of(a).shiftCount, 1);
  tick(a, c, prgRam);
  EXPECT_FALSE(mmc1Of(a).wroteLastCycle);
  EXPECT_TRUE(writeCpu(a, c, 0x8000, 1, prgRam));
  EXPECT_EQ(mmc1Of(a).shiftCount, 2);

  Board b = boardFor(c);
  load(b, c, 0x9FFF, 1, prgRam);
  EXPECT_TRUE(writeCpu(b, c, 0x9FFF, 0, prgRam));
  EXPECT_EQ(mmc1Of(b).shiftCount, 1);
  EXPECT_TRUE(writeCpu(b, c, 0x9FFF, 0x80, prgRam));
  EXPECT_EQ(mmc1Of(b).shiftCount, 0);
  EXPECT_EQ(mmc1Of(b).control, 0x0D);

  Board d = boardFor(c);
  EXPECT_FALSE(writeCpu(d, c, 0x2007, 0x33, prgRam));
  EXPECT_TRUE(writeCpu(d, c, 0x8000, 1, prgRam));
  EXPECT_EQ(mmc1Of(d).shiftCount, 0);
  tick(d, c, prgRam);
  EXPECT_TRUE(writeCpu(d, c, 0x8000, 1, prgRam));
  EXPECT_EQ(mmc1Of(d).shiftCount, 1);

  Board e = boardFor(c);
  EXPECT_TRUE(writeCpu(e, c, 0x8000, 1, prgRam));
  (void)readCpu(e, c, 0x8000, prgRam);
  EXPECT_TRUE(writeCpu(e, c, 0x8000, 1, prgRam));
  EXPECT_EQ(mmc1Of(e).shiftCount, 2);
}

TEST(Mmc1Board, ThePrgModesSelectTheBanks) {
  // NESdev wiki, "MMC1", Control and PRG bank; the bank count's wrap, "Mirroring", Memory
  // Mirroring.
  {
    const Bytes image = markedImage(mmc1Header(8, 0), 8, 0);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    load(board, c, 0xF000, 5, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
    EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x45}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
    EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x47}));
    load(board, c, 0x9FFF, 0x08, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x15}));
    load(board, c, 0x9FFF, 0x00, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x14}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x15}));
    load(board, c, 0x9FFF, 0x04, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x14}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x15}));
    load(board, c, 0x9FFF, 0x00, prgRam);
    load(board, c, 0xF000, 7, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x16}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
    load(board, c, 0x9FFF, 0x0C, prgRam);
    load(board, c, 0xF000, 9, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x11}));
  }
  {
    const Bytes image = markedImage(mmc1Header(2, 0), 2, 0);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
    load(board, c, 0xF000, 3, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x11}));
    load(board, c, 0x9FFF, 0x00, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  }
  {
    const Bytes image = markedImage(mmc1Header(1, 0), 1, 0);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    for (const std::uint8_t control : std::array<std::uint8_t, 4>{0x0C, 0x08, 0x04, 0x00}) {
      for (const std::uint8_t bank : std::array<std::uint8_t, 2>{0, 1}) {
        load(board, c, 0x9FFF, control, prgRam);
        load(board, c, 0xF000, bank, prgRam);
        EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
        EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
      }
    }
  }
}

TEST(Mmc1Board, FiveBanksWrapAtTheFilesEnd) {
  // The bank count's wrap ("Mirroring", Memory Mirroring) and the fixed bank the file's
  // last, as blargg's five-bank multi-test build needs (build_rom.s, std_reset).
  const Bytes image = markedImage(mmc1Header(5, 0), 5, 0);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x14}));
  load(board, c, 0xF000, 3, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  load(board, c, 0xF000, 6, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x11}));
  load(board, c, 0xF000, 4, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x14}));
  load(board, c, 0x9FFF, 0x08, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x14}));
  load(board, c, 0x9FFF, 0x00, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x14}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
}

TEST(Mmc1Board, SubmapperFiveIsUnbanked) {
  // "NES 2.0 submappers", 001: 5; NESdev wiki, "MMC1", SEROM, SHROM and SH1ROM.
  const Bytes image = markedImage(
      nes2Header({.prgSize = 2, .chrSize = 4, .mapper = 1, .submapper = 5}), 2, 8);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x40}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x41}));
  load(board, c, 0xF000, 1, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(mmc1Of(board).prgBank, 1);
  load(board, c, 0x9FFF, 0x00, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  load(board, c, 0x9FFF, 0x10, prgRam);
  load(board, c, 0xDFFF, 7, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x67);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
}

TEST(Mmc1Board, EightKbChrModeBanksThePairTheEvenBitsName) {
  // NESdev wiki, "MMC1", CHR bank 0 ("low bit ignored in 8 KiB mode") and CHR bank 1
  // ("ignored in 8 KiB mode").
  const Bytes image = markedImage(mmc1Header(8, 16), 8, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  load(board, c, 0xBFFF, 5, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x64);
  EXPECT_EQ(chrByte(board, c, 0x0FFF, chrRam), 0x84);
  EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x65);
  EXPECT_EQ(chrByte(board, c, 0x1FFF, chrRam), 0x85);
  load(board, c, 0xDFFF, 9, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x64);
  EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x65);
  load(board, c, 0xBFFF, 0x1F, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x7E);
  EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x7F);
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0x99, chrRam).first);
  EXPECT_EQ(c.chrRom[0], 0x60);
}

TEST(Mmc1Board, FourKbChrModeBanksTheTwoHalves) {
  // NESdev wiki, "MMC1", Control bit 4; CHR bank 0 and CHR bank 1.
  const Bytes image = markedImage(mmc1Header(8, 16), 8, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  load(board, c, 0x9FFF, 0x1C, prgRam);
  load(board, c, 0xBFFF, 3, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x63);
  EXPECT_EQ(chrByte(board, c, 0x0FFF, chrRam), 0x83);
  load(board, c, 0xDFFF, 31, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x7F);
  EXPECT_EQ(chrByte(board, c, 0x1FFF, chrRam), 0x9F);
  load(board, c, 0xDFFF, 0, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x60);
  load(board, c, 0xBFFF, 0x1F, prgRam);
  EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x7F);
}

TEST(Mmc1Board, TheChrRegistersKeepTheBitsTheChrHas) {
  // NESdev wiki, "MMC1", CHR bank 0: "ANDed with 1" on 8 KB; Summary: the lines each CHR
  // size has.
  {
    const Bytes image = markedImage(mmc1Header(8, 4), 8, 8);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    Bytes chrRam(c.chrRamBytes);
    load(board, c, 0x9FFF, 0x1C, prgRam);
    load(board, c, 0xBFFF, 0x0B, prgRam);
    EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x63);
    load(board, c, 0x9FFF, 0x0C, prgRam);
    EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x62);
    EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x63);
  }
  {
    const Bytes image = markedImage(mmc1Header(8, 2), 8, 4);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    Bytes chrRam(c.chrRamBytes);
    load(board, c, 0x9FFF, 0x1C, prgRam);
    load(board, c, 0xDFFF, 0x1D, prgRam);
    EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0x61);
  }
  {
    const Bytes image = markedImage(mmc1Header(8, 0), 8, 0);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    Bytes chrRam(c.chrRamBytes);
    load(board, c, 0x9FFF, 0x1C, prgRam);
    load(board, c, 0xBFFF, 1, prgRam);
    load(board, c, 0xDFFF, 0, prgRam);
    EXPECT_TRUE(writePpu(board, c, 0x0000, 0xA1, chrRam).first);
    EXPECT_EQ(chrRam[0x1000], 0xA1);
    EXPECT_TRUE(writePpu(board, c, 0x1005, 0xB2, chrRam).first);
    EXPECT_EQ(chrRam[5], 0xB2);
    EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0xA1);
    load(board, c, 0xDFFF, 0x10, prgRam);
    EXPECT_EQ(chrByte(board, c, 0x1005, chrRam), 0xB2);
    load(board, c, 0xDFFF, 1, prgRam);
    EXPECT_EQ(chrByte(board, c, 0x1000, chrRam), 0xA1);
  }
}

TEST(Mmc1Board, TheArrangementFollowsTheControlRegister) {
  // NESdev wiki, "MMC1", Control bits 1-0; "Mirroring", Single-Screen, Horizontal and
  // Vertical; "Cartridge connector", CIRAM A10 and /CE. The header's vertical bit is not
  // consulted.
  const Bytes image = markedImage(
      inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 1, .verticalMirroring = true}), 8, 0);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  const auto lines = [&] {
    std::array<bool, 4> a10{};
    for (std::size_t table = 0; table < 4; ++table) {
      const auto [answered, pins] =
          readPpu(board, c, static_cast<std::uint16_t>(0x2000 + table * 0x400), chrRam);
      EXPECT_FALSE(answered);
      EXPECT_TRUE(pins.ciramEnable);
      EXPECT_EQ(pins.data, 0x5A);
      a10[table] = pins.ciramA10;
    }
    return a10;
  };
  EXPECT_EQ(lines(), (std::array<bool, 4>{false, false, false, false}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenLower);
  load(board, c, 0x9FFF, 0x0D, prgRam);
  EXPECT_EQ(lines(), (std::array<bool, 4>{true, true, true, true}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenUpper);
  load(board, c, 0x9FFF, 0x0E, prgRam);
  EXPECT_EQ(lines(), (std::array<bool, 4>{false, true, false, true}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  load(board, c, 0x9FFF, 0x0F, prgRam);
  EXPECT_EQ(lines(), (std::array<bool, 4>{false, false, true, true}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  EXPECT_FALSE(readPpu(board, c, 0x1000, chrRam).second.ciramEnable);
  EXPECT_TRUE(readPpu(board, c, 0x3000, chrRam).second.ciramEnable);
}

TEST(Mmc1Board, ThePrgRamWindowFollowsBitFourOfThePrgBank) {
  // NESdev wiki, "MMC1", PRG bank and ASIC Revisions: the MMC1B's PRG RAM disable.
  {
    const Bytes image = markedImage(mmc1Header(8, 4), 8, 8);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_EQ(prgRam.size(), 8192u);
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
    tick(board, c, prgRam);
    EXPECT_EQ(prgRam[0], 0x41);
    EXPECT_TRUE(writeCpu(board, c, 0x7FFF, 0x42, prgRam));
    tick(board, c, prgRam);
    EXPECT_EQ(prgRam[8191], 0x42);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
    EXPECT_EQ(readCpu(board, c, 0x7FFF, prgRam), (CpuAnswer{true, 0x42}));
    EXPECT_EQ(readCpu(board, c, 0x4020, prgRam), (CpuAnswer{false, 0x5A}));
    EXPECT_EQ(readCpu(board, c, 0x5FFF, prgRam), (CpuAnswer{false, 0x5A}));
    load(board, c, 0xF000, 0x10, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
    EXPECT_FALSE(writeCpu(board, c, 0x6000, 0x99, prgRam));
    EXPECT_EQ(prgRam[0], 0x41);
    EXPECT_EQ(readCpu(board, c, 0x4020, prgRam), (CpuAnswer{false, 0x5A}));
    EXPECT_EQ(readCpu(board, c, 0x5FFF, prgRam), (CpuAnswer{false, 0x5A}));
    load(board, c, 0xF000, 0, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
    EXPECT_EQ(readCpu(board, c, 0x4020, prgRam), (CpuAnswer{false, 0x5A}));
    EXPECT_EQ(readCpu(board, c, 0x5FFF, prgRam), (CpuAnswer{false, 0x5A}));
  }
  {
    const Bytes image = markedImage(mmc1Header(8, 4), 8, 8);
    const Cartridge c = makeCartridge(image, {.prgRamBytes = std::size_t{0}});
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  }
}

TEST(Mmc1Board, SnromsEnableBitFollowsThePpu) {
  // NESdev wiki, "MMC1", SNROM; Summary, the E bit's paragraph and the 4 KB mode note.
  {
    const Bytes image = markedImage(mmc1Header(8, 0), 8, 0);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    Bytes chrRam(c.chrRamBytes);
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
    tick(board, c, prgRam);
    load(board, c, 0xBFFF, 0x10, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
    load(board, c, 0xBFFF, 0, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
    load(board, c, 0xDFFF, 0x10, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));

    load(board, c, 0x9FFF, 0x1C, prgRam);
    (void)presentPpu(board, c, 0x0000, chrRam);
    EXPECT_FALSE(mmc1Of(board).ppuA12);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
    (void)presentPpu(board, c, 0x1000, chrRam);
    EXPECT_TRUE(mmc1Of(board).ppuA12);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
    (void)presentPpu(board, c, 0x0FFF, chrRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
    (void)readPpu(board, c, 0x1FFF, chrRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
    (void)presentPpu(board, c, 0x2000, chrRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
    (void)presentPpu(board, c, 0x3F00, chrRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  }
  const std::vector<Bytes> others{
      markedImage(mmc1Header(16, 4), 16, 8),
      markedImage(mmc1Header(32, 0), 32, 0),
      markedImage(nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 1, .prgRamShift = 8,
                              .chrRamShift = 7}),
                  8, 0),
  };
  for (const Bytes& image : others) {
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
    tick(board, c, prgRam);
    load(board, c, 0xBFFF, 0x10, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  }
}

TEST(Mmc1Board, SuromsEnableBitSelectsTheOuter256Kb) {
  // NESdev wiki, "MMC1", SOROM, SUROM and SXROM; Summary: "The 256 KiB outer PRG bank
  // selection applies to all the PRG area".
  const Bytes image = markedImage(mmc1Header(32, 0), 32, 0);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1F}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x4F}));
  load(board, c, 0xF000, 5, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  load(board, c, 0xBFFF, 0x10, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x25}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x2F}));
  load(board, c, 0x9FFF, 0x00, prgRam);
  load(board, c, 0xF000, 2, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x22}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x23}));
  load(board, c, 0x9FFF, 0x1C, prgRam);
  load(board, c, 0xBFFF, 0, prgRam);
  load(board, c, 0xDFFF, 0x10, prgRam);
  (void)presentPpu(board, c, 0x0000, chrRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x12}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1F}));
  (void)presentPpu(board, c, 0x1000, chrRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x22}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x2F}));
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  tick(board, c, prgRam);
  load(board, c, 0x9FFF, 0x0C, prgRam);
  load(board, c, 0xBFFF, 0x10, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
}

TEST(Mmc1Board, SoromSxromAndSzromBankThePrgRamThroughTheChrBits) {
  // NESdev wiki, "MMC1", SOROM, SUROM and SXROM; SZROM; Summary.
  {
    const Bytes image = markedImage(
        nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 1, .prgRamShift = 8, .chrRamShift = 7}),
        8, 0);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    Bytes chrRam(c.chrRamBytes);
    ASSERT_EQ(prgRam.size(), 16384u);
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0xA1, prgRam));
    tick(board, c, prgRam);
    load(board, c, 0xBFFF, 0x08, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x00}));
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0xA2, prgRam));
    tick(board, c, prgRam);
    load(board, c, 0xBFFF, 0x00, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xA1}));
    EXPECT_EQ(prgRam[0], 0xA1);
    EXPECT_EQ(prgRam[8192], 0xA2);
    load(board, c, 0xBFFF, 0x04, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xA1}));
    load(board, c, 0xBFFF, 0x10, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xA1}));
    load(board, c, 0x9FFF, 0x1C, prgRam);
    load(board, c, 0xBFFF, 0x00, prgRam);
    load(board, c, 0xDFFF, 0x08, prgRam);
    (void)presentPpu(board, c, 0x1000, chrRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xA2}));
    (void)presentPpu(board, c, 0x0000, chrRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xA1}));
  }
  {
    const Bytes image = markedImage(
        nes2Header({.prgSize = 32, .chrSize = 0, .mapper = 1, .prgRamShift = 9, .chrRamShift = 7}),
        32, 0);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_EQ(prgRam.size(), 32768u);
    const std::array<std::uint8_t, 4> lines{0x00, 0x04, 0x08, 0x0C};
    for (std::size_t bank = 0; bank < 4; ++bank) {
      load(board, c, 0xBFFF, lines[bank], prgRam);
      EXPECT_TRUE(writeCpu(board, c, 0x6000, static_cast<std::uint8_t>(0xB0 + bank), prgRam));
      tick(board, c, prgRam);
    }
    for (std::size_t bank = 0; bank < 4; ++bank) {
      EXPECT_EQ(prgRam[bank * 8192], 0xB0 + bank);
      load(board, c, 0xBFFF, lines[bank], prgRam);
      EXPECT_EQ(readCpu(board, c, 0x6000, prgRam),
                (CpuAnswer{true, static_cast<std::uint8_t>(0xB0 + bank)}));
    }
  }
  {
    const Bytes image = markedImage(
        nes2Header({.prgSize = 8, .chrSize = 8, .mapper = 1, .prgRamShift = 8}), 8, 16);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    Bytes chrRam(c.chrRamBytes);
    ASSERT_EQ(prgRam.size(), 16384u);
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0xC0, prgRam));
    tick(board, c, prgRam);
    load(board, c, 0xBFFF, 0x10, prgRam);
    EXPECT_NE(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xC0}));
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0xC1, prgRam));
    tick(board, c, prgRam);
    EXPECT_EQ(prgRam[8192], 0xC1);
    load(board, c, 0xBFFF, 0x08, prgRam);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xC0}));
    load(board, c, 0x9FFF, 0x1C, prgRam);
    load(board, c, 0xBFFF, 0x0F, prgRam);
    EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x6F);
    load(board, c, 0xBFFF, 0x1F, prgRam);
    EXPECT_EQ(chrByte(board, c, 0x0000, chrRam), 0x6F);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0xC1}));
  }
}

TEST(Mmc1Board, TheIrqOutputIsNeverAsserted) {
  // NESdev wiki, "MMC1", the infobox: no IRQ; "Cartridge connector", /IRQ.
  EXPECT_FALSE(irqAsserted(Mmc1{}));
  EXPECT_FALSE(irqAsserted(Nrom{}));
  EXPECT_FALSE(irqAsserted(Uxrom{}));
  const Bytes image = markedImage(mmc1Header(8, 0), 8, 0);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_FALSE(boardIrqAsserted(board));
  load(board, c, 0x9FFF, 0x1F, prgRam);
  load(board, c, 0xBFFF, 0x1F, prgRam);
  load(board, c, 0xDFFF, 0x1F, prgRam);
  load(board, c, 0xF000, 0x1F, prgRam);
  EXPECT_FALSE(boardIrqAsserted(board));
}

TEST(Mmc1Board, SingleScreenIsRefusedOnTheFixedBoards) {
  // NESdev wiki, "NROM" and "UxROM", Solder pad config; "Mirroring", Single-Screen.
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.chrUnits = 1}), kBank, 8192,
                                       {.mirroring = Mirroring::SingleScreenLower})),
            "NROM has no single-screen wiring; a solder pad fixes horizontal or vertical");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2}),
                                       4 * kBank, 0, {.mirroring = Mirroring::SingleScreenUpper})),
            "UxROM has no single-screen wiring; a solder pad fixes horizontal or vertical");
}

TEST(Mmc1Board, TheSubmapperIsTheHeadersOrTheOverrides) {
  // NESdev wiki, "NES 2.0", byte 8: the submapper; "iNES" has none.
  const Header nes2 = nes2Header({.prgSize = 2, .chrSize = 0, .mapper = 1, .submapper = 5,
                                  .chrRamShift = 7});
  EXPECT_EQ(cartridgeFrom(nes2, 2 * kBank, 0).submapper, 5);
  EXPECT_EQ(cartridgeFrom(nes2, 2 * kBank, 0, {.submapper = std::uint8_t{0}}).submapper, 0);
  EXPECT_EQ(cartridgeFrom(mmc1Header(2, 0), 2 * kBank, 0).submapper, 0);

  const Bytes image = markedImage(mmc1Header(2, 0), 2, 0);
  const Cartridge c = makeCartridge(image, {.submapper = std::uint8_t{5}});
  EXPECT_EQ(c.submapper, 5);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  load(board, c, 0xF000, 1, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
}

TEST(Mmc1Board, BoardIsAValue) {
  EXPECT_EQ(Mmc1{}, Mmc1{});
  EXPECT_NE(Mmc1{.control = 0x1E}, Mmc1{});
  const Board board{Mmc1{.prgBank = 3}};
  const Board copy = board;
  EXPECT_EQ(copy, board);
  EXPECT_TRUE(std::holds_alternative<Mmc1>(copy));
}

// ---- Mmc1Machine ----

TEST(Mmc1Machine, AProgramLoadsTheRegistersThroughThePort) {
  // NESdev wiki, "MMC1", Interface, its first example.
  const Bytes image = loadingImage();
  Nes m(NesConfig{.rom = image});
  m.run(120 * 12);
  EXPECT_EQ(m.state().ram[0], 0x13);
  const Mmc1& board = mmc1Of(m.state().board);
  EXPECT_EQ(board.prgBank, 3);
  EXPECT_EQ(board.chrBank0, 2);
  EXPECT_EQ(board.control, 0x0C);
  EXPECT_EQ(board.shift, 0);
  EXPECT_EQ(board.shiftCount, 0);
}

TEST(Mmc1Machine, AReadModifyWriteLandsOneBitNotTwo) {
  // NESdev wiki, "MMC1", Consecutive-cycle writes: "read-modify-write instructions, which
  // first write the original value before writing the modified one on the next cycle".
  // The INC writes $02 then $03; the first lands bit 0 = 0, the second is ignored, and
  // four zeros through $E000 complete the PRG bank as 0:
  //   INC $C0FE; LDA #0; STA $E000 x4; LDA $8000; STA $01; JMP $C116
  const Bytes program{0xEE, 0xFE, 0xC0, 0xA9, 0x00,
                      0x8D, 0x00, 0xE0, 0x8D, 0x00, 0xE0, 0x8D, 0x00, 0xE0, 0x8D, 0x00, 0xE0,
                      0xAD, 0x00, 0x80, 0x85, 0x01, 0x4C, 0x16, 0xC1};
  Bytes image = programImage(mmc1Header(8, 0), program);
  prgAt(image, 7 * kBank + 0xFE) = 0x02;
  Nes m(NesConfig{.rom = image});
  m.run(60 * 12);
  EXPECT_EQ(m.state().ram[1], 0x10);
  EXPECT_EQ(mmc1Of(m.state().board).shiftCount, 0);
  EXPECT_EQ(mmc1Of(m.state().board).prgBank, 0);
}

TEST(Mmc1Machine, TheBoardSeesTheCyclesBelowTheCartridge) {
  // NESdev wiki, "Cartridge connector", Signal descriptions: every cycle reaches the
  // board; "Open bus behavior", CPU open bus; "MMC1", SNROM: a disabled window is open bus.
  //   STA $00; LDA #$10; (STA $E000; LSR) x4; STA $E000; LDA $6000; STA $02; JMP $C11C
  const Bytes program{0x85, 0x00, 0xA9, 0x10,
                      0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0, 0x4A,
                      0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0,
                      0xAD, 0x00, 0x60, 0x85, 0x02, 0x4C, 0x1C, 0xC1};
  const Bytes image = programImage(mmc1Header(8, 0), program);
  Nes m(NesConfig{.rom = image});
  for (int i = 0; i < 10; ++i) m.step();
  EXPECT_TRUE(mmc1Of(m.state().board).wroteLastCycle);
  m.step();
  EXPECT_FALSE(mmc1Of(m.state().board).wroteLastCycle);
  m.run(60 * 12);
  EXPECT_EQ(m.state().ram[2], 0x60);
}

TEST(Mmc1Machine, TheSaveHoldsWhatTheEnabledWindowTook) {
  // NESdev wiki, "MMC1", PRG bank bit 4: the store after the disable lands nowhere.
  //   LDA #$A5; STA $6000; LDA #$10; (STA $E000; LSR) x4; STA $E000; LDA #$5A; STA $6000;
  //   JMP $C11F
  const Bytes program{0xA9, 0xA5, 0x8D, 0x00, 0x60, 0xA9, 0x10,
                      0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0, 0x4A,
                      0x8D, 0x00, 0xE0, 0x4A, 0x8D, 0x00, 0xE0,
                      0xA9, 0x5A, 0x8D, 0x00, 0x60, 0x4C, 0x1F, 0xC1};
  const Bytes image = programImage(mmc1Header(8, 0, true), program);
  Nes m(NesConfig{.rom = image});
  SaveKeeper keeper;
  m.setSaveObserver(&keeper);
  m.run(2 * kFrame);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 8192u);
  EXPECT_EQ(keeper.last[0], 0xA5);
  EXPECT_EQ(m.saveDataSize(), 8192u);
  EXPECT_EQ(m.state().prgRam[0], 0xA5);
}

TEST(Mmc1Machine, ASnapshotCarriesTheRegistersAndAResetKeepsThem) {
  // NESdev wiki, "Cartridge connector", the pin list: no reset line reaches the board.
  const Bytes image = loadingImage();
  const Cartridge cartridge = makeCartridge(image);
  Nes a(NesConfig{.rom = image});
  a.run(120 * 12);
  ASSERT_EQ(mmc1Of(a.state().board).prgBank, 3);

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(mmc1Of(b.state().board), mmc1Of(a.state().board));
  EXPECT_EQ(mmc1Of(b.state().board).prgBank, 3);
  Board copy = b.state().board;
  Bytes prgRam(cartridge.prgRamBytes);
  EXPECT_EQ(readCpu(copy, cartridge, 0x8000, prgRam), (CpuAnswer{true, 0x13}));

  a.reset();
  EXPECT_EQ(mmc1Of(a.state().board).prgBank, 3);
  EXPECT_EQ(mmc1Of(a.state().board).control, 0x0C);
  EXPECT_EQ(mmc1Of(a.state().board).chrBank0, 2);

  const auto refusal = [&](const Bytes& other) {
    Nes n(NesConfig{.rom = other});
    try {
      n.restore(a.state());
    } catch (const std::invalid_argument& error) {
      return std::string(error.what());
    }
    return std::string("(accepted)");
  };
  const std::string expected = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(refusal(authoredImage(inesHeader({.chrUnits = 0}), kBank, 0)), expected);
  EXPECT_EQ(refusal(authoredImage(inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2}),
                                  4 * kBank, 0)),
            expected);
}

// ---- Mmc1Programs ----

TEST(Mmc1Programs, BregaladsEnableFollowsTheChipsFetches) {
  // mmc1_a12.asm: DisplayTestBar writes $9F to $6000, sets CHR bank 1's E bit, waits for
  // sprite 0, turns greyscale on and reads $6000 until the RAM vanishes under the sprite
  // fetches, sixteen times; ReadJoypad strobes $4016 twice a frame; PalData and Msg give
  // the backdrop and the text; alphabet.chr tiles $0F and $1C.
  std::optional<Bytes> image;
  loadOrSkip("MMC1_A12/mmc1_a12.nes", image);
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  PictureKeeper picture;
  StrobeCounter strobes;
  m.setFrameObserver(&picture);
  m.setObserver(&strobes);
  m.run(40 * kFrame);
  strobes.writes = 0;
  m.run(40 * kFrame);
  EXPECT_EQ(strobes.writes, 80);
  ASSERT_EQ(picture.width, 256u);
  ASSERT_EQ(picture.dots.size(), 256u * 240u);
  EXPECT_EQ(dotEntry(picture.dots[120 * 256 + 16]), 0x01);
  EXPECT_EQ(dotEntry(picture.dots[140 * 256 + 16]), 0x00);
  EXPECT_EQ(dotEntry(picture.dots[146 * 256 + 16]), 0x00);
  EXPECT_EQ(mmc1Of(m.state().board).control, 0x1E);
  EXPECT_EQ(mmc1Of(m.state().board).prgBank, 6);
}

TEST(Mmc1Programs, CadaversDemoBootsOnOneBankAndWaitsForAnNmiTheWarmUpWithholds) {
  // scroll.s: start writes $80 to $2000 from setupppu on about the 24th CPU cycle after
  // power-on, inside the warm-up window, in which writes to $2000 have no effect (NESdev
  // wiki, "PPU power up state"), and never again before detectntsc's waitvblank waits on
  // nmicount; so the demo parks in that loop at $CA0B-$CA0E with the mapper set up
  // (setupmapper, $1E) and its sprites cleared (clearsprites), as an NTSC NES holds it
  // from power-on and from reset. The addresses are the file's: one bank at $C000 with the
  // vectors in it.
  std::optional<Bytes> image;
  loadOrSkip("scrolltest/scroll.nes", image);
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.run(60 * kFrame);
  const NesState& s = m.state();
  EXPECT_GE(s.cpu.pc, 0xCA0B);
  EXPECT_LE(s.cpu.pc, 0xCA0F);
  EXPECT_EQ(s.ram[0x00], 0);
  EXPECT_EQ(s.ram[0x1E], 1);
  EXPECT_EQ(s.ram[0x1F], 1);
  for (std::size_t k = 0; k < 64; ++k) {
    EXPECT_EQ(s.ram[0x700 + 4 * k], 0xF0) << k;
    EXPECT_EQ(s.ram[0x701 + 4 * k], 0x00) << k;
    EXPECT_EQ(s.ram[0x702 + 4 * k], 0x00) << k;
    EXPECT_EQ(s.ram[0x703 + 4 * k], 0xF8) << k;
  }
  EXPECT_EQ(s.ppu.ctrl, 0);
  for (std::size_t i = 0; i < s.ppu.ciram.size(); ++i) {
    ASSERT_EQ(s.ppu.ciram[i], 0) << i;
  }
  EXPECT_EQ(mmc1Of(s.board).control, 0x1E);
  EXPECT_EQ(mmc1Of(s.board).prgBank, 0);
  EXPECT_EQ(mmc1Of(s.board).shiftCount, 0);
  const Cartridge c = makeCartridge(*image);
  EXPECT_EQ(boardMirroring(s.board, c), Mirroring::Vertical);
}

}  // namespace
