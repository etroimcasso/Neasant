#include "neasant/mappers/jf11.h"
#include "neasant/mappers/jf13.h"
#include "neasant/mappers/jf17.h"
#include "neasant/mappers/mapper87.h"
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

// Jaleco's JF-17 board and mapper 92's, Jaleco's JF-13, the board of mapper 87 and Jaleco's JF-11
// on the pins and on the machine: the JF-17's 74161 latch through the bus conflict with its two
// selects loading on their strobes' rises and the speech lines held, the window layout by mapper
// number; the JF-13's two registers at $6000-$6FFF and $7000-$7FFF with no conflict; mapper 87's
// register with its two bits swapped over an unbanked ROM; the JF-11's register with GNROM's
// fields at $6000-$7FFF. Each case names the NESdev wiki page and section it is read from: "INES
// Mapper 072", "INES Mapper 086", "INES Mapper 087", "INES Mapper 092", "INES Mapper 140", "NES
// 2.0 submappers", "Mirroring", "Bus conflict", "74161", "Cartridge connector", "iNES", "NES
// 2.0", "PPU registers" and "PPU power up state".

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
using neasant::Jf11;
using neasant::Jf13;
using neasant::Jf17;
using neasant::makeCartridge;
using neasant::Mapper87;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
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
// a latch write there meets on the data lines.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program,
                   const Bytes& atOffset200 = {}) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000);
  const std::size_t last = (prgBanks - 1) * kPrgBank;
  placeProgram(image, last, program);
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

// Writes `program` at `offset` into every `bankBytes`-sized bank of the PRG area, so a program
// that switches its own bank lands on the same code.
void placeInEveryBank(Bytes& image, std::size_t bankBytes, std::size_t offset,
                      const Bytes& program) {
  const std::size_t prgBytes = std::size_t{image[4]} * kUnit;
  for (std::size_t bank = 0; bank < prgBytes / bankBytes; ++bank) {
    placeProgram(image, bank * bankBytes + offset, program);
  }
}

const Jf17& jf17Of(const Board& board) {
  return std::get<Jf17>(board);
}
const Jf13& jf13Of(const Board& board) {
  return std::get<Jf13>(board);
}
const Mapper87& mapper87Of(const Board& board) {
  return std::get<Mapper87>(board);
}
const Jf11& jf11Of(const Board& board) {
  return std::get<Jf11>(board);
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

const Jf17& jf17Of(const Rig& rig) {
  return jf17Of(rig.board);
}
const Jf13& jf13Of(const Rig& rig) {
  return jf13Of(rig.board);
}
const Mapper87& mapper87Of(const Rig& rig) {
  return mapper87Of(rig.board);
}
const Jf11& jf11Of(const Rig& rig) {
  return jf11Of(rig.board);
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

// The CIRAM enable outside the nametables: on for $3000, off for the pattern tables.
void expectCiramEnables(Rig& rig) {
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
}

// What every board here leaves alone: the PRG RAM window's reads and everything below it, the
// CHR ROM against a write, and the IRQ and audio outputs.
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
void expectJf17Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<Jf17>(header, overrides);
}
void expectJf13Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<Jf13>(header, overrides);
}
void expectMapper87Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<Mapper87>(header, overrides);
}
void expectJf11Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<Jf11>(header, overrides);
}

// The library's shapes the cases run on, each as marked 8 KB PRG banks and 1 KB CHR banks with
// the 8 KB of PRG RAM an iNES header infers. Moero!! Juudou Warriors and Moero!! Pro Tennis:
// 128 KB and 128 KB, vertical; Pinball Quest: the same, horizontal; the JF-17's smallest shape.
// Moero!! Pro Soccer: 256 KB and 128 KB. Moero!! Pro Yakyuu: 128 KB and 64 KB; the JF-13's
// smallest shape. The Goonies: 32 KB and 16 KB; Jajamaru no Daibouken: 32 KB and 32 KB; City
// Connection: 16 KB and 16 KB. Bio Senshi Dan: 128 KB and 128 KB; Mississippi Satsujin Jiken:
// 128 KB and 32 KB; the JF-11's smallest shape.
Rig juudou() {
  return Rig(ffAtOffset100(markedImage(boardHeader(72, 8, 16, true), 16, 128)));
}
Rig pinballQuest() {
  return Rig(ffAtOffset100(markedImage(boardHeader(72, 8, 16), 16, 128)));
}
Rig smallJf17() {
  return Rig(ffAtOffset100(markedImage(boardHeader(72, 1, 1), 2, 8)));
}
Rig proSoccer() {
  return Rig(ffAtOffset100(markedImage(boardHeader(92, 16, 16, true), 32, 128)));
}
Rig proYakyuu() {
  return Rig(markedImage(boardHeader(86, 8, 8, true), 16, 64));
}
Rig smallJf13() {
  return Rig(markedImage(boardHeader(86, 2, 1), 4, 8));
}
Rig goonies() {
  return Rig(markedImage(boardHeader(87, 2, 2, true), 4, 16));
}
Rig jajamaru() {
  return Rig(markedImage(boardHeader(87, 2, 4, true), 4, 32));
}
Rig cityConnection() {
  return Rig(markedImage(boardHeader(87, 1, 2, true), 2, 16));
}
Rig bioSenshi() {
  return Rig(markedImage(boardHeader(140, 8, 16, true), 16, 128));
}
Rig mississippi() {
  return Rig(markedImage(boardHeader(140, 8, 4, true), 16, 32));
}
Rig smallJf11() {
  return Rig(markedImage(boardHeader(140, 2, 1), 4, 8));
}

// The JF-17's program at $E000, the fixed bank: the byte at $8000 to $10; $83 to $E200, whose
// ROM byte is $FF, the PRG strobe rising with bank 3; the byte at $8000 to $11; $03 to $E200,
// the strobes cleared; $45, the CHR strobe rising with bank 5; $05; the byte at $0000 read
// through $2007 to $12; $81, the PRG strobe rising with bank 1; the byte at $8000 to $13; $85,
// the strobe held high; the byte at $8000 to $14; a jump to itself at $E042.
const Bytes kLatchProgram72{
    0xAD, 0x00, 0x80, 0x85, 0x10, 0xA9, 0x83, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85,
    0x11, 0xA9, 0x03, 0x8D, 0x00, 0xE2, 0xA9, 0x45, 0x8D, 0x00, 0xE2, 0xA9, 0x05, 0x8D,
    0x00, 0xE2, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD,
    0x07, 0x20, 0x85, 0x12, 0xA9, 0x81, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85, 0x13,
    0xA9, 0x85, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85, 0x14, 0x4C, 0x42, 0xE0};

// Mapper 92's program at $8000, the fixed first bank: the byte at $DFF0 to $10; $85 to $8100,
// whose ROM byte is $FF, the PRG strobe rising with bank 5; the bytes at $DFF0 and $E000 to $11
// and $12; the byte at $A000 to $13; $05; $8F, bank 15; the byte at $E000 to $14; a jump to
// itself at $8028.
const Bytes kLatchProgram92{0xAD, 0xF0, 0xDF, 0x85, 0x10, 0xA9, 0x85, 0x8D, 0x00, 0x81, 0xAD,
                            0xF0, 0xDF, 0x85, 0x11, 0xAD, 0x00, 0xE0, 0x85, 0x12, 0xAD, 0x00,
                            0xA0, 0x85, 0x13, 0xA9, 0x05, 0x8D, 0x00, 0x81, 0xA9, 0x8F, 0x8D,
                            0x00, 0x81, 0xAD, 0x00, 0xE0, 0x85, 0x14, 0x4C, 0x28, 0x80};

