#include "neasant/mappers/cnrom.h"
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

// CNROM on the pins and on the machine. Each case names the NESdev wiki page and section
// it is read from, "CNROM", "NES 2.0 submappers", "Bus conflict", "Mirroring", "iNES" and
// "Cartridge connector".

namespace {

using neasant::Board;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::Cnrom;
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

constexpr std::size_t kBank = 16384;
constexpr std::size_t kChrBank = 8192;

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

// An iNES header naming mapper 3 with `prgUnits` banks of 16 KB and `chrUnits` of 8 KB,
// byte 8 zero, horizontal unless `vertical`: the library's shape.
Header cnromHeader(std::uint8_t prgUnits, std::uint8_t chrUnits, bool vertical = false) {
  return inesHeader(
      {.prgUnits = prgUnits, .chrUnits = chrUnits, .mapper = 3, .verticalMirroring = vertical});
}

// A NES 2.0 header naming mapper 3 with the submapper and the PRG RAM's shift named.
Header cnromNes2Header(std::uint16_t prgUnits, std::uint16_t chrUnits, std::uint8_t submapper,
                       std::uint8_t prgRamShift = 0) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = chrUnits,
                     .mapper = 3,
                     .submapper = submapper,
                     .prgRamShift = prgRamShift});
}

// An image under `header` with every bank marked: 16 KB PRG bank `b` holds $10 + b at its
// offset 0, $FF at its offset 1 so a write through that byte passes the AND whole, and
// $40 + b at its offset $3FFF unless the vectors are kept; 8 KB CHR bank `k` holds $60 + k
// at its offsets 0 to 15 and $80 + k at its offset $1FFF.
Bytes markedImage(const Header& header, std::size_t prgBanks, std::size_t chrBanks,
                  std::uint16_t entry = 0x8000, bool keepVectors = false) {
  Bytes image = authoredImage(header, prgBanks * kBank, chrBanks * kChrBank, entry);
  for (std::size_t b = 0; b < prgBanks; ++b) {
    prgAt(image, b * kBank) = static_cast<std::uint8_t>(0x10 + b);
    prgAt(image, b * kBank + 1) = 0xFF;
    if (!keepVectors) prgAt(image, b * kBank + 0x3FFF) = static_cast<std::uint8_t>(0x40 + b);
  }
  const std::size_t chr = 16 + prgBanks * kBank;
  for (std::size_t k = 0; k < chrBanks; ++k) {
    for (std::size_t i = 0; i < 16; ++i) {
      image[chr + k * kChrBank + i] = static_cast<std::uint8_t>(0x60 + k);
    }
    image[chr + k * kChrBank + 0x1FFF] = static_cast<std::uint8_t>(0x80 + k);
  }
  return image;
}

// The latch as the board holds it.
std::uint8_t bankOf(const Board& board) {
  return std::get<Cnrom>(board).bank;
}

// The byte a pattern-table read answers.
std::uint8_t chrByte(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  Bytes chrRam;
  return readPpu(board, cartridge, address, chrRam).second.data;
}

// A two-bank, four-bank-CHR machine image whose program, at $C100, waits for two vertical
// blanks, points the PPU's address at $0000, selects bank 1 through the ROM byte $01 at
// $C181 and reads $2007 twice into $00, then bank 2 through the ROM byte $02 at $C182 and
// reads $2007 twice into $01, and loops.
Bytes bankSwitchingImage() {
  Bytes image = markedImage(cnromHeader(2, 4), 2, 4, 0xC100, true);
  const Bytes table{0x00, 0x01, 0x02, 0x03};
  placeProgram(image, 0x4180, table);
  const Bytes program{
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006; STA $2006
      0xA9, 0x01, 0x8D, 0x81, 0xC1,                    // LDA #1; STA $C181
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x00,  // LDA $2007; LDA $2007; STA $00
      0xA9, 0x02, 0x8D, 0x82, 0xC1,                    // LDA #2; STA $C182
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x01,  // LDA $2007; LDA $2007; STA $01
      0x4C, 0x2C, 0xC1,                                // JMP $C12C
  };
  placeProgram(image, 0x4100, program);
  return image;
}

