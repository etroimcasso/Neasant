#include "neasant/mappers/tc0690.h"
#include "neasant/mappers/x1_005.h"
#include "neasant/mappers/x1_017.h"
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

// Taito's X1-005 and X1-017 on the pins and on the machine: the X1-005's eleven registers at
// $7EF0-$7EFF and their mirror at $7E70-$7E7F, its 128 bytes of RAM under the $A3 enable and as
// the save; the X1-017's registers, its three RAM regions under their own enable values, its CHR
// halves swapped by the mode register, its PRG selects in iNES mapper 82's bit order, its counter
// and interrupt, and the pull-downs that read the console's open bus as 0 on the machine. Each
// case names the NESdev wiki page and section it is read from: "Taito X1-005", "Taito X1-017",
// "NES 2.0 submappers", "Mirroring", "Cartridge connector", "Open bus behavior", "APU",
// "Controller reading", "iNES", "NES 2.0", "CPU interrupts" and "APU Frame Counter".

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
using neasant::SaveObserver;
using neasant::Tc0690;
using neasant::X1005;
using neasant::X1017;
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

// The not-built list's run across the two chips' numbers.
constexpr std::string_view kListSeam =
    "78 (Holy Diver, Cosmo Carrier), 80 (X1-005), 82 (X1-017), 85 (VRC7)";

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
// bank's offset 0, the reset vector there, NMI at `nmi` and IRQ at `irq`, and the two blobs at
// the last bank's offsets $100 and $200.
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

const X1005& x1005Of(const Board& board) {
  return std::get<X1005>(board);
}
const X1017& x1017Of(const Board& board) {
  return std::get<X1017>(board);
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
const X1017& x1017Of(const Rig& rig) {
  return x1017Of(rig.board);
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

// The eight pattern windows' first bytes, $0000 to $1C00.
std::array<std::uint8_t, 8> windows(Rig& rig) {
  std::array<std::uint8_t, 8> bytes{};
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = rig.chr(static_cast<std::uint16_t>(i * 0x400));
  }
  return bytes;
}

using Windows = std::array<std::uint8_t, 8>;

// The CIRAM enable outside the nametables: on for $3000, off for the pattern tables.
void expectCiramEnables(Rig& rig) {
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
}

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A save observer counting its reports and keeping the last save.
struct Keeper final : SaveObserver {
  int reports = 0;
  Bytes last;
  void changed(std::span<const std::uint8_t> save) override {
    ++reports;
    last.assign(save.begin(), save.end());
  }
};

// A board built for `header` under `overrides` holds the chip at power-on.
void expectX1005Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<X1005>(board));
  EXPECT_EQ(std::get<X1005>(board), X1005{});
}
void expectX1017Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<X1017>(board));
  EXPECT_EQ(std::get<X1017>(board), X1017{});
}

// Kyonsees 2's shape: 128 KB of PRG as 16 marked 8 KB banks, 128 KB of CHR as 128 marked 1 KB
// banks, horizontal, the chip's 128 bytes.
Rig kyonsees() {
  return Rig(markedImage(boardHeader(80, 8, 16), 16, 128));
}
// Minelvaton Saga's: vertical, the battery bit.
Rig minelvaton() {
  return Rig(markedImage(boardHeader(80, 8, 16, true, true), 16, 128));
}
// Fudou Myouou Den's: 256 KB of PRG.
Rig fudou() {
  return Rig(markedImage(boardHeader(80, 16, 16), 32, 128));
}
// The smallest shape: 16 KB of PRG, 8 KB of CHR.
Rig smallX1005() {
  return Rig(markedImage(boardHeader(80, 1, 1), 2, 8));
}
// Koushien's: 128 KB of PRG, 256 KB of CHR as 256 1 KB banks, horizontal, the battery bit, the
// chip's 5 120 bytes.
Rig koushien() {
  return Rig(markedImage(boardHeader(82, 8, 32, false, true), 16, 256));
}
// SD Keiji Blader's: 128 KB of CHR.
Rig blader() {
  return Rig(markedImage(boardHeader(82, 8, 16, false, true), 16, 128));
}
// Heisei Gannen Ban's: vertical, no battery bit.
Rig heisei() {
  return Rig(markedImage(boardHeader(82, 8, 32, true), 16, 256));
}
Rig smallX1017() {
  return Rig(markedImage(boardHeader(82, 1, 1), 2, 8));
}

// $A3 to $7EF8, the RAM enabled; $5A to $7F00; $C3 to $7FFF, byte $7F; the byte at $7F80, byte
// 0's mirror, to $10; 3 to $7EFA, bank 3 at $8000; the byte at $8000 to $11; 5 to $7EFB, the
// mirror, bank 5; the byte at $8000 to $12; 1 to $7EF6, vertical; 0 to $7EF8, the RAM disabled;
// the byte at $7F00 to $13, the bus's last byte; a jump to itself at $E037.
const Bytes kRamProgram80{
    0xA9, 0xA3, 0x8D, 0xF8, 0x7E,  // LDA #$A3; STA $7EF8
    0xA9, 0x5A, 0x8D, 0x00, 0x7F,  // LDA #$5A; STA $7F00
    0xA9, 0xC3, 0x8D, 0xFF, 0x7F,  // LDA #$C3; STA $7FFF
    0xAD, 0x80, 0x7F, 0x85, 0x10,  // LDA $7F80; STA $10
    0xA9, 0x03, 0x8D, 0xFA, 0x7E,  // LDA #3; STA $7EFA
    0xAD, 0x00, 0x80, 0x85, 0x11,  // LDA $8000; STA $11
    0xA9, 0x05, 0x8D, 0xFB, 0x7E,  // LDA #5; STA $7EFB
    0xAD, 0x00, 0x80, 0x85, 0x12,  // LDA $8000; STA $12
    0xA9, 0x01, 0x8D, 0xF6, 0x7E,  // LDA #1; STA $7EF6
    0xA9, 0x00, 0x8D, 0xF8, 0x7E,  // LDA #0; STA $7EF8
    0xAD, 0x00, 0x7F, 0x85, 0x13,  // LDA $7F00; STA $13
    0x4C, 0x37, 0xE0,              // JMP $E037
};

// The frame interrupt inhibited; the byte at $5000, nothing's, to $10; the byte at $6000 to $11;
// the byte at $4016 to $12, no pad in the port; the byte at $7EF0, a write-only register, to
// $13; $FF to $2005, the PPU's I/O latch loaded; LDA $3FFF,Y with Y $16, whose read at the
// uncarried $3F15, the write-only $2005's mirror, puts the latch's $FF on the bus before the
// read of $4015, to $14; a jump to itself at $E025.
const Bytes kBusProgram{
    0xA9, 0x40, 0x8D, 0x17, 0x40,  // LDA #$40; STA $4017
    0xAD, 0x00, 0x50, 0x85, 0x10,  // LDA $5000; STA $10
    0xAD, 0x00, 0x60, 0x85, 0x11,  // LDA $6000; STA $11
    0xAD, 0x16, 0x40, 0x85, 0x12,  // LDA $4016; STA $12
    0xAD, 0xF0, 0x7E, 0x85, 0x13,  // LDA $7EF0; STA $13
    0xA9, 0xFF, 0x8D, 0x05, 0x20,  // LDA #$FF; STA $2005
    0xA0, 0x16,                    // LDY #$16
    0xB9, 0xFF, 0x3F, 0x85, 0x14,  // LDA $3FFF,Y; STA $14
    0x4C, 0x25, 0xE0,              // JMP $E025
};

// The frame interrupt inhibited; 1 to $7EFD, the latch; 2 to $7EFE, counting off and the output
// allowed, the counter loaded with 48; 3 to $7EFE, counting on; CLI; a jump to itself at $E015.
const Bytes kIrqProgram82{
    0xA9, 0x40, 0x8D, 0x17, 0x40,  // LDA #$40; STA $4017
    0xA9, 0x01, 0x8D, 0xFD, 0x7E,  // LDA #1; STA $7EFD
    0xA9, 0x02, 0x8D, 0xFE, 0x7E,  // LDA #2; STA $7EFE
    0xA9, 0x03, 0x8D, 0xFE, 0x7E,  // LDA #3; STA $7EFE
    0x58,                          // CLI
    0x4C, 0x15, 0xE0,              // JMP $E015
};
// At $E100: INC $10; a store to $7EFF, the acknowledge; 2 to $7EFE, counting off; a jump to
// itself at $E10A.
const Bytes kIrqHandler82{
    0xE6, 0x10,                    // INC $10
    0x8D, 0xFF, 0x7E,              // STA $7EFF
    0xA9, 0x02, 0x8D, 0xFE, 0x7E,  // LDA #2; STA $7EFE
    0x4C, 0x0A, 0xE1,              // JMP $E10A
};
// The interrupt program with its second control write 1: counting on, the output not allowed.
Bytes silentProgram() {
  Bytes program = kIrqProgram82;
  program[16] = 0x01;
  return program;
}

