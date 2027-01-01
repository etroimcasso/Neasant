#include "neasant/apu/apu.h"
#include "neasant/mappers/vrc7.h"
#include "neasant/mappers/vrc_irq.h"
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

// The VRC7 on the pins and on the machine: the three wirings' registers, the banking over CHR ROM
// and CHR RAM, the control register, the interrupt unit written whole, the two sound ports with
// the chip's waits and the reset bit, the sound core sample by sample, its tables, envelopes,
// modulation, oscillators and test bits, and the level into a Famicom's output. Each case names
// the NESdev wiki page and section, or the manual's section, it is read from: "VRC7", "VRC7
// audio", "VRC IRQ", "NES 2.0 submappers", "APU Mixer", "Cartridge connector", "iNES", "NES 2.0",
// "CPU interrupts", "APU Frame Counter" and Yamaha's "YM2413 Application Manual".

namespace {

using neasant::ApuFilter;
using neasant::ApuState;
using neasant::apuMix;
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
using neasant::kOpllPatches;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::Opll;
using neasant::OpllChannel;
using neasant::OpllOperator;
using neasant::OpllStage;
using neasant::PpuPins;
using neasant::Region;
using neasant::Vrc7;
using neasant::VrcIrq;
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
using Frames = std::vector<std::int16_t>;
using Patch = std::array<std::uint8_t, 8>;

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
Header vrcHeader(std::uint8_t mapper, std::uint8_t prgUnits, std::uint8_t chrUnits,
                 bool vertical = false, bool battery = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = mapper,
                     .verticalMirroring = vertical,
                     .battery = battery});
}

// A NES 2.0 header naming `mapper` with the submapper, the RAM shifts and the battery named.
Header vrcNes2Header(std::uint16_t mapper, std::uint16_t prgUnits, std::uint16_t chrUnits,
                     std::uint8_t submapper, std::uint8_t prgRamShift = 0,
                     std::uint8_t prgNvramShift = 0, bool battery = false, bool vertical = false,
                     std::uint8_t chrRamShift = 0) {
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

NesConfig famicom(const Bytes& image) {
  return NesConfig{.rom = image, .console = Console::Famicom};
}

const Vrc7& vrc7Of(const Board& board) {
  return std::get<Vrc7>(board);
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

const Vrc7& vrc7Of(const Rig& rig) {
  return vrc7Of(rig.board);
}

const Opll& opllOf(const Rig& rig) {
  return vrc7Of(rig).opll;
}

const OpllOperator& carrier(const Rig& rig, std::size_t channel) {
  return opllOf(rig).channels[channel].carrier;
}

const OpllOperator& modulator(const Rig& rig, std::size_t channel) {
  return opllOf(rig).channels[channel].modulator;
}

std::int16_t level(const Rig& rig) {
  return audioLevel(vrc7Of(rig));
}

// The library's shapes the cases run on. Lagrange Point: 512 KB of PRG ROM as 64 marked 8 KB
// banks, no CHR ROM so 8 KB of CHR RAM, horizontal, 8 KB of battery RAM; submapper 0, or 2, the
// board reading line 4 alone. Tiny Toon Adventures 2: 128 KB of PRG ROM as 16 banks, 128 KB of
// CHR ROM as 128 banks, the inferred 8 KB of PRG RAM; submapper 0, or 1, the board reading line 3
// alone with no resonator.
Rig lagrange() {
  return Rig(markedImage(vrcHeader(85, 32, 0, false, true), 64, 0));
}
Rig lagrangeA() {
  return Rig(markedImage(vrcHeader(85, 32, 0, false, true), 64, 0), {.submapper = 2});
}
Rig tinyToon() {
  return Rig(markedImage(vrcHeader(85, 8, 16), 16, 128));
}
Rig tinyToonB() {
  return Rig(markedImage(vrcHeader(85, 8, 16), 16, 128), {.submapper = 1});
}

// `n` CPU presentations, each a read of $0000, which the board leaves alone.
void cycles(Rig& rig, long n) {
  for (long i = 0; i < n; ++i) EXPECT_EQ(rig.read(0x0000), (CpuAnswer{false, 0x5A}));
}

// Presentations up to and including P`p`.
void cyclesTo(Rig& rig, long p) {
  ASSERT_LE(rig.presented, p);
  cycles(rig, p - rig.presented);
}

// `n` samples' worth of presentations, 36 each.
void samples(Rig& rig, long n) {
  cycles(rig, 36 * n);
}

// A write to the sound core's register through the two ports: the address port, six
// presentations, the data port, forty-two more; fifty presentations in all, the data landing at
// the eighth.
void poke(Rig& rig, std::uint8_t reg, std::uint8_t value) {
  rig.write(0x9010, reg);
  cycles(rig, 6);
  rig.write(0x9030, value);
  cycles(rig, 42);
}

// The eight custom patch registers, $00 to $07, through the ports.
void patchPokes(Rig& rig, const Patch& bytes) {
  for (std::size_t r = 0; r < bytes.size(); ++r) {
    poke(rig, static_cast<std::uint8_t>(r), bytes[r]);
  }
}

// A custom patch whose modulator never leaves silence (MUL 1, attack 0) and whose carrier is
// sustained at MUL 1 with attack 15 and decay 15, sustain level 0, release 0.
constexpr Patch kSilentModulator{0x01, 0x21, 0x3F, 0x00, 0x00, 0xFF, 0x00, 0x00};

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

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A board built for `header` under `overrides` holds a VRC7 at power-on.
void expectVrc7Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Vrc7>(board));
  EXPECT_EQ(std::get<Vrc7>(board), Vrc7{});
}

// The interrupt program: the frame interrupt inhibited; the latch 0 through $E010; the control
// $07 through $F000, A, E and M set; CLI; a jump to itself at $E010. Its handler: INC $05; a
// store to $F010, the acknowledge; RTI.
const Bytes kIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D, 0x10, 0xE0,
                        0xA9, 0x07, 0x8D, 0x00, 0xF0, 0x58, 0x4C, 0x10, 0xE0};
const Bytes kIrqHandler{0xE6, 0x05, 0x8D, 0x10, 0xF0, 0x40};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes irqImage() {
  return programImage(vrcHeader(85, 8, 16), 16, kIrqProgram, kIrqHandler);
}
Bytes vrc6Image() {
  return programImage(vrcHeader(24, 8, 16), 16, kIdleProgram);
}

// The 28 program bytes of one write through the ports: LDA #reg, STA $9010, LDA #value, STA
// $9030, then eighteen NOPs, so the data write falls six cycles after the address write and the
// next address write forty-two after the data write.
Bytes pokeBytes(std::uint8_t reg, std::uint8_t value) {
  Bytes bytes{0xA9, reg, 0x8D, 0x10, 0x90, 0xA9, value, 0x8D, 0x30, 0x90};
  bytes.insert(bytes.end(), 18, 0xEA);
  return bytes;
}

// The note program: the frame interrupt inhibited; the silent-modulator patch, instrument 0 at
// volume 0, F-number 256 and block 4 keyed on, through eleven writes; a jump to itself at $E139.
Bytes famicomProgram() {
  Bytes program{0xA9, 0x40, 0x8D, 0x17, 0x40};
  const std::array<std::pair<std::uint8_t, std::uint8_t>, 11> writes{{
      {0x00, 0x01},
      {0x01, 0x21},
      {0x02, 0x3F},
      {0x03, 0x00},
      {0x04, 0x00},
      {0x05, 0xFF},
      {0x06, 0x00},
      {0x07, 0x00},
      {0x30, 0x00},
      {0x10, 0x00},
      {0x20, 0x19},
  }};
  for (const auto& [reg, value] : writes) {
    const Bytes bytes = pokeBytes(reg, value);
    program.insert(program.end(), bytes.begin(), bytes.end());
  }
  program.insert(program.end(), {0x4C, 0x39, 0xE1});
  return program;
}

Bytes noteImage() {
  return programImage(vrcHeader(85, 8, 16), 16, famicomProgram());
}

// ---- Vrc7Board ----

// "VRC7", the infobox, Banks, Registers; "NES 2.0 submappers", 085; "iNES", Flags 6; "NES 2.0",
// byte 8.
TEST(Vrc7Board, BoardForRefusals) {
  const std::string prg =
      "VRC7 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(vrcHeader(85, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(vrcHeader(85, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(vrcHeader(85, 64, 16)), prg + "1048576 bytes");
  const std::string chr =
      "VRC7 carries 8 to 256 KB of CHR, ROM or RAM, in 1 KB banks; the header declares ";
  EXPECT_EQ(refusal(vrcHeader(85, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 1), {.chrRamBytes = 8192}),
            chr + "8192 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 0), {.chrRamBytes = 4096}),
            chr + "0 bytes of CHR ROM and 4096 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 0), {.chrRamBytes = 0}),
            chr + "0 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 16), {.prgRamBytes = 2048}),
            "VRC7 carries 8 KB of PRG RAM or none; the header declares 2048 bytes");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 16), {.prgRamBytes = 16384}),
            "VRC7 carries 8 KB of PRG RAM or none; the header declares 16384 bytes");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "VRC7 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 85,
                                .alternativeNametables = true})),
            "VRC7 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  EXPECT_EQ(refusal(vrcNes2Header(85, 8, 16, 3)), "submapper 3 is not one of mapper 85's");
  EXPECT_EQ(refusal(vrcHeader(85, 8, 16), {.submapper = 15}),
            "submapper 15 is not one of mapper 85's");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("73 (VRC3), 75 (VRC1), 76 (NAMCOT-3446), 77 (Irem 74161), "
                         "78 (Holy Diver, Cosmo Carrier), 80 (X1-005), 82 (X1-017), 85 (VRC7), "
                         "86 (JF-13), 87 (J87), "
                         "88 (Namco 108, 128 KB CHR), 89 (Sunsoft-2, Sunsoft-3 board), "
                         "92 (JF-17, the bank at $C000), 93 (Sunsoft-2, Sunsoft-3R board), "
                         "95 (NAMCOT-3425), 97 (TAM-S1), 105 (NES-EVENT)"),
            std::string::npos)
      << unbuilt;
}