// The JF-13's program at $E000 under every 32 KB bank: the byte at $8000 to $10; $11 to $6000,
// PRG bank 1 and CHR bank 1; the byte at $8000 to $11; the byte at $0000 through $2007 to $12;
// $45, PRG bank 0 and CHR bank 5; the byte at $8000 to $13; the byte at $0000 to $14; $2A to
// $7000, track 10 with the reset line high and the start line low; a jump to itself at $E03E.
const Bytes kBanksProgram86{
    0xAD, 0x00, 0x80, 0x85, 0x10, 0xA9, 0x11, 0x8D, 0x00, 0x60, 0xAD, 0x00, 0x80, 0x85,
    0x11, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07,
    0x20, 0x85, 0x12, 0xA9, 0x45, 0x8D, 0x00, 0x60, 0xAD, 0x00, 0x80, 0x85, 0x13, 0xA9,
    0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85,
    0x14, 0xA9, 0x2A, 0x8D, 0x00, 0x70, 0x4C, 0x3E, 0xE0};

// Mapper 87's program at $E000: the byte at $0000 through $2007 to $10; $01 to $6000, bank 2;
// the byte at $0000 to $11; $02, bank 1; the byte at $0000 to $12; a jump to itself at $E03A.
const Bytes kBanksProgram87{
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20,
    0x85, 0x10, 0xA9, 0x01, 0x8D, 0x00, 0x60, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06,
    0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x11, 0xA9, 0x02, 0x8D, 0x00, 0x60,
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20,
    0x85, 0x12, 0x4C, 0x3A, 0xE0};

// The JF-11's program at $E000 under every 32 KB bank: the byte at $8000 to $10; $21 to $6000,
// PRG bank 2 and CHR bank 1; the byte at $8000 to $11; the byte at $0000 through $2007 to $12;
// $05, PRG bank 0 and CHR bank 5; the byte at $8000 to $13; the byte at $0000 to $14; a jump to
// itself at $E039.
const Bytes kBanksProgram140{
    0xAD, 0x00, 0x80, 0x85, 0x10, 0xA9, 0x21, 0x8D, 0x00, 0x60, 0xAD, 0x00, 0x80, 0x85,
    0x11, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07,
    0x20, 0x85, 0x12, 0xA9, 0x05, 0x8D, 0x00, 0x60, 0xAD, 0x00, 0x80, 0x85, 0x13, 0xA9,
    0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85,
    0x14, 0x4C, 0x39, 0xE0};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes jf17LatchImage() {
  return programImage(boardHeader(72, 8, 16, true), 16, kLatchProgram72, {0xFF});
}
Bytes jf17BankAtCImage() {
  Bytes image = ffAtOffset100(markedImage(boardHeader(92, 16, 16, true), 32, 128, 0x8000));
  placeProgram(image, 0, kLatchProgram92);
  vectorsInEveryBank(image, 16384, 0x8000);
  return image;
}
// The image under every 32 KB bank of a 128 KB board: `program` at $E000 and the vectors.
Bytes everyBankImage(const Header& header, std::size_t chrBanks, const Bytes& program) {
  Bytes image = markedImage(header, 16, chrBanks, 0xE000);
  placeInEveryBank(image, 32768, 0x6000, program);
  vectorsInEveryBank(image, 32768, 0xE000);
  return image;
}
Bytes jf13BanksImage() {
  return everyBankImage(boardHeader(86, 8, 8, true), 64, kBanksProgram86);
}
Bytes jf13IdleImage() {
  return everyBankImage(boardHeader(86, 8, 8, true), 64, kIdleProgram);
}
Bytes mapper87BanksImage() {
  return programImage(boardHeader(87, 2, 4, true), 4, kBanksProgram87);
}
Bytes jf11BanksImage() {
  return everyBankImage(boardHeader(140, 8, 16, true), 128, kBanksProgram140);
}

const std::string kOtherBoard = "a snapshot of another cartridge: its board is not this machine's";

// ---- Jf17Board ----

// "INES Mapper 072", Overview; "INES Mapper 092"; "NES 2.0 submappers"; "iNES", Flags 6; "NES
// 2.0", byte 8.
TEST(Jf17Board, BoardForRefusals) {
  const std::string prg = " carries a power of two from 16 KB to 256 KB of PRG ROM in 16 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(72, 0, 16)), "JF-17" + prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(72, 3, 16)), "JF-17" + prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(72, 32, 16)), "JF-17" + prg + "524288 bytes");
  EXPECT_EQ(refusal(boardHeader(92, 3, 16)), "Mapper 92's board" + prg + "49152 bytes");
  const std::string chr =
      " carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(72, 8, 0)),
            "JF-17" + chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(72, 8, 32)),
            "JF-17" + chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(72, 8, 3)),
            "JF-17" + chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(72, 8, 16), {.chrRamBytes = 8192}),
            "JF-17" + chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(92, 16, 0)),
            "Mapper 92's board" + chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(72, 8, 16), {.prgRamBytes = 2048}),
            "JF-17 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(72, 8, 16), {.prgRamBytes = 16384}),
            "JF-17 carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(72, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "JF-17 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 72,
                                .alternativeNametables = true})),
            "JF-17 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      " has no single-screen wiring; a cuttable trace fixes horizontal or vertical";
  EXPECT_EQ(refusal(boardHeader(72, 8, 16), {.mirroring = Mirroring::SingleScreenLower}),
            "JF-17" + single);
  EXPECT_EQ(refusal(boardHeader(72, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}),
            "JF-17" + single);
  EXPECT_EQ(refusal(boardHeader(92, 16, 16), {.mirroring = Mirroring::SingleScreenLower}),
            "Mapper 92's board" + single);
  EXPECT_EQ(refusal(boardNes2Header(72, 8, 16, 1)),
            "no submapper of mapper 72 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(92, 16, 16), {.submapper = 2}),
            "no submapper of mapper 92 is defined; the header names 2");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("69 (FME-7), 70 (Family Trainer, Kamen Rider Club), 72 (JF-17), "
                         "73 (VRC3)"),
            std::string::npos)
      << unbuilt;
  EXPECT_NE(unbuilt.find("85 (VRC7), 86 (JF-13), 87 (J87), 88 (Namco 108, 128 KB CHR), "
                         "89 (Sunsoft-2, Sunsoft-3 board), 92 (JF-17, the bank at $C000), "
                         "93 (Sunsoft-2, Sunsoft-3R board), 95 (NAMCOT-3425)"),
            std::string::npos)
      << unbuilt;
  EXPECT_NE(unbuilt.find("119 (TQROM), 140 (JF-11, JF-14), "
                         "152 (Arkanoid II, Gegege no Kitarou 2), 159 (LZ93D50, X24C01), "
                         "184 (Sunsoft-1), 206 (Namco 108)"),
            std::string::npos)
      << unbuilt;
}

