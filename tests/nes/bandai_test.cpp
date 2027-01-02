#include "neasant/mappers/bandai_fcg.h"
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

// Bandai's FCG-1, FCG-2 and LZ93D50 on the pins and on the machine: the eight CHR registers, the
// PRG register and the arrangement register from either range, the counter written directly in
// the FCG-1/2's range and through the latch in the LZ93D50's, its interrupt at zero and at an
// enabling write, the submappers that answer one range alone, the 24C02 EEPROM driven over I²C
// from the control register through every start, stop, bit, acknowledge and read of the data
// sheet's byte write, page write, current-address, random and sequential reads, and its bytes as
// the save. Each case names the NESdev wiki page and section, or the data sheet section, it is
// read from: "INES Mapper 016", "INES Mapper 159", "NES 2.0 submappers", "Mirroring", "Cartridge
// connector", "iNES", "NES 2.0", "CPU interrupts", "APU Frame Counter" and Microchip's 24C02C data
// sheet DS21202J.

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
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::I2cEeprom;
using neasant::I2cStage;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mirroring;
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
  // An address alone on the PPU's lines, with neither strobe low.
  PpuPins present(std::uint16_t address) {
    PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
    (void)boardPpuAccess(board, c, pins, chrRam);
    return pins;
  }
  std::uint8_t chr(std::uint16_t address) { return ppuRead(address).second.data; }
};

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
void expectBandaiAccepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<BandaiFcg>(board));
  EXPECT_EQ(std::get<BandaiFcg>(board), BandaiFcg{});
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

// The library's shapes the cases run on, each as marked 8 KB PRG banks and 1 KB CHR banks.
// Dragon Ball 3: 128 KB and 256 KB, horizontal, no battery bit, so no EEPROM. Famicom Jump: 256
// KB and 128 KB. SD Gundam Gaiden 2: 256 KB and 256 KB with the battery bit, the EEPROM's 256
// bytes. The FCG-1/2 alone under submapper 4, the LZ93D50 alone with its EEPROM under submapper
// 5, and the smallest shape, 16 KB and 8 KB.
Rig dragonBall3() {
  return Rig(markedImage(boardHeader(16, 8, 32), 16, 256));
}
Rig famicomJump() {
  return Rig(markedImage(boardHeader(16, 16, 16), 32, 128));
}
Rig gundam2() {
  return Rig(markedImage(boardHeader(16, 16, 32, false, true), 32, 256));
}
Rig fcgAlone() {
  return Rig(markedImage(boardHeader(16, 8, 32), 16, 256), {.submapper = 4});
}
Rig lz93Alone() {
  return Rig(markedImage(boardHeader(16, 16, 32, false, true), 32, 256), {.submapper = 5});
}
Rig small() {
  return Rig(markedImage(boardHeader(16, 1, 1), 2, 8));
}

// The interrupt program on the LZ93D50: the frame interrupt inhibited; $10 to $800B and $00 to
// $800C, the latch 16; $01 to $800A, the acknowledge, the enable and the copy; CLI; a jump to
// itself at $E015. Its handler: INC $05; $01 to $800A, the acknowledge and the copy; RTI.
const Bytes kLatchIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x10, 0x8D, 0x0B, 0x80, 0xA9,
                             0x00, 0x8D, 0x0C, 0x80, 0xA9, 0x01, 0x8D, 0x0A, 0x80, 0x58, 0x4C,
                             0x15, 0xE0};
const Bytes kLatchIrqHandler{0xE6, 0x05, 0xA9, 0x01, 0x8D, 0x0A, 0x80, 0x40};

// The same program in the FCG-1/2's range: the counter written directly, 16, and enabled. Its
// handler's acknowledge copies nothing.
const Bytes kDirectIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x10, 0x8D, 0x0B, 0x60, 0xA9,
                              0x00, 0x8D, 0x0C, 0x60, 0xA9, 0x01, 0x8D, 0x0A, 0x60, 0x58, 0x4C,
                              0x15, 0xE0};
const Bytes kDirectIrqHandler{0xE6, 0x05, 0xA9, 0x01, 0x8D, 0x0A, 0x60, 0x40};

// The EEPROM program, 194 bytes at $E000. The main, $E000-$E037: a start; $A0, $12 and $5A sent,
// a byte write of $5A at $12; a stop; a start; $A0 and $12 sent; a start again; $A1 sent; a byte
// read into A and stored at $0010; the no-acknowledge; a stop; a jump to itself at $E035. The
// start routine at $E038, the stop routine at $E048, the send routine at $E058 (the byte shifted
// out of $0000 most significant bit first, then the acknowledge read from $6000 into $0001), the
// read routine at $E08E (eight bits of $6000's bit 4 rolled into $0000, answered in A) and the
// no-acknowledge at $E0B2.
const Bytes kEepromProgram{
    // The main.
    0x20, 0x38, 0xE0, 0xA9, 0xA0, 0x20, 0x58, 0xE0, 0xA9, 0x12, 0x20, 0x58, 0xE0, 0xA9, 0x5A,
    0x20, 0x58, 0xE0, 0x20, 0x48, 0xE0, 0x20, 0x38, 0xE0, 0xA9, 0xA0, 0x20, 0x58, 0xE0, 0xA9,
    0x12, 0x20, 0x58, 0xE0, 0x20, 0x38, 0xE0, 0xA9, 0xA1, 0x20, 0x58, 0xE0, 0x20, 0x8E, 0xE0,
    0x85, 0x10, 0x20, 0xB2, 0xE0, 0x20, 0x48, 0xE0, 0x4C, 0x35, 0xE0,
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

Bytes latchIrqImage() {
  return programImage(boardHeader(16, 16, 32, false, true), 32, kLatchIrqProgram,
                      kLatchIrqHandler);
}
Bytes directIrqImage() {
  return programImage(boardHeader(16, 8, 32), 16, kDirectIrqProgram, kDirectIrqHandler);
}
Bytes eepromImage(const Header& header) {
  return programImage(header, 32, kEepromProgram);
}
Bytes idleImage(const Header& header) {
  return programImage(header, std::size_t{header[4]} * 2, kIdleProgram);
}

// ---- BandaiFcgBoard ----

// "INES Mapper 016", the lead, the submapper table, Banks, Similar Mappers; "NES 2.0
// submappers", 016; "iNES", Flags 6; "NES 2.0", byte 8.
TEST(BandaiFcgBoard, BoardForRefusals) {
  const std::string prg = "Bandai FCG carries a power of two from 16 KB to 256 KB of PRG ROM in "
                          "16 KB banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(16, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(16, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(16, 32, 16)), prg + "524288 bytes");
  const std::string chr = "Bandai FCG carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR "
                          "RAM, the boards with CHR RAM being mapper 153's and 157's, which are "
                          "not built; the header declares ";
  EXPECT_EQ(refusal(boardHeader(16, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(16, 16, 0, false, true)),
            chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(16, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(16, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string ram = "Bandai FCG carries the LZ93D50's 256-byte 24C02 EEPROM or no RAM; the "
                          "cartridge carries ";
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.prgRamBytes = 128}), ram + "128 bytes");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.prgRamBytes = 8192}), ram + "8192 bytes");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "Bandai FCG has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 16,
                                .alternativeNametables = true})),
            "Bandai FCG has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(refusal(boardNes2Header(16, 8, 16, 1)),
            "submapper 1 of mapper 16 is the LZ93D50 with a 128-byte 24C01, mapper 159; build the "
            "cartridge as mapper 159");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.submapper = 2}),
            "submapper 2 of mapper 16 is the Datach Joint ROM System, mapper 157, which is not "
            "built");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.submapper = 3}),
            "submapper 3 of mapper 16 is the LZ93D50 with 8 KB of PRG RAM in place of the "
            "EEPROM, mapper 153, which is not built");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.submapper = 6}),
            "submapper 6 is not one of mapper 16's");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.submapper = 15}),
            "submapper 15 is not one of mapper 16's");
  EXPECT_EQ(refusal(boardHeader(16, 8, 16), {.submapper = 4, .prgRamBytes = 256}),
            "the FCG-1 and FCG-2 (submapper 4 of mapper 16) carry no EEPROM; the cartridge "
            "carries 256 bytes");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("13 (CPROM), 16 (Bandai FCG), 18 (SS88006)"), std::string::npos)
      << unbuilt;
}

