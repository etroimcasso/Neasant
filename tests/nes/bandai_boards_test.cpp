#include "neasant/mappers/bandai_fcg.h"
#include "neasant/mappers/mapper70.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// The board of mappers 70 and 152 and the LZ93D50 with the X24C01, mapper 159, on the pins and
// on the machine: the latch loaded through the bus conflict with its 16 KB PRG bank under the
// fixed last and its 8 KB CHR bank, bit 7 as PRG A17 on mapper 70's board and as the single
// screen on the one-screen board; mapper 159 as the LZ93D50 alone with the X24C01 driven over
// I²C from the control register through the data sheet's byte write, page write, byte read and
// sequential read, its 128 bytes as the save. Each case names the NESdev wiki page and section,
// or the data sheet section, it is read from: "INES Mapper 070", "INES Mapper 152", "INES Mapper
// 159", "INES Mapper 016", "NES 2.0 submappers", "Mirroring", "Bus conflict", "Cartridge
// connector", "iNES", "NES 2.0", "PPU registers", "PPU power up state", "Open bus behavior" and
// Xicor's X24C01 data sheet.

namespace {

using neasant::audioLevel;
using neasant::BandaiFcg;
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
using neasant::I2cEeprom;
using neasant::I2cStage;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mapper70;
using neasant::Mirroring;
using neasant::mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::SaveObserver;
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

// The built list around the two seams the three mappers enter at.
constexpr std::string_view kListSeam70 =
    "68 (Sunsoft-4), 69 (FME-7), 70 (Family Trainer, Kamen Rider Club), 72 (JF-17), 73 (VRC3)";
constexpr std::string_view kListSeam152 =
    "140 (JF-11, JF-14), 152 (Arkanoid II, Gegege no Kitarou 2), 159 (LZ93D50, X24C01), "
    "184 (Sunsoft-1)";

const std::string kOtherBoard = "a snapshot of another cartridge: its board is not this machine's";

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
                       std::uint8_t prgNvramShift = 0, bool battery = false) {
  return nes2Header({.prgSize = prgUnits,
                     .chrSize = chrUnits,
                     .mapper = mapper,
                     .submapper = submapper,
                     .battery = battery,
                     .prgRamShift = prgRamShift,
                     .prgNvramShift = prgNvramShift});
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

const Mapper70& mapper70Of(const Board& board) {
  return std::get<Mapper70>(board);
}
const BandaiFcg& bandaiOf(const Board& board) {
  return std::get<BandaiFcg>(board);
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

const Mapper70& mapper70Of(const Rig& rig) {
  return mapper70Of(rig.board);
}
const BandaiFcg& bandaiOf(const Rig& rig) {
  return bandaiOf(rig.board);
}
const I2cEeprom& eepromOf(const Rig& rig) {
  return bandaiOf(rig).eeprom;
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

// What the board of mappers 70 and 152 leaves alone: the PRG RAM window's reads and everything
// below it, the CHR ROM against a write, and the IRQ and audio outputs.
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
void expectMapper70Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<Mapper70>(header, overrides);
}
void expectBandaiAccepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  expectAccepted<BandaiFcg>(header, overrides);
}

// A save observer that counts its calls and keeps the last save.
struct Keeper final : SaveObserver {
  int reports = 0;
  Bytes last;
  void changed(std::span<const std::uint8_t> save) override {
    ++reports;
    last.assign(save.begin(), save.end());
  }
};

// ---- The two-wire bus, driven through $800D as the games drive it ----

// One write of the EEPROM control register: bit 5 the clock, bit 6 the data line released,
// bit 7 the direction bit.
bool control(Rig& rig, std::uint8_t byte) {
  return rig.write(0x800D, byte);
}

// A start: the clock high with the line released, the line pulled low, the clock low.
void i2cStart(Rig& rig) {
  control(rig, 0x60);
  control(rig, 0x20);
  control(rig, 0x00);
}

// A stop: the line low, the clock high, the line released.
void i2cStop(Rig& rig) {
  control(rig, 0x00);
  control(rig, 0x20);
  control(rig, 0x60);
}

// A bit sent: the line set while the clock is low, the clock pulsed.
void i2cSendBit(Rig& rig, int bit) {
  control(rig, bit != 0 ? 0x40 : 0x00);
  control(rig, bit != 0 ? 0x60 : 0x20);
  control(rig, bit != 0 ? 0x40 : 0x00);
}

// A byte sent most significant bit first, then the acknowledge clock with the line released and
// the direction bit set; answers the line read during the clock's high period, 0 acknowledged.
int i2cSendByte(Rig& rig, std::uint8_t byte) {
  for (int i = 7; i >= 0; --i) i2cSendBit(rig, (byte >> i) & 1);
  control(rig, 0x40);
  control(rig, 0x60);
  control(rig, 0xE0);
  const int acknowledge = (rig.readOpen(0x6000, 0).second & 0x10) != 0 ? 1 : 0;
  control(rig, 0x40);
  return acknowledge;
}

// A bit read: the clock raised with the line released and the direction bit set, bit 4 of
// $6000 read, the clock lowered.
int i2cReadBit(Rig& rig) {
  control(rig, 0x60);
  control(rig, 0xE0);
  const int bit = (rig.readOpen(0x6000, 0).second & 0x10) != 0 ? 1 : 0;
  control(rig, 0x40);
  return bit;
}

std::uint8_t i2cReadByte(Rig& rig) {
  unsigned byte = 0;
  for (int i = 0; i < 8; ++i) byte = byte << 1 | static_cast<unsigned>(i2cReadBit(rig));
  return static_cast<std::uint8_t>(byte);
}

// The master's acknowledge of a byte read (0) or its refusal (1).
void i2cAcknowledge(Rig& rig, int bit) {
  i2cSendBit(rig, bit);
}

// The library's shapes the cases run on, each as marked 8 KB PRG banks and 1 KB CHR banks. Kamen
// Rider Club: 128 KB and 128 KB, horizontal, the inferred 8 KB of PRG RAM; Space Shadow: 64 KB
// and 128 KB; a 256 KB board, the fourth PRG bit's ROM; the smallest shape. Arkanoid II: 64 KB
// and 128 KB under mapper 152 with the header's vertical bit; a 128 KB board on mapper 152;
// Gegege no Kitarou 2's dump under its row's switch; mapper 70 with the alternative-nametables
// bit, at 128 KB and at 256 KB. Each with $FF at offset $100 of every PRG bank.
Rig kamenRider() {
  return Rig(ffAtOffset100(markedImage(boardHeader(70, 8, 16), 16, 128)));
}
Rig spaceShadow() {
  return Rig(ffAtOffset100(markedImage(boardHeader(70, 4, 16), 8, 128)));
}
Rig big70() {
  return Rig(ffAtOffset100(markedImage(boardHeader(70, 16, 16), 32, 128)));
}
Rig smallMapper70() {
  return Rig(ffAtOffset100(markedImage(boardHeader(70, 1, 1), 2, 8)));
}
Rig arkanoid2() {
  return Rig(ffAtOffset100(markedImage(boardHeader(152, 4, 16, true), 8, 128)));
}
Rig big152() {
  return Rig(ffAtOffset100(markedImage(boardHeader(152, 8, 16), 16, 128)));
}
Rig gegege() {
  return Rig(ffAtOffset100(markedImage(boardHeader(70, 8, 16), 16, 128)), {.mapper = 152});
}
Rig altBit70() {
  return Rig(ffAtOffset100(markedImage(
      inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 70, .alternativeNametables = true}),
      16, 128)));
}
Rig bigAltBit70() {
  return Rig(ffAtOffset100(markedImage(
      inesHeader({.prgUnits = 16, .chrUnits = 16, .mapper = 70, .alternativeNametables = true}),
      32, 128)));
}

