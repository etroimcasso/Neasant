#include "neasant/mappers/axrom.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

// AxROM on the pins and on the machine. Each case names the NESdev wiki page and section
// it is read from, "AxROM", "NES 2.0 submappers", "Bus conflict", "Mirroring", "iNES" and
// "Cartridge connector".

namespace {

using neasant::Axrom;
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
using neasant::Nes;
using neasant::NesConfig;
using neasant::PpuPins;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;

// The board's PRG bank, 32 KB: two of the header's 16 KB units.
constexpr std::size_t kBank = 32768;
constexpr std::size_t kUnit = 16384;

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

// An iNES header naming mapper 7 with `prgUnits` of 16 KB, CHR RAM, byte 8 zero,
// horizontal unless `vertical`: the library's shape.
Header axromHeader(std::uint8_t prgUnits, bool vertical = false) {
  return inesHeader(
      {.prgUnits = prgUnits, .chrUnits = 0, .mapper = 7, .verticalMirroring = vertical});
}

// A NES 2.0 header naming mapper 7 with 8 KB of CHR RAM and the submapper and the PRG
// RAM's shift named.
Header axromNes2Header(std::uint16_t prgUnits, std::uint8_t submapper,
                       std::uint8_t prgRamShift = 0) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = 0,
                     .mapper = 7,
                     .submapper = submapper,
                     .prgRamShift = prgRamShift,
                     .chrRamShift = 7});
}

// An image under `header` with every 32 KB bank marked: bank `b` holds $10 + b at its
// offset 0, $FF at its offset 1 so a write through that byte passes the AND whole, and
// $20 + b at its offset $7FF9; the three vectors at the top of every bank point at
// `entry`, since the board boots from bank 0 and a program runs from whichever bank it
// selects.
Bytes markedImage(const Header& header, std::size_t banks, std::uint16_t entry = 0x8000) {
  Bytes image = authoredImage(header, banks * kBank, 0, entry);
  for (std::size_t b = 0; b < banks; ++b) {
    prgAt(image, b * kBank) = static_cast<std::uint8_t>(0x10 + b);
    prgAt(image, b * kBank + 1) = 0xFF;
    prgAt(image, b * kBank + 0x7FF9) = static_cast<std::uint8_t>(0x20 + b);
    for (std::size_t slot = 0; slot < 3; ++slot) {
      prgAt(image, b * kBank + 0x7FFA + slot * 2) = static_cast<std::uint8_t>(entry & 0xFF);
      prgAt(image, b * kBank + 0x7FFB + slot * 2) = static_cast<std::uint8_t>(entry >> 8);
    }
  }
  return image;
}

// Places the same bytes at `offset` into every 32 KB bank.
void placeInEveryBank(Bytes& image, std::size_t banks, std::size_t offset,
                      std::span<const std::uint8_t> bytes) {
  for (std::size_t b = 0; b < banks; ++b) placeProgram(image, b * kBank + offset, bytes);
}

// The register's two fields as the board holds them.
std::uint8_t bankOf(const Board& board) {
  return std::get<Axrom>(board).bank;
}
bool pageOf(const Board& board) {
  return std::get<Axrom>(board).upperPage;
}

// CIRAM A10 as the board drives it for a nametable address.
bool ciramA10At(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  Bytes chrRam(8192);
  return readPpu(board, cartridge, address, chrRam).second.ciramA10;
}

// A four-bank machine image whose program, at $C100 in every bank, selects bank 1 and
// stores its mark at $00, selects bank 2 and stores its mark at $01, selects bank 2 with
// the upper page, and loops.
Bytes bankSwitchingImage() {
  Bytes image = markedImage(axromHeader(8), 4, 0xC100);
  const Bytes program{
      0xA9, 0x01, 0x8D, 0x01, 0x80,  // LDA #$01; STA $8001
      0xAD, 0x00, 0x80, 0x85, 0x00,  // LDA $8000; STA $00
      0xA9, 0x02, 0x8D, 0x01, 0x80,  // LDA #$02; STA $8001
      0xAD, 0x00, 0x80, 0x85, 0x01,  // LDA $8000; STA $01
      0xA9, 0x12, 0x8D, 0x01, 0x80,  // LDA #$12; STA $8001
      0x4C, 0x19, 0xC1,              // JMP $C119
  };
  placeInEveryBank(image, 4, 0x4100, program);
  return image;
}

