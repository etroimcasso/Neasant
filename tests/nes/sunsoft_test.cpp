#include "neasant/apu/apu.h"
#include "neasant/mappers/fme7.h"
#include "neasant/mappers/sunsoft3.h"
#include "neasant/mappers/sunsoft4.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/ppu/ppu.h"
#include "authored_image.h"
#include "rom_harness.h"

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

// The Sunsoft boards on the pins and on the machine: the FME-7 with the 5B's sound
// generator, the Sunsoft-3 and the Sunsoft-4. Each case names the NESdev wiki page and section
// it is read from, "Sunsoft FME-7", "Sunsoft 5B audio", "INES Mapper 067", "INES Mapper 068",
// "Mirroring", "Cartridge connector", "iNES", "NES 2.0", "CPU interrupts", "APU Frame Counter"
// and "PPU rendering", or the YM2149 data sheet by its table or figure.

namespace {

using neasant::ApuFilter;
using neasant::ApuState;
using neasant::apuMix;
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
using neasant::Fme7;
using neasant::irqAsserted;
using neasant::kPictureDots;
using neasant::kPictureWidth;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::PpuState;
using neasant::Region;
using neasant::Sunsoft3;
using neasant::Sunsoft4;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::chrAt;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::PictureKeeper;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;
using Frames = std::vector<std::int16_t>;
using Lines = std::array<bool, 4>;

constexpr std::size_t kUnit = 16384;    // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;  // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;  // the FME-7's PRG bank
constexpr std::size_t kChrBank = 1024;  // the FME-7's CHR bank

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The prefix every refusal of a mapper that is not built opens with.
constexpr std::string_view kNotBuilt = " is not built; the boards built are 0 (NROM)";

// JMP $C100
constexpr std::array<std::uint8_t, 3> kJmpLoop{0x4C, 0x00, 0xC1};

// The backdrop every picture case draws over, and the colour of each background palette's
// three entries: entry 4p + c of palette RAM holds kColour[p][c - 1].
constexpr std::uint8_t kBackdrop = 0x0F;
constexpr std::array<std::array<std::uint8_t, 3>, 4> kColour{{
    {0x01, 0x02, 0x03},
    {0x15, 0x16, 0x17},
    {0x29, 0x2A, 0x2B},
    {0x31, 0x32, 0x33},
}};

void setColours(PpuState& state) {
  state.palette[0] = kBackdrop;
  for (std::size_t p = 0; p < 4; ++p) {
    for (std::size_t c = 1; c <= 3; ++c) state.palette[4 * p + c] = kColour[p][c - 1];
  }
}

// An iNES header naming `mapper` with `prgUnits` of 16 KB and `chrUnits` of 8 KB, byte 8 zero:
// the library's shape.
Header sunsoftHeader(std::uint8_t mapper, std::uint8_t prgUnits, std::uint8_t chrUnits,
                     bool vertical = false, bool battery = false) {
  return inesHeader({.prgUnits = prgUnits,
                     .chrUnits = chrUnits,
                     .mapper = mapper,
                     .verticalMirroring = vertical,
                     .battery = battery});
}

// A NES 2.0 header naming `mapper` with the submapper, the RAM shifts and the battery named.
Header sunsoftNes2Header(std::uint16_t mapper, std::uint16_t prgUnits, std::uint16_t chrUnits,
                         std::uint8_t submapper, std::uint8_t prgRamShift = 0,
                         std::uint8_t prgNvramShift = 0, std::uint8_t chrRamShift = 0,
                         bool battery = false, bool vertical = false) {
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
// reads 2j and 2j + 1 at its two halves' first bytes, a 2 KB CHR bank `m` 2m and 2m + 1.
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

const Fme7& fme7Of(const Board& board) {
  return std::get<Fme7>(board);
}
Fme7& fme7Of(Board& board) {
  return std::get<Fme7>(board);
}
const Sunsoft3& sunsoft3Of(const Board& board) {
  return std::get<Sunsoft3>(board);
}
Sunsoft3& sunsoft3Of(Board& board) {
  return std::get<Sunsoft3>(board);
}
const Sunsoft4& sunsoft4Of(const Board& board) {
  return std::get<Sunsoft4>(board);
}
Sunsoft4& sunsoft4Of(Board& board) {
  return std::get<Sunsoft4>(board);
}

// A board on a cartridge built from `image`, with the PRG RAM the cartridge declares. A read
// on the CPU pins has the data lines holding $5A beforehand, so a read the board leaves alone
// shows it; a read on the PPU pins likewise.
struct Rig {
  Cartridge c;
  Board board;
  Bytes prgRam;
  explicit Rig(const Bytes& image, const CartridgeOverrides& overrides = {})
      : c(makeCartridge(image, overrides)), board(boardFor(c)), prgRam(c.prgRamBytes) {}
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
    const bool answered = boardPpuAccess(board, c, pins, {});
    return {answered, pins};
  }
  std::pair<bool, PpuPins> ppuWrite(std::uint16_t address, std::uint8_t value) {
    PpuPins pins{.address = address, .data = value, .write = true};
    const bool answered = boardPpuAccess(board, c, pins, {});
    return {answered, pins};
  }
  // An address alone on the PPU's lines, with neither strobe low.
  PpuPins present(std::uint16_t address) {
    PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
    (void)boardPpuAccess(board, c, pins, {});
    return pins;
  }
  std::uint8_t chr(std::uint16_t address) { return ppuRead(address).second.data; }
};

Fme7& fme7Of(Rig& rig) {
  return fme7Of(rig.board);
}
Sunsoft3& sunsoft3Of(Rig& rig) {
  return sunsoft3Of(rig.board);
}
Sunsoft4& sunsoft4Of(Rig& rig) {
  return sunsoft4Of(rig.board);
}

// The three library shapes the cases run on: Batman: Return of the Joker (128 KB of PRG ROM
// as sixteen 8 KB banks, 256 KB of CHR ROM as 256 1 KB banks, horizontal, 8 KB of PRG RAM
// carried); Fantasy Zone II (128 KB and 128 KB, vertical); After Burner (128 KB and 256 KB);
// and Gimmick! (256 KB and 128 KB, vertical: the 5B).
Rig batman() {
  return Rig(markedImage(sunsoftHeader(69, 8, 32), 16, 256));
}
Rig fantasy() {
  return Rig(markedImage(sunsoftHeader(67, 8, 16, true), 16, 128));
}
Rig burner() {
  return Rig(markedImage(sunsoftHeader(68, 8, 32), 16, 256));
}
Rig gimmick() {
  return Rig(markedImage(sunsoftHeader(69, 16, 16, true), 32, 128));
}

// A write of `number` to the command register, then of `value` to the parameter register:
// two CPU presentations (NESdev wiki, "Sunsoft FME-7", Registers).
void command(Rig& rig, std::uint8_t number, std::uint8_t value) {
  EXPECT_TRUE(rig.write(0x8000, number));
  EXPECT_TRUE(rig.write(0xA000, value));
}

// A write of `reg` to the 5B's select port, then of `value` to its data port: two CPU
// presentations (NESdev wiki, "Sunsoft 5B audio", Registers).
void ssg(Rig& rig, std::uint8_t reg, std::uint8_t value) {
  EXPECT_TRUE(rig.write(0xC000, reg));
  EXPECT_TRUE(rig.write(0xE000, value));
}

// `n` CPU presentations, each a read of $0000, which every board leaves alone.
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

NesConfig famicom(const Bytes& image) {
  return NesConfig{.rom = image, .console = Console::Famicom};
}

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A machine over `image` with the flag clear at power-on, stepped through its reset sequence,
// its PPU then given the colours, the warm-up window closed and the background shown with its
// left column, changed further by `edit`, and restored.
template <typename Edit>
Nes prepared(const Bytes& image, Edit edit) {
  Nes machine(NesConfig{.rom = image, .vblankAtPowerOn = false});
  stepCycles(machine, 7);
  NesState state = machine.state();
  state.ppu.warmingUp = false;
  state.ppu.mask = 0x0A;
  setColours(state.ppu);
  edit(state);
  machine.restore(state);
  return machine;
}

// The picture the machine draws of what `edit` set up: the first one begun after it.
template <typename Edit>
std::vector<std::uint16_t> pictureOf(const Bytes& image, Edit edit) {
  Nes machine = prepared(image, edit);
  PictureKeeper keeper;
  machine.setFrameObserver(&keeper);
  machine.run(2 * kFrame);
  EXPECT_EQ(keeper.pictures, 1u);
  machine.setFrameObserver(nullptr);
  return keeper.dots;
}

// Checks every dot of `dots` against `want`, naming the first that differs.
void expectEveryDot(const std::vector<std::uint16_t>& dots, std::uint16_t want) {
  ASSERT_EQ(dots.size(), kPictureDots);
  for (std::size_t i = 0; i < dots.size(); ++i) {
    if (dots[i] != want) {
      ADD_FAILURE() << "position " << i % kPictureWidth << " of line " << i / kPictureWidth
                    << " is " << dots[i] << ", expected " << want;
      return;
    }
  }
}

// The FME-7 interrupt program: the frame interrupt inhibited; command $E <- $63,
// $F <- 0, $D <- $81; CLI; a jump to itself at $E024. Its handler: INC $05; command $D <-
// $81; RTI.
const Bytes kFme7IrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x0E, 0x8D, 0x00, 0x80,
                            0xA9, 0x63, 0x8D, 0x00, 0xA0, 0xA9, 0x0F, 0x8D, 0x00, 0x80,
                            0xA9, 0x00, 0x8D, 0x00, 0xA0, 0xA9, 0x0D, 0x8D, 0x00, 0x80,
                            0xA9, 0x81, 0x8D, 0x00, 0xA0, 0x58, 0x4C, 0x24, 0xE0};
const Bytes kFme7IrqHandler{0xE6, 0x05, 0xA9, 0x0D, 0x8D, 0x00, 0x80,
                            0xA9, 0x81, 0x8D, 0x00, 0xA0, 0x40};

// The Sunsoft-3 interrupt program: $C800 <- 0 then $63; $D800 <- $10; CLI; a jump
// to itself at $E015. Its handler: INC $05; a store to $8000; RTI.
const Bytes kSunsoft3IrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D,
                                0x00, 0xC8, 0xA9, 0x63, 0x8D, 0x00, 0xC8, 0xA9,
                                0x10, 0x8D, 0x00, 0xD8, 0x58, 0x4C, 0x15, 0xE0};
const Bytes kSunsoft3IrqHandler{0xE6, 0x05, 0x8D, 0x00, 0x80, 0x40};

// Select 7, register $7 <- $3F; select 8, register $8 <- $0F: channel A a constant at volume
// 15; a jump to itself at $E014.
const Bytes kStepProgram{0xA9, 0x07, 0x8D, 0x00, 0xC0, 0xA9, 0x3F, 0x8D, 0x00, 0xE0, 0xA9, 0x08,
                         0x8D, 0x00, 0xC0, 0xA9, 0x0F, 0x8D, 0x00, 0xE0, 0x4C, 0x14, 0xE0};

// The same with register $7 <- $38: every tone enabled, the noise disabled on every channel.
const Bytes kToneProgram{0xA9, 0x07, 0x8D, 0x00, 0xC0, 0xA9, 0x38, 0x8D, 0x00, 0xE0, 0xA9, 0x08,
                         0x8D, 0x00, 0xC0, 0xA9, 0x0F, 0x8D, 0x00, 0xE0, 0x4C, 0x14, 0xE0};

Bytes fme7IrqImage() {
  return programImage(sunsoftHeader(69, 8, 16), 16, kFme7IrqProgram, kFme7IrqHandler);
}
Bytes sunsoft3IrqImage() {
  return programImage(sunsoftHeader(67, 8, 16), 16, kSunsoft3IrqProgram, kSunsoft3IrqHandler);
}

