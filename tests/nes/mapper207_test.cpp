#include "neasant/mappers/x1_005.h"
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

// Mapper 207, the X1-005 wired for Fudou Myouou Den, on the pins and on the machine: the chip's
// CHR A17 output on CIRAM A10, so bit 7 of the first 2 KB CHR register drives the line for
// $2000-$27FF and bit 7 of the second for $2800-$2FFF, the four 1 KB registers above $3000; the
// arrangement the two bits spell; the nametable register latching and moving no line; bit 7
// banking the CHR and driving the line at once; the rest of the board mapper 80's; and a program
// selecting each kilobyte and reading back what it wrote. Each case names the NESdev wiki page
// and section it is read from: "INES Mapper 207", "Taito X1-005", "Mirroring", "Cartridge
// connector", "PPU registers", "iNES" and "NES 2.0".

namespace {

using neasant::audioLevel;
using neasant::Board;
using neasant::boardAudioLevel;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::boardPullsDataLinesDown;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::Console;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::pullsDataLinesDown;
using neasant::Region;
using neasant::X1005;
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

// The not-built list's run across mapper 207.
constexpr std::string_view kListSeam207 =
    "206 (Namco 108), 207 (X1-005, Fudou Myouou Den), 210 (Namco 175, Namco 340)";

// The refusal of a mapping of Other in the config.
const std::string kOtherRefusal =
    "a mirroring of Other is a board's own arrangement, made by a register per nametable "
    "(TxSROM), not one the config names; name horizontal, vertical, a single screen or four "
    "screens";

// An iNES header naming `mapper` with `prgUnits` of 16 KB and `chrUnits` of 8 KB, byte 8 zero:
// the library's shape.
Header boardHeader(std::uint8_t mapper, std::uint8_t prgUnits, std::uint8_t chrUnits,
                   bool vertical = false, bool battery = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = mapper,
                     .verticalMirroring = vertical,
                     .battery = battery});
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

// A machine image of `prgBanks` 8 KB banks with every bank marked: `program` at $E000, the last
// bank's offset 0, the reset vector there, NMI and IRQ there as well.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000);
  const std::size_t last = (prgBanks - 1) * kPrgBank;
  placeProgram(image, last, program);
  prgAt(image, last + 0x1FFA) = 0x00;
  prgAt(image, last + 0x1FFB) = 0xE0;
  prgAt(image, last + 0x1FFE) = 0x00;
  prgAt(image, last + 0x1FFF) = 0xE0;
  return image;
}

const X1005& x1005Of(const Board& board) {
  return std::get<X1005>(board);
}

// A board on a cartridge built from `image`, with the PRG RAM and the CHR RAM the cartridge
// declares. A read on the CPU pins has the data lines holding $5A beforehand, so a read the
// board leaves alone shows it; a read on the PPU pins holds $5A likewise. `presented` counts the
// CPU presentations, P1 the first.
struct Rig {
  Cartridge c;
  Board board;
  Bytes prgRam;
  Bytes chrRam;
  long presented = 0;
  explicit Rig(const Bytes& image, const CartridgeOverrides& overrides = {})
      : c(makeCartridge(image, overrides)),
        board(boardFor(c)),
        prgRam(c.prgRamBytes),
        chrRam(c.chrRamBytes) {}
  CpuAnswer read(std::uint16_t address) { return readOpen(address, 0x5A); }
  CpuAnswer readOpen(std::uint16_t address, std::uint8_t bus) {
    CpuPins pins{.address = address, .data = bus};
    ++presented;
    const bool decoded = boardCpuCycle(board, c, pins, prgRam);
    return {decoded, pins.data};
  }
  bool write(std::uint16_t address, std::uint8_t value) {
    CpuPins pins{.address = address, .data = value, .write = true};
    ++presented;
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

const X1005& x1005Of(const Rig& rig) {
  return x1005Of(rig.board);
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

// CIRAM A10 on a read of `address`, expected unanswered by the board with CIRAM enabled.
bool a10At(Rig& rig, std::uint16_t address) {
  const auto [answered, pins] = rig.ppuRead(address);
  EXPECT_FALSE(answered) << address;
  EXPECT_TRUE(pins.ciramEnable) << address;
  return pins.ciramA10;
}

constexpr Lines kVerticalLines{false, true, false, true};
constexpr Lines kHorizontalLines{false, false, true, true};
constexpr Lines kAllLower{false, false, false, false};
constexpr Lines kAllUpper{true, true, true, true};
constexpr Lines kTopUpper{true, true, false, false};
constexpr Lines kBottomUpper{false, false, true, true};

// The eight pattern windows' first bytes, $0000 to $1C00.
Windows windows(Rig& rig) {
  Windows bytes{};
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = rig.chr(static_cast<std::uint16_t>(i * 0x400));
  }
  return bytes;
}

// The CIRAM enable outside the nametables: on for $3000, off for the pattern tables.
void expectCiramEnables(Rig& rig) {
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
}

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A board built for `header` under `overrides` holds the chip at power-on.
void expectX1005Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<X1005>(board));
  EXPECT_EQ(std::get<X1005>(board), X1005{});
}

