#include "neasant/mappers/bnrom.h"
#include "neasant/mappers/color_dreams.h"
#include "neasant/mappers/cprom.h"
#include "neasant/mappers/gxrom.h"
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

// The four discrete latches on the pins and on the machine: Color Dreams, CPROM, BNROM and
// GxROM. Each case names the NESdev wiki page and section it is read from, "Color Dreams",
// "CPROM", "INES Mapper 034", "GxROM", "NES 2.0 submappers", "Bus conflict", "Mirroring",
// "iNES", "NES 2.0", "PPU registers" and "Cartridge connector".

namespace {

using neasant::Bnrom;
using neasant::Board;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::ColorDreams;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::Cprom;
using neasant::Gxrom;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::PpuPins;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::chrAt;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;

// A 32 KB PRG bank, an 8 KB CHR bank and CPROM's 4 KB page of CHR RAM.
constexpr std::size_t kBank = 32768;
constexpr std::size_t kChrBank = 8192;
constexpr std::size_t kPage = 4096;

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// An iNES header naming `mapper` with `prgUnits` of 16 KB and `chrUnits` of 8 KB (0 for
// CHR RAM), byte 8 zero, horizontal unless `vertical`: the library's shape.
Header header(std::uint8_t mapper, std::uint8_t prgUnits, std::uint8_t chrUnits,
              bool vertical = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = mapper,
                     .verticalMirroring = vertical});
}

// A NES 2.0 header naming `mapper` with `prgUnits` and `chrUnits` as an iNES header's,
// the submapper, the CHR RAM's and PRG RAM's shifts (0 for none), horizontal unless
// `vertical`.
Header nes2(std::uint16_t mapper, std::uint16_t prgUnits, std::uint16_t chrUnits,
            std::uint8_t submapper, std::uint8_t chrRamShift = 0, std::uint8_t prgRamShift = 0,
            bool vertical = false) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = chrUnits,
                     .mapper = mapper,
                     .submapper = submapper,
                     .verticalMirroring = vertical,
                     .prgRamShift = prgRamShift,
                     .chrRamShift = chrRamShift});
}

// The cartridge an authored image under `h` builds, its ROM sizes read from bytes 4 and 5.
Cartridge cartridgeFrom(const Header& h, const CartridgeOverrides& overrides = {}) {
  const Bytes image = authoredImage(h, std::size_t{h[4]} * 16384, std::size_t{h[5]} * 8192);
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

// An image under `h` with every bank marked: 32 KB PRG bank `b` holds $10 + b at its offset
// 0, $FF at its offset 1 so a write through that byte passes the AND whole, and $20 + b at
// its offset $7FF9, with the three vectors at the top of every bank pointing at `entry`;
// 8 KB CHR bank `c` holds $30 + c at its offset 0 and $40 + c at its offset $1FFF.
Bytes markedImage(const Header& h, std::size_t prgBanks, std::size_t chrBanks,
                  std::uint16_t entry = 0x8000) {
  Bytes image = authoredImage(h, prgBanks * kBank, chrBanks * kChrBank, entry);
  for (std::size_t b = 0; b < prgBanks; ++b) {
    prgAt(image, b * kBank) = static_cast<std::uint8_t>(0x10 + b);
    prgAt(image, b * kBank + 1) = 0xFF;
    prgAt(image, b * kBank + 0x7FF9) = static_cast<std::uint8_t>(0x20 + b);
    for (std::size_t slot = 0; slot < 3; ++slot) {
      prgAt(image, b * kBank + 0x7FFA + slot * 2) = static_cast<std::uint8_t>(entry & 0xFF);
      prgAt(image, b * kBank + 0x7FFB + slot * 2) = static_cast<std::uint8_t>(entry >> 8);
    }
  }
  for (std::size_t c = 0; c < chrBanks; ++c) {
    chrAt(image, prgBanks * kBank, c * kChrBank) = static_cast<std::uint8_t>(0x30 + c);
    chrAt(image, prgBanks * kBank, c * kChrBank + 0x1FFF) = static_cast<std::uint8_t>(0x40 + c);
  }
  return image;
}

// Places the same bytes at `offset` into every 32 KB PRG bank.
void placeInEveryBank(Bytes& image, std::size_t banks, std::size_t offset,
                      std::span<const std::uint8_t> bytes) {
  for (std::size_t b = 0; b < banks; ++b) placeProgram(image, b * kBank + offset, bytes);
}

// Each board as a Board holds it.
const ColorDreams& colorDreamsOf(const Board& board) {
  return std::get<ColorDreams>(board);
}
const Cprom& cpromOf(const Board& board) {
  return std::get<Cprom>(board);
}
const Bnrom& bnromOf(const Board& board) {
  return std::get<Bnrom>(board);
}
const Gxrom& gxromOf(const Board& board) {
  return std::get<Gxrom>(board);
}

// CIRAM A10 as the board drives it for a nametable address.
bool ciramA10At(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  Bytes chrRam(cartridge.chrRamBytes);
  return readPpu(board, cartridge, address, chrRam).second.ciramA10;
}

// Two waits for the vertical blank, past the warm-up window in which the PPU ignores
// writes to $2006 ("PPU power up state").
constexpr std::array<std::uint8_t, 10> kTwoWaits{
    0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
    0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
};

// Appends `bytes` to `program`.
void append(Bytes& program, std::initializer_list<std::uint8_t> bytes) {
  program.insert(program.end(), bytes.begin(), bytes.end());
}

// A two-bank Color Dreams image with 32 KB of CHR ROM whose program, at $C100 in both
// banks, selects PRG bank 1 and CHR bank 2, stores PRG bank 1's mark at $00 and CHR bank
// 2's byte 0, read through the data port, at $01, and loops.
Bytes colorDreamsProgramImage() {
  Bytes image = markedImage(header(11, 4, 4), 2, 4, 0xC100);
  Bytes program(kTwoWaits.begin(), kTwoWaits.end());
  append(program, {0xA9, 0x21, 0x8D, 0x01, 0x80});              // LDA #$21; STA $8001
  append(program, {0xAD, 0x00, 0x80, 0x85, 0x00});              // LDA $8000; STA $00
  append(program, {0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20});  // v = $0000
  append(program, {0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x01});  // LDA $2007 twice; STA $01
  append(program, {0x4C, 0x24, 0xC1});                          // JMP $C124
  placeInEveryBank(image, 2, 0x4100, program);
  return image;
}

// The CPROM image whose program, at $C100, writes $C0 into the first page's byte 0, $C3
// into page 3's byte 0 through the upper window, selects page 0 again and reads the first
// page's byte 0 through the upper window into $00, and loops.
Bytes cpromProgramImage() {
  Bytes image = markedImage(header(13, 2, 0, true), 1, 0, 0xC100);
  Bytes program(kTwoWaits.begin(), kTwoWaits.end());
  append(program, {0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20});  // v = $0000
  append(program, {0xA9, 0xC0, 0x8D, 0x07, 0x20});                    // LDA #$C0; STA $2007
  append(program, {0xA9, 0x03, 0x8D, 0x01, 0x80});                    // LDA #$03; STA $8001
  append(program, {0xA9, 0x10, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20});  // v = $1000
  append(program, {0xA9, 0xC3, 0x8D, 0x07, 0x20});                    // LDA #$C3; STA $2007
  append(program, {0xA9, 0x00, 0x8D, 0x01, 0x80});                    // LDA #$00; STA $8001
  append(program, {0xA9, 0x10, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20});  // v = $1000
  append(program, {0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x00});  // LDA $2007 twice; STA $00
  append(program, {0x4C, 0x42, 0xC1});                                // JMP $C142
  placeInEveryBank(image, 1, 0x4100, program);
  return image;
}

// A four-bank GxROM image with 32 KB of CHR ROM whose program, at $C100 in every bank,
// selects PRG bank 3 and CHR bank 2, stores PRG bank 3's mark at $00 and CHR bank 2's
// byte 0, read through the data port, at $01, and loops.
Bytes gxromProgramImage() {
  Bytes image = markedImage(header(66, 8, 4), 4, 4, 0xC100);
  Bytes program(kTwoWaits.begin(), kTwoWaits.end());
  append(program, {0xA9, 0x32, 0x8D, 0x01, 0x80});              // LDA #$32; STA $8001
  append(program, {0xAD, 0x00, 0x80, 0x85, 0x00});              // LDA $8000; STA $00
  append(program, {0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20});  // v = $0000
  append(program, {0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x01});  // LDA $2007 twice; STA $01
  append(program, {0x4C, 0x24, 0xC1});                          // JMP $C124
  placeInEveryBank(image, 4, 0x4100, program);
  return image;
}

// A four-bank BNROM image whose program, at $C100 in every bank, selects bank 2, reads
// $6000, which nothing decodes, into $02, and loops.
Bytes bnromProgramImage() {
  Bytes image = markedImage(header(34, 8, 0), 4, 0, 0xC100);
  const Bytes program{
      0xA9, 0x02, 0x8D, 0x01, 0x80,  // LDA #$02; STA $8001
      0xAD, 0x00, 0x60,              // LDA $6000
      0x85, 0x02,                    // STA $02
      0x4C, 0x0A, 0xC1,              // JMP $C10A
  };
  placeInEveryBank(image, 4, 0x4100, program);
  return image;
}

// The three messages a solder-pad board refuses a nametable layout with.
void expectFixedMirroringRefusals(const char* board, std::uint8_t mapper, std::uint8_t prgUnits,
                                  std::uint8_t chrUnits) {
  const std::string name(board);
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(mapper, prgUnits, chrUnits),
                                       {.mirroring = Mirroring::FourScreen})),
            name + " has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(mapper, prgUnits, chrUnits),
                                       {.mirroring = Mirroring::SingleScreenLower})),
            name + " has no single-screen wiring; a solder pad fixes horizontal or vertical");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = prgUnits,
                                                   .chrUnits = chrUnits,
                                                   .mapper = mapper,
                                                   .alternativeNametables = true}))),
            name + " has no alternative nametable layout; a mirroring in the config overrides "
                   "the header's bits");
}

