#include "neasant/mappers/mmc5.h"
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
#include <initializer_list>
#include <iostream>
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

// MMC5 on the pins and on the machine, and the MMC5 programs run on it. Each case names the
// NESdev wiki page and section it is read from, "MMC5", "ExROM", "Mirroring", "iNES" and "NES
// 2.0", or the program's source file.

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
using neasant::CycleKind;
using neasant::dotEmphasis;
using neasant::dotEntry;
using neasant::Joypad;
using neasant::JoypadPort;
using neasant::kPictureWidth;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Mmc5;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::loadRom;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::PictureKeeper;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;

constexpr std::size_t kUnit = 16384;    // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;  // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;  // the MMC5's smallest PRG bank
constexpr std::size_t kChrBank = 1024;  // the MMC5's smallest CHR bank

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
                                 std::uint16_t address) {
  PpuPins pins{.address = address, .data = 0x5A, .read = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, {});
  return {answered, pins};
}

std::pair<bool, PpuPins> writePpu(Board& board, const Cartridge& cartridge,
                                  std::uint16_t address, std::uint8_t value) {
  PpuPins pins{.address = address, .data = value, .write = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, {});
  return {answered, pins};
}

// An address alone on the PPU's lines, with neither strobe low.
PpuPins presentPpu(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
  (void)boardPpuAccess(board, cartridge, pins, {});
  return pins;
}

// The byte a pattern-table read of the CHR ROM answers.
std::uint8_t chrByte(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  return readPpu(board, cartridge, address).second.data;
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

// An iNES header naming mapper 5 with `prgUnits` of 16 KB and `chrUnits` of 8 KB, byte 8
// zero, horizontal: the library's shape.
Header mmc5Header(std::uint8_t prgUnits, std::uint8_t chrUnits, bool battery = false) {
  return inesHeader(
      {.prgUnits = prgUnits, .chrUnits = chrUnits, .mapper = 5, .battery = battery});
}

// A NES 2.0 header naming mapper 5 with the submapper, the RAM shifts and the battery named.
Header mmc5Nes2Header(std::uint16_t prgUnits, std::uint16_t chrUnits, std::uint8_t submapper,
                      std::uint8_t prgRamShift = 0, std::uint8_t prgNvramShift = 0,
                      std::uint8_t chrRamShift = 0, bool battery = false) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = chrUnits,
                     .mapper = 5,
                     .submapper = submapper,
                     .battery = battery,
                     .prgRamShift = prgRamShift,
                     .prgNvramShift = prgNvramShift,
                     .chrRamShift = chrRamShift});
}

// An image under `header` with every bank marked: 8 KB PRG bank `b` holds `b` at its offset
// 0 and `b` ^ $FF at its offset $1FF0, clear of the vectors; 1 KB CHR bank `k` holds its low
// byte at offset 0, its high byte at offset 1 and its low byte ^ $FF at offset $3FF.
Bytes markedImage(const Header& header, std::size_t prgBanks, std::size_t chrBanks,
                  std::uint16_t entry = 0x8000) {
  Bytes image = authoredImage(header, prgBanks * kPrgBank, chrBanks * kChrBank, entry);
  for (std::size_t b = 0; b < prgBanks; ++b) {
    prgAt(image, b * kPrgBank) = static_cast<std::uint8_t>(b);
    prgAt(image, b * kPrgBank + 0x1FF0) = static_cast<std::uint8_t>(b ^ 0xFF);
  }
  const std::size_t chr = 16 + prgBanks * kPrgBank;
  for (std::size_t k = 0; k < chrBanks; ++k) {
    image[chr + k * kChrBank] = static_cast<std::uint8_t>(k & 0xFF);
    image[chr + k * kChrBank + 1] = static_cast<std::uint8_t>(k >> 8);
    image[chr + k * kChrBank + 0x3FF] = static_cast<std::uint8_t>((k & 0xFF) ^ 0xFF);
  }
  return image;
}

// The chip as the board holds it.
const Mmc5& mmc5Of(const Board& board) {
  return std::get<Mmc5>(board);
}
Mmc5& mmc5In(Board& board) {
  return std::get<Mmc5>(board);
}

// A board on a cartridge built from `image`, with the PRG RAM the cartridge declares.
struct Rig {
  Cartridge c;
  Board board;
  Bytes prgRam;
  explicit Rig(const Bytes& image, const CartridgeOverrides& overrides = {})
      : c(makeCartridge(image, overrides)), board(boardFor(c)), prgRam(c.prgRamBytes) {}
  CpuAnswer read(std::uint16_t address) { return readCpu(board, c, address, prgRam); }
  bool write(std::uint16_t address, std::uint8_t value) {
    return writeCpu(board, c, address, value, prgRam);
  }
  std::pair<bool, PpuPins> ppuRead(std::uint16_t address) { return readPpu(board, c, address); }
  std::pair<bool, PpuPins> ppuWrite(std::uint16_t address, std::uint8_t value) {
    return writePpu(board, c, address, value);
  }
  std::uint8_t chr(std::uint16_t address) { return chrByte(board, c, address); }
  Mmc5& chip() { return mmc5In(board); }
};

// A detector rig: the board on mapper 5 with 128 KB of PRG ROM and 8 KB of CHR ROM.
Rig detectorRig() {
  return Rig(authoredImage(mmc5Header(8, 1), 8 * kUnit, kChrUnit));
}

// Writes 2 to $5102 and 1 to $5103: the PRG RAM open to writes.
void openProtect(Rig& rig) {
  (void)rig.write(0x5102, 2);
  (void)rig.write(0x5103, 1);
}

// `n` CPU presentations on the pins, each a read of $0000, which the board leaves alone.
void cycles(Rig& rig, int n) {
  for (int i = 0; i < n; ++i) (void)rig.read(0x0000);
}

// Four read presentations: $2000 three times and $23C0 once, the detection's run as the
// chip sees it at a line's start.
void detect(Rig& rig) {
  for (int i = 0; i < 3; ++i) (void)rig.ppuRead(0x2000);
  (void)rig.ppuRead(0x23C0);
}

// `n` read presentations of one address.
void reads(Rig& rig, int n, std::uint16_t address) {
  for (int i = 0; i < n; ++i) (void)rig.ppuRead(address);
}

// A machine image of `prgBanks` 8 KB banks, every bank marked and the vectors kept:
// `program` at $E000, the last bank's offset 0, the reset vector there, NMI at `nmi` and IRQ
// at `irq`, and two handlers at the last bank's offsets $100 and $200.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program,
                   std::uint16_t nmi = 0xE000, std::uint16_t irq = 0xE000,
                   const Bytes& atE100 = {}, const Bytes& atE200 = {}) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000);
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

// Steps the machine a cycle at a time until its PPU stands on `scanline` at `dot` or up to
// two dots past it, each step three dots under alignment 0, and answers the dot it stands
// on.
std::uint16_t runToDot(Nes& m, std::uint16_t scanline, std::uint16_t dot) {
  for (int i = 0; i < 300000; ++i) {
    const neasant::PpuState& ppu = m.state().ppu;
    if (ppu.scanline == scanline && ppu.dot >= dot && ppu.dot <= dot + 2) return ppu.dot;
    (void)m.step();
  }
  ADD_FAILURE() << "the PPU never stood on scanline " << scanline << " at dot " << dot;
  return 0xFFFF;
}

// A bus observer keeping, for every read of the IRQ vector's low byte, the PPU's scanline and
// dot as state() holds them inside the report.
struct VectorReads final : BusObserver {
  const Nes* machine = nullptr;
  std::vector<std::pair<std::uint16_t, std::uint16_t>> seen;
  void access(const BusAccess& access) override {
    if (!access.write && access.kind == CycleKind::VectorRead && access.address == 0xFFFE) {
      seen.emplace_back(machine->state().ppu.scanline, machine->state().ppu.dot);
    }
  }
};

// The CHR bank test's character set (mmc5test_v2/mmc5test.asm, the charset): tiles 0-9 the
// digits, 10-34 the letters A to Z with O drawn as 0, 35 the space, 36 the colon.
std::uint8_t bankTestTile(char c) {
  if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
  if (c == 'O') return 0;
  if (c >= 'A' && c <= 'N') return static_cast<std::uint8_t>(10 + (c - 'A'));
  if (c >= 'P' && c <= 'Z') return static_cast<std::uint8_t>(24 + (c - 'P'));
  if (c == ':') return 36;
  return 35;
}

// The thirty rows of the nametable at CIRAM $000-$3BF in the bank test's character set, a
// tile outside it as '#', each row ending at its last character that is not a space.
std::array<std::string, 30> bankTestRows(const NesState& state) {
  static constexpr char kGlyphs[] = "0123456789ABCDEFGHIJKLMNPQRSTUVWXYZ :";
  std::array<std::string, 30> rows{};
  for (std::size_t r = 0; r < rows.size(); ++r) {
    std::string row;
    for (std::size_t c = 0; c < 32; ++c) {
      const std::uint8_t tile = state.ppu.ciram[r * 32 + c];
      row += tile <= 36 ? kGlyphs[tile] : '#';
    }
    while (!row.empty() && row.back() == ' ') row.pop_back();
    rows[r] = row;
  }
  return rows;
}

// A row of the bank test's screen as `bankTestRows` decodes it: `text` from `column`, each
// character through the program's tile for it, so its O reads as 0.
std::string screenRow(std::size_t column, const std::string& text) {
  static constexpr char kGlyphs[] = "0123456789ABCDEFGHIJKLMNPQRSTUVWXYZ :";
  std::string row(column, ' ');
  for (const char c : text) row += c == '#' ? '#' : kGlyphs[bankTestTile(c)];
  return row;
}

// ---- Mmc5Board ----

TEST(Mmc5Board, BoardForRefusals) {
  // NESdev wiki, "MMC5", the infobox; "ExROM", Board Types; "iNES", Flags 8; "NES 2.0",
  // bytes 8 and 10.
  const std::string prg = "MMC5 carries a power of two from 16 KB to 1 MB of PRG ROM in 8 KB "
                          "banks; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(0, 1), 0, kChrUnit)), prg + "0 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(3, 1), 3 * kUnit, kChrUnit)),
            prg + "49152 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(128, 1), 128 * kUnit, kChrUnit)),
            prg + "2097152 bytes");

  const std::string chr = "MMC5 carries a power of two from 8 KB to 1 MB of CHR ROM in 1 KB "
                          "banks and no CHR RAM; the header declares ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 3), 8 * kUnit, 3 * kChrUnit)),
            chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 0), 8 * kUnit, 0)),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Nes2Header(8, 256, 0), 8 * kUnit, 256 * kChrUnit)),
            chr + "2097152 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.chrRamBytes = std::size_t{8192}})),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");

  const std::string ram = "MMC5's boards carry 0, 8, 16 or 32 KB of PRG RAM; the header "
                          "declares ";
  // Byte 8 at 3 is not read on mapper 5: the iNES RAM default is the battery bit's.
  const Cartridge byte8 = cartridgeFrom(
      inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 5, .prgRamUnits = 3}), 8 * kUnit,
      16 * kChrUnit);
  EXPECT_EQ(byte8.prgRamBytes, 0u);
  EXPECT_EQ(boardRefusal(byte8), "(accepted)");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.prgRamBytes = std::size_t{24576}})),
            ram + "24576 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.prgRamBytes = std::size_t{4096}})),
            ram + "4096 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.prgRamBytes = std::size_t{65536}})),
            ram + "65536 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Nes2Header(8, 16, 0, 11), 8 * kUnit, 16 * kChrUnit)),
            ram + "131072 bytes");

  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.mirroring = Mirroring::FourScreen})),
            "MMC5 has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8,
                                                   .chrUnits = 16,
                                                   .mapper = 5,
                                                   .alternativeNametables = true}),
                                       8 * kUnit, 16 * kChrUnit)),
            "MMC5 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");

  const std::string sub = "no submapper of mapper 5 is defined; the header names ";
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Nes2Header(8, 16, 1), 8 * kUnit, 16 * kChrUnit)),
            sub + "1");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
                                       {.submapper = std::uint8_t{1}})),
            sub + "1");
  EXPECT_EQ(boardRefusal(cartridgeFrom(mmc5Nes2Header(8, 16, 15), 8 * kUnit, 16 * kChrUnit)),
            sub + "15");

  const std::string unbuilt =
      boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kUnit, kChrUnit));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255 is not built; the boards built are 0 (NROM)"))
      << unbuilt;
  EXPECT_NE(unbuilt.find("5 (MMC5)"), std::string::npos) << unbuilt;
}

