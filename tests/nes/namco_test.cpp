#include "neasant/apu/apu.h"
#include "neasant/mappers/namco108.h"
#include "neasant/mappers/namco163.h"
#include "neasant/mappers/namco175.h"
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

// The Namco 163 and the Namco 108 on the pins and on the machine: the 163's twelve select
// registers over CHR and the console's nametable RAM, its three PRG selects, its 15-bit counter,
// its chip RAM through the two ports with the write protect they share and as the save's tail,
// its eight channels updated one at a time every fifteenth cycle out of that RAM, their
// waveform, phase and frequency, the halt and the level by the submapper's band, and the 108's
// two ports, bank sizes, solder-pad arrangement, four screens and unbanked board, the three
// boards that rewire the 108's CHR lines (NAMCOT-3446's 2 KB banks, mapper 88's PPU A12 as CHR
// A16, NAMCOT-3425's CIRAM A10 from a register's bit 5), and the Namco 175 and 340: their eight
// CHR selects and three PRG selects, the 175's RAM enable and solder pad, the 340's arrangement
// bits, and which chip a header builds. Each case names the NESdev wiki page and section it is
// read from: "INES Mapper 019", "Namco 163 audio", "INES Mapper 206", "INES Mapper 210", "INES
// Mapper 076", "INES Mapper 088", "INES Mapper 095", "MMC3", "NES 2.0 submappers", "Mirroring",
// "Cartridge connector", "iNES", "NES 2.0", "CPU interrupts" and "APU Frame Counter".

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
using neasant::Namco108;
using neasant::Namco163;
using neasant::Namco175;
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
using Frames = std::vector<std::int16_t>;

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
Header namcoHeader(std::uint8_t mapper, std::uint8_t prgUnits, std::uint8_t chrUnits,
                   bool vertical = false, bool battery = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = mapper,
                     .verticalMirroring = vertical,
                     .battery = battery});
}

// A NES 2.0 header naming `mapper` with the submapper, the RAM shifts and the battery named.
Header namcoNes2Header(std::uint16_t mapper, std::uint16_t prgUnits, std::uint16_t chrUnits,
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

NesConfig famicom(const Bytes& image) {
  return NesConfig{.rom = image, .console = Console::Famicom};
}

const Namco163& namco163Of(const Board& board) {
  return std::get<Namco163>(board);
}
const Namco108& namco108Of(const Board& board) {
  return std::get<Namco108>(board);
}
const Namco175& namco175Of(const Board& board) {
  return std::get<Namco175>(board);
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

const Namco163& namco163Of(const Rig& rig) {
  return namco163Of(rig.board);
}
const Namco108& namco108Of(const Rig& rig) {
  return namco108Of(rig.board);
}
const Namco175& namco175Of(const Rig& rig) {
  return namco175Of(rig.board);
}

// Byte `i` of the chip's 128 bytes, the tail of the rig's PRG RAM.
std::uint8_t chip(const Rig& rig, std::size_t i) {
  return rig.prgRam[rig.prgRam.size() - 128 + i];
}

// The output the 163 holds from the channel updated last.
std::int16_t sound(const Rig& rig) {
  return namco163Of(rig).soundOutput;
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

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A board built for `header` under `overrides` holds the board at power-on.
void expectNamco163Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Namco163>(board));
  EXPECT_EQ(std::get<Namco163>(board), Namco163{});
}
void expectNamco108Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Namco108>(board));
  EXPECT_EQ(std::get<Namco108>(board), Namco108{});
}
void expectNamco175Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Namco175>(board));
  EXPECT_EQ(std::get<Namco175>(board), Namco175{});
}

// The library's shapes the cases run on. Final Lap: 128 KB of PRG ROM as 16 marked 8 KB banks,
// 128 KB of CHR ROM as 128 banks, vertical, no battery, 8 320 bytes of PRG RAM. Megami Tensei
// II: 256 KB and 256 KB, horizontal, the battery bit. The chip's bytes alone: Final Lap's shape
// with no PRG RAM named beside them. 8 KB of CHR RAM. Famista '89: mapper 206, 128 KB of PRG ROM
// as 16 banks and 64 KB of CHR ROM as 64 banks, vertical; Family Mahjong the same horizontal.
Rig finalLap() {
  return Rig(markedImage(namcoHeader(19, 8, 16, true), 16, 128));
}
Rig megami() {
  return Rig(markedImage(namcoHeader(19, 16, 32, false, true), 32, 256));
}
Rig chipOnly() {
  return Rig(markedImage(namcoHeader(19, 8, 16, true), 16, 128), {.prgRamBytes = 0});
}
Rig ramChr() {
  return Rig(markedImage(namcoHeader(19, 8, 0, true), 16, 0));
}
Rig famista() {
  return Rig(markedImage(namcoHeader(206, 8, 8, true), 16, 64));
}
Rig mahjong() {
  return Rig(markedImage(namcoHeader(206, 8, 8), 16, 64));
}
Rig fourScreens() {
  return Rig(markedImage(
      inesHeader({.prgUnits = 8, .chrUnits = 8, .mapper = 206, .alternativeNametables = true}),
      16, 64));
}
Rig unbanked() {
  return Rig(markedImage(namcoHeader(206, 2, 4), 4, 32), {.submapper = 1});
}
Rig babel() {
  return Rig(markedImage(namcoHeader(206, 2, 4), 4, 32));
}

// The rewired 108 boards and mapper 210. Megami Tensei: mapper 76, 128 KB and 128 KB, vertical.
// Quinty: mapper 88, 128 KB and 128 KB. Dragon Buster II: mapper 88 with 64 KB of CHR. Devil
// Man: mapper 88 with the four-screen bit. Dragon Buster: mapper 95, 32 KB of CHR. Famista '91:
// a 340 by the tell. Dream Master: a 340, the header horizontal. Family Circuit '91: a 175 by
// the battery bit, 512 KB as 64 banks, the inferred 8 KB, or 2 KB named. A 175 and a 340 by NES
// 2.0 submapper, no RAM, the header horizontal.
Rig megamiTensei() {
  return Rig(markedImage(namcoHeader(76, 8, 16, true), 16, 128));
}
Rig quinty() {
  return Rig(markedImage(namcoHeader(88, 8, 16, true), 16, 128));
}
Rig dragonBusterTwo() {
  return Rig(markedImage(namcoHeader(88, 8, 8, true), 16, 64));
}
Rig devilMan() {
  return Rig(markedImage(inesHeader({.prgUnits = 8,
                                     .chrUnits = 16,
                                     .mapper = 88,
                                     .verticalMirroring = true,
                                     .alternativeNametables = true}),
                         16, 128));
}
Rig dragonBuster() {
  return Rig(markedImage(namcoHeader(95, 8, 4, true), 16, 32));
}
Rig famista91() {
  return Rig(markedImage(namcoHeader(210, 8, 16, true), 16, 128));
}
Rig dreamMaster() {
  return Rig(markedImage(namcoHeader(210, 16, 32), 32, 256));
}
Rig familyCircuit() {
  return Rig(markedImage(namcoHeader(210, 32, 16, true, true), 64, 128));
}
Rig familyCircuitRam() {
  return Rig(markedImage(namcoHeader(210, 32, 16, true, true), 64, 128), {.prgRamBytes = 2048});
}
Rig n175() {
  return Rig(markedImage(namcoNes2Header(210, 8, 16, 1), 16, 128));
}
Rig n340() {
  return Rig(markedImage(namcoNes2Header(210, 8, 16, 2), 16, 128));
}

// Twelve presentations, P1 to P12, placing a square on channel 7, the page's channel 8: bytes 0
// and 1 of the chip RAM the samples 15, 3, 8 and 0; then $78 to $7F a frequency of $1000, a
// length of 4, a wave address of 0 and volume 15 with one channel enabled. The address stands at
// $7F after it.
void squareOnChannelEight(Rig& rig) {
  rig.write(0xF800, 0x80);
  rig.write(0x4800, 0x3F);
  rig.write(0x4800, 0x08);
  rig.write(0xF800, 0xF8);
  for (const std::uint8_t byte :
       std::array<std::uint8_t, 8>{0x00, 0x00, 0x10, 0x00, 0xFC, 0x00, 0x00, 0x0F}) {
    rig.write(0x4800, byte);
  }
}

// A save observer keeping the count of its calls and the last span's bytes.
struct Keeper final : SaveObserver {
  int reports = 0;
  Bytes last;
  void changed(std::span<const std::uint8_t> save) override {
    ++reports;
    last.assign(save.begin(), save.end());
  }
};

// The interrupt program: the frame interrupt inhibited; $FF to $5000; $FE to $5800, the counter
// $7EFF and enabled; CLI; a jump to itself at $E010. Its handler: INC $05; a store of A, still
// $FE, to $5800, the acknowledge putting the high bits and the enable back; RTI.
const Bytes kIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0xFF, 0x8D, 0x00, 0x50,
                        0xA9, 0xFE, 0x8D, 0x00, 0x58, 0x58, 0x4C, 0x10, 0xE0};
const Bytes kIrqHandler{0xE6, 0x05, 0x8D, 0x00, 0x58, 0x40};

// The save program: $80 to $F800, the increment from address 0; $5A then $A5 through the data
// port; a jump to itself at $E00F.
const Bytes kSaveProgram{0xA9, 0x80, 0x8D, 0x00, 0xF8, 0xA9, 0x5A, 0x8D, 0x00,
                         0x48, 0xA9, 0xA5, 0x8D, 0x00, 0x48, 0x4C, 0x0F, 0xE0};

// A jump to itself at $E000.
const Bytes kIdleProgram{0x4C, 0x00, 0xE0};

// The square program: the address port then the data port four times over, byte $00 ← $FF,
// $7C ← $FC, $7A ← $10, $7F ← $0F; a jump to itself at $E028.
const Bytes kSquareProgram{0xA9, 0x00, 0x8D, 0x00, 0xF8, 0xA9, 0xFF, 0x8D, 0x00, 0x48, 0xA9,
                           0x7C, 0x8D, 0x00, 0xF8, 0xA9, 0xFC, 0x8D, 0x00, 0x48, 0xA9, 0x7A,
                           0x8D, 0x00, 0xF8, 0xA9, 0x10, 0x8D, 0x00, 0x48, 0xA9, 0x7F, 0x8D,
                           0x00, 0xF8, 0xA9, 0x0F, 0x8D, 0x00, 0x48, 0x4C, 0x28, 0xE0};

// The RAM program: $01 to $C000, the 175's enable; $5A to $6000; a jump to itself at $E00A.
const Bytes kRamProgram{0xA9, 0x01, 0x8D, 0x00, 0xC0, 0xA9, 0x5A,
                        0x8D, 0x00, 0x60, 0x4C, 0x0A, 0xE0};

Bytes irqImage() {
  return programImage(namcoHeader(19, 8, 16, true), 16, kIrqProgram, kIrqHandler);
}
Bytes saveImage(bool battery) {
  return programImage(namcoHeader(19, 8, 16, true, battery), 16, kSaveProgram);
}
Bytes idle108Image() {
  return programImage(namcoHeader(206, 8, 8, true), 16, kIdleProgram);
}
Bytes vrc7Image() {
  return programImage(namcoHeader(85, 8, 16), 16, kIdleProgram);
}
Bytes squareImage(bool battery = false) {
  return programImage(namcoHeader(19, 8, 16, true, battery), 16, kSquareProgram);
}
Bytes ramImage(bool battery) {
  return programImage(namcoHeader(210, 32, 16, true, battery), 64, kRamProgram);
}
Bytes idle210Image() {
  return programImage(namcoHeader(210, 8, 16, true), 16, kIdleProgram);
}

// ---- Namco163Board ----

// "INES Mapper 019", the infobox, the lead, Banks, CHR Memory Configurations; "NES 2.0
// submappers", 019; "iNES", Flags 6 and byte 8; "NES 2.0", byte 8.
TEST(Namco163Board, BoardForRefusals) {
  const std::string prg =
      "Namco 163 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(namcoHeader(19, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(namcoHeader(19, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(namcoHeader(19, 64, 16)), prg + "1048576 bytes");
  const std::string chr =
      "Namco 163 carries 8 to 256 KB of CHR, ROM or RAM and not both, in 1 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(namcoHeader(19, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 1), {.chrRamBytes = 8192}),
            chr + "8192 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 0), {.chrRamBytes = 4096}),
            chr + "0 bytes of CHR ROM and 4096 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 0), {.chrRamBytes = 0}),
            chr + "0 bytes of CHR ROM and 0 of CHR RAM");
  const std::string ram =
      "Namco 163 carries 128 bytes of RAM inside the chip and 8 KB of PRG RAM or none beside it, "
      "128 or 8320 bytes in all; the cartridge carries ";
  EXPECT_EQ(refusal(namcoHeader(19, 8, 16), {.prgRamBytes = 2048}), ram + "2176 bytes");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 16), {.prgRamBytes = 16384}), ram + "16512 bytes");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 19, .prgRamUnits = 2})),
            ram + "16512 bytes");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "Namco 163 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 16, .mapper = 19, .alternativeNametables = true})),
            "Namco 163 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(refusal(namcoNes2Header(19, 8, 16, 6)), "submapper 6 is not one of mapper 19's");
  EXPECT_EQ(refusal(namcoHeader(19, 8, 16), {.submapper = 15}),
            "submapper 15 is not one of mapper 19's");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("13 (CPROM), 16 (Bandai FCG), 18 (SS88006), 19 (Namco 163), 21 (VRC4)"),
            std::string::npos)
      << unbuilt;
  EXPECT_NE(unbuilt.find("119 (TQROM), 140 (JF-11, JF-14), "
                         "152 (Arkanoid II, Gegege no Kitarou 2), 159 (LZ93D50, X24C01), "
                         "184 (Sunsoft-1), 206 (Namco 108)"),
            std::string::npos)
      << unbuilt;
}

