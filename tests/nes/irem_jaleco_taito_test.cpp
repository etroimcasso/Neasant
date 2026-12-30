#include "neasant/mappers/g101.h"
#include "neasant/mappers/ss88006.h"
#include "neasant/mappers/tc0190.h"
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

// Irem's G-101, Jaleco's SS88006 and Taito's TC0190 on the pins and on the machine: the G-101's
// two PRG selects under the mode bit, its eight CHR registers, its mirroring bit and Major
// League's wiring; the SS88006's nibble registers, its PRG RAM under the protect pair, its four
// arrangements, its counter in four widths with the reload and the acknowledges, and its sound
// register; the TC0190's two PRG selects with the mirroring bit and its six CHR registers with
// the 2 KB banks' whole byte; and a Famicom's PPU, which no reset line reaches, taking register
// writes from power-on and running on through a reset. Each case names the NESdev wiki page and
// section it is read from: "INES Mapper 032", "INES Mapper 018", "INES Mapper 033", "NES 2.0
// submappers", "Mirroring", "Cartridge connector", "iNES", "NES 2.0", "CPU interrupts", "APU
// Frame Counter", "PPU power up state" and "Errata".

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
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::G101;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::Ss88006;
using neasant::Tc0190;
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

constexpr std::size_t kUnit = 16384;    // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;  // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;  // the marked image's PRG bank
constexpr std::size_t kChrBank = 1024;  // the marked image's CHR bank

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The prefix every refusal of a mapper that is not built opens with.
constexpr std::string_view kNotBuilt = " is not built; the boards built are 0 (NROM)";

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

// A NES 2.0 header naming `mapper` with the submapper, the RAM shifts and the battery named.
Header boardNes2Header(std::uint16_t mapper, std::uint16_t prgUnits, std::uint16_t chrUnits,
                       std::uint8_t submapper, std::uint8_t prgRamShift = 0,
                       std::uint8_t prgNvramShift = 0, bool battery = false,
                       bool vertical = false, std::uint8_t chrRamShift = 0) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = chrUnits,
                     .mapper = mapper,
                     .submapper = submapper,
                     .verticalMirroring = vertical,
                     .battery = battery,
                     .prgRamShift = prgRamShift,
                     .prgNvramShift = prgNvramShift,
                     .chrRamShift = chrRamShift});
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

// A machine image of `prgBanks` 8 KB banks, every bank marked: `program` at $E000, the last
// bank's offset 0, where the reset and NMI vectors point, and `irqHandler` at $E100, where the
// IRQ vector points when one is given.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program,
                   const Bytes& irqHandler = {}) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000);
  const std::size_t last = (prgBanks - 1) * kPrgBank;
  placeProgram(image, last, program);
  if (!irqHandler.empty()) {
    placeProgram(image, last + 0x100, irqHandler);
    prgAt(image, last + 0x1FFE) = 0x00;
    prgAt(image, last + 0x1FFF) = 0xE1;
  }
  return image;
}

const G101& g101Of(const Board& board) {
  return std::get<G101>(board);
}
const Ss88006& ss88006Of(const Board& board) {
  return std::get<Ss88006>(board);
}
const Tc0190& tc0190Of(const Board& board) {
  return std::get<Tc0190>(board);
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
  // An address alone on the PPU's lines, with neither strobe low.
  PpuPins present(std::uint16_t address) {
    PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
    (void)boardPpuAccess(board, c, pins, chrRam);
    return pins;
  }
  std::uint8_t chr(std::uint16_t address) { return ppuRead(address).second.data; }
};

const G101& g101Of(const Rig& rig) {
  return g101Of(rig.board);
}
const Ss88006& ss88006Of(const Rig& rig) {
  return ss88006Of(rig.board);
}
const Tc0190& tc0190Of(const Rig& rig) {
  return tc0190Of(rig.board);
}

// `n` CPU presentations, each a read of $0000, which the board leaves alone.
void cycles(Rig& rig, long n) {
  for (long i = 0; i < n; ++i) EXPECT_EQ(rig.read(0x0000), (CpuAnswer{false, 0x5A}));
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
constexpr Lines kLowLines{false, false, false, false};
constexpr Lines kHighLines{true, true, true, true};

// The eight pattern windows' first bytes, $0000 to $1C00.
std::array<std::uint8_t, 8> windows(Rig& rig) {
  std::array<std::uint8_t, 8> bytes{};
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

// A board built for `header` under `overrides` holds the board at power-on.
void expectG101Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<G101>(board));
  EXPECT_EQ(std::get<G101>(board), G101{});
}
void expectSs88006Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Ss88006>(board));
  EXPECT_EQ(std::get<Ss88006>(board), Ss88006{});
}
void expectTc0190Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Tc0190>(board));
  EXPECT_EQ(std::get<Tc0190>(board), Tc0190{});
}

// The library's shapes the cases run on, each as marked 8 KB PRG banks and 1 KB CHR banks with
// the 8 KB of PRG RAM an iNES header infers. Image Fight: 128 KB and 128 KB, horizontal; Ai
// Sensei no Oshiete: 256 KB of PRG ROM; Major League: Image Fight's shape under submapper 1.
// Magic John: 128 KB and 128 KB, horizontal; Jajamaru Gekimaden: the same with the battery bit;
// Moe Pro!: 256 KB of PRG ROM; Toukon Club: 256 KB of CHR ROM. Insector X: 128 KB and 128 KB;
// Bakushou!! Jinsei Gekijou 3: 256 KB and 256 KB; and 512 KB of CHR on the TC0190, which no
// library image carries.
Rig imageFight() {
  return Rig(markedImage(boardHeader(32, 8, 16), 16, 128));
}
Rig aiSensei() {
  return Rig(markedImage(boardHeader(32, 16, 16), 32, 128));
}
Rig majorLeague() {
  return Rig(markedImage(boardHeader(32, 8, 16), 16, 128), {.submapper = 1});
}
Rig magicJohn() {
  return Rig(markedImage(boardHeader(18, 8, 16), 16, 128));
}
Rig jajamaru() {
  return Rig(markedImage(boardHeader(18, 8, 16, false, true), 16, 128));
}
Rig moePro() {
  return Rig(markedImage(boardHeader(18, 16, 16), 32, 128));
}
Rig toukon() {
  return Rig(markedImage(boardHeader(18, 8, 32), 16, 256));
}
Rig insectorX() {
  return Rig(markedImage(boardHeader(33, 8, 16), 16, 128));
}
Rig bakushou3() {
  return Rig(markedImage(boardHeader(33, 16, 32), 32, 256));
}
Rig wideChr() {
  return Rig(markedImage(boardHeader(33, 8, 64), 16, 512));
}

// The interrupt program: the frame interrupt inhibited; the reload nibbles 0 through $E000,
// $E001 and $E003 and 1 through $E002, the reload value $0100; a write to $F000, the counter
// loaded; $01 to $F001, counting enabled in sixteen bits; CLI; a jump to itself at $E01C. Its
// handler: INC $05; a store to $F000, the reload and the acknowledge; RTI.
const Bytes kIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D, 0x00, 0xE0, 0x8D,
                        0x01, 0xE0, 0x8D, 0x03, 0xE0, 0xA9, 0x01, 0x8D, 0x02, 0xE0, 0x8D,
                        0x00, 0xF0, 0x8D, 0x01, 0xF0, 0x58, 0x4C, 0x1C, 0xE0};
const Bytes kIrqHandler{0xE6, 0x05, 0x8D, 0x00, 0xF0, 0x40};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes irqImage() {
  return programImage(boardHeader(18, 8, 16), 16, kIrqProgram, kIrqHandler);
}
Bytes g101Image() {
  return programImage(boardHeader(32, 8, 16), 16, kIdleProgram);
}
Bytes ss88006Image() {
  return programImage(boardHeader(18, 8, 16), 16, kIdleProgram);
}
Bytes tc0190Image() {
  return programImage(boardHeader(33, 8, 16), 16, kIdleProgram);
}

// ---- G101Board ----