// ---- CnromBoard ----

TEST(CnromBoard, BoardForRefusals) {
  // NESdev wiki, "CNROM": the infobox, Banks, Registers and Solder Pad Configuration;
  // "NES 2.0 submappers", 003; "iNES", Flags 8.
  const std::string prgRom = "CNROM carries 16 or 32 KB of PRG ROM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(3, 4), 3 * kBank, 4 * kChrBank)),
            prgRom + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(0, 4), 0, 4 * kChrBank)), prgRom + "0 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(4, 4), 4 * kBank, 4 * kChrBank)),
            prgRom + "65536 bytes");

  const std::string chr =
      "CNROM carries 8, 16, 32, 64 or 128 KB of CHR ROM and no CHR RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 0), 2 * kBank, 0)),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 3), 2 * kBank, 3 * kChrBank)),
            chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 32), 2 * kBank, 32 * kChrBank)),
            chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank,
                                       {.chrRamBytes = std::size_t{8192}})),
            chr + "32768 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromNes2Header(2, 0, 0), 2 * kBank, 0)),
            chr + "0 bytes of CHR ROM and 0 of CHR RAM");

  const std::string prgRam =
      "CNROM carries no PRG RAM, or 2 KB on Namco's board; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 2, .chrUnits = 4, .mapper = 3, .prgRamUnits = 2}),
                2 * kBank, 4 * kChrBank)),
            prgRam + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank,
                                       {.prgRamBytes = std::size_t{4096}})),
            prgRam + "4096 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromNes2Header(2, 4, 0, 4), 2 * kBank, 4 * kChrBank)),
            prgRam + "1024 bytes");

  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank,
                                       {.mirroring = Mirroring::FourScreen})),
            "CNROM has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 2,
                                                   .chrUnits = 4,
                                                   .mapper = 3,
                                                   .alternativeNametables = true}),
                                       2 * kBank, 4 * kChrBank)),
            "CNROM has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank,
                                       {.mirroring = Mirroring::SingleScreenLower})),
            "CNROM has no single-screen wiring; a solder pad fixes horizontal or vertical");

  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromNes2Header(2, 4, 4), 2 * kBank, 4 * kChrBank)),
            "submapper 4 of mapper 3 is mapper 185's chip-select wiring, which is not built");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromNes2Header(2, 4, 7), 2 * kBank, 4 * kChrBank)),
            "submapper 7 of mapper 3 is mapper 185's chip-select wiring, which is not built");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank,
                                       {.submapper = std::uint8_t{5}})),
            "submapper 5 of mapper 3 is mapper 185's chip-select wiring, which is not built");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromNes2Header(2, 4, 3), 2 * kBank, 4 * kChrBank)),
            "submapper 3 is not one of mapper 3's");
  EXPECT_EQ(boardRefusal(cartridgeFrom(cnromNes2Header(2, 4, 8), 2 * kBank, 4 * kChrBank)),
            "submapper 8 is not one of mapper 3's");

  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 2, .chrUnits = 1, .mapper = 185}),
                                       2 * kBank, kChrBank)),
            "mapper 185 is CNROM with chip-select copy protection on 8 KB of CHR ROM, which "
            "is not built");
  const std::string unbuilt =
      boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kBank, kChrBank));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255 is not built; the boards built are 0 (NROM)"));
  EXPECT_NE(unbuilt.find("3 (CNROM)"), std::string::npos);
}