// "INES Mapper 016", Game List, the submapper table; "iNES", bytes 4, 5, 6 and 8; "NES 2.0",
// bytes 8 and 10.
TEST(BandaiFcgBoard, BoardForAcceptsEveryShapeAndTheEepromFollowsTheHeadersBatteryBit) {
  expectBandaiAccepted(boardHeader(16, 8, 16));
  expectBandaiAccepted(boardHeader(16, 8, 32));
  expectBandaiAccepted(boardHeader(16, 16, 16));
  expectBandaiAccepted(boardHeader(16, 16, 32));
  expectBandaiAccepted(boardHeader(16, 16, 32, true, true));
  expectBandaiAccepted(boardHeader(16, 1, 1));
  expectBandaiAccepted(boardHeader(16, 8, 16), {.submapper = 4});
  expectBandaiAccepted(boardHeader(16, 8, 16, false, true), {.submapper = 4});
  expectBandaiAccepted(boardHeader(16, 16, 32, false, true), {.submapper = 5});
  expectBandaiAccepted(boardHeader(16, 16, 32), {.submapper = 5});
  expectBandaiAccepted(boardHeader(16, 16, 32), {.prgRamBytes = 256});
  expectBandaiAccepted(boardHeader(16, 16, 32), {.prgRamBytes = 0});
  expectBandaiAccepted(boardHeader(16, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectBandaiAccepted(boardHeader(16, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectBandaiAccepted(boardHeader(16, 8, 16), {.mirroring = Mirroring::Vertical});
  expectBandaiAccepted(boardNes2Header(16, 16, 32, 5, 0, 2, true));
  expectBandaiAccepted(boardNes2Header(16, 8, 16, 4));
  expectBandaiAccepted(boardNes2Header(16, 8, 16, 0));

  const Cartridge gundam = cartridgeOf(boardHeader(16, 16, 32, false, true));
  EXPECT_EQ(gundam.mapper, 16);
  EXPECT_EQ(gundam.submapper, 0);
  EXPECT_EQ(gundam.prgRom.size(), 262144u);
  EXPECT_EQ(gundam.chrRom.size(), 262144u);
  EXPECT_EQ(gundam.chrRamBytes, 0u);
  EXPECT_EQ(gundam.prgRamBytes, 256u);
  EXPECT_TRUE(gundam.battery);
  EXPECT_EQ(gundam.mirroring, Mirroring::Horizontal);

  const Cartridge dbz2Dump = cartridgeOf(boardHeader(16, 16, 32));
  EXPECT_EQ(dbz2Dump.prgRamBytes, 0u);
  EXPECT_FALSE(dbz2Dump.battery);
  const Cartridge dbz2Row =
      cartridgeOf(boardHeader(16, 16, 32), {.prgRamBytes = 256, .battery = true});
  EXPECT_EQ(dbz2Row.prgRamBytes, 256u);
  EXPECT_TRUE(dbz2Row.battery);
  const Cartridge batteryAlone = cartridgeOf(boardHeader(16, 16, 32), {.battery = true});
  EXPECT_EQ(batteryAlone.prgRamBytes, 0u) << "the header's bit is read";
  EXPECT_TRUE(batteryAlone.battery);
  EXPECT_EQ(cartridgeOf(boardHeader(16, 16, 32, false, true), {.submapper = 4}).prgRamBytes, 0u);

  const Cartridge dragonBall = cartridgeOf(boardHeader(16, 8, 32));
  EXPECT_EQ(dragonBall.prgRom.size(), 131072u);
  EXPECT_EQ(dragonBall.chrRom.size(), 262144u);
  EXPECT_EQ(dragonBall.prgRamBytes, 0u);

  const Cartridge nes2 = cartridgeOf(boardNes2Header(16, 16, 32, 5, 0, 2, true));
  EXPECT_EQ(nes2.prgRamBytes, 256u);
  EXPECT_EQ(nes2.submapper, 5);
  EXPECT_TRUE(nes2.battery);
  EXPECT_EQ(cartridgeOf(boardNes2Header(16, 16, 32, 5)).prgRamBytes, 0u);
}

// "INES Mapper 016", Banks, Nametable Arrangement Select, IRQ Control.
TEST(BandaiFcgBoard, PowerOnMapsBankZeroUnderTheFixedLastWithVerticalMirroringAndTheCounterIdle) {
  const BandaiFcg power{};
  for (const std::uint8_t bank : power.chrBanks) EXPECT_EQ(bank, 0);
  EXPECT_EQ(power.prgBank, 0);
  EXPECT_EQ(power.nametable, 0);
  EXPECT_FALSE(power.irqEnabled);
  EXPECT_EQ(power.irqCounter, 0);
  EXPECT_EQ(power.irqLatch, 0);
  EXPECT_FALSE(power.irq);
  EXPECT_FALSE(power.eepromClock);
  EXPECT_FALSE(power.eepromData);
  EXPECT_FALSE(power.eepromRead);
  EXPECT_EQ(power.eeprom, I2cEeprom{});
  EXPECT_EQ(power.eeprom.stage, I2cStage::Idle);
  EXPECT_EQ(power.eeprom.bit, 0);
  EXPECT_EQ(power.eeprom.shift, 0);
  EXPECT_EQ(power.eeprom.address, 0);
  EXPECT_TRUE(power.eeprom.output);
  EXPECT_FALSE(power.eeprom.scl);
  EXPECT_FALSE(power.eeprom.sda);

  Rig rig = dragonBall3();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical)
      << "the register's 0; the header's horizontal bit is not consulted";
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_FALSE(irqAsserted(bandaiOf(rig)));
  EXPECT_EQ(audioLevel(bandaiOf(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  cycles(rig, 100);
  EXPECT_EQ(bandaiOf(rig).irqCounter, 0) << "disabled";
  EXPECT_FALSE(bandaiOf(rig).irq);

  Rig jump = famicomJump();
  EXPECT_EQ(jump.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(jump.read(0xE000), (CpuAnswer{true, 31}));
}

// "INES Mapper 016", Banks, PRG-ROM Bank Select, the masks $E00F and $800F; "Mirroring", Memory
// Mirroring.
TEST(BandaiFcgBoard, ThePrgRegisterBanksSixteenKilobytesUnderTheFixedLastFromEitherRange) {
  Rig rig = famicomJump();
  const auto fixed = [&rig] {
    EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 30}));
    EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  };
  rig.write(0x8008, 5);
  EXPECT_EQ(bandaiOf(rig).prgBank, 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 10}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 11}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xF5}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF4}));
  fixed();
  rig.write(0x8008, 0xF5);
  EXPECT_EQ(bandaiOf(rig).prgBank, 5) << "bits 3-0";
  rig.write(0x8008, 0x0F);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 31}));
  fixed();
  rig.write(0xFFF8, 3);
  EXPECT_EQ(bandaiOf(rig).prgBank, 3) << "$FFF8 is $8008";
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  rig.write(0x6FF8, 4);
  EXPECT_EQ(bandaiOf(rig).prgBank, 4) << "$6FF8 is $6008";
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 8}));
  rig.write(0x7008, 6);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 12}));
  fixed();

  Rig eight = dragonBall3();
  eight.write(0x6008, 9);
  EXPECT_EQ(bandaiOf(eight).prgBank, 9);
  EXPECT_EQ(eight.read(0x8000), (CpuAnswer{true, 2})) << "9 in 8 is 1";

  Rig one = small();
  EXPECT_EQ(one.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(one.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(one.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(one.read(0xE000), (CpuAnswer{true, 1}));
  one.write(0x8008, 1);
  EXPECT_EQ(one.read(0x8000), (CpuAnswer{true, 0})) << "bank 1 wraps in 1";
  EXPECT_EQ(one.read(0xE000), (CpuAnswer{true, 1}));
}

// "INES Mapper 016", Banks, CHR Bank Select and its list; "Mirroring", Memory Mirroring.
TEST(BandaiFcgBoard, TheEightChrRegistersBankOneKilobyteEachFromEitherRange) {
  Rig rig = dragonBall3();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  for (std::uint16_t i = 0; i < 8; ++i) rig.write(0x8000 + i, static_cast<std::uint8_t>(10 + i));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{10, 11, 12, 13, 14, 15, 16, 17}));
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xF5);
  for (std::uint16_t i = 0; i < 8; ++i) rig.write(0x6000 + i, static_cast<std::uint8_t>(20 + i));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{20, 21, 22, 23, 24, 25, 26, 27}));
  rig.write(0x8FF3, 9);
  EXPECT_EQ(bandaiOf(rig).chrBanks[3], 9) << "$8FF3 is $8003";
  EXPECT_EQ(rig.chr(0x0C00), 9);
  rig.write(0x6FF3, 8);
  EXPECT_EQ(bandaiOf(rig).chrBanks[3], 8) << "$6FF3 is $6003";
  rig.write(0x8000, 0xFF);
  EXPECT_EQ(rig.chr(0x0000), 0xFF) << "255 in 256";
  EXPECT_EQ(rig.chr(0x0001), 0);

  Rig jump = famicomJump();
  jump.write(0x8000, 0xFF);
  EXPECT_EQ(jump.chr(0x0000), 0x7F) << "255 in 128";
  EXPECT_EQ(jump.chr(0x03FF), 0x80);
}