// "INES Mapper 019", the lead and its three NES 2.0 shapes; "iNES", bytes 4, 5, 6 and 8; "NES
// 2.0", bytes 8, 10 and 11.
TEST(Namco163Board, BoardForAcceptsEveryShapeWithTheChipRamCarried) {
  expectNamco163Accepted(namcoHeader(19, 8, 16, true));
  expectNamco163Accepted(namcoHeader(19, 16, 32, false, true));
  expectNamco163Accepted(namcoHeader(19, 8, 32));
  expectNamco163Accepted(namcoHeader(19, 32, 16, true, true));
  expectNamco163Accepted(namcoHeader(19, 1, 1));
  expectNamco163Accepted(namcoHeader(19, 8, 0));
  expectNamco163Accepted(namcoHeader(19, 8, 0), {.chrRamBytes = 262144});
  expectNamco163Accepted(namcoHeader(19, 8, 16), {.prgRamBytes = 0});
  expectNamco163Accepted(namcoHeader(19, 8, 16), {.prgRamBytes = 8192});
  expectNamco163Accepted(namcoHeader(19, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectNamco163Accepted(namcoHeader(19, 8, 16), {.mirroring = Mirroring::Vertical});
  for (std::uint8_t s = 1; s <= 5; ++s) {
    expectNamco163Accepted(namcoHeader(19, 8, 16), {.submapper = s});
  }
  expectNamco163Accepted(namcoNes2Header(19, 8, 16, 3));
  expectNamco163Accepted(namcoNes2Header(19, 8, 16, 2, 0, 0, true));
  expectNamco163Accepted(namcoNes2Header(19, 16, 32, 3, 0, 7, true));

  const Cartridge finalLap = cartridgeOf(namcoHeader(19, 8, 16, true));
  EXPECT_EQ(finalLap.mapper, 19);
  EXPECT_EQ(finalLap.submapper, 0);
  EXPECT_EQ(finalLap.prgRom.size(), 131072u);
  EXPECT_EQ(finalLap.chrRom.size(), 131072u);
  EXPECT_EQ(finalLap.chrRamBytes, 0u);
  EXPECT_EQ(finalLap.prgRamBytes, 8320u);
  EXPECT_FALSE(finalLap.battery);
  EXPECT_EQ(finalLap.mirroring, Mirroring::Vertical);
  const Cartridge megamiTwo = cartridgeOf(namcoHeader(19, 16, 32, false, true));
  EXPECT_EQ(megamiTwo.prgRom.size(), 262144u);
  EXPECT_EQ(megamiTwo.chrRom.size(), 262144u);
  EXPECT_EQ(megamiTwo.chrRamBytes, 0u);
  EXPECT_EQ(megamiTwo.prgRamBytes, 8320u);
  EXPECT_TRUE(megamiTwo.battery);
  EXPECT_EQ(megamiTwo.mirroring, Mirroring::Horizontal);
  EXPECT_EQ(cartridgeOf(namcoHeader(19, 8, 16), {.prgRamBytes = 0}).prgRamBytes, 128u);
  EXPECT_EQ(cartridgeOf(namcoHeader(19, 8, 16), {.prgRamBytes = 8192}).prgRamBytes, 8320u);
  const Cartridge chipSave = cartridgeOf(namcoNes2Header(19, 8, 16, 2, 0, 0, true));
  EXPECT_EQ(chipSave.prgRamBytes, 128u);
  EXPECT_TRUE(chipSave.battery);
  EXPECT_EQ(chipSave.submapper, 2);
  const Cartridge nvram = cartridgeOf(namcoNes2Header(19, 16, 32, 3, 0, 7, true));
  EXPECT_EQ(nvram.prgRamBytes, 8320u);
  EXPECT_EQ(nvram.submapper, 3);
  EXPECT_EQ(cartridgeOf(namcoHeader(0, 2, 1), {.mapper = 19}).prgRamBytes, 8320u);
  EXPECT_EQ(cartridgeOf(namcoHeader(0, 2, 1)).prgRamBytes, 8192u);
}

// "INES Mapper 019", Banks, Registers, Write Protect; every register 0 at power-on, a value
// the page does not state.
TEST(Namco163Board, PowerOnMapsBankZeroEverywhereWithTheRamReadOnly) {
  const Namco163 zero{};
  for (const std::uint8_t bank : zero.chrBanks) EXPECT_EQ(bank, 0);
  for (const std::uint8_t bank : zero.prgBanks) EXPECT_EQ(bank, 0);
  EXPECT_FALSE(zero.soundHalted);
  EXPECT_FALSE(zero.pin22Output);
  EXPECT_FALSE(zero.irqEnabled);
  EXPECT_FALSE(zero.irq);
  EXPECT_FALSE(zero.chipRamIncrement);
  EXPECT_FALSE(zero.highValuesChr[0]);
  EXPECT_FALSE(zero.highValuesChr[1]);
  EXPECT_EQ(zero.pin44, 0);
  EXPECT_EQ(zero.irqCounter, 0);
  EXPECT_EQ(zero.chipRamAddress, 0);
  EXPECT_EQ(zero.soundCycle, 0);
  EXPECT_EQ(zero.soundChannel, 0);
  EXPECT_EQ(zero.soundOutput, 0);

  Rig rig = finalLap();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0}));
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0);
  EXPECT_EQ(rig.read(0x5000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x5800), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x47FF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x3FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x1C00), 0);
  EXPECT_FALSE(rig.ppuRead(0x0000).second.ciramEnable);
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
    EXPECT_FALSE(pins.ciramEnable);
  }
  {
    const auto [answered, pins] = rig.ppuRead(0x23FF);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0xFF);
  }
  {
    const auto [answered, pins] = rig.ppuRead(0x3000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
    EXPECT_FALSE(pins.ciramEnable);
  }
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Other);
  EXPECT_FALSE(irqAsserted(namco163Of(rig)));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(namco163Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig big = megami();
  EXPECT_EQ(big.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_EQ(big.read(0xFFF0), (CpuAnswer{true, 0xE0}));
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(big.chr(0x0000), 0);
}

// "INES Mapper 019", Banks, Registers, PRG Select 1, 2 and 3, IRQ Counter and IRQ Enable's note
// on pin 22; "Mirroring", Memory Mirroring.
TEST(Namco163Board, ThePrgSelectsBankEightKilobytesUnderTheFixedLastWithTheirHighBitsHeld) {
  Rig rig = finalLap();
  EXPECT_TRUE(rig.write(0xE000, 5));
  EXPECT_EQ(namco163Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  rig.write(0xE800, 6);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF9}));
  rig.write(0xF000, 7);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF8}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));

  rig.write(0xE000, 0xFF);
  EXPECT_EQ(namco163Of(rig).prgBanks[0], 63);
  EXPECT_TRUE(namco163Of(rig).soundHalted);
  EXPECT_TRUE(namco163Of(rig).pin22Output);
  EXPECT_EQ(rig.read(0x8000).second, 15);
  rig.write(0xE000, 0x11);
  EXPECT_EQ(namco163Of(rig).prgBanks[0], 17);
  EXPECT_EQ(rig.read(0x8000).second, 1);
  EXPECT_FALSE(namco163Of(rig).soundHalted);
  EXPECT_FALSE(namco163Of(rig).pin22Output);
  rig.write(0xE000, 0x40);
  EXPECT_TRUE(namco163Of(rig).soundHalted);
  EXPECT_FALSE(namco163Of(rig).pin22Output);
  EXPECT_EQ(namco163Of(rig).prgBanks[0], 0);
  rig.write(0xE000, 0x80);
  EXPECT_TRUE(namco163Of(rig).pin22Output);
  EXPECT_FALSE(namco163Of(rig).soundHalted);
  EXPECT_EQ(rig.read(0x5800), (CpuAnswer{true, 0}));
  rig.write(0xE800, 0xFF);
  EXPECT_EQ(namco163Of(rig).prgBanks[1], 63);
  EXPECT_EQ(rig.read(0xA000).second, 15);
  EXPECT_EQ(namco163Of(rig).highValuesChr, (std::array<bool, 2>{true, true}));
  rig.write(0xE800, 0x40);
  EXPECT_EQ(namco163Of(rig).highValuesChr, (std::array<bool, 2>{true, false}));
  EXPECT_EQ(namco163Of(rig).prgBanks[1], 0);
  rig.write(0xE800, 0x80);
  EXPECT_EQ(namco163Of(rig).highValuesChr, (std::array<bool, 2>{false, true}));
  rig.write(0xF000, 0xFF);
  EXPECT_EQ(namco163Of(rig).prgBanks[2], 63);
  EXPECT_EQ(rig.read(0xC000).second, 15);
  EXPECT_EQ(namco163Of(rig).pin44, 0xC0);
  rig.write(0xF000, 0x40);
  EXPECT_EQ(namco163Of(rig).pin44, 0x40);
  EXPECT_EQ(namco163Of(rig).prgBanks[2], 0);
  rig.write(0xF000, 0x3F);
  EXPECT_EQ(namco163Of(rig).pin44, 0);
  EXPECT_EQ(namco163Of(rig).prgBanks[2], 63);
  EXPECT_EQ(rig.read(0xC000).second, 15);

  rig.write(0xE7FF, 2);
  EXPECT_EQ(namco163Of(rig).prgBanks[0], 2);
  rig.write(0xEFFF, 3);
  EXPECT_EQ(namco163Of(rig).prgBanks[1], 3);
  rig.write(0xF7FF, 4);
  EXPECT_EQ(namco163Of(rig).prgBanks[2], 4);
  rig.write(0xF800, 5);
  EXPECT_EQ(namco163Of(rig).prgBanks, (std::array<std::uint8_t, 3>{2, 3, 4}));

  Rig big = megami();
  big.write(0xE000, 0x3F);
  EXPECT_EQ(big.read(0x8000).second, 31);
  EXPECT_EQ(big.read(0x9FF0).second, 0xE0);
  big.write(0xE000, 0x20);
  EXPECT_EQ(big.read(0x8000).second, 0);

  Rig largest(markedImage(namcoHeader(19, 32, 16, true), 64, 128));
  largest.write(0xE000, 0x3F);
  EXPECT_EQ(largest.read(0x8000).second, 63);
  EXPECT_EQ(largest.read(0x9FF0).second, 0xC0);
  EXPECT_EQ(largest.read(0xE000).second, 63);

  Rig smallest(markedImage(namcoHeader(19, 1, 1), 2, 8));
  EXPECT_EQ(smallest.read(0x8000).second, 0);
  EXPECT_EQ(smallest.read(0xA000).second, 0);
  EXPECT_EQ(smallest.read(0xC000).second, 0);
  EXPECT_EQ(smallest.read(0xE000).second, 1);
  smallest.write(0xE000, 1);
  EXPECT_EQ(smallest.read(0x8000).second, 1);
  smallest.write(0xE800, 3);
  EXPECT_EQ(smallest.read(0xA000).second, 1);
  smallest.write(0xF000, 2);
  EXPECT_EQ(smallest.read(0xC000).second, 0);
}

// "INES Mapper 019", CHR and NT Select, its table and note, PRG Select 2 / PPU Memory Selection,
// CHR Memory Configurations; "Cartridge connector", CIRAM A10 and /CE; "Mirroring", Memory
// Mirroring.
TEST(Namco163Board, TheTwelveRegistersSelectChrOrTheConsolesRamByValueAndTable) {
  Rig rig = finalLap();
  rig.write(0x8000, 5);
  EXPECT_EQ(namco163Of(rig).chrBanks[0], 5);
  EXPECT_EQ(rig.chr(0x0000), 5);
  EXPECT_EQ(rig.chr(0x03FF), 0xFA);
  rig.write(0x8800, 6);
  EXPECT_EQ(rig.chr(0x0400), 6);
  rig.write(0x9000, 7);
  EXPECT_EQ(rig.chr(0x0800), 7);
  rig.write(0x9800, 8);
  EXPECT_EQ(rig.chr(0x0C00), 8);
  rig.write(0xA000, 9);
  EXPECT_EQ(rig.chr(0x1000), 9);
  rig.write(0xA800, 10);
  EXPECT_EQ(rig.chr(0x1400), 10);
  rig.write(0xB000, 11);
  EXPECT_EQ(rig.chr(0x1800), 11);
  rig.write(0xB800, 12);
  EXPECT_EQ(rig.chr(0x1C00), 12);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{5, 6, 7, 8, 9, 10, 11, 12}));
  const auto expectFromChr = [&rig](std::uint16_t address, std::uint8_t data) {
    const auto [answered, pins] = rig.ppuRead(address);
    EXPECT_TRUE(answered) << address;
    EXPECT_EQ(pins.data, data) << address;
    EXPECT_FALSE(pins.ciramEnable) << address;
  };
  const auto expectFromCiram = [&rig](std::uint16_t address, bool a10) {
    const auto [answered, pins] = rig.ppuRead(address);
    EXPECT_FALSE(answered) << address;
    EXPECT_EQ(pins.data, 0x5A) << address;
    EXPECT_TRUE(pins.ciramEnable) << address;
    EXPECT_EQ(pins.ciramA10, a10) << address;
  };
  rig.write(0xC000, 13);
  expectFromChr(0x2000, 13);
  rig.write(0xC800, 14);
  expectFromChr(0x2400, 14);
  rig.write(0xD000, 15);
  expectFromChr(0x2800, 15);
  rig.write(0xD800, 16);
  expectFromChr(0x2C00, 16);
  expectFromChr(0x3000, 13);
  expectFromChr(0x33FF, 0xF2);
  expectFromChr(0x3C00, 16);
  rig.write(0x87FF, 1);
  EXPECT_EQ(namco163Of(rig).chrBanks[0], 1);
  rig.write(0xDFFF, 2);
  EXPECT_EQ(namco163Of(rig).chrBanks[11], 2);
  rig.write(0x8000, 0x85);
  EXPECT_EQ(rig.chr(0x0000), 5);
  rig.write(0x8000, 0xDF);
  EXPECT_EQ(rig.chr(0x0000), 0x5F);

  rig.write(0x8000, 0xE0);
  expectFromCiram(0x0000, false);
  rig.write(0x8000, 0xE1);
  expectFromCiram(0x0000, true);
  rig.write(0x8000, 0xFE);
  expectFromCiram(0x0000, false);
  rig.write(0x8000, 0xFF);
  expectFromCiram(0x0000, true);
  {
    const auto [answered, pins] = rig.ppuWrite(0x0000, 7);
    EXPECT_FALSE(answered);
    EXPECT_TRUE(pins.ciramEnable);
  }
  {
    const PpuPins pins = rig.present(0x0000);
    EXPECT_TRUE(pins.ciramEnable);
    EXPECT_TRUE(pins.ciramA10);
  }
  rig.write(0xE800, 0x40);
  expectFromChr(0x0000, 0x7F);
  EXPECT_EQ(rig.chr(0x03FF), 0x80);
  rig.write(0x8000, 0xE1);
  EXPECT_EQ(rig.chr(0x0000), 0x61);

  rig.write(0xA000, 0xE1);
  expectFromCiram(0x1000, true);
  rig.write(0xE800, 0xC0);
  expectFromChr(0x1000, 0x61);
  rig.write(0xE800, 0x80);
  expectFromCiram(0x0000, true);
  expectFromChr(0x1000, 0x61);

  rig.write(0xC000, 0xE0);
  expectFromCiram(0x2000, false);
  rig.write(0xC000, 0xE1);
  expectFromCiram(0x2000, true);
  rig.write(0xC000, 0xFF);
  expectFromCiram(0x2000, true);
  rig.write(0xE800, 0xC0);
  expectFromCiram(0x2000, true);
  rig.write(0xD800, 0xE0);
  expectFromCiram(0x2C00, false);
  expectFromCiram(0x3C00, false);
  rig.write(0xC000, 13);
  {
    const auto [answered, pins] = rig.ppuWrite(0x2000, 0x44);
    EXPECT_TRUE(answered);
  }
  expectFromChr(0x2000, 13);
  EXPECT_FALSE(rig.present(0x2000).ciramEnable);

  Rig big = megami();
  big.write(0x8000, 0x85);
  EXPECT_EQ(big.chr(0x0000), 0x85);
  EXPECT_EQ(big.chr(0x0001), 0);
  big.write(0x8000, 0xDF);
  EXPECT_EQ(big.chr(0x0000), 0xDF);
  big.write(0xE800, 0x40);
  big.write(0x8000, 0xFF);
  EXPECT_EQ(big.chr(0x0000), 0xFF);
  EXPECT_EQ(big.chr(0x0001), 0);
  EXPECT_EQ(big.chr(0x03FF), 0);
  big.write(0xC000, 0xDF);
  {
    const auto [answered, pins] = big.ppuRead(0x2000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0xDF);
  }
}

// "INES Mapper 019", CHR and NT Select; "Mirroring", Vertical, Horizontal, Single-Screen, Other.
TEST(Namco163Board, TheNametableRegistersSpellTheArrangement) {
  Rig rig = finalLap();
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Other);
  const auto nametables = [&rig](std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    rig.write(0xC000, a);
    rig.write(0xC800, b);
    rig.write(0xD000, c);
    rig.write(0xD800, d);
  };
  nametables(0xE0, 0xE1, 0xE0, 0xE1);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  nametables(0xE0, 0xE0, 0xE1, 0xE1);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  nametables(0xE0, 0xE0, 0xE0, 0xE0);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  nametables(0xE1, 0xE1, 0xE1, 0xE1);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  nametables(0xE0, 0xE1, 0xE1, 0xE0);
  EXPECT_EQ(lines(rig), (Lines{false, true, true, false}));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Other);
  nametables(0xFE, 0xFF, 0xFE, 0xFF);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  nametables(0xE0, 0xE1, 0xE0, 5);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Other);
  {
    const auto [answered, pins] = rig.ppuRead(0x2C00);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 5);
    EXPECT_FALSE(pins.ciramEnable);
  }
  for (const std::uint16_t address : std::array<std::uint16_t, 3>{0x2000, 0x2400, 0x2800}) {
    const auto [answered, pins] = rig.ppuRead(address);
    EXPECT_FALSE(answered) << address;
    EXPECT_TRUE(pins.ciramEnable) << address;
  }

  Rig horizontal(markedImage(namcoHeader(19, 8, 16), 16, 128));
  EXPECT_EQ(boardMirroring(horizontal.board, horizontal.c), Mirroring::Other);
  horizontal.write(0xC000, 0xE0);
  horizontal.write(0xC800, 0xE1);
  horizontal.write(0xD000, 0xE0);
  horizontal.write(0xD800, 0xE1);
  EXPECT_EQ(boardMirroring(horizontal.board, horizontal.c), Mirroring::Vertical);
}

