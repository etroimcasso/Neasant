#include "neasant/mappers/bnrom.h"
#include "neasant/mappers/uxrom.h"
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
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#ifndef NEASANT_NES_TEST_ROMS
#define NEASANT_NES_TEST_ROMS ""
#endif
#ifndef NEASANT_240P_SUITE_DIR
#define NEASANT_240P_SUITE_DIR ""
#endif

// UxROM on the pins and on the machine, and the 240p Test Suite booted on it. Each case
// names the NESdev wiki page and section it is read from, "UxROM", "NES 2.0 submappers",
// "iNES", "Mirroring" and "Cartridge connector", or the suite's source file.

namespace {

using neasant::Bnrom;
using neasant::Board;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::Cartridge;
using neasant::CartridgeHeader;
using neasant::CartridgeOverrides;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::HeaderFormat;
using neasant::Joypad;
using neasant::JoypadPort;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::parseCartridgeHeader;
using neasant::PpuPins;
using neasant::Region;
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

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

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

// An iNES header naming mapper 2 with `prgUnits` banks, CHR RAM and vertical mirroring,
// the suite's and the library's shape.
Header uxromHeader(std::uint8_t prgUnits) {
  return inesHeader({.prgUnits = prgUnits, .chrUnits = 0, .mapper = 2, .verticalMirroring = true});
}

// A NES 2.0 header naming mapper 2 with `banks` banks of PRG ROM, 8 KB of CHR RAM, vertical
// mirroring and the submapper named.
Header uxromNes2Header(std::uint16_t banks, std::uint8_t submapper) {
  return nes2Header({.prgSize = banks,
                     .chrSize = 0,
                     .mapper = 2,
                     .submapper = submapper,
                     .verticalMirroring = true,
                     .chrRamShift = 7});
}

// Marks bank `b` of an authored image: $10 + b at its offset 0, $FF at its offset 1 so a
// write through that byte passes the AND unchanged, and $20 + b at its offset $3FFF unless
// the image's vectors are to be kept.
void markBank(Bytes& image, std::size_t b, bool keepVectors = false) {
  prgAt(image, b * kBank) = static_cast<std::uint8_t>(0x10 + b);
  prgAt(image, b * kBank + 1) = 0xFF;
  if (!keepVectors) prgAt(image, b * kBank + 0x3FFF) = static_cast<std::uint8_t>(0x20 + b);
}

// A UxROM image of `banks` banks under `header`, every bank marked.
Bytes markedImage(const Header& header, std::size_t banks) {
  Bytes image = authoredImage(header, banks * kBank, 0);
  for (std::size_t b = 0; b < banks; ++b) markBank(image, b);
  return image;
}

// The register as the board holds it.
std::uint8_t bankOf(const Board& board) {
  return std::get<Uxrom>(board).bank;
}

// The register of a BNROM board, for the suite's BNROM build.
std::uint8_t bnromBankOf(const Board& board) {
  return std::get<Bnrom>(board).bank;
}

// A four-bank UxROM machine image whose program, in the last bank at $C100, selects bank 1
// and stores its marker at $00, then bank 2 and its marker at $01, then loops:
//   LDA #1; STA $8001; LDA $8000; STA $00; LDA #2; STA $8001; LDA $8000; STA $01; JMP $C112
Bytes switchingImage() {
  Bytes image = authoredImage(uxromHeader(4), 4 * kBank, 0, 0xC100);
  for (std::size_t b = 0; b < 4; ++b) markBank(image, b, true);
  const Bytes program{0xA9, 0x01, 0x8D, 0x01, 0x80, 0xAD, 0x00, 0x80, 0x85, 0x00, 0xA9, 0x02,
                      0x8D, 0x01, 0x80, 0xAD, 0x00, 0x80, 0x85, 0x01, 0x4C, 0x12, 0xC1};
  placeProgram(image, 3 * kBank + 0x100, program);
  return image;
}

bool required(const char* variable) {
  const char* raw = std::getenv(variable);
  return raw != nullptr && std::string(raw) == "1";
}

// Loads `relative` from `dir`, which the cache variable `option` sets, into `image`, or
// leaves it empty after skipping or failing the case: the case skips naming the option
// when it is unset and the file when it is absent, and either is a failure instead when
// the environment variable `require` is 1.
void loadOrSkip(const std::string& dir, const char* option, const char* require,
                const std::string& relative, std::optional<Bytes>& image) {
  image.reset();
  if (dir.empty()) {
    if (required(require)) {
      ADD_FAILURE() << relative << ": " << option << " is unset and " << require << " is 1";
      return;
    }
    GTEST_SKIP() << relative << ": set " << option << " to run it";
  }
  const std::string path = dir + "/" + relative;
  image = loadRom(path);
  if (!image) {
    if (required(require)) {
      ADD_FAILURE() << path << " is absent and " << require << " is 1";
      return;
    }
    GTEST_SKIP() << path << " is absent";
  }
}

// ---- UxromBoard ----

TEST(UxromBoard, BoardForRefusals) {
  // NESdev wiki, "UxROM", the board table, Banks and Registers; its iNES mappers row.
  EXPECT_EQ(boardRefusal(cartridgeFrom(uxromHeader(3), 3 * kBank, 0)),
            "UxROM carries a power of two from 16 KB to 4 MB of PRG ROM; the header declares "
            "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(uxromHeader(0), 0, 0)),
            "UxROM carries a power of two from 16 KB to 4 MB of PRG ROM; the header declares "
            "0 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(uxromNes2Header(512, 0), 512 * kBank, 0)),
            "UxROM carries a power of two from 16 KB to 4 MB of PRG ROM; the header declares "
            "8388608 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 4, .chrUnits = 2, .mapper = 2}),
                                       4 * kBank, 16384)),
            "UxROM carries 8 KB of CHR, ROM or RAM; the header declares 16384 bytes of CHR "
            "ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 4, .chrSize = 0, .mapper = 2}),
                                       4 * kBank, 0)),
            "UxROM carries 8 KB of CHR, ROM or RAM; the header declares 0 bytes of CHR ROM "
            "and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 4, .chrUnits = 1, .mapper = 2}),
                                       4 * kBank, 8192, {.chrRamBytes = std::size_t{8192}})),
            "UxROM carries 8 KB of CHR, ROM or RAM; the header declares 8192 bytes of CHR "
            "ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2, .prgRamUnits = 2}),
                4 * kBank, 0)),
            "UxROM's PRG RAM window holds at most 8 KB in a power-of-two size; the header "
            "declares 16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(uxromHeader(4), 4 * kBank, 0,
                                       {.prgRamBytes = std::size_t{3000}})),
            "UxROM's PRG RAM window holds at most 8 KB in a power-of-two size; the header "
            "declares 3000 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(uxromHeader(4), 4 * kBank, 0,
                                       {.mirroring = Mirroring::FourScreen})),
            "UxROM has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2, .alternativeNametables = true}),
                4 * kBank, 0)),
            "UxROM has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_TRUE(boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), 16384, 8192))
                  .starts_with("mapper 255 is not built; the boards built are 0 (NROM)"));
  EXPECT_TRUE(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 94}),
                                         8 * kBank, 0))
                  .starts_with("mapper 94 is not built; the boards built are 0 (NROM)"));
  EXPECT_TRUE(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 180}),
                                         8 * kBank, 0))
                  .starts_with("mapper 180 is not built; the boards built are 0 (NROM)"));
}

TEST(UxromBoard, BoardForAcceptsEveryShape) {
  // NESdev wiki, "UxROM", the board table and Variants; "NES 2.0 submappers", 002.
  const std::vector<Cartridge> shapes{
      cartridgeFrom(uxromHeader(1), kBank, 0),
      cartridgeFrom(uxromHeader(2), 2 * kBank, 0),
      cartridgeFrom(uxromHeader(4), 4 * kBank, 0),
      cartridgeFrom(uxromHeader(8), 8 * kBank, 0),
      cartridgeFrom(uxromHeader(16), 16 * kBank, 0),
      cartridgeFrom(uxromNes2Header(256, 0), 256 * kBank, 0),
      cartridgeFrom(inesHeader({.prgUnits = 4, .chrUnits = 1, .mapper = 2}), 4 * kBank, 8192),
      cartridgeFrom(uxromNes2Header(4, 1), 4 * kBank, 0),
      cartridgeFrom(uxromNes2Header(4, 2), 4 * kBank, 0),
      cartridgeFrom(nes2Header({.prgSize = 4, .chrSize = 0, .mapper = 2, .prgRamShift = 7,
                                .chrRamShift = 7}),
                    4 * kBank, 0),
      cartridgeFrom(nes2Header({.prgSize = 4, .chrSize = 0, .mapper = 2, .battery = true,
                                .prgNvramShift = 7, .chrRamShift = 7}),
                    4 * kBank, 0),
      cartridgeFrom(
          inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2, .alternativeNametables = true}),
          4 * kBank, 0, {.mirroring = Mirroring::Horizontal}),
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Uxrom>(board));
    EXPECT_EQ(bankOf(board), 0);
  }
}

TEST(UxromBoard, PowerOnSelectsBankZeroAndTheLastBankIsFixed) {
  // NESdev wiki, "UxROM", Banks: a switchable bank at $8000 and the last at $C000.
  const Bytes image = markedImage(uxromHeader(8), 8);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x20}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x27}));
}

TEST(UxromBoard, AWriteAnywhereInTheRomWindowMovesTheLowBank) {
  // NESdev wiki, "UxROM", Registers: the bank select at $8000-$FFFF.
  const Bytes image = markedImage(uxromHeader(8), 8);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bankOf(board), 3);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  EXPECT_TRUE(writeCpu(board, c, 0xC001, 0x05, prgRam));
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  EXPECT_EQ(c.prgRom[1], 0xFF);
  EXPECT_EQ(c.prgRom[7 * kBank + 1], 0xFF);
}

