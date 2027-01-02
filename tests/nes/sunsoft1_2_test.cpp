#include "neasant/mappers/sunsoft1.h"
#include "neasant/mappers/sunsoft2.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// Sunsoft-1 and Sunsoft-2 on the pins and on the machine: the Sunsoft-1's register at $6000-$7FFF
// selecting a 4 KB CHR bank for each pattern-table window, the upper window's from banks 4 to 7;
// the Sunsoft-2's register loaded through the bus conflict, its PRG bank under the fixed last on
// both boards, and on the Sunsoft-3 board its CHR ROM bank and the screen its bit 3 selects, on
// the Sunsoft-3R board its line 0 enabling the CHR RAM, the RAM disabled answering nothing. Each
// case names the NESdev wiki page and section it is read from: "INES Mapper 184", "INES Mapper
// 089", "INES Mapper 093", "NES 2.0 submappers", "Mirroring", "Bus conflict", "Cartridge
// connector", "iNES", "NES 2.0", "PPU registers" and "PPU power up state".

namespace {

using neasant::audioLevel;
using neasant::Board;
using neasant::boardAudioLevel;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::Console;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::Sunsoft1;
using neasant::Sunsoft2;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::chrAt;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;
using Lines = std::array<bool, 4>;
using Windows = std::array<std::uint8_t, 8>;

constexpr std::size_t kUnit = 16384;    // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;  // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;  // the marked image's PRG bank
constexpr std::size_t kChrBank = 1024;  // the marked image's CHR bank

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The prefix every refusal of a mapper that is not built opens with.
constexpr std::string_view kNotBuilt = " is not built; the boards built are 0 (NROM)";

// The list of boards built across the two seams the new entries sit in.
constexpr std::string_view kListSeamSunsoft2 =
    "87 (J87), 88 (Namco 108, 128 KB CHR), 89 (Sunsoft-2, Sunsoft-3 board), 92 (JF-17, the bank "
    "at $C000), 93 (Sunsoft-2, Sunsoft-3R board), 95 (NAMCOT-3425)";
constexpr std::string_view kListSeamSunsoft1 =
    "140 (JF-11, JF-14), 152 (Arkanoid II, Gegege no Kitarou 2), 159 (LZ93D50, X24C01), "
    "184 (Sunsoft-1), 206 (Namco 108)";

// An iNES header naming `mapper` with `prgUnits` of 16 KB and `chrUnits` of 8 KB, byte 8 zero:
// the library's shape.
Header boardHeader(std::uint8_t mapper, std::uint8_t prgUnits, std::uint8_t chrUnits,
                   bool vertical = false) {
  return inesHeader(
      {.prgUnits = prgUnits, .chrUnits = chrUnits, .mapper = mapper, .verticalMirroring = vertical});
}

// A NES 2.0 header naming `mapper` with the submapper named and no RAM.
Header boardNes2Header(std::uint16_t mapper, std::uint16_t prgUnits, std::uint16_t chrUnits,
                       std::uint8_t submapper) {
  return nes2Header(
      {.prgSize = prgUnits, .chrSize = chrUnits, .mapper = mapper, .submapper = submapper});
}

// A cartridge under `header` with the PRG and CHR sizes its bytes 4 and 5 declare.
Cartridge cartridgeOf(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Bytes image = authoredImage(header, header[4] * kUnit, header[5] * kChrUnit);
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

std::string refusal(const Header& header, const CartridgeOverrides& overrides = {}) {
  return boardRefusal(cartridgeOf(header, overrides));
}

// The message restore refuses a state with.
std::string restoreRefusal(Nes& machine, const NesState& state) {
  try {
    machine.restore(state);
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return "(accepted)";
}

// An image under `header` with every bank marked: 8 KB PRG bank `b` holds `b` at its offset 0
// and `b` ^ $FF at its offset $1FF0, clear of the vectors; 1 KB CHR bank `k` holds its low byte
// at offset 0, its high byte at offset 1 and its low byte ^ $FF at offset $3FF.
Bytes markedImage(const Header& header, std::size_t prgBanks, std::size_t chrBanks,
                  std::uint16_t entry = 0x8000) {
  Bytes image = authoredImage(header, prgBanks * kPrgBank, chrBanks * kChrBank, entry);
  for (std::size_t b = 0; b < prgBanks; ++b) {
    prgAt(image, b * kPrgBank) = static_cast<std::uint8_t>(b);
    prgAt(image, b * kPrgBank + 0x1FF0) = static_cast<std::uint8_t>(b ^ 0xFF);
  }
  const std::size_t prgBytes = prgBanks * kPrgBank;
  for (std::size_t k = 0; k < chrBanks; ++k) {
    chrAt(image, prgBytes, k * kChrBank) = static_cast<std::uint8_t>(k & 0xFF);
    chrAt(image, prgBytes, k * kChrBank + 1) = static_cast<std::uint8_t>(k >> 8);
    chrAt(image, prgBytes, k * kChrBank + 0x3FF) = static_cast<std::uint8_t>((k & 0xFF) ^ 0xFF);
  }
  return image;
}

// The image with $FF at offset $100 of every 8 KB PRG bank, clear of the markers and the
// vectors, so a write to $8100, $A100, $C100 or $E100 meets $FF on the data lines whatever bank
// is in, and the conflict's AND leaves the written byte whole.
Bytes ffAtOffset100(Bytes image) {
  const std::size_t prgBytes = std::size_t{image[4]} * kUnit;
  for (std::size_t bank = 0; bank < prgBytes / kPrgBank; ++bank) {
    prgAt(image, bank * kPrgBank + 0x100) = 0xFF;
  }
  return image;
}

// A machine image of `prgBanks` 8 KB banks, every bank marked: `program` at $E000, the last
// bank's offset 0, where the reset and NMI vectors point; and `atOffset200` at $E200, the bytes
// a register write there meets on the data lines.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program,
                   const Bytes& atOffset200 = {}) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000);
  const std::size_t last = (prgBanks - 1) * kPrgBank;
  placeProgram(image, last, program);
  if (!atOffset200.empty()) placeProgram(image, last + 0x200, atOffset200);
  return image;
}

const Sunsoft1& sunsoft1Of(const Board& board) {
  return std::get<Sunsoft1>(board);
}
const Sunsoft2& sunsoft2Of(const Board& board) {
  return std::get<Sunsoft2>(board);
}