// "INES Mapper 032", Banks, Registers, Notes; "NES 2.0 submappers", 032; "iNES", Flags 6; "NES
// 2.0", byte 8.
TEST(G101Board, BoardForRefusals) {
  const std::string prg = "G-101 carries a power of two from 16 KB to 256 KB of PRG ROM in 8 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(32, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(32, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(32, 32, 16)), prg + "524288 bytes");
  const std::string chr =
      "G-101 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(32, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(32, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(32, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.prgRamBytes = 2048}),
            "G-101's board carries 8 KB of PRG RAM or none; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.prgRamBytes = 16384}),
            "G-101's board carries 8 KB of PRG RAM or none; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "G-101 has no four-screen RAM");
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.submapper = 1, .mirroring = Mirroring::FourScreen}),
            "G-101 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 32,
                                .alternativeNametables = true})),
            "G-101 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "G-101 has no single-screen wiring; its mirroring register selects the two arrangements";
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(32, 8, 16, 2)), "submapper 2 is not one of mapper 32's");
  EXPECT_EQ(refusal(boardHeader(32, 8, 16), {.submapper = 15}),
            "submapper 15 is not one of mapper 32's");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("13 (CPROM), 16 (Bandai FCG), 18 (SS88006), 19 (Namco 163)"),
            std::string::npos)
      << unbuilt;
  EXPECT_NE(unbuilt.find("26 (VRC6), 32 (G-101), 33 (TC0190), 34 (BNROM)"), std::string::npos)
      << unbuilt;
}

// Found 1; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", byte 8.
TEST(G101Board, BoardForAcceptsEveryShape) {
  expectG101Accepted(boardHeader(32, 8, 16));
  expectG101Accepted(boardHeader(32, 16, 16));
  expectG101Accepted(boardHeader(32, 8, 16), {.submapper = 1});
  expectG101Accepted(boardHeader(32, 1, 1));
  expectG101Accepted(boardHeader(32, 8, 32));
  expectG101Accepted(boardHeader(32, 8, 16), {.prgRamBytes = 0});
  expectG101Accepted(boardHeader(32, 8, 16), {.mirroring = Mirroring::Vertical});
  expectG101Accepted(boardHeader(32, 8, 16), {.mirroring = Mirroring::Horizontal});
  expectG101Accepted(boardHeader(32, 8, 16),
                     {.submapper = 1, .mirroring = Mirroring::SingleScreenUpper});
  expectG101Accepted(boardHeader(32, 8, 16),
                     {.submapper = 1, .mirroring = Mirroring::SingleScreenLower});
  expectG101Accepted(boardNes2Header(32, 8, 16, 1));
  expectG101Accepted(boardNes2Header(32, 8, 16, 0));

  const Cartridge league = cartridgeOf(boardHeader(32, 8, 16), {.submapper = 1});
  EXPECT_EQ(league.mapper, 32);
  EXPECT_EQ(league.submapper, 1);
  EXPECT_EQ(league.prgRom.size(), 131072u);
  EXPECT_EQ(league.chrRom.size(), 131072u);
  EXPECT_EQ(league.chrRamBytes, 0u);
  EXPECT_EQ(league.prgRamBytes, 8192u);
  EXPECT_FALSE(league.battery);
  EXPECT_EQ(league.mirroring, Mirroring::Horizontal);
  const Cartridge sensei = cartridgeOf(boardHeader(32, 16, 16));
  EXPECT_EQ(sensei.prgRom.size(), 262144u);
  EXPECT_EQ(sensei.submapper, 0);
}

// Default 4; "INES Mapper 032", Banks, Mirroring Control; Phase 6 plan Z9.
TEST(G101Board, PowerOnMapsBankZeroUnderTheFixedLastTwoWithVerticalMirroring) {
  const G101 fresh{};
  EXPECT_EQ(fresh.prgBanks, (std::array<std::uint8_t, 2>{0, 0}));
  EXPECT_FALSE(fresh.prgMode);
  EXPECT_FALSE(fresh.horizontalMirroring);
  EXPECT_EQ(fresh.chrBanks, (std::array<std::uint8_t, 8>{}));

  Rig rig = imageFight();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_FALSE(irqAsserted(g101Of(rig)));
  EXPECT_EQ(audioLevel(g101Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig sensei = aiSensei();
  EXPECT_EQ(sensei.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(sensei.read(0xE000), (CpuAnswer{true, 31}));
}

// The board's RAM, which the chip does not decode: Image Fight keeps its map buffer at
// $6000-$7FFF, its stores there read back (the game's own accesses, 7.I's gate).
TEST(G101Board, TheBoardsRamAnswersSixThousandToEightThousand) {
  Rig rig = imageFight();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(rig.write(0x7DDE, 0x28));
  EXPECT_EQ(rig.prgRam[0x1DDE], 0x28);
  EXPECT_EQ(rig.read(0x7DDE), (CpuAnswer{true, 0x28}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 0}));
  const G101 before = g101Of(rig);
  EXPECT_TRUE(rig.write(0x7000, 0xFF));
  EXPECT_EQ(g101Of(rig), before) << "no register below $8000";
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));

  Rig bare(markedImage(boardHeader(32, 8, 16), 16, 128), {.prgRamBytes = 0});
  EXPECT_EQ(bare.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(bare.write(0x6000, 1));
  EXPECT_EQ(bare.read(0x7FFF), (CpuAnswer{false, 0x5A}));
}

// "INES Mapper 032", Banks, PRG Select 0, Mirroring Control, PRG Mode, PRG Select 1;
// "Mirroring", Memory Mirroring.
TEST(G101Board, ThePrgSelectsAndTheModeBitSwapTheFirstAndThirdWindows) {
  Rig rig = imageFight();
  EXPECT_TRUE(rig.write(0x8000, 5));
  EXPECT_EQ(g101Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  rig.write(0x8FFF, 6);
  EXPECT_EQ(rig.read(0x8000).second, 6) << "the mask $F000";
  rig.write(0x8000, 0x1F);
  EXPECT_EQ(g101Of(rig).prgBanks[0], 31);
  EXPECT_EQ(rig.read(0x8000).second, 15) << "31 in 16";
  rig.write(0x8000, 0xE5);
  EXPECT_EQ(g101Of(rig).prgBanks[0], 5) << "bits 4-0";
  EXPECT_EQ(rig.read(0x8000).second, 5);
  rig.write(0xA000, 7);
  EXPECT_EQ(g101Of(rig).prgBanks[1], 7);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF8}));
  rig.write(0xAFFF, 8);
  EXPECT_EQ(rig.read(0xA000).second, 8);
  rig.write(0xA000, 0x3F);
  EXPECT_EQ(g101Of(rig).prgBanks[1], 31);
  EXPECT_EQ(rig.read(0xA000).second, 15);
  rig.write(0x9000, 2);
  EXPECT_TRUE(g101Of(rig).prgMode);
  EXPECT_FALSE(g101Of(rig).horizontalMirroring);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 14})) << "the second-last bank";
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xFA}));
  EXPECT_EQ(rig.read(0xA000).second, 15);
  EXPECT_EQ(rig.read(0xE000).second, 15);
  rig.write(0x8000, 3);
  EXPECT_EQ(rig.read(0xC000).second, 3);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  rig.write(0x9000, 0);
  EXPECT_EQ(rig.read(0x8000).second, 3);
  EXPECT_EQ(rig.read(0xC000).second, 14);

  Rig sensei = aiSensei();
  sensei.write(0x8000, 0x1F);
  EXPECT_EQ(sensei.read(0x8000).second, 31);
  sensei.write(0x9000, 2);
  EXPECT_EQ(sensei.read(0x8000).second, 30);
  EXPECT_EQ(sensei.read(0xC000).second, 31);
  EXPECT_EQ(sensei.read(0xE000).second, 31);

  Rig small(markedImage(boardHeader(32, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 0);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000).second, 1);
  small.write(0x8000, 2);
  EXPECT_EQ(small.read(0x8000).second, 0) << "bank 2 wraps in 2";
  small.write(0x8000, 1);
  small.write(0x9000, 2);
  EXPECT_EQ(small.read(0x8000).second, 0) << "the second-last";
  EXPECT_EQ(small.read(0xC000).second, 1);
}

// "INES Mapper 032", Banks, CHR-ROM Bank Select and its table; "Mirroring", Memory Mirroring.
TEST(G101Board, TheChrRegistersBankEightKilobyteWindows) {
  Rig rig = imageFight();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  for (std::uint16_t i = 0; i < 8; ++i) {
    rig.write(static_cast<std::uint16_t>(0xB000 + i), static_cast<std::uint8_t>(10 + i));
  }
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{10, 11, 12, 13, 14, 15, 16, 17}));
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xF5);
  rig.write(0xB008, 20);
  EXPECT_EQ(rig.chr(0x0000), 20) << "the mask $F007: $B008 is $B000";
  rig.write(0xBFFF, 21);
  EXPECT_EQ(rig.chr(0x1C00), 21);
  rig.write(0xB7F2, 22);
  EXPECT_EQ(rig.chr(0x0800), 22);
  rig.write(0xB000, 0x85);
  EXPECT_EQ(rig.chr(0x0000), 5) << "133 in 128";
  rig.write(0xB000, 0xFF);
  EXPECT_EQ(rig.chr(0x0000), 0x7F);
  EXPECT_EQ(rig.chr(0x03FF), 0x80);

  Rig wide(markedImage(boardHeader(32, 8, 32), 16, 256));
  wide.write(0xB000, 0xFF);
  EXPECT_EQ(wide.chr(0x0000), 0xFF);
  EXPECT_EQ(wide.chr(0x0001), 0);
}