// "INES Mapper 072", Overview, Notes; "INES Mapper 092"; "iNES", bytes 4, 5, 6 and 8.
TEST(Jf17Board, BoardForAcceptsEveryShapeOnBothMappers) {
  expectJf17Accepted(boardHeader(72, 8, 16, true));
  expectJf17Accepted(boardHeader(72, 8, 16));
  expectJf17Accepted(boardHeader(92, 16, 16, true));
  expectJf17Accepted(boardHeader(72, 1, 1));
  expectJf17Accepted(boardHeader(72, 16, 8));
  expectJf17Accepted(boardHeader(92, 1, 1));
  expectJf17Accepted(boardHeader(72, 8, 16), {.prgRamBytes = 0});
  expectJf17Accepted(boardNes2Header(72, 8, 16, 0));
  expectJf17Accepted(boardNes2Header(92, 16, 16, 0));
  const Cartridge juudouCart = cartridgeOf(boardHeader(72, 8, 16, true));
  EXPECT_EQ(juudouCart.mapper, 72);
  EXPECT_EQ(juudouCart.submapper, 0);
  EXPECT_EQ(juudouCart.prgRom.size(), 131072u);
  EXPECT_EQ(juudouCart.chrRom.size(), 131072u);
  EXPECT_EQ(juudouCart.chrRamBytes, 0u);
  EXPECT_EQ(juudouCart.prgRamBytes, 8192u);
  EXPECT_FALSE(juudouCart.battery);
  EXPECT_EQ(juudouCart.mirroring, Mirroring::Vertical);
  const Cartridge soccerCart = cartridgeOf(boardHeader(92, 16, 16, true));
  EXPECT_EQ(soccerCart.mapper, 92);
  EXPECT_EQ(soccerCart.prgRom.size(), 262144u);
  EXPECT_EQ(soccerCart.chrRom.size(), 131072u);
  EXPECT_EQ(soccerCart.mirroring, Mirroring::Vertical);
}

// "INES Mapper 072", PRG Setup, Overview; "INES Mapper 092", PRG Setup; "Mirroring", Vertical,
// Horizontal.
TEST(Jf17Board, PowerOnMapsBankZeroUnderTheFixedLastOnMapper72AndOverTheFixedFirstOnMapper92) {
  const Jf17 fresh{};
  EXPECT_EQ(fresh.prgBank, 0);
  EXPECT_EQ(fresh.chrBank, 0);
  EXPECT_FALSE(fresh.prgStrobe);
  EXPECT_FALSE(fresh.chrStrobe);
  EXPECT_FALSE(fresh.speechResetLine);
  EXPECT_FALSE(fresh.speechStartLine);

  Rig rig = juudou();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x8100), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14})) << "the last of eight 16 KB banks";
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  expectNothingBelowTheRom(rig);
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  EXPECT_EQ(rig.chr(0x1FFF), 0xF8);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  EXPECT_FALSE(irqAsserted(jf17Of(rig)));
  EXPECT_EQ(audioLevel(jf17Of(rig)), 0);

  Rig pinball = pinballQuest();
  EXPECT_EQ(lines(pinball), kHorizontalLines);
  EXPECT_EQ(boardMirroring(pinball.board, pinball.c), Mirroring::Horizontal);

  Rig soccer = proSoccer();
  EXPECT_EQ(soccer.read(0x8000).second, 0);
  EXPECT_EQ(soccer.read(0xA000).second, 1);
  EXPECT_EQ(soccer.read(0xBFF0).second, 0xFE);
  EXPECT_EQ(soccer.read(0xC000).second, 0) << "bank 0 in both windows at power-on";
  EXPECT_EQ(soccer.read(0xDFF0).second, 0xFF);
  EXPECT_EQ(soccer.read(0xE000).second, 1);
  EXPECT_EQ(soccer.read(0xFFF0).second, 0xFE);
  EXPECT_EQ(windows(soccer), chrBankWindows(0));

  Rig small = smallJf17();
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 1);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
}