// ---- ColorDreamsBoard ----

TEST(ColorDreamsBoard, BoardForRefusals) {
  // NESdev wiki, "Color Dreams": the infobox, the submappers, Banks and Registers; "NES 2.0
  // submappers", 011; "iNES", Flags 8.
  const std::string prgRom =
      "Color Dreams carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the "
      "header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 3, 2))), prgRom + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 16, 16))), prgRom + "262144 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 1, 2))), prgRom + "16384 bytes");

  const std::string chr =
      "Color Dreams carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; the header "
      "declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 8, 0))),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 8, 32))),
            chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 8, 3))),
            chr + "24576 bytes of CHR ROM and 0 of CHR RAM");

  const std::string prgRam = "Color Dreams carries no PRG RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 8, 16), {.prgRamBytes = std::size_t{16384}})),
            prgRam + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 8, 16), {.prgRamBytes = std::size_t{2048}})),
            prgRam + "2048 bytes");

  expectFixedMirroringRefusals("Color Dreams", 11, 8, 16);

  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2(11, 8, 16, 3))),
            "submapper 3 is not one of mapper 11's");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 8, 16), {.submapper = std::uint8_t{8}})),
            "submapper 8 is not one of mapper 11's");

  EXPECT_EQ(boardRefusal(cartridgeFrom(header(11, 8, 16), {.mirroring = Mirroring::Other})),
            "a mirroring of Other is a board's own arrangement, made by a register per "
            "nametable (TxSROM), not one the config names; name horizontal, vertical, a "
            "single screen or four screens");

  const std::string unbuilt = boardRefusal(cartridgeFrom(inesHeader({.mapper = 255})));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255 is not built; the boards built are 0 (NROM)"));
  for (const char* entry : {"11 (Color Dreams)", "13 (CPROM)", "34 (BNROM)", "66 (GxROM)",
                            "10 (MMC4), 11 (Color Dreams)"}) {
    EXPECT_NE(unbuilt.find(entry), std::string::npos) << entry;
  }
}

TEST(ColorDreamsBoard, BoardForAcceptsEveryShape) {
  // NESdev wiki, "Color Dreams", the infobox; "iNES", bytes 4, 5 and 8; "NES 2.0", bytes 8
  // and 10.
  const std::vector<Cartridge> shapes{
      cartridgeFrom(header(11, 2, 2)),
      cartridgeFrom(header(11, 2, 4)),
      cartridgeFrom(header(11, 4, 2)),
      cartridgeFrom(header(11, 4, 4)),
      cartridgeFrom(header(11, 4, 8)),
      cartridgeFrom(header(11, 8, 16)),
      cartridgeFrom(header(11, 8, 16, true)),
      cartridgeFrom(header(11, 2, 1)),
      cartridgeFrom(nes2(11, 8, 16, 0)),
      cartridgeFrom(nes2(11, 8, 16, 1)),
      cartridgeFrom(nes2(11, 8, 16, 2)),
      cartridgeFrom(header(11, 8, 16), {.prgRamBytes = std::size_t{0}}),
      cartridgeFrom(nes2(11, 8, 16, 0, 0, 7)),
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<ColorDreams>(board));
    EXPECT_EQ(colorDreamsOf(board).prgBank, 0);
    EXPECT_EQ(colorDreamsOf(board).chrBank, 0);
  }
}