// 32 KB of PRG ROM with the loop at ROM offset $4100 ($C100, in the fixed bank) and every
// vector there; 256 KB of CHR ROM with tile 1 of 2 KB bank 0 every pixel 1 and the 960 tile
// bytes of 1 KB bank $80 set to tile 1, its attribute bytes and all of bank $81 0 (NESdev
// wiki, "PPU pattern tables"; "PPU nametables").
Bytes nametableRomImage() {
  constexpr std::size_t prgBytes = 2 * kUnit;
  Bytes image = authoredImage(sunsoftHeader(68, 2, 32), prgBytes, 32 * kChrUnit, 0xC100);
  placeProgram(image, 0x4100, kJmpLoop);
  for (std::size_t i = 0x10; i < 0x18; ++i) chrAt(image, prgBytes, i) = 0xFF;
  for (std::size_t i = 0; i < 0x3C0; ++i) chrAt(image, prgBytes, 0x80 * kChrBank + i) = 1;
  return image;
}

// ---- Fme7Board ----

// NESdev wiki, "Sunsoft FME-7": the infobox, Banks, PRG Bank 0; "iNES", Flags 6; "NES 2.0",
// byte 8.
TEST(Fme7Board, BoardForRefusals) {
  const std::string prgRom =
      "FME-7 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(sunsoftHeader(69, 0, 1)), prgRom + "0 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(69, 3, 1)), prgRom + "49152 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(69, 64, 1)), prgRom + "1048576 bytes");
  const std::string chr =
      "FME-7 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  const std::string prgRam =
      "FME-7 carries no PRG RAM, or a power of two from 2 KB to 512 KB banked in 8 KB pages; the "
      "header declares ";
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 32), {.prgRamBytes = 1024}), prgRam + "1024 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 32), {.prgRamBytes = 12288}), prgRam + "12288 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 32), {.prgRamBytes = 1048576}),
            prgRam + "1048576 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 32), {.mirroring = Mirroring::FourScreen}),
            "FME-7 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 32, .mapper = 69, .alternativeNametables = true})),
            "FME-7 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  EXPECT_EQ(refusal(sunsoftNes2Header(69, 8, 16, 1)),
            "no submapper of mapper 69 is defined; the header names 1");
  EXPECT_EQ(refusal(sunsoftHeader(69, 8, 32), {.submapper = 15}),
            "no submapper of mapper 69 is defined; the header names 15");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("66 (GxROM), 67 (Sunsoft-3), 68 (Sunsoft-4), 69 (FME-7), "
                         "70 (Family Trainer, Kamen Rider Club), 72 (JF-17), "
                         "73 (VRC3), 75 (VRC1), 76 (NAMCOT-3446), 77 (Irem 74161), "
                         "78 (Holy Diver, Cosmo Carrier), 80 (X1-005), 82 (X1-017), 85 (VRC7), "
                         "86 (JF-13), 87 (J87), "
                         "88 (Namco 108, 128 KB CHR), 89 (Sunsoft-2, Sunsoft-3 board), "
                         "92 (JF-17, the bank at $C000), 93 (Sunsoft-2, Sunsoft-3R board), "
                         "95 (NAMCOT-3425), 97 (TAM-S1), 105 (NES-EVENT)"),
            std::string::npos)
      << unbuilt;
}

// "Sunsoft FME-7", the infobox and PRG Bank 0; "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8
// and 10.
TEST(Fme7Board, BoardForAcceptsEveryShape) {
  const auto accepts = [](const Header& header, const CartridgeOverrides& overrides = {}) {
    const Cartridge c = cartridgeOf(header, overrides);
    const Board board = boardFor(c);
    ASSERT_TRUE(std::holds_alternative<Fme7>(board));
    EXPECT_EQ(std::get<Fme7>(board), Fme7{});
  };
  accepts(sunsoftHeader(69, 8, 32));
  accepts(sunsoftHeader(69, 8, 16));
  accepts(sunsoftHeader(69, 16, 16, true));
  accepts(sunsoftHeader(69, 16, 32));
  accepts(sunsoftHeader(69, 1, 1));
  accepts(sunsoftHeader(69, 32, 32));
  for (const std::size_t ram : {std::size_t{0}, std::size_t{2048}, std::size_t{32768},
                                std::size_t{524288}}) {
    accepts(sunsoftHeader(69, 8, 32), {.prgRamBytes = ram});
  }
  accepts(sunsoftHeader(69, 8, 32), {.mirroring = Mirroring::SingleScreenUpper});
  accepts(sunsoftHeader(69, 8, 32), {.mirroring = Mirroring::SingleScreenLower});
  accepts(sunsoftNes2Header(69, 8, 32, 0, 7));
  accepts(sunsoftNes2Header(69, 8, 32, 0));

  const Cartridge c = cartridgeOf(sunsoftHeader(69, 8, 32));
  EXPECT_EQ(c.mapper, 69);
  EXPECT_EQ(c.submapper, 0);
  EXPECT_EQ(c.prgRom.size(), 131072u);
  EXPECT_EQ(c.chrRom.size(), 262144u);
  EXPECT_EQ(c.chrRamBytes, 0u);
  EXPECT_EQ(c.prgRamBytes, 8192u);
  EXPECT_FALSE(c.battery);
  EXPECT_EQ(c.mirroring, Mirroring::Horizontal);
}

// "Sunsoft FME-7", Banks, PRG Bank 0, Nametable Arrangement; no page gives a power-on value.
TEST(Fme7Board, PowerOnMapsBankZeroEverywhereAndTheLastBankAtE000) {
  const Fme7 chip{};
  EXPECT_EQ(chip.command, 0);
  for (const std::uint8_t bank : chip.chrBanks) EXPECT_EQ(bank, 0);
  EXPECT_EQ(chip.prgBank0, 0);
  for (const std::uint8_t bank : chip.prgBanks) EXPECT_EQ(bank, 0);
  EXPECT_EQ(chip.nametable, 0);
  EXPECT_FALSE(chip.irqEnabled);
  EXPECT_FALSE(chip.counterEnabled);
  EXPECT_FALSE(chip.irq);
  EXPECT_EQ(chip.counter, 0);
  EXPECT_EQ(chip.audioSelect, 0);

  Rig rig = batman();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x7FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x0400), 0);
  EXPECT_EQ(rig.chr(0x1C00), 0);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2400).second.ciramA10);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(fme7Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
}

// "Sunsoft FME-7", Registers, Command Register, Parameter Register, CHR Bank 0-7, IRQ
// Control; "Sunsoft 5B audio", Registers.
TEST(Fme7Board, TheCommandPortSelectsAndTheParameterPortInvokes) {
  Rig rig = batman();
  EXPECT_TRUE(rig.write(0x8000, 0xF3));
  EXPECT_EQ(fme7Of(rig).command, 3);
  EXPECT_TRUE(rig.write(0xA000, 0x21));
  EXPECT_EQ(fme7Of(rig).chrBanks[3], 0x21);
  EXPECT_EQ(rig.chr(0x0C00), 0x21);
  EXPECT_EQ(rig.chr(0x0C01), 0);
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_TRUE(rig.write(0x9FFF, 0x09));
  EXPECT_EQ(fme7Of(rig).command, 9);
  EXPECT_TRUE(rig.write(0xBFFF, 0x05));
  EXPECT_EQ(fme7Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_TRUE(rig.write(0x8000, 0x1D));
  EXPECT_TRUE(rig.write(0xA000, 0x81));
  EXPECT_TRUE(fme7Of(rig).irqEnabled);
  EXPECT_TRUE(fme7Of(rig).counterEnabled);

  Rig fresh = batman();
  EXPECT_TRUE(fresh.write(0xA000, 0x07));
  EXPECT_EQ(fme7Of(fresh).chrBanks[0], 7);
  EXPECT_EQ(fresh.chr(0x0000), 7);
  const Fme7 before = fme7Of(fresh);
  EXPECT_TRUE(fresh.write(0xC000, 0x55));
  EXPECT_TRUE(fresh.write(0xE000, 0x66));
  EXPECT_EQ(fme7Of(fresh).audioSelect, 0);
  EXPECT_EQ(fme7Of(fresh), before);
}

// "Sunsoft FME-7", Banks, CHR Bank 0-7; "Mirroring", Memory Mirroring.
TEST(Fme7Board, TheEightChrBanksMapOneKilobyteEach) {
  Rig rig = batman();
  const std::array<std::uint8_t, 8> values{0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF, 0x55, 0xAA};
  for (std::uint8_t k = 0; k < 8; ++k) command(rig, k, values[k]);
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x0800), 0x7F);
  EXPECT_EQ(rig.chr(0x0C00), 0x80);
  EXPECT_EQ(rig.chr(0x1000), 0xFE);
  EXPECT_EQ(rig.chr(0x1400), 0xFF);
  EXPECT_EQ(rig.chr(0x17FF), 0);
  EXPECT_EQ(rig.chr(0x1800), 0x55);
  EXPECT_EQ(rig.chr(0x1C00), 0xAA);
  EXPECT_EQ(rig.chr(0x0001), 0);

  Rig small(markedImage(sunsoftHeader(69, 1, 1), 2, 8));
  command(small, 0, 0x0B);
  EXPECT_EQ(small.chr(0x0000), 3);
  command(small, 7, 0xF8);
  EXPECT_EQ(small.chr(0x1C00), 0);
  const std::uint8_t rom0 = small.c.chrRom[0];
  EXPECT_TRUE(small.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(small.c.chrRom[0], rom0);
}

// "Sunsoft FME-7", Banks, PRG Bank 1-3; "Mirroring", Memory Mirroring.
TEST(Fme7Board, ThreeWindowsBankTheRomAndTheLastIsFixed) {
  Rig big(markedImage(sunsoftHeader(69, 32, 32), 64, 256));
  command(big, 0x9, 0x3E);
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 0x3E}));
  EXPECT_EQ(big.read(0x9FF0), (CpuAnswer{true, 0xC1}));
  command(big, 0xA, 0x3F);
  EXPECT_EQ(big.read(0xA000), (CpuAnswer{true, 0x3F}));
  command(big, 0xB, 0x01);
  EXPECT_EQ(big.read(0xC000), (CpuAnswer{true, 1}));
  EXPECT_EQ(big.read(0xE000), (CpuAnswer{true, 0x3F}));
  EXPECT_EQ(big.read(0xFFF0), (CpuAnswer{true, 0xC0}));
  command(big, 0x9, 0x7E);
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 0x3E}));
  command(big, 0x9, 0xFF);
  EXPECT_EQ(big.read(0x8000), (CpuAnswer{true, 0x3F}));

  Rig rig = batman();
  command(rig, 0x9, 0x1F);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0x0F}));
  command(rig, 0xA, 0x10);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));

  Rig small(markedImage(sunsoftHeader(69, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(small.read(0xE000), (CpuAnswer{true, 1}));
  command(small, 0x9, 1);
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 1}));
  command(small, 0x9, 2);
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));
}

// "Sunsoft FME-7", PRG Bank 0, every paragraph.
TEST(Fme7Board, CommandEightMapsRomRamOrOpenBusAtSixThousand) {
  Rig rig = batman();
  command(rig, 0x8, 0x05);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x7FF0), (CpuAnswer{true, 0xFA}));
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0);
  command(rig, 0x8, 0xC0);
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(rig.write(0x7FFF, 0x42));
  EXPECT_EQ(rig.prgRam[8191], 0x42);
  for (const std::uint8_t disabled : {std::uint8_t{0x40}, std::uint8_t{0x7F}}) {
    command(rig, 0x8, disabled);
    EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
    EXPECT_FALSE(rig.write(0x6000, 0x99));
    EXPECT_EQ(rig.prgRam[0], 0x41);
  }
  command(rig, 0x8, 0x80);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  command(rig, 0x8, 0xC7);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));

  Rig none(markedImage(sunsoftHeader(69, 8, 32), 16, 256), {.prgRamBytes = 0});
  command(none, 0x8, 0xC0);
  EXPECT_EQ(none.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(none.write(0x6000, 1));
}

