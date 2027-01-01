#include "neasant/mappers/h3001.h"
#include "neasant/mappers/irem74161.h"
#include "neasant/mappers/mapper78.h"
#include "neasant/mappers/tam_s1.h"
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

// Irem's H3001, Napoleon Senki's 74161 board, the board of Holy Diver and Cosmo Carrier, and
// Irem's TAM-S1 on the pins and on the machine: the H3001's two PRG selects under its layout
// bit, its eight CHR registers, its three arrangements and its 16-bit counter that stops at
// zero; the 74161 board's latch through the bus conflict and the PPU space its decoder lays out,
// CHR ROM, its own RAM, the console's RAM and open bus; the mapper-78 latch through the bus
// conflict with its bit 3 on CIRAM A10 by either wiring, the wiring read from the submapper or
// the header's bit; the TAM-S1's register banking $C000-$FFFF under the fixed last bank. Each
// case names the NESdev wiki page and section it is read from: "INES Mapper 065", "INES Mapper
// 077", "INES Mapper 078", "INES Mapper 097", "NES 2.0 submappers", "Mirroring", "Bus
// conflict", "Cartridge connector", "iNES", "NES 2.0", "CPU interrupts", "APU Frame Counter",
// "PPU registers" and "PPU power up state".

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
using neasant::H3001;
using neasant::Irem74161;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mapper78;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::TamS1;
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
// bank's offset 0, where the reset and NMI vectors point; `irqHandler` at $E100, where the IRQ
// vector points when one is given; and `atOffset200` at $E200, the bytes a latch write there
// meets on the data lines.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program,
                   const Bytes& irqHandler = {}, const Bytes& atOffset200 = {}) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000);
  const std::size_t last = (prgBanks - 1) * kPrgBank;
  placeProgram(image, last, program);
  if (!irqHandler.empty()) {
    placeProgram(image, last + 0x100, irqHandler);
    prgAt(image, last + 0x1FFE) = 0x00;
    prgAt(image, last + 0x1FFF) = 0xE1;
  }
  if (!atOffset200.empty()) placeProgram(image, last + 0x200, atOffset200);
  return image;
}

// Writes the three vectors, each `entry`, into the last six bytes of every `bankBytes`-sized
// bank of the PRG area, so the bank in at power-on holds the reset vector whichever it is.
void vectorsInEveryBank(Bytes& image, std::size_t bankBytes, std::uint16_t entry) {
  const std::size_t prgBytes = std::size_t{image[4]} * kUnit;
  for (std::size_t bank = 0; bank < prgBytes / bankBytes; ++bank) {
    const std::size_t top = (bank + 1) * bankBytes - 6;
    for (std::size_t slot = 0; slot < 3; ++slot) {
      prgAt(image, top + slot * 2) = static_cast<std::uint8_t>(entry & 0xFF);
      prgAt(image, top + slot * 2 + 1) = static_cast<std::uint8_t>(entry >> 8);
    }
  }
}

const H3001& h3001Of(const Board& board) {
  return std::get<H3001>(board);
}
const Irem74161& irem74161Of(const Board& board) {
  return std::get<Irem74161>(board);
}
const Mapper78& mapper78Of(const Board& board) {
  return std::get<Mapper78>(board);
}
const TamS1& tamS1Of(const Board& board) {
  return std::get<TamS1>(board);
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

const H3001& h3001Of(const Rig& rig) {
  return h3001Of(rig.board);
}
const Irem74161& irem74161Of(const Rig& rig) {
  return irem74161Of(rig.board);
}
const Mapper78& mapper78Of(const Rig& rig) {
  return mapper78Of(rig.board);
}
const TamS1& tamS1Of(const Rig& rig) {
  return tamS1Of(rig.board);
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
void expectH3001Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<H3001>(board));
  EXPECT_EQ(std::get<H3001>(board), H3001{});
}
void expectIrem74161Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Irem74161>(board));
  EXPECT_EQ(std::get<Irem74161>(board), Irem74161{});
}
void expectMapper78Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Mapper78>(board));
  EXPECT_EQ(std::get<Mapper78>(board), Mapper78{});
}
void expectTamS1Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<TamS1>(board));
  EXPECT_EQ(std::get<TamS1>(board), TamS1{});
}

// The library's shapes the cases run on, each as marked 8 KB PRG banks and 1 KB CHR banks with
// the 8 KB of PRG RAM an iNES header infers. Spartan X 2 and Kaiketsu Yanchamaru 3: 128 KB and
// 128 KB, horizontal; Daiku no Gen San 2: 256 KB and 256 KB; and the H3001's smallest shape.
// Napoleon Senki: 128 KB of PRG and 32 KB of CHR ROM under its dump's header, the alternative-
// nametables bit set, with the 8 KB of CHR RAM beside the ROM; and the 74161 board's smallest
// shape. Holy Diver and Cosmo Carrier: 128 KB and 128 KB, both dumps' header carrying the
// alternative-nametables bit; Cosmo Carrier's board named by submapper 1, Holy Diver's by
// submapper 3, Cosmo Carrier's by the clear bit; and mapper 78's smallest shape. Kaiketsu
// Yanchamaru: 256 KB of PRG and 8 KB of CHR RAM; 512 KB on the TAM-S1; and 8 KB of CHR ROM.
Rig spartanX2() {
  return Rig(markedImage(boardHeader(65, 8, 16), 16, 128));
}
Rig daiku2() {
  return Rig(markedImage(boardHeader(65, 16, 32), 32, 256));
}
Rig smallH3001() {
  return Rig(markedImage(boardHeader(65, 1, 1), 2, 8));
}
const Header kNapoleonHeader =
    inesHeader({.prgUnits = 8, .chrUnits = 4, .mapper = 77, .alternativeNametables = true});
Rig napoleon() {
  return Rig(markedImage(kNapoleonHeader, 16, 32));
}
Rig oneBank77() {
  return Rig(markedImage(boardHeader(77, 2, 1), 4, 8));
}
const Header kHolyHeader =
    inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 78, .alternativeNametables = true});
Rig holyDiver() {
  return Rig(markedImage(kHolyHeader, 16, 128));
}
Rig cosmoCarrier() {
  return Rig(markedImage(boardHeader(78, 8, 16), 16, 128), {.submapper = 1});
}
Rig holyBySubmapper() {
  return Rig(markedImage(boardHeader(78, 8, 16), 16, 128), {.submapper = 3});
}
Rig cosmoByTell() {
  return Rig(markedImage(boardHeader(78, 8, 16), 16, 128));
}
Rig oneBank78() {
  return Rig(markedImage(boardHeader(78, 1, 1), 2, 8));
}
Rig yanchamaru() {
  return Rig(markedImage(boardHeader(97, 16, 0), 32, 0));
}
Rig wideTamS1() {
  return Rig(markedImage(boardHeader(97, 32, 0), 64, 0));
}
Rig tamS1WithChrRom() {
  return Rig(markedImage(boardHeader(97, 2, 1), 4, 8));
}

// The H3001's interrupt program: the frame interrupt inhibited; 0 to $9005 and $20 to $9006,
// the reload value 32; a write to $9004, the counter 32; $80 to $9003, counting enabled; CLI; a
// jump to itself at $E018. Its handler: INC $05; a store to $9004, the acknowledge and the
// reload; RTI.
const Bytes kH3001IrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D, 0x05,
                             0x90, 0xA9, 0x20, 0x8D, 0x06, 0x90, 0x8D, 0x04, 0x90,
                             0xA9, 0x80, 0x8D, 0x03, 0x90, 0x58, 0x4C, 0x18, 0xE0};
const Bytes kH3001IrqHandler{0xE6, 0x05, 0x8D, 0x04, 0x90, 0x40};

// The bytes at $8000, $A000, $C000 and $BFF0 to $10-$13; $80 to $9000, the layout swapped; the
// bytes at $8000 and $C000 to $14-$15; a jump to itself at $E023.
const Bytes kH3001BanksProgram{0xAD, 0x00, 0x80, 0x85, 0x10, 0xAD, 0x00, 0xA0, 0x85, 0x11,
                               0xAD, 0x00, 0xC0, 0x85, 0x12, 0xAD, 0xF0, 0xBF, 0x85, 0x13,
                               0xA9, 0x80, 0x8D, 0x00, 0x90, 0xAD, 0x00, 0x80, 0x85, 0x14,
                               0xAD, 0x00, 0xC0, 0x85, 0x15, 0x4C, 0x23, 0xE0};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

// LDA #$hh; STA $2006; LDA #$ll; STA $2006; LDA #$vv; STA $2007: `value` to `address` on the
// PPU's bus.
void appendPpuStore(Bytes& program, std::uint16_t address, std::uint8_t value) {
  const Bytes store{0xA9, static_cast<std::uint8_t>(address >> 8), 0x8D, 0x06, 0x20,
                    0xA9, static_cast<std::uint8_t>(address & 0xFF), 0x8D, 0x06, 0x20,
                    0xA9, value, 0x8D, 0x07, 0x20};
  program.insert(program.end(), store.begin(), store.end());
}
void append(Bytes& program, const Bytes& bytes) {
  program.insert(program.end(), bytes.begin(), bytes.end());
}