TEST(ColorDreamsBoard, PowerOnSelectsBankZeroOfEach) {
  // NESdev wiki, "Color Dreams", Banks; "Cartridge connector", the pin list.
  const Bytes image = markedImage(header(11, 8, 16), 4, 16);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0x8001, prgRam), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x20}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x80}));
  const auto [answered, pins] = readPpu(board, c, 0x0000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x30);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x40);
  EXPECT_EQ(colorDreamsOf(board).prgBank, 0);
  EXPECT_EQ(colorDreamsOf(board).chrBank, 0);
  EXPECT_EQ(ColorDreams{}.prgBank, 0);
  EXPECT_EQ(ColorDreams{}.chrBank, 0);
}

TEST(ColorDreamsBoard, AWriteLoadsThePrgBankFromBits1To0AndTheChrBankFromBits7To4) {
  // NESdev wiki, "Color Dreams", Registers: `CCCC LLPP`, bits 3-2 "Used for lockout
  // defeat"; "74377".
  const Bytes image = markedImage(header(11, 8, 16), 4, 16);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0xF3, prgRam));
  EXPECT_EQ(colorDreamsOf(board).prgBank, 3);
  EXPECT_EQ(colorDreamsOf(board).chrBank, 15);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x23}));
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x3F);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x4F);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x0C, prgRam));
  EXPECT_EQ(colorDreamsOf(board).prgBank, 0);
  EXPECT_EQ(colorDreamsOf(board).chrBank, 0);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x52, prgRam));
  EXPECT_EQ(colorDreamsOf(board).prgBank, 2);
  EXPECT_EQ(colorDreamsOf(board).chrBank, 5);
  EXPECT_EQ(c.prgRom[1], 0xFF);
}

TEST(ColorDreamsBoard, TheRegistersHoldTheBitsTheRomsHaveBanksFor) {
  // NESdev wiki, "Color Dreams", Registers; the infobox: up to four PRG banks and sixteen
  // CHR banks.
  struct Write {
    std::uint8_t value;
    std::uint8_t prgBank;
    std::uint8_t chrBank;
  };
  const auto check = [](std::uint8_t prgUnits, std::uint8_t chrUnits,
                        std::initializer_list<Write> writes) {
    const Bytes image = markedImage(header(11, prgUnits, chrUnits), prgUnits / 2u, chrUnits);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    Bytes chrRam;
    for (const Write& w : writes) {
      EXPECT_TRUE(writeCpu(board, c, 0x8001, w.value, prgRam));
      EXPECT_EQ(colorDreamsOf(board).prgBank, w.prgBank)
          << int{prgUnits} << "/" << int{chrUnits} << ", $" << std::hex << int{w.value};
      EXPECT_EQ(colorDreamsOf(board).chrBank, w.chrBank)
          << int{prgUnits} << "/" << int{chrUnits} << ", $" << std::hex << int{w.value};
      EXPECT_EQ(readCpu(board, c, 0x8000, prgRam),
                (CpuAnswer{true, static_cast<std::uint8_t>(0x10 + w.prgBank)}));
      EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x30 + w.chrBank);
    }
  };
  check(2, 2, {{0xFF, 0, 1}});
  check(4, 4, {{0xFF, 1, 3}});
  check(4, 8, {{0xFF, 1, 7}});
  check(8, 16, {{0xFF, 3, 15}, {0xF0, 0, 15}, {0x03, 3, 0}});
}

TEST(ColorDreamsBoard, AWriteIsAndedWithTheRomByteUnlessSubmapper1) {
  // NESdev wiki, "Color Dreams", the submappers: "All commercially-released games are
  // subject to bus conflicts"; "Bus conflict", Emulating bus conflicts; "NES 2.0
  // submappers", 011.
  const auto imageUnder = [](const Header& h) {
    Bytes image = markedImage(h, 4, 16);
    prgAt(image, 2) = 0x51;
    return image;
  };
  using Banks = std::pair<std::uint8_t, std::uint8_t>;
  const auto afterWrite = [&](const Header& h) {
    const Cartridge c = makeCartridge(imageUnder(h));
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_TRUE(writeCpu(board, c, 0x8002, 0xF3, prgRam));
    return Banks{colorDreamsOf(board).prgBank, colorDreamsOf(board).chrBank};
  };
  EXPECT_EQ(afterWrite(header(11, 8, 16)), (Banks{1, 5}));
  EXPECT_EQ(afterWrite(nes2(11, 8, 16, 2)), (Banks{1, 5}));
  EXPECT_EQ(afterWrite(nes2(11, 8, 16, 1)), (Banks{3, 15}));

  // The AND reads the ROM's byte in the bank in effect: PRG bank 1's offset 2 holds 0.
  const Cartridge c = makeCartridge(imageUnder(header(11, 8, 16)));
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_TRUE(writeCpu(board, c, 0x8002, 0xF3, prgRam));
  ASSERT_EQ(colorDreamsOf(board).prgBank, 1);
  EXPECT_TRUE(writeCpu(board, c, 0x8002, 0xF3, prgRam));
  EXPECT_EQ(colorDreamsOf(board).prgBank, 0);
  EXPECT_EQ(colorDreamsOf(board).chrBank, 0);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0xF3, prgRam));
  EXPECT_EQ(colorDreamsOf(board).prgBank, 3);
  EXPECT_EQ(colorDreamsOf(board).chrBank, 15);
}

TEST(ColorDreamsBoard, ChrRomBanksOnThePpuPins) {
  // NESdev wiki, "Color Dreams", Banks: "8 KiB switchable CHR ROM bank".
  const Bytes image = markedImage(header(11, 8, 16), 4, 16);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  const auto [answered, pins] = readPpu(board, c, 0x0000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x30);
  EXPECT_FALSE(pins.ciramEnable);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x40);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x50, prgRam));
  EXPECT_EQ(colorDreamsOf(board).chrBank, 5);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x35);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x45);
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0x99, chrRam).first);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x35);
  EXPECT_EQ(c.chrRom[5 * kChrBank], 0x35);
  const auto [tableAnswered, tablePins] = readPpu(board, c, 0x2000, chrRam);
  EXPECT_FALSE(tableAnswered);
  EXPECT_TRUE(tablePins.ciramEnable);
}

TEST(ColorDreamsBoard, ThePrgRamWindowIsNobodysAndTheIrqIsNeverAsserted) {
  // NESdev wiki, "Color Dreams", the infobox: PRG RAM None, IRQ No; "iNES", Flags 8: byte
  // 8 at 0 infers 8 KB, which the board carries and decodes nothing of.
  const std::initializer_list<std::uint16_t> window{0x4020, 0x5FFF, 0x6000, 0x7FFF};
  const Cartridge ines = cartridgeFrom(header(11, 8, 16));
  Board inesBoard = boardFor(ines);
  Bytes inesRam(ines.prgRamBytes);
  ASSERT_EQ(inesRam.size(), 8192u);
  for (const std::uint16_t address : window) {
    EXPECT_EQ(readCpu(inesBoard, ines, address, inesRam), (CpuAnswer{false, 0x5A}))
        << std::hex << address;
  }
  EXPECT_FALSE(writeCpu(inesBoard, ines, 0x6000, 0x41, inesRam));
  EXPECT_EQ(inesRam[0], 0x00);

  const Cartridge nes2Cartridge = cartridgeFrom(nes2(11, 8, 16, 0));
  ASSERT_EQ(nes2Cartridge.prgRamBytes, 0u);
  Board nes2Board = boardFor(nes2Cartridge);
  Bytes noRam;
  for (const std::uint16_t address : window) {
    EXPECT_EQ(readCpu(nes2Board, nes2Cartridge, address, noRam), (CpuAnswer{false, 0x5A}))
        << std::hex << address;
  }

  EXPECT_FALSE(neasant::irqAsserted(ColorDreams{}));
  EXPECT_FALSE(boardIrqAsserted(inesBoard));
  ASSERT_TRUE(writeCpu(inesBoard, ines, 0x8001, 0xF3, inesRam));
  EXPECT_FALSE(boardIrqAsserted(inesBoard));
}