// ---- AxromBoard ----

TEST(AxromBoard, BoardForRefusals) {
  // NESdev wiki, "AxROM": the infobox, Board types, Overview, Registers and Variants;
  // "NES 2.0 submappers", 007; "iNES", Flags 8.
  const std::string prgRom =
      "AxROM carries a power of two from 32 KB to 256 KB of PRG ROM in 32 KB banks; the "
      "header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(3), 3 * kUnit, 0)), prgRom + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(1), kUnit, 0)), prgRom + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(0), 0, 0)), prgRom + "0 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromNes2Header(32, 0), 32 * kUnit, 0)),
            prgRom + "524288 bytes");

  const std::string chr = "AxROM carries 8 KB of CHR RAM and no CHR ROM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8, .chrUnits = 1, .mapper = 7}),
                                       8 * kUnit, 8192)),
            chr + "8192 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(8), 8 * kUnit, 0,
                                       {.chrRamBytes = std::size_t{16384}})),
            chr + "0 bytes of CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 7}),
                                       8 * kUnit, 0)),
            chr + "0 bytes of CHR ROM and 0 of CHR RAM");

  const std::string prgRam = "AxROM carries no PRG RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 7, .prgRamUnits = 2}),
                8 * kUnit, 0)),
            prgRam + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(8), 8 * kUnit, 0,
                                       {.prgRamBytes = std::size_t{2048}})),
            prgRam + "2048 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromNes2Header(8, 0, 4), 8 * kUnit, 0)),
            prgRam + "1024 bytes");

  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(8), 8 * kUnit, 0,
                                       {.mirroring = Mirroring::FourScreen})),
            "AxROM has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8,
                                                   .chrUnits = 0,
                                                   .mapper = 7,
                                                   .alternativeNametables = true}),
                                       8 * kUnit, 0)),
            "AxROM has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");

  EXPECT_EQ(boardRefusal(cartridgeFrom(axromNes2Header(8, 3), 8 * kUnit, 0)),
            "submapper 3 is not one of mapper 7's");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromNes2Header(8, 15), 8 * kUnit, 0)),
            "submapper 15 is not one of mapper 7's");
  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(8), 8 * kUnit, 0,
                                       {.submapper = std::uint8_t{8}})),
            "submapper 8 is not one of mapper 7's");

  EXPECT_EQ(boardRefusal(cartridgeFrom(axromHeader(8), 8 * kUnit, 0,
                                       {.mirroring = Mirroring::Other})),
            "a mirroring of Other is a board's own arrangement, made by a register per "
            "nametable (TxSROM), not one the config names; name horizontal, vertical, a "
            "single screen or four screens");

  const std::string unbuilt =
      boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kUnit, 8192));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255 is not built; the boards built are 0 (NROM)"));
  EXPECT_NE(unbuilt.find("7 (AxROM)"), std::string::npos);
}

TEST(AxromBoard, BoardForAcceptsEveryShape) {
  // NESdev wiki, "AxROM": the infobox, Board types and Overview; "NES 2.0", bytes 8, 10
  // and 11.
  const std::vector<Cartridge> shapes{
      cartridgeFrom(axromHeader(2), 2 * kUnit, 0),
      cartridgeFrom(axromHeader(4), 4 * kUnit, 0),
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0),
      cartridgeFrom(axromHeader(16), 16 * kUnit, 0),
      cartridgeFrom(axromHeader(8, true), 8 * kUnit, 0),
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0, {.mirroring = Mirroring::Horizontal}),
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0, {.mirroring = Mirroring::Vertical}),
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0, {.mirroring = Mirroring::SingleScreenLower}),
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0, {.mirroring = Mirroring::SingleScreenUpper}),
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0, {.prgRamBytes = std::size_t{0}}),
      cartridgeFrom(axromNes2Header(8, 0), 8 * kUnit, 0),
      cartridgeFrom(axromNes2Header(8, 1), 8 * kUnit, 0),
      cartridgeFrom(axromNes2Header(8, 2), 8 * kUnit, 0),
      cartridgeFrom(axromNes2Header(16, 0, 7), 16 * kUnit, 0),
      cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 7, .battery = true,
                                .prgNvramShift = 7, .chrRamShift = 7}),
                    8 * kUnit, 0),
      cartridgeFrom(
          inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 7, .alternativeNametables = true}),
          8 * kUnit, 0, {.mirroring = Mirroring::Horizontal}),
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Axrom>(board));
    EXPECT_EQ(bankOf(board), 0);
    EXPECT_FALSE(pageOf(board));
  }
}

