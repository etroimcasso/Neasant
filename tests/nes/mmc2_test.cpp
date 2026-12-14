#include "neasant/mappers/mmc2.h"
#include "neasant/mappers/mmc4.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/ppu/ppu.h"
#include "authored_image.h"
#include "rom_harness.h"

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

// MMC2 and MMC4 on the pins and on the machine. Each case names the NESdev wiki page and
// section it is read from, "MMC2", "MMC4", "PPU rendering", "PPU sprite evaluation", "PPU
// pattern tables", "Mirroring", "iNES" and "Cartridge connector".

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
using neasant::kPictureDots;
using neasant::kPictureWidth;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Mmc2;
using neasant::Mmc4;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::PpuState;
using neasant::Region;
using neasant::SaveObserver;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::chrAt;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::PictureKeeper;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;
using Latches = std::array<bool, 2>;

// The header's PRG ROM unit, 16 KB; the MMC2's PRG bank and half the MMC4's, 8 KB; a CHR
// bank, 4 KB.
constexpr std::size_t kUnit = 16384;
constexpr std::size_t kPrgBank = 8192;
constexpr std::size_t kChrBank = 4096;

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// JMP $C100
constexpr std::array<std::uint8_t, 3> kJmpLoop{0x4C, 0x00, 0xC1};

// The backdrop every picture case draws over, and the colour of each background
// palette's three entries: entry 4p + c of palette RAM holds kColour[p][c - 1]. Sprite
// palette 0's three entries, at $11-$13, hold $21, $22 and $23.
constexpr std::uint8_t kBackdrop = 0x0F;
constexpr std::array<std::array<std::uint8_t, 3>, 4> kColour{{
    {0x01, 0x02, 0x03},
    {0x15, 0x16, 0x17},
    {0x29, 0x2A, 0x2B},
    {0x31, 0x32, 0x33},
}};

void setColours(PpuState& state) {
  state.palette[0] = kBackdrop;
  for (std::size_t p = 0; p < 4; ++p) {
    for (std::size_t c = 1; c <= 3; ++c) state.palette[4 * p + c] = kColour[p][c - 1];
  }
  state.palette[0x11] = 0x21;
  state.palette[0x12] = 0x22;
  state.palette[0x13] = 0x23;
}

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
                                 std::uint16_t address, std::span<std::uint8_t> chrRam = {}) {
  PpuPins pins{.address = address, .data = 0x5A, .read = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, chrRam);
  return {answered, pins};
}

std::pair<bool, PpuPins> writePpu(Board& board, const Cartridge& cartridge,
                                  std::uint16_t address, std::uint8_t value,
                                  std::span<std::uint8_t> chrRam = {}) {
  PpuPins pins{.address = address, .data = value, .write = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, chrRam);
  return {answered, pins};
}

// The address alone on the PPU's lines, with neither strobe low: the first dot of a
// fetch.
PpuPins presentPpu(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
  (void)boardPpuAccess(board, cartridge, pins, {});
  return pins;
}

// The byte a pattern-table read answers; the CHR is ROM on both boards.
std::uint8_t chrByte(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  return readPpu(board, cartridge, address).second.data;
}

// An iNES header naming mapper 9 with `prgUnits` of 16 KB and `chrUnits` of 8 KB of CHR
// ROM, byte 8 zero, horizontal unless `vertical`: the library's shape.
Header mmc2Header(std::uint8_t prgUnits, std::uint8_t chrUnits, bool vertical = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = 9,
                     .verticalMirroring = vertical});
}

// An iNES header naming mapper 10, byte 8 zero, horizontal, the battery bit as named.
Header mmc4Header(std::uint8_t prgUnits, std::uint8_t chrUnits, bool battery = false) {
  return inesHeader(
      {.prgUnits = prgUnits, .chrUnits = chrUnits, .mapper = 10, .battery = battery});
}

// An image under `header` of `prgBanks` 8 KB PRG banks and `chrBanks` 4 KB CHR banks,
// each marked. PRG bank b holds $10 + b at its offset 0 and $40 + b at its offset $1FFF
// unless the vectors are kept, which point at `entry`; a 16 KB MMC4 bank j is the two
// marks $10 + 2j and $11 + 2j. CHR bank k holds $20 + k at its offset 0, $40 + k at $FFF,
// $60 + k at $FD0, $80 + k at $FD8, $A0 + k at $FDF, $C0 + k at $FE8 and $E0 + k at
// $FEF, the trigger addresses' bytes among them.
Bytes markedImage(const Header& header, std::size_t prgBanks, std::size_t chrBanks,
                  std::uint16_t entry = 0x8000, bool keepVectors = false) {
  const std::size_t prgBytes = prgBanks * kPrgBank;
  Bytes image = authoredImage(header, prgBytes, chrBanks * kChrBank, entry);
  for (std::size_t b = 0; b < prgBanks; ++b) {
    prgAt(image, b * kPrgBank) = static_cast<std::uint8_t>(0x10 + b);
    if (!keepVectors) prgAt(image, b * kPrgBank + 0x1FFF) = static_cast<std::uint8_t>(0x40 + b);
  }
  for (std::size_t k = 0; k < chrBanks; ++k) {
    const std::size_t base = k * kChrBank;
    chrAt(image, prgBytes, base + 0x000) = static_cast<std::uint8_t>(0x20 + k);
    chrAt(image, prgBytes, base + 0xFFF) = static_cast<std::uint8_t>(0x40 + k);
    chrAt(image, prgBytes, base + 0xFD0) = static_cast<std::uint8_t>(0x60 + k);
    chrAt(image, prgBytes, base + 0xFD8) = static_cast<std::uint8_t>(0x80 + k);
    chrAt(image, prgBytes, base + 0xFDF) = static_cast<std::uint8_t>(0xA0 + k);
    chrAt(image, prgBytes, base + 0xFE8) = static_cast<std::uint8_t>(0xC0 + k);
    chrAt(image, prgBytes, base + 0xFEF) = static_cast<std::uint8_t>(0xE0 + k);
  }
  return image;
}

Mmc2& mmc2Of(Board& board) {
  return std::get<Mmc2>(board);
}
const Mmc2& mmc2Of(const Board& board) {
  return std::get<Mmc2>(board);
}
Mmc4& mmc4Of(Board& board) {
  return std::get<Mmc4>(board);
}
const Mmc4& mmc4Of(const Board& board) {
  return std::get<Mmc4>(board);
}

// The two latches of either board.
Latches latchesOf(const Board& board) {
  if (const auto* mmc2 = std::get_if<Mmc2>(&board)) return mmc2->latch;
  return std::get<Mmc4>(board).latch;
}