// The 74161 board's nametable program at $8000: seven stores through $2006 and $2007, $2000 ←
// $11, $2400 ← $22, $2800 ← $33, $2C00 ← $44, $3000 ← $55, $0800 ← $66 and $0000 ← $77; the
// address $3000 and the buffer filled, the next two reads to $10 and $11; $2000 read back to
// $12; a jump to itself at $8092.
Bytes nametableProgram77() {
  Bytes program;
  appendPpuStore(program, 0x2000, 0x11);
  appendPpuStore(program, 0x2400, 0x22);
  appendPpuStore(program, 0x2800, 0x33);
  appendPpuStore(program, 0x2C00, 0x44);
  appendPpuStore(program, 0x3000, 0x55);
  appendPpuStore(program, 0x0800, 0x66);
  appendPpuStore(program, 0x0000, 0x77);
  append(program, {0xA9, 0x30, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07,
                   0x20, 0xAD, 0x07, 0x20, 0x85, 0x10, 0xAD, 0x07, 0x20, 0x85, 0x11});
  append(program, {0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07,
                   0x20, 0xAD, 0x07, 0x20, 0x85, 0x12});
  append(program, {0x4C, 0x92, 0x80});
  return program;
}

// The 74161 board's latch program at $8000: $10 to $9FF0, whose ROM byte is $FF, the latch $10;
// the byte at $0000 read through $2007 to $10; $FF to $8009, whose byte is the $20 of the
// program's own STA $2006, the latch $20; the byte at $0000 to $11; a jump to itself at $802A.
const Bytes kLatchProgram77{0xA9, 0x10, 0x8D, 0xF0, 0x9F, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D,
                            0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x10, 0xA9,
                            0xFF, 0x8D, 0x09, 0x80, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06,
                            0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x11, 0x4C, 0x2A,
                            0x80};

// Mapper 78's nametable program at $E000: $08 to $E200, whose ROM byte is $FF, the latch $08
// with bit 3 set; $2000 ← $11 and $2400 ← $22; 0 to $E200, bit 3 clear; $2000 ← $33 and
// $2800 ← $44; $09 to $E200, PRG bank 1 with bit 3; the byte at $8000 to $10; $FF to $E201,
// whose byte is 0, the latch 0; the byte at $8000 to $11; a jump to itself at $E05A.
Bytes nametableProgram78() {
  Bytes program{0xA9, 0x08, 0x8D, 0x00, 0xE2};
  appendPpuStore(program, 0x2000, 0x11);
  appendPpuStore(program, 0x2400, 0x22);
  append(program, {0xA9, 0x00, 0x8D, 0x00, 0xE2});
  appendPpuStore(program, 0x2000, 0x33);
  appendPpuStore(program, 0x2800, 0x44);
  append(program, {0xA9, 0x09, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85, 0x10, 0xA9, 0xFF,
                   0x8D, 0x01, 0xE2, 0xAD, 0x00, 0x80, 0x85, 0x11, 0x4C, 0x5A, 0xE0});
  return program;
}

// The TAM-S1's program at $A000: the bytes at $C000, $E000 and $DFF0 to $10-$12; 3 to $8000,
// bank 3; the bytes at $C000 and $E000 to $13-$14; $8F to $B000, bank 15 and vertical; the bytes
// at $C000 and $8000 to $15-$16; a jump to itself at $A02D.
const Bytes kBanksProgram97{0xAD, 0x00, 0xC0, 0x85, 0x10, 0xAD, 0x00, 0xE0, 0x85, 0x11,
                            0xAD, 0xF0, 0xDF, 0x85, 0x12, 0xA9, 0x03, 0x8D, 0x00, 0x80,
                            0xAD, 0x00, 0xC0, 0x85, 0x13, 0xAD, 0x00, 0xE0, 0x85, 0x14,
                            0xA9, 0x8F, 0x8D, 0x00, 0xB0, 0xAD, 0x00, 0xC0, 0x85, 0x15,
                            0xAD, 0x00, 0x80, 0x85, 0x16, 0x4C, 0x2D, 0xA0};

Bytes h3001IrqImage() {
  return programImage(boardHeader(65, 8, 16), 16, kH3001IrqProgram, kH3001IrqHandler);
}
Bytes h3001BanksImage() {
  return programImage(boardHeader(65, 8, 16), 16, kH3001BanksProgram);
}
Bytes h3001IdleImage() {
  return programImage(boardHeader(65, 8, 16), 16, kIdleProgram);
}
Bytes napoleonImage(const Bytes& program) {
  Bytes image = markedImage(kNapoleonHeader, 16, 32);
  placeProgram(image, 0, program);
  vectorsInEveryBank(image, 32768, 0x8000);
  return image;
}
Bytes napoleonNametableImage() {
  return napoleonImage(nametableProgram77());
}
Bytes napoleonLatchImage() {
  return napoleonImage(kLatchProgram77);
}
Bytes holyNametableImage() {
  return programImage(kHolyHeader, 16, nametableProgram78(), {}, {0xFF, 0x00});
}
Bytes cosmoNametableImage() {
  return programImage(boardHeader(78, 8, 16), 16, nametableProgram78(), {}, {0xFF, 0x00});
}
Bytes mapper78IdleImage() {
  return programImage(boardHeader(78, 8, 16), 16, kIdleProgram);
}
Bytes tamS1BanksImage() {
  Bytes image = markedImage(boardHeader(97, 16, 0), 32, 0, 0xA000);
  placeProgram(image, 31 * kPrgBank, kBanksProgram97);
  vectorsInEveryBank(image, 16384, 0xA000);
  return image;
}

// ---- H3001Board ----

// "INES Mapper 065", the lead, Registers; "NES 2.0 submappers"; "iNES", Flags 6; "NES 2.0",
// byte 8.
TEST(H3001Board, BoardForRefusals) {
  const std::string prg = "H3001 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(65, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(65, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(65, 64, 16)), prg + "1048576 bytes");
  const std::string chr =
      "H3001 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(65, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(65, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(65, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(65, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(65, 8, 16), {.prgRamBytes = 2048}),
            "H3001 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(65, 8, 16), {.prgRamBytes = 16384}),
            "H3001 carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(65, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "H3001 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 65,
                                .alternativeNametables = true})),
            "H3001 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  EXPECT_EQ(refusal(boardNes2Header(65, 8, 16, 1)),
            "no submapper of mapper 65 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(65, 8, 16), {.submapper = 2}),
            "no submapper of mapper 65 is defined; the header names 2");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("34 (BNROM), 48 (TC0690), 65 (H3001), 66 (GxROM)"), std::string::npos)
      << unbuilt;
  EXPECT_NE(unbuilt.find("76 (NAMCOT-3446), 77 (Irem 74161), 78 (Holy Diver, Cosmo Carrier), "
                         "80 (X1-005), 82 (X1-017), 85 (VRC7)"),
            std::string::npos)
      << unbuilt;
  EXPECT_NE(unbuilt.find("95 (NAMCOT-3425), 97 (TAM-S1), 105 (NES-EVENT)"), std::string::npos)
      << unbuilt;
}