// Fudou Myouou Den's shape under its mapper: 256 KB of PRG as 32 marked 8 KB banks, 128 KB of
// CHR as 128 marked 1 KB banks, horizontal, the chip's 128 bytes.
Rig fudou207() {
  return Rig(markedImage(boardHeader(207, 16, 16), 32, 128));
}
// The same image as its header names it.
Rig fudou80() {
  return Rig(markedImage(boardHeader(80, 16, 16), 32, 128));
}
// 256 KB of CHR as 256 1 KB banks, where bit 7 reaches the ROM.
Rig wide207() {
  return Rig(markedImage(boardHeader(207, 8, 32), 16, 256));
}

// 0 to $7EF0 and $7EF1, every nametable in kilobyte A; v to $2000; $11 to $2007, A's byte 0;
// $80 to $7EF0, the top two nametables in B; v to $2000; $22 to $2007, B's byte 0; 0 to $7EF0;
// v to $2000; two $2007 reads, the second's byte to $10; $80 to $7EF0; v to $2000; two reads,
// the byte to $11; 0 to $7EF0 and $80 to $7EF1, the bottom two in B; v to $2800; two reads, the
// byte to $12; v to $2400; two reads, the byte to $13; a jump to itself at $E089.
const Bytes kScreensProgram{
    0xA9, 0x00, 0x8D, 0xF0, 0x7E,  // LDA #0; STA $7EF0
    0xA9, 0x00, 0x8D, 0xF1, 0x7E,  // LDA #0; STA $7EF1
    0xA9, 0x20, 0x8D, 0x06, 0x20,  // LDA #$20; STA $2006
    0xA9, 0x00, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006
    0xA9, 0x11, 0x8D, 0x07, 0x20,  // LDA #$11; STA $2007
    0xA9, 0x80, 0x8D, 0xF0, 0x7E,  // LDA #$80; STA $7EF0
    0xA9, 0x20, 0x8D, 0x06, 0x20,  // LDA #$20; STA $2006
    0xA9, 0x00, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006
    0xA9, 0x22, 0x8D, 0x07, 0x20,  // LDA #$22; STA $2007
    0xA9, 0x00, 0x8D, 0xF0, 0x7E,  // LDA #0; STA $7EF0
    0xA9, 0x20, 0x8D, 0x06, 0x20,  // LDA #$20; STA $2006
    0xA9, 0x00, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006
    0xAD, 0x07, 0x20,              // LDA $2007
    0xAD, 0x07, 0x20, 0x85, 0x10,  // LDA $2007; STA $10
    0xA9, 0x80, 0x8D, 0xF0, 0x7E,  // LDA #$80; STA $7EF0
    0xA9, 0x20, 0x8D, 0x06, 0x20,  // LDA #$20; STA $2006
    0xA9, 0x00, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006
    0xAD, 0x07, 0x20,              // LDA $2007
    0xAD, 0x07, 0x20, 0x85, 0x11,  // LDA $2007; STA $11
    0xA9, 0x00, 0x8D, 0xF0, 0x7E,  // LDA #0; STA $7EF0
    0xA9, 0x80, 0x8D, 0xF1, 0x7E,  // LDA #$80; STA $7EF1
    0xA9, 0x28, 0x8D, 0x06, 0x20,  // LDA #$28; STA $2006
    0xA9, 0x00, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006
    0xAD, 0x07, 0x20,              // LDA $2007
    0xAD, 0x07, 0x20, 0x85, 0x12,  // LDA $2007; STA $12
    0xA9, 0x24, 0x8D, 0x06, 0x20,  // LDA #$24; STA $2006
    0xA9, 0x00, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006
    0xAD, 0x07, 0x20,              // LDA $2007
    0xAD, 0x07, 0x20, 0x85, 0x13,  // LDA $2007; STA $13
    0x4C, 0x89, 0xE0,              // JMP $E089
};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes screensImage() {
  return programImage(boardHeader(207, 16, 16), 32, kScreensProgram);
}
Bytes idle207Image() {
  return programImage(boardHeader(207, 16, 16), 32, kIdleProgram);
}
Bytes idle80Image() {
  return programImage(boardHeader(80, 16, 16), 32, kIdleProgram);
}