// "INES Mapper 019", CHR Memory Configurations: "Only CHR-RAM"; CHR and NT Select.
TEST(Namco163Board, TheChrRamIsBankedAsTheRomIs) {
  Rig rig = ramChr();
  rig.write(0x8000, 3);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x77).first);
  EXPECT_EQ(rig.chrRam[3072], 0x77);
  EXPECT_EQ(rig.chr(0x0000), 0x77);
  rig.write(0x8000, 11);
  EXPECT_EQ(rig.chr(0x0000), 0x77);
  rig.write(0xC000, 3);
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0x77);
    EXPECT_FALSE(pins.ciramEnable);
  }
  EXPECT_TRUE(rig.ppuWrite(0x2000, 0x66).first);
  EXPECT_EQ(rig.chrRam[3072], 0x66);
  EXPECT_EQ(rig.chr(0x0000), 0x66);
  rig.write(0xC000, 0xE0);
  {
    const auto [answered, pins] = rig.ppuWrite(0x2000, 0x55);
    EXPECT_FALSE(answered);
    EXPECT_TRUE(pins.ciramEnable);
  }
  EXPECT_EQ(rig.chrRam[3072], 0x66);
  rig.write(0x8000, 0xE0);
  {
    const auto [answered, pins] = rig.ppuRead(0x0000);
    EXPECT_FALSE(answered);
    EXPECT_EQ(pins.data, 0x5A);
    EXPECT_TRUE(pins.ciramEnable);
  }
  rig.write(0xE800, 0x40);
  {
    const auto [answered, pins] = rig.ppuRead(0x0000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
    EXPECT_FALSE(pins.ciramEnable);
  }
  rig.ppuWrite(0x0000, 0x11);
  EXPECT_EQ(rig.chrRam[0], 0x11);
  const Bytes before = rig.chrRam;
  (void)rig.present(0x0400);
  EXPECT_EQ(rig.chrRam, before);
}

// "INES Mapper 019", IRQ Counter and IRQ Enable, IRQ Operation.
TEST(Namco163Board, TheCounterCountsUpToSevenFffAndStopsWithTheAcknowledgeOnWritesAlone) {
  Rig rig = finalLap();
  const auto counter = [&rig] { return namco163Of(rig).irqCounter; };
  const auto irq = [&rig] { return namco163Of(rig).irq; };
  rig.write(0x5000, 0xFD);  // P1
  EXPECT_EQ(counter(), 0x00FD);
  EXPECT_FALSE(namco163Of(rig).irqEnabled);
  EXPECT_FALSE(irq());
  cycles(rig, 3);  // P2-P4
  EXPECT_EQ(counter(), 0x00FD);
  rig.write(0x5800, 0xFF);  // P5
  EXPECT_EQ(counter(), 0x7FFD);
  EXPECT_TRUE(namco163Of(rig).irqEnabled);
  cycles(rig, 1);  // P6
  EXPECT_EQ(counter(), 0x7FFE);
  EXPECT_FALSE(irq());
  cycles(rig, 1);  // P7
  EXPECT_EQ(counter(), 0x7FFF);
  EXPECT_TRUE(irq());
  EXPECT_TRUE(irqAsserted(namco163Of(rig)));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 5);  // P8-P12
  EXPECT_EQ(counter(), 0x7FFF);
  EXPECT_TRUE(irq());
  EXPECT_EQ(rig.read(0x5000), (CpuAnswer{true, 0xFF}));  // P13
  EXPECT_TRUE(irq());
  EXPECT_EQ(rig.read(0x5800), (CpuAnswer{true, 0x7F}));  // P14
  EXPECT_TRUE(irq());
  rig.write(0xE000, 0x80);                               // P15
  EXPECT_EQ(rig.read(0x5800), (CpuAnswer{true, 0x7F}));  // P16
  rig.write(0x5000, 0x00);                               // P17
  EXPECT_EQ(counter(), 0x7F00);
  EXPECT_FALSE(irq());
  EXPECT_TRUE(namco163Of(rig).irqEnabled);
  cycles(rig, 1);  // P18
  EXPECT_EQ(counter(), 0x7F01);
  EXPECT_EQ(rig.read(0x5000), (CpuAnswer{true, 0x02}));  // P19
  rig.write(0x5800, 0x7F);                               // P20
  EXPECT_EQ(counter(), 0x7F03);
  EXPECT_FALSE(namco163Of(rig).irqEnabled);
  EXPECT_FALSE(irq());
  cycles(rig, 4);  // P21-P24
  EXPECT_EQ(counter(), 0x7F03);
  rig.write(0x5800, 0x80);  // P25
  EXPECT_EQ(counter(), 0x0003);
  EXPECT_TRUE(namco163Of(rig).irqEnabled);
  cycles(rig, 2);  // P26-P27
  EXPECT_EQ(counter(), 0x0005);
  rig.write(0x57FF, 0x10);  // P28
  EXPECT_EQ(counter(), 0x0010);
  rig.write(0x5FFF, 0xC0);  // P29
  EXPECT_EQ(counter(), 0x4011);
  EXPECT_EQ(rig.read(0x57FF), (CpuAnswer{true, 0x12}));  // P30
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{true, 0x40}));  // P31
  rig.write(0x5800, 0xFF);                               // P32
  EXPECT_EQ(counter(), 0x7F14);
  rig.write(0x5000, 0xFF);  // P33
  EXPECT_EQ(counter(), 0x7FFF);
  EXPECT_FALSE(irq());
  cycles(rig, 3);
  EXPECT_EQ(counter(), 0x7FFF);
  EXPECT_FALSE(irq());
  rig.write(0x5000, 0xFE);
  EXPECT_EQ(counter(), 0x7FFE);
  cycles(rig, 1);
  EXPECT_EQ(counter(), 0x7FFF);
  EXPECT_TRUE(irq());
  (void)rig.present(0x1000);
  (void)rig.ppuRead(0x0000);
  EXPECT_EQ(counter(), 0x7FFF);
}

// "Namco 163 audio", Address Port, Data Port; "INES Mapper 019", Registers: "$4800-$4FFF all
// refers to one register".
TEST(Namco163Board, TheChipRamPortsReadAndWriteWithTheIncrementStoppingAtSevenF) {
  Rig rig = finalLap();
  rig.write(0xF800, 0x80);
  EXPECT_TRUE(namco163Of(rig).chipRamIncrement);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0);
  EXPECT_TRUE(rig.write(0x4800, 0x11));
  EXPECT_EQ(chip(rig, 0), 0x11);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 1);
  rig.write(0x4FFF, 0x22);
  EXPECT_EQ(chip(rig, 1), 0x22);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 2);
  rig.write(0xF800, 0x00);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0);
  EXPECT_FALSE(namco163Of(rig).chipRamIncrement);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0x11}));
  rig.write(0xF800, 0x01);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0x22}));
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 1);
  rig.write(0xF800, 0x80);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 1);
  rig.write(0xF800, 0xFE);
  EXPECT_TRUE(namco163Of(rig).chipRamIncrement);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0x7E);
  rig.write(0x4800, 0xEE);
  EXPECT_EQ(chip(rig, 0x7E), 0xEE);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0x7F);
  rig.write(0x4800, 0xFF);
  EXPECT_EQ(chip(rig, 0x7F), 0xFF);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0x7F);
  rig.write(0x4800, 0x33);
  EXPECT_EQ(chip(rig, 0x7F), 0x33);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0x7F);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0x33}));
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0x7F);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0x33}));
  rig.write(0xF800, 0x7F);
  EXPECT_FALSE(namco163Of(rig).chipRamIncrement);
  EXPECT_EQ(namco163Of(rig).chipRamAddress, 0x7F);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 0x33}));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.prgRam[1], 0);
  EXPECT_EQ(rig.prgRam[0x7E], 0);
  EXPECT_EQ(rig.prgRam[0x7F], 0);
  EXPECT_EQ(rig.prgRam.size(), 8320u);

  Rig only = chipOnly();
  only.write(0xF800, 0x80);
  only.write(0x4800, 0x44);
  EXPECT_EQ(only.prgRam[0], 0x44);
  EXPECT_EQ(only.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(only.prgRam.size(), 128u);
}

// "INES Mapper 019", Write Protect for External RAM and Chip RAM Address Port: "Any value
// outside of the range $40-$4E will cause all PRG RAM area to be read-only. Only value $40 will
// enable the PRG RAM at $6000-$7FFF fully".
TEST(Namco163Board, TheWriteProtectGatesEachTwoKilobyteWindowOfTheExternalRam) {
  Rig rig = finalLap();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  rig.write(0xF800, 0x40);
  rig.write(0x6000, 1);
  EXPECT_EQ(rig.prgRam[0], 1);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 1}));
  rig.write(0x67FF, 2);
  EXPECT_EQ(rig.prgRam[0x7FF], 2);
  rig.write(0x6800, 3);
  EXPECT_EQ(rig.prgRam[0x800], 3);
  rig.write(0x7000, 4);
  EXPECT_EQ(rig.prgRam[0x1000], 4);
  rig.write(0x7FFF, 5);
  EXPECT_EQ(rig.prgRam[0x1FFF], 5);
  rig.write(0xF800, 0x41);
  rig.write(0x6000, 9);
  EXPECT_EQ(rig.prgRam[0], 1);
  rig.write(0x6800, 9);
  EXPECT_EQ(rig.prgRam[0x800], 9);
  rig.write(0xF800, 0x4E);
  rig.write(0x6000, 6);
  EXPECT_EQ(rig.prgRam[0], 6);
  rig.write(0x6800, 7);
  EXPECT_EQ(rig.prgRam[0x800], 9);
  rig.write(0x7000, 7);
  EXPECT_EQ(rig.prgRam[0x1000], 4);
  rig.write(0x7800, 7);
  EXPECT_EQ(rig.prgRam[0x1800], 0);
  for (const std::uint8_t value : std::array<std::uint8_t, 4>{0x4F, 0x50, 0x00, 0xC0}) {
    rig.write(0xF800, value);
    rig.write(0x6000, 8);
    EXPECT_EQ(rig.prgRam[0], 6) << int{value};
  }
  rig.write(0x4800, 9);
  EXPECT_EQ(chip(rig, 0x40), 9);
  rig.write(0xF800, 0x40);
  rig.write(0x6000, 8);
  EXPECT_EQ(rig.prgRam[0], 8);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x7800), (CpuAnswer{true, 0}));

  Rig only = chipOnly();
  only.write(0xF800, 0x40);
  EXPECT_EQ(only.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(only.write(0x6000, 1));
}

TEST(Namco163Board, TheBoardIsAValue) {
  EXPECT_EQ(Namco163{}, Namco163{});
  EXPECT_NE(Namco163{.chrBanks = {1}}, Namco163{});
  EXPECT_NE((Namco163{.prgBanks = {0, 0, 1}}), Namco163{});
  EXPECT_NE(Namco163{.soundHalted = true}, Namco163{});
  EXPECT_NE(Namco163{.pin22Output = true}, Namco163{});
  EXPECT_NE((Namco163{.highValuesChr = {true, false}}), Namco163{});
  EXPECT_NE(Namco163{.pin44 = 0x40}, Namco163{});
  EXPECT_NE(Namco163{.irqCounter = 1}, Namco163{});
  EXPECT_NE(Namco163{.irqEnabled = true}, Namco163{});
  EXPECT_NE(Namco163{.irq = true}, Namco163{});
  EXPECT_NE(Namco163{.chipRamIncrement = true}, Namco163{});
  EXPECT_NE(Namco163{.chipRamAddress = 1}, Namco163{});
  EXPECT_NE(Namco163{.soundCycle = 1}, Namco163{});
  EXPECT_NE(Namco163{.soundChannel = 1}, Namco163{});
  EXPECT_NE(Namco163{.soundOutput = 1}, Namco163{});
  Namco163 last{};
  last.chrBanks[11] = 1;
  EXPECT_NE(last, Namco163{});
  EXPECT_TRUE(irqAsserted(Namco163{.irq = true}));
  EXPECT_FALSE(irqAsserted(Namco163{}));

  Rig rig = finalLap();
  rig.write(0xE000, 5);
  rig.write(0xF800, 0x80);
  rig.write(0x5800, 0x80);
  cycles(rig, 10);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(namco163Of(copy).prgBanks[0], 5);
  EXPECT_TRUE(namco163Of(copy).chipRamIncrement);
  EXPECT_EQ(namco163Of(copy).irqCounter, 10);
}

// ---- Namco108Board ----

// "INES Mapper 206", the infobox, the lead, Bank data, Submappers; "NES 2.0 submappers", 206;
// "iNES", Flags 6.
TEST(Namco108Board, BoardForRefusals) {
  const std::string prg =
      "Namco 108 carries a power of two from 16 KB to 128 KB of PRG ROM in 8 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(namcoHeader(206, 0, 8)), prg + "0 bytes");
  EXPECT_EQ(refusal(namcoHeader(206, 16, 8)), prg + "262144 bytes");
  EXPECT_EQ(refusal(namcoHeader(206, 3, 8)), prg + "49152 bytes");
  const std::string chr =
      "Namco 108 carries 8 to 64 KB of CHR ROM in 2 KB and 1 KB banks and no CHR RAM; the header "
      "declares ";
  EXPECT_EQ(refusal(namcoHeader(206, 8, 16)), chr + "131072 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(206, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(206, 8, 8), {.chrRamBytes = 8192}),
            chr + "65536 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(206, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(206, 8, 8), {.prgRamBytes = 2048}),
            "Namco 108 carries no PRG RAM; the header declares 2048 bytes");
  const std::string single =
      "Namco 108 has no single-screen wiring; a solder pad fixes horizontal or vertical, or the "
      "board carries four screens of its own RAM";
  EXPECT_EQ(refusal(namcoHeader(206, 8, 8), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(namcoHeader(206, 8, 8), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(namcoHeader(206, 8, 8), {.submapper = 1}),
            "submapper 1 of mapper 206 is a board with 32 KB of PRG ROM unbanked (3407, 3417, "
            "3451); the header declares 131072 bytes");
  EXPECT_EQ(refusal(namcoNes2Header(206, 2, 1, 1)), "(accepted)");
  EXPECT_EQ(refusal(namcoHeader(206, 8, 8), {.submapper = 2}),
            "submapper 2 is not one of mapper 206's");
  EXPECT_EQ(refusal(namcoHeader(206, 8, 8), {.submapper = 15}),
            "submapper 15 is not one of mapper 206's");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("119 (TQROM), 140 (JF-11, JF-14), "
                         "152 (Arkanoid II, Gegege no Kitarou 2), 159 (LZ93D50, X24C01), "
                         "184 (Sunsoft-1), 206 (Namco 108)"),
            std::string::npos)
      << unbuilt;
}

// "INES Mapper 206", the infobox, the lead, Submappers; "iNES", bytes 4, 5, 6 and 8.
TEST(Namco108Board, BoardForAcceptsEveryShape) {
  expectNamco108Accepted(namcoHeader(206, 8, 8));
  expectNamco108Accepted(namcoHeader(206, 8, 8, true));
  expectNamco108Accepted(
      inesHeader({.prgUnits = 8, .chrUnits = 8, .mapper = 206, .alternativeNametables = true}));
  expectNamco108Accepted(namcoHeader(206, 8, 8), {.mirroring = Mirroring::FourScreen});
  expectNamco108Accepted(namcoHeader(206, 1, 1));
  expectNamco108Accepted(namcoHeader(206, 2, 4));
  expectNamco108Accepted(namcoHeader(206, 2, 4), {.submapper = 1});
  expectNamco108Accepted(namcoHeader(206, 8, 8), {.prgRamBytes = 0});
  expectNamco108Accepted(namcoNes2Header(206, 8, 8, 0));
  expectNamco108Accepted(namcoNes2Header(206, 2, 4, 1));
  const Cartridge cartridge = cartridgeOf(namcoHeader(206, 8, 8, true));
  EXPECT_EQ(cartridge.mapper, 206);
  EXPECT_EQ(cartridge.submapper, 0);
  EXPECT_EQ(cartridge.prgRom.size(), 131072u);
  EXPECT_EQ(cartridge.chrRom.size(), 65536u);
  EXPECT_EQ(cartridge.chrRamBytes, 0u);
  EXPECT_EQ(cartridge.prgRamBytes, 8192u);
  EXPECT_FALSE(cartridge.battery);
  EXPECT_EQ(cartridge.mirroring, Mirroring::Vertical);
}

// "INES Mapper 206", the lead; "MMC3", Banks, PRG Banks and CHR Banks' tables; every register
// 0 at power-on, a value the pages do not state.
TEST(Namco108Board, PowerOnMapsBankZeroUnderTheTwoFixedBanks) {
  const Namco108 zero{};
  EXPECT_EQ(zero.bankSelect, 0);
  for (const std::uint8_t bank : zero.banks) EXPECT_EQ(bank, 0);
  for (const std::uint8_t byte : zero.fourScreenRam) EXPECT_EQ(byte, 0);

  Rig rig = famista();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x5000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{0, 1, 0, 1, 0, 0, 0, 0}));
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_FALSE(answered);
    EXPECT_EQ(pins.data, 0x5A);
    EXPECT_TRUE(pins.ciramEnable);
  }
  EXPECT_FALSE(irqAsserted(namco108Of(rig)));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(namco108Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig other = mahjong();
  EXPECT_EQ(lines(other), kHorizontalLines);
  EXPECT_EQ(boardMirroring(other.board, other.c), Mirroring::Horizontal);
}