// A board on a cartridge built from `image`, with the PRG RAM and the CHR RAM the cartridge
// declares. A read on the CPU pins has the data lines holding $5A beforehand, so a read the
// board leaves alone shows it; a read on the PPU pins holds $5A likewise.
struct Rig {
  Cartridge c;
  Board board;
  Bytes prgRam;
  Bytes chrRam;
  explicit Rig(const Bytes& image, const CartridgeOverrides& overrides = {})
      : c(makeCartridge(image, overrides)),
        board(boardFor(c)),
        prgRam(c.prgRamBytes),
        chrRam(c.chrRamBytes) {}
  CpuAnswer read(std::uint16_t address) {
    CpuPins pins{.address = address, .data = 0x5A};
    const bool decoded = boardCpuCycle(board, c, pins, prgRam);
    return {decoded, pins.data};
  }
  bool write(std::uint16_t address, std::uint8_t value) {
    CpuPins pins{.address = address, .data = value, .write = true};
    return boardCpuCycle(board, c, pins, prgRam);
  }
  std::pair<bool, PpuPins> ppuRead(std::uint16_t address) {
    PpuPins pins{.address = address, .data = 0x5A, .read = true};
    const bool answered = boardPpuAccess(board, c, pins, chrRam);
    return {answered, pins};
  }
  std::pair<bool, PpuPins> ppuWrite(std::uint16_t address, std::uint8_t value) {
    PpuPins pins{.address = address, .data = value, .write = true};
    const bool answered = boardPpuAccess(board, c, pins, chrRam);
    return {answered, pins};
  }
  std::uint8_t chr(std::uint16_t address) { return ppuRead(address).second.data; }
};

const Sunsoft1& sunsoft1Of(const Rig& rig) {
  return sunsoft1Of(rig.board);
}
const Sunsoft2& sunsoft2Of(const Rig& rig) {
  return sunsoft2Of(rig.board);
}

// CIRAM A10 on a read of each nametable's first byte, each expected unanswered by the board
// with CIRAM enabled.
Lines lines(Rig& rig) {
  Lines a10{};
  const std::array<std::uint16_t, 4> nametables{0x2000, 0x2400, 0x2800, 0x2C00};
  for (std::size_t i = 0; i < nametables.size(); ++i) {
    const auto [answered, pins] = rig.ppuRead(nametables[i]);
    EXPECT_FALSE(answered);
    EXPECT_TRUE(pins.ciramEnable);
    EXPECT_EQ(pins.data, 0x5A);
    a10[i] = pins.ciramA10;
  }
  return a10;
}

constexpr Lines kVerticalLines{false, true, false, true};
constexpr Lines kHorizontalLines{false, false, true, true};
constexpr Lines kAllLower{false, false, false, false};
constexpr Lines kAllUpper{true, true, true, true};

// The eight pattern windows' first bytes, $0000 to $1C00.
Windows windows(Rig& rig) {
  Windows bytes{};
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = rig.chr(static_cast<std::uint16_t>(i * 0x400));
  }
  return bytes;
}

// The eight 1 KB banks of 8 KB CHR bank `bank`, as `windows` reads them.
Windows chrBankWindows(std::uint8_t bank) {
  Windows bytes{};
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::uint8_t>(bank * 8 + i);
  }
  return bytes;
}

// The eight 1 KB windows' first bytes under 4 KB CHR bank `lower` at $0000-$0FFF and `upper` at
// $1000-$1FFF, as `windows` reads them.
Windows chrWindowsOf(std::uint8_t lower, std::uint8_t upper) {
  Windows bytes{};
  for (std::size_t i = 0; i < 4; ++i) {
    bytes[i] = static_cast<std::uint8_t>(lower * 4 + i);
    bytes[i + 4] = static_cast<std::uint8_t>(upper * 4 + i);
  }
  return bytes;
}

// The CIRAM enable outside the nametables: on for $3000, off for the pattern tables.
void expectCiramEnables(Rig& rig) {
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
}

// What a board with CHR ROM leaves alone: the PRG RAM window's reads and everything below it,
// the CHR ROM against a write, and the IRQ and audio outputs.
void expectNothingBelowTheRom(Rig& rig) {
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x5FFF, 1));
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
}

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A board built for `header` under `overrides` holds the board at power-on.
template <typename B>
void expectAccepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<B>(board));
  EXPECT_EQ(std::get<B>(board), B{});
}
void expectSunsoft1Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<Sunsoft1>(header, overrides);
}
void expectSunsoft2Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<Sunsoft2>(header, overrides);
}

// The library's shapes the cases run on, each as marked 8 KB PRG banks and 1 KB CHR banks with
// the 8 KB of PRG RAM an iNES header infers. The Wing of Madoola: 32 KB and 32 KB, vertical;
// Atlantis no Nazo: 32 KB and 16 KB, vertical; the Sunsoft-1's smallest shape, 16 KB and 8 KB,
// horizontal. Tenka no Goikenban: Mito Koumon: 128 KB and 128 KB, vertical; the Sunsoft-3
// board's smallest shape, 32 KB and 8 KB. Fantasy Zone: 128 KB and 8 KB of CHR RAM, horizontal;
// Shanghai: the same, vertical; the Sunsoft-3R board's smallest shape, 32 KB of PRG.
Rig madoola() {
  return Rig(markedImage(boardHeader(184, 2, 4, true), 4, 32));
}
Rig atlantis() {
  return Rig(markedImage(boardHeader(184, 2, 2, true), 4, 16));
}
Rig smallSunsoft1() {
  return Rig(markedImage(boardHeader(184, 1, 1), 2, 8));
}
Rig mitoKoumon() {
  return Rig(ffAtOffset100(markedImage(boardHeader(89, 8, 16, true), 16, 128)));
}
Rig smallSunsoft3Board() {
  return Rig(ffAtOffset100(markedImage(boardHeader(89, 2, 1), 4, 8)));
}
Rig fantasyZone() {
  return Rig(ffAtOffset100(markedImage(boardHeader(93, 8, 0), 16, 0)));
}
Rig shanghai() {
  return Rig(ffAtOffset100(markedImage(boardHeader(93, 8, 0, true), 16, 0)));
}
Rig smallSunsoft3RBoard() {
  return Rig(ffAtOffset100(markedImage(boardHeader(93, 2, 0), 4, 0)));
}

// The Sunsoft-1's program at $E000, the ROM's top: the byte at $0000 through $2007 to $10; the
// byte at $1000 to $11; $63 to $6000, the lower window from bank 3 and the upper from bank 6;
// the byte at $0000 to $12; the byte at $1000 to $13; $05 to $6000, the lower window from bank 5
// and the upper from bank 4 with bit 6 clear; the byte at $1000 to $14; a jump to itself at
// $E060.
const Bytes kBanksProgram184{
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20,
    0x85, 0x10, 0xA9, 0x10, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07,
    0x20, 0xAD, 0x07, 0x20, 0x85, 0x11, 0xA9, 0x63, 0x8D, 0x00, 0x60, 0xA9, 0x00, 0x8D,
    0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x12, 0xA9,
    0x10, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07,
    0x20, 0x85, 0x13, 0xA9, 0x05, 0x8D, 0x00, 0x60, 0xA9, 0x10, 0x8D, 0x06, 0x20, 0xA9,
    0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x14, 0x4C, 0x60,
    0xE0};

