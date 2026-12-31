#include "neasant/mappers/mmc3.h"
#include "neasant/mappers/tc0190.h"
#include "neasant/mappers/tc0690.h"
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

// Taito's TC0690 on the pins and on the machine: the TC0190's banking with the mirroring
// register at $E000, the scanline counter clocked by filtered A12 as the MMC3's is, its latch
// written inverted, its clear, enable and acknowledge, and its output rising four CPU cycles
// after the clock that trips it. Each case names the NESdev wiki page and section it is read
// from: "INES Mapper 048", "INES Mapper 033", "MMC3", "NES 2.0 submappers", "Mirroring",
// "Cartridge connector", "iNES", "NES 2.0", "CPU interrupts", "PPU scrolling" and "APU Frame
// Counter".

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
using neasant::Mmc3;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::Tc0190;
using neasant::Tc0690;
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

const Tc0690& tc0690Of(const Board& board) {
  return std::get<Tc0690>(board);
}
const Mmc3& mmc3Of(const Board& board) {
  return std::get<Mmc3>(board);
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

const Tc0690& tc0690Of(const Rig& rig) {
  return tc0690Of(rig.board);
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

// The CIRAM enable outside the nametables: on for $3000, off for the pattern tables.
void expectCiramEnables(Rig& rig) {
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
}

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A board built for `header` under `overrides` holds the TC0690 at power-on.
void expectTc0690Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Tc0690>(board));
  EXPECT_EQ(std::get<Tc0690>(board), Tc0690{});
}

// One clock of the counter through the pins: A12 low, three CPU cycles, A12 high.
void clockByA12(Rig& rig) {
  (void)rig.present(0x0000);
  cycles(rig, 3);
  (void)rig.present(0x1000);
}

// Writes `byte` to $C000 as a program would write it, then $C001, $C003 and $C002: the latch
// the byte's inverse, the clear, the output acknowledged and enabled.
void arm(Rig& rig, std::uint8_t byte) {
  rig.write(0xC000, byte);
  rig.write(0xC001, 0);
  rig.write(0xC003, 0);
  rig.write(0xC002, 0);
}

// Writes $C003 then $C002: the pending interrupt acknowledged and the output enabled again.
void acknowledge(Rig& rig) {
  rig.write(0xC003, 0);
  rig.write(0xC002, 0);
}

// Captain Saver's shape: 128 KB of PRG as 16 marked 8 KB banks, 128 KB of CHR as 128 banks of
// 1 KB, 64 of 2 KB, horizontal, the inferred 8 KB of PRG RAM.
Rig captainSaver() {
  return Rig(markedImage(boardHeader(48, 8, 16), 16, 128));
}
// Bakushou!! Jinsei Gekijou 3's: the dump's mapper-33 header under the player's override.
Rig bakushou3() {
  return Rig(markedImage(boardHeader(33, 16, 32), 32, 256), {.mapper = 48});
}
// 512 KB of CHR, the 2 KB registers' reach; no library image has it.
Rig wideChr() {
  return Rig(markedImage(boardHeader(48, 8, 64), 16, 512));
}

// The interrupt program: the frame interrupt inhibited ($40 to $4017); $FE to $C000, the latch
// 1 written inverted; a write to $C001, the clear; a write to $C002, the enable; CLI; a loop at
// $E011 loading `v` with $0000 and then $1000 through two pairs of $2006 writes, one clock an
// iteration; a jump to $E011.
const Bytes kTc0690IrqProgram{
    0xA9, 0x40, 0x8D, 0x17, 0x40,                    // LDA #$40; STA $4017
    0xA9, 0xFE,                                      // LDA #$FE
    0x8D, 0x00, 0xC0,                                // STA $C000
    0x8D, 0x01, 0xC0,                                // STA $C001
    0x8D, 0x02, 0xC0,                                // STA $C002
    0x58,                                            // CLI
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006 twice
    0xA9, 0x10, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #$10; STA $2006 twice
    0x4C, 0x11, 0xE0,                                // JMP $E011
};
// INC $10; a store to $C003, the acknowledge; a jump to itself at $E105.
const Bytes kTc0690IrqHandler{0xE6, 0x10, 0x8D, 0x03, 0xC0, 0x4C, 0x05, 0xE1};
// The same program on an MMC3: its latch 1 as written and its enable at $E001.
const Bytes kMmc3IrqProgram{
    0xA9, 0x40, 0x8D, 0x17, 0x40,                    // LDA #$40; STA $4017
    0xA9, 0x01,                                      // LDA #$01
    0x8D, 0x00, 0xC0,                                // STA $C000
    0x8D, 0x01, 0xC0,                                // STA $C001
    0x8D, 0x01, 0xE0,                                // STA $E001
    0x58,                                            // CLI
    0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #0; STA $2006 twice
    0xA9, 0x10, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,  // LDA #$10; STA $2006 twice
    0x4C, 0x11, 0xE0,                                // JMP $E011
};
// INC $10; a store to $E000, the MMC3's acknowledge; a jump to itself at $E105.
const Bytes kMmc3IrqHandler{0xE6, 0x10, 0x8D, 0x00, 0xE0, 0x4C, 0x05, 0xE1};
// The TC0690's program with its CLI replaced by a NOP: the interrupt is never taken.
Bytes maskedTc0690IrqProgram() {
  Bytes program = kTc0690IrqProgram;
  program[16] = 0xEA;
  return program;
}
// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes tc0690IrqImage() {
  return programImage(boardHeader(48, 8, 16), 16, kTc0690IrqProgram, 0xE000, 0xE100,
                      kTc0690IrqHandler);
}
Bytes mmc3IrqImage() {
  return programImage(boardHeader(4, 8, 16), 16, kMmc3IrqProgram, 0xE000, 0xE100,
                      kMmc3IrqHandler);
}
Bytes tc0690MaskedImage() {
  return programImage(boardHeader(48, 8, 16), 16, maskedTc0690IrqProgram(), 0xE000, 0xE100,
                      kTc0690IrqHandler);
}
Bytes tc0190Image() {
  return programImage(boardHeader(33, 8, 16), 16, kIdleProgram);
}