// $CA to $7EF7 and $69 to $7EF8, regions 0 and 1 opened; $5A to $6000; $3C to $6FFF; $C3 to
// $7000, region 2 closed, landing nowhere; the bytes at $6000, $6FFF and $7000 to $10, $11 and
// $12; $84 to $7EF9, region 2 opened; $C3 to $73FF; the byte at $73FF to $13; 0 to $7EF7, region
// 0 closed; the byte at $6000 to $14; a jump to itself at $E041.
const Bytes kRegionsProgram82{
    0xA9, 0xCA, 0x8D, 0xF7, 0x7E,  // LDA #$CA; STA $7EF7
    0xA9, 0x69, 0x8D, 0xF8, 0x7E,  // LDA #$69; STA $7EF8
    0xA9, 0x5A, 0x8D, 0x00, 0x60,  // LDA #$5A; STA $6000
    0xA9, 0x3C, 0x8D, 0xFF, 0x6F,  // LDA #$3C; STA $6FFF
    0xA9, 0xC3, 0x8D, 0x00, 0x70,  // LDA #$C3; STA $7000
    0xAD, 0x00, 0x60, 0x85, 0x10,  // LDA $6000; STA $10
    0xAD, 0xFF, 0x6F, 0x85, 0x11,  // LDA $6FFF; STA $11
    0xAD, 0x00, 0x70, 0x85, 0x12,  // LDA $7000; STA $12
    0xA9, 0x84, 0x8D, 0xF9, 0x7E,  // LDA #$84; STA $7EF9
    0xA9, 0xC3, 0x8D, 0xFF, 0x73,  // LDA #$C3; STA $73FF
    0xAD, 0xFF, 0x73, 0x85, 0x13,  // LDA $73FF; STA $13
    0xA9, 0x00, 0x8D, 0xF7, 0x7E,  // LDA #0; STA $7EF7
    0xAD, 0x00, 0x60, 0x85, 0x14,  // LDA $6000; STA $14
    0x4C, 0x41, 0xE0,              // JMP $E041
};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes x1005RamImage() {
  return programImage(boardHeader(80, 8, 16, true, true), 16, kRamProgram80);
}
Bytes x1005BusImage() {
  return programImage(boardHeader(80, 8, 16), 16, kBusProgram);
}
Bytes x1017BusImage() {
  return programImage(boardHeader(82, 8, 32, false, true), 16, kBusProgram);
}
Bytes x1017IrqImage() {
  return programImage(boardHeader(82, 8, 32, false, true), 16, kIrqProgram82, 0xE000, 0xE100,
                      kIrqHandler82);
}
Bytes x1017SilentImage() {
  return programImage(boardHeader(82, 8, 32, false, true), 16, silentProgram(), 0xE000, 0xE100,
                      kIrqHandler82);
}
Bytes x1017RegionsImage() {
  return programImage(boardHeader(82, 8, 32, false, true), 16, kRegionsProgram82);
}
Bytes x1017NoBatteryImage() {
  return programImage(boardHeader(82, 8, 32, true), 16, kRegionsProgram82);
}
Bytes x1005IdleImage() {
  return programImage(boardHeader(80, 8, 16), 16, kIdleProgram);
}
Bytes tc0190IdleImage() {
  return programImage(boardHeader(33, 8, 32), 16, kIdleProgram);
}
Bytes namco163IdleImage() {
  return programImage(boardHeader(19, 8, 16), 16, kIdleProgram);
}

// The bytes of zero page $10 on in turn.
std::vector<std::uint8_t> zeroPage(const Nes& machine, std::size_t count) {
  const auto& ram = machine.state().ram;
  return {ram.begin() + 0x10, ram.begin() + 0x10 + static_cast<std::ptrdiff_t>(count)};
}

// ---- The X1-005 ----

// "Taito X1-005", the infobox, the lead, Memory map; "NES 2.0 submappers"; "iNES", Flags 6;
// "NES 2.0", byte 8.
TEST(X1005Board, BoardForRefusals) {
  EXPECT_EQ(refusal(boardHeader(80, 0, 16)),
            "X1-005 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
            "header declares 0 bytes");
  EXPECT_EQ(refusal(boardHeader(80, 3, 16)),
            "X1-005 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
            "header declares 49152 bytes");
  EXPECT_EQ(refusal(boardHeader(80, 64, 16)),
            "X1-005 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
            "header declares 1048576 bytes");
  const std::string chr = "X1-005 carries 8 to 256 KB of CHR ROM in 2 KB and 1 KB banks and no "
                          "CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(80, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(80, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(80, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string ram =
      "X1-005 carries 128 bytes of RAM inside the chip and no other PRG RAM; the cartridge "
      "carries ";
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.prgRamBytes = 0}), ram + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.prgRamBytes = 8192}), ram + "8192 bytes");
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "X1-005 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 16, .mapper = 80, .alternativeNametables = true})),
            "X1-005 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "X1-005 under mapper 80 has no single-screen wiring; its nametable register selects the "
      "two arrangements, and the board wired for one screen is mapper 207, which is not built";
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(80, 8, 16, 1)),
            "no submapper of mapper 80 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(80, 8, 16), {.submapper = 2}),
            "no submapper of mapper 80 is defined; the header names 2");
  const std::string m207 = refusal(boardHeader(207, 8, 16));
  EXPECT_TRUE(m207.starts_with("mapper 207" + std::string(kNotBuilt))) << m207;
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find(kListSeam), std::string::npos) << unbuilt;
}

// "Taito X1-005", the infobox; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8 and 10.
TEST(X1005Board, BoardForAcceptsEveryShapeAndTheCartridgeCarriesTheChipsBytes) {
  const Cartridge rev1 = cartridgeOf(boardHeader(80, 8, 16, true));
  EXPECT_EQ(rev1.mapper, 80);
  EXPECT_EQ(rev1.submapper, 0);
  EXPECT_EQ(rev1.prgRom.size(), 131072u);
  EXPECT_EQ(rev1.chrRom.size(), 131072u);
  EXPECT_EQ(rev1.chrRamBytes, 0u);
  EXPECT_EQ(rev1.prgRamBytes, 128u) << "the chip's, not the 8 KB byte 8 infers";
  EXPECT_FALSE(rev1.battery);
  EXPECT_EQ(rev1.mirroring, Mirroring::Vertical);
  const Cartridge saga = cartridgeOf(boardHeader(80, 8, 16, true, true));
  EXPECT_TRUE(saga.battery);
  EXPECT_EQ(saga.prgRamBytes, 128u);
  const Cartridge fudouCart = cartridgeOf(boardHeader(80, 16, 16));
  EXPECT_EQ(fudouCart.prgRom.size(), 262144u);
  EXPECT_EQ(fudouCart.mirroring, Mirroring::Horizontal);
  EXPECT_EQ(cartridgeOf(boardNes2Header(80, 8, 16, 0)).prgRamBytes, 128u)
      << "NES 2.0 naming no RAM";
  EXPECT_EQ(
      cartridgeOf(nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 80, .prgNvramShift = 1}))
          .prgRamBytes,
      128u);
  const Cartridge battery = cartridgeOf(boardHeader(80, 8, 16), {.battery = true});
  EXPECT_TRUE(battery.battery);
  EXPECT_EQ(battery.prgRamBytes, 128u);

  expectX1005Accepted(boardHeader(80, 8, 16, true));
  expectX1005Accepted(boardHeader(80, 8, 16, true, true));
  expectX1005Accepted(boardHeader(80, 16, 16));
  expectX1005Accepted(boardNes2Header(80, 8, 16, 0));
  expectX1005Accepted(
      nes2Header({.prgSize = 8, .chrSize = 16, .mapper = 80, .prgNvramShift = 1}));
  expectX1005Accepted(boardHeader(80, 8, 16), {.battery = true});
  expectX1005Accepted(boardHeader(80, 1, 1));
  expectX1005Accepted(boardHeader(80, 32, 32));
  expectX1005Accepted(boardHeader(80, 8, 16), {.prgRamBytes = 128});
}