// "INES Mapper 016", Nametable Arrangement Select: "0: Horizontal (A10), 1: Vertical (A11), 2:
// One-screen, page 0 (GND), 3: One-screen, page 1 (VCC)", the PPU line in parentheses;
// "Mirroring", Vertical, Horizontal, Single-Screen; "Cartridge connector", CIRAM A10 and /CE.
TEST(BandaiFcgBoard, TheArrangementRegisterSelectsFourArrangementsFromEitherRange) {
  Rig rig = dragonBall3();
  const auto expect = [&rig](const Lines& expected, Mirroring arrangement) {
    EXPECT_EQ(lines(rig), expected);
    EXPECT_EQ(boardMirroring(rig.board, rig.c), arrangement);
    expectCiramEnables(rig);
  };
  rig.write(0x8009, 0);
  EXPECT_EQ(bandaiOf(rig).nametable, 0);
  expect(kVerticalLines, Mirroring::Vertical);
  rig.write(0x8009, 1);
  expect(kHorizontalLines, Mirroring::Horizontal);
  rig.write(0x8009, 2);
  expect(kLowLines, Mirroring::SingleScreenLower);
  rig.write(0x8009, 3);
  expect(kHighLines, Mirroring::SingleScreenUpper);
  rig.write(0x8009, 0xFE);
  EXPECT_EQ(bandaiOf(rig).nametable, 2) << "bits 1-0";
  expect(kLowLines, Mirroring::SingleScreenLower);
  rig.write(0x6009, 1);
  expect(kHorizontalLines, Mirroring::Horizontal);
  rig.write(0xFFF9, 0);
  expect(kVerticalLines, Mirroring::Vertical);

  Rig vertical(markedImage(boardHeader(16, 8, 32, true), 16, 256));
  EXPECT_EQ(lines(vertical), kVerticalLines);
  vertical.write(0x8009, 1);
  EXPECT_EQ(boardMirroring(vertical.board, vertical.c), Mirroring::Horizontal)
      << "the header's bit is not consulted";
}