// "INES Mapper 065", Known Games, On Powerup; "iNES", bytes 4, 5, 6 and 8.
TEST(H3001Board, BoardForAcceptsEveryShapeWithTheSelectsAtZeroAndOne) {
  expectH3001Accepted(boardHeader(65, 8, 16));
  expectH3001Accepted(boardHeader(65, 16, 32));
  expectH3001Accepted(boardHeader(65, 8, 16, true));
  expectH3001Accepted(boardHeader(65, 1, 1));
  expectH3001Accepted(boardHeader(65, 32, 32));
  expectH3001Accepted(boardHeader(65, 8, 16), {.prgRamBytes = 0});
  expectH3001Accepted(boardHeader(65, 8, 16), {.mirroring = Mirroring::Vertical});
  expectH3001Accepted(boardHeader(65, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectH3001Accepted(boardHeader(65, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectH3001Accepted(boardNes2Header(65, 8, 16, 0));
  EXPECT_EQ(H3001{}.prgBanks, (std::array<std::uint8_t, 2>{0, 1}));
  const Cartridge spartan = cartridgeOf(boardHeader(65, 8, 16));
  EXPECT_EQ(spartan.mapper, 65);
  EXPECT_EQ(spartan.submapper, 0);
  EXPECT_EQ(spartan.prgRom.size(), 131072u);
  EXPECT_EQ(spartan.chrRom.size(), 131072u);
  EXPECT_EQ(spartan.chrRamBytes, 0u);
  EXPECT_EQ(spartan.prgRamBytes, 8192u);
  EXPECT_FALSE(spartan.battery);
  EXPECT_EQ(spartan.mirroring, Mirroring::Horizontal);
}

// "INES Mapper 065", On Powerup: "$8000 = $00, $A000 = $01", Registers: "$3E", "$3F";
// "Mirroring", Memory Mirroring.
TEST(H3001Board, PowerOnMapsBanksZeroAndOneUnderTheFixedLastTwo) {
  const H3001 fresh{};
  EXPECT_EQ(fresh.prgBanks, (std::array<std::uint8_t, 2>{0, 1}));
  EXPECT_FALSE(fresh.prgSwap);
  EXPECT_EQ(fresh.nametable, 0);
  EXPECT_EQ(fresh.chrBanks, (std::array<std::uint8_t, 8>{}));
  EXPECT_FALSE(fresh.irqEnabled);
  EXPECT_EQ(fresh.irqCounter, 0);
  EXPECT_EQ(fresh.irqReload, 0);
  EXPECT_FALSE(fresh.irq);

  Rig rig = spartanX2();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14})) << "$3E in sixteen banks";
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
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
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_FALSE(irqAsserted(h3001Of(rig)));
  EXPECT_EQ(audioLevel(h3001Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  cycles(rig, 100);
  EXPECT_EQ(h3001Of(rig).irqCounter, 0);
  EXPECT_FALSE(h3001Of(rig).irq);

  Rig daiku = daiku2();
  EXPECT_EQ(daiku.read(0x8000).second, 0);
  EXPECT_EQ(daiku.read(0xA000).second, 1);
  EXPECT_EQ(daiku.read(0xC000).second, 30);
  EXPECT_EQ(daiku.read(0xE000).second, 31);

  Rig small = smallH3001();
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 1);
  EXPECT_EQ(small.read(0xC000).second, 0) << "$3E in two banks";
  EXPECT_EQ(small.read(0xE000).second, 1);
}

// "INES Mapper 065", Registers: "Mask: $F007", "$8000-$8007", "$A000-$A007", "$9000: [X...
// ....] PRG bank layout"; "Mirroring", Memory Mirroring.
TEST(H3001Board, ThePrgSelectsAndTheLayoutBit) {
  Rig rig = spartanX2();
  EXPECT_TRUE(rig.write(0x8000, 5));
  EXPECT_EQ(h3001Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  rig.write(0x8003, 6);
  EXPECT_EQ(h3001Of(rig).prgBanks[0], 6) << "address bits 2-0 select nothing in $8xxx";
  EXPECT_EQ(rig.read(0x8000).second, 6);
  rig.write(0x8FF8, 7);
  EXPECT_EQ(h3001Of(rig).prgBanks[0], 7) << "address bits 11-3 are not read";
  rig.write(0xA000, 9);
  EXPECT_EQ(h3001Of(rig).prgBanks[1], 9);
  EXPECT_EQ(rig.read(0xA000).second, 9);
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF6}));
  rig.write(0xA007, 10);
  EXPECT_EQ(h3001Of(rig).prgBanks[1], 10);
  rig.write(0x8000, 0xFF);
  EXPECT_EQ(h3001Of(rig).prgBanks[0], 255) << "the byte kept";
  EXPECT_EQ(rig.read(0x8000).second, 15) << "255 in sixteen banks";
  rig.write(0xA000, 0x3E);
  EXPECT_EQ(h3001Of(rig).prgBanks[1], 62);
  EXPECT_EQ(rig.read(0xA000).second, 14);
  rig.write(0x8000, 3);
  rig.write(0xA000, 4);
  rig.write(0x9000, 0x80);
  EXPECT_TRUE(h3001Of(rig).prgSwap);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xF1);
  EXPECT_EQ(rig.read(0xA000).second, 4);
  EXPECT_EQ(rig.read(0xC000).second, 3);
  EXPECT_EQ(rig.read(0xDFF0).second, 0xFC);
  EXPECT_EQ(rig.read(0xE000).second, 15);
  rig.write(0x9000, 0x40);
  EXPECT_FALSE(h3001Of(rig).prgSwap) << "bit 7 alone; Spartan X 2's write";
  EXPECT_EQ(rig.read(0x8000).second, 3);
  EXPECT_EQ(rig.read(0xC000).second, 14);
  rig.write(0x9008, 0x80);
  EXPECT_TRUE(h3001Of(rig).prgSwap) << "$9008 is $9000";
  rig.write(0x9000, 0x7F);
  EXPECT_FALSE(h3001Of(rig).prgSwap);
  EXPECT_EQ(rig.read(0xE000).second, 15);
  EXPECT_EQ(rig.read(0xFFF0).second, 0xF0);
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0xC000, 1));
  EXPECT_TRUE(rig.write(0xD007, 1));
  EXPECT_TRUE(rig.write(0xE000, 1));
  EXPECT_TRUE(rig.write(0xFFFF, 0xFF));
  EXPECT_EQ(rig.board, copy) << "nothing lands above $BFFF";

  Rig daiku = daiku2();
  daiku.write(0x9000, 0x80);
  EXPECT_EQ(daiku.read(0x8000).second, 30);
  EXPECT_EQ(daiku.read(0xC000).second, 0);
}

// "INES Mapper 065", Registers: "$B000-$B007: CHR regs", CHR Setup; "Mirroring", Memory
// Mirroring.
TEST(H3001Board, TheChrRegistersSelectEightKilobyteBanks) {
  Rig rig = spartanX2();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  for (std::uint8_t i = 0; i < 8; ++i) {
    rig.write(static_cast<std::uint16_t>(0xB000 + i), static_cast<std::uint8_t>(i + 1));
  }
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{1, 2, 3, 4, 5, 6, 7, 8}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFE);
  EXPECT_EQ(rig.chr(0x1C00), 8);
  EXPECT_EQ(rig.chr(0x1FFF), 0xF7);
  rig.write(0xB000, 0xFF);
  EXPECT_EQ(h3001Of(rig).chrBanks[0], 255);
  EXPECT_EQ(rig.chr(0x0000), 127) << "255 in 128 banks";
  rig.write(0xB800, 9);
  EXPECT_EQ(h3001Of(rig).chrBanks[0], 9) << "$B800 is $B000";
  EXPECT_EQ(rig.chr(0x0000), 9);
  rig.write(0xBFFF, 10);
  EXPECT_EQ(h3001Of(rig).chrBanks[7], 10);
  EXPECT_EQ(rig.chr(0x1C00), 10);

  Rig daiku = daiku2();
  daiku.write(0xB000, 0xFF);
  EXPECT_EQ(daiku.chr(0x0000), 255);
  EXPECT_EQ(daiku.chr(0x0001), 0) << "bank 255's high byte";
}

// "INES Mapper 065", Registers: "$9001: [MM.. ....] Mirroring %00 = Vert %10 = Horz %01,%11 =
// 1scA"; "Mirroring", Vertical, Horizontal, Single-Screen; "Cartridge connector", CIRAM A10 and
// /CE.
TEST(H3001Board, TheMirroringRegisterSelectsThreeArrangements) {
  Rig rig = spartanX2();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  rig.write(0x9001, 0x80);
  EXPECT_EQ(h3001Of(rig).nametable, 2);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  rig.write(0x9001, 0x40);
  EXPECT_EQ(h3001Of(rig).nametable, 1);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  expectCiramEnables(rig);
  rig.write(0x9001, 0xC0);
  EXPECT_EQ(h3001Of(rig).nametable, 3);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  rig.write(0x9001, 0xBF);
  EXPECT_EQ(h3001Of(rig).nametable, 2) << "bits 5-0 dropped";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  rig.write(0x9009, 0);
  EXPECT_EQ(h3001Of(rig).nametable, 0) << "$9009 is $9001";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0x9001, 0x80);
  rig.write(0x9000, 0);
  rig.write(0x9003, 0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal) << "each register its own";
  EXPECT_EQ(lines(rig), kHorizontalLines);
}

// "INES Mapper 065", IRQs: the whole section, Registers: "$9003" to "$9006".
TEST(H3001Board, TheCounterCountsDownWhileEnabledAndStopsAtZero) {
  Rig rig = spartanX2();
  const auto board = [&rig]() -> const H3001& { return h3001Of(rig); };
  rig.write(0x9005, 0);
  rig.write(0x9006, 3);
  EXPECT_EQ(board().irqReload, 3);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_FALSE(board().irq);
  EXPECT_FALSE(board().irqEnabled);
  rig.write(0x9004, 0xFF);
  EXPECT_EQ(board().irqCounter, 3) << "the byte unread";
  EXPECT_FALSE(board().irq);
  cycles(rig, 5);
  EXPECT_EQ(board().irqCounter, 3) << "disabled: nothing moves";
  rig.write(0x9003, 0x80);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_EQ(board().irqCounter, 3) << "the step before this access found the counter disabled";
  EXPECT_FALSE(board().irq);
  cycles(rig, 1);
  EXPECT_EQ(board().irqCounter, 2);
  cycles(rig, 1);
  EXPECT_EQ(board().irqCounter, 1);
  EXPECT_FALSE(board().irq);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  cycles(rig, 1);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  EXPECT_TRUE(irqAsserted(h3001Of(rig)));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 10);
  EXPECT_EQ(board().irqCounter, 0) << "it stops at zero";
  EXPECT_TRUE(board().irq) << "the output held";
  rig.write(0x9003, 0);
  EXPECT_FALSE(board().irq);
  EXPECT_FALSE(board().irqEnabled);
  EXPECT_EQ(board().irqCounter, 0);
  cycles(rig, 5);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_FALSE(board().irq);
  rig.write(0x9003, 0x80);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_FALSE(board().irq);
  cycles(rig, 5);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_FALSE(board().irq) << "a counter standing at zero raises nothing";
  rig.write(0x9004, 0);
  EXPECT_EQ(board().irqCounter, 3);
  EXPECT_FALSE(board().irq);
  cycles(rig, 2);
  EXPECT_EQ(board().irqCounter, 1);
  cycles(rig, 1);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  rig.write(0x9004, 0);
  EXPECT_FALSE(board().irq) << "the acknowledge and the copy at once";
  EXPECT_EQ(board().irqCounter, 3);
  cycles(rig, 1);
  EXPECT_EQ(board().irqCounter, 2);
  rig.write(0x9003, 0);
  EXPECT_FALSE(board().irqEnabled);
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 1) << "the step before the access ran with the enable as it stood";
  cycles(rig, 10);
  EXPECT_EQ(board().irqCounter, 1) << "held";
  rig.write(0x9005, 1);
  EXPECT_EQ(board().irqReload, 0x0103);
  EXPECT_EQ(board().irqCounter, 1);
  rig.write(0x9006, 2);
  EXPECT_EQ(board().irqReload, 0x0102);
  EXPECT_EQ(board().irqCounter, 1);
  rig.write(0x9004, 0);
  EXPECT_EQ(board().irqCounter, 0x0102);
  EXPECT_FALSE(board().irq);
  rig.write(0x9003, 0x80);
  cycles(rig, 257);
  EXPECT_EQ(board().irqCounter, 1);
  EXPECT_FALSE(board().irq);
  cycles(rig, 1);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x9002, 0xFF));
  EXPECT_TRUE(rig.write(0x9007, 0xFF));
  EXPECT_EQ(rig.board, copy) << "$9002 and $9007 land nowhere";
  rig.write(0x900D, 0x55);
  EXPECT_EQ(board().irqReload, 0x5502) << "$900D is $9005";
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq) << "no acknowledge";
  rig.write(0x900C, 0);
  EXPECT_FALSE(board().irq) << "$900C is $9004";
  EXPECT_EQ(board().irqCounter, 0x5502);
  rig.write(0x9006, 0x10);
  EXPECT_EQ(board().irqReload, 0x5510);
  rig.write(0x9004, 0);
  EXPECT_EQ(board().irqCounter, 0x5510);
}