// "INES Mapper 206", Registers, Bank select, Bank data, the lead; "MMC3", Bank select, Bank data.
TEST(Namco108Board, TheTwoPortsLoadTheEightRegistersWithNoModeBits) {
  Rig rig = famista();
  rig.write(0x8000, 6);
  rig.write(0x8001, 5);
  EXPECT_EQ(namco108Of(rig).banks[6], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  rig.write(0x8000, 7);
  rig.write(0x8001, 0x1F);
  EXPECT_EQ(namco108Of(rig).banks[7], 15);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 15}));
  rig.write(0x8001, 0x13);
  EXPECT_EQ(namco108Of(rig).banks[7], 3);
  EXPECT_EQ(rig.read(0xA000).second, 3);
  rig.write(0x8000, 0xC6);
  EXPECT_EQ(namco108Of(rig).bankSelect, 6);
  rig.write(0x8001, 1);
  EXPECT_EQ(namco108Of(rig).banks[6], 1);
  EXPECT_EQ(rig.read(0x8000).second, 1);
  EXPECT_EQ(rig.read(0xC000).second, 14);
  rig.write(0x8000, 0xF8);
  EXPECT_EQ(namco108Of(rig).bankSelect, 0);
  rig.write(0x8001, 7);
  EXPECT_EQ(namco108Of(rig).banks[0], 6);
  EXPECT_EQ(rig.chr(0x0000), 6);
  EXPECT_EQ(rig.chr(0x0400), 7);
  rig.write(0x9FFE, 2);
  EXPECT_EQ(namco108Of(rig).bankSelect, 2);
  rig.write(0x9FFF, 0xFF);
  EXPECT_EQ(namco108Of(rig).banks[2], 63);
  EXPECT_EQ(rig.chr(0x1000), 63);
  rig.write(0x8000, 6);
  rig.write(0x8001, 0xFF);
  EXPECT_EQ(namco108Of(rig).banks[6], 15);
  EXPECT_EQ(rig.read(0x8000).second, 15);
  const std::array<std::pair<std::uint16_t, std::uint8_t>, 6> nowhere{
      {{0xA000, 1}, {0xA001, 0x80}, {0xC000, 5}, {0xC001, 0}, {0xE000, 0}, {0xE001, 0}}};
  for (const auto& [address, value] : nowhere) {
    EXPECT_TRUE(rig.write(address, value)) << address;
    EXPECT_EQ(namco108Of(rig).bankSelect, 6) << address;
    EXPECT_EQ(namco108Of(rig).banks,
              (std::array<std::uint8_t, 8>{6, 0, 63, 0, 0, 0, 15, 3}))
        << address;
  }
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
}

// "INES Mapper 206", the lead, Bank select, Bank data; "MMC3", CHR Banks' table; "Mirroring",
// Memory Mirroring.
TEST(Namco108Board, TheChrBanksAreTwoByTwoKilobytesAndFourByOne) {
  Rig rig = famista();
  rig.write(0x8000, 0);
  rig.write(0x8001, 4);
  EXPECT_EQ(rig.chr(0x0000), 4);
  EXPECT_EQ(rig.chr(0x0400), 5);
  EXPECT_EQ(rig.chr(0x03FF), 0xFB);
  EXPECT_EQ(rig.chr(0x07FF), 0xFA);
  rig.write(0x8000, 1);
  rig.write(0x8001, 0x0A);
  EXPECT_EQ(rig.chr(0x0800), 0x0A);
  EXPECT_EQ(rig.chr(0x0C00), 0x0B);
  rig.write(0x8001, 0x0B);
  EXPECT_EQ(namco108Of(rig).banks[1], 0x0A);
  EXPECT_EQ(rig.chr(0x0800), 0x0A);
  rig.write(0x8000, 2);
  rig.write(0x8001, 20);
  EXPECT_EQ(rig.chr(0x1000), 20);
  rig.write(0x8000, 3);
  rig.write(0x8001, 21);
  EXPECT_EQ(rig.chr(0x1400), 21);
  rig.write(0x8000, 4);
  rig.write(0x8001, 22);
  EXPECT_EQ(rig.chr(0x1800), 22);
  rig.write(0x8000, 5);
  rig.write(0x8001, 23);
  EXPECT_EQ(rig.chr(0x1C00), 23);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{4, 5, 0x0A, 0x0B, 20, 21, 22, 23}));
  EXPECT_TRUE(rig.ppuWrite(0x0000, 9).first);
  EXPECT_EQ(rig.chr(0x0000), 4);
  const Namco108 before = namco108Of(rig);
  (void)rig.present(0x0000);
  EXPECT_EQ(namco108Of(rig), before);

  Rig small = babel();
  small.write(0x8000, 2);
  small.write(0x8001, 0x3F);
  EXPECT_EQ(small.chr(0x1000), 0x1F);
  small.write(0x8000, 0);
  small.write(0x8001, 0x3E);
  EXPECT_EQ(small.chr(0x0000), 0x1E);
  EXPECT_EQ(small.chr(0x0400), 0x1F);
}

// "INES Mapper 206", the infobox, the lead; "MMC3", Nametable arrangement: bit 3 of byte 6;
// "TxROM", Various notes; "Cartridge connector", CIRAM A10 and /CE.
TEST(Namco108Board, TheArrangementIsTheSolderPadsOrFourScreensOfTheBoardsOwnRam) {
  Rig vertical = famista();
  EXPECT_EQ(lines(vertical), kVerticalLines);
  EXPECT_EQ(boardMirroring(vertical.board, vertical.c), Mirroring::Vertical);
  vertical.write(0xA000, 1);
  EXPECT_EQ(lines(vertical), kVerticalLines);
  vertical.write(0xA000, 0);
  EXPECT_EQ(lines(vertical), kVerticalLines);
  Rig horizontal = mahjong();
  EXPECT_EQ(lines(horizontal), kHorizontalLines);
  EXPECT_EQ(boardMirroring(horizontal.board, horizontal.c), Mirroring::Horizontal);
  horizontal.write(0xA000, 1);
  EXPECT_EQ(lines(horizontal), kHorizontalLines);
  horizontal.write(0xA000, 0);
  EXPECT_EQ(lines(horizontal), kHorizontalLines);

  Rig rig = fourScreens();
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::FourScreen);
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_FALSE(pins.ciramA10);
  }
  EXPECT_TRUE(rig.ppuWrite(0x2000, 0x42).first);
  EXPECT_EQ(namco108Of(rig).fourScreenRam[0], 0x42);
  {
    const auto [answered, pins] = rig.ppuRead(0x3000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0x42);
  }
  rig.ppuWrite(0x2FFF, 0x43);
  EXPECT_EQ(namco108Of(rig).fourScreenRam[0xFFF], 0x43);
  {
    const auto [answered, pins] = rig.ppuRead(0x2800);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
  }
  EXPECT_FALSE(rig.ppuRead(0x0000).second.ciramEnable);

  Rig named(markedImage(namcoHeader(206, 8, 8, true), 16, 64),
            {.mirroring = Mirroring::FourScreen});
  EXPECT_EQ(boardMirroring(named.board, named.c), Mirroring::FourScreen);
  Rig both(markedImage(inesHeader({.prgUnits = 8,
                                   .chrUnits = 8,
                                   .mapper = 206,
                                   .verticalMirroring = true,
                                   .alternativeNametables = true}),
                       16, 64));
  EXPECT_EQ(boardMirroring(both.board, both.c), Mirroring::FourScreen);
}

// "INES Mapper 206", Submappers; "NES 2.0 submappers", 206.
TEST(Namco108Board, SubmapperOneLeavesThirtyTwoKilobytesUnbanked) {
  Rig rig = unbanked();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  rig.write(0x8000, 6);
  rig.write(0x8001, 3);
  EXPECT_EQ(namco108Of(rig).banks[6], 3);
  EXPECT_EQ(rig.read(0x8000).second, 0);
  rig.write(0x8000, 7);
  rig.write(0x8001, 0);
  EXPECT_EQ(rig.read(0xA000).second, 1);
  rig.write(0x8000, 2);
  rig.write(0x8001, 9);
  EXPECT_EQ(rig.chr(0x1000), 9);

  Rig banked = babel();
  EXPECT_EQ(banked.read(0x8000).second, 0);
  EXPECT_EQ(banked.read(0xA000).second, 0);
  EXPECT_EQ(banked.read(0xC000).second, 2);
  EXPECT_EQ(banked.read(0xE000).second, 3);
  banked.write(0x8000, 7);
  banked.write(0x8001, 1);
  EXPECT_EQ(banked.read(0xA000).second, 1);
  banked.write(0x8000, 6);
  banked.write(0x8001, 3);
  EXPECT_EQ(banked.read(0x8000).second, 3);
}

TEST(Namco108Board, TheBoardIsAValue) {
  EXPECT_EQ(Namco108{}, Namco108{});
  EXPECT_NE(Namco108{.bankSelect = 1}, Namco108{});
  EXPECT_NE((Namco108{.banks = {0, 0, 0, 0, 0, 0, 1, 0}}), Namco108{});
  Namco108 ram{};
  ram.fourScreenRam[0] = 1;
  EXPECT_NE(ram, Namco108{});
  EXPECT_FALSE(irqAsserted(Namco108{}));
  EXPECT_EQ(audioLevel(Namco108{}), 0);
  Rig rig = famista();
  rig.write(0x8000, 6);
  rig.write(0x8001, 3);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(namco108Of(copy).banks[6], 3);
}

// ---- Namco163Machine and Namco108Machine ----

// "INES Mapper 019", IRQ Counter and IRQ Enable, IRQ Operation; "CPU interrupts", Detailed
// interrupt behavior; "APU Frame Counter", bit 6.
TEST(Namco163Machine, TheInterruptReachesTheCpu) {
  ASSERT_EQ(kIrqProgram.size(), 19u);
  ASSERT_EQ(kIrqHandler.size(), 6u);
  Nes m(NesConfig{.rom = irqImage()});
  const auto board = [&m]() -> const Namco163& { return namco163Of(m.state().board); };
  stepCycles(m, 25);
  EXPECT_EQ(board().irqCounter, 32511);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_FALSE(board().irq);
  stepCycles(m, 280 - 25);
  EXPECT_EQ(board().irqCounter, 32766);
  EXPECT_FALSE(board().irq);
  stepCycles(m, 1);  // 281
  EXPECT_EQ(board().irqCounter, 32767);
  EXPECT_TRUE(board().irq);
  stepCycles(m, 289 - 281);
  EXPECT_EQ(m.state().ram[5], 0);
  stepCycles(m, 294 - 289);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 297 - 294);
  EXPECT_TRUE(board().irq);
  stepCycles(m, 1);  // 298
  EXPECT_FALSE(board().irq);
  EXPECT_TRUE(board().irqEnabled);
  EXPECT_EQ(board().irqCounter, 32511);
  stepCycles(m, 554 - 298);
  EXPECT_TRUE(board().irq);
  stepCycles(m, 568 - 554);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 572 - 568);
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 32511);
  (void)m.run((2000 - 572) * 12);
  EXPECT_EQ(m.state().ram[5], 7);
  EXPECT_FALSE(board().irq);
  EXPECT_EQ(board().irqCounter, 32569);
}

// "INES Mapper 019", the lead and Notes: "If there is a battery, then both will be battery
// backed"; "Namco 163 audio", Address Port, Data Port.
TEST(Namco163Machine, TheChipRamIsTheSavesTail) {
  ASSERT_EQ(kSaveProgram.size(), 18u);
  Nes m(NesConfig{.rom = saveImage(true)});
  EXPECT_EQ(m.saveDataSize(), 8320u);
  Keeper keeper;
  m.setSaveObserver(&keeper);
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().prgRam.size(), 8320u);
  EXPECT_EQ(m.state().prgRam[8192], 0x5A);
  EXPECT_EQ(m.state().prgRam[8193], 0xA5);
  EXPECT_EQ(m.state().prgRam[8194], 0);
  EXPECT_EQ(m.state().prgRam[0], 0);
  EXPECT_EQ(namco163Of(m.state().board).chipRamAddress, 2);
  EXPECT_TRUE(namco163Of(m.state().board).chipRamIncrement);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 8320u);
  EXPECT_EQ(keeper.last[8192], 0x5A);
  EXPECT_EQ(keeper.last[8193], 0xA5);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 1);

  Nes n(NesConfig{.rom = saveImage(false)});
  EXPECT_EQ(n.saveDataSize(), 0u);
  (void)n.run(kFrame);
  EXPECT_EQ(n.state().prgRam[8192], 0x5A);

  Nes c(NesConfig{.rom = saveImage(true), .prgRamBytes = 0});
  EXPECT_EQ(c.saveDataSize(), 128u);
  (void)c.run(kFrame);
  EXPECT_EQ(c.state().prgRam.size(), 128u);
  EXPECT_EQ(c.state().prgRam[0], 0x5A);
  EXPECT_EQ(c.state().prgRam[1], 0xA5);
}

// A snapshot carries the board with the rest, no reset line reaches it, and another board's state
// is refused ("Cartridge connector", the pin list).
TEST(Namco163Machine, ASnapshotCarriesTheBoardWithAnotherBoardsRefused) {
  Nes e(NesConfig{.rom = irqImage()});
  (void)e.run(300 * 12);
  EXPECT_EQ(namco163Of(e.state().board).irqCounter, 32513);
  EXPECT_FALSE(namco163Of(e.state().board).irq);
  EXPECT_TRUE(namco163Of(e.state().board).irqEnabled);
  EXPECT_EQ(e.state().ram[5], 1);
  Nes e2(NesConfig{.rom = irqImage()});
  e2.restore(e.state());
  EXPECT_EQ(namco163Of(e2.state().board), namco163Of(e.state().board));
  EXPECT_EQ(e2.state(), e.state());
  const Namco163 running = namco163Of(e.state().board);
  e.reset();
  EXPECT_EQ(namco163Of(e.state().board), running);
  stepCycles(e, 7);
  EXPECT_EQ(namco163Of(e.state().board).irqCounter, 32520);
  e2.reset();
  stepCycles(e2, 7);
  (void)e.run(kFrame);
  (void)e2.run(kFrame);
  EXPECT_EQ(e2.state(), e.state());

  Nes d(NesConfig{.rom = vrc7Image()});
  EXPECT_EQ(restoreRefusal(e, d.state()),
            "a snapshot of another cartridge: its PRG RAM is 8192 bytes and this machine's is "
            "8320");
  EXPECT_EQ(restoreRefusal(d, e.state()),
            "a snapshot of another cartridge: its PRG RAM is 8320 bytes and this machine's is "
            "8192");
}

TEST(Namco108Machine, ASnapshotCarriesTheBoardWithAnotherBoardsRefused) {
  Nes e(NesConfig{.rom = idle108Image()});
  (void)e.run(300 * 12);
  EXPECT_EQ(namco108Of(e.state().board), Namco108{});
  Nes e2(NesConfig{.rom = idle108Image()});
  e2.restore(e.state());
  EXPECT_EQ(e2.state(), e.state());
  e.reset();
  (void)e.run(kFrame);
  e2.reset();
  (void)e2.run(kFrame);
  EXPECT_EQ(e2.state(), e.state());
  Nes d(NesConfig{.rom = vrc7Image()});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(e, d.state()), refused);
  EXPECT_EQ(restoreRefusal(d, e.state()), refused);
}

// ---- Namco163Sound ----

// The mixer's units on a submapper-0 rig, a step of 137: a sample of 15 at volume 15, of 3, of 8
// and of 0.
constexpr std::int16_t kSample15 = 14385;
constexpr std::int16_t kSample3 = -10275;
constexpr std::int16_t kSample0 = -16440;