// "INES Mapper 016", IRQ Control: "Writing to this register acknowledges a pending IRQ", "If a
// write to this register enables counting while the counter is holding a value of zero, an IRQ
// is generated immediately"; IRQ Latch/Counter: "the counter decreases on every M2 cycle. When
// it holds a value of zero, an IRQ is generated", "directly modifies the counter itself".
TEST(BandaiFcgBoard, TheFcgRangeWritesTheCounterDirectlyAndItCountsDownEveryCycle) {
  Rig rig = dragonBall3();
  const auto counter = [&rig] { return bandaiOf(rig).irqCounter; };
  rig.write(0x600B, 3);  // P1
  EXPECT_EQ(counter(), 3);
  EXPECT_EQ(bandaiOf(rig).irqLatch, 0);
  rig.write(0x600C, 0);  // P2
  EXPECT_EQ(counter(), 3);
  rig.write(0x600A, 1);  // P3
  EXPECT_TRUE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq) << "the step ran disabled; 3 is not zero";
  cycles(rig, 1);  // P4
  EXPECT_EQ(counter(), 2);
  cycles(rig, 1);  // P5
  EXPECT_EQ(counter(), 1);
  cycles(rig, 1);  // P6
  EXPECT_EQ(counter(), 0);
  EXPECT_TRUE(bandaiOf(rig).irq);
  EXPECT_TRUE(irqAsserted(bandaiOf(rig)));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 1);  // P7
  EXPECT_EQ(counter(), 0xFFFF) << "the counter runs on";
  EXPECT_TRUE(bandaiOf(rig).irq) << "held";
  cycles(rig, 1);  // P8
  EXPECT_EQ(counter(), 0xFFFE);
  rig.write(0x600A, 1);  // P9
  EXPECT_EQ(counter(), 0xFFFD) << "the step before the access";
  EXPECT_FALSE(bandaiOf(rig).irq);
  EXPECT_TRUE(bandaiOf(rig).irqEnabled);
  cycles(rig, 1);  // P10
  EXPECT_EQ(counter(), 0xFFFC);
  rig.write(0x600A, 0);  // P11
  EXPECT_EQ(counter(), 0xFFFB);
  EXPECT_FALSE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq);
  cycles(rig, 5);  // P12-P16
  EXPECT_EQ(counter(), 0xFFFB);
  rig.write(0x600B, 0);  // P17
  EXPECT_EQ(counter(), 0xFF00);
  rig.write(0x600C, 0);  // P18
  EXPECT_EQ(counter(), 0);
  rig.write(0x600A, 1);  // P19
  EXPECT_TRUE(bandaiOf(rig).irq) << "enabled with the counter at zero";
  cycles(rig, 1);  // P20
  EXPECT_EQ(counter(), 0xFFFF);
  EXPECT_TRUE(bandaiOf(rig).irq);
  rig.write(0x600A, 0);  // P21
  EXPECT_EQ(counter(), 0xFFFE);
  EXPECT_FALSE(bandaiOf(rig).irq);
  EXPECT_FALSE(bandaiOf(rig).irqEnabled);
  rig.write(0x600C, 1);  // P22
  EXPECT_EQ(counter(), 0x01FE);
  rig.write(0x600B, 0x34);  // P23
  EXPECT_EQ(counter(), 0x0134);
  rig.write(0x600A, 1);  // P24
  EXPECT_TRUE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));  // P25
  EXPECT_EQ(counter(), 0x0133) << "a read is a presentation";
  (void)rig.ppuRead(0x0000);
  (void)rig.present(0x1000);
  EXPECT_EQ(counter(), 0x0133) << "the PPU moves nothing";
  EXPECT_EQ(bandaiOf(rig).irqLatch, 0);
  EXPECT_EQ(rig.presented, 25);

  Rig fresh = dragonBall3();
  fresh.write(0x600A, 1);
  EXPECT_TRUE(bandaiOf(fresh).irq) << "the counter is 0 at power-on";
  fresh.write(0x600A, 0);
  EXPECT_FALSE(bandaiOf(fresh).irq);
}

// "INES Mapper 016", IRQ Control: "writing to this register also copies the latch to the actual
// counter"; IRQ Latch/Counter: "a latch that will only be copied to the actual counter when
// register $800A is written to"; the submapper table: "Emulate both … in their respective CPU
// address ranges".
TEST(BandaiFcgBoard, TheLz93d50RangeWritesALatchTheControlRegisterCopies) {
  Rig rig = gundam2();
  const auto counter = [&rig] { return bandaiOf(rig).irqCounter; };
  rig.write(0x800B, 2);  // P1
  EXPECT_EQ(bandaiOf(rig).irqLatch, 2);
  EXPECT_EQ(counter(), 0);
  rig.write(0x800C, 0);  // P2
  EXPECT_EQ(bandaiOf(rig).irqLatch, 2);
  rig.write(0x800A, 1);  // P3
  EXPECT_EQ(counter(), 2);
  EXPECT_TRUE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq);
  cycles(rig, 1);  // P4
  EXPECT_EQ(counter(), 1);
  cycles(rig, 1);  // P5
  EXPECT_EQ(counter(), 0);
  EXPECT_TRUE(bandaiOf(rig).irq);
  cycles(rig, 1);  // P6
  EXPECT_EQ(counter(), 0xFFFF);
  cycles(rig, 1);  // P7
  EXPECT_EQ(counter(), 0xFFFE);
  cycles(rig, 1);  // P8
  EXPECT_EQ(counter(), 0xFFFD);
  rig.write(0x800A, 1);  // P9
  EXPECT_EQ(counter(), 2) << "the step to $FFFC, then the copy";
  EXPECT_FALSE(bandaiOf(rig).irq);
  cycles(rig, 1);  // P10
  EXPECT_EQ(counter(), 1);
  cycles(rig, 1);  // P11
  EXPECT_EQ(counter(), 0);
  EXPECT_TRUE(bandaiOf(rig).irq);
  rig.write(0x800A, 0);  // P12
  EXPECT_EQ(counter(), 2);
  EXPECT_FALSE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq);
  cycles(rig, 5);  // P13-P17
  EXPECT_EQ(counter(), 2);
  rig.write(0x800B, 0);  // P18
  EXPECT_EQ(bandaiOf(rig).irqLatch, 0);
  EXPECT_EQ(counter(), 2);
  rig.write(0x800A, 1);  // P19
  EXPECT_EQ(counter(), 0);
  EXPECT_TRUE(bandaiOf(rig).irq) << "the copy, then the enable at zero";
  cycles(rig, 1);  // P20
  EXPECT_EQ(counter(), 0xFFFF);
  EXPECT_TRUE(bandaiOf(rig).irq);
  rig.write(0x800C, 0x12);  // P21
  EXPECT_EQ(bandaiOf(rig).irqLatch, 0x1200);
  EXPECT_EQ(counter(), 0xFFFE);
  rig.write(0x800B, 0x34);  // P22
  EXPECT_EQ(bandaiOf(rig).irqLatch, 0x1234);
  EXPECT_EQ(counter(), 0xFFFD);
  rig.write(0x800A, 0);  // P23
  EXPECT_EQ(counter(), 0x1234);
  EXPECT_FALSE(bandaiOf(rig).irqEnabled);
  EXPECT_FALSE(bandaiOf(rig).irq);
  rig.write(0xFFFA, 1);  // P24
  EXPECT_TRUE(bandaiOf(rig).irqEnabled) << "$FFFA is $800A";
  EXPECT_EQ(counter(), 0x1234);
  cycles(rig, 1);  // P25
  EXPECT_EQ(counter(), 0x1233);
  rig.write(0x600B, 5);  // P26
  EXPECT_EQ(counter(), 0x1205) << "the step to $1232, then the FCG-1/2's direct low byte";
  EXPECT_EQ(bandaiOf(rig).irqLatch, 0x1234) << "one struct, both ranges";
  EXPECT_EQ(rig.presented, 26);
}