// ---- Tc0690Board ----

// "INES Mapper 048", the lead, Registers; "INES Mapper 033", the note on the 2 KB banks; "NES 2.0
// submappers": no entry for mapper 48; "iNES", Flags 6; "NES 2.0", byte 8.
TEST(Tc0690Board, BoardForRefusals) {
  const std::string prg = "TC0690 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB "
                          "banks; the header declares ";
  EXPECT_EQ(refusal(boardHeader(48, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(boardHeader(48, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(boardHeader(48, 64, 16)), prg + "1048576 bytes");
  const std::string chr = "TC0690 carries 8 to 512 KB of CHR ROM in 2 KB and 1 KB banks and no "
                          "CHR RAM; the header declares ";
  EXPECT_EQ(refusal(boardHeader(48, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(48, 8, 128)), chr + "1048576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(48, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(48, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(boardHeader(48, 8, 16), {.prgRamBytes = 2048}),
            "TC0690 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(boardHeader(48, 8, 16), {.prgRamBytes = 16384}),
            "TC0690 carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(refusal(boardHeader(48, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "TC0690 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 48,
                                .alternativeNametables = true})),
            "TC0690 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string single =
      "TC0690 has no single-screen wiring; its mirroring register selects the two arrangements";
  EXPECT_EQ(refusal(boardHeader(48, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(boardHeader(48, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(boardNes2Header(48, 8, 16, 1)),
            "no submapper of mapper 48 is defined; the header names 1");
  EXPECT_EQ(refusal(boardHeader(48, 8, 16), {.submapper = 2}),
            "no submapper of mapper 48 is defined; the header names 2");
  const std::string unbuilt = refusal(boardHeader(255, 8, 16));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("33 (TC0190), 34 (BNROM), 48 (TC0690), 65 (H3001), 66 (GxROM)"),
            std::string::npos)
      << unbuilt;
}

// "iNES", bytes 4, 5, 6 and 8; "NES 2.0", byte 8; the overrides, nes-cartridge.md.
TEST(Tc0690Board, BoardForAcceptsEveryShape) {
  expectTc0690Accepted(boardHeader(48, 8, 16));
  expectTc0690Accepted(boardHeader(48, 8, 32));
  expectTc0690Accepted(boardHeader(48, 16, 32));
  expectTc0690Accepted(boardHeader(48, 8, 16, true));
  expectTc0690Accepted(boardHeader(48, 1, 1));
  expectTc0690Accepted(boardHeader(48, 32, 64));
  expectTc0690Accepted(boardHeader(48, 8, 16), {.prgRamBytes = 0});
  expectTc0690Accepted(boardHeader(48, 8, 16), {.mirroring = Mirroring::Vertical});
  expectTc0690Accepted(boardHeader(48, 8, 16), {.mirroring = Mirroring::Horizontal});
  expectTc0690Accepted(boardNes2Header(48, 8, 16, 0));
  expectTc0690Accepted(boardHeader(33, 8, 16), {.mapper = 48});
  expectTc0690Accepted(boardHeader(33, 8, 32), {.mapper = 48});
  expectTc0690Accepted(boardHeader(33, 16, 32), {.mapper = 48});
  EXPECT_TRUE(std::holds_alternative<Tc0190>(boardFor(cartridgeOf(boardHeader(33, 8, 16)))))
      << "the label builds the TC0190";

  const Cartridge bakushou = cartridgeOf(boardHeader(33, 16, 32), {.mapper = 48});
  EXPECT_EQ(bakushou.mapper, 48);
  EXPECT_EQ(bakushou.submapper, 0);
  EXPECT_EQ(bakushou.prgRom.size(), 262144u);
  EXPECT_EQ(bakushou.chrRom.size(), 262144u);
  EXPECT_EQ(bakushou.chrRamBytes, 0u);
  EXPECT_EQ(bakushou.prgRamBytes, 8192u);
  EXPECT_FALSE(bakushou.battery);
  EXPECT_EQ(bakushou.mirroring, Mirroring::Horizontal) << "the header's bit";
  const Cartridge captain = cartridgeOf(boardHeader(33, 8, 16), {.mapper = 48});
  EXPECT_EQ(captain.prgRom.size(), 131072u);
  EXPECT_EQ(captain.chrRom.size(), 131072u);
}

// "INES Mapper 048", Registers, PRG Setup, CHR Setup; "MMC3", IRQ enable.
TEST(Tc0690Board, PowerOnMapsBankZeroUnderTheFixedLastTwoWithVerticalMirroringAndTheCounterIdle) {
  const Tc0690 fresh{};
  EXPECT_EQ(fresh.prgBanks, (std::array<std::uint8_t, 2>{0, 0}));
  EXPECT_EQ(fresh.chrBanks, (std::array<std::uint8_t, 6>{}));
  EXPECT_FALSE(fresh.horizontalMirroring);
  EXPECT_EQ(fresh.irqLatch, 0);
  EXPECT_EQ(fresh.irqCounter, 0);
  EXPECT_EQ(fresh.irqDelay, 0);
  EXPECT_EQ(fresh.a12LowCycles, 0);
  EXPECT_FALSE(fresh.irqReload);
  EXPECT_FALSE(fresh.irqReloadBlocked);
  EXPECT_FALSE(fresh.irqEnabled);
  EXPECT_FALSE(fresh.irqFlag);
  EXPECT_FALSE(fresh.ppuA12);

  Rig rig = captainSaver();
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
  EXPECT_EQ(rig.chr(0x07FF), 0xFE);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  expectCiramEnables(rig);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_FALSE(irqAsserted(tc0690Of(rig)));
  EXPECT_EQ(audioLevel(tc0690Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  (void)rig.present(0x0000);
  cycles(rig, 100);
  EXPECT_EQ(tc0690Of(rig).a12LowCycles, 3);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0);
  EXPECT_EQ(tc0690Of(rig).irqDelay, 0);
  (void)rig.present(0x1000);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0) << "a reload of the latch's 0";
  EXPECT_TRUE(tc0690Of(rig).ppuA12);
  EXPECT_EQ(tc0690Of(rig).irqDelay, 0) << "the output disabled at power-on";
  EXPECT_FALSE(tc0690Of(rig).irqFlag);
  cycles(rig, 10);
  EXPECT_FALSE(tc0690Of(rig).irqFlag);

  Rig bakushou = bakushou3();
  EXPECT_EQ(bakushou.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(bakushou.read(0xE000), (CpuAnswer{true, 31}));
}

// "INES Mapper 048", Registers: "Range,Mask: $8000-FFFF, $E003", PRG Setup;
// "INES Mapper 033", Registers; "Mirroring", Memory Mirroring.
TEST(Tc0690Board, ThePrgSelectsBankUnderTheFixedLastTwoAndMoveNoMirroringBit) {
  Rig rig = bakushou3();
  rig.write(0x8000, 5);
  EXPECT_EQ(tc0690Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  rig.write(0x8001, 7);
  EXPECT_EQ(tc0690Of(rig).prgBanks[1], 7);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF8}));
  rig.write(0x8000, 0x3F);
  EXPECT_EQ(tc0690Of(rig).prgBanks[0], 63);
  EXPECT_EQ(rig.read(0x8000).second, 31) << "63 in 32";
  rig.write(0x8001, 0xFF);
  EXPECT_EQ(tc0690Of(rig).prgBanks[1], 63) << "bits 7-6 dropped";
  EXPECT_EQ(rig.read(0xA000).second, 31);
  rig.write(0x8000, 0x45);
  EXPECT_EQ(tc0690Of(rig).prgBanks[0], 5);
  EXPECT_FALSE(tc0690Of(rig).horizontalMirroring) << "the TC0190's bit is nothing here";
  EXPECT_EQ(lines(rig), kVerticalLines);
  rig.write(0x8000, 0xC5);
  EXPECT_EQ(tc0690Of(rig).prgBanks[0], 5);
  rig.write(0x9000, 6);
  EXPECT_EQ(tc0690Of(rig).prgBanks[0], 6) << "$9000 is $8000, the mask $E003";
  rig.write(0x8004, 8);
  EXPECT_EQ(tc0690Of(rig).prgBanks[0], 8) << "bits 12-2 not read";
  rig.write(0x9FFD, 9);
  EXPECT_EQ(tc0690Of(rig).prgBanks[1], 9) << "$9FFD is $8001";
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));

  Rig small(markedImage(boardHeader(48, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 0);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000).second, 1);
  small.write(0x8000, 2);
  EXPECT_EQ(small.read(0x8000).second, 0) << "bank 2 wraps in 2";
}

// "INES Mapper 048", Registers, CHR Setup; "INES Mapper 033", the note on the 2 KB banks: "do not
// drop the LSB", "the MSB of the register is implemented", "limited to the first 256 KiB";
// "Mirroring", Memory Mirroring.
TEST(Tc0690Board, TheTwoKilobyteRegistersKeepTheirWholeByte) {
  Rig rig = captainSaver();
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], 0);
  rig.write(0x8002, 5);
  EXPECT_EQ(tc0690Of(rig).chrBanks[0], 5);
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
  EXPECT_EQ(tc0690Of(rig).chrBanks[0], 255);
  EXPECT_EQ(rig.chr(0x0000), 126) << "255 in 64 is 63";
  EXPECT_EQ(rig.chr(0x0400), 127);
  rig.write(0xA000, 0xFF);
  EXPECT_EQ(rig.chr(0x1000), 127) << "255 in 128";
  rig.write(0xB002, 30);
  EXPECT_EQ(tc0690Of(rig).chrBanks[4], 30) << "$B002 is $A002";
  EXPECT_EQ(rig.chr(0x1800), 30);
  rig.write(0x9002, 7);
  EXPECT_EQ(tc0690Of(rig).chrBanks[0], 7) << "$9002 is $8002";
  EXPECT_EQ(rig.chr(0x0000), 14);

  Rig wide = wideChr();
  wide.write(0x8002, 0xFF);
  EXPECT_EQ(wide.chr(0x0000), 0xFE) << "2 KB bank 255 is 1 KB banks 510 and 511";
  EXPECT_EQ(wide.chr(0x0001), 1);
  EXPECT_EQ(wide.chr(0x0400), 0xFF);
  EXPECT_EQ(wide.chr(0x0401), 1);
  wide.write(0x8003, 0x80);
  EXPECT_EQ(wide.chr(0x0800), 0) << "bank 128, the register's bit 7";
  EXPECT_EQ(wide.chr(0x0801), 1);
  EXPECT_EQ(wide.chr(0x0C00), 1);
  EXPECT_EQ(wide.chr(0x0C01), 1);
  wide.write(0xA000, 0xFF);
  EXPECT_EQ(wide.chr(0x1000), 0xFF) << "the 1 KB registers reach the first 256 KB";
  EXPECT_EQ(wide.chr(0x1001), 0);
  wide.write(0xA003, 0);
  EXPECT_EQ(wide.chr(0x1C00), 0);
}

// "INES Mapper 048", Registers: "$E000: [.M.. ....] Mirroring 0 = Vert
// 1 = Horz", Notes: "mirroring on each is handled a bit differently"; "Mirroring", Vertical,
// Horizontal; "Cartridge connector", CIRAM A10 and /CE.
TEST(Tc0690Board, TheMirroringRegisterAtE000DrivesCiramA10) {
  Rig rig = captainSaver();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  expectCiramEnables(rig);
  rig.write(0xE000, 0x40);
  EXPECT_TRUE(tc0690Of(rig).horizontalMirroring);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(tc0690Of(rig).prgBanks, (std::array<std::uint8_t, 2>{0, 0}));
  expectCiramEnables(rig);
  rig.write(0xE000, 0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(lines(rig), kVerticalLines);
  rig.write(0xE000, 0xBF);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical) << "bits 7 and 5-0 dropped";
  EXPECT_FALSE(tc0690Of(rig).horizontalMirroring);
  EXPECT_EQ(lines(rig), kVerticalLines);
  rig.write(0xE000, 0x7F);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  rig.write(0xFFFC, 0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical) << "$FFFC is $E000";
  rig.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  const Tc0690 before = tc0690Of(rig);
  EXPECT_TRUE(rig.write(0xE001, 0));
  EXPECT_TRUE(rig.write(0xE002, 0));
  EXPECT_TRUE(rig.write(0xE003, 0));
  EXPECT_TRUE(rig.write(0xFFFF, 0xFF));
  EXPECT_EQ(tc0690Of(rig), before) << "$E001-$E003 land nowhere";
  rig.write(0x8000, 0x40);
  EXPECT_EQ(tc0690Of(rig).prgBanks[0], 0);
  EXPECT_TRUE(tc0690Of(rig).horizontalMirroring) << "the TC0190's bit is this chip's PRG register";
  EXPECT_EQ(lines(rig), kHorizontalLines);
  expectCiramEnables(rig);

  Rig beta(markedImage(boardHeader(48, 8, 16, true), 16, 128));
  EXPECT_EQ(lines(beta), kVerticalLines);
  beta.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(beta.board, beta.c), Mirroring::Horizontal)
      << "the header's bit not consulted";
}