// "VRC7", the infobox; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8, 10 and 11.
TEST(Vrc7Board, BoardForAcceptsEveryShape) {
  expectVrc7Accepted(vrcHeader(85, 32, 0, false, true));
  expectVrc7Accepted(vrcHeader(85, 8, 16));
  expectVrc7Accepted(vrcHeader(85, 32, 0, false, true), {.submapper = 1});
  expectVrc7Accepted(vrcHeader(85, 32, 0, false, true), {.submapper = 2});
  expectVrc7Accepted(vrcHeader(85, 8, 16), {.submapper = 1});
  expectVrc7Accepted(vrcHeader(85, 8, 16), {.submapper = 2});
  expectVrc7Accepted(vrcNes2Header(85, 8, 16, 1));
  expectVrc7Accepted(vrcNes2Header(85, 8, 16, 2));
  expectVrc7Accepted(vrcNes2Header(85, 32, 0, 2, 0, 7, true, false, 7));
  expectVrc7Accepted(vrcHeader(85, 1, 1));
  expectVrc7Accepted(vrcHeader(85, 8, 32));
  expectVrc7Accepted(vrcHeader(85, 8, 0), {.chrRamBytes = 32768});
  expectVrc7Accepted(vrcHeader(85, 8, 16), {.prgRamBytes = 0});
  expectVrc7Accepted(vrcHeader(85, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectVrc7Accepted(vrcHeader(85, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectVrc7Accepted(vrcHeader(85, 8, 16), {.mirroring = Mirroring::Vertical});

  const Cartridge lagrangePoint = cartridgeOf(vrcHeader(85, 32, 0, false, true));
  EXPECT_EQ(lagrangePoint.mapper, 85);
  EXPECT_EQ(lagrangePoint.submapper, 0);
  EXPECT_EQ(lagrangePoint.prgRom.size(), 524288u);
  EXPECT_EQ(lagrangePoint.chrRom.size(), 0u);
  EXPECT_EQ(lagrangePoint.chrRamBytes, 8192u);
  EXPECT_EQ(lagrangePoint.prgRamBytes, 8192u);
  EXPECT_TRUE(lagrangePoint.battery);
  EXPECT_EQ(lagrangePoint.mirroring, Mirroring::Horizontal);
  const Cartridge tinyToonCartridge = cartridgeOf(vrcHeader(85, 8, 16));
  EXPECT_EQ(tinyToonCartridge.prgRom.size(), 131072u);
  EXPECT_EQ(tinyToonCartridge.chrRom.size(), 131072u);
  EXPECT_EQ(tinyToonCartridge.chrRamBytes, 0u);
  EXPECT_EQ(tinyToonCartridge.prgRamBytes, 8192u);
  EXPECT_FALSE(tinyToonCartridge.battery);
}

// "VRC7", Banks, Nametable Arrangement Control; "VRC7 audio", Audio Reset. Every register is 0 at
// power-on, the page giving no value.
TEST(Vrc7Board, PowerOnMapsBankZeroUnderTheFixedLastWithTheRamDisabled) {
  const Vrc7 chip{};
  for (const std::uint8_t bank : chip.prgBanks) EXPECT_EQ(bank, 0);
  for (const std::uint8_t bank : chip.chrBanks) EXPECT_EQ(bank, 0);
  EXPECT_EQ(chip.nametable, 0);
  EXPECT_FALSE(chip.audioReset);
  EXPECT_FALSE(chip.prgRamEnabled);
  EXPECT_EQ(chip.audioRegister, 0);
  EXPECT_EQ(chip.audioBusy, 0);
  EXPECT_EQ(chip.opll, Opll{});
  EXPECT_EQ(chip.irq, VrcIrq{});

  Rig rig = lagrange();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 63}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xC0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 1).first);
  EXPECT_EQ(rig.chrRam[0], 1);
  EXPECT_EQ(rig.chr(0x0000), 1);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(level(rig), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig toon = tinyToon();
  EXPECT_EQ(toon.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(toon.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(toon.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(toon.chr(0x0000), 0);
  EXPECT_EQ(toon.chr(0x0001), 0);
  EXPECT_EQ(toon.chr(0x03FF), 0xFF);
  EXPECT_EQ(toon.chr(0x1C00), 0);
}

// "VRC7", Registers and its two boards, PRG Select 1, CHR Select 0…7's table, IRQ Control; "NES
// 2.0 submappers", 085. Under submapper 0 either line is the register line.
TEST(Vrc7Board, TheThreeWiringsReadAddressLinesThreeAndFour) {
  {
    Rig rig = lagrange();
    rig.write(0x8010, 5);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 5);
    rig.write(0x8008, 6);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 6);
    rig.write(0x8000, 7);
    EXPECT_EQ(vrc7Of(rig).prgBanks[0], 7);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 6);
    rig.write(0x8018, 8);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 8);
    rig.write(0x8FE7, 9);  // bits 3 and 4 clear; bit 5 not read in this group
    EXPECT_EQ(vrc7Of(rig).prgBanks[0], 9);
    rig.write(0xA010, 9);
    EXPECT_EQ(vrc7Of(rig).chrBanks[1], 9);
    rig.write(0xA008, 10);
    EXPECT_EQ(vrc7Of(rig).chrBanks[1], 10);
    rig.write(0xAFF8, 21);
    EXPECT_EQ(vrc7Of(rig).chrBanks[1], 21);
    rig.write(0xE010, 0x3D);
    EXPECT_EQ(vrc7Of(rig).irq.latch, 0x3D);
    EXPECT_EQ(vrc7Of(rig).nametable, 0);
    rig.write(0xE008, 0x3E);
    EXPECT_EQ(vrc7Of(rig).irq.latch, 0x3E);
    rig.write(0xF000, 7);
    EXPECT_TRUE(vrc7Of(rig).irq.enabled);
    EXPECT_TRUE(vrc7Of(rig).irq.enableAfterAcknowledge);
    EXPECT_TRUE(vrc7Of(rig).irq.cycleMode);
    rig.write(0xF008, 0);  // the acknowledge, A copied; a control write of 0 would clear both
    EXPECT_TRUE(vrc7Of(rig).irq.enabled);
    EXPECT_TRUE(vrc7Of(rig).irq.cycleMode);
    rig.write(0xF010, 0);
    EXPECT_TRUE(vrc7Of(rig).irq.enabled);
    EXPECT_TRUE(vrc7Of(rig).irq.cycleMode);
  }
  {
    Rig rig = lagrangeA();
    rig.write(0x8010, 5);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 5);
    rig.write(0x8008, 6);
    EXPECT_EQ(vrc7Of(rig).prgBanks[0], 6);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 5);
    rig.write(0xA008, 7);
    EXPECT_EQ(vrc7Of(rig).chrBanks[0], 7);
    EXPECT_EQ(vrc7Of(rig).chrBanks[1], 0);
    rig.write(0xA010, 8);
    EXPECT_EQ(vrc7Of(rig).chrBanks[1], 8);
    rig.write(0xE008, 0xFF);
    EXPECT_EQ(vrc7Of(rig).nametable, 3);
    EXPECT_TRUE(vrc7Of(rig).audioReset);
    EXPECT_TRUE(vrc7Of(rig).prgRamEnabled);
    EXPECT_EQ(vrc7Of(rig).irq.latch, 0);
    rig.write(0xE010, 0x3D);
    EXPECT_EQ(vrc7Of(rig).irq.latch, 0x3D);
    EXPECT_EQ(vrc7Of(rig).nametable, 3);
    rig.write(0xF000, 7);
    rig.write(0xF010, 0);  // the acknowledge
    EXPECT_TRUE(vrc7Of(rig).irq.enabled);
    EXPECT_TRUE(vrc7Of(rig).irq.cycleMode);
    rig.write(0xF008, 0);  // the control
    EXPECT_FALSE(vrc7Of(rig).irq.enabled);
    EXPECT_FALSE(vrc7Of(rig).irq.cycleMode);
    EXPECT_FALSE(vrc7Of(rig).irq.enableAfterAcknowledge);
  }
  {
    Rig rig = tinyToonB();
    rig.write(0x8008, 5);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 5);
    rig.write(0x8010, 6);
    EXPECT_EQ(vrc7Of(rig).prgBanks[0], 6);
    EXPECT_EQ(vrc7Of(rig).prgBanks[1], 5);
    rig.write(0xA010, 7);
    EXPECT_EQ(vrc7Of(rig).chrBanks[0], 7);
    EXPECT_EQ(vrc7Of(rig).chrBanks[1], 0);
    rig.write(0xA008, 8);
    EXPECT_EQ(vrc7Of(rig).chrBanks[1], 8);
    rig.write(0xE010, 0xFF);
    EXPECT_EQ(vrc7Of(rig).nametable, 3);
    EXPECT_TRUE(vrc7Of(rig).audioReset);
    EXPECT_TRUE(vrc7Of(rig).prgRamEnabled);
    EXPECT_EQ(vrc7Of(rig).irq.latch, 0);
    rig.write(0xE008, 0x3D);
    EXPECT_EQ(vrc7Of(rig).irq.latch, 0x3D);
    rig.write(0xF000, 7);
    rig.write(0xF008, 0);
    EXPECT_TRUE(vrc7Of(rig).irq.enabled);
    EXPECT_TRUE(vrc7Of(rig).irq.cycleMode);
    rig.write(0xF010, 0);
    EXPECT_FALSE(vrc7Of(rig).irq.enabled);
    EXPECT_FALSE(vrc7Of(rig).irq.cycleMode);
    EXPECT_FALSE(vrc7Of(rig).irq.enableAfterAcknowledge);
  }
  for (Rig rig : {lagrange(), lagrangeA(), tinyToonB()}) {
    rig.write(0x9000, 1);
    EXPECT_EQ(vrc7Of(rig).prgBanks[2], 1);
    rig.write(0xB000, 2);
    rig.write(0xC000, 3);
    rig.write(0xD000, 4);
    EXPECT_EQ(vrc7Of(rig).chrBanks[2], 2);
    EXPECT_EQ(vrc7Of(rig).chrBanks[4], 3);
    EXPECT_EQ(vrc7Of(rig).chrBanks[6], 4);
  }
  Rig rig = lagrange();
  rig.write(0xB010, 11);
  rig.write(0xC008, 12);
  rig.write(0xD010, 13);
  EXPECT_EQ(vrc7Of(rig).chrBanks[3], 11);
  EXPECT_EQ(vrc7Of(rig).chrBanks[5], 12);
  EXPECT_EQ(vrc7Of(rig).chrBanks[7], 13);
}

// "VRC7", Banks, PRG Select 0, 1, 2; "Mirroring", Memory Mirroring.
TEST(Vrc7Board, ThePrgSelectsBankEightKilobytesUnderTheFixedLast) {
  Rig rig = lagrange();
  const auto lastFixed = [&rig] {
    EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 63}));
    EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xC0}));
  };
  rig.write(0x8000, 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  lastFixed();
  rig.write(0x8010, 6);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF9}));
  lastFixed();
  rig.write(0x9000, 7);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF8}));
  lastFixed();
  rig.write(0x8000, 0xFF);
  EXPECT_EQ(vrc7Of(rig).prgBanks[0], 63);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 63}));
  rig.write(0x8000, 0x40);
  EXPECT_EQ(vrc7Of(rig).prgBanks[0], 0);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  rig.write(0x8010, 0x3F);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 63}));
  rig.write(0x9000, 0x3F);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 63}));
  lastFixed();

  Rig toon = tinyToon();
  toon.write(0x8000, 0x11);
  EXPECT_EQ(vrc7Of(toon).prgBanks[0], 17);
  EXPECT_EQ(toon.read(0x8000), (CpuAnswer{true, 1}));
  toon.write(0x9000, 15);
  EXPECT_EQ(toon.read(0xC000), (CpuAnswer{true, 15}));
  EXPECT_EQ(toon.read(0xE000), (CpuAnswer{true, 15}));

  Rig small(markedImage(vrcHeader(85, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xE000), (CpuAnswer{true, 1}));
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 1}));
  small.write(0x8010, 3);
  EXPECT_EQ(small.read(0xA000), (CpuAnswer{true, 1}));
  small.write(0x9000, 2);
  EXPECT_EQ(small.read(0xC000), (CpuAnswer{true, 0}));
}

// "VRC7", Banks, Nametable Arrangement Control: "PRG RAM enable (1: enable PRG RAM, 0:
// protect)".
TEST(Vrc7Board, ThePrgRamFollowsTheControlRegistersBitSeven) {
  Rig rig = lagrange();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  rig.write(0xE000, 0x80);
  EXPECT_TRUE(vrc7Of(rig).prgRamEnabled);
  EXPECT_EQ(vrc7Of(rig).nametable, 0);
  EXPECT_FALSE(vrc7Of(rig).audioReset);
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  rig.write(0x7FFF, 0x42);
  EXPECT_EQ(rig.prgRam[8191], 0x42);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{true, 0}));
  rig.write(0xE000, 0x83);
  EXPECT_TRUE(vrc7Of(rig).prgRamEnabled);
  EXPECT_EQ(vrc7Of(rig).nametable, 3);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  rig.write(0xE000, 0x03);
  EXPECT_FALSE(vrc7Of(rig).prgRamEnabled);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 0x99));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));

  Rig none(markedImage(vrcHeader(85, 8, 16), 16, 128), {.prgRamBytes = 0});
  none.write(0xE000, 0x80);
  EXPECT_EQ(none.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(none.write(0x6000, 1));
}