// Found 5 and 6; "INES Mapper 032", Mirroring Control, PRG Mode; "Mirroring", Vertical,
// Horizontal; "Cartridge connector", CIRAM A10 and /CE.
TEST(G101Board, TheMirroringBitDrivesCiramA10) {
  Rig rig = imageFight();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  rig.write(0x9000, 1);
  EXPECT_TRUE(g101Of(rig).horizontalMirroring);
  EXPECT_FALSE(g101Of(rig).prgMode);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  rig.write(0x9000, 3);
  EXPECT_TRUE(g101Of(rig).horizontalMirroring);
  EXPECT_TRUE(g101Of(rig).prgMode);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 14}));
  rig.write(0x9000, 2);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0x9FFF, 1);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal) << "$9FFF is $9000";
  EXPECT_EQ(lines(rig), kHorizontalLines);
  rig.write(0x9000, 0xFC);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical) << "bits 7-2 dropped";
  EXPECT_FALSE(g101Of(rig).prgMode);
  EXPECT_EQ(lines(rig), kVerticalLines);
  expectCiramEnables(rig);

  const G101 before = g101Of(rig);
  EXPECT_TRUE(rig.write(0xC000, 1));
  EXPECT_TRUE(rig.write(0xD000, 1));
  EXPECT_TRUE(rig.write(0xE000, 1));
  EXPECT_TRUE(rig.write(0xF000, 1));
  EXPECT_EQ(g101Of(rig), before);
}

// Defaults 2 and 3; "INES Mapper 032", Notes; "NES 2.0 submappers", 032: 1.
TEST(G101Board, MajorLeagueTiesCiramA10HighAndIgnoresTheModeRegister) {
  Rig rig = majorLeague();
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_TRUE(pins.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2400).second.ciramA10);
  rig.write(0x9000, 0);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_FALSE(g101Of(rig).prgMode);
  EXPECT_FALSE(g101Of(rig).horizontalMirroring);
  rig.write(0x9000, 3);
  EXPECT_FALSE(g101Of(rig).prgMode);
  EXPECT_FALSE(g101Of(rig).horizontalMirroring);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  rig.write(0x8000, 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  rig.write(0x9000, 2);
  EXPECT_EQ(rig.read(0x8000).second, 5) << "the mode fixed at 0";
  EXPECT_EQ(rig.read(0xC000).second, 14);
  rig.write(0xB000, 9);
  EXPECT_EQ(rig.chr(0x0000), 9);

  Rig lower(markedImage(boardHeader(32, 8, 16), 16, 128),
            {.submapper = 1, .mirroring = Mirroring::SingleScreenLower});
  EXPECT_EQ(lines(lower), kHighLines) << "the config's value not consulted";

  Rig live = imageFight();
  live.write(0x9000, 3);
  EXPECT_EQ(boardMirroring(live.board, live.c), Mirroring::Horizontal);
  EXPECT_EQ(live.read(0x8000).second, 14);
}

// "INES Mapper 032", Registers.
TEST(G101Board, TheBoardIsAValue) {
  EXPECT_EQ(G101{}, G101{});
  EXPECT_NE((G101{.prgBanks = {1, 0}}), G101{});
  EXPECT_NE((G101{.prgBanks = {0, 1}}), G101{});
  EXPECT_NE(G101{.prgMode = true}, G101{});
  EXPECT_NE(G101{.horizontalMirroring = true}, G101{});
  EXPECT_NE((G101{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), G101{});
  EXPECT_FALSE(irqAsserted(G101{}));
  EXPECT_EQ(audioLevel(G101{}), 0);

  Rig rig = imageFight();
  rig.write(0x8000, 5);
  rig.write(0x9000, 3);
  rig.write(0xB003, 9);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  const G101& held = g101Of(copy);
  EXPECT_EQ(held.prgBanks[0], 5);
  EXPECT_TRUE(held.prgMode);
  EXPECT_TRUE(held.horizontalMirroring);
  EXPECT_EQ(held.chrBanks[3], 9);
}

// ---- Ss88006Board ----

// "INES Mapper 018", the infobox, Banks; "iNES", Flags 6; "NES 2.0", byte 8.
TEST(Ss88006Board, BoardForRefusals) {
  const std::string prg = "SS88006 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(18, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(18, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(18, 64, 16)), prg + "1048576 bytes");
  const std::string chr =
      "SS88006 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(18, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(18, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(18, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(18, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(18, 8, 16), {.prgRamBytes = 2048}),
            "SS88006 carries 8 KB of PRG RAM or none; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(18, 8, 16), {.prgRamBytes = 16384}),
            "SS88006 carries 8 KB of PRG RAM or none; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(18, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "SS88006 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 18,
                                .alternativeNametables = true})),
            "SS88006 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  EXPECT_EQ(refusal(boardNes2Header(18, 8, 16, 1)),
            "no submapper of mapper 18 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(18, 8, 16), {.submapper = 3}),
            "no submapper of mapper 18 is defined; the header names 3");
}