// "Sunsoft FME-7", PRG Bank 0: the NOTE and the bank-number paragraph.
TEST(Fme7Board, TheRamPagesFollowTheBankBitsAndTheEnableTheChip) {
  const Bytes image = markedImage(sunsoftHeader(69, 8, 32), 16, 256);
  Rig r32(image, {.prgRamBytes = 32768});
  command(r32, 0x8, 0xC1);
  EXPECT_TRUE(r32.write(0x6000, 0x11));
  EXPECT_EQ(r32.prgRam[8192], 0x11);
  command(r32, 0x8, 0xC3);
  EXPECT_TRUE(r32.write(0x6000, 0x33));
  EXPECT_EQ(r32.prgRam[24576], 0x33);
  command(r32, 0x8, 0xC4);
  EXPECT_TRUE(r32.write(0x6000, 0x44));
  EXPECT_EQ(r32.prgRam[0], 0x44);
  command(r32, 0x8, 0x41);
  EXPECT_EQ(r32.read(0x6000), (CpuAnswer{true, 0x11}));

  Rig r2(image, {.prgRamBytes = 2048});
  command(r2, 0x8, 0x40);
  EXPECT_TRUE(r2.write(0x6000, 0x22));
  EXPECT_EQ(r2.prgRam[0], 0x22);
  EXPECT_EQ(r2.read(0x6800), (CpuAnswer{true, 0x22}));

  Rig r512(image, {.prgRamBytes = 524288});
  ASSERT_EQ(r512.prgRam.size(), 524288u);
  command(r512, 0x8, 0x7F);
  EXPECT_TRUE(r512.write(0x6000, 0x77));
  EXPECT_EQ(r512.prgRam[63 * 8192], 0x77);
  EXPECT_EQ(r512.read(0x6000), (CpuAnswer{true, 0x77}));

  Rig r16(image, {.prgRamBytes = 16384});
  command(r16, 0x8, 0x41);
  EXPECT_EQ(r16.read(0x6000), (CpuAnswer{false, 0x5A}));
  command(r16, 0x8, 0xC1);
  EXPECT_TRUE(r16.write(0x6000, 0x55));
  EXPECT_EQ(r16.prgRam[8192], 0x55);

  Rig r64(image, {.prgRamBytes = 65536});
  command(r64, 0x8, 0x47);
  EXPECT_EQ(r64.read(0x6000), (CpuAnswer{false, 0x5A}));
  command(r64, 0x8, 0xC7);
  EXPECT_TRUE(r64.write(0x6000, 0x66));
  EXPECT_EQ(r64.prgRam[7 * 8192], 0x66);
}

// "Sunsoft FME-7", Nametable Arrangement; "Mirroring", Vertical, Horizontal, Single-Screen;
// "Cartridge connector", CIRAM A10 and /CE.
TEST(Fme7Board, TheArrangementFollowsCommandC) {
  Rig rig = batman();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  command(rig, 0xC, 1);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  command(rig, 0xC, 2);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  command(rig, 0xC, 3);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  command(rig, 0xC, 0xFD);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  command(rig, 0xC, 0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
}

// "Sunsoft FME-7", IRQ Control, IRQ Counter Low Byte, IRQ Counter High Byte, IRQ Operation.
TEST(Fme7Board, TheCounterDecrementsEveryCpuCycleWhileItsEnableIsSet) {
  Rig rig = batman();
  command(rig, 0xE, 0x34);
  command(rig, 0xF, 0x12);
  EXPECT_EQ(fme7Of(rig).counter, 0x1234);
  EXPECT_FALSE(fme7Of(rig).counterEnabled);
  cycles(rig, 5);
  EXPECT_EQ(fme7Of(rig).counter, 0x1234);
  EXPECT_TRUE(rig.write(0x8000, 0x0D));
  EXPECT_TRUE(rig.write(0xA000, 0x80));
  EXPECT_EQ(fme7Of(rig).counter, 0x1234);
  EXPECT_TRUE(fme7Of(rig).counterEnabled);
  cycles(rig, 1);
  EXPECT_EQ(fme7Of(rig).counter, 0x1233);
  (void)rig.read(0x8000);
  EXPECT_EQ(fme7Of(rig).counter, 0x1232);
  (void)rig.write(0x6000, 1);
  EXPECT_EQ(fme7Of(rig).counter, 0x1231);
  (void)rig.present(0x1000);
  (void)rig.ppuRead(0x0000);
  EXPECT_EQ(fme7Of(rig).counter, 0x1231);
  command(rig, 0xE, 0x00);
  EXPECT_EQ(fme7Of(rig).counter, 0x1200);
  command(rig, 0xF, 0x00);
  EXPECT_EQ(fme7Of(rig).counter, 0x00FE);
  command(rig, 0xD, 0x00);
  EXPECT_EQ(fme7Of(rig).counter, 0x00FC);
  EXPECT_FALSE(fme7Of(rig).counterEnabled);
  cycles(rig, 10);
  EXPECT_EQ(fme7Of(rig).counter, 0x00FC);

  Rig fresh = batman();
  command(fresh, 0xE, 5);
  command(fresh, 0xD, 0x01);
  cycles(fresh, 3);
  EXPECT_EQ(fme7Of(fresh).counter, 5);
}

// "Sunsoft FME-7", IRQ Operation, IRQ Control: "All writes to this register acknowledge an
// active IRQ" and the "not yet known" sentence.
TEST(Fme7Board, TheIrqRisesOnTheWrapAndHoldsUntilAControlWrite) {
  Rig rig = batman();
  command(rig, 0xE, 1);
  command(rig, 0xF, 0);
  command(rig, 0xD, 0x81);
  EXPECT_EQ(fme7Of(rig).counter, 1);
  EXPECT_FALSE(fme7Of(rig).irq);
  cycles(rig, 1);
  EXPECT_EQ(fme7Of(rig).counter, 0);
  EXPECT_FALSE(fme7Of(rig).irq);
  cycles(rig, 1);
  EXPECT_EQ(fme7Of(rig).counter, 0xFFFF);
  EXPECT_TRUE(fme7Of(rig).irq);
  EXPECT_TRUE(irqAsserted(fme7Of(rig)));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 3);
  EXPECT_EQ(fme7Of(rig).counter, 0xFFFC);
  EXPECT_TRUE(fme7Of(rig).irq);
  command(rig, 0xE, 0x10);
  EXPECT_EQ(fme7Of(rig).counter, 0xFF10);
  EXPECT_TRUE(fme7Of(rig).irq);
  command(rig, 0xF, 0);
  EXPECT_EQ(fme7Of(rig).counter, 0x000E);
  EXPECT_TRUE(fme7Of(rig).irq);
  command(rig, 0xD, 0x81);
  EXPECT_EQ(fme7Of(rig).counter, 0x000C);
  EXPECT_FALSE(fme7Of(rig).irq);
  EXPECT_TRUE(fme7Of(rig).irqEnabled);
  EXPECT_TRUE(fme7Of(rig).counterEnabled);
  cycles(rig, 12);
  EXPECT_EQ(fme7Of(rig).counter, 0);
  cycles(rig, 1);
  EXPECT_EQ(fme7Of(rig).counter, 0xFFFF);
  EXPECT_TRUE(fme7Of(rig).irq);
  EXPECT_TRUE(rig.write(0x8000, 0x0E));
  EXPECT_TRUE(fme7Of(rig).irq);
  EXPECT_EQ(fme7Of(rig).counter, 0xFFFE);
  EXPECT_TRUE(rig.write(0xA000, 0));
  EXPECT_TRUE(fme7Of(rig).irq);
  EXPECT_EQ(fme7Of(rig).counter, 0xFF00);
  command(rig, 0xD, 0x80);
  EXPECT_FALSE(fme7Of(rig).irq);
  EXPECT_FALSE(fme7Of(rig).irqEnabled);
  EXPECT_TRUE(fme7Of(rig).counterEnabled);
  EXPECT_EQ(fme7Of(rig).counter, 0xFEFE);

  // The IRQ disabled: the pass raises nothing.
  fme7Of(rig).counter = 1;
  cycles(rig, 2);
  EXPECT_EQ(fme7Of(rig).counter, 0xFFFF);
  EXPECT_FALSE(fme7Of(rig).irq);
  cycles(rig, 1);
  EXPECT_EQ(fme7Of(rig).counter, 0xFFFE);

  // The counter disabled: nothing moves.
  command(rig, 0xD, 0x01);
  fme7Of(rig).counter = 1;
  cycles(rig, 3);
  EXPECT_EQ(fme7Of(rig).counter, 1);
  EXPECT_FALSE(fme7Of(rig).irq);

  // A pass on the very cycle of a control write: raised at the cycle's start, cleared by the
  // write.
  command(rig, 0xD, 0x81);
  EXPECT_TRUE(rig.write(0x8000, 0x0D));
  fme7Of(rig).counter = 0;
  EXPECT_TRUE(rig.write(0xA000, 0x81));
  EXPECT_EQ(fme7Of(rig).counter, 0xFFFF);
  EXPECT_FALSE(fme7Of(rig).irq);

  // A control write clearing both enables acknowledges too.
  fme7Of(rig).counter = 1;
  cycles(rig, 2);
  EXPECT_TRUE(fme7Of(rig).irq);
  EXPECT_TRUE(rig.write(0x8000, 0x0D));
  EXPECT_TRUE(fme7Of(rig).irq);
  EXPECT_TRUE(rig.write(0xA000, 0x00));
  EXPECT_FALSE(fme7Of(rig).irq);
  EXPECT_FALSE(fme7Of(rig).irqEnabled);
  EXPECT_FALSE(fme7Of(rig).counterEnabled);
}

// "Sunsoft 5B audio", Audio Register Select; "Sunsoft FME-7", Registers: the select port is
// the 5B's, built by Gimmick!'s header shape.
TEST(Fme7Board, TheBoardIsAValueAndTheSelectPortReachesTheFiveBAlone) {
  EXPECT_EQ(Fme7{}, Fme7{});
  EXPECT_NE((Fme7{.command = 1}), Fme7{});
  EXPECT_NE((Fme7{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), Fme7{});
  EXPECT_NE((Fme7{.prgBank0 = 1}), Fme7{});
  EXPECT_NE((Fme7{.prgBanks = {0, 0, 1}}), Fme7{});
  EXPECT_NE((Fme7{.nametable = 1}), Fme7{});
  EXPECT_NE((Fme7{.irqEnabled = true}), Fme7{});
  EXPECT_NE((Fme7{.counterEnabled = true}), Fme7{});
  EXPECT_NE((Fme7{.counter = 1}), Fme7{});
  EXPECT_NE((Fme7{.irq = true}), Fme7{});
  EXPECT_NE((Fme7{.audioSelect = 1}), Fme7{});

  Rig rig = batman();
  EXPECT_TRUE(rig.write(0xC000, 0x35));
  EXPECT_EQ(fme7Of(rig).audioSelect, 0);
  EXPECT_TRUE(rig.write(0xDFFF, 0x0F));
  EXPECT_EQ(fme7Of(rig).audioSelect, 0);

  Rig five = gimmick();
  EXPECT_TRUE(five.write(0xC000, 0x35));
  EXPECT_EQ(fme7Of(five).audioSelect, 0x35);
  EXPECT_TRUE(five.write(0xDFFF, 0x0F));
  EXPECT_EQ(fme7Of(five).audioSelect, 0x0F);
  EXPECT_TRUE(five.write(0xC000, 0xF0));
  EXPECT_EQ(fme7Of(five).audioSelect, 0xF0);

  Rig horizontal(markedImage(sunsoftHeader(69, 16, 16), 32, 128));
  EXPECT_TRUE(horizontal.write(0xC000, 0x35));
  EXPECT_EQ(fme7Of(horizontal).audioSelect, 0);

  Rig nes2(markedImage(sunsoftNes2Header(69, 16, 16, 0, 7, 0, 0, false, true), 32, 128));
  EXPECT_TRUE(nes2.write(0xC000, 0x35));
  EXPECT_EQ(fme7Of(nes2).audioSelect, 0x35);

  const Board copy = five.board;
  EXPECT_EQ(copy, five.board);
}

// ---- Sunsoft3Board ----

// "INES Mapper 067", Overview, Banks, CHR bank 0…3.
TEST(Sunsoft3Board, BoardForRefusals) {
  const std::string prgRom =
      "Sunsoft-3 carries a power of two from 32 KB to 256 KB of PRG ROM in 16 KB banks; the "
      "header declares ";
  EXPECT_EQ(refusal(sunsoftHeader(67, 1, 1)), prgRom + "16384 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(67, 3, 1)), prgRom + "49152 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(67, 32, 1)), prgRom + "524288 bytes");
  const std::string chr = "Sunsoft-3 carries 8 to 128 KB of CHR ROM in 2 KB banks and no CHR "
                          "RAM; the header declares ";
  EXPECT_EQ(refusal(sunsoftHeader(67, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(67, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(67, 8, 32)), chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(67, 8, 16), {.prgRamBytes = 16384}),
            "Sunsoft-3 carries no PRG RAM; the header declares 16384 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(67, 8, 16), {.prgRamBytes = 2048}),
            "Sunsoft-3 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(67, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "Sunsoft-3 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 16, .mapper = 67, .alternativeNametables = true})),
            "Sunsoft-3 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(refusal(sunsoftNes2Header(67, 8, 16, 1)),
            "no submapper of mapper 67 is defined; the header names 1");
  EXPECT_NE(refusal(inesHeader({.mapper = 255})).find("67 (Sunsoft-3)"), std::string::npos);
}