// The Sunsoft-3 board's program at $E000, the fixed bank: the byte at $8000 to $10; $93 to
// $E200, whose ROM byte is $FF, PRG bank 1, CHR bank 11 and the lower screen; the byte at $8000
// to $11; the byte at $0000 through $2007 to $12; $11 to $2000, landing in the lower kilobyte;
// $9B to $E200, the upper screen; $22 to $2000, the upper kilobyte; $93, the lower screen; the
// byte at $2000 to $13; $9B, the upper; the byte at $2000 to $14; a jump to itself at $E070.
const Bytes kScreensProgram89{
    0xAD, 0x00, 0x80, 0x85, 0x10, 0xA9, 0x93, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85,
    0x11, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07,
    0x20, 0x85, 0x12, 0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9,
    0x11, 0x8D, 0x07, 0x20, 0xA9, 0x9B, 0x8D, 0x00, 0xE2, 0xA9, 0x20, 0x8D, 0x06, 0x20,
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9, 0x22, 0x8D, 0x07, 0x20, 0xA9, 0x93, 0x8D, 0x00,
    0xE2, 0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20,
    0xAD, 0x07, 0x20, 0x85, 0x13, 0xA9, 0x9B, 0x8D, 0x00, 0xE2, 0xA9, 0x20, 0x8D, 0x06,
    0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x14,
    0x4C, 0x70, 0xE0};

// The Sunsoft-3R board's program at $E000, the fixed bank: $01 to $E200, whose ROM byte is $FF,
// the RAM enabled with PRG bank 0; $AB to $0005 through $2007; the byte at $0005 to $10; $10 to
// $E200, PRG bank 1 with the RAM disabled; the byte at $8000 to $11; the byte at $0005 to $12;
// $CD to $0005, landing nowhere; $11, the RAM enabled again; the byte at $0005 to $13; a jump to
// itself at $E068.
const Bytes kRamProgram93{
    0xA9, 0x01, 0x8D, 0x00, 0xE2, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9, 0x05, 0x8D, 0x06,
    0x20, 0xA9, 0xAB, 0x8D, 0x07, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9, 0x05, 0x8D,
    0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x10, 0xA9, 0x10, 0x8D, 0x00,
    0xE2, 0xAD, 0x00, 0x80, 0x85, 0x11, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9, 0x05, 0x8D,
    0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x12, 0xA9, 0x00, 0x8D, 0x06,
    0x20, 0xA9, 0x05, 0x8D, 0x06, 0x20, 0xA9, 0xCD, 0x8D, 0x07, 0x20, 0xA9, 0x11, 0x8D,
    0x00, 0xE2, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9, 0x05, 0x8D, 0x06, 0x20, 0xAD, 0x07,
    0x20, 0xAD, 0x07, 0x20, 0x85, 0x13, 0x4C, 0x68, 0xE0};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes sunsoft1BanksImage() {
  return programImage(boardHeader(184, 2, 4, true), 4, kBanksProgram184);
}
Bytes sunsoft2ScreensImage() {
  return programImage(boardHeader(89, 8, 16, true), 16, kScreensProgram89, {0xFF});
}
Bytes sunsoft2RamImage() {
  return programImage(boardHeader(93, 8, 0), 16, kRamProgram93, {0xFF});
}
Bytes sunsoft2IdleImage89() {
  return programImage(boardHeader(89, 8, 16, true), 16, kIdleProgram);
}

const std::string kOtherBoard = "a snapshot of another cartridge: its board is not this machine's";

// ---- Sunsoft1Board ----

// "INES Mapper 184", the lead, Register, Fantasy Zone; "NES 2.0 submappers"; "iNES", Flags 6;
// "NES 2.0", byte 8.
TEST(Sunsoft1Board, BoardForRefusals) {
  const std::string prg = "Sunsoft-1 carries 16 or 32 KB of PRG ROM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(184, 0, 2)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(184, 3, 2)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(184, 4, 2)), prg + "65536 bytes");
  const std::string chr =
      "Sunsoft-1 carries 8, 16 or 32 KB of CHR ROM in 4 KB banks and no CHR RAM; a Fantasy Zone "
      "dump with CHR RAM is the Sunsoft-3R board, mapper 93; the header declares ";
  EXPECT_EQ(refusal(boardHeader(184, 2, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(184, 2, 8)), chr + "65536 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(184, 2, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(184, 2, 2), {.chrRamBytes = 8192}),
            chr + "16384 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(184, 2, 2), {.prgRamBytes = 2048}),
            "Sunsoft-1 carries no PRG RAM; its register answers $6000-$7FFF; the header declares "
            "2048 bytes");
  EXPECT_EQ(refusal(boardHeader(184, 2, 2), {.mirroring = Mirroring::FourScreen}),
            "Sunsoft-1 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 2,
                                .chrUnits = 2,
                                .mapper = 184,
                                .alternativeNametables = true})),
            "Sunsoft-1 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  const std::string single =
      "Sunsoft-1 has no single-screen wiring; its nametable arrangement is fixed";
  EXPECT_EQ(refusal(boardHeader(184, 2, 2), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(184, 2, 2), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(184, 2, 2, 1)),
            "no submapper of mapper 184 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(184, 2, 2), {.submapper = 2}),
            "no submapper of mapper 184 is defined; the header names 2");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find(kListSeamSunsoft1), std::string::npos) << unbuilt;
}

// "INES Mapper 184", the lead; "iNES", bytes 4, 5, 6 and 8.
TEST(Sunsoft1Board, BoardForAcceptsEveryShape) {
  const Cartridge atlantisCart = cartridgeOf(boardHeader(184, 2, 2, true));
  EXPECT_EQ(atlantisCart.mapper, 184);
  EXPECT_EQ(atlantisCart.submapper, 0);
  EXPECT_EQ(atlantisCart.prgRom.size(), 32768u);
  EXPECT_EQ(atlantisCart.chrRom.size(), 16384u);
  EXPECT_EQ(atlantisCart.chrRamBytes, 0u);
  EXPECT_EQ(atlantisCart.prgRamBytes, 8192u);
  EXPECT_FALSE(atlantisCart.battery);
  EXPECT_EQ(atlantisCart.mirroring, Mirroring::Vertical);
  expectSunsoft1Accepted(boardHeader(184, 2, 2, true));
  EXPECT_EQ(cartridgeOf(boardHeader(184, 2, 4, true)).chrRom.size(), 32768u);
  expectSunsoft1Accepted(boardHeader(184, 2, 4, true));
  expectSunsoft1Accepted(boardHeader(184, 1, 1));
  expectSunsoft1Accepted(boardHeader(184, 2, 2));
  expectSunsoft1Accepted(boardHeader(184, 2, 2), {.prgRamBytes = 0});
  expectSunsoft1Accepted(boardNes2Header(184, 2, 2, 0));
}