// Found 1; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8 and 10.
TEST(Ss88006Board, BoardForAcceptsEveryShape) {
  expectSs88006Accepted(boardHeader(18, 8, 16));
  expectSs88006Accepted(boardHeader(18, 8, 16, false, true));
  expectSs88006Accepted(boardHeader(18, 16, 16));
  expectSs88006Accepted(boardHeader(18, 8, 32));
  expectSs88006Accepted(boardHeader(18, 1, 1));
  expectSs88006Accepted(boardHeader(18, 32, 16));
  expectSs88006Accepted(boardHeader(18, 8, 16), {.prgRamBytes = 0});
  expectSs88006Accepted(boardHeader(18, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectSs88006Accepted(boardHeader(18, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectSs88006Accepted(boardHeader(18, 8, 16), {.mirroring = Mirroring::Vertical});
  expectSs88006Accepted(boardNes2Header(18, 8, 16, 0));
  expectSs88006Accepted(boardNes2Header(18, 8, 16, 0, 0, 7, true));

  const Cartridge jaja = cartridgeOf(boardHeader(18, 8, 16, false, true));
  EXPECT_EQ(jaja.mapper, 18);
  EXPECT_EQ(jaja.submapper, 0);
  EXPECT_EQ(jaja.prgRom.size(), 131072u);
  EXPECT_EQ(jaja.chrRom.size(), 131072u);
  EXPECT_EQ(jaja.chrRamBytes, 0u);
  EXPECT_EQ(jaja.prgRamBytes, 8192u);
  EXPECT_TRUE(jaja.battery);
  EXPECT_EQ(jaja.mirroring, Mirroring::Horizontal);
  const Cartridge club = cartridgeOf(boardHeader(18, 8, 32));
  EXPECT_EQ(club.chrRom.size(), 262144u);
  EXPECT_FALSE(club.battery);
  const Cartridge moe = cartridgeOf(boardHeader(18, 16, 16));
  EXPECT_EQ(moe.prgRom.size(), 262144u);
}

// Default 4; Found 5; "INES Mapper 018", Banks, PRG RAM protect, IRQ counter size, Mirroring
// Control; Phase 6 plan Z9.
TEST(Ss88006Board, PowerOnMapsBankZeroUnderTheFixedLastWithTheRamDisabled) {
  const Ss88006 fresh{};
  EXPECT_EQ(fresh.prgBanks, (std::array<std::uint8_t, 3>{0, 0, 0}));
  EXPECT_FALSE(fresh.prgRamEnabled);
  EXPECT_FALSE(fresh.prgRamWritable);
  EXPECT_EQ(fresh.chrBanks, (std::array<std::uint8_t, 8>{}));
  EXPECT_EQ(fresh.irqReload, 0);
  EXPECT_EQ(fresh.irqCounter, 0);
  EXPECT_EQ(fresh.irqCounterSize, 0);
  EXPECT_EQ(fresh.nametable, 0);
  EXPECT_EQ(fresh.sound, 0);
  EXPECT_FALSE(fresh.irqEnabled);
  EXPECT_FALSE(fresh.irqPending);

  Rig rig = magicJohn();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal) << "Horizontal (A11)";
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(ss88006Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  cycles(rig, 100);
  EXPECT_EQ(ss88006Of(rig).irqCounter, 0) << "disabled";
  EXPECT_FALSE(ss88006Of(rig).irqPending);

  Rig moe = moePro();
  EXPECT_EQ(moe.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_EQ(moe.read(0xC000), (CpuAnswer{true, 0}));
}

// Found 4; "INES Mapper 018", the lead, Banks, PRG Select 0, PRG Select 1 and 2; Disch's Notes,
// Registers and PRG Setup; "Mirroring", Memory Mirroring.
TEST(Ss88006Board, ThePrgSelectsAreWrittenInTwoNibbles) {
  Rig rig = moePro();
  rig.write(0x8000, 0xA);
  EXPECT_EQ(ss88006Of(rig).prgBanks[0], 0x0A);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 10}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xF5}));
  rig.write(0x8001, 1);
  EXPECT_EQ(ss88006Of(rig).prgBanks[0], 0x1A);
  EXPECT_EQ(rig.read(0x8000).second, 26);
  rig.write(0x8001, 3);
  EXPECT_EQ(ss88006Of(rig).prgBanks[0], 0x3A);
  EXPECT_EQ(rig.read(0x8000).second, 26) << "58 in 32";
  rig.write(0x8001, 0xF);
  EXPECT_EQ(ss88006Of(rig).prgBanks[0], 0x3A) << "the byte's bits 3-2 dropped";
  rig.write(0x8000, 0xF5);
  EXPECT_EQ(ss88006Of(rig).prgBanks[0], 0x35) << "the byte's bits 7-4 not on the chip's lines";
  EXPECT_EQ(rig.read(0x8000).second, 21);
  rig.write(0x8FFC, 0);
  EXPECT_EQ(ss88006Of(rig).prgBanks[0], 0x30) << "$8FFC is $8000";
  EXPECT_EQ(rig.read(0x8000).second, 16);
  rig.write(0x8002, 7);
  rig.write(0x8003, 1);
  EXPECT_EQ(ss88006Of(rig).prgBanks[1], 0x17);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 23}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xE8}));
  rig.write(0x9000, 9);
  rig.write(0x9001, 0);
  EXPECT_EQ(ss88006Of(rig).prgBanks[2], 9);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 9}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF6}));
  rig.write(0x9FFD, 1);
  EXPECT_EQ(ss88006Of(rig).prgBanks[2], 0x19) << "$9FFD is $9001";
  EXPECT_EQ(rig.read(0xC000).second, 25);
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  const Ss88006 before = ss88006Of(rig);
  EXPECT_TRUE(rig.write(0x9003, 0xF));
  EXPECT_EQ(ss88006Of(rig), before) << "nothing lands at $9003";

  Rig small(markedImage(boardHeader(18, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 0);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000).second, 1);
  small.write(0x8000, 2);
  EXPECT_EQ(small.read(0x8000).second, 0) << "bank 2 wraps in 2";
  small.write(0x9000, 3);
  EXPECT_EQ(small.read(0xC000).second, 1);
}

// Found 4; "INES Mapper 018", CHR Select 0, CHR Selects 1…7 and its table; Disch's Notes, CHR
// Setup; "Mirroring", Memory Mirroring.
TEST(Ss88006Board, TheChrSelectsAreWrittenInTwoNibbles) {
  Rig rig = magicJohn();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  rig.write(0xA000, 0xC);
  rig.write(0xA001, 5);
  EXPECT_EQ(ss88006Of(rig).chrBanks[0], 0x5C);
  EXPECT_EQ(rig.chr(0x0000), 92);
  EXPECT_EQ(rig.chr(0x03FF), 0xA3);
  const std::array<std::uint16_t, 7> lows{0xA002, 0xB000, 0xB002, 0xC000, 0xC002, 0xD000, 0xD002};
  for (std::size_t i = 0; i < lows.size(); ++i) {
    rig.write(lows[i], static_cast<std::uint8_t>(i + 1));
    rig.write(static_cast<std::uint16_t>(lows[i] + 1), 0);
    EXPECT_EQ(std::size_t{ss88006Of(rig).chrBanks[i + 1]}, i + 1);
  }
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{92, 1, 2, 3, 4, 5, 6, 7}));
  rig.write(0xA001, 0xF);
  EXPECT_EQ(ss88006Of(rig).chrBanks[0], 0xFC);
  EXPECT_EQ(rig.chr(0x0000), 124) << "252 in 128";
  EXPECT_EQ(rig.chr(0x03FF), 0x83);
  rig.write(0xA000, 0xAF);
  EXPECT_EQ(ss88006Of(rig).chrBanks[0], 0xFF) << "the byte's bits 3-0";
  EXPECT_EQ(rig.chr(0x0000), 127);
  rig.write(0xDFFF, 9);
  EXPECT_EQ(ss88006Of(rig).chrBanks[7], 0x97) << "$DFFF is $D003, the high nibble";
  EXPECT_EQ(rig.chr(0x1C00), 23) << "151 in 128";

  Rig club = toukon();
  club.write(0xA000, 0xF);
  club.write(0xA001, 0xF);
  EXPECT_EQ(club.chr(0x0000), 0xFF);
  EXPECT_EQ(club.chr(0x0001), 0);
}

// Default 6; "INES Mapper 018", Banks, PRG RAM protect; "MMC3", PRG RAM protect.
TEST(Ss88006Board, ThePrgRamFollowsTheProtectRegistersTwoBits) {
  Rig rig = jajamaru();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  rig.write(0x9002, 1);
  EXPECT_TRUE(ss88006Of(rig).prgRamEnabled);
  EXPECT_FALSE(ss88006Of(rig).prgRamWritable);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0) << "the write denied";
  rig.write(0x9002, 3);
  EXPECT_TRUE(ss88006Of(rig).prgRamWritable);
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  rig.write(0x7FFF, 0x42);
  EXPECT_EQ(rig.prgRam[8191], 0x42);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{true, 0}));
  rig.write(0x9002, 2);
  EXPECT_FALSE(ss88006Of(rig).prgRamEnabled);
  EXPECT_TRUE(ss88006Of(rig).prgRamWritable);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 0x99));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  rig.write(0x9002, 0xFD);
  EXPECT_TRUE(ss88006Of(rig).prgRamEnabled);
  EXPECT_FALSE(ss88006Of(rig).prgRamWritable);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(rig.write(0x6000, 0x99));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  rig.write(0x9FFE, 3);
  rig.write(0x6000, 0x99);
  EXPECT_EQ(rig.prgRam[0], 0x99) << "$9FFE is $9002";
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));

  Rig bare(markedImage(boardHeader(18, 8, 16), 16, 128), {.prgRamBytes = 0});
  bare.write(0x9002, 3);
  EXPECT_EQ(bare.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(bare.write(0x6000, 1));
}

// Found 5; "INES Mapper 018", Mirroring Control; "Mirroring", Horizontal, Vertical,
// Single-Screen; "Cartridge connector", CIRAM A10 and /CE.
TEST(Ss88006Board, TheMirroringRegisterSelectsFourArrangements) {
  Rig rig = magicJohn();
  rig.write(0xF002, 0);
  EXPECT_EQ(ss88006Of(rig).nametable, 0);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  rig.write(0xF002, 1);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  rig.write(0xF002, 2);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  expectCiramEnables(rig);
  rig.write(0xF002, 3);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  expectCiramEnables(rig);
  rig.write(0xF002, 0xFE);
  EXPECT_EQ(ss88006Of(rig).nametable, 2) << "bits 1-0";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_EQ(lines(rig), kLowLines);
  rig.write(0xFFFE, 1);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical) << "$FFFE is $F002";
  EXPECT_EQ(lines(rig), kVerticalLines);
}

