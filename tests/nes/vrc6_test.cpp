#include "neasant/apu/apu.h"
#include "neasant/mappers/vrc6.h"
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

// The VRC6 on the pins and on the machine: the two variants' registers, the banking and the
// nametables under $B003, the interrupt unit written whole, the two pulses and the sawtooth cycle
// by cycle, and the level into a Famicom's output. Each case names the NESdev wiki page and
// section it is read from, "VRC6", "VRC6 audio", "VRC IRQ", "APU Mixer", "Cartridge connector",
// "iNES", "NES 2.0", "CPU interrupts" and "APU Frame Counter".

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
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::Vrc6;
using neasant::Vrc6Pulse;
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

constexpr std::size_t kUnit = 16384;    // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;  // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;  // the marked image's PRG bank
constexpr std::size_t kChrBank = 1024;  // the marked image's CHR bank

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The prefix every refusal of a mapper that is not built opens with.
constexpr std::string_view kNotBuilt = " is not built; the boards built are 0 (NROM)";

// A pulse at volume 15 in the mixer's units: fifteen of the DAC's steps of 326, below 0.
constexpr std::int16_t kFullPulse = -4890;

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
// at offset 0, its high byte at offset 1 and its low byte ^ $FF at offset $3FF. A 16 KB bank `j`
// reads 2j and 2j + 1 at its two halves' first bytes.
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

const Vrc6& vrc6Of(const Board& board) {
  return std::get<Vrc6>(board);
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
  CpuAnswer read(std::uint16_t address) { return readOpen(address, 0x5A); }
  CpuAnswer readOpen(std::uint16_t address, std::uint8_t bus) {
    CpuPins pins{.address = address, .data = bus};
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
  // An address alone on the PPU's lines, with neither strobe low.
  PpuPins present(std::uint16_t address) {
    PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
    (void)boardPpuAccess(board, c, pins, chrRam);
    return pins;
  }
  std::uint8_t chr(std::uint16_t address) { return ppuRead(address).second.data; }
};

const Vrc6& vrc6Of(const Rig& rig) {
  return vrc6Of(rig.board);
}

std::int16_t level(const Rig& rig) {
  return audioLevel(vrc6Of(rig));
}

// The library's shapes the cases run on. Akumajou Densetsu: 256 KB of PRG ROM as 32 marked 8 KB
// banks, sixteen of 16 KB, 128 KB of CHR ROM as 128 banks, horizontal, the 8 KB of PRG RAM an
// iNES header infers; mapper 24, the page's addresses. Madara: mapper 26, 256 KB of CHR ROM.
// Esper Dream 2: mapper 26, 128 KB of CHR ROM, 8 KB of battery RAM.
Rig akumajou() {
  return Rig(markedImage(vrcHeader(24, 16, 16), 32, 128));
}
Rig madara() {
  return Rig(markedImage(vrcHeader(26, 16, 32), 32, 256));
}
Rig esper() {
  return Rig(markedImage(vrcHeader(26, 16, 16, false, true), 32, 128));
}

// `n` CPU presentations, each a read of $0000, which the board leaves alone.
void cycles(Rig& rig, int n) {
  for (int i = 0; i < n; ++i) EXPECT_EQ(rig.read(0x0000), (CpuAnswer{false, 0x5A}));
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
constexpr Lines kOneZeroZeroOne{true, false, false, true};

// The byte each nametable's first address answers from CHR ROM, with the console's RAM
// disabled.
std::array<std::uint8_t, 4> romNametables(Rig& rig) {
  std::array<std::uint8_t, 4> bytes{};
  const std::array<std::uint16_t, 4> nametables{0x2000, 0x2400, 0x2800, 0x2C00};
  for (std::size_t i = 0; i < nametables.size(); ++i) {
    const auto [answered, pins] = rig.ppuRead(nametables[i]);
    EXPECT_TRUE(answered);
    EXPECT_FALSE(pins.ciramEnable);
    bytes[i] = pins.data;
  }
  return bytes;
}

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

// A board built for `header` under `overrides` holds a VRC6 at power-on.
void expectVrc6Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Vrc6>(board));
  EXPECT_EQ(std::get<Vrc6>(board), Vrc6{});
}

// The pulse program: $9000 <- $8F, pulse 1 at volume 15 with the mode bit; $9002 <- $80, the
// enable with period 0; a jump to itself at $E00A.
const Bytes kPulseStepProgram{0xA9, 0x8F, 0x8D, 0x00, 0x90, 0xA9, 0x80,
                              0x8D, 0x02, 0x90, 0x4C, 0x0A, 0xE0};

// The interrupt program on mapper 26: the frame interrupt inhibited; the latch 0 through $F000;
// the control $07 through $F002, the control's address on mapper 26, A, E and M set; CLI; a jump
// to itself at $E010. Its handler: INC $05; a store to $F001, the acknowledge on mapper 26; RTI.
const Bytes kIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D, 0x00, 0xF0,
                        0xA9, 0x07, 0x8D, 0x02, 0xF0, 0x58, 0x4C, 0x10, 0xE0};
const Bytes kIrqHandler{0xE6, 0x05, 0x8D, 0x01, 0xF0, 0x40};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

Bytes pulseStepImage() {
  return programImage(vrcHeader(24, 8, 16), 16, kPulseStepProgram);
}
Bytes irqImage() {
  return programImage(vrcHeader(26, 8, 16), 16, kIrqProgram, kIrqHandler);
}
Bytes vrc4Image() {
  return programImage(vrcHeader(21, 8, 16), 16, kIdleProgram);
}

// ---- Vrc6Board ----

// "VRC6", the infobox, Banks; "iNES", Flags 6; "NES 2.0", byte 8.
TEST(Vrc6Board, BoardForRefusals) {
  const std::string prg =
      "VRC6 carries a power of two from 16 KB to 256 KB of PRG ROM in 16 KB and 8 KB banks; the "
      "header declares ";
  EXPECT_EQ(refusal(vrcHeader(24, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(vrcHeader(24, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(vrcHeader(24, 32, 16)), prg + "524288 bytes");
  const std::string chr =
      "VRC6 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(vrcHeader(24, 16, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(24, 16, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(24, 16, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(26, 16, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(24, 16, 16), {.prgRamBytes = 2048}),
            "VRC6 carries 8 KB of PRG RAM or none; the header declares 2048 bytes");
  EXPECT_EQ(refusal(vrcHeader(24, 16, 16), {.prgRamBytes = 16384}),
            "VRC6 carries 8 KB of PRG RAM or none; the header declares 16384 bytes");
  EXPECT_EQ(refusal(vrcHeader(24, 16, 16), {.mirroring = Mirroring::FourScreen}),
            "VRC6 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 16,
                                .chrUnits = 16,
                                .mapper = 26,
                                .alternativeNametables = true})),
            "VRC6 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  EXPECT_EQ(refusal(vrcNes2Header(24, 16, 16, 1)),
            "no submapper of mapper 24 is defined; the header names 1");
  EXPECT_EQ(refusal(vrcHeader(26, 16, 16), {.submapper = 2}),
            "no submapper of mapper 26 is defined; the header names 2");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("23 (VRC2, VRC4), 24 (VRC6), 25 (VRC2, VRC4), 26 (VRC6), 32 (G-101), "
                         "33 (TC0190), 34 (BNROM)"),
            std::string::npos)
      << unbuilt;
}