// "VRC7", Banks, CHR Select 0…7 and its table: "If CHR-RAM is used instead of CHR-ROM, the
// banking feature is still functional"; "Mirroring", Memory Mirroring.
TEST(Vrc7Board, TheChrSelectsBankOneKilobyteOverRomAndOverRam) {
  Rig toon = tinyToon();
  toon.write(0xA000, 10);
  toon.write(0xA010, 11);
  toon.write(0xB000, 12);
  toon.write(0xB010, 13);
  toon.write(0xC000, 14);
  toon.write(0xC010, 15);
  toon.write(0xD000, 16);
  toon.write(0xD010, 17);
  EXPECT_EQ(windows(toon), (std::array<std::uint8_t, 8>{10, 11, 12, 13, 14, 15, 16, 17}));
  EXPECT_EQ(toon.chr(0x03FF), 0xF5);
  EXPECT_EQ(toon.chr(0x0001), 0);
  toon.write(0xA000, 0x85);
  EXPECT_EQ(toon.chr(0x0000), 5);
  toon.write(0xA000, 0xFF);
  EXPECT_EQ(toon.chr(0x0000), 0x7F);
  EXPECT_EQ(toon.chr(0x03FF), 0x80);
  EXPECT_TRUE(toon.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(toon.c.chrRom[0x7F * kChrBank], 0x7F);

  Rig large(markedImage(vrcHeader(85, 8, 32), 16, 256));
  large.write(0xA000, 0x85);
  EXPECT_EQ(large.chr(0x0000), 0x85);
  EXPECT_EQ(large.chr(0x0001), 0);

  Rig rig = lagrange();
  rig.write(0xA000, 3);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x77).first);
  EXPECT_EQ(rig.chrRam[3072], 0x77);
  EXPECT_EQ(rig.chr(0x0000), 0x77);
  rig.write(0xA000, 11);
  EXPECT_EQ(rig.chr(0x0000), 0x77);
  rig.write(0xA010, 0);
  rig.ppuWrite(0x0400, 0x66);
  EXPECT_EQ(rig.chrRam[0], 0x66);
  EXPECT_EQ(rig.chr(0x0400), 0x66);
  EXPECT_EQ(rig.chr(0x0000), 0x77);
  rig.write(0xA010, 8);
  EXPECT_EQ(rig.chr(0x0400), 0x66);
  EXPECT_EQ(rig.chr(0x0401), 0);
  rig.write(0xB000, 3);
  EXPECT_EQ(rig.chr(0x0800), 0x77);
  const Bytes before = rig.chrRam;
  (void)rig.present(0x0000);
  EXPECT_EQ(rig.chrRam, before);
}

// "VRC7", Nametable Arrangement Control; "Mirroring", Vertical, Horizontal, Single-Screen;
// "Cartridge connector", CIRAM A10 and /CE.
TEST(Vrc7Board, TheNametableRegisterDrivesCiramA10) {
  Rig rig = lagrange();
  rig.write(0xE000, 0);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0xE000, 1);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  rig.write(0xE000, 2);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  rig.write(0xE000, 3);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  rig.write(0xE000, 0xFC);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(vrc7Of(rig).nametable, 0);
  EXPECT_TRUE(vrc7Of(rig).audioReset);
  EXPECT_TRUE(vrc7Of(rig).prgRamEnabled);
  rig.write(0xE000, 0x3D);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(vrc7Of(rig).nametable, 1);
  EXPECT_FALSE(vrc7Of(rig).audioReset);
  EXPECT_FALSE(vrc7Of(rig).prgRamEnabled);
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);

  Rig toon = tinyToon();
  EXPECT_EQ(lines(toon), kVerticalLines);
  EXPECT_EQ(boardMirroring(toon.board, toon.c), Mirroring::Vertical);
}

// "VRC7", IRQ Control; "VRC IRQ", IRQ Latch, IRQ Control, IRQ Acknowledge, Operation. The unit
// moves before the access.
TEST(Vrc7Board, TheIrqRegistersReachTheUnitWholeOnEveryWiring) {
  {
    Rig rig = lagrange();
    const auto irq = [&rig] { return vrc7Of(rig).irq; };
    rig.write(0xE010, 0x3D);
    EXPECT_EQ(irq().latch, 0x3D);
    rig.write(0xE008, 0xFF);
    EXPECT_EQ(irq().latch, 0xFF);
    rig.write(0xE010, 0x3D);
    EXPECT_EQ(irq().latch, 0x3D);
    rig.write(0xF000, 7);
    EXPECT_TRUE(irq().enabled);
    EXPECT_TRUE(irq().enableAfterAcknowledge);
    EXPECT_TRUE(irq().cycleMode);
    EXPECT_EQ(irq().counter, 0x3D);
    EXPECT_EQ(irq().prescaler, 341);
    EXPECT_FALSE(irq().pending);
    rig.write(0xF010, 0);
    EXPECT_EQ(irq().counter, 0x3E);
    EXPECT_FALSE(irq().pending);
    EXPECT_TRUE(irq().enabled);
    rig.write(0xF000, 1);
    EXPECT_EQ(irq().counter, 0x3F);
    EXPECT_FALSE(irq().enabled);
    EXPECT_FALSE(irq().cycleMode);
    EXPECT_TRUE(irq().enableAfterAcknowledge);
    EXPECT_EQ(irq().prescaler, 341);
    cycles(rig, 5);
    EXPECT_EQ(irq().counter, 0x3F);
    rig.write(0xF008, 0);
    EXPECT_TRUE(irq().enabled);
    EXPECT_EQ(irq().counter, 0x3F);
    EXPECT_EQ(irq().prescaler, 341);
    cycles(rig, 1);
    EXPECT_EQ(irq().prescaler, 338);
  }
  {
    Rig rig = lagrange();
    const auto irq = [&rig] { return vrc7Of(rig).irq; };
    rig.write(0xE010, 0xFE);
    rig.write(0xF000, 6);
    EXPECT_EQ(irq().counter, 0xFE);
    cycles(rig, 1);
    EXPECT_EQ(irq().counter, 0xFF);
    EXPECT_FALSE(irq().pending);
    cycles(rig, 1);
    EXPECT_EQ(irq().counter, 0xFE);
    EXPECT_TRUE(irq().pending);
    EXPECT_TRUE(irqAsserted(vrc7Of(rig)));
    EXPECT_TRUE(boardIrqAsserted(rig.board));
    cycles(rig, 1);
    EXPECT_EQ(irq().counter, 0xFF);
    EXPECT_TRUE(irq().pending);
    rig.write(0xF010, 0);  // the step trips, the write clears
    EXPECT_EQ(irq().counter, 0xFE);
    EXPECT_FALSE(irq().pending);
    EXPECT_FALSE(irq().enabled);
    cycles(rig, 3);
    EXPECT_EQ(irq().counter, 0xFE);
    EXPECT_FALSE(irq().pending);
  }
  {
    Rig rig = tinyToonB();
    const auto irq = [&rig] { return vrc7Of(rig).irq; };
    rig.write(0xE008, 0xFE);
    EXPECT_EQ(irq().latch, 0xFE);
    rig.write(0xF000, 6);
    EXPECT_EQ(irq().counter, 0xFE);
    cycles(rig, 2);
    EXPECT_TRUE(irq().pending);
    rig.write(0xF008, 0);
    EXPECT_FALSE(irq().pending);
    EXPECT_FALSE(irq().enabled);
    rig.write(0xE010, 0xFF);  // line 4 is nothing on this board: $E010 is $E000
    EXPECT_EQ(irq().latch, 0xFE);
    EXPECT_EQ(vrc7Of(rig).nametable, 3);
    EXPECT_TRUE(vrc7Of(rig).audioReset);
    EXPECT_TRUE(vrc7Of(rig).prgRamEnabled);
  }
  {
    Rig rig = lagrangeA();
    const auto irq = [&rig] { return vrc7Of(rig).irq; };
    rig.write(0xE008, 0xFF);
    EXPECT_EQ(irq().latch, 0);
    EXPECT_EQ(vrc7Of(rig).nametable, 3);
    EXPECT_TRUE(vrc7Of(rig).audioReset);
    EXPECT_TRUE(vrc7Of(rig).prgRamEnabled);
    rig.write(0xE010, 0xFE);
    EXPECT_EQ(irq().latch, 0xFE);
    EXPECT_EQ(vrc7Of(rig).nametable, 3);
    rig.write(0xF000, 6);
    cycles(rig, 2);
    EXPECT_TRUE(irq().pending);
    rig.write(0xF008, 1);  // the control: a write acknowledges
    EXPECT_FALSE(irq().pending);
    EXPECT_FALSE(irq().enabled);
    EXPECT_TRUE(irq().enableAfterAcknowledge);
    EXPECT_FALSE(irq().cycleMode);
    rig.write(0xF010, 0);  // the acknowledge copies A
    EXPECT_TRUE(irq().enabled);
  }
  {
    Rig rig = lagrange();
    const auto irq = [&rig] { return vrc7Of(rig).irq; };
    rig.write(0xE010, 0xFF);
    rig.write(0xF000, 3);
    EXPECT_EQ(irq().prescaler, 341);
    EXPECT_EQ(irq().counter, 0xFF);
    EXPECT_FALSE(irq().cycleMode);
    cycles(rig, 113);
    EXPECT_EQ(irq().prescaler, 2);
    EXPECT_FALSE(irq().pending);
    cycles(rig, 1);
    EXPECT_EQ(irq().prescaler, 340);
    EXPECT_TRUE(irq().pending);
    const VrcIrq before = irq();
    (void)rig.present(0x1000);
    (void)rig.ppuRead(0x0000);
    EXPECT_EQ(irq(), before);
  }
}

// "VRC7 audio", Audio Reset, Audio Register Select, Audio Register Write; "VRC7", Registers;
// Yamaha, "YM2413 Application Manual", II-4, Table II-2. Each presentation's tick runs before its
// access.
TEST(Vrc7Board, TheSoundPortsTakeAWriteAfterTheChipsWaitAndNotUnderReset) {
  {
    Rig rig = lagrange();
    const auto chip = [&rig]() -> const Vrc7& { return vrc7Of(rig); };
    rig.write(0x9010, 0x30);  // P1
    EXPECT_EQ(chip().audioRegister, 0x30);
    EXPECT_EQ(chip().audioBusy, 6);
    rig.write(0x9010, 0x31);  // P2: the write lands nowhere and leaves the count
    EXPECT_EQ(chip().audioRegister, 0x30);
    EXPECT_EQ(chip().audioBusy, 5);
    cycles(rig, 3);  // P5
    EXPECT_EQ(chip().audioBusy, 2);
    rig.write(0x9010, 0x31);  // P6
    EXPECT_EQ(chip().audioRegister, 0x30);
    EXPECT_EQ(chip().audioBusy, 1);
    rig.write(0x9010, 0x31);  // P7, six cycles after P1
    EXPECT_EQ(chip().audioRegister, 0x31);
    EXPECT_EQ(chip().audioBusy, 6);
    cycles(rig, 5);  // P12
    EXPECT_EQ(chip().audioBusy, 1);
    rig.write(0x9030, 0x55);  // P13: the data port
    EXPECT_EQ(chip().audioBusy, 42);
    EXPECT_EQ(chip().opll.channels[1].instrument, 5);
    EXPECT_EQ(chip().opll.channels[1].volume, 5);
    rig.write(0x9010, 0x10);  // P14
    EXPECT_EQ(chip().audioRegister, 0x31);
    EXPECT_EQ(chip().audioBusy, 41);
    cycles(rig, 40);  // P54
    EXPECT_EQ(chip().audioBusy, 1);
    rig.write(0x9010, 0x10);  // P55, forty-two cycles after P13
    EXPECT_EQ(chip().audioRegister, 0x10);
    EXPECT_EQ(chip().audioBusy, 6);
    cycles(rig, 6);  // P61
    EXPECT_EQ(chip().audioBusy, 0);
    rig.write(0x9020, 9);  // line 5 with the register line clear is $9000
    EXPECT_EQ(chip().prgBanks[2], 9);
    EXPECT_EQ(chip().audioRegister, 0x10);
    EXPECT_EQ(chip().audioBusy, 0);
    rig.write(0x9000, 8);
    EXPECT_EQ(chip().prgBanks[2], 8);
    rig.write(0xE000, 0x40);
    EXPECT_TRUE(chip().audioReset);
    rig.write(0x9010, 0x20);  // disregarded
    EXPECT_EQ(chip().audioRegister, 0x10);
    EXPECT_EQ(chip().audioBusy, 0);
    rig.write(0x9030, 1);
    EXPECT_EQ(chip().audioBusy, 0);
    rig.write(0xE000, 0);
    EXPECT_FALSE(chip().audioReset);
    rig.write(0x9010, 0x20);
    EXPECT_EQ(chip().audioRegister, 0x20);
    EXPECT_EQ(chip().audioBusy, 6);
    cycles(rig, 6);
    rig.write(0x9008, 0x21);  // line 3 under submapper 0
    EXPECT_EQ(chip().audioRegister, 0x21);
    cycles(rig, 6);
    rig.write(0x9028, 2);  // the data port on line 3 and line 5
    EXPECT_EQ(chip().audioBusy, 42);
    EXPECT_EQ(level(rig), 0);
  }
  {
    Rig rig = tinyToonB();
    rig.write(0x9008, 0x30);
    EXPECT_EQ(vrc7Of(rig).audioRegister, 0);
    EXPECT_EQ(vrc7Of(rig).audioBusy, 0);
    rig.write(0x9028, 1);
    EXPECT_EQ(vrc7Of(rig).audioBusy, 0);
    rig.write(0x9010, 5);  // line 4 is nothing: $9010 is $9000
    EXPECT_EQ(vrc7Of(rig).prgBanks[2], 5);
    EXPECT_EQ(level(rig), 0);
  }
  {
    Rig rig = lagrangeA();
    rig.write(0x9008, 0x30);
    EXPECT_EQ(vrc7Of(rig).prgBanks[2], 0x30);
    EXPECT_EQ(vrc7Of(rig).audioRegister, 0);
    rig.write(0x9010, 0x30);
    EXPECT_EQ(vrc7Of(rig).audioRegister, 0x30);
    EXPECT_EQ(vrc7Of(rig).audioBusy, 6);
  }
}