// The four CHR bank registers of either board, [table][latch].
std::array<std::array<std::uint8_t, 2>, 2>& chrBanksOf(Board& board) {
  if (auto* mmc2 = std::get_if<Mmc2>(&board)) return mmc2->chrBank;
  return std::get<Mmc4>(board).chrBank;
}

// A machine image under mapper `mapper`: 32 KB of PRG ROM with the loop at ROM offset
// $4100 and every vector at $C100, which both boards map from the fixed banks; 16 KB of
// CHR ROM holding in bank 0 tiles $01, $FD and $FE with every pixel 1 (the first eight
// bytes, the rows' low bits, $FF) and in bank 1 the same three tiles with every pixel 2
// (the second eight bytes, the rows' high bits, $FF); banks 2 and 3 blank (NESdev wiki,
// "PPU pattern tables").
Bytes pictureImage(std::uint8_t mapper) {
  constexpr std::size_t prgBytes = 2 * kUnit;
  Bytes image =
      authoredImage(inesHeader({.prgUnits = 2, .chrUnits = 2, .mapper = mapper}), prgBytes,
                    4 * kChrBank, 0xC100);
  placeProgram(image, 0x4100, kJmpLoop);
  for (std::size_t i = 0; i < 8; ++i) {
    for (const std::size_t tile : {0x010u, 0xFD0u, 0xFE0u}) {
      chrAt(image, prgBytes, tile + i) = 0xFF;
      chrAt(image, prgBytes, kChrBank + tile + 8 + i) = 0xFF;
    }
  }
  return image;
}

void stepCycles(Nes& machine, int cycles) {
  for (int i = 0; i < cycles; ++i) machine.step();
}

// A machine over `image` with the flag clear at power-on, stepped through its reset
// sequence, its PPU then given the colours, the warm-up window closed and the background
// shown with its left column, changed further by `edit` (the whole state, so a case sets
// the board's registers and OAM), and restored.
template <typename Edit>
Nes prepared(const Bytes& image, Edit edit) {
  Nes machine(NesConfig{.rom = image, .vblankAtPowerOn = false});
  stepCycles(machine, 7);
  NesState state = machine.state();
  state.ppu.warmingUp = false;
  state.ppu.mask = 0x0A;
  setColours(state.ppu);
  edit(state);
  machine.restore(state);
  return machine;
}

// The picture the machine draws of what `edit` set up: the second frame's, the first one
// begun after the set-up.
template <typename Edit>
std::vector<std::uint16_t> pictureOf(const Bytes& image, Edit edit) {
  Nes machine = prepared(image, edit);
  PictureKeeper keeper;
  machine.setFrameObserver(&keeper);
  machine.run(2 * kFrame);
  EXPECT_EQ(keeper.pictures, 1u);
  machine.setFrameObserver(nullptr);
  return keeper.dots;
}

// Checks every dot of `dots` against `expected(x, y)`, naming the first that differs.
template <typename Expected>
void expectPicture(const std::vector<std::uint16_t>& dots, Expected expected) {
  ASSERT_EQ(dots.size(), kPictureDots);
  for (std::size_t y = 0; y < kPictureDots / kPictureWidth; ++y) {
    for (std::size_t x = 0; x < kPictureWidth; ++x) {
      const std::uint16_t want = expected(x, y);
      const std::uint16_t got = dots[y * kPictureWidth + x];
      if (got != want) {
        ADD_FAILURE() << "position " << x << " of line " << y << " is " << got << ", expected "
                      << want;
        return;
      }
    }
  }
}

struct SaveKeeper final : SaveObserver {
  int reports = 0;
  Bytes last;
  void changed(std::span<const std::uint8_t> save) override {
    ++reports;
    last.assign(save.begin(), save.end());
  }
};

// The register-loading program at $C100, in the MMC2's fixed bank 2 and the MMC4's fixed
// last bank: two vertical blanks past the warm-up; PRG bank 1 and its mark to $00; the
// $FE/0000 register given 1; v at $0FE8 and a $2007 read filling the buffer from there,
// the read that moves latch 0; v at $0000 and two reads, the second answering $0000's
// byte through the new bank, to $01; horizontal mirroring; a jump to itself at $C13B.
Bytes registerProgramImage(const Header& header) {
  Bytes image = markedImage(header, 4, 4, 0xC100, true);
  const Bytes program{
      0x2C, 0x02, 0x20, 0x10, 0xFB,              // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,              // BIT $2002; BPL -5
      0xA9, 0x01, 0x8D, 0x00, 0xA0,              // LDA #$01; STA $A000
      0xAD, 0x00, 0x80, 0x85, 0x00,              // LDA $8000; STA $00
      0xA9, 0x01, 0x8D, 0x00, 0xC0,              // LDA #$01; STA $C000
      0xA9, 0x0F, 0x8D, 0x06, 0x20,              // LDA #$0F; STA $2006
      0xA9, 0xE8, 0x8D, 0x06, 0x20,              // LDA #$E8; STA $2006
      0xAD, 0x07, 0x20,                          // LDA $2007
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #$00; STA $2006; STA $2006
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x01,  // LDA $2007; LDA $2007; STA $01
      0xA9, 0x01, 0x8D, 0x00, 0xF0,              // LDA #$01; STA $F000
      0x4C, 0x3B, 0xC1,                          // JMP $C13B
  };
  placeProgram(image, 0x4100, program);
  return image;
}

// ---- Mmc2Board ----