TEST(UxromBoard, TheRegisterHoldsTheBitsTheRomHasBanksFor) {
  // NESdev wiki, "UxROM", Registers: UNROM's register holds bits 2-0, UOROM's bits 3-0; a
  // bit no bank answers drives nothing.
  const Bytes four = markedImage(uxromHeader(4), 4);
  const Cartridge c4 = makeCartridge(four);
  Board b4 = boardFor(c4);
  Bytes prgRam(c4.prgRamBytes);
  EXPECT_TRUE(writeCpu(b4, c4, 0x8001, 0x07, prgRam));
  EXPECT_EQ(bankOf(b4), 3);
  EXPECT_EQ(readCpu(b4, c4, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  EXPECT_TRUE(writeCpu(b4, c4, 0x8001, 0x04, prgRam));
  EXPECT_EQ(bankOf(b4), 0);
  EXPECT_EQ(readCpu(b4, c4, 0x8000, prgRam), (CpuAnswer{true, 0x10}));

  const Bytes one = markedImage(uxromHeader(1), 1);
  const Cartridge c1 = makeCartridge(one);
  Board b1 = boardFor(c1);
  EXPECT_TRUE(writeCpu(b1, c1, 0x8001, 0x01, prgRam));
  EXPECT_EQ(bankOf(b1), 0);
  EXPECT_EQ(readCpu(b1, c1, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(b1, c1, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
}

TEST(UxromBoard, AWriteIsAndedWithTheRomByteUnlessSubmapper1) {
  // NESdev wiki, "UxROM", Registers and Hardware: the ROM drives its byte during the write;
  // "NES 2.0 submappers", 002: 0 unspecified, 1 no bus conflicts, 2 AND-type.
  Bytes ines = markedImage(uxromHeader(4), 4);
  prgAt(ines, 1) = 0x05;
  const Cartridge c0 = makeCartridge(ines);
  Board b0 = boardFor(c0);
  Bytes prgRam(c0.prgRamBytes);
  EXPECT_TRUE(writeCpu(b0, c0, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bankOf(b0), 1);
  EXPECT_EQ(readCpu(b0, c0, 0x8000, prgRam), (CpuAnswer{true, 0x11}));

  Bytes conflicts = markedImage(uxromNes2Header(4, 2), 4);
  prgAt(conflicts, 1) = 0x05;
  const Cartridge c2 = makeCartridge(conflicts);
  Board b2 = boardFor(c2);
  EXPECT_TRUE(writeCpu(b2, c2, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bankOf(b2), 1);

  Bytes clean = markedImage(uxromNes2Header(4, 1), 4);
  prgAt(clean, 1) = 0x05;
  const Cartridge c1 = makeCartridge(clean);
  Board b1 = boardFor(c1);
  EXPECT_TRUE(writeCpu(b1, c1, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bankOf(b1), 3);
  EXPECT_EQ(readCpu(b1, c1, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
}

TEST(UxromBoard, PrgRamWindowAndTheOpenBusBelow) {
  // NESdev wiki, "UxROM", Variants: PRG RAM at $6000-$7FFF on the boards that carry it;
  // "iNES", Flags 8: byte 8 at 0 infers 8 KB; "2A03", register map: $4020-$FFFF is the
  // cartridge's.
  const Cartridge full = cartridgeFrom(uxromHeader(4), 4 * kBank, 0);
  Board fullBoard = boardFor(full);
  Bytes fullRam(full.prgRamBytes);
  ASSERT_EQ(fullRam.size(), 8192u);
  EXPECT_TRUE(writeCpu(fullBoard, full, 0x6000, 0x41, fullRam));
  EXPECT_TRUE(writeCpu(fullBoard, full, 0x7FFF, 0x42, fullRam));
  EXPECT_EQ(readCpu(fullBoard, full, 0x6000, fullRam), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(readCpu(fullBoard, full, 0x7FFF, fullRam), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(fullRam[0], 0x41);
  EXPECT_EQ(fullRam[8191], 0x42);

  const Cartridge small = cartridgeFrom(
      nes2Header({.prgSize = 4, .chrSize = 0, .mapper = 2, .prgRamShift = 5, .chrRamShift = 7}),
      4 * kBank, 0);
  Board smallBoard = boardFor(small);
  Bytes smallRam(small.prgRamBytes);
  ASSERT_EQ(smallRam.size(), 2048u);
  EXPECT_TRUE(writeCpu(smallBoard, small, 0x6000, 0x43, smallRam));
  EXPECT_EQ(readCpu(smallBoard, small, 0x6800, smallRam), (CpuAnswer{true, 0x43}));
  EXPECT_EQ(readCpu(smallBoard, small, 0x7000, smallRam), (CpuAnswer{true, 0x43}));

  const Cartridge none =
      cartridgeFrom(uxromHeader(4), 4 * kBank, 0, {.prgRamBytes = std::size_t{0}});
  Board noneBoard = boardFor(none);
  Bytes noRam;
  for (const std::uint16_t address :
       std::initializer_list<std::uint16_t>{0x4020, 0x5FFF, 0x6000, 0x7FFF}) {
    EXPECT_EQ(readCpu(noneBoard, none, address, noRam), (CpuAnswer{false, 0x5A}));
  }
}

TEST(UxromBoard, ChrRamOnThePpuPins) {
  // NESdev wiki, "UxROM", the board table: 8 KB of CHR; "iNES", byte 5: CHR RAM when the
  // CHR ROM size is 0.
  const Cartridge c = cartridgeFrom(uxromHeader(4), 4 * kBank, 0);
  Board board = boardFor(c);
  Bytes chrRam(c.chrRamBytes);
  ASSERT_EQ(chrRam.size(), 8192u);
  EXPECT_TRUE(writePpu(board, c, 0x0123, 0x77, chrRam).first);
  const auto [answered, pins] = readPpu(board, c, 0x0123, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x77);
  EXPECT_FALSE(pins.ciramEnable);
  EXPECT_EQ(chrRam[0x123], 0x77);
}

TEST(UxromBoard, ChrRomOnThePpuPins) {
  // NESdev wiki, "UxROM", the board table: 8 KB of CHR, here ROM.
  Bytes image = authoredImage(inesHeader({.prgUnits = 4, .chrUnits = 1, .mapper = 2}), 4 * kBank, 8192);
  chrAt(image, 4 * kBank, 0) = 0xC1;
  chrAt(image, 4 * kBank, 8191) = 0xC2;
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes chrRam;
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0xC1);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0xC2);
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0x99, chrRam).first);
  EXPECT_EQ(c.chrRom[0], 0xC1);
}

TEST(UxromBoard, CiramLinesUnderEachMirroring) {
  // NESdev wiki, "Mirroring", Horizontal and Vertical: CIRAM A10 from PPU A11 or PPU A10;
  // "Cartridge connector", CIRAM A10 and CIRAM /CE.
  const Cartridge horizontal =
      cartridgeFrom(inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2}), 4 * kBank, 0);
  const Cartridge vertical = cartridgeFrom(uxromHeader(4), 4 * kBank, 0);
  Board h = boardFor(horizontal);
  Board v = boardFor(vertical);
  Bytes chrRam;
  const std::array<std::uint16_t, 4> tables{0x2000, 0x2400, 0x2800, 0x2C00};
  const std::array<bool, 4> underH{false, false, true, true};
  const std::array<bool, 4> underV{false, true, false, true};
  for (std::size_t i = 0; i < tables.size(); ++i) {
    const auto [answeredH, pinsH] = readPpu(h, horizontal, tables[i], chrRam);
    EXPECT_FALSE(answeredH);
    EXPECT_TRUE(pinsH.ciramEnable);
    EXPECT_EQ(pinsH.ciramA10, underH[i]);
    EXPECT_EQ(pinsH.data, 0x5A);
    const auto [answeredV, pinsV] = readPpu(v, vertical, tables[i], chrRam);
    EXPECT_FALSE(answeredV);
    EXPECT_TRUE(pinsV.ciramEnable);
    EXPECT_EQ(pinsV.ciramA10, underV[i]);
  }
  EXPECT_TRUE(readPpu(v, vertical, 0x3000, chrRam).second.ciramEnable);
  Bytes someRam(8192);
  EXPECT_FALSE(readPpu(v, vertical, 0x1000, someRam).second.ciramEnable);
}

TEST(UxromBoard, MirroringAnswers) {
  // NESdev wiki, "UxROM", Solder pad config: the mirroring is fixed by the board's pads.
  const Cartridge horizontal =
      cartridgeFrom(inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2}), 4 * kBank, 0);
  const Cartridge vertical = cartridgeFrom(uxromHeader(4), 4 * kBank, 0);
  const Cartridge overridden =
      cartridgeFrom(inesHeader({.prgUnits = 4, .chrUnits = 0, .mapper = 2}), 4 * kBank, 0,
                    {.mirroring = Mirroring::Vertical});
  EXPECT_EQ(boardMirroring(boardFor(horizontal), horizontal), Mirroring::Horizontal);
  EXPECT_EQ(boardMirroring(boardFor(vertical), vertical), Mirroring::Vertical);
  EXPECT_EQ(boardMirroring(boardFor(overridden), overridden), Mirroring::Vertical);
}

TEST(UxromBoard, BoardIsAValue) {
  EXPECT_EQ(Uxrom{}, Uxrom{});
  EXPECT_NE((Uxrom{.bank = 1}), Uxrom{});
  const Cartridge c = cartridgeFrom(uxromHeader(4), 4 * kBank, 0);
  const Board a = boardFor(c);
  const Board b = a;
  EXPECT_EQ(a, b);
  EXPECT_TRUE(std::holds_alternative<Uxrom>(b));
}

// ---- UxromMachine ----

TEST(UxromMachine, AProgramSwitchesBanksThroughTheRegister) {
  // NESdev wiki, "UxROM", Banks and Registers: the program in the fixed bank writes the
  // register through a ROM byte of $FF and reads the bank it selected.
  const Bytes image = switchingImage();
  Nes m(NesConfig{.rom = image});
  EXPECT_EQ(bankOf(m.state().board), 0);
  m.run(100 * 12);
  EXPECT_EQ(m.state().ram[0], 0x11);
  EXPECT_EQ(m.state().ram[1], 0x12);
  EXPECT_EQ(bankOf(m.state().board), 2);
}

TEST(UxromMachine, ASnapshotCarriesTheRegisterAndAResetKeepsIt) {
  // NESdev wiki, "Cartridge connector", the pin list: no reset line reaches the board, so
  // the register keeps its value across the console's reset.
  const Bytes image = switchingImage();
  const Cartridge cartridge = makeCartridge(image);
  Nes a(NesConfig{.rom = image});
  a.run(100 * 12);
  ASSERT_EQ(bankOf(a.state().board), 2);

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(bankOf(b.state().board), 2);
  Board copy = b.state().board;
  Bytes prgRam(cartridge.prgRamBytes);
  EXPECT_EQ(readCpu(copy, cartridge, 0x8000, prgRam), (CpuAnswer{true, 0x12}));

  a.reset();
  EXPECT_EQ(bankOf(a.state().board), 2);

  const Bytes nromImage = authoredImage(inesHeader({.chrUnits = 0}), kBank, 0);
  Nes n(NesConfig{.rom = nromImage});
  EXPECT_THROW(
      {
        try {
          n.restore(a.state());
        } catch (const std::invalid_argument& refusal) {
          EXPECT_STREQ(refusal.what(),
                       "a snapshot of another cartridge: its board is not this machine's");
          throw;
        }
      },
      std::invalid_argument);
}

// ---- Suite240p ----

// The sixteen tiles setup_one_vwf_line writes for a row whose first tile is `first`
// (help.s, helpscreen_load_cb).
std::array<std::uint8_t, 16> vwfRow(std::uint8_t first) {
  std::array<std::uint8_t, 16> row{};
  for (std::size_t pair = 0; pair < 4; ++pair) {
    const auto a = static_cast<std::uint8_t>(first + 2 * pair);
    const auto b = static_cast<std::uint8_t>(a + 1);
    row[pair * 4] = a;
    row[pair * 4 + 1] = b;
    row[pair * 4 + 2] = a;
    row[pair * 4 + 3] = b;
  }
  return row;
}

TEST(Suite240p, BootsToItsCreditsScreenOnUxrom) {
  // unrom.s: the header's values; main.s: do_credits first; help.s: helpscreen_cb's
  // registers, helpscreen_load_palette's bytes, setup_one_vwf_line's tilemap; nes.inc.
  std::optional<Bytes> image;
  loadOrSkip(NEASANT_240P_SUITE_DIR, "NEASANT_240P_SUITE_DIR", "NEASANT_REQUIRE_240P_SUITE",
             "240pee.nes", image);
  if (!image) return;
  const std::optional<CartridgeHeader> header = parseCartridgeHeader(*image);
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ(header->format, HeaderFormat::Nes2);
  EXPECT_EQ(header->mapper, 2);
  EXPECT_EQ(header->submapper, 0);
  EXPECT_EQ(header->prgRomBytes, 65536u);
  EXPECT_EQ(header->chrRomBytes, 0u);
  EXPECT_EQ(header->chrRamBytes, 8192u);
  EXPECT_EQ(header->prgRamBytes, 0u);
  EXPECT_EQ(header->mirroring, Mirroring::Vertical);
  EXPECT_FALSE(header->battery);

  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::One, Joypad{});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  // unrom.s, resetstub_entry: `stx resetstub_entry+2` stores $FF over the $FF operand of
  // its own `ldx #$FF`, a write the AND passes whole, and the register keeps the two bits
  // the four banks have, so the first frame runs with bank 3 at $8000.
  m.run(kFrame);
  EXPECT_EQ(bankOf(m.state().board), 3);
  for (int frame = 1; frame < 120; ++frame) m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(bankOf(s.board), 2);
  EXPECT_EQ(s.ppu.ctrl, 0xA0);
  EXPECT_EQ(s.ppu.mask, 0x1E);
  EXPECT_EQ(keeper.pictures, 120u);

  const std::array<std::pair<std::size_t, std::uint8_t>, 22> palette{{
      {0, 0x0F},  {4, 0x0F},  {8, 0x0F},  {9, 0x20},  {10, 0x0F}, {11, 0x20},
      {12, 0x0F}, {13, 0x0F}, {14, 0x20}, {15, 0x20}, {17, 0x02}, {18, 0x27},
      {19, 0x38}, {21, 0x18}, {22, 0x27}, {23, 0x38}, {25, 0x02}, {26, 0x27},
      {27, 0x20}, {29, 0x02}, {30, 0x27}, {31, 0x12},
  }};
  for (const auto& [entry, value] : palette) {
    EXPECT_EQ(s.ppu.palette[entry], value) << "palette entry " << entry;
  }

  const auto rowAt = [&](std::size_t ciramIndex, std::uint8_t first) {
    const std::array<std::uint8_t, 16> expected = vwfRow(first);
    for (std::size_t i = 0; i < 16; ++i) {
      EXPECT_EQ(s.ppu.ciram[ciramIndex + i], expected[i])
          << "CIRAM $" << std::hex << ciramIndex + i;
    }
  };
  rowAt(0x08E, 0x50);
  rowAt(0x36E, 0x58);
  for (std::size_t r = 0; r < 20; ++r) {
    rowAt(0x0CE + 32 * r, static_cast<std::uint8_t>(0x60 + 8 * r));
  }
}

TEST(Suite240p, TheCloneBuildHasNoSourceAndSkips) {
  // The file's own About page: "Version 0.15 (2017-01-23)".
  std::optional<Bytes> image;
  loadOrSkip(NEASANT_NES_TEST_ROMS, "NEASANT_NES_TEST_ROMS", "NEASANT_REQUIRE_NES_TEST_ROMS",
             "240pee/240pee.nes", image);
  if (!image) return;
  const std::optional<CartridgeHeader> header = parseCartridgeHeader(*image);
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ(header->format, HeaderFormat::Ines);
  EXPECT_EQ(header->mapper, 2);
  EXPECT_EQ(header->prgRomBytes, 65536u);
  EXPECT_EQ(header->chrRamBytes, 8192u);
  EXPECT_EQ(header->mirroring, Mirroring::Vertical);
  const Cartridge c = makeCartridge(*image);
  EXPECT_TRUE(std::holds_alternative<Uxrom>(boardFor(c)));
  const std::string_view version = "Version 0.15";
  EXPECT_NE(std::search(c.prgRom.begin(), c.prgRom.end(), version.begin(), version.end()),
            c.prgRom.end());
  GTEST_SKIP() << "240pee/240pee.nes is version 0.15 and the suite's source begins at 0.16; "
                  "nothing is derivable for it";
}

TEST(Suite240p, TheBnromBuildBootsAndDrawsTheScreenTheUxromBuildDraws) {
  // The file's header; its reset stub at $FFE2 in both banks, STX $FFE4 through a $FF byte
  // selecting bank 1; the same program, version 0.15, on its UxROM board drawing the
  // screen this build must draw.
  std::optional<Bytes> image;
  loadOrSkip(NEASANT_NES_TEST_ROMS, "NEASANT_NES_TEST_ROMS", "NEASANT_REQUIRE_NES_TEST_ROMS",
             "240pee/240pee-bnrom.nes", image);
  if (!image) return;
  std::optional<Bytes> uxromImage;
  loadOrSkip(NEASANT_NES_TEST_ROMS, "NEASANT_NES_TEST_ROMS", "NEASANT_REQUIRE_NES_TEST_ROMS",
             "240pee/240pee.nes", uxromImage);
  if (!uxromImage) return;

  const std::optional<CartridgeHeader> header = parseCartridgeHeader(*image);
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ(header->format, HeaderFormat::Ines);
  EXPECT_EQ(header->mapper, 34);
  EXPECT_EQ(header->submapper, 0);
  EXPECT_EQ(header->prgRomBytes, 65536u);
  EXPECT_EQ(header->chrRomBytes, 0u);
  EXPECT_EQ(header->chrRamBytes, 8192u);
  EXPECT_EQ(header->mirroring, Mirroring::Vertical);
  EXPECT_FALSE(header->battery);
  const Cartridge c = makeCartridge(*image);
  EXPECT_TRUE(std::holds_alternative<Bnrom>(boardFor(c)));
  const std::string_view version = "Version 0.15";
  EXPECT_NE(std::search(c.prgRom.begin(), c.prgRom.end(), version.begin(), version.end()),
            c.prgRom.end());

  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::One, Joypad{});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  // The reset sequence's 7 cycles, SEI, LDX #$FF and TXS, then STX $FFE4 on cycle 17: $FFE4
  // holds the $FF operand of the LDX, so the AND passes the write whole and the register
  // keeps the bit the two banks have. The earliest write after it lands on cycle 24.
  m.run(20 * 12);
  EXPECT_EQ(bnromBankOf(m.state().board), 1);

  Nes u(NesConfig{.rom = *uxromImage});
  u.setJoypad(JoypadPort::One, Joypad{});
  u.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper uxromKeeper;
  u.setFrameObserver(&uxromKeeper);
  u.run(20 * 12);

  m.run(120 * kFrame);
  u.run(120 * kFrame);
  const NesState& s = m.state();
  const NesState& us = u.state();
  EXPECT_EQ(s.ppu.ciram, us.ppu.ciram);
  EXPECT_EQ(s.ppu.palette, us.ppu.palette);
  EXPECT_EQ(s.ppu.ctrl, us.ppu.ctrl);
  EXPECT_EQ(s.ppu.mask, us.ppu.mask);
  EXPECT_FALSE(keeper.dots.empty());
  EXPECT_EQ(keeper.dots, uxromKeeper.dots);
  EXPECT_EQ(keeper.pictures, uxromKeeper.pictures);
}

// The suite's patterns ///////////////////////////////////////////////////////////////////
//
// Each pattern is driven from power-on through the suite's menu with a whole pad a frame,
// and its picture is derived from the suite's source: the rectangle lists in rectfiles.s
// through the fill engine in rectfill.s, the palettes and pattern tables each screen's
// code writes in stills.s, the standard tile sheet (tilesets/stdtiles.png, as the
// suite's converter pilbmp2nes.py turns it into each tile's sixteen bytes) and the five
// tiles of tilesets/convergence.png, and the menu's keys in help.s and main.s.

constexpr Joypad kA{.a = true};
constexpr Joypad kB{.b = true};
constexpr Joypad kSelect{.select = true};
constexpr Joypad kUp{.up = true};
constexpr Joypad kDown{.down = true};
constexpr Joypad kRight{.right = true};

// One pad held for a count of frames. read_pads (pads.s) takes a key down this frame and
// up the last as a new press, so a pad held one frame is one press.
void hold(Nes& m, const Joypad& pad, int frames) {
  m.setJoypad(JoypadPort::One, pad);
  for (int i = 0; i < frames; ++i) m.run(kFrame);
}
void idle(Nes& m, int frames) { hold(m, Joypad{}, frames); }

// From power-on to a menu item opened: the credits screen is up by frame 28, B leaves it
// for the menu (main.s, main: do_credits and then the menu document; help.s,
// helpscreen_cb: B exits), the menu's page is drawn a line a frame and is complete within
// 25 frames, Right turns to its second page, Down moves the cursor a line and A opens the
// item at the cursor (main.s, main_dispatch's routines table: the first page's items are
// its first fifteen entries, the second page's the next). The screen's code has run its
// setup and turned the picture on within ten frames of the press.
void openMenuItem(Nes& m, int page, int item) {
  idle(m, 40);
  hold(m, kB, 1);
  idle(m, 30);
  if (page == 1) {
    hold(m, kRight, 1);
    idle(m, 30);
  }
  for (int i = 0; i < item; ++i) {
    hold(m, kDown, 1);
    idle(m, 1);
  }
  hold(m, kA, 1);
  idle(m, 10);
}

// A tile's sixteen pattern bytes, a row a byte in each half, bit 7 the leftmost pixel
// (NESdev wiki, "PPU pattern tables").
struct Tile {
  std::array<std::uint8_t, 8> low{};   // the first eight bytes, bit 0 of each pixel's colour
  std::array<std::uint8_t, 8> high{};  // the second eight, bit 1
  [[nodiscard]] std::uint8_t colour(int x, int y) const {
    const int shift = 7 - x;
    const auto row = static_cast<std::size_t>(y);
    return static_cast<std::uint8_t>(((low[row] >> shift) & 1) | (((high[row] >> shift) & 1) << 1));
  }
};

// A tile whose rows alternate between two bytes in each half.
constexpr Tile striped(std::uint8_t lowEven, std::uint8_t lowOdd, std::uint8_t highEven,
                       std::uint8_t highOdd) {
  return Tile{{lowEven, lowOdd, lowEven, lowOdd, lowEven, lowOdd, lowEven, lowOdd},
              {highEven, highOdd, highEven, highOdd, highEven, highOdd, highEven, highOdd}};
}

// The standard sheet, stdtiles.png's 32 tiles as pilbmp2nes.py emits them: tiles $01 to
// $0C a ramp of dithers from colour 0 to colour 3, $04, $08 and $0C the solid colours,
// $10 to $13 and $18, $19 the bars' edges, $16, $17, $1E and $1F the corners of a grid
// cell. rf_load_tiles (rectfill.s) unpacks it to $0000.
constexpr std::array<Tile, 32> kSheet{{
    striped(0x00, 0x00, 0x00, 0x00), striped(0x88, 0x22, 0x00, 0x00),
    striped(0xAA, 0x55, 0x00, 0x00), striped(0xEE, 0xBB, 0x00, 0x00),
    striped(0xFF, 0xFF, 0x00, 0x00), striped(0x77, 0xDD, 0x88, 0x22),
    striped(0x55, 0xAA, 0xAA, 0x55), striped(0x11, 0x44, 0xEE, 0xBB),
    striped(0x00, 0x00, 0xFF, 0xFF), striped(0x88, 0x22, 0xFF, 0xFF),
    striped(0xAA, 0x55, 0xFF, 0xFF), striped(0xEE, 0xBB, 0xFF, 0xFF),
    striped(0xFF, 0xFF, 0xFF, 0xFF),
    Tile{{0xFF, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0xFF}, {0xFF, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0xFF}},
    Tile{{0xC0, 0xC0, 0, 0, 0, 0, 0, 0}, {0xC0, 0xC0, 0, 0, 0, 0, 0, 0}},
    Tile{{0, 0, 0, 0, 0, 0, 0, 0xFF}, {0, 0, 0, 0, 0, 0, 0, 0xFF}},
    striped(0xFC, 0xFC, 0x03, 0x03), striped(0x3F, 0x3F, 0xFF, 0xFF),
    striped(0xFC, 0xFC, 0xFF, 0xFF), striped(0x3F, 0x3F, 0xC0, 0xC0),
    Tile{{0x01, 0x7E, 0x7F, 0x7E, 0x7F, 0x7E, 0x7F, 0xAA}, {0xFE, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00}},
    Tile{{0x01, 0xFE, 0x7E, 0xFE, 0x7E, 0xFE, 0x7E, 0xAA}, {0xFE, 0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00}},
    Tile{{0x01, 0x7E, 0x7E, 0x60, 0x60, 0x60, 0x60, 0x80}, {0xFE, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00}},
    Tile{{0x01, 0x7E, 0x7E, 0x8E, 0x06, 0x06, 0x06, 0x08}, {0xFE, 0x80, 0x80, 0x00, 0x08, 0x08, 0x08, 0x00}},
    striped(0xFC, 0xFC, 0xFC, 0xFC), striped(0x3F, 0x3F, 0x00, 0x00),
    Tile{{0xC0, 0xB0, 0x8C, 0x82, 0x8C, 0xB0, 0xC0, 0x00}, {0x00, 0x40, 0x70, 0x7C, 0x70, 0x40, 0x00, 0x00}},
    striped(0x00, 0xFF, 0x00, 0xFF),
    Tile{{0x55, 0x7E, 0x7F, 0x7E, 0x7F, 0x7E, 0x7F, 0x80}, {0xAA, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00}},
    Tile{{0x55, 0xFE, 0x7E, 0xFE, 0x7E, 0xFE, 0x7E, 0x80}, {0xAA, 0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00}},
    Tile{{0x10, 0x60, 0x60, 0x60, 0x71, 0x7E, 0x7E, 0x80}, {0xE0, 0x80, 0x80, 0x80, 0x8E, 0x80, 0x80, 0x00}},
    Tile{{0x01, 0x06, 0x06, 0x06, 0x06, 0x7E, 0x7E, 0x80}, {0x0E, 0x08, 0x08, 0x08, 0xF8, 0x80, 0x80, 0x00}},
}};

// A filled rectangle as rf_rect (rectfill.inc) takes it: pixel edges, a tile.
struct Rect {
  int left, top, right, bottom;
  std::uint8_t tile;
};
// An attribute fill as rf_attr takes it: pixel edges, a palette.
struct AttrRect {
  int left, top, right, bottom;
  std::uint8_t palette;
};

// A nametable as the fill engine leaves it: 30 rows of 32 tiles and 15 rows of 16
// palette cells. rf_rect rounds each edge to the nearest tile, (edge + 4) >> 3, and
// rf_attr each to the nearest cell, (edge + 8) >> 4 (rectfill.inc); rf_draw_rects writes
// the tile over the rows and rf_draw_attrs the palette over the cells (rectfill.s).
struct Screen {
  std::array<std::uint8_t, 960> tiles{};
  std::array<std::uint8_t, 240> cells{};

  void fill(std::span<const Rect> rects, std::span<const AttrRect> attrs) {
    for (const Rect& r : rects) {
      const int x0 = (r.left + 4) >> 3, y0 = (r.top + 4) >> 3;
      const int x1 = (r.right + 4) >> 3, y1 = (r.bottom + 4) >> 3;
      for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) tiles[static_cast<std::size_t>(y * 32 + x)] = r.tile;
    }
    for (const AttrRect& a : attrs) {
      const int x0 = (a.left + 8) >> 4, y0 = (a.top + 8) >> 4;
      const int x1 = (a.right + 8) >> 4, y1 = (a.bottom + 8) >> 4;
      for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) cells[static_cast<std::size_t>(y * 16 + x)] = a.palette;
    }
  }
  [[nodiscard]] std::uint8_t tileAt(int x, int y) const {
    return tiles[static_cast<std::size_t>((y / 8) * 32 + x / 8)];
  }
  [[nodiscard]] std::uint8_t paletteAt(int x, int y) const {
    return cells[static_cast<std::size_t>((y / 16) * 16 + x / 16)];
  }
};