// Magical Taruruuto-kun's dump: 128 KB and 128 KB under mapper 159 with no battery bit, the
// X24C01's 128 bytes carried. SD Gundam Gaiden (Rev 1)'s: 256 KB. Dragon Ball Z: Kyoushuu!'s
// mapper-16 dump under its row's switches.
Rig taruruuto() {
  return Rig(markedImage(boardHeader(159, 8, 16), 16, 128));
}
Rig gundamRev1() {
  return Rig(markedImage(boardHeader(159, 16, 16), 32, 128));
}
Rig kyoushuu() {
  return Rig(markedImage(boardHeader(16, 16, 32), 32, 256), {.mapper = 159, .battery = true});
}

// The mapper-70 program at $E000, the fixed last bank: the byte at $8000 to $10; $53 to $E200,
// whose ROM byte is $FF, PRG bank 5 and CHR bank 3; the byte at $8000 to $11; the byte at $0000
// through $2007 to $12; $D2 to $E200, bit 7 set with PRG bank 5 and CHR bank 2; the byte at
// $8000 to $13; the byte at $0000 to $14; a jump to itself at $E039.
const Bytes kBanksProgram70{
    0xAD, 0x00, 0x80, 0x85, 0x10, 0xA9, 0x53, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85, 0x11,
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85,
    0x12, 0xA9, 0xD2, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85, 0x13, 0xA9, 0x00, 0x8D, 0x06,
    0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x14, 0x4C, 0x39, 0xE0};

// The one-screen board's program at $E000: the byte at $8000 to $10; $13 to $E200, PRG bank 1,
// CHR bank 3 and the lower screen; the byte at $8000 to $11; the byte at $0000 through $2007 to
// $12; v at $2000 and $11 to $2007; $93, the upper screen; v at $2000 and $22 to $2007; $13, the
// lower screen; v at $2000 and two $2007 reads, the second's byte to $13; $93, the upper; v at
// $2000 and two reads, the byte to $14; a jump to itself at $E070.
const Bytes kScreensProgram152{
    0xAD, 0x00, 0x80, 0x85, 0x10, 0xA9, 0x13, 0x8D, 0x00, 0xE2, 0xAD, 0x00, 0x80, 0x85, 0x11,
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85,
    0x12, 0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9, 0x11, 0x8D, 0x07,
    0x20, 0xA9, 0x93, 0x8D, 0x00, 0xE2, 0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06,
    0x20, 0xA9, 0x22, 0x8D, 0x07, 0x20, 0xA9, 0x13, 0x8D, 0x00, 0xE2, 0xA9, 0x20, 0x8D, 0x06,
    0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x13, 0xA9,
    0x93, 0x8D, 0x00, 0xE2, 0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, 0xAD,
    0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x14, 0x4C, 0x70, 0xE0};

// The X24C01 program, 176 bytes at $E000. The main, $E000-$E025: a start; $24 sent, the address
// $12 with the write bit; $5A sent; a stop; a start; $25 sent, the address $12 with the read bit;
// a byte read into A and stored at $0010; the no-acknowledge; a stop; a jump to itself at $E023.
// The start routine at $E026, the stop routine at $E036, the send routine at $E046 (the byte
// shifted out of $0000 most significant bit first, then the acknowledge read from $6000 into
// $0001), the read routine at $E07C (eight bits of $6000's bit 4 rolled into $0000, answered in
// A) and the no-acknowledge at $E0A0.
const Bytes kX24c01Program{
    // The main.
    0x20, 0x26, 0xE0, 0xA9, 0x24, 0x20, 0x46, 0xE0, 0xA9, 0x5A, 0x20, 0x46, 0xE0, 0x20, 0x36,
    0xE0, 0x20, 0x26, 0xE0, 0xA9, 0x25, 0x20, 0x46, 0xE0, 0x20, 0x7C, 0xE0, 0x85, 0x10, 0x20,
    0xA0, 0xE0, 0x20, 0x36, 0xE0, 0x4C, 0x23, 0xE0,
    // The start routine.
    0xA9, 0x60, 0x8D, 0x0D, 0x80, 0xA9, 0x20, 0x8D, 0x0D, 0x80, 0xA9, 0x00, 0x8D, 0x0D, 0x80,
    0x60,
    // The stop routine.
    0xA9, 0x00, 0x8D, 0x0D, 0x80, 0xA9, 0x20, 0x8D, 0x0D, 0x80, 0xA9, 0x60, 0x8D, 0x0D, 0x80,
    0x60,
    // The send routine.
    0x85, 0x00, 0xA2, 0x08, 0x06, 0x00, 0xA9, 0x00, 0x90, 0x02, 0xA9, 0x40, 0x8D, 0x0D, 0x80,
    0x09, 0x20, 0x8D, 0x0D, 0x80, 0x49, 0x20, 0x8D, 0x0D, 0x80, 0xCA, 0xD0, 0xE8, 0xA9, 0x40,
    0x8D, 0x0D, 0x80, 0xA9, 0x60, 0x8D, 0x0D, 0x80, 0xA9, 0xE0, 0x8D, 0x0D, 0x80, 0xAD, 0x00,
    0x60, 0x85, 0x01, 0xA9, 0x40, 0x8D, 0x0D, 0x80, 0x60,
    // The read routine.
    0xA2, 0x08, 0xA9, 0x00, 0x85, 0x00, 0xA9, 0x60, 0x8D, 0x0D, 0x80, 0xA9, 0xE0, 0x8D, 0x0D,
    0x80, 0xAD, 0x00, 0x60, 0x29, 0x10, 0xC9, 0x10, 0x26, 0x00, 0xA9, 0x40, 0x8D, 0x0D, 0x80,
    0xCA, 0xD0, 0xE5, 0xA5, 0x00, 0x60,
    // The no-acknowledge.
    0xA9, 0x40, 0x8D, 0x0D, 0x80, 0xA9, 0x60, 0x8D, 0x0D, 0x80, 0xA9, 0x40, 0x8D, 0x0D, 0x80,
    0x60};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes mapper70BanksImage() {
  return programImage(boardHeader(70, 8, 16), 16, kBanksProgram70, {0xFF});
}
Bytes big70BanksImage() {
  return programImage(boardHeader(70, 16, 16), 32, kBanksProgram70, {0xFF});
}
Bytes mapper152ScreensImage() {
  return programImage(boardHeader(152, 4, 16, true), 8, kScreensProgram152, {0xFF});
}
Bytes x24c01Image(const Header& header) {
  return programImage(header, std::size_t{header[4]} * 2, kX24c01Program);
}
Bytes idleImage(const Header& header) {
  return programImage(header, std::size_t{header[4]} * 2, kIdleProgram);
}

// ---- Mapper70Board ----

// "INES Mapper 070", Registers, the note; "INES Mapper 152", Registers; "NES 2.0 submappers";
// "iNES", Flags 6; "NES 2.0", byte 8.
TEST(Mapper70Board, BoardForRefusalsOnBothBoards) {
  const std::string prg70 = "Mapper 70's board carries a power of two from 16 KB to 256 KB of PRG "
                            "ROM in 16 KB banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(70, 0, 16)), prg70 + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(70, 3, 16)), prg70 + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(70, 32, 16)), prg70 + "524288 bytes");
  EXPECT_EQ(refusal(boardHeader(152, 16, 16)),
            "Mapper 152's board carries a power of two from 16 KB to 128 KB of PRG ROM in 16 KB "
            "banks; the header declares 262144 bytes");
  const std::string chr =
      " carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(70, 8, 0)),
            "Mapper 70's board" + chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(70, 8, 32)),
            "Mapper 70's board" + chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(70, 8, 3)),
            "Mapper 70's board" + chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(152, 4, 16), {.chrRamBytes = 8192}),
            "Mapper 152's board" + chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(70, 8, 16), {.prgRamBytes = 2048}),
            "Mapper 70's board carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(152, 4, 16), {.prgRamBytes = 16384}),
            "Mapper 152's board carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(70, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "Mapper 70's board has no four-screen RAM");
  EXPECT_EQ(refusal(boardHeader(152, 4, 16), {.mirroring = Mirroring::FourScreen}),
            "Mapper 152's board has no four-screen RAM");
  const std::string single = "Mapper 70's board has no single-screen wiring; its nametable "
                             "arrangement is fixed, and the board wired for one screen is mapper "
                             "152";
  EXPECT_EQ(refusal(boardHeader(70, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(70, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(70, 8, 16, 1)),
            "no submapper of mapper 70 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(152, 4, 16), {.submapper = 2}),
            "no submapper of mapper 152 is defined; the header names 2");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find(kListSeam70), std::string::npos) << unbuilt;
  EXPECT_NE(unbuilt.find(kListSeam152), std::string::npos) << unbuilt;
}