TEST(Mmc2Board, BoardForRefusals) {
  // NESdev wiki, "MMC2" and "MMC4": the infoboxes, Banks and Registers; "NES 2.0
  // submappers": no entry for mapper 9 or 10; "iNES", Flags 8; "NES 2.0", bytes 9-11.
  const std::string mmc2Prg =
      "MMC2 carries a power of two from 32 KB to 128 KB of PRG ROM in 8 KB banks; the header "
      "declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(1, 2), kUnit, 16384)),
            mmc2Prg + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(3, 2), 3 * kUnit, 16384)),
            mmc2Prg + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(16, 2), 16 * kUnit, 16384)),
            mmc2Prg + "262144 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(0, 2), 0, 16384)), mmc2Prg + "0 bytes");

  const std::string mmc2Chr =
      "MMC2 carries 8 to 128 KB of CHR ROM in 4 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 0), 8 * kUnit, 0)),
            mmc2Chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 32), 8 * kUnit, 262144)),
            mmc2Chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 3), 8 * kUnit, 24576)),
            mmc2Chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 9, .chrRamShift = 7}),
                8 * kUnit, 131072)),
            mmc2Chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");

  const std::string mmc2Ram =
      "MMC2 carries no PRG RAM on the PNROM and PEEOROM boards; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 9, .prgRamUnits = 2}),
                8 * kUnit, 131072)),
            mmc2Ram + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072,
                                       {.prgRamBytes = std::size_t{2048}})),
            mmc2Ram + "2048 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 9, .prgRamShift = 4}),
                8 * kUnit, 131072)),
            mmc2Ram + "1024 bytes");

  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072,
                                       {.mirroring = Mirroring::FourScreen})),
            "MMC2 has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8,
                                                   .chrUnits = 16,
                                                   .mapper = 9,
                                                   .alternativeNametables = true}),
                                       8 * kUnit, 131072)),
            "MMC2 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  const std::string mmc2Single =
      "MMC2 has no single-screen wiring; its mirroring register selects the two arrangements";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072,
                                       {.mirroring = Mirroring::SingleScreenLower})),
            mmc2Single);
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072,
                                       {.mirroring = Mirroring::SingleScreenUpper})),
            mmc2Single);
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072,
                                       {.mirroring = Mirroring::Other})),
            "a mirroring of Other is a board's own arrangement, made by a register per "
            "nametable (TxSROM), not one the config names; name horizontal, vertical, a "
            "single screen or four screens");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 9, .submapper = 1}),
                8 * kUnit, 131072)),
            "no submapper of mapper 9 is defined; the header names 1");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072,
                                       {.submapper = std::uint8_t{3}})),
            "no submapper of mapper 9 is defined; the header names 3");

  const std::string mmc4Prg =
      "MMC4 carries a power of two from 32 KB to 256 KB of PRG ROM in 16 KB banks; the "
      "header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(1, 2), kUnit, 16384)),
            mmc4Prg + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(3, 2), 3 * kUnit, 16384)),
            mmc4Prg + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 32, .chrSize = 16, .mapper = 10}),
                                       32 * kUnit, 131072)),
            mmc4Prg + "524288 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(0, 2), 0, 16384)), mmc4Prg + "0 bytes");

  const std::string mmc4Chr =
      "MMC4 carries 8 to 128 KB of CHR ROM in 4 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(8, 0), 8 * kUnit, 0)),
            mmc4Chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(8, 32), 8 * kUnit, 262144)),
            mmc4Chr + "262144 bytes of CHR ROM and 0 of CHR RAM");

  const std::string mmc4Ram = "MMC4 carries 8 KB of PRG RAM or none; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 10, .prgRamUnits = 2}),
                8 * kUnit, 131072)),
            mmc4Ram + "16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(8, 16), 8 * kUnit, 131072,
                                       {.prgRamBytes = std::size_t{2048}})),
            mmc4Ram + "2048 bytes");

  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(8, 16), 8 * kUnit, 131072,
                                       {.mirroring = Mirroring::FourScreen})),
            "MMC4 has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8,
                                                   .chrUnits = 16,
                                                   .mapper = 10,
                                                   .alternativeNametables = true}),
                                       8 * kUnit, 131072)),
            "MMC4 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc4Header(8, 16), 8 * kUnit, 131072,
                                       {.mirroring = Mirroring::SingleScreenUpper})),
            "MMC4 has no single-screen wiring; its mirroring register selects the two "
            "arrangements");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 10, .submapper = 2}),
                8 * kUnit, 131072)),
            "no submapper of mapper 10 is defined; the header names 2");

  const std::string unbuilt =
      boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kUnit, 8192));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255 is not built; the boards built are 0 (NROM)"));
  EXPECT_NE(unbuilt.find("9 (MMC2)"), std::string::npos);
  EXPECT_NE(unbuilt.find("10 (MMC4)"), std::string::npos);
}

TEST(Mmc2Board, BoardForAcceptsEveryShape) {
  // NESdev wiki, "MMC2" and "MMC4": the infoboxes and Banks; "NES 2.0", bytes 8, 10 and
  // 11.
  const std::vector<Cartridge> mmc2Shapes{
      cartridgeFrom(mmc2Header(2, 1), 2 * kUnit, 8192),
      cartridgeFrom(mmc2Header(4, 2), 4 * kUnit, 16384),
      cartridgeFrom(mmc2Header(8, 8), 8 * kUnit, 65536),
      cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072),
      cartridgeFrom(mmc2Header(8, 16, true), 8 * kUnit, 131072),
      cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072, {.mirroring = Mirroring::Horizontal}),
      cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072, {.mirroring = Mirroring::Vertical}),
      cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072, {.prgRamBytes = std::size_t{0}}),
      cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 9}), 8 * kUnit, 131072),
      cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 9, .prgRamShift = 7}),
                    8 * kUnit, 131072),
  };
  for (const Cartridge& c : mmc2Shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Mmc2>(board));
    EXPECT_EQ(mmc2Of(board), Mmc2{});
  }
  const std::vector<Cartridge> mmc4Shapes{
      cartridgeFrom(mmc4Header(2, 1), 2 * kUnit, 8192),
      cartridgeFrom(mmc4Header(8, 8, true), 8 * kUnit, 65536),
      cartridgeFrom(mmc4Header(16, 16), 16 * kUnit, 131072),
      cartridgeFrom(mmc4Header(16, 16, true), 16 * kUnit, 131072),
      cartridgeFrom(mmc4Header(16, 16), 16 * kUnit, 131072, {.prgRamBytes = std::size_t{0}}),
      cartridgeFrom(mmc4Header(16, 16), 16 * kUnit, 131072, {.mirroring = Mirroring::Vertical}),
      cartridgeFrom(nes2Header({.prgSize = 16,
                                .chrSize = 16,
                                .mapper = 10,
                                .battery = true,
                                .prgNvramShift = 7}),
                    16 * kUnit, 131072),
  };
  for (const Cartridge& c : mmc4Shapes) {
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Mmc4>(board));
    EXPECT_EQ(mmc4Of(board), Mmc4{});
  }
}

TEST(Mmc2Board, PowerOnMapsBankZeroTheLastThreeFixedAndVertical) {
  // NESdev wiki, "MMC2", Banks: an 8 KB switchable bank at $8000-$9FFF and three fixed to
  // the last three banks at $A000-$FFFF; Mirroring: bit 0 clear is vertical.
  const Bytes image = markedImage(mmc2Header(8, 16), 16, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0x9FFF, prgRam), (CpuAnswer{true, 0x40}));
  EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x1D}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1E}));
  EXPECT_EQ(readCpu(board, c, 0xE000, prgRam), (CpuAnswer{true, 0x1F}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x4F}));
  EXPECT_EQ(mmc2Of(board), Mmc2{});
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  EXPECT_TRUE(readPpu(board, c, 0x2400).second.ciramA10);
  EXPECT_FALSE(readPpu(board, c, 0x2800).second.ciramA10);
}