TEST(CnromBoard, BoardForAcceptsEveryShape) {
  // NESdev wiki, "CNROM": the infobox and Banks; "NES 2.0", bytes 8 and 10.
  const std::vector<Cartridge> shapes{
      cartridgeFrom(cnromHeader(1, 1), kBank, kChrBank),
      cartridgeFrom(cnromHeader(2, 1), 2 * kBank, kChrBank),
      cartridgeFrom(cnromHeader(2, 2), 2 * kBank, 2 * kChrBank),
      cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank),
      cartridgeFrom(cnromHeader(2, 8), 2 * kBank, 8 * kChrBank),
      cartridgeFrom(cnromHeader(2, 16), 2 * kBank, 16 * kChrBank),
      cartridgeFrom(cnromHeader(1, 2), kBank, 2 * kChrBank),
      cartridgeFrom(cnromHeader(2, 4, true), 2 * kBank, 4 * kChrBank),
      cartridgeFrom(inesHeader({.prgUnits = 2, .chrUnits = 4, .mapper = 3, .prgRamUnits = 1}),
                    2 * kBank, 4 * kChrBank),
      cartridgeFrom(cnromNes2Header(2, 4, 1), 2 * kBank, 4 * kChrBank),
      cartridgeFrom(cnromNes2Header(2, 4, 2), 2 * kBank, 4 * kChrBank),
      cartridgeFrom(cnromNes2Header(2, 4, 0, 5), 2 * kBank, 4 * kChrBank),
      cartridgeFrom(nes2Header({.prgSize = 2, .chrSize = 4, .mapper = 3, .battery = true,
                                .prgNvramShift = 5}),
                    2 * kBank, 4 * kChrBank),
      cartridgeFrom(cnromNes2Header(2, 4, 0), 2 * kBank, 4 * kChrBank),
      cartridgeFrom(
          inesHeader({.prgUnits = 2, .chrUnits = 4, .mapper = 3, .alternativeNametables = true}),
          2 * kBank, 4 * kChrBank, {.mirroring = Mirroring::Horizontal}),
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Cnrom>(board));
    EXPECT_EQ(bankOf(board), 0);
  }
}

TEST(CnromBoard, PowerOnSelectsBankZeroAndTheRomIsUnbanked) {
  // NESdev wiki, "CNROM", Banks: 32 KB of PRG ROM unbanked and an 8 KB window into the
  // CHR ROM; Registers: the latch.
  const Bytes image = markedImage(cnromHeader(2, 4), 2, 4);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x40}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(chrByte(board, c, 0x0000), 0x60);
  EXPECT_EQ(chrByte(board, c, 0x000F), 0x60);
  EXPECT_EQ(chrByte(board, c, 0x0010), 0x00);
  EXPECT_EQ(chrByte(board, c, 0x1FFF), 0x80);
  EXPECT_EQ(bankOf(board), 0);
  EXPECT_EQ(Cnrom{}.bank, 0);
}

TEST(CnromBoard, AWriteAnywhereInTheRomWindowSelectsTheBank) {
  // NESdev wiki, "CNROM", Registers: the latch "responds to writes to CPU $8000-$FFFF";
  // "74161", Latch Implementation.
  const Bytes image = markedImage(cnromHeader(2, 4), 2, 4);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x02, prgRam));
  EXPECT_EQ(bankOf(board), 2);
  EXPECT_EQ(chrByte(board, c, 0x0000), 0x62);
  EXPECT_EQ(chrByte(board, c, 0x1FFF), 0x82);
  EXPECT_TRUE(writeCpu(board, c, 0xC001, 0x01, prgRam));
  EXPECT_EQ(bankOf(board), 1);
  EXPECT_EQ(chrByte(board, c, 0x0000), 0x61);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bankOf(board), 3);
  EXPECT_EQ(c.prgRom[1], 0xFF);
  EXPECT_EQ(c.prgRom[kBank + 1], 0xFF);
}