// "Namco 163 audio", the lead, Sound RAM $78-$7F, Waveform, Channel Update, Frequency.
TEST(Namco163Sound, AChannelIsUpdatedEveryFifteenthPresentationFromItsBytesInTheChipRam) {
  Rig zero = finalLap();
  cycles(zero, 14);
  EXPECT_EQ(namco163Of(zero).soundCycle, 14);
  EXPECT_EQ(namco163Of(zero).soundChannel, 0);
  EXPECT_EQ(sound(zero), 0);
  EXPECT_EQ(audioLevel(namco163Of(zero)), 0);
  cycles(zero, 1);  // P15
  EXPECT_EQ(namco163Of(zero).soundCycle, 0);
  EXPECT_EQ(namco163Of(zero).soundChannel, 7);
  EXPECT_EQ(sound(zero), 0);
  EXPECT_EQ(chip(zero, 0x79), 0);
  EXPECT_EQ(chip(zero, 0x7B), 0);
  EXPECT_EQ(chip(zero, 0x7D), 0);

  Rig rig = finalLap();
  squareOnChannelEight(rig);  // P1-P12
  EXPECT_EQ(namco163Of(rig).soundCycle, 12);
  EXPECT_EQ(namco163Of(rig).soundChannel, 0);
  EXPECT_EQ(sound(rig), 0);
  cycles(rig, 2);  // P14
  EXPECT_EQ(namco163Of(rig).soundCycle, 14);
  cycles(rig, 1);  // P15
  EXPECT_EQ(namco163Of(rig).soundCycle, 0);
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  EXPECT_EQ(chip(rig, 0x79), 0);
  EXPECT_EQ(chip(rig, 0x7B), 0x10);
  EXPECT_EQ(chip(rig, 0x7D), 0);
  EXPECT_EQ(sound(rig), kSample15);
  EXPECT_EQ(audioLevel(namco163Of(rig)), kSample15);
  EXPECT_EQ(boardAudioLevel(rig.board), kSample15);
  cycles(rig, 14);  // P29
  EXPECT_EQ(namco163Of(rig).soundCycle, 14);
  EXPECT_EQ(chip(rig, 0x7B), 0x10);
  EXPECT_EQ(sound(rig), kSample15);
  cycles(rig, 1);  // P30
  EXPECT_EQ(chip(rig, 0x7B), 0x20);
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  cycles(rig, 195);  // P225
  EXPECT_EQ(chip(rig, 0x7B), 0xF0);
  EXPECT_EQ(chip(rig, 0x7D), 0);
  EXPECT_EQ(sound(rig), kSample15);
  cycles(rig, 15);  // P240
  EXPECT_EQ(chip(rig, 0x7B), 0);
  EXPECT_EQ(chip(rig, 0x7D), 1);
  EXPECT_EQ(sound(rig), kSample3);
  cycles(rig, 240);  // P480
  EXPECT_EQ(chip(rig, 0x7D), 2);
  EXPECT_EQ(sound(rig), 0);
  cycles(rig, 240);  // P720
  EXPECT_EQ(chip(rig, 0x7D), 3);
  EXPECT_EQ(sound(rig), kSample0);
  cycles(rig, 240);  // P960
  EXPECT_EQ(chip(rig, 0x7D), 0);
  EXPECT_EQ(chip(rig, 0x7B), 0);
  EXPECT_EQ(chip(rig, 0x79), 0);
  EXPECT_EQ(sound(rig), kSample15);
  rig.write(0xF800, 0x7E);  // P961
  rig.write(0x4800, 1);     // P962
  cycles(rig, 13);          // P975
  EXPECT_EQ(chip(rig, 0x7B), 0x10);
  EXPECT_EQ(sound(rig), kSample3);
  rig.write(0xF800, 0x7F);  // P976
  rig.write(0x4800, 0x07);  // P977
  cycles(rig, 13);          // P990
  EXPECT_EQ(chip(rig, 0x7B), 0x20);
  EXPECT_EQ(sound(rig), -4795);

  Rig late = finalLap();
  late.write(0xF800, 0x80);
  late.write(0x4800, 0x3F);
  late.write(0x4800, 0x08);
  late.write(0xF800, 0xF8);
  for (const std::uint8_t byte :
       std::array<std::uint8_t, 7>{0x00, 0x00, 0x10, 0x00, 0xFC, 0x00, 0x00}) {
    late.write(0x4800, byte);
  }
  cycles(late, 3);           // P12-P14
  late.write(0x4800, 0x0F);  // P15
  EXPECT_EQ(namco163Of(late).soundChannel, 7);
  EXPECT_EQ(namco163Of(late).soundCycle, 0);
  EXPECT_EQ(chip(late, 0x7B), 0x10);
  EXPECT_EQ(sound(late), 0);
  EXPECT_EQ(chip(late, 0x7F), 0x0F);
  cycles(late, 15);  // P30
  EXPECT_EQ(sound(late), kSample15);
  EXPECT_EQ(chip(late, 0x7B), 0x20);
}

// "Namco 163 audio", Waveform: "'A' is the address in 4-bit samples, therefore a value of $02
// would be the low 4 bits of address $01"; Sound RAM $7E, $7F; Channel Update: "a waveform value
// of 8 represents the centre voltage".
TEST(Namco163Sound, TheWaveformIsReadInFourBitSamplesFromTheWaveAddressWithEightTheCentre) {
  Rig rig = finalLap();
  rig.write(0xF800, 0x80);  // P1
  rig.write(0x4800, 0x3F);  // P2
  rig.write(0x4800, 0x08);  // P3
  rig.write(0xF800, 0xFE);  // P4
  rig.write(0x4800, 0x00);  // P5: $7E
  rig.write(0x4800, 0x0F);  // P6: $7F
  cycles(rig, 9);           // P15
  EXPECT_EQ(sound(rig), kSample15);
  rig.write(0xF800, 0x7E);  // P16
  rig.write(0x4800, 1);     // P17
  cycles(rig, 13);          // P30
  EXPECT_EQ(sound(rig), kSample3);
  const auto waveAddress = [&rig](std::uint8_t address) {
    rig.write(0x4800, address);
    cycles(rig, 14);
    return sound(rig);
  };
  EXPECT_EQ(waveAddress(2), 0);            // P45: sample 2, 8
  EXPECT_EQ(waveAddress(3), kSample0);     // P60: sample 3, 0
  EXPECT_EQ(waveAddress(4), kSample0);     // P75: byte 2's low nibble, 0
  EXPECT_EQ(waveAddress(0xFE), kSample15);  // P90: byte $7F's low nibble, the volume's 15
  EXPECT_EQ(waveAddress(0xFF), kSample0);  // P105: byte $7F's high nibble, 0
  EXPECT_EQ(waveAddress(2), 0);            // P120
  rig.write(0xF800, 0x7F);                 // P121
  rig.write(0x4800, 0x05);                 // P122
  cycles(rig, 13);                         // P135
  EXPECT_EQ(sound(rig), 0);
  rig.write(0xF800, 0x7E);  // P136
  rig.write(0x4800, 0);     // P137
  cycles(rig, 13);          // P150
  EXPECT_EQ(sound(rig), 4795);
  rig.write(0xF800, 0x7F);  // P151
  rig.write(0x4800, 0x00);  // P152
  cycles(rig, 13);          // P165
  EXPECT_EQ(sound(rig), 0);
  rig.write(0x4800, 0x10);  // P166
  cycles(rig, 14);          // P180
  EXPECT_EQ(sound(rig), 0);
  rig.write(0x4800, 0x1F);  // P181
  cycles(rig, 14);          // P195
  EXPECT_EQ(sound(rig), kSample15);
}

// "Namco 163 audio", Sound RAM $78-$7D, Channel Update: "phase = (phase + freq) % (length <<
// 16)", "The 24-bit phase value will be stored back"; Frequency.
TEST(Namco163Sound, ThePhaseAccumulatesTheEighteenBitFrequencyModuloTheLength) {
  Rig rig = finalLap();
  rig.write(0xF800, 0x82);  // P1
  rig.write(0x4800, 0x0F);  // P2: byte 2, samples 4 and 5 are 15 and 0
  rig.write(0xF800, 0xF8);  // P3
  for (const std::uint8_t byte :
       std::array<std::uint8_t, 8>{0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x0F}) {
    rig.write(0x4800, byte);  // P4-P11
  }
  const auto phase = [&rig] {
    return std::array<std::uint8_t, 3>{chip(rig, 0x7D), chip(rig, 0x7B), chip(rig, 0x79)};
  };
  using Phase = std::array<std::uint8_t, 3>;
  cycles(rig, 4);  // P15
  EXPECT_EQ(phase(), (Phase{0x03, 0xFF, 0xFF}));
  EXPECT_EQ(sound(rig), kSample0);
  cycles(rig, 15);  // P30
  EXPECT_EQ(phase(), (Phase{0x03, 0xFF, 0xFE}));
  cycles(rig, 3810);  // P3840
  EXPECT_EQ(phase(), (Phase{0x03, 0xFF, 0x00}));
  rig.write(0xF800, 0x7C);  // P3841
  rig.write(0x4800, 0x03);  // P3842
  cycles(rig, 13);          // P3855
  EXPECT_EQ(phase(), (Phase{0x07, 0xFE, 0xFF}));
  EXPECT_EQ(sound(rig), kSample0);
  cycles(rig, 15);  // P3870
  EXPECT_EQ(chip(rig, 0x7D), 0x0B);
  rig.write(0xF800, 0x7D);  // P3871
  rig.write(0x4800, 0x80);  // P3872
  cycles(rig, 13);          // P3885
  EXPECT_EQ(phase(), (Phase{0x84, 0xFE, 0xFD}));
  EXPECT_EQ(sound(rig), kSample0);
  rig.write(0xF800, 0x7E);  // P3886
  rig.write(0x4800, 0x7C);  // P3887
  cycles(rig, 13);          // P3900
  EXPECT_EQ(chip(rig, 0x7D), 0x88);
  EXPECT_EQ(sound(rig), kSample15);
  rig.write(0xF800, 0x7C);  // P3901
  rig.write(0x4800, 0xFB);  // P3902
  cycles(rig, 13);          // P3915
  EXPECT_EQ(phase(), (Phase{0x04, 0xFE, 0xFB}));
  EXPECT_EQ(sound(rig), kSample0);
  rig.write(0xF800, 0x78);  // P3916
  rig.write(0x4800, 0x00);  // P3917
  rig.write(0xF800, 0x7A);  // P3918
  rig.write(0x4800, 0x02);  // P3919
  rig.write(0xF800, 0x7C);  // P3920
  rig.write(0x4800, 0xF8);  // P3921
  cycles(rig, 9);           // P3930
  EXPECT_EQ(phase(), (Phase{0x05, 0x00, 0xFB}));
  rig.write(0xF800, 0x78);  // P3931
  rig.write(0x4800, 0x01);  // P3932
  cycles(rig, 13);          // P3945
  EXPECT_EQ(phase(), (Phase{0x05, 0x02, 0xFC}));
}

// "Namco 163 audio", the lead, Sound RAM $7F and its three "When C=" lines, "Note 'C' is
// available on register $7F ONLY", Other Channels, Channel Update and its rate table.
TEST(Namco163Sound, TheChannelsTakeTurnsFromTheEighthDownByTheEnabledCount) {
  Rig rig = finalLap();
  rig.write(0xF800, 0x80);  // P1
  rig.write(0x4800, 0x3F);  // P2
  rig.write(0x4800, 0x08);  // P3
  rig.write(0xF800, 0xF6);  // P4
  rig.write(0x4800, 0x01);  // P5: $76
  rig.write(0x4800, 0x0F);  // P6: $77
  for (int i = 0; i < 7; ++i) rig.write(0x4800, 0x00);  // P7-P13: $78-$7E
  rig.write(0x4800, 0x2F);                              // P14: $7F, C 2
  cycles(rig, 1);                                       // P15
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  EXPECT_EQ(sound(rig), kSample15);
  rig.write(0xF800, 0x6E);  // P16
  rig.write(0x4800, 0x03);  // P17
  rig.write(0xF800, 0x6F);  // P18
  rig.write(0x4800, 0x0F);  // P19
  cycles(rig, 11);          // P30
  const auto next = [&rig](std::uint8_t channel, std::int16_t output) {
    EXPECT_EQ(namco163Of(rig).soundChannel, channel);
    EXPECT_EQ(sound(rig), output);
  };
  next(6, kSample3);
  cycles(rig, 15);  // P45
  next(5, kSample0);
  cycles(rig, 15);  // P60
  next(7, kSample15);
  cycles(rig, 15);  // P75
  EXPECT_EQ(namco163Of(rig).soundChannel, 6);
  cycles(rig, 15);  // P90
  EXPECT_EQ(namco163Of(rig).soundChannel, 5);
  cycles(rig, 15);  // P105
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  rig.write(0xF800, 0x7F);  // P106
  rig.write(0x4800, 0x0F);  // P107: C 0
  cycles(rig, 13);          // P120
  next(7, kSample15);
  cycles(rig, 15);  // P135
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  rig.write(0x4800, 0x7F);  // P136: C 7
  cycles(rig, 14);          // P150
  next(6, kSample3);
  cycles(rig, 15);  // P165
  next(5, kSample0);
  for (std::uint8_t channel = 4;; --channel) {
    cycles(rig, 15);  // P180 to P240
    next(channel, 0);
    if (channel == 0) break;
  }
  cycles(rig, 15);  // P255
  next(7, kSample15);
  rig.write(0xF800, 0x77);  // P256
  rig.write(0x4800, 0x7F);  // P257
  cycles(rig, 13);          // P270
  next(6, kSample3);
  for (std::uint8_t channel = 5;; --channel) {
    cycles(rig, 15);  // P285 to P360
    EXPECT_EQ(namco163Of(rig).soundChannel, channel);
    if (channel == 0) break;
  }
  cycles(rig, 15);  // P375
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  rig.write(0xF800, 0x7F);  // P376
  rig.write(0x4800, 0x1F);  // P377: C 1
  cycles(rig, 13);          // P390
  next(6, kSample3);
  cycles(rig, 15);  // P405
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  cycles(rig, 15);  // P420
  EXPECT_EQ(namco163Of(rig).soundChannel, 6);
  rig.write(0x4800, 0x0F);  // P421: C 0
  cycles(rig, 14);          // P435
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
  cycles(rig, 15);  // P450
  EXPECT_EQ(namco163Of(rig).soundChannel, 7);
}