TEST(Mmc2Board, TheRegistersLoadFromTheirRangesAndNoneIsAt8000) {
  // NESdev wiki, "MMC2", Registers: the six registers and their bits, none at
  // $8000-$9FFF.
  const Bytes image = markedImage(mmc2Header(8, 16), 16, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_TRUE(writeCpu(board, c, 0xA000, 0xF5, prgRam));
  EXPECT_EQ(mmc2Of(board).prgBank, 5);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x15}));
  EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x1D}));
  EXPECT_TRUE(writeCpu(board, c, 0xAFFF, 0x02, prgRam));
  EXPECT_EQ(mmc2Of(board).prgBank, 2);
  EXPECT_TRUE(writeCpu(board, c, 0xB000, 0xE1, prgRam));
  EXPECT_EQ(mmc2Of(board).chrBank[0][0], 1);
  EXPECT_TRUE(writeCpu(board, c, 0xBFFF, 0x22, prgRam));
  EXPECT_EQ(mmc2Of(board).chrBank[0][0], 2);
  EXPECT_TRUE(writeCpu(board, c, 0xC000, 0x03, prgRam));
  EXPECT_EQ(mmc2Of(board).chrBank[0][1], 3);
  EXPECT_TRUE(writeCpu(board, c, 0xD000, 0x04, prgRam));
  EXPECT_EQ(mmc2Of(board).chrBank[1][0], 4);
  EXPECT_TRUE(writeCpu(board, c, 0xE000, 0x05, prgRam));
  EXPECT_EQ(mmc2Of(board).chrBank[1][1], 5);
  EXPECT_TRUE(writeCpu(board, c, 0xF000, 0xFE, prgRam));
  EXPECT_FALSE(mmc2Of(board).horizontal);
  EXPECT_TRUE(writeCpu(board, c, 0xFFFF, 0x01, prgRam));
  EXPECT_TRUE(mmc2Of(board).horizontal);
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);

  const Mmc2 before = mmc2Of(board);
  EXPECT_TRUE(writeCpu(board, c, 0x8000, 0x07, prgRam));
  EXPECT_TRUE(writeCpu(board, c, 0x9FFF, 0x07, prgRam));
  EXPECT_EQ(mmc2Of(board), before);
  EXPECT_EQ(mmc2Of(board).prgBank, 2);
  EXPECT_EQ(c.prgRom[0], 0x10);
}

TEST(Mmc2Board, ThePrgBankKeepsFourBitsAndTheRomWraps) {
  // NESdev wiki, "MMC2", PRG ROM bank select: four bits; "Mirroring", Memory Mirroring: a
  // bank past the ROM's end reaches the bank its low bits name.
  {
    const Bytes image = markedImage(mmc2Header(2, 1), 4, 2);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_TRUE(writeCpu(board, c, 0xA000, 0x05, prgRam));
    EXPECT_EQ(mmc2Of(board).prgBank, 5);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x11}));
    EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x11}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x12}));
    EXPECT_EQ(readCpu(board, c, 0xE000, prgRam), (CpuAnswer{true, 0x13}));
    ASSERT_TRUE(writeCpu(board, c, 0xA000, 0x0F, prgRam));
    EXPECT_EQ(mmc2Of(board).prgBank, 0x0F);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x13}));
  }
  {
    const Bytes image = markedImage(mmc2Header(4, 1), 8, 2);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_TRUE(writeCpu(board, c, 0xA000, 0x0A, prgRam));
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x12}));
  }
  {
    const Bytes image = markedImage(mmc2Header(8, 1), 16, 2);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_TRUE(writeCpu(board, c, 0xA000, 0x0F, prgRam));
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1F}));
    EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x1D}));
  }
}

TEST(Mmc2Board, TheChrRegistersSelectFourKbBanksUnderEachLatch) {
  // NESdev wiki, "MMC2", Banks and the four CHR ROM bank select registers; "Mirroring",
  // Memory Mirroring.
  {
    const Bytes image = markedImage(mmc2Header(8, 16), 16, 32);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_TRUE(writeCpu(board, c, 0xB000, 2, prgRam));
    ASSERT_TRUE(writeCpu(board, c, 0xC000, 3, prgRam));
    ASSERT_TRUE(writeCpu(board, c, 0xD000, 4, prgRam));
    ASSERT_TRUE(writeCpu(board, c, 0xE000, 5, prgRam));
    EXPECT_EQ(chrByte(board, c, 0x0000), 0x22);
    EXPECT_EQ(chrByte(board, c, 0x0FFF), 0x42);
    EXPECT_EQ(chrByte(board, c, 0x1000), 0x24);
    EXPECT_EQ(chrByte(board, c, 0x1FFF), 0x44);
    mmc2Of(board).latch[0] = true;
    EXPECT_EQ(chrByte(board, c, 0x0000), 0x23);
    mmc2Of(board).latch[1] = true;
    EXPECT_EQ(chrByte(board, c, 0x1000), 0x25);
    ASSERT_TRUE(writeCpu(board, c, 0xB000, 0xFF, prgRam));
    EXPECT_EQ(mmc2Of(board).chrBank[0][0], 0x1F);
    mmc2Of(board).latch[0] = false;
    EXPECT_EQ(chrByte(board, c, 0x0000), 0x3F);
  }
  {
    const Bytes image = markedImage(mmc2Header(2, 2), 4, 4);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_TRUE(writeCpu(board, c, 0xB000, 5, prgRam));
    EXPECT_EQ(chrByte(board, c, 0x0000), 0x21);
    EXPECT_TRUE(writePpu(board, c, 0x0000, 0x41).first);
    EXPECT_EQ(c.chrRom[4096], 0x21);
    EXPECT_EQ(chrByte(board, c, 0x0000), 0x21);
  }
}

// A 32 KB, 16 KB MMC2 or MMC4 board with the $FE/0000 register at 1, the $FD/1000 at 2
// and the $FE/1000 at 3, the $FD/0000 left at 0.
struct LatchBench {
  Bytes image;
  Cartridge c;
  Board board;
  explicit LatchBench(const Header& header)
      : image(markedImage(header, 4, 4)), c(makeCartridge(image)), board(boardFor(c)) {
    Bytes prgRam(c.prgRamBytes);
    EXPECT_TRUE(writeCpu(board, c, 0xC000, 1, prgRam));
    EXPECT_TRUE(writeCpu(board, c, 0xD000, 2, prgRam));
    EXPECT_TRUE(writeCpu(board, c, 0xE000, 3, prgRam));
  }
  std::uint8_t read(std::uint16_t address) { return chrByte(board, c, address); }
  [[nodiscard]] Latches latches() const { return latchesOf(board); }
};