TEST(CnromBoard, TheLatchHoldsTheBitsTheChrHasBanksFor) {
  // NESdev wiki, "CNROM", Registers: bits 1-0 on the board with up to 32 KB of CHR, bits
  // 3-0 on the oversize board; Hardware, Security diodes: bits 5-4 drive the diodes.
  struct Write {
    std::uint8_t value;
    std::uint8_t bank;
  };
  const auto check = [](std::size_t chrBanks, std::initializer_list<Write> writes) {
    const Bytes image =
        markedImage(cnromHeader(2, static_cast<std::uint8_t>(chrBanks)), 2, chrBanks);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    for (const Write& w : writes) {
      EXPECT_TRUE(writeCpu(board, c, 0x8001, w.value, prgRam));
      EXPECT_EQ(bankOf(board), w.bank) << chrBanks << " banks, $" << std::hex << int{w.value};
      EXPECT_EQ(chrByte(board, c, 0x0000), 0x60 + w.bank) << chrBanks << " banks";
    }
  };
  check(2, {{0x03, 1}, {0x02, 0}});
  check(4, {{0x33, 3}, {0x30, 0}});
  check(8, {{0x07, 7}, {0x08, 0}});
  check(16, {{0x0F, 15}, {0x1F, 15}, {0x10, 0}});
  check(1, {{0x01, 0}});

  const Bytes oversize = markedImage(cnromHeader(2, 16), 2, 16);
  const Cartridge c = makeCartridge(oversize);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x0F, prgRam));
  EXPECT_EQ(chrByte(board, c, 0x1FFF), 0x8F);
}

TEST(CnromBoard, AWriteIsAndedWithTheRomByteUnlessSubmapper1) {
  // NESdev wiki, "CNROM", Registers: the original board "is always subject to AND-type
  // bus conflicts"; "Bus conflict", Emulating bus conflicts; "NES 2.0 submappers", 003:
  // 0 unspecified, 1 no bus conflicts, 2 AND-type.
  const auto bankAfter = [](const Header& header, std::size_t prgBanks, std::uint16_t address) {
    Bytes image = markedImage(header, prgBanks, 4);
    prgAt(image, 1) = 0x05;
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_TRUE(writeCpu(board, c, address, 0x03, prgRam));
    return std::pair{bankOf(board), chrByte(board, c, 0x0000)};
  };
  using BankAndByte = std::pair<std::uint8_t, std::uint8_t>;
  EXPECT_EQ(bankAfter(cnromHeader(2, 4), 2, 0x8001), (BankAndByte{1, 0x61}));
  EXPECT_EQ(bankAfter(cnromNes2Header(2, 4, 2), 2, 0x8001).first, 1);
  EXPECT_EQ(bankAfter(cnromNes2Header(2, 4, 1), 2, 0x8001), (BankAndByte{3, 0x63}));
  EXPECT_EQ(bankAfter(cnromHeader(1, 4), 1, 0xC001).first, 1);
}

TEST(CnromBoard, SixteenKbOfPrgRomRepeats) {
  // NESdev wiki, "CNROM", Solder Pad Configuration: the 16 KB pads; Banks.
  const Bytes small = markedImage(cnromHeader(1, 4), 1, 4);
  const Cartridge c = makeCartridge(small);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x40}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x40}));

  const Bytes full = markedImage(cnromHeader(2, 4), 2, 4);
  const Cartridge c32 = makeCartridge(full);
  Board board32 = boardFor(c32);
  EXPECT_EQ(readCpu(board32, c32, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
}

TEST(CnromBoard, ChrRomBanksOnThePpuPinsAndIsNotWritable) {
  // NESdev wiki, "CNROM", Banks; the read-buffer test pack's test 72: "CHR ROM on mapper 3
  // (CNROM boards) must not be writable".
  const Bytes image = markedImage(cnromHeader(2, 16), 2, 16);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x05, prgRam));
  const auto [answered, pins] = readPpu(board, c, 0x0000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x65);
  EXPECT_FALSE(pins.ciramEnable);
  EXPECT_EQ(chrByte(board, c, 0x1FFF), 0x85);
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0x99, chrRam).first);
  EXPECT_EQ(c.chrRom[5 * kChrBank], 0x65);
  EXPECT_EQ(chrByte(board, c, 0x0000), 0x65);
  const auto [answeredNametable, nametable] = readPpu(board, c, 0x2000, chrRam);
  EXPECT_FALSE(answeredNametable);
  EXPECT_EQ(nametable.data, 0x5A);
}