// "INES Mapper 184", Register; "Mirroring", Vertical, Horizontal.
TEST(Sunsoft1Board, PowerOnMapsBankZeroBelowAndBankFourAboveAndTheWindowAnswersNothing) {
  const Sunsoft1 fresh{};
  EXPECT_EQ(fresh.lowerBank, 0);
  EXPECT_EQ(fresh.upperBank, 0);
  Rig rig = madoola();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFC}));
  EXPECT_EQ(windows(rig), chrWindowsOf(0, 4));
  EXPECT_EQ(windows(rig), (Windows{0, 1, 2, 3, 16, 17, 18, 19}));
  EXPECT_EQ(rig.chr(0x0FFF), 0xFC) << "1 KB bank 3's last byte";
  EXPECT_EQ(rig.chr(0x1FFF), 0xEC) << "1 KB bank 19's last byte";
  expectNothingBelowTheRom(rig);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  EXPECT_EQ(audioLevel(sunsoft1Of(rig)), 0);

  Rig small = atlantis();
  EXPECT_EQ(windows(small), chrWindowsOf(0, 0)) << "bank 4 reduced to the ROM's two lines";
  EXPECT_EQ(small.chr(0x1FFF), 0xFC);

  Rig tiny = smallSunsoft1();
  EXPECT_EQ(tiny.read(0x8000).second, 0);
  EXPECT_EQ(tiny.read(0xA000).second, 1);
  EXPECT_EQ(tiny.read(0xC000).second, 0) << "the 16 KB repeated";
  EXPECT_EQ(tiny.read(0xE000).second, 1);
  EXPECT_EQ(tiny.read(0xFFF0).second, 0xFE);
  EXPECT_EQ(windows(tiny), (Windows{0, 1, 2, 3, 0, 1, 2, 3}));
  EXPECT_EQ(lines(tiny), kHorizontalLines);
  EXPECT_EQ(boardMirroring(tiny.board, tiny.c), Mirroring::Horizontal);
}

// "INES Mapper 184", Register: ".1HH .LLL", "only banks 4-7 selectable"; "Mirroring", Memory
// Mirroring.
TEST(Sunsoft1Board, TheRegisterSelectsBothBanksWithTheUpperFromFourToSeven) {
  Rig rig = madoola();
  EXPECT_TRUE(rig.write(0x6000, 0x63));
  EXPECT_EQ(sunsoft1Of(rig).lowerBank, 3);
  EXPECT_EQ(sunsoft1Of(rig).upperBank, 2);
  EXPECT_EQ(windows(rig), chrWindowsOf(3, 6));
  EXPECT_EQ(windows(rig), (Windows{12, 13, 14, 15, 24, 25, 26, 27}));
  EXPECT_EQ(rig.chr(0x03FF), 0xF3);
  EXPECT_EQ(rig.chr(0x1FFF), 0xE4);
  EXPECT_TRUE(rig.write(0x7FFF, 0x05));
  EXPECT_EQ(sunsoft1Of(rig).lowerBank, 5);
  EXPECT_EQ(sunsoft1Of(rig).upperBank, 0);
  EXPECT_EQ(windows(rig), chrWindowsOf(5, 4)) << "bit 6 clear: the upper window still from bank 4";
  rig.write(0x6000, 0xF7);
  EXPECT_EQ(sunsoft1Of(rig).lowerBank, 7);
  EXPECT_EQ(sunsoft1Of(rig).upperBank, 3);
  EXPECT_EQ(windows(rig), chrWindowsOf(7, 7));
  rig.write(0x6000, 0xFF);
  EXPECT_EQ(sunsoft1Of(rig).lowerBank, 7) << "bits 7, 6 and 3 dropped";
  EXPECT_EQ(sunsoft1Of(rig).upperBank, 3);
  rig.write(0x6000, 0x38);
  EXPECT_EQ(sunsoft1Of(rig).lowerBank, 0);
  EXPECT_EQ(sunsoft1Of(rig).upperBank, 3);
  EXPECT_EQ(windows(rig), (Windows{0, 1, 2, 3, 28, 29, 30, 31}));
  rig.write(0x6000, 0x00);
  EXPECT_EQ(sunsoft1Of(rig).lowerBank, 0);
  EXPECT_EQ(sunsoft1Of(rig).upperBank, 0);
  EXPECT_EQ(windows(rig), chrWindowsOf(0, 4));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x8000).second, 0);
  EXPECT_EQ(rig.read(0xE000).second, 3);
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x8000, 0xFF));
  EXPECT_TRUE(rig.write(0xC000, 0x63));
  EXPECT_TRUE(rig.write(0xFFFF, 0x63));
  EXPECT_EQ(rig.board, copy) << "a write to the ROM lands nowhere";
  EXPECT_EQ(rig.read(0x8000).second, 0);
  EXPECT_EQ(rig.read(0xE000).second, 3);

  Rig small = atlantis();
  small.write(0x6000, 0x63);
  EXPECT_EQ(sunsoft1Of(small).lowerBank, 3);
  EXPECT_EQ(sunsoft1Of(small).upperBank, 2);
  EXPECT_EQ(windows(small), (Windows{12, 13, 14, 15, 8, 9, 10, 11}));
  small.write(0x6000, 0x45);
  EXPECT_EQ(sunsoft1Of(small).lowerBank, 5) << "the field kept whole";
  EXPECT_EQ(sunsoft1Of(small).upperBank, 0);
  EXPECT_EQ(windows(small), chrWindowsOf(1, 0)) << "the windows masked";

  Rig tiny = smallSunsoft1();
  tiny.write(0x6000, 0x63);
  EXPECT_EQ(sunsoft1Of(tiny).lowerBank, 3);
  EXPECT_EQ(sunsoft1Of(tiny).upperBank, 2);
  EXPECT_EQ(windows(tiny), chrWindowsOf(1, 0));
  tiny.write(0x6000, 0x11);
  EXPECT_EQ(windows(tiny), chrWindowsOf(1, 1));
  EXPECT_EQ(windows(tiny), (Windows{4, 5, 6, 7, 4, 5, 6, 7}));
}