// "INES Mapper 065", Registers.
TEST(H3001Board, TheBoardIsAValue) {
  EXPECT_EQ(H3001{}, H3001{});
  EXPECT_NE((H3001{.prgBanks = {0, 0}}), H3001{});
  EXPECT_NE((H3001{.prgBanks = {1, 1}}), H3001{});
  EXPECT_NE(H3001{.prgSwap = true}, H3001{});
  EXPECT_NE(H3001{.nametable = 1}, H3001{});
  EXPECT_NE((H3001{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), H3001{});
  EXPECT_NE(H3001{.irqEnabled = true}, H3001{});
  EXPECT_NE(H3001{.irqCounter = 1}, H3001{});
  EXPECT_NE(H3001{.irqReload = 1}, H3001{});
  EXPECT_NE(H3001{.irq = true}, H3001{});
  EXPECT_TRUE(irqAsserted(H3001{.irq = true}));
  EXPECT_FALSE(irqAsserted(H3001{.irqEnabled = true, .irqCounter = 0}));
  EXPECT_FALSE(irqAsserted(H3001{}));
  EXPECT_EQ(audioLevel(H3001{}), 0);
  Rig rig = spartanX2();
  rig.write(0x8000, 5);
  rig.write(0x9000, 0x80);
  rig.write(0x9001, 0x80);
  rig.write(0xB003, 9);
  rig.write(0x9005, 1);
  rig.write(0x9006, 2);
  rig.write(0x9004, 0);
  rig.write(0x9003, 0x80);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  const H3001& held = h3001Of(copy);
  EXPECT_EQ(held.prgBanks[0], 5);
  EXPECT_TRUE(held.prgSwap);
  EXPECT_EQ(held.nametable, 2);
  EXPECT_EQ(held.chrBanks[3], 9);
  EXPECT_EQ(held.irqReload, 0x0102);
  EXPECT_EQ(held.irqCounter, 0x0102);
  EXPECT_TRUE(held.irqEnabled);
}

// ---- H3001Machine ----

// "INES Mapper 065", IRQs; "CPU interrupts", Detailed interrupt behavior; "APU Frame Counter",
// bit 6. The counter steps before each cycle's access with the enable as it stood at the
// cycle's start: enabled by the write on cycle 35, it is 31 after 36 and reaches 0 on 67; the
// jump over 68-70 polls before 70 and sees the line high from 67's end; the sequence runs 71-77,
// INC's write lands on 82 and the acknowledging store on 86, reloading 32. From the second
// round on the period is 49 cycles, INC's writes on 82 + 49k.
TEST(H3001Machine, TheInterruptReachesTheCpu) {
  ASSERT_EQ(kH3001IrqProgram.size(), 27u);
  ASSERT_EQ(kH3001IrqHandler.size(), 6u);
  Nes m(NesConfig{.rom = h3001IrqImage()});
  const auto board = [&m]() -> const H3001& { return h3001Of(m.state().board); };
  stepCycles(m, 29);
  EXPECT_EQ(board().irqCounter, 32);
  EXPECT_EQ(board().irqReload, 32);
  EXPECT_FALSE(board().irqEnabled);
  EXPECT_FALSE(board().irq);
  stepCycles(m, 35 - 29);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_EQ(board().irqCounter, 32);
  stepCycles(m, 1);  // 36
  EXPECT_EQ(board().irqCounter, 31);
  stepCycles(m, 66 - 36);
  EXPECT_EQ(board().irqCounter, 1);
  EXPECT_FALSE(board().irq);
  stepCycles(m, 1);  // 67
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  EXPECT_TRUE(boardIrqAsserted(m.state().board));
  stepCycles(m, 77 - 67);
  EXPECT_EQ(m.state().ram[5], 0);
  EXPECT_EQ(m.state().cpu.pc, 0xE100);
  stepCycles(m, 81 - 77);
  EXPECT_EQ(m.state().ram[5], 0);
  stepCycles(m, 1);  // 82
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 85 - 82);
  EXPECT_TRUE(board().irq);
  EXPECT_EQ(board().irqCounter, 0);
  stepCycles(m, 1);  // 86
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 32);
  stepCycles(m, 118 - 86);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  stepCycles(m, 131 - 118);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 135 - 131);
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 32);
  (void)m.run((2000 - 135) * 12);
  EXPECT_EQ(m.state().ram[5], 40) << "INC's writes at 82 + 49k through 1 993";
  EXPECT_FALSE(board().irq) << "the acknowledge of 1 997";
  EXPECT_EQ(board().irqCounter, 29) << "three steps since";
  EXPECT_TRUE(board().irqEnabled);
}

// "INES Mapper 065", On Powerup, Registers; "Cartridge connector", the pin list.
TEST(H3001Machine, ThePowerOnSelectsStandAndAResetLeavesThem) {
  ASSERT_EQ(kH3001BanksProgram.size(), 38u);
  Nes m(NesConfig{.rom = h3001BanksImage()});
  (void)m.run(kFrame);
  const auto zeroPage = [&m]() {
    return std::array<std::uint8_t, 6>{m.state().ram[0x10], m.state().ram[0x11],
                                       m.state().ram[0x12], m.state().ram[0x13],
                                       m.state().ram[0x14], m.state().ram[0x15]};
  };
  EXPECT_EQ(zeroPage(), (std::array<std::uint8_t, 6>{0, 1, 14, 0xFE, 14, 0}));
  EXPECT_EQ(h3001Of(m.state().board).prgBanks, (std::array<std::uint8_t, 2>{0, 1}));
  EXPECT_TRUE(h3001Of(m.state().board).prgSwap);
  EXPECT_GE(m.state().cpu.pc, 0xE023);
  EXPECT_LE(m.state().cpu.pc, 0xE025);
  Nes m2(NesConfig{.rom = h3001BanksImage()});
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());
  const H3001 before = h3001Of(m.state().board);
  m.reset();
  EXPECT_EQ(h3001Of(m.state().board), before) << "no reset line reaches the board";
  (void)m.run(kFrame);
  EXPECT_EQ(zeroPage(), (std::array<std::uint8_t, 6>{14, 1, 0, 0xFE, 14, 0}))
      << "the program's first reads after the reset find the layout still swapped";

  Nes i(NesConfig{.rom = h3001IdleImage()});
  (void)i.run(kFrame);
  EXPECT_EQ(h3001Of(i.state().board), H3001{}) << "the idle loop writes nothing";
  Nes d(NesConfig{.rom = mapper78IdleImage()});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(i, d.state()), refused);
  EXPECT_EQ(restoreRefusal(d, i.state()), refused);
}

// ---- Irem74161Board ----

// "INES Mapper 077", Registers, CHR Setup, Hardware; "NES 2.0", bytes 8 and 11.
TEST(Irem74161Board, BoardForRefusals) {
  const std::string prg = "Irem 74161 carries a power of two from 32 KB to 512 KB of PRG ROM in "
                          "32 KB banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(77, 1, 4)), prg + "16384 bytes");
  EXPECT_EQ(refusal(boardHeader(77, 3, 4)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(77, 64, 4)), prg + "1048576 bytes");
  const std::string chr = "Irem 74161 carries 8, 16 or 32 KB of CHR ROM in 2 KB banks beside "
                          "8 KB of CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(77, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(77, 8, 8)), chr + "65536 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(77, 8, 4), {.chrRamBytes = 0}),
            chr + "32768 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(77, 8, 4), {.chrRamBytes = 16384}),
            chr + "32768 bytes of CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(refusal(boardNes2Header(77, 8, 4, 0)),
            chr + "32768 bytes of CHR ROM and 0 of CHR RAM")
      << "a NES 2.0 header declares its own";
  EXPECT_EQ(refusal(boardHeader(77, 8, 4), {.prgRamBytes = 2048}),
            "Irem 74161 carries no PRG RAM; the header declares 2048 bytes");
  const std::string single = "Irem 74161 has no single-screen wiring; its nametables are the "
                             "first two in its CHR RAM and the console's two";
  EXPECT_EQ(refusal(boardHeader(77, 8, 4), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(77, 8, 4), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(77, 8, 4, 1, 0, 0, false, false, 7)),
            "no submapper of mapper 77 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(77, 8, 4), {.submapper = 2}),
            "no submapper of mapper 77 is defined; the header names 2");
}