// "INES Mapper 072", PRG Bank select, CHR Bank select, Audio playback control, Hardware, Disch's
// notes: "Commands (PC bits together)", the $43/$03 example; "INES Mapper 092", PRG Setup; "Bus
// conflict", Emulating bus conflicts; "74161", Latch Implementation; "Mirroring", Memory
// Mirroring.
TEST(Jf17Board, TheLatchLoadsASelectOnItsStrobesRiseThroughTheConflict) {
  Rig rig = juudou();
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x8000, 0xFF));
  EXPECT_EQ(rig.board, copy) << "the ROM's byte at $8000 is 0: the AND is 0";

  EXPECT_TRUE(rig.write(0x8100, 0x83));
  EXPECT_EQ(jf17Of(rig).prgBank, 3);
  EXPECT_TRUE(jf17Of(rig).prgStrobe);
  EXPECT_FALSE(jf17Of(rig).chrStrobe);
  EXPECT_EQ(jf17Of(rig).chrBank, 0);
  EXPECT_FALSE(jf17Of(rig).speechResetLine);
  EXPECT_FALSE(jf17Of(rig).speechStartLine);
  EXPECT_EQ(rig.read(0x8000).second, 6);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xF9);
  EXPECT_EQ(rig.read(0xA000).second, 7);
  EXPECT_EQ(rig.read(0xBFF0).second, 0xF8);
  EXPECT_EQ(rig.read(0xC000).second, 14);
  EXPECT_EQ(rig.read(0xE000).second, 15);
  EXPECT_EQ(windows(rig), chrBankWindows(0));

  rig.write(0x8100, 0x85);
  EXPECT_EQ(jf17Of(rig).prgBank, 3) << "the strobe stayed high: no load";
  EXPECT_TRUE(jf17Of(rig).prgStrobe);
  EXPECT_EQ(rig.read(0x8000).second, 6);
  rig.write(0x8100, 0x05);
  EXPECT_FALSE(jf17Of(rig).prgStrobe);
  EXPECT_EQ(jf17Of(rig).prgBank, 3) << "nothing loads on a fall";
  EXPECT_EQ(rig.read(0x8000).second, 6);
  rig.write(0x8100, 0x81);
  EXPECT_EQ(jf17Of(rig).prgBank, 1);
  EXPECT_EQ(rig.read(0x8000).second, 2);

  rig.write(0x8100, 0x4A);
  EXPECT_TRUE(jf17Of(rig).chrStrobe);
  EXPECT_EQ(jf17Of(rig).chrBank, 10);
  EXPECT_FALSE(jf17Of(rig).prgStrobe);
  EXPECT_EQ(jf17Of(rig).prgBank, 1);
  EXPECT_EQ(windows(rig), chrBankWindows(10));
  EXPECT_EQ(rig.chr(0x03FF), 0xAF);
  rig.write(0x8100, 0x4C);
  EXPECT_EQ(jf17Of(rig).chrBank, 10) << "held";
  rig.write(0x8100, 0xCC);
  EXPECT_EQ(jf17Of(rig).prgBank, 4) << "$C within eight banks";
  EXPECT_EQ(jf17Of(rig).chrBank, 10) << "bit 6 stayed high";
  EXPECT_EQ(rig.read(0x8000).second, 8);
  EXPECT_EQ(rig.read(0xA000).second, 9);
  rig.write(0x8100, 0x00);
  EXPECT_FALSE(jf17Of(rig).prgStrobe);
  EXPECT_FALSE(jf17Of(rig).chrStrobe);
  EXPECT_EQ(jf17Of(rig).prgBank, 4);
  EXPECT_EQ(jf17Of(rig).chrBank, 10);
  EXPECT_EQ(rig.read(0x8000).second, 8);
  EXPECT_EQ(windows(rig), chrBankWindows(10));

  rig.write(0x8100, 0xC2);
  EXPECT_EQ(jf17Of(rig).prgBank, 2) << "both rise on one write";
  EXPECT_EQ(jf17Of(rig).chrBank, 2);
  EXPECT_EQ(rig.read(0x8000).second, 4);
  EXPECT_EQ(windows(rig), chrBankWindows(2));
  rig.write(0x8100, 0x00);
  rig.write(0x8100, 0x43);
  EXPECT_EQ(jf17Of(rig).chrBank, 3);
  EXPECT_EQ(jf17Of(rig).prgBank, 2);
  EXPECT_EQ(windows(rig), chrBankWindows(3));
  rig.write(0x8100, 0x03);
  EXPECT_FALSE(jf17Of(rig).chrStrobe);
  EXPECT_EQ(jf17Of(rig).chrBank, 3);
  EXPECT_EQ(windows(rig), chrBankWindows(3)) << "the page's $43, $03";

  rig.write(0x8100, 0x30);
  EXPECT_TRUE(jf17Of(rig).speechResetLine);
  EXPECT_TRUE(jf17Of(rig).speechStartLine);
  EXPECT_FALSE(jf17Of(rig).prgStrobe);
  EXPECT_FALSE(jf17Of(rig).chrStrobe);
  EXPECT_EQ(jf17Of(rig).prgBank, 2);
  EXPECT_EQ(jf17Of(rig).chrBank, 3);
  EXPECT_EQ(audioLevel(jf17Of(rig)), 0);
  rig.write(0x8100, 0x10);
  EXPECT_FALSE(jf17Of(rig).speechResetLine);
  EXPECT_TRUE(jf17Of(rig).speechStartLine);
  EXPECT_EQ(audioLevel(jf17Of(rig)), 0);
  rig.write(0x8100, 0x20);
  EXPECT_TRUE(jf17Of(rig).speechResetLine);
  EXPECT_FALSE(jf17Of(rig).speechStartLine);
  EXPECT_EQ(audioLevel(jf17Of(rig)), 0);
  rig.write(0x8100, 0x00);
  EXPECT_FALSE(jf17Of(rig).speechResetLine);
  EXPECT_FALSE(jf17Of(rig).speechStartLine);
  EXPECT_EQ(audioLevel(jf17Of(rig)), 0);

  EXPECT_TRUE(rig.write(0xE100, 0x87)) << "the fixed bank's $FF";
  EXPECT_EQ(jf17Of(rig).prgBank, 7);
  EXPECT_TRUE(jf17Of(rig).prgStrobe);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xF1);
  EXPECT_EQ(rig.read(0xA000).second, 15);
  EXPECT_EQ(rig.read(0xC000).second, 14);
  rig.write(0x8000, 0xFF);
  EXPECT_FALSE(jf17Of(rig).prgStrobe) << "the byte there is $0E";
  EXPECT_EQ(jf17Of(rig).prgBank, 7);
  EXPECT_FALSE(jf17Of(rig).speechResetLine);
  EXPECT_FALSE(jf17Of(rig).speechStartLine);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  rig.write(0xDFF0, 0x8F);
  EXPECT_EQ(jf17Of(rig).prgBank, 1) << "$8F ANDed with $F1 is $81";
  EXPECT_EQ(rig.read(0x8000).second, 2);
  rig.write(0xFFF0, 0xC7);
  EXPECT_EQ(jf17Of(rig).prgBank, 1) << "$C7 ANDed with $F0 is $C0: the PRG strobe stayed high";
  EXPECT_EQ(jf17Of(rig).chrBank, 0) << "bit 6 rose with the nibble 0";
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  EXPECT_FALSE(jf17Of(rig).speechResetLine);
  EXPECT_FALSE(jf17Of(rig).speechStartLine);

  Rig soccer = proSoccer();
  soccer.write(0x8100, 0x8B);
  EXPECT_EQ(jf17Of(soccer).prgBank, 11);
  EXPECT_EQ(soccer.read(0xC000).second, 22);
  EXPECT_EQ(soccer.read(0xDFF0).second, 0xE9);
  EXPECT_EQ(soccer.read(0xE000).second, 23);
  EXPECT_EQ(soccer.read(0x8000).second, 0);
  EXPECT_EQ(soccer.read(0xA000).second, 1);
  soccer.write(0x8100, 0x00);
  soccer.write(0x8100, 0x8F);
  EXPECT_EQ(jf17Of(soccer).prgBank, 15);
  EXPECT_EQ(soccer.read(0xC000).second, 30);
  EXPECT_EQ(soccer.read(0xE000).second, 31);
  soccer.write(0x8100, 0x00);
  soccer.write(0x8100, 0x47);
  EXPECT_EQ(jf17Of(soccer).chrBank, 7);
  EXPECT_EQ(windows(soccer), chrBankWindows(7));

  Rig small = smallJf17();
  small.write(0x8100, 0x87);
  EXPECT_EQ(jf17Of(small).prgBank, 0) << "no bit kept over one bank";
  EXPECT_TRUE(jf17Of(small).prgStrobe);
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xC000).second, 0);
  small.write(0x8100, 0x00);
  small.write(0x8100, 0x47);
  EXPECT_EQ(jf17Of(small).chrBank, 0);
  EXPECT_EQ(windows(small), chrBankWindows(0));
  small.write(0x8100, 0x00);
  small.write(0x8100, 0xC5);
  EXPECT_TRUE(jf17Of(small).prgStrobe);
  EXPECT_TRUE(jf17Of(small).chrStrobe);
  EXPECT_EQ(jf17Of(small).prgBank, 0);
  EXPECT_EQ(jf17Of(small).chrBank, 0);
}

// "INES Mapper 072", Registers.
TEST(Jf17Board, TheBoardIsAValue) {
  EXPECT_EQ(Jf17{}, Jf17{});
  EXPECT_NE(Jf17{.prgBank = 1}, Jf17{});
  EXPECT_NE(Jf17{.chrBank = 1}, Jf17{});
  EXPECT_NE(Jf17{.prgStrobe = true}, Jf17{});
  EXPECT_NE(Jf17{.chrStrobe = true}, Jf17{});
  EXPECT_NE(Jf17{.speechResetLine = true}, Jf17{});
  EXPECT_NE(Jf17{.speechStartLine = true}, Jf17{});
  EXPECT_FALSE(irqAsserted(Jf17{}));
  EXPECT_EQ(audioLevel(Jf17{.speechResetLine = true, .speechStartLine = true}), 0);
  Rig rig = juudou();
  rig.write(0x8100, 0xC3);
  rig.write(0x8100, 0x30);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(jf17Of(copy).prgBank, 3);
  EXPECT_EQ(jf17Of(copy).chrBank, 3);
  EXPECT_FALSE(jf17Of(copy).prgStrobe);
  EXPECT_FALSE(jf17Of(copy).chrStrobe);
  EXPECT_TRUE(jf17Of(copy).speechResetLine);
  EXPECT_TRUE(jf17Of(copy).speechStartLine);
}

// ---- Jf17Machine ----