using Palette = std::array<std::uint8_t, 16>;

// The dot the chip drives for a background pixel: the palette's entry for the colour
// under the cell's palette, or the backdrop for colour 0, with the emphasis bits above
// (NESdev wiki, "PPU palettes", Memory Map and Backdrop override).
std::uint16_t backgroundDot(const Palette& palette, std::uint8_t paletteNumber,
                            std::uint8_t colour, std::uint8_t emphasis = 0) {
  const std::uint8_t entry =
      colour == 0 ? palette[0] : palette[static_cast<std::size_t>(paletteNumber * 4 + colour)];
  return static_cast<std::uint16_t>(entry | (emphasis << 6));
}

// A screen's dot at a position through a tile set.
std::uint16_t screenDot(const Screen& screen, std::span<const Tile> tiles, const Palette& palette,
                        int x, int y, std::uint8_t emphasis = 0) {
  const Tile& tile = tiles[screen.tileAt(x, y)];
  return backgroundDot(palette, screen.paletteAt(x, y), tile.colour(x & 7, y & 7), emphasis);
}

// Every dot of the picture against an expectation: `expected(x, y)` answers the dot, or
// nothing for a dot the case does not pin. The first mismatches are named.
template <class F>
void expectPicture(const PictureKeeper& keeper, const char* what, F expected) {
  ASSERT_EQ(keeper.dots.size(), neasant::kPictureDots) << what;
  int mismatches = 0;
  for (int y = 0; y < 240; ++y) {
    for (int x = 0; x < 256; ++x) {
      const std::optional<std::uint16_t> e = expected(x, y);
      if (!e) continue;
      const std::uint16_t actual = keeper.dots[static_cast<std::size_t>(y * 256 + x)];
      if (actual != *e) {
        if (mismatches < 5) {
          ADD_FAILURE() << what << ": dot (" << x << ", " << y << ") is $" << std::hex << actual
                        << ", expected $" << *e;
        }
        ++mismatches;
      }
    }
  }
  EXPECT_EQ(mismatches, 0) << what;
}