// "Taito X1-005", Memory map, Registers, Nametable arrangement, Internal RAM permission;
// "Mirroring", Horizontal.
TEST(X1005Board, PowerOnMapsBankZeroThriceUnderTheFixedLastWithHorizontalMirroringAndTheRamDisabled) {
  const X1005 chip{};
  EXPECT_EQ(chip.chrBanks, (std::array<std::uint8_t, 6>{}));
  EXPECT_FALSE(chip.verticalMirroring);
  EXPECT_FALSE(chip.ramEnabled);
  EXPECT_EQ(chip.prgBanks, (std::array<std::uint8_t, 3>{0, 0, 0}));

  Rig rig = kyonsees();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x7F00), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x7F00, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7EF0), (CpuAnswer{false, 0x5A})) << "write-only";
  EXPECT_EQ(rig.read(0x7EF7), (CpuAnswer{false, 0x5A})) << "open bus";
  EXPECT_EQ(rig.read(0x7E70), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam.size(), 128u);
  EXPECT_EQ(windows(rig), (Windows{0, 1, 0, 1, 0, 0, 0, 0}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x07FF), 0xFE);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_FALSE(irqAsserted(x1005Of(rig)));
  EXPECT_EQ(audioLevel(x1005Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  EXPECT_FALSE(pullsDataLinesDown(x1005Of(rig)));
  EXPECT_FALSE(boardPullsDataLinesDown(rig.board));

  Rig saga = minelvaton();
  EXPECT_EQ(lines(saga), kHorizontalLines) << "the register drives; the header is not consulted";

  Rig wide = fudou();
  EXPECT_EQ(wide.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(wide.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_EQ(wide.read(0xFFF0), (CpuAnswer{true, 0xE0}));

  Rig small = smallX1005();
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xE000), (CpuAnswer{true, 1}));
}

// "Taito X1-005", Registers, PRG bankings, Memory map; "Mirroring", Memory Mirroring.
TEST(X1005Board, ThePrgSelectsBankThreeWindowsUnderTheFixedLastAndAnswerAtTheirMirrors) {
  Rig rig = fudou();
  const auto fixedStands = [&rig] {
    EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
    EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xE0}));
  };
  EXPECT_TRUE(rig.write(0x7EFA, 5));
  EXPECT_EQ(x1005Of(rig).prgBanks, (std::array<std::uint8_t, 3>{5, 0, 0}));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  fixedStands();
  EXPECT_TRUE(rig.write(0x7EFC, 7));
  EXPECT_EQ(x1005Of(rig).prgBanks[1], 7);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF8}));
  fixedStands();
  EXPECT_TRUE(rig.write(0x7EFE, 9));
  EXPECT_EQ(x1005Of(rig).prgBanks[2], 9);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 9}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF6}));
  fixedStands();
  EXPECT_TRUE(rig.write(0x7EFB, 6)) << "$7EFB is the mirror of $7EFA";
  EXPECT_EQ(x1005Of(rig).prgBanks[0], 6);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_TRUE(rig.write(0x7EFD, 8));
  EXPECT_EQ(x1005Of(rig).prgBanks[1], 8);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 8}));
  EXPECT_TRUE(rig.write(0x7EFF, 10));
  EXPECT_EQ(x1005Of(rig).prgBanks[2], 10);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 10}));
  EXPECT_TRUE(rig.write(0x7E7A, 11)) << "line 7 ignored";
  EXPECT_EQ(x1005Of(rig).prgBanks[0], 11);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 11}));
  EXPECT_TRUE(rig.write(0x7E7F, 12)) << "Taito Grand Prix's address";
  EXPECT_EQ(x1005Of(rig).prgBanks[2], 12);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 12}));
  fixedStands();
  EXPECT_TRUE(rig.write(0x7EFA, 0xFF));
  EXPECT_EQ(x1005Of(rig).prgBanks[0], 63) << "bits 7-6 dropped";
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 31})) << "63 in 32";
  EXPECT_TRUE(rig.write(0x7EFA, 0x40));
  EXPECT_EQ(x1005Of(rig).prgBanks[0], 0);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x7EFA), (CpuAnswer{false, 0x5A})) << "write-only";
  EXPECT_EQ(rig.read(0x7E7A), (CpuAnswer{false, 0x5A}));
  const X1005 before = x1005Of(rig);
  for (const std::uint16_t address : std::array<std::uint16_t, 4>{0x7E6A, 0x7EEA, 0x7D7A, 0x7FFA}) {
    EXPECT_FALSE(rig.write(address, 3)) << address;
    EXPECT_EQ(x1005Of(rig), before) << address;
  }
  EXPECT_EQ(rig.prgRam[0x7A], 0) << "the RAM disabled";

  Rig small = smallX1005();
  EXPECT_TRUE(small.write(0x7EFA, 1));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 1}));
  EXPECT_TRUE(small.write(0x7EFA, 2));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0})) << "bank 2 wraps in 2";
}

// "Taito X1-005", CHR bankings: "Bit 0 of written bank number is ignored when switching 2K
// banks"; "Mirroring", Memory Mirroring.
TEST(X1005Board, TheChrRegistersSelectTwoKilobyteBanksWithBitZeroIgnoredAndFourOneKilobyteBanks) {
  Rig rig = kyonsees();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  EXPECT_TRUE(rig.write(0x7EF0, 5));
  EXPECT_EQ(x1005Of(rig).chrBanks[0], 5);
  EXPECT_EQ(rig.chr(0x0000), 4) << "2 KB bank 2 is 1 KB banks 4 and 5";
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x0400), 5);
  EXPECT_EQ(rig.chr(0x03FF), 0xFB);
  EXPECT_EQ(rig.chr(0x07FF), 0xFA);
  EXPECT_TRUE(rig.write(0x7EF0, 4));
  EXPECT_EQ(rig.chr(0x0000), 4) << "the same bank";
  EXPECT_TRUE(rig.write(0x7EF1, 7));
  EXPECT_EQ(rig.chr(0x0800), 6);
  EXPECT_EQ(rig.chr(0x0C00), 7);
  EXPECT_TRUE(rig.write(0x7EF2, 20));
  EXPECT_EQ(rig.chr(0x1000), 20);
  EXPECT_TRUE(rig.write(0x7EF3, 21));
  EXPECT_EQ(rig.chr(0x1400), 21);
  EXPECT_TRUE(rig.write(0x7EF4, 22));
  EXPECT_EQ(rig.chr(0x1800), 22);
  EXPECT_TRUE(rig.write(0x7EF5, 23));
  EXPECT_EQ(rig.chr(0x1C00), 23);
  EXPECT_EQ(windows(rig), (Windows{4, 5, 6, 7, 20, 21, 22, 23}));
  EXPECT_TRUE(rig.write(0x7EF0, 0xFF));
  EXPECT_EQ(x1005Of(rig).chrBanks[0], 255);
  EXPECT_EQ(rig.chr(0x0000), 126) << "2 KB bank 127 in 64 is 63";
  EXPECT_EQ(rig.chr(0x0400), 127);
  EXPECT_TRUE(rig.write(0x7EF2, 0xFF));
  EXPECT_EQ(rig.chr(0x1000), 127) << "255 in 128";
  EXPECT_TRUE(rig.write(0x7E70, 9)) << "the line-7 mirror";
  EXPECT_EQ(x1005Of(rig).chrBanks[0], 9);
  EXPECT_EQ(rig.chr(0x0000), 8);
  EXPECT_TRUE(rig.write(0x7E75, 30));
  EXPECT_EQ(x1005Of(rig).chrBanks[5], 30);
  EXPECT_EQ(rig.chr(0x1C00), 30);

  Rig small = smallX1005();
  EXPECT_TRUE(small.write(0x7EF0, 9));
  EXPECT_EQ(small.chr(0x0000), 0) << "2 KB bank 4 in 4";
  EXPECT_EQ(small.chr(0x0400), 1);
  EXPECT_TRUE(small.write(0x7EF2, 9));
  EXPECT_EQ(small.chr(0x1000), 1) << "9 in 8";
}

// "Taito X1-005", Nametable arrangement, Notes; "Mirroring", Horizontal, Vertical; "Cartridge
// connector", CIRAM A10 and /CE.
TEST(X1005Board, TheNametableRegisterDrivesCiramA10AndSevenLandsNowhere) {
  Rig rig = kyonsees();
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  EXPECT_TRUE(rig.write(0x7EF6, 1));
  EXPECT_TRUE(x1005Of(rig).verticalMirroring);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  EXPECT_TRUE(rig.write(0x7EF6, 0));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_TRUE(rig.write(0x7EF6, 0xFF));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.write(0x7EF6, 0xFE)) << "bits 7-1 dropped";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0x7E76, 1)) << "the mirror";
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(lines(rig), kVerticalLines);
  const X1005 before = x1005Of(rig);
  EXPECT_TRUE(rig.write(0x7EF7, 1));
  EXPECT_EQ(x1005Of(rig), before) << "not mirrored at $7EF7";
  EXPECT_TRUE(rig.write(0x7E77, 0));
  EXPECT_EQ(x1005Of(rig), before);
  EXPECT_EQ(rig.read(0x7EF7), (CpuAnswer{false, 0x5A})) << "Reading from it returns open-bus";
  EXPECT_EQ(x1005Of(rig).prgBanks, (std::array<std::uint8_t, 3>{0, 0, 0}));
  EXPECT_FALSE(x1005Of(rig).ramEnabled);

  Rig saga = minelvaton();
  EXPECT_EQ(lines(saga), kHorizontalLines);
  EXPECT_TRUE(saga.write(0x7EF6, 1));
  EXPECT_EQ(boardMirroring(saga.board, saga.c), Mirroring::Vertical);
}