// "INES Mapper 019", PRG Select 1 / Sound Control: "Halt audio generation", "The internal
// operation … stops and the output becomes 0"; "Namco 163 audio", Sound Enable.
TEST(Namco163Sound, TheHaltStopsTheUnitAndSilencesTheLevel) {
  Rig rig = finalLap();
  squareOnChannelEight(rig);
  cycles(rig, 3);  // P15
  EXPECT_EQ(sound(rig), kSample15);
  cycles(rig, 15);  // P30
  EXPECT_EQ(chip(rig, 0x7B), 0x20);
  rig.write(0xE000, 0x40);  // P31
  EXPECT_TRUE(namco163Of(rig).soundHalted);
  EXPECT_EQ(namco163Of(rig).soundCycle, 1);
  EXPECT_EQ(sound(rig), kSample15);
  EXPECT_EQ(audioLevel(namco163Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  cycles(rig, 30);
  EXPECT_EQ(namco163Of(rig).soundCycle, 1);
  EXPECT_EQ(chip(rig, 0x7B), 0x20);
  EXPECT_EQ(audioLevel(namco163Of(rig)), 0);
  rig.write(0xF800, 0x7E);
  rig.write(0x4800, 1);
  EXPECT_EQ(chip(rig, 0x7E), 1);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{true, 1}));
  rig.write(0xE000, 0x00);
  EXPECT_FALSE(namco163Of(rig).soundHalted);
  EXPECT_EQ(namco163Of(rig).soundCycle, 1);
  EXPECT_EQ(audioLevel(namco163Of(rig)), kSample15);
  cycles(rig, 13);
  EXPECT_EQ(namco163Of(rig).soundCycle, 14);
  cycles(rig, 1);
  EXPECT_EQ(namco163Of(rig).soundCycle, 0);
  EXPECT_EQ(chip(rig, 0x7B), 0x30);
  EXPECT_EQ(sound(rig), kSample3);
  rig.write(0xE000, 0x45);
  EXPECT_TRUE(namco163Of(rig).soundHalted);
  EXPECT_EQ(namco163Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(audioLevel(namco163Of(rig)), 0);
  rig.write(0xE000, 0x05);
  EXPECT_FALSE(namco163Of(rig).soundHalted);
  EXPECT_EQ(audioLevel(namco163Of(rig)), kSample3);
  EXPECT_EQ(audioLevel(Namco163{.soundHalted = true, .soundOutput = 100}), 0);
  EXPECT_EQ(audioLevel(Namco163{.soundOutput = 100}), 100);
  EXPECT_EQ(audioLevel(Namco163{.soundOutput = -100}), -100);
}

// "Namco 163 audio", Mixing and the submapper table; "INES Mapper 019", the submapper table;
// "APU Mixer".
TEST(Namco163Sound, TheLevelIsScaledByTheSubmappersBand) {
  struct Band {
    Rig rig;
    std::int16_t square;
    std::int16_t floor;
  };
  std::vector<Band> bands;
  bands.push_back({finalLap(), 14385, -16440});
  bands.push_back({Rig(markedImage(namcoNes2Header(19, 8, 16, 3), 16, 128)), 8085, -9240});
  bands.push_back({Rig(markedImage(namcoNes2Header(19, 8, 16, 4), 16, 128)), 14385, -16440});
  bands.push_back({Rig(markedImage(namcoNes2Header(19, 8, 16, 5), 16, 128)), 18165, -20760});
  bands.push_back({Rig(markedImage(namcoNes2Header(19, 8, 16, 2), 16, 128)), 0, 0});
  bands.push_back({Rig(markedImage(namcoHeader(19, 8, 16, true), 16, 128), {.submapper = 1}),
                   0, 0});
  for (Band& band : bands) {
    Rig& rig = band.rig;
    squareOnChannelEight(rig);
    cycles(rig, 3);  // P15
    EXPECT_EQ(sound(rig), band.square) << int{rig.c.submapper};
    EXPECT_EQ(audioLevel(namco163Of(rig)), band.square) << int{rig.c.submapper};
    EXPECT_EQ(boardAudioLevel(rig.board), band.square) << int{rig.c.submapper};
    EXPECT_EQ(chip(rig, 0x7B), 0x10);
    EXPECT_EQ(namco163Of(rig).soundChannel, 7);
    rig.write(0xF800, 0x7E);  // P16
    rig.write(0x4800, 3);     // P17
    cycles(rig, 13);          // P30
    EXPECT_EQ(sound(rig), band.floor) << int{rig.c.submapper};
  }
  EXPECT_EQ(apuMix(ApuState{}, 18165), 26239);
  EXPECT_EQ(apuMix(ApuState{}, 14385), 22459);
  EXPECT_EQ(apuMix(ApuState{}, 8085), 16159);
  EXPECT_EQ(apuMix(ApuState{}, -20760), -12686);
  EXPECT_EQ(apuMix(ApuState{}, -16440), -8366);
}

// "Namco 163 audio", Channel Update, Frequency, Mixing; "APU Mixer", the Famicom's stage;
// "Cartridge connector", Comparison. A frame holds the output 16 periods before its instant
// (apuSample in apu.h): frame 0 stands more than 16 periods ahead of the square's rise on
// cycle 60 and is 0; the rise and the fall on cycle 510, twelve periods apart, ring and
// stand in frames 1 to 30, through cycle 1157.
TEST(Namco163Machine, ASquaresLevelEntersAFamicomsOutputAndNotAnNess) {
  ASSERT_EQ(kSquareProgram.size(), 43u);
  Nes m(famicom(squareImage()));
  const auto board = [&m]() -> const Namco163& { return namco163Of(m.state().board); };
  const auto chipByte = [&m](std::size_t i) { return m.state().prgRam[8192 + i]; };
  stepCycles(m, 59);
  EXPECT_EQ(chipByte(0), 0xFF);
  EXPECT_EQ(chipByte(0x7A), 0x10);
  EXPECT_EQ(chipByte(0x7C), 0xFC);
  EXPECT_EQ(chipByte(0x7F), 0x0F);
  EXPECT_EQ(chipByte(0x7B), 0x10);
  EXPECT_EQ(board().soundChannel, 7);
  EXPECT_EQ(board().soundCycle, 14);
  EXPECT_EQ(board().soundOutput, 0);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  EXPECT_EQ(m.state().apu.filter.highPass, 135459241984);
  EXPECT_EQ(m.takeFrames(), (Frames{0}));
  stepCycles(m, 1);  // 60
  EXPECT_EQ(board().soundOutput, 14385);
  EXPECT_EQ(chipByte(0x7B), 0x20);
  EXPECT_EQ(boardAudioLevel(m.state().board), 14385);
  EXPECT_EQ(m.state().apu.filter.highPass, 135490586899);
  stepCycles(m, 449);  // 509
  EXPECT_EQ(boardAudioLevel(m.state().board), 14385);
  EXPECT_EQ(chipByte(0x7D), 1);
  EXPECT_EQ(chipByte(0x7B), 0xF0);
  stepCycles(m, 1);  // 510
  EXPECT_EQ(boardAudioLevel(m.state().board), -16440);
  EXPECT_EQ(chipByte(0x7D), 2);
  EXPECT_EQ(chipByte(0x7B), 0);
  stepCycles(m, 647);  // 1157
  EXPECT_EQ(m.takeFrames(),
            (Frames{0,     0,     0,     0,     1,     -2,    3,      -6,     9,     -15,
                    22,    -32,   44,    -57,   52,    241,   12616,  14722,  13985, 14311,
                    13941, 14149, 13788, 14069, 13555, 14092, 13184,  14116,  -11878, -18495}));

  Nes nes(NesConfig{.rom = squareImage()});
  stepCycles(nes, 560);
  EXPECT_EQ(boardAudioLevel(nes.state().board), -16440);
  stepCycles(nes, 597);
  EXPECT_EQ(nes.takeFrames(), Frames(31, 0));
  EXPECT_EQ(nes.state().apu.filter, ApuFilter{});
}

// The frames depend on the cycles run and not on how the runs are cut or when they are drained;
// a snapshot carries the sound unit with the rest and no reset line reaches it ("Cartridge
// connector", the pin list; "Namco 163 audio", Channel Update).
TEST(Namco163Machine, TwoFamicomsAgreeAndASnapshotCarriesTheSound) {
  Nes a(famicom(squareImage()));
  Nes b(famicom(squareImage()));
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

  Nes c(famicom(squareImage()));
  c.restore(a.state());
  EXPECT_EQ(c.state(), a.state());
  EXPECT_EQ(namco163Of(c.state().board).soundOutput, 14385);
  EXPECT_EQ(namco163Of(c.state().board).soundCycle, 2);
  EXPECT_EQ(namco163Of(c.state().board).soundChannel, 7);
  EXPECT_EQ(boardAudioLevel(c.state().board), boardAudioLevel(a.state().board));
  (void)c.run(kFrame);
  (void)a.run(kFrame);
  EXPECT_EQ(c.state(), a.state());
  EXPECT_EQ(c.takeFrames(), a.takeFrames());
  const Namco163 kept = namco163Of(a.state().board);
  a.reset();
  EXPECT_EQ(namco163Of(a.state().board), kept);
}

// "Namco 163 audio", Channel Update: "The 24-bit phase value will be stored back into
// w[$7D/$7B/$79]"; "INES Mapper 019", the lead: "If there is a battery, then both will be
// battery backed".
TEST(Namco163Machine, ThePhaseBytesMoveTheSaveEveryFrameAChannelPlays) {
  Nes m(NesConfig{.rom = squareImage(true)});
  EXPECT_EQ(m.saveDataSize(), 8320u);
  Keeper keeper;
  m.setSaveObserver(&keeper);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 8320u);
  EXPECT_EQ(keeper.last[8192], 0xFF);
  EXPECT_EQ(keeper.last[8192 + 0x7B], 0xF0);
  EXPECT_EQ(keeper.last[8192 + 0x7D], 3);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 2);
  EXPECT_EQ(keeper.last[8192 + 0x7B], 0);
  EXPECT_EQ(keeper.last[8192 + 0x7D], 0);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 3);
  EXPECT_EQ(keeper.last[8192 + 0x7B], 0x20);
  EXPECT_EQ(m.state().prgRam[0], 0);

  Nes n(NesConfig{.rom = squareImage(false)});
  EXPECT_EQ(n.saveDataSize(), 0u);
  Keeper never;
  n.setSaveObserver(&never);
  for (int frame = 0; frame < 3; ++frame) (void)n.run(kFrame);
  EXPECT_EQ(never.reports, 0);
}

// ---- Namco175Board ----

// "INES Mapper 210", the infoboxes, Banks, Notes; "NES 2.0 submappers", 210; "iNES", Flags 6;
// "NES 2.0", byte 8.
TEST(Namco175Board, BoardForRefusals) {
  const std::string prg =
      "Namco 175 and 340 carry a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
      "header declares ";
  EXPECT_EQ(refusal(namcoHeader(210, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(namcoHeader(210, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(namcoHeader(210, 64, 16)), prg + "1048576 bytes");
  const std::string chr =
      "Namco 175 and 340 carry 8 to 256 KB of CHR ROM in 1 KB banks and no CHR RAM; the header "
      "declares ";
  EXPECT_EQ(refusal(namcoHeader(210, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(210, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(210, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(210, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string ram =
      "Namco 175 carries 2 KB or 8 KB of PRG RAM or none, and Namco 340 none; the cartridge "
      "carries ";
  EXPECT_EQ(refusal(namcoHeader(210, 8, 16), {.prgRamBytes = 4096}), ram + "4096 bytes");
  EXPECT_EQ(refusal(namcoHeader(210, 8, 16), {.prgRamBytes = 16384}), ram + "16384 bytes");
  EXPECT_EQ(refusal(namcoNes2Header(210, 8, 16, 3)), "submapper 3 is not one of mapper 210's");
  EXPECT_EQ(refusal(namcoHeader(210, 8, 16), {.submapper = 15}),
            "submapper 15 is not one of mapper 210's");
  const Header battery = namcoHeader(210, 8, 16, true, true);
  const std::string single =
      "Namco 175 has no single-screen wiring; a solder pad fixes horizontal or vertical";
  EXPECT_EQ(refusal(battery, {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(battery, {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(battery, {.mirroring = Mirroring::FourScreen}),
            "Namco 175 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader({.prgUnits = 8,
                                .chrUnits = 16,
                                .mapper = 210,
                                .battery = true,
                                .alternativeNametables = true})),
            "Namco 175 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(refusal(namcoHeader(210, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "Namco 340 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 16, .mapper = 210, .alternativeNametables = true})),
            "Namco 340 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(refusal(namcoHeader(210, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}),
            "(accepted)");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("75 (VRC1), 76 (NAMCOT-3446), 77 (Irem 74161), "
                         "78 (Holy Diver, Cosmo Carrier), 80 (X1-005), 82 (X1-017), 85 (VRC7), "
                         "86 (JF-13), 87 (J87), "
                         "88 (Namco 108, 128 KB CHR), 89 (Sunsoft-2, Sunsoft-3 board), "
                         "92 (JF-17, the bank at $C000), 93 (Sunsoft-2, Sunsoft-3R board), "
                         "95 (NAMCOT-3425), 97 (TAM-S1), 105 (NES-EVENT)"),
            std::string::npos)
      << unbuilt;
  EXPECT_NE(unbuilt.find("206 (Namco 108), 207 (X1-005, Fudou Myouou Den), "
                         "210 (Namco 175, Namco 340)"),
            std::string::npos)
      << unbuilt;
}

// "INES Mapper 210", the infoboxes, the game lists; "iNES", bytes 4, 5, 6 and 8; "NES 2.0",
// bytes 8 and 10.
TEST(Namco175Board, BoardForAcceptsEveryShape) {
  expectNamco175Accepted(namcoHeader(210, 8, 16, true));
  expectNamco175Accepted(namcoHeader(210, 32, 16, true, true));
  expectNamco175Accepted(namcoHeader(210, 16, 32));
  expectNamco175Accepted(namcoHeader(210, 16, 16, true));
  expectNamco175Accepted(namcoHeader(210, 1, 1));
  expectNamco175Accepted(namcoHeader(210, 32, 16, true, true), {.prgRamBytes = 2048});
  expectNamco175Accepted(namcoHeader(210, 32, 16, true, true), {.prgRamBytes = 0});
  expectNamco175Accepted(namcoHeader(210, 8, 16), {.prgRamBytes = 2048});
  expectNamco175Accepted(namcoHeader(210, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  expectNamco175Accepted(namcoHeader(210, 8, 16), {.mirroring = Mirroring::Vertical});
  expectNamco175Accepted(namcoHeader(210, 8, 16, true, true),
                         {.mirroring = Mirroring::Horizontal});
  expectNamco175Accepted(namcoNes2Header(210, 8, 16, 1));
  expectNamco175Accepted(namcoNes2Header(210, 8, 16, 2));
  expectNamco175Accepted(namcoNes2Header(210, 8, 16, 1, 0, 5, true));
  expectNamco175Accepted(namcoNes2Header(210, 32, 16, 1, 0, 7, true));
  expectNamco175Accepted(namcoNes2Header(210, 8, 16, 0, 7));

  const Cartridge circuit = cartridgeOf(namcoHeader(210, 32, 16, true, true));
  EXPECT_EQ(circuit.mapper, 210);
  EXPECT_EQ(circuit.submapper, 0);
  EXPECT_EQ(circuit.prgRom.size(), 524288u);
  EXPECT_EQ(circuit.chrRom.size(), 131072u);
  EXPECT_EQ(circuit.chrRamBytes, 0u);
  EXPECT_EQ(circuit.prgRamBytes, 8192u);
  EXPECT_TRUE(circuit.battery);
  EXPECT_EQ(circuit.mirroring, Mirroring::Vertical);
  const Cartridge famista = cartridgeOf(namcoHeader(210, 8, 16, true));
  EXPECT_EQ(famista.prgRom.size(), 131072u);
  EXPECT_EQ(famista.chrRom.size(), 131072u);
  EXPECT_EQ(famista.chrRamBytes, 0u);
  EXPECT_EQ(famista.prgRamBytes, 8192u);
  EXPECT_FALSE(famista.battery);
  EXPECT_EQ(famista.mirroring, Mirroring::Vertical);
  const Cartridge retagged = cartridgeOf(namcoHeader(19, 8, 16, true), {.mapper = 210});
  EXPECT_EQ(retagged.mapper, 210);
  EXPECT_EQ(retagged.prgRamBytes, 8192u);
  const Cartridge row = cartridgeOf(namcoHeader(19, 8, 16, true),
                                    {.mapper = 210, .submapper = 1, .prgRamBytes = 2048});
  EXPECT_EQ(row.submapper, 1);
  EXPECT_EQ(row.prgRamBytes, 2048u);
}

// "INES Mapper 210", Banks, Registers, PRG Select 1; every register 0 at power-on, a value
// the page does not state.
TEST(Namco175Board, PowerOnMapsBankZeroUnderTheFixedLastWithTheWindowClosed) {
  const Namco175 zero{};
  for (const std::uint8_t bank : zero.chrBanks) EXPECT_EQ(bank, 0);
  for (const std::uint8_t bank : zero.prgBanks) EXPECT_EQ(bank, 0);
  EXPECT_EQ(zero.arrangement, 0);
  EXPECT_FALSE(zero.prgRamEnabled);

  Rig rig = famista91();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  for (const std::uint16_t address :
       std::array<std::uint16_t, 6>{0x6000, 0x7FFF, 0x4800, 0x5000, 0x5800, 0x3FFF}) {
    EXPECT_EQ(rig.read(address), (CpuAnswer{false, 0x5A})) << address;
  }
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.prgRam.size(), 8192u);
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x1C00), 0);
  EXPECT_FALSE(rig.ppuRead(0x0000).second.ciramEnable);
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_FALSE(answered);
    EXPECT_EQ(pins.data, 0x5A);
    EXPECT_TRUE(pins.ciramEnable);
    EXPECT_FALSE(pins.ciramA10);
  }
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_FALSE(irqAsserted(namco175Of(rig)));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(namco175Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig circuit = familyCircuit();
  EXPECT_EQ(circuit.read(0xE000), (CpuAnswer{true, 63}));
  EXPECT_EQ(circuit.read(0xFFF0), (CpuAnswer{true, 0xC0}));
  EXPECT_EQ(circuit.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(circuit.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(circuit.write(0x6000, 1));
  EXPECT_EQ(circuit.prgRam[0], 0);
  EXPECT_EQ(lines(circuit), kVerticalLines);
  EXPECT_EQ(boardMirroring(circuit.board, circuit.c), Mirroring::Vertical);

  Rig dream = dreamMaster();
  EXPECT_EQ(boardMirroring(dream.board, dream.c), Mirroring::SingleScreenLower);
  EXPECT_EQ(dream.read(0xE000), (CpuAnswer{true, 31}));
}

// "INES Mapper 210", Banks, Registers, PRG Select 1, 2 and 3; "Mirroring", Memory Mirroring.
TEST(Namco175Board, ThePrgSelectsBankEightKilobytesUnderTheFixedLastInTwelveRangesOfEightHundred) {
  Rig rig = famista91();
  rig.write(0xE000, 5);
  EXPECT_EQ(namco175Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  rig.write(0xE800, 6);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xF9}));
  rig.write(0xF000, 7);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xF8}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  rig.write(0xE000, 0xFF);
  EXPECT_EQ(namco175Of(rig).prgBanks[0], 63);
  EXPECT_EQ(namco175Of(rig).arrangement, 3);
  EXPECT_EQ(rig.read(0x8000).second, 15);
  rig.write(0xE000, 0x11);
  EXPECT_EQ(namco175Of(rig).prgBanks[0], 17);
  EXPECT_EQ(namco175Of(rig).arrangement, 0);
  EXPECT_EQ(rig.read(0x8000).second, 1);
  rig.write(0xE800, 0xFF);
  EXPECT_EQ(namco175Of(rig).prgBanks[1], 63);
  EXPECT_EQ(rig.read(0xA000).second, 15);
  rig.write(0xF000, 0xFF);
  EXPECT_EQ(namco175Of(rig).prgBanks[2], 63);
  EXPECT_EQ(rig.read(0xC000).second, 15);
  rig.write(0xE7FF, 2);
  EXPECT_EQ(namco175Of(rig).prgBanks[0], 2);
  rig.write(0xEFFF, 3);
  EXPECT_EQ(namco175Of(rig).prgBanks[1], 3);
  rig.write(0xF7FF, 4);
  EXPECT_EQ(namco175Of(rig).prgBanks[2], 4);
  EXPECT_TRUE(rig.write(0xF800, 5));
  EXPECT_TRUE(rig.write(0xFFFF, 6));
  EXPECT_EQ(namco175Of(rig).prgBanks, (std::array<std::uint8_t, 3>{2, 3, 4}));
  const Namco175 before = namco175Of(rig);
  for (const std::uint16_t address : std::array<std::uint16_t, 3>{0xC800, 0xD000, 0xDFFF}) {
    EXPECT_TRUE(rig.write(address, 7)) << address;
    EXPECT_EQ(namco175Of(rig), before) << address;
  }

  Rig circuit = familyCircuit();
  circuit.write(0xE000, 0x3F);
  EXPECT_EQ(circuit.read(0x8000).second, 63);
  EXPECT_EQ(circuit.read(0x9FF0).second, 0xC0);
  circuit.write(0xE000, 0x7F);
  EXPECT_EQ(circuit.read(0x8000).second, 63);
  circuit.write(0xE000, 0x40);
  EXPECT_EQ(circuit.read(0x8000).second, 0);

  Rig smallest(markedImage(namcoHeader(210, 1, 1), 2, 8));
  EXPECT_EQ(smallest.read(0x8000).second, 0);
  EXPECT_EQ(smallest.read(0xA000).second, 0);
  EXPECT_EQ(smallest.read(0xC000).second, 0);
  EXPECT_EQ(smallest.read(0xE000).second, 1);
  smallest.write(0xE000, 1);
  EXPECT_EQ(smallest.read(0x8000).second, 1);
  smallest.write(0xE800, 3);
  EXPECT_EQ(smallest.read(0xA000).second, 1);
  smallest.write(0xF000, 2);
  EXPECT_EQ(smallest.read(0xC000).second, 0);
}

// "INES Mapper 210", PRG Select 1's four values, the infoboxes, Notes; "NES 2.0 submappers",
// 210: 0, 1, 2; "Mirroring", Vertical, Horizontal, Single-Screen; "Cartridge connector", CIRAM
// A10 and /CE.
TEST(Namco175Board, TheThreeFortySelectsTheArrangementAndTheOneSeventyFiveKeepsItsSolderPad) {
  Rig rig = famista91();
  rig.write(0xE000, 0x00);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  rig.write(0xE000, 0x40);
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0xE000, 0x80);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  rig.write(0xE000, 0xC0);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(namco175Of(rig).arrangement, 3);
  {
    const auto [answered, pins] = rig.ppuRead(0x3000);
    EXPECT_FALSE(answered);
    EXPECT_EQ(pins.data, 0x5A);
    EXPECT_TRUE(pins.ciramEnable);
    EXPECT_FALSE(pins.ciramA10);
  }
  EXPECT_TRUE(rig.ppuRead(0x3800).second.ciramA10);
  rig.write(0xE7FF, 0x45);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(namco175Of(rig).prgBanks[0], 5);
  rig.write(0xE800, 0xC0);
  rig.write(0xF000, 0xC0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);

  Rig dream = dreamMaster();
  EXPECT_EQ(boardMirroring(dream.board, dream.c), Mirroring::SingleScreenLower);
  dream.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(dream.board, dream.c), Mirroring::Vertical);

  Rig circuit = familyCircuit();
  EXPECT_EQ(lines(circuit), kVerticalLines);
  EXPECT_EQ(boardMirroring(circuit.board, circuit.c), Mirroring::Vertical);
  circuit.write(0xE000, 0xC0);
  EXPECT_EQ(namco175Of(circuit).arrangement, 3);
  EXPECT_EQ(lines(circuit), kVerticalLines);
  EXPECT_EQ(boardMirroring(circuit.board, circuit.c), Mirroring::Vertical);
  circuit.write(0xE000, 0x00);
  EXPECT_EQ(boardMirroring(circuit.board, circuit.c), Mirroring::Vertical);

  Rig pad(markedImage(namcoHeader(210, 32, 16, false, true), 64, 128));
  EXPECT_EQ(lines(pad), kHorizontalLines);
  EXPECT_EQ(boardMirroring(pad.board, pad.c), Mirroring::Horizontal);
  for (const std::uint8_t value : std::array<std::uint8_t, 2>{0x40, 0x80}) {
    pad.write(0xE000, value);
    EXPECT_EQ(lines(pad), kHorizontalLines);
    EXPECT_EQ(boardMirroring(pad.board, pad.c), Mirroring::Horizontal);
  }

  Rig named175 = n175();
  EXPECT_EQ(boardMirroring(named175.board, named175.c), Mirroring::Horizontal);
  named175.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(named175.board, named175.c), Mirroring::Horizontal);
  Rig named340 = n340();
  EXPECT_EQ(boardMirroring(named340.board, named340.c), Mirroring::SingleScreenLower);
  named340.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(named340.board, named340.c), Mirroring::Vertical);
  Rig ramNamed(markedImage(namcoNes2Header(210, 8, 16, 0, 7), 16, 128));
  ramNamed.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(ramNamed.board, ramNamed.c), Mirroring::Horizontal);
  Rig noRam(markedImage(namcoNes2Header(210, 8, 16, 0), 16, 128));
  noRam.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(noRam.board, noRam.c), Mirroring::Vertical);
  Rig overridden(markedImage(namcoHeader(210, 8, 16, true, true), 16, 128), {.battery = false});
  overridden.write(0xE000, 0x40);
  EXPECT_EQ(boardMirroring(overridden.board, overridden.c), Mirroring::Vertical);
  overridden.write(0xE000, 0x00);
  EXPECT_EQ(boardMirroring(overridden.board, overridden.c), Mirroring::SingleScreenLower);
}