// The bytes of zero page $10 on in turn.
std::vector<std::uint8_t> zeroPage(const Nes& machine, std::size_t count) {
  const auto& ram = machine.state().ram;
  return {ram.begin() + 0x10, ram.begin() + 0x10 + static_cast<std::ptrdiff_t>(count)};
}

// ---- The board ----

// "Taito X1-005", the infobox; "INES Mapper 207", the lead; "Mirroring", Other; "NES 2.0
// submappers"; "iNES", Flags 6.
TEST(Mapper207Board, BoardForRefusals) {
  EXPECT_EQ(refusal(boardHeader(207, 0, 16)),
            "X1-005 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
            "header declares 0 bytes");
  EXPECT_EQ(refusal(boardHeader(207, 16, 0)),
            "X1-005 carries 8 to 256 KB of CHR ROM in 2 KB and 1 KB banks and no CHR RAM; the "
            "header declares 0 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string ram =
      "X1-005 carries 128 bytes of RAM inside the chip and no other PRG RAM; the cartridge "
      "carries ";
  EXPECT_EQ(refusal(boardHeader(207, 16, 16), {.prgRamBytes = 8192}), ram + "8192 bytes");
  EXPECT_EQ(refusal(boardHeader(207, 16, 16), {.prgRamBytes = 0}), ram + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(207, 16, 16), {.mirroring = Mirroring::FourScreen}),
            "X1-005 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 16, .chrUnits = 16, .mapper = 207, .alternativeNametables = true})),
            "X1-005 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "X1-005 under mapper 207 drives CIRAM A10 from bit 7 of its two 2 KB CHR registers, not "
      "from a single-screen value in the config";
  EXPECT_EQ(refusal(boardHeader(207, 16, 16), {.mirroring = Mirroring::SingleScreenLower}),
            single);
  EXPECT_EQ(refusal(boardHeader(207, 16, 16), {.mirroring = Mirroring::SingleScreenUpper}),
            single);
  EXPECT_EQ(refusal(boardHeader(207, 16, 16), {.mirroring = Mirroring::Other}), kOtherRefusal);
  EXPECT_EQ(refusal(boardNes2Header(207, 16, 16, 1)),
            "no submapper of mapper 207 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(207, 16, 16), {.submapper = 2}),
            "no submapper of mapper 207 is defined; the header names 2");
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.mirroring = Mirroring::SingleScreenLower}),
            "X1-005 under mapper 80 has no single-screen wiring; its nametable register selects "
            "the two arrangements, and the board wired for one screen is mapper 207");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find(kListSeam207), std::string::npos) << unbuilt;
}