// "Taito X1-005", Internal RAM permission, Memory map, Registers.
TEST(X1005Board, TheInternalRamAnswersUnderTheEnableWithLineSevenIgnored) {
  Rig rig = kyonsees();
  EXPECT_EQ(rig.read(0x7F00), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x7F00, 0x12));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_TRUE(rig.write(0x7EF8, 0xA3));
  EXPECT_TRUE(x1005Of(rig).ramEnabled);
  EXPECT_TRUE(rig.write(0x7F00, 0x12));
  EXPECT_EQ(rig.prgRam[0], 0x12);
  EXPECT_EQ(rig.read(0x7F00), (CpuAnswer{true, 0x12}));
  EXPECT_EQ(rig.read(0x7F80), (CpuAnswer{true, 0x12})) << "$7F80-$7FFF: Mirror of $7F00-$7F7F";
  EXPECT_TRUE(rig.write(0x7FFF, 0x34));
  EXPECT_EQ(rig.prgRam[0x7F], 0x34);
  EXPECT_EQ(rig.read(0x7F7F), (CpuAnswer{true, 0x34}));
  EXPECT_TRUE(rig.write(0x7F41, 0x56));
  EXPECT_EQ(rig.prgRam[0x41], 0x56);
  EXPECT_EQ(rig.read(0x7FC1), (CpuAnswer{true, 0x56}));
  EXPECT_EQ(rig.read(0x7E00), (CpuAnswer{false, 0x5A})) << "the register page is not the RAM";
  EXPECT_EQ(rig.read(0x7EFF), (CpuAnswer{false, 0x5A}));
  EXPECT_TRUE(rig.write(0x7EF8, 0xA2));
  EXPECT_FALSE(x1005Of(rig).ramEnabled);
  EXPECT_EQ(rig.read(0x7F00), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x7F00, 0xFF));
  EXPECT_EQ(rig.prgRam[0], 0x12);
  EXPECT_TRUE(rig.write(0x7EF9, 0xA3)) << "mirrored at $7EF9";
  EXPECT_TRUE(x1005Of(rig).ramEnabled);
  EXPECT_EQ(rig.read(0x7F00), (CpuAnswer{true, 0x12}));
  EXPECT_TRUE(rig.write(0x7EF9, 0));
  EXPECT_FALSE(x1005Of(rig).ramEnabled);
  EXPECT_TRUE(rig.write(0x7E78, 0xA3)) << "the line-7 mirror";
  EXPECT_TRUE(x1005Of(rig).ramEnabled);
  EXPECT_EQ(rig.read(0x7F80), (CpuAnswer{true, 0x12}));
  EXPECT_TRUE(rig.write(0x7EF8, 0xFF));
  EXPECT_FALSE(x1005Of(rig).ramEnabled) << "Kyonsees 2's disabling bytes";
  EXPECT_TRUE(rig.write(0x7E79, 0xA3));
  EXPECT_TRUE(x1005Of(rig).ramEnabled);
  EXPECT_TRUE(rig.write(0x7EF8, 0));
  EXPECT_FALSE(x1005Of(rig).ramEnabled);
  EXPECT_TRUE(rig.write(0x7E79, 0xA3));
  EXPECT_TRUE(x1005Of(rig).ramEnabled);
  EXPECT_EQ(rig.prgRam.size(), 128u);
}

// "Taito X1-005", Registers.
TEST(X1005Board, TheBoardIsAValue) {
  EXPECT_EQ(X1005{}, X1005{});
  EXPECT_NE((X1005{.chrBanks = {1, 0, 0, 0, 0, 0}}), X1005{});
  EXPECT_NE((X1005{.chrBanks = {0, 0, 0, 0, 0, 1}}), X1005{});
  EXPECT_NE(X1005{.verticalMirroring = true}, X1005{});
  EXPECT_NE(X1005{.ramEnabled = true}, X1005{});
  EXPECT_NE((X1005{.prgBanks = {1, 0, 0}}), X1005{});
  EXPECT_NE((X1005{.prgBanks = {0, 0, 1}}), X1005{});
  EXPECT_FALSE(irqAsserted(X1005{}));
  EXPECT_EQ(audioLevel(X1005{}), 0);
  EXPECT_FALSE(pullsDataLinesDown(X1005{}));

  Rig rig = kyonsees();
  rig.write(0x7EFA, 3);
  rig.write(0x7EF0, 8);
  rig.write(0x7EF6, 1);
  rig.write(0x7EF8, 0xA3);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  const X1005& held = x1005Of(copy);
  EXPECT_EQ(held.prgBanks[0], 3);
  EXPECT_EQ(held.chrBanks[0], 8);
  EXPECT_TRUE(held.verticalMirroring);
  EXPECT_TRUE(held.ramEnabled);
}

// "Taito X1-005", Internal RAM permission, PRG bankings, Memory map, the lead: "can be battery
// backed-up"; "Open bus behavior", CPU open bus; "Cartridge connector", the pin list.
TEST(X1005Machine, TheProgramBanksWritesTheChipsRamAndTheBytesAreTheSave) {
  ASSERT_EQ(kRamProgram80.size(), 58u);
  const Bytes image = x1005RamImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  Keeper keeper;
  m.setSaveObserver(&keeper);
  EXPECT_EQ(m.saveDataSize(), 128u);
  (void)m.run(kFrame);
  EXPECT_EQ(zeroPage(m, 4), (Bytes{0x5A, 3, 5, 0x7F}))
      << "$13 the operand's high byte: the X1-005 pulls nothing down";
  const X1005& chip = x1005Of(m.state().board);
  EXPECT_EQ(chip.prgBanks, (std::array<std::uint8_t, 3>{5, 0, 0}));
  EXPECT_TRUE(chip.verticalMirroring);
  EXPECT_FALSE(chip.ramEnabled);
  EXPECT_EQ(chip.chrBanks, (std::array<std::uint8_t, 6>{}));
  EXPECT_EQ(boardMirroring(m.state().board, makeCartridge(image)), Mirroring::Vertical);
  ASSERT_EQ(m.state().prgRam.size(), 128u);
  EXPECT_EQ(m.state().prgRam[0], 0x5A);
  EXPECT_EQ(m.state().prgRam[0x7F], 0xC3);
  EXPECT_GE(m.state().cpu.pc, 0xE037);
  EXPECT_LE(m.state().cpu.pc, 0xE039);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 128u);
  EXPECT_EQ(keeper.last[0], 0x5A);
  EXPECT_EQ(keeper.last[0x7F], 0xC3);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 1) << "the bytes as last handed";

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const X1005 running = x1005Of(m.state().board);
  m.reset();
  EXPECT_EQ(x1005Of(m.state().board), running) << "no reset line reaches the board";
  EXPECT_EQ(m.state().prgRam[0], 0x5A);
  (void)m.run(kFrame);
  EXPECT_EQ(zeroPage(m, 4), (Bytes{0x5A, 3, 5, 0x7F}));
  EXPECT_EQ(keeper.reports, 1) << "the program rewrites the same bytes";

  const Bytes plain = programImage(boardHeader(80, 8, 16, true), 16, kRamProgram80);
  Nes n(NesConfig{.rom = plain, .console = Console::Famicom});
  EXPECT_EQ(n.saveDataSize(), 0u);
  Keeper none;
  n.setSaveObserver(&none);
  (void)n.run(kFrame);
  EXPECT_EQ(none.reports, 0);
  EXPECT_EQ(n.state().prgRam[0], 0x5A) << "the RAM works; nothing is reported";
}

// ---- The X1-017 ----

// "Taito X1-017", the infobox, the lead, Banks, PRG Select 0/1/2; "NES 2.0 submappers";
// "iNES", Flags 6; "NES 2.0", byte 8.
TEST(X1017Board, BoardForRefusals) {
  const std::string prg =
      "X1-017 under mapper 82 carries a power of two from 16 KB to 128 KB of PRG ROM in 8 KB "
      "banks, the four bank bits the mapper reads; the header declares ";
  EXPECT_EQ(refusal(boardHeader(82, 0, 32)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(82, 3, 32)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(82, 16, 32)), prg + "262144 bytes");
  const std::string chr = "X1-017 carries 8 to 256 KB of CHR ROM in 2 KB and 1 KB banks and no "
                          "CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(82, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(82, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(82, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.chrRamBytes = 8192}),
            chr + "262144 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string ram = "X1-017 carries 5 KB of RAM inside the chip, 5120 bytes in three "
                          "regions, and no other PRG RAM; the cartridge carries ";
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.prgRamBytes = 0}), ram + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.prgRamBytes = 8192}), ram + "8192 bytes");
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.prgRamBytes = 4096}), ram + "4096 bytes");
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.mirroring = Mirroring::FourScreen}),
            "X1-017 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 32, .mapper = 82, .alternativeNametables = true})),
            "X1-017 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "X1-017 has no single-screen wiring; its nametable register selects the two arrangements";
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(82, 8, 32, 1)),
            "no submapper of mapper 82 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(82, 8, 32), {.submapper = 2}),
            "no submapper of mapper 82 is defined; the header names 2");
  const std::string m552 = refusal(nes2Header({.prgSize = 8, .chrSize = 32, .mapper = 552}));
  EXPECT_TRUE(m552.starts_with("mapper 552" + std::string(kNotBuilt))) << m552;
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_NE(unbuilt.find(kListSeam), std::string::npos) << unbuilt;
}