// "VRC7", the board's registers; "VRC IRQ"; "VRC7 audio". Every field takes part in the board's
// equality.
TEST(Vrc7Board, TheBoardIsAValueWithItsUnitAndCore) {
  EXPECT_EQ(Vrc7{}, Vrc7{});
  EXPECT_EQ(Opll{}, Opll{});
  EXPECT_NE((Vrc7{.prgBanks = {1, 0, 0}}), Vrc7{});
  EXPECT_NE((Vrc7{.prgBanks = {0, 0, 1}}), Vrc7{});
  EXPECT_NE((Vrc7{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), Vrc7{});
  EXPECT_NE(Vrc7{.nametable = 1}, Vrc7{});
  EXPECT_NE(Vrc7{.audioReset = true}, Vrc7{});
  EXPECT_NE(Vrc7{.prgRamEnabled = true}, Vrc7{});
  EXPECT_NE(Vrc7{.audioRegister = 1}, Vrc7{});
  EXPECT_NE(Vrc7{.audioBusy = 1}, Vrc7{});
  EXPECT_NE(Vrc7{.irq = {.counter = 1}}, Vrc7{});
  EXPECT_NE(Vrc7{.opll = {.clock = 1}}, Vrc7{});
  EXPECT_NE(Opll{.patch = {1}}, Opll{});
  EXPECT_NE(Opll{.testEnvelopes = true}, Opll{});
  EXPECT_NE(Opll{.testLfoHold = true}, Opll{});
  EXPECT_NE(Opll{.testPhaseHold = true}, Opll{});
  EXPECT_NE(Opll{.testLfoFast = true}, Opll{});
  EXPECT_NE(Opll{.clock = 1}, Opll{});
  EXPECT_NE(Opll{.sampleCounter = 1}, Opll{});
  EXPECT_NE(Opll{.vibrato = 1}, Opll{});
  EXPECT_NE(Opll{.tremolo = 1}, Opll{});
  EXPECT_NE(OpllChannel{.fnum = 1}, OpllChannel{});
  EXPECT_NE(OpllChannel{.block = 1}, OpllChannel{});
  EXPECT_NE(OpllChannel{.key = true}, OpllChannel{});
  EXPECT_NE(OpllChannel{.sustain = true}, OpllChannel{});
  EXPECT_NE(OpllChannel{.instrument = 1}, OpllChannel{});
  EXPECT_NE(OpllChannel{.volume = 1}, OpllChannel{});
  EXPECT_NE(OpllOperator{.phase = 1}, OpllOperator{});
  EXPECT_NE(OpllOperator{.stage = OpllStage::Attack}, OpllOperator{});
  EXPECT_NE(OpllOperator{.attenuation = 0}, OpllOperator{});
  EXPECT_NE(OpllOperator{.output = 1}, OpllOperator{});
  Opll lastCarrier{};
  lastCarrier.channels[5].carrier.output = 1;
  EXPECT_NE(lastCarrier, Opll{});
  EXPECT_TRUE(irqAsserted(Vrc7{.irq = {.pending = true}}));

  Rig rig = lagrange();
  rig.write(0x8000, 5);
  rig.write(0x9010, 0x30);
  rig.write(0xF000, 6);
  cycles(rig, 10);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(vrc7Of(copy).irq.counter, 10);
  EXPECT_EQ(vrc7Of(copy).audioBusy, 0);
}

// ---- Vrc7Machine ----

// "VRC7", IRQ Control; "VRC IRQ", Operation, IRQ Control, IRQ Acknowledge; "CPU interrupts",
// Detailed interrupt behavior; "APU Frame Counter", bit 6. Cycle 1 is the reset sequence's first.
TEST(Vrc7Machine, TheInterruptReachesTheCpu) {
  ASSERT_EQ(kIrqProgram.size(), 19u);
  ASSERT_EQ(kIrqHandler.size(), 6u);
  Nes m(NesConfig{.rom = irqImage()});
  const auto irq = [&m] { return vrc7Of(m.state().board).irq; };
  stepCycles(m, 25);
  EXPECT_EQ(irq().counter, 0);
  EXPECT_TRUE(irq().enabled);
  EXPECT_TRUE(irq().cycleMode);
  EXPECT_TRUE(irq().enableAfterAcknowledge);
  EXPECT_FALSE(irq().pending);
  stepCycles(m, 280 - 25);
  EXPECT_EQ(irq().counter, 0xFF);
  EXPECT_FALSE(irq().pending);
  stepCycles(m, 1);  // 281
  EXPECT_EQ(irq().counter, 0);
  EXPECT_TRUE(irq().pending);
  stepCycles(m, 289 - 281);
  EXPECT_EQ(m.state().ram[5], 0);
  stepCycles(m, 294 - 289);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 297 - 294);
  EXPECT_TRUE(irq().pending);
  stepCycles(m, 1);  // 298
  EXPECT_FALSE(irq().pending);
  EXPECT_TRUE(irq().enabled);
  EXPECT_EQ(irq().counter, 17);
  stepCycles(m, 550 - 298);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 554 - 550);
  EXPECT_FALSE(irq().pending);
  EXPECT_EQ(irq().counter, 17);
  (void)m.run((2000 - 554) * 12);
  EXPECT_EQ(m.state().ram[5], 7);
  EXPECT_FALSE(irq().pending);
  EXPECT_EQ(irq().counter, 183);
}

// A snapshot carries the board with the rest, no reset line reaches it, and another board's state
// is refused ("Cartridge connector", the pin list).
TEST(Vrc7Machine, ASnapshotCarriesTheBoardWithAnotherBoardsRefused) {
  Nes e(NesConfig{.rom = irqImage()});
  (void)e.run(300 * 12);
  EXPECT_EQ(vrc7Of(e.state().board).irq.counter, 19);
  EXPECT_FALSE(vrc7Of(e.state().board).irq.pending);
  EXPECT_TRUE(vrc7Of(e.state().board).irq.enabled);
  EXPECT_EQ(e.state().ram[5], 1);
  Nes e2(NesConfig{.rom = irqImage()});
  e2.restore(e.state());
  EXPECT_EQ(vrc7Of(e2.state().board), vrc7Of(e.state().board));
  EXPECT_EQ(e2.state(), e.state());
  const Vrc7 running = vrc7Of(e.state().board);
  e.reset();
  EXPECT_EQ(vrc7Of(e.state().board), running);
  stepCycles(e, 7);
  EXPECT_EQ(vrc7Of(e.state().board).irq.counter, 26);
  e2.reset();
  stepCycles(e2, 7);
  (void)e.run(kFrame);
  (void)e2.run(kFrame);
  EXPECT_EQ(e2.state(), e.state());

  Nes d(NesConfig{.rom = vrc6Image()});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(e, d.state()), refused);
  EXPECT_EQ(restoreRefusal(d, e.state()), refused);
}

// ---- Vrc7Sound ----

// "VRC7 audio", Internal Audio Registers, Custom Patch, Channels, Test Register $0F, Rhythm
// Register $0E; Yamaha, "YM2413 Application Manual", III-1.
TEST(Vrc7Sound, PowerOnAndTheRegistersLoadThroughThePorts) {
  const Opll core{};
  for (const std::uint8_t byte : core.patch) EXPECT_EQ(byte, 0);
  EXPECT_FALSE(core.testEnvelopes);
  EXPECT_FALSE(core.testLfoHold);
  EXPECT_FALSE(core.testPhaseHold);
  EXPECT_FALSE(core.testLfoFast);
  for (const OpllChannel& channel : core.channels) {
    EXPECT_EQ(channel, OpllChannel{});
    EXPECT_EQ(channel.fnum, 0);
    EXPECT_EQ(channel.block, 0);
    EXPECT_EQ(channel.instrument, 0);
    EXPECT_EQ(channel.volume, 0);
    EXPECT_FALSE(channel.key);
    EXPECT_FALSE(channel.sustain);
    for (const OpllOperator* op : {&channel.modulator, &channel.carrier}) {
      EXPECT_EQ(*op, OpllOperator{});
      EXPECT_EQ(op->phase, 0u);
      EXPECT_EQ(op->stage, OpllStage::Silent);
      EXPECT_EQ(op->attenuation, 128);
      EXPECT_EQ(op->output, 0);
    }
  }
  EXPECT_EQ(core.clock, 0);
  EXPECT_EQ(core.sampleCounter, 0);
  EXPECT_EQ(core.vibrato, 0);
  EXPECT_EQ(core.tremolo, 0);
  EXPECT_EQ(audioLevel(Vrc7{}), 0);

  Rig rig = lagrange();
  poke(rig, 0x00, 0xA5);
  EXPECT_EQ(opllOf(rig).patch[0], 0xA5);
  poke(rig, 0x07, 0x5A);
  EXPECT_EQ(opllOf(rig).patch[7], 0x5A);
  poke(rig, 0x10, 0xCD);
  EXPECT_EQ(opllOf(rig).channels[0].fnum, 0x0CD);
  poke(rig, 0x20, 0x0B);
  EXPECT_EQ(opllOf(rig).channels[0].fnum, 0x1CD);
  EXPECT_EQ(opllOf(rig).channels[0].block, 5);
  EXPECT_FALSE(opllOf(rig).channels[0].key);
  EXPECT_FALSE(opllOf(rig).channels[0].sustain);
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Silent);
  poke(rig, 0x20, 0x2A);
  EXPECT_TRUE(opllOf(rig).channels[0].sustain);
  EXPECT_EQ(opllOf(rig).channels[0].fnum, 0x0CD);
  EXPECT_EQ(opllOf(rig).channels[0].block, 5);
  poke(rig, 0x30, 0x9F);
  EXPECT_EQ(opllOf(rig).channels[0].instrument, 9);
  EXPECT_EQ(opllOf(rig).channels[0].volume, 15);
  poke(rig, 0x15, 0x11);
  poke(rig, 0x25, 0x01);
  poke(rig, 0x35, 0x10);
  EXPECT_EQ(opllOf(rig).channels[5].fnum, 0x111);
  EXPECT_EQ(opllOf(rig).channels[5].block, 0);
  EXPECT_EQ(opllOf(rig).channels[5].instrument, 1);
  EXPECT_EQ(opllOf(rig).channels[5].volume, 0);
  poke(rig, 0x31, 0x55);
  EXPECT_EQ(opllOf(rig).channels[1].instrument, 5);
  EXPECT_EQ(opllOf(rig).channels[1].volume, 5);
  poke(rig, 0x0F, 0xFF);
  EXPECT_TRUE(opllOf(rig).testEnvelopes);
  EXPECT_TRUE(opllOf(rig).testLfoHold);
  EXPECT_TRUE(opllOf(rig).testPhaseHold);
  EXPECT_TRUE(opllOf(rig).testLfoFast);
  poke(rig, 0x0F, 0x00);
  EXPECT_FALSE(opllOf(rig).testEnvelopes);
  EXPECT_FALSE(opllOf(rig).testLfoHold);
  EXPECT_FALSE(opllOf(rig).testPhaseHold);
  EXPECT_FALSE(opllOf(rig).testLfoFast);

  // The registers the chip ignores. The operators' phases run on through the pokes, so the
  // channels are compared by their registers.
  const Opll before = opllOf(rig);
  poke(rig, 0x0E, 0x20);
  poke(rig, 0x08, 0xFF);
  poke(rig, 0x16, 0xFF);
  poke(rig, 0x26, 0x1F);
  poke(rig, 0x36, 0xFF);
  poke(rig, 0x0D, 1);
  poke(rig, 0xFF, 0xFF);
  const Opll& after = opllOf(rig);
  EXPECT_EQ(after.patch, before.patch);
  for (std::size_t i = 0; i < after.channels.size(); ++i) {
    EXPECT_EQ(after.channels[i].fnum, before.channels[i].fnum) << i;
    EXPECT_EQ(after.channels[i].block, before.channels[i].block) << i;
    EXPECT_EQ(after.channels[i].key, before.channels[i].key) << i;
    EXPECT_EQ(after.channels[i].sustain, before.channels[i].sustain) << i;
    EXPECT_EQ(after.channels[i].instrument, before.channels[i].instrument) << i;
    EXPECT_EQ(after.channels[i].volume, before.channels[i].volume) << i;
  }
  EXPECT_EQ(after.testEnvelopes, before.testEnvelopes);
  EXPECT_EQ(after.testLfoHold, before.testLfoHold);
  EXPECT_EQ(after.testPhaseHold, before.testPhaseHold);
  EXPECT_EQ(after.testLfoFast, before.testLfoFast);
}