// "INES Mapper 077", CHR Setup, Hardware; "iNES", byte 5 and Flags 6; "NES 2.0", byte 11.
TEST(Irem74161Board, BoardForAcceptsNapoleonSenkisShapeWithTheChrRamBeside) {
  const Cartridge napoleonSenki = cartridgeOf(kNapoleonHeader);
  EXPECT_EQ(napoleonSenki.mapper, 77);
  EXPECT_EQ(napoleonSenki.prgRom.size(), 131072u);
  EXPECT_EQ(napoleonSenki.chrRom.size(), 32768u);
  EXPECT_EQ(napoleonSenki.chrRamBytes, 8192u) << "the 8 KB an iNES header cannot declare";
  EXPECT_EQ(napoleonSenki.prgRamBytes, 8192u);
  EXPECT_EQ(napoleonSenki.mirroring, Mirroring::Horizontal);
  EXPECT_TRUE(napoleonSenki.alternativeNametables);
  const Board board = boardFor(napoleonSenki);
  ASSERT_TRUE(std::holds_alternative<Irem74161>(board));
  EXPECT_EQ(std::get<Irem74161>(board), Irem74161{});
  expectIrem74161Accepted(boardHeader(77, 8, 4));
  expectIrem74161Accepted(boardHeader(77, 2, 1));
  expectIrem74161Accepted(boardHeader(77, 32, 4));
  expectIrem74161Accepted(boardHeader(77, 8, 4), {.mirroring = Mirroring::Vertical});
  expectIrem74161Accepted(boardHeader(77, 8, 4), {.mirroring = Mirroring::FourScreen});
  expectIrem74161Accepted(boardHeader(77, 8, 4), {.prgRamBytes = 0});
  expectIrem74161Accepted(boardNes2Header(77, 8, 4, 0, 0, 0, false, false, 7));
  EXPECT_EQ(cartridgeOf(boardNes2Header(77, 8, 4, 0, 0, 0, false, false, 7)).chrRamBytes, 8192u);
  EXPECT_EQ(cartridgeOf(boardNes2Header(77, 8, 4, 0)).chrRamBytes, 0u)
      << "the rule is the iNES header's alone";
}

// "INES Mapper 077", Registers, CHR Setup: the table and "just provide 10KiB from $0800-$2FFF",
// Hardware; "Cartridge connector", CIRAM A10 and /CE; "PPU memory map", Hardware mapping.
TEST(Irem74161Board, PowerOnMapsBankZeroAndThePpuSpaceAsTheDecoderWiresIt) {
  EXPECT_EQ(Irem74161{}.prgBank, 0);
  EXPECT_EQ(Irem74161{}.chrBank, 0);
  Rig rig = napoleon();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFC}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));

  // The ROM.
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x07FF), 0xFE);
  {
    const auto [answered, pins] = rig.ppuWrite(0x0000, 0x99);
    EXPECT_TRUE(answered);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_EQ(rig.c.chrRom[0], 0);
  }
  // The board's RAM.
  {
    const auto [answered, pins] = rig.ppuRead(0x0800);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
    EXPECT_FALSE(pins.ciramEnable);
  }
  EXPECT_TRUE(rig.ppuWrite(0x0800, 0xAB).first);
  EXPECT_EQ(rig.chr(0x0800), 0xAB);
  EXPECT_EQ(rig.chrRam[0], 0xAB);
  rig.ppuWrite(0x1FFF, 0xCD);
  EXPECT_EQ(rig.chrRam[0x17FF], 0xCD);
  {
    const auto [answered, pins] = rig.ppuWrite(0x2000, 0x11);
    EXPECT_TRUE(answered);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_EQ(rig.chrRam[0x1800], 0x11);
  }
  rig.ppuWrite(0x27FF, 0x22);
  EXPECT_EQ(rig.chrRam[0x1FFF], 0x22);
  EXPECT_TRUE(rig.ppuRead(0x2000).first);
  EXPECT_EQ(rig.chr(0x2000), 0x11);
  // The console's.
  {
    const auto [answered, pins] = rig.ppuRead(0x2800);
    EXPECT_FALSE(answered);
    EXPECT_EQ(pins.data, 0x5A);
    EXPECT_TRUE(pins.ciramEnable);
    EXPECT_FALSE(pins.ciramA10);
  }
  EXPECT_FALSE(rig.ppuRead(0x2BFF).second.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2C00).second.ciramEnable);
  EXPECT_TRUE(rig.ppuRead(0x2C00).second.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2FFF).second.ciramA10);
  const Bytes ramBefore = rig.chrRam;
  {
    const auto [answered, pins] = rig.ppuWrite(0x2C00, 1);
    EXPECT_FALSE(answered);
    EXPECT_TRUE(pins.ciramEnable);
    EXPECT_EQ(rig.chrRam, ramBefore);
  }
  // Open bus.
  for (const std::uint16_t address : std::array<std::uint16_t, 3>{0x3000, 0x3EFF, 0x3FFF}) {
    const auto [answered, pins] = rig.ppuRead(address);
    EXPECT_FALSE(answered) << address;
    EXPECT_EQ(pins.data, 0x5A) << address;
    EXPECT_FALSE(pins.ciramEnable) << address;
  }
  {
    const auto [answered, pins] = rig.ppuWrite(0x3000, 0x77);
    EXPECT_FALSE(answered);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_EQ(rig.chrRam[0x1800], 0x11);
  }
  EXPECT_FALSE(rig.present(0x3000).ciramEnable);
  EXPECT_TRUE(rig.present(0x2800).ciramEnable);
  EXPECT_FALSE(rig.present(0x2800).ciramA10);
  EXPECT_TRUE(rig.present(0x2C00).ciramA10);
  EXPECT_FALSE(rig.present(0x0800).ciramEnable);
  EXPECT_EQ(rig.chrRam[0], 0xAB) << "an address alone writes nothing";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::FourScreen);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(irem74161Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
}

// "INES Mapper 077", Registers: "** BUS CONFLICTS **", "[CCCC PPPP]"; "Bus conflict", Emulating
// bus conflicts; "74161", Latch Implementation; "Mirroring", Memory Mirroring.
TEST(Irem74161Board, TheLatchTakesTheAndOfTheDataAndTheRomByte) {
  Rig rig = napoleon();
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x8000, 0xFF));
  EXPECT_EQ(rig.board, copy) << "the ROM's byte at $8000 is 0, so the latch loads 0";
  rig.write(0x9FF0, 0x21);
  EXPECT_EQ(irem74161Of(rig).prgBank, 1);
  EXPECT_EQ(irem74161Of(rig).chrBank, 2);
  EXPECT_EQ(rig.read(0x8000).second, 4);
  EXPECT_EQ(rig.read(0xA000).second, 5);
  EXPECT_EQ(rig.read(0xBFF0).second, 0xFA);
  EXPECT_EQ(rig.read(0xE000).second, 7);
  EXPECT_EQ(rig.chr(0x0000), 4);
  EXPECT_EQ(rig.chr(0x0400), 5);
  EXPECT_EQ(rig.chr(0x07FF), 0xFA);
  rig.write(0x9FF0, 0xFF);  // the byte there now $FB, bank 4's $1FF0
  EXPECT_EQ(irem74161Of(rig).prgBank, 3) << "$B in four banks";
  EXPECT_EQ(irem74161Of(rig).chrBank, 15);
  EXPECT_EQ(rig.read(0x8000).second, 12);
  EXPECT_EQ(rig.chr(0x0000), 30);
  EXPECT_EQ(rig.chr(0x0400), 31);
  EXPECT_EQ(rig.chr(0x07FF), 0xE0);
  rig.write(0x8000, 0xFF);  // the byte there 12
  EXPECT_EQ(irem74161Of(rig).prgBank, 0);
  EXPECT_EQ(irem74161Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x8000).second, 0);
  EXPECT_EQ(rig.chr(0x0000), 0);
  rig.write(0xE000, 0xFF);  // the byte there 3
  EXPECT_EQ(irem74161Of(rig).prgBank, 3);
  EXPECT_EQ(irem74161Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x8000).second, 12);
  EXPECT_EQ(rig.chr(0x0000), 0);
  rig.write(0xE001, 0xFF);  // the byte there 0
  EXPECT_EQ(irem74161Of(rig).prgBank, 0);

  Rig one = oneBank77();
  one.write(0x9FF0, 0xF1);
  EXPECT_EQ(irem74161Of(one).prgBank, 0) << "one bank: no bit kept";
  EXPECT_EQ(irem74161Of(one).chrBank, 3) << "$F in four banks";
  EXPECT_EQ(one.read(0x8000).second, 0);
  EXPECT_EQ(one.chr(0x0000), 6);
  EXPECT_EQ(one.chr(0x0400), 7);
}

// "INES Mapper 077", Registers.
TEST(Irem74161Board, TheBoardIsAValue) {
  EXPECT_EQ(Irem74161{}, Irem74161{});
  EXPECT_NE(Irem74161{.prgBank = 1}, Irem74161{});
  EXPECT_NE(Irem74161{.chrBank = 1}, Irem74161{});
  EXPECT_FALSE(irqAsserted(Irem74161{}));
  EXPECT_EQ(audioLevel(Irem74161{}), 0);
  Rig rig = napoleon();
  rig.write(0x9FF0, 0x21);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(irem74161Of(copy).prgBank, 1);
  EXPECT_EQ(irem74161Of(copy).chrBank, 2);
}

// ---- Irem74161Machine ----