// "INES Mapper 016", the submapper table: "Responds only in the CPU $6000-$7FFF address range",
// "Responds only in the CPU $8000-$FFFF address range"; "NES 2.0 submappers", 016.
TEST(BandaiFcgBoard, SubmapperFourAnswersTheLowRangeAloneAndFiveTheHighRangeAlone) {
  Rig fcg = fcgAlone();
  EXPECT_TRUE(fcg.write(0x8008, 5)) << "the ROM's space, nothing landing";
  EXPECT_EQ(bandaiOf(fcg).prgBank, 0);
  EXPECT_EQ(fcg.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(fcg.write(0x6008, 5));
  EXPECT_EQ(bandaiOf(fcg).prgBank, 5);
  EXPECT_EQ(fcg.read(0x8000), (CpuAnswer{true, 10}));
  EXPECT_TRUE(fcg.write(0x800A, 1));
  EXPECT_FALSE(bandaiOf(fcg).irqEnabled);
  fcg.write(0x600A, 1);
  EXPECT_TRUE(bandaiOf(fcg).irqEnabled);
  EXPECT_TRUE(fcg.write(0x800D, 0xE0));
  EXPECT_FALSE(bandaiOf(fcg).eepromRead);
  EXPECT_EQ(fcg.read(0x6000), (CpuAnswer{false, 0x5A}));

  Rig lz = lz93Alone();
  EXPECT_FALSE(lz.write(0x6008, 5));
  EXPECT_EQ(bandaiOf(lz).prgBank, 0);
  EXPECT_TRUE(lz.write(0x8008, 5));
  EXPECT_EQ(bandaiOf(lz).prgBank, 5);
  EXPECT_FALSE(lz.write(0x600A, 1));
  EXPECT_FALSE(bandaiOf(lz).irqEnabled);
  EXPECT_FALSE(lz.write(0x600B, 7));
  EXPECT_EQ(bandaiOf(lz).irqCounter, 0);
  lz.write(0x800B, 7);
  EXPECT_EQ(bandaiOf(lz).irqLatch, 7);
  EXPECT_TRUE(lz.write(0x800D, 0xE0));
  EXPECT_TRUE(bandaiOf(lz).eepromRead);
  EXPECT_EQ(lz.readOpen(0x6000, 0), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(lz.readOpen(0x7FFF, 0), (CpuAnswer{true, 0x10}));

  Rig both = dragonBall3();
  both.write(0x6008, 5);
  EXPECT_EQ(bandaiOf(both).prgBank, 5);
  both.write(0x8008, 6);
  EXPECT_EQ(bandaiOf(both).prgBank, 6);
  EXPECT_EQ(both.readOpen(0x6000, 0), (CpuAnswer{false, 0})) << "no EEPROM";
}

// "INES Mapper 016", Read Serial EEPROM: bit 4 "Data out from I²C EEPROM", the rest "Open bus",
// "Submapper 5 only"; EEPROM Control: "Direction bit (1=Enable Read)", "only has an effect if a
// 24C02 EEPROM is present"; 24C02C data sheet, 2.1.
TEST(BandaiFcgBoard, TheEepromReadBitAnswersTheDataLineWhileTheDirectionBitIsSet) {
  Rig rig = gundam2();
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{false, 0})) << "the direction bit clear";
  rig.write(0x800D, 0xE0);
  EXPECT_TRUE(bandaiOf(rig).eepromClock);
  EXPECT_TRUE(bandaiOf(rig).eepromData);
  EXPECT_TRUE(bandaiOf(rig).eepromRead);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10})) << "the pull-up's 1";
  EXPECT_EQ(rig.readOpen(0x7FFF, 0xEF), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.readOpen(0x6000, 0xFF), (CpuAnswer{true, 0xFF}));
  rig.write(0x800D, 0xA0);
  EXPECT_FALSE(bandaiOf(rig).eepromData);
  EXPECT_TRUE(bandaiOf(rig).eepromRead);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10}))
      << "the direction bit releases the line whatever bit 6 holds";
  rig.write(0x800D, 0x60);
  EXPECT_FALSE(bandaiOf(rig).eepromRead);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{false, 0}));
  rig.write(0x800D, 0x80);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10}));
  rig.write(0x800D, 0x1F);
  EXPECT_FALSE(bandaiOf(rig).eepromClock) << "bits 4-0 dropped";
  EXPECT_FALSE(bandaiOf(rig).eepromData);
  EXPECT_FALSE(bandaiOf(rig).eepromRead);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{false, 0}));
  EXPECT_EQ(rig.readOpen(0x5FFF, 0), (CpuAnswer{false, 0}));
  EXPECT_TRUE(rig.write(0x600D, 0xE0));
  EXPECT_FALSE(bandaiOf(rig).eepromRead) << "no EEPROM control in the FCG-1/2's range";
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{false, 0}));

  Rig none = dragonBall3();
  none.write(0x800D, 0xE0);
  EXPECT_TRUE(bandaiOf(none).eepromRead);
  EXPECT_EQ(none.readOpen(0x6000, 0), (CpuAnswer{false, 0}));

  Rig fcg = fcgAlone();
  fcg.write(0x800D, 0xE0);
  EXPECT_EQ(fcg.readOpen(0x6000, 0), (CpuAnswer{false, 0x00}));
}

// 24C02C data sheet, 4.2, 4.4, 4.5, Figure 4-2, 5.0, 6.1, 6.2, 6.3; "INES Mapper 016", EEPROM
// Control.
TEST(BandaiFcgBoard, TheEepromTakesByteAndPageWritesAndAcknowledgesEachByte) {
  Rig rig = gundam2();
  i2cStart(rig);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Control);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0) << "acknowledged";
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::WordAddress);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(i2cSendByte(rig, 0x12), 0);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  EXPECT_EQ(eepromOf(rig).address, 0x12);
  EXPECT_EQ(i2cSendByte(rig, 0x5A), 0);
  EXPECT_EQ(rig.prgRam[0x12], 0x5A);
  EXPECT_EQ(eepromOf(rig).address, 0x13);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataIn);
  EXPECT_EQ(i2cSendByte(rig, 0xA5), 0);
  EXPECT_EQ(rig.prgRam[0x13], 0xA5);
  EXPECT_EQ(eepromOf(rig).address, 0x14);
  i2cStop(rig);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(rig.prgRam[0x14], 0);

  // The page wrap: bits 3-0 one more, bits 7-4 standing.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x1F), 0);
  EXPECT_EQ(eepromOf(rig).address, 0x1F);
  EXPECT_EQ(i2cSendByte(rig, 0x11), 0);
  EXPECT_EQ(rig.prgRam[0x1F], 0x11);
  EXPECT_EQ(eepromOf(rig).address, 0x10);
  EXPECT_EQ(i2cSendByte(rig, 0x22), 0);
  EXPECT_EQ(rig.prgRam[0x10], 0x22);
  EXPECT_EQ(eepromOf(rig).address, 0x11);
  i2cStop(rig);

  // A wrong code: no acknowledge, and nothing after it lands.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0x50), 1);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  EXPECT_EQ(i2cSendByte(rig, 0x12), 1);
  EXPECT_EQ(rig.prgRam[0x12], 0x5A);
  i2cStop(rig);

  // The chip-select bits are not compared.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA2), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x12), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x77), 0);
  EXPECT_EQ(rig.prgRam[0x12], 0x77);
  i2cStop(rig);

  // The upper half is writable, WP tied low.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x80), 0);
  EXPECT_EQ(i2cSendByte(rig, 0xEE), 0);
  EXPECT_EQ(rig.prgRam[0x80], 0xEE);
  i2cStop(rig);

  // The acknowledge on the line: the device holds it low through the ninth clock's high period.
  i2cStart(rig);
  for (int i = 7; i >= 0; --i) i2cSendBit(rig, (0xA0 >> i) & 1);
  EXPECT_FALSE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).bit, 9);
  control(rig, 0x40);
  control(rig, 0x60);
  control(rig, 0xE0);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x00}));
  control(rig, 0x40);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::WordAddress);
}