TEST(Mmc2Board, AReadOfATriggerAnswersTheOldBankThenMovesTheLatch) {
  // NESdev wiki, "MMC2", CHR banking: the four trigger lines and "the latch is updated
  // after either pattern table byte is fetched".
  LatchBench bench(mmc2Header(2, 2));
  EXPECT_EQ(bench.read(0x0FE8), 0xC0);
  EXPECT_TRUE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0000), 0x21);
  EXPECT_EQ(bench.read(0x0FD8), 0x81);
  EXPECT_FALSE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0000), 0x20);
  EXPECT_EQ(bench.read(0x0FE8), 0xC0);
  EXPECT_TRUE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0FE8), 0xC1);
  EXPECT_TRUE(bench.latches()[0]);

  EXPECT_EQ(bench.read(0x1FE8), 0xC2);
  EXPECT_TRUE(bench.latches()[1]);
  EXPECT_EQ(bench.read(0x1000), 0x23);
  EXPECT_EQ(bench.read(0x1FDF), 0xA3);
  EXPECT_FALSE(bench.latches()[1]);
  EXPECT_EQ(bench.read(0x1000), 0x22);
  EXPECT_EQ(bench.read(0x1FEF), 0xE2);
  EXPECT_TRUE(bench.latches()[1]);
  EXPECT_EQ(bench.read(0x1FD8), 0x83);
  EXPECT_FALSE(bench.latches()[1]);
  // The table-1 reads leave latch 0 where the table-0 reads left it.
  EXPECT_TRUE(bench.latches()[0]);
}

TEST(Mmc2Board, OnlyOneAddressABankMovesLatch0) {
  // NESdev wiki, "MMC2", CHR banking: "latch 0 only responds to one address, but latch 1
  // responds to a range of addresses".
  LatchBench bench(mmc2Header(2, 2));
  const std::initializer_list<std::pair<std::uint16_t, std::uint8_t>> untouched{
      {0x0FD0, 0x60}, {0x0FD9, 0x00}, {0x0FDF, 0xA0}, {0x0FE0, 0x00},
      {0x0FE9, 0x00}, {0x0FEF, 0xE0}, {0x0FF8, 0x00}};
  for (const auto& [address, byte] : untouched) {
    EXPECT_EQ(bench.read(address), byte) << std::hex << address;
    EXPECT_FALSE(bench.latches()[0]) << std::hex << address;
  }
  bench.read(0x0FE8);
  EXPECT_TRUE(bench.latches()[0]);
  for (const std::uint16_t address : std::initializer_list<std::uint16_t>{0x0FD9, 0x0FDF, 0x0FD0}) {
    bench.read(address);
    EXPECT_TRUE(bench.latches()[0]) << std::hex << address;
  }
  bench.read(0x0FD8);
  EXPECT_FALSE(bench.latches()[0]);
  bench.read(0x1FE8);
  ASSERT_TRUE(bench.latches()[1]);
  bench.read(0x0FD8);
  EXPECT_TRUE(bench.latches()[1]);
}

TEST(Mmc2Board, AnAddressAloneAWriteOrANametableAddressMovesNoLatch) {
  // NESdev wiki, "MMC2", CHR banking: "PPU reads"; "PPU rendering", PPU address bus
  // contents: the address on a fetch's first dot, the read on its second.
  LatchBench bench(mmc2Header(2, 2));
  presentPpu(bench.board, bench.c, 0x0FE8);
  EXPECT_FALSE(bench.latches()[0]);
  presentPpu(bench.board, bench.c, 0x1FE8);
  EXPECT_FALSE(bench.latches()[1]);
  EXPECT_TRUE(writePpu(bench.board, bench.c, 0x0FE8, 0x00).first);
  EXPECT_FALSE(bench.latches()[0]);
  EXPECT_EQ(bench.c.chrRom[0xFE8], 0xC0);
  EXPECT_TRUE(writePpu(bench.board, bench.c, 0x1FEF, 0x00).first);
  EXPECT_FALSE(bench.latches()[1]);
  const auto [answered, pins] = readPpu(bench.board, bench.c, 0x2FE8);
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_EQ(bench.latches(), (Latches{false, false}));
}

TEST(Mmc2Board, TheMirroringRegisterDrivesTheCiramLinesAndTheHeaderIsIgnored) {
  // NESdev wiki, "MMC2", Mirroring; "Mirroring", Horizontal and Vertical; "Cartridge
  // connector", CIRAM A10 and CIRAM /CE.
  const Bytes image = markedImage(mmc2Header(8, 16), 16, 32);
  const Cartridge c = makeCartridge(image);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  const auto [answered, pins] = readPpu(board, c, 0x2000);
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(readPpu(board, c, 0x2400).second.ciramA10);
  EXPECT_FALSE(readPpu(board, c, 0x2800).second.ciramA10);
  EXPECT_TRUE(readPpu(board, c, 0x2C00).second.ciramA10);
  ASSERT_TRUE(writeCpu(board, c, 0xF000, 0x01, prgRam));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  EXPECT_FALSE(readPpu(board, c, 0x2000).second.ciramA10);
  EXPECT_FALSE(readPpu(board, c, 0x2400).second.ciramA10);
  EXPECT_TRUE(readPpu(board, c, 0x2800).second.ciramA10);
  EXPECT_TRUE(readPpu(board, c, 0x2C00).second.ciramA10);
  // Bits 7-1 drive nothing.
  ASSERT_TRUE(writeCpu(board, c, 0xFFFF, 0xFE, prgRam));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  EXPECT_TRUE(readPpu(board, c, 0x3000).second.ciramEnable);
  EXPECT_FALSE(readPpu(board, c, 0x1000).second.ciramEnable);

  const Cartridge named = cartridgeFrom(mmc2Header(8, 16, true), 8 * kUnit, 131072,
                                        {.mirroring = Mirroring::Horizontal});
  EXPECT_EQ(boardMirroring(boardFor(named), named), Mirroring::Vertical);
}