// "Taito X1-005", the infobox; "INES Mapper 207", the lead; "iNES", bytes 4, 5, 6 and 8; "NES
// 2.0", bytes 8 and 10.
TEST(Mapper207Board, BoardForAcceptsEveryShapeAndTheCartridgeCarriesTheChipsBytes) {
  const Cartridge fudou = cartridgeOf(boardHeader(207, 16, 16));
  EXPECT_EQ(fudou.mapper, 207);
  EXPECT_EQ(fudou.submapper, 0);
  EXPECT_EQ(fudou.prgRom.size(), 262144u);
  EXPECT_EQ(fudou.chrRom.size(), 131072u);
  EXPECT_EQ(fudou.chrRamBytes, 0u);
  EXPECT_EQ(fudou.prgRamBytes, 128u) << "the chip's, not the 8 KB byte 8 infers";
  EXPECT_FALSE(fudou.battery);
  EXPECT_EQ(fudou.mirroring, Mirroring::Horizontal) << "the header's bit, not consulted";
  const Cartridge switched = cartridgeOf(boardHeader(80, 16, 16), {.mapper = 207});
  EXPECT_EQ(switched.mapper, 207);
  EXPECT_EQ(switched.prgRamBytes, 128u) << "the override applied before the chip-RAM rule";
  const Cartridge vertical = cartridgeOf(boardHeader(207, 16, 16, true));
  EXPECT_EQ(vertical.mirroring, Mirroring::Vertical);
  EXPECT_EQ(vertical.prgRamBytes, 128u);
  EXPECT_EQ(cartridgeOf(boardNes2Header(207, 16, 16, 0)).prgRamBytes, 128u)
      << "NES 2.0 naming no RAM";
  const Cartridge battery = cartridgeOf(boardHeader(207, 16, 16), {.battery = true});
  EXPECT_TRUE(battery.battery);
  EXPECT_EQ(battery.prgRamBytes, 128u);

  expectX1005Accepted(boardHeader(207, 16, 16));
  expectX1005Accepted(boardHeader(80, 16, 16), {.mapper = 207});
  expectX1005Accepted(boardHeader(207, 16, 16, true));
  expectX1005Accepted(boardNes2Header(207, 16, 16, 0));
  expectX1005Accepted(boardHeader(207, 16, 16), {.battery = true});
  expectX1005Accepted(boardHeader(207, 1, 1));
  expectX1005Accepted(boardHeader(207, 32, 32));
  expectX1005Accepted(boardHeader(207, 16, 16), {.prgRamBytes = 128});
  expectX1005Accepted(boardHeader(207, 16, 16), {.mirroring = Mirroring::Horizontal});
  expectX1005Accepted(boardHeader(207, 16, 16), {.mirroring = Mirroring::Vertical});
}

// "INES Mapper 207", Mirroring; "Taito X1-005", Memory map, Registers, Nametable arrangement;
// "Mirroring", Single-Screen and Horizontal.
TEST(Mapper207Board, PowerOnDrivesEveryNametableFromTheLowerKilobyteWithTheRestAsMapperEightys) {
  Rig rig = fudou207();
  EXPECT_EQ(x1005Of(rig), X1005{});
  EXPECT_EQ(lines(rig), kAllLower);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_EQ(mirroring(x1005Of(rig), rig.c), Mirroring::SingleScreenLower);
  expectCiramEnables(rig);
  for (const std::uint16_t address :
       std::array<std::uint16_t, 5>{0x3000, 0x3400, 0x3800, 0x3C00, 0x3FFF}) {
    EXPECT_FALSE(a10At(rig, address)) << address;
  }
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xE0}));
  for (const std::uint16_t address :
       std::array<std::uint16_t, 4>{0x7F00, 0x7EF0, 0x7E70, 0x6000}) {
    EXPECT_EQ(rig.read(address), (CpuAnswer{false, 0x5A})) << address;
  }
  EXPECT_FALSE(rig.write(0x7F00, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.prgRam.size(), 128u);
  EXPECT_EQ(windows(rig), (Windows{0, 1, 0, 1, 0, 0, 0, 0}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  EXPECT_FALSE(boardPullsDataLinesDown(rig.board));

  Rig eighty = fudou80();
  EXPECT_EQ(x1005Of(eighty), X1005{});
  EXPECT_EQ(lines(eighty), kHorizontalLines) << "the two boards told apart by the mapper alone";
  EXPECT_EQ(boardMirroring(eighty.board, eighty.c), Mirroring::Horizontal);
}

// "INES Mapper 207", Registers and Mirroring: "Mirroring bit of appropriate reg selects NTA or
// NTB"; "Taito X1-005", Registers: the line-7 mirror; "Mirroring", Horizontal and Single-Screen;
// "Cartridge connector", CIRAM A10 and /CE.
TEST(Mapper207Board, BitSevenOfTheFirstRegisterDrivesTheTopTwoNametablesAndOfTheSecondTheBottomTwo) {
  Rig rig = fudou207();
  EXPECT_TRUE(rig.write(0x7EF0, 0x80));
  EXPECT_EQ(x1005Of(rig).chrBanks[0], 0x80);
  EXPECT_EQ(lines(rig), kTopUpper);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  EXPECT_TRUE(rig.write(0x7EF1, 0x80));
  EXPECT_EQ(lines(rig), kAllUpper);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  EXPECT_TRUE(rig.write(0x7EF0, 0));
  EXPECT_EQ(lines(rig), kBottomUpper);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0x7EF1, 0));
  EXPECT_EQ(lines(rig), kAllLower);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_TRUE(rig.write(0x7EF0, 0x7F));
  EXPECT_EQ(lines(rig), kAllLower) << "bits 6-0 move no line";
  EXPECT_EQ(x1005Of(rig).chrBanks[0], 0x7F);

  EXPECT_TRUE(rig.write(0x7EF0, 0xEC));
  EXPECT_TRUE(rig.write(0x7EF1, 0xEE));
  EXPECT_EQ(lines(rig), kAllUpper) << "the dump's bytes";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  EXPECT_TRUE(rig.write(0x7EF0, 0x70));
  EXPECT_TRUE(rig.write(0x7EF1, 0x72));
  EXPECT_EQ(lines(rig), kAllLower) << "its other bytes";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);

  EXPECT_TRUE(rig.write(0x7E70, 0x80));
  EXPECT_EQ(lines(rig), kTopUpper) << "line 7 ignored";
  EXPECT_TRUE(rig.write(0x7E71, 0x80));
  EXPECT_EQ(lines(rig), kAllUpper);
  for (const std::uint16_t address :
       std::array<std::uint16_t, 4>{0x7EF2, 0x7EF3, 0x7EF4, 0x7EF5}) {
    EXPECT_TRUE(rig.write(address, 0x80));
  }
  EXPECT_EQ(lines(rig), kAllUpper);
  EXPECT_TRUE(rig.write(0x7EF0, 0));
  EXPECT_TRUE(rig.write(0x7EF1, 0));
  EXPECT_EQ(lines(rig), kAllLower) << "the 1 KB registers move no nametable below $3000";

  EXPECT_TRUE(rig.write(0x7EF0, 0x80));
  PpuPins pins{.address = 0x2000};
  EXPECT_FALSE(boardPpuAccess(rig.board, rig.c, pins, rig.chrRam));
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_TRUE(pins.ciramA10) << "an address alone moves the lines";
  EXPECT_EQ(pins.data, 0);
  EXPECT_EQ(x1005Of(rig).prgBanks, (std::array<std::uint8_t, 3>{0, 0, 0}));
  EXPECT_FALSE(x1005Of(rig).ramEnabled);
}