TEST(CnromBoard, ThePrgRamWindowIsNobodysButOnNamcosBoard) {
  // NESdev wiki, "CNROM", Banks: "2 KiB of PRG-RAM, mirrored three times (Hayauchi Super
  // Igo only)"; "iNES", Flags 8: byte 8 at 0 infers 8 KB, which the board carries and
  // decodes nothing of.
  const Cartridge ines = cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank);
  Board inesBoard = boardFor(ines);
  Bytes inesRam(ines.prgRamBytes);
  ASSERT_EQ(inesRam.size(), 8192u);
  EXPECT_EQ(readCpu(inesBoard, ines, 0x6000, inesRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(inesBoard, ines, 0x6000, 0x41, inesRam));
  EXPECT_EQ(inesRam[0], 0x00);
  for (const std::uint16_t address :
       std::initializer_list<std::uint16_t>{0x7FFF, 0x4020, 0x5FFF}) {
    EXPECT_EQ(readCpu(inesBoard, ines, address, inesRam), (CpuAnswer{false, 0x5A}));
  }

  const Cartridge namco = cartridgeFrom(cnromNes2Header(2, 4, 0, 5), 2 * kBank, 4 * kChrBank);
  Board namcoBoard = boardFor(namco);
  Bytes namcoRam(namco.prgRamBytes);
  ASSERT_EQ(namcoRam.size(), 2048u);
  EXPECT_TRUE(writeCpu(namcoBoard, namco, 0x6000, 0x41, namcoRam));
  for (const std::uint16_t address :
       std::initializer_list<std::uint16_t>{0x6000, 0x6800, 0x7000, 0x7800}) {
    EXPECT_EQ(readCpu(namcoBoard, namco, address, namcoRam), (CpuAnswer{true, 0x41}));
  }
  EXPECT_TRUE(writeCpu(namcoBoard, namco, 0x7FFF, 0x42, namcoRam));
  EXPECT_EQ(namcoRam[2047], 0x42);
  EXPECT_EQ(readCpu(namcoBoard, namco, 0x67FF, namcoRam), (CpuAnswer{true, 0x42}));

  const Cartridge none = cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank,
                                       {.prgRamBytes = std::size_t{0}});
  Board noneBoard = boardFor(none);
  Bytes noRam;
  for (const std::uint16_t address :
       std::initializer_list<std::uint16_t>{0x4020, 0x5FFF, 0x6000, 0x7FFF}) {
    EXPECT_EQ(readCpu(noneBoard, none, address, noRam), (CpuAnswer{false, 0x5A}));
  }
}

TEST(CnromBoard, CiramLinesUnderEachMirroring) {
  // NESdev wiki, "Mirroring", Horizontal and Vertical: CIRAM A10 from PPU A11 or PPU A10;
  // "Cartridge connector", CIRAM A10 and CIRAM /CE; "CNROM", Solder Pad Configuration.
  const Cartridge horizontal = cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank);
  const Cartridge vertical = cartridgeFrom(cnromHeader(2, 4, true), 2 * kBank, 4 * kChrBank);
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
    EXPECT_EQ(pinsV.data, 0x5A);
  }
  EXPECT_TRUE(readPpu(v, vertical, 0x3000, chrRam).second.ciramEnable);
  EXPECT_FALSE(readPpu(v, vertical, 0x1000, chrRam).second.ciramEnable);
}

TEST(CnromBoard, MirroringAnswers) {
  // NESdev wiki, "CNROM", Solder Pad Configuration: the pads fix the arrangement.
  const Cartridge horizontal = cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank);
  const Cartridge vertical = cartridgeFrom(cnromHeader(2, 4, true), 2 * kBank, 4 * kChrBank);
  const Cartridge overridden = cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank,
                                             {.mirroring = Mirroring::Vertical});
  EXPECT_EQ(boardMirroring(boardFor(horizontal), horizontal), Mirroring::Horizontal);
  EXPECT_EQ(boardMirroring(boardFor(vertical), vertical), Mirroring::Vertical);
  EXPECT_EQ(boardMirroring(boardFor(overridden), overridden), Mirroring::Vertical);
}

TEST(CnromBoard, TheIrqOutputIsNeverAsserted) {
  // NESdev wiki, "CNROM", the infobox: IRQ No.
  EXPECT_FALSE(neasant::irqAsserted(Cnrom{}));
  const Bytes image = markedImage(cnromHeader(2, 4), 2, 4);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_FALSE(boardIrqAsserted(board));
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_FALSE(boardIrqAsserted(board));
}