// "Taito X1-017", the infobox, the lead; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8 and 10.
TEST(X1017Board, BoardForAcceptsEveryShapeAndTheCartridgeCarriesTheChipsFiveKilobytes) {
  const Cartridge stadium = cartridgeOf(boardHeader(82, 8, 32, false, true));
  EXPECT_EQ(stadium.mapper, 82);
  EXPECT_EQ(stadium.submapper, 0);
  EXPECT_EQ(stadium.prgRom.size(), 131072u);
  EXPECT_EQ(stadium.chrRom.size(), 262144u);
  EXPECT_EQ(stadium.chrRamBytes, 0u);
  EXPECT_EQ(stadium.prgRamBytes, 5120u);
  EXPECT_TRUE(stadium.battery);
  EXPECT_EQ(stadium.mirroring, Mirroring::Horizontal);
  const Cartridge gannen = cartridgeOf(boardHeader(82, 8, 32, true));
  EXPECT_FALSE(gannen.battery);
  EXPECT_EQ(gannen.prgRamBytes, 5120u);
  EXPECT_EQ(gannen.mirroring, Mirroring::Vertical);
  EXPECT_EQ(cartridgeOf(boardHeader(82, 8, 16, false, true)).chrRom.size(), 131072u);
  EXPECT_EQ(cartridgeOf(boardNes2Header(82, 8, 32, 0)).prgRamBytes, 5120u);
  EXPECT_EQ(cartridgeOf(nes2Header({.prgSize = 8, .chrSize = 32, .mapper = 82, .prgRamShift = 7}))
                .prgRamBytes,
            5120u)
      << "the header's 8 KB stands for nothing: the chip's is carried";

  expectX1017Accepted(boardHeader(82, 8, 32, false, true));
  expectX1017Accepted(boardHeader(82, 8, 32, true));
  expectX1017Accepted(boardHeader(82, 8, 16, false, true));
  expectX1017Accepted(boardNes2Header(82, 8, 32, 0));
  expectX1017Accepted(nes2Header({.prgSize = 8, .chrSize = 32, .mapper = 82, .prgRamShift = 7}));
  expectX1017Accepted(boardHeader(82, 1, 1));
  expectX1017Accepted(boardHeader(82, 8, 32), {.prgRamBytes = 5120});
}

// "Taito X1-017", Banks, Registers, the lead; "Mirroring", Horizontal.
TEST(X1017Board, PowerOnMapsBankZeroThriceUnderTheFixedLastWithEveryRegionClosedAndTheCounterStill) {
  const X1017 chip{};
  EXPECT_EQ(chip.chrBanks, (std::array<std::uint8_t, 6>{}));
  EXPECT_FALSE(chip.verticalMirroring);
  EXPECT_FALSE(chip.chrInverted);
  EXPECT_EQ(chip.ramEnabled, (std::array<bool, 3>{false, false, false}));
  EXPECT_EQ(chip.prgBanks, (std::array<std::uint8_t, 3>{0, 0, 0}));
  EXPECT_EQ(chip.irqLatch, 0);
  EXPECT_EQ(chip.irqCounter, 0);
  EXPECT_FALSE(chip.irqCounting);
  EXPECT_FALSE(chip.irqOutputEnabled);
  EXPECT_FALSE(chip.irqCountBlocked);
  EXPECT_FALSE(chip.irqFlag);

  Rig rig = koushien();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  for (const std::uint16_t address :
       std::array<std::uint16_t, 6>{0x6000, 0x67FF, 0x6800, 0x6FFF, 0x7000, 0x73FF}) {
    EXPECT_EQ(rig.read(address), (CpuAnswer{false, 0x5A})) << address;
  }
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_FALSE(rig.write(0x6800, 1));
  EXPECT_FALSE(rig.write(0x7000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.prgRam[2048], 0);
  EXPECT_EQ(rig.prgRam[4096], 0);
  for (const std::uint16_t address :
       std::array<std::uint16_t, 6>{0x7400, 0x7EF0, 0x7EFF, 0x7F00, 0x5FFF, 0x4020}) {
    EXPECT_EQ(rig.read(address), (CpuAnswer{false, 0x5A})) << address;
  }
  EXPECT_EQ(rig.prgRam.size(), 5120u);
  EXPECT_EQ(windows(rig), (Windows{0, 1, 0, 1, 0, 0, 0, 0}));
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x07FF), 0xFE);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_FALSE(irqAsserted(x1017Of(rig)));
  EXPECT_EQ(audioLevel(x1017Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  EXPECT_TRUE(pullsDataLinesDown(x1017Of(rig)));
  EXPECT_TRUE(boardPullsDataLinesDown(rig.board));
  EXPECT_FALSE(pullsDataLinesDown(Tc0690{})) << "the default on a board that declares none";
  EXPECT_FALSE(boardPullsDataLinesDown(Board{Tc0690{}}));
  cycles(rig, 100);
  EXPECT_EQ(x1017Of(rig).irqCounter, 0) << "nothing counts";
  EXPECT_FALSE(x1017Of(rig).irqFlag);

  Rig gannen = heisei();
  EXPECT_EQ(lines(gannen), kHorizontalLines) << "the register drives";

  Rig small = smallX1017();
  EXPECT_EQ(small.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xE000), (CpuAnswer{true, 1}));
}

// "Taito X1-017", PRG Select 0/1/2, iNES Mapper 082: "xxDC BAxx"; "Mirroring", Memory Mirroring.
TEST(X1017Board, ThePrgSelectsReadTheirBankFromBitsFiveToTwo) {
  Rig rig = koushien();
  const auto fixedStands = [&rig] {
    EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
    EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  };
  EXPECT_TRUE(rig.write(0x7EFA, 0x14));
  EXPECT_EQ(x1017Of(rig).prgBanks[0], 5) << "%0001 0100: bits 5-2 spell 5";
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  EXPECT_TRUE(rig.write(0x7EFB, 0x1C));
  EXPECT_EQ(x1017Of(rig).prgBanks[1], 7);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF8}));
  EXPECT_TRUE(rig.write(0x7EFC, 0x24));
  EXPECT_EQ(x1017Of(rig).prgBanks[2], 9);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 9}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF6}));
  fixedStands();
  EXPECT_TRUE(rig.write(0x7EFA, 0xFF));
  EXPECT_EQ(x1017Of(rig).prgBanks[0], 15) << "bits 7-6 and 1-0 dropped";
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 15}));
  EXPECT_TRUE(rig.write(0x7EFA, 0xC3));
  EXPECT_EQ(x1017Of(rig).prgBanks[0], 0);
  EXPECT_TRUE(rig.write(0x7EFA, 0x04));
  EXPECT_EQ(x1017Of(rig).prgBanks[0], 1);
  EXPECT_TRUE(rig.write(0x7EFA, 0x40));
  EXPECT_EQ(x1017Of(rig).prgBanks[0], 0) << "bit 6 is not connected to any ASIC pin";
  fixedStands();
  EXPECT_EQ(rig.read(0x7EFA), (CpuAnswer{false, 0x5A})) << "write-only; Stadium 3's one read";
  const X1017 before = x1017Of(rig);
  for (const std::uint16_t address : std::array<std::uint16_t, 4>{0x7E7A, 0x7EEA, 0x7FFA, 0x7D7A}) {
    EXPECT_FALSE(rig.write(address, 0x14)) << address;
    EXPECT_EQ(x1017Of(rig), before) << address;
  }
  EXPECT_EQ(rig.prgRam, Bytes(5120)) << "the RAM untouched";

  Rig small = smallX1017();
  EXPECT_TRUE(small.write(0x7EFA, 0x04));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 1}));
  EXPECT_TRUE(small.write(0x7EFA, 0x08));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0})) << "bank 2 wraps in 2";
}