// "INES Mapper 207", Mirroring; "Taito X1-005", CHR bankings: the register each 1 KB window
// names; "PPU memory map", $3000-$3EFF.
TEST(Mapper207Board, TheMirrorsAboveThreeThousandFollowTheOneKilobyteRegisters) {
  Rig rig = fudou207();
  EXPECT_TRUE(rig.write(0x7EF0, 0x80));
  EXPECT_TRUE(rig.write(0x7EF1, 0x80));
  EXPECT_EQ(lines(rig), kAllUpper);
  for (const std::uint16_t address :
       std::array<std::uint16_t, 6>{0x3000, 0x33FF, 0x3400, 0x3800, 0x3C00, 0x3FFF}) {
    EXPECT_FALSE(a10At(rig, address)) << address;
  }
  EXPECT_TRUE(rig.write(0x7EF2, 0x80));
  EXPECT_TRUE(a10At(rig, 0x3000));
  EXPECT_TRUE(a10At(rig, 0x33FF));
  EXPECT_FALSE(a10At(rig, 0x3400));
  EXPECT_TRUE(rig.write(0x7EF3, 0x80));
  EXPECT_TRUE(a10At(rig, 0x3400));
  EXPECT_TRUE(a10At(rig, 0x37FF));
  EXPECT_TRUE(rig.write(0x7EF4, 0x80));
  EXPECT_TRUE(a10At(rig, 0x3800));
  EXPECT_TRUE(rig.write(0x7EF5, 0x80));
  EXPECT_TRUE(a10At(rig, 0x3C00));
  EXPECT_TRUE(a10At(rig, 0x3FFF));
  EXPECT_TRUE(rig.write(0x7EF2, 0x7F));
  EXPECT_FALSE(a10At(rig, 0x3000));
  EXPECT_TRUE(a10At(rig, 0x3400));
  EXPECT_EQ(lines(rig), kAllUpper);
  EXPECT_TRUE(rig.write(0x7EF0, 0));
  EXPECT_TRUE(rig.write(0x7EF1, 0));
  EXPECT_EQ(lines(rig), kAllLower);
  EXPECT_TRUE(a10At(rig, 0x3400)) << "the 1 KB register's bit, not the 2 KB one's";
}