// "INES Mapper 072", Registers, Disch's notes; "Bus conflict", Emulating bus conflicts; "PPU
// registers", PPUADDR, PPUDATA and the read buffer; "PPU power up state": a Famicom's PPU takes
// the writes; "Cartridge connector", the pin list.
TEST(Jf17Machine, TheLatchSwitchesTheBankUnderTheFixedLast) {
  ASSERT_EQ(kLatchProgram72.size(), 69u);
  const Bytes image = jf17LatchImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0);
  EXPECT_EQ(s.ram[0x11], 6) << "8 KB bank 6 under 16 KB bank 3";
  EXPECT_EQ(s.ram[0x12], 0x28) << "1 KB bank 40 under 8 KB CHR bank 5";
  EXPECT_EQ(s.ram[0x13], 2);
  EXPECT_EQ(s.ram[0x14], 2) << "the $85 write loads nothing";
  EXPECT_EQ(jf17Of(s.board).prgBank, 1);
  EXPECT_EQ(jf17Of(s.board).chrBank, 5);
  EXPECT_TRUE(jf17Of(s.board).prgStrobe);
  EXPECT_FALSE(jf17Of(s.board).chrStrobe);
  EXPECT_FALSE(jf17Of(s.board).speechResetLine);
  EXPECT_FALSE(jf17Of(s.board).speechStartLine);
  EXPECT_GE(s.cpu.pc, 0xE042);
  EXPECT_LE(s.cpu.pc, 0xE044);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Jf17 before = jf17Of(m.state().board);
  m.reset();
  EXPECT_EQ(jf17Of(m.state().board), before) << "no reset line reaches the board";
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 2) << "bank 1 in after the reset";
  EXPECT_EQ(m.state().ram[0x11], 2) << "the $83 write finds the PRG strobe still high";
  EXPECT_EQ(m.state().ram[0x12], 0x28) << "the $45 write finds the CHR strobe low";
  EXPECT_EQ(m.state().ram[0x13], 2);
  EXPECT_EQ(m.state().ram[0x14], 2);
}

// "INES Mapper 092", PRG Setup; "INES Mapper 072", Registers; "Cartridge connector", the pin
// list.
TEST(Jf17Machine, OnMapper92TheLatchSwitchesTheBankOverTheFixedFirst) {
  ASSERT_EQ(kLatchProgram92.size(), 43u);
  const Bytes image = jf17BankAtCImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0xFF) << "bank 0's $1FF0 byte";
  EXPECT_EQ(s.ram[0x11], 0xF5) << "8 KB bank 10 under 16 KB bank 5";
  EXPECT_EQ(s.ram[0x12], 11);
  EXPECT_EQ(s.ram[0x13], 1) << "the fixed bank 0's second half";
  EXPECT_EQ(s.ram[0x14], 31) << "8 KB bank 31 under 16 KB bank 15";
  EXPECT_EQ(jf17Of(s.board).prgBank, 15);
  EXPECT_TRUE(jf17Of(s.board).prgStrobe);
  EXPECT_EQ(jf17Of(s.board).chrBank, 0);
  EXPECT_GE(s.cpu.pc, 0x8028);
  EXPECT_LE(s.cpu.pc, 0x802A);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Jf17 before = jf17Of(m.state().board);
  m.reset();
  EXPECT_EQ(jf17Of(m.state().board), before);
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 0xE1) << "bank 15 in after the reset: 8 KB bank 30's byte";

  Nes j(NesConfig{.rom = jf13BanksImage(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, j.state()), kOtherBoard);
  EXPECT_EQ(restoreRefusal(j, m.state()), kOtherBoard);
}

// ---- Jf13Board ----

// "INES Mapper 086", Hardware, PRG and CHR bank.
TEST(Jf13Board, BoardForRefusals) {
  const std::string prg = "JF-13 carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(86, 1, 8)), prg + "16384 bytes");
  EXPECT_EQ(refusal(boardHeader(86, 6, 8)), prg + "98304 bytes");
  EXPECT_EQ(refusal(boardHeader(86, 16, 8)), prg + "262144 bytes");
  const std::string chr =
      "JF-13 carries 8 to 64 KB of CHR ROM in 8 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(86, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(86, 8, 16)), chr + "131072 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(86, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(86, 8, 8), {.chrRamBytes = 8192}),
            chr + "65536 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(86, 8, 8), {.prgRamBytes = 2048}),
            "JF-13 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(86, 8, 8), {.mirroring = Mirroring::FourScreen}),
            "JF-13 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 8,
                                .mapper = 86,
                                .alternativeNametables = true})),
            "JF-13 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "JF-13 has no single-screen wiring; its nametable arrangement is fixed";
  EXPECT_EQ(refusal(boardHeader(86, 8, 8), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(86, 8, 8), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(86, 8, 8, 1)),
            "no submapper of mapper 86 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(86, 8, 8), {.submapper = 2}),
            "no submapper of mapper 86 is defined; the header names 2");
}

// "INES Mapper 086", the lead, Hardware; "iNES", bytes 4, 5, 6 and 8.
TEST(Jf13Board, BoardForAcceptsTheShape) {
  const Cartridge yakyuu = cartridgeOf(boardHeader(86, 8, 8, true));
  EXPECT_EQ(yakyuu.mapper, 86);
  EXPECT_EQ(yakyuu.prgRom.size(), 131072u);
  EXPECT_EQ(yakyuu.chrRom.size(), 65536u);
  EXPECT_EQ(yakyuu.chrRamBytes, 0u);
  EXPECT_EQ(yakyuu.prgRamBytes, 8192u);
  EXPECT_EQ(yakyuu.mirroring, Mirroring::Vertical);
  expectJf13Accepted(boardHeader(86, 8, 8, true));
  expectJf13Accepted(boardHeader(86, 8, 8));
  expectJf13Accepted(boardHeader(86, 2, 1));
  expectJf13Accepted(boardHeader(86, 4, 4));
  expectJf13Accepted(boardHeader(86, 8, 8), {.prgRamBytes = 0});
  expectJf13Accepted(boardNes2Header(86, 8, 8, 0));
}

// "INES Mapper 086", Hardware; "Mirroring", Vertical.
TEST(Jf13Board, PowerOnMapsBankZeroAndTheWindowAnswersNothing) {
  const Jf13 fresh{};
  EXPECT_EQ(fresh.prgBank, 0);
  EXPECT_EQ(fresh.chrBank, 0);
  EXPECT_EQ(fresh.speechTrack, 0);
  EXPECT_FALSE(fresh.speechStartLine);
  EXPECT_FALSE(fresh.speechResetLine);

  Rig rig = proYakyuu();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFC}));
  EXPECT_EQ(rig.read(0x6FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{false, 0x5A}));
  expectNothingBelowTheRom(rig);
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  EXPECT_EQ(rig.chr(0x1FFF), 0xF8);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  EXPECT_EQ(audioLevel(jf13Of(rig)), 0);
}

// "INES Mapper 086", PRG and CHR bank: ".CPP ..CC", Hardware: "no bus conflicts either";
// "Mirroring", Memory Mirroring.
TEST(Jf13Board, TheBankRegisterSelectsBothBanks) {
  Rig rig = proYakyuu();
  EXPECT_TRUE(rig.write(0x6000, 0x30));
  EXPECT_EQ(jf13Of(rig).prgBank, 3);
  EXPECT_EQ(jf13Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x8000).second, 12);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xF3);
  EXPECT_EQ(rig.read(0xE000).second, 15);
  EXPECT_EQ(rig.read(0xFFF0).second, 0xF0);
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  rig.write(0x6000, 0x13);
  EXPECT_EQ(jf13Of(rig).prgBank, 1);
  EXPECT_EQ(jf13Of(rig).chrBank, 3);
  EXPECT_EQ(rig.read(0x8000).second, 4);
  EXPECT_EQ(windows(rig), chrBankWindows(3));
  EXPECT_EQ(rig.chr(0x03FF), 0xE7);
  rig.write(0x6000, 0x41);
  EXPECT_EQ(jf13Of(rig).prgBank, 0);
  EXPECT_EQ(jf13Of(rig).chrBank, 5) << "bit 6 over bits 1-0";
  EXPECT_EQ(windows(rig), chrBankWindows(5));
  rig.write(0x6FFF, 0x63);
  EXPECT_EQ(jf13Of(rig).prgBank, 2);
  EXPECT_EQ(jf13Of(rig).chrBank, 7);
  EXPECT_EQ(rig.read(0x8000).second, 8);
  EXPECT_EQ(windows(rig), chrBankWindows(7));
  EXPECT_EQ(rig.chr(0x1FFF), 0xC0);
  rig.write(0x6000, 0xFF);
  EXPECT_EQ(jf13Of(rig).prgBank, 3);
  EXPECT_EQ(jf13Of(rig).chrBank, 7);
  rig.write(0x6000, 0x8C);
  EXPECT_EQ(jf13Of(rig).prgBank, 0) << "bits 7, 3 and 2 dropped";
  EXPECT_EQ(jf13Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x6FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(jf13Of(rig).speechTrack, 0);
  EXPECT_FALSE(jf13Of(rig).speechStartLine);
  EXPECT_FALSE(jf13Of(rig).speechResetLine);
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x8000, 0xFF));
  EXPECT_TRUE(rig.write(0xC000, 0x13));
  EXPECT_TRUE(rig.write(0xE000, 0x13));
  EXPECT_TRUE(rig.write(0xFFFF, 0xFF));
  EXPECT_EQ(rig.board, copy) << "a write to the ROM lands nowhere";

  Rig small = smallJf13();
  small.write(0x6000, 0x73);
  EXPECT_EQ(jf13Of(small).prgBank, 0);
  EXPECT_EQ(jf13Of(small).chrBank, 0);
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(windows(small), chrBankWindows(0));
}