// "Taito X1-017", CHR bankings, CHR mode / Nametable arrangement: "CHR A12 inversion";
// "Mirroring", Memory Mirroring.
TEST(X1017Board, TheChrRegistersSelectBanksAndTheModeRegistersBitOneSwapsTheHalves) {
  Rig rig = koushien();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  EXPECT_TRUE(rig.write(0x7EF0, 5));
  EXPECT_EQ(x1017Of(rig).chrBanks[0], 5);
  EXPECT_EQ(rig.chr(0x0000), 4);
  EXPECT_EQ(rig.chr(0x0400), 5);
  EXPECT_EQ(rig.chr(0x03FF), 0xFB) << "2 KB bank 2, bit 0 ignored";
  EXPECT_TRUE(rig.write(0x7EF1, 7));
  EXPECT_EQ(rig.chr(0x0800), 6);
  EXPECT_EQ(rig.chr(0x0C00), 7);
  EXPECT_TRUE(rig.write(0x7EF2, 20));
  EXPECT_TRUE(rig.write(0x7EF3, 21));
  EXPECT_TRUE(rig.write(0x7EF4, 22));
  EXPECT_TRUE(rig.write(0x7EF5, 23));
  EXPECT_EQ(windows(rig), (Windows{4, 5, 6, 7, 20, 21, 22, 23}));
  EXPECT_TRUE(rig.write(0x7EF6, 2));
  EXPECT_TRUE(x1017Of(rig).chrInverted);
  EXPECT_FALSE(x1017Of(rig).verticalMirroring);
  EXPECT_EQ(windows(rig), (Windows{20, 21, 22, 23, 4, 5, 6, 7}))
      << "the 1 KB banks at $0000-$0FFF, the 2 KB banks at $1000-$1FFF";
  EXPECT_EQ(rig.chr(0x1000), 4);
  EXPECT_EQ(rig.chr(0x1400), 5);
  EXPECT_EQ(rig.chr(0x13FF), 0xFB);
  EXPECT_EQ(rig.chr(0x0000), 20);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_TRUE(rig.write(0x7EF6, 3));
  EXPECT_EQ(windows(rig), (Windows{20, 21, 22, 23, 4, 5, 6, 7}));
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.write(0x7EF6, 1));
  EXPECT_FALSE(x1017Of(rig).chrInverted);
  EXPECT_EQ(windows(rig), (Windows{4, 5, 6, 7, 20, 21, 22, 23}));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.write(0x7EF6, 0xFC)) << "bits 7-2 dropped";
  EXPECT_FALSE(x1017Of(rig).chrInverted);
  EXPECT_FALSE(x1017Of(rig).verticalMirroring);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(windows(rig), (Windows{4, 5, 6, 7, 20, 21, 22, 23}));
  EXPECT_TRUE(rig.write(0x7EF0, 0xFF));
  EXPECT_EQ(rig.chr(0x0000), 254) << "2 KB bank 127 in 128: 1 KB banks 254 and 255";
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 1);
  EXPECT_EQ(rig.chr(0x0400), 255);
  EXPECT_TRUE(rig.write(0x7EF2, 0xFF));
  EXPECT_EQ(rig.chr(0x1000), 255);

  Rig keiji = blader();
  EXPECT_TRUE(keiji.write(0x7EF0, 0xFF));
  EXPECT_EQ(keiji.chr(0x0000), 126);
  EXPECT_EQ(keiji.chr(0x0400), 127);
  EXPECT_TRUE(keiji.write(0x7EF2, 0xFF));
  EXPECT_EQ(keiji.chr(0x1000), 127);

  Rig small = smallX1017();
  EXPECT_TRUE(small.write(0x7EF0, 9));
  EXPECT_EQ(small.chr(0x0000), 0);
  EXPECT_EQ(small.chr(0x0400), 1);
  EXPECT_TRUE(small.write(0x7EF2, 9));
  EXPECT_EQ(small.chr(0x1000), 1);
  EXPECT_TRUE(small.write(0x7EF6, 2));
  EXPECT_EQ(small.chr(0x1000), 0);
  EXPECT_EQ(small.chr(0x0000), 1);
}

// "Taito X1-017", Banks, PRG RAM enable 0, 1 and 2.
TEST(X1017Board, TheThreeRamRegionsAnswerUnderTheirOwnEnableValues) {
  Rig rig = koushien();
  const auto enabled = [&rig] { return x1017Of(rig).ramEnabled; };
  EXPECT_TRUE(rig.write(0x7EF7, 0xCA));
  EXPECT_EQ(enabled(), (std::array<bool, 3>{true, false, false}));
  EXPECT_TRUE(rig.write(0x6000, 0x11));
  EXPECT_EQ(rig.prgRam[0], 0x11);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x11}));
  EXPECT_TRUE(rig.write(0x67FF, 0x22));
  EXPECT_EQ(rig.prgRam[2047], 0x22);
  EXPECT_EQ(rig.read(0x67FF), (CpuAnswer{true, 0x22}));
  EXPECT_EQ(rig.read(0x6800), (CpuAnswer{false, 0x5A})) << "region 1 closed";
  EXPECT_FALSE(rig.write(0x6800, 0x33));
  EXPECT_EQ(rig.prgRam[2048], 0);
  EXPECT_TRUE(rig.write(0x7EF8, 0x69));
  EXPECT_TRUE(enabled()[1]);
  EXPECT_TRUE(rig.write(0x6800, 0x33));
  EXPECT_EQ(rig.prgRam[2048], 0x33);
  EXPECT_TRUE(rig.write(0x6FFF, 0x44));
  EXPECT_EQ(rig.prgRam[4095], 0x44);
  EXPECT_EQ(rig.read(0x6FFF), (CpuAnswer{true, 0x44}));
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{false, 0x5A}));
  EXPECT_TRUE(rig.write(0x7EF9, 0x84));
  EXPECT_TRUE(enabled()[2]);
  EXPECT_TRUE(rig.write(0x7000, 0x55));
  EXPECT_EQ(rig.prgRam[4096], 0x55);
  EXPECT_TRUE(rig.write(0x73FF, 0x66));
  EXPECT_EQ(rig.prgRam[5119], 0x66);
  EXPECT_EQ(rig.read(0x73FF), (CpuAnswer{true, 0x66}));
  EXPECT_EQ(rig.read(0x7400), (CpuAnswer{false, 0x5A})) << "above the RAM";
  EXPECT_FALSE(rig.write(0x7400, 1));
  EXPECT_TRUE(rig.write(0x7EF7, 0xA3));
  EXPECT_FALSE(enabled()[0]) << "the X1-005's byte closes this chip's region";
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.prgRam[0], 0x11);
  EXPECT_TRUE(rig.write(0x7EF7, 0x35));
  EXPECT_FALSE(enabled()[0]) << "Koushien's closing byte";
  EXPECT_TRUE(rig.write(0x7EF8, 0x96));
  EXPECT_FALSE(enabled()[1]);
  EXPECT_TRUE(rig.write(0x7EF9, 0x7B));
  EXPECT_FALSE(enabled()[2]);
  EXPECT_TRUE(rig.write(0x7EF7, 0x69));
  EXPECT_FALSE(enabled()[0]) << "each region its own byte";
  EXPECT_TRUE(rig.write(0x7EF8, 0xCA));
  EXPECT_FALSE(enabled()[1]);
  EXPECT_TRUE(rig.write(0x7EF7, 0xCA));
  EXPECT_TRUE(rig.write(0x7EF8, 0x69));
  EXPECT_TRUE(rig.write(0x7EF9, 0x84));
  EXPECT_EQ(enabled(), (std::array<bool, 3>{true, true, true}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(rig.read(0x6800), (CpuAnswer{true, 0x33}));
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{true, 0x55}));
  EXPECT_TRUE(rig.write(0x7EF7, 0));
  EXPECT_TRUE(rig.write(0x7EF8, 0));
  EXPECT_TRUE(rig.write(0x7EF9, 0));
  EXPECT_EQ(enabled(), (std::array<bool, 3>{false, false, false}))
      << "Heisei Gannen Ban's and SD Keiji's closing byte";
  EXPECT_EQ(x1017Of(rig).prgBanks, (std::array<std::uint8_t, 3>{0, 0, 0}));
}