TEST(Mmc5Board, BoardForAcceptsEveryShape) {
  // NESdev wiki, "ExROM", Board Types; "NES 2.0", bytes 8, 10 and 11.
  struct Shape {
    Header header;
    std::size_t prgBytes;
    std::size_t chrBytes;
    CartridgeOverrides overrides;
    std::size_t prgRam;
  };
  const std::vector<Shape> shapes{
      {mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit, {}, 0},
      {mmc5Header(8, 16, true), 8 * kUnit, 16 * kChrUnit, {}, 8192},
      {mmc5Header(16, 16, true), 16 * kUnit, 16 * kChrUnit, {}, 8192},
      {mmc5Header(16, 32, true), 16 * kUnit, 32 * kChrUnit, {}, 8192},
      {mmc5Header(32, 16, true), 32 * kUnit, 16 * kChrUnit, {}, 8192},
      {mmc5Header(32, 32, true), 32 * kUnit, 32 * kChrUnit, {}, 8192},
      {mmc5Header(32, 64, true), 32 * kUnit, 64 * kChrUnit, {}, 8192},
      {mmc5Header(64, 128), 64 * kUnit, 128 * kChrUnit, {}, 0},
      {mmc5Header(1, 1), kUnit, kChrUnit, {}, 0},
      {mmc5Header(2, 2), 2 * kUnit, 2 * kChrUnit, {}, 0},
      {mmc5Header(1, 1, true), kUnit, kChrUnit, {}, 8192},
      {mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit, {.prgRamBytes = std::size_t{16384}}, 16384},
      {mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit, {.prgRamBytes = std::size_t{32768}}, 32768},
      {mmc5Nes2Header(8, 16, 0, 7), 8 * kUnit, 16 * kChrUnit, {}, 8192},
      {mmc5Nes2Header(8, 16, 0, 0, 8, 0, true), 8 * kUnit, 16 * kChrUnit, {}, 16384},
      {mmc5Nes2Header(8, 16, 0, 0, 9, 0, true), 8 * kUnit, 16 * kChrUnit, {}, 32768},
      {mmc5Nes2Header(8, 16, 0), 8 * kUnit, 16 * kChrUnit, {}, 0},
      {mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
       {.mirroring = Mirroring::SingleScreenLower}, 0},
      {mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit,
       {.mirroring = Mirroring::SingleScreenUpper}, 0},
      {mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit, {.mirroring = Mirroring::Vertical}, 0},
  };
  for (std::size_t i = 0; i < shapes.size(); ++i) {
    const Shape& s = shapes[i];
    const Cartridge c = cartridgeFrom(s.header, s.prgBytes, s.chrBytes, s.overrides);
    EXPECT_EQ(c.prgRamBytes, s.prgRam) << "shape " << i;
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Mmc5>(board)) << "shape " << i;
    EXPECT_EQ(mmc5Of(board), Mmc5{}) << "shape " << i;
  }
}

TEST(Mmc5Board, PowerOnIsTheChipsResetState) {
  // NESdev wiki, "MMC5": PRG mode, PRG RAM Protect, Internal extended RAM mode, PRG
  // Bankswitching, Upper CHR Bank bits, Scanline IRQ Status.
  const Mmc5 chip{};
  EXPECT_EQ(chip.prgMode, 3);
  EXPECT_EQ(chip.chrMode, 0);
  EXPECT_EQ(chip.ramProtect1, 1);
  EXPECT_EQ(chip.ramProtect2, 2);
  EXPECT_EQ(chip.exramMode, 3);
  EXPECT_EQ(chip.nametableMap, 0);
  EXPECT_EQ(chip.fillTile, 0);
  EXPECT_EQ(chip.fillColor, 0);
  EXPECT_EQ(chip.prgBanks, (std::array<std::uint8_t, 5>{0, 0, 0, 0, 0xFF}));
  EXPECT_EQ(chip.chrBanks, (std::array<std::uint16_t, 12>{}));
  EXPECT_EQ(chip.chrUpper, 0);
  EXPECT_FALSE(chip.chrBackgroundSetLast);
  EXPECT_EQ(chip.fetchCount, 0);
  EXPECT_EQ(chip.multiplicand, 0);
  EXPECT_EQ(chip.multiplier, 0);
  EXPECT_EQ(chip.irqTarget, 0);
  EXPECT_FALSE(chip.irqEnabled);
  EXPECT_FALSE(chip.irqPending);
  EXPECT_FALSE(chip.inFrame);
  EXPECT_FALSE(chip.sprites8x16);
  EXPECT_FALSE(chip.renderingBits);
  EXPECT_FALSE(chip.ppuReadSeen);
  EXPECT_EQ(chip.scanline, 0);
  EXPECT_EQ(chip.matchCount, 0);
  EXPECT_EQ(chip.idleCycles, 0);
  EXPECT_EQ(chip.lastPpuAddress, 0xFFFF);
  EXPECT_EQ(chip.exram, (std::array<std::uint8_t, 1024>{}));

  Rig rig(markedImage(mmc5Header(8, 1, true), 16, 8));
  ASSERT_EQ(rig.prgRam.size(), 8192u);
  rig.prgRam[0] = 0xA5;
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0xA5}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0xA5}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0xA5}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0xA5}));
  Rig bare(markedImage(mmc5Header(8, 1), 16, 8));
  EXPECT_TRUE(bare.prgRam.empty());
  EXPECT_EQ(bare.read(0x8000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(bare.read(0x6000), (CpuAnswer{false, 0x5A}));

  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x1C00), 7);
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  const auto [answered, pins] = rig.ppuRead(0x2400);
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(neasant::boardAudioLevel(rig.board), 0);
}

TEST(Mmc5Board, ThePrgModesMapTheWindows) {
  // NESdev wiki, "MMC5", PRG mode; PRG Bankswitching: the three sentences on 8, 16 and 32 KB
  // ranges and the combined table; "Mirroring", Memory Mirroring.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  ASSERT_TRUE(rig.prgRam.empty());
  (void)rig.write(0x5114, 0x81);
  (void)rig.write(0x5115, 0x82);
  (void)rig.write(0x5116, 0x83);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  (void)rig.write(0x5117, 0x84);
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 4}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFB}));

  (void)rig.write(0x5100, 2);
  (void)rig.write(0x5115, 0x86);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  (void)rig.write(0x5115, 0x87);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 4}));

  (void)rig.write(0x5100, 1);
  (void)rig.write(0x5115, 0x88);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 8}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF6}));
  (void)rig.write(0x5117, 0x8A);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 10}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 11}));
  (void)rig.write(0x5117, 0x8B);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 10}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 11}));

  (void)rig.write(0x5100, 0);
  for (const std::uint8_t value : {std::uint8_t{0x8D}, std::uint8_t{0x8F}}) {
    (void)rig.write(0x5117, value);
    EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 12}));
    EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 13}));
    EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
    EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  }
  (void)rig.write(0x5117, 0x80);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 3}));
  (void)rig.write(0x5117, 0x94);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 4}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 7}));

  // Two bits kept: $FE is mode 2.
  (void)rig.write(0x5100, 0xFE);
  EXPECT_EQ(rig.chip().prgMode, 2);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 8}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 4}));

  Rig small(markedImage(mmc5Header(4, 1), 8, 8));
  EXPECT_EQ(small.read(0xE000), (CpuAnswer{true, 7}));
  (void)small.write(0x5114, 0x89);
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 1}));
}

TEST(Mmc5Board, TheRamRomBitSelectsRamInTheThreeWindows) {
  // NESdev wiki, "MMC5", PRG Bankswitching: the RAM/ROM toggle, "$5113 always maps RAM",
  // $5117.7; PRG-RAM configurations, the EKROM row.
  Rig rig(markedImage(mmc5Header(8, 1, true), 16, 8));
  ASSERT_EQ(rig.prgRam.size(), 8192u);
  openProtect(rig);
  (void)rig.write(0x5114, 0x00);
  EXPECT_TRUE(rig.write(0x8000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0x41}));
  (void)rig.write(0x9FFF, 0x42);
  EXPECT_EQ(rig.prgRam[0x1FFF], 0x42);
  (void)rig.write(0x5115, 0x01);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0x41}));
  (void)rig.write(0x5115, 0x03);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0x41}));
  (void)rig.write(0x5116, 0x04);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{false, 0x5A}));
  const Bytes before = rig.prgRam;
  EXPECT_FALSE(rig.write(0xC000, 0x43));
  EXPECT_EQ(rig.prgRam, before);
  // ROM bank 0 with bit 7 clear, not the RAM's $41.
  (void)rig.write(0x5117, 0x00);
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 0}));
  (void)rig.write(0x5114, 0x80);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));

  (void)rig.write(0x5100, 2);
  (void)rig.write(0x5115, 0x00);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0x41}));
  (void)rig.write(0xA000, 0x43);
  EXPECT_EQ(rig.prgRam[0], 0x43);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0x43}));
  (void)rig.write(0x5113, 0x04);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  (void)rig.write(0x5113, 0x0B);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x43}));
}

TEST(Mmc5Board, TheRamConfigurationsFollowTheBankValue) {
  // NESdev wiki, "MMC5", PRG-RAM configurations, the table and Other PRG-RAM notes; "ExROM",
  // Board Types.
  const Bytes image = markedImage(mmc5Header(8, 1), 16, 8);
  {
    Rig rig(image, {.prgRamBytes = std::size_t{0}});
    openProtect(rig);
    for (std::uint8_t v = 0; v < 8; ++v) {
      (void)rig.write(0x5113, v);
      EXPECT_FALSE(rig.write(0x6000, static_cast<std::uint8_t>(v))) << int{v};
      EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A})) << int{v};
    }
  }
  {
    Rig rig(image, {.prgRamBytes = std::size_t{8192}});
    openProtect(rig);
    for (std::uint8_t v = 0; v < 8; ++v) {
      (void)rig.write(0x5113, v);
      const auto value = static_cast<std::uint8_t>(0x10 + v);
      EXPECT_EQ(rig.write(0x6000, value), v < 4) << int{v};
      EXPECT_EQ(rig.read(0x6000).first, v < 4) << int{v};
    }
    EXPECT_EQ(rig.prgRam[0], 0x13);
  }
  {
    Rig rig(image, {.prgRamBytes = std::size_t{16384}});
    openProtect(rig);
    for (std::uint8_t v = 0; v < 8; ++v) {
      (void)rig.write(0x5113, v);
      EXPECT_TRUE(rig.write(0x6000, static_cast<std::uint8_t>(0x20 + v))) << int{v};
      EXPECT_TRUE(rig.read(0x6000).first) << int{v};
    }
    EXPECT_EQ(rig.prgRam[0], 0x23);
    EXPECT_EQ(rig.prgRam[8192], 0x27);
    (void)rig.write(0x5113, 5);
    EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x27}));
    (void)rig.write(0x5114, 0x05);
    (void)rig.write(0x8000, 0x44);
    EXPECT_EQ(rig.prgRam[8192], 0x44);
  }
  {
    Rig rig(image, {.prgRamBytes = std::size_t{32768}});
    openProtect(rig);
    for (std::uint8_t v = 0; v < 8; ++v) {
      (void)rig.write(0x5113, v);
      EXPECT_EQ(rig.write(0x6000, static_cast<std::uint8_t>(0x30 + v)), v < 4) << int{v};
      EXPECT_EQ(rig.read(0x6000).first, v < 4) << int{v};
    }
    for (std::size_t v = 0; v < 4; ++v) {
      EXPECT_EQ(rig.prgRam[v * 8192], 0x30 + v) << v;
    }
    (void)rig.write(0x5113, 2);
    EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x32}));
    (void)rig.write(0x5100, 2);
    (void)rig.write(0x5115, 0x02);
    (void)rig.write(0x8000, 0x45);
    (void)rig.write(0xA000, 0x46);
    EXPECT_EQ(rig.prgRam[16384], 0x45);
    EXPECT_EQ(rig.prgRam[24576], 0x46);
  }
}