// "INES Mapper 086", Audio control: "..RP TTTT", Hardware.
TEST(Jf13Board, TheSpeechRegisterIsHeldAndDrivesNothing) {
  Rig rig = proYakyuu();
  struct Step {
    std::uint16_t address;
    std::uint8_t value;
    std::uint8_t track;
    bool start;
    bool reset;
  };
  const std::array<Step, 6> steps{{{0x7000, 0x1A, 10, true, false},
                                   {0x7FFF, 0x25, 5, false, true},
                                   {0x7000, 0xFF, 15, true, true},
                                   {0x7000, 0x10, 0, true, false},
                                   {0x7000, 0x30, 0, true, true},
                                   {0x7000, 0x00, 0, false, false}}};
  for (const Step& step : steps) {
    EXPECT_TRUE(rig.write(step.address, step.value));
    EXPECT_EQ(jf13Of(rig).speechTrack, step.track) << int{step.value};
    EXPECT_EQ(jf13Of(rig).speechStartLine, step.start) << int{step.value};
    EXPECT_EQ(jf13Of(rig).speechResetLine, step.reset) << int{step.value};
    EXPECT_EQ(jf13Of(rig).prgBank, 0);
    EXPECT_EQ(jf13Of(rig).chrBank, 0);
    EXPECT_EQ(audioLevel(jf13Of(rig)), 0);
    EXPECT_EQ(boardAudioLevel(rig.board), 0);
    EXPECT_EQ(rig.read(0x7000), (CpuAnswer{false, 0x5A}));
    EXPECT_EQ(rig.read(0x8000).second, 0);
    EXPECT_EQ(windows(rig), chrBankWindows(0));
  }
}

// "INES Mapper 086", Registers.
TEST(Jf13Board, TheBoardIsAValue) {
  EXPECT_EQ(Jf13{}, Jf13{});
  EXPECT_NE(Jf13{.prgBank = 1}, Jf13{});
  EXPECT_NE(Jf13{.chrBank = 1}, Jf13{});
  EXPECT_NE(Jf13{.speechTrack = 1}, Jf13{});
  EXPECT_NE(Jf13{.speechStartLine = true}, Jf13{});
  EXPECT_NE(Jf13{.speechResetLine = true}, Jf13{});
  EXPECT_FALSE(irqAsserted(Jf13{}));
  EXPECT_EQ(audioLevel(Jf13{.speechTrack = 10, .speechStartLine = true, .speechResetLine = true}),
            0);
  Rig rig = proYakyuu();
  rig.write(0x6000, 0x13);
  rig.write(0x7000, 0x2A);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(jf13Of(copy).prgBank, 1);
  EXPECT_EQ(jf13Of(copy).chrBank, 3);
  EXPECT_EQ(jf13Of(copy).speechTrack, 10);
  EXPECT_FALSE(jf13Of(copy).speechStartLine);
  EXPECT_TRUE(jf13Of(copy).speechResetLine);
}

// ---- Jf13Machine ----

// "INES Mapper 086", Registers; "PPU registers", PPUADDR, PPUDATA and the read buffer; "PPU
// power up state"; "Cartridge connector", the pin list.
TEST(Jf13Machine, TheProgramSwitchesItsBanksAndASnapshotCarriesThem) {
  ASSERT_EQ(kBanksProgram86.size(), 65u);
  const Bytes image = jf13BanksImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0);
  EXPECT_EQ(s.ram[0x11], 4) << "8 KB bank 4 under 32 KB bank 1";
  EXPECT_EQ(s.ram[0x12], 8) << "1 KB bank 8 under CHR bank 1";
  EXPECT_EQ(s.ram[0x13], 0);
  EXPECT_EQ(s.ram[0x14], 0x28) << "1 KB bank 40 under CHR bank 5";
  EXPECT_EQ(jf13Of(s.board).prgBank, 0);
  EXPECT_EQ(jf13Of(s.board).chrBank, 5);
  EXPECT_EQ(jf13Of(s.board).speechTrack, 10);
  EXPECT_FALSE(jf13Of(s.board).speechStartLine);
  EXPECT_TRUE(jf13Of(s.board).speechResetLine);
  EXPECT_GE(s.cpu.pc, 0xE03E);
  EXPECT_LE(s.cpu.pc, 0xE040);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Jf13 before = jf13Of(m.state().board);
  m.reset();
  EXPECT_EQ(jf13Of(m.state().board), before) << "no reset line reaches the board";

  Nes i(NesConfig{.rom = jf13IdleImage(), .console = Console::Famicom});
  (void)i.run(kFrame);
  EXPECT_EQ(jf13Of(i.state().board), Jf13{});

  Nes j(NesConfig{.rom = jf17LatchImage(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, j.state()), kOtherBoard);
  EXPECT_EQ(restoreRefusal(j, m.state()), kOtherBoard);
}

// ---- Mapper87Board ----

// "INES Mapper 087", the infobox, Banks.
TEST(Mapper87Board, BoardForRefusals) {
  const std::string prg = "Mapper 87's board carries 16 or 32 KB of PRG ROM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(87, 0, 2)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(87, 3, 2)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(87, 4, 2)), prg + "65536 bytes");
  const std::string chr = "Mapper 87's board carries 8, 16 or 32 KB of CHR ROM and no CHR RAM; "
                          "the header declares ";
  EXPECT_EQ(refusal(boardHeader(87, 2, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(87, 2, 8)), chr + "65536 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(87, 2, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(87, 2, 2), {.chrRamBytes = 8192}),
            chr + "16384 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(87, 2, 2), {.prgRamBytes = 2048}),
            "Mapper 87's board carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(87, 2, 2), {.mirroring = Mirroring::FourScreen}),
            "Mapper 87's board has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 2,
                                .chrUnits = 2,
                                .mapper = 87,
                                .alternativeNametables = true})),
            "Mapper 87's board has no alternative nametable layout; a mirroring in the config "
            "overrides the header's bits");
  const std::string single =
      "Mapper 87's board has no single-screen wiring; a solder pad fixes horizontal or vertical";
  EXPECT_EQ(refusal(boardHeader(87, 2, 2), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(87, 2, 2), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(87, 2, 2, 1)),
            "no submapper of mapper 87 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(87, 2, 2), {.submapper = 2}),
            "no submapper of mapper 87 is defined; the header names 2");
}