TEST(ColorDreamsBoard, MirroringFollowsTheSolderPadAndTheBoardIsAValue) {
  // NESdev wiki, "Color Dreams", the infobox: the arrangement fixed by solder pads;
  // "Mirroring", Horizontal and Vertical.
  const Bytes horizontalImage = markedImage(header(11, 8, 16), 4, 16);
  const Cartridge horizontal = makeCartridge(horizontalImage);
  Board board = boardFor(horizontal);
  Bytes prgRam(horizontal.prgRamBytes);
  EXPECT_EQ(boardMirroring(board, horizontal), Mirroring::Horizontal);
  EXPECT_FALSE(ciramA10At(board, horizontal, 0x2400));
  EXPECT_TRUE(ciramA10At(board, horizontal, 0x2800));
  ASSERT_TRUE(writeCpu(board, horizontal, 0x8001, 0xF3, prgRam));
  EXPECT_EQ(boardMirroring(board, horizontal), Mirroring::Horizontal);
  EXPECT_FALSE(ciramA10At(board, horizontal, 0x2400));
  EXPECT_TRUE(ciramA10At(board, horizontal, 0x2800));

  const Cartridge vertical = cartridgeFrom(header(11, 8, 16, true));
  Board verticalBoard = boardFor(vertical);
  EXPECT_EQ(boardMirroring(verticalBoard, vertical), Mirroring::Vertical);
  EXPECT_TRUE(ciramA10At(verticalBoard, vertical, 0x2400));
  EXPECT_FALSE(ciramA10At(verticalBoard, vertical, 0x2800));

  const Cartridge overridden =
      cartridgeFrom(header(11, 8, 16), {.mirroring = Mirroring::Vertical});
  EXPECT_EQ(boardMirroring(boardFor(overridden), overridden), Mirroring::Vertical);

  EXPECT_EQ(ColorDreams{}, ColorDreams{});
  EXPECT_NE((ColorDreams{.prgBank = 1}), ColorDreams{});
  EXPECT_NE((ColorDreams{.chrBank = 1}), ColorDreams{});
  const Board copy = board;
  EXPECT_EQ(copy, board);
  EXPECT_TRUE(std::holds_alternative<ColorDreams>(copy));
}

// ---- CpromBoard ----

TEST(CpromBoard, BoardForRefusals) {
  // NESdev wiki, "CPROM": Overview, Banks, Registers and Hardware; "NES 2.0 submappers": no
  // entry for mapper 13.
  const std::string prgRom = "CPROM carries 32 KB of PRG ROM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 1, 0, true))), prgRom + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 4, 0, true))), prgRom + "65536 bytes");

  const std::string chr =
      "CPROM carries 16 KB of CHR RAM in four 4 KB pages and no CHR ROM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 0, true),
                                       {.chrRamBytes = std::size_t{8192}})),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 1, true))),
            chr + "8192 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 0, true),
                                       {.chrRamBytes = std::size_t{32768}})),
            chr + "0 bytes of CHR ROM and 32768 of CHR RAM");

  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 0, true),
                                       {.prgRamBytes = std::size_t{16384}})),
            "CPROM carries no PRG RAM; the header declares 16384 bytes");

  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 0, true),
                                       {.mirroring = Mirroring::FourScreen})),
            "CPROM has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 0, true),
                                       {.mirroring = Mirroring::SingleScreenUpper})),
            "CPROM has no single-screen wiring; a solder pad fixes horizontal or vertical");

  const std::string vertical =
      "CPROM is wired for vertical mirroring with no solder pad; the header declares horizontal";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 0))), vertical);
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(13, 2, 0, true),
                                       {.mirroring = Mirroring::Horizontal})),
            vertical);

  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2(13, 2, 0, 3, 8, 0, true))),
            "no submapper of mapper 13 is defined; the header names 3");
}

TEST(CpromBoard, VideomationsShapeBuildsTheBoardWithSixteenKilobytesOfChrRam) {
  // NESdev wiki, "CPROM", Overview: "16 KiB RAM"; "iNES", byte 5: 0 infers CHR RAM; "NES
  // 2.0", byte 11: 64 << 8 bytes.
  const Cartridge ines = cartridgeFrom(header(13, 2, 0, true));
  EXPECT_EQ(ines.chrRamBytes, 16384u);
  EXPECT_TRUE(ines.chrRom.empty());
  EXPECT_EQ(ines.prgRamBytes, 8192u);
  const Board board = boardFor(ines);
  ASSERT_TRUE(std::holds_alternative<Cprom>(board));
  EXPECT_EQ(cpromOf(board).chrBank, 0);

  const Cartridge nes2Cartridge = cartridgeFrom(nes2(13, 2, 0, 0, 8, 0, true));
  EXPECT_EQ(nes2Cartridge.chrRamBytes, 16384u);
  EXPECT_TRUE(std::holds_alternative<Cprom>(boardFor(nes2Cartridge)));

  EXPECT_TRUE(std::holds_alternative<Cprom>(
      boardFor(cartridgeFrom(header(13, 2, 0, true), {.chrRamBytes = std::size_t{16384}}))));
  EXPECT_TRUE(std::holds_alternative<Cprom>(
      boardFor(cartridgeFrom(header(13, 2, 0, true), {.prgRamBytes = std::size_t{0}}))));

  const Bytes image = authoredImage(header(13, 2, 0, true), kBank, 0);
  Nes m(NesConfig{.rom = image});
  EXPECT_EQ(m.state().chrRam.size(), 16384u);
}

TEST(CpromBoard, PowerOnAndTheRegisterUnderTheAnd) {
  // NESdev wiki, "CPROM", Registers: `xxxx xxCC`; Overview: "Subject to bus conflicts:
  // Yes"; "74161", Latch Implementation.
  const Bytes image = markedImage(header(13, 2, 0, true), 1, 0);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x20}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x80}));
  EXPECT_EQ(cpromOf(board).chrBank, 0);
  EXPECT_TRUE(writeCpu(board, c, 0x8000, 0x03, prgRam));
  EXPECT_EQ(cpromOf(board).chrBank, 0);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_EQ(cpromOf(board).chrBank, 3);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0xFE, prgRam));
  EXPECT_EQ(cpromOf(board).chrBank, 2);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x01, prgRam));
  EXPECT_EQ(cpromOf(board).chrBank, 1);
  EXPECT_EQ(c.prgRom[1], 0xFF);
  EXPECT_EQ(Cprom{}.chrBank, 0);
}