// The state's palette against the entries a case derives; `first` entries from entry 0.
void expectPaletteEntries(const NesState& s, std::span<const std::uint8_t> entries,
                          std::size_t first = 0) {
  for (std::size_t i = 0; i < entries.size(); ++i) {
    EXPECT_EQ(s.ppu.palette[first + i], entries[i]) << "palette entry " << first + i;
  }
}

std::optional<Bytes> suiteImage() {
  std::optional<Bytes> image;
  loadOrSkip(NEASANT_240P_SUITE_DIR, "NEASANT_240P_SUITE_DIR", "NEASANT_REQUIRE_240P_SUITE",
             "240pee.nes", image);
  return image;
}

// The palette the help screens leave behind, which a pattern that writes only part of
// the palette shows through: gus_bg.sav's palette (nes/makefile, the gus_bg.sav rule) in
// entries 1 to 7, and helpscreen_palette (help.s) from entry 9.
constexpr std::uint8_t kHelpEntry3 = 0x18;

// PLUGE (stills.s, do_pluge; rectfiles.s, pluge_rects).
constexpr std::array<Rect, 8> kPlugeRects{{{0, 0, 256, 240, 0x00},
                                           {16, 48, 32, 192, 0x0A},
                                           {224, 48, 240, 192, 0x0A},
                                           {48, 48, 64, 192, 0x04},
                                           {192, 48, 208, 192, 0x04},
                                           {80, 48, 176, 96, 0x0C},
                                           {80, 96, 176, 144, 0x08},
                                           {80, 144, 176, 192, 0x04}}};
constexpr std::array<AttrRect, 2> kPlugeAttrs{{{0, 0, 256, 240, 0}, {80, 48, 176, 192, 1}}};