// "INES Mapper 048", Registers, IRQs: "Writing $06 to the reload reg on this
// mapper would be like writing $F9 on MMC3", the register table; "MMC3", IRQ latch, IRQ reload,
// IRQ Specifics: "Sharp MMC3A-C: set bit 7 of the counter (OR $80)", IRQ disable, IRQ enable.
TEST(Tc0690Board, TheReloadIsWrittenInvertedAndTheClearSetsTheCountersBitSeven) {
  Rig rig = captainSaver();
  rig.write(0xC000, 0x06);
  EXPECT_EQ(tc0690Of(rig).irqLatch, 0xF9) << "the page's example";
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0);
  rig.write(0xC000, 0xFE);
  EXPECT_EQ(tc0690Of(rig).irqLatch, 1);
  rig.write(0xC000, 0xFF);
  EXPECT_EQ(tc0690Of(rig).irqLatch, 0);
  rig.write(0xC000, 0);
  EXPECT_EQ(tc0690Of(rig).irqLatch, 0xFF);
  rig.write(0xDFFC, 0xFE);
  EXPECT_EQ(tc0690Of(rig).irqLatch, 1) << "$DFFC is $C000";
  rig.write(0xC001, 0);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0x80);
  EXPECT_TRUE(tc0690Of(rig).irqReload);
  EXPECT_FALSE(tc0690Of(rig).irqReloadBlocked);
  EXPECT_FALSE(tc0690Of(rig).irqFlag);
  rig.write(0xC000, 0xF0);
  EXPECT_EQ(tc0690Of(rig).irqLatch, 0x0F);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0x80) << "the latch changes nothing until a reload";
  rig.write(0xC002, 0);
  EXPECT_TRUE(tc0690Of(rig).irqEnabled);
  EXPECT_FALSE(tc0690Of(rig).irqFlag) << "the enable raises nothing";
  EXPECT_EQ(tc0690Of(rig).irqDelay, 0);
  rig.write(0xC003, 0);
  EXPECT_FALSE(tc0690Of(rig).irqEnabled);
  EXPECT_FALSE(tc0690Of(rig).irqFlag);
  rig.write(0xC002, 0xFF);
  EXPECT_TRUE(tc0690Of(rig).irqEnabled) << "the byte unread";
  rig.write(0xDFFF, 0);
  EXPECT_FALSE(tc0690Of(rig).irqEnabled) << "$DFFF is $C003";
  rig.write(0xDFFD, 0x55);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0x80) << "$DFFD is $C001, the byte unread";
  EXPECT_TRUE(tc0690Of(rig).irqReload);
  cycles(rig, 50);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0x80) << "nothing clocks it";
  EXPECT_EQ(tc0690Of(rig).irqDelay, 0);
  EXPECT_FALSE(tc0690Of(rig).irqFlag);
}