TEST(CnromBoard, BoardIsAValue) {
  EXPECT_EQ(Cnrom{}, Cnrom{});
  EXPECT_NE((Cnrom{.bank = 1}), Cnrom{});
  const Cartridge c = cartridgeFrom(cnromHeader(2, 4), 2 * kBank, 4 * kChrBank);
  const Board a = boardFor(c);
  const Board b = a;
  EXPECT_EQ(a, b);
  EXPECT_TRUE(std::holds_alternative<Cnrom>(b));
}

TEST(CnromBoard, TheReadBufferProgramsShapeBuildsTheBoard) {
  // The two test programs' headers: 16 KB of PRG ROM with 32 KB of CHR ROM, and 32 KB with
  // 8 KB, both mapper 3 with vertical mirroring; "iNES", Flags 8; "CNROM", Banks.
  const std::array<Cartridge, 2> programs{
      cartridgeFrom(inesHeader({.prgUnits = 1, .chrUnits = 4, .mapper = 3,
                                .verticalMirroring = true}),
                    kBank, 32768),
      cartridgeFrom(inesHeader({.prgUnits = 2, .chrUnits = 1, .mapper = 3,
                                .verticalMirroring = true}),
                    2 * kBank, 8192),
  };
  for (const Cartridge& c : programs) {
    Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Cnrom>(board));
    EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
    EXPECT_EQ(c.prgRamBytes, 8192u);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  }
}

// ---- CnromMachine ----

TEST(CnromMachine, AProgramSelectsBanksAndReadsThemThroughThePort) {
  // NESdev wiki, "CNROM", Banks; "PPU registers", PPUDATA: a read answers the buffer and
  // refills it from the address; "PPU power up state": writes to $2006 wait out the
  // warm-up, past the second vertical blank. The read-buffer test pack's test 70 reads
  // a bank through $2007 after another.
  const Bytes image = bankSwitchingImage();
  Nes m(NesConfig{.rom = image});
  m.run(4 * kFrame);
  EXPECT_EQ(m.state().ram[0], 0x61);
  EXPECT_EQ(m.state().ram[1], 0x62);
  EXPECT_EQ(bankOf(m.state().board), 2);
}

TEST(CnromMachine, TheUndecodedWindowAnswersTheOpenBus) {
  // NESdev wiki, "CNROM", Banks: no RAM on this board; "Open bus behavior", CPU open bus:
  // a read nothing answers gives the last byte the bus carried, here the LDA's operand's
  // high byte.
  Bytes image = markedImage(cnromHeader(2, 4), 2, 4, 0xC100, true);
  const Bytes program{0xAD, 0x00, 0x60,   // LDA $6000
                      0x85, 0x02,         // STA $02
                      0x4C, 0x05, 0xC1};  // JMP $C105
  placeProgram(image, 0x4100, program);
  Nes m(NesConfig{.rom = image});
  m.run(30 * 12);
  EXPECT_EQ(m.state().ram[2], 0x60);
}

TEST(CnromMachine, ASnapshotCarriesTheLatchAndAResetKeepsIt) {
  // NESdev wiki, "Cartridge connector", the pin list: no reset line reaches the board, so
  // the latch keeps its value across the console's reset.
  const Bytes image = bankSwitchingImage();
  const Cartridge cartridge = makeCartridge(image);
  Nes a(NesConfig{.rom = image});
  a.run(4 * kFrame);
  ASSERT_EQ(bankOf(a.state().board), 2);

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(bankOf(b.state().board), 2);
  Board copy = b.state().board;
  EXPECT_EQ(chrByte(copy, cartridge, 0x0000), 0x62);

  a.reset();
  EXPECT_EQ(bankOf(a.state().board), 2);

  // NROM with 8 KB of CHR ROM and the 8 KB of PRG RAM byte 8 infers: the memories' sizes
  // match, and the board is what differs.
  const Bytes nromImage = authoredImage(inesHeader({}), kBank, kChrBank);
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