TEST(Suite240pPatterns, PlugeBarsBoxesEmphasisAndItsSecondPalette) {
  // stills.s, do_pluge: $3F05-$3F07 are $00, $10, $20 at the restart, $3F00-$3F03 the
  // pluge_palettes set the A button chooses, $0F $0D $04 $0A first and $0F $0D $2D $2D
  // second; Down toggles the three emphasis bits in $2001 (its "emphasis" byte, $E0 EORed
  // over BG_ON); the screen is nametable 0 with scroll (0, 0). rectfiles.s, pluge_rects:
  // the outer bars tile $0A, the inner $04, the three boxes $0C, $08 and $04 under
  // palette 1. nes.inc: BG_ON is $0A.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 0);

  Screen screen;
  screen.fill(kPlugeRects, kPlugeAttrs);
  Palette palette{0x0F, 0x0D, 0x04, 0x0A, 0x0F, 0x00, 0x10, 0x20};
  const NesState& s = m.state();
  EXPECT_EQ(bankOf(s.board), 2);
  EXPECT_EQ(s.ppu.ctrl, 0x80);
  EXPECT_EQ(s.ppu.mask, 0x0A);
  expectPaletteEntries(s, std::span(palette).first(8));
  expectPicture(keeper, "PLUGE", [&](int x, int y) -> std::optional<std::uint16_t> {
    return screenDot(screen, kSheet, palette, x, y);
  });
  // A dot by hand: (16, 48) is the outer bar's first pixel, colour 3 of tile $0A under
  // palette 0, $0A; (17, 48) colour 2, $04; (48, 48) the inner bar, colour 1, $0D;
  // (80, 48), (80, 96) and (80, 144) the boxes under palette 1, $20, $10 and $00.
  EXPECT_EQ(keeper.dots[48 * 256 + 16], 0x0A);
  EXPECT_EQ(keeper.dots[48 * 256 + 17], 0x04);
  EXPECT_EQ(keeper.dots[48 * 256 + 48], 0x0D);
  EXPECT_EQ(keeper.dots[48 * 256 + 80], 0x20);
  EXPECT_EQ(keeper.dots[96 * 256 + 80], 0x10);
  EXPECT_EQ(keeper.dots[144 * 256 + 80], 0x00);

  hold(m, kDown, 1);
  idle(m, 3);
  EXPECT_EQ(m.state().ppu.mask, 0xEA);
  expectPicture(keeper, "PLUGE under emphasis", [&](int x, int y) -> std::optional<std::uint16_t> {
    return screenDot(screen, kSheet, palette, x, y, 7);
  });

  hold(m, kDown, 1);
  idle(m, 3);
  hold(m, kA, 1);
  idle(m, 3);
  palette = {0x0F, 0x0D, 0x2D, 0x2D, 0x0F, 0x00, 0x10, 0x20};
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  expectPaletteEntries(m.state(), std::span(palette).first(8));
  expectPicture(keeper, "PLUGE with gray outer bars", [&](int x, int y) -> std::optional<std::uint16_t> {
    return screenDot(screen, kSheet, palette, x, y);
  });
}

// SMPTE colour bars and colour bars on gray (stills.s, do_bars; rectfiles.s, smpte_rects
// and cbgray_rects).
constexpr std::array<Rect, 24> kSmpteRects{{
    {0, 0, 32, 160, 0x04},     {32, 0, 40, 160, 0x10},    {40, 0, 72, 160, 0x08},
    {72, 0, 80, 160, 0x11},    {80, 0, 112, 160, 0x0C},   {112, 0, 144, 160, 0x04},
    {144, 0, 176, 160, 0x04},  {176, 0, 184, 160, 0x10},  {184, 0, 216, 160, 0x08},
    {216, 0, 224, 160, 0x11},  {224, 0, 256, 160, 0x0C},  {0, 160, 256, 240, 0x00},
    {0, 160, 32, 176, 0x0C},   {32, 160, 40, 176, 0x18},  {72, 160, 80, 176, 0x19},
    {80, 160, 112, 176, 0x04}, {144, 160, 176, 176, 0x0C}, {176, 160, 184, 176, 0x18},
    {216, 160, 224, 176, 0x19}, {224, 160, 256, 176, 0x04}, {0, 176, 48, 240, 0x04},
    {48, 176, 96, 240, 0x08},  {96, 176, 144, 240, 0x0C}, {184, 176, 200, 240, 0x08},
}};
constexpr std::array<AttrRect, 6> kSmpteAttrs{{{0, 0, 256, 240, 0},
                                               {112, 0, 144, 160, 3},
                                               {144, 0, 256, 160, 1},
                                               {0, 160, 112, 176, 1},
                                               {0, 176, 144, 240, 2},
                                               {160, 176, 256, 240, 3}}};
constexpr std::array<Rect, 21> kCbgrayRects{{
    {0, 0, 256, 240, 0x04},    {32, 48, 40, 96, 0x10},    {40, 48, 72, 96, 0x08},
    {72, 48, 80, 96, 0x11},    {80, 48, 112, 96, 0x0C},   {112, 48, 144, 96, 0x04},
    {144, 48, 176, 96, 0x04},  {176, 48, 184, 96, 0x10},  {184, 48, 216, 96, 0x08},
    {216, 48, 224, 96, 0x11},  {224, 48, 256, 96, 0x0C},  {0, 144, 32, 192, 0x0C},
    {32, 144, 40, 192, 0x12},  {40, 144, 72, 192, 0x08},  {72, 144, 80, 192, 0x13},
    {80, 144, 112, 192, 0x04}, {112, 144, 144, 192, 0x04}, {144, 144, 176, 192, 0x0C},
    {176, 144, 184, 192, 0x12}, {184, 144, 216, 192, 0x08}, {216, 144, 224, 192, 0x13},
}};
constexpr std::array<AttrRect, 5> kCbgrayAttrs{{{0, 0, 256, 240, 0},
                                                {112, 48, 144, 96, 3},
                                                {144, 48, 256, 96, 1},
                                                {0, 144, 112, 192, 1},
                                                {112, 144, 144, 192, 3}}};
// smpte_palettes: the first sixteen bytes at the low level, the next sixteen at the high.
constexpr Palette kSmpteLow{0x0F, 0x10, 0x28, 0x2C, 0x0F, 0x14, 0x16, 0x02,
                            0x0F, 0x0C, 0x20, 0x03, 0x0F, 0x1A, 0x0D, 0x00};
constexpr Palette kSmpteHigh{0x0F, 0x20, 0x38, 0x2C, 0x0F, 0x14, 0x16, 0x12,
                             0x0F, 0x0C, 0x20, 0x03, 0x0F, 0x2A, 0x0D, 0x00};

void expectBars(Nes& m, const PictureKeeper& keeper, const Screen& screen, const char* what) {
  // stills.s, do_bars: the sixteen palette bytes smpte_level selects, A EORing $10 into
  // it; ppu_screen_on_xy0 with carry clear, BG_ON and nametable 0.
  const NesState& s = m.state();
  EXPECT_EQ(s.ppu.ctrl, 0x80);
  EXPECT_EQ(s.ppu.mask, 0x0A);
  expectPaletteEntries(s, kSmpteLow);
  expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
    return screenDot(screen, kSheet, kSmpteLow, x, y);
  });
  hold(m, kA, 1);
  idle(m, 3);
  expectPaletteEntries(m.state(), kSmpteHigh);
  expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
    return screenDot(screen, kSheet, kSmpteHigh, x, y);
  });
}

TEST(Suite240pPatterns, SmpteColorBarsAtBothLevels) {
  // rectfiles.s, smpte_rects: seven bars of 32 with the two-colour edge tiles $10 and $11
  // between them, so the yellow begins at x = 38 and the cyan at 74; the reverse bars at
  // y 160 with $18 and $19; -I, white, +Q and the below-black patch at 176.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 2);
  Screen screen;
  screen.fill(kSmpteRects, kSmpteAttrs);
  expectBars(m, keeper, screen, "SMPTE colour bars");
  // By hand at the low level: (0, 0) gray $10; (37, 0) still gray and (38, 0) yellow $28;
  // (112, 0) green $1A under palette 3; (0, 160) blue $02 under palette 1; (48, 176)
  // white $20; (184, 176) below black $0D under palette 3.
  hold(m, kA, 1);  // back to the low level
  idle(m, 3);
  EXPECT_EQ(keeper.dots[0], 0x10);
  EXPECT_EQ(keeper.dots[37], 0x10);
  EXPECT_EQ(keeper.dots[38], 0x28);
  EXPECT_EQ(keeper.dots[112], 0x1A);
  EXPECT_EQ(keeper.dots[160 * 256 + 0], 0x02);
  EXPECT_EQ(keeper.dots[176 * 256 + 48], 0x20);
  EXPECT_EQ(keeper.dots[176 * 256 + 184], 0x0D);
}

TEST(Suite240pPatterns, ColorBarsOnGrayAtBothLevels) {
  // rectfiles.s, cbgray_rects: the whole screen tile $04 under palette 0, gray, the bars
  // at y 48 and reversed at 144 with the edge tiles $10 to $13.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 3);
  Screen screen;
  screen.fill(kCbgrayRects, kCbgrayAttrs);
  expectBars(m, keeper, screen, "colour bars on gray");
  // By hand at the high level: (0, 0) gray, now $20; (38, 48) yellow $38; (0, 144) blue
  // under palette 1, $12; (218, 144) the edge tile $13's colour 1 under palette 0, $20.
  EXPECT_EQ(keeper.dots[0], 0x20);
  EXPECT_EQ(keeper.dots[48 * 256 + 38], 0x38);
  EXPECT_EQ(keeper.dots[144 * 256 + 0], 0x12);
  EXPECT_EQ(keeper.dots[144 * 256 + 218], 0x20);
}

// Gradient colour bars (stills.s, do_gcbars; rectfiles.s, gcbars_grid, gcbars_nogrid and
// gcbars_labels; rectfill.s, gcbars_palette).
constexpr std::array<Rect, 12> kGcbarsRects{{
    {80, 32, 112, 64, 0x04},   {112, 32, 144, 64, 0x08},   {144, 32, 176, 64, 0x0C},
    {80, 80, 112, 112, 0x04},  {112, 80, 144, 112, 0x08},  {144, 80, 176, 112, 0x0C},
    {80, 128, 112, 160, 0x04}, {112, 128, 144, 160, 0x08}, {144, 128, 176, 160, 0x0C},
    {80, 176, 112, 208, 0x04}, {112, 176, 144, 208, 0x08}, {144, 176, 208, 208, 0x0C},
}};
constexpr std::array<AttrRect, 4> kGcbarsAttrs{{{0, 0, 256, 240, 0},
                                                {80, 32, 176, 64, 1},
                                                {80, 80, 176, 112, 2},
                                                {80, 128, 176, 160, 3}}};