// "MMC3", IRQ Specifics: "a rising edge after the line has remained low for three falling edges
// of M2", "on each rising edge of filtered A12, no matter what caused it"; "INES Mapper 048",
// IRQs: "exactly like MMC3's"; "Cartridge connector": the board sees every CPU cycle.
TEST(Tc0690Board, ARiseAfterThreeCyclesLowClocksTheCounter) {
  Rig rig = captainSaver();
  (void)rig.present(0x1000);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0) << "no cycle low at power-on";
  EXPECT_TRUE(tc0690Of(rig).ppuA12);
  arm(rig, 0xFA);
  EXPECT_EQ(tc0690Of(rig).irqLatch, 5);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 0x80);
  EXPECT_TRUE(tc0690Of(rig).irqReload);
  EXPECT_EQ(tc0690Of(rig).a12LowCycles, 0) << "the four writes with A12 high count nothing";
  (void)rig.present(0x0000);
  EXPECT_EQ(tc0690Of(rig).a12LowCycles, 0);
  EXPECT_FALSE(tc0690Of(rig).ppuA12);
  cycles(rig, 3);
  EXPECT_EQ(tc0690Of(rig).a12LowCycles, 3);
  (void)rig.present(0x1000);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 5) << "the reload";
  EXPECT_TRUE(tc0690Of(rig).irqReloadBlocked);
  (void)rig.present(0x0000);
  cycles(rig, 2);
  (void)rig.present(0x1000);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 5) << "two cycles low: no clock";
  (void)rig.present(0x0000);
  cycles(rig, 3);
  (void)rig.present(0x1800);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 4) << "a rise on any address with bit 12";
  (void)rig.present(0x1C00);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 4) << "high to high";
  (void)rig.present(0x0000);
  (void)rig.present(0x1000);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 4) << "no cycle low";
  (void)rig.present(0x0000);
  EXPECT_EQ(rig.read(0x2002), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x0000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(tc0690Of(rig).a12LowCycles, 3) << "every cycle counts, whatever its address";
  const auto [answered, pins] = rig.ppuRead(0x1000);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0) << "1 KB bank 0's first byte";
  EXPECT_EQ(tc0690Of(rig).irqCounter, 3) << "a strobe's presentation clocks it too";
  (void)rig.present(0x0000);
  EXPECT_EQ(tc0690Of(rig).a12LowCycles, 0);
  cycles(rig, 7);
  EXPECT_EQ(tc0690Of(rig).a12LowCycles, 3) << "held at three";
  (void)rig.present(0x1000);
  EXPECT_EQ(tc0690Of(rig).irqCounter, 2);
  EXPECT_FALSE(tc0690Of(rig).irqFlag);
  EXPECT_EQ(tc0690Of(rig).irqDelay, 0) << "the counter never at zero";
}