TEST(CpromBoard, TheLowerPageIsFixedAndTheUpperIsBanked) {
  // NESdev wiki, "CPROM", Banks: "4 KiB fixed CHR RAM bank (first page)", "4 KiB swappable
  // CHR RAM page".
  const Bytes image = markedImage(header(13, 2, 0, true), 1, 0);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam(16384);
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0xA1, chrRam).first);
  const auto [answered, pins] = readPpu(board, c, 0x1000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0xA1);
  EXPECT_TRUE(writePpu(board, c, 0x1000, 0xB0, chrRam).first);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0xB0);
  EXPECT_EQ(chrRam[0], 0xB0);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x01, prgRam));
  EXPECT_TRUE(writePpu(board, c, 0x1000, 0xC1, chrRam).first);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0xB0);
  EXPECT_EQ(readPpu(board, c, 0x1000, chrRam).second.data, 0xC1);
  EXPECT_EQ(chrRam[kPage], 0xC1);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_TRUE(writePpu(board, c, 0x1FFF, 0xC3, chrRam).first);
  EXPECT_EQ(chrRam[3 * kPage + 0xFFF], 0xC3);
  EXPECT_EQ(readPpu(board, c, 0x0FFF, chrRam).second.data, 0x00);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x02, prgRam));
  EXPECT_EQ(readPpu(board, c, 0x1000, chrRam).second.data, 0x00);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x00, prgRam));
  EXPECT_EQ(readPpu(board, c, 0x1000, chrRam).second.data, 0xB0);
  const auto [tableAnswered, tablePins] = readPpu(board, c, 0x2000, chrRam);
  EXPECT_FALSE(tableAnswered);
  EXPECT_TRUE(tablePins.ciramEnable);
}

TEST(CpromBoard, TheWindowIrqMirroringAndValue) {
  // NESdev wiki, "CPROM", Overview: "PRG RAM: None", "Nametable mirroring: Vertical";
  // "Cartridge connector", the pin list.
  const Cartridge c = cartridgeFrom(header(13, 2, 0, true));
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_EQ(prgRam.size(), 8192u);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(readCpu(board, c, 0x7FFF, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0x00);
  EXPECT_FALSE(neasant::irqAsserted(Cprom{}));
  EXPECT_FALSE(boardIrqAsserted(board));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  EXPECT_TRUE(ciramA10At(board, c, 0x2400));
  EXPECT_FALSE(ciramA10At(board, c, 0x2800));
  EXPECT_TRUE(ciramA10At(board, c, 0x2C00));
  // The wiring answers whatever the cartridge's bit says: a board held over a horizontal
  // cartridge, which boardFor refuses, still drives CIRAM A10 from PPU A10.
  const Cartridge horizontal = cartridgeFrom(header(13, 2, 0));
  Board held{Cprom{}};
  EXPECT_EQ(boardMirroring(held, horizontal), Mirroring::Vertical);
  EXPECT_TRUE(ciramA10At(held, horizontal, 0x2400));
  EXPECT_FALSE(ciramA10At(held, horizontal, 0x2800));
  EXPECT_EQ(Cprom{}, Cprom{});
  EXPECT_NE((Cprom{.chrBank = 1}), Cprom{});
  const Board copy = board;
  EXPECT_EQ(copy, board);
  EXPECT_TRUE(std::holds_alternative<Cprom>(copy));
}

// ---- BnromBoard ----

TEST(BnromBoard, BoardForRefusals) {
  // NESdev wiki, "INES Mapper 034": the opening's rule by CHR size and submapper, BNROM's
  // infobox and Banks; "NES 2.0 submappers", 034.
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2(34, 8, 0, 1, 7))),
            "submapper 1 of mapper 34 is the NINA-001 board, which is not built");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(34, 4, 8))),
            "mapper 34 with 65536 bytes of CHR ROM is the NINA-001 board, which is not built; "
            "BNROM carries 8 KB of CHR");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(34, 4, 2))),
            "mapper 34 with 16384 bytes of CHR ROM is the NINA-001 board, which is not built; "
            "BNROM carries 8 KB of CHR");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2(34, 8, 0, 3, 7))),
            "submapper 3 is not one of mapper 34's");

  const std::string prgRom =
      "BNROM carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the "
      "header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(34, 3, 0))), prgRom + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(34, 16, 0))), prgRom + "262144 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(34, 1, 0))), prgRom + "16384 bytes");

  const std::string chr = "BNROM carries 8 KB of CHR, ROM or RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(34, 8, 0), {.chrRamBytes = std::size_t{16384}})),
            chr + "0 bytes of CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2(34, 8, 1, 2, 7))),
            chr + "8192 bytes of CHR ROM and 8192 of CHR RAM");

  EXPECT_EQ(boardRefusal(cartridgeFrom(header(34, 8, 0), {.prgRamBytes = std::size_t{16384}})),
            "BNROM carries no PRG RAM; the header declares 16384 bytes");

  expectFixedMirroringRefusals("BNROM", 34, 8, 0);
}

TEST(BnromBoard, BoardForAcceptsEveryShape) {
  // The library's shapes; NESdev wiki, "INES Mapper 034", the opening: BNROM when the CHR
  // ROM is 0-8 KB; "NES 2.0 submappers", 034.
  const std::vector<Cartridge> shapes{
      cartridgeFrom(header(34, 8, 0)),
      cartridgeFrom(header(34, 8, 0, true)),
      cartridgeFrom(header(34, 4, 0)),
      cartridgeFrom(header(34, 2, 0)),
      cartridgeFrom(header(34, 4, 1)),
      cartridgeFrom(nes2(34, 8, 0, 2, 7)),
      cartridgeFrom(nes2(34, 8, 1, 2)),
      cartridgeFrom(nes2(34, 8, 0, 0, 7)),
      cartridgeFrom(header(34, 8, 0), {.prgRamBytes = std::size_t{0}}),
      cartridgeFrom(header(34, 8, 0), {.submapper = std::uint8_t{2}}),
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Bnrom>(board));
    EXPECT_EQ(bnromOf(board).bank, 0);
  }
}