// "INES Mapper 210", CHR Select and its table, Registers, Notes, the comparison table's "ROM
// nametables No".
TEST(Namco175Board, TheEightRegistersSelectOneKilobyteChrRomBanksAndTheOneSixtyThreesWritesLandNowhere) {
  Rig rig = famista91();
  rig.write(0x8000, 5);
  EXPECT_EQ(namco175Of(rig).chrBanks[0], 5);
  EXPECT_EQ(rig.chr(0x0000), 5);
  EXPECT_EQ(rig.chr(0x03FF), 0xFA);
  rig.write(0x8800, 6);
  EXPECT_EQ(rig.chr(0x0400), 6);
  rig.write(0x9000, 7);
  EXPECT_EQ(rig.chr(0x0800), 7);
  rig.write(0x9800, 8);
  EXPECT_EQ(rig.chr(0x0C00), 8);
  rig.write(0xA000, 9);
  EXPECT_EQ(rig.chr(0x1000), 9);
  rig.write(0xA800, 10);
  EXPECT_EQ(rig.chr(0x1400), 10);
  rig.write(0xB000, 11);
  EXPECT_EQ(rig.chr(0x1800), 11);
  rig.write(0xB800, 12);
  EXPECT_EQ(rig.chr(0x1C00), 12);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{5, 6, 7, 8, 9, 10, 11, 12}));
  rig.write(0x87FF, 1);
  EXPECT_EQ(namco175Of(rig).chrBanks[0], 1);
  rig.write(0xBFFF, 2);
  EXPECT_EQ(namco175Of(rig).chrBanks[7], 2);
  rig.write(0x8000, 0x85);
  EXPECT_EQ(rig.chr(0x0000), 5);
  rig.write(0x8000, 0xFF);
  EXPECT_EQ(rig.chr(0x0000), 0x7F);
  EXPECT_EQ(rig.chr(0x03FF), 0x80);
  rig.write(0x8000, 0xE0);
  EXPECT_EQ(rig.chr(0x0000), 0x60);
  EXPECT_FALSE(rig.ppuRead(0x0000).second.ciramEnable);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 9).first);
  EXPECT_EQ(rig.chr(0x0000), 0x60);
  EXPECT_FALSE(rig.present(0x0000).ciramEnable);
  const std::array<std::uint8_t, 8> banks{0xE0, 6, 7, 8, 9, 10, 11, 2};
  EXPECT_EQ(namco175Of(rig).chrBanks, banks);
  for (const auto& [address, value] : std::array<std::pair<std::uint16_t, std::uint8_t>, 4>{
           {{0xC000, 0xE0}, {0xC800, 0xE1}, {0xD000, 1}, {0xD800, 1}}}) {
    EXPECT_TRUE(rig.write(address, value)) << address;
    EXPECT_EQ(namco175Of(rig).chrBanks, banks) << address;
    EXPECT_FALSE(namco175Of(rig).prgRamEnabled) << address;
  }
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_FALSE(answered);
    EXPECT_EQ(pins.data, 0x5A);
    EXPECT_TRUE(pins.ciramEnable);
  }
  const std::array<std::uint8_t, 3> prg = namco175Of(rig).prgBanks;
  rig.write(0xF800, 0x80);
  rig.write(0x4800, 1);
  EXPECT_EQ(namco175Of(rig).prgBanks, prg);
  EXPECT_EQ(rig.read(0x4800), (CpuAnswer{false, 0x5A}));

  Rig dream = dreamMaster();
  dream.write(0x8000, 0xFF);
  EXPECT_EQ(dream.chr(0x0000), 0xFF);
  EXPECT_EQ(dream.chr(0x0001), 0);
  EXPECT_EQ(dream.chr(0x03FF), 0);
  dream.write(0xB800, 0xE0);
  EXPECT_EQ(dream.chr(0x1C00), 0xE0);

  Rig circuit = familyCircuit();
  circuit.write(0xC000, 0xE1);
  EXPECT_TRUE(namco175Of(circuit).prgRamEnabled);
  EXPECT_EQ(namco175Of(circuit).chrBanks, (std::array<std::uint8_t, 8>{}));
}

// "INES Mapper 210", Banks: "mirrored if smaller than 8 KB (Namco 175 only)", External PRG RAM
// enable, Notes on Family Circuit '91.
TEST(Namco175Board, TheRamEnableOpensTheWindowOnTheOneSeventyFiveAlone) {
  Rig rig = familyCircuit();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  rig.write(0xC000, 1);
  EXPECT_TRUE(namco175Of(rig).prgRamEnabled);
  EXPECT_TRUE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 1);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 1}));
  rig.write(0x7FFF, 2);
  EXPECT_EQ(rig.prgRam[0x1FFF], 2);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 2}));
  EXPECT_EQ(rig.read(0x6800), (CpuAnswer{true, 0}));
  rig.write(0xC7FF, 0);
  EXPECT_FALSE(namco175Of(rig).prgRamEnabled);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 9));
  EXPECT_EQ(rig.prgRam[0], 1);
  rig.write(0xC000, 0xFE);
  EXPECT_FALSE(namco175Of(rig).prgRamEnabled);
  rig.write(0xC000, 0xFF);
  EXPECT_TRUE(namco175Of(rig).prgRamEnabled);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 1}));
  EXPECT_TRUE(rig.write(0xC800, 0));
  EXPECT_TRUE(namco175Of(rig).prgRamEnabled);

  Rig small = familyCircuitRam();
  small.write(0xC000, 1);
  small.write(0x6000, 7);
  EXPECT_EQ(small.prgRam[0], 7);
  for (const std::uint16_t address : std::array<std::uint16_t, 3>{0x6800, 0x7000, 0x7800}) {
    EXPECT_EQ(small.read(address), (CpuAnswer{true, 7})) << address;
  }
  small.write(0x77FF, 8);
  EXPECT_EQ(small.prgRam[0x7FF], 8);
  EXPECT_EQ(small.read(0x6FFF), (CpuAnswer{true, 8}));
  EXPECT_EQ(small.prgRam.size(), 2048u);

  Rig three40 = famista91();
  EXPECT_TRUE(three40.write(0xC000, 1));
  EXPECT_FALSE(namco175Of(three40).prgRamEnabled);
  EXPECT_EQ(three40.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(three40.write(0x6000, 1));
  EXPECT_EQ(three40.prgRam[0], 0);

  Rig none(markedImage(namcoHeader(210, 8, 16, true, true), 16, 128), {.prgRamBytes = 0});
  none.write(0xC000, 1);
  EXPECT_TRUE(namco175Of(none).prgRamEnabled);
  EXPECT_EQ(none.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(none.write(0x6000, 1));

  Rig named = n175();
  named.write(0xC000, 1);
  EXPECT_TRUE(namco175Of(named).prgRamEnabled);
  EXPECT_EQ(named.prgRam.size(), 0u);
  EXPECT_EQ(named.read(0x6000), (CpuAnswer{false, 0x5A}));
}

TEST(Namco175Board, TheBoardIsAValue) {
  EXPECT_EQ(Namco175{}, Namco175{});
  EXPECT_NE(Namco175{.chrBanks = {1}}, Namco175{});
  EXPECT_NE((Namco175{.prgBanks = {0, 0, 1}}), Namco175{});
  EXPECT_NE(Namco175{.arrangement = 1}, Namco175{});
  EXPECT_NE(Namco175{.prgRamEnabled = true}, Namco175{});
  Namco175 last{};
  last.chrBanks[7] = 1;
  EXPECT_NE(last, Namco175{});
  EXPECT_FALSE(irqAsserted(Namco175{}));
  EXPECT_EQ(audioLevel(Namco175{}), 0);
  Rig rig = famista91();
  rig.write(0xE000, 0x45);
  rig.write(0xB800, 3);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(namco175Of(copy).prgBanks[0], 5);
  EXPECT_EQ(namco175Of(copy).arrangement, 1);
  EXPECT_EQ(namco175Of(copy).chrBanks[7], 3);
}

// ---- Namco108Board: the rewired boards ----

// "INES Mapper 076"; "INES Mapper 088"; "INES Mapper 095"; "INES Mapper 206", the infobox and
// Variants; "iNES", bytes 4, 5, 6 and 8.
TEST(Namco108Board, BoardForRefusesAndAcceptsTheThreeRewiredBoards) {
  EXPECT_EQ(refusal(namcoHeader(76, 8, 32)),
            "NAMCOT-3446 (mapper 76) carries 8 to 128 KB of CHR ROM in 2 KB banks and no CHR RAM; "
            "the header declares 262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(76, 8, 0)),
            "NAMCOT-3446 (mapper 76) carries 8 to 128 KB of CHR ROM in 2 KB banks and no CHR RAM; "
            "the header declares 0 bytes of CHR ROM and 8192 of CHR RAM");
  const std::string chr88 =
      "mapper 88's board carries 8 to 128 KB of CHR ROM, PPU A12 as the ROM's A16, and no CHR "
      "RAM; the header declares ";
  EXPECT_EQ(refusal(namcoHeader(88, 8, 32)), chr88 + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(88, 8, 3)), chr88 + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(95, 8, 16)),
            "NAMCOT-3425 (mapper 95) carries 8 to 64 KB of CHR ROM in 2 KB and 1 KB banks and no "
            "CHR RAM; the header declares 131072 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(namcoHeader(76, 16, 16)),
            "Namco 108 carries a power of two from 16 KB to 128 KB of PRG ROM in 8 KB banks; the "
            "header declares 262144 bytes");
  EXPECT_EQ(refusal(namcoHeader(88, 8, 16), {.prgRamBytes = 2048}),
            "Namco 108 carries no PRG RAM; the header declares 2048 bytes");
  const std::string single =
      "Namco 108 has no single-screen wiring; a solder pad fixes horizontal or vertical, or the "
      "board carries four screens of its own RAM";
  EXPECT_EQ(refusal(namcoHeader(76, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), single);
  EXPECT_EQ(refusal(namcoHeader(88, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), single);
  EXPECT_EQ(refusal(namcoHeader(95, 8, 4), {.mirroring = Mirroring::SingleScreenLower}),
            "NAMCOT-3425's nametables follow its CHR bank registers, not a single-screen value in "
            "the config");
  const std::string fourScreen =
      "NAMCOT-3425 has no four-screen RAM; its CHR bank registers select the nametables";
  EXPECT_EQ(refusal(namcoHeader(95, 8, 4), {.mirroring = Mirroring::FourScreen}), fourScreen);
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 4, .mapper = 95, .alternativeNametables = true})),
            fourScreen);
  EXPECT_EQ(refusal(namcoHeader(76, 8, 16), {.submapper = 1}),
            "no submapper of mapper 76 is defined; the header names 1");
  EXPECT_EQ(refusal(namcoHeader(88, 8, 16), {.submapper = 1}),
            "no submapper of mapper 88 is defined; the header names 1");
  EXPECT_EQ(refusal(namcoNes2Header(95, 8, 4, 2)),
            "no submapper of mapper 95 is defined; the header names 2");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_NE(unbuilt.find("75 (VRC1), 76 (NAMCOT-3446), 77 (Irem 74161), "
                         "78 (Holy Diver, Cosmo Carrier), 80 (X1-005), 82 (X1-017), 85 (VRC7), "
                         "86 (JF-13), 87 (J87), "
                         "88 (Namco 108, 128 KB CHR), 89 (Sunsoft-2, Sunsoft-3 board), "
                         "92 (JF-17, the bank at $C000), 93 (Sunsoft-2, Sunsoft-3R board), "
                         "95 (NAMCOT-3425), 97 (TAM-S1), 105 (NES-EVENT)"),
            std::string::npos)
      << unbuilt;

  expectNamco108Accepted(namcoHeader(76, 8, 16, true));
  expectNamco108Accepted(namcoHeader(88, 8, 16, true));
  expectNamco108Accepted(namcoHeader(88, 8, 8, true));
  expectNamco108Accepted(inesHeader({.prgUnits = 8,
                                     .chrUnits = 16,
                                     .mapper = 88,
                                     .verticalMirroring = true,
                                     .alternativeNametables = true}));
  expectNamco108Accepted(namcoHeader(95, 8, 4, true));
  expectNamco108Accepted(namcoHeader(95, 8, 8));
  expectNamco108Accepted(namcoHeader(76, 1, 1));
  expectNamco108Accepted(namcoHeader(88, 1, 1));
  expectNamco108Accepted(namcoHeader(95, 1, 1));
  expectNamco108Accepted(namcoHeader(95, 8, 4), {.mirroring = Mirroring::Horizontal});
  expectNamco108Accepted(namcoHeader(76, 8, 16), {.mirroring = Mirroring::FourScreen});
  const Cartridge megamiOne = cartridgeOf(namcoHeader(76, 8, 16, true));
  EXPECT_EQ(megamiOne.mapper, 76);
  EXPECT_EQ(megamiOne.submapper, 0);
  EXPECT_EQ(megamiOne.prgRom.size(), 131072u);
  EXPECT_EQ(megamiOne.chrRom.size(), 131072u);
  EXPECT_EQ(megamiOne.chrRamBytes, 0u);
  EXPECT_EQ(megamiOne.prgRamBytes, 8192u);
  EXPECT_FALSE(megamiOne.battery);
  EXPECT_EQ(megamiOne.mirroring, Mirroring::Vertical);
}