// "VRC7 audio", Internal patch set and its table; Yamaha, "YM2413 Application Manual", Table
// III-1, III-1-3.
TEST(Vrc7Sound, TheFixedPatchSetIsTheChipsDump) {
  EXPECT_EQ(kOpllPatches[0], (Patch{}));
  EXPECT_EQ(kOpllPatches[1], (Patch{0x03, 0x21, 0x05, 0x06, 0xE8, 0x81, 0x42, 0x27}));
  EXPECT_EQ(kOpllPatches[2], (Patch{0x13, 0x41, 0x14, 0x0D, 0xD8, 0xF6, 0x23, 0x12}));
  EXPECT_EQ(kOpllPatches[3], (Patch{0x11, 0x11, 0x08, 0x08, 0xFA, 0xB2, 0x20, 0x12}));
  EXPECT_EQ(kOpllPatches[4], (Patch{0x31, 0x61, 0x0C, 0x07, 0xA8, 0x64, 0x61, 0x27}));
  EXPECT_EQ(kOpllPatches[5], (Patch{0x32, 0x21, 0x1E, 0x06, 0xE1, 0x76, 0x01, 0x28}));
  EXPECT_EQ(kOpllPatches[6], (Patch{0x02, 0x01, 0x06, 0x00, 0xA3, 0xE2, 0xF4, 0xF4}));
  EXPECT_EQ(kOpllPatches[7], (Patch{0x21, 0x61, 0x1D, 0x07, 0x82, 0x81, 0x11, 0x07}));
  EXPECT_EQ(kOpllPatches[8], (Patch{0x23, 0x21, 0x22, 0x17, 0xA2, 0x72, 0x01, 0x17}));
  EXPECT_EQ(kOpllPatches[9], (Patch{0x35, 0x11, 0x25, 0x00, 0x40, 0x73, 0x72, 0x01}));
  EXPECT_EQ(kOpllPatches[10], (Patch{0xB5, 0x01, 0x0F, 0x0F, 0xA8, 0xA5, 0x51, 0x02}));
  EXPECT_EQ(kOpllPatches[11], (Patch{0x17, 0xC1, 0x24, 0x07, 0xF8, 0xF8, 0x22, 0x12}));
  EXPECT_EQ(kOpllPatches[12], (Patch{0x71, 0x23, 0x11, 0x06, 0x65, 0x74, 0x18, 0x16}));
  EXPECT_EQ(kOpllPatches[13], (Patch{0x01, 0x02, 0xD3, 0x05, 0xC9, 0x95, 0x03, 0x02}));
  EXPECT_EQ(kOpllPatches[14], (Patch{0x61, 0x63, 0x0C, 0x00, 0x94, 0xC0, 0x33, 0xF6}));
  EXPECT_EQ(kOpllPatches[15], (Patch{0x21, 0x72, 0x0D, 0x00, 0xC1, 0xD5, 0x56, 0x06}));

  // Bells, heard with the envelopes read as 0 dB: the modulator at MUL 5 with a total level of
  // 37, the carrier at MUL 1, no feedback, no oscillators.
  Rig rig = lagrange();
  poke(rig, 0x0F, 0x01);
  poke(rig, 0x30, 0x90);
  poke(rig, 0x10, 0x00);
  poke(rig, 0x20, 0x19);  // keyed on at P158, before sample 5 at P180
  ASSERT_EQ(rig.presented, 200);
  EXPECT_EQ(level(rig), 0);
  cyclesTo(rig, 216);  // sample 6
  EXPECT_EQ(modulator(rig, 0).output, 2);
  EXPECT_EQ(carrier(rig, 0).output, 37);
  EXPECT_EQ(level(rig), 703);
}

// "VRC7 audio", Channels: 72 clocks; Audio Reset; "VRC7", Registers: the missing resonator.
TEST(Vrc7Sound, ASampleIsMadeEverySeventyTwoClocksOnTheBoardWithTheResonator) {
  Rig rig = lagrange();
  cycles(rig, 35);
  EXPECT_EQ(opllOf(rig).clock, 70);
  EXPECT_EQ(opllOf(rig).sampleCounter, 0);
  cycles(rig, 1);
  EXPECT_EQ(opllOf(rig).clock, 0);
  EXPECT_EQ(opllOf(rig).sampleCounter, 1);
  cycles(rig, 36);
  EXPECT_EQ(opllOf(rig).sampleCounter, 2);
  EXPECT_EQ(opllOf(rig).vibrato, 2);
  EXPECT_EQ(opllOf(rig).tremolo, 2);
  rig.write(0xE000, 0x40);  // P73: the first clock ran, the write cleared, the second was held
  EXPECT_TRUE(vrc7Of(rig).audioReset);
  EXPECT_EQ(opllOf(rig).clock, 0);
  EXPECT_EQ(opllOf(rig).sampleCounter, 0);
  EXPECT_EQ(opllOf(rig).tremolo, 0);
  EXPECT_EQ(opllOf(rig).vibrato, 2);
  cycles(rig, 100);
  EXPECT_EQ(opllOf(rig).clock, 0);
  EXPECT_EQ(opllOf(rig).sampleCounter, 0);
  rig.write(0xE000, 0);  // P174: the first clock held, the second taken
  EXPECT_EQ(opllOf(rig).clock, 1);
  cycles(rig, 35);
  EXPECT_EQ(opllOf(rig).clock, 71);
  cycles(rig, 1);
  EXPECT_EQ(opllOf(rig).clock, 1);  // the 72nd clock between the two, the core one clock on
  EXPECT_EQ(opllOf(rig).sampleCounter, 1);

  Rig a = lagrangeA();
  cycles(a, 36);
  EXPECT_EQ(opllOf(a).sampleCounter, 1);

  Rig b = tinyToonB();
  cycles(b, 100);
  EXPECT_EQ(opllOf(b), Opll{});
}

// "VRC7 audio", Channels: the formula, the trigger bit, the multiplier table; Yamaha, "YM2413
// Application Manual", III-1-6, Table III-1, III-2.
TEST(Vrc7Sound, KeyOnStartsTheCarrierFromPhaseZeroAtItsFrequency) {
  Rig rig = lagrange();
  patchPokes(rig, kSilentModulator);
  poke(rig, 0x30, 0x00);
  poke(rig, 0x10, 0x00);
  poke(rig, 0x20, 0x19);  // the key-on lands at P508, before sample 15 at P540
  ASSERT_EQ(rig.presented, 550);
  EXPECT_TRUE(opllOf(rig).channels[0].key);
  EXPECT_EQ(opllOf(rig).channels[0].block, 4);
  EXPECT_EQ(opllOf(rig).channels[0].fnum, 256);
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
  EXPECT_EQ(carrier(rig, 0).attenuation, 0);
  EXPECT_EQ(carrier(rig, 0).phase, 2048u);
  EXPECT_EQ(carrier(rig, 0).output, 0);
  EXPECT_EQ(modulator(rig, 0).stage, OpllStage::Attack);
  EXPECT_EQ(modulator(rig, 0).attenuation, 128);
  EXPECT_EQ(modulator(rig, 0).output, 0);
  EXPECT_EQ(level(rig), 0);
  EXPECT_EQ(opllOf(rig).sampleCounter, 15);
  EXPECT_EQ(opllOf(rig).clock, 20);
  cyclesTo(rig, 576);  // sample 16
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
  EXPECT_EQ(carrier(rig, 0).output, 13);
  EXPECT_EQ(carrier(rig, 0).phase, 4096u);
  EXPECT_EQ(level(rig), 247);
  const auto expectAt = [&rig](long p, int output, int levelValue) {
    cyclesTo(rig, p);
    EXPECT_EQ(carrier(rig, 0).output, output) << "P" << p;
    EXPECT_EQ(level(rig), levelValue) << "P" << p;
  };
  expectAt(612, 25, 475);
  expectAt(648, 37, 703);
  expectAt(684, 50, 950);
  expectAt(828, 98, 1862);     // sample 23, index 64
  expectAt(1116, 180, 3420);   // sample 31, index 128
  expectAt(1692, 255, 4845);   // sample 47, index 256
  EXPECT_EQ(carrier(rig, 0).phase, 67584u);
  expectAt(2844, 0, 0);        // sample 79, index 512
  expectAt(3996, -255, -4845); // sample 111, index 768
  expectAt(5148, 0, 0);        // sample 143, index 1024 wrapped to 0
  EXPECT_EQ(carrier(rig, 0).phase, 2048u);
  poke(rig, 0x20, 0x19);  // the trigger bit unchanged; sample 144 falls inside
  ASSERT_EQ(rig.presented, 5198);
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
  EXPECT_EQ(level(rig), 247);
  // A key-off and a key-on: the data port's 42-cycle wait puts sample 145 between them.
  rig.write(0x9010, 0x20);
  cycles(rig, 6);
  rig.write(0x9030, 0x09);  // P5206: key off
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Release);
  cycles(rig, 41);
  rig.write(0x9010, 0x20);  // P5248
  cycles(rig, 5);
  rig.write(0x9030, 0x19);  // P5254: key on, before sample 146 at P5256
  ASSERT_EQ(rig.presented, 5254);
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Attack);
  EXPECT_EQ(carrier(rig, 0).phase, 0u);
  EXPECT_EQ(modulator(rig, 0).stage, OpllStage::Attack);
  EXPECT_EQ(modulator(rig, 0).phase, 0u);
  EXPECT_EQ(carrier(rig, 0).attenuation, 0);  // unchanged by the key-on

  // The multiplier's half.
  Rig half = lagrange();
  patchPokes(half, kSilentModulator);
  poke(half, 0x01, 0x20);  // MUL 0, a half
  poke(half, 0x30, 0x00);
  poke(half, 0x10, 0x00);
  poke(half, 0x20, 0x19);  // the key-on at P558, before sample 16 at P576
  ASSERT_EQ(half.presented, 600);
  EXPECT_EQ(carrier(half, 0).phase, 1024u);
  EXPECT_EQ(carrier(half, 0).output, 0);
  cyclesTo(half, 612);  // sample 17, index 4
  EXPECT_EQ(carrier(half, 0).output, 6);
  EXPECT_EQ(level(half), 114);
  samples(half, 1);  // P648, index 8
  EXPECT_EQ(carrier(half, 0).output, 13);
  EXPECT_EQ(level(half), 247);
  EXPECT_EQ(carrier(half, 0).phase, 3072u);
  poke(half, 0x01, 0x2F);  // MUL 15; the byte lands at P656, sample 19 at P684 inside
  ASSERT_EQ(half.presented, 698);
  EXPECT_EQ(carrier(half, 0).output, 19);  // the phase 3072 before the new increment
  EXPECT_EQ(level(half), 361);
  EXPECT_EQ(carrier(half, 0).phase, 33792u);
  cyclesTo(half, 720);  // sample 20, index 132
  EXPECT_EQ(carrier(half, 0).output, 185);
  EXPECT_EQ(level(half), 3515);
}