// rf_load_yrgb_palette writes gcbars_palette over $3F01-$3F1B: the write to $3F10 lands
// on $3F00 (NESdev wiki, "PPU palettes", Memory Map), so the backdrop is $0F, and the
// palette RAM keeps six bits of $FF.
constexpr Palette kYrgb{0x0F, 0x00, 0x10, 0x20, 0x0F, 0x06, 0x16, 0x26,
                        0x0F, 0x0A, 0x1A, 0x2A, 0x0F, 0x02, 0x12, 0x22};
// The sprite palettes' entries 1 to 3: $FF kept as six bits, then the pale colour of each
// row.
constexpr std::array<std::uint8_t, 3> kPale{0x36, 0x3A, 0x32};

TEST(Suite240pPatterns, GradientColorBarsWithTheirPaleSpritesAndTheGrid) {
  // stills.s, do_gcbars: the labels' nametable is cleared to tile 0, the three layouts
  // are drawn, the grid's into nametable 1, pattern table 1 is cleared to $FF and the
  // pale colours are 8x16 sprites of tile $01 at x 176 to 207, four across and two down
  // in each of three rows from y 32, 80 and 128 (sprite_y 31, 79 and 127 plus one),
  // under sprite palettes 0, 1 and 2; the screen is ppu_oam_dma_screen_on_xy0 with
  // VBLANK_NMI|BG_0000|OBJ_8X16, sprites on, and A EORs 1 into it for the grid's
  // nametable. rectfiles.s, gcbars_grid: tile $16 with RF_ROWXOR|RF_COLXOR over the whole
  // screen, which rf_draw_rects turns into $16 $17 across even rows and $1E $1F across
  // odd ones (rectfill.s: the tile EORed with 1 after each tile and with 8 after each
  // row). The labels, "0" to "3" at y 24 and "Red", "Green", "Blue", "White" at x 48,
  // are the variable-width font's and are not pinned: their rows are left out where
  // their tiles land (the nametable holds them at row 3, x 80, 112, 144 and 176, one
  // tile each, and at rows 5, 11, 17 and 23, x 48 to 80).
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 1);

  Screen boxes;
  boxes.fill(kGcbarsRects, kGcbarsAttrs);
  Screen grid;
  for (int row = 0; row < 30; ++row)
    for (int col = 0; col < 32; ++col)
      grid.tiles[static_cast<std::size_t>(row * 32 + col)] =
          static_cast<std::uint8_t>(0x16 ^ (col & 1) ^ ((row & 1) << 3));
  grid.fill(kGcbarsRects, kGcbarsAttrs);

  const auto sprite = [](int x, int y) -> std::optional<std::uint16_t> {
    if (x < 176 || x >= 208) return std::nullopt;
    for (int row = 0; row < 3; ++row) {
      if (y >= 32 + 48 * row && y < 64 + 48 * row) return kPale[static_cast<std::size_t>(row)];
    }
    return std::nullopt;
  };
  const auto label = [](int x, int y) {
    if (y >= 24 && y < 32) return (x >= 80 && x < 88) || (x >= 112 && x < 120) || (x >= 144 && x < 152) || (x >= 176 && x < 184);
    if (x >= 48 && x < 80) return (y >= 40 && y < 48) || (y >= 88 && y < 96) || (y >= 136 && y < 144) || (y >= 184 && y < 192);
    return false;
  };

  const NesState& s = m.state();
  EXPECT_EQ(s.ppu.ctrl, 0xA0);
  EXPECT_EQ(s.ppu.mask, 0x1E);
  expectPaletteEntries(s, kYrgb);
  for (std::size_t row = 0; row < 3; ++row) {
    expectPaletteEntries(s, std::array<std::uint8_t, 3>{0x3F, 0x3F, kPale[row]}, 17 + 4 * row);
  }
  expectPicture(keeper, "gradient colour bars", [&](int x, int y) -> std::optional<std::uint16_t> {
    if (label(x, y)) return std::nullopt;
    if (const auto dot = sprite(x, y)) return dot;
    return screenDot(boxes, kSheet, kYrgb, x, y);
  });
  // By hand: (80, 32) red 0, colour 1 of palette 1, $06; (144, 32) red 2, $26; (176, 32)
  // the pale red sprite, $36; (80, 176) white 0, $00; (144, 176) $20; (0, 0) the backdrop
  // $0F.
  EXPECT_EQ(keeper.dots[32 * 256 + 80], 0x06);
  EXPECT_EQ(keeper.dots[32 * 256 + 144], 0x26);
  EXPECT_EQ(keeper.dots[32 * 256 + 176], 0x36);
  EXPECT_EQ(keeper.dots[176 * 256 + 80], 0x00);
  EXPECT_EQ(keeper.dots[176 * 256 + 144], 0x20);
  EXPECT_EQ(keeper.dots[0], 0x0F);

  hold(m, kA, 1);
  idle(m, 3);
  EXPECT_EQ(m.state().ppu.ctrl, 0xA1);
  expectPicture(keeper, "gradient colour bars with the grid", [&](int x, int y) -> std::optional<std::uint16_t> {
    if (const auto dot = sprite(x, y)) return dot;
    return screenDot(grid, kSheet, kYrgb, x, y);
  });
}

// Colour bleed and full-screen stripes (stills.s, do_generic_color_bleed and
// prepare_color_bleed_tiles; rectfiles.s, bleed_rects and fullstripes_rects).
constexpr std::array<Rect, 11> kBleedRects{{
    {0, 0, 256, 240, 0x00},    {16, 24, 120, 56, 0x01},   {16, 64, 120, 96, 0x01},
    {16, 104, 120, 136, 0x02}, {16, 144, 120, 176, 0x02}, {16, 184, 120, 216, 0x01},
    {136, 24, 240, 56, 0x01},  {136, 64, 240, 96, 0x02},  {136, 104, 240, 136, 0x02},
    {136, 144, 240, 176, 0x02}, {136, 184, 240, 216, 0x03},
}};
constexpr std::array<AttrRect, 5> kBleedAttrs{{{0, 0, 256, 240, 0},
                                               {128, 16, 240, 144, 2},
                                               {16, 64, 240, 96, 1},
                                               {16, 144, 240, 176, 3},
                                               {16, 176, 128, 224, 3}}};
constexpr std::array<Rect, 1> kStripesRects{{{0, 0, 256, 240, 0x02}}};
constexpr std::array<AttrRect, 1> kStripesAttrs{{{0, 0, 256, 240, 3}}};
// bleed_palette's twenty bytes: the write to $3F10 lands on $3F00.
constexpr Palette kBleedPalette{0x0F, 0x16, 0x12, 0x04, 0x0F, 0x2A, 0x2C, 0x04,
                                0x0F, 0x28, 0x24, 0x04, 0x0F, 0x00, 0x20, 0x04};

// The four tiles prepare_color_bleed_tiles leaves at $0000-$003F: tile 0 all zero, and
// from the pattern byte P of each row, bleedtile_top on even rows and bleedtile_bottom on
// odd ones EORed with the flip value, tile 1 with P in its low bytes alone, tile 2 with P
// in its high bytes alone and tile 3 with P in the low bytes and its complement in the
// high. (The line image's text, "Frame" and its digits, begins at x 24, so nothing of it
// is in the first three tiles.) `shape` 0 is horizontal, 1 vertical, 2 the checkerboard.
std::array<Tile, 4> bleedTiles(int shape, std::uint8_t flip) {
  constexpr std::array<std::uint8_t, 3> top{0x00, 0x55, 0x55};
  constexpr std::array<std::uint8_t, 3> bottom{0xFF, 0x55, 0xAA};
  std::array<Tile, 4> tiles{};
  for (int row = 0; row < 8; ++row) {
    const auto p = static_cast<std::uint8_t>((row % 2 == 0 ? top : bottom)[static_cast<std::size_t>(shape)] ^ flip);
    tiles[1].low[static_cast<std::size_t>(row)] = p;
    tiles[2].high[static_cast<std::size_t>(row)] = p;
    tiles[3].low[static_cast<std::size_t>(row)] = p;
    tiles[3].high[static_cast<std::size_t>(row)] = static_cast<std::uint8_t>(~p);
  }
  return tiles;
}

TEST(Suite240pPatterns, ColorBleedInItsThreeShapesAndFlipped) {
  // stills.s, do_generic_color_bleed: bleed_palette, the layout, the frame counter's
  // sprites hidden until Select (bg_type's bit 7 is the carry ppu_screen_on takes), A
  // steps the shape through horizontal, vertical and checkerboard, and any direction key
  // EORs $FF into the flip value. The palette is $3F00-$3F13.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 4);
  Screen screen;
  screen.fill(kBleedRects, kBleedAttrs);
  const NesState& s = m.state();
  EXPECT_EQ(s.ppu.ctrl, 0x80);
  EXPECT_EQ(s.ppu.mask, 0x0A);
  expectPaletteEntries(s, kBleedPalette);
  const auto check = [&](const char* what, int shape, std::uint8_t flip) {
    const std::array<Tile, 4> tiles = bleedTiles(shape, flip);
    expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
      return screenDot(screen, tiles, kBleedPalette, x, y);
    });
  };
  check("colour bleed, horizontal", 0, 0x00);
  // By hand: (16, 24) is an even row, colour 0, $0F, and (16, 25) colour 1 of palette 0,
  // red $16; (136, 185) colour 1 of tile 3 under palette 0, $16, and (136, 184) its colour
  // 2, $12; (16, 65) colour 1 of palette 1, green $2A; (16, 145) colour 2 of palette 3,
  // white $20.
  EXPECT_EQ(keeper.dots[24 * 256 + 16], 0x0F);
  EXPECT_EQ(keeper.dots[25 * 256 + 16], 0x16);
  EXPECT_EQ(keeper.dots[185 * 256 + 136], 0x16);
  EXPECT_EQ(keeper.dots[184 * 256 + 136], 0x12);
  EXPECT_EQ(keeper.dots[65 * 256 + 16], 0x2A);
  EXPECT_EQ(keeper.dots[145 * 256 + 16], 0x20);
  hold(m, kA, 1);
  idle(m, 3);
  check("colour bleed, vertical", 1, 0x00);
  hold(m, kA, 1);
  idle(m, 3);
  check("colour bleed, checkerboard", 2, 0x00);
  hold(m, kUp, 1);
  idle(m, 3);
  check("colour bleed, checkerboard flipped", 2, 0xFF);
}