// "VRC6", the infobox; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8 and 10.
TEST(Vrc6Board, BoardForAcceptsEveryShape) {
  expectVrc6Accepted(vrcHeader(24, 16, 16));
  expectVrc6Accepted(vrcHeader(26, 16, 32));
  expectVrc6Accepted(vrcHeader(26, 16, 16, false, true));
  expectVrc6Accepted(vrcHeader(24, 1, 1));
  expectVrc6Accepted(vrcHeader(26, 2, 2));
  expectVrc6Accepted(vrcHeader(24, 16, 32));
  expectVrc6Accepted(vrcHeader(24, 16, 16), {.prgRamBytes = 0});
  expectVrc6Accepted(vrcHeader(24, 16, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectVrc6Accepted(vrcHeader(24, 16, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectVrc6Accepted(vrcHeader(24, 16, 16), {.mirroring = Mirroring::Vertical});
  expectVrc6Accepted(vrcNes2Header(26, 16, 16, 0));
  expectVrc6Accepted(vrcNes2Header(24, 16, 16, 0, 0, 7, true));

  const Cartridge esperDream = cartridgeOf(vrcHeader(26, 16, 16, false, true));
  EXPECT_EQ(esperDream.mapper, 26);
  EXPECT_EQ(esperDream.submapper, 0);
  EXPECT_EQ(esperDream.prgRom.size(), 262144u);
  EXPECT_EQ(esperDream.chrRom.size(), 131072u);
  EXPECT_EQ(esperDream.chrRamBytes, 0u);
  EXPECT_EQ(esperDream.prgRamBytes, 8192u);
  EXPECT_TRUE(esperDream.battery);
  EXPECT_EQ(esperDream.mirroring, Mirroring::Horizontal);
  const Cartridge madaraCartridge = cartridgeOf(vrcHeader(26, 16, 32));
  EXPECT_EQ(madaraCartridge.chrRom.size(), 262144u);
  EXPECT_FALSE(madaraCartridge.battery);
  EXPECT_EQ(cartridgeOf(vrcHeader(24, 16, 16)).mapper, 24);
}

// "VRC6", Banks, PPU Banking Style, Mirroring: Other; "VRC6 audio", Pulse Channels. Every
// register is 0 at power-on, the page giving no value.
TEST(Vrc6Board, PowerOnMapsBankZeroUnderTheFixedLastWithTheRamDisabled) {
  const Vrc6 chip{};
  EXPECT_EQ(chip.prgBank16, 0);
  EXPECT_EQ(chip.prgBank8, 0);
  EXPECT_EQ(chip.chrMode, 0);
  EXPECT_EQ(chip.mirroringMode, 0);
  EXPECT_FALSE(chip.romNametables);
  EXPECT_FALSE(chip.a10FromMode);
  EXPECT_FALSE(chip.prgRamEnabled);
  for (const std::uint8_t bank : chip.chrBanks) EXPECT_EQ(bank, 0);
  const Vrc6Pulse pulse{};
  EXPECT_EQ(chip.pulse[0], pulse);
  EXPECT_EQ(chip.pulse[1], pulse);
  EXPECT_EQ(pulse.volume, 0);
  EXPECT_EQ(pulse.duty, 0);
  EXPECT_EQ(pulse.period, 0);
  EXPECT_EQ(pulse.timer, 0);
  EXPECT_FALSE(pulse.mode);
  EXPECT_FALSE(pulse.enabled);
  EXPECT_EQ(pulse.step, 15);
  EXPECT_EQ(chip.sawRate, 0);
  EXPECT_EQ(chip.sawPeriod, 0);
  EXPECT_EQ(chip.sawTimer, 0);
  EXPECT_EQ(chip.sawStep, 0);
  EXPECT_EQ(chip.sawAccumulator, 0);
  EXPECT_FALSE(chip.sawEnabled);
  EXPECT_FALSE(chip.halt);
  EXPECT_FALSE(chip.frequency16x);
  EXPECT_FALSE(chip.frequency256x);
  EXPECT_EQ(chip.irq, VrcIrq{});

  Rig rig = akumajou();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xE0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x0400), 0);
  EXPECT_EQ(rig.chr(0x1C00), 0);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  const auto [answered, nametable] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(nametable.data, 0x5A);
  EXPECT_TRUE(nametable.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(level(rig), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig other = madara();
  EXPECT_EQ(other.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_EQ(other.read(0x8000), (CpuAnswer{true, 0}));
}

// "VRC6", the lead, Registers and its variants table: "VRC6a: A0, A1", "VRC6b: A1, A0", and the
// mirrors by $F003; "VRC6 audio", the lead.
TEST(Vrc6Board, TheTwoVariantsReadAddressLinesZeroAndOneTheOtherWayAbout) {
  Rig a = akumajou();
  a.write(0xD000, 5);
  EXPECT_EQ(vrc6Of(a).chrBanks[0], 5);
  a.write(0xD001, 6);
  EXPECT_EQ(vrc6Of(a).chrBanks[1], 6);
  a.write(0xD002, 7);
  EXPECT_EQ(vrc6Of(a).chrBanks[2], 7);
  a.write(0xD003, 8);
  EXPECT_EQ(vrc6Of(a).chrBanks[3], 8);
  a.write(0xE000, 9);
  a.write(0xE001, 10);
  a.write(0xE002, 11);
  a.write(0xE003, 12);
  EXPECT_EQ(vrc6Of(a).chrBanks[4], 9);
  EXPECT_EQ(vrc6Of(a).chrBanks[5], 10);
  EXPECT_EQ(vrc6Of(a).chrBanks[6], 11);
  EXPECT_EQ(vrc6Of(a).chrBanks[7], 12);
  a.write(0xDE6A, 0x13);
  EXPECT_EQ(vrc6Of(a).chrBanks[2], 0x13);
  a.write(0xDFFC, 0x14);
  EXPECT_EQ(vrc6Of(a).chrBanks[0], 0x14);
  a.write(0x9001, 0x8F);
  EXPECT_EQ(vrc6Of(a).pulse[0].period, 0x08F);
  EXPECT_FALSE(vrc6Of(a).pulse[0].enabled);
  a.write(0x9002, 0x0F);
  EXPECT_EQ(vrc6Of(a).pulse[0].period, 0xF8F);
  EXPECT_FALSE(vrc6Of(a).pulse[0].enabled);
  a.write(0x9002, 0x80);
  EXPECT_TRUE(vrc6Of(a).pulse[0].enabled);
  EXPECT_EQ(vrc6Of(a).pulse[0].period, 0x08F);

  Rig b = madara();
  b.write(0xD000, 5);
  EXPECT_EQ(vrc6Of(b).chrBanks[0], 5);
  b.write(0xD001, 6);
  EXPECT_EQ(vrc6Of(b).chrBanks[2], 6);
  b.write(0xD002, 7);
  EXPECT_EQ(vrc6Of(b).chrBanks[1], 7);
  b.write(0xD003, 8);
  EXPECT_EQ(vrc6Of(b).chrBanks[3], 8);
  b.write(0xE001, 10);
  EXPECT_EQ(vrc6Of(b).chrBanks[6], 10);
  b.write(0xE002, 11);
  EXPECT_EQ(vrc6Of(b).chrBanks[5], 11);
  b.write(0x9002, 0x0F);
  EXPECT_EQ(vrc6Of(b).pulse[0].period, 0x00F);
  EXPECT_FALSE(vrc6Of(b).pulse[0].enabled);
  b.write(0x9001, 0x8F);
  EXPECT_EQ(vrc6Of(b).pulse[0].period, 0xF0F);
  EXPECT_TRUE(vrc6Of(b).pulse[0].enabled);
  b.write(0xA002, 0x34);
  EXPECT_EQ(vrc6Of(b).pulse[1].period, 0x034);
  b.write(0xB001, 0x81);
  EXPECT_TRUE(vrc6Of(b).sawEnabled);
  EXPECT_EQ(vrc6Of(b).sawPeriod, 0x100);
  b.write(0xB002, 0xCD);
  EXPECT_EQ(vrc6Of(b).sawPeriod, 0x1CD);
  b.write(0xF002, 6);
  EXPECT_TRUE(vrc6Of(b).irq.enabled);
  EXPECT_TRUE(vrc6Of(b).irq.cycleMode);
  b.write(0xF001, 0);
  EXPECT_FALSE(vrc6Of(b).irq.enabled);

  for (Rig* rig : {&a, &b}) {
    rig->write(0xB003, 0x20);
    EXPECT_TRUE(vrc6Of(*rig).a10FromMode);
    rig->write(0x9003, 1);
    EXPECT_TRUE(vrc6Of(*rig).halt);
    rig->write(0x8001, 3);
    EXPECT_EQ(vrc6Of(*rig).prgBank16, 3);
    rig->write(0xC002, 4);
    EXPECT_EQ(vrc6Of(*rig).prgBank8, 4);
  }
}

// "VRC6", Banks, 16k PRG Select ".... PPPP", 8k PRG Select "...P PPPP"; "Mirroring", Memory
// Mirroring: a bank above the ROM's count wraps.
TEST(Vrc6Board, ThePrgSelectsBankSixteenAndEightKilobytesUnderTheFixedLast) {
  Rig rig = akumajou();
  const auto fixedLast = [&rig] {
    EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
    EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xE0}));
  };
  rig.write(0x8000, 5);
  EXPECT_EQ(vrc6Of(rig).prgBank16, 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 10}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 11}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xF5}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF4}));
  rig.write(0x8001, 6);
  EXPECT_EQ(rig.read(0x8000).second, 12);
  rig.write(0x8002, 7);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  rig.write(0x8003, 8);
  EXPECT_EQ(rig.read(0x8000).second, 16);
  EXPECT_EQ(rig.read(0xA000).second, 17);
  rig.write(0x8FFF, 15);
  EXPECT_EQ(rig.read(0x8000).second, 30);
  EXPECT_EQ(rig.read(0xA000).second, 31);
  rig.write(0x8000, 0x1F);
  EXPECT_EQ(vrc6Of(rig).prgBank16, 15);
  EXPECT_EQ(rig.read(0x8000).second, 30);
  rig.write(0x8000, 0x10);
  EXPECT_EQ(rig.read(0x8000).second, 0);
  fixedLast();
  rig.write(0xC000, 5);
  EXPECT_EQ(vrc6Of(rig).prgBank8, 5);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xFA}));
  rig.write(0xC001, 0x1F);
  EXPECT_EQ(rig.read(0xC000).second, 31);
  rig.write(0xC002, 0x3F);
  EXPECT_EQ(vrc6Of(rig).prgBank8, 31);
  rig.write(0xC003, 0x20);
  EXPECT_EQ(vrc6Of(rig).prgBank8, 0);
  EXPECT_EQ(rig.read(0xC000).second, 0);
  fixedLast();

  Rig small(markedImage(vrcHeader(24, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 1);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 1);
  small.write(0xC000, 1);
  EXPECT_EQ(small.read(0xC000).second, 1);
  small.write(0xC000, 2);
  EXPECT_EQ(small.read(0xC000).second, 0);

  Rig mid(markedImage(vrcHeader(24, 4, 8), 8, 64));
  mid.write(0x8000, 5);
  EXPECT_EQ(mid.read(0x8000).second, 2);
  EXPECT_EQ(mid.read(0xA000).second, 3);
  mid.write(0xC000, 9);
  EXPECT_EQ(mid.read(0xC000).second, 1);
  EXPECT_EQ(mid.read(0xE000).second, 7);
}