TEST(BnromBoard, PowerOnAndAWriteAlwaysAnded) {
  // NESdev wiki, "INES Mapper 034", BNROM, Register: "always subject to AND-type bus
  // conflicts"; "Bus conflict", Emulating bus conflicts; "74161", Latch Implementation.
  const auto imageUnder = [](const Header& h) {
    Bytes image = markedImage(h, 4, 0);
    prgAt(image, kBank + 2) = 0x02;
    return image;
  };
  const Cartridge c = makeCartridge(imageUnder(header(34, 8, 0)));
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x20}));
  EXPECT_EQ(bnromOf(board).bank, 0);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_EQ(bnromOf(board).bank, 3);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x23}));
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0xFD, prgRam));
  EXPECT_EQ(bnromOf(board).bank, 1);
  EXPECT_TRUE(writeCpu(board, c, 0x8002, 0x03, prgRam));
  EXPECT_EQ(bnromOf(board).bank, 2);
  EXPECT_TRUE(writeCpu(board, c, 0x8000, 0x03, prgRam));
  EXPECT_EQ(bnromOf(board).bank, 2);

  const Cartridge nes2Cartridge = makeCartridge(imageUnder(nes2(34, 8, 0, 2, 7)));
  Board nes2Board = boardFor(nes2Cartridge);
  Bytes nes2Ram(nes2Cartridge.prgRamBytes);
  EXPECT_TRUE(writeCpu(nes2Board, nes2Cartridge, 0x8002, 0x03, nes2Ram));
  EXPECT_EQ(bnromOf(nes2Board).bank, 0);
  EXPECT_TRUE(writeCpu(nes2Board, nes2Cartridge, 0x8001, 0x03, nes2Ram));
  EXPECT_EQ(bnromOf(nes2Board).bank, 3);

  const Cartridge twoBanks = makeCartridge(markedImage(header(34, 4, 0), 2, 0));
  Board twoBankBoard = boardFor(twoBanks);
  Bytes twoBankRam(twoBanks.prgRamBytes);
  EXPECT_TRUE(writeCpu(twoBankBoard, twoBanks, 0x8001, 0x03, twoBankRam));
  EXPECT_EQ(bnromOf(twoBankBoard).bank, 1);

  const Cartridge oneBank = makeCartridge(markedImage(header(34, 2, 0), 1, 0));
  Board oneBankBoard = boardFor(oneBank);
  Bytes oneBankRam(oneBank.prgRamBytes);
  EXPECT_TRUE(writeCpu(oneBankBoard, oneBank, 0x8001, 0x03, oneBankRam));
  EXPECT_EQ(bnromOf(oneBankBoard).bank, 0);
  EXPECT_EQ(readCpu(oneBankBoard, oneBank, 0x8000, oneBankRam), (CpuAnswer{true, 0x10}));
}

TEST(BnromBoard, ChrIsUnbankedRomOrRam) {
  // NESdev wiki, "INES Mapper 034", BNROM, Banks: "8 KiB of unbanked CHR-RAM/-ROM".
  Bytes romImage = markedImage(header(34, 4, 1), 2, 1);
  chrAt(romImage, 65536, 0) = 0x31;
  chrAt(romImage, 65536, 0x1FFF) = 0x41;
  const Cartridge rom = makeCartridge(romImage);
  Board romBoard = boardFor(rom);
  Bytes romPrgRam(rom.prgRamBytes);
  Bytes noChrRam;
  EXPECT_EQ(readPpu(romBoard, rom, 0x0000, noChrRam).second.data, 0x31);
  EXPECT_EQ(readPpu(romBoard, rom, 0x1FFF, noChrRam).second.data, 0x41);
  EXPECT_TRUE(writePpu(romBoard, rom, 0x0000, 0x99, noChrRam).first);
  EXPECT_EQ(readPpu(romBoard, rom, 0x0000, noChrRam).second.data, 0x31);
  ASSERT_TRUE(writeCpu(romBoard, rom, 0x8001, 0x01, romPrgRam));
  EXPECT_EQ(readPpu(romBoard, rom, 0x0000, noChrRam).second.data, 0x31);

  const Cartridge ram = cartridgeFrom(header(34, 4, 0));
  Board ramBoard = boardFor(ram);
  Bytes chrRam(ram.chrRamBytes);
  ASSERT_EQ(chrRam.size(), 8192u);
  EXPECT_TRUE(writePpu(ramBoard, ram, 0x0000, 0x41, chrRam).first);
  EXPECT_TRUE(writePpu(ramBoard, ram, 0x1FFF, 0x42, chrRam).first);
  const auto [first, firstPins] = readPpu(ramBoard, ram, 0x0000, chrRam);
  EXPECT_TRUE(first);
  EXPECT_EQ(firstPins.data, 0x41);
  EXPECT_FALSE(firstPins.ciramEnable);
  const auto [last, lastPins] = readPpu(ramBoard, ram, 0x1FFF, chrRam);
  EXPECT_TRUE(last);
  EXPECT_EQ(lastPins.data, 0x42);
  EXPECT_FALSE(lastPins.ciramEnable);
  EXPECT_EQ(chrRam[0], 0x41);
  EXPECT_EQ(chrRam[8191], 0x42);
}

TEST(BnromBoard, TheWindowIrqMirroringAndValue) {
  // NESdev wiki, "INES Mapper 034", BNROM's infobox: PRG RAM None, IRQ No; Banks: the
  // solder pad; the NINA-001 registers at $7FFD-$7FFF are another board's.
  const Cartridge c = cartridgeFrom(header(34, 8, 0));
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_EQ(prgRam.size(), 8192u);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(readCpu(board, c, 0x7FFF, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0x00);
  EXPECT_EQ(readCpu(board, c, 0x7FFD, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(neasant::irqAsserted(Bnrom{}));
  EXPECT_FALSE(boardIrqAsserted(board));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  EXPECT_FALSE(ciramA10At(board, c, 0x2400));
  EXPECT_TRUE(ciramA10At(board, c, 0x2800));

  const Cartridge vertical = cartridgeFrom(header(34, 8, 0, true));
  Board verticalBoard = boardFor(vertical);
  EXPECT_EQ(boardMirroring(verticalBoard, vertical), Mirroring::Vertical);
  EXPECT_TRUE(ciramA10At(verticalBoard, vertical, 0x2400));
  EXPECT_FALSE(ciramA10At(verticalBoard, vertical, 0x2800));

  EXPECT_EQ(Bnrom{}, Bnrom{});
  EXPECT_NE((Bnrom{.bank = 1}), Bnrom{});
  const Board copy = board;
  EXPECT_EQ(copy, board);
  EXPECT_TRUE(std::holds_alternative<Bnrom>(copy));
}

// ---- GxromBoard ----

TEST(GxromBoard, BoardForRefusals) {
  // NESdev wiki, "GxROM": the infobox, Board Types and Variants: the 512 KB and 128 KB
  // oversize is "Theoretically"; "NES 2.0 submappers": no entry for mapper 66.
  const std::string prgRom =
      "GxROM carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the header "
      "declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 16, 4))), prgRom + "262144 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 3, 4))), prgRom + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 1, 2))), prgRom + "16384 bytes");

  const std::string chr =
      "GxROM carries 8, 16 or 32 KB of CHR ROM and no CHR RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 8, 8))),
            chr + "65536 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 8, 16))),
            chr + "131072 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 8, 0))),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 8, 3))),
            chr + "24576 bytes of CHR ROM and 0 of CHR RAM");

  EXPECT_EQ(boardRefusal(cartridgeFrom(header(66, 8, 4), {.prgRamBytes = std::size_t{16384}})),
            "GxROM carries no PRG RAM; the header declares 16384 bytes");

  expectFixedMirroringRefusals("GxROM", 66, 8, 4);

  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2(66, 8, 4, 1))),
            "no submapper of mapper 66 is defined; the header names 1");
}