// "INES Mapper 076", Registers, CHR Setup, PRG Setup; "INES Mapper 206", Variants, Bank data;
// "Mirroring", Memory Mirroring.
TEST(Namco108Board, Namcot3446BanksTheChrInTwoKilobytesFromTheFourOneKilobyteRegisters) {
  Rig rig = megamiTensei();
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{0, 1, 0, 1, 0, 1, 0, 1}));
  rig.write(0x8000, 2);
  rig.write(0x8001, 5);
  EXPECT_EQ(namco108Of(rig).banks[2], 5);
  EXPECT_EQ(rig.chr(0x0000), 10);
  EXPECT_EQ(rig.chr(0x0400), 11);
  EXPECT_EQ(rig.chr(0x03FF), 0xF5);
  EXPECT_EQ(rig.chr(0x07FF), 0xF4);
  rig.write(0x8000, 3);
  rig.write(0x8001, 6);
  EXPECT_EQ(rig.chr(0x0800), 12);
  EXPECT_EQ(rig.chr(0x0C00), 13);
  rig.write(0x8000, 4);
  rig.write(0x8001, 7);
  EXPECT_EQ(rig.chr(0x1000), 14);
  EXPECT_EQ(rig.chr(0x1400), 15);
  rig.write(0x8000, 5);
  rig.write(0x8001, 63);
  EXPECT_EQ(rig.chr(0x1800), 126);
  EXPECT_EQ(rig.chr(0x1C00), 127);
  rig.write(0x8001, 0xFF);
  EXPECT_EQ(namco108Of(rig).banks[5], 63);
  EXPECT_EQ(rig.chr(0x1800), 126);
  rig.write(0x8000, 0);
  rig.write(0x8001, 0x3E);
  EXPECT_EQ(namco108Of(rig).banks[0], 0x3E);
  EXPECT_EQ(rig.chr(0x0000), 10);
  rig.write(0x8000, 1);
  rig.write(0x8001, 0x3E);
  EXPECT_EQ(rig.chr(0x0800), 12);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{10, 11, 12, 13, 14, 15, 126, 127}));
  rig.write(0x8000, 6);
  rig.write(0x8001, 3);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 3}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 9).first);
  EXPECT_EQ(rig.chr(0x0000), 10);
  const Namco108 before = namco108Of(rig);
  (void)rig.present(0x0000);
  EXPECT_EQ(namco108Of(rig), before);

  Rig small(markedImage(namcoHeader(76, 8, 2, true), 16, 16));
  small.write(0x8000, 2);
  small.write(0x8001, 9);
  EXPECT_EQ(small.chr(0x0000), 2);
  EXPECT_EQ(small.chr(0x0400), 3);
}

// "INES Mapper 088"; "INES Mapper 206", Variants, the infobox's "Fixed H/V, or 4"; "Mirroring",
// Memory Mirroring.
TEST(Namco108Board, Mapper88TakesPpuA12AsChrA16) {
  Rig rig = quinty();
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x0800), 0);
  EXPECT_EQ(rig.chr(0x0C00), 1);
  EXPECT_EQ(rig.chr(0x1000), 64);
  EXPECT_EQ(rig.chr(0x1001), 0);
  EXPECT_EQ(rig.chr(0x13FF), 0xBF);
  EXPECT_EQ(rig.chr(0x1400), 64);
  EXPECT_EQ(rig.chr(0x1800), 64);
  EXPECT_EQ(rig.chr(0x1C00), 64);
  rig.write(0x8000, 2);
  rig.write(0x8001, 5);
  EXPECT_EQ(rig.chr(0x1000), 69);
  EXPECT_EQ(rig.chr(0x13FF), 0xBA);
  rig.write(0x8000, 5);
  rig.write(0x8001, 0x3F);
  EXPECT_EQ(rig.chr(0x1C00), 127);
  rig.write(0x8000, 0);
  rig.write(0x8001, 4);
  EXPECT_EQ(rig.chr(0x0000), 4);
  EXPECT_EQ(rig.chr(0x0400), 5);
  rig.write(0x8000, 0);
  rig.write(0x8001, 0x3E);
  EXPECT_EQ(rig.chr(0x0000), 62);
  EXPECT_EQ(rig.chr(0x0400), 63);
  rig.write(0x8000, 1);
  rig.write(0x8001, 0x3E);
  EXPECT_EQ(rig.chr(0x0800), 62);
  EXPECT_EQ(windows(rig), (std::array<std::uint8_t, 8>{62, 63, 62, 63, 69, 64, 64, 127}));
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));

  Rig small = dragonBusterTwo();
  EXPECT_EQ(small.chr(0x1000), 0);
  small.write(0x8000, 2);
  small.write(0x8001, 5);
  EXPECT_EQ(small.chr(0x1000), 5);
  small.write(0x8000, 0);
  small.write(0x8001, 4);
  EXPECT_EQ(small.chr(0x0000), 4);
  EXPECT_EQ(small.chr(0x0400), 5);
  EXPECT_EQ(windows(small), (std::array<std::uint8_t, 8>{4, 5, 0, 1, 5, 0, 0, 0}));

  Rig devil = devilMan();
  EXPECT_EQ(boardMirroring(devil.board, devil.c), Mirroring::FourScreen);
  {
    const auto [answered, pins] = devil.ppuRead(0x2000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_FALSE(pins.ciramA10);
  }
  devil.ppuWrite(0x2000, 0x42);
  EXPECT_EQ(namco108Of(devil).fourScreenRam[0], 0x42);
  {
    const auto [answered, pins] = devil.ppuRead(0x3000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0x42);
  }
  EXPECT_EQ(devil.chr(0x1000), 64);
}

// "INES Mapper 095", Bank select, Bank data, the pseudocode, "Only horizontal mirroring and
// 1-screen mirroring are possible"; "INES Mapper 206", Variants; "Cartridge connector", CIRAM A10
// and /CE; "Mirroring", Single-Screen.
TEST(Namco108Board, Namcot3425DrivesCiramA10FromEachTwoKilobyteRegistersBitFive) {
  Rig rig = dragonBuster();
  const auto a10 = [&rig](std::uint16_t address) {
    const auto [answered, pins] = rig.ppuRead(address);
    EXPECT_FALSE(answered) << address;
    EXPECT_EQ(pins.data, 0x5A) << address;
    EXPECT_TRUE(pins.ciramEnable) << address;
    return pins.ciramA10;
  };
  for (const std::uint16_t address :
       std::array<std::uint16_t, 4>{0x2000, 0x2400, 0x2800, 0x2C00}) {
    EXPECT_FALSE(a10(address)) << address;
  }
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  rig.write(0x8000, 1);
  rig.write(0x8001, 0x20);
  EXPECT_EQ(namco108Of(rig).banks[1], 0x20);
  EXPECT_TRUE(a10(0x2800));
  EXPECT_TRUE(a10(0x2C00));
  EXPECT_FALSE(a10(0x2000));
  EXPECT_FALSE(a10(0x2400));
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(rig.chr(0x0800), 0);
  EXPECT_EQ(rig.chr(0x0C00), 1);
  rig.write(0x8000, 0);
  rig.write(0x8001, 0x22);
  EXPECT_EQ(namco108Of(rig).banks[0], 0x22);
  EXPECT_TRUE(a10(0x2000));
  EXPECT_TRUE(a10(0x2400));
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  EXPECT_EQ(rig.chr(0x0000), 2);
  EXPECT_EQ(rig.chr(0x0400), 3);
  rig.write(0x8000, 1);
  rig.write(0x8001, 0x02);
  EXPECT_EQ(lines(rig), (Lines{true, true, false, false}));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  rig.write(0x8000, 0);
  rig.write(0x8001, 0x02);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  rig.write(0x8000, 2);
  rig.write(0x8001, 0x20);
  EXPECT_TRUE(a10(0x3000));
  EXPECT_TRUE(a10(0x33FF));
  EXPECT_FALSE(a10(0x3400));
  EXPECT_EQ(rig.chr(0x1000), 0);
  {
    const PpuPins pins = rig.present(0x3000);
    EXPECT_TRUE(pins.ciramEnable);
    EXPECT_TRUE(pins.ciramA10);
  }
  EXPECT_FALSE(rig.present(0x2000).ciramA10);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));

  Rig horizontal(markedImage(namcoHeader(95, 8, 4), 16, 32));
  EXPECT_EQ(boardMirroring(horizontal.board, horizontal.c), Mirroring::SingleScreenLower);
  Rig full(markedImage(namcoHeader(95, 8, 8), 16, 64));
  full.write(0x8000, 0);
  full.write(0x8001, 0x22);
  EXPECT_EQ(full.chr(0x0000), 34);
  EXPECT_EQ(full.chr(0x0400), 35);
  EXPECT_TRUE(full.ppuRead(0x2000).second.ciramA10);
}

// ---- Namco175Machine ----

// "INES Mapper 210", Banks, External PRG RAM enable, Notes; "NES 2.0 submappers", 210; "iNES",
// Flags 6 bit 1.
TEST(Namco175Machine, TheRamIsTheSaveOnTheOneSeventyFiveAndTheThreeFortyTakesNone) {
  ASSERT_EQ(kRamProgram.size(), 13u);
  Nes m(NesConfig{.rom = ramImage(true)});
  EXPECT_EQ(m.saveDataSize(), 8192u);
  Keeper keeper;
  m.setSaveObserver(&keeper);
  (void)m.run(kFrame);
  EXPECT_TRUE(namco175Of(m.state().board).prgRamEnabled);
  EXPECT_EQ(m.state().prgRam.size(), 8192u);
  EXPECT_EQ(m.state().prgRam[0], 0x5A);
  EXPECT_EQ(m.state().prgRam[1], 0);
  EXPECT_EQ(keeper.reports, 1);
  ASSERT_EQ(keeper.last.size(), 8192u);
  EXPECT_EQ(keeper.last[0], 0x5A);
  (void)m.run(kFrame);
  EXPECT_EQ(keeper.reports, 1);

  Nes c(NesConfig{.rom = ramImage(true), .prgRamBytes = 2048});
  EXPECT_EQ(c.saveDataSize(), 2048u);
  (void)c.run(kFrame);
  EXPECT_EQ(c.state().prgRam.size(), 2048u);
  EXPECT_EQ(c.state().prgRam[0], 0x5A);

  Nes n(NesConfig{.rom = ramImage(false)});
  EXPECT_EQ(n.saveDataSize(), 0u);
  Keeper never;
  n.setSaveObserver(&never);
  (void)n.run(kFrame);
  EXPECT_EQ(n.state().prgRam.size(), 8192u);
  EXPECT_EQ(n.state().prgRam[0], 0);
  EXPECT_FALSE(namco175Of(n.state().board).prgRamEnabled);
  EXPECT_EQ(never.reports, 0);

  Nes s(NesConfig{.rom = ramImage(false), .submapper = 1});
  (void)s.run(kFrame);
  EXPECT_TRUE(namco175Of(s.state().board).prgRamEnabled);
  EXPECT_EQ(s.state().prgRam[0], 0x5A);
  EXPECT_EQ(s.saveDataSize(), 0u);

  Nes t(NesConfig{.rom = ramImage(true), .battery = false});
  (void)t.run(kFrame);
  EXPECT_EQ(t.state().prgRam[0], 0);
  EXPECT_EQ(t.saveDataSize(), 0u);

  Nes u(NesConfig{.rom = ramImage(false), .submapper = 2, .battery = true});
  (void)u.run(kFrame);
  EXPECT_EQ(u.state().prgRam[0], 0);
  EXPECT_EQ(u.saveDataSize(), 8192u);
}

// A snapshot carries the board with the rest, no reset line reaches it, and another board's state
// is refused ("Cartridge connector", the pin list).
TEST(Namco175Machine, ASnapshotCarriesTheBoardWithAnotherBoardsRefused) {
  Nes e(NesConfig{.rom = idle210Image()});
  (void)e.run(300 * 12);
  EXPECT_EQ(namco175Of(e.state().board), Namco175{});
  Nes e2(NesConfig{.rom = idle210Image()});
  e2.restore(e.state());
  EXPECT_EQ(e2.state(), e.state());
  const Namco175 running = namco175Of(e.state().board);
  e.reset();
  EXPECT_EQ(namco175Of(e.state().board), running);
  e2.reset();
  (void)e.run(kFrame);
  (void)e2.run(kFrame);
  EXPECT_EQ(e2.state(), e.state());

  Nes d(NesConfig{.rom = idle108Image()});
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(e, d.state()), refused);
  EXPECT_EQ(restoreRefusal(d, e.state()), refused);
  Nes f(NesConfig{.rom = irqImage()});
  EXPECT_EQ(restoreRefusal(e, f.state()),
            "a snapshot of another cartridge: its PRG RAM is 8320 bytes and this machine's is "
            "8192");
  EXPECT_EQ(restoreRefusal(f, e.state()),
            "a snapshot of another cartridge: its PRG RAM is 8192 bytes and this machine's is "
            "8320");
}

}  // namespace