// "VRC6", Banks: "$6000-$7FFF: 8 KB PRG-RAM bank, fixed"; PPU Banking Style, bit 7 "PRG RAM
// enable". The window is open bus and takes no write while the bit is clear.
TEST(Vrc6Board, ThePrgRamFollowsTheControlRegistersBitSeven) {
  Rig rig = esper();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  rig.write(0xB003, 0x80);
  EXPECT_TRUE(vrc6Of(rig).prgRamEnabled);
  EXPECT_EQ(vrc6Of(rig).chrMode, 0);
  EXPECT_FALSE(vrc6Of(rig).a10FromMode);
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(rig.write(0x7FFF, 0x42));
  EXPECT_EQ(rig.prgRam[8191], 0x42);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{true, 0}));
  rig.write(0xB003, 0xA0);
  EXPECT_TRUE(vrc6Of(rig).prgRamEnabled);
  EXPECT_TRUE(vrc6Of(rig).a10FromMode);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  rig.write(0xB003, 0x20);
  EXPECT_FALSE(vrc6Of(rig).prgRamEnabled);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 0x99));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));

  Rig none(markedImage(vrcHeader(24, 16, 16), 32, 128), {.prgRamBytes = 0});
  none.write(0xB003, 0x80);
  EXPECT_EQ(none.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(none.write(0x6000, 1));
}

// "VRC6", Banks: eight "1 KB switchable CHR ROM bank" windows; CHR Select 0…7 and its first
// table, and the two paragraphs on bit 5: "When bit 5 of $B003 is set, 2 KiB pattern table
// banks pass PPU A10 through (ignoring the LSB of the register)", "When bit 5 of $B003 is
// clear, … causing 2 KiB banks to have duplicate 1 KiB halves"; "Mirroring", Memory Mirroring.
TEST(Vrc6Board, TheChrModesLayTheEightRegistersOverThePatternTables) {
  using Windows = std::array<std::uint8_t, 8>;
  Rig rig = akumajou();
  rig.write(0xD000, 10);
  rig.write(0xD001, 11);
  rig.write(0xD002, 12);
  rig.write(0xD003, 13);
  rig.write(0xE000, 14);
  rig.write(0xE001, 15);
  rig.write(0xE002, 16);
  rig.write(0xE003, 17);
  rig.write(0xB003, 0x20);
  EXPECT_EQ(windows(rig), (Windows{10, 11, 12, 13, 14, 15, 16, 17}));
  EXPECT_EQ(rig.chr(0x03FF), 0xF5);
  EXPECT_EQ(rig.chr(0x0001), 0);
  rig.write(0xB003, 0x00);
  EXPECT_EQ(windows(rig), (Windows{10, 11, 12, 13, 14, 15, 16, 17}));
  rig.write(0xB003, 0x21);
  EXPECT_EQ(windows(rig), (Windows{10, 11, 10, 11, 12, 13, 12, 13}));
  rig.write(0xB003, 0x01);
  EXPECT_EQ(windows(rig), (Windows{10, 10, 11, 11, 12, 12, 13, 13}));
  rig.write(0xB003, 0x22);
  EXPECT_EQ(windows(rig), (Windows{10, 11, 12, 13, 14, 15, 14, 15}));
  rig.write(0xB003, 0x23);
  EXPECT_EQ(windows(rig), (Windows{10, 11, 12, 13, 14, 15, 14, 15}));
  rig.write(0xB003, 0x02);
  EXPECT_EQ(windows(rig), (Windows{10, 11, 12, 13, 14, 14, 15, 15}));
  rig.write(0xD000, 11);
  rig.write(0xB003, 0x21);
  EXPECT_EQ(rig.chr(0x0000), 10);
  EXPECT_EQ(rig.chr(0x0400), 11);
  rig.write(0xB003, 0x01);
  EXPECT_EQ(rig.chr(0x0000), 11);
  EXPECT_EQ(rig.chr(0x0400), 11);
  rig.write(0xD000, 0x85);
  rig.write(0xB003, 0x20);
  EXPECT_EQ(rig.chr(0x0000), 5);
  rig.write(0xD000, 0xFF);
  EXPECT_EQ(rig.chr(0x0000), 0x7F);
  EXPECT_EQ(rig.chr(0x03FF), 0x80);

  Rig large = madara();
  large.write(0xD000, 0x85);
  EXPECT_EQ(large.chr(0x0000), 0x85);
  EXPECT_EQ(large.chr(0x0001), 0);
  const auto [answered, pins] = large.ppuWrite(0x0000, 0x99);
  EXPECT_TRUE(answered);
  EXPECT_EQ(large.c.chrRom[0], 0);
}

// "VRC6", PPU Banking Style; CHR Select 0…7's second table; Mirroring: Mode 0, Mode 1, Mode 2,
// Mode 3 and Other; "Mirroring", Vertical, Horizontal, Single-Screen; "Cartridge connector",
// CIRAM A10 and /CE. A nametable reads the register [$B003] & $07 names, its A10 the mirroring
// rule's under bit 5 and the register's low bit otherwise.
TEST(Vrc6Board, TheMirroringModesDriveCiramA10) {
  struct Expected {
    std::uint8_t control;
    Lines lines;
    Mirroring arrangement;
  };
  const auto check = [](Rig& rig, const Expected& expected) {
    rig.write(0xB003, expected.control);
    EXPECT_EQ(lines(rig), expected.lines) << "$B003 = " << int{expected.control};
    EXPECT_EQ(boardMirroring(rig.board, rig.c), expected.arrangement)
        << "$B003 = " << int{expected.control};
  };
  Rig rig = akumajou();
  rig.write(0xE000, 1);
  rig.write(0xE001, 0);
  rig.write(0xE002, 0);
  rig.write(0xE003, 1);
  const std::array<Expected, 34> table{{
      {0x20, kVerticalLines, Mirroring::Vertical},
      {0x24, kHorizontalLines, Mirroring::Horizontal},
      {0x28, kLowLines, Mirroring::SingleScreenLower},
      {0x2C, kHighLines, Mirroring::SingleScreenUpper},
      {0x21, kOneZeroZeroOne, Mirroring::Other},
      {0x25, kOneZeroZeroOne, Mirroring::Other},
      {0x29, kOneZeroZeroOne, Mirroring::Other},
      {0x2D, kOneZeroZeroOne, Mirroring::Other},
      {0x22, kVerticalLines, Mirroring::Vertical},
      {0x2A, kVerticalLines, Mirroring::Vertical},
      {0x26, kHorizontalLines, Mirroring::Horizontal},
      {0x2E, kHorizontalLines, Mirroring::Horizontal},
      {0x23, kHorizontalLines, Mirroring::Horizontal},
      {0x27, kVerticalLines, Mirroring::Vertical},
      {0x2B, kHighLines, Mirroring::SingleScreenUpper},
      {0x2F, kLowLines, Mirroring::SingleScreenLower},
      {0x00, kHorizontalLines, Mirroring::Horizontal},
      {0x06, kHorizontalLines, Mirroring::Horizontal},
      {0x07, kHorizontalLines, Mirroring::Horizontal},
      {0x08, kHorizontalLines, Mirroring::Horizontal},
      {0x0E, kHorizontalLines, Mirroring::Horizontal},
      {0x0F, kHorizontalLines, Mirroring::Horizontal},
      {0x02, kVerticalLines, Mirroring::Vertical},
      {0x03, kVerticalLines, Mirroring::Vertical},
      {0x04, kVerticalLines, Mirroring::Vertical},
      {0x0A, kVerticalLines, Mirroring::Vertical},
      {0x0B, kVerticalLines, Mirroring::Vertical},
      {0x0C, kVerticalLines, Mirroring::Vertical},
      {0x01, kOneZeroZeroOne, Mirroring::Other},
      {0x05, kOneZeroZeroOne, Mirroring::Other},
      {0x09, kOneZeroZeroOne, Mirroring::Other},
      {0x0D, kOneZeroZeroOne, Mirroring::Other},
      {0x60, kVerticalLines, Mirroring::Vertical},
      {0xA0, kVerticalLines, Mirroring::Vertical},
  }};
  for (const Expected& expected : table) check(rig, expected);
  EXPECT_TRUE(vrc6Of(rig).prgRamEnabled);
  rig.write(0xB003, 0x60);
  EXPECT_TRUE(vrc6Of(rig).a10FromMode);
  EXPECT_FALSE(vrc6Of(rig).prgRamEnabled);
  rig.write(0xE002, 1);
  check(rig, {0x00, kHighLines, Mirroring::SingleScreenUpper});
  rig.write(0xE003, 0);
  check(rig, {0x00, Lines{true, true, false, false}, Mirroring::Other});
  check(rig, {0x02, Lines{true, false, true, false}, Mirroring::Other});
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);

  Rig fresh = akumajou();
  EXPECT_EQ(lines(fresh), kLowLines);
  EXPECT_EQ(boardMirroring(fresh.board, fresh.c), Mirroring::SingleScreenLower);
}