TEST(GxromBoard, BoardForAcceptsEveryShape) {
  // The library's shapes; NESdev wiki, "GxROM", Board Types: GNROM's 128 KB with 32 KB of
  // CHR, MHROM's 64 KB with 16 or 32 KB.
  const std::vector<Cartridge> shapes{
      cartridgeFrom(header(66, 8, 4, true)),
      cartridgeFrom(header(66, 8, 4)),
      cartridgeFrom(header(66, 4, 2, true)),
      cartridgeFrom(header(66, 4, 4)),
      cartridgeFrom(header(66, 2, 4, true)),
      cartridgeFrom(header(66, 2, 1)),
      cartridgeFrom(nes2(66, 8, 4, 0)),
      cartridgeFrom(nes2(66, 8, 4, 0, 0, 7)),
      cartridgeFrom(header(66, 8, 4), {.prgRamBytes = std::size_t{0}}),
  };
  for (const Cartridge& c : shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Gxrom>(board));
    EXPECT_EQ(gxromOf(board).prgBank, 0);
    EXPECT_EQ(gxromOf(board).chrBank, 0);
  }
}

TEST(GxromBoard, PowerOnAndAWriteLoadsThePrgBankFromBits5To4AndTheChrBankFromBits1To0) {
  // NESdev wiki, "GxROM", Registers: `xxPP xxCC`; Banks.
  const Bytes image = markedImage(header(66, 8, 4), 4, 4);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xFFF9, prgRam), (CpuAnswer{true, 0x20}));
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x30);
  EXPECT_EQ(gxromOf(board).prgBank, 0);
  EXPECT_EQ(gxromOf(board).chrBank, 0);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x32, prgRam));
  EXPECT_EQ(gxromOf(board).prgBank, 3);
  EXPECT_EQ(gxromOf(board).chrBank, 2);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x32);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x42);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0xCC, prgRam));
  EXPECT_EQ(gxromOf(board).prgBank, 0);
  EXPECT_EQ(gxromOf(board).chrBank, 0);
  EXPECT_TRUE(writeCpu(board, c, 0x8001, 0x21, prgRam));
  EXPECT_EQ(gxromOf(board).prgBank, 2);
  EXPECT_EQ(gxromOf(board).chrBank, 1);
  EXPECT_EQ(Gxrom{}.prgBank, 0);
  EXPECT_EQ(Gxrom{}.chrBank, 0);
}

TEST(GxromBoard, TheRegistersHoldTheBitsTheRomsHaveBanksForAndTheWriteIsAnded) {
  // NESdev wiki, "GxROM", Registers: "Bit 5 is not used on MHROM"; the infobox: bus
  // conflicts; "Bus conflict", Emulating bus conflicts; "74161", Latch Implementation.
  using Banks = std::pair<std::uint8_t, std::uint8_t>;
  const auto banksOf = [](const Board& board) {
    return Banks{gxromOf(board).prgBank, gxromOf(board).chrBank};
  };

  const Cartridge mhrom = makeCartridge(markedImage(header(66, 4, 2), 2, 2));
  Board mhromBoard = boardFor(mhrom);
  Bytes mhromRam(mhrom.prgRamBytes);
  EXPECT_TRUE(writeCpu(mhromBoard, mhrom, 0x8001, 0x33, mhromRam));
  EXPECT_EQ(banksOf(mhromBoard), (Banks{1, 1}));

  const Cartridge oneBank = makeCartridge(markedImage(header(66, 2, 4), 1, 4));
  Board oneBankBoard = boardFor(oneBank);
  Bytes oneBankRam(oneBank.prgRamBytes);
  EXPECT_TRUE(writeCpu(oneBankBoard, oneBank, 0x8001, 0x33, oneBankRam));
  EXPECT_EQ(banksOf(oneBankBoard), (Banks{0, 3}));

  const auto imageUnder = [](const Header& h) {
    Bytes image = markedImage(h, 4, 4);
    prgAt(image, 2) = 0x51;
    return image;
  };
  const Cartridge gnrom = makeCartridge(imageUnder(header(66, 8, 4)));
  Board gnromBoard = boardFor(gnrom);
  Bytes gnromRam(gnrom.prgRamBytes);
  EXPECT_TRUE(writeCpu(gnromBoard, gnrom, 0x8002, 0x33, gnromRam));
  EXPECT_EQ(banksOf(gnromBoard), (Banks{1, 1}));
  // PRG bank 1's offset 2 holds 0: the AND reads the bank in effect.
  EXPECT_TRUE(writeCpu(gnromBoard, gnrom, 0x8002, 0x33, gnromRam));
  EXPECT_EQ(banksOf(gnromBoard), (Banks{0, 0}));
  EXPECT_TRUE(writeCpu(gnromBoard, gnrom, 0x8001, 0x33, gnromRam));
  EXPECT_EQ(banksOf(gnromBoard), (Banks{3, 3}));

  const Cartridge nes2Cartridge = makeCartridge(imageUnder(nes2(66, 8, 4, 0)));
  Board nes2Board = boardFor(nes2Cartridge);
  Bytes nes2Ram(nes2Cartridge.prgRamBytes);
  EXPECT_TRUE(writeCpu(nes2Board, nes2Cartridge, 0x8002, 0x33, nes2Ram));
  EXPECT_EQ(banksOf(nes2Board), (Banks{1, 1}));
}

TEST(GxromBoard, ChrRomBanksOnThePpuPins) {
  // NESdev wiki, "GxROM", Banks: "8 KB switchable CHR ROM bank".
  const Bytes image = markedImage(header(66, 8, 4), 4, 4);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  Bytes chrRam;
  const auto [answered, pins] = readPpu(board, c, 0x0000, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x30);
  EXPECT_FALSE(pins.ciramEnable);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x40);
  ASSERT_TRUE(writeCpu(board, c, 0x8001, 0x03, prgRam));
  EXPECT_EQ(gxromOf(board).chrBank, 3);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x33);
  EXPECT_EQ(readPpu(board, c, 0x1FFF, chrRam).second.data, 0x43);
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0x99, chrRam).first);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0x33);
  const auto [tableAnswered, tablePins] = readPpu(board, c, 0x2000, chrRam);
  EXPECT_FALSE(tableAnswered);
  EXPECT_TRUE(tablePins.ciramEnable);
}