// "INES Mapper 207", Registers: "$7EF6: was old mirroring control register, now ignored";
// "Taito X1-005", Nametable arrangement: "iNES Mapper 207 board handles mirroring differently
// and this register is ignored", Notes.
TEST(Mapper207Board, TheNametableRegisterLatchesAndMovesNoLine) {
  Rig rig = fudou207();
  EXPECT_TRUE(rig.write(0x7EF6, 1));
  EXPECT_TRUE(x1005Of(rig).verticalMirroring) << "the chip latches the write";
  EXPECT_EQ(lines(rig), kAllLower);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_TRUE(rig.write(0x7EF0, 0x80));
  EXPECT_EQ(lines(rig), kTopUpper);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0x7EF6, 0));
  EXPECT_FALSE(x1005Of(rig).verticalMirroring);
  EXPECT_EQ(lines(rig), kTopUpper);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0x7E76, 1));
  EXPECT_TRUE(x1005Of(rig).verticalMirroring);
  EXPECT_EQ(lines(rig), kTopUpper);
  const X1005 before = x1005Of(rig);
  EXPECT_TRUE(rig.write(0x7EF7, 1));
  EXPECT_EQ(x1005Of(rig), before);
  EXPECT_EQ(rig.read(0x7EF7), (CpuAnswer{false, 0x5A}));

  Rig eighty = fudou80();
  EXPECT_TRUE(eighty.write(0x7EF6, 1));
  EXPECT_EQ(lines(eighty), kVerticalLines) << "the same register on the other wiring";
  EXPECT_EQ(boardMirroring(eighty.board, eighty.c), Mirroring::Vertical);
}

// "INES Mapper 207", the lead: "the X1-005's CHR A17 output is connected to CIRAM A10", CHR
// Setup; "Taito X1-005", CHR bankings; "Mirroring", Memory Mirroring.
TEST(Mapper207Board, BitSevenBanksTheChrAndDrivesTheLineAtOnce) {
  Rig wide = wide207();
  EXPECT_TRUE(wide.write(0x7EF0, 0x80));
  EXPECT_EQ(wide.chr(0x0000), 0x80) << "1 KB bank 128";
  EXPECT_EQ(wide.chr(0x0001), 0);
  EXPECT_EQ(wide.chr(0x0400), 0x81);
  EXPECT_EQ(wide.chr(0x03FF), 0x7F);
  EXPECT_EQ(lines(wide), kTopUpper);
  EXPECT_TRUE(wide.write(0x7EF1, 0xFF));
  EXPECT_EQ(wide.chr(0x0800), 0xFE) << "bit 0 ignored: bank 254";
  EXPECT_EQ(wide.chr(0x0C00), 0xFF);
  EXPECT_EQ(lines(wide), kAllUpper);
  EXPECT_TRUE(wide.write(0x7EF0, 0x7E));
  EXPECT_EQ(wide.chr(0x0000), 0x7E);
  EXPECT_EQ(wide.chr(0x0400), 0x7F);
  EXPECT_EQ(lines(wide), kBottomUpper);

  Rig rig = fudou207();
  EXPECT_TRUE(rig.write(0x7EF0, 0xEC));
  EXPECT_EQ(rig.chr(0x0000), 0x6C) << "236 in 128 banks: 108";
  EXPECT_EQ(rig.chr(0x0400), 0x6D);
  EXPECT_EQ(rig.chr(0x03FF), 0x93);
  EXPECT_EQ(lines(rig), kTopUpper) << "the line moves where the ROM has no A17";
  EXPECT_TRUE(rig.write(0x7EF1, 0xEE));
  EXPECT_EQ(rig.chr(0x0800), 0x6E);
  EXPECT_EQ(rig.chr(0x0C00), 0x6F);
  EXPECT_EQ(lines(rig), kAllUpper);
  EXPECT_TRUE(rig.write(0x7EF2, 0xF2));
  EXPECT_EQ(rig.chr(0x1000), 0x72) << "242 in 128 banks: 114";
  EXPECT_EQ(lines(rig), kAllUpper);
}