// "INES Mapper 077", CHR Setup; "PPU registers", PPUADDR, PPUDATA and the read buffer; "PPU
// memory map", Hardware mapping; "Open bus behavior", PPU open bus; "PPU power up state": a
// Famicom's PPU takes the writes.
TEST(Irem74161Machine, TheNametablesAreTheBoardsRamAndTheConsoles) {
  ASSERT_EQ(nametableProgram77().size(), 149u);
  Nes m(NesConfig{.rom = napoleonNametableImage(), .console = Console::Famicom});
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.chrRam[0x1800], 0x11);
  EXPECT_EQ(s.chrRam[0x1C00], 0x22);
  EXPECT_EQ(s.ppu.ciram[0], 0x33);
  EXPECT_EQ(s.ppu.ciram[0x400], 0x44);
  EXPECT_EQ(s.chrRam[0], 0x66);
  for (const std::uint8_t byte : s.chrRam) {
    EXPECT_NE(byte, 0x55);
    EXPECT_NE(byte, 0x77);
  }
  for (const std::uint8_t byte : s.ppu.ciram) {
    EXPECT_NE(byte, 0x55) << "the $3000 write reaches nothing";
    EXPECT_NE(byte, 0x77) << "the $0000 write reaches a ROM";
  }
  EXPECT_EQ(s.ram[0x10], 0x00) << "a read of $3000 floats at the address's low byte";
  EXPECT_EQ(s.ram[0x11], 0x01);
  EXPECT_EQ(s.ram[0x12], 0x11);
  EXPECT_GE(s.cpu.pc, 0x8092);
  EXPECT_LE(s.cpu.pc, 0x8094);
  EXPECT_EQ(irem74161Of(s.board), Irem74161{});
}

// "INES Mapper 077", Registers; "Bus conflict", Emulating bus conflicts; "Cartridge connector",
// the pin list.
TEST(Irem74161Machine, TheLatchLoadsThroughTheConflictAndASnapshotCarriesTheBoard) {
  ASSERT_EQ(kLatchProgram77.size(), 45u);
  Nes a(NesConfig{.rom = napoleonLatchImage(), .console = Console::Famicom});
  (void)a.run(kFrame);
  EXPECT_EQ(a.state().ram[0x10], 2) << "2 KB bank 1 is 1 KB banks 2 and 3";
  EXPECT_EQ(a.state().ram[0x11], 4);
  EXPECT_EQ(irem74161Of(a.state().board).prgBank, 0);
  EXPECT_EQ(irem74161Of(a.state().board).chrBank, 2);
  EXPECT_GE(a.state().cpu.pc, 0x802A);
  EXPECT_LE(a.state().cpu.pc, 0x802C);
  Nes a2(NesConfig{.rom = napoleonLatchImage(), .console = Console::Famicom});
  a2.restore(a.state());
  EXPECT_EQ(a2.state(), a.state());
  stepCycles(a, 50);
  stepCycles(a2, 50);
  EXPECT_EQ(a2.state(), a.state());
  const Irem74161 before = irem74161Of(a.state().board);
  a.reset();
  EXPECT_EQ(irem74161Of(a.state().board), before) << "no reset line reaches the board";
  (void)a.run(kFrame);
  EXPECT_EQ(irem74161Of(a.state().board).chrBank, 2);
  EXPECT_EQ(a.state().ram[0x10], 2);

  Nes i(NesConfig{.rom = h3001IdleImage()});
  EXPECT_EQ(restoreRefusal(a, i.state()),
            "a snapshot of another cartridge: its CHR RAM is 0 bytes and this machine's is 8192");
  EXPECT_EQ(restoreRefusal(i, a.state()),
            "a snapshot of another cartridge: its CHR RAM is 8192 bytes and this machine's is 0");
  Nes t(NesConfig{.rom = tamS1BanksImage()});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(a, t.state()), refused);
  EXPECT_EQ(restoreRefusal(t, a.state()), refused);
}

// ---- Mapper78Board ----

// "INES Mapper 078", Overview; "NES 2.0 submappers", 078: 2 "Deprecated".
TEST(Mapper78Board, BoardForRefusals) {
  const std::string prg = "Mapper 78's board carries a power of two from 16 KB to 128 KB of PRG "
                          "ROM in 16 KB banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(78, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(78, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(78, 16, 16)), prg + "262144 bytes");
  const std::string chr = "Mapper 78's board carries 8 to 128 KB of CHR ROM in 8 KB banks and no "
                          "CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(78, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(78, 8, 32)), chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(78, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(78, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(78, 8, 16), {.prgRamBytes = 2048}),
            "Mapper 78's board carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(78, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "Mapper 78's board has no four-screen RAM; its latch drives CIRAM A10");
  const std::string deprecated = "submapper 2 of mapper 78 is a deprecated variant with fixed "
                                 "vertical mirroring and PRG RAM, which no cartridge used and "
                                 "which is not built";
  EXPECT_EQ(refusal(boardNes2Header(78, 8, 16, 2)), deprecated);
  EXPECT_EQ(refusal(boardHeader(78, 8, 16), {.submapper = 2}), deprecated);
  EXPECT_EQ(refusal(boardNes2Header(78, 8, 16, 4)), "submapper 4 is not one of mapper 78's");
  EXPECT_EQ(refusal(boardHeader(78, 8, 16), {.submapper = 15}),
            "submapper 15 is not one of mapper 78's");
}

// "INES Mapper 078", Overview, Bank Select, the paragraph on iNES headers; "NES 2.0
// submappers", 078; "iNES", Flags 6 bit 3.
TEST(Mapper78Board, BoardForAcceptsEveryShapeAndTheHeadersBitTellsTheWiring) {
  const Cartridge holy = cartridgeOf(kHolyHeader);
  EXPECT_EQ(holy.mapper, 78);
  EXPECT_EQ(holy.prgRom.size(), 131072u);
  EXPECT_EQ(holy.chrRom.size(), 131072u);
  EXPECT_EQ(holy.chrRamBytes, 0u);
  EXPECT_EQ(holy.prgRamBytes, 8192u);
  EXPECT_EQ(holy.mirroring, Mirroring::Horizontal);
  EXPECT_TRUE(holy.alternativeNametables);
  EXPECT_TRUE(holy.header.alternativeNametables);
  const Board board = boardFor(holy);
  ASSERT_TRUE(std::holds_alternative<Mapper78>(board));
  EXPECT_EQ(std::get<Mapper78>(board), Mapper78{});
  EXPECT_EQ(boardMirroring(board, holy), Mirroring::Horizontal)
      << "Holy Diver's wiring, the bit clear at power-on";

  const auto powerOn = [](const Cartridge& cartridge) {
    return boardMirroring(boardFor(cartridge), cartridge);
  };
  EXPECT_EQ(powerOn(cartridgeOf(boardHeader(78, 8, 16))), Mirroring::SingleScreenLower)
      << "Cosmo Carrier's wiring by the clear bit";
  EXPECT_EQ(powerOn(cartridgeOf(kHolyHeader, {.submapper = 1})), Mirroring::SingleScreenLower)
      << "the submapper wins over the bit";
  EXPECT_EQ(powerOn(cartridgeOf(boardHeader(78, 8, 16), {.submapper = 3})),
            Mirroring::Horizontal);
  const Cartridge overridden = cartridgeOf(kHolyHeader, {.mirroring = Mirroring::Vertical});
  EXPECT_FALSE(overridden.alternativeNametables);
  EXPECT_TRUE(overridden.header.alternativeNametables);
  EXPECT_EQ(powerOn(overridden), Mirroring::Horizontal)
      << "the bit as the header wrote it tells the wiring; the config's arrangement is not "
         "consulted";
  expectMapper78Accepted(boardNes2Header(78, 8, 16, 1));
  expectMapper78Accepted(boardNes2Header(78, 8, 16, 3));
  expectMapper78Accepted(boardNes2Header(78, 8, 16, 0));
  expectMapper78Accepted(boardHeader(78, 1, 1));
  expectMapper78Accepted(boardHeader(78, 8, 16, true));
  expectMapper78Accepted(boardHeader(78, 8, 16), {.prgRamBytes = 0});
  expectMapper78Accepted(boardHeader(78, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectMapper78Accepted(boardHeader(78, 8, 16), {.mirroring = Mirroring::Horizontal});
}

// "INES Mapper 078", Banks, Bank Select; "Mirroring", Horizontal, Single-Screen.
TEST(Mapper78Board, PowerOnMapsBankZeroUnderTheFixedLast) {
  EXPECT_EQ(Mapper78{}.prgBank, 0);
  EXPECT_FALSE(Mapper78{}.nametableBit);
  EXPECT_EQ(Mapper78{}.chrBank, 0);
  Rig rig = holyDiver();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{0, 1, 2, 3, 4, 5, 6, 7}));
  EXPECT_EQ(rig.chr(0x1FFF), 0xF8);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(mapper78Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig cosmo = cosmoCarrier();
  EXPECT_EQ(cosmo.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(cosmo.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(cosmo.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(windows(cosmo), (std::array<std::uint8_t, 8>{0, 1, 2, 3, 4, 5, 6, 7}));
  EXPECT_EQ(lines(cosmo), kLowLines);
  EXPECT_EQ(boardMirroring(cosmo.board, cosmo.c), Mirroring::SingleScreenLower);
  Rig bySubmapper = holyBySubmapper();
  EXPECT_EQ(lines(bySubmapper), kHorizontalLines);
  Rig byTell = cosmoByTell();
  EXPECT_EQ(lines(byTell), kLowLines);
}

// "INES Mapper 078", Bank Select: "CCCC MPPP", Hardware: "The last latched bit is connected
// directly to CIRAM A10 on Cosmo Carrier … On Holy Diver, that bit is connected to a 74HC00,
// which serves as a 2:1 mux of PPU A10 and PPU A11", Overview: "Subject to bus conflicts: Yes";
// "Bus conflict", Emulating bus conflicts; "Mirroring", Memory Mirroring.
TEST(Mapper78Board, TheLatchSelectsTheBanksAndDrivesBitThreeThroughEitherWiring) {
  Rig rig = holyDiver();
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x8000, 0xFF));
  EXPECT_EQ(rig.board, copy) << "the byte there 0";
  rig.write(0x9FF0, 0x2B);  // the byte there $FF
  EXPECT_EQ(mapper78Of(rig).prgBank, 3);
  EXPECT_TRUE(mapper78Of(rig).nametableBit);
  EXPECT_EQ(mapper78Of(rig).chrBank, 2);
  EXPECT_EQ(rig.read(0x8000).second, 6);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xF9);
  EXPECT_EQ(rig.read(0xA000).second, 7);
  EXPECT_EQ(rig.read(0xBFF0).second, 0xF8);
  EXPECT_EQ(rig.read(0xC000).second, 14) << "fixed";
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{16, 17, 18, 19, 20, 21, 22, 23}));
  EXPECT_EQ(rig.chr(0x03FF), 0xEF);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0x9FF0, 0xFF);  // the byte there $F9
  EXPECT_EQ(mapper78Of(rig).prgBank, 1);
  EXPECT_TRUE(mapper78Of(rig).nametableBit);
  EXPECT_EQ(mapper78Of(rig).chrBank, 15);
  EXPECT_EQ(rig.read(0x8000).second, 2);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{120, 121, 122, 123, 124, 125, 126, 127}));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0x8000, 0xFF);  // the byte there 2
  EXPECT_EQ(mapper78Of(rig).prgBank, 2);
  EXPECT_FALSE(mapper78Of(rig).nametableBit);
  EXPECT_EQ(mapper78Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x8000).second, 4);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{0, 1, 2, 3, 4, 5, 6, 7}));
  rig.write(0xE000, 0xFF);  // the byte there 15
  EXPECT_EQ(mapper78Of(rig).prgBank, 7);
  EXPECT_TRUE(mapper78Of(rig).nametableBit);
  EXPECT_EQ(mapper78Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  EXPECT_EQ(rig.read(0xA000).second, 15);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0xDFF0, 0xFF);  // the byte there $F1
  EXPECT_EQ(mapper78Of(rig).prgBank, 1);
  EXPECT_FALSE(mapper78Of(rig).nametableBit);
  EXPECT_EQ(mapper78Of(rig).chrBank, 15);
  EXPECT_EQ(rig.read(0x8000).second, 2);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{120, 121, 122, 123, 124, 125, 126, 127}));

  Rig cosmo = cosmoCarrier();
  cosmo.write(0x9FF0, 0x08);
  EXPECT_TRUE(mapper78Of(cosmo).nametableBit);
  EXPECT_EQ(mapper78Of(cosmo).prgBank, 0);
  EXPECT_EQ(mapper78Of(cosmo).chrBank, 0);
  EXPECT_EQ(lines(cosmo), kHighLines);
  EXPECT_EQ(boardMirroring(cosmo.board, cosmo.c), Mirroring::SingleScreenUpper);
  cosmo.write(0x9FF0, 0xF7);  // the byte still $FF, bank 0 in
  EXPECT_EQ(mapper78Of(cosmo).prgBank, 7);
  EXPECT_FALSE(mapper78Of(cosmo).nametableBit);
  EXPECT_EQ(mapper78Of(cosmo).chrBank, 15);
  EXPECT_EQ(lines(cosmo), kLowLines);
  EXPECT_EQ(boardMirroring(cosmo.board, cosmo.c), Mirroring::SingleScreenLower);
  EXPECT_EQ(cosmo.read(0x8000).second, 14);

  Rig one = oneBank78();
  EXPECT_EQ(one.read(0x8000).second, 0);
  EXPECT_EQ(one.read(0xC000).second, 0);
  EXPECT_EQ(one.read(0xE000).second, 1);
  one.write(0x9FF0, 0xFF);
  EXPECT_EQ(mapper78Of(one).prgBank, 0) << "no bank bit kept";
  EXPECT_EQ(mapper78Of(one).chrBank, 0);
  EXPECT_TRUE(mapper78Of(one).nametableBit);
  EXPECT_EQ(one.read(0x8000).second, 0);
  EXPECT_EQ(one.chr(0x0000), 0);
}