TEST(AxromBoard, PowerOnSelectsBankZeroAndTheLowerPage) {
  // NESdev wiki, "AxROM", Banks: one 32 KB bank at $8000-$FFFF; Registers; "Cartridge
  // connector", the pin list.
  const Bytes image = markedImage(axromHeader(16), 8);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0x8001, prgRam), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x20}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x80}));
  EXPECT_EQ(bankOf(board), 0);
  EXPECT_FALSE(pageOf(board));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenLower);
  EXPECT_EQ(Axrom{}.bank, 0);
  EXPECT_FALSE(Axrom{}.upperPage);
}

TEST(AxromBoard, AWriteAnywhereInTheRomWindowSelectsTheBank) {
  // NESdev wiki, "AxROM", Registers: the register at $8000-$FFFF; "74161", Latch
  // Implementation.
  const Bytes image = markedImage(axromHeader(16), 8);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bankOf(board), 3);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x23}));
  EXPECT_TRUE(writeCpu(board, c, 0xC001, 0x05, prgRam));
  EXPECT_EQ(bankOf(board), 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  EXPECT_TRUE(writeCpu(board, c, 0xFFFF, 0x07, prgRam));
  EXPECT_EQ(bankOf(board), 7);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x17}));
  EXPECT_FALSE(pageOf(board));
  EXPECT_EQ(c.prgRom[1], 0xFF);
  EXPECT_EQ(c.prgRom[3 * kBank + 1], 0xFF);
}

TEST(AxromBoard, TheRegisterHoldsTheBitsTheRomHasBanksFor) {
  // NESdev wiki, "AxROM", Registers: bits 2-0; Board types: 64, 128 and 256 KB; a single
  // 32 KB bank no register bit reaches.
  struct Write {
    std::uint8_t value;
    std::uint8_t bank;
  };
  const auto check = [](std::size_t banks, std::initializer_list<Write> writes) {
    const Bytes image = markedImage(axromHeader(static_cast<std::uint8_t>(banks * 2)), banks);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    for (const Write& w : writes) {
      EXPECT_TRUE(writeCpu(board, c, 0x8001, w.value, prgRam));
      EXPECT_EQ(bankOf(board), w.bank) << banks << " banks, $" << std::hex << int{w.value};
      EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, static_cast<std::uint8_t>(0x10 + w.bank)}))
          << banks << " banks";
      EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, static_cast<std::uint8_t>(0x20 + w.bank)}))
          << banks << " banks";
    }
  };
  check(2, {{0x07, 1}, {0x02, 0}});
  check(4, {{0x07, 3}, {0x04, 0}});
  check(8, {{0x0F, 7}, {0x08, 0}});
  check(1, {{0x01, 0}});
}

TEST(AxromBoard, BitFourSelectsTheNametablePageOnTheCiramLines) {
  // NESdev wiki, "AxROM", Registers, bit 4: "Select 1 KB VRAM page for all 4 nametables";
  // "Mirroring", Single-Screen; "Cartridge connector", CIRAM A10 and CIRAM /CE.
  const Bytes image = markedImage(axromHeader(8), 4);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  const std::array<std::uint16_t, 4> tables{0x2000, 0x2400, 0x2800, 0x2C00};
  const auto expectPage = [&](bool upper) {
    for (const std::uint16_t table : tables) {
      const auto [answered, pins] = readPpu(board, c, table, chrRam);
      EXPECT_FALSE(answered) << std::hex << table;
      EXPECT_TRUE(pins.ciramEnable) << std::hex << table;
      EXPECT_EQ(pins.ciramA10, upper) << std::hex << table;
      EXPECT_EQ(pins.data, 0x5A) << std::hex << table;
    }
  };
  expectPage(false);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x10, prgRam));
  EXPECT_TRUE(pageOf(board));
  EXPECT_EQ(bankOf(board), 0);
  expectPage(true);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x13, prgRam));
  EXPECT_EQ(bankOf(board), 3);
  EXPECT_TRUE(pageOf(board));
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bankOf(board), 3);
  EXPECT_FALSE(pageOf(board));
  expectPage(false);
  EXPECT_TRUE(readPpu(board, c, 0x3000, chrRam).second.ciramEnable);
  EXPECT_FALSE(readPpu(board, c, 0x1000, chrRam).second.ciramEnable);
  // Bits 7-5 and 3 drive nothing.
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0xEF, prgRam));
  EXPECT_FALSE(pageOf(board));
  EXPECT_EQ(bankOf(board), 3);
}