// "INES Mapper 087", the infobox; "iNES", bytes 4, 5, 6 and 8.
TEST(Mapper87Board, BoardForAcceptsEveryShape) {
  const Cartridge gooniesCart = cartridgeOf(boardHeader(87, 2, 2, true));
  EXPECT_EQ(gooniesCart.mapper, 87);
  EXPECT_EQ(gooniesCart.prgRom.size(), 32768u);
  EXPECT_EQ(gooniesCart.chrRom.size(), 16384u);
  EXPECT_EQ(gooniesCart.chrRamBytes, 0u);
  EXPECT_EQ(gooniesCart.prgRamBytes, 8192u);
  EXPECT_EQ(gooniesCart.mirroring, Mirroring::Vertical);
  expectMapper87Accepted(boardHeader(87, 2, 2, true));
  EXPECT_EQ(cartridgeOf(boardHeader(87, 1, 2, true)).prgRom.size(), 16384u);
  expectMapper87Accepted(boardHeader(87, 1, 2, true));
  expectMapper87Accepted(boardHeader(87, 2, 4, true));
  expectMapper87Accepted(boardHeader(87, 2, 2));
  expectMapper87Accepted(boardHeader(87, 2, 1));
  expectMapper87Accepted(boardHeader(87, 1, 1));
  expectMapper87Accepted(boardHeader(87, 2, 2), {.prgRamBytes = 0});
  expectMapper87Accepted(boardNes2Header(87, 2, 2, 0));
}

// "INES Mapper 087", Banks, the infobox: solder pads; "Mirroring", Vertical, Horizontal.
TEST(Mapper87Board, PowerOnMapsTheRomUnbankedAndChrBankZero) {
  EXPECT_EQ(Mapper87{}.chrBank, 0);
  Rig rig = goonies();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFC}));
  Rig city = cityConnection();
  EXPECT_EQ(city.read(0x8000).second, 0);
  EXPECT_EQ(city.read(0xA000).second, 1);
  EXPECT_EQ(city.read(0xC000).second, 0) << "the 16 KB repeated";
  EXPECT_EQ(city.read(0xE000).second, 1);
  EXPECT_EQ(city.read(0xFFF0).second, 0xFE);
  for (Rig* board : {&rig, &city}) {
    expectNothingBelowTheRom(*board);
    EXPECT_EQ(windows(*board), chrBankWindows(0));
    EXPECT_EQ(board->chr(0x1FFF), 0xF8);
    EXPECT_EQ(lines(*board), kVerticalLines);
    EXPECT_EQ(boardMirroring(board->board, board->c), Mirroring::Vertical);
    expectCiramEnables(*board);
    EXPECT_EQ(audioLevel(mapper87Of(*board)), 0);
  }
  Rig kage(markedImage(boardHeader(87, 2, 2), 4, 16));
  EXPECT_EQ(lines(kage), kHorizontalLines);
}

// "INES Mapper 087", Bank Select: "xxxx xxLH", the lead: "emulated as the 32k variant", the
// infobox: "Bus conflicts No"; "Mirroring", Memory Mirroring.
TEST(Mapper87Board, TheRegistersTwoBitsAreSwappedIntoTheBank) {
  Rig rig = jajamaru();
  EXPECT_TRUE(rig.write(0x6000, 0x01));
  EXPECT_EQ(mapper87Of(rig).chrBank, 2);
  EXPECT_EQ(windows(rig), chrBankWindows(2));
  EXPECT_EQ(rig.chr(0x03FF), 0xEF);
  rig.write(0x6000, 0x02);
  EXPECT_EQ(mapper87Of(rig).chrBank, 1);
  EXPECT_EQ(windows(rig), chrBankWindows(1));
  rig.write(0x6000, 0x03);
  EXPECT_EQ(mapper87Of(rig).chrBank, 3);
  EXPECT_EQ(windows(rig), chrBankWindows(3));
  EXPECT_EQ(rig.chr(0x1FFF), 0xE0);
  rig.write(0x7FFF, 0x00);
  EXPECT_EQ(mapper87Of(rig).chrBank, 0) << "the whole window";
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  rig.write(0x6000, 0xFD);
  EXPECT_EQ(mapper87Of(rig).chrBank, 2) << "bits 7-2 dropped";
  rig.write(0x6000, 0xFE);
  EXPECT_EQ(mapper87Of(rig).chrBank, 1);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x8000).second, 0);
  EXPECT_EQ(rig.read(0xC000).second, 2);
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x8000, 0xFF));
  EXPECT_TRUE(rig.write(0xC000, 0x01));
  EXPECT_TRUE(rig.write(0xFFFF, 0x02));
  EXPECT_EQ(rig.board, copy) << "a write to the ROM lands nowhere";

  Rig two = goonies();
  two.write(0x6000, 0x02);
  EXPECT_EQ(mapper87Of(two).chrBank, 1);
  EXPECT_EQ(windows(two), chrBankWindows(1));
  two.write(0x6000, 0x01);
  EXPECT_EQ(mapper87Of(two).chrBank, 0) << "the high bit above the ROM's lines";
  EXPECT_EQ(windows(two), chrBankWindows(0));
  two.write(0x6000, 0x03);
  EXPECT_EQ(mapper87Of(two).chrBank, 1);

  Rig city = cityConnection();
  city.write(0x6000, 0x02);
  EXPECT_EQ(mapper87Of(city).chrBank, 1);
  EXPECT_EQ(windows(city), chrBankWindows(1));
  EXPECT_EQ(city.read(0x8000).second, 0);
  EXPECT_EQ(city.read(0xC000).second, 0);
}

// "INES Mapper 087", Bank Select.
TEST(Mapper87Board, TheBoardIsAValue) {
  EXPECT_EQ(Mapper87{}, Mapper87{});
  EXPECT_NE(Mapper87{.chrBank = 1}, Mapper87{});
  EXPECT_FALSE(irqAsserted(Mapper87{}));
  EXPECT_EQ(audioLevel(Mapper87{}), 0);
  Rig rig = jajamaru();
  rig.write(0x6000, 0x01);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(mapper87Of(copy).chrBank, 2);
}

// ---- Mapper87Machine ----

// "INES Mapper 087", Bank Select; "PPU registers", PPUADDR, PPUDATA and the read buffer; "PPU
// power up state"; "Cartridge connector", the pin list.
TEST(Mapper87Machine, TheProgramSelectsTheBank) {
  ASSERT_EQ(kBanksProgram87.size(), 61u);
  const Bytes image = mapper87BanksImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0);
  EXPECT_EQ(s.ram[0x11], 0x10) << "1 KB bank 16 under CHR bank 2";
  EXPECT_EQ(s.ram[0x12], 8) << "1 KB bank 8 under CHR bank 1";
  EXPECT_EQ(mapper87Of(s.board).chrBank, 1);
  EXPECT_GE(s.cpu.pc, 0xE03A);
  EXPECT_LE(s.cpu.pc, 0xE03C);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Mapper87 before = mapper87Of(m.state().board);
  m.reset();
  EXPECT_EQ(mapper87Of(m.state().board), before);
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 8) << "bank 1 in after the reset";

  Nes j(NesConfig{.rom = jf17LatchImage(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, j.state()), kOtherBoard);
  EXPECT_EQ(restoreRefusal(j, m.state()), kOtherBoard);
}

// ---- Jf11Board ----