// Yamaha, "YM2413 Application Manual", III-1-2 RATE and Table III-2, III-1-5, Table III-7, III-3;
// "VRC7 audio", Custom Patch: decay, sustain, release and the S bit.
TEST(Vrc7Sound, TheEnvelopeDecaysAUnitAtEachRateClockThenSustainsOrReleases) {
  const auto keyed = [](const Patch& patch) {
    Rig rig = lagrange();
    patchPokes(rig, patch);
    poke(rig, 0x30, 0x00);
    poke(rig, 0x10, 0x00);
    poke(rig, 0x20, 0x13);  // block 1, F-number 256, keyed on at P508
    return rig;
  };
  {
    // The carrier sustained, attack 15, decay 14, sustain level 15: RATE 56, a unit a sample.
    Rig rig = keyed({0x01, 0x21, 0x3F, 0x00, 0x00, 0xFE, 0x00, 0xF0});
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    EXPECT_EQ(carrier(rig, 0).attenuation, 0);
    EXPECT_EQ(carrier(rig, 0).phase, 256u);
    cyclesTo(rig, 576);
    EXPECT_EQ(carrier(rig, 0).attenuation, 1);
    EXPECT_EQ(carrier(rig, 0).output, 2);
    EXPECT_EQ(level(rig), 38);
    samples(rig, 1);
    EXPECT_EQ(carrier(rig, 0).attenuation, 2);
    EXPECT_EQ(carrier(rig, 0).output, 3);
    EXPECT_EQ(level(rig), 57);
    samples(rig, 31);  // sample 48
    EXPECT_EQ(carrier(rig, 0).attenuation, 33);
    EXPECT_EQ(carrier(rig, 0).output, 12);
    EXPECT_EQ(level(rig), 228);
    samples(rig, 87);  // sample 135
    EXPECT_EQ(carrier(rig, 0).attenuation, 120);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    samples(rig, 1);  // sample 136: at the level the stage moves with no step
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    EXPECT_EQ(carrier(rig, 0).attenuation, 120);
    EXPECT_EQ(carrier(rig, 0).output, 1);
    EXPECT_EQ(level(rig), 19);
    samples(rig, 64);  // sample 200
    EXPECT_EQ(carrier(rig, 0).attenuation, 120);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    EXPECT_EQ(level(rig), 19);
  }
  {
    // The carrier's K bit set: RATE 59, RM 14 and RL 3, seven units a group of four.
    Rig rig = keyed({0x01, 0x31, 0x3F, 0x00, 0x00, 0xFE, 0x00, 0xF0});
    const std::array<std::pair<long, int>, 9> expected{
        {{576, 2}, {612, 3}, {648, 5}, {684, 7}, {720, 9}, {756, 10}, {792, 12}, {828, 14},
         {864, 16}}};
    for (const auto& [p, attenuation] : expected) {
      cyclesTo(rig, p);
      EXPECT_EQ(carrier(rig, 0).attenuation, attenuation) << "P" << p;
    }
    samples(rig, 60);  // sample 84
    EXPECT_EQ(carrier(rig, 0).attenuation, 121);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    samples(rig, 1);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    EXPECT_EQ(carrier(rig, 0).attenuation, 121);
  }
  {
    // The percussive release: the carrier's S bit clear, sustain level 1, release 14.
    Rig rig = keyed({0x01, 0x01, 0x3F, 0x00, 0x00, 0xFE, 0x00, 0x1E});
    cyclesTo(rig, 828);  // sample 23
    EXPECT_EQ(carrier(rig, 0).attenuation, 8);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    cyclesTo(rig, 864);  // sample 24
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Release);
    EXPECT_EQ(carrier(rig, 0).attenuation, 8);
    cyclesTo(rig, 900);  // sample 25
    EXPECT_EQ(carrier(rig, 0).attenuation, 9);
    samples(rig, 119);  // sample 144
    EXPECT_EQ(carrier(rig, 0).attenuation, 128);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Silent);
    EXPECT_EQ(carrier(rig, 0).output, 0);
    EXPECT_EQ(level(rig), 0);
    EXPECT_TRUE(opllOf(rig).channels[0].key);
  }
  {
    // RM 15: two units a sample.
    Rig rig = keyed({0x01, 0x21, 0x3F, 0x00, 0x00, 0xFF, 0x00, 0xF0});
    cyclesTo(rig, 576);
    EXPECT_EQ(carrier(rig, 0).attenuation, 2);
    cyclesTo(rig, 612);
    EXPECT_EQ(carrier(rig, 0).attenuation, 4);
    samples(rig, 58);  // sample 75
    EXPECT_EQ(carrier(rig, 0).attenuation, 120);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    samples(rig, 1);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
  }
  {
    // A decay rate of 0: nothing moves.
    Rig rig = keyed({0x01, 0x21, 0x3F, 0x00, 0x00, 0xF0, 0x00, 0xF0});
    cyclesTo(rig, 576);
    EXPECT_EQ(carrier(rig, 0).attenuation, 0);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    samples(rig, 184);  // P7200
    EXPECT_EQ(carrier(rig, 0).attenuation, 0);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
  }
}

// Yamaha, "YM2413 Application Manual", Table III-7: the attack columns, "rises exponentially
// during attack time", "Attack stops and decay begins at 0 dB".
TEST(Vrc7Sound, TheAttackTakesAQuarterAndOneUnitAtEachClockAndIsInstantAtRateFifteen) {
  const auto keyed = [](const Patch& patch) {
    Rig rig = lagrange();
    patchPokes(rig, patch);
    poke(rig, 0x30, 0x00);
    poke(rig, 0x10, 0x00);
    poke(rig, 0x20, 0x13);  // block 1, F-number 256, keyed on at P508, before sample 15
    return rig;
  };
  {
    // Attack 14: RATE 56, one clock a sample.
    Rig rig = keyed({0x01, 0x21, 0x3F, 0x00, 0x00, 0xE0, 0x00, 0x00});
    EXPECT_EQ(carrier(rig, 0).attenuation, 95);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Attack);
    const std::array<std::pair<long, int>, 13> expected{
        {{576, 71}, {612, 53}, {648, 39}, {684, 29}, {720, 21}, {756, 15}, {792, 11}, {828, 8},
         {864, 5}, {900, 3}, {936, 2}, {972, 1}, {1008, 0}}};
    for (const auto& [p, attenuation] : expected) {
      cyclesTo(rig, p);
      EXPECT_EQ(carrier(rig, 0).attenuation, attenuation) << "P" << p;
      if (p == 576) {
        EXPECT_EQ(carrier(rig, 0).output, 0);
        EXPECT_EQ(level(rig), 0);
      }
      if (p == 864) {
        EXPECT_EQ(carrier(rig, 0).output, 11);
        EXPECT_EQ(level(rig), 209);
      }
    }
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
  }
  {
    // The K bit set: RATE 59, 1, 2, 2 and 2 units over the group.
    Rig rig = keyed({0x01, 0x31, 0x3F, 0x00, 0x00, 0xE0, 0x00, 0x00});
    EXPECT_EQ(carrier(rig, 0).attenuation, 71);  // sample 15, the group's third clock: two steps
    const std::array<std::pair<long, int>, 7> expected{
        {{576, 39}, {612, 29}, {648, 15}, {684, 8}, {720, 3}, {756, 2}, {792, 0}}};
    for (const auto& [p, attenuation] : expected) {
      cyclesTo(rig, p);
      EXPECT_EQ(carrier(rig, 0).attenuation, attenuation) << "P" << p;
    }
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
  }
  {
    // Attack 1: RATE 4, RM 1, a clock every 8192 samples.
    Rig rig = keyed({0x01, 0x21, 0x3F, 0x00, 0x00, 0x10, 0x00, 0x00});
    cyclesTo(rig, 576);
    samples(rig, 8176);  // P294 912, sample 8192
    EXPECT_EQ(carrier(rig, 0).attenuation, 128);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Attack);
    samples(rig, 1);  // sample 8193, the sample counter 8192
    EXPECT_EQ(carrier(rig, 0).attenuation, 95);
  }
}

// "VRC7 audio", Custom Patch: the release, the S bit of $2X as 5, the modulator's S bit;
// Channels: the trigger bit's fall; Yamaha, "YM2413 Application Manual", III-1-5, III-1-6 SUS,
// III-3.
TEST(Vrc7Sound, KeyOffReleasesTheCarrierAtItsRateOrFiveAndLeavesASustainedModulator) {
  const auto keyed = [](const Patch& patch) {
    Rig rig = lagrange();
    patchPokes(rig, patch);
    poke(rig, 0x30, 0x00);
    poke(rig, 0x10, 0x00);
    poke(rig, 0x20, 0x19);
    cyclesTo(rig, 576);
    return rig;
  };
  {
    // Release 15.
    Rig rig = keyed({0x01, 0x21, 0x3F, 0x00, 0x00, 0xFF, 0x00, 0x0F});
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    EXPECT_EQ(carrier(rig, 0).attenuation, 0);
    poke(rig, 0x20, 0x09);  // the trigger bit falls at P584; sample 17 at P612 inside
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Release);
    EXPECT_EQ(carrier(rig, 0).attenuation, 2);
    EXPECT_EQ(carrier(rig, 0).output, 23);
    EXPECT_EQ(level(rig), 437);
    EXPECT_EQ(modulator(rig, 0).stage, OpllStage::Release);
    EXPECT_EQ(modulator(rig, 0).attenuation, 128);
    EXPECT_FALSE(opllOf(rig).channels[0].key);
    samples(rig, 63);  // sample 80
    EXPECT_EQ(carrier(rig, 0).attenuation, 128);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Silent);
    EXPECT_EQ(carrier(rig, 0).output, 0);
    EXPECT_EQ(level(rig), 0);
    rig.write(0x9010, 0x20);
    cycles(rig, 6);
    rig.write(0x9030, 0x19);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Attack);
    EXPECT_EQ(carrier(rig, 0).attenuation, 128);
    EXPECT_EQ(carrier(rig, 0).phase, 0u);
    samples(rig, 1);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    EXPECT_EQ(carrier(rig, 0).attenuation, 0);
  }
  {
    // The channel's sustain bit: the release at rate 5, RATE 22, RM 5 and RL 2, a clock every
    // 512th sample moving 1, 2, 1, 2 units.
    Rig rig = keyed(kSilentModulator);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    poke(rig, 0x20, 0x29);
    cyclesTo(rig, 18432);  // sample 512, the counter 511
    EXPECT_EQ(carrier(rig, 0).attenuation, 0);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Release);
    cyclesTo(rig, 18468);  // sample 513, the counter 512
    EXPECT_EQ(carrier(rig, 0).attenuation, 2);
    cyclesTo(rig, 36900);  // sample 1025
    EXPECT_EQ(carrier(rig, 0).attenuation, 3);
    cyclesTo(rig, 55332);  // sample 1537
    EXPECT_EQ(carrier(rig, 0).attenuation, 5);
  }
  {
    // The modulator's sustain bit: attack 15, decay 0, total level 0.
    Rig rig = keyed({0x21, 0x21, 0x00, 0x00, 0xF0, 0xFF, 0x00, 0x00});
    EXPECT_EQ(modulator(rig, 0).stage, OpllStage::Decay);
    EXPECT_EQ(modulator(rig, 0).attenuation, 0);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    rig.write(0x9010, 0x20);
    cycles(rig, 6);
    rig.write(0x9030, 0x09);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Release);
    EXPECT_EQ(modulator(rig, 0).stage, OpllStage::Decay);
    EXPECT_EQ(modulator(rig, 0).attenuation, 0);
  }
}