TEST(Mmc5Board, TheProtectPairGatesWrites) {
  // NESdev wiki, "MMC5", PRG RAM Protect 1 and PRG RAM Protect 2.
  Rig rig(markedImage(mmc5Header(8, 1, true), 16, 8));
  ASSERT_EQ(rig.prgRam.size(), 8192u);
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  (void)rig.write(0x5102, 2);
  (void)rig.write(0x6000, 0x41);
  EXPECT_EQ(rig.prgRam[0], 0);
  (void)rig.write(0x5103, 1);
  (void)rig.write(0x6000, 0x41);
  EXPECT_EQ(rig.prgRam[0], 0x41);
  (void)rig.write(0x5102, 3);
  (void)rig.write(0x6000, 0x42);
  EXPECT_EQ(rig.prgRam[0], 0x41);
  (void)rig.write(0x5102, 2);
  (void)rig.write(0x5103, 0);
  (void)rig.write(0x6000, 0x42);
  EXPECT_EQ(rig.prgRam[0], 0x41);
  (void)rig.write(0x5103, 3);
  (void)rig.write(0x6000, 0x42);
  EXPECT_EQ(rig.prgRam[0], 0x41);
  (void)rig.write(0x5103, 1);
  (void)rig.write(0x6000, 0x43);
  EXPECT_EQ(rig.prgRam[0], 0x43);
  (void)rig.write(0x5102, 0xFE);
  (void)rig.write(0x5103, 0xFD);
  (void)rig.write(0x6000, 0x44);
  EXPECT_EQ(rig.prgRam[0], 0x44);
}

TEST(Mmc5Board, TheChrModesIndexTheBanksBySize) {
  // NESdev wiki, "MMC5", CHR mode; CHR select $5120-$512B, the first table and the caution;
  // "Mirroring", Memory Mirroring.
  Rig rig(markedImage(mmc5Header(8, 32), 16, 256));
  (void)rig.write(0x5101, 3);
  for (std::uint8_t i = 0; i < 8; ++i) {
    (void)rig.write(static_cast<std::uint16_t>(0x5120 + i), static_cast<std::uint8_t>(10 + i));
  }
  for (std::uint16_t i = 0; i < 8; ++i) {
    EXPECT_EQ(rig.chr(static_cast<std::uint16_t>(i * 0x400)), 10 + i) << i;
  }
  EXPECT_EQ(rig.chr(0x03FF), 0xF5);

  (void)rig.write(0x5101, 2);
  (void)rig.write(0x5121, 5);
  EXPECT_EQ(rig.chr(0x0000), 10);
  EXPECT_EQ(rig.chr(0x0400), 11);
  (void)rig.write(0x5123, 6);
  EXPECT_EQ(rig.chr(0x0800), 12);
  EXPECT_EQ(rig.chr(0x0C00), 13);
  (void)rig.write(0x5125, 7);
  EXPECT_EQ(rig.chr(0x1000), 14);
  EXPECT_EQ(rig.chr(0x1400), 15);
  (void)rig.write(0x5127, 8);
  EXPECT_EQ(rig.chr(0x1800), 16);
  EXPECT_EQ(rig.chr(0x1C00), 17);
  (void)rig.write(0x5120, 0x77);
  EXPECT_EQ(rig.chr(0x0000), 10);

  (void)rig.write(0x5101, 1);
  (void)rig.write(0x5123, 3);
  EXPECT_EQ(rig.chr(0x0000), 12);
  EXPECT_EQ(rig.chr(0x0C00), 15);
  (void)rig.write(0x5127, 4);
  EXPECT_EQ(rig.chr(0x1000), 16);
  EXPECT_EQ(rig.chr(0x1C00), 19);

  (void)rig.write(0x5101, 0);
  (void)rig.write(0x5127, 2);
  EXPECT_EQ(rig.chr(0x0000), 16);
  EXPECT_EQ(rig.chr(0x1C00), 23);
  EXPECT_EQ(rig.chr(0x0FFF), 0xEC);

  Rig small(markedImage(mmc5Header(8, 1), 16, 8));
  (void)small.write(0x5101, 3);
  (void)small.write(0x5120, 9);
  EXPECT_EQ(small.chr(0x0000), 1);
  (void)small.write(0x5101, 0);
  (void)small.write(0x5127, 1);
  EXPECT_EQ(small.chr(0x0000), 0);
  EXPECT_EQ(small.chr(0x1C00), 7);
  EXPECT_TRUE(small.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(small.c.chrRom[0], 0);
}

TEST(Mmc5Board, TheRegistersStoreTheBitsTheModeSources) {
  // NESdev wiki, "MMC5", CHR select $5120-$512B, the bit-source table and the note on
  // changing modes.
  Rig rig(markedImage(mmc5Header(8, 32), 16, 256));
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5120, 0xAB);
  EXPECT_EQ(rig.chip().chrBanks[0], 0x0AB);
  (void)rig.write(0x5130, 3);
  (void)rig.write(0x5120, 0xAB);
  EXPECT_EQ(rig.chip().chrBanks[0], 0x3AB);
  (void)rig.write(0x5101, 2);
  (void)rig.write(0x5130, 1);
  (void)rig.write(0x5121, 0xAB);
  EXPECT_EQ(rig.chip().chrBanks[1], 0x357);
  (void)rig.write(0x5101, 1);
  (void)rig.write(0x5123, 0xAB);
  EXPECT_EQ(rig.chip().chrBanks[3], 0x2AD);
  (void)rig.write(0x5101, 0);
  (void)rig.write(0x5127, 0xAB);
  EXPECT_EQ(rig.chip().chrBanks[7], 0x159);

  (void)rig.write(0x5130, 0);
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5121, 0xAB);
  (void)rig.write(0x5123, 0xAB);
  (void)rig.write(0x5101, 2);
  EXPECT_EQ(rig.chr(0x0000), 0xAA);
  EXPECT_EQ(rig.chr(0x0400), 0xAB);
  (void)rig.write(0x5101, 1);
  EXPECT_EQ(rig.chr(0x0000), 0xA8);
  EXPECT_EQ(rig.chr(0x0C00), 0xAB);
}

TEST(Mmc5Board, TheUpperBitsReachAMegabyte) {
  // NESdev wiki, "MMC5", Upper CHR Bank bits; CHR select, the bit-source table.
  Rig rig(markedImage(mmc5Header(8, 128), 16, 1024));
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5130, 2);
  (void)rig.write(0x5120, 0x34);
  EXPECT_EQ(rig.chip().chrBanks[0], 0x234);
  EXPECT_EQ(rig.chr(0x0000), 0x34);
  EXPECT_EQ(rig.chr(0x0001), 2);
  (void)rig.write(0x5130, 0);
  EXPECT_EQ(rig.chr(0x0001), 2);
  (void)rig.write(0x5120, 0x34);
  EXPECT_EQ(rig.chr(0x0001), 0);

  (void)rig.write(0x5101, 2);
  (void)rig.write(0x5130, 1);
  (void)rig.write(0x5121, 0x80);
  EXPECT_EQ(rig.chip().chrBanks[1], 0x300);
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0001), 3);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x0401), 3);

  (void)rig.write(0x5101, 1);
  (void)rig.write(0x5130, 3);
  (void)rig.write(0x5123, 0xFF);
  EXPECT_EQ(rig.chip().chrBanks[3], 0x3FD);
  EXPECT_EQ(rig.chr(0x0000), 0xFC);
  EXPECT_EQ(rig.chr(0x0001), 3);

  (void)rig.write(0x5101, 0);
  (void)rig.write(0x5127, 0xFF);
  EXPECT_EQ(rig.chip().chrBanks[7], 0x3F9);
  EXPECT_EQ(rig.chr(0x0000), 0xF8);
  EXPECT_EQ(rig.chr(0x0001), 3);
  EXPECT_EQ(rig.chr(0x1C00), 0xFF);
  EXPECT_EQ(rig.chr(0x1C01), 3);
}

TEST(Mmc5Board, TheSpriteSetAnswersEveryAccessUntilBothConditionsHold) {
  // NESdev wiki, "MMC5", CHR Bankswitching; 8x16 mode enable; PPU Data Substitution Enable.
  const Bytes image = markedImage(mmc5Header(8, 4), 16, 32);
  Rig rig(image);
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5120, 10);
  (void)rig.write(0x5128, 20);
  EXPECT_EQ(rig.chr(0x0000), 10);
  EXPECT_FALSE(rig.write(0x2000, 0x20));
  EXPECT_TRUE(rig.chip().sprites8x16);
  EXPECT_EQ(rig.chr(0x0000), 10);
  (void)rig.write(0x2001, 0x18);
  EXPECT_TRUE(rig.chip().renderingBits);
  EXPECT_EQ(rig.chr(0x0000), 20);
  EXPECT_EQ(rig.chr(0x1000), 20);
  EXPECT_EQ(rig.chr(0x0400), 0);
  EXPECT_EQ(rig.chr(0x1400), 0);
  (void)rig.write(0x5129, 21);
  EXPECT_EQ(rig.chr(0x0400), 21);
  EXPECT_EQ(rig.chr(0x1400), 21);
  (void)rig.write(0x5120, 10);
  EXPECT_EQ(rig.chr(0x0000), 10);
  (void)rig.write(0x5128, 20);
  EXPECT_EQ(rig.chr(0x0000), 20);
  (void)rig.write(0x2001, 0x00);
  EXPECT_EQ(rig.chr(0x0000), 10);
  (void)rig.write(0x2001, 0x08);
  EXPECT_EQ(rig.chr(0x0000), 20);
  (void)rig.write(0x2001, 0x10);
  EXPECT_EQ(rig.chr(0x0000), 20);
  (void)rig.write(0x2000, 0x00);
  EXPECT_EQ(rig.chr(0x0000), 10);

  Rig mirrors(image);
  (void)mirrors.write(0x5101, 3);
  (void)mirrors.write(0x5120, 10);
  (void)mirrors.write(0x5128, 20);
  (void)mirrors.write(0x2008, 0x20);
  (void)mirrors.write(0x2009, 0x18);
  EXPECT_FALSE(mirrors.chip().sprites8x16);
  EXPECT_FALSE(mirrors.chip().renderingBits);
  EXPECT_EQ(mirrors.chr(0x0000), 10);
}

TEST(Mmc5Board, TheNametableMapSelectsEachSource) {
  // NESdev wiki, "MMC5", Nametable mapping, the values and the examples; "Mirroring",
  // Horizontal, Vertical, Single-Screen and Other; "Cartridge connector", CIRAM A10 and /CE.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  const std::array<std::uint16_t, 4> tables{0x2000, 0x2400, 0x2800, 0x2C00};
  struct Map {
    std::uint8_t value;
    std::array<bool, 4> a10;
    Mirroring arrangement;
  };
  const std::vector<Map> maps{
      {0x50, {false, false, true, true}, Mirroring::Horizontal},
      {0x44, {false, true, false, true}, Mirroring::Vertical},
      {0x00, {false, false, false, false}, Mirroring::SingleScreenLower},
      {0x55, {true, true, true, true}, Mirroring::SingleScreenUpper},
      {0x14, {false, true, true, false}, Mirroring::Other},
  };
  for (const Map& map : maps) {
    (void)rig.write(0x5105, map.value);
    for (std::size_t i = 0; i < tables.size(); ++i) {
      const auto [answered, pins] = rig.ppuRead(tables[i]);
      EXPECT_FALSE(answered) << int{map.value} << " " << i;
      EXPECT_TRUE(pins.ciramEnable) << int{map.value} << " " << i;
      EXPECT_EQ(pins.ciramA10, map.a10[i]) << int{map.value} << " " << i;
    }
    EXPECT_EQ(boardMirroring(rig.board, rig.c), map.arrangement) << int{map.value};
  }
  (void)rig.write(0x5105, 0xAA);
  for (const std::uint16_t table : tables) {
    const auto [answered, pins] = rig.ppuRead(table);
    EXPECT_TRUE(answered);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_EQ(pins.data, 0);
  }
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Other);
  (void)rig.write(0x5105, 0xFF);
  for (const std::uint16_t table : tables) {
    const auto [answered, pins] = rig.ppuRead(table);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, rig.chip().fillTile);
  }
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Other);
  (void)rig.write(0x5105, 0xE4);
  const auto first = rig.ppuRead(0x2000);
  EXPECT_FALSE(first.first);
  EXPECT_FALSE(first.second.ciramA10);
  const auto second = rig.ppuRead(0x2400);
  EXPECT_FALSE(second.first);
  EXPECT_TRUE(second.second.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2800).first);
  EXPECT_TRUE(rig.ppuRead(0x2C00).first);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Other);
  const auto mirrorLow = rig.ppuRead(0x3000);
  EXPECT_FALSE(mirrorLow.first);
  EXPECT_FALSE(mirrorLow.second.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x3C00).first);
  EXPECT_TRUE(rig.ppuRead(0x3F00).first);
  EXPECT_FALSE(rig.ppuRead(0x0000).second.ciramEnable);
}