// "VRC6", PPU Banking Style, bit 4 "1: Nametables come from CHRROM"; Mirroring: Mode 0's ROM
// table, Mode 1, Mode 3, Other; "Cartridge connector", /CE: the console's RAM disabled.
TEST(Vrc6Board, RomNametablesAnswerFromChrRomWithTheConsolesRamDisabled) {
  using Bytes4 = std::array<std::uint8_t, 4>;
  Rig rig = akumajou();
  rig.write(0xE000, 16);
  rig.write(0xE001, 19);
  rig.write(0xE002, 20);
  rig.write(0xE003, 23);
  rig.write(0xB003, 0x30);
  EXPECT_EQ(romNametables(rig), (Bytes4{20, 21, 22, 23}));
  EXPECT_TRUE(rig.ppuRead(0x23FF).first);
  EXPECT_EQ(rig.ppuRead(0x23FF).second.data, 0xEB);
  EXPECT_TRUE(rig.ppuRead(0x3000).first);
  EXPECT_EQ(rig.ppuRead(0x3000).second.data, 20);
  EXPECT_FALSE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_EQ(rig.ppuRead(0x3C00).second.data, 23);
  EXPECT_EQ(rig.ppuRead(0x3FFF).second.data, 0xE8);
  EXPECT_TRUE(rig.ppuWrite(0x2000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[20 * 1024], 20);
  const PpuPins alone = rig.present(0x2000);
  EXPECT_FALSE(alone.ciramEnable);
  EXPECT_EQ(alone.data, 0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(rig.chr(0x0000), 0);
  const std::array<std::pair<std::uint8_t, Bytes4>, 11> table{{
      {0x34, {20, 22, 21, 23}},
      {0x38, {20, 20, 22, 22}},
      {0x3C, {21, 23, 21, 23}},
      {0x31, {16, 19, 20, 23}},
      {0x33, {20, 22, 21, 23}},
      {0x37, {20, 21, 22, 23}},
      {0x3B, {21, 23, 21, 23}},
      {0x3F, {20, 20, 22, 22}},
      {0x10, {20, 20, 23, 23}},
      {0x11, {16, 19, 20, 23}},
      {0x12, {20, 23, 20, 23}},
  }};
  for (const auto& [control, bytes] : table) {
    rig.write(0xB003, control);
    EXPECT_EQ(romNametables(rig), bytes) << "$B003 = " << int{control};
  }
  rig.write(0xB003, 0x31);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0xB003, 0x20);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);

  Rig small(markedImage(vrcHeader(24, 16, 1), 32, 8));
  small.write(0xE002, 20);
  small.write(0xB003, 0x30);
  EXPECT_TRUE(small.ppuRead(0x2000).first);
  EXPECT_EQ(small.ppuRead(0x2000).second.data, 4);
}

// "VRC6", IRQ control: "$F000: LLLL LLLL - IRQ Latch; $F001: .... .MEA - IRQ Control; $F002:
// .... .... - IRQ Acknowledge"; "VRC IRQ", IRQ Latch, IRQ Control, IRQ Acknowledge, Operation.
// The unit moves before the access; the halt stops the sound and not the unit.
TEST(Vrc6Board, TheIrqRegistersReachTheUnitWholeOnBothVariants) {
  Rig rig = akumajou();
  const auto irq = [&rig] { return vrc6Of(rig).irq; };
  rig.write(0xF000, 0x3D);
  EXPECT_EQ(irq().latch, 0x3D);
  rig.write(0xF000, 0xFF);
  EXPECT_EQ(irq().latch, 0xFF);
  rig.write(0xF000, 0x3D);
  EXPECT_EQ(irq().latch, 0x3D);
  rig.write(0xF001, 7);
  EXPECT_TRUE(irq().enabled);
  EXPECT_TRUE(irq().enableAfterAcknowledge);
  EXPECT_TRUE(irq().cycleMode);
  EXPECT_EQ(irq().counter, 0x3D);
  EXPECT_EQ(irq().prescaler, 341);
  EXPECT_FALSE(irq().pending);
  rig.write(0xF002, 0);
  EXPECT_EQ(irq().counter, 0x3E);
  EXPECT_FALSE(irq().pending);
  EXPECT_TRUE(irq().enabled);
  rig.write(0xF001, 1);
  EXPECT_FALSE(irq().enabled);
  EXPECT_FALSE(irq().cycleMode);
  EXPECT_TRUE(irq().enableAfterAcknowledge);
  EXPECT_EQ(irq().counter, 0x3F);
  EXPECT_EQ(irq().prescaler, 341);
  cycles(rig, 5);
  EXPECT_EQ(irq().counter, 0x3F);
  rig.write(0xF002, 0);
  EXPECT_TRUE(irq().enabled);
  EXPECT_EQ(irq().counter, 0x3F);
  EXPECT_EQ(irq().prescaler, 341);
  cycles(rig, 1);
  EXPECT_EQ(irq().prescaler, 338);
  Rig before = rig;
  (void)before.read(0x0000);
  EXPECT_TRUE(rig.write(0xF003, 0));
  EXPECT_EQ(vrc6Of(rig), vrc6Of(before));
  EXPECT_EQ(irq().prescaler, 335);
  rig.write(0x9003, 1);
  EXPECT_EQ(irq().prescaler, 332);
  cycles(rig, 3);
  EXPECT_EQ(irq().prescaler, 323);

  Rig trip = akumajou();
  const auto tripIrq = [&trip] { return vrc6Of(trip).irq; };
  trip.write(0xF000, 0xFE);
  trip.write(0xF001, 6);
  EXPECT_EQ(tripIrq().counter, 0xFE);
  cycles(trip, 1);
  EXPECT_EQ(tripIrq().counter, 0xFF);
  EXPECT_FALSE(tripIrq().pending);
  cycles(trip, 1);
  EXPECT_EQ(tripIrq().counter, 0xFE);
  EXPECT_TRUE(tripIrq().pending);
  EXPECT_TRUE(irqAsserted(vrc6Of(trip)));
  EXPECT_TRUE(boardIrqAsserted(trip.board));
  cycles(trip, 1);
  EXPECT_EQ(tripIrq().counter, 0xFF);
  EXPECT_TRUE(tripIrq().pending);
  trip.write(0xF002, 0);
  EXPECT_EQ(tripIrq().counter, 0xFE);
  EXPECT_FALSE(tripIrq().pending);
  EXPECT_FALSE(tripIrq().enabled);
  cycles(trip, 3);
  EXPECT_EQ(tripIrq().counter, 0xFE);
  EXPECT_FALSE(tripIrq().pending);

  // $F003 names no register: a write there with the interrupt pending acknowledges nothing.
  Rig pending = akumajou();
  pending.write(0xF000, 0xFE);
  pending.write(0xF001, 6);
  cycles(pending, 2);
  EXPECT_TRUE(vrc6Of(pending).irq.pending);
  EXPECT_TRUE(pending.write(0xF003, 0));
  EXPECT_TRUE(vrc6Of(pending).irq.pending);
  EXPECT_TRUE(vrc6Of(pending).irq.enabled);
  EXPECT_EQ(vrc6Of(pending).irq.counter, 0xFF);

  Rig other = madara();
  const auto otherIrq = [&other] { return vrc6Of(other).irq; };
  other.write(0xF000, 0xFE);
  other.write(0xF001, 7);
  EXPECT_FALSE(otherIrq().enabled);
  other.write(0xF002, 6);
  EXPECT_EQ(otherIrq().counter, 0xFE);
  EXPECT_TRUE(otherIrq().enabled);
  EXPECT_TRUE(otherIrq().cycleMode);
  cycles(other, 2);
  EXPECT_TRUE(otherIrq().pending);
  other.write(0xF001, 0);
  EXPECT_FALSE(otherIrq().pending);
  EXPECT_FALSE(otherIrq().enabled);
  Rig otherBefore = other;
  (void)otherBefore.read(0x0000);
  EXPECT_TRUE(other.write(0xF003, 1));
  EXPECT_EQ(vrc6Of(other), vrc6Of(otherBefore));

  Rig scan = akumajou();
  const auto scanIrq = [&scan] { return vrc6Of(scan).irq; };
  scan.write(0xF000, 0xFF);
  scan.write(0xF001, 3);
  EXPECT_EQ(scanIrq().prescaler, 341);
  EXPECT_EQ(scanIrq().counter, 0xFF);
  EXPECT_FALSE(scanIrq().cycleMode);
  cycles(scan, 113);
  EXPECT_EQ(scanIrq().prescaler, 2);
  EXPECT_FALSE(scanIrq().pending);
  cycles(scan, 1);
  EXPECT_EQ(scanIrq().prescaler, 340);
  EXPECT_TRUE(scanIrq().pending);
  const VrcIrq held = scanIrq();
  (void)scan.present(0x1000);
  (void)scan.ppuRead(0x0000);
  EXPECT_EQ(scanIrq(), held);
}