// "INES Mapper 048", IRQs: "about a 4 CPU cycle delay from the
// normal MMC3 IRQ time"; "MMC3", IRQ Specifics: Counter operation, Important points, the normal
// revision's IRQ on each scanline at a latch of $00; IRQ disable; IRQ enable.
TEST(Tc0690Board, TheCounterReloadsCountsDownAndRaisesTheOutputFourCyclesAfterTheClock) {
  Rig rig = captainSaver();
  const auto chip = [&rig]() -> const Tc0690& { return tc0690Of(rig); };
  arm(rig, 0xFD);
  EXPECT_EQ(chip().irqLatch, 2);
  EXPECT_EQ(chip().irqCounter, 0x80);
  EXPECT_TRUE(chip().irqEnabled);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 2);
  EXPECT_EQ(chip().irqDelay, 0);
  EXPECT_FALSE(chip().irqFlag);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 1);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqDelay, 4);
  EXPECT_FALSE(chip().irqFlag) << "the clock raises nothing on its own";
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  cycles(rig, 1);
  EXPECT_EQ(chip().irqDelay, 3);
  EXPECT_FALSE(chip().irqFlag);
  cycles(rig, 1);
  EXPECT_EQ(chip().irqDelay, 2);
  cycles(rig, 1);
  EXPECT_EQ(chip().irqDelay, 1);
  EXPECT_FALSE(chip().irqFlag);
  cycles(rig, 1);
  EXPECT_EQ(chip().irqDelay, 0);
  EXPECT_TRUE(chip().irqFlag) << "the fourth cycle after the clock";
  EXPECT_TRUE(irqAsserted(chip()));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 10);
  EXPECT_TRUE(chip().irqFlag) << "held";
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 2) << "a reload at zero";
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_EQ(chip().irqDelay, 0) << "no trip, the counter 2";
  rig.write(0xC003, 0);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_FALSE(chip().irqEnabled);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 1);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqDelay, 0) << "disabled: the counter runs and trips nothing";
  cycles(rig, 4);
  EXPECT_FALSE(chip().irqFlag);
  rig.write(0xC002, 0);
  EXPECT_TRUE(chip().irqEnabled);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqDelay, 0) << "the enable raises nothing at a counter of zero";
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 2) << "the reload";
  EXPECT_EQ(chip().irqDelay, 0);
  rig.write(0xC000, 0xFF);
  EXPECT_EQ(chip().irqLatch, 0);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 1);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqDelay, 4);
  cycles(rig, 4);
  EXPECT_TRUE(chip().irqFlag);
  acknowledge(rig);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_TRUE(chip().irqEnabled);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0) << "a reload of 0";
  EXPECT_EQ(chip().irqDelay, 4) << "every clock at zero trips";
  cycles(rig, 3);
  EXPECT_EQ(chip().irqDelay, 1);
  EXPECT_FALSE(chip().irqFlag);
  cycles(rig, 1);
  EXPECT_TRUE(chip().irqFlag);

  // The restart: a second clock on the way starts the count over.
  acknowledge(rig);
  clockByA12(rig);
  EXPECT_EQ(chip().irqDelay, 4);
  (void)rig.present(0x0000);
  cycles(rig, 3);
  EXPECT_EQ(chip().irqDelay, 1);
  EXPECT_FALSE(chip().irqFlag);
  (void)rig.present(0x1000);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqDelay, 4) << "started over";
  EXPECT_FALSE(chip().irqFlag);
  cycles(rig, 1);
  EXPECT_EQ(chip().irqDelay, 3);
  EXPECT_FALSE(chip().irqFlag);
  cycles(rig, 3);
  EXPECT_EQ(chip().irqDelay, 0);
  EXPECT_TRUE(chip().irqFlag);

  acknowledge(rig);
  rig.write(0xC001, 0);
  EXPECT_EQ(chip().irqCounter, 0x80);
  EXPECT_TRUE(chip().irqReload);
  EXPECT_FALSE(chip().irqFlag);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0) << "the reload of 0";
  EXPECT_EQ(chip().irqDelay, 4);
  cycles(rig, 4);
  EXPECT_TRUE(chip().irqFlag);
}