// "INES Mapper 067", Overview; "iNES", bytes 4-6 and 8.
TEST(Sunsoft3Board, BoardForAcceptsEveryShape) {
  const auto accepts = [](const Header& header, const CartridgeOverrides& overrides = {}) {
    const Board board = boardFor(cartridgeOf(header, overrides));
    ASSERT_TRUE(std::holds_alternative<Sunsoft3>(board));
    EXPECT_EQ(std::get<Sunsoft3>(board), Sunsoft3{});
  };
  accepts(sunsoftHeader(67, 8, 16, true));
  accepts(sunsoftHeader(67, 8, 16));
  accepts(sunsoftHeader(67, 2, 1));
  accepts(sunsoftHeader(67, 16, 16));
  accepts(sunsoftHeader(67, 8, 16), {.prgRamBytes = 0});
  accepts(sunsoftHeader(67, 8, 16), {.mirroring = Mirroring::SingleScreenLower});
  accepts(sunsoftNes2Header(67, 8, 16, 0));
  const Cartridge c = cartridgeOf(sunsoftHeader(67, 8, 16, true));
  EXPECT_EQ(c.prgRamBytes, 8192u);
  EXPECT_FALSE(c.battery);
  EXPECT_EQ(c.mirroring, Mirroring::Vertical);
}

// "INES Mapper 067", Overview, Banks, Mirroring; no page gives a power-on value.
TEST(Sunsoft3Board, PowerOnMapsBankZeroWithTheLastFixedAndDecodesNoRam) {
  const Sunsoft3 chip{};
  for (const std::uint8_t bank : chip.chrBanks) EXPECT_EQ(bank, 0);
  EXPECT_EQ(chip.prgBank, 0);
  EXPECT_EQ(chip.nametable, 0);
  EXPECT_EQ(chip.counter, 0);
  EXPECT_FALSE(chip.lowByteNext);
  EXPECT_FALSE(chip.counting);
  EXPECT_FALSE(chip.irq);

  Rig rig = fantasy();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  ASSERT_EQ(rig.prgRam.size(), 8192u);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x07FF), 0xFE);
  EXPECT_EQ(rig.chr(0x0800), 0);
  EXPECT_EQ(rig.chr(0x1800), 0);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2400).second.ciramA10);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  Rig mito(markedImage(sunsoftHeader(67, 8, 16), 16, 128));
  EXPECT_EQ(boardMirroring(mito.board, mito.c), Mirroring::Vertical);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(sunsoft3Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
}

// "INES Mapper 067", Registers: every mask; CHR bank 0…3; PRG bank; "Mirroring", Memory
// Mirroring.
TEST(Sunsoft3Board, TheRegistersDecodeByAddressBits14To12WithBit11Set) {
  Rig rig = fantasy();
  EXPECT_TRUE(rig.write(0x8800, 5));
  EXPECT_EQ(rig.chr(0x0000), 10);
  EXPECT_EQ(rig.chr(0x0400), 11);
  EXPECT_TRUE(rig.write(0x9FFF, 6));
  EXPECT_EQ(rig.chr(0x0800), 12);
  EXPECT_TRUE(rig.write(0xA800, 7));
  EXPECT_EQ(rig.chr(0x1000), 14);
  EXPECT_TRUE(rig.write(0xB800, 0x3F));
  EXPECT_EQ(rig.chr(0x1800), 126);
  EXPECT_EQ(rig.chr(0x1C00), 127);
  EXPECT_EQ(rig.chr(0x1FFF), 0x80);
  EXPECT_TRUE(rig.write(0xB800, 0x7F));
  EXPECT_EQ(rig.chr(0x1800), 126);

  Rig small(markedImage(sunsoftHeader(67, 2, 1), 4, 8));
  EXPECT_TRUE(small.write(0x8800, 5));
  EXPECT_EQ(small.chr(0x0000), 2);

  EXPECT_TRUE(rig.write(0xF800, 3));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_TRUE(rig.write(0xF800, 0x13));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_TRUE(rig.write(0xF800, 0x0F));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 14}));
  EXPECT_TRUE(small.write(0xF800, 1));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 2}));
  EXPECT_TRUE(small.write(0xF800, 2));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));

  const Sunsoft3 before = sunsoft3Of(rig);
  for (const std::uint16_t address : {std::uint16_t{0x8000}, std::uint16_t{0x9000},
                                      std::uint16_t{0xF7FF}}) {
    EXPECT_TRUE(rig.write(address, 0xFF));
  }
  EXPECT_EQ(sunsoft3Of(rig).chrBanks, before.chrBanks);
  EXPECT_EQ(sunsoft3Of(rig).prgBank, before.prgBank);
  EXPECT_EQ(sunsoft3Of(rig).nametable, before.nametable);
}

// "INES Mapper 067", IRQ load, IRQ enable, IRQ Operation.
TEST(Sunsoft3Board, TheCounterLoadsHighThenLowAndCountsWhileBitFourIsSet) {
  Rig rig = fantasy();
  Sunsoft3& chip = sunsoft3Of(rig);
  EXPECT_TRUE(rig.write(0xC800, 0x12));
  EXPECT_EQ(chip.counter, 0x1200);
  EXPECT_TRUE(chip.lowByteNext);
  EXPECT_TRUE(rig.write(0xC800, 0x34));
  EXPECT_EQ(chip.counter, 0x1234);
  EXPECT_FALSE(chip.lowByteNext);
  EXPECT_TRUE(rig.write(0xC800, 0x56));
  EXPECT_EQ(chip.counter, 0x5634);
  EXPECT_TRUE(rig.write(0xC800, 0x78));
  EXPECT_EQ(chip.counter, 0x5678);
  EXPECT_TRUE(rig.write(0xC800, 0x9A));
  EXPECT_EQ(chip.counter, 0x9A78);
  EXPECT_TRUE(chip.lowByteNext);
  EXPECT_TRUE(rig.write(0xD800, 0));
  EXPECT_FALSE(chip.lowByteNext);
  EXPECT_FALSE(chip.counting);
  EXPECT_TRUE(rig.write(0xC800, 0xBC));
  EXPECT_EQ(chip.counter, 0xBC78);
  EXPECT_TRUE(rig.write(0xD800, 0x10));
  EXPECT_TRUE(chip.counting);
  EXPECT_EQ(chip.counter, 0xBC78);
  cycles(rig, 1);
  EXPECT_EQ(chip.counter, 0xBC77);
  (void)rig.read(0x8000);
  EXPECT_EQ(chip.counter, 0xBC76);
  EXPECT_TRUE(rig.write(0xC800, 0x00));
  EXPECT_EQ(chip.counter, 0x0075);
  EXPECT_TRUE(chip.lowByteNext);
  EXPECT_TRUE(rig.write(0xC800, 0x05));
  EXPECT_EQ(chip.counter, 0x0005);
  cycles(rig, 1);
  EXPECT_EQ(chip.counter, 4);
  EXPECT_TRUE(rig.write(0xD800, 0x00));
  EXPECT_EQ(chip.counter, 3);
  EXPECT_FALSE(chip.counting);
  cycles(rig, 5);
  EXPECT_EQ(chip.counter, 3);
  EXPECT_TRUE(rig.write(0xD800, 0xEF));
  EXPECT_FALSE(chip.counting);
  EXPECT_TRUE(rig.write(0xD800, 0xFF));
  EXPECT_TRUE(chip.counting);
  (void)rig.present(0x1000);
  (void)rig.ppuRead(0x0000);
  EXPECT_EQ(chip.counter, 3);
}

// "INES Mapper 067", Interrupt Acknowledge with its mask, IRQ enable: "pauses itself" and "do
// not acknowledge", IRQ Operation.
TEST(Sunsoft3Board, TheWrapRaisesTheIrqPausesTheCounterAndAWriteWithBit11ClearAcknowledges) {
  Rig rig = fantasy();
  Sunsoft3& chip = sunsoft3Of(rig);
  EXPECT_TRUE(rig.write(0xC800, 0));
  EXPECT_TRUE(rig.write(0xC800, 1));
  EXPECT_TRUE(rig.write(0xD800, 0x10));
  EXPECT_EQ(chip.counter, 1);
  cycles(rig, 1);
  EXPECT_EQ(chip.counter, 0);
  EXPECT_FALSE(chip.irq);
  cycles(rig, 1);
  EXPECT_EQ(chip.counter, 0xFFFF);
  EXPECT_TRUE(chip.irq);
  EXPECT_FALSE(chip.counting);
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 3);
  EXPECT_EQ(chip.counter, 0xFFFF);
  EXPECT_TRUE(rig.write(0xD800, 0x10));
  EXPECT_TRUE(chip.irq);
  EXPECT_TRUE(chip.counting);
  EXPECT_EQ(chip.counter, 0xFFFF);
  cycles(rig, 1);
  EXPECT_EQ(chip.counter, 0xFFFE);
  EXPECT_TRUE(rig.write(0xC800, 0));
  EXPECT_TRUE(rig.write(0xE800, 0));
  EXPECT_TRUE(rig.write(0xF800, 0));
  EXPECT_TRUE(chip.irq);
  EXPECT_TRUE(rig.write(0x8000, 0));
  EXPECT_FALSE(chip.irq);

  chip.irq = true;
  EXPECT_TRUE(rig.write(0x9000, 0));
  EXPECT_FALSE(chip.irq);
  chip.irq = true;
  EXPECT_TRUE(rig.write(0xF7FF, 0xFF));
  EXPECT_FALSE(chip.irq);
  chip.irq = true;
  EXPECT_TRUE(rig.write(0x8FFF, 0));
  EXPECT_TRUE(chip.irq);
  (void)rig.read(0x8000);
  EXPECT_TRUE(chip.irq);
}

// "INES Mapper 067", Mirroring; "Mirroring"; "Cartridge connector", CIRAM A10 and /CE.
TEST(Sunsoft3Board, TheArrangementFollowsTheMirroringRegisterAndTheBoardIsAValue) {
  Rig rig = fantasy();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.write(0xE800, 1));
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0xE800, 2));
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_TRUE(rig.write(0xE800, 3));
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  EXPECT_TRUE(rig.write(0xEFFF, 0xFD));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0xE800, 0));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);

  EXPECT_EQ(Sunsoft3{}, Sunsoft3{});
  EXPECT_NE((Sunsoft3{.chrBanks = {0, 0, 0, 1}}), Sunsoft3{});
  EXPECT_NE((Sunsoft3{.prgBank = 1}), Sunsoft3{});
  EXPECT_NE((Sunsoft3{.nametable = 1}), Sunsoft3{});
  EXPECT_NE((Sunsoft3{.counter = 1}), Sunsoft3{});
  EXPECT_NE((Sunsoft3{.lowByteNext = true}), Sunsoft3{});
  EXPECT_NE((Sunsoft3{.counting = true}), Sunsoft3{});
  EXPECT_NE((Sunsoft3{.irq = true}), Sunsoft3{});
  EXPECT_TRUE(irqAsserted(Sunsoft3{.irq = true}));
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_TRUE(std::holds_alternative<Sunsoft3>(copy));
}

// ---- Sunsoft4Board ----