TEST(Mmc5Board, TheFillModeNametable) {
  // NESdev wiki, "MMC5", Fill-mode tile; Fill-mode color.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  (void)rig.write(0x5105, 0xFF);
  (void)rig.write(0x5106, 0x25);
  (void)rig.write(0x5107, 3);
  EXPECT_TRUE(rig.ppuRead(0x2000).first);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0x25);
  EXPECT_EQ(rig.ppuRead(0x23BF).second.data, 0x25);
  EXPECT_EQ(rig.ppuRead(0x23C0).second.data, 0xFF);
  EXPECT_EQ(rig.ppuRead(0x23FF).second.data, 0xFF);
  EXPECT_EQ(rig.ppuRead(0x2C00).second.data, 0x25);
  const std::array<std::pair<std::uint8_t, std::uint8_t>, 4> colours{
      {{2, 0xAA}, {1, 0x55}, {0, 0x00}, {0xFE, 0xAA}}};
  for (const auto& [colour, byte] : colours) {
    (void)rig.write(0x5107, colour);
    EXPECT_EQ(rig.ppuRead(0x23C0).second.data, byte) << int{colour};
  }
  EXPECT_TRUE(rig.ppuWrite(0x2000, 0x77).first);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0x25);
  (void)rig.write(0x5106, 0);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0);
}

TEST(Mmc5Board, TheExtendedRamAsANametable) {
  // NESdev wiki, "MMC5", Internal extended RAM mode, the table and note 1; Nametable mapping.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  (void)rig.write(0x5105, 0xAA);
  (void)rig.write(0x5104, 0);
  EXPECT_TRUE(rig.ppuWrite(0x2000, 0x12).first);
  EXPECT_EQ(rig.chip().exram[0], 0x12);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0x12);
  EXPECT_EQ(rig.ppuRead(0x2400).second.data, 0x12);
  (void)rig.ppuWrite(0x2BFF, 0x34);
  EXPECT_EQ(rig.chip().exram[0x3FF], 0x34);
  EXPECT_EQ(rig.ppuRead(0x2FFF).second.data, 0x34);
  (void)rig.write(0x5104, 1);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0x12);
  (void)rig.ppuWrite(0x2001, 0x56);
  EXPECT_EQ(rig.chip().exram[1], 0x56);
  (void)rig.write(0x5104, 2);
  const auto zeros = rig.ppuRead(0x2000);
  EXPECT_TRUE(zeros.first);
  EXPECT_EQ(zeros.second.data, 0);
  EXPECT_TRUE(rig.ppuWrite(0x2000, 0x78).first);
  EXPECT_EQ(rig.chip().exram[0], 0x12);
  (void)rig.write(0x5104, 3);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0);
  (void)rig.ppuWrite(0x2000, 0x78);
  EXPECT_EQ(rig.chip().exram[0], 0x12);
  (void)rig.write(0x5105, 0x08);
  (void)rig.write(0x5104, 0);
  EXPECT_FALSE(rig.ppuRead(0x2000).first);
  const auto table = rig.ppuRead(0x2400);
  EXPECT_TRUE(table.first);
  EXPECT_EQ(table.second.data, 0x12);
}

TEST(Mmc5Board, TheExtendedRamOnTheCpuSide) {
  // NESdev wiki, "MMC5", Internal extended RAM mode, the table, notes 3 and 4; Internal
  // extended RAM.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  rig.chip().exram[0] = 0x12;
  EXPECT_EQ(rig.read(0x5C00), (CpuAnswer{true, 0x12}));
  EXPECT_TRUE(rig.write(0x5C00, 0x34));
  EXPECT_EQ(rig.chip().exram[0], 0x12);
  rig.chip().exram[0x3FF] = 0x9A;
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{true, 0x9A}));
  (void)rig.write(0x5104, 2);
  (void)rig.write(0x5C00, 0x34);
  EXPECT_EQ(rig.chip().exram[0], 0x34);
  EXPECT_EQ(rig.read(0x5C00), (CpuAnswer{true, 0x34}));
  (void)rig.write(0x5104, 0);
  EXPECT_EQ(rig.read(0x5C00), (CpuAnswer{false, 0x5A}));
  EXPECT_TRUE(rig.write(0x5C00, 0x56));
  EXPECT_EQ(rig.chip().exram[0], 0x34);
  rig.chip().inFrame = true;
  (void)rig.write(0x5C00, 0x56);
  EXPECT_EQ(rig.chip().exram[0], 0x56);
  (void)rig.write(0x5104, 1);
  EXPECT_EQ(rig.read(0x5C00), (CpuAnswer{false, 0x5A}));
  rig.chip().inFrame = false;
  (void)rig.write(0x5C00, 0x78);
  EXPECT_EQ(rig.chip().exram[0], 0x56);
  rig.chip().inFrame = true;
  (void)rig.write(0x5C00, 0x78);
  EXPECT_EQ(rig.chip().exram[0], 0x78);
}

TEST(Mmc5Board, TheMultiplier) {
  // NESdev wiki, "MMC5", Unsigned 8x8 to 16 Multiplier.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  EXPECT_EQ(rig.read(0x5205), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x5206), (CpuAnswer{true, 0}));
  (void)rig.write(0x5205, 0xFF);
  (void)rig.write(0x5206, 0xFF);
  EXPECT_EQ(rig.read(0x5205), (CpuAnswer{true, 0x01}));
  EXPECT_EQ(rig.read(0x5206), (CpuAnswer{true, 0xFE}));
  (void)rig.write(0x5205, 12);
  (void)rig.write(0x5206, 34);
  EXPECT_EQ(rig.read(0x5205), (CpuAnswer{true, 0x98}));
  EXPECT_EQ(rig.read(0x5206), (CpuAnswer{true, 0x01}));
  (void)rig.write(0x5206, 2);
  EXPECT_EQ(rig.read(0x5205), (CpuAnswer{true, 0x18}));
  EXPECT_EQ(rig.read(0x5206), (CpuAnswer{true, 0}));
  (void)rig.write(0x5205, 0);
  EXPECT_EQ(rig.read(0x5205), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x5206), (CpuAnswer{true, 0}));
}

TEST(Mmc5Board, TheStatusRegisterReadsAndAcknowledges) {
  // NESdev wiki, "MMC5", Scanline IRQ Status, Write and Read; Scanline Detection and Scanline
  // IRQ: what disabling the IRQ does and does not do.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  rig.chip().irqPending = true;
  rig.chip().inFrame = true;
  EXPECT_EQ(rig.read(0x5204), (CpuAnswer{true, 0xC0}));
  EXPECT_FALSE(rig.chip().irqPending);
  EXPECT_EQ(rig.read(0x5204), (CpuAnswer{true, 0x40}));
  rig.chip().inFrame = false;
  EXPECT_EQ(rig.read(0x5204), (CpuAnswer{true, 0x00}));
  rig.chip().irqPending = true;
  EXPECT_FALSE(neasant::irqAsserted(rig.chip()));
  EXPECT_TRUE(rig.write(0x5204, 0x80));
  EXPECT_TRUE(rig.chip().irqEnabled);
  EXPECT_TRUE(neasant::irqAsserted(rig.chip()));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  (void)rig.write(0x5204, 0x7F);
  EXPECT_FALSE(rig.chip().irqEnabled);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_TRUE(rig.chip().irqPending);
  (void)rig.write(0x5204, 0x80);
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  EXPECT_EQ(rig.read(0x5204), (CpuAnswer{true, 0x80}));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_TRUE(rig.chip().irqEnabled);
}

TEST(Mmc5Board, TheUnmappedAddressesAreNobodys) {
  // NESdev wiki, "MMC5", Registers; MMC5A: the registers "present only in MMC5A".
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  for (const std::uint16_t address : std::initializer_list<std::uint16_t>{
           0x4020, 0x4FFF, 0x5000, 0x5100, 0x5108, 0x5112, 0x5118, 0x512C, 0x5131,
           0x5200, 0x5207, 0x5208, 0x5209, 0x520A, 0x5800, 0x5BFF}) {
    EXPECT_EQ(rig.read(address), (CpuAnswer{false, 0x5A})) << std::hex << address;
  }
  const Board before = rig.board;
  for (const std::uint16_t address : std::initializer_list<std::uint16_t>{
           0x5108, 0x5112, 0x5118, 0x512C, 0x5131, 0x5207, 0x520A, 0x5800}) {
    EXPECT_FALSE(rig.write(address, 0xFF)) << std::hex << address;
  }
  // Every presentation moves the sound's divider and the pulses' timers; the writes change
  // nothing else.
  Board after = rig.board;
  mmc5In(after).audioDivider = mmc5Of(before).audioDivider;
  mmc5In(after).pulse = mmc5Of(before).pulse;
  EXPECT_EQ(after, before);
}

TEST(Mmc5Board, BoardIsAValue) {
  EXPECT_EQ(Mmc5{}, Mmc5{});
  EXPECT_NE((Mmc5{.fillTile = 1}), Mmc5{});
  const Cartridge c = cartridgeFrom(mmc5Header(8, 16), 8 * kUnit, 16 * kChrUnit);
  const Board a = boardFor(c);
  const Board b = a;
  EXPECT_EQ(a, b);
  EXPECT_TRUE(std::holds_alternative<Mmc5>(b));
}

TEST(Mmc5Board, TheProgramsShapesBuildTheBoard) {
  // NESdev wiki, "MMC5", PRG Bankswitching: the $5117 power-on note.
  const Cartridge small =
      cartridgeFrom(inesHeader({.prgUnits = 1, .chrUnits = 1, .mapper = 5}), kUnit, kChrUnit);
  EXPECT_TRUE(std::holds_alternative<Mmc5>(boardFor(small)));
  EXPECT_EQ(small.prgRamBytes, 0u);
  const Cartridge battery = cartridgeFrom(
      inesHeader({.prgUnits = 1, .chrUnits = 1, .mapper = 5, .battery = true}), kUnit, kChrUnit);
  EXPECT_EQ(battery.prgRamBytes, 8192u);
  const Cartridge two = cartridgeFrom(mmc5Header(2, 2), 2 * kUnit, 2 * kChrUnit);
  EXPECT_TRUE(std::holds_alternative<Mmc5>(boardFor(two)));
  Rig rig(markedImage(mmc5Header(1, 1), 2, 8));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{false, 0x5A}));
}

// ---- Mmc5Cartridge ----

TEST(Mmc5Cartridge, TheInesRamDefaultFollowsTheBatteryBit) {
  // NESdev wiki, "MMC5", PRG-RAM configurations; "ExROM", Board Types; "iNES", Flags 6 and
  // Flags 8; "NES 2.0", byte 10.
  const auto build = [](const Header& header, const CartridgeOverrides& overrides = {}) {
    return cartridgeFrom(header, 8 * kUnit, 16 * kChrUnit, overrides);
  };
  const Cartridge plain = build(mmc5Header(8, 16));
  EXPECT_EQ(plain.prgRamBytes, 0u);
  EXPECT_FALSE(plain.battery);
  const Cartridge saved = build(mmc5Header(8, 16, true));
  EXPECT_EQ(saved.prgRamBytes, 8192u);
  EXPECT_TRUE(saved.battery);
  EXPECT_EQ(build(mmc5Header(8, 16, true), {.prgRamBytes = std::size_t{32768}}).prgRamBytes,
            32768u);
  const Cartridge batteryOn = build(mmc5Header(8, 16), {.battery = true});
  EXPECT_EQ(batteryOn.prgRamBytes, 0u);
  EXPECT_TRUE(batteryOn.battery);
  const Cartridge batteryOff = build(mmc5Header(8, 16, true), {.battery = false});
  EXPECT_EQ(batteryOff.prgRamBytes, 8192u);
  EXPECT_FALSE(batteryOff.battery);
  EXPECT_EQ(build(mmc5Nes2Header(8, 16, 0, 0, 8, 0, true)).prgRamBytes, 16384u);
  EXPECT_EQ(build(inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 4})).prgRamBytes, 8192u);
}

// ---- Mmc5Machine ----