// 24C02C data sheet, 8.1: "the address of the last word accessed, internally incremented by
// one"; 8.2: "the internal address counter will point to the address location following the
// one that was just read"; 8.3: "roll over from address FF to address 00"; 4.5: "the slave must
// leave the data line high".
TEST(BandaiFcgBoard, TheEepromAnswersCurrentAddressRandomAndSequentialReads) {
  Rig rig = gundam2();
  rig.prgRam[0x12] = 0x5A;
  rig.prgRam[0x13] = 0xA5;
  rig.prgRam[0xFF] = 0x77;
  rig.prgRam[0x00] = 0x88;
  rig.prgRam[0x01] = 0x99;

  // The random read.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x12), 0);
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA1), 0);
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

  // The current-address read: the pointer one past the byte last read.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA1), 0);
  EXPECT_EQ(i2cReadByte(rig), 0xA5);
  EXPECT_EQ(eepromOf(rig).address, 0x14);
  i2cAcknowledge(rig, 1);
  i2cStop(rig);

  // The sequential read with the rollover.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0);
  EXPECT_EQ(i2cSendByte(rig, 0xFF), 0);
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA1), 0);
  EXPECT_EQ(i2cReadByte(rig), 0x77);
  EXPECT_EQ(eepromOf(rig).address, 0);
  i2cAcknowledge(rig, 0);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::DataOut);
  EXPECT_EQ(eepromOf(rig).shift, 0x88);
  EXPECT_TRUE(eepromOf(rig).output) << "its bit 7";
  EXPECT_EQ(eepromOf(rig).bit, 1);
  EXPECT_EQ(i2cReadByte(rig), 0x88);
  EXPECT_EQ(eepromOf(rig).address, 1);
  i2cAcknowledge(rig, 0);
  EXPECT_EQ(i2cReadByte(rig), 0x99);
  i2cAcknowledge(rig, 1);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  i2cStop(rig);

  // After a write the pointer is one past the byte written.
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x20), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x11), 0);
  EXPECT_EQ(rig.prgRam[0x20], 0x11);
  EXPECT_EQ(eepromOf(rig).address, 0x21);
  i2cStop(rig);
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA1), 0);
  EXPECT_EQ(i2cReadByte(rig), 0) << "the byte at $21";
  i2cAcknowledge(rig, 1);
  EXPECT_EQ(i2cReadByte(rig), 0xFF) << "after the no-acknowledge the device leaves the line high";
  i2cStop(rig);
}

// 24C02C data sheet, 2.1, 4.0, 4.1, 4.2, 4.3, 4.5, 8.2.
TEST(BandaiFcgBoard, ADataLineChangeWithTheClockHighIsAStartOrAStop) {
  Rig rig = gundam2();
  // (a) A start in any stage.
  i2cStart(rig);
  i2cSendBit(rig, 1);
  i2cSendBit(rig, 0);
  i2cSendBit(rig, 1);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Control);
  EXPECT_EQ(eepromOf(rig).bit, 3);
  EXPECT_EQ(eepromOf(rig).shift, 5);
  i2cStart(rig);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Control);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_EQ(eepromOf(rig).shift, 0);

  // (b) A stop drops the byte in flight.
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0);
  EXPECT_EQ(i2cSendByte(rig, 0x12), 0);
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

  // (c) Both lines in one write: the data line's change first, read against the clock as it
  // stood, then the clock's edge.
  control(rig, 0x00);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Control) << "the data line fell with the clock high";
  EXPECT_FALSE(eepromOf(rig).scl);
  EXPECT_FALSE(eepromOf(rig).sda);
  control(rig, 0x60);
  EXPECT_EQ(eepromOf(rig).bit, 1) << "the line rose with the clock low, then the clock rose";
  EXPECT_EQ(eepromOf(rig).shift, 1);
  control(rig, 0x40);
  control(rig, 0x20);
  EXPECT_EQ(eepromOf(rig).bit, 2);
  EXPECT_EQ(eepromOf(rig).shift, 2);
  control(rig, 0x00);

  // (d) The device holding the line low: the master's release raises nothing, so no stop.
  i2cStart(rig);
  for (int i = 7; i >= 0; --i) i2cSendBit(rig, (0xA0 >> i) & 1);
  EXPECT_FALSE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).bit, 9);
  control(rig, 0x40);
  control(rig, 0x60);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Control);
  EXPECT_EQ(eepromOf(rig).bit, 9);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{false, 0}));
  control(rig, 0xE0);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x00}));
  control(rig, 0x40);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::WordAddress);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  control(rig, 0xE0);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10}));

  // (e) Idle ignores the clock.
  i2cStop(rig);
  for (int i = 0; i < 8; ++i) {
    control(rig, 0x00);
    control(rig, 0x20);
  }
  control(rig, 0x00);
  EXPECT_EQ(eepromOf(rig).stage, I2cStage::Idle);
  EXPECT_EQ(eepromOf(rig).bit, 0);
  EXPECT_EQ(eepromOf(rig).shift, 0);
  i2cStart(rig);
  EXPECT_EQ(i2cSendByte(rig, 0xA0), 0);

  // (f) The device leaves the line to the master through the eighth bit's high period and pulls
  // it low for the acknowledge only once the clock has fallen (4.4, 4.5, Figure 4-2).
  i2cStop(rig);
  i2cStart(rig);
  for (int i = 7; i >= 1; --i) i2cSendBit(rig, (0xA1 >> i) & 1);
  control(rig, 0x40);
  control(rig, 0xE0);
  EXPECT_EQ(eepromOf(rig).bit, 8);
  EXPECT_TRUE(eepromOf(rig).output);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x10})) << "the master's 1 on the line";
  control(rig, 0xC0);
  EXPECT_FALSE(eepromOf(rig).output);
  EXPECT_EQ(eepromOf(rig).bit, 9);
  EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 0x00}));
}