// "INES Mapper 068", Overview, Banks, $6000-$7FFF: Licensing IC; "NES 2.0 submappers", 068.
TEST(Sunsoft4Board, BoardForRefusals) {
  const std::string licensing =
      "submapper 1 of mapper 68 is Nantettatte!! Baseball's licensing IC and external ROM, "
      "which are not in the image and not built";
  EXPECT_EQ(refusal(sunsoftNes2Header(68, 8, 16, 1)), licensing);
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 16), {.submapper = 1}), licensing);
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 16), {.submapper = 2}),
            "submapper 2 is not one of mapper 68's");
  const std::string prgRom =
      "Sunsoft-4 carries a power of two from 32 KB to 256 KB of PRG ROM in 16 KB banks; the "
      "header declares ";
  EXPECT_EQ(refusal(sunsoftHeader(68, 1, 1)), prgRom + "16384 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(68, 3, 1)), prgRom + "49152 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(68, 32, 1)), prgRom + "524288 bytes");
  const std::string chr = "Sunsoft-4 carries 8 to 256 KB of CHR ROM in 2 KB banks and no CHR "
                          "RAM; the header declares ";
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 64)), chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 16), {.prgRamBytes = 16384}),
            "Sunsoft-4 carries 8 KB of PRG RAM or none; the header declares 16384 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 16), {.prgRamBytes = 2048}),
            "Sunsoft-4 carries 8 KB of PRG RAM or none; the header declares 2048 bytes");
  EXPECT_EQ(refusal(sunsoftHeader(68, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "Sunsoft-4 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 16, .mapper = 68, .alternativeNametables = true})),
            "Sunsoft-4 has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_NE(refusal(inesHeader({.mapper = 255})).find("68 (Sunsoft-4)"), std::string::npos);
}

// "INES Mapper 068", Overview; "iNES", bytes 4-6 and 8; "NES 2.0", bytes 8 and 10.
TEST(Sunsoft4Board, BoardForAcceptsEveryShape) {
  const auto accepts = [](const Header& header, const CartridgeOverrides& overrides = {}) {
    const Board board = boardFor(cartridgeOf(header, overrides));
    ASSERT_TRUE(std::holds_alternative<Sunsoft4>(board));
    EXPECT_EQ(std::get<Sunsoft4>(board), Sunsoft4{});
  };
  accepts(sunsoftHeader(68, 8, 32));
  accepts(sunsoftHeader(68, 8, 16));
  accepts(sunsoftHeader(68, 8, 16, false, true));
  accepts(sunsoftHeader(68, 8, 16, true, true));
  accepts(sunsoftHeader(68, 2, 1));
  accepts(sunsoftHeader(68, 16, 32));
  accepts(sunsoftHeader(68, 8, 32), {.prgRamBytes = 0});
  accepts(sunsoftHeader(68, 8, 32), {.mirroring = Mirroring::SingleScreenUpper});
  accepts(sunsoftNes2Header(68, 8, 32, 0, 7));
  accepts(sunsoftNes2Header(68, 8, 32, 0));
  const Cartridge baseball = cartridgeOf(sunsoftHeader(68, 8, 16, false, true));
  EXPECT_EQ(baseball.prgRamBytes, 8192u);
  EXPECT_TRUE(baseball.battery);
  const Cartridge c = cartridgeOf(sunsoftHeader(68, 8, 32));
  EXPECT_EQ(c.prgRom.size(), 131072u);
  EXPECT_EQ(c.chrRom.size(), 262144u);
  EXPECT_EQ(c.prgRamBytes, 8192u);
  EXPECT_FALSE(c.battery);
  EXPECT_EQ(c.mirroring, Mirroring::Horizontal);
}

// "INES Mapper 068", Banks, $6000-$7FFF: Licensing IC, Nametable control; no page gives a
// power-on value.
TEST(Sunsoft4Board, PowerOnMapsBankZeroUnderTheConsolesRamWithTheWindowDisabled) {
  const Sunsoft4 chip{};
  for (const std::uint8_t bank : chip.chrBanks) EXPECT_EQ(bank, 0);
  for (const std::uint8_t bank : chip.nametableBanks) EXPECT_EQ(bank, 0);
  EXPECT_EQ(chip.nametableControl, 0);
  EXPECT_EQ(chip.prgBank, 0);

  Rig rig = burner();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x0800), 0);
  EXPECT_EQ(rig.chr(0x1800), 0);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2400).second.ciramA10);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(audioLevel(sunsoft4Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
}

// "INES Mapper 068", CHR Pattern Table ROM bank 0 to 3, PRG-ROM bank, Banks; "Mirroring",
// Memory Mirroring.
TEST(Sunsoft4Board, TheFourChrBanksAndThePrgBankWithItsRamEnable) {
  Rig rig = burner();
  EXPECT_TRUE(rig.write(0x8000, 3));
  EXPECT_EQ(rig.chr(0x0000), 6);
  EXPECT_EQ(rig.chr(0x0400), 7);
  EXPECT_TRUE(rig.write(0x8FFF, 4));
  EXPECT_EQ(rig.chr(0x0000), 8);
  EXPECT_TRUE(rig.write(0x9000, 0x7F));
  EXPECT_EQ(rig.chr(0x0800), 0xFE);
  EXPECT_EQ(rig.chr(0x0C00), 0xFF);
  EXPECT_EQ(rig.chr(0x0FFF), 0);
  EXPECT_TRUE(rig.write(0xA000, 0x80));
  EXPECT_EQ(rig.chr(0x1000), 0);
  EXPECT_TRUE(rig.write(0xB000, 0x81));
  EXPECT_EQ(rig.chr(0x1800), 2);

  Rig small(markedImage(sunsoftHeader(68, 2, 1), 4, 8));
  EXPECT_TRUE(small.write(0x8000, 5));
  EXPECT_EQ(small.chr(0x0000), 2);

  EXPECT_TRUE(rig.write(0xF000, 3));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_TRUE(rig.write(0xF000, 0x0F));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 14}));
  EXPECT_TRUE(rig.write(0xF000, 0x13));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 0}));
  EXPECT_TRUE(rig.write(0xF000, 0xE3));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 0x99));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_TRUE(rig.write(0xF000, 0x10));
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));

  EXPECT_TRUE(small.write(0xF000, 1));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 2}));
  EXPECT_TRUE(small.write(0xF000, 2));
  EXPECT_EQ(small.read(0x8000), (CpuAnswer{true, 0}));

  Rig none(markedImage(sunsoftHeader(68, 8, 32), 16, 256), {.prgRamBytes = 0});
  EXPECT_TRUE(none.write(0xF000, 0x10));
  EXPECT_EQ(none.read(0x6000), (CpuAnswer{false, 0x5A}));
}

// "INES Mapper 068", CHR Nametable ROM bank 0 and 1, Nametable control, Nametable Mirroring
// Behavior and its note.
TEST(Sunsoft4Board, TheNametableRomBanksStandInForCiramUnderE000BitFour) {
  Rig rig = burner();
  EXPECT_TRUE(rig.write(0xC000, 0x05));
  EXPECT_EQ(sunsoft4Of(rig).nametableBanks[0], 5);
  EXPECT_TRUE(rig.write(0xD000, 0x86));
  EXPECT_EQ(sunsoft4Of(rig).nametableBanks[1], 6);
  EXPECT_TRUE(rig.write(0xE000, 0x10));
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0x85);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_FALSE(pins.ciramA10);
  }
  EXPECT_TRUE(rig.ppuRead(0x2001).first);
  EXPECT_EQ(rig.ppuRead(0x2001).second.data, 0);
  EXPECT_EQ(rig.ppuRead(0x23FF).second.data, 0x7A);
  {
    const auto [answered, pins] = rig.ppuRead(0x2400);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0x86);
    EXPECT_TRUE(pins.ciramA10);
  }
  EXPECT_EQ(rig.ppuRead(0x2800).second.data, 0x85);
  EXPECT_EQ(rig.ppuRead(0x2C00).second.data, 0x86);
  EXPECT_EQ(rig.ppuRead(0x3000).second.data, 0x85);
  EXPECT_EQ(rig.ppuRead(0x3C00).second.data, 0x86);
  EXPECT_TRUE(rig.ppuWrite(0x2000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0x85 * kChrBank], 0x85);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0x85);

  const auto four = [&] {
    return std::array<std::uint8_t, 4>{rig.ppuRead(0x2000).second.data,
                                       rig.ppuRead(0x2400).second.data,
                                       rig.ppuRead(0x2800).second.data,
                                       rig.ppuRead(0x2C00).second.data};
  };
  EXPECT_TRUE(rig.write(0xE000, 0x11));
  EXPECT_EQ(four(), (std::array<std::uint8_t, 4>{0x85, 0x85, 0x86, 0x86}));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0xE000, 0x12));
  EXPECT_EQ(four(), (std::array<std::uint8_t, 4>{0x85, 0x85, 0x85, 0x85}));
  EXPECT_FALSE(rig.ppuRead(0x2C00).second.ciramA10);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_TRUE(rig.write(0xE000, 0x13));
  EXPECT_EQ(four(), (std::array<std::uint8_t, 4>{0x86, 0x86, 0x86, 0x86}));
  EXPECT_TRUE(rig.ppuRead(0x2000).second.ciramA10);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_TRUE(rig.write(0xE000, 0x10));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.write(0xE000, 0x00));
  {
    const auto [answered, pins] = rig.ppuRead(0x2000);
    EXPECT_FALSE(answered);
    EXPECT_EQ(pins.data, 0x5A);
    EXPECT_TRUE(pins.ciramEnable);
  }

  Rig half(markedImage(sunsoftHeader(68, 8, 16), 16, 128));
  EXPECT_TRUE(half.write(0xC000, 5));
  EXPECT_TRUE(half.write(0xE000, 0x10));
  EXPECT_TRUE(half.ppuRead(0x2000).first);
  EXPECT_EQ(half.ppuRead(0x2000).second.data, 5);
}

// "INES Mapper 068", Nametable control, Nametable Mirroring Behavior; "Mirroring";
// "Cartridge connector", CIRAM A10 and /CE.
TEST(Sunsoft4Board, TheArrangementFollowsBitsOneAndZeroAndTheBoardIsAValue) {
  Rig rig = burner();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  EXPECT_TRUE(rig.write(0xE000, 1));
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(rig.write(0xE000, 2));
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  EXPECT_TRUE(rig.write(0xE000, 3));
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenUpper);
  EXPECT_TRUE(rig.write(0xEFFF, 0xED));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_FALSE(rig.ppuRead(0x2000).first);
  EXPECT_TRUE(rig.write(0xE000, 0));
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);

  EXPECT_EQ(Sunsoft4{}, Sunsoft4{});
  EXPECT_NE((Sunsoft4{.chrBanks = {0, 0, 0, 1}}), Sunsoft4{});
  EXPECT_NE((Sunsoft4{.nametableBanks = {0, 1}}), Sunsoft4{});
  EXPECT_NE((Sunsoft4{.nametableControl = 1}), Sunsoft4{});
  EXPECT_NE((Sunsoft4{.prgBank = 1}), Sunsoft4{});
  EXPECT_FALSE(irqAsserted(Sunsoft4{}));
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
}

// ---- SunsoftMachine ----

// "Sunsoft FME-7", IRQ Operation, How to Use the IRQ Generator; "CPU interrupts", Detailed
// interrupt behavior; "APU Frame Counter", bit 6. Cycle 1 is the reset sequence's first: the
// control write lands on cycle 49, the counter passes $0000 on cycle 149, the jump spanning
// cycles 148-150 polls before 150, the interrupt sequence is 151-157, INC 158-162, the
// acknowledging store 171-174 and RTI 175-180.
TEST(SunsoftMachine, TheFme7CounterInterruptReachesTheCpuAndItsHandlerAcknowledges) {
  ASSERT_EQ(kFme7IrqProgram.size(), 39u);
  Nes m(NesConfig{.rom = fme7IrqImage()});
  stepCycles(m, 49);
  EXPECT_EQ(fme7Of(m.state().board).counter, 99);
  stepCycles(m, 108);
  EXPECT_EQ(m.state().ram[5], 0);
  EXPECT_TRUE(fme7Of(m.state().board).irq);
  stepCycles(m, 5);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 11);
  EXPECT_TRUE(fme7Of(m.state().board).irq);
  stepCycles(m, 1);
  EXPECT_FALSE(fme7Of(m.state().board).irq);
  EXPECT_EQ(fme7Of(m.state().board).counter, 65510);
  stepCycles(m, 6);
  EXPECT_EQ(fme7Of(m.state().board).counter, 65504);
  EXPECT_EQ(m.state().ram[5], 1);
  EXPECT_TRUE(fme7Of(m.state().board).irqEnabled);
  EXPECT_TRUE(fme7Of(m.state().board).counterEnabled);
  (void)m.run((66000 - 180) * 12);
  EXPECT_EQ(m.state().ram[5], 2);
  EXPECT_FALSE(fme7Of(m.state().board).irq);
  EXPECT_EQ(fme7Of(m.state().board).counter, 65220);
}