// "INES Mapper 140", the lead, Disch's notes.
TEST(Jf11Board, BoardForRefusals) {
  const std::string prg = "JF-11 carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(140, 1, 16)), prg + "16384 bytes");
  EXPECT_EQ(refusal(boardHeader(140, 6, 16)), prg + "98304 bytes");
  EXPECT_EQ(refusal(boardHeader(140, 16, 16)), prg + "262144 bytes");
  const std::string chr =
      "JF-11 carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(140, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(140, 8, 32)), chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(140, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(140, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(140, 8, 16), {.prgRamBytes = 2048}),
            "JF-11 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(140, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "JF-11 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 140,
                                .alternativeNametables = true})),
            "JF-11 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "JF-11 has no single-screen wiring; its nametable arrangement is fixed";
  EXPECT_EQ(refusal(boardHeader(140, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(140, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(140, 8, 16, 1)),
            "no submapper of mapper 140 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(140, 8, 16), {.submapper = 2}),
            "no submapper of mapper 140 is defined; the header names 2");
}

// "INES Mapper 140", the lead; "iNES", bytes 4, 5, 6 and 8.
TEST(Jf11Board, BoardForAcceptsEveryShape) {
  const Cartridge bio = cartridgeOf(boardHeader(140, 8, 16, true));
  EXPECT_EQ(bio.mapper, 140);
  EXPECT_EQ(bio.prgRom.size(), 131072u);
  EXPECT_EQ(bio.chrRom.size(), 131072u);
  EXPECT_EQ(bio.chrRamBytes, 0u);
  EXPECT_EQ(bio.prgRamBytes, 8192u);
  EXPECT_EQ(bio.mirroring, Mirroring::Vertical);
  expectJf11Accepted(boardHeader(140, 8, 16, true));
  EXPECT_EQ(cartridgeOf(boardHeader(140, 8, 4, true)).chrRom.size(), 32768u);
  expectJf11Accepted(boardHeader(140, 8, 4, true));
  expectJf11Accepted(boardHeader(140, 2, 1));
  expectJf11Accepted(boardHeader(140, 8, 16));
  expectJf11Accepted(boardHeader(140, 8, 16), {.prgRamBytes = 0});
  expectJf11Accepted(boardNes2Header(140, 8, 16, 0));
}

// "INES Mapper 140", Disch's notes; "Mirroring", Vertical.
TEST(Jf11Board, PowerOnMapsBankZeroAndTheWindowAnswersNothing) {
  const Jf11 fresh{};
  EXPECT_EQ(fresh.prgBank, 0);
  EXPECT_EQ(fresh.chrBank, 0);
  Rig rig = bioSenshi();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xFC}));
  expectNothingBelowTheRom(rig);
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  EXPECT_EQ(rig.chr(0x1FFF), 0xF8);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  EXPECT_EQ(audioLevel(jf11Of(rig)), 0);
}

// "INES Mapper 140", Disch's notes: "[..PP CCCC]", the lead; "Mirroring", Memory Mirroring.
TEST(Jf11Board, TheRegisterSelectsBothBanks) {
  Rig rig = bioSenshi();
  EXPECT_TRUE(rig.write(0x6000, 0x23));
  EXPECT_EQ(jf11Of(rig).prgBank, 2);
  EXPECT_EQ(jf11Of(rig).chrBank, 3);
  EXPECT_EQ(rig.read(0x8000).second, 8);
  EXPECT_EQ(rig.read(0x9FF0).second, 0xF7);
  EXPECT_EQ(rig.read(0xE000).second, 11);
  EXPECT_EQ(windows(rig), chrBankWindows(3));
  rig.write(0x7FFF, 0x1F);
  EXPECT_EQ(jf11Of(rig).prgBank, 1);
  EXPECT_EQ(jf11Of(rig).chrBank, 15);
  EXPECT_EQ(rig.read(0x8000).second, 4);
  EXPECT_EQ(windows(rig), chrBankWindows(15));
  EXPECT_EQ(rig.chr(0x03FF), 0x87);
  EXPECT_EQ(rig.chr(0x1FFF), 0x80);
  rig.write(0x6000, 0xCF);
  EXPECT_EQ(jf11Of(rig).prgBank, 0) << "bits 7-6 dropped";
  EXPECT_EQ(jf11Of(rig).chrBank, 15);
  EXPECT_EQ(rig.read(0x8000).second, 0);
  rig.write(0x6000, 0x00);
  EXPECT_EQ(jf11Of(rig).prgBank, 0);
  EXPECT_EQ(jf11Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  const Board copy = rig.board;
  EXPECT_TRUE(rig.write(0x8000, 0xFF));
  EXPECT_TRUE(rig.write(0xC000, 0x23));
  EXPECT_TRUE(rig.write(0xFFFF, 0x23));
  EXPECT_EQ(rig.board, copy) << "a write to the ROM lands nowhere";

  Rig murder = mississippi();
  murder.write(0x6000, 0x3F);
  EXPECT_EQ(jf11Of(murder).prgBank, 3);
  EXPECT_EQ(jf11Of(murder).chrBank, 3);
  EXPECT_EQ(murder.read(0x8000).second, 12);
  EXPECT_EQ(windows(murder), chrBankWindows(3));

  Rig small = smallJf11();
  small.write(0x6000, 0x3F);
  EXPECT_EQ(jf11Of(small).prgBank, 0);
  EXPECT_EQ(jf11Of(small).chrBank, 0);
}

// "INES Mapper 140", Disch's notes.
TEST(Jf11Board, TheBoardIsAValue) {
  EXPECT_EQ(Jf11{}, Jf11{});
  EXPECT_NE(Jf11{.prgBank = 1}, Jf11{});
  EXPECT_NE(Jf11{.chrBank = 1}, Jf11{});
  EXPECT_FALSE(irqAsserted(Jf11{}));
  EXPECT_EQ(audioLevel(Jf11{}), 0);
  Rig rig = bioSenshi();
  rig.write(0x6000, 0x23);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(jf11Of(copy).prgBank, 2);
  EXPECT_EQ(jf11Of(copy).chrBank, 3);
}

// ---- Jf11Machine ----

// "INES Mapper 140", Disch's notes; "PPU registers", PPUADDR, PPUDATA and the read buffer; "PPU
// power up state"; "Cartridge connector", the pin list.
TEST(Jf11Machine, TheProgramSwitchesItsBanksAndASnapshotCarriesThem) {
  ASSERT_EQ(kBanksProgram140.size(), 60u);
  const Bytes image = jf11BanksImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0);
  EXPECT_EQ(s.ram[0x11], 8) << "8 KB bank 8 under 32 KB bank 2";
  EXPECT_EQ(s.ram[0x12], 8) << "1 KB bank 8 under CHR bank 1";
  EXPECT_EQ(s.ram[0x13], 0);
  EXPECT_EQ(s.ram[0x14], 0x28) << "1 KB bank 40 under CHR bank 5";
  EXPECT_EQ(jf11Of(s.board).prgBank, 0);
  EXPECT_EQ(jf11Of(s.board).chrBank, 5);
  EXPECT_GE(s.cpu.pc, 0xE039);
  EXPECT_LE(s.cpu.pc, 0xE03B);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Jf11 before = jf11Of(m.state().board);
  m.reset();
  EXPECT_EQ(jf11Of(m.state().board), before) << "no reset line reaches the board";

  Nes j(NesConfig{.rom = jf13BanksImage(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, j.state()), kOtherBoard);
  EXPECT_EQ(restoreRefusal(j, m.state()), kOtherBoard);
}

}  // namespace