// "INES Mapper 070", the note; "INES Mapper 152", Registers; "iNES", bytes 4, 5, 6 and 8; "NES
// 2.0", byte 8.
TEST(Mapper70Board, BoardForAcceptsEveryShapeOnBothBoards) {
  const Cartridge kamen = cartridgeOf(boardHeader(70, 8, 16));
  EXPECT_EQ(kamen.mapper, 70);
  EXPECT_EQ(kamen.submapper, 0);
  EXPECT_EQ(kamen.prgRom.size(), 131072u);
  EXPECT_EQ(kamen.chrRom.size(), 131072u);
  EXPECT_EQ(kamen.chrRamBytes, 0u);
  EXPECT_EQ(kamen.prgRamBytes, 8192u);
  EXPECT_FALSE(kamen.battery);
  EXPECT_EQ(kamen.mirroring, Mirroring::Horizontal);
  EXPECT_FALSE(kamen.alternativeNametables);
  expectMapper70Accepted(boardHeader(70, 8, 16));
  EXPECT_EQ(cartridgeOf(boardHeader(70, 4, 16)).prgRom.size(), 65536u);
  const Cartridge arkanoid = cartridgeOf(boardHeader(152, 4, 16, true));
  EXPECT_EQ(arkanoid.mapper, 152);
  EXPECT_EQ(arkanoid.prgRom.size(), 65536u);
  EXPECT_EQ(arkanoid.chrRom.size(), 131072u);
  EXPECT_EQ(arkanoid.mirroring, Mirroring::Vertical) << "the header's bit, not consulted";
  EXPECT_EQ(cartridgeOf(boardHeader(70, 8, 16), {.mapper = 152}).mapper, 152);
  const Header alternative =
      inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 70, .alternativeNametables = true});
  const Cartridge marked = cartridgeOf(alternative);
  EXPECT_TRUE(marked.alternativeNametables);
  EXPECT_TRUE(marked.header.alternativeNametables);
  expectMapper70Accepted(alternative);
  const Cartridge overridden = cartridgeOf(alternative, {.mirroring = Mirroring::Vertical});
  EXPECT_FALSE(overridden.alternativeNametables);
  EXPECT_TRUE(overridden.header.alternativeNametables);
  expectMapper70Accepted(alternative, {.mirroring = Mirroring::Vertical});
  expectMapper70Accepted(boardHeader(70, 1, 1));
  expectMapper70Accepted(boardHeader(70, 16, 16));
  expectMapper70Accepted(boardHeader(70, 8, 16, true));
  expectMapper70Accepted(boardHeader(70, 8, 16), {.prgRamBytes = 0});
  expectMapper70Accepted(boardNes2Header(70, 8, 16, 0));
  expectMapper70Accepted(boardHeader(152, 4, 16));
  expectMapper70Accepted(boardHeader(152, 8, 16));
  expectMapper70Accepted(boardHeader(152, 4, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectMapper70Accepted(boardHeader(152, 4, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectMapper70Accepted(
      inesHeader({.prgUnits = 4, .chrUnits = 16, .mapper = 152, .alternativeNametables = true}));
  expectMapper70Accepted(boardNes2Header(152, 4, 16, 0));
}

// "INES Mapper 070", PRG Setup, the note; "INES Mapper 152", Registers: "0 = 1ScA", PRG Setup;
// "Mirroring", Horizontal, Single-Screen.
TEST(Mapper70Board, PowerOnMapsBankZeroUnderTheFixedLastWithTheScreenLowOnTheOneScreenBoard) {
  const Mapper70 fresh{};
  EXPECT_EQ(fresh.prgBank, 0);
  EXPECT_FALSE(fresh.bit7);
  EXPECT_EQ(fresh.chrBank, 0);

  Rig rig = kamenRider();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14})) << "the last of eight 16 KB banks";
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  expectNothingBelowTheRom(rig);
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  EXPECT_EQ(rig.chr(0x1FFF), 0xF8) << "1 KB bank 7's last byte";
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(mirroring(mapper70Of(rig), rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  EXPECT_EQ(audioLevel(mapper70Of(rig)), 0);

  Rig shadow = spaceShadow();
  EXPECT_EQ(shadow.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(shadow.read(0xC000), (CpuAnswer{true, 6}));
  EXPECT_EQ(shadow.read(0xE000), (CpuAnswer{true, 7}));

  Rig small = smallMapper70();
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(small.read(0xC000), (CpuAnswer{true, 0})) << "one bank is both windows";
  EXPECT_EQ(small.read(0xE000), (CpuAnswer{true, 1}));

  Rig arkanoid = arkanoid2();
  EXPECT_EQ(arkanoid.read(0xC000), (CpuAnswer{true, 6}));
  EXPECT_EQ(arkanoid.read(0xE000), (CpuAnswer{true, 7}));
  EXPECT_EQ(lines(arkanoid), kLowLines);
  EXPECT_EQ(boardMirroring(arkanoid.board, arkanoid.c), Mirroring::SingleScreenLower)
      << "the header's vertical bit not consulted";
  expectCiramEnables(arkanoid);

  for (Rig oneScreen : {gegege(), altBit70()}) {
    EXPECT_EQ(lines(oneScreen), kLowLines);
    EXPECT_EQ(boardMirroring(oneScreen.board, oneScreen.c), Mirroring::SingleScreenLower);
    EXPECT_EQ(oneScreen.read(0x8000), (CpuAnswer{true, 0}));
  }
}

// "INES Mapper 070", Registers: "[PPPP CCCC]", "BUS CONFLICTS", PRG Setup; "Bus conflict",
// Emulating bus conflicts; "Mirroring", Memory Mirroring.
TEST(Mapper70Board, TheLatchLoadsTheBankAndTheChrThroughTheConflictWithBitSevenAsPrgA17) {
  Rig rig = kamenRider();
  EXPECT_TRUE(rig.write(0x8100, 0x53));
  EXPECT_EQ(mapper70Of(rig).prgBank, 5);
  EXPECT_FALSE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 3);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 10}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xF5}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 11}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF4}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15})) << "the fixed last";
  EXPECT_EQ(windows(rig), chrBankWindows(3));
  EXPECT_EQ(rig.chr(0x1FFF), 0xE0) << "1 KB bank 31's last byte";
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);

  rig.write(0xE100, 0xD2);
  EXPECT_EQ(mapper70Of(rig).prgBank, 5);
  EXPECT_TRUE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 2);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 10})) << "13 in 8 is 5: no line for bit 7";
  EXPECT_EQ(windows(rig), chrBankWindows(2));
  EXPECT_EQ(lines(rig), kHorizontalLines) << "bit 7 is PRG A17 on this board, not the screen";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);

  rig.write(0xA100, 0xFF);
  EXPECT_EQ(mapper70Of(rig).prgBank, 7);
  EXPECT_TRUE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 15);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 15}));
  EXPECT_EQ(windows(rig), chrBankWindows(15));
  EXPECT_EQ(rig.chr(0x1FFF), 0x80);

  rig.write(0x8000, 0xFF);
  EXPECT_EQ(mapper70Of(rig).prgBank, 0) << "the ROM's 14 there: $0E driven";
  EXPECT_FALSE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 14);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(windows(rig), chrBankWindows(14));

  rig.write(0xDFF0, 0xFF);
  EXPECT_TRUE(mapper70Of(rig).bit7) << "the ROM's $F1 there";
  EXPECT_EQ(mapper70Of(rig).prgBank, 7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 1);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 14}));
  EXPECT_EQ(windows(rig), chrBankWindows(1));

  rig.write(0xFFF0, 0x9F);
  EXPECT_TRUE(mapper70Of(rig).bit7) << "the ROM's $F0 there: $90 driven";
  EXPECT_EQ(mapper70Of(rig).prgBank, 1);
  EXPECT_EQ(mapper70Of(rig).chrBank, 0);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 2}));
  EXPECT_EQ(windows(rig), chrBankWindows(0));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig big = big70();
  big.write(0xE100, 0xD2);
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 26})) << "bit 7 as PRG A17 on 256 KB";
  EXPECT_EQ(big.read(0xA000), (CpuAnswer{true, 27}));
  EXPECT_EQ(big.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(big.read(0xE000), (CpuAnswer{true, 31}));
  big.write(0xE100, 0x52);
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 10}));

  Rig shadow = spaceShadow();
  shadow.write(0xE100, 0x53);
  EXPECT_EQ(mapper70Of(shadow).prgBank, 5) << "the field whole";
  EXPECT_EQ(shadow.read(0x8000), (CpuAnswer{true, 2})) << "5 in 4 is 1";
  shadow.write(0xE100, 0xD2);
  EXPECT_EQ(shadow.read(0x8000), (CpuAnswer{true, 2})) << "13 in 4 is 1";

  Rig small = smallMapper70();
  small.write(0xE100, 0x53);
  EXPECT_EQ(mapper70Of(small).prgBank, 5);
  EXPECT_EQ(mapper70Of(small).chrBank, 3);
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(windows(small), chrBankWindows(0)) << "the window masked to the one bank";
}