// "Taito X1-017", IRQ Latch, IRQ Control, IRQ Acknowledge and reload; "Cartridge connector",
// /IRQ.
TEST(X1017Board, TheCounterCountsCpuCyclesFromItsTwoReloadValuesAndTheOutputFollowsBitOne) {
  Rig rig = koushien();
  const auto chip = [&rig]() -> const X1017& { return x1017Of(rig); };
  EXPECT_TRUE(rig.write(0x7EFD, 2));
  EXPECT_EQ(chip().irqLatch, 2);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(rig.write(0x7EFE, 2));
  EXPECT_FALSE(chip().irqCounting);
  EXPECT_TRUE(chip().irqOutputEnabled);
  EXPECT_FALSE(chip().irqCountBlocked);
  EXPECT_EQ(chip().irqCounter, 64) << "(2+2)x16";
  cycles(rig, 10);
  EXPECT_EQ(chip().irqCounter, 64) << "not counting";
  EXPECT_TRUE(rig.write(0x7EFE, 3));
  EXPECT_TRUE(chip().irqCounting);
  EXPECT_EQ(chip().irqCounter, 64) << "counting was off before the write's access";
  cycles(rig, 63);
  EXPECT_EQ(chip().irqCounter, 1);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  cycles(rig, 1);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(irqAsserted(chip()));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 7);
  EXPECT_EQ(chip().irqCounter, 0) << "stopped at zero";
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(rig.write(0x7EFE, 1));
  EXPECT_FALSE(chip().irqOutputEnabled);
  EXPECT_TRUE(chip().irqFlag) << "pending still";
  EXPECT_FALSE(irqAsserted(chip()));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_TRUE(rig.write(0x7EFE, 3));
  EXPECT_TRUE(irqAsserted(chip())) << "the page's toggle";
  EXPECT_TRUE(rig.write(0x7EFF, 0));
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_FALSE(irqAsserted(chip()));
  EXPECT_EQ(chip().irqCounter, 48) << "(2+1)x16";
  EXPECT_TRUE(chip().irqCounting);
  cycles(rig, 46);
  EXPECT_EQ(chip().irqCounter, 2);
  EXPECT_TRUE(rig.write(0x7EFD, 0));
  EXPECT_EQ(chip().irqLatch, 0);
  EXPECT_EQ(chip().irqCounter, 1) << "the write's presentation stepped it first";
  cycles(rig, 1);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(rig.write(0x7EFF, 0xFF));
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 1) << "the latch 0: the value reloaded is 1";
  cycles(rig, 1);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(rig.write(0x7EFE, 0));
  EXPECT_FALSE(chip().irqCounting);
  EXPECT_FALSE(chip().irqOutputEnabled);
  EXPECT_EQ(chip().irqCounter, 17) << "the latch 0: 17 if it's zero";
  EXPECT_TRUE(chip().irqFlag) << "a control write acknowledges nothing";
  EXPECT_FALSE(irqAsserted(chip()));
  EXPECT_TRUE(rig.write(0x7EFF, 0));
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 1);
  EXPECT_TRUE(rig.write(0x7EFE, 3));
  cycles(rig, 1);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(irqAsserted(chip()));
  EXPECT_TRUE(rig.write(0x7EFE, 6));
  EXPECT_FALSE(chip().irqCounting);
  EXPECT_TRUE(chip().irqCountBlocked);
  EXPECT_TRUE(chip().irqOutputEnabled);
  EXPECT_EQ(chip().irqCounter, 17);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(rig.write(0x7EFE, 7));
  EXPECT_TRUE(chip().irqCounting);
  EXPECT_TRUE(chip().irqCountBlocked);
  EXPECT_EQ(chip().irqCounter, 17);
  cycles(rig, 20);
  EXPECT_EQ(chip().irqCounter, 17) << "Counting only works if this bit is 0";
  EXPECT_TRUE(rig.write(0x7EFE, 3));
  EXPECT_FALSE(chip().irqCountBlocked);
  cycles(rig, 16);
  EXPECT_EQ(chip().irqCounter, 1);
  cycles(rig, 1);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(rig.write(0x7EFE, 0));
  EXPECT_EQ(chip().irqCounter, 17);
  EXPECT_FALSE(chip().irqCounting);
  EXPECT_TRUE(rig.write(0x7EFF, 0));
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 1);
  EXPECT_TRUE(rig.write(0x7EFD, 0xFF));
  EXPECT_EQ(chip().irqLatch, 255);
  EXPECT_EQ(chip().irqCounter, 1) << "counting off: no step";
  EXPECT_TRUE(rig.write(0x7EFE, 2));
  EXPECT_EQ(chip().irqCounter, 4112) << "(255+2)x16, the page's up to 4112 cycles";
  EXPECT_TRUE(rig.write(0x7EFF, 0));
  EXPECT_EQ(chip().irqCounter, 4096) << "(255+1)x16";
  EXPECT_TRUE(rig.write(0x7EFE, 3));
  cycles(rig, 4095);
  EXPECT_EQ(chip().irqCounter, 1);
  EXPECT_FALSE(chip().irqFlag);
  cycles(rig, 1);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(boardIrqAsserted(rig.board));
}

// "Taito X1-017", Registers.
TEST(X1017Board, TheBoardIsAValue) {
  EXPECT_EQ(X1017{}, X1017{});
  EXPECT_NE((X1017{.chrBanks = {1, 0, 0, 0, 0, 0}}), X1017{});
  EXPECT_NE(X1017{.verticalMirroring = true}, X1017{});
  EXPECT_NE(X1017{.chrInverted = true}, X1017{});
  EXPECT_NE((X1017{.ramEnabled = {true, false, false}}), X1017{});
  EXPECT_NE((X1017{.ramEnabled = {false, false, true}}), X1017{});
  EXPECT_NE((X1017{.prgBanks = {1, 0, 0}}), X1017{});
  EXPECT_NE(X1017{.irqLatch = 1}, X1017{});
  EXPECT_NE(X1017{.irqCounter = 1}, X1017{});
  EXPECT_NE(X1017{.irqCounting = true}, X1017{});
  EXPECT_NE(X1017{.irqOutputEnabled = true}, X1017{});
  EXPECT_NE(X1017{.irqCountBlocked = true}, X1017{});
  EXPECT_NE(X1017{.irqFlag = true}, X1017{});
  EXPECT_FALSE(irqAsserted(X1017{.irqFlag = true})) << "the output not allowed";
  EXPECT_TRUE(irqAsserted(X1017{.irqOutputEnabled = true, .irqFlag = true}));
  EXPECT_FALSE(irqAsserted(X1017{.irqOutputEnabled = true}));
  EXPECT_FALSE(irqAsserted(X1017{}));
  EXPECT_EQ(audioLevel(X1017{}), 0);
  EXPECT_TRUE(pullsDataLinesDown(X1017{}));

  Rig rig = koushien();
  rig.write(0x7EFA, 0x14);
  rig.write(0x7EF6, 3);
  rig.write(0x7EF7, 0xCA);
  rig.write(0x7EFD, 2);
  rig.write(0x7EFE, 2);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  const X1017& held = x1017Of(copy);
  EXPECT_EQ(held.prgBanks[0], 5);
  EXPECT_TRUE(held.verticalMirroring);
  EXPECT_TRUE(held.chrInverted);
  EXPECT_TRUE(held.ramEnabled[0]);
  EXPECT_EQ(held.irqLatch, 2);
  EXPECT_EQ(held.irqCounter, 64);
  EXPECT_TRUE(held.irqOutputEnabled);
  EXPECT_FALSE(held.irqCounting);
}

// "Taito X1-017", the lead; "Open bus behavior", CPU open bus and PPU open bus; "APU", Status;
// "Controller reading", Unconnected data lines and open bus; "PPU registers", the I/O latch;
// "APU Frame Counter", bit 6; "CPU addressing modes", absolute indexed: the read at the
// uncarried address.
TEST(X1017Machine, ThePullDownsReadZeroWhereAnX1005ReadsTheBus) {
  ASSERT_EQ(kBusProgram.size(), 40u);
  const Bytes pulled = x1017BusImage();
  Nes t(NesConfig{.rom = pulled, .console = Console::Famicom});
  (void)t.run(kFrame);
  EXPECT_EQ(zeroPage(t, 5), (Bytes{0, 0, 0, 0, 0}))
      << "every undriven line low: the cartridge space, the closed region, the port's bits 7-5, "
         "the chip's register, $4015's bit 5";
  EXPECT_GE(t.state().cpu.pc, 0xE025);
  EXPECT_LE(t.state().cpu.pc, 0xE027);
  EXPECT_TRUE(boardPullsDataLinesDown(t.state().board));

  const Bytes floating = x1005BusImage();
  Nes f(NesConfig{.rom = floating, .console = Console::Famicom});
  (void)f.run(kFrame);
  EXPECT_EQ(zeroPage(f, 5), (Bytes{0x50, 0x60, 0x40, 0x7E, 0x20}))
      << "the operand's high byte on the floating lines, $4015's flags 0 under the latch's bit 5";
  EXPECT_FALSE(boardPullsDataLinesDown(f.state().board));
}