// "VRC7 audio", Custom Patch: "the output of the modulator modulates its frequency", the feedback
// table; Yamaha, "YM2413 Application Manual", I-3, III-1-3 FB, Table III-6, III-4.
TEST(Vrc7Sound, TheModulatorBendsTheCarriersPhaseAndFeedsBackByTheTable) {
  const auto keyed = [](const Patch& patch) {
    Rig rig = lagrange();
    patchPokes(rig, patch);
    poke(rig, 0x30, 0x00);
    poke(rig, 0x10, 0x00);
    poke(rig, 0x20, 0x19);
    return rig;
  };
  {
    Rig rig = keyed({0x21, 0x21, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00});
    EXPECT_EQ(modulator(rig, 0).stage, OpllStage::Decay);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Decay);
    EXPECT_EQ(modulator(rig, 0).output, 0);
    EXPECT_EQ(carrier(rig, 0).output, 0);
    EXPECT_EQ(modulator(rig, 0).phase, 2048u);
    EXPECT_EQ(carrier(rig, 0).phase, 2048u);
    cyclesTo(rig, 576);
    EXPECT_EQ(modulator(rig, 0).stage, OpllStage::Sustain);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    EXPECT_EQ(modulator(rig, 0).output, 13);
    EXPECT_EQ(carrier(rig, 0).output, 162);
    EXPECT_EQ(level(rig), 3078);
    cyclesTo(rig, 612);
    EXPECT_EQ(modulator(rig, 0).output, 25);
    EXPECT_EQ(carrier(rig, 0).output, 247);
    EXPECT_EQ(level(rig), 4693);
    cyclesTo(rig, 648);
    EXPECT_EQ(modulator(rig, 0).output, 37);
    EXPECT_EQ(carrier(rig, 0).output, 236);
    EXPECT_EQ(level(rig), 4484);
  }
  {
    // Feedback 7.
    Rig rig = keyed({0x21, 0x21, 0x00, 0x07, 0xFF, 0xFF, 0x00, 0x00});
    cyclesTo(rig, 576);
    EXPECT_EQ(modulator(rig, 0).output, 13);
    EXPECT_EQ(carrier(rig, 0).output, 162);
    EXPECT_EQ(level(rig), 3078);
    cyclesTo(rig, 612);
    EXPECT_EQ(modulator(rig, 0).output, 171);
    EXPECT_EQ(carrier(rig, 0).output, 205);
    EXPECT_EQ(level(rig), 3895);
    cyclesTo(rig, 648);
    EXPECT_EQ(modulator(rig, 0).output, 197);
    EXPECT_EQ(carrier(rig, 0).output, -98);
    EXPECT_EQ(level(rig), -1862);
  }
  {
    // Feedback 1: π/16 of the full bend.
    Rig rig = keyed({0x21, 0x21, 0x00, 0x01, 0xFF, 0xFF, 0x00, 0x00});
    cyclesTo(rig, 612);
    EXPECT_EQ(modulator(rig, 0).output, 27);
    EXPECT_EQ(carrier(rig, 0).output, 252);
    EXPECT_EQ(level(rig), 4788);
  }
}

// "VRC7 audio", Custom Patch: the output level in 0.75 dB steps, key level scaling, the
// waveforms; Channels: the volume in 3 dB steps; Yamaha, "YM2413 Application Manual", III-1-3,
// Tables III-3, III-4, III-5, III-1-8.
TEST(Vrc7Sound, TotalLevelVolumeKeyScalingAndRectificationShapeTheOutput) {
  const auto keyed = [](const Patch& patch, std::uint8_t instrumentVolume, std::uint8_t note) {
    Rig rig = lagrange();
    patchPokes(rig, patch);
    poke(rig, 0x30, instrumentVolume);
    poke(rig, 0x10, 0x00);
    poke(rig, 0x20, note);
    return rig;
  };
  {
    // The volume.
    Rig rig = keyed(kSilentModulator, 0x01, 0x19);
    cyclesTo(rig, 576);
    EXPECT_EQ(carrier(rig, 0).output, 9);
    EXPECT_EQ(level(rig), 171);
    cyclesTo(rig, 1692);  // sample 47
    EXPECT_EQ(carrier(rig, 0).output, 180);
    EXPECT_EQ(level(rig), 3420);
    poke(rig, 0x30, 0x0F);  // volume 15, 45 dB; sample 48 at P1728 inside
    EXPECT_EQ(carrier(rig, 0).output, 1);
    EXPECT_EQ(level(rig), 19);
  }
  {
    // The modulator's total level, 8: 6 dB, 16 units.
    Rig rig = keyed({0x21, 0x21, 0x08, 0x00, 0xFF, 0xFF, 0x00, 0x00}, 0x00, 0x19);
    cyclesTo(rig, 576);
    EXPECT_EQ(modulator(rig, 0).output, 7);
    EXPECT_EQ(carrier(rig, 0).output, 98);
    EXPECT_EQ(level(rig), 1862);
  }
  {
    // The key level scaling at block 4 and the F-number's top four bits 8: 24 units at 3 dB/oct.
    Rig rig = keyed(kSilentModulator, 0x00, 0x19);
    cyclesTo(rig, 1692);
    EXPECT_EQ(level(rig), 4845);
    poke(rig, 0x03, 0x40);
    cyclesTo(rig, 6300);  // sample 175, index 256 again
    EXPECT_EQ(carrier(rig, 0).output, 91);
    EXPECT_EQ(level(rig), 1729);
    poke(rig, 0x03, 0x80);
    cyclesTo(rig, 10908);  // sample 303
    EXPECT_EQ(carrier(rig, 0).output, 151);
    EXPECT_EQ(level(rig), 2869);
    poke(rig, 0x03, 0xC0);
    cyclesTo(rig, 15516);  // sample 431
    EXPECT_EQ(carrier(rig, 0).output, 32);
    EXPECT_EQ(level(rig), 608);
  }
  {
    // 6 dB/oct at block 1: 8 − 8, no units.
    Patch patch = kSilentModulator;
    patch[3] = 0xC0;
    Rig rig = keyed(patch, 0x00, 0x13);
    cyclesTo(rig, 9756);  // sample 271, index 256
    EXPECT_EQ(level(rig), 4845);
  }
  {
    // The carrier rectified.
    Rig rig = keyed({0x01, 0x21, 0x3F, 0x10, 0x00, 0xFF, 0x00, 0x00}, 0x00, 0x19);
    cyclesTo(rig, 1692);
    EXPECT_EQ(level(rig), 4845);
    cyclesTo(rig, 3996);  // sample 111, the sine −255
    EXPECT_EQ(carrier(rig, 0).output, 0);
    EXPECT_EQ(level(rig), 0);
  }
  {
    // The modulator rectified, against the same patch without bit 3, at sample 95 where the
    // modulator's index is 640.
    Rig plain = keyed({0x21, 0x21, 0x08, 0x00, 0xFF, 0xFF, 0x00, 0x00}, 0x00, 0x19);
    Rig rectified = keyed({0x21, 0x21, 0x08, 0x08, 0xFF, 0xFF, 0x00, 0x00}, 0x00, 0x19);
    cyclesTo(plain, 3420);
    cyclesTo(rectified, 3420);
    EXPECT_EQ(modulator(plain, 0).output, -90);
    EXPECT_EQ(carrier(plain, 0).output, -120);
    EXPECT_EQ(level(plain), -2280);
    EXPECT_EQ(modulator(rectified, 0).output, 0);
    EXPECT_EQ(carrier(rectified, 0).output, -180);
    EXPECT_EQ(level(rectified), -3420);
  }
}

// "VRC7 audio", Test Register $0F, Custom Patch: T and V; Yamaha, "YM2413 Application Manual",
// III-1-2: AM and VIB, III-2, III-3.
TEST(Vrc7Sound, TheOscillatorsAndTheTestRegister) {
  const auto keyed = [](std::uint8_t test, const Patch& patch) {
    Rig rig = lagrange();
    poke(rig, 0x0F, test);
    patchPokes(rig, patch);
    poke(rig, 0x30, 0x00);
    poke(rig, 0x10, 0x00);
    poke(rig, 0x20, 0x19);  // twelve pokes, the key-on at P558
    return rig;
  };
  {
    // The tremolo at the test bit's speed: its count is 64 × (n − 1) before sample n.
    Rig rig = keyed(0x08, {0x01, 0xA1, 0x3F, 0x00, 0x00, 0xFF, 0x00, 0x00});
    ASSERT_EQ(rig.presented, 600);  // sample 16 at P576, the attack's, inside the last poke
    EXPECT_EQ(carrier(rig, 0).output, 0);
    cyclesTo(rig, 612);  // sample 17: the step 16, 2 units
    EXPECT_EQ(carrier(rig, 0).output, 12);
    EXPECT_EQ(level(rig), 228);
    cyclesTo(rig, 1728);  // sample 48: the step 47, 5 units
    EXPECT_EQ(carrier(rig, 0).output, 205);
    EXPECT_EQ(level(rig), 3895);
    cyclesTo(rig, 3816);  // sample 106: the step 105, 104 on the way down, 13 units; index 720
    EXPECT_EQ(carrier(rig, 0).output, -139);
    EXPECT_EQ(level(rig), -2641);
    cyclesTo(rig, 7596);  // sample 211: the step 0 again; index 536
    EXPECT_EQ(carrier(rig, 0).output, -37);
    EXPECT_EQ(level(rig), -703);
  }
  {
    // The vibrato at the test bit's speed: its step is (n − 1) mod 8 at sample n, the offsets 0,
    // +1, +2, +1, 0, −1, −2, −1 for an F-number of 256.
    Rig rig = keyed(0x08, {0x01, 0x61, 0x3F, 0x00, 0x00, 0xFF, 0x00, 0x00});
    ASSERT_EQ(rig.presented, 600);  // sample 16 at P576, the step 7
    EXPECT_EQ(carrier(rig, 0).phase, 2040u);
    struct Step {
      long p;
      int output;
      int level;
      std::uint32_t phase;
    };
    const std::array<Step, 7> expected{{{612, 11, 209, 4088},
                                        {648, 23, 437, 6144},
                                        {684, 37, 703, 8208},
                                        {720, 50, 950, 10264},
                                        {756, 62, 1178, 12312},
                                        {792, 74, 1406, 14352},
                                        {828, 86, 1634, 16384}}};
    for (const Step& step : expected) {
      cyclesTo(rig, step.p);
      EXPECT_EQ(carrier(rig, 0).output, step.output) << "P" << step.p;
      EXPECT_EQ(level(rig), step.level) << "P" << step.p;
      EXPECT_EQ(carrier(rig, 0).phase, step.phase) << "P" << step.p;
    }
  }
  {
    // The oscillators held.
    Rig rig = keyed(0x0A, {0x01, 0x61, 0x3F, 0x00, 0x00, 0xFF, 0x00, 0x00});
    for (long p = 612; p <= 828; p += 36) {
      cyclesTo(rig, p);
      EXPECT_EQ(opllOf(rig).vibrato, 0);
      EXPECT_EQ(opllOf(rig).tremolo, 0);
    }
    Rig at612 = keyed(0x0A, {0x01, 0x61, 0x3F, 0x00, 0x00, 0xFF, 0x00, 0x00});
    cyclesTo(at612, 612);
    EXPECT_EQ(carrier(at612, 0).output, 13);
    EXPECT_EQ(level(at612), 247);
  }
  {
    // The envelopes read as 0 dB: the carrier's attack 1 leaves it at 128, heard at full level.
    const Patch slowAttack{0x01, 0x21, 0x3F, 0x00, 0x00, 0x10, 0x00, 0x00};
    Rig rig = keyed(0x01, slowAttack);
    cyclesTo(rig, 612);
    EXPECT_EQ(carrier(rig, 0).attenuation, 128);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Attack);
    EXPECT_EQ(carrier(rig, 0).output, 13);
    EXPECT_EQ(level(rig), 247);
    Rig plain = keyed(0x00, slowAttack);
    cyclesTo(plain, 612);
    EXPECT_EQ(carrier(plain, 0).output, 0);
  }
  {
    // The phase held.
    Rig rig = keyed(0x04, kSilentModulator);
    cyclesTo(rig, 612);
    EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Sustain);
    EXPECT_EQ(carrier(rig, 0).attenuation, 0);
    EXPECT_EQ(carrier(rig, 0).phase, 0u);
    EXPECT_EQ(carrier(rig, 0).output, 0);
    EXPECT_EQ(level(rig), 0);
    cyclesTo(rig, 1728);
    EXPECT_EQ(level(rig), 0);
  }
}