// "INES Mapper 152", Registers: "[MPPP CCCC]", "M = Mirroring: 0 = 1ScA, 1 = 1ScB", "BUS
// CONFLICTS"; "INES Mapper 070", the note; "Bus conflict", Emulating bus conflicts;
// "Mirroring", Single-Screen; "Cartridge connector", CIRAM A10 and /CE.
TEST(Mapper70Board, TheLatchsBitSevenDrivesTheScreenOnTheOneScreenBoard) {
  Rig rig = arkanoid2();
  EXPECT_TRUE(rig.write(0x8100, 0x13));
  EXPECT_EQ(mapper70Of(rig).prgBank, 1);
  EXPECT_FALSE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 3);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 7}));
  EXPECT_EQ(windows(rig), chrBankWindows(3));
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);

  rig.write(0x8100, 0x93);
  EXPECT_TRUE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).prgBank, 1);
  EXPECT_EQ(mapper70Of(rig).chrBank, 3);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  expectCiramEnables(rig);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 2})) << "bit 7 is no bank bit here";
  EXPECT_EQ(windows(rig), chrBankWindows(3));

  rig.write(0xE100, 0xD2);
  EXPECT_EQ(mapper70Of(rig).prgBank, 5);
  EXPECT_TRUE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 2);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 2})) << "5 in 4 is 1";
  EXPECT_EQ(windows(rig), chrBankWindows(2));
  EXPECT_EQ(lines(rig), kHighLines);

  rig.write(0xE100, 0x72);
  EXPECT_EQ(mapper70Of(rig).prgBank, 7);
  EXPECT_FALSE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 2);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6})) << "7 in 4 is 3";
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);

  rig.write(0x8000, 0xFF);
  EXPECT_EQ(mapper70Of(rig).prgBank, 0) << "the ROM's 6 there: $06 driven";
  EXPECT_FALSE(mapper70Of(rig).bit7);
  EXPECT_EQ(mapper70Of(rig).chrBank, 6);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(windows(rig), chrBankWindows(6));
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig big = big152();
  big.write(0x8100, 0xD2);
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 10}));
  EXPECT_EQ(lines(big), kHighLines);
  big.write(0x8100, 0x52);
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 10}));
  EXPECT_EQ(lines(big), kLowLines);

  Rig kitarou = gegege();
  kitarou.write(0x8100, 0x80);
  EXPECT_EQ(lines(kitarou), kHighLines);
  EXPECT_EQ(boardMirroring(kitarou.board, kitarou.c), Mirroring::SingleScreenUpper);
  EXPECT_EQ(kitarou.read(0x8000), (CpuAnswer{true, 0}));
  kitarou.write(0x8100, 0x00);
  EXPECT_EQ(lines(kitarou), kLowLines);

  Rig alternative = altBit70();
  alternative.write(0x8100, 0x80);
  EXPECT_EQ(lines(alternative), kHighLines);
  EXPECT_EQ(boardMirroring(alternative.board, alternative.c), Mirroring::SingleScreenUpper);
  EXPECT_EQ(alternative.read(0x8000), (CpuAnswer{true, 0}));

  Rig bigAlternative = bigAltBit70();
  bigAlternative.write(0x8100, 0xD2);
  EXPECT_EQ(bigAlternative.read(0x8000), (CpuAnswer{true, 10}))
      << "bit 7 is the screen, not PRG A17, on 256 KB";
  EXPECT_EQ(lines(bigAlternative), kHighLines);

  Rig kamen = kamenRider();
  kamen.write(0x8100, 0x80);
  EXPECT_EQ(lines(kamen), kHorizontalLines);
  EXPECT_EQ(boardMirroring(kamen.board, kamen.c), Mirroring::Horizontal);
  EXPECT_EQ(kamen.read(0x8000), (CpuAnswer{true, 0})) << "PRG A17, unconnected on 128 KB";
}

// "INES Mapper 070", Registers; "INES Mapper 152", Registers.
TEST(Mapper70Board, TheBoardIsAValue) {
  EXPECT_EQ(Mapper70{}, Mapper70{});
  EXPECT_NE(Mapper70{.prgBank = 1}, Mapper70{});
  EXPECT_NE(Mapper70{.bit7 = true}, Mapper70{});
  EXPECT_NE(Mapper70{.chrBank = 1}, Mapper70{});
  EXPECT_FALSE(irqAsserted(Mapper70{}));
  EXPECT_EQ(audioLevel(Mapper70{.chrBank = 15}), 0);
  const Cartridge oneScreen = cartridgeOf(boardHeader(152, 4, 16));
  EXPECT_EQ(mirroring(Mapper70{.bit7 = true}, oneScreen), Mirroring::SingleScreenUpper);
  EXPECT_EQ(mirroring(Mapper70{.bit7 = true}, cartridgeOf(boardHeader(70, 8, 16, true))),
            Mirroring::Vertical)
      << "one state, the wiring by the cartridge";
  EXPECT_EQ(mirroring(Mapper70{}, oneScreen), Mirroring::SingleScreenLower);
  Rig rig = kamenRider();
  rig.write(0x8100, 0x53);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(mapper70Of(copy).prgBank, 5);
  EXPECT_FALSE(mapper70Of(copy).bit7);
  EXPECT_EQ(mapper70Of(copy).chrBank, 3);
}

// ---- Mapper70Machine ----