// "INES Mapper 184", Register.
TEST(Sunsoft1Board, TheBoardIsAValue) {
  EXPECT_EQ(Sunsoft1{}, Sunsoft1{});
  EXPECT_NE(Sunsoft1{.lowerBank = 1}, Sunsoft1{});
  EXPECT_NE(Sunsoft1{.upperBank = 1}, Sunsoft1{});
  EXPECT_FALSE(irqAsserted(Sunsoft1{}));
  EXPECT_EQ(audioLevel(Sunsoft1{}), 0);
  Rig rig = madoola();
  rig.write(0x6000, 0x63);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(sunsoft1Of(copy).lowerBank, 3);
  EXPECT_EQ(sunsoft1Of(copy).upperBank, 2);
}

// ---- Sunsoft1Machine ----

// "INES Mapper 184", Register; "PPU registers", PPUADDR, PPUDATA and the read buffer; "PPU power
// up state": a Famicom's PPU takes the writes; "Cartridge connector", the pin list.
TEST(Sunsoft1Machine, TheProgramSelectsBothBanksAndASnapshotCarriesThem) {
  ASSERT_EQ(kBanksProgram184.size(), 99u);
  const Bytes image = sunsoft1BanksImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0) << "1 KB bank 0 under 4 KB bank 0";
  EXPECT_EQ(s.ram[0x11], 0x10) << "1 KB bank 16 under 4 KB bank 4";
  EXPECT_EQ(s.ram[0x12], 0x0C) << "1 KB bank 12 under 4 KB bank 3";
  EXPECT_EQ(s.ram[0x13], 0x18) << "1 KB bank 24 under 4 KB bank 6";
  EXPECT_EQ(s.ram[0x14], 0x10) << "1 KB bank 16 under 4 KB bank 4";
  EXPECT_EQ(sunsoft1Of(s.board).lowerBank, 5);
  EXPECT_EQ(sunsoft1Of(s.board).upperBank, 0);
  EXPECT_GE(s.cpu.pc, 0xE060);
  EXPECT_LE(s.cpu.pc, 0xE062);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Sunsoft1 before = sunsoft1Of(m.state().board);
  m.reset();
  EXPECT_EQ(sunsoft1Of(m.state().board), before) << "no reset line reaches the board";
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 0x14) << "bank 5 in after the reset: 1 KB bank 20";

  Nes j(NesConfig{.rom = sunsoft2IdleImage89(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, j.state()), kOtherBoard);
  EXPECT_EQ(restoreRefusal(j, m.state()), kOtherBoard);
}

// ---- Sunsoft2Board ----

// "INES Mapper 089", the lead, Registers; "INES Mapper 093", the lead, Registers; "NES 2.0
// submappers"; "iNES", Flags 6; "NES 2.0", byte 8.
TEST(Sunsoft2Board, BoardForRefusalsOnBothBoards) {
  const std::string three = "Sunsoft-2 on the Sunsoft-3 board";
  const std::string threeR = "Sunsoft-2 on the Sunsoft-3R board";
  const std::string prg = " carries a power of two from 32 KB to 128 KB of PRG ROM in 16 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(89, 1, 16)), three + prg + "16384 bytes");
  EXPECT_EQ(refusal(boardHeader(89, 6, 16)), three + prg + "98304 bytes");
  EXPECT_EQ(refusal(boardHeader(89, 16, 16)), three + prg + "262144 bytes");
  EXPECT_EQ(refusal(boardHeader(93, 1, 0)), threeR + prg + "16384 bytes");
  const std::string chrRom =
      " carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(89, 8, 0)),
            three + chrRom + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(89, 8, 32)),
            three + chrRom + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(89, 8, 3)),
            three + chrRom + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(89, 8, 16), {.chrRamBytes = 8192}),
            three + chrRom + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string chrRam = " carries 8 KB of CHR RAM and no CHR ROM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(93, 8, 16)),
            threeR + chrRam + "131072 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(93, 8, 0), {.chrRamBytes = 16384}),
            threeR + chrRam + "0 bytes of CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(93, 8, 0), {.chrRamBytes = 0}),
            threeR + chrRam + "0 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(89, 8, 16), {.prgRamBytes = 2048}),
            three + " carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(93, 8, 0), {.prgRamBytes = 16384}),
            threeR + " carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(89, 8, 16), {.mirroring = Mirroring::FourScreen}),
            three + " has no four-screen RAM");
  EXPECT_EQ(refusal(boardHeader(93, 8, 0), {.mirroring = Mirroring::FourScreen}),
            threeR + " has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 89,
                                .alternativeNametables = true})),
            three + " has no alternative nametable layout; a mirroring in the config overrides "
                    "the header's bits");
  const std::string single = " has no single-screen wiring; its nametable arrangement is fixed";
  EXPECT_EQ(refusal(boardHeader(93, 8, 0), {.mirroring = Mirroring::SingleScreenLower}),
            threeR + single);
  EXPECT_EQ(refusal(boardHeader(93, 8, 0), {.mirroring = Mirroring::SingleScreenUpper}),
            threeR + single);
  EXPECT_EQ(refusal(boardNes2Header(89, 8, 16, 1)),
            "no submapper of mapper 89 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(93, 8, 0), {.submapper = 2}),
            "no submapper of mapper 93 is defined; the header names 2");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find(kListSeamSunsoft2), std::string::npos) << unbuilt;
}