// "INES Mapper 018", IRQ reload value, IRQ reload, IRQ counter size; Disch's Notes, IRQ.
TEST(Ss88006Board, TheReloadValueIsWrittenInFourNibblesAndTheReloadRegisterLoadsItWhole) {
  Rig rig = magicJohn();
  rig.write(0xE000, 0xF);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0x000F);
  rig.write(0xE001, 0xE);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0x00EF);
  rig.write(0xE002, 0xD);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0x0DEF);
  rig.write(0xE003, 0xC);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0xCDEF);
  rig.write(0xE000, 0xA5);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0xCDE5) << "the byte's bits 3-0";
  rig.write(0xEFFC, 1);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0xCDE1) << "$EFFC is $E000";
  rig.write(0xEFFF, 0);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0x0DE1) << "$EFFF is $E003";
  EXPECT_EQ(ss88006Of(rig).irqCounter, 0);
  rig.write(0xF000, 0);
  EXPECT_EQ(ss88006Of(rig).irqCounter, 0x0DE1);
  EXPECT_FALSE(ss88006Of(rig).irqPending);
  EXPECT_FALSE(ss88006Of(rig).irqEnabled);
  rig.write(0xFFFC, 0x55);
  EXPECT_EQ(ss88006Of(rig).irqCounter, 0x0DE1) << "any write, any byte";
  rig.write(0xE000, 0);
  EXPECT_EQ(ss88006Of(rig).irqReload, 0x0DE0);
  EXPECT_EQ(ss88006Of(rig).irqCounter, 0x0DE1) << "unchanged until the next reload";
  cycles(rig, 10);
  EXPECT_EQ(ss88006Of(rig).irqCounter, 0x0DE1) << "disabled";
  rig.write(0xF001, 1);
  EXPECT_TRUE(ss88006Of(rig).irqEnabled);
  EXPECT_EQ(ss88006Of(rig).irqCounterSize, 0);
  cycles(rig, 1);
  EXPECT_EQ(ss88006Of(rig).irqCounter, 0x0DE0);
  rig.write(0xF001, 0x0F);
  EXPECT_TRUE(ss88006Of(rig).irqEnabled);
  EXPECT_EQ(ss88006Of(rig).irqCounterSize, 7);
  rig.write(0xF001, 0xE0);
  EXPECT_FALSE(ss88006Of(rig).irqEnabled) << "the byte's bits 7-4 not on the chip's lines";
  EXPECT_EQ(ss88006Of(rig).irqCounterSize, 0);
}

// W5; default 7; "INES Mapper 018", IRQ reload, IRQ counter size: "When enabled, the counter
// counts down"; Disch's Notes, IRQ: "When it wraps, an IRQ is generated", "Any write to $F000 or
// $F001 will acknowledge the IRQ".
TEST(Ss88006Board, TheCounterCountsDownEveryCycleAndTripsAtThePassFromZero) {
  Rig rig = magicJohn();
  const auto counter = [&rig] { return ss88006Of(rig).irqCounter; };
  const auto pending = [&rig] { return ss88006Of(rig).irqPending; };
  rig.write(0xE000, 3);  // P1
  rig.write(0xF000, 0);  // P2
  EXPECT_EQ(counter(), 3);
  EXPECT_FALSE(pending());
  rig.write(0xF001, 1);  // P3: the step at its start ran disabled
  EXPECT_TRUE(ss88006Of(rig).irqEnabled);
  EXPECT_EQ(counter(), 3);
  cycles(rig, 1);  // P4
  EXPECT_EQ(counter(), 2);
  cycles(rig, 1);  // P5
  EXPECT_EQ(counter(), 1);
  cycles(rig, 1);  // P6
  EXPECT_EQ(counter(), 0);
  EXPECT_FALSE(pending());
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  cycles(rig, 1);  // P7
  EXPECT_EQ(counter(), 0xFFFF);
  EXPECT_TRUE(pending());
  EXPECT_TRUE(irqAsserted(ss88006Of(rig)));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 1);  // P8
  EXPECT_EQ(counter(), 0xFFFE);
  EXPECT_TRUE(pending()) << "held";
  rig.write(0xF001, 1);  // P9: the step before the access
  EXPECT_EQ(counter(), 0xFFFD);
  EXPECT_FALSE(pending());
  EXPECT_TRUE(ss88006Of(rig).irqEnabled);
  cycles(rig, 1);  // P10
  EXPECT_EQ(counter(), 0xFFFC);
  EXPECT_FALSE(pending());
  rig.write(0xF001, 0);  // P11
  EXPECT_EQ(counter(), 0xFFFB);
  EXPECT_FALSE(ss88006Of(rig).irqEnabled);
  EXPECT_FALSE(pending());
  cycles(rig, 5);  // P12-P16
  EXPECT_EQ(counter(), 0xFFFB) << "standing";
  rig.write(0xF000, 0);  // P17: the step ran disabled; all sixteen bits copied
  EXPECT_EQ(counter(), 3);
  EXPECT_FALSE(pending());
  rig.write(0xF001, 1);  // P18
  EXPECT_TRUE(ss88006Of(rig).irqEnabled);
  EXPECT_EQ(counter(), 3);
  cycles(rig, 1);  // P19
  EXPECT_EQ(counter(), 2);
  cycles(rig, 1);  // P20
  EXPECT_EQ(counter(), 1);
  cycles(rig, 1);  // P21
  EXPECT_EQ(counter(), 0);
  cycles(rig, 1);  // P22
  EXPECT_EQ(counter(), 0xFFFF);
  EXPECT_TRUE(pending());
  rig.write(0xF000, 0);  // P23: the step to $FFFE, then the reload
  EXPECT_EQ(counter(), 3);
  EXPECT_FALSE(pending());
  cycles(rig, 1);  // P24
  EXPECT_EQ(counter(), 2);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));  // P25: a read is a presentation
  EXPECT_EQ(counter(), 1);
  (void)rig.ppuRead(0x0000);
  (void)rig.present(0x1000);
  EXPECT_EQ(counter(), 1) << "the PPU moves nothing";
  EXPECT_EQ(rig.presented, 25);

  Rig zero = magicJohn();
  zero.write(0xF000, 0);
  zero.write(0xF001, 1);
  cycles(zero, 1);
  EXPECT_EQ(ss88006Of(zero).irqCounter, 0xFFFF) << "the pass from zero at once";
  EXPECT_TRUE(ss88006Of(zero).irqPending);

  Rig top = magicJohn();
  top.write(0xE003, 0xF);
  top.write(0xE002, 0xF);
  top.write(0xE001, 0xF);
  top.write(0xE000, 0xF);
  EXPECT_EQ(ss88006Of(top).irqReload, 0xFFFF);
  top.write(0xF000, 0);
  top.write(0xF001, 1);
  cycles(top, 1);
  EXPECT_EQ(ss88006Of(top).irqCounter, 0xFFFE) << "the counter counts down";
  EXPECT_FALSE(ss88006Of(top).irqPending);
}

// The reload value written through $E000-$E003 and loaded by $F000, then the control byte.
void loadCounter(Rig& rig, std::uint16_t reload, std::uint8_t control) {
  for (std::uint16_t i = 0; i < 4; ++i) {
    rig.write(static_cast<std::uint16_t>(0xE000 + i),
              static_cast<std::uint8_t>((reload >> (4 * i)) & 0xF));
  }
  ASSERT_EQ(ss88006Of(rig).irqReload, reload);
  rig.write(0xF000, 0);
  ASSERT_EQ(ss88006Of(rig).irqCounter, reload);
  rig.write(0xF001, control);
}