// "INES Mapper 070", Registers, PRG Setup; "Bus conflict", Emulating bus conflicts; "PPU
// registers", PPUADDR, PPUDATA and the read buffer; "PPU power up state": a Famicom's PPU takes
// the writes; "Cartridge connector", the pin list.
TEST(Mapper70Machine, TheProgramSwitchesTheBanksOnBothRomSizes) {
  ASSERT_EQ(kBanksProgram70.size(), 60u);
  const Bytes image = mapper70BanksImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0);
  EXPECT_EQ(s.ram[0x11], 10) << "8 KB bank 10 under 16 KB bank 5";
  EXPECT_EQ(s.ram[0x12], 0x18) << "1 KB bank 24 under 8 KB CHR bank 3";
  EXPECT_EQ(s.ram[0x13], 10) << "bank 13 in 8 is 5 again";
  EXPECT_EQ(s.ram[0x14], 0x10) << "1 KB bank 16 under 8 KB CHR bank 2";
  EXPECT_EQ(mapper70Of(s.board).prgBank, 5);
  EXPECT_TRUE(mapper70Of(s.board).bit7);
  EXPECT_EQ(mapper70Of(s.board).chrBank, 2);
  EXPECT_EQ(boardMirroring(s.board, makeCartridge(image)), Mirroring::Horizontal);
  EXPECT_GE(s.cpu.pc, 0xE039);
  EXPECT_LE(s.cpu.pc, 0xE03B);

  const Bytes bigImage = big70BanksImage();
  Nes b(NesConfig{.rom = bigImage, .console = Console::Famicom});
  (void)b.run(kFrame);
  EXPECT_EQ(b.state().ram[0x10], 0);
  EXPECT_EQ(b.state().ram[0x11], 10);
  EXPECT_EQ(b.state().ram[0x12], 0x18);
  EXPECT_EQ(b.state().ram[0x13], 26) << "bank 13 of sixteen: 8 KB bank 26";
  EXPECT_EQ(b.state().ram[0x14], 0x10);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const Mapper70 before = mapper70Of(m.state().board);
  m.reset();
  EXPECT_EQ(mapper70Of(m.state().board), before) << "no reset line reaches the board";
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 10) << "bank 5 in after the reset";

  Nes c(config);
  Nes d(config);
  (void)c.run(3 * kFrame);
  stepCycles(d, 1000);
  (void)d.run(3 * kFrame - 12000);
  EXPECT_EQ(c.state(), d.state());
}

// "INES Mapper 152", Registers, PRG Setup; "Bus conflict", Emulating bus conflicts;
// "Mirroring", Single-Screen; "PPU registers", PPUADDR, PPUDATA and the read buffer; "PPU memory
// map", the nametables; "PPU power up state": a Famicom's PPU takes the writes; "Cartridge
// connector", the pin list.
TEST(Mapper70Machine, TheProgramSwitchesTheBankAndTheScreenOnTheOneScreenBoard) {
  ASSERT_EQ(kScreensProgram152.size(), 115u);
  const Bytes image = mapper152ScreensImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  (void)m.run(kFrame);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0x10], 0);
  EXPECT_EQ(s.ram[0x11], 2) << "8 KB bank 2 under 16 KB bank 1";
  EXPECT_EQ(s.ram[0x12], 0x18) << "1 KB bank 24 under 8 KB CHR bank 3";
  EXPECT_EQ(s.ram[0x13], 0x11) << "the lower kilobyte's byte 0";
  EXPECT_EQ(s.ram[0x14], 0x22) << "the upper's";
  EXPECT_EQ(s.ppu.ciram[0], 0x11);
  EXPECT_EQ(s.ppu.ciram[0x400], 0x22);
  EXPECT_EQ(s.ppu.ciram[1], 0);
  EXPECT_EQ(s.ppu.ciram[0x401], 0);
  EXPECT_EQ(mapper70Of(s.board).prgBank, 1);
  EXPECT_TRUE(mapper70Of(s.board).bit7);
  EXPECT_EQ(mapper70Of(s.board).chrBank, 3);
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

  const Mapper70 before = mapper70Of(m.state().board);
  m.reset();
  EXPECT_EQ(mapper70Of(m.state().board), before) << "no reset line reaches the board";
  EXPECT_EQ(m.state().ppu.ciram[0x400], 0x22) << "the console's RAM stands";
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 2) << "bank 1 in after the reset";
  EXPECT_EQ(m.state().ram[0x13], 0x11);
  EXPECT_EQ(m.state().ram[0x14], 0x22);

  const Bytes banksImage = mapper70BanksImage();
  Nes k(NesConfig{.rom = banksImage, .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(k, m.state()), "(accepted)") << "one struct, the sizes equal";
  EXPECT_EQ(boardMirroring(k.state().board, makeCartridge(banksImage)), Mirroring::Horizontal)
      << "the wiring the cartridge's, whatever the snapshot's bit 7";
  const Bytes sunsoftImage = programImage(boardHeader(89, 8, 16, true), 16, kIdleProgram);
  Nes s2(NesConfig{.rom = sunsoftImage, .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(m, s2.state()), kOtherBoard);
  EXPECT_EQ(restoreRefusal(s2, m.state()), kOtherBoard);
}

// ---- Mapper159Board ----

// "INES Mapper 159", the lead, Banks, Registers; "INES Mapper 016", the submapper table; "NES
// 2.0 submappers"; "iNES", Flags 6; "NES 2.0", byte 8.
TEST(Mapper159Board, BoardForRefusals) {
  const std::string prg = "LZ93D50 with the X24C01 carries a power of two from 16 KB to 256 KB of "
                          "PRG ROM in 16 KB banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(159, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(159, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(159, 32, 16)), prg + "524288 bytes");
  const std::string chr = "LZ93D50 with the X24C01 carries 8 to 256 KB of CHR ROM in 1 KB banks "
                          "and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(159, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(159, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(159, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(159, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string ram = "LZ93D50 with the X24C01 carries the X24C01's 128 bytes and no other "
                          "RAM; the cartridge carries ";
  EXPECT_EQ(refusal(boardHeader(159, 8, 16), {.prgRamBytes = 256}), ram + "256 bytes");
  EXPECT_EQ(refusal(boardHeader(159, 8, 16), {.prgRamBytes = 0}), ram + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(159, 8, 16), {.prgRamBytes = 8192}), ram + "8192 bytes");
  EXPECT_EQ(refusal(boardHeader(159, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "LZ93D50 with the X24C01 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 159,
                                .alternativeNametables = true})),
            "LZ93D50 with the X24C01 has no alternative nametable layout; a mirroring in the "
            "config overrides the header's bits");
  EXPECT_EQ(refusal(boardNes2Header(159, 8, 16, 1)),
            "no submapper of mapper 159 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(159, 8, 16), {.submapper = 5}),
            "no submapper of mapper 159 is defined; the header names 5");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find(kListSeam152), std::string::npos) << unbuilt;
}