// "INES Mapper 067", IRQ enable, Interrupt Acknowledge, IRQ Operation; "CPU interrupts"; "APU
// Frame Counter", bit 6. The $D800 write lands on cycle 31, the counter passes $0000 on cycle
// 131, the jump spanning 130-132 polls before 132, the sequence is 133-139, INC 140-144, the
// store 145-148 and RTI 149-154.
TEST(SunsoftMachine, TheSunsoft3CounterInterruptReachesTheCpuAndTheCounterStaysPaused) {
  ASSERT_EQ(kSunsoft3IrqProgram.size(), 24u);
  Nes m(NesConfig{.rom = sunsoft3IrqImage()});
  stepCycles(m, 31);
  EXPECT_EQ(sunsoft3Of(m.state().board).counter, 99);
  stepCycles(m, 108);
  EXPECT_EQ(m.state().ram[5], 0);
  EXPECT_TRUE(sunsoft3Of(m.state().board).irq);
  stepCycles(m, 5);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 3);
  EXPECT_TRUE(sunsoft3Of(m.state().board).irq);
  stepCycles(m, 1);
  const Sunsoft3& chip = sunsoft3Of(m.state().board);
  EXPECT_FALSE(chip.irq);
  EXPECT_EQ(chip.counter, 0xFFFF);
  EXPECT_FALSE(chip.counting);
  EXPECT_FALSE(chip.lowByteNext);
  (void)m.run(2 * kFrame);
  EXPECT_EQ(m.state().ram[5], 1);
  EXPECT_EQ(sunsoft3Of(m.state().board).counter, 0xFFFF);
  EXPECT_FALSE(sunsoft3Of(m.state().board).counting);
}

// "INES Mapper 068", CHR Nametable ROM bank 0 and 1, Nametable control; "PPU rendering", the
// background's fetches; "PPU palettes".
TEST(SunsoftMachine, TheSunsoft4DrawsItsNametablesFromChrRom) {
  const Bytes image = nametableRomImage();
  const auto withControl = [](std::uint8_t control) {
    return [control](NesState& state) {
      sunsoft4Of(state.board).nametableControl = control;
      sunsoft4Of(state.board).nametableBanks = {0, 1};
    };
  };
  expectEveryDot(pictureOf(image, withControl(0x10)), kColour[0][0]);
  expectEveryDot(pictureOf(image, withControl(0x13)), kBackdrop);
  expectEveryDot(pictureOf(image, withControl(0x00)), kBackdrop);
}

// "Cartridge connector", the pin list: no reset line reaches a board, so a reset leaves each
// one as it stood.
TEST(SunsoftMachine, ASnapshotCarriesEachBoardAndAnotherBoardsIsRefused) {
  const Bytes fme7Image = fme7IrqImage();
  const Bytes sunsoft3Image = sunsoft3IrqImage();
  const Bytes sunsoft4Image = nametableRomImage();
  Nes a(NesConfig{.rom = fme7Image});
  Nes b(NesConfig{.rom = sunsoft3Image});
  Nes d(NesConfig{.rom = sunsoft4Image});
  (void)a.run(300 * 12);
  (void)b.run(300 * 12);
  (void)d.run(300 * 12);

  const Fme7 ran = fme7Of(a.state().board);
  EXPECT_EQ(ran.counter, 65384);
  EXPECT_FALSE(ran.irq);
  EXPECT_TRUE(ran.irqEnabled);
  EXPECT_TRUE(ran.counterEnabled);
  EXPECT_EQ(ran.command, 0x0D);
  Nes a2(NesConfig{.rom = fme7Image});
  a2.restore(a.state());
  EXPECT_EQ(fme7Of(a2.state().board), ran);
  a.reset();
  EXPECT_EQ(fme7Of(a.state().board), ran);
  stepCycles(a, 7);
  EXPECT_EQ(fme7Of(a.state().board).counter, 65377);

  const Sunsoft3& three = sunsoft3Of(b.state().board);
  EXPECT_EQ(three.counter, 0xFFFF);
  EXPECT_FALSE(three.counting);
  EXPECT_FALSE(three.irq);
  Nes b2(NesConfig{.rom = sunsoft3Image});
  b2.restore(b.state());
  EXPECT_EQ(sunsoft3Of(b2.state().board), three);

  EXPECT_EQ(sunsoft4Of(d.state().board), Sunsoft4{});
  Nes d2(NesConfig{.rom = sunsoft4Image});
  d2.restore(d.state());
  EXPECT_EQ(sunsoft4Of(d2.state().board), Sunsoft4{});

  EXPECT_EQ(restoreRefusal(a, b.state()),
            "a snapshot of another cartridge: its board is not this machine's");
  EXPECT_EQ(restoreRefusal(b, d.state()),
            "a snapshot of another cartridge: its board is not this machine's");
}

// ---- Fme7Sound ----

// "Sunsoft 5B audio", Audio Register Select, Audio Register Write, Internal audio registers;
// YM2149 data sheet, Table 3.
TEST(Fme7Sound, PowerOnAndTheRegistersLoadThroughTheTwoPorts) {
  const Fme7 chip{};
  for (const std::uint8_t value : chip.registers) EXPECT_EQ(value, 0);
  EXPECT_EQ(chip.audioDivider, 0);
  for (const std::uint16_t counter : chip.toneCounters) EXPECT_EQ(counter, 0);
  for (const bool output : chip.toneOutputs) EXPECT_FALSE(output);
  EXPECT_EQ(chip.noiseCounter, 0);
  EXPECT_EQ(chip.noise, 1u);
  EXPECT_EQ(chip.envelopeCounter, 0);
  EXPECT_EQ(chip.envelopeLevel, 0);
  EXPECT_FALSE(chip.envelopeRising);
  EXPECT_FALSE(chip.envelopeHolding);
  EXPECT_EQ(audioLevel(Fme7{}), 0);

  Rig rig = gimmick();
  const std::array<std::pair<std::uint8_t, std::uint8_t>, 16> writes{{{0x00, 0xFF},
                                                                      {0x01, 0xFF},
                                                                      {0x02, 0xAB},
                                                                      {0x03, 0xF5},
                                                                      {0x04, 0xCD},
                                                                      {0x05, 0xFA},
                                                                      {0x06, 0xFF},
                                                                      {0x07, 0xFF},
                                                                      {0x08, 0xFF},
                                                                      {0x09, 0xF7},
                                                                      {0x0A, 0xE3},
                                                                      {0x0B, 0x12},
                                                                      {0x0C, 0x34},
                                                                      {0x0D, 0xFA},
                                                                      {0x0E, 0xFF},
                                                                      {0x0F, 0xFF}}};
  const std::array<std::uint8_t, 16> held{0xFF, 0x0F, 0xAB, 0x05, 0xCD, 0x0A, 0x1F, 0x3F,
                                          0x1F, 0x17, 0x03, 0x12, 0x34, 0x0A, 0x00, 0x00};
  for (std::size_t i = 0; i < writes.size(); ++i) {
    ssg(rig, writes[i].first, writes[i].second);
    EXPECT_EQ(fme7Of(rig).registers[i], held[i]) << "register " << i;
  }
  EXPECT_TRUE(rig.write(0xC000, 0x10));
  EXPECT_EQ(fme7Of(rig).audioSelect, 0x10);
  EXPECT_TRUE(rig.write(0xE000, 0x55));
  EXPECT_EQ(fme7Of(rig).registers[0], 0xFF);
  EXPECT_TRUE(rig.write(0xC000, 0xF0));
  EXPECT_TRUE(rig.write(0xE000, 0x55));
  EXPECT_EQ(fme7Of(rig).registers[0], 0xFF);
  EXPECT_TRUE(rig.write(0xC000, 0x00));
  EXPECT_TRUE(rig.write(0xE000, 0x55));
  EXPECT_EQ(fme7Of(rig).registers[0], 0x55);
  EXPECT_TRUE(rig.write(0xC000, 0x21));
  EXPECT_TRUE(rig.write(0xE000, 7));
  EXPECT_EQ(fme7Of(rig).registers[1], 0x0F);
  EXPECT_TRUE(rig.write(0xDFFF, 2));
  EXPECT_TRUE(rig.write(0xFFFF, 0x66));
  EXPECT_EQ(fme7Of(rig).registers[2], 0x66);

  // The write lands after the presentation's step, which saw the period still 0.
  Rig fresh = gimmick();
  cycles(fresh, 14);
  ssg(fresh, 0, 5);
  EXPECT_TRUE(fme7Of(fresh).toneOutputs[0]);
  EXPECT_EQ(fme7Of(fresh).toneCounters[0], 0);
  EXPECT_EQ(fme7Of(fresh).registers[0], 5);
  cycles(fresh, 16);
  EXPECT_EQ(fme7Of(fresh).toneCounters[0], 1);
  EXPECT_TRUE(fme7Of(fresh).toneOutputs[0]);

  Rig fme7 = batman();
  ssg(fme7, 8, 0x0F);
  for (const std::uint8_t value : fme7Of(fme7).registers) EXPECT_EQ(value, 0);
  EXPECT_EQ(audioLevel(fme7Of(fme7)), 0);
}

// "Sunsoft 5B audio", Sound, the counter form, Tone; YM2149 data sheet, (1).
TEST(Fme7Sound, TheTonesFlipEverySixteenthCycleTimesTheirPeriod) {
  Rig rig = gimmick();
  const Fme7& chip = fme7Of(rig);
  const auto outputs = [&] { return chip.toneOutputs; };
  cycles(rig, 15);
  EXPECT_EQ(chip.audioDivider, 15);
  EXPECT_EQ(outputs(), (std::array<bool, 3>{false, false, false}));
  EXPECT_EQ(chip.toneCounters, (std::array<std::uint16_t, 3>{0, 0, 0}));
  cycles(rig, 1);  // presentation 16
  EXPECT_EQ(chip.audioDivider, 16);
  EXPECT_EQ(outputs(), (std::array<bool, 3>{true, true, true}));
  EXPECT_EQ(chip.toneCounters, (std::array<std::uint16_t, 3>{0, 0, 0}));
  cycles(rig, 16);  // presentation 32
  EXPECT_EQ(outputs(), (std::array<bool, 3>{false, false, false}));
  EXPECT_EQ(chip.audioDivider, 0);
  ssg(rig, 0, 3);  // presentations 33 and 34
  cycles(rig, 14);  // presentation 48
  EXPECT_EQ(chip.toneCounters[0], 1);
  EXPECT_FALSE(chip.toneOutputs[0]);
  EXPECT_TRUE(chip.toneOutputs[1]);
  EXPECT_TRUE(chip.toneOutputs[2]);
  cycles(rig, 16);  // presentation 64
  EXPECT_EQ(chip.toneCounters[0], 2);
  cycles(rig, 16);  // presentation 80
  EXPECT_EQ(chip.toneCounters[0], 0);
  EXPECT_TRUE(chip.toneOutputs[0]);
  cycles(rig, 48);  // presentation 128
  EXPECT_FALSE(chip.toneOutputs[0]);
  EXPECT_EQ(chip.toneCounters[0], 0);
  ssg(rig, 1, 0x0F);  // presentations 129 and 130: period $F03
  cycles(rig, 14);    // presentation 144
  EXPECT_EQ(chip.toneCounters[0], 1);
  cycles(rig, 1600);  // presentation 1744
  EXPECT_EQ(chip.toneCounters[0], 101);
  ssg(rig, 1, 0);   // presentations 1745 and 1746: period 3 with the counter past it
  cycles(rig, 14);  // presentation 1760
  EXPECT_TRUE(chip.toneOutputs[0]);
  EXPECT_EQ(chip.toneCounters[0], 0);
  ssg(rig, 0, 1);   // presentations 1761 and 1762
  cycles(rig, 14);  // presentation 1776
  EXPECT_FALSE(chip.toneOutputs[0]);
  cycles(rig, 16);  // presentation 1792
  EXPECT_TRUE(chip.toneOutputs[0]);
  ssg(rig, 0, 0);   // presentations 1793 and 1794
  cycles(rig, 14);  // presentation 1808
  EXPECT_FALSE(chip.toneOutputs[0]);
  cycles(rig, 16);  // presentation 1824
  EXPECT_TRUE(chip.toneOutputs[0]);
  EXPECT_FALSE(chip.toneOutputs[1]);
  EXPECT_FALSE(chip.toneOutputs[2]);
  ssg(rig, 2, 2);   // presentations 1825 and 1826
  ssg(rig, 4, 4);   // presentations 1827 and 1828
  cycles(rig, 12);  // presentation 1840
  EXPECT_EQ(chip.toneCounters[1], 1);
  EXPECT_EQ(chip.toneCounters[2], 1);
  EXPECT_FALSE(chip.toneOutputs[0]);
  cycles(rig, 16);  // presentation 1856
  EXPECT_TRUE(chip.toneOutputs[1]);
  EXPECT_EQ(chip.toneCounters[1], 0);
  EXPECT_EQ(chip.toneCounters[2], 2);
  EXPECT_TRUE(chip.toneOutputs[0]);
  cycles(rig, 32);  // presentation 1888
  EXPECT_FALSE(chip.toneOutputs[1]);
  EXPECT_TRUE(chip.toneOutputs[2]);
  EXPECT_EQ(chip.toneCounters[2], 0);
  EXPECT_TRUE(chip.toneOutputs[0]);
  EXPECT_EQ(chip.audioDivider, 0);
  const Fme7 before = chip;
  (void)rig.present(0x1000);
  (void)rig.ppuRead(0x0000);
  EXPECT_EQ(chip, before);
}