// "INES Mapper 016", Registers.
TEST(BandaiFcgBoard, TheBoardIsAValue) {
  EXPECT_EQ(BandaiFcg{}, BandaiFcg{});
  EXPECT_NE((BandaiFcg{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), BandaiFcg{});
  EXPECT_NE(BandaiFcg{.prgBank = 1}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.nametable = 1}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.irqEnabled = true}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.irqCounter = 1}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.irqLatch = 1}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.irq = true}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eepromClock = true}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eepromData = true}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eepromRead = true}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eeprom = {.stage = I2cStage::Control}}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eeprom = {.bit = 1}}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eeprom = {.shift = 1}}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eeprom = {.address = 1}}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eeprom = {.output = false}}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eeprom = {.scl = true}}, BandaiFcg{});
  EXPECT_NE(BandaiFcg{.eeprom = {.sda = true}}, BandaiFcg{});
  EXPECT_TRUE(irqAsserted(BandaiFcg{.irq = true}));
  EXPECT_FALSE(irqAsserted(BandaiFcg{}));
  EXPECT_EQ(audioLevel(BandaiFcg{}), 0);

  Rig rig = gundam2();
  rig.write(0x8008, 5);
  rig.write(0x8009, 3);
  rig.write(0x8003, 9);
  rig.write(0x800B, 0x34);
  rig.write(0x800C, 0x12);
  rig.write(0x800A, 1);
  i2cStart(rig);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  const BandaiFcg& held = bandaiOf(copy);
  EXPECT_EQ(held.prgBank, 5);
  EXPECT_EQ(held.nametable, 3);
  EXPECT_EQ(held.chrBanks[3], 9);
  EXPECT_EQ(held.irqLatch, 0x1234);
  EXPECT_EQ(held.irqCounter, 0x1231) << "three presentations since the enabling write";
  EXPECT_TRUE(held.irqEnabled);
  EXPECT_EQ(held.eeprom.stage, I2cStage::Control);
}

// ---- BandaiFcgMachine ----

// "INES Mapper 016", IRQ Control, IRQ Latch/Counter; "CPU interrupts", Detailed interrupt
// behavior; "APU Frame Counter", bit 6.
TEST(BandaiFcgMachine, TheInterruptReachesTheCpuThroughTheLz93d50sLatch) {
  ASSERT_EQ(kLatchIrqProgram.size(), 24u);
  ASSERT_EQ(kLatchIrqHandler.size(), 8u);
  Nes m(NesConfig{.rom = latchIrqImage()});
  const auto board = [&m]() -> const BandaiFcg& { return bandaiOf(m.state().board); };
  stepCycles(m, 31);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_EQ(board().irqCounter, 16);
  EXPECT_EQ(board().irqLatch, 16);
  EXPECT_FALSE(board().irq);
  // The counter steps before each cycle's access with the enable as it stood: 32 → 15, …, 47 →
  // 0, the output high from 47's end. The jump spanning 46-48 polls before its last cycle and
  // sees the line as at the end of 47, high; the interrupt sequence runs 49-55, the handler's
  // first fetch on 56, INC's write on 60, the acknowledging store's write on 66 (the counter 16
  // again from the latch), RTI 67-72, the jumps from 73; the counter 0 on 82, the jump spanning
  // 82-84 taking it: a period of 36 cycles, INC's writes on 60 + 36k and the acknowledges on
  // 66 + 36k.
  stepCycles(m, 46 - 31);
  EXPECT_EQ(board().irqCounter, 1);
  EXPECT_FALSE(board().irq);
  stepCycles(m, 1);  // 47
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  EXPECT_TRUE(boardIrqAsserted(m.state().board));
  stepCycles(m, 1);  // 48
  EXPECT_EQ(m.state().cpu.pc, 0xE015) << "the jump's last cycle";
  stepCycles(m, 55 - 48);
  EXPECT_EQ(m.state().ram[5], 0);
  EXPECT_EQ(m.state().cpu.pc, 0xE100);
  stepCycles(m, 59 - 55);
  EXPECT_EQ(m.state().ram[5], 0);
  stepCycles(m, 1);  // 60
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 65 - 60);
  EXPECT_TRUE(board().irq);
  EXPECT_EQ(board().irqCounter, 0xFFEE) << "the counter runs on";
  stepCycles(m, 1);  // 66
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 16);
  stepCycles(m, 81 - 66);
  EXPECT_EQ(board().irqCounter, 1);
  EXPECT_FALSE(board().irq);
  stepCycles(m, 1);  // 82
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  stepCycles(m, 95 - 82);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 1);  // 96
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 102 - 96);
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 16);
  (void)m.run((2000 - 102) * 12);
  EXPECT_EQ(m.state().ram[5], 54) << "INC's writes at 60 + 36k through 1 968";
  EXPECT_TRUE(board().irq) << "the acknowledge of 1 974 set 16, the counter 0 on 1 990";
  EXPECT_EQ(board().irqCounter, 0xFFF6) << "ten steps past zero";
}

// "INES Mapper 016", IRQ Latch/Counter: "On the FCG-1/2 (Submapper 4), writing to these two
// registers directly modifies the counter itself"; "CPU interrupts", Detailed interrupt behavior.
TEST(BandaiFcgMachine, TheInterruptReachesTheCpuThroughTheFcgsCounter) {
  ASSERT_EQ(kDirectIrqProgram.size(), 24u);
  Nes m(NesConfig{.rom = directIrqImage()});
  const auto board = [&m]() -> const BandaiFcg& { return bandaiOf(m.state().board); };
  stepCycles(m, 31);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_EQ(board().irqCounter, 16);
  EXPECT_EQ(board().irqLatch, 0) << "untouched";
  stepCycles(m, 47 - 31);
  EXPECT_EQ(board().irqCounter, 0);
  EXPECT_TRUE(board().irq);
  stepCycles(m, 63 - 47);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 69 - 63);
  EXPECT_FALSE(board().irq);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_EQ(board().irqCounter, 0xFFEA) << "the counter not reloaded";
  (void)m.run((2000 - 69) * 12);
  EXPECT_EQ(m.state().ram[5], 1);
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 0xF85F) << "65 514 less 1 931";
  (void)m.run((66000 - 2000) * 12);
  EXPECT_EQ(m.state().ram[5], 2);
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 0xFE5F) << "417 steps past zero";
}