// The board is one value: every field takes part in its equality, and a copy is the board.
TEST(Vrc6Board, TheBoardIsAValueWithItsUnitAndSound) {
  EXPECT_EQ(Vrc6{}, Vrc6{});
  EXPECT_EQ(Vrc6Pulse{}, Vrc6Pulse{});
  EXPECT_NE(Vrc6Pulse{.volume = 1}, Vrc6Pulse{});
  EXPECT_NE(Vrc6Pulse{.duty = 1}, Vrc6Pulse{});
  EXPECT_NE(Vrc6Pulse{.mode = true}, Vrc6Pulse{});
  EXPECT_NE(Vrc6Pulse{.period = 1}, Vrc6Pulse{});
  EXPECT_NE(Vrc6Pulse{.enabled = true}, Vrc6Pulse{});
  EXPECT_NE(Vrc6Pulse{.timer = 1}, Vrc6Pulse{});
  EXPECT_NE(Vrc6Pulse{.step = 0}, Vrc6Pulse{});
  EXPECT_NE(Vrc6{.prgBank16 = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.prgBank8 = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.chrMode = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.mirroringMode = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.romNametables = true}, Vrc6{});
  EXPECT_NE(Vrc6{.a10FromMode = true}, Vrc6{});
  EXPECT_NE(Vrc6{.prgRamEnabled = true}, Vrc6{});
  EXPECT_NE((Vrc6{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), Vrc6{});
  EXPECT_NE((Vrc6{.pulse = {{Vrc6Pulse{.volume = 1}, Vrc6Pulse{}}}}), Vrc6{});
  EXPECT_NE((Vrc6{.pulse = {{Vrc6Pulse{}, Vrc6Pulse{.step = 0}}}}), Vrc6{});
  EXPECT_NE(Vrc6{.sawRate = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.sawPeriod = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.sawEnabled = true}, Vrc6{});
  EXPECT_NE(Vrc6{.sawTimer = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.sawStep = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.sawAccumulator = 1}, Vrc6{});
  EXPECT_NE(Vrc6{.halt = true}, Vrc6{});
  EXPECT_NE(Vrc6{.frequency16x = true}, Vrc6{});
  EXPECT_NE(Vrc6{.frequency256x = true}, Vrc6{});
  EXPECT_NE(Vrc6{.irq = {.counter = 1}}, Vrc6{});
  EXPECT_TRUE(irqAsserted(Vrc6{.irq = {.pending = true}}));
  Rig rig = akumajou();
  rig.write(0x8000, 5);
  rig.write(0x9002, 0x80);
  rig.write(0xF001, 6);
  cycles(rig, 10);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(std::get<Vrc6>(copy).irq.counter, 10);
  EXPECT_EQ(std::get<Vrc6>(copy).pulse[0].step, 4);
}

// ---- Vrc6Sound ----

// "VRC6 audio", Registers: the map and every register's bits; "VRC6", Registers: the mirrors.
// $A003 names no register.
TEST(Vrc6Sound, PowerOnAndTheRegistersLoadOnBothVariants) {
  EXPECT_EQ(audioLevel(Vrc6{}), 0);
  Rig rig = akumajou();
  const auto pulse = [&rig](std::size_t n) { return vrc6Of(rig).pulse[n]; };
  rig.write(0x9000, 0xFF);
  EXPECT_EQ(pulse(0).volume, 15);
  EXPECT_EQ(pulse(0).duty, 7);
  EXPECT_TRUE(pulse(0).mode);
  rig.write(0x9000, 0x73);
  EXPECT_EQ(pulse(0).volume, 3);
  EXPECT_EQ(pulse(0).duty, 7);
  EXPECT_FALSE(pulse(0).mode);
  rig.write(0x9001, 0xAB);
  EXPECT_EQ(pulse(0).period, 0x0AB);
  rig.write(0x9002, 0x0C);
  EXPECT_EQ(pulse(0).period, 0xCAB);
  EXPECT_FALSE(pulse(0).enabled);
  rig.write(0x9002, 0x8F);
  EXPECT_EQ(pulse(0).period, 0xFAB);
  EXPECT_TRUE(pulse(0).enabled);
  rig.write(0x9002, 0x7F);
  EXPECT_FALSE(pulse(0).enabled);
  EXPECT_EQ(pulse(0).step, 15);
  EXPECT_EQ(pulse(0).period, 0xFAB);
  EXPECT_EQ(pulse(1), Vrc6Pulse{});
  rig.write(0xA000, 0x9A);
  EXPECT_EQ(pulse(1).volume, 0xA);
  EXPECT_EQ(pulse(1).duty, 1);
  EXPECT_TRUE(pulse(1).mode);
  rig.write(0xA001, 0x34);
  rig.write(0xA002, 0x85);
  EXPECT_EQ(pulse(1).period, 0x534);
  EXPECT_TRUE(pulse(1).enabled);
  Rig before = rig;
  (void)before.read(0x0000);
  EXPECT_TRUE(rig.write(0xA003, 0xFF));
  EXPECT_EQ(vrc6Of(rig), vrc6Of(before));
  rig.write(0xB000, 0xFF);
  EXPECT_EQ(vrc6Of(rig).sawRate, 0x3F);
  rig.write(0xB001, 0xCD);
  rig.write(0xB002, 0x8E);
  EXPECT_EQ(vrc6Of(rig).sawPeriod, 0xECD);
  EXPECT_TRUE(vrc6Of(rig).sawEnabled);
  rig.write(0xB002, 0x0E);
  EXPECT_FALSE(vrc6Of(rig).sawEnabled);
  EXPECT_EQ(vrc6Of(rig).sawStep, 0);
  EXPECT_EQ(vrc6Of(rig).sawAccumulator, 0);
  rig.write(0x9003, 0xFF);
  EXPECT_TRUE(vrc6Of(rig).halt);
  EXPECT_TRUE(vrc6Of(rig).frequency16x);
  EXPECT_TRUE(vrc6Of(rig).frequency256x);
  rig.write(0x9003, 0);
  EXPECT_FALSE(vrc6Of(rig).halt);
  EXPECT_FALSE(vrc6Of(rig).frequency16x);
  EXPECT_FALSE(vrc6Of(rig).frequency256x);
  rig.write(0x9FFC, 0x7F);
  EXPECT_EQ(pulse(0).volume, 15);
  rig.write(0xA7F5, 1);
  EXPECT_EQ(pulse(1).period, 0x501);

  Rig other = madara();
  other.write(0x9001, 0x8F);
  EXPECT_TRUE(vrc6Of(other).pulse[0].enabled);
  EXPECT_EQ(vrc6Of(other).pulse[0].period, 0xF00);
  other.write(0x9002, 0xAB);
  EXPECT_EQ(vrc6Of(other).pulse[0].period, 0xFAB);
  other.write(0xA002, 0x34);
  EXPECT_EQ(vrc6Of(other).pulse[1].period, 0x034);
  other.write(0xB001, 0x81);
  EXPECT_TRUE(vrc6Of(other).sawEnabled);
  EXPECT_EQ(vrc6Of(other).sawPeriod, 0x100);
  other.write(0xB002, 0xCD);
  EXPECT_EQ(vrc6Of(other).sawPeriod, 0x1CD);
  Rig otherBefore = other;
  (void)otherBefore.read(0x0000);
  EXPECT_TRUE(other.write(0xA003, 1));
  EXPECT_EQ(vrc6Of(other), vrc6Of(otherBefore));
}

// "VRC6 audio", Pulse Channels: "Every cycle the divider counts down until it reaches zero, at
// which point the divider resets and the duty cycle generator is clocked", f = CPU / (16 × (t +
// 1)); Freq Low, Freq High. The tick of a presentation runs before its access.
TEST(Vrc6Sound, APulseStepsSixteenStepsOfPeriodPlusOneCycles) {
  Rig rig = akumajou();
  const auto pulse = [&rig] { return vrc6Of(rig).pulse[0]; };
  rig.write(0x9000, 0x7F);  // P1: duty 7, volume 15
  rig.write(0x9001, 3);     // P2
  rig.write(0x9002, 0x80);  // P3
  EXPECT_EQ(pulse().step, 15);
  EXPECT_EQ(pulse().timer, 3);
  EXPECT_EQ(level(rig), 0);
  cycles(rig, 31);  // P34
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(pulse().step, 8);
  EXPECT_EQ(level(rig), 0);
  cycles(rig, 1);  // P35
  EXPECT_EQ(pulse().step, 7);
  EXPECT_EQ(pulse().timer, 3);
  EXPECT_EQ(level(rig), kFullPulse);
  cycles(rig, 31);  // P66
  EXPECT_EQ(pulse().step, 0);
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(level(rig), kFullPulse);
  cycles(rig, 1);  // P67
  EXPECT_EQ(pulse().step, 15);
  EXPECT_EQ(pulse().timer, 3);
  EXPECT_EQ(level(rig), 0);
  cycles(rig, 32);  // P99
  EXPECT_EQ(pulse().step, 7);
  EXPECT_EQ(pulse().timer, 3);
  EXPECT_EQ(level(rig), kFullPulse);
  rig.write(0x9001, 1);  // P100
  EXPECT_EQ(pulse().timer, 2);
  EXPECT_EQ(pulse().period, 1);
  cycles(rig, 3);  // P103
  EXPECT_EQ(pulse().step, 6);
  EXPECT_EQ(pulse().timer, 1);
  cycles(rig, 2);  // P105
  EXPECT_EQ(pulse().step, 5);
  EXPECT_EQ(pulse().timer, 1);
  rig.write(0x9000, 0xFF);
  EXPECT_EQ(level(rig), kFullPulse);
  EXPECT_EQ(pulse().step, 5);
}

// "VRC6 audio", Pulse Control "MDDD VVVV"; Pulse Channels and its duty table, 1/16 at D = 0 to
// 8/16 at D = 7 and 16/16 under the mode bit.
TEST(Vrc6Sound, TheDutyAndTheModeBitShapeThePulse) {
  for (std::uint8_t duty = 0; duty < 8; ++duty) {
    Rig rig = akumajou();
    rig.write(0x9000, static_cast<std::uint8_t>(duty << 4 | 0x0F));
    rig.write(0x9002, 0x80);
    int sounding = 0;
    for (int i = 0; i < 16; ++i) {
      cycles(rig, 1);
      if (level(rig) == kFullPulse) {
        ++sounding;
      } else {
        EXPECT_EQ(level(rig), 0);
      }
    }
    EXPECT_EQ(sounding, duty + 1) << "duty " << int{duty};
    EXPECT_EQ(vrc6Of(rig).pulse[0].step, 15);
  }

  Rig rig = akumajou();
  rig.write(0x9000, 0x8F);
  rig.write(0x9002, 0x80);
  EXPECT_EQ(level(rig), kFullPulse);
  for (int i = 0; i < 16; ++i) {
    cycles(rig, 1);
    EXPECT_EQ(level(rig), kFullPulse);
  }
  rig.write(0x9000, 0x87);
  EXPECT_EQ(level(rig), -2282);
  rig.write(0x9000, 0x80);
  EXPECT_EQ(level(rig), 0);
  rig.write(0x9000, 0xFF);
  EXPECT_EQ(level(rig), kFullPulse);

  Rig both = akumajou();
  both.write(0xA000, 0x8F);
  both.write(0xA002, 0x80);
  EXPECT_EQ(level(both), kFullPulse);
  both.write(0x9000, 0x8F);
  both.write(0x9002, 0x80);
  EXPECT_EQ(level(both), -9780);
}

// "VRC6 audio", Pulse Channels: "the duty cycle is immediately reset and halted; it will resume
// from the beginning when E is once again set"; Sawtooth Channel: "the accumulator is forced to
// zero until E is again set", "Clearing E does not reset the frequency divider, however, so the
// first step of the reset saw may appear shortened".
TEST(Vrc6Sound, ClearingTheEnableResetsThePhaseAndLeavesTheDivider) {
  Rig rig = akumajou();
  const auto pulse = [&rig] { return vrc6Of(rig).pulse[0]; };
  const auto chip = [&rig] { return vrc6Of(rig); };
  rig.write(0x9000, 0x7F);  // P1
  rig.write(0x9001, 3);     // P2
  rig.write(0x9002, 0x80);  // P3
  cycles(rig, 32);          // P35
  EXPECT_EQ(pulse().step, 7);
  EXPECT_EQ(pulse().timer, 3);
  EXPECT_EQ(level(rig), kFullPulse);
  rig.write(0x9002, 0);  // P36
  EXPECT_EQ(pulse().timer, 2);
  EXPECT_FALSE(pulse().enabled);
  EXPECT_EQ(pulse().step, 15);
  EXPECT_EQ(level(rig), 0);
  rig.write(0x9002, 0x80);  // P37
  EXPECT_EQ(pulse().timer, 1);
  EXPECT_TRUE(pulse().enabled);
  EXPECT_EQ(pulse().step, 15);
  EXPECT_EQ(level(rig), 0);
  cycles(rig, 1);  // P38
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(pulse().step, 15);
  cycles(rig, 1);  // P39
  EXPECT_EQ(pulse().timer, 3);
  EXPECT_EQ(pulse().step, 14);

  rig.write(0xB000, 8);     // P40
  rig.write(0xB001, 1);     // P41
  rig.write(0xB002, 0x80);  // P42
  EXPECT_EQ(chip().sawTimer, 1);
  EXPECT_EQ(chip().sawStep, 0);
  EXPECT_EQ(chip().sawAccumulator, 0);
  cycles(rig, 4);  // P46
  EXPECT_EQ(chip().sawStep, 2);
  EXPECT_EQ(chip().sawAccumulator, 8);
  EXPECT_EQ(pulse().step, 13);
  EXPECT_EQ(level(rig), -326);
  cycles(rig, 4);  // P50
  EXPECT_EQ(chip().sawStep, 4);
  EXPECT_EQ(chip().sawAccumulator, 0x10);
  EXPECT_EQ(chip().sawTimer, 1);
  EXPECT_EQ(level(rig), -652);
  rig.write(0xB002, 0);  // P51
  EXPECT_EQ(chip().sawTimer, 0);
  EXPECT_FALSE(chip().sawEnabled);
  EXPECT_EQ(chip().sawStep, 0);
  EXPECT_EQ(chip().sawAccumulator, 0);
  EXPECT_EQ(level(rig), 0);
  rig.write(0xB002, 0x80);  // P52
  EXPECT_EQ(chip().sawTimer, 1);
  EXPECT_TRUE(chip().sawEnabled);
  EXPECT_EQ(chip().sawStep, 0);
  cycles(rig, 1);  // P53
  EXPECT_EQ(chip().sawTimer, 0);
  EXPECT_EQ(chip().sawStep, 0);
  cycles(rig, 1);  // P54
  EXPECT_EQ(chip().sawTimer, 1);
  EXPECT_EQ(chip().sawStep, 1);
  cycles(rig, 2);  // P56
  EXPECT_EQ(chip().sawStep, 2);
  EXPECT_EQ(chip().sawAccumulator, 8);
  EXPECT_EQ(pulse().step, 10);
  EXPECT_EQ(level(rig), -326);

  Rig early = akumajou();
  const auto earlyChip = [&early] { return vrc6Of(early); };
  early.write(0x9000, 0x7F);  // P1
  early.write(0x9001, 3);     // P2
  early.write(0x9002, 0x80);  // P3
  cycles(early, 32);          // P35
  early.write(0xB000, 8);     // P36
  early.write(0xB001, 1);     // P37
  early.write(0xB002, 0x80);  // P38
  cycles(early, 8);           // P46
  EXPECT_EQ(earlyChip().sawStep, 4);
  EXPECT_EQ(earlyChip().sawTimer, 1);
  EXPECT_EQ(earlyChip().sawAccumulator, 0x10);
  early.write(0xB002, 0);  // P47
  EXPECT_EQ(earlyChip().sawTimer, 0);
  EXPECT_EQ(earlyChip().sawStep, 0);
  EXPECT_EQ(earlyChip().sawAccumulator, 0);
  early.write(0xB002, 0x80);  // P48
  EXPECT_EQ(earlyChip().sawTimer, 1);
  EXPECT_EQ(earlyChip().sawStep, 0);
  cycles(early, 1);  // P49
  EXPECT_EQ(earlyChip().sawTimer, 0);
  cycles(early, 1);  // P50
  EXPECT_EQ(earlyChip().sawTimer, 1);
  EXPECT_EQ(earlyChip().sawStep, 1);
  cycles(early, 2);  // P52
  EXPECT_EQ(earlyChip().sawStep, 2);
  EXPECT_EQ(earlyChip().sawAccumulator, 8);
}

// "VRC6 audio", Frequency Control ".... .ABH": "halts all oscillators, stopping them in their
// current state", "16x frequency", "256x frequency", "The halt flag overrides the other flags",
// "The 256x flag overrides the 16x flag"; Pulse Channels; Sawtooth Channel. A shift applies when
// a divider reloads.
TEST(Vrc6Sound, TheFrequencyControlHaltsAndShiftsTheThreeDividers) {
  Rig rig = akumajou();
  const auto pulse = [&rig] { return vrc6Of(rig).pulse[0]; };
  rig.write(0x9000, 0x8F);  // P1: the mode bit, so the level shows the enable alone
  rig.write(0x9001, 0xFF);  // P2
  rig.write(0x9002, 0x80);  // P3
  EXPECT_EQ(pulse().timer, 255);
  EXPECT_EQ(pulse().step, 15);
  EXPECT_EQ(level(rig), kFullPulse);
  cycles(rig, 255);  // P258
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(pulse().step, 15);
  cycles(rig, 1);  // P259
  EXPECT_EQ(pulse().timer, 255);
  EXPECT_EQ(pulse().step, 14);
  rig.write(0x9003, 2);  // P260
  EXPECT_EQ(pulse().timer, 254);
  EXPECT_TRUE(vrc6Of(rig).frequency16x);
  cycles(rig, 254);  // P514
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(pulse().step, 14);
  cycles(rig, 1);  // P515
  EXPECT_EQ(pulse().timer, 15);
  EXPECT_EQ(pulse().step, 13);
  cycles(rig, 16);  // P531
  EXPECT_EQ(pulse().timer, 15);
  EXPECT_EQ(pulse().step, 12);
  rig.write(0x9003, 4);  // P532
  EXPECT_EQ(pulse().timer, 14);
  EXPECT_TRUE(vrc6Of(rig).frequency256x);
  EXPECT_FALSE(vrc6Of(rig).frequency16x);
  cycles(rig, 14);  // P546
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(pulse().step, 12);
  cycles(rig, 1);  // P547
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(pulse().step, 11);
  cycles(rig, 1);  // P548
  EXPECT_EQ(pulse().step, 10);
  rig.write(0x9003, 6);  // P549
  EXPECT_EQ(pulse().step, 9);
  EXPECT_TRUE(vrc6Of(rig).frequency16x);
  EXPECT_TRUE(vrc6Of(rig).frequency256x);
  cycles(rig, 1);  // P550
  EXPECT_EQ(pulse().step, 8);
  cycles(rig, 1);  // P551
  EXPECT_EQ(pulse().step, 7);
  rig.write(0x9003, 7);  // P552
  EXPECT_EQ(pulse().step, 6);
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_TRUE(vrc6Of(rig).halt);
  cycles(rig, 10);  // P562
  EXPECT_EQ(pulse().step, 6);
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(level(rig), kFullPulse);
  rig.write(0x9003, 1);  // P563
  EXPECT_EQ(pulse().step, 6);
  EXPECT_TRUE(vrc6Of(rig).halt);
  EXPECT_FALSE(vrc6Of(rig).frequency16x);
  EXPECT_FALSE(vrc6Of(rig).frequency256x);
  cycles(rig, 5);  // P568
  EXPECT_EQ(pulse().step, 6);
  rig.write(0x9003, 0);  // P569
  EXPECT_EQ(pulse().step, 6);
  EXPECT_FALSE(vrc6Of(rig).halt);
  cycles(rig, 1);  // P570
  EXPECT_EQ(pulse().timer, 255);
  EXPECT_EQ(pulse().step, 5);

  Rig saw = akumajou();
  const auto chip = [&saw] { return vrc6Of(saw); };
  saw.write(0xB000, 8);     // P1
  saw.write(0xB001, 0);     // P2
  saw.write(0xB002, 0x80);  // P3
  cycles(saw, 4);           // P7
  EXPECT_EQ(chip().sawStep, 4);
  EXPECT_EQ(chip().sawAccumulator, 0x10);
  EXPECT_EQ(level(saw), -652);
  saw.write(0x9003, 1);  // P8
  EXPECT_EQ(chip().sawStep, 5);
  EXPECT_EQ(chip().sawAccumulator, 0x10);
  EXPECT_TRUE(chip().halt);
  cycles(saw, 10);  // P18
  EXPECT_EQ(chip().sawStep, 5);
  EXPECT_EQ(chip().sawAccumulator, 0x10);
  EXPECT_EQ(level(saw), -652);
  saw.write(0x9003, 0);  // P19
  EXPECT_EQ(chip().sawStep, 5);
  cycles(saw, 1);  // P20
  EXPECT_EQ(chip().sawStep, 6);
  EXPECT_EQ(chip().sawAccumulator, 0x18);
  EXPECT_EQ(level(saw), -978);
}

// "VRC6 audio", Saw Accum Rate "..AA AAAA"; Sawtooth Channel and its table for A = $08: the
// accumulator "only reacts on every 2 clocks", "on the 7th clock … the internal accumulator is
// reset to zero", f = CPU / (14 × (t + 1)), and "If A is more than 42 (floor(255 / 6)), the
// accumulator will wrap".
TEST(Vrc6Sound, TheSawAccumulatesOnEverySecondClockAndClearsOnTheFourteenthStep) {
  struct Row {
    std::uint8_t step;
    std::uint8_t accumulator;
    std::int16_t level;
  };
  Rig rig = akumajou();
  rig.write(0xB000, 8);     // P1
  rig.write(0xB001, 0);     // P2
  rig.write(0xB002, 0x80);  // P3
  EXPECT_EQ(vrc6Of(rig).sawStep, 0);
  EXPECT_EQ(vrc6Of(rig).sawAccumulator, 0);
  EXPECT_EQ(level(rig), 0);
  const std::array<Row, 16> table{{
      {1, 0x00, 0},
      {2, 0x08, -326},
      {3, 0x08, -326},
      {4, 0x10, -652},
      {5, 0x10, -652},
      {6, 0x18, -978},
      {7, 0x18, -978},
      {8, 0x20, -1304},
      {9, 0x20, -1304},
      {10, 0x28, -1630},
      {11, 0x28, -1630},
      {12, 0x30, -1956},
      {13, 0x30, -1956},
      {0, 0x00, 0},
      {1, 0x00, 0},
      {2, 0x08, -326},
  }};
  for (std::size_t i = 0; i < table.size(); ++i) {
    cycles(rig, 1);  // P4 onward
    EXPECT_EQ(vrc6Of(rig).sawStep, table[i].step) << "P" << i + 4;
    EXPECT_EQ(vrc6Of(rig).sawAccumulator, table[i].accumulator) << "P" << i + 4;
    EXPECT_EQ(level(rig), table[i].level) << "P" << i + 4;
  }

  const auto run = [](std::uint8_t rate, const std::array<std::pair<int, std::int16_t>, 7>& rows) {
    Rig saw = akumajou();
    saw.write(0xB000, rate);  // P1
    saw.write(0xB001, 0);     // P2
    saw.write(0xB002, 0x80);  // P3
    for (const auto& [accumulator, expected] : rows) {
      cycles(saw, 2);
      EXPECT_EQ(vrc6Of(saw).sawAccumulator, accumulator) << "rate " << int{rate};
      EXPECT_EQ(level(saw), expected) << "rate " << int{rate};
    }
  };
  run(0x2A, {{{42, -1630}, {84, -3260}, {126, -4890}, {168, -6846}, {210, -8476},
              {252, -10106}, {0, 0}}});
  run(0x2B, {{{43, -1630}, {86, -3260}, {129, -5216}, {172, -6846}, {215, -8476},
              {2, 0}, {0, 0}}});
  rig.write(0xB000, 0xFF);
  EXPECT_EQ(vrc6Of(rig).sawRate, 63);
}

// "VRC6 audio", Pulse Channels, Sawtooth Channel, Output: "The final mix is a 6-bit DAC summing
// the two 4-bit pulse outputs and the high 5 bits of the saw accumulator", linear, the pulses at
// their top "roughly equivalent" to the 2A03's and inverted; "APU Mixer".
TEST(Vrc6Sound, TheLevelIsTheLinearDacOverTheThreeChannelsReversed) {
  Vrc6 chip{};
  EXPECT_EQ(audioLevel(chip), 0);
  chip.pulse[0] = Vrc6Pulse{.volume = 15, .mode = true, .enabled = true};
  EXPECT_EQ(audioLevel(chip), kFullPulse);
  for (std::uint8_t v = 0; v < 16; ++v) {
    chip.pulse[0] = Vrc6Pulse{.volume = v, .mode = true, .enabled = true};
    EXPECT_EQ(audioLevel(chip), -326 * v);
    chip.pulse[0] = Vrc6Pulse{.volume = v, .mode = true, .enabled = false};
    EXPECT_EQ(audioLevel(chip), 0);
    chip.pulse[0] = Vrc6Pulse{.volume = v, .duty = 7, .enabled = true, .step = 7};
    EXPECT_EQ(audioLevel(chip), -326 * v);
    chip.pulse[0] = Vrc6Pulse{.volume = v, .duty = 7, .enabled = true, .step = 8};
    EXPECT_EQ(audioLevel(chip), 0);
    chip.pulse[0] = Vrc6Pulse{.volume = v, .duty = 7, .enabled = true, .step = 0};
    EXPECT_EQ(audioLevel(chip), -326 * v);
    chip.pulse[0] = Vrc6Pulse{.volume = v, .duty = 0, .enabled = true, .step = 1};
    EXPECT_EQ(audioLevel(chip), 0);
  }
  chip.pulse[0] = Vrc6Pulse{.volume = 15, .mode = true, .enabled = true};
  chip.pulse[1] = Vrc6Pulse{.volume = 15, .mode = true, .enabled = true};
  EXPECT_EQ(audioLevel(chip), -9780);
  chip.sawEnabled = true;
  chip.sawAccumulator = 7;
  EXPECT_EQ(audioLevel(chip), -9780);
  chip.sawAccumulator = 8;
  EXPECT_EQ(audioLevel(chip), -10106);
  chip.sawAccumulator = 0xF8;
  EXPECT_EQ(audioLevel(chip), -19886);
  EXPECT_EQ(apuMix(ApuState{}, audioLevel(chip)), -11812);
  chip.sawEnabled = false;
  EXPECT_EQ(audioLevel(chip), -9780);
  EXPECT_EQ(apuMix(ApuState{}, kFullPulse), 3184);
}

// ---- Vrc6Machine ----

// "VRC6", the lead, IRQ control; "VRC IRQ", Operation, IRQ Control, IRQ Acknowledge; "CPU
// interrupts", Detailed interrupt behavior; "APU Frame Counter", bit 6. Cycle 1 is the reset
// sequence's first: the control write lands on 25, the counter passes $FF on 281, the jump
// spanning 280-282 polls before 282 and sees the line, the sequence is 283-289, INC 290-294 and
// the acknowledging store 295-298; the second trip at 537 is seen by the jump spanning 536-538.
TEST(Vrc6Machine, TheInterruptReachesTheCpuOnMapper26) {
  ASSERT_EQ(kIrqProgram.size(), 19u);
  ASSERT_EQ(kIrqHandler.size(), 6u);
  Nes m(NesConfig{.rom = irqImage()});
  const auto irq = [&m] { return vrc6Of(m.state().board).irq; };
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

// The VRC6's level on a Famicom passes through the console's one high-pass, from the cycle of the
// write that enables the pulse; on an NES the board is never asked ("VRC6 audio", Pulse Control,
// Freq High, Output; "APU Mixer", the Famicom's stage; "Cartridge connector", Comparison). A
// frame holds the output 16 periods before its instant (apuSample in apu.h), so the step on
// cycle 19, 0.48 periods into the first, rings ahead of its edge in frames 0 to 15, and
// frames 16 and 17 hold S(0.52) and S(1.52) of it; the 672 cycles make 18 frames.
TEST(Vrc6Machine, APulsesLevelEntersAFamicomsOutputAndNotAnNess) {
  ASSERT_EQ(kPulseStepProgram.size(), 13u);
  Nes m(famicom(pulseStepImage()));
  stepCycles(m, 18);
  const Vrc6Pulse before = vrc6Of(m.state().board).pulse[0];
  EXPECT_EQ(before.volume, 15);
  EXPECT_TRUE(before.mode);
  EXPECT_FALSE(before.enabled);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  EXPECT_EQ(m.state().apu.filter.highPass, 135459241984);
  stepCycles(m, 1);  // 19
  EXPECT_TRUE(vrc6Of(m.state().board).pulse[0].enabled);
  EXPECT_EQ(boardAudioLevel(m.state().board), kFullPulse);
  EXPECT_EQ(m.state().apu.filter.highPass, 135448586674);
  EXPECT_TRUE(m.takeFrames().empty());
  stepCycles(m, 653);  // through 672
  EXPECT_EQ(m.takeFrames(), (Frames{0, 0, 0, -1, 1, -1, 2, -3, 5, -7, 9, -14, 21, -36, 79, -369,
                                   -4617, -4897}));

  Nes nes(NesConfig{.rom = pulseStepImage()});
  stepCycles(nes, 672);
  EXPECT_EQ(boardAudioLevel(nes.state().board), kFullPulse);
  EXPECT_EQ(nes.takeFrames(), Frames(18, 0));
  EXPECT_EQ(nes.state().apu.filter, ApuFilter{});
}

// The frames depend on the cycles run and not on how the runs are cut or when they are drained;
// a snapshot carries the board with the rest, no reset line reaches it, and another board's
// state is refused ("Cartridge connector", the pin list).
TEST(Vrc6Machine, TwoFamicomsAgreeAndASnapshotCarriesTheBoardWithAnotherBoardsRefused) {
  Nes a(famicom(pulseStepImage()));
  Nes b(famicom(pulseStepImage()));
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

  Nes c(famicom(pulseStepImage()));
  c.restore(a.state());
  EXPECT_EQ(c.state(), a.state());
  const Vrc6Pulse& pulse = vrc6Of(c.state().board).pulse[0];
  EXPECT_TRUE(pulse.enabled);
  EXPECT_EQ(pulse.volume, 15);
  EXPECT_TRUE(pulse.mode);
  EXPECT_EQ(boardAudioLevel(c.state().board), kFullPulse);
  (void)c.run(kFrame);
  (void)a.run(kFrame);
  EXPECT_EQ(c.state(), a.state());
  EXPECT_EQ(c.takeFrames(), a.takeFrames());
  const Vrc6 kept = vrc6Of(a.state().board);
  a.reset();
  EXPECT_EQ(vrc6Of(a.state().board), kept);

  Nes e(NesConfig{.rom = irqImage()});
  (void)e.run(300 * 12);
  EXPECT_EQ(vrc6Of(e.state().board).irq.counter, 19);
  EXPECT_FALSE(vrc6Of(e.state().board).irq.pending);
  EXPECT_TRUE(vrc6Of(e.state().board).irq.enabled);
  EXPECT_EQ(e.state().ram[5], 1);
  Nes e2(NesConfig{.rom = irqImage()});
  e2.restore(e.state());
  EXPECT_EQ(vrc6Of(e2.state().board), vrc6Of(e.state().board));
  const Vrc6 running = vrc6Of(e.state().board);
  e.reset();
  EXPECT_EQ(vrc6Of(e.state().board), running);
  stepCycles(e, 7);
  EXPECT_EQ(vrc6Of(e.state().board).irq.counter, 26);

  Nes d(NesConfig{.rom = vrc4Image()});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(a, d.state()), refused);
  EXPECT_EQ(restoreRefusal(d, a.state()), refused);
}

}  // namespace