// "INES Mapper 089", the lead; "INES Mapper 093", the lead; "iNES", bytes 4, 5, 6 and 8; "NES
// 2.0", bytes 8 and 11.
TEST(Sunsoft2Board, BoardForAcceptsEveryShapeOnBothBoards) {
  const Cartridge mitoCart = cartridgeOf(boardHeader(89, 8, 16, true));
  EXPECT_EQ(mitoCart.mapper, 89);
  EXPECT_EQ(mitoCart.submapper, 0);
  EXPECT_EQ(mitoCart.prgRom.size(), 131072u);
  EXPECT_EQ(mitoCart.chrRom.size(), 131072u);
  EXPECT_EQ(mitoCart.chrRamBytes, 0u);
  EXPECT_EQ(mitoCart.prgRamBytes, 8192u);
  EXPECT_FALSE(mitoCart.battery);
  EXPECT_EQ(mitoCart.mirroring, Mirroring::Vertical) << "the header's bit, not consulted";
  expectSunsoft2Accepted(boardHeader(89, 8, 16, true));
  const Cartridge fantasyCart = cartridgeOf(boardHeader(93, 8, 0));
  EXPECT_EQ(fantasyCart.mapper, 93);
  EXPECT_EQ(fantasyCart.prgRom.size(), 131072u);
  EXPECT_EQ(fantasyCart.chrRom.size(), 0u);
  EXPECT_EQ(fantasyCart.chrRamBytes, 8192u);
  EXPECT_EQ(fantasyCart.prgRamBytes, 8192u);
  EXPECT_EQ(fantasyCart.mirroring, Mirroring::Horizontal);
  expectSunsoft2Accepted(boardHeader(93, 8, 0));
  EXPECT_EQ(cartridgeOf(boardHeader(93, 8, 0, true)).mirroring, Mirroring::Vertical);
  expectSunsoft2Accepted(boardHeader(93, 8, 0, true));
  expectSunsoft2Accepted(boardHeader(89, 2, 1));
  expectSunsoft2Accepted(boardHeader(89, 8, 16));
  expectSunsoft2Accepted(boardHeader(89, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectSunsoft2Accepted(boardHeader(89, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectSunsoft2Accepted(boardHeader(89, 8, 16), {.prgRamBytes = 0});
  expectSunsoft2Accepted(boardNes2Header(89, 8, 16, 0));
  expectSunsoft2Accepted(boardHeader(93, 2, 0));
  expectSunsoft2Accepted(boardHeader(93, 8, 0), {.chrRamBytes = 8192});
  expectSunsoft2Accepted(boardHeader(93, 8, 0), {.prgRamBytes = 0});
  expectSunsoft2Accepted(
      nes2Header({.prgSize = 8, .chrSize = 0, .mapper = 93, .chrRamShift = 7}));
}

// "INES Mapper 089", PRG Setup, Registers: M; "INES Mapper 093", Registers: E, the lead;
// "Mirroring", Single-Screen, Horizontal, Vertical.
TEST(Sunsoft2Board, PowerOnMapsBankZeroUnderTheFixedLastWithTheChrRamDisabledOnTheThreeRBoard) {
  const Sunsoft2 fresh{};
  EXPECT_EQ(fresh.prgBank, 0);
  EXPECT_EQ(fresh.chrLines, 0);
  EXPECT_FALSE(fresh.upperScreen);

  Rig rig = mitoKoumon();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x8100), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  expectNothingBelowTheRom(rig);
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  EXPECT_EQ(rig.chr(0x1FFF), 0xF8);
  EXPECT_EQ(lines(rig), kAllLower);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_EQ(mirroring(sunsoft2Of(rig), rig.c), Mirroring::SingleScreenLower);
  expectCiramEnables(rig);
  EXPECT_EQ(audioLevel(sunsoft2Of(rig)), 0);

  Rig zone = fantasyZone();
  EXPECT_EQ(zone.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(zone.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(zone.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(zone.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(zone.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(zone.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(zone.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(zone.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(zone.write(0x6000, 1));
  EXPECT_EQ(zone.prgRam[0], 0);
  const auto [answeredLow, pinsLow] = zone.ppuRead(0x0000);
  EXPECT_FALSE(answeredLow) << "the RAM disabled at power-on";
  EXPECT_EQ(pinsLow.data, 0x5A);
  EXPECT_FALSE(pinsLow.ciramEnable);
  EXPECT_FALSE(zone.ppuRead(0x1FFF).first);
  EXPECT_EQ(zone.ppuRead(0x1FFF).second.data, 0x5A);
  EXPECT_FALSE(zone.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(zone.chrRam[0], 0);
  EXPECT_EQ(lines(zone), kHorizontalLines);
  EXPECT_EQ(boardMirroring(zone.board, zone.c), Mirroring::Horizontal);
  expectCiramEnables(zone);
  EXPECT_FALSE(boardIrqAsserted(zone.board));
  EXPECT_EQ(boardAudioLevel(zone.board), 0);

  Rig tiles = shanghai();
  EXPECT_EQ(lines(tiles), kVerticalLines);
  EXPECT_EQ(boardMirroring(tiles.board, tiles.c), Mirroring::Vertical);

  Rig small = smallSunsoft3Board();
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 1);
  EXPECT_EQ(small.read(0xC000).second, 2);
  EXPECT_EQ(small.read(0xE000).second, 3);
}

// "INES Mapper 089", Registers: "[CPPP MCCC]", "**BUS CONFLICTS**", PRG Setup; "Bus conflict",
// Emulating bus conflicts; "Mirroring", Single-Screen, Memory Mirroring.
TEST(Sunsoft2Board, TheLatchLoadsTheBankTheChrAndTheScreenThroughTheConflictOnTheSunsoftThreeBoard) {
  Rig rig = mitoKoumon();
  const auto expectRegister = [&rig](std::uint8_t prg, std::uint8_t chr, bool upper) {
    EXPECT_EQ(sunsoft2Of(rig).prgBank, prg);
    EXPECT_EQ(sunsoft2Of(rig).chrLines, chr);
    EXPECT_EQ(sunsoft2Of(rig).upperScreen, upper);
    EXPECT_FALSE(boardIrqAsserted(rig.board));
    EXPECT_EQ(boardAudioLevel(rig.board), 0);
  };
  EXPECT_TRUE(rig.write(0x8100, 0x93));
  expectRegister(1, 11, false);
  EXPECT_EQ(rig.read(0x8000).second, 2);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xFD);
  EXPECT_EQ(rig.read(0xA000).second, 3);
  EXPECT_EQ(rig.read(0xBFF0).second, 0xFC);
  EXPECT_EQ(rig.read(0xC000).second, 14);
  EXPECT_EQ(rig.read(0xE000).second, 15) << "the fixed last";
  EXPECT_EQ(windows(rig), chrBankWindows(11));
  EXPECT_EQ(rig.chr(0x03FF), 0xA7);
  EXPECT_EQ(rig.chr(0x1FFF), 0xA0);
  EXPECT_EQ(lines(rig), kAllLower);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);

  rig.write(0x8100, 0x9B);
  expectRegister(1, 11, true);
  EXPECT_EQ(lines(rig), kAllUpper);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  expectCiramEnables(rig);
  EXPECT_EQ(windows(rig), chrBankWindows(11));

  rig.write(0xE100, 0x78);
  expectRegister(7, 0, true);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  EXPECT_EQ(rig.read(0xA000).second, 15);
  EXPECT_EQ(rig.read(0xC000).second, 14);
  EXPECT_EQ(windows(rig), chrBankWindows(0));

  rig.write(0xE100, 0xF7);
  expectRegister(7, 15, false);
  EXPECT_EQ(windows(rig), chrBankWindows(15));
  EXPECT_EQ(rig.chr(0x1FFF), 0x80);
  EXPECT_EQ(lines(rig), kAllLower);

  rig.write(0xE100, 0x07);
  expectRegister(0, 7, false);
  EXPECT_EQ(windows(rig), chrBankWindows(7));
  EXPECT_EQ(rig.read(0x8000).second, 0);

  rig.write(0x8000, 0xFF);
  expectRegister(0, 0, false);
  EXPECT_EQ(windows(rig), chrBankWindows(0)) << "the ROM's 0 there ANDed in";

  rig.write(0xDFF0, 0xFF);
  expectRegister(7, 9, false);
  EXPECT_EQ(rig.read(0x8000).second, 14) << "the ROM's $F1 there taken";
  EXPECT_EQ(windows(rig), chrBankWindows(9));

  rig.write(0xFFF0, 0x9F);
  expectRegister(1, 8, false);
  EXPECT_EQ(rig.read(0x8000).second, 2) << "$9F ANDed with the ROM's $F0";
  EXPECT_EQ(windows(rig), chrBankWindows(8));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));

  Rig small = smallSunsoft3Board();
  small.write(0x8100, 0x93);
  EXPECT_EQ(sunsoft2Of(small).prgBank, 1);
  EXPECT_EQ(sunsoft2Of(small).chrLines, 11) << "the fields kept whole";
  EXPECT_EQ(small.read(0x8000).second, 2);
  EXPECT_EQ(small.read(0xC000).second, 2);
  EXPECT_EQ(windows(small), chrBankWindows(0)) << "the window masked to the one bank";
  small.write(0x8100, 0xFF);
  EXPECT_EQ(sunsoft2Of(small).prgBank, 7);
  EXPECT_EQ(sunsoft2Of(small).chrLines, 15);
  EXPECT_TRUE(sunsoft2Of(small).upperScreen);
  EXPECT_EQ(small.read(0x8000).second, 2) << "bank 7 masked to 1";
  EXPECT_EQ(windows(small), chrBankWindows(0));
  EXPECT_EQ(lines(small), kAllUpper);
}

// "INES Mapper 093", Registers: "[.PPP ...E]", "0 = RAM is disabled; writes are ignored and
// reads are open bus", the lead: "fixed mirroring"; "Bus conflict", Emulating bus conflicts;
// "Cartridge connector", CIRAM A10 and /CE.
TEST(Sunsoft2Board, TheLatchsLineZeroEnablesTheChrRamOnTheSunsoftThreeRBoard) {
  Rig rig = fantasyZone();
  const auto expectOff = [&rig](std::uint16_t address) {
    const auto [answered, pins] = rig.ppuRead(address);
    EXPECT_FALSE(answered) << address;
    EXPECT_EQ(pins.data, 0x5A) << address;
    EXPECT_FALSE(pins.ciramEnable) << address;
  };
  EXPECT_TRUE(rig.write(0x8100, 0x01));
  EXPECT_EQ(sunsoft2Of(rig).prgBank, 0);
  EXPECT_EQ(sunsoft2Of(rig).chrLines, 1);
  EXPECT_FALSE(sunsoft2Of(rig).upperScreen);
  EXPECT_TRUE(rig.ppuWrite(0x0005, 0xAB).first);
  EXPECT_EQ(rig.chrRam[5], 0xAB);
  EXPECT_TRUE(rig.ppuRead(0x0005).first);
  EXPECT_EQ(rig.chr(0x0005), 0xAB);
  EXPECT_TRUE(rig.ppuRead(0x1005).first);
  EXPECT_EQ(rig.chr(0x1005), 0) << "the 8 KB unbanked";
  EXPECT_TRUE(rig.ppuRead(0x1FFF).first);
  EXPECT_EQ(rig.chr(0x1FFF), 0);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);

  rig.write(0x8100, 0x10);
  EXPECT_EQ(sunsoft2Of(rig).prgBank, 1);
  EXPECT_EQ(sunsoft2Of(rig).chrLines, 0);
  EXPECT_EQ(rig.read(0x8000).second, 2);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xFD);
  EXPECT_EQ(rig.read(0xC000).second, 14);
  EXPECT_EQ(rig.read(0xE000).second, 15);
  expectOff(0x0005);
  EXPECT_FALSE(rig.ppuWrite(0x0005, 0xCD).first);
  EXPECT_EQ(rig.chrRam[5], 0xAB) << "the write landed nowhere";
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);

  rig.write(0x8100, 0x11);
  EXPECT_EQ(sunsoft2Of(rig).chrLines, 1);
  EXPECT_TRUE(rig.ppuRead(0x0005).first);
  EXPECT_EQ(rig.chr(0x0005), 0xAB);

  rig.write(0x8100, 0xFF);
  EXPECT_EQ(sunsoft2Of(rig).prgBank, 7);
  EXPECT_EQ(sunsoft2Of(rig).chrLines, 15);
  EXPECT_TRUE(sunsoft2Of(rig).upperScreen);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  EXPECT_EQ(rig.chr(0x0005), 0xAB);
  EXPECT_EQ(lines(rig), kHorizontalLines) << "the screen bit drives nothing on this board";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);

  rig.write(0x8100, 0xFE);
  EXPECT_EQ(sunsoft2Of(rig).chrLines, 14);
  expectOff(0x0005);

  rig.write(0x8000, 0xFF);
  EXPECT_EQ(sunsoft2Of(rig).prgBank, 0) << "the ROM's $0E there ANDed in";
  EXPECT_EQ(sunsoft2Of(rig).chrLines, 6);
  EXPECT_TRUE(sunsoft2Of(rig).upperScreen);
  EXPECT_EQ(rig.read(0x8000).second, 0);
  expectOff(0x0005);

  rig.write(0x8100, 0x01);
  EXPECT_TRUE(rig.ppuRead(0x0005).first);
  EXPECT_EQ(rig.chr(0x0005), 0xAB);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig tiles = shanghai();
  tiles.write(0x8100, 0x08);
  EXPECT_TRUE(sunsoft2Of(tiles).upperScreen);
  EXPECT_EQ(lines(tiles), kVerticalLines);
  EXPECT_EQ(boardMirroring(tiles.board, tiles.c), Mirroring::Vertical);

  Rig small = smallSunsoft3RBoard();
  small.write(0x8100, 0x71);
  EXPECT_EQ(sunsoft2Of(small).prgBank, 7);
  EXPECT_EQ(sunsoft2Of(small).chrLines, 1);
  EXPECT_EQ(small.read(0x8000).second, 2);
  EXPECT_EQ(small.read(0xC000).second, 2);
  EXPECT_EQ(small.read(0xE000).second, 3);
  EXPECT_TRUE(small.ppuRead(0x0000).first);
  EXPECT_EQ(small.chr(0x0000), 0);
}

// "INES Mapper 089", Registers; "INES Mapper 093", the lead.
TEST(Sunsoft2Board, TheBoardIsAValue) {
  EXPECT_EQ(Sunsoft2{}, Sunsoft2{});
  EXPECT_NE(Sunsoft2{.prgBank = 1}, Sunsoft2{});
  EXPECT_NE(Sunsoft2{.chrLines = 1}, Sunsoft2{});
  EXPECT_NE(Sunsoft2{.upperScreen = true}, Sunsoft2{});
  EXPECT_FALSE(irqAsserted(Sunsoft2{}));
  EXPECT_EQ(audioLevel(Sunsoft2{.chrLines = 15}), 0);
  const Cartridge onThree = cartridgeOf(boardHeader(89, 8, 16, true));
  const Cartridge onThreeR = cartridgeOf(boardHeader(93, 8, 0, true));
  EXPECT_EQ(mirroring(Sunsoft2{.upperScreen = true}, onThree), Mirroring::SingleScreenUpper);
  EXPECT_EQ(mirroring(Sunsoft2{.upperScreen = true}, onThreeR), Mirroring::Vertical)
      << "one chip state, the arrangement by the board";
  EXPECT_EQ(mirroring(Sunsoft2{}, onThree), Mirroring::SingleScreenLower);
  Rig rig = mitoKoumon();
  rig.write(0x8100, 0x9B);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(sunsoft2Of(copy).prgBank, 1);
  EXPECT_EQ(sunsoft2Of(copy).chrLines, 11);
  EXPECT_TRUE(sunsoft2Of(copy).upperScreen);
}

// ---- Sunsoft2Machine ----

// "INES Mapper 089", Registers, PRG Setup; "Bus conflict", Emulating bus conflicts; "Mirroring",
// Single-Screen; "PPU registers", PPUADDR, PPUDATA and the read buffer; "PPU memory map", the
// nametables; "PPU power up state": a Famicom's PPU takes the writes from power-on; "Cartridge
// connector", the pin list.
TEST(Sunsoft2Machine, TheProgramSwitchesTheBankAndTheScreenOnTheSunsoftThreeBoard) {
  ASSERT_EQ(kScreensProgram89.size(), 115u);
  const Bytes image = sunsoft2ScreensImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0);
  EXPECT_EQ(s.ram[0x11], 2) << "8 KB bank 2 under 16 KB bank 1";
  EXPECT_EQ(s.ram[0x12], 0x58) << "1 KB bank 88 under 8 KB CHR bank 11";
  EXPECT_EQ(s.ram[0x13], 0x11) << "the lower kilobyte's byte 0";
  EXPECT_EQ(s.ram[0x14], 0x22) << "the upper kilobyte's byte 0";
  EXPECT_EQ(s.ppu.ciram[0], 0x11);
  EXPECT_EQ(s.ppu.ciram[0x400], 0x22);
  EXPECT_EQ(s.ppu.ciram[1], 0);
  EXPECT_EQ(s.ppu.ciram[0x401], 0);
  EXPECT_EQ(sunsoft2Of(s.board).prgBank, 1);
  EXPECT_EQ(sunsoft2Of(s.board).chrLines, 11);
  EXPECT_TRUE(sunsoft2Of(s.board).upperScreen);
  const Cartridge cartridge = makeCartridge(image);
  EXPECT_EQ(boardMirroring(s.board, cartridge), Mirroring::SingleScreenUpper);
  EXPECT_GE(s.cpu.pc, 0xE070);
  EXPECT_LE(s.cpu.pc, 0xE072);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Sunsoft2 before = sunsoft2Of(m.state().board);
  m.reset();
  EXPECT_EQ(sunsoft2Of(m.state().board), before) << "no reset line reaches the board";
  EXPECT_EQ(m.state().ppu.ciram[0x400], 0x22) << "the console's RAM stands";
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 2) << "bank 1 in after the reset";
  EXPECT_EQ(m.state().ram[0x13], 0x11);
  EXPECT_EQ(m.state().ram[0x14], 0x22);

  Nes r(NesConfig{.rom = sunsoft2RamImage(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, r.state()),
            "a snapshot of another cartridge: its CHR RAM is 8192 bytes and this machine's is 0");
  EXPECT_EQ(restoreRefusal(r, m.state()),
            "a snapshot of another cartridge: its CHR RAM is 0 bytes and this machine's is 8192");
  Nes other(NesConfig{.rom = sunsoft1BanksImage(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, other.state()), kOtherBoard);
  EXPECT_EQ(restoreRefusal(other, m.state()), kOtherBoard);
}

// "INES Mapper 093", Registers: "0 = RAM is disabled; writes are ignored and reads are open
// bus", PRG Setup; "Bus conflict", Emulating bus conflicts; "PPU registers", PPUADDR, PPUDATA
// and the read buffer; "Open bus behavior", PPU open bus; "PPU power up state": a Famicom's PPU
// takes the writes; "Cartridge connector", the pin list.
TEST(Sunsoft2Machine, TheProgramEnablesTheChrRamAndReadsOpenBusWhileItIsOff) {
  ASSERT_EQ(kRamProgram93.size(), 107u);
  const Bytes image = sunsoft2RamImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0xAB) << "the byte written";
  EXPECT_EQ(s.ram[0x11], 2) << "8 KB bank 2 under 16 KB bank 1";
  EXPECT_EQ(s.ram[0x12], 0x05) << "the PPU's open bus while the RAM is off: the address's low byte";
  EXPECT_EQ(s.ram[0x13], 0xAB) << "the byte still there, the $CD write landing nowhere";
  EXPECT_EQ(s.chrRam[5], 0xAB);
  EXPECT_EQ(s.chrRam[6], 0);
  EXPECT_EQ(sunsoft2Of(s.board).prgBank, 1);
  EXPECT_EQ(sunsoft2Of(s.board).chrLines, 1);
  EXPECT_FALSE(sunsoft2Of(s.board).upperScreen);
  EXPECT_EQ(boardMirroring(s.board, makeCartridge(image)), Mirroring::Horizontal);
  EXPECT_GE(s.cpu.pc, 0xE068);
  EXPECT_LE(s.cpu.pc, 0xE06A);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Sunsoft2 before = sunsoft2Of(m.state().board);
  m.reset();
  EXPECT_EQ(sunsoft2Of(m.state().board), before);
  EXPECT_EQ(m.state().chrRam[5], 0xAB) << "the RAM stands";
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 0xAB);
  EXPECT_EQ(m.state().ram[0x11], 2);
  EXPECT_EQ(m.state().ram[0x12], 0x05);
  EXPECT_EQ(m.state().ram[0x13], 0xAB);

  Nes c(config);
  Nes d(config);
  (void)c.run(3 * kFrame);
  stepCycles(d, 1000);
  (void)d.run(3 * kFrame - 12000);
  EXPECT_EQ(c.state(), d.state());
}

}  // namespace