// "INES Mapper 048", Registers: "$C003: IRQ Acknowledge", IRQs: $C003 the MMC3's $E000;
// "MMC3", IRQ disable: "disable MMC3 interrupts AND acknowledge any pending interrupts"; the
// infobox: IRQ Yes; "Cartridge connector", /IRQ.
TEST(Tc0690Board, TheAcknowledgeClearsTheOutputAndATripOnItsWay) {
  Rig rig = captainSaver();
  const auto chip = [&rig]() -> const Tc0690& { return tc0690Of(rig); };
  arm(rig, 0xFE);
  EXPECT_EQ(chip().irqLatch, 1);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 1);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqDelay, 4);
  cycles(rig, 2);
  EXPECT_EQ(chip().irqDelay, 2);
  EXPECT_FALSE(chip().irqFlag);
  rig.write(0xC003, 0);
  EXPECT_EQ(chip().irqDelay, 0);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_FALSE(chip().irqEnabled);
  cycles(rig, 6);
  EXPECT_FALSE(chip().irqFlag) << "the trip on its way cleared with the output";
  EXPECT_EQ(chip().irqDelay, 0);
  rig.write(0xC002, 0);
  EXPECT_TRUE(chip().irqEnabled);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 1) << "the reload at zero";
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqDelay, 4);
  cycles(rig, 4);
  EXPECT_TRUE(chip().irqFlag);
  for (int i = 0; i < 10; ++i) {
    clockByA12(rig);
    EXPECT_TRUE(chip().irqFlag) << "a latch of 1 reloads and trips in turn; the output holds";
  }
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_TRUE(chip().irqFlag);
  rig.write(0xC002, 0);
  EXPECT_TRUE(chip().irqFlag);
  rig.write(0xC001, 0);
  EXPECT_TRUE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 0x80);
  rig.write(0xC000, 0xFE);
  EXPECT_TRUE(chip().irqFlag);
  rig.write(0xC003, 0);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_FALSE(irqAsserted(chip()));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(chip().irqDelay, 0);
}

// "MMC3", IRQ Specifics: $C001 sets the counter above 127 and the reload flag, which,
// found set at a clock, "will be cleared and cannot be set again until the next 'clock'", the
// $C001 reload glitch; $C000 is used only when the counter is reloaded; blargg's mmc3_test
// readme, MMC3 Operation; "INES Mapper 048", Registers: "$C001: IRQ Clear".
TEST(Tc0690Board, TheReloadFlagArmsOnceUntilTheNextClock) {
  Rig rig = captainSaver();
  const auto chip = [&rig]() -> const Tc0690& { return tc0690Of(rig); };
  arm(rig, 0xFA);
  clockByA12(rig);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 4);
  rig.write(0xC001, 0);
  EXPECT_EQ(chip().irqCounter, 0x84);
  EXPECT_TRUE(chip().irqReload);
  EXPECT_FALSE(chip().irqReloadBlocked);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 5);
  EXPECT_FALSE(chip().irqReload);
  EXPECT_TRUE(chip().irqReloadBlocked);
  rig.write(0xC001, 0);
  EXPECT_EQ(chip().irqCounter, 0x85);
  EXPECT_FALSE(chip().irqReload) << "blocked";
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 0x84);
  EXPECT_FALSE(chip().irqReloadBlocked);
  rig.write(0xC001, 0);
  EXPECT_TRUE(chip().irqReload);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 5);
  rig.write(0xC000, 0xF6);
  EXPECT_EQ(chip().irqLatch, 9);
  EXPECT_EQ(chip().irqCounter, 5);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 4) << "the latch changes nothing until a reload";
  rig.write(0xC001, 0);
  clockByA12(rig);
  EXPECT_EQ(chip().irqCounter, 9);
}

// "INES Mapper 048", Registers.
TEST(Tc0690Board, TheBoardIsAValue) {
  EXPECT_EQ(Tc0690{}, Tc0690{});
  EXPECT_NE((Tc0690{.prgBanks = {1, 0}}), Tc0690{});
  EXPECT_NE((Tc0690{.prgBanks = {0, 1}}), Tc0690{});
  EXPECT_NE((Tc0690{.chrBanks = {0, 0, 0, 0, 0, 1}}), Tc0690{});
  EXPECT_NE(Tc0690{.horizontalMirroring = true}, Tc0690{});
  EXPECT_NE(Tc0690{.irqLatch = 1}, Tc0690{});
  EXPECT_NE(Tc0690{.irqCounter = 1}, Tc0690{});
  EXPECT_NE(Tc0690{.irqReload = true}, Tc0690{});
  EXPECT_NE(Tc0690{.irqReloadBlocked = true}, Tc0690{});
  EXPECT_NE(Tc0690{.irqEnabled = true}, Tc0690{});
  EXPECT_NE(Tc0690{.irqDelay = 1}, Tc0690{});
  EXPECT_NE(Tc0690{.irqFlag = true}, Tc0690{});
  EXPECT_NE(Tc0690{.ppuA12 = true}, Tc0690{});
  EXPECT_NE(Tc0690{.a12LowCycles = 1}, Tc0690{});
  EXPECT_TRUE(irqAsserted(Tc0690{.irqFlag = true}));
  EXPECT_FALSE(irqAsserted(Tc0690{.irqDelay = 2})) << "a trip on its way is not the output";
  EXPECT_FALSE(irqAsserted(Tc0690{}));
  EXPECT_EQ(audioLevel(Tc0690{}), 0);

  Rig rig = captainSaver();
  rig.write(0x8000, 5);
  rig.write(0xE000, 0x40);
  rig.write(0x8002, 9);
  rig.write(0xC000, 0xFD);
  rig.write(0xC001, 0);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  ASSERT_TRUE(std::holds_alternative<Tc0690>(copy));
  const Tc0690& held = tc0690Of(copy);
  EXPECT_EQ(held.prgBanks[0], 5);
  EXPECT_TRUE(held.horizontalMirroring);
  EXPECT_EQ(held.chrBanks[0], 9);
  EXPECT_EQ(held.irqLatch, 2);
  EXPECT_EQ(held.irqCounter, 0x80);
  EXPECT_TRUE(held.irqReload);
}

// ---- Tc0690Machine ----