// 24C02C data sheet, 6.1, 8.2, 4.2, 4.3, 4.5; "INES Mapper 016", EEPROM Control, Read Serial
// EEPROM; "Open bus behavior", CPU open bus.
TEST(BandaiFcgMachine, AByteWrittenThroughTheControlRegisterIsTheSaveAndReadsBack) {
  ASSERT_EQ(kEepromProgram.size(), 194u);
  Nes m(NesConfig{.rom = eepromImage(boardHeader(16, 16, 32, false, true))});
  Keeper keeper;
  m.setSaveObserver(&keeper);
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().prgRam.size(), 256u);
  EXPECT_EQ(m.state().prgRam[0x12], 0x5A);
  EXPECT_EQ(m.state().prgRam[0x13], 0);
  EXPECT_EQ(m.state().ram[0x10], 0x5A) << "the byte read back";
  EXPECT_EQ(m.state().ram[0x01] & 0x10, 0) << "the last acknowledge read low";
  const BandaiFcg& board = bandaiOf(m.state().board);
  EXPECT_EQ(board.eeprom.stage, I2cStage::Idle);
  EXPECT_EQ(board.eeprom.address, 0x13);
  EXPECT_EQ(board.eeprom.bit, 0);
  EXPECT_TRUE(board.eeprom.output);
  EXPECT_TRUE(board.eepromClock);
  EXPECT_TRUE(board.eepromData);
  EXPECT_FALSE(board.eepromRead) << "the stop's $60";
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 256u);
  EXPECT_EQ(keeper.last[0x12], 0x5A);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 1);

  Nes r(NesConfig{.rom = eepromImage(boardHeader(16, 16, 32)), .prgRamBytes = 256,
                  .battery = true});
  (void)r.run(kFrame);
  EXPECT_EQ(r.saveDataSize(), 256u);
  EXPECT_EQ(r.state().prgRam[0x12], 0x5A);
  EXPECT_EQ(r.state().ram[0x10], 0x5A);

  Nes n(NesConfig{.rom = eepromImage(boardHeader(16, 16, 32))});
  EXPECT_EQ(n.saveDataSize(), 0u);
  EXPECT_EQ(n.state().prgRam.size(), 0u);
  (void)n.run(kFrame);
  EXPECT_EQ(n.state().ram[0x10], 0) << "every read of $6000 is open bus, $60";
  EXPECT_GE(n.state().cpu.pc, 0xE035) << "the program runs through: it polls nothing";
  EXPECT_LE(n.state().cpu.pc, 0xE037);
}

// "INES Mapper 016", the lead; the save observer, nes.h.
TEST(BandaiFcgMachine, TheEepromBytesAreTheSaveWhenTheCartridgeHasABattery) {
  Nes m(NesConfig{.rom = idleImage(boardHeader(16, 16, 32, false, true))});
  EXPECT_EQ(m.saveDataSize(), 256u);
  EXPECT_EQ(m.state().prgRam.size(), 256u);
  Nes n(NesConfig{.rom = idleImage(boardHeader(16, 16, 32))});
  EXPECT_EQ(n.saveDataSize(), 0u);
  EXPECT_EQ(n.state().prgRam.size(), 0u);
  Nes c(NesConfig{.rom = idleImage(boardHeader(16, 16, 32)), .prgRamBytes = 256,
                  .battery = true});
  EXPECT_EQ(c.saveDataSize(), 256u);
  EXPECT_EQ(c.state().prgRam.size(), 256u);
  Nes d(NesConfig{.rom = idleImage(boardHeader(16, 16, 32)), .battery = true});
  EXPECT_EQ(d.saveDataSize(), 0u) << "the header's bit is read";
  EXPECT_EQ(d.state().prgRam.size(), 0u);
  Nes e(NesConfig{.rom = idleImage(boardHeader(16, 16, 32, false, true)), .battery = false});
  EXPECT_EQ(e.saveDataSize(), 0u) << "the chip stays, nothing kept";
  EXPECT_EQ(e.state().prgRam.size(), 256u);
  Nes f(NesConfig{.rom = idleImage(boardHeader(16, 8, 32, false, true)), .submapper = 4});
  EXPECT_EQ(f.saveDataSize(), 0u);
  EXPECT_EQ(f.state().prgRam.size(), 0u);

  Keeper keeper;
  m.setSaveObserver(&keeper);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 0) << "the idle loop writes nothing";
  NesState changed = m.state();
  changed.prgRam[5] = 1;
  m.restore(changed);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 256u);
  EXPECT_EQ(keeper.last[5], 1);
  m.restore(changed);
  EXPECT_EQ(keeper.reports, 1);
}

// "Cartridge connector", the pin list.
TEST(BandaiFcgMachine, ASnapshotCarriesTheBoardAResetLeavesItAndAnotherBoardsIsRefused) {
  Nes a(NesConfig{.rom = latchIrqImage()});
  (void)a.run(320 * 12);
  EXPECT_EQ(a.state().ram[5], 8) << "INC's writes at 60 + 36k through 312";
  EXPECT_FALSE(bandaiOf(a.state().board).irq) << "the acknowledge of 318";
  EXPECT_EQ(bandaiOf(a.state().board).irqCounter, 14) << "16 at 318, two steps since";
  Nes a2(NesConfig{.rom = latchIrqImage()});
  a2.restore(a.state());
  EXPECT_EQ(a2.state(), a.state());
  EXPECT_EQ(bandaiOf(a2.state().board), bandaiOf(a.state().board));
  stepCycles(a, 7);
  stepCycles(a2, 7);
  EXPECT_EQ(a2.state(), a.state());
  const BandaiFcg running = bandaiOf(a.state().board);
  a.reset();
  EXPECT_EQ(bandaiOf(a.state().board), running) << "no reset line reaches the board";
  EXPECT_EQ(boardIrqAsserted(a.state().board), running.irq);

  Nes b(NesConfig{.rom = latchIrqImage()});
  (void)b.run(kFrame);
  (void)b.run(kFrame);
  (void)b.run(kFrame);
  Nes b2(NesConfig{.rom = latchIrqImage()});
  stepCycles(b2, 1000);
  (void)b2.run(3 * kFrame - 12000);
  EXPECT_EQ(b2.state(), b.state());

  Nes g(NesConfig{.rom = idleImage(boardHeader(16, 8, 32))});
  (void)g.run(kFrame);
  EXPECT_EQ(bandaiOf(g.state().board), BandaiFcg{}) << "the idle loop writes nothing";
  Nes g2(NesConfig{.rom = idleImage(boardHeader(16, 8, 32))});
  g2.restore(g.state());
  EXPECT_EQ(g2.state(), g.state());

  Nes s(NesConfig{.rom = programImage(boardNes2Header(18, 8, 16, 0), 16, kIdleProgram)});
  const std::string board = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(g, s.state()), board);
  EXPECT_EQ(restoreRefusal(s, g.state()), board);
  EXPECT_EQ(restoreRefusal(a, g.state()),
            "a snapshot of another cartridge: its PRG RAM is 0 bytes and this machine's is 256");
  EXPECT_EQ(restoreRefusal(g, a.state()),
            "a snapshot of another cartridge: its PRG RAM is 256 bytes and this machine's is 0");
}

}  // namespace