// Default 7; "INES Mapper 018", IRQ counter size: "F overrides E overrides T. If none are set,
// the counter is 16 bits wide"; Disch's Notes, IRQ: "%000 = 16 bits wide %001 = 12 bits wide %01x
// = 8 bits wide %1xx = 4 bits wide", "the high bits are not altered by IRQ counter clocking", the
// $1232 example, "full 16 bits are copied, regardless of current 'S' value".
TEST(Ss88006Board, TheCounterWidthsKeepTheBitsAbove) {
  {
    Rig rig = magicJohn();
    loadCounter(rig, 0x1232, 9);
    EXPECT_TRUE(ss88006Of(rig).irqEnabled);
    EXPECT_EQ(ss88006Of(rig).irqCounterSize, 4);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1231);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1230);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x123F);
    EXPECT_TRUE(ss88006Of(rig).irqPending);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x123E);
    EXPECT_TRUE(ss88006Of(rig).irqPending);
    cycles(rig, 14);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1230);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x123F);
    EXPECT_TRUE(ss88006Of(rig).irqPending);
    rig.write(0xF001, 9);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x123E);
    EXPECT_FALSE(ss88006Of(rig).irqPending);
    rig.write(0xE002, 5);
    EXPECT_EQ(ss88006Of(rig).irqReload, 0x1532);
    rig.write(0xF000, 0);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1532) << "all sixteen bits whatever the width";
  }
  {
    Rig rig = magicJohn();
    loadCounter(rig, 0x1201, 5);
    EXPECT_EQ(ss88006Of(rig).irqCounterSize, 2);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1200);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x12FF);
    EXPECT_TRUE(ss88006Of(rig).irqPending);
    cycles(rig, 255);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1200);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x12FF);
  }
  {
    Rig rig = magicJohn();
    loadCounter(rig, 0x1001, 3);
    EXPECT_EQ(ss88006Of(rig).irqCounterSize, 1);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1000);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1FFF);
    EXPECT_TRUE(ss88006Of(rig).irqPending);
  }
  // The priority: two cycles after each control write from $1001.
  const std::array<std::pair<std::uint8_t, std::uint16_t>, 6> priority{{
      {0xF, 0x100F},  // size 7: F
      {0x7, 0x10FF},  // size 3: E
      {0xB, 0x100F},  // size 5: F over T
      {0xD, 0x100F},  // size 6: F over E
      {0x3, 0x1FFF},  // size 1: T
      {0x1, 0x0FFF},  // size 0: sixteen bits
  }};
  for (const auto& [control, after] : priority) {
    Rig rig = magicJohn();
    loadCounter(rig, 0x1001, control);
    cycles(rig, 2);
    EXPECT_EQ(ss88006Of(rig).irqCounter, after) << "control " << int{control};
  }
  {
    Rig rig = magicJohn();
    loadCounter(rig, 0x1232, 1);
    cycles(rig, 2);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1230);
    rig.write(0xF001, 9);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x122F) << "the step in sixteen bits";
    EXPECT_EQ(ss88006Of(rig).irqCounterSize, 4);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x122E);
    cycles(rig, 14);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x1220);
    cycles(rig, 1);
    EXPECT_EQ(ss88006Of(rig).irqCounter, 0x122F) << "the high bits keep $122";
    EXPECT_TRUE(ss88006Of(rig).irqPending);
  }
}

// Found 4; default 5; W12; "INES Mapper 018", the infobox: "Audio No"; Expansion sound.
TEST(Ss88006Board, TheSoundRegisterIsLatchedAndDrivesNothing) {
  Rig rig = magicJohn();
  rig.write(0x8000, 3);
  rig.write(0xF002, 1);
  rig.write(0xE000, 7);
  rig.write(0xF000, 0);
  rig.write(0xF001, 1);
  const auto unmoved = [&rig](std::uint16_t counter) {
    EXPECT_EQ(ss88006Of(rig).irqCounter, counter);
    EXPECT_EQ(ss88006Of(rig).prgBanks[0], 3);
    EXPECT_EQ(ss88006Of(rig).nametable, 1);
  };
  EXPECT_TRUE(rig.write(0xF003, 0xA7));
  EXPECT_EQ(ss88006Of(rig).sound, 0xA7) << "the byte whole";
  EXPECT_EQ(audioLevel(ss88006Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  unmoved(6);
  cycles(rig, 100);
  EXPECT_EQ(audioLevel(ss88006Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  rig.write(0xF001, 0);
  rig.write(0xFFFF, 1);
  EXPECT_EQ(ss88006Of(rig).sound, 1) << "$FFFF is $F003";
  rig.write(0xF003, 0);
  EXPECT_EQ(ss88006Of(rig).sound, 0);
  unmoved(0xFFA1);
}

// "INES Mapper 018", Registers.
TEST(Ss88006Board, TheBoardIsAValue) {
  EXPECT_EQ(Ss88006{}, Ss88006{});
  EXPECT_NE((Ss88006{.prgBanks = {1, 0, 0}}), Ss88006{});
  EXPECT_NE((Ss88006{.prgBanks = {0, 0, 1}}), Ss88006{});
  EXPECT_NE(Ss88006{.prgRamEnabled = true}, Ss88006{});
  EXPECT_NE(Ss88006{.prgRamWritable = true}, Ss88006{});
  EXPECT_NE((Ss88006{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), Ss88006{});
  EXPECT_NE(Ss88006{.irqReload = 1}, Ss88006{});
  EXPECT_NE(Ss88006{.irqCounter = 1}, Ss88006{});
  EXPECT_NE(Ss88006{.irqEnabled = true}, Ss88006{});
  EXPECT_NE(Ss88006{.irqCounterSize = 1}, Ss88006{});
  EXPECT_NE(Ss88006{.irqPending = true}, Ss88006{});
  EXPECT_NE(Ss88006{.nametable = 1}, Ss88006{});
  EXPECT_NE(Ss88006{.sound = 1}, Ss88006{});
  EXPECT_TRUE(irqAsserted(Ss88006{.irqPending = true}));
  EXPECT_FALSE(irqAsserted(Ss88006{}));
  EXPECT_EQ(audioLevel(Ss88006{}), 0);

  Rig rig = magicJohn();
  rig.write(0xE000, 5);
  rig.write(0xF000, 0);
  rig.write(0xF001, 1);
  cycles(rig, 3);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(ss88006Of(copy).irqCounter, 2);
  EXPECT_EQ(ss88006Of(copy).irqReload, 5);
}

// ---- Tc0190Board ----

// "INES Mapper 033", Disch's notes, the note on the 2 KB banks; "iNES", Flags 6; "NES 2.0", byte
// 8.
TEST(Tc0190Board, BoardForRefusals) {
  const std::string prg = "TC0190 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(33, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(33, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(33, 64, 16)), prg + "1048576 bytes");
  const std::string chr = "TC0190 carries 8 to 512 KB of CHR ROM in 2 KB and 1 KB banks and no "
                          "CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(33, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(33, 8, 128)), chr + "1048576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(33, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(33, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(33, 8, 16), {.prgRamBytes = 2048}),
            "TC0190 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(33, 8, 16), {.prgRamBytes = 16384}),
            "TC0190 carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(33, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "TC0190 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 33,
                                .alternativeNametables = true})),
            "TC0190 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "TC0190 has no single-screen wiring; its mirroring bit selects the two arrangements";
  EXPECT_EQ(refusal(boardHeader(33, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(33, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(33, 8, 16, 1)),
            "no submapper of mapper 33 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(33, 8, 16), {.submapper = 2}),
            "no submapper of mapper 33 is defined; the header names 2");
}

// Found 1; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", byte 8.
TEST(Tc0190Board, BoardForAcceptsEveryShape) {
  expectTc0190Accepted(boardHeader(33, 8, 16));
  expectTc0190Accepted(boardHeader(33, 16, 16));
  expectTc0190Accepted(boardHeader(33, 8, 32));
  expectTc0190Accepted(boardHeader(33, 16, 32));
  expectTc0190Accepted(boardHeader(33, 8, 16, true));
  expectTc0190Accepted(boardHeader(33, 1, 1));
  expectTc0190Accepted(boardHeader(33, 32, 64));
  expectTc0190Accepted(boardHeader(33, 8, 16), {.prgRamBytes = 0});
  expectTc0190Accepted(boardHeader(33, 8, 16), {.mirroring = Mirroring::Vertical});
  expectTc0190Accepted(boardNes2Header(33, 8, 16, 0));

  const Cartridge insector = cartridgeOf(boardHeader(33, 8, 16));
  EXPECT_EQ(insector.mapper, 33);
  EXPECT_EQ(insector.submapper, 0);
  EXPECT_EQ(insector.prgRom.size(), 131072u);
  EXPECT_EQ(insector.chrRom.size(), 131072u);
  EXPECT_EQ(insector.chrRamBytes, 0u);
  EXPECT_EQ(insector.prgRamBytes, 8192u);
  EXPECT_FALSE(insector.battery);
  EXPECT_EQ(insector.mirroring, Mirroring::Horizontal);
  const Cartridge third = cartridgeOf(boardHeader(33, 16, 32));
  EXPECT_EQ(third.prgRom.size(), 262144u);
  EXPECT_EQ(third.chrRom.size(), 262144u);
}

// Default 4; "INES Mapper 033", Disch's notes: Registers, PRG Setup, CHR Setup; Phase 6 plan
// Z9.
TEST(Tc0190Board, PowerOnMapsBankZeroUnderTheFixedLastTwoWithVerticalMirroring) {
  const Tc0190 fresh{};
  EXPECT_EQ(fresh.prgBanks, (std::array<std::uint8_t, 2>{0, 0}));
  EXPECT_FALSE(fresh.horizontalMirroring);
  EXPECT_EQ(fresh.chrBanks, (std::array<std::uint8_t, 6>{}));

  Rig rig = insectorX();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{0, 1, 0, 1, 0, 0, 0, 0}))
      << "2 KB bank 0 is 1 KB banks 0 and 1";
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x07FF), 0xFE) << "the second kilobyte of 2 KB bank 0";
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_FALSE(irqAsserted(tc0190Of(rig)));
  EXPECT_EQ(audioLevel(tc0190Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig third = bakushou3();
  EXPECT_EQ(third.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(third.read(0xE000), (CpuAnswer{true, 31}));
}

// Found 6; default 10; "INES Mapper 033", Disch's notes: "Range,Mask: $8000-BFFF, $A003",
// Registers, PRG Setup; "Mirroring", Memory Mirroring.
TEST(Tc0190Board, ThePrgSelectsBankUnderTheFixedLastTwo) {
  Rig rig = bakushou3();
  rig.write(0x8000, 5);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 5);
  EXPECT_FALSE(tc0190Of(rig).horizontalMirroring);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  rig.write(0x8001, 7);
  EXPECT_EQ(tc0190Of(rig).prgBanks[1], 7);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF8}));
  rig.write(0x8000, 0x3F);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 63);
  EXPECT_EQ(rig.read(0x8000).second, 31) << "63 in 32";
  rig.write(0x8001, 0xFF);
  EXPECT_EQ(tc0190Of(rig).prgBanks[1], 63) << "bits 7-6 dropped";
  EXPECT_FALSE(tc0190Of(rig).horizontalMirroring);
  EXPECT_EQ(rig.read(0xA000).second, 31);
  rig.write(0x8000, 0x45);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 5);
  EXPECT_TRUE(tc0190Of(rig).horizontalMirroring);
  rig.write(0x8000, 0x85);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 5);
  EXPECT_FALSE(tc0190Of(rig).horizontalMirroring) << "bit 7 dropped";
  rig.write(0x9000, 6);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 6) << "$9000 is $8000, the mask $A003";
  rig.write(0x8004, 8);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 8) << "bits 11-2 not read";
  rig.write(0x9FFD, 9);
  EXPECT_EQ(tc0190Of(rig).prgBanks[1], 9) << "$9FFD is $8001";
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  const Tc0190 before = tc0190Of(rig);
  EXPECT_TRUE(rig.write(0xC000, 1));
  EXPECT_TRUE(rig.write(0xC001, 2));
  EXPECT_TRUE(rig.write(0xC002, 3));
  EXPECT_TRUE(rig.write(0xC003, 4));
  EXPECT_TRUE(rig.write(0xE000, 0x40));
  EXPECT_TRUE(rig.write(0xFFFF, 0xFF));
  EXPECT_EQ(tc0190Of(rig), before) << "nothing lands above $BFFF";

  Rig small(markedImage(boardHeader(33, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 0);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000).second, 1);
  small.write(0x8000, 2);
  EXPECT_EQ(small.read(0x8000).second, 0) << "bank 2 wraps in 2";
}