// "INES Mapper 159", the lead: "The 128 bytes must be denoted as PRG-NVRAM in the NES 2.0 header
// using byte value $10"; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8 and 10.
TEST(Mapper159Board, BoardForAcceptsEveryShapeAndCarriesTheChipsBytesUnderEitherHeader) {
  const Cartridge taruruutoCart = cartridgeOf(boardHeader(159, 8, 16));
  EXPECT_EQ(taruruutoCart.mapper, 159);
  EXPECT_EQ(taruruutoCart.submapper, 0);
  EXPECT_EQ(taruruutoCart.prgRom.size(), 131072u);
  EXPECT_EQ(taruruutoCart.chrRom.size(), 131072u);
  EXPECT_EQ(taruruutoCart.chrRamBytes, 0u);
  EXPECT_EQ(taruruutoCart.prgRamBytes, 128u);
  EXPECT_FALSE(taruruutoCart.battery);
  EXPECT_EQ(taruruutoCart.mirroring, Mirroring::Horizontal);
  expectBandaiAccepted(boardHeader(159, 8, 16));
  const Cartridge gundam = cartridgeOf(boardHeader(159, 16, 16));
  EXPECT_EQ(gundam.prgRom.size(), 262144u);
  EXPECT_EQ(gundam.prgRamBytes, 128u);
  const Cartridge gundamRow = cartridgeOf(boardHeader(159, 16, 16), {.battery = true});
  EXPECT_EQ(gundamRow.prgRamBytes, 128u);
  EXPECT_TRUE(gundamRow.battery);
  const Cartridge kyoushuuBare = cartridgeOf(boardHeader(16, 16, 32), {.mapper = 159});
  EXPECT_EQ(kyoushuuBare.mapper, 159);
  EXPECT_EQ(kyoushuuBare.prgRamBytes, 128u);
  EXPECT_FALSE(kyoushuuBare.battery);
  const Cartridge kyoushuuRow =
      cartridgeOf(boardHeader(16, 16, 32), {.mapper = 159, .battery = true});
  EXPECT_EQ(kyoushuuRow.prgRamBytes, 128u);
  EXPECT_TRUE(kyoushuuRow.battery);
  const Cartridge rev1 = cartridgeOf(boardHeader(16, 8, 16, false, true), {.mapper = 159});
  EXPECT_EQ(rev1.prgRamBytes, 128u) << "the mapper is 159 after the override";
  EXPECT_TRUE(rev1.battery);
  const Cartridge nes2 = cartridgeOf(boardNes2Header(159, 8, 16, 0, 0, 1, true));
  EXPECT_EQ(nes2.prgRamBytes, 128u);
  EXPECT_TRUE(nes2.battery);
  EXPECT_EQ(cartridgeOf(boardNes2Header(159, 8, 16, 0)).prgRamBytes, 128u) << "the chip's own";
  EXPECT_EQ(cartridgeOf(boardNes2Header(159, 8, 16, 0, 0, 2, true)).prgRamBytes, 128u)
      << "held to the chip's";
  expectBandaiAccepted(boardHeader(159, 1, 1));
  expectBandaiAccepted(boardHeader(159, 16, 32));
  expectBandaiAccepted(boardHeader(159, 8, 16, true));
  expectBandaiAccepted(boardHeader(159, 8, 16), {.prgRamBytes = 128});
  expectBandaiAccepted(boardHeader(159, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectBandaiAccepted(boardHeader(159, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectBandaiAccepted(boardHeader(159, 8, 16), {.mirroring = Mirroring::Vertical});
}

// "INES Mapper 159", Banks, Registers; "INES Mapper 016", the submapper table's 5, Banks,
// Nametable Arrangement Select, IRQ Control, IRQ Latch/Counter, Read Serial EEPROM, EEPROM
// Control; "Mirroring", Single-Screen.
TEST(Mapper159Board, PowerOnIsTheLz93d50AloneWithTheX24c01InPlace) {
  Rig rig = taruruuto();
  EXPECT_EQ(bandaiOf(rig), BandaiFcg{});
  EXPECT_EQ(rig.prgRam.size(), 128u);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A})) << "the direction bit clear";
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(windows(rig), (Windows{}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(lines(rig), kVerticalLines) << "the register's 0; the header's bit not consulted";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  EXPECT_EQ(audioLevel(bandaiOf(rig)), 0);
  EXPECT_FALSE(boardIrqAsserted(rig.board));

  // The FCG-1/2's range is nobody's.
  EXPECT_FALSE(rig.write(0x6008, 5));
  EXPECT_EQ(bandaiOf(rig).prgBank, 0);
  EXPECT_FALSE(rig.write(0x600A, 1));
  EXPECT_FALSE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(rig.write(0x600B, 7));
  EXPECT_EQ(bandaiOf(rig).irqCounter, 0);
  EXPECT_FALSE(rig.write(0x600D, 0xE0));
  EXPECT_FALSE(bandaiOf(rig).eepromRead);

  // The LZ93D50's range.
  EXPECT_TRUE(rig.write(0x8008, 5));
  EXPECT_EQ(bandaiOf(rig).prgBank, 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 10}));
  for (std::uint8_t i = 0; i < 8; ++i) {
    rig.write(static_cast<std::uint16_t>(0x8000 + i), static_cast<std::uint8_t>(10 + i));
  }
  EXPECT_EQ(windows(rig), (Windows{10, 11, 12, 13, 14, 15, 16, 17}));
  rig.write(0x8009, 2);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  rig.write(0x8009, 3);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  rig.write(0x8009, 1);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  rig.write(0x800B, 7);
  EXPECT_EQ(bandaiOf(rig).irqLatch, 7);
  EXPECT_EQ(bandaiOf(rig).irqCounter, 0);
  rig.write(0x800A, 1);
  EXPECT_EQ(bandaiOf(rig).irqCounter, 7) << "the copy";
  EXPECT_TRUE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq);
  cycles(rig, 6);
  EXPECT_EQ(bandaiOf(rig).irqCounter, 1);
  EXPECT_FALSE(bandaiOf(rig).irq);
  cycles(rig, 1);
  EXPECT_EQ(bandaiOf(rig).irqCounter, 0);
  EXPECT_TRUE(bandaiOf(rig).irq);
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  rig.write(0x800A, 0);
  EXPECT_EQ(bandaiOf(rig).irqCounter, 7);
  EXPECT_FALSE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{false, 0}));
  rig.write(0x800D, 0xE0);
  EXPECT_TRUE(bandaiOf(rig).eepromClock);
  EXPECT_TRUE(bandaiOf(rig).eepromData);
  EXPECT_TRUE(bandaiOf(rig).eepromRead);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10})) << "the pull-up's 1";
  EXPECT_EQ(rig.readOpen(0x7FFF, 0xEF), (CpuAnswer{true, 0xFF}));
  rig.write(0x800D, 0x60);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{false, 0}));
  rig.write(0x800D, 0x80);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10}));
  rig.write(0x800D, 0x00);

  Rig gundam = gundamRev1();
  EXPECT_EQ(gundam.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(gundam.read(0xE000), (CpuAnswer{true, 31}));

  Rig kyoushuuRig = kyoushuu();
  EXPECT_EQ(kyoushuuRig.c.mapper, 159);
  EXPECT_EQ(kyoushuuRig.prgRam.size(), 128u);
  EXPECT_FALSE(kyoushuuRig.write(0x6008, 5));
  EXPECT_TRUE(kyoushuuRig.write(0x8008, 5));
  EXPECT_EQ(kyoushuuRig.read(0x8000), (CpuAnswer{true, 10}));
}