TEST(Suite240pPatterns, FullScreenStripesHorizontalAndVertical) {
  // main.s: the second page's seventh item; stills.s, do_full_stripes: the same screen
  // with fullstripes_rects, tile $02 under palette 3 everywhere, so odd rows are white
  // $20 and even rows the backdrop $0F, and after A odd columns.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 1, 6);
  Screen screen;
  screen.fill(kStripesRects, kStripesAttrs);
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  expectPaletteEntries(m.state(), kBleedPalette);
  const auto check = [&](const char* what, int shape) {
    const std::array<Tile, 4> tiles = bleedTiles(shape, 0x00);
    expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
      return screenDot(screen, tiles, kBleedPalette, x, y);
    });
  };
  check("full-screen stripes, horizontal", 0);
  EXPECT_EQ(keeper.dots[0], 0x0F);
  EXPECT_EQ(keeper.dots[256], 0x20);
  hold(m, kA, 1);
  idle(m, 3);
  check("full-screen stripes, vertical", 1);
  EXPECT_EQ(keeper.dots[0], 0x0F);
  EXPECT_EQ(keeper.dots[1], 0x20);
}

// Gray ramp (stills.s, do_gray_ramp; rectfiles.s, gray_ramp_rects).
std::vector<Rect> grayRampRects() {
  std::vector<Rect> rects{{0, 0, 256, 240, 0x00}};
  for (int k = 0; k < 12; ++k) {
    rects.push_back({32 + 16 * k, 24, 48 + 16 * k, 120, static_cast<std::uint8_t>(k + 1)});
  }
  for (int k = 0; k < 12; ++k) {
    rects.push_back({32 + 16 * k, 120, 48 + 16 * k, 216, static_cast<std::uint8_t>(12 - k)});
  }
  return rects;
}

TEST(Suite240pPatterns, GrayRampDithersUpAndDown) {
  // stills.s, do_gray_ramp: the standard tiles, rf_load_yrgb_palette and the layout,
  // nametable 0 and BG_ON. rectfiles.s, gray_ramp_rects: twelve columns of 16 from x 32,
  // tiles $01 to $0C down from y 24 and $0C to $01 from y 120, under palette 0, so the
  // dithers mix $0F, $00, $10 and $20.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 7);
  Screen screen;
  const std::vector<Rect> rects = grayRampRects();
  const std::array<AttrRect, 1> attrs{{{0, 0, 256, 240, 0}}};
  screen.fill(rects, attrs);
  EXPECT_EQ(m.state().ppu.ctrl, 0x80);
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  expectPaletteEntries(m.state(), kYrgb);
  expectPicture(keeper, "gray ramp", [&](int x, int y) -> std::optional<std::uint16_t> {
    return screenDot(screen, kSheet, kYrgb, x, y);
  });
  // By hand: tile $01's first row is colour 1 at x 0 and 4 and colour 0 between, so
  // (32, 24) is $00 and (33, 24) $0F; (80, 24) tile $04, solid colour 1, $00; (208, 24)
  // tile $0C, $20; (32, 120) tile $0C, $20; (208, 215) tile $01's odd row, $0F at x 0.
  EXPECT_EQ(keeper.dots[24 * 256 + 32], 0x00);
  EXPECT_EQ(keeper.dots[24 * 256 + 33], 0x0F);
  EXPECT_EQ(keeper.dots[24 * 256 + 80], 0x00);
  EXPECT_EQ(keeper.dots[24 * 256 + 208], 0x20);
  EXPECT_EQ(keeper.dots[120 * 256 + 32], 0x20);
  EXPECT_EQ(keeper.dots[215 * 256 + 208], 0x0F);
}

TEST(Suite240pPatterns, SolidColorScreenWhiteWindowedBlackAndRed) {
  // stills.s, do_solid_color: white first, cur_color 3 with the colour box closed, so
  // $3F00-$3F03 are all white_color $20 and the "Color:" text has its own colour; Select
  // EORs $0F into is_windowed, which makes the backdrop and the text's two colours $0F
  // and leaves $3F01, the window's tile $04 from solid_color_rects at x 48 to 207 and
  // y 48 to 191, white; Right from white is black_color $0F, and Right again wraps to
  // solid_color_rgb's first, red $16, all four entries each time.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 8);
  const auto solid = [&](const char* what, std::uint16_t dot) {
    expectPicture(keeper, what, [&](int, int) -> std::optional<std::uint16_t> { return dot; });
  };
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x20, 0x20, 0x20, 0x20});
  solid("solid white", 0x20);
  hold(m, kSelect, 1);
  idle(m, 3);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x0F, 0x20, 0x0F, 0x0F});
  expectPicture(keeper, "white in a window", [&](int x, int y) -> std::optional<std::uint16_t> {
    return (x >= 48 && x < 208 && y >= 48 && y < 192) ? 0x20 : 0x0F;
  });
  hold(m, kSelect, 1);
  idle(m, 3);
  hold(m, kRight, 1);
  idle(m, 3);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x0F, 0x0F, 0x0F, 0x0F});
  solid("solid black", 0x0F);
  hold(m, kRight, 1);
  idle(m, 3);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x16, 0x16, 0x16, 0x16});
  solid("solid red", 0x16);
}

TEST(Suite240pPatterns, IreRectangleItsFadingTextAndEmphasis) {
  // stills.s, do_ire: level 6 of irelevel_bg and irelevel_fg, $1D and $20; each frame
  // $3F00 is the background level, $3F01 $02 and $3F02 $38 while disappear_time counts
  // down from 120 and the background level after, and $3F03 the foreground level; A EORs
  // the emphasis into ire_emph, so $2001 takes TINT_R|TINT_G|TINT_B over BG_ON and the
  // text comes back for 120 frames; Up moves to level 7, $00 over $20. rectfiles.s,
  // ire_rects: tile $0C over x 64 to 191 and y 64 to 175, the text's tiles at x 160 to 223
  // and y 192 to 199, which are not pinned while the text shows.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 9);
  const auto ire = [&](const char* what, std::uint8_t background, std::uint8_t foreground,
                       std::uint8_t emphasis, bool text) {
    expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
      if (text && x >= 160 && x < 224 && y >= 192 && y < 200) return std::nullopt;
      const bool inside = x >= 64 && x < 192 && y >= 64 && y < 176;
      return static_cast<std::uint16_t>((inside ? foreground : background) | (emphasis << 6));
    });
  };
  EXPECT_EQ(m.state().ppu.ctrl, 0x80);
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x1D, 0x02, 0x38, 0x20});
  ire("IRE with its text", 0x1D, 0x20, 0, true);
  idle(m, 120);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x1D, 0x1D, 0x1D, 0x20});
  ire("IRE after the text fades", 0x1D, 0x20, 0, false);
  hold(m, kA, 1);
  idle(m, 3);
  EXPECT_EQ(m.state().ppu.mask, 0xEA);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x1D, 0x02, 0x38, 0x20});
  ire("IRE under emphasis with its text", 0x1D, 0x20, 7, true);
  idle(m, 130);
  ire("IRE under emphasis after the text fades", 0x1D, 0x20, 7, false);
  hold(m, kUp, 1);
  idle(m, 130);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x00, 0x00, 0x00, 0x20});
  ire("IRE at level 7 under emphasis", 0x00, 0x20, 7, false);
}

// Chroma crosstalk (stills.s, do_crosstalk).
// The 48 bytes the screen writes at $0010: %11011011 stored and rotated right through the
// carry each time, so every third byte repeats, and tiles 1 to 3 take sixteen each.
std::uint8_t crosstalkByte(int index) {
  constexpr std::array<std::uint8_t, 3> bytes{0xDB, 0x6D, 0xB6};
  return bytes[static_cast<std::size_t>(index % 3)];
}
Tile crosstalkTile(int tile) {
  Tile t;
  for (int row = 0; row < 8; ++row) {
    t.low[static_cast<std::size_t>(row)] = crosstalkByte((tile - 1) * 16 + row);
    t.high[static_cast<std::size_t>(row)] = crosstalkByte((tile - 1) * 16 + 8 + row);
  }
  return t;
}
// The nametable: 288 bytes of 1, 2, 3 repeating from $2160, nine rows from row 11, and
// the word's columns written downward from $2182, one tile a bit of xtalk_word_shape's
// 28 bytes from bit 0, each the stripe tile there plus the bit, 4 wrapping to 1, until
// the byte's remaining bits are zero.
Screen crosstalkScreen() {
  constexpr std::array<std::uint8_t, 28> shape{
      0x7F, 0x7F, 0x0E, 0x1C, 0x38, 0x7F, 0x7F, 0x00, 0x01, 0x01, 0x7F, 0x7F, 0x01, 0x01,
      0x00, 0x26, 0x4F, 0x4D, 0x59, 0x79, 0x32, 0x00, 0x3E, 0x7F, 0x41, 0x41, 0x63, 0x22};
  Screen screen;
  for (int n = 0; n < 288; ++n) {
    screen.tiles[static_cast<std::size_t>(11 * 32 + n)] = static_cast<std::uint8_t>(n % 3 + 1);
  }
  for (int column = 0; column < 28; ++column) {
    std::uint8_t remaining = shape[static_cast<std::size_t>(column)];
    for (int k = 0;; ++k) {
      std::uint8_t& tile = screen.tiles[static_cast<std::size_t>((12 + k) * 32 + 2 + column)];
      const std::uint8_t bit = remaining & 1;
      remaining >>= 1;
      tile = static_cast<std::uint8_t>(tile + bit == 4 ? 1 : tile + bit);
      if (remaining == 0) break;
    }
  }
  return screen;
}
// The palette step the screen takes every sixteen frames: $3F01 up by one, wrapping from
// $1C to $11, and $3F02 and $3F03 each four above the one before, less $0C from $1D up.
std::uint8_t crosstalkNext(std::uint8_t entry) {
  const int next = entry + 4;
  return static_cast<std::uint8_t>(next >= 0x1D ? next - 0x0C : next);
}