TEST(Mmc2Board, ThePrgRamWindowIsNobodys) {
  // NESdev wiki, "MMC2", Banks: the PRG RAM bank is the PlayChoice version's only;
  // "iNES", Flags 8: byte 8 at 0 infers 8 KB, which the board carries and decodes nothing
  // of.
  const std::initializer_list<std::uint16_t> window{0x4020, 0x5FFF, 0x6000, 0x7FFF};
  const Cartridge ines = cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072);
  Board inesBoard = boardFor(ines);
  Bytes inesRam(ines.prgRamBytes);
  ASSERT_EQ(inesRam.size(), 8192u);
  for (const std::uint16_t address : window) {
    EXPECT_EQ(readCpu(inesBoard, ines, address, inesRam), (CpuAnswer{false, 0x5A}))
        << std::hex << address;
  }
  EXPECT_FALSE(writeCpu(inesBoard, ines, 0x6000, 0x41, inesRam));
  EXPECT_EQ(inesRam[0], 0x00);

  const Cartridge nes2 =
      cartridgeFrom(nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 9}), 8 * kUnit, 131072);
  ASSERT_EQ(nes2.prgRamBytes, 0u);
  Board nes2Board = boardFor(nes2);
  for (const std::uint16_t address : window) {
    EXPECT_EQ(readCpu(nes2Board, nes2, address, {}), (CpuAnswer{false, 0x5A}))
        << std::hex << address;
  }
}

TEST(Mmc2Board, TheIrqOutputIsNeverAsserted) {
  // NESdev wiki, "MMC2" and "MMC4", the infoboxes: IRQ No.
  EXPECT_FALSE(neasant::irqAsserted(Mmc2{}));
  EXPECT_FALSE(neasant::irqAsserted(Mmc4{}));
  for (const Header& header : {mmc2Header(2, 2), mmc4Header(2, 2)}) {
    const Bytes image = markedImage(header, 4, 4);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_FALSE(boardIrqAsserted(board));
    ASSERT_TRUE(writeCpu(board, c, 0xA000, 0x01, prgRam));
    EXPECT_FALSE(boardIrqAsserted(board));
  }
}

TEST(Mmc2Board, BoardIsAValue) {
  EXPECT_EQ(Mmc2{}, Mmc2{});
  EXPECT_NE((Mmc2{.prgBank = 1}), Mmc2{});
  EXPECT_NE((Mmc2{.chrBank = {{{0, 1}, {0, 0}}}}), Mmc2{});
  EXPECT_NE((Mmc2{.latch = {{true, false}}}), Mmc2{});
  EXPECT_NE((Mmc2{.horizontal = true}), Mmc2{});
  EXPECT_EQ(Mmc4{}, Mmc4{});
  EXPECT_NE((Mmc4{.prgBank = 1}), Mmc4{});
  EXPECT_NE((Mmc4{.chrBank = {{{0, 1}, {0, 0}}}}), Mmc4{});
  EXPECT_NE((Mmc4{.latch = {{true, false}}}), Mmc4{});
  EXPECT_NE((Mmc4{.horizontal = true}), Mmc4{});
  const Cartridge mmc2 = cartridgeFrom(mmc2Header(2, 2), 2 * kUnit, 16384);
  const Board a = boardFor(mmc2);
  const Board b = a;
  EXPECT_EQ(a, b);
  EXPECT_TRUE(std::holds_alternative<Mmc2>(b));
  const Cartridge mmc4 = cartridgeFrom(mmc4Header(2, 2), 2 * kUnit, 16384);
  EXPECT_TRUE(std::holds_alternative<Mmc4>(boardFor(mmc4)));
}

TEST(Mmc2Board, TheLibrarysShapesBuildTheBoards) {
  // The shapes of the cartridges on these boards, iNES with byte 8 zero and the
  // horizontal bit: 128 KB and 128 KB on the MMC2; 128 KB and 64 KB, and 256 KB and
  // 128 KB, with the battery, on the MMC4 ("iNES", Flags 8; "MMC2" and "MMC4", the
  // infoboxes).
  {
    const Cartridge c = cartridgeFrom(mmc2Header(8, 16), 8 * kUnit, 131072);
    Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Mmc2>(board));
    EXPECT_EQ(c.prgRamBytes, 8192u);
    EXPECT_EQ(c.chrRom.size(), 131072u);
    EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  }
  {
    const Cartridge c = cartridgeFrom(mmc4Header(8, 8, true), 8 * kUnit, 65536);
    Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Mmc4>(board));
    EXPECT_TRUE(c.battery);
    EXPECT_EQ(c.prgRamBytes, 8192u);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
    EXPECT_EQ(prgRam[0], 0x41);
  }
  {
    const Cartridge c = cartridgeFrom(mmc4Header(16, 16, true), 16 * kUnit, 131072);
    ASSERT_TRUE(std::holds_alternative<Mmc4>(boardFor(c)));
    EXPECT_EQ(c.prgRom.size(), 262144u);
  }
}

// ---- Mmc4Board ----

TEST(Mmc4Board, PowerOnMapsSixteenKbBankZeroWithTheLastFixed) {
  // NESdev wiki, "MMC4", Banks: a 16 KB switchable bank at $8000-$BFFF and the last bank
  // fixed at $C000-$FFFF; PRG ROM bank select; "Mirroring", Memory Mirroring.
  {
    const Bytes image = markedImage(mmc4Header(16, 16), 32, 32);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
    EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x11}));
    EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x41}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x2E}));
    EXPECT_EQ(readCpu(board, c, 0xE000, prgRam), (CpuAnswer{true, 0x2F}));
    EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x5F}));
    EXPECT_EQ(mmc4Of(board), Mmc4{});
    EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
    ASSERT_TRUE(writeCpu(board, c, 0xA000, 0xF3, prgRam));
    EXPECT_EQ(mmc4Of(board).prgBank, 3);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x16}));
    EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x17}));
    EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x47}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x2E}));
  }
  {
    const Bytes image = markedImage(mmc4Header(2, 1), 4, 2);
    const Cartridge c = makeCartridge(image);
    Board board = boardFor(c);
    Bytes prgRam(c.prgRamBytes);
    ASSERT_TRUE(writeCpu(board, c, 0xA000, 0x03, prgRam));
    EXPECT_EQ(mmc4Of(board).prgBank, 3);
    EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x12}));
    EXPECT_EQ(readCpu(board, c, 0xA000, prgRam), (CpuAnswer{true, 0x13}));
    EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x12}));
    EXPECT_EQ(readCpu(board, c, 0xE000, prgRam), (CpuAnswer{true, 0x13}));
  }
}