TEST(AxromBoard, MirroringAnswersTheRegisterAndIgnoresTheHeader) {
  // NESdev wiki, "AxROM", Registers, bit 4: the register drives CIRAM A10, the header's
  // bit and the config's mirroring standing aside.
  const Cartridge vertical = makeCartridge(markedImage(axromHeader(8, true), 4));
  Board board = boardFor(vertical);
  Bytes prgRam(vertical.prgRamBytes);
  EXPECT_EQ(boardMirroring(board, vertical), Mirroring::SingleScreenLower);
  ASSERT_TRUE(writeCpu(board, vertical, 0x8001, 0x10, prgRam));
  EXPECT_EQ(boardMirroring(board, vertical), Mirroring::SingleScreenUpper);
  ASSERT_TRUE(writeCpu(board, vertical, 0x8001, 0x00, prgRam));
  EXPECT_EQ(boardMirroring(board, vertical), Mirroring::SingleScreenLower);

  const Cartridge horizontal =
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0, {.mirroring = Mirroring::Horizontal});
  Board horizontalBoard = boardFor(horizontal);
  EXPECT_EQ(boardMirroring(horizontalBoard, horizontal), Mirroring::SingleScreenLower);
  EXPECT_FALSE(ciramA10At(horizontalBoard, horizontal, 0x2800));

  const Cartridge upper =
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0, {.mirroring = Mirroring::SingleScreenUpper});
  EXPECT_EQ(boardMirroring(boardFor(upper), upper), Mirroring::SingleScreenLower);
}

TEST(AxromBoard, AWriteIsAndedWithTheRomByteOnlyUnderSubmapper2) {
  // NESdev wiki, "AxROM", Hardware and Various notes; "Bus conflict", Emulating bus
  // conflicts; "NES 2.0 submappers", 007: 0 unspecified and emulated without the
  // conflict, 1 no bus conflicts, 2 AND-type.
  const auto imageUnder = [](const Header& header) {
    Bytes image = markedImage(header, 4);
    prgAt(image, 1) = 0x05;
    return image;
  };
  const auto afterWrite = [&](const Header& header) {
    const Cartridge c = makeCartridge(imageUnder(header));
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x13, prgRam));
    return std::pair{bankOf(board), pageOf(board)};
  };
  using BankAndPage = std::pair<std::uint8_t, bool>;
  EXPECT_EQ(afterWrite(axromHeader(8)), (BankAndPage{3, true}));
  EXPECT_EQ(afterWrite(axromNes2Header(8, 1)), (BankAndPage{3, true}));
  EXPECT_EQ(afterWrite(axromNes2Header(8, 2)), (BankAndPage{1, false}));

  // The AND reads the ROM's byte in the bank in effect: bank 1's offset 1 holds $FF.
  const Cartridge c = makeCartridge(imageUnder(axromNes2Header(8, 2)));
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x13, prgRam));
  ASSERT_EQ(bankOf(board), 1);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x13, prgRam));
  EXPECT_EQ(bankOf(board), 3);
  EXPECT_TRUE(pageOf(board));
}

TEST(AxromBoard, ChrRamOnThePpuPins) {
  // NESdev wiki, "AxROM", Overview: "CHR capacity: 8 KB RAM", "CHR bank size: Not
  // bankswitched"; "iNES", byte 5.
  const Cartridge c = cartridgeFrom(axromHeader(8), 8 * kUnit, 0);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(c.chrRamBytes);
  ASSERT_EQ(chrRam.size(), 8192u);
  EXPECT_TRUE(c.chrRom.empty());
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0x41, chrRam).first);
  EXPECT_TRUE(writePpu(board, c, 0x1FFF, 0x42, chrRam).first);
  const auto [answered, pins] = readPpu(board, c, 0x0000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x41);
  EXPECT_FALSE(pins.ciramEnable);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x42);
  EXPECT_EQ(chrRam[0], 0x41);
  EXPECT_EQ(chrRam[8191], 0x42);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x13, prgRam));
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x41);
}