// "Sunsoft 5B audio", Noise; YM2149 data sheet, (2).
TEST(Fme7Sound, TheNoiseRegisterShiftsEveryThirtySecondCycleTimesItsPeriod) {
  Rig rig = gimmick();
  const Fme7& chip = fme7Of(rig);
  cycles(rig, 31);
  EXPECT_EQ(chip.noise, 1u);
  EXPECT_EQ(chip.noiseCounter, 0);
  const std::array<std::uint32_t, 18> sequence{
      0x10000, 0x08000, 0x04000, 0x02000, 0x01000, 0x00800, 0x00400, 0x00200, 0x00100,
      0x00080, 0x00040, 0x00020, 0x00010, 0x00008, 0x10004, 0x08002, 0x04001, 0x12000};
  for (std::size_t shift = 0; shift < sequence.size(); ++shift) {
    cycles(rig, shift == 0 ? 1 : 32);
    EXPECT_EQ(chip.noise, sequence[shift]) << "shift " << shift + 1;
    EXPECT_EQ(chip.noiseCounter, 0);
  }
  EXPECT_EQ(chip.noise & 1u, 0u);  // presentation 576, the 18th
  ssg(rig, 6, 5);   // presentations 577 and 578
  cycles(rig, 30);  // presentation 608
  EXPECT_EQ(chip.noiseCounter, 1);
  EXPECT_EQ(chip.noise, 0x12000u);
  cycles(rig, 128);  // presentation 736
  EXPECT_EQ(chip.noiseCounter, 0);
  EXPECT_EQ(chip.noise, 0x09000u);
  ssg(rig, 6, 0xFF);  // presentations 737 and 738
  EXPECT_EQ(chip.registers[6], 0x1F);
  cycles(rig, 990);  // presentation 1728
  EXPECT_EQ(chip.noise, 0x04800u);
  EXPECT_EQ(chip.noiseCounter, 0);
}

// "Sunsoft 5B audio", Envelope, Period, Shape and its table; YM2149 data sheet, (5), (6) and
// Table 4.
TEST(Fme7Sound, TheEnvelopeStepsAtItsPeriodAndTakesEachShape) {
  Rig rig = gimmick();
  const Fme7& chip = fme7Of(rig);
  const auto level = [&] { return chip.envelopeLevel; };
  cycles(rig, 16);  // presentation 16
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeHolding);

  // $00: falling, then 0 held.
  ssg(rig, 0x0D, 0x00);  // presentations 17 and 18
  EXPECT_EQ(level(), 31);
  EXPECT_FALSE(chip.envelopeRising);
  EXPECT_FALSE(chip.envelopeHolding);
  EXPECT_EQ(chip.envelopeCounter, 0);
  cycles(rig, 14);  // presentation 32
  EXPECT_EQ(level(), 30);
  cycles(rig, 464);  // presentation 496
  EXPECT_EQ(level(), 1);
  cycles(rig, 16);  // presentation 512
  EXPECT_EQ(level(), 0);
  EXPECT_FALSE(chip.envelopeHolding);
  cycles(rig, 16);  // presentation 528
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeHolding);
  cycles(rig, 160);  // presentation 688
  EXPECT_EQ(level(), 0);

  // $04: rising, then 0 held.
  ssg(rig, 0x0D, 0x04);  // presentations 689 and 690
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeRising);
  EXPECT_FALSE(chip.envelopeHolding);
  cycles(rig, 14);  // presentation 704
  EXPECT_EQ(level(), 1);
  cycles(rig, 480);  // presentation 1184
  EXPECT_EQ(level(), 31);
  cycles(rig, 16);  // presentation 1200
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeHolding);

  // $08: a falling sawtooth.
  ssg(rig, 0x0D, 0x08);  // presentations 1201 and 1202
  EXPECT_EQ(level(), 31);
  cycles(rig, 14);  // presentation 1216
  EXPECT_EQ(level(), 30);
  cycles(rig, 480);  // presentation 1696
  EXPECT_EQ(level(), 0);
  EXPECT_FALSE(chip.envelopeHolding);
  cycles(rig, 16);  // presentation 1712
  EXPECT_EQ(level(), 31);
  cycles(rig, 16);  // presentation 1728
  EXPECT_EQ(level(), 30);

  // $0A: a triangle from the top, each end standing one step.
  ssg(rig, 0x0D, 0x0A);  // presentations 1729 and 1730
  EXPECT_EQ(level(), 31);
  cycles(rig, 14);  // presentation 1744
  EXPECT_EQ(level(), 30);
  cycles(rig, 480);  // presentation 2224
  EXPECT_EQ(level(), 0);
  EXPECT_FALSE(chip.envelopeRising);
  cycles(rig, 16);  // presentation 2240
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeRising);
  cycles(rig, 16);  // presentation 2256
  EXPECT_EQ(level(), 1);
  cycles(rig, 480);  // presentation 2736
  EXPECT_EQ(level(), 31);
  cycles(rig, 16);  // presentation 2752
  EXPECT_EQ(level(), 31);
  EXPECT_FALSE(chip.envelopeRising);
  cycles(rig, 16);  // presentation 2768
  EXPECT_EQ(level(), 30);

  // $0B: falling, then 31 held.
  ssg(rig, 0x0D, 0x0B);  // presentations 2769 and 2770
  EXPECT_EQ(level(), 31);
  cycles(rig, 14);  // presentation 2784
  EXPECT_EQ(level(), 30);
  cycles(rig, 480);  // presentation 3264
  EXPECT_EQ(level(), 0);
  cycles(rig, 16);  // presentation 3280
  EXPECT_EQ(level(), 31);
  EXPECT_TRUE(chip.envelopeHolding);
  cycles(rig, 32);  // presentation 3312
  EXPECT_EQ(level(), 31);

  // $0D: rising, then 31 held.
  ssg(rig, 0x0D, 0x0D);  // presentations 3313 and 3314
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeRising);
  cycles(rig, 14);  // presentation 3328
  EXPECT_EQ(level(), 1);
  cycles(rig, 480);  // presentation 3808
  EXPECT_EQ(level(), 31);
  EXPECT_FALSE(chip.envelopeHolding);
  cycles(rig, 16);  // presentation 3824
  EXPECT_EQ(level(), 31);
  EXPECT_TRUE(chip.envelopeHolding);

  // $0F: rising, then 0 held.
  ssg(rig, 0x0D, 0x0F);  // presentations 3825 and 3826
  EXPECT_EQ(level(), 0);
  cycles(rig, 14);  // presentation 3840
  EXPECT_EQ(level(), 1);
  cycles(rig, 480);  // presentation 4320
  EXPECT_EQ(level(), 31);
  cycles(rig, 16);  // presentation 4336
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeHolding);

  // $09: falling, then 0 held.
  ssg(rig, 0x0D, 0x09);  // presentations 4337 and 4338
  EXPECT_EQ(level(), 31);
  cycles(rig, 14);  // presentation 4352
  EXPECT_EQ(level(), 30);
  cycles(rig, 480);  // presentation 4832
  EXPECT_EQ(level(), 0);
  EXPECT_FALSE(chip.envelopeHolding);
  cycles(rig, 16);  // presentation 4848
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeHolding);

  // $0C: a rising sawtooth.
  ssg(rig, 0x0D, 0x0C);  // presentations 4849 and 4850
  EXPECT_EQ(level(), 0);
  cycles(rig, 14);  // presentation 4864
  EXPECT_EQ(level(), 1);
  cycles(rig, 480);  // presentation 5344
  EXPECT_EQ(level(), 31);
  cycles(rig, 16);  // presentation 5360
  EXPECT_EQ(level(), 0);
  EXPECT_FALSE(chip.envelopeHolding);
  EXPECT_TRUE(chip.envelopeRising);
  cycles(rig, 16);  // presentation 5376
  EXPECT_EQ(level(), 1);

  // $0E: a triangle from the bottom.
  ssg(rig, 0x0D, 0x0E);  // presentations 5377 and 5378
  EXPECT_EQ(level(), 0);
  cycles(rig, 14);  // presentation 5392
  EXPECT_EQ(level(), 1);
  cycles(rig, 480);  // presentation 5872
  EXPECT_EQ(level(), 31);
  cycles(rig, 16);  // presentation 5888
  EXPECT_EQ(level(), 31);
  EXPECT_FALSE(chip.envelopeRising);
  cycles(rig, 16);  // presentation 5904
  EXPECT_EQ(level(), 30);

  // $01-$03 as $00 and $05-$07 as $04; bits 7-4 dropped.
  ssg(rig, 0x0D, 0x03);  // presentations 5905 and 5906
  EXPECT_EQ(level(), 31);
  EXPECT_FALSE(chip.envelopeRising);
  cycles(rig, 14);  // presentation 5920
  EXPECT_EQ(level(), 30);
  ssg(rig, 0x0D, 0x06);  // presentations 5921 and 5922
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeRising);
  cycles(rig, 14);  // presentation 5936
  EXPECT_EQ(level(), 1);
  ssg(rig, 0x0D, 0xF8);  // presentations 5937 and 5938
  EXPECT_EQ(chip.registers[0x0D], 8);
  EXPECT_EQ(level(), 31);

  // The period.
  ssg(rig, 0x0B, 2);  // presentations 5939 and 5940
  cycles(rig, 12);    // presentation 5952
  EXPECT_EQ(level(), 31);
  EXPECT_EQ(chip.envelopeCounter, 1);
  cycles(rig, 16);  // presentation 5968
  EXPECT_EQ(level(), 30);
  EXPECT_EQ(chip.envelopeCounter, 0);
  ssg(rig, 0x0C, 1);  // presentations 5969 and 5970: period $0102
  cycles(rig, 14);    // presentation 5984
  EXPECT_EQ(chip.envelopeCounter, 1);
  cycles(rig, 4096);  // presentation 10080
  EXPECT_EQ(chip.envelopeCounter, 257);
  cycles(rig, 16);  // presentation 10096
  EXPECT_EQ(level(), 29);
  EXPECT_EQ(chip.envelopeCounter, 0);
  cycles(rig, 1600);  // presentation 11696
  EXPECT_EQ(chip.envelopeCounter, 100);
  ssg(rig, 0x0D, 0x0C);  // presentations 11697 and 11698
  EXPECT_EQ(level(), 0);
  EXPECT_TRUE(chip.envelopeRising);
  EXPECT_FALSE(chip.envelopeHolding);
  EXPECT_EQ(chip.envelopeCounter, 0);
  cycles(rig, 14);  // presentation 11712
  EXPECT_EQ(chip.envelopeCounter, 1);
  EXPECT_EQ(level(), 0);
}