TEST(Mmc4Board, BothLatchesMoveOnTheirWholeRanges) {
  // NESdev wiki, "MMC4", Banks: $0FD8 through $0FDF and $0FE8 through $0FEF, and the same
  // in the table at $1000; "MMC2", Variants: the MMC4 "suppresses the different banking
  // behavior of the left pattern table"; CHR banking: the latch moves after the fetch.
  LatchBench bench(mmc4Header(2, 2));
  EXPECT_EQ(bench.read(0x0FEF), 0xE0);
  EXPECT_TRUE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0000), 0x21);
  EXPECT_EQ(bench.read(0x0FDF), 0xA1);
  EXPECT_FALSE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0000), 0x20);
  EXPECT_EQ(bench.read(0x0FE8), 0xC0);
  EXPECT_TRUE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0FD8), 0x81);
  EXPECT_FALSE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0FE9), 0x00);
  EXPECT_TRUE(bench.latches()[0]);
  EXPECT_EQ(bench.read(0x0FD9), 0x00);
  EXPECT_FALSE(bench.latches()[0]);
  const std::initializer_list<std::pair<std::uint16_t, std::uint8_t>> untouched{
      {0x0FD0, 0x60}, {0x0FD7, 0x00}, {0x0FE0, 0x00}, {0x0FE7, 0x00}, {0x0FF8, 0x00}};
  for (const auto& [address, byte] : untouched) {
    EXPECT_EQ(bench.read(address), byte) << std::hex << address;
    EXPECT_FALSE(bench.latches()[0]) << std::hex << address;
  }
  EXPECT_EQ(bench.read(0x1FEF), 0xE2);
  EXPECT_TRUE(bench.latches()[1]);
  EXPECT_EQ(bench.read(0x1000), 0x23);
  EXPECT_EQ(bench.read(0x1FD8), 0x83);
  EXPECT_FALSE(bench.latches()[1]);
  EXPECT_EQ(bench.read(0x1000), 0x22);
  presentPpu(bench.board, bench.c, 0x0FEF);
  EXPECT_FALSE(bench.latches()[0]);
  EXPECT_TRUE(writePpu(bench.board, bench.c, 0x0FEF, 0x00).first);
  EXPECT_FALSE(bench.latches()[0]);
  EXPECT_FALSE(readPpu(bench.board, bench.c, 0x2FEF).first);
  EXPECT_EQ(bench.latches(), (Latches{false, false}));
}