// "INES Mapper 207", Registers: "$7EF8-7EFF: see iNES Mapper 080"; "Taito X1-005", PRG
// bankings, Internal RAM permission, Memory map, Registers.
TEST(Mapper207Board, TheRestOfTheBoardIsMapperEightys) {
  Rig rig = fudou207();
  EXPECT_TRUE(rig.write(0x7EFA, 5));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  EXPECT_TRUE(rig.write(0x7EFD, 8));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 8})) << "the odd mirror";
  EXPECT_TRUE(rig.write(0x7E7F, 12));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 12})) << "line 7 ignored";
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_TRUE(rig.write(0x7EF8, 0xA3));
  EXPECT_TRUE(rig.write(0x7F00, 0x12));
  EXPECT_EQ(rig.read(0x7F80), (CpuAnswer{true, 0x12}));
  EXPECT_EQ(rig.prgRam[0], 0x12);
  EXPECT_TRUE(rig.write(0x7EF9, 0));
  EXPECT_EQ(rig.read(0x7F00), (CpuAnswer{false, 0x5A}));
  EXPECT_TRUE(rig.write(0x7EF3, 21));
  EXPECT_EQ(rig.chr(0x1400), 21);
  const X1005 before = x1005Of(rig);
  EXPECT_TRUE(rig.write(0x8000, 1));
  EXPECT_EQ(x1005Of(rig), before);
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_FALSE(irqAsserted(x1005Of(rig)));
  EXPECT_EQ(audioLevel(x1005Of(rig)), 0);
  EXPECT_FALSE(pullsDataLinesDown(x1005Of(rig)));
}

// "INES Mapper 207", the lead; "Taito X1-005", Registers.
TEST(Mapper207Board, TheBoardIsAValue) {
  const Cartridge on207 = cartridgeOf(boardHeader(207, 16, 16));
  const Cartridge on80 = cartridgeOf(boardHeader(80, 16, 16));
  EXPECT_NE((X1005{.chrBanks = {0x80, 0, 0, 0, 0, 0}}), X1005{});
  const X1005 both{.chrBanks = {0x80, 0x80, 0, 0, 0, 0}};
  EXPECT_EQ(mirroring(both, on207), Mirroring::SingleScreenUpper);
  EXPECT_EQ(mirroring(both, on80), Mirroring::Horizontal) << "one chip state, two wirings";
  EXPECT_EQ(mirroring(X1005{.chrBanks = {0x80, 0, 0, 0, 0, 0}}, on207), Mirroring::Horizontal);
  EXPECT_EQ(mirroring(X1005{.chrBanks = {0, 0x80, 0, 0, 0, 0}}, on207), Mirroring::Horizontal);
  EXPECT_EQ(mirroring(X1005{}, on207), Mirroring::SingleScreenLower);
  EXPECT_EQ(mirroring(X1005{.verticalMirroring = true}, on207), Mirroring::SingleScreenLower);
  EXPECT_EQ(mirroring(X1005{.verticalMirroring = true}, on80), Mirroring::Vertical);

  Rig rig = fudou207();
  EXPECT_TRUE(rig.write(0x7EF0, 0x80));
  EXPECT_TRUE(rig.write(0x7EF1, 0xEE));
  EXPECT_TRUE(rig.write(0x7EFA, 3));
  EXPECT_TRUE(rig.write(0x7EF6, 1));
  EXPECT_TRUE(rig.write(0x7EF8, 0xA3));
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  const X1005& chip = x1005Of(copy);
  EXPECT_EQ(chip.chrBanks[0], 0x80);
  EXPECT_EQ(chip.chrBanks[1], 0xEE);
  EXPECT_EQ(chip.prgBanks[0], 3);
  EXPECT_TRUE(chip.verticalMirroring);
  EXPECT_TRUE(chip.ramEnabled);
}

// ---- The machine ----