// "INES Mapper 033", Disch's notes: Registers, CHR Setup; the note on the 2 KB banks: "do not
// drop the LSB", "the MSB of the register is implemented", "limited to the first 256 KiB";
// "Mirroring", Memory Mirroring.
TEST(Tc0190Board, TheTwoKilobyteRegistersKeepTheirWholeByte) {
  Rig rig = insectorX();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  rig.write(0x8002, 5);
  EXPECT_EQ(tc0190Of(rig).chrBanks[0], 5);
  EXPECT_EQ(rig.chr(0x0000), 10) << "2 KB bank 5 is 1 KB banks 10 and 11, the low bit kept";
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x0400), 11);
  EXPECT_EQ(rig.chr(0x03FF), 0xF5);
  EXPECT_EQ(rig.chr(0x07FF), 0xF4);
  rig.write(0x8003, 6);
  EXPECT_EQ(rig.chr(0x0800), 12);
  EXPECT_EQ(rig.chr(0x0C00), 13);
  rig.write(0xA000, 20);
  EXPECT_EQ(rig.chr(0x1000), 20);
  rig.write(0xA001, 21);
  EXPECT_EQ(rig.chr(0x1400), 21);
  rig.write(0xA002, 22);
  EXPECT_EQ(rig.chr(0x1800), 22);
  rig.write(0xA003, 23);
  EXPECT_EQ(rig.chr(0x1C00), 23);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{10, 11, 12, 13, 20, 21, 22, 23}));
  rig.write(0x8002, 0xFF);
  EXPECT_EQ(tc0190Of(rig).chrBanks[0], 255);
  EXPECT_EQ(rig.chr(0x0000), 126) << "255 in 64 is 63";
  EXPECT_EQ(rig.chr(0x0400), 127);
  rig.write(0xA000, 0xFF);
  EXPECT_EQ(rig.chr(0x1000), 127) << "255 in 128";
  rig.write(0xB002, 30);
  EXPECT_EQ(tc0190Of(rig).chrBanks[4], 30) << "$B002 is $A002";
  EXPECT_EQ(rig.chr(0x1800), 30);
  rig.write(0x9002, 7);
  EXPECT_EQ(tc0190Of(rig).chrBanks[0], 7) << "$9002 is $8002";
  EXPECT_EQ(rig.chr(0x0000), 14);

  Rig wide = wideChr();
  wide.write(0x8002, 0xFF);
  EXPECT_EQ(wide.chr(0x0000), 0xFE) << "2 KB bank 255 is 1 KB banks 510 and 511";
  EXPECT_EQ(wide.chr(0x0001), 1);
  EXPECT_EQ(wide.chr(0x0400), 0xFF);
  EXPECT_EQ(wide.chr(0x0401), 1);
  wide.write(0x8003, 0x80);
  EXPECT_EQ(wide.chr(0x0800), 0) << "bank 256, the register's bit 7";
  EXPECT_EQ(wide.chr(0x0801), 1);
  EXPECT_EQ(wide.chr(0x0C00), 1);
  EXPECT_EQ(wide.chr(0x0C01), 1);
  wide.write(0xA000, 0xFF);
  EXPECT_EQ(wide.chr(0x1000), 0xFF) << "the 1 KB registers reach the first 256 KB";
  EXPECT_EQ(wide.chr(0x1001), 0);
  wide.write(0xA003, 0);
  EXPECT_EQ(wide.chr(0x1C00), 0);
}

// Found 5; "INES Mapper 033", Disch's notes: "M = Mirroring (0=Vert, 1=Horz)"; "Mirroring",
// Vertical, Horizontal; "Cartridge connector", CIRAM A10 and /CE.
TEST(Tc0190Board, TheMirroringBitDrivesCiramA10) {
  Rig rig = insectorX();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  rig.write(0x8000, 0x40);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 0);
  expectCiramEnables(rig);
  rig.write(0x8000, 0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(lines(rig), kVerticalLines);
  rig.write(0x8000, 0x7F);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 63);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  rig.write(0x8000, 0xBF);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical) << "bit 7 dropped";
  EXPECT_EQ(tc0190Of(rig).prgBanks[0], 63);
  rig.write(0x8001, 0x40);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical) << "the bit is $8000's alone";
  EXPECT_EQ(lines(rig), kVerticalLines);
  expectCiramEnables(rig);

  Rig beta(markedImage(boardHeader(33, 8, 16, true), 16, 128));
  EXPECT_EQ(lines(beta), kVerticalLines);
  beta.write(0x8000, 0x40);
  EXPECT_EQ(boardMirroring(beta.board, beta.c), Mirroring::Horizontal)
      << "the header's bit not consulted";
}

// "INES Mapper 033", Registers.
TEST(Tc0190Board, TheBoardIsAValue) {
  EXPECT_EQ(Tc0190{}, Tc0190{});
  EXPECT_NE((Tc0190{.prgBanks = {1, 0}}), Tc0190{});
  EXPECT_NE((Tc0190{.prgBanks = {0, 1}}), Tc0190{});
  EXPECT_NE(Tc0190{.horizontalMirroring = true}, Tc0190{});
  EXPECT_NE((Tc0190{.chrBanks = {0, 0, 0, 0, 0, 1}}), Tc0190{});
  EXPECT_FALSE(irqAsserted(Tc0190{}));
  EXPECT_EQ(audioLevel(Tc0190{}), 0);

  Rig rig = insectorX();
  rig.write(0x8000, 0x45);
  rig.write(0x8002, 9);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  const Tc0190& held = tc0190Of(copy);
  EXPECT_EQ(held.prgBanks[0], 5);
  EXPECT_TRUE(held.horizontalMirroring);
  EXPECT_EQ(held.chrBanks[0], 9);
}