// Banks every window through the four modes and reads each window's first byte into zero
// page, then opens the protect pair, writes $5A to $6000 and reads RAM page 0 and the
// nobody's page 4 at $8000.
Bytes bankingImage() {
  const Bytes program{
      0xA9, 0x03, 0x8D, 0x00, 0x51,  // LDA #3; STA $5100: mode 3
      0xA9, 0x81, 0x8D, 0x14, 0x51,  // $5114 = $81
      0xAD, 0x00, 0x80, 0x85, 0x00,  // LDA $8000; STA $00
      0xA9, 0x82, 0x8D, 0x15, 0x51,  // $5115 = $82
      0xAD, 0x00, 0xA0, 0x85, 0x01,  // LDA $A000; STA $01
      0xA9, 0x83, 0x8D, 0x16, 0x51,  // $5116 = $83
      0xAD, 0x00, 0xC0, 0x85, 0x02,  // LDA $C000; STA $02
      0xA9, 0x02, 0x8D, 0x00, 0x51,  // mode 2
      0xA9, 0x87, 0x8D, 0x15, 0x51,  // $5115 = $87
      0xAD, 0x00, 0x80, 0x85, 0x03,  // LDA $8000; STA $03
      0xAD, 0x00, 0xA0, 0x85, 0x04,  // LDA $A000; STA $04
      0xAD, 0x00, 0xC0, 0x85, 0x05,  // LDA $C000; STA $05
      0xA9, 0x01, 0x8D, 0x00, 0x51,  // mode 1
      0xAD, 0x00, 0xC0, 0x85, 0x06,  // LDA $C000; STA $06
      0xA9, 0x00, 0x8D, 0x00, 0x51,  // mode 0
      0xAD, 0x00, 0x80, 0x85, 0x07,  // LDA $8000; STA $07
      0xAD, 0x00, 0xC0, 0x85, 0x08,  // LDA $C000; STA $08
      0xA9, 0x03, 0x8D, 0x00, 0x51,  // mode 3
      0xA9, 0x02, 0x8D, 0x02, 0x51,  // $5102 = 2
      0xA9, 0x01, 0x8D, 0x03, 0x51,  // $5103 = 1
      0xA9, 0x5A, 0x8D, 0x00, 0x60,  // LDA #$5A; STA $6000
      0xA9, 0x00, 0x8D, 0x14, 0x51,  // $5114 = 0: RAM page 0
      0xAD, 0x00, 0x80, 0x85, 0x09,  // LDA $8000; STA $09
      0xA9, 0x04, 0x8D, 0x14, 0x51,  // $5114 = 4: RAM page 4
      0xAD, 0x00, 0x80, 0x85, 0x0A,  // LDA $8000; STA $0A
      0x4C, 0x7D, 0xE0,              // JMP $E07D
  };
  return programImage(mmc5Header(8, 1, true), 16, program);
}

TEST(Mmc5Machine, AProgramBanksThroughTheWindows) {
  // NESdev wiki, "MMC5", PRG mode; PRG Bankswitching; PRG-RAM configurations; "Open bus
  // behavior", CPU open bus.
  Nes m(NesConfig{.rom = bankingImage()});
  m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0], 1);
  EXPECT_EQ(s.ram[1], 2);
  EXPECT_EQ(s.ram[2], 3);
  EXPECT_EQ(s.ram[3], 6);
  EXPECT_EQ(s.ram[4], 7);
  EXPECT_EQ(s.ram[5], 3);
  EXPECT_EQ(s.ram[6], 14);
  EXPECT_EQ(s.ram[7], 12);
  EXPECT_EQ(s.ram[8], 14);
  EXPECT_EQ(s.ram[9], 0x5A);
  EXPECT_EQ(s.ram[0x0A], 0x80);
  EXPECT_EQ(s.prgRam[0], 0x5A);
}

TEST(Mmc5Machine, AProgramReadsTheChrThroughThePort) {
  // NESdev wiki, "MMC5", CHR Bankswitching: the PPUDATA rule; 8x16 mode enable; PPU Data
  // Substitution Enable; "PPU registers", PPUDATA and the read buffer.
  const Bytes program{
      0x78,                                            // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,                    // the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0xA9, 0x03, 0x8D, 0x00, 0x51, 0x8D, 0x01, 0x51,  // modes 3 and 3
      0x8D, 0x20, 0x51,                                // $5120 = 3
      0xA9, 0x05, 0x8D, 0x28, 0x51,                    // $5128 = 5
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // v = $0000
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x00,  // two reads, the second to $00
      0xA9, 0x20, 0x8D, 0x00, 0x20,                    // $2000 = $20
      0xA9, 0x18, 0x8D, 0x01, 0x20,                    // $2001 = $18
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // v = $0000
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x01,  // to $01
      0xA9, 0x03, 0x8D, 0x20, 0x51,                    // $5120 = 3
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // v = $0000
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x02,  // to $02
      0xA9, 0x00, 0x8D, 0x01, 0x20,                    // $2001 = 0
      0xA9, 0x05, 0x8D, 0x28, 0x51,                    // $5128 = 5
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // v = $0000
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x03,  // to $03
      0x4C, 0x79, 0xE0,                                // JMP $E079
  };
  Nes m(NesConfig{.rom = programImage(mmc5Header(8, 1), 16, program)});
  m.run(4 * kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0], 3);
  EXPECT_EQ(s.ram[1], 5);
  EXPECT_EQ(s.ram[2], 3);
  EXPECT_EQ(s.ram[3], 3);
}

TEST(Mmc5Machine, ASnapshotCarriesTheChipAndAResetLeavesIt) {
  // "Cartridge connector", the pin list: no reset line reaches the board; "MMC5", System
  // reset detection: the console's reset button makes no gap in M2.
  const Bytes image = bankingImage();
  Nes a(NesConfig{.rom = image});
  a.run(kFrame);
  const NesState snapshot = a.state();

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(b.state(), a.state());
  EXPECT_EQ(mmc5Of(b.state().board).prgMode, 3);
  EXPECT_EQ(mmc5Of(b.state().board).prgBanks[1], 4);

  a.reset();
  EXPECT_EQ(mmc5Of(a.state().board), mmc5Of(snapshot.board));

  // MMC3 with 8 KB of CHR ROM and the 8 KB of PRG RAM byte 8 infers: the memories' sizes
  // match, and the board is what differs.
  const Bytes mmc3 =
      authoredImage(inesHeader({.prgUnits = 8, .chrUnits = 1, .mapper = 4}), 8 * kUnit, kChrUnit);
  Nes n(NesConfig{.rom = mmc3});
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

// ---- Mmc5Board: the scanline detector ----

TEST(Mmc5Board, ThreeMatchingNametableReadsAndTheNextDetectAScanline) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ, the prose.
  Rig rig = detectorRig();
  (void)rig.ppuRead(0x2000);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0x2000);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_TRUE(rig.chip().ppuReadSeen);
  (void)rig.ppuRead(0x2000);
  EXPECT_EQ(rig.chip().matchCount, 1);
  (void)rig.ppuRead(0x2000);
  EXPECT_EQ(rig.chip().matchCount, 2);
  EXPECT_FALSE(rig.chip().inFrame);
  (void)rig.ppuRead(0x23C0);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().scanline, 0);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0x23C0);
  EXPECT_EQ(rig.chip().fetchCount, 0);
  EXPECT_FALSE(rig.chip().irqPending);

  reads(rig, 3, 0x2041);
  EXPECT_EQ(rig.chip().matchCount, 2);
  (void)rig.ppuRead(0x0000);
  EXPECT_EQ(rig.chip().scanline, 1);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0x0000);

  reads(rig, 2, 0x2082);
  (void)rig.ppuRead(0x0008);
  reads(rig, 2, 0x2082);
  EXPECT_EQ(rig.chip().matchCount, 1);
  EXPECT_EQ(rig.chip().scanline, 1);
  (void)rig.ppuRead(0x2082);
  EXPECT_EQ(rig.chip().matchCount, 2);
  (void)rig.ppuRead(0x2082);
  EXPECT_EQ(rig.chip().scanline, 2);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0x2082);
  (void)rig.ppuRead(0x2082);
  EXPECT_EQ(rig.chip().matchCount, 1);
  EXPECT_EQ(rig.chip().scanline, 2);

  reads(rig, 3, 0x2FFF);
  (void)rig.ppuRead(0x0010);
  EXPECT_EQ(rig.chip().scanline, 3);
  EXPECT_EQ(rig.chip().fetchCount, 0);
}

TEST(Mmc5Board, TheCounterPendsAtTheTargetAndTheStatusAcknowledges) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ; Scanline IRQ Status, Read and
  // Write; IRQ Scanline Compare Value.
  Rig rig = detectorRig();
  (void)rig.write(0x5203, 3);
  detect(rig);
  EXPECT_EQ(rig.chip().scanline, 0);
  EXPECT_FALSE(rig.chip().irqPending);
  detect(rig);
  detect(rig);
  EXPECT_EQ(rig.chip().scanline, 2);
  EXPECT_FALSE(rig.chip().irqPending);
  detect(rig);
  EXPECT_EQ(rig.chip().scanline, 3);
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_FALSE(neasant::irqAsserted(rig.chip()));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  (void)rig.write(0x5204, 0x80);
  EXPECT_TRUE(neasant::irqAsserted(rig.chip()));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  EXPECT_EQ(rig.read(0x5204), (CpuAnswer{true, 0xC0}));
  EXPECT_FALSE(rig.chip().irqPending);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_TRUE(rig.chip().irqEnabled);
  EXPECT_EQ(rig.chip().scanline, 3);
  detect(rig);
  EXPECT_EQ(rig.chip().scanline, 4);
  EXPECT_FALSE(rig.chip().irqPending);
  (void)rig.write(0x5203, 6);
  detect(rig);
  detect(rig);
  EXPECT_EQ(rig.chip().scanline, 6);
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  (void)rig.write(0x5204, 0);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 6);
  EXPECT_EQ(rig.chip().irqTarget, 6);
  (void)rig.write(0x5204, 0x80);
  EXPECT_TRUE(boardIrqAsserted(rig.board));
}

TEST(Mmc5Board, TheFirstDetectionAcknowledgesAndATargetOfZeroNeverPends) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ: "scanline 0 is detected" in the
  // second list; IRQ Scanline Compare Value: "$00 is a special case".
  Rig rig = detectorRig();
  rig.chip().irqPending = true;
  rig.chip().irqEnabled = true;
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  detect(rig);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().scanline, 0);
  EXPECT_FALSE(rig.chip().irqPending);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  rig.chip().irqPending = true;
  for (int i = 0; i < 5; ++i) detect(rig);
  EXPECT_EQ(rig.chip().scanline, 5);
  EXPECT_TRUE(rig.chip().irqPending);

  Rig fresh = detectorRig();
  for (int i = 0; i < 6; ++i) {
    detect(fresh);
    EXPECT_FALSE(fresh.chip().irqPending) << i;
  }
  EXPECT_EQ(fresh.chip().scanline, 5);
}

TEST(Mmc5Board, ThreeIdleCpuCyclesEndTheFrame) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ: "3 CPU cycles pass without a
  // PPU read", the pseudocode's M2 clause.
  Rig rig = detectorRig();
  detect(rig);
  EXPECT_TRUE(rig.chip().ppuReadSeen);
  cycles(rig, 1);
  EXPECT_EQ(rig.chip().idleCycles, 0);
  EXPECT_FALSE(rig.chip().ppuReadSeen);
  EXPECT_TRUE(rig.chip().inFrame);
  cycles(rig, 1);
  EXPECT_EQ(rig.chip().idleCycles, 1);
  cycles(rig, 1);
  EXPECT_EQ(rig.chip().idleCycles, 2);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_EQ(rig.read(0x5204), (CpuAnswer{true, 0x00}));
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0xFFFF);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_EQ(rig.chip().scanline, 0);
  cycles(rig, 10);
  EXPECT_EQ(rig.chip().idleCycles, 3);

  detect(rig);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().idleCycles, 3);
  cycles(rig, 1);
  EXPECT_EQ(rig.chip().idleCycles, 0);
  cycles(rig, 2);
  EXPECT_EQ(rig.chip().idleCycles, 2);
  (void)rig.ppuRead(0x0000);
  EXPECT_TRUE(rig.chip().ppuReadSeen);
  cycles(rig, 1);
  EXPECT_EQ(rig.chip().idleCycles, 0);
  EXPECT_TRUE(rig.chip().inFrame);
  rig.chip().irqPending = true;
  cycles(rig, 3);
  EXPECT_EQ(rig.chip().idleCycles, 3);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_TRUE(rig.chip().irqPending);
}