TEST(Mmc4Board, ThePrgRamWindowIsDecoded) {
  // NESdev wiki, "MMC4", Banks: "CPU $6000-$7FFF: 8 KB fixed PRG RAM bank"; the infobox.
  const Cartridge c = cartridgeFrom(mmc4Header(16, 16, true), 16 * kUnit, 131072);
  Board board = boardFor(c);
  Bytes prgRam(c.prgRamBytes);
  ASSERT_EQ(prgRam.size(), 8192u);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x00}));
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  EXPECT_EQ(prgRam[0], 0x41);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(writeCpu(board, c, 0x7FFF, 0x42, prgRam));
  EXPECT_EQ(prgRam[8191], 0x42);
  EXPECT_EQ(readCpu(board, c, 0x7FFF, prgRam), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(readCpu(board, c, 0x5FFF, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(readCpu(board, c, 0x4020, prgRam), (CpuAnswer{false, 0x5A}));

  const Cartridge none = cartridgeFrom(nes2Header({.prgSize = 16, .chrSize = 16, .mapper = 10}),
                                       16 * kUnit, 131072);
  ASSERT_EQ(none.prgRamBytes, 0u);
  Board noneBoard = boardFor(none);
  EXPECT_EQ(readCpu(noneBoard, none, 0x6000, {}), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(noneBoard, none, 0x6000, 0x41, {}));
}

// ---- Mmc2Machine ----

TEST(Mmc2Machine, AProgramLoadsTheRegistersAndMovesALatchThroughTheDataPort) {
  // NESdev wiki, "MMC2", Registers and CHR banking; "PPU registers", PPUADDR, PPUDATA and
  // its read buffer; "PPU power up state": writes to $2006 wait out the warm-up, past the
  // second vertical blank. A $2007 read is a read on the PPU's lines and moves the latch.
  const Bytes image = registerProgramImage(mmc2Header(2, 2));
  const Cartridge cartridge = makeCartridge(image);
  Nes m(NesConfig{.rom = image});
  m.run(4 * kFrame);
  EXPECT_EQ(m.state().ram[0], 0x11);
  EXPECT_EQ(m.state().ram[1], 0x21);
  const Mmc2& board = mmc2Of(m.state().board);
  EXPECT_EQ(board.prgBank, 1);
  EXPECT_EQ(board.chrBank[0][1], 1);
  EXPECT_TRUE(board.latch[0]);
  EXPECT_FALSE(board.latch[1]);
  EXPECT_TRUE(board.horizontal);
  EXPECT_EQ(boardMirroring(m.state().board, cartridge), Mirroring::Horizontal);
}

// Row 0 of the nametable at $2000: columns 0-4 tiles $01, $FE, $01, $FD and $01, with the
// $FE/0000 register at bank 1, the background at $0000.
void setTriggerRow(NesState& state) {
  state.ppu.ciram[0] = 0x01;
  state.ppu.ciram[1] = 0xFE;
  state.ppu.ciram[2] = 0x01;
  state.ppu.ciram[3] = 0xFD;
  state.ppu.ciram[4] = 0x01;
  chrBanksOf(state.board)[0][1] = 1;
}

// A line of the trigger row as drawn when the tile $FE switches at its column: columns 0
// and 1 from bank 0, columns 2 and 3 from bank 1, column 4 from bank 0.
std::uint16_t switchedRow(std::size_t x) {
  if (x < 16) return kColour[0][0];
  if (x < 32) return kColour[0][1];
  if (x < 40) return kColour[0][0];
  return kBackdrop;
}

TEST(Mmc2Machine, TheTriggerTileDrawsInTheOldBankAndTheNextTileInTheNewOnTheTopRowAlone) {
  // NESdev wiki, "MMC2", CHR banking: "The left ($0000-0FFF) pattern table only switches
  // on the top row of the 8x8 tile" and "the switching tiles $FD or $FE themselves are
  // drawn using the old CHR-bank"; "PPU rendering", Cycles 1-256 and 321-336: a tile's
  // high pattern byte is read on its eighth dot, and the pre-render line fetches line 0's
  // first two tiles. Rows 1-7 read $0FE9-$0FEF and $0FD9-$0FDF, which move nothing.
  const auto dots = pictureOf(pictureImage(9), setTriggerRow);
  expectPicture(dots, [](std::size_t x, std::size_t y) -> std::uint16_t {
    if (y == 0) return switchedRow(x);
    if (y < 8) return x < 40 ? kColour[0][0] : kBackdrop;
    return kBackdrop;
  });
}

TEST(Mmc2Machine, OnTheMmc4EveryRowOfTheTriggerTileSwitches) {
  // NESdev wiki, "MMC4", Banks: $0FD8 through $0FDF and $0FE8 through $0FEF; "MMC2",
  // Variants: the left pattern table switches as the right one does.
  const auto dots = pictureOf(pictureImage(10), setTriggerRow);
  expectPicture(dots, [](std::size_t x, std::size_t y) -> std::uint16_t {
    return y < 8 ? switchedRow(x) : kBackdrop;
  });
}

TEST(Mmc2Machine, ASpritesFetchMovesLatch1OnBothBoards) {
  // NESdev wiki, "MMC2", CHR banking: tiles $FD and $FE "in either a sprite or the
  // background", latch 1's range; "PPU rendering", Cycles 257-320: each slot's pattern
  // bytes; "PPU sprite evaluation", Cycles 257-320: an empty slot fetches tile $FF.
  for (const std::uint8_t mapper : {std::uint8_t{9}, std::uint8_t{10}}) {
    const auto dots = pictureOf(pictureImage(mapper), [](NesState& state) {
      state.ppu.ctrl = 0x08;
      state.ppu.mask = 0x1E;
      state.ppu.oam.fill(0xFF);
      const std::array<std::array<std::uint8_t, 4>, 3> sprites{{
          {0x00, 0xFE, 0x00, 0x00},
          {0x00, 0x01, 0x00, 0x10},
          {0x00, 0xFD, 0x00, 0x20},
      }};
      for (std::size_t s = 0; s < sprites.size(); ++s) {
        for (std::size_t b = 0; b < 4; ++b) state.ppu.oam[4 * s + b] = sprites[s][b];
      }
      chrBanksOf(state.board)[1][1] = 1;
    });
    SCOPED_TRACE(mapper);
    expectPicture(dots, [](std::size_t x, std::size_t y) -> std::uint16_t {
      if (y < 1 || y > 8) return kBackdrop;
      if (x < 8) return 0x21;
      if (x >= 16 && x < 24) return 0x22;
      if (x >= 32 && x < 40) return 0x22;
      return kBackdrop;
    });
  }
}

TEST(Mmc2Machine, TheEmptySlotsFetchesUnder8x16SpritesMoveLatch1AtALinesEnd) {
  // NESdev wiki, "MMC2", CHR banking: "because unused sprite slots still perform fetches
  // with a tile number of $FF, using 8x16 sprites will result in PPU $1000-$1FFF
  // unexpectedly changing to the bank number written to $E000 at the ends of certain
  // scanlines (7-14, 23-30, 39-46, etc.)"; "PPU sprite evaluation", Cycles 257-320: four
  // $FF bytes; "PPU pattern tables", Addressing; "PPU OAM", Byte 2: the vertical flip.
  for (const std::uint8_t mapper : {std::uint8_t{9}, std::uint8_t{10}}) {
    const auto dots = pictureOf(pictureImage(mapper), [](NesState& state) {
      state.ppu.ctrl = 0x30;
      state.ppu.mask = 0x0A;
      state.ppu.oam.fill(0xFF);
      for (std::size_t i = 0; i < 128; ++i) state.ppu.ciram[i] = 0x01;
      state.ppu.ciram[928] = 0xFD;
      chrBanksOf(state.board)[1][1] = 1;
    });
    SCOPED_TRACE(mapper);
    expectPicture(dots, [](std::size_t x, std::size_t y) -> std::uint16_t {
      if (y < 8) return kColour[0][0];
      if (y < 32) return kColour[0][1];
      if (y >= 232 && x < 8) return kColour[0][1];
      return kBackdrop;
    });
  }
}

TEST(Mmc2Machine, TheSaveHoldsWhatTheMmc4sWindowTook) {
  // NESdev wiki, "MMC4", Banks: the 8 KB PRG RAM bank; "MMC2", Banks: the window on the
  // console's boards is nobody's.
  //   LDA #$A5; STA $6000; LDA #$5A; STA $7FFF; JMP $C10A
  const Bytes program{0xA9, 0xA5, 0x8D, 0x00, 0x60, 0xA9, 0x5A,
                      0x8D, 0xFF, 0x7F, 0x4C, 0x0A, 0xC1};
  {
    Bytes image = markedImage(mmc4Header(2, 1, true), 4, 2, 0xC100, true);
    placeProgram(image, 0x4100, program);
    Nes m(NesConfig{.rom = image});
    SaveKeeper keeper;
    m.setSaveObserver(&keeper);
    m.run(2 * kFrame);
    EXPECT_EQ(keeper.reports, 1);
    ASSERT_EQ(keeper.last.size(), 8192u);
    EXPECT_EQ(keeper.last[0], 0xA5);
    EXPECT_EQ(keeper.last[8191], 0x5A);
    EXPECT_EQ(m.saveDataSize(), 8192u);
    EXPECT_EQ(m.state().prgRam[0], 0xA5);
  }
  {
    Bytes image = markedImage(
        inesHeader({.prgUnits = 2, .chrUnits = 1, .mapper = 9, .battery = true}), 4, 2, 0xC100,
        true);
    placeProgram(image, 0x4100, program);
    Nes m(NesConfig{.rom = image});
    SaveKeeper keeper;
    m.setSaveObserver(&keeper);
    m.run(2 * kFrame);
    EXPECT_EQ(m.saveDataSize(), 8192u);
    EXPECT_EQ(keeper.reports, 0);
    EXPECT_EQ(m.state().prgRam[0], 0x00);
  }
}

TEST(Mmc2Machine, ASnapshotCarriesTheRegistersAndTheLatchesAndAResetKeepsThem) {
  // NESdev wiki, "Cartridge connector", the pin list: no reset line reaches the board, so
  // the registers and the latches keep their values across the console's reset.
  const Bytes image = registerProgramImage(mmc2Header(2, 2));
  const Cartridge cartridge = makeCartridge(image);
  Nes a(NesConfig{.rom = image});
  a.run(4 * kFrame);
  ASSERT_EQ(mmc2Of(a.state().board).prgBank, 1);
  ASSERT_TRUE(mmc2Of(a.state().board).latch[0]);

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(mmc2Of(b.state().board), mmc2Of(a.state().board));
  Board copy = b.state().board;
  Bytes prgRam(cartridge.prgRamBytes);
  EXPECT_EQ(readCpu(copy, cartridge, 0x8000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(chrByte(copy, cartridge, 0x0000), 0x21);

  a.reset();
  EXPECT_EQ(mmc2Of(a.state().board).prgBank, 1);
  EXPECT_TRUE(mmc2Of(a.state().board).latch[0]);
  EXPECT_TRUE(mmc2Of(a.state().board).horizontal);

  // The MMC4 image of the same sizes, the inferred 8 KB of PRG RAM included: the memories
  // match, and the board is what differs.
  const Bytes mmc4Image = markedImage(mmc4Header(2, 2), 4, 4, 0xC100, true);
  Nes n(NesConfig{.rom = mmc4Image});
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