// "Sunsoft 5B audio", Tone, the mixer and volume paragraphs; YM2149 data sheet, (3).
TEST(Fme7Sound, TheMixerRegisterGatesEachChannelsToneAndNoise) {
  Fme7 chip{};
  chip.registers[8] = 0x0F;
  chip.toneOutputs[0] = true;
  chip.noise = 1;
  EXPECT_EQ(audioLevel(chip), 10922);
  chip.noise = 2;
  EXPECT_EQ(audioLevel(chip), 0);
  chip.registers[7] = 0x08;
  EXPECT_EQ(audioLevel(chip), 10922);
  chip.toneOutputs[0] = false;
  EXPECT_EQ(audioLevel(chip), 0);
  chip.registers[7] = 0x01;
  chip.noise = 1;
  EXPECT_EQ(audioLevel(chip), 10922);
  chip.noise = 2;
  EXPECT_EQ(audioLevel(chip), 0);
  chip.registers[7] = 0x09;
  EXPECT_EQ(audioLevel(chip), 10922);
  chip.registers[7] = 0x3F;
  chip.registers[9] = 0x0F;
  chip.registers[10] = 0x0F;
  EXPECT_EQ(audioLevel(chip), 32766);
  chip.registers[9] = 0x0E;
  chip.registers[10] = 0x01;
  EXPECT_EQ(audioLevel(chip), 10922 + 7732 + 87);
  chip.registers[9] = 0x0F;
  chip.registers[10] = 0x0F;
  chip.registers[7] = 0x3E;
  chip.toneOutputs = {false, false, true};
  EXPECT_EQ(audioLevel(chip), 21844);
  chip.registers[7] = 0x3D;
  EXPECT_EQ(audioLevel(chip), 21844);
  chip.registers[7] = 0x3B;
  chip.toneOutputs = {false, false, false};
  EXPECT_EQ(audioLevel(chip), 21844);
  chip.registers[7] = 0x07;
  chip.noise = 1;
  EXPECT_EQ(audioLevel(chip), 32766);
  chip.noise = 2;
  EXPECT_EQ(audioLevel(chip), 0);
}

// "Sunsoft 5B audio", Envelope's table, Output; YM2149 data sheet, (4), Fig. 1.
TEST(Fme7Sound, TheLevelIsTheLogarithmicDacOverThreeChannels) {
  const std::array<std::int16_t, 32> dac{0,    0,    73,   87,   103,  123,  146,  173,
                                         206,  245,  291,  345,  410,  488,  580,  689,
                                         819,  973,  1157, 1375, 1634, 1942, 2308, 2743,
                                         3261, 3875, 4606, 5474, 6506, 7732, 9190, 10922};
  Fme7 chip{};
  chip.registers[7] = 0x3F;
  for (std::size_t volume = 0; volume < 16; ++volume) {
    chip.registers[8] = static_cast<std::uint8_t>(volume);
    EXPECT_EQ(audioLevel(chip), volume == 0 ? 0 : dac[2 * volume + 1]) << "volume " << volume;
  }
  chip.registers[8] = 0x10;
  for (std::uint8_t level = 0; level < 32; ++level) {
    chip.envelopeLevel = level;
    EXPECT_EQ(audioLevel(chip), dac[level]) << "level " << +level;
  }
  chip.registers[8] = 0x1F;
  chip.envelopeLevel = 2;
  EXPECT_EQ(audioLevel(chip), 73);
  chip.registers[8] = 0x0F;
  chip.registers[9] = 0x10;
  chip.envelopeLevel = 30;
  chip.registers[10] = 0x01;
  EXPECT_EQ(audioLevel(chip), 10922 + 9190 + 87);
  chip.registers[9] = 0x0F;
  chip.registers[10] = 0x0F;
  EXPECT_EQ(audioLevel(chip), 32766);
  EXPECT_EQ(apuMix(ApuState{}, audioLevel(chip)), 32767);
}

// "Sunsoft 5B audio", Sound: "None of the various generators ... can be halted"; "Sunsoft
// FME-7", Differences.
TEST(Fme7Sound, NothingHaltsAGeneratorAndTheFme7HasNone) {
  Rig rig = gimmick();
  const Fme7& chip = fme7Of(rig);
  ssg(rig, 7, 0x3F);  // presentations 1 and 2
  ssg(rig, 8, 0);     // presentations 3 and 4
  cycles(rig, 12);    // presentation 16
  EXPECT_EQ(chip.toneOutputs, (std::array<bool, 3>{true, true, true}));
  EXPECT_EQ(audioLevel(chip), 0);
  cycles(rig, 16);  // presentation 32
  EXPECT_EQ(chip.toneOutputs, (std::array<bool, 3>{false, false, false}));
  EXPECT_EQ(chip.noise, 0x10000u);
  ssg(rig, 0x0D, 8);  // presentations 33 and 34
  ssg(rig, 8, 0);     // presentations 35 and 36
  cycles(rig, 12);    // presentation 48
  EXPECT_EQ(chip.envelopeLevel, 30);
  EXPECT_EQ(audioLevel(chip), 0);

  Rig fme7 = batman();
  cycles(fme7, 64);
  EXPECT_EQ(fme7Of(fme7), Fme7{});
  EXPECT_EQ(audioLevel(fme7Of(fme7)), 0);
  Rig horizontal(markedImage(sunsoftHeader(69, 16, 16), 32, 128));
  cycles(horizontal, 64);
  EXPECT_EQ(fme7Of(horizontal), Fme7{});
  Rig fresh = gimmick();
  cycles(fresh, 64);
  EXPECT_EQ(fme7Of(fresh).audioDivider, 0);
  EXPECT_EQ(fme7Of(fresh).toneOutputs, (std::array<bool, 3>{false, false, false}));
  EXPECT_EQ(fme7Of(fresh).noise, 0x08000u);
  EXPECT_TRUE(fme7Of(fresh).envelopeHolding);
  EXPECT_NE(fme7Of(fresh), Fme7{});
}

// "Sunsoft 5B audio", Internal audio registers: the generator is part of the board's value.
TEST(Fme7Sound, TheBoardIsAValueWithItsSound) {
  EXPECT_NE((Fme7{.registers = {1}}), Fme7{});
  EXPECT_NE((Fme7{.audioDivider = 1}), Fme7{});
  EXPECT_NE((Fme7{.toneCounters = {1, 0, 0}}), Fme7{});
  EXPECT_NE((Fme7{.toneOutputs = {true, false, false}}), Fme7{});
  EXPECT_NE((Fme7{.noiseCounter = 1}), Fme7{});
  EXPECT_NE((Fme7{.noise = 2}), Fme7{});
  EXPECT_NE((Fme7{.envelopeCounter = 1}), Fme7{});
  EXPECT_NE((Fme7{.envelopeLevel = 1}), Fme7{});
  EXPECT_NE((Fme7{.envelopeRising = true}), Fme7{});
  EXPECT_NE((Fme7{.envelopeHolding = true}), Fme7{});
  Rig rig = gimmick();
  ssg(rig, 0, 1);
  cycles(rig, 100);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  ASSERT_TRUE(std::holds_alternative<Fme7>(copy));
  EXPECT_EQ(std::get<Fme7>(copy).audioDivider, 6);
}

// ---- SunsoftMachine, the sound ----

// The 5B's level on a Famicom passes through the console's one high-pass, as the DMC's level
// does; on an NES the board is never asked ("Cartridge connector", Comparison). A frame
// holds the output 16 periods before its instant (apuSample in apu.h), so the step on
// cycle 31, 0.83 periods into the first, rings ahead of its edge in frames 0 to 15, and
// frames 16 and 17 hold S(0.17) and S(1.17) of it; the 672 cycles make 18 frames.
TEST(SunsoftMachine, TheFiveBsLevelEntersAFamicomsOutputAndNotAnNess) {
  ASSERT_EQ(kStepProgram.size(), 23u);
  const Bytes image = programImage(sunsoftHeader(69, 16, 16, true), 32, kStepProgram);
  Nes m(famicom(image));
  stepCycles(m, 30);
  EXPECT_EQ(fme7Of(m.state().board).registers[7], 0x3F);
  EXPECT_EQ(fme7Of(m.state().board).registers[8], 0);
  EXPECT_EQ(fme7Of(m.state().board).audioSelect, 8);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 1);  // cycle 31
  EXPECT_EQ(fme7Of(m.state().board).registers[8], 0x0F);
  EXPECT_EQ(boardAudioLevel(m.state().board), 10922);
  EXPECT_EQ(m.state().apu.filter.highPass, 135483041022);
  EXPECT_TRUE(m.takeFrames().empty());
  stepCycles(m, 641);  // through 672
  EXPECT_EQ(m.takeFrames(), (Frames{0, 0, 1, -2, 5, -9, 15, -24, 37, -56, 81, -117, 169, -250, 394,
                                   -728, 7539, 11642}));

  Nes nes(NesConfig{.rom = image});
  stepCycles(nes, 75);
  EXPECT_EQ(boardAudioLevel(nes.state().board), 10922);
  EXPECT_EQ(fme7Of(nes.state().board).audioDivider, 11);
  stepCycles(nes, 597);
  EXPECT_EQ(nes.takeFrames(), Frames(18, 0));
  EXPECT_EQ(nes.state().apu.filter, ApuFilter{});
}

// "Sunsoft 5B audio", Tone: the tone flips on every sixteenth cycle from power-on, 16, 32, 48,
// 64, whatever the registers. Sounding from cycle 31, the tone is a 32-cycle wave, 55 930 Hz,
// beyond the band (apuSample in apu.h): the frames take its half level, 5461, as a step on
// cycle 31 through the console's high-pass, ringing ahead of its edge in frames 0 to 15,
// frame 16 at its midpoint; the 671 cycles make 17 frames.
TEST(SunsoftMachine, AToneSoundsOnAFamicomAtTheChipsClock) {
  const Bytes image = programImage(sunsoftHeader(69, 16, 16, true), 32, kToneProgram);
  Nes m(famicom(image));
  stepCycles(m, 30);
  EXPECT_TRUE(fme7Of(m.state().board).toneOutputs[0]);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 1);  // 31
  EXPECT_EQ(boardAudioLevel(m.state().board), 10922);
  stepCycles(m, 1);  // 32
  EXPECT_FALSE(fme7Of(m.state().board).toneOutputs[0]);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 15);  // through 47
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 1);  // 48
  EXPECT_EQ(boardAudioLevel(m.state().board), 10922);
  stepCycles(m, 15);  // through 63
  EXPECT_EQ(boardAudioLevel(m.state().board), 10922);
  stepCycles(m, 1);  // 64
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 11);  // through 75
  EXPECT_EQ(fme7Of(m.state().board).audioDivider, 11);
  EXPECT_EQ(fme7Of(m.state().board).toneCounters[0], 0);
  stepCycles(m, 596);  // through 671
  EXPECT_EQ(m.takeFrames(), (Frames{0, 0, 0, -2, 3, -6, 11, -17, 27, -40, 59, -84, 122, -180, 284,
                                   -533, 2733}));
}

// The frames depend on the cycles run and not on how the runs are cut or when they are
// drained; a snapshot carries the generator with the rest, and no reset line reaches it.
TEST(SunsoftMachine, TwoFamicomsAgreeAndASnapshotCarriesTheSound) {
  const Bytes image = programImage(sunsoftHeader(69, 16, 16, true), 32, kToneProgram);
  Nes a(famicom(image));
  Nes b(famicom(image));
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

  Nes c(famicom(image));
  c.restore(a.state());
  EXPECT_EQ(c.state(), a.state());
  const Fme7& chip = fme7Of(c.state().board);
  EXPECT_EQ(chip.audioDivider, 30);
  EXPECT_TRUE(chip.toneOutputs[0]);
  EXPECT_EQ(chip.toneCounters[0], 0);
  EXPECT_EQ(chip.registers[7], 0x38);
  EXPECT_EQ(chip.registers[8], 0x0F);
  EXPECT_TRUE(chip.envelopeHolding);
  EXPECT_EQ(chip.envelopeLevel, 0);
  (void)c.run(kFrame);
  (void)a.run(kFrame);
  EXPECT_EQ(c.state(), a.state());
  EXPECT_EQ(c.takeFrames(), a.takeFrames());
  const Fme7 before = fme7Of(a.state().board);
  a.reset();
  EXPECT_EQ(fme7Of(a.state().board), before);
}

}  // namespace