// "INES Mapper 078", Bank Select.
TEST(Mapper78Board, TheBoardIsAValue) {
  EXPECT_EQ(Mapper78{}, Mapper78{});
  EXPECT_NE(Mapper78{.prgBank = 1}, Mapper78{});
  EXPECT_NE(Mapper78{.nametableBit = true}, Mapper78{});
  EXPECT_NE(Mapper78{.chrBank = 1}, Mapper78{});
  EXPECT_FALSE(irqAsserted(Mapper78{}));
  EXPECT_EQ(audioLevel(Mapper78{}), 0);
  Rig rig = holyDiver();
  rig.write(0x9FF0, 0x2B);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(mapper78Of(copy).prgBank, 3);
  EXPECT_TRUE(mapper78Of(copy).nametableBit);
  EXPECT_EQ(mapper78Of(copy).chrBank, 2);
  const Rig cosmo = cosmoCarrier();
  EXPECT_EQ(boardMirroring(copy, cosmo.c), Mirroring::SingleScreenUpper)
      << "the wiring is the cartridge's, not the value's";
  EXPECT_EQ(boardMirroring(copy, rig.c), Mirroring::Vertical);
}

// ---- Mapper78Machine ----

// "INES Mapper 078", Bank Select, Hardware: "The two mirroring modes are not compatible";
// "Mirroring", Horizontal, Vertical, Single-Screen; "Bus conflict", Emulating bus conflicts;
// "PPU registers", PPUADDR and PPUDATA; "PPU power up state": a Famicom's PPU takes the writes.
TEST(Mapper78Machine, TheTwoWiringsLayTheNametablesDifferently) {
  ASSERT_EQ(nametableProgram78().size(), 93u);
  Nes h(NesConfig{.rom = holyNametableImage(), .console = Console::Famicom});
  Nes c(NesConfig{.rom = cosmoNametableImage(), .console = Console::Famicom, .submapper = 1});
  (void)h.run(kFrame);
  (void)c.run(kFrame);
  // Bit 3 set is vertical on Holy Diver's board and clear horizontal: $2000 and $2400 land in
  // the two kilobytes, then $2000 and $2800.
  EXPECT_EQ(h.state().ppu.ciram[0], 0x33);
  EXPECT_EQ(h.state().ppu.ciram[0x400], 0x44);
  // Bit 3 set is the upper screen on Cosmo Carrier's and clear the lower: the first two writes
  // both land in the upper kilobyte, the last two both in the lower.
  EXPECT_EQ(c.state().ppu.ciram[0], 0x44);
  EXPECT_EQ(c.state().ppu.ciram[0x400], 0x22);
  for (Nes* machine : {&h, &c}) {
    const NesState& s = machine->state();
    EXPECT_EQ(s.ram[0x10], 2) << "bank 1's first 8 KB bank";
    EXPECT_EQ(s.ram[0x11], 0) << "the AND with 0 cleared the latch";
    EXPECT_EQ(mapper78Of(s.board), Mapper78{});
    EXPECT_GE(s.cpu.pc, 0xE05A);
    EXPECT_LE(s.cpu.pc, 0xE05C);
  }
  const Cartridge holy = makeCartridge(holyNametableImage());
  const Cartridge cosmo = makeCartridge(cosmoNametableImage(), {.submapper = 1});
  EXPECT_EQ(boardMirroring(h.state().board, holy), Mirroring::Horizontal);
  EXPECT_EQ(boardMirroring(c.state().board, cosmo), Mirroring::SingleScreenLower);
}

// "Cartridge connector", the pin list; "NES 2.0 submappers", 078.
TEST(Mapper78Machine, ASnapshotCarriesTheLatchAndTheWiringIsTheCartridges) {
  Nes h(NesConfig{.rom = holyNametableImage(), .console = Console::Famicom});
  stepCycles(h, 100);
  const NesState at100 = h.state();
  EXPECT_TRUE(mapper78Of(at100.board).nametableBit) << "the latch $09 since cycle 97";
  Nes h2(NesConfig{.rom = holyNametableImage(), .console = Console::Famicom});
  h2.restore(at100);
  EXPECT_EQ(h2.state(), h.state());
  stepCycles(h, 40);
  stepCycles(h2, 40);
  EXPECT_EQ(h2.state(), h.state());
  Nes c(NesConfig{.rom = cosmoNametableImage(), .console = Console::Famicom, .submapper = 1});
  c.restore(at100);
  EXPECT_EQ(c.state(), at100) << "the same struct on both wirings";
  const Cartridge holy = makeCartridge(holyNametableImage());
  const Cartridge cosmo = makeCartridge(cosmoNametableImage(), {.submapper = 1});
  EXPECT_EQ(boardMirroring(c.state().board, cosmo), Mirroring::SingleScreenUpper);
  EXPECT_EQ(boardMirroring(at100.board, holy), Mirroring::Vertical) << "the same latch";
  (void)h.run(kFrame);
  const Mapper78 running = mapper78Of(h.state().board);
  h.reset();
  EXPECT_EQ(mapper78Of(h.state().board), running) << "no reset line reaches the board";
  Nes i(NesConfig{.rom = h3001IdleImage()});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(h, i.state()), refused);
  EXPECT_EQ(restoreRefusal(i, h.state()), refused);
}

// ---- TamS1Board ----