TEST(GxromBoard, TheWindowIrqMirroringAndValue) {
  // NESdev wiki, "GxROM", the infobox: PRG RAM None, IRQ No; Solder pad config.
  const Cartridge c = cartridgeFrom(header(66, 8, 4));
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_EQ(prgRam.size(), 8192u);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(readCpu(board, c, 0x7FFF, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0x00);
  EXPECT_FALSE(neasant::irqAsserted(Gxrom{}));
  EXPECT_FALSE(boardIrqAsserted(board));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  EXPECT_FALSE(ciramA10At(board, c, 0x2400));
  EXPECT_TRUE(ciramA10At(board, c, 0x2800));

  const Cartridge vertical = cartridgeFrom(header(66, 8, 4, true));
  Board verticalBoard = boardFor(vertical);
  EXPECT_EQ(boardMirroring(verticalBoard, vertical), Mirroring::Vertical);
  EXPECT_TRUE(ciramA10At(verticalBoard, vertical, 0x2400));
  EXPECT_FALSE(ciramA10At(verticalBoard, vertical, 0x2800));

  EXPECT_EQ(Gxrom{}, Gxrom{});
  EXPECT_NE((Gxrom{.prgBank = 1}), Gxrom{});
  EXPECT_NE((Gxrom{.chrBank = 1}), Gxrom{});
  const Board copy = board;
  EXPECT_EQ(copy, board);
  EXPECT_TRUE(std::holds_alternative<Gxrom>(copy));
}

// ---- The machine ----

TEST(ColorDreamsMachine, AProgramSwitchesBothBanksAndReadsThemThroughTheBusAndTheDataPort) {
  // NESdev wiki, "Color Dreams", Banks and Registers; "PPU registers", PPUADDR and PPUDATA's
  // read buffer: the first read fills the buffer and the second answers it.
  Nes m(NesConfig{.rom = colorDreamsProgramImage()});
  m.run(4 * kFrame);
  EXPECT_EQ(m.state().ram[0], 0x11);
  EXPECT_EQ(m.state().ram[1], 0x32);
  EXPECT_EQ(colorDreamsOf(m.state().board).prgBank, 1);
  EXPECT_EQ(colorDreamsOf(m.state().board).chrBank, 2);
}

TEST(CpromMachine, AProgramBanksTheUpperPageThroughTheDataPort) {
  // NESdev wiki, "CPROM", Banks and Registers; "PPU registers", PPUADDR and PPUDATA.
  Nes m(NesConfig{.rom = cpromProgramImage()});
  m.run(4 * kFrame);
  EXPECT_EQ(m.state().ram[0], 0xC0);
  ASSERT_EQ(m.state().chrRam.size(), 16384u);
  EXPECT_EQ(m.state().chrRam[0], 0xC0);
  EXPECT_EQ(m.state().chrRam[0x3000], 0xC3);
  EXPECT_EQ(m.state().chrRam[0x1000], 0x00);
  EXPECT_EQ(cpromOf(m.state().board).chrBank, 0);
}

TEST(GxromMachine, AProgramSwitchesBothBanksFromEveryBank) {
  // NESdev wiki, "GxROM", Banks and Registers: the program runs from bank 0 at power-on
  // and from the bank it selects after, the same code at $C100 in each.
  Nes m(NesConfig{.rom = gxromProgramImage()});
  m.run(4 * kFrame);
  EXPECT_EQ(m.state().ram[0], 0x13);
  EXPECT_EQ(m.state().ram[1], 0x32);
  EXPECT_EQ(gxromOf(m.state().board).prgBank, 3);
  EXPECT_EQ(gxromOf(m.state().board).chrBank, 2);
}

TEST(BnromMachine, AProgramSwitchesTheBankAndTheWindowAnswersTheOpenBus) {
  // NESdev wiki, "INES Mapper 034", BNROM, Register and the infobox: PRG RAM None; "Open
  // bus behavior", CPU open bus: a read nothing answers gives the last byte the bus
  // carried, here the LDA's operand's high byte.
  Nes m(NesConfig{.rom = bnromProgramImage()});
  m.run(30 * 12);
  EXPECT_EQ(bnromOf(m.state().board).bank, 2);
  EXPECT_EQ(m.state().ram[2], 0x60);
}

TEST(DiscreteMachine, ASnapshotCarriesEveryRegisterAndAResetKeepsIt) {
  // NESdev wiki, "Cartridge connector", the pin list: no reset line reaches the boards, so
  // each register keeps its value across the console's reset.
  struct Run {
    Bytes image;
    std::uint64_t budget;
    Board registers;
    std::uint8_t romByte;
    bool chrRom;
  };
  const std::array<Run, 4> runs{{
      {colorDreamsProgramImage(), 4 * kFrame, ColorDreams{.prgBank = 1, .chrBank = 2}, 0x11,
       true},
      {cpromProgramImage(), 4 * kFrame, Cprom{.chrBank = 0}, 0x10, false},
      {gxromProgramImage(), 4 * kFrame, Gxrom{.prgBank = 3, .chrBank = 2}, 0x13, true},
      {bnromProgramImage(), 30 * 12, Bnrom{.bank = 2}, 0x12, false},
  }};
  for (const Run& run : runs) {
    const Cartridge cartridge = makeCartridge(run.image);
    Nes a(NesConfig{.rom = run.image});
    a.run(run.budget);
    ASSERT_EQ(a.state().board, run.registers) << cartridge.mapper;

    Nes b(NesConfig{.rom = run.image});
    b.restore(a.state());
    EXPECT_EQ(b.state().board, run.registers) << cartridge.mapper;
    Board copy = b.state().board;
    Bytes prgRam(cartridge.prgRamBytes);
    Bytes chrRam(cartridge.chrRamBytes);
    EXPECT_EQ(readCpu(copy, cartridge, 0x8000, prgRam), (CpuAnswer{true, run.romByte}))
        << cartridge.mapper;
    if (run.chrRom) {
      EXPECT_EQ(readPpu(copy, cartridge, 0x0000, chrRam).second.data, 0x32) << cartridge.mapper;
    }

    a.reset();
    EXPECT_EQ(a.state().board, run.registers) << cartridge.mapper;
  }

  // Two cartridges whose memories' sizes match: the board is what differs.
  Nes colorDreams(NesConfig{.rom = colorDreamsProgramImage()});
  colorDreams.run(4 * kFrame);
  Nes gxrom(NesConfig{.rom = gxromProgramImage()});
  EXPECT_THROW(
      {
        try {
          gxrom.restore(colorDreams.state());
        } catch (const std::invalid_argument& refusal) {
          EXPECT_STREQ(refusal.what(),
                       "a snapshot of another cartridge: its board is not this machine's");
          throw;
        }
      },
      std::invalid_argument);
}

}  // namespace