// "INES Mapper 207", Mirroring; "PPU registers", PPUADDR and PPUDATA: the two writes, the
// increment, the read buffer; "PPU memory map", the nametables; "PPU power up state": a
// Famicom's PPU takes the writes from power-on.
TEST(Mapper207Machine, TheProgramWritesAKilobyteUnderEachBitAndReadsItBackThroughTheNametablesItSelects) {
  ASSERT_EQ(kScreensProgram.size(), 140u);
  const Bytes image = screensImage();
  const Cartridge cart = makeCartridge(image);
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  long at = 0;
  const auto advance = [&](long to) {
    stepCycles(m, to - at);
    at = to;
  };
  const auto chrBanks = [&] { return x1005Of(m.state().board).chrBanks; };
  using Banks = std::array<std::uint8_t, 6>;

  advance(19);
  EXPECT_EQ(chrBanks(), (Banks{0, 0, 0, 0, 0, 0}));
  EXPECT_EQ(boardMirroring(m.state().board, cart), Mirroring::SingleScreenLower);
  advance(43);
  EXPECT_EQ(chrBanks()[0], 0x80);
  EXPECT_EQ(boardMirroring(m.state().board, cart), Mirroring::Horizontal);
  advance(67);
  EXPECT_EQ(chrBanks()[0], 0);
  advance(90);
  EXPECT_EQ(m.state().ram[0x10], 0x11);
  advance(119);
  EXPECT_EQ(m.state().ram[0x11], 0x22);
  advance(131);
  EXPECT_EQ(chrBanks(), (Banks{0, 0x80, 0, 0, 0, 0}));
  EXPECT_EQ(boardMirroring(m.state().board, cart), Mirroring::Horizontal);
  advance(154);
  EXPECT_EQ(m.state().ram[0x12], 0x22);
  advance(177);
  EXPECT_EQ(m.state().ram[0x13], 0x11);

  (void)m.run(kFrame);
  EXPECT_EQ(zeroPage(m, 4), (Bytes{0x11, 0x22, 0x22, 0x11}));
  EXPECT_EQ(m.state().ppu.ciram[0], 0x11);
  EXPECT_EQ(m.state().ppu.ciram[0x400], 0x22);
  EXPECT_EQ(m.state().ppu.ciram[1], 0);
  EXPECT_EQ(m.state().ppu.ciram[0x401], 0);
  EXPECT_EQ(chrBanks(), (Banks{0, 0x80, 0, 0, 0, 0}));
  EXPECT_EQ(boardMirroring(m.state().board, cart), Mirroring::Horizontal);
  EXPECT_GE(m.state().cpu.pc, 0xE089);
  EXPECT_LE(m.state().cpu.pc, 0xE08B);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());
}

// "Cartridge connector", the pin list; "PPU power up state": the reset.
TEST(Mapper207Machine, ASnapshotCarriesTheChipAResetKeepsItAndAMapperEightyMachineTakesIt) {
  const Bytes image = screensImage();
  const Bytes idle207 = idle207Image();
  const Bytes idle80 = idle80Image();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes a(config);
  (void)a.run(kFrame);
  const NesState snapshot = a.state();
  Nes b(config);
  b.restore(snapshot);
  EXPECT_EQ(b.state(), a.state());
  stepCycles(a, 30);
  stepCycles(b, 30);
  EXPECT_EQ(b.state(), a.state());

  a.reset();
  EXPECT_EQ(x1005Of(a.state().board), x1005Of(snapshot.board)) << "no reset line reaches the board";
  EXPECT_EQ(a.state().ppu.ciram[0x400], 0x22) << "the console's RAM stands";
  (void)a.run(kFrame);
  EXPECT_EQ(zeroPage(a, 4), (Bytes{0x11, 0x22, 0x22, 0x11}));

  Nes c(config);
  Nes d(config);
  (void)c.run(3 * kFrame);
  stepCycles(d, 1000);
  (void)d.run(3 * kFrame - 12000);
  EXPECT_EQ(c.state(), d.state());

  const Cartridge on207 = makeCartridge(idle207);
  const Cartridge on80 = makeCartridge(idle80);
  NesState edited = snapshot;
  std::get<X1005>(edited.board).chrBanks[0] = 0x80;
  a.restore(edited);
  EXPECT_EQ(boardMirroring(a.state().board, on207), Mirroring::SingleScreenUpper);

  Nes e(NesConfig{.rom = idle80, .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(e, edited), "(accepted)");
  EXPECT_EQ(e.state(), edited);
  EXPECT_EQ(boardMirroring(e.state().board, on80), Mirroring::Horizontal)
      << "the wiring is the cartridge's, not the snapshot's";
  Nes f(NesConfig{.rom = idle207, .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(f, e.state()), "(accepted)");
  EXPECT_EQ(boardMirroring(f.state().board, on207), Mirroring::SingleScreenUpper);
}

}  // namespace