TEST(Mmc5Board, TheConsolesOwnAccessesEndTheFrame) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ, the two lists and the
  // pseudocode; PPU Data Substitution Enable.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  for (int i = 0; i < 6; ++i) detect(rig);
  ASSERT_EQ(rig.chip().scanline, 5);
  rig.chip().irqPending = true;
  EXPECT_FALSE(rig.write(0x2001, 0x00));
  EXPECT_FALSE(rig.chip().renderingBits);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0xFFFF);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 5);
  (void)rig.write(0x2001, 0x08);
  EXPECT_TRUE(rig.chip().renderingBits);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_FALSE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 0);

  for (int i = 0; i < 8; ++i) detect(rig);
  ASSERT_EQ(rig.chip().scanline, 7);
  rig.chip().irqPending = true;
  const Mmc5 held = rig.chip();
  (void)rig.write(0x2001, 0x10);
  (void)rig.write(0x2001, 0x1E);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, held.scanline);
  EXPECT_TRUE(rig.read(0xFFFA).first);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_FALSE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 0);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0xFFFF);

  for (int i = 0; i < 3; ++i) detect(rig);
  rig.chip().irqPending = true;
  (void)rig.read(0xFFFB);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_FALSE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 0);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0xFFFF);

  for (int i = 0; i < 3; ++i) detect(rig);
  rig.chip().irqPending = true;
  for (const std::uint16_t address : std::initializer_list<std::uint16_t>{0xFFF9, 0xFFFC, 0xFFFE}) {
    (void)rig.read(address);
  }
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 2);
  // A pattern read before each pair keeps the idle count from ending the frame.
  (void)rig.ppuRead(0x0000);
  (void)rig.write(0x2009, 0);
  (void)rig.write(0x2008, 0);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 2);
  EXPECT_TRUE(rig.chip().renderingBits);
  (void)rig.ppuRead(0x0000);
  (void)rig.write(0x4014, 2);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_TRUE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().scanline, 2);
}

TEST(Mmc5Board, The241stDetectionEndsTheFrame) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ: "the 241st scanline is
  // detected".
  Rig rig = detectorRig();
  for (int i = 0; i < 240; ++i) detect(rig);
  EXPECT_EQ(rig.chip().scanline, 239);
  EXPECT_TRUE(rig.chip().inFrame);
  rig.chip().irqPending = true;
  detect(rig);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().scanline, 0);
  EXPECT_FALSE(rig.chip().irqPending);
  EXPECT_EQ(rig.chip().lastPpuAddress, 0xFFFF);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_EQ(rig.chip().fetchCount, 0);
  detect(rig);
  EXPECT_TRUE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().scanline, 0);
}

TEST(Mmc5Board, OnlyNametableReadsCount) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ: "PPU reads", "/RD falling edge".
  Rig rig = detectorRig();
  reads(rig, 4, 0x0000);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().matchCount, 0);
  reads(rig, 4, 0x3000);
  EXPECT_FALSE(rig.chip().inFrame);
  reads(rig, 4, 0x3F00);
  EXPECT_FALSE(rig.chip().inFrame);
  for (int i = 0; i < 3; ++i) (void)presentPpu(rig.board, rig.c, 0x2000);
  (void)rig.ppuRead(0x2000);
  EXPECT_EQ(rig.chip().matchCount, 0);
  EXPECT_FALSE(rig.chip().inFrame);
  // Writes neither count nor break the run: the read after them is the run's second.
  for (int i = 0; i < 3; ++i) (void)rig.ppuWrite(0x2000, 0);
  (void)rig.ppuRead(0x2000);
  EXPECT_EQ(rig.chip().matchCount, 1);
  EXPECT_FALSE(rig.chip().inFrame);
  (void)rig.ppuRead(0x0000);
  reads(rig, 3, 0x2000);
  (void)rig.ppuWrite(0x2000, 0);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_EQ(rig.chip().matchCount, 2);
  (void)rig.ppuRead(0x0000);
  EXPECT_TRUE(rig.chip().inFrame);
  cycles(rig, 2);
  (void)presentPpu(rig.board, rig.c, 0x2000);
  cycles(rig, 3);
  EXPECT_FALSE(rig.chip().inFrame);
}

TEST(Mmc5Board, TheFetchCountTellsTheSpritesReadsInAFrame) {
  // NESdev wiki, "MMC5", CHR Bankswitching: the sprite fetches told by the count since the
  // detection.
  Rig rig(markedImage(mmc5Header(8, 4), 16, 32));
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5120, 1);
  (void)rig.write(0x5128, 2);
  (void)rig.write(0x2000, 0x20);
  (void)rig.write(0x2001, 0x18);
  EXPECT_EQ(rig.chr(0x0000), 2);
  detect(rig);
  EXPECT_EQ(rig.chip().fetchCount, 0);
  EXPECT_EQ(rig.chr(0x0000), 2);
  EXPECT_EQ(rig.chip().fetchCount, 1);
  reads(rig, 124, 0x0010);
  EXPECT_EQ(rig.chip().fetchCount, 125);
  EXPECT_EQ(rig.chr(0x0000), 2);
  EXPECT_EQ(rig.chip().fetchCount, 126);
  EXPECT_EQ(rig.chr(0x0000), 1);
  reads(rig, 30, 0x0010);
  EXPECT_EQ(rig.chip().fetchCount, 157);
  EXPECT_EQ(rig.chr(0x0000), 1);
  EXPECT_EQ(rig.chr(0x0000), 2);
  reads(rig, 8, 0x0010);
  EXPECT_EQ(rig.chip().fetchCount, 167);
  cycles(rig, 4);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_EQ(rig.chr(0x0000), 2);
  (void)rig.write(0x5120, 1);
  EXPECT_EQ(rig.chr(0x0000), 1);
  detect(rig);
  EXPECT_EQ(rig.chr(0x0000), 2);
  reads(rig, 125, 0x0010);
  EXPECT_EQ(rig.chip().fetchCount, 126);
  EXPECT_EQ(rig.chr(0x0000), 1);
  (void)rig.write(0x2000, 0x00);
  detect(rig);
  EXPECT_EQ(rig.chip().fetchCount, 0);
  EXPECT_EQ(rig.chr(0x0000), 1);
  reads(rig, 300, 0x0010);
  EXPECT_EQ(rig.chip().fetchCount, 255);
}

// ---- Mmc5Machine: the detector on the chip's lines ----

TEST(Mmc5Machine, TheDetectorFollowsTheChipsLines) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ; "PPU rendering", Line-by-line
  // timing: the nametable reads on dots 338 and 340 and dot 2, the attribute read on dot 4.
  const Bytes program{
      0x78,                          // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,  // the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0xA9, 0x08, 0x8D, 0x01, 0x20,  // the background on
      0x4C, 0x15, 0xE0,              // JMP $E015
  };
  Nes m(NesConfig{.rom = programImage(mmc5Header(8, 1), 16, program)});
  m.run(2 * kFrame);
  const auto chip = [&]() -> const Mmc5& { return mmc5Of(m.state().board); };
  // Frame 1 is odd with rendering on from its vertical blank, so its pre-render line skips a
  // dot and two frames leave the PPU on dot 3 of scanline 0: the reads of dots 338 and 340,
  // the latter made on dot 0, and dot 2 have all been made at $2002, v's coarse X standing at
  // 2 after the two tiles fetched at the line's end.
  EXPECT_EQ(m.state().ppu.scanline, 0);
  EXPECT_EQ(m.state().ppu.dot, 3);
  EXPECT_EQ(chip().matchCount, 2);
  EXPECT_FALSE(chip().inFrame);
  EXPECT_EQ(chip().lastPpuAddress, 0x2002);
  // Dot 4's attribute read detects the scanline and dot 6 reads tile 0's low pattern byte.
  (void)m.step();
  EXPECT_EQ(m.state().ppu.dot, 6);
  EXPECT_TRUE(chip().inFrame);
  EXPECT_EQ(chip().scanline, 0);
  EXPECT_EQ(chip().matchCount, 0);
  EXPECT_EQ(chip().lastPpuAddress, 0x0000);
  EXPECT_EQ(chip().fetchCount, 1);
  EXPECT_EQ(runToDot(m, 0, 257), 258);
  EXPECT_EQ(chip().fetchCount, 127);
  EXPECT_EQ(runToDot(m, 0, 320), 321);
  EXPECT_EQ(chip().fetchCount, 158);
  EXPECT_EQ(runToDot(m, 0, 338), 339);
  EXPECT_EQ(chip().fetchCount, 167);
  EXPECT_EQ(runToDot(m, 1, 0), 1);
  EXPECT_EQ(chip().fetchCount, 168);
  EXPECT_EQ(chip().matchCount, 1);
  EXPECT_EQ(chip().scanline, 0);
  EXPECT_EQ(runToDot(m, 1, 3), 4);
  EXPECT_EQ(chip().scanline, 1);
  EXPECT_EQ(chip().matchCount, 0);
  EXPECT_EQ(chip().fetchCount, 0);
  EXPECT_EQ(chip().lastPpuAddress, 0x23C0);
  EXPECT_EQ(runToDot(m, 1, 6), 7);
  EXPECT_EQ(chip().scanline, 1);
  EXPECT_EQ(chip().fetchCount, 1);

  const std::uint16_t d = runToDot(m, 100, 10);
  EXPECT_EQ(chip().scanline, 100);
  EXPECT_TRUE(chip().inFrame);
  EXPECT_EQ(chip().fetchCount, (d - 4) / 2);
  (void)runToDot(m, 239, 10);
  EXPECT_EQ(chip().scanline, 239);
  (void)runToDot(m, 240, 20);
  EXPECT_FALSE(chip().inFrame);
  EXPECT_EQ(chip().lastPpuAddress, 0xFFFF);
  EXPECT_EQ(chip().matchCount, 0);
  EXPECT_EQ(chip().idleCycles, 3);
  EXPECT_EQ(chip().scanline, 239);
  EXPECT_FALSE(chip().irqPending);
  // The pre-render line reads from dot 2: before it the count stands at 3, and the cycles
  // after its first read find a read since the one before and reset it; no run of its reads
  // detects a scanline.
  (void)runToDot(m, 261, 0);
  EXPECT_EQ(chip().idleCycles, 3);
  (void)runToDot(m, 261, 300);
  EXPECT_FALSE(chip().inFrame);
  EXPECT_EQ(chip().idleCycles, 0);
  (void)runToDot(m, 0, 10);
  EXPECT_TRUE(chip().inFrame);
  EXPECT_EQ(chip().scanline, 0);
}

TEST(Mmc5Machine, TheScanlineInterruptReachesTheCpu) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ: "at PPU cycle 4"; Scanline IRQ
  // Status; "CPU interrupts", Detailed interrupt behavior.
  const Bytes program{
      0x78,                          // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,  // the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0xA9, 0x08, 0x8D, 0x01, 0x20,  // the background on
      0xA9, 0x64, 0x8D, 0x03, 0x52,  // $5203 = 100
      0xA9, 0x80, 0x8D, 0x04, 0x52,  // $5204 = $80: the IRQ enabled
      0x58,                          // CLI
      0x4C, 0x20, 0xE0,              // JMP $E020
  };
  const Bytes handler{0xE6, 0x10, 0xAD, 0x04, 0x52, 0x85, 0x11, 0x40};  // INC; LDA $5204; STA; RTI
  Nes m(NesConfig{.rom = programImage(mmc5Header(8, 1), 16, program, 0xE000, 0xE100, handler)});
  VectorReads vectors;
  vectors.machine = &m;
  m.setObserver(&vectors);
  m.run(3 * kFrame);
  const int c = m.state().ram[0x10];
  EXPECT_GE(c, 1);
  m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], c + 1);
  m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], c + 2);
  EXPECT_EQ(m.state().ram[0x11], 0xC0);
  const Mmc5& chip = mmc5Of(m.state().board);
  EXPECT_TRUE(chip.irqEnabled);
  EXPECT_FALSE(chip.irqPending);
  EXPECT_FALSE(boardIrqAsserted(m.state().board));
  EXPECT_EQ(vectors.seen.size(), static_cast<std::size_t>(c + 2));
  for (const auto& [scanline, dot] : vectors.seen) {
    EXPECT_EQ(scanline, 100);
    EXPECT_GE(dot, 18);
    EXPECT_LE(dot, 30);
  }
  if (!vectors.seen.empty()) {
    std::cout << "[ measured ] the IRQ vector's low byte is read on dot " << vectors.seen.back().second
              << " of scanline " << vectors.seen.back().first << "\n";
  }
}