TEST(Suite240pPatterns, ChromaCrosstalkStripesAndTheirCycling) {
  // main.s: the twelfth item; help.s, flashing_consent: the health warning page first,
  // which A accepts. stills.s, do_crosstalk: the three stripe tiles, nine rows of them
  // with the word written over, $3F01-$3F03 from palette_base ($16 at the start) with
  // the +4 steps, palette_base up by one every sixteen frames from $11 to $1C; the
  // backdrop is left as the help screen had it, $0F; nametable 0 and BG_ON.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 11);
  idle(m, 20);
  hold(m, kA, 1);
  idle(m, 10);
  const Screen screen = crosstalkScreen();
  const std::array<Tile, 4> tiles{Tile{}, crosstalkTile(1), crosstalkTile(2), crosstalkTile(3)};
  const NesState& s = m.state();
  EXPECT_EQ(s.ppu.ctrl, 0x80);
  EXPECT_EQ(s.ppu.mask, 0x0A);
  const std::uint8_t base = s.ppu.palette[1];
  EXPECT_GE(base, 0x11);
  EXPECT_LE(base, 0x1C);
  EXPECT_EQ(s.ppu.palette[2], crosstalkNext(base));
  EXPECT_EQ(s.ppu.palette[3], crosstalkNext(crosstalkNext(base)));
  const auto check = [&](const char* what, std::uint8_t b) {
    const Palette palette{0x0F, b, crosstalkNext(b), crosstalkNext(crosstalkNext(b))};
    expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
      return screenDot(screen, tiles, palette, x, y);
    });
  };
  check("chroma crosstalk", base);
  // By hand: tile 1's first row is $DB over $B6, so x 0 is colour 3, x 1 colour 1 (the
  // high byte's bit clear) and x 2 colour 2 (the low byte's bit clear); (0, 87) is the
  // backdrop above the stripes.
  EXPECT_EQ(keeper.dots[88 * 256 + 0], crosstalkNext(crosstalkNext(base)));
  EXPECT_EQ(keeper.dots[88 * 256 + 1], base);
  EXPECT_EQ(keeper.dots[88 * 256 + 2], crosstalkNext(base));
  EXPECT_EQ(keeper.dots[87 * 256 + 0], 0x0F);
  idle(m, 16);
  const std::uint8_t stepped = static_cast<std::uint8_t>(base == 0x1C ? 0x11 : base + 1);
  EXPECT_EQ(m.state().ppu.palette[1], stepped);
  check("chroma crosstalk a step on", stepped);
}

// Convergence (stills.s, do_convergence; tilesets/convergence.png's five tiles as
// pilbmp2nes.py emits them: tile 0 solid colour 3, 1 with colour 2 down its right
// column, 2 with colour 2 along its bottom row, 3 with both, 4 the grid cell).
constexpr std::array<Tile, 5> kConvergenceTiles{{
    striped(0xFF, 0xFF, 0xFF, 0xFF),
    striped(0xFE, 0xFE, 0xFF, 0xFF),
    Tile{{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}},
    Tile{{0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0x00}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}},
    Tile{{0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x7D}, {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x83}},
}};

TEST(Suite240pPatterns, ConvergenceGridColorBlocksAndBorders) {
  // stills.s, do_convergence: nametable 0 is cleared to tile 4 with attribute 0 and
  // nametable 1 written in code, tile 1 in every fourth column, tiles 2 and 3 along every
  // fourth row, its attribute bytes $00 $55 across even pairs of rows and $AA $FF across
  // odd ones; the grid side's palette is gridinvert, $0F, over as many entries as
  // gridlinestype plus one and its EOR with $2F, $20, over the next four; the colour
  // side's four palettes are $0F, $0F, the border colour ORed over convergence_rside_
  // palette's entry and the entry itself, white $20, blue $12, green $2A and red $16, so
  // Up's $0F border makes colour 2 $2F and $1F; A switches sides through $2000's low
  // bit, Select EORs $2F into gridinvert, Down steps gridlinestype.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 6);

  Screen grid;
  grid.tiles.fill(4);
  Screen blocks;
  for (int row = 0; row < 30; ++row) {
    for (int col = 0; col < 32; ++col) {
      std::uint8_t tile = 0;
      if (col % 4 == 3) tile |= 1;
      if (row % 4 == 3) tile |= 2;
      blocks.tiles[static_cast<std::size_t>(row * 32 + col)] = tile;
    }
  }
  for (int cy = 0; cy < 15; ++cy)
    for (int cx = 0; cx < 16; ++cx)
      blocks.cells[static_cast<std::size_t>(cy * 16 + cx)] =
          static_cast<std::uint8_t>(((cy / 2) & 1) * 2 + ((cx / 2) & 1));

  const auto gridPalette = [](int lines, std::uint8_t invert) {
    Palette p{};
    for (int i = 0; i <= lines; ++i) p[static_cast<std::size_t>(i)] = invert;
    for (int i = lines + 1; i <= lines + 4 && i < 16; ++i) p[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(invert ^ 0x2F);
    return p;
  };
  const auto blocksPalette = [](std::uint8_t border) {
    constexpr std::array<std::uint8_t, 4> rside{0x20, 0x12, 0x2A, 0x16};
    Palette p{};
    for (int i = 0; i < 4; ++i) {
      p[static_cast<std::size_t>(4 * i)] = 0x0F;
      p[static_cast<std::size_t>(4 * i + 1)] = 0x0F;
      p[static_cast<std::size_t>(4 * i + 2)] = static_cast<std::uint8_t>(border | rside[static_cast<std::size_t>(i)]);
      p[static_cast<std::size_t>(4 * i + 3)] = rside[static_cast<std::size_t>(i)];
    }
    return p;
  };
  // The grid side writes `lines` + 5 entries and leaves the rest; the colour side all
  // sixteen.
  const auto check = [&](const char* what, const Screen& screen, const Palette& palette,
                         std::size_t written) {
    expectPaletteEntries(m.state(), std::span(palette).first(written));
    expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
      return screenDot(screen, kConvergenceTiles, palette, x, y);
    });
  };
  EXPECT_EQ(m.state().ppu.ctrl, 0x80);
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  check("convergence grid", grid, gridPalette(0, 0x0F), 5);
  // By hand: (7, 0) and (0, 7) are on the lines, $20; (0, 0) is not, $0F.
  EXPECT_EQ(keeper.dots[7], 0x20);
  EXPECT_EQ(keeper.dots[7 * 256], 0x20);
  EXPECT_EQ(keeper.dots[0], 0x0F);

  hold(m, kA, 1);
  idle(m, 3);
  EXPECT_EQ(m.state().ppu.ctrl, 0x81);
  check("convergence colour blocks", blocks, blocksPalette(0x00), 16);
  EXPECT_EQ(keeper.dots[0], 0x20);
  EXPECT_EQ(keeper.dots[32], 0x12);
  EXPECT_EQ(keeper.dots[32 * 256], 0x2A);
  EXPECT_EQ(keeper.dots[32 * 256 + 32], 0x16);
  hold(m, kUp, 1);
  idle(m, 3);
  check("convergence colour blocks with borders", blocks, blocksPalette(0x0F), 16);
  EXPECT_EQ(keeper.dots[31], 0x2F);
  EXPECT_EQ(keeper.dots[31 * 256], 0x2F);
  EXPECT_EQ(keeper.dots[63], 0x1F);

  hold(m, kA, 1);
  idle(m, 3);
  hold(m, kSelect, 1);
  idle(m, 3);
  EXPECT_EQ(m.state().ppu.ctrl, 0x80);
  check("convergence grid inverted", grid, gridPalette(0, 0x20), 5);
  hold(m, kDown, 1);
  idle(m, 3);
  check("convergence dots inverted", grid, gridPalette(1, 0x20), 6);
  hold(m, kDown, 1);
  idle(m, 3);
  check("convergence crosses inverted", grid, gridPalette(2, 0x20), 7);
}

TEST(Suite240pPatterns, SharpnessPaletteAndItsBrickWall) {
  // stills.s, do_sharpness: the picture is the suite's image file sharpness.png through
  // load_iu53_file and is not pinned; its palette is the one the makefile builds the file
  // with (nes/makefile, the sharpness.sav rule); nametable 1 is cleared to tile $FF with
  // attribute $55, palette 1, and tile $FF at $0FF0 is bricks_tile's sixteen bytes; A
  // EORs 1 into $2000's nametable bit.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 10);
  idle(m, 20);
  constexpr Palette kSharpness{0x00, 0x0F, 0x20, 0x24, 0x00, 0x06, 0x07, 0x10,
                               0x00, 0x24, 0x24, 0x24, 0x00, 0x24, 0x24, 0x24};
  EXPECT_EQ(m.state().ppu.ctrl, 0x80);
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  expectPaletteEntries(m.state(), kSharpness);
  hold(m, kA, 1);
  idle(m, 3);
  EXPECT_EQ(m.state().ppu.ctrl, 0x81);
  constexpr Tile kBricks{{0xC0, 0x30, 0x0C, 0x87, 0xE3, 0x37, 0x0F, 0x03},
                         {0xFF, 0xFF, 0xFF, 0x7B, 0xDD, 0xF9, 0xFD, 0xFF}};
  expectPicture(keeper, "the brick wall", [&](int x, int y) -> std::optional<std::uint16_t> {
    return backgroundDot(kSharpness, 1, kBricks.colour(x & 7, y & 7));
  });
  // By hand: (0, 0) colour 3, $10; (2, 0) colour 2, $07; (0, 3) colour 1, $06.
  EXPECT_EQ(keeper.dots[0], 0x10);
  EXPECT_EQ(keeper.dots[2], 0x07);
  EXPECT_EQ(keeper.dots[3 * 256], 0x06);
}

TEST(Suite240pPatterns, MonoscopeLevelsAndItsPaletteAlone) {
  // stills.s, do_monoscope: the picture is the suite's image file monoscope60.png through
  // load_iu53_file, with no attributes and no palette in the file, and is not pinned;
  // each frame $3F00-$3F02 take monoscope_bglevels and monoscope_fglevels at test_state,
  // 1 at the start, $0F and $00, then $16; Up and Right step test_state, so level 2 is
  // $0F and $10; $3F03 is left as the help screen's background image set it. The
  // nametable's attributes are 0, so every dot is one of the four entries.
  const std::optional<Bytes> image = suiteImage();
  if (!image) return;
  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  m.setFrameObserver(&keeper);
  openMenuItem(m, 0, 5);
  idle(m, 20);
  const auto fromPalette = [&](const char* what) {
    const std::array<std::uint8_t, 32>& p = m.state().ppu.palette;
    expectPicture(keeper, what, [&](int x, int y) -> std::optional<std::uint16_t> {
      const std::uint16_t dot = keeper.dots[static_cast<std::size_t>(y * 256 + x)];
      const bool one = dot == p[0] || dot == p[1] || dot == p[2] || dot == p[3];
      return one ? dot : static_cast<std::uint16_t>(0xFFFF);
    });
  };
  EXPECT_EQ(m.state().ppu.ctrl, 0x80);
  EXPECT_EQ(m.state().ppu.mask, 0x0A);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x0F, 0x00, 0x16, kHelpEntry3});
  fromPalette("the monoscope at level 1");
  hold(m, kUp, 1);
  idle(m, 3);
  expectPaletteEntries(m.state(), std::array<std::uint8_t, 4>{0x0F, 0x10, 0x16, kHelpEntry3});
  fromPalette("the monoscope at level 2");
}

}  // namespace