// X24C01 data sheet, Device Operation, Acknowledge, Byte Write, Page Write, Figures 3, 4 and 5;
// "INES Mapper 016", EEPROM Control.
TEST(Mapper159Board, TheX24c01TakesAnAddressByteThenDataInPagesOfFour) {
  Rig rig = taruruuto();
  i2cStart(rig);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::AddressWithDirection);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(i2cSendByte(rig, 0x24), 0) << "acknowledged";
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  EXPECT_EQ(eepromOf(rig).address, 0x12) << "the seven bits above the write bit";
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(i2cSendByte(rig, 0x5A), 0);
  EXPECT_EQ(rig.prgRam[0x12], 0x5A);
  EXPECT_EQ(eepromOf(rig).address, 0x13);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  EXPECT_EQ(i2cSendByte(rig, 0xA5), 0);
  EXPECT_EQ(rig.prgRam[0x13], 0xA5);
  EXPECT_EQ(eepromOf(rig).address, 0x10) << "bits 1-0 wrapping within the page";
  EXPECT_EQ(i2cSendByte(rig, 0x11), 0);
  EXPECT_EQ(rig.prgRam[0x10], 0x11);
  EXPECT_EQ(eepromOf(rig).address, 0x11);
  EXPECT_EQ(i2cSendByte(rig, 0x22), 0);
  EXPECT_EQ(rig.prgRam[0x11], 0x22);
  EXPECT_EQ(eepromOf(rig).address, 0x12);
  EXPECT_EQ(i2cSendByte(rig, 0x33), 0);
  EXPECT_EQ(rig.prgRam[0x12], 0x33) << "the fifth byte overwrites the first";
  EXPECT_EQ(eepromOf(rig).address, 0x13);
  i2cStop(rig);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(rig.prgRam[0x14], 0);

  // A 24C02's control byte is an address here.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0) << "no code to check";
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  EXPECT_EQ(eepromOf(rig).address, 0x50);
  EXPECT_EQ(i2cSendByte(rig, 0x77), 0);
  EXPECT_EQ(rig.prgRam[0x50], 0x77);
  EXPECT_EQ(eepromOf(rig).address, 0x51);
  i2cStop(rig);

  // The top of the array.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xFE), 0);
  EXPECT_EQ(eepromOf(rig).address, 0x7F);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  EXPECT_EQ(i2cSendByte(rig, 0xEE), 0);
  EXPECT_EQ(rig.prgRam[0x7F], 0xEE);
  EXPECT_EQ(eepromOf(rig).address, 0x7C);
  EXPECT_EQ(i2cSendByte(rig, 0xDD), 0);
  EXPECT_EQ(rig.prgRam[0x7C], 0xDD);
  EXPECT_EQ(eepromOf(rig).address, 0x7D);
  i2cStop(rig);

  // The acknowledge on the line.
  i2cStart(rig);
  for (int i = 7; i >= 0; --i) i2cSendBit(rig, (0x24 >> i) & 1);
  EXPECT_FALSE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).bit, 9);
  control(rig, 0x40);
  control(rig, 0x60);
  control(rig, 0xE0);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x00}))
      << "the device holds the line low through the ninth clock's high period";
  control(rig, 0x40);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  EXPECT_EQ(eepromOf(rig).address, 0x12);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_EQ(rig.prgRam.size(), 128u);
}

// X24C01 data sheet, Read Operations, Byte Read, Sequential Read: "At the end of the address
// space (address 127) the counter "rolls over" to zero", Acknowledge: "If an acknowledge is not
// detected, the X24C01 will terminate further data transmissions", Figures 7 and 8.
TEST(Mapper159Board, TheX24c01AnswersAByteReadAndASequentialReadRollingOverAt127) {
  Rig rig = taruruuto();
  rig.prgRam[0x12] = 0x5A;
  rig.prgRam[0x7E] = 0x66;
  rig.prgRam[0x7F] = 0x77;
  rig.prgRam[0x00] = 0x88;
  rig.prgRam[0x01] = 0x99;

  // The byte read, in the form the 24C02's random read takes.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0x24), 0);
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0x25), 0);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataOut);
  EXPECT_EQ(eepromOf(rig).shift, 0x5A);
  EXPECT_FALSE(eepromOf(rig).output) << "its bit 7";
  EXPECT_EQ(eepromOf(rig).bit, 1);
  EXPECT_EQ(eepromOf(rig).address, 0x12);
  EXPECT_EQ(i2cReadByte(rig), 0x5A);
  EXPECT_EQ(eepromOf(rig).address, 0x13);
  EXPECT_EQ(eepromOf(rig).bit, 9);
  EXPECT_TRUE(eepromOf(rig).output);
  i2cAcknowledge(rig, 1);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  EXPECT_TRUE(eepromOf(rig).output);
  i2cStop(rig);

  // The byte read alone.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0x25), 0);
  EXPECT_EQ(i2cReadByte(rig), 0x5A);
  EXPECT_EQ(eepromOf(rig).address, 0x13);
  i2cAcknowledge(rig, 1);
  i2cStop(rig);

  // The sequential read with the rollover.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xFD), 0);
  EXPECT_EQ(eepromOf(rig).shift, 0x66);
  EXPECT_FALSE(eepromOf(rig).output);
  EXPECT_EQ(i2cReadByte(rig), 0x66);
  EXPECT_EQ(eepromOf(rig).address, 0x7F);
  i2cAcknowledge(rig, 0);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataOut);
  EXPECT_EQ(eepromOf(rig).shift, 0x77);
  EXPECT_FALSE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).bit, 1);
  EXPECT_EQ(i2cReadByte(rig), 0x77);
  EXPECT_EQ(eepromOf(rig).address, 0) << "rolled over from 127";
  i2cAcknowledge(rig, 0);
  EXPECT_EQ(eepromOf(rig).shift, 0x88);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(i2cReadByte(rig), 0x88);
  EXPECT_EQ(eepromOf(rig).address, 1);
  i2cAcknowledge(rig, 0);
  EXPECT_EQ(i2cReadByte(rig), 0x99);
  EXPECT_EQ(eepromOf(rig).address, 2);
  i2cAcknowledge(rig, 1);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  i2cStop(rig);

  // After a write, the next byte.
  i2cStart(rig);
  i2cSendByte(rig, 0x40);
  i2cSendByte(rig, 0x11);
  EXPECT_EQ(rig.prgRam[0x20], 0x11);
  EXPECT_EQ(eepromOf(rig).address, 0x21);
  i2cStop(rig);
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0x43), 0);
  EXPECT_EQ(i2cReadByte(rig), 0);
  i2cAcknowledge(rig, 1);
  i2cStop(rig);
  EXPECT_EQ(i2cReadByte(rig), 0xFF) << "the device idle, the line released";
}

// X24C01 data sheet, Clock and Data Conventions, Start Condition, Stop
// Condition, Acknowledge, Figures 1, 2 and 3.
TEST(Mapper159Board, ADataLineChangeWithTheClockHighIsAStartOrAStopOnTheX24c01) {
  Rig rig = taruruuto();
  // (a) A start in any stage.
  i2cStart(rig);
  i2cSendBit(rig, 1);
  i2cSendBit(rig, 0);
  i2cSendBit(rig, 1);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::AddressWithDirection);
  EXPECT_EQ(eepromOf(rig).bit, 3);
  EXPECT_EQ(eepromOf(rig).shift, 5);
  i2cStart(rig);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::AddressWithDirection);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_EQ(eepromOf(rig).shift, 0);

  // (b) A stop drops the byte in flight.
  EXPECT_EQ(i2cSendByte(rig, 0x24), 0);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  i2cSendBit(rig, 1);
  i2cSendBit(rig, 1);
  EXPECT_EQ(eepromOf(rig).bit, 2);
  EXPECT_EQ(eepromOf(rig).shift, 3);
  i2cStop(rig);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_EQ(rig.prgRam[0x12], 0);
  EXPECT_EQ(eepromOf(rig).address, 0x12);

  // (c) Idle ignores the clock: the clock lowered first with the line released, so the line's
  // fall that follows comes with the clock low and is no start.
  control(rig, 0x40);
  for (int i = 0; i < 8; ++i) {
    control(rig, 0x00);
    control(rig, 0x20);
  }
  control(rig, 0x00);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_EQ(eepromOf(rig).shift, 6)
      << "the stop's clock rise took a 0 into the byte in flight; the idle device took nothing";
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0x24), 0);

  // (d) The device leaves the line to the master through the eighth bit's high period and
  // pulls it low for the acknowledge only once the clock has fallen.
  i2cStop(rig);
  i2cStart(rig);
  for (int i = 7; i >= 1; --i) i2cSendBit(rig, (0x25 >> i) & 1);
  control(rig, 0x40);
  control(rig, 0xE0);
  EXPECT_EQ(eepromOf(rig).bit, 8);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10})) << "the master's 1 on the line";
  control(rig, 0xC0);
  EXPECT_FALSE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).bit, 9);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x00}));
  control(rig, 0xE0);
  control(rig, 0x40);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataOut) << "the read bit was set";
  EXPECT_EQ(eepromOf(rig).shift, rig.prgRam[0x12]);
  EXPECT_EQ(eepromOf(rig).bit, 1);
  EXPECT_FALSE(eepromOf(rig).output) << "the first bit placed: bit 7 of the byte at $12, 0";
}