TEST(AxromBoard, ThePrgRamWindowIsNobodys) {
  // NESdev wiki, "AxROM", the infobox and Overview: PRG RAM None; "iNES", Flags 8: byte 8
  // at 0 infers 8 KB, which the board carries and decodes nothing of.
  const std::initializer_list<std::uint16_t> window{0x4020, 0x5FFF, 0x6000, 0x7FFF};
  const Cartridge ines = cartridgeFrom(axromHeader(8), 8 * kUnit, 0);
  Board inesBoard = boardFor(ines);
  Bytes inesRam(ines.prgRamBytes);
  ASSERT_EQ(inesRam.size(), 8192u);
  for (const std::uint16_t address : window) {
    EXPECT_EQ(readCpu(inesBoard, ines, address, inesRam), (CpuAnswer{false, 0x5A}))
        << std::hex << address;
  }
  EXPECT_FALSE(writeCpu(inesBoard, ines, 0x6000, 0x41, inesRam));
  EXPECT_EQ(inesRam[0], 0x00);

  const Cartridge nes2 = cartridgeFrom(axromNes2Header(8, 0), 8 * kUnit, 0);
  ASSERT_EQ(nes2.prgRamBytes, 0u);
  Board nes2Board = boardFor(nes2);
  Bytes noRam;
  for (const std::uint16_t address : window) {
    EXPECT_EQ(readCpu(nes2Board, nes2, address, noRam), (CpuAnswer{false, 0x5A}))
        << std::hex << address;
  }
}

TEST(AxromBoard, TheIrqOutputIsNeverAsserted) {
  // NESdev wiki, "AxROM", the infobox: IRQ No.
  EXPECT_FALSE(neasant::irqAsserted(Axrom{}));
  const Bytes image = markedImage(axromHeader(8), 4);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_FALSE(boardIrqAsserted(board));
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x13, prgRam));
  EXPECT_FALSE(boardIrqAsserted(board));
}

TEST(AxromBoard, BoardIsAValue) {
  EXPECT_EQ(Axrom{}, Axrom{});
  EXPECT_NE((Axrom{.bank = 1}), Axrom{});
  EXPECT_NE((Axrom{.upperPage = true}), Axrom{});
  const Cartridge c = cartridgeFrom(axromHeader(8), 8 * kUnit, 0);
  const Board a = boardFor(c);
  const Board b = a;
  EXPECT_EQ(a, b);
  EXPECT_TRUE(std::holds_alternative<Axrom>(b));
}

TEST(AxromBoard, TheLibrarysShapesBuildTheBoard) {
  // The shapes of the cartridges on this board: 64 KB, 128 KB and 256 KB of PRG ROM with
  // CHR RAM under an iNES header, byte 8 zero, the vertical bit on one; "iNES", Flags 8;
  // "AxROM", Board types.
  const std::array<Cartridge, 4> shapes{
      cartridgeFrom(axromHeader(4), 4 * kUnit, 0),
      cartridgeFrom(axromHeader(8), 8 * kUnit, 0),
      cartridgeFrom(axromHeader(16), 16 * kUnit, 0),
      cartridgeFrom(axromHeader(8, true), 8 * kUnit, 0),
  };
  for (const Cartridge& c : shapes) {
    Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Axrom>(board));
    EXPECT_EQ(c.prgRamBytes, 8192u);
    EXPECT_EQ(c.chrRamBytes, 8192u);
    EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenLower);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  }
}

// ---- AxromMachine ----