// "Taito X1-017", IRQ Control, IRQ Acknowledge and reload; "CPU interrupts", Detailed interrupt
// behavior; "APU Frame Counter", bit 6.
TEST(X1017Machine, TheInterruptReachesTheCpuOnTheCycleTheCountEnds) {
  ASSERT_EQ(kIrqProgram82.size(), 24u);
  ASSERT_EQ(kIrqHandler82.size(), 13u);
  const Bytes image = x1017IrqImage();
  Nes m(NesConfig{.rom = image, .console = Console::Famicom});
  const auto chip = [&m]() -> const X1017& { return x1017Of(m.state().board); };
  stepCycles(m, 25);
  EXPECT_EQ(chip().irqLatch, 1);
  EXPECT_EQ(chip().irqCounter, 48);
  EXPECT_FALSE(chip().irqCounting);
  EXPECT_TRUE(chip().irqOutputEnabled);
  EXPECT_FALSE(chip().irqCountBlocked);
  EXPECT_FALSE(chip().irqFlag);
  stepCycles(m, 6);  // 31
  EXPECT_TRUE(chip().irqCounting);
  EXPECT_EQ(chip().irqCounter, 48);
  stepCycles(m, 1);  // 32
  EXPECT_EQ(chip().irqCounter, 47);
  stepCycles(m, 46);  // 78
  EXPECT_EQ(chip().irqCounter, 1);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_FALSE(boardIrqAsserted(m.state().board));
  stepCycles(m, 1);  // 79
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_TRUE(boardIrqAsserted(m.state().board));
  stepCycles(m, 9);  // 88
  EXPECT_EQ(m.state().ram[0x10], 0);
  EXPECT_EQ(m.state().cpu.pc, 0xE100);
  stepCycles(m, 4);  // 92
  EXPECT_EQ(m.state().ram[0x10], 0);
  stepCycles(m, 1);  // 93
  EXPECT_EQ(m.state().ram[0x10], 1);
  stepCycles(m, 3);  // 96
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 0);
  stepCycles(m, 1);  // 97
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 32);
  EXPECT_FALSE(boardIrqAsserted(m.state().board));
  stepCycles(m, 5);  // 102
  EXPECT_EQ(chip().irqCounter, 27);
  stepCycles(m, 1);  // 103
  EXPECT_FALSE(chip().irqCounting);
  EXPECT_EQ(chip().irqCounter, 48);
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 1);
  EXPECT_GE(m.state().cpu.pc, 0xE10A);
  EXPECT_LE(m.state().cpu.pc, 0xE10C);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 48);

  const Bytes silent = x1017SilentImage();
  Nes s(NesConfig{.rom = silent, .console = Console::Famicom});
  stepCycles(s, 200);
  EXPECT_TRUE(x1017Of(s.state().board).irqFlag);
  EXPECT_FALSE(boardIrqAsserted(s.state().board)) << "the pending interrupt held off the line";
  EXPECT_EQ(s.state().ram[0x10], 0);
  EXPECT_GE(s.state().cpu.pc, 0xE015);
  EXPECT_LE(s.state().cpu.pc, 0xE017);
}

// "Taito X1-017", Banks, PRG RAM enable 0, 1 and 2, the lead: "can be battery backed-up";
// "Cartridge connector", the pin list.
TEST(X1017Machine, TheProgramWritesTheRegionsReadsThemBackAndTheBytesAreTheSave) {
  ASSERT_EQ(kRegionsProgram82.size(), 68u);
  const Bytes image = x1017RegionsImage();
  const NesConfig config{.rom = image, .console = Console::Famicom};
  Nes m(config);
  Keeper keeper;
  m.setSaveObserver(&keeper);
  EXPECT_EQ(m.saveDataSize(), 5120u);
  (void)m.run(kFrame);
  EXPECT_EQ(zeroPage(m, 5), (Bytes{0x5A, 0x3C, 0, 0xC3, 0}))
      << "the two closed reads 0 by the pull-downs";
  ASSERT_EQ(m.state().prgRam.size(), 5120u);
  EXPECT_EQ(m.state().prgRam[0], 0x5A);
  EXPECT_EQ(m.state().prgRam[4095], 0x3C);
  EXPECT_EQ(m.state().prgRam[4096], 0) << "the closed write landed nowhere";
  EXPECT_EQ(m.state().prgRam[5119], 0xC3);
  EXPECT_EQ(x1017Of(m.state().board).ramEnabled, (std::array<bool, 3>{false, true, true}));
  EXPECT_GE(m.state().cpu.pc, 0xE041);
  EXPECT_LE(m.state().cpu.pc, 0xE043);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 5120u);
  EXPECT_EQ(keeper.last[0], 0x5A);
  EXPECT_EQ(keeper.last[4095], 0x3C);
  EXPECT_EQ(keeper.last[4096], 0);
  EXPECT_EQ(keeper.last[5119], 0xC3);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 1);

  Nes m2(config);
  m2.restore(m.state());
  EXPECT_EQ(m2.state(), m.state());
  stepCycles(m, 30);
  stepCycles(m2, 30);
  EXPECT_EQ(m2.state(), m.state());

  const X1017 running = x1017Of(m.state().board);
  m.reset();
  EXPECT_EQ(x1017Of(m.state().board), running) << "no reset line reaches the board";
  EXPECT_EQ(m.state().prgRam[0], 0x5A);
  (void)m.run(kFrame);
  EXPECT_EQ(zeroPage(m, 5), (Bytes{0x5A, 0x3C, 0xC3, 0xC3, 0}))
      << "region 2 open since the first run: the $7000 write lands this time";
  EXPECT_EQ(m.state().prgRam[4096], 0xC3);
  EXPECT_EQ(keeper.reports, 2) << "the byte the region took changes the save";
  EXPECT_EQ(keeper.last[4096], 0xC3);

  const Bytes plain = x1017NoBatteryImage();
  Nes n(NesConfig{.rom = plain, .console = Console::Famicom});
  EXPECT_EQ(n.saveDataSize(), 0u);
  Keeper none;
  n.setSaveObserver(&none);
  (void)n.run(kFrame);
  EXPECT_EQ(none.reports, 0);
  EXPECT_EQ(n.state().prgRam[0], 0x5A);
}

// "Cartridge connector", the pin list.
TEST(X1017Machine, ASnapshotCarriesTheChipAResetKeepsItAndAnotherCartridgesIsRefused) {
  const Bytes silent = x1017SilentImage();
  const NesConfig config{.rom = silent, .console = Console::Famicom};
  Nes a(config);
  stepCycles(a, 79);
  EXPECT_TRUE(x1017Of(a.state().board).irqFlag);
  EXPECT_FALSE(boardIrqAsserted(a.state().board));
  EXPECT_EQ(a.state().ram[0x10], 0);
  (void)a.run(kFrame);
  EXPECT_TRUE(x1017Of(a.state().board).irqFlag);
  EXPECT_EQ(x1017Of(a.state().board).irqCounter, 0);
  EXPECT_EQ(a.state().ram[0x10], 0);
  EXPECT_GE(a.state().cpu.pc, 0xE015);
  EXPECT_LE(a.state().cpu.pc, 0xE017);
  const NesState snapshot = a.state();

  Nes b(config);
  b.restore(snapshot);
  EXPECT_EQ(b.state(), a.state());
  stepCycles(a, 30);
  stepCycles(b, 30);
  EXPECT_EQ(b.state(), a.state());
  a.reset();
  EXPECT_EQ(x1017Of(a.state().board), x1017Of(snapshot.board))
      << "no reset line reaches the board: the flag and the counter stand";
  (void)a.run(kFrame);
  EXPECT_TRUE(x1017Of(a.state().board).irqFlag);
  EXPECT_EQ(a.state().ram[0x10], 0);

  const Bytes irq = x1017IrqImage();
  Nes c(NesConfig{.rom = irq, .console = Console::Famicom});
  (void)c.run(3 * kFrame);
  Nes c2(NesConfig{.rom = irq, .console = Console::Famicom});
  stepCycles(c2, 1000);
  (void)c2.run(3 * kFrame - 12000);
  EXPECT_EQ(c2.state(), c.state());

  const Bytes x1005 = x1005IdleImage();
  Nes x5(NesConfig{.rom = x1005, .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(x5, snapshot),
            "a snapshot of another cartridge: its PRG RAM is 5120 bytes and this machine's is 128");
  EXPECT_EQ(restoreRefusal(a, x5.state()),
            "a snapshot of another cartridge: its PRG RAM is 128 bytes and this machine's is 5120");
  const Bytes tc0190 = tc0190IdleImage();
  Nes t(NesConfig{.rom = tc0190, .console = Console::Famicom});
  EXPECT_EQ(restoreRefusal(a, t.state()),
            "a snapshot of another cartridge: its PRG RAM is 8192 bytes and this machine's is 5120");
  EXPECT_EQ(restoreRefusal(x5, t.state()),
            "a snapshot of another cartridge: its PRG RAM is 8192 bytes and this machine's is 128");
  const Bytes namco = namco163IdleImage();
  Nes n(NesConfig{.rom = namco, .console = Console::Famicom, .prgRamBytes = 0});
  EXPECT_EQ(n.state().prgRam.size(), 128u) << "the 163's chip RAM, the X1-005's size";
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(x5, n.state()), refused);
  EXPECT_EQ(restoreRefusal(n, x5.state()), refused);
}

}  // namespace