// ---- Ss88006Machine ----

// W5; Found 7; "INES Mapper 018", IRQ reload value, IRQ reload, IRQ counter size; Disch's Notes,
// IRQ; "CPU interrupts", Detailed interrupt behavior; "APU Frame Counter", bit 6.
TEST(Ss88006Machine, TheInterruptReachesTheCpu) {
  ASSERT_EQ(kIrqProgram.size(), 31u);
  ASSERT_EQ(kIrqHandler.size(), 6u);
  Nes m(NesConfig{.rom = irqImage()});
  const auto board = [&m]() -> const Ss88006& { return ss88006Of(m.state().board); };
  stepCycles(m, 41);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_EQ(board().irqCounterSize, 0);
  EXPECT_EQ(board().irqCounter, 0x0100);
  EXPECT_EQ(board().irqReload, 0x0100);
  EXPECT_FALSE(board().irqPending);
  stepCycles(m, 297 - 41);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_FALSE(board().irqPending);
  stepCycles(m, 1);  // 298
  EXPECT_EQ(board().irqCounter, 0xFFFF);
  EXPECT_TRUE(board().irqPending);
  stepCycles(m, 308 - 298);
  EXPECT_EQ(m.state().ram[5], 0);
  stepCycles(m, 313 - 308);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 316 - 313);
  EXPECT_TRUE(board().irqPending);
  stepCycles(m, 1);  // 317
  EXPECT_FALSE(board().irqPending);
  EXPECT_EQ(board().irqCounter, 0x0100);
  stepCycles(m, 587 - 317);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 591 - 587);
  EXPECT_FALSE(board().irqPending);
  EXPECT_EQ(board().irqCounter, 0x0100);
  (void)m.run((2000 - 591) * 12);
  EXPECT_EQ(m.state().ram[5], 7);
  EXPECT_FALSE(board().irqPending);
  EXPECT_EQ(board().irqCounter, 217) << "2217 - 2000, the store at 1961";
}

// ---- BoardsMachine ----

// Found 10; "Cartridge connector", the pin list.
TEST(BoardsMachine, ASnapshotCarriesEachBoardWithAnotherBoardsRefused) {
  Nes a(NesConfig{.rom = irqImage()});
  (void)a.run(320 * 12);
  EXPECT_EQ(ss88006Of(a.state().board).irqCounter, 253) << "573 - 320";
  EXPECT_FALSE(ss88006Of(a.state().board).irqPending);
  EXPECT_EQ(a.state().ram[5], 1);
  Nes a2(NesConfig{.rom = irqImage()});
  a2.restore(a.state());
  EXPECT_EQ(a2.state(), a.state());
  EXPECT_EQ(ss88006Of(a2.state().board), ss88006Of(a.state().board));
  stepCycles(a, 7);
  stepCycles(a2, 7);
  EXPECT_EQ(a2.state(), a.state());
  EXPECT_EQ(ss88006Of(a.state().board).irqCounter, 246);
  const Ss88006 running = ss88006Of(a.state().board);
  a.reset();
  EXPECT_EQ(ss88006Of(a.state().board), running) << "no reset line reaches the board";

  Nes b(NesConfig{.rom = irqImage()});
  (void)b.run(kFrame);
  (void)b.run(kFrame);
  (void)b.run(kFrame);
  Nes b2(NesConfig{.rom = irqImage()});
  stepCycles(b2, 1000);
  (void)b2.run(3 * kFrame - 12000);
  EXPECT_EQ(b2.state(), b.state());

  Nes g(NesConfig{.rom = g101Image()});
  (void)g.run(kFrame);
  EXPECT_EQ(g101Of(g.state().board), G101{}) << "the idle loop writes nothing";
  Nes g2(NesConfig{.rom = g101Image()});
  g2.restore(g.state());
  EXPECT_EQ(g2.state(), g.state());

  Nes t(NesConfig{.rom = tc0190Image()});
  (void)t.run(kFrame);
  EXPECT_EQ(tc0190Of(t.state().board), Tc0190{});

  Nes s(NesConfig{.rom = ss88006Image()});
  (void)s.run(kFrame);
  EXPECT_EQ(ss88006Of(s.state().board), Ss88006{});

  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(g, a.state()), refused);
  EXPECT_EQ(restoreRefusal(a, t.state()), refused);
  EXPECT_EQ(restoreRefusal(t, g.state()), refused);
  EXPECT_EQ(restoreRefusal(a, g.state()), refused);
  EXPECT_EQ(restoreRefusal(g, t.state()), refused);
  EXPECT_EQ(restoreRefusal(t, a.state()), refused);
}

// ---- FamicomPpu ----

// LDA #$80; STA $2000; a jump to itself at $E005: the NMI enabled on CPU cycle 13, inside the
// first frame, as Magic John's reset code enables it on cycle 9 221.
const Bytes kEarlyNmiProgram{0xA9, 0x80, 0x8D, 0x00, 0x20, 0x4C, 0x05, 0xE0};

// "Errata", Reset: "On NES-001 frontloader consoles, after power-on or reset, the PPU refuses
// to accept data written to the PPUCTRL ($2000), PPUMASK ($2001), PPUSCROLL ($2005), and
// PPUADDR ($2006) registers for about the length of one frame"; "PPU power up state": on the
// Famicom "only the CPU is reset".
TEST(FamicomPpu, PowerOnTakesPpuWritesFromTheFirstCycle) {
  const Bytes image = programImage(boardHeader(18, 8, 16), 16, kEarlyNmiProgram);
  Nes fc(NesConfig{.rom = image, .console = neasant::Console::Famicom});
  Nes nes(NesConfig{.rom = image});
  EXPECT_FALSE(fc.state().ppu.warmingUp);
  EXPECT_TRUE(nes.state().ppu.warmingUp);
  stepCycles(fc, 12);
  stepCycles(nes, 12);
  EXPECT_EQ(fc.state().ppu.ctrl, 0);
  stepCycles(fc, 1);  // 13: the store's write
  stepCycles(nes, 1);
  EXPECT_EQ(fc.state().ppu.ctrl, 0x80) << "the Famicom's PPU takes the write";
  EXPECT_EQ(nes.state().ppu.ctrl, 0) << "the NES's PPU is in its warm-up window";
  EXPECT_TRUE(nes.state().ppu.warmingUp);
  // The first vertical blank: the Famicom's NMI enters the handler, which is the program's
  // own start, so the stack holds the return; the NES's PPU never saw the enable.
  (void)fc.run(kFrame);
  (void)nes.run(kFrame);
  EXPECT_EQ(fc.state().ppu.ctrl, 0x80);
  EXPECT_EQ(nes.state().ppu.ctrl, 0);
  EXPECT_FALSE(nes.state().ppu.warmingUp) << "the window closed at the pre-render line";
  EXPECT_LT(fc.state().cpu.s, nes.state().cpu.s) << "the NMI pushed three bytes";
}

// "PPU power up state": "On front-loading consoles (NES-001), the Reset button on the Control
// Deck resets both the CPU and PPU. On top-loaders (Famicom, NES-101), only the CPU is reset."
TEST(FamicomPpu, ResetLeavesTheFamicomsPpuRunning) {
  const Bytes image = programImage(boardHeader(18, 8, 16), 16, kEarlyNmiProgram);
  Nes fc(NesConfig{.rom = image, .console = neasant::Console::Famicom});
  Nes nes(NesConfig{.rom = image});
  (void)fc.run(kFrame + 1000 * 12);
  (void)nes.run(kFrame + 1000 * 12);
  const auto running = fc.state().ppu;
  EXPECT_NE(running.scanline, 0);
  fc.reset();
  EXPECT_EQ(fc.state().ppu, running) << "the PPU untouched";
  EXPECT_FALSE(fc.state().ppu.warmingUp);
  EXPECT_EQ(fc.state().ppu.ctrl, 0x80);
  nes.reset();
  EXPECT_TRUE(nes.state().ppu.warmingUp) << "the window open again";
  EXPECT_EQ(nes.state().ppu.scanline, 0);
  EXPECT_EQ(nes.state().ppu.dot, 0);
  // After the reset the Famicom's program enables the NMI again at once; the NES's write lands
  // in the window and is lost.
  stepCycles(fc, 13);
  stepCycles(nes, 13);
  EXPECT_EQ(fc.state().ppu.ctrl, 0x80);
  EXPECT_EQ(nes.state().ppu.ctrl, 0);
}

}  // namespace