// "VRC7 audio", the lead and Channels: "6 channels"; "APU Mixer".
TEST(Vrc7Sound, TheLevelSumsTheSixCarriersAtNineteenAUnit) {
  EXPECT_EQ(audioLevel(Vrc7{}), 0);
  const auto levelOf = [](const std::array<std::int16_t, 6>& carriers, std::int16_t mod = 0) {
    Vrc7 board{};
    for (std::size_t i = 0; i < carriers.size(); ++i) {
      board.opll.channels[i].carrier.output = carriers[i];
    }
    board.opll.channels[0].modulator.output = mod;
    return audioLevel(board);
  };
  EXPECT_EQ(levelOf({255, 0, 0, 0, 0, 0}), 4845);
  EXPECT_EQ(levelOf({255, 255, 255, 255, 255, 255}), 29070);
  EXPECT_EQ(levelOf({-255, -255, -255, -255, -255, -255}), -29070);
  EXPECT_EQ(levelOf({0, 0, 0, 13, 0, 0}), 247);
  EXPECT_EQ(levelOf({0, 0, 0, 0, 0, 1}), 19);
  EXPECT_EQ(levelOf({0, 0, 0, 0, 0, -1}), -19);
  EXPECT_EQ(levelOf({255, -255, 0, 0, 0, 0}), 0);
  EXPECT_EQ(levelOf({0, 0, 0, 0, 0, 0}, 255), 0);
  EXPECT_EQ(apuMix(ApuState{}, 29070), 32767);
  EXPECT_EQ(apuMix(ApuState{}, 4845), 12919);
  EXPECT_EQ(apuMix(ApuState{}, -4845), 3229);

  Rig rig = lagrange();
  patchPokes(rig, kSilentModulator);
  poke(rig, 0x30, 0x00);
  poke(rig, 0x31, 0x00);
  poke(rig, 0x10, 0x00);
  poke(rig, 0x11, 0x00);
  poke(rig, 0x20, 0x19);  // channel 0 keyed at P608, before sample 17 at P612
  poke(rig, 0x21, 0x19);  // channel 1 at P658, before sample 19 at P684
  cyclesTo(rig, 720);     // sample 20
  EXPECT_EQ(carrier(rig, 0).output, 37);
  EXPECT_EQ(carrier(rig, 1).output, 13);
  EXPECT_EQ(level(rig), 950);
  cyclesTo(rig, 756);
  EXPECT_EQ(carrier(rig, 0).output, 50);
  EXPECT_EQ(carrier(rig, 1).output, 25);
  EXPECT_EQ(level(rig), 1425);
}

// "VRC7 audio", Audio Reset: "silence the expansion audio and clear its registers (including
// tremolo LFO state, but not including vibrato LFO state)"; Yamaha, "YM2413 Application Manual",
// II-3 IC, III-1.
TEST(Vrc7Sound, TheResetBitClearsTheCoreButTheVibratoOscillator) {
  Rig rig = lagrange();
  patchPokes(rig, kSilentModulator);
  poke(rig, 0x30, 0x00);
  poke(rig, 0x10, 0x00);
  poke(rig, 0x20, 0x19);
  cyclesTo(rig, 1692);  // sample 47
  EXPECT_EQ(level(rig), 4845);
  EXPECT_EQ(opllOf(rig).sampleCounter, 47);
  EXPECT_EQ(opllOf(rig).vibrato, 47);
  EXPECT_EQ(opllOf(rig).tremolo, 47);
  EXPECT_EQ(opllOf(rig).clock, 0);
  rig.write(0xE000, 0x40);  // P1693
  EXPECT_TRUE(vrc7Of(rig).audioReset);
  for (const std::uint8_t byte : opllOf(rig).patch) EXPECT_EQ(byte, 0);
  for (const OpllChannel& channel : opllOf(rig).channels) EXPECT_EQ(channel, OpllChannel{});
  EXPECT_FALSE(opllOf(rig).testEnvelopes);
  EXPECT_FALSE(opllOf(rig).testLfoHold);
  EXPECT_FALSE(opllOf(rig).testPhaseHold);
  EXPECT_FALSE(opllOf(rig).testLfoFast);
  EXPECT_EQ(opllOf(rig).clock, 0);
  EXPECT_EQ(opllOf(rig).sampleCounter, 0);
  EXPECT_EQ(opllOf(rig).tremolo, 0);
  EXPECT_EQ(opllOf(rig).vibrato, 47);
  EXPECT_EQ(level(rig), 0);
  const Opll held = opllOf(rig);
  cycles(rig, 200);
  EXPECT_EQ(opllOf(rig), held);
  rig.write(0xE000, 0);  // P1894
  EXPECT_FALSE(vrc7Of(rig).audioReset);
  EXPECT_EQ(opllOf(rig).clock, 1);
  cycles(rig, 36);
  EXPECT_EQ(opllOf(rig).sampleCounter, 1);
  EXPECT_EQ(opllOf(rig).clock, 1);
  EXPECT_EQ(opllOf(rig).vibrato, 48);
  EXPECT_EQ(opllOf(rig).tremolo, 1);
  poke(rig, 0x20, 0x19);  // the ports open again; instrument 0 is now all zeros, attack 0
  EXPECT_TRUE(opllOf(rig).channels[0].key);
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Attack);
  samples(rig, 4);
  EXPECT_EQ(carrier(rig, 0).attenuation, 128);
  EXPECT_EQ(carrier(rig, 0).stage, OpllStage::Attack);
  EXPECT_EQ(level(rig), 0);
}

// ---- Vrc7Machine, the sound ----

// The VRC7's level on a Famicom passes through the console's one high-pass; on an NES the board
// is never asked ("VRC7 audio", Channels, the lead; "APU Mixer", the Famicom's stage; "Cartridge
// connector", Comparison). The core's sample falls on every 36th cycle from cycle 1. A frame
// holds the output 16 periods before its instant (apuSample in apu.h), so frames 0 to 14,
// more than 16 periods ahead of the note's first level on cycle 576, are 0, and frames 15 to
// 32, through cycle 1231, hold the note's first 18 periods.
TEST(Vrc7Machine, ANotesLevelEntersAFamicomsOutputAndNotAnNess) {
  ASSERT_EQ(famicomProgram().size(), 316u);
  Nes m(famicom(noteImage()));
  const auto chip = [&m]() -> const Vrc7& { return vrc7Of(m.state().board); };
  stepCycles(m, 504);
  EXPECT_FALSE(chip().opll.channels[0].key);
  EXPECT_EQ(chip().opll.channels[0].carrier.stage, OpllStage::Silent);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  EXPECT_EQ(m.state().apu.filter.highPass, 135459241984);
  stepCycles(m, 1);  // 505
  EXPECT_TRUE(chip().opll.channels[0].key);
  EXPECT_EQ(chip().opll.channels[0].carrier.stage, OpllStage::Attack);
  EXPECT_EQ(chip().opll.channels[0].carrier.phase, 0u);
  stepCycles(m, 35);  // 540, sample 15
  EXPECT_EQ(chip().opll.channels[0].carrier.stage, OpllStage::Decay);
  EXPECT_EQ(chip().opll.channels[0].carrier.attenuation, 0);
  EXPECT_EQ(chip().opll.channels[0].carrier.phase, 2048u);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 20);  // 560
  EXPECT_EQ(m.takeFrames(), Frames(15, 0));
  stepCycles(m, 15);  // 575
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 1);  // 576, sample 16
  EXPECT_EQ(chip().opll.channels[0].carrier.stage, OpllStage::Sustain);
  EXPECT_EQ(chip().opll.channels[0].carrier.output, 13);
  EXPECT_EQ(boardAudioLevel(m.state().board), 247);
  EXPECT_EQ(m.state().apu.filter.highPass, 135459780197);
  stepCycles(m, 36);  // 612, sample 17
  EXPECT_EQ(boardAudioLevel(m.state().board), 475);
  stepCycles(m, 619);  // 1231
  EXPECT_EQ(m.takeFrames(), (Frames{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 1, -1, 2, -4, 24, 269, 502}));

  Nes nes(NesConfig{.rom = noteImage()});
  stepCycles(nes, 634);
  EXPECT_EQ(boardAudioLevel(nes.state().board), 475);
  stepCycles(nes, 597);
  EXPECT_EQ(nes.takeFrames(), Frames(33, 0));
  EXPECT_EQ(nes.state().apu.filter, ApuFilter{});
}

// The frames depend on the cycles run and not on how the runs are cut or when they are drained;
// a snapshot carries the core with the rest and no reset line reaches it ("Cartridge connector",
// the pin list; "VRC7 audio", Channels).
TEST(Vrc7Machine, TwoFamicomsAgreeAndASnapshotCarriesTheCore) {
  Nes a(famicom(noteImage()));
  Nes b(famicom(noteImage()));
  Frames joined;
  for (int frame = 0; frame < 3; ++frame) {
    (void)a.run(kFrame);
    const Frames frames = a.takeFrames();
    joined.insert(joined.end(), frames.begin(), frames.end());
  }
  stepCycles(b, 1000);
  (void)b.run(3 * kFrame - 12000);
  EXPECT_EQ(b.takeFrames(), joined);
  EXPECT_EQ(b.state(), a.state());
  bool sounded = false;
  for (const std::int16_t frame : joined) sounded = sounded || frame > 0;
  EXPECT_TRUE(sounded);

  Nes c(famicom(noteImage()));
  c.restore(a.state());
  EXPECT_EQ(c.state(), a.state());
  EXPECT_TRUE(vrc7Of(c.state().board).opll.channels[0].key);
  EXPECT_EQ(vrc7Of(c.state().board).opll.channels[0].carrier.stage, OpllStage::Sustain);
  EXPECT_EQ(boardAudioLevel(c.state().board), boardAudioLevel(a.state().board));
  (void)c.run(kFrame);
  (void)a.run(kFrame);
  EXPECT_EQ(c.state(), a.state());
  EXPECT_EQ(c.takeFrames(), a.takeFrames());
  const Vrc7 kept = vrc7Of(a.state().board);
  a.reset();
  EXPECT_EQ(vrc7Of(a.state().board), kept);
}

}  // namespace