// ---- Mapper159Machine ----

// X24C01 data sheet, Byte Write, Byte Read, Acknowledge; 24C02C data sheet, 5.0; "INES Mapper
// 159", Registers; "INES Mapper 016", EEPROM Control, Read Serial EEPROM; "Open bus behavior",
// CPU open bus.
TEST(Mapper159Machine, AByteWrittenThroughTheControlRegisterIsTheSaveAndReadsBackAndA24c02TakesNothingOfIt) {
  ASSERT_EQ(kX24c01Program.size(), 176u);
  Nes m(NesConfig{.rom = x24c01Image(boardHeader(159, 8, 16, false, true)),
                  .console = Console::Famicom});
  Keeper keeper;
  m.setSaveObserver(&keeper);
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().prgRam.size(), 128u);
  EXPECT_EQ(m.state().prgRam[0x12], 0x5A);
  EXPECT_EQ(m.state().prgRam[0x13], 0);
  EXPECT_EQ(m.state().ram[0x10], 0x5A) << "the byte read back";
  EXPECT_EQ(m.state().ram[0x01] & 0x10, 0) << "the last acknowledge read low";
  const BandaiFcg& board = bandaiOf(m.state().board);
  EXPECT_EQ(board.eeprom.stage, I2cStage::Idle);
  EXPECT_EQ(board.eeprom.address, 0x13) << "one past the byte read";
  EXPECT_EQ(board.eeprom.bit, 0);
  EXPECT_TRUE(board.eeprom.output);
  EXPECT_TRUE(board.eepromClock);
  EXPECT_TRUE(board.eepromData);
  EXPECT_FALSE(board.eepromRead) << "the stop's $60";
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 128u);
  EXPECT_EQ(keeper.last[0x12], 0x5A);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 1);

  Nes r(NesConfig{.rom = x24c01Image(boardHeader(159, 8, 16)), .console = Console::Famicom});
  (void)r.run(kFrame);
  EXPECT_EQ(r.state().prgRam.size(), 128u);
  EXPECT_EQ(r.state().prgRam[0x12], 0x5A);
  EXPECT_EQ(r.state().ram[0x10], 0x5A) << "the chip is there whatever the bit";
  EXPECT_EQ(r.saveDataSize(), 0u);

  Nes k(NesConfig{.rom = x24c01Image(boardHeader(16, 16, 32)),
                  .console = Console::Famicom,
                  .mapper = 159,
                  .battery = true});
  EXPECT_EQ(k.saveDataSize(), 128u);
  (void)k.run(kFrame);
  EXPECT_EQ(k.state().prgRam[0x12], 0x5A);
  EXPECT_EQ(k.state().ram[0x10], 0x5A);

  Nes w(NesConfig{.rom = x24c01Image(boardHeader(16, 16, 32, false, true)),
                  .console = Console::Famicom});
  EXPECT_EQ(w.saveDataSize(), 256u);
  (void)w.run(kFrame);
  EXPECT_EQ(w.state().prgRam[0x12], 0);
  EXPECT_EQ(w.state().ram[0x10], 0xFF)
      << "the first byte fails the 24C02's code check and the line is released";
  EXPECT_EQ(w.state().ram[0x01] & 0x10, 0x10) << "no acknowledge";
  EXPECT_GE(w.state().cpu.pc, 0xE023) << "the program polls nothing and runs through";
  EXPECT_LE(w.state().cpu.pc, 0xE025);
}

// "INES Mapper 159", the lead; the save observer, nes.h.
TEST(Mapper159Machine, TheChipsBytesAreTheSaveWhenTheCartridgeHasABattery) {
  Nes m(NesConfig{.rom = idleImage(boardHeader(159, 8, 16, false, true)),
                  .console = Console::Famicom});
  EXPECT_EQ(m.saveDataSize(), 128u);
  EXPECT_EQ(m.state().prgRam.size(), 128u);
  Nes n(NesConfig{.rom = idleImage(boardHeader(159, 8, 16)), .console = Console::Famicom});
  EXPECT_EQ(n.saveDataSize(), 0u) << "the chip stays, nothing kept";
  EXPECT_EQ(n.state().prgRam.size(), 128u);
  Nes c(NesConfig{.rom = idleImage(boardHeader(159, 8, 16)),
                  .console = Console::Famicom,
                  .battery = true});
  EXPECT_EQ(c.saveDataSize(), 128u) << "the row's switch";
  EXPECT_EQ(c.state().prgRam.size(), 128u);
  Nes d(NesConfig{.rom = idleImage(boardHeader(159, 8, 16)),
                  .console = Console::Famicom,
                  .prgRamBytes = 128,
                  .battery = true});
  EXPECT_EQ(d.saveDataSize(), 128u);
  EXPECT_EQ(d.state().prgRam.size(), 128u);
  Nes e(NesConfig{.rom = idleImage(boardHeader(16, 16, 32)),
                  .console = Console::Famicom,
                  .mapper = 159});
  EXPECT_EQ(e.saveDataSize(), 0u);
  EXPECT_EQ(e.state().prgRam.size(), 128u);

  Keeper keeper;
  m.setSaveObserver(&keeper);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 0) << "the idle loop writes nothing";
  NesState changed = m.state();
  changed.prgRam[5] = 1;
  m.restore(changed);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 128u);
  EXPECT_EQ(keeper.last[5], 1);
  m.restore(changed);
  EXPECT_EQ(keeper.reports, 1);
}

// "Cartridge connector", the pin list.
TEST(Mapper159Machine, ASnapshotCarriesTheBoardAResetLeavesItAndAMapper16MachinesIsRefused) {
  const Bytes image = x24c01Image(boardHeader(159, 8, 16, false, true));
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes a(config);
  (void)a.run(kFrame);
  Nes a2(config);
  a2.restore(a.state());
  EXPECT_EQ(a2.state(), a.state());
  EXPECT_EQ(bandaiOf(a2.state().board), bandaiOf(a.state().board));
  stepCycles(a, 7);
  stepCycles(a2, 7);
  EXPECT_EQ(a2.state(), a.state());
  const BandaiFcg running = bandaiOf(a.state().board);
  a.reset();
  EXPECT_EQ(bandaiOf(a.state().board), running) << "no reset line reaches the board";
  EXPECT_EQ(a.state().prgRam[0x12], 0x5A) << "the chip's bytes stand";

  Nes b(config);
  Nes b2(config);
  (void)b.run(3 * kFrame);
  stepCycles(b2, 1000);
  (void)b2.run(3 * kFrame - 12000);
  EXPECT_EQ(b2.state(), b.state());

  Nes g16(NesConfig{.rom = idleImage(boardHeader(16, 8, 16, false, true)),
                    .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(a, g16.state()),
            "a snapshot of another cartridge: its PRG RAM is 256 bytes and this machine's is 128");
  EXPECT_EQ(restoreRefusal(g16, a.state()),
            "a snapshot of another cartridge: its PRG RAM is 128 bytes and this machine's is 256");
  Nes n16(NesConfig{.rom = idleImage(boardHeader(16, 8, 16)), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(a, n16.state()),
            "a snapshot of another cartridge: its PRG RAM is 0 bytes and this machine's is 128");
  Nes k(NesConfig{.rom = mapper70BanksImage(), .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(a, k.state()),
            "a snapshot of another cartridge: its PRG RAM is 8192 bytes and this machine's is "
            "128");
}

}  // namespace