TEST(Mmc5Machine, TheVectorFetchEndsTheFrame) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ: "the V-blank NMI occurs, i.e.
  // CPU reads the interrupt vector from addresses $FFFA and $FFFB"; "NMI", Operation.
  const Bytes program{
      0x78,                          // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,  // the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0xA9, 0x08, 0x8D, 0x01, 0x20,  // the background on
      0xA9, 0xEF, 0x8D, 0x03, 0x52,  // $5203 = 239
      0xA9, 0x80, 0x8D, 0x00, 0x20,  // $2000 = $80: the NMI on
      0x4C, 0x1F, 0xE0,              // JMP $E01F
  };
  const Bytes nmi{0xE6, 0x12, 0x40};  // INC $12; RTI
  Nes m(NesConfig{.rom = programImage(mmc5Header(8, 1), 16, program, 0xE100, 0xE000, nmi)});
  m.run(2 * kFrame);
  const auto chip = [&]() -> const Mmc5& { return mmc5Of(m.state().board); };
  (void)runToDot(m, 239, 100);
  EXPECT_TRUE(chip().irqPending);
  EXPECT_TRUE(chip().inFrame);
  EXPECT_EQ(chip().scanline, 239);
  EXPECT_FALSE(boardIrqAsserted(m.state().board));
  (void)runToDot(m, 240, 30);
  EXPECT_FALSE(chip().inFrame);
  EXPECT_TRUE(chip().irqPending);
  EXPECT_EQ(chip().lastPpuAddress, 0xFFFF);
  const int n = m.state().ram[0x12];
  (void)runToDot(m, 241, 60);
  EXPECT_EQ(m.state().ram[0x12], n + 1);
  EXPECT_FALSE(chip().irqPending);
  EXPECT_EQ(chip().scanline, 0);
  EXPECT_FALSE(chip().inFrame);
}

TEST(Mmc5Machine, EightBySixteenSpritesDrawFromTheirOwnBanks) {
  // NESdev wiki, "MMC5", CHR Bankswitching; "PPU OAM", Byte 0; "PPU rendering", Cycles
  // 257-320; "PPU sprite priority".
  const Bytes program{
      0x78,                                            // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,                    // the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
      0xA9, 0x03, 0x8D, 0x00, 0x51, 0x8D, 0x01, 0x51,  // modes 3 and 3: 1 KB banks
      0xA9, 0x09, 0x8D, 0x20, 0x51,                    // $5120 = 9
      0xA9, 0x05, 0x8D, 0x28, 0x51,                    // $5128 = 5
      0xA9, 0x3F, 0x8D, 0x06, 0x20, 0xA9, 0x01, 0x8D, 0x06, 0x20,  // v = $3F01
      0xA9, 0x16, 0x8D, 0x07, 0x20,                                // $16
      0xA9, 0x3F, 0x8D, 0x06, 0x20, 0xA9, 0x11, 0x8D, 0x06, 0x20,  // v = $3F11
      0xA9, 0x2A, 0x8D, 0x07, 0x20,                                // $2A
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,              // v = $0000
      0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x00,              // two reads, to $00
      0xA9, 0x00, 0x8D, 0x03, 0x20,                                // OAMADDR = 0
      0xA2, 0x00, 0xA9, 0xF0, 0x8D, 0x04, 0x20, 0xE8, 0xD0, 0xFA,  // OAM filled with $F0
      0xA9, 0x00, 0x8D, 0x03, 0x20,                                // OAMADDR = 0
      0xA9, 0x1F, 0x8D, 0x04, 0x20,                                // Y $1F
      0xA9, 0x00, 0x8D, 0x04, 0x20, 0x8D, 0x04, 0x20,              // tile 0, attributes 0
      0xA9, 0x40, 0x8D, 0x04, 0x20,                                // X $40
      0xA9, 0x20, 0x8D, 0x00, 0x20,                                // $2000 = $20: 8x16
      0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,              // v = $0000
      0xA9, 0x1E, 0x8D, 0x01, 0x20,                                // $2001 = $1E
      0x4C, 0x88, 0xE0,                                            // JMP $E088
  };
  Nes m(NesConfig{.rom = programImage(mmc5Header(8, 2), 16, program)});
  PictureKeeper pictures;
  m.setFrameObserver(&pictures);
  m.run(4 * kFrame);
  // 8x8 sprites and both rendering bits clear when the data port reads: the sprites' set.
  EXPECT_EQ(m.state().ram[0], 9);
  ASSERT_EQ(pictures.dots.size(), std::size_t{kPictureWidth} * 240);
  const auto at = [&](unsigned x, unsigned y) { return pictures.dots[y * kPictureWidth + x]; };
  for (const unsigned y : {0u, 8u, 40u}) {
    EXPECT_EQ(dotEntry(at(5, y)), 0x16) << y;
    EXPECT_EQ(dotEntry(at(7, y)), 0x16) << y;
    for (const unsigned x : {0u, 4u, 6u}) EXPECT_EQ(dotEntry(at(x, y)), 0x00) << x << " " << y;
  }
  for (unsigned x = 0; x < kPictureWidth; ++x) EXPECT_EQ(dotEntry(at(x, 1)), 0x00) << x;
  EXPECT_EQ(dotEntry(at(68, 32)), 0x2A);
  EXPECT_EQ(dotEntry(at(69, 32)), 0x16);
  EXPECT_EQ(dotEntry(at(71, 32)), 0x2A);
  EXPECT_EQ(dotEntry(at(66, 32)), 0x00);
  EXPECT_EQ(dotEntry(at(68, 33)), 0x00);
  for (unsigned y = 0; y < 100; ++y) {
    for (unsigned x = 0; x < kPictureWidth; ++x) EXPECT_EQ(dotEmphasis(at(x, y)), 0);
  }
}

// ---- Mmc5Programs ----

TEST(Mmc5Programs, BankTestDrivenThroughThePad) {
  // mmc5test_v2/mmc5test.asm: VRAMData, the tasks, BankOrderData, PaletteData and the
  // charset; mmc5test.chr's bank marks; NESdev wiki, "MMC5": CHR Bankswitching, Nametable
  // mapping, Fill-mode tile and color, Internal extended RAM mode.
  std::optional<Bytes> image;
  loadOrSkip("mmc5test_v2/mmc5test.nes", image);
  if (!image) return;
  const Cartridge c = makeCartridge(*image);
  EXPECT_EQ(c.header.format, neasant::HeaderFormat::Ines);
  EXPECT_EQ(c.mapper, 5);
  EXPECT_EQ(c.submapper, 0);
  EXPECT_EQ(c.prgRom.size(), 32768u);
  EXPECT_EQ(c.chrRom.size(), 16384u);
  EXPECT_EQ(c.mirroring, Mirroring::Horizontal);
  EXPECT_FALSE(c.battery);
  EXPECT_EQ(c.prgRamBytes, 0u);
  EXPECT_TRUE(std::holds_alternative<Mmc5>(boardFor(c)));

  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::One, Joypad{});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper pictures;
  m.setFrameObserver(&pictures);
  const auto hold = [&](const Joypad& pad, int frames) {
    m.setJoypad(JoypadPort::One, pad);
    for (int i = 0; i < frames; ++i) m.run(kFrame);
  };
  const auto idle = [&](int frames) { hold(Joypad{}, frames); };
  const auto press = [&](Joypad pad) {
    hold(pad, 1);
    idle(3);
  };
  const auto chip = [&]() -> const Mmc5& { return mmc5Of(m.state().board); };
  const auto rows = [&]() { return bankTestRows(m.state()); };
  const auto dataLine = [&]() { return rows()[18]; };
  const auto data = [](const std::string& digits) { return screenRow(9, "DATA: " + digits); };
  const auto order = [](const std::string& digits) {
    return screenRow(2, "BANK SET ORDER: " + digits);
  };
  const auto banks = [&](std::array<std::uint16_t, 12> expected) {
    EXPECT_EQ(chip().chrBanks, expected);
  };

  idle(12);
  EXPECT_EQ(chip().prgMode, 3);
  EXPECT_EQ(chip().chrMode, 3);
  EXPECT_EQ(chip().fillTile, 0x25);
  EXPECT_EQ(chip().fillColor, 3);
  EXPECT_EQ(chip().nametableMap, 0);
  EXPECT_EQ(chip().exramMode, 0);
  banks({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11});
  EXPECT_TRUE(chip().chrBackgroundSetLast);
  EXPECT_TRUE(chip().sprites8x16);
  EXPECT_TRUE(chip().renderingBits);
  EXPECT_FALSE(chip().irqEnabled);
  EXPECT_FALSE(chip().irqPending);
  const std::array<std::uint8_t, 4> diagonal{0x03, 0x43, 0x83, 0xC3};
  for (std::size_t r = 0; r < 32; ++r) {
    for (std::size_t col = 0; col < 32; ++col) {
      EXPECT_EQ(chip().exram[r * 32 + col], diagonal[(col - r) & 3]) << r << " " << col;
    }
  }
  EXPECT_EQ(m.state().ppu.ctrl, 0xB0);
  EXPECT_EQ(m.state().ppu.mask, 0x1E);
  const std::array<std::uint8_t, 16> background{0, 0x20, 0x0F, 0, 0, 0x22, 0x0F, 0,
                                                0, 0x2A, 0x0F, 0, 0, 0x26, 0x0F, 0};
  for (std::size_t i = 0; i < background.size(); ++i) {
    EXPECT_EQ(m.state().ppu.palette[i], background[i]) << i;
  }
  const std::array<std::uint8_t, 4> sprites{0x33, 0x36, 0x39, 0x3C};
  for (std::size_t p = 0; p < 4; ++p) {
    EXPECT_EQ(m.state().ppu.palette[17 + 4 * p], sprites[p]) << p;
    EXPECT_EQ(m.state().ppu.palette[18 + 4 * p], 0x0F) << p;
    EXPECT_EQ(m.state().ppu.palette[19 + 4 * p], 0) << p;
  }

  std::array<std::string, 30> screen{};
  screen[4] = screenRow(7, "MMC5 CHR BANK TEST");
  screen[6] = screenRow(7, "REGISTER SETTINGS:");
  screen[8] = screenRow(4, "OBJ PATTERN TABLE:  0000");
  screen[9] = screenRow(4, "BG PATTERN TABLE:   1000");
  screen[11] = screenRow(18, "0123456789AB");
  screen[12] = order("0123456789AB");
  screen[14] = screenRow(7, "CURRENT CHR BANKS:");
  screen[16] = screenRow(9, "OBJ:");
  screen[17] = screenRow(9, "BG:       ####");
  screen[18] = data("89AB89AB");
  screen[20] = screenRow(12, "CONTROLS:");
  screen[22] = screenRow(3, "A:       OBJ PATTERN TABLE");
  screen[23] = screenRow(3, "B:       BG PATTERN TABLE");
  screen[24] = screenRow(3, "START:   CHANGE OBJ SIZE");
  screen[25] = screenRow(3, "SELECT:  TOGGLE EXRAM");
  screen[26] = screenRow(3, "PAD U:   TOGGLE FILL MODE");
  screen[27] = screenRow(3, "PAD L R: CHANGE BANK ORDER");
  EXPECT_EQ(rows(), screen);
  const std::array<std::uint8_t, 4> testTiles{0x25, 0x65, 0xA5, 0xE5};
  for (std::size_t i = 0; i < testTiles.size(); ++i) {
    EXPECT_EQ(m.state().ppu.ciram[0x233 + i], testTiles[i]) << i;
  }
  // The run of 67 spaces ends at $23BF and the 64 attribute bytes fill $23C0-$23FF.
  std::array<std::uint8_t, 64> attributes{};
  attributes[22] = 0x05;
  attributes[28] = 0x04;
  attributes[29] = 0x05;
  attributes[30] = 0x05;
  attributes[31] = 0x01;
  attributes[35] = 0x80;
  attributes[36] = 0xA8;
  attributes[37] = 0xAA;
  attributes[40] = 0xC0;
  attributes[41] = 0x30;
  attributes[48] = 0xCC;
  attributes[49] = 0xFF;
  attributes[50] = 0xF3;
  for (std::size_t i = 0; i < attributes.size(); ++i) {
    EXPECT_EQ(m.state().ppu.ciram[0x3C0 + i], attributes[i]) << i;
  }

  const Joypad start{.start = true};
  const Joypad a{.a = true};
  const Joypad b{.b = true};
  const Joypad right{.right = true};
  const Joypad left{.left = true};
  const Joypad up{.up = true};
  const Joypad select{.select = true};

  press(start);
  EXPECT_FALSE(chip().sprites8x16);
  EXPECT_EQ(m.state().ppu.ctrl, 0x90);
  EXPECT_EQ(dataLine(), data("01234567"));
  press(a);
  EXPECT_EQ(m.state().ppu.ctrl, 0x98);
  EXPECT_EQ(rows()[8], screenRow(4, "OBJ PATTERN TABLE:  1000"));
  press(b);
  EXPECT_EQ(m.state().ppu.ctrl, 0x88);
  EXPECT_EQ(rows()[9], screenRow(4, "BG PATTERN TABLE:   0000"));
  press(right);
  EXPECT_EQ(rows()[12], order("89AB01234567"));
  banks({4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3});
  EXPECT_FALSE(chip().chrBackgroundSetLast);
  EXPECT_EQ(dataLine(), data("456789AB"));
  press(start);
  EXPECT_TRUE(chip().sprites8x16);
  EXPECT_EQ(m.state().ppu.ctrl, 0xA8);
  EXPECT_EQ(dataLine(), data("456789AB"));
  press(right);
  EXPECT_EQ(rows()[12], order("804915A2637B"));
  banks({1, 4, 7, 9, 2, 5, 8, 10, 0, 3, 6, 11});
  EXPECT_TRUE(chip().chrBackgroundSetLast);
  EXPECT_EQ(dataLine(), data("036B036B"));
  press(right);
  EXPECT_EQ(rows()[12], order("04815926AB37"));
  banks({0, 3, 6, 10, 1, 4, 7, 11, 2, 5, 8, 9});
  EXPECT_FALSE(chip().chrBackgroundSetLast);
  EXPECT_EQ(dataLine(), data("036A147B"));
  press(right);
  EXPECT_EQ(rows()[12], order("0123456789AB"));
  banks({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11});
  EXPECT_TRUE(chip().chrBackgroundSetLast);
  EXPECT_EQ(dataLine(), data("89AB89AB"));
  press(left);
  EXPECT_EQ(rows()[12], order("04815926AB37"));
  EXPECT_EQ(dataLine(), data("036A147B"));
  press(left);
  EXPECT_EQ(rows()[12], order("804915A2637B"));
  EXPECT_EQ(dataLine(), data("036B036B"));
  press(left);
  EXPECT_EQ(rows()[12], order("89AB01234567"));
  EXPECT_EQ(dataLine(), data("456789AB"));
  press(left);
  EXPECT_EQ(rows()[12], order("0123456789AB"));
  EXPECT_EQ(dataLine(), data("89AB89AB"));
  press(start);
  EXPECT_FALSE(chip().sprites8x16);
  EXPECT_EQ(m.state().ppu.ctrl, 0x88);
  EXPECT_EQ(dataLine(), data("01234567"));

  const std::array<std::string, 30> beforeFill = rows();
  press(up);
  EXPECT_EQ(chip().nametableMap, 0xFF);
  EXPECT_EQ(rows(), beforeFill);
  ASSERT_EQ(pictures.dots.size(), std::size_t{kPictureWidth} * 240);
  const std::array<std::uint8_t, 4> fillPalette{m.state().ppu.palette[0],
                                                m.state().ppu.palette[13],
                                                m.state().ppu.palette[14],
                                                m.state().ppu.palette[15]};
  EXPECT_EQ(fillPalette, (std::array<std::uint8_t, 4>{0, 0x26, 0x0F, 0}));
  int wrong = 0;
  for (unsigned y = 0; y < 100; ++y) {
    const std::uint8_t low = c.chrRom[0x250 + (y & 7)];
    const std::uint8_t high = c.chrRom[0x258 + (y & 7)];
    for (unsigned x = 0; x < kPictureWidth; ++x) {
      const unsigned bit = 7 - (x & 7);
      const unsigned colour = ((low >> bit) & 1u) | ((high >> bit) & 1u) << 1;
      const std::uint16_t dot = pictures.dots[y * kPictureWidth + x];
      if (dotEntry(dot) != fillPalette[colour] || dotEmphasis(dot) != 0) ++wrong;
    }
  }
  EXPECT_EQ(wrong, 0);
  press(up);
  EXPECT_EQ(chip().nametableMap, 0);
  press(select);
  EXPECT_EQ(chip().exramMode, 1);
  for (std::size_t p = 0; p < 4; ++p) {
    EXPECT_EQ(m.state().ppu.palette[1 + 4 * p], sprites[p]) << p;
    EXPECT_EQ(m.state().ppu.palette[17 + 4 * p], sprites[p]) << p;
  }
  press(select);
  EXPECT_EQ(chip().exramMode, 0);
  const std::array<std::uint8_t, 4> plain{0x20, 0x22, 0x2A, 0x26};
  for (std::size_t p = 0; p < 4; ++p) {
    EXPECT_EQ(m.state().ppu.palette[1 + 4 * p], plain[p]) << p;
    EXPECT_EQ(m.state().ppu.palette[17 + 4 * p], sprites[p]) << p;
  }
  EXPECT_FALSE(chip().irqEnabled);
  EXPECT_EQ(chip().prgMode, 3);
}