TEST(AxromMachine, AProgramSwitchesBanksAndThePageFromEveryBank) {
  // NESdev wiki, "AxROM", Banks and Registers: the program runs from bank 0 at power-on
  // and from the bank it selects after, the same code at $C100 in each.
  const Bytes image = bankSwitchingImage();
  const Cartridge cartridge = makeCartridge(image);
  Nes m(NesConfig{.rom = image});
  m.run(100 * 12);
  EXPECT_EQ(m.state().ram[0], 0x11);
  EXPECT_EQ(m.state().ram[1], 0x12);
  EXPECT_EQ(bankOf(m.state().board), 2);
  EXPECT_TRUE(pageOf(m.state().board));
  EXPECT_EQ(boardMirroring(m.state().board, cartridge), Mirroring::SingleScreenUpper);
}

TEST(AxromMachine, ThePageReachesTheNametablesThroughTheDataPort) {
  // NESdev wiki, "AxROM", Registers, bit 4; "Mirroring", Single-Screen; "PPU registers",
  // PPUADDR and PPUDATA; "PPU power up state": writes to $2006 wait out the warm-up, past
  // the second vertical blank.
  Bytes image = markedImage(axromHeader(8), 4, 0xC100);
  const Bytes program{
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0xA9, 0x20, 0x8D, 0x06, 0x20,                    // LDA #$20; STA $2006
      0xA9, 0x00, 0x8D, 0x06, 0x20,                    // LDA #$00; STA $2006
      0xA9, 0xAB, 0x8D, 0x07, 0x20,                    // LDA #$AB; STA $2007
      0xA9, 0x10, 0x8D, 0x01, 0x80,                    // LDA #$10; STA $8001
      0xA9, 0x20, 0x8D, 0x06, 0x20,                    // LDA #$20; STA $2006
      0xA9, 0x00, 0x8D, 0x06, 0x20,                    // LDA #$00; STA $2006
      0xA9, 0xCD, 0x8D, 0x07, 0x20,                    // LDA #$CD; STA $2007
      0x4C, 0x2D, 0xC1,                                // JMP $C12D
  };
  placeInEveryBank(image, 4, 0x4100, program);
  Nes m(NesConfig{.rom = image});
  m.run(4 * kFrame);
  EXPECT_EQ(m.state().ppu.ciram[0], 0xAB);
  EXPECT_EQ(m.state().ppu.ciram[0x400], 0xCD);
  EXPECT_TRUE(pageOf(m.state().board));
}

TEST(AxromMachine, TheUndecodedWindowAnswersTheOpenBus) {
  // NESdev wiki, "AxROM", Overview: PRG RAM None; "Open bus behavior", CPU open bus: a
  // read nothing answers gives the last byte the bus carried, here the LDA's operand's
  // high byte.
  Bytes image = markedImage(axromHeader(8), 4, 0xC100);
  const Bytes program{0xAD, 0x00, 0x60,   // LDA $6000
                      0x85, 0x02,         // STA $02
                      0x4C, 0x05, 0xC1};  // JMP $C105
  placeInEveryBank(image, 4, 0x4100, program);
  Nes m(NesConfig{.rom = image});
  m.run(30 * 12);
  EXPECT_EQ(m.state().ram[2], 0x60);
}

TEST(AxromMachine, ASnapshotCarriesTheRegisterAndAResetKeepsIt) {
  // NESdev wiki, "Cartridge connector", the pin list: no reset line reaches the board, so
  // the register keeps its value across the console's reset.
  const Bytes image = bankSwitchingImage();
  const Cartridge cartridge = makeCartridge(image);
  Nes a(NesConfig{.rom = image});
  a.run(100 * 12);
  ASSERT_EQ(bankOf(a.state().board), 2);
  ASSERT_TRUE(pageOf(a.state().board));

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(bankOf(b.state().board), 2);
  EXPECT_TRUE(pageOf(b.state().board));
  Board copy = b.state().board;
  Bytes prgRam(cartridge.prgRamBytes);
  EXPECT_EQ(readCpu(copy, cartridge, 0x8000, prgRam), (CpuAnswer{true, 0x12}));
  EXPECT_TRUE(ciramA10At(copy, cartridge, 0x2000));

  a.reset();
  EXPECT_EQ(bankOf(a.state().board), 2);
  EXPECT_TRUE(pageOf(a.state().board));

  // NROM with 8 KB of CHR RAM and the 8 KB of PRG RAM byte 8 infers: the memories' sizes
  // match, and the board is what differs.
  const Bytes nromImage = authoredImage(inesHeader({.chrUnits = 0}), kUnit, 0);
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

}  // namespace