// "INES Mapper 048", IRQs, the register table; "MMC3",
// IRQ Specifics: a $2006 write clocks the counter like any rise of A12; "PPU scrolling", $2006
// second write; "CPU interrupts", Detailed interrupt behavior; "APU Frame Counter", bit 6; "PPU
// power up state": a Famicom's PPU takes the writes from the first cycle.
TEST(Tc0690Machine, TheInterruptReachesTheCpuLaterThanAnMmc3sOnTheSameProgram) {
  ASSERT_EQ(kTc0690IrqProgram.size(), 36u);
  ASSERT_EQ(kMmc3IrqProgram.size(), 36u);
  Nes t(NesConfig{.rom = tc0690IrqImage(), .console = Console::Famicom});
  const auto chip = [&t]() -> const Tc0690& { return tc0690Of(t.state().board); };
  stepCycles(t, 27);
  EXPECT_EQ(chip().irqLatch, 1);
  EXPECT_EQ(chip().irqCounter, 0x80);
  EXPECT_TRUE(chip().irqReload);
  EXPECT_FALSE(chip().irqReloadBlocked);
  EXPECT_TRUE(chip().irqEnabled);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqDelay, 0);
  EXPECT_FALSE(chip().ppuA12);
  EXPECT_EQ(chip().a12LowCycles, 3);
  stepCycles(t, 49 - 27);
  EXPECT_EQ(chip().irqCounter, 0x80);
  EXPECT_FALSE(chip().ppuA12);
  stepCycles(t, 1);  // 50
  EXPECT_EQ(chip().irqCounter, 1) << "the first clock, the reload";
  EXPECT_FALSE(chip().irqReload);
  EXPECT_TRUE(chip().irqReloadBlocked);
  EXPECT_TRUE(chip().ppuA12);
  EXPECT_EQ(chip().irqDelay, 0);
  stepCycles(t, 62 - 50);
  EXPECT_TRUE(chip().ppuA12);
  stepCycles(t, 1);  // 63
  EXPECT_FALSE(chip().ppuA12);
  EXPECT_EQ(chip().a12LowCycles, 1);
  stepCycles(t, 65 - 63);
  EXPECT_EQ(chip().a12LowCycles, 3);
  stepCycles(t, 72 - 65);
  EXPECT_EQ(chip().irqCounter, 1);
  EXPECT_EQ(chip().irqDelay, 0);
  stepCycles(t, 1);  // 73
  EXPECT_EQ(chip().irqCounter, 0) << "the second clock, a trip";
  EXPECT_EQ(chip().irqDelay, 3);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_FALSE(boardIrqAsserted(t.state().board));
  stepCycles(t, 75 - 73);
  EXPECT_EQ(chip().irqDelay, 1);
  EXPECT_FALSE(chip().irqFlag);
  stepCycles(t, 1);  // 76
  EXPECT_EQ(chip().irqDelay, 0);
  EXPECT_TRUE(chip().irqFlag) << "three cycles after the MMC3's";
  EXPECT_TRUE(boardIrqAsserted(t.state().board));
  stepCycles(t, 84 - 76);
  EXPECT_EQ(t.state().ram[0x10], 0);
  EXPECT_EQ(t.state().cpu.pc, 0xE100);
  stepCycles(t, 88 - 84);
  EXPECT_EQ(t.state().ram[0x10], 0);
  stepCycles(t, 1);  // 89
  EXPECT_EQ(t.state().ram[0x10], 1) << "INC's write";
  stepCycles(t, 92 - 89);
  EXPECT_TRUE(chip().irqFlag);
  stepCycles(t, 1);  // 93
  EXPECT_FALSE(chip().irqFlag) << "the acknowledging store";
  EXPECT_FALSE(chip().irqEnabled);
  EXPECT_EQ(chip().irqDelay, 0);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqLatch, 1);
  (void)t.run(kFrame);
  EXPECT_EQ(t.state().ram[0x10], 1);
  EXPECT_GE(t.state().cpu.pc, 0xE105);
  EXPECT_LE(t.state().cpu.pc, 0xE107);
  EXPECT_FALSE(chip().irqFlag);
  EXPECT_EQ(chip().irqCounter, 0);
  EXPECT_EQ(chip().irqDelay, 0);

  Nes m(NesConfig{.rom = mmc3IrqImage(), .console = Console::Famicom});
  const auto mmc3 = [&m]() -> const Mmc3& { return mmc3Of(m.state().board); };
  stepCycles(m, 27);
  EXPECT_EQ(mmc3().irqLatch, 1);
  EXPECT_EQ(mmc3().irqCounter, 0x80);
  EXPECT_TRUE(mmc3().irqReload);
  EXPECT_TRUE(mmc3().irqEnabled);
  EXPECT_FALSE(mmc3().irqFlag);
  stepCycles(m, 50 - 27);
  EXPECT_EQ(mmc3().irqCounter, 1);
  stepCycles(m, 72 - 50);
  EXPECT_EQ(mmc3().irqCounter, 1);
  EXPECT_FALSE(mmc3().irqFlag);
  stepCycles(m, 1);  // 73
  EXPECT_EQ(mmc3().irqCounter, 0);
  EXPECT_TRUE(mmc3().irqFlag) << "the MMC3 raises its output in the clocking dot";
  EXPECT_TRUE(boardIrqAsserted(m.state().board));
  stepCycles(m, 82 - 73);
  EXPECT_EQ(m.state().ram[0x10], 0);
  EXPECT_EQ(m.state().cpu.pc, 0xE100);
  stepCycles(m, 87 - 82);
  EXPECT_EQ(m.state().ram[0x10], 1) << "INC's write";
  stepCycles(m, 90 - 87);
  EXPECT_TRUE(mmc3().irqFlag);
  stepCycles(m, 1);  // 91
  EXPECT_FALSE(mmc3().irqFlag);
  EXPECT_FALSE(mmc3().irqEnabled);
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[0x10], 1);
  EXPECT_GE(m.state().cpu.pc, 0xE105);
  EXPECT_LE(m.state().cpu.pc, 0xE107);
}