// A bus observer counting the opcode fetches at $5C00 and every read of $5C00-$5FFF.
struct ExramReads final : BusObserver {
  int entries = 0;
  int reads = 0;
  void access(const BusAccess& access) override {
    if (access.write || access.address < 0x5C00 || access.address > 0x5FFF) return;
    ++reads;
    if (access.kind == CycleKind::OpcodeFetch && access.address == 0x5C00) ++entries;
  }
};

TEST(Mmc5Programs, ExramRunsTheRasterCodeFromTheChipsRam) {
  // exram/mmc5exram.asm: the reset code, the NMI, the raster routine and the raster loop;
  // NESdev wiki, "MMC5", Internal extended RAM mode: mode 2 "Read/Write" on the CPU side;
  // "PPU registers", PPUMASK and PPUCTRL; "PPU scrolling", At dot 257.
  std::optional<Bytes> image;
  loadOrSkip("exram/mmc5exram.nes", image);
  if (!image) return;
  const Cartridge c = makeCartridge(*image);
  EXPECT_EQ(c.header.format, neasant::HeaderFormat::Ines);
  EXPECT_EQ(c.mapper, 5);
  EXPECT_EQ(c.prgRom.size(), 16384u);
  EXPECT_EQ(c.chrRom.size(), 8192u);
  EXPECT_EQ(c.mirroring, Mirroring::Vertical);
  EXPECT_FALSE(c.battery);
  EXPECT_EQ(c.prgRamBytes, 0u);
  EXPECT_TRUE(std::holds_alternative<Mmc5>(boardFor(c)));
  const std::array<std::uint8_t, 6> colours{0x14, 0x10, 0x18, 0x08, 0x0C, 0x04};
  for (std::size_t x = 0; x < colours.size(); ++x) EXPECT_EQ(c.prgRom[0x2447 + x], colours[x]);
  EXPECT_EQ(c.prgRom[0x244D], 0x5F);

  Nes m(NesConfig{.rom = *image});
  PictureKeeper pictures;
  m.setFrameObserver(&pictures);
  ExramReads exram;
  m.setObserver(&exram);
  for (int i = 0; i < 60; ++i) m.run(kFrame);
  EXPECT_EQ(m.state().ppu.scanline, 0);
  // The NMI's OAM transfer and raster routine outlast the vertical blank: step on until the
  // main loop has cleared the frame flag the NMI set, which it does once the NMI returns.
  for (int i = 0; i < 20000 && m.state().ram[2] != 0; ++i) (void)m.step();
  ASSERT_EQ(m.state().ram[2], 0);
  const NesState& s = m.state();
  const Mmc5& chip = mmc5Of(s.board);
  EXPECT_EQ(chip.prgMode, 3);
  EXPECT_EQ(chip.chrMode, 0);
  EXPECT_EQ(chip.exramMode, 2);
  EXPECT_EQ(chip.nametableMap, 0x44);
  EXPECT_EQ(chip.chrBanks[7], 0);
  EXPECT_EQ(chip.chrBanks[11], 0);
  EXPECT_TRUE(chip.chrBackgroundSetLast);
  EXPECT_FALSE(chip.sprites8x16);
  EXPECT_TRUE(chip.renderingBits);
  EXPECT_FALSE(chip.irqEnabled);
  EXPECT_EQ(boardMirroring(s.board, c), Mirroring::Vertical);
  for (std::size_t i = 0; i < chip.exram.size(); ++i) {
    EXPECT_EQ(chip.exram[i], i < 0x47 ? c.prgRom[0x2400 + i] : 0) << i;
  }
  EXPECT_GE(exram.entries, 40);
  EXPECT_LE(exram.entries, 60);
  EXPECT_GT(exram.reads, 2000);

  const std::uint8_t k = s.ram[4];
  for (unsigned x = 1; x < 6; ++x) {
    EXPECT_EQ(s.ram[4 + x], static_cast<std::uint8_t>(16 * x + k)) << x;
  }
  // The table the raster routine writes for the bar bytes standing at 16x + j - 1.
  const auto table = [&](unsigned j) {
    std::vector<std::uint8_t> t(200, 0);
    for (int x = 5; x >= 0; --x) {
      const auto ux = static_cast<unsigned>(x);
      const std::size_t p = c.prgRom[0x244D + ((16 * ux + j - 1) & 0xFFu)];
      const auto col = c.prgRom[0x2447 + ux];
      t[p] = static_cast<std::uint8_t>(col | 0x80);
      t[p + 4] = static_cast<std::uint8_t>(col | 0x80);
      t[p + 1] = static_cast<std::uint8_t>(col | 0xC0);
      t[p + 3] = static_cast<std::uint8_t>(col | 0xC0);
      t[p + 2] = static_cast<std::uint8_t>(col | 0xE0);
    }
    return t;
  };
  const std::vector<std::uint8_t> now = table(k);
  for (std::size_t i = 0; i <= 0xC1; ++i) EXPECT_EQ(s.ram[0x0A + i], now[i]) << i;

  ASSERT_EQ(pictures.dots.size(), std::size_t{kPictureWidth} * 240);
  const std::vector<std::uint8_t> drawn = table(static_cast<std::uint8_t>(k - 1));
  const auto at = [&](unsigned x, unsigned y) { return pictures.dots[y * kPictureWidth + x]; };
  for (unsigned line = 0; line < 191; ++line) {
    const std::uint8_t entry = drawn[line + 2];
    const unsigned emphasis = entry == 0 ? 0u : (entry & 0x1Fu) >> 2;
    EXPECT_EQ(dotEmphasis(at(128, 24 + line)), emphasis) << line;
    if ((entry & 0xE0) == 0xE0) {
      for (unsigned x = 0; x < kPictureWidth; ++x) {
        EXPECT_EQ(dotEntry(at(x, 24 + line)), 0x30) << line << " " << x;
        EXPECT_EQ(dotEmphasis(at(x, 24 + line)), emphasis) << line << " " << x;
      }
    }
  }
  for (unsigned y = 0; y < 24; ++y) EXPECT_EQ(dotEmphasis(at(128, y)), 0) << y;
  for (unsigned y = 215; y < 240; ++y) EXPECT_EQ(dotEmphasis(at(128, y)), 0) << y;
}

TEST(Mmc5Programs, TheFirstBankTestHasNoSourceAndSkips) {
  std::optional<Bytes> image;
  loadOrSkip("mmc5test/mmc5test.nes", image);
  if (!image) return;
  const Cartridge c = makeCartridge(*image);
  EXPECT_EQ(c.header.format, neasant::HeaderFormat::Ines);
  EXPECT_EQ(c.mapper, 5);
  EXPECT_EQ(c.prgRom.size(), 16384u);
  EXPECT_EQ(c.chrRom.size(), 8192u);
  EXPECT_EQ(c.mirroring, Mirroring::Horizontal);
  EXPECT_FALSE(c.battery);
  EXPECT_TRUE(std::holds_alternative<Mmc5>(boardFor(c)));
  GTEST_SKIP() << "mmc5test/mmc5test.nes has no source and no readme; nothing is derivable for it";
}

}  // namespace