// "INES Mapper 097", the lead, Registers.
TEST(TamS1Board, BoardForRefusals) {
  const std::string prg = "TAM-S1 carries a power of two from 16 KB to 512 KB of PRG ROM in "
                          "16 KB banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(97, 0, 0)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(97, 3, 0)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(97, 64, 0)), prg + "1048576 bytes");
  const std::string chr = "TAM-S1 carries 8 KB of CHR, ROM or RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(97, 16, 2)), chr + "16384 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(97, 16, 1), {.chrRamBytes = 8192}),
            chr + "8192 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(97, 16, 0), {.prgRamBytes = 2048}),
            "TAM-S1 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(97, 16, 0), {.mirroring = Mirroring::FourScreen}),
            "TAM-S1 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 16,
                                .chrUnits = 0,
                                .mapper = 97,
                                .alternativeNametables = true})),
            "TAM-S1 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "TAM-S1 has no single-screen wiring; its register selects the two arrangements";
  EXPECT_EQ(refusal(boardHeader(97, 16, 0), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(97, 16, 0), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(97, 16, 0, 1, 0, 0, false, false, 7)),
            "no submapper of mapper 97 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(97, 16, 0), {.submapper = 2}),
            "no submapper of mapper 97 is defined; the header names 2");
}

// "INES Mapper 097", the lead; "iNES", bytes 4 and 5.
TEST(TamS1Board, BoardForAcceptsEveryShape) {
  const Cartridge yancha = cartridgeOf(boardHeader(97, 16, 0));
  EXPECT_EQ(yancha.mapper, 97);
  EXPECT_EQ(yancha.prgRom.size(), 262144u);
  EXPECT_TRUE(yancha.chrRom.empty());
  EXPECT_EQ(yancha.chrRamBytes, 8192u);
  EXPECT_EQ(yancha.prgRamBytes, 8192u);
  EXPECT_EQ(yancha.mirroring, Mirroring::Horizontal);
  const Board board = boardFor(yancha);
  ASSERT_TRUE(std::holds_alternative<TamS1>(board));
  EXPECT_EQ(std::get<TamS1>(board), TamS1{});
  expectTamS1Accepted(boardHeader(97, 1, 0));
  expectTamS1Accepted(boardHeader(97, 32, 0));
  expectTamS1Accepted(boardHeader(97, 2, 1));
  expectTamS1Accepted(boardHeader(97, 16, 0, true));
  expectTamS1Accepted(boardHeader(97, 16, 0), {.mirroring = Mirroring::Vertical});
  expectTamS1Accepted(boardHeader(97, 16, 0), {.prgRamBytes = 0});
  expectTamS1Accepted(boardNes2Header(97, 16, 0, 0, 0, 0, false, false, 7));
}

// "INES Mapper 097", PRG Setup: "{ -1} | $8000", Registers: "%0 = Horz (PPU A11)".
TEST(TamS1Board, PowerOnMapsTheLastBankAtEightThousandAndBankZeroAbove) {
  EXPECT_EQ(TamS1{}.prgBank, 0);
  EXPECT_FALSE(TamS1{}.verticalMirroring);
  Rig rig = yanchamaru();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xE1}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 31}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xE0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0xAB).first);
  EXPECT_EQ(rig.chr(0x0000), 0xAB);
  EXPECT_EQ(rig.chrRam[0], 0xAB);
  rig.ppuWrite(0x1FFF, 0xCD);
  EXPECT_EQ(rig.chrRam[0x1FFF], 0xCD);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(tamS1Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig rom = tamS1WithChrRom();
  EXPECT_EQ(rom.read(0x8000).second, 2);
  EXPECT_EQ(rom.read(0xC000).second, 0);
  EXPECT_EQ(windows(rom), (std::array<std::uint8_t, 8>{0, 1, 2, 3, 4, 5, 6, 7}));
  EXPECT_TRUE(rom.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rom.c.chrRom[0], 0);
}

// "INES Mapper 097", Registers: "$8000-BFFF: [M..P PPPP]", "This mapper does not have bus
// conflicts", PRG Setup; "Mirroring", Memory Mirroring.
TEST(TamS1Board, TheRegisterSelectsTheBankAtCThousandAndTheArrangement) {
  Rig rig = yanchamaru();
  rig.write(0x8000, 0x05);
  EXPECT_EQ(tamS1Of(rig).prgBank, 5);
  EXPECT_FALSE(tamS1Of(rig).verticalMirroring);
  EXPECT_EQ(rig.read(0xC000).second, 10);
  EXPECT_EQ(rig.read(0xDFF0).second, 0xF5);
  EXPECT_EQ(rig.read(0xE000).second, 11);
  EXPECT_EQ(rig.read(0x8000).second, 30) << "unmoved";
  rig.write(0xBFFF, 0x8A);
  EXPECT_EQ(tamS1Of(rig).prgBank, 10);
  EXPECT_TRUE(tamS1Of(rig).verticalMirroring);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(rig.read(0xC000).second, 20);
  rig.write(0x8000, 0x18);
  EXPECT_EQ(tamS1Of(rig).prgBank, 24) << "five bits kept";
  EXPECT_EQ(rig.read(0xC000).second, 16) << "24 in sixteen banks is 8";
  rig.write(0x8000, 0x7F);
  EXPECT_EQ(tamS1Of(rig).prgBank, 31);
  EXPECT_FALSE(tamS1Of(rig).verticalMirroring) << "bit 7 clear, bits 6-5 dropped";
  EXPECT_EQ(rig.read(0xC000).second, 30);
  EXPECT_EQ(rig.read(0xE000).second, 31);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  rig.write(0x8000, 0xDF);
  EXPECT_EQ(tamS1Of(rig).prgBank, 31);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0xA000, 0x01);
  EXPECT_EQ(tamS1Of(rig).prgBank, 1) << "the whole range $8000-$BFFF";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0xC000, 0x02));
  EXPECT_TRUE(rig.write(0xE000, 0x02));
  EXPECT_TRUE(rig.write(0xFFFF, 0x02));
  EXPECT_EQ(rig.board, copy) << "nothing lands above $BFFF";
  EXPECT_EQ(rig.read(0x8000).second, 30);
  EXPECT_EQ(rig.read(0xA000).second, 31);

  Rig wide = wideTamS1();
  wide.write(0x8000, 0x1F);
  EXPECT_EQ(wide.read(0xC000).second, 62);
  EXPECT_EQ(wide.read(0xE000).second, 63);
  EXPECT_EQ(wide.read(0x8000).second, 62) << "the last bank is bank 31: both windows show it";
}

// "INES Mapper 097", Registers.
TEST(TamS1Board, TheBoardIsAValue) {
  EXPECT_EQ(TamS1{}, TamS1{});
  EXPECT_NE(TamS1{.prgBank = 1}, TamS1{});
  EXPECT_NE(TamS1{.verticalMirroring = true}, TamS1{});
  EXPECT_FALSE(irqAsserted(TamS1{}));
  EXPECT_EQ(audioLevel(TamS1{}), 0);
  Rig rig = yanchamaru();
  rig.write(0x8000, 0x8A);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(tamS1Of(copy).prgBank, 10);
  EXPECT_TRUE(tamS1Of(copy).verticalMirroring);
}

// ---- TamS1Machine ----

// "INES Mapper 097", Registers, PRG Setup; "CPU power up state": the reset vector.
TEST(TamS1Machine, TheProgramInTheFixedBankSwitchesTheBankAboveIt) {
  ASSERT_EQ(kBanksProgram97.size(), 48u);
  Nes m(NesConfig{.rom = tamS1BanksImage()});
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ((std::array<std::uint8_t, 7>{s.ram[0x10], s.ram[0x11], s.ram[0x12], s.ram[0x13],
                                         s.ram[0x14], s.ram[0x15], s.ram[0x16]}),
            (std::array<std::uint8_t, 7>{0, 1, 0xFF, 6, 7, 30, 30}));
  EXPECT_EQ(tamS1Of(s.board).prgBank, 15);
  EXPECT_TRUE(tamS1Of(s.board).verticalMirroring);
  EXPECT_EQ(boardMirroring(s.board, makeCartridge(tamS1BanksImage())), Mirroring::Vertical);
  EXPECT_GE(s.cpu.pc, 0xA02D);
  EXPECT_LE(s.cpu.pc, 0xA02F);
}

// "Cartridge connector", the pin list.
TEST(TamS1Machine, ASnapshotCarriesTheRegisterAndAResetLeavesIt) {
  Nes m(NesConfig{.rom = tamS1BanksImage()});
  (void)m.run(kFrame);
  Nes m2(NesConfig{.rom = tamS1BanksImage()});
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());
  m.reset();
  EXPECT_EQ(tamS1Of(m.state().board), (TamS1{.prgBank = 15, .verticalMirroring = true}))
      << "no reset line reaches the board";
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 30) << "the program's first reads after the reset find bank 15";
  EXPECT_EQ(m.state().ram[0x11], 0xAD)
      << "$E000 is 8 KB bank 31's first byte, the program's own LDA";
  EXPECT_EQ(m.state().ram[0x13], 6);
  EXPECT_EQ(m.state().ram[0x15], 30);
  Nes n(NesConfig{.rom = napoleonLatchImage(), .console = Console::Famicom});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(m, n.state()), refused);
  EXPECT_EQ(restoreRefusal(n, m.state()), refused);
  Nes i(NesConfig{.rom = h3001IdleImage()});
  EXPECT_EQ(restoreRefusal(m, i.state()),
            "a snapshot of another cartridge: its CHR RAM is 0 bytes and this machine's is 8192");
}

}  // namespace