// "INES Mapper 048", IRQs; "MMC3", IRQ Specifics: Regarding PPU A12, with the sprites' patterns at
// $1000 and the background's at $0000 the counter clocked once a line; blargg's mmc3_test,
// 2-details test 7: 241 clocks a frame; "APU Frame Counter": the interrupt inhibit flag.
TEST(Tc0690Machine, TheSpriteFetchesClockTheCounterOnceALine) {
  const Bytes program{
      0x78,                          // SEI
      0xA9, 0x40, 0x8D, 0x17, 0x40,  // LDA #$40; STA $4017: the frame interrupt inhibited
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0x2C, 0x02, 0x20, 0x10, 0xFB,  // BIT $2002; BPL -5
      0xA9, 0x88, 0x8D, 0x00, 0x20,  // LDA #$88; STA $2000: NMI on, sprites at $1000
      0xA9, 0x18, 0x8D, 0x01, 0x20,  // LDA #$18; STA $2001: rendering on
      0xA9, 0xFF,                    // LDA #$FF: the latch 0 written inverted
      0x8D, 0x00, 0xC0,              // STA $C000
      0x8D, 0x01, 0xC0,              // STA $C001
      0x8D, 0x02, 0xC0,              // STA $C002
      0x58,                          // CLI
      0x4C, 0x26, 0xE0,              // JMP $E026
  };
  const Bytes nmi{
      0xE6, 0x20, 0xA5, 0x20, 0xC9, 0x01, 0xD0, 0x08,  // INC $20; LDA $20; CMP #1; BNE +8
      0xA5, 0x10, 0x85, 0x12, 0xA5, 0x11, 0x85, 0x13,  // the count to $12-$13
      0xA5, 0x20, 0xC9, 0x02, 0xD0, 0x0B,              // LDA $20; CMP #2; BNE +11
      0xA5, 0x10, 0x85, 0x14, 0xA5, 0x11, 0x85, 0x15,  // the count to $14-$15
      0x8D, 0x03, 0xC0,                                // STA $C003
      0x40,                                            // RTI
  };
  const Bytes irq{
      0xE6, 0x10, 0xD0, 0x02, 0xE6, 0x11,  // INC $10; BNE +2; INC $11
      0x8D, 0x03, 0xC0, 0x8D, 0x02, 0xC0,  // STA $C003; STA $C002
      0x40,                                // RTI
  };
  const Bytes image = programImage(boardHeader(48, 2, 1), 4, program, 0xE100, 0xE200, nmi, irq);
  Nes m(NesConfig{.rom = image});
  (void)m.run(8 * kFrame);
  EXPECT_EQ(m.state().ram[0x12], 0xF1);
  EXPECT_EQ(m.state().ram[0x13], 0x00);
  EXPECT_EQ(m.state().ram[0x14], 0xE2);
  EXPECT_EQ(m.state().ram[0x15], 0x01);
  EXPECT_GE(m.state().ram[0x20], 2);
  const Tc0690& chip = tc0690Of(m.state().board);
  EXPECT_EQ(chip.irqLatch, 0);
  EXPECT_FALSE(chip.irqEnabled);
  EXPECT_FALSE(chip.irqFlag);
}

// "Cartridge connector", the pin list: no reset line reaches the board.
TEST(Tc0690Machine, ASnapshotCarriesTheChipAResetKeepsThePendingInterruptAndATc0190sIsRefused) {
  Nes a(NesConfig{.rom = tc0690MaskedImage(), .console = Console::Famicom});
  stepCycles(a, 76);
  EXPECT_TRUE(tc0690Of(a.state().board).irqFlag);
  EXPECT_EQ(a.state().ram[0x10], 0) << "the interrupt never taken, I set";
  (void)a.run(4 * kFrame);
  EXPECT_TRUE(tc0690Of(a.state().board).irqFlag);
  EXPECT_EQ(a.state().ram[0x10], 0);
  EXPECT_GE(a.state().cpu.pc, 0xE011);
  EXPECT_LE(a.state().cpu.pc, 0xE023);
  const NesState snapshot = a.state();

  Nes b(NesConfig{.rom = tc0690MaskedImage(), .console = Console::Famicom});
  b.restore(snapshot);
  EXPECT_EQ(b.state(), a.state());
  EXPECT_TRUE(boardIrqAsserted(b.state().board));
  stepCycles(a, 23);
  stepCycles(b, 23);
  EXPECT_EQ(b.state(), a.state());
  const Tc0690 running = tc0690Of(a.state().board);
  a.reset();
  EXPECT_EQ(tc0690Of(a.state().board), running) << "no reset line reaches it";
  EXPECT_TRUE(boardIrqAsserted(a.state().board));

  Nes c(NesConfig{.rom = tc0690IrqImage(), .console = Console::Famicom});
  (void)c.run(3 * kFrame);
  Nes c2(NesConfig{.rom = tc0690IrqImage(), .console = Console::Famicom});
  stepCycles(c2, 1000);
  (void)c2.run(3 * kFrame - 12000);
  EXPECT_EQ(c2.state(), c.state());

  Nes t(NesConfig{.rom = tc0190Image()});
  EXPECT_TRUE(std::holds_alternative<Tc0190>(t.state().board));
  Nes d(NesConfig{.rom = tc0190Image(), .mapper = 48});
  ASSERT_TRUE(std::holds_alternative<Tc0690>(d.state().board)) << "the override on the label";
  (void)d.run(kFrame);
  EXPECT_EQ(tc0690Of(d.state().board), Tc0690{.a12LowCycles = 3})
      << "the idle loop writes nothing; A12 stays low and the filter's count stands at three";
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(t, snapshot), refused);
  EXPECT_EQ(restoreRefusal(a, t.state()), refused);
  EXPECT_EQ(restoreRefusal(d, t.state()), refused);
  EXPECT_EQ(restoreRefusal(t, d.state()), refused);
}

}  // namespace
