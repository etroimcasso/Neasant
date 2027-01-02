#include "neasant/mappers/vrc1.h"
#include "neasant/mappers/vrc24.h"
#include "neasant/mappers/vrc3.h"
#include "neasant/mappers/vrc_irq.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "authored_image.h"
#include "rom_harness.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#ifndef NEASANT_NES_TEST_ROMS
#define NEASANT_NES_TEST_ROMS ""
#endif

// The VRC boards without sound on the pins and on the machine: the VRC2 and VRC4 on one struct
// with the interrupt unit the VRC4 shares with the VRC6 and VRC7, the VRC1 and the VRC3. Each
// case names the NESdev wiki page and section it is read from, "VRC2 and VRC4", "VRC IRQ",
// "VRC1", "VRC3", "NES 2.0 submappers", "Mirroring", "Cartridge connector", "iNES", "NES 2.0",
// "CPU interrupts" and "APU Frame Counter", or the CHR banking test's own source.

namespace {

using neasant::AccessSource;
using neasant::Board;
using neasant::boardAudioLevel;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::BusAccess;
using neasant::BusObserver;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::HeaderFormat;
using neasant::irqAsserted;
using neasant::Joypad;
using neasant::JoypadPort;
using neasant::kPictureDots;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::parseCartridgeHeader;
using neasant::PpuPins;
using neasant::Region;
using neasant::Vrc1;
using neasant::Vrc24;
using neasant::Vrc3;
using neasant::VrcIrq;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::chrAt;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::loadRom;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::PictureKeeper;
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
// reads 2j and 2j + 1 at its two halves' first bytes, a 4 KB CHR bank `m` 4m to 4m + 3. With no
// CHR banks the image carries no CHR and no mark is placed there.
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

const Vrc24& vrc24Of(const Board& board) {
  return std::get<Vrc24>(board);
}
const Vrc1& vrc1Of(const Board& board) {
  return std::get<Vrc1>(board);
}
const Vrc3& vrc3Of(const Board& board) {
  return std::get<Vrc3>(board);
}

// A board on a cartridge built from `image`, with the PRG RAM and the CHR RAM the cartridge
// declares. A read on the CPU pins has the data lines holding $5A beforehand, so a read the
// board leaves alone shows it, and `readOpen` holds the byte a case names; a read on the PPU
// pins holds $5A likewise.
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

const Vrc24& vrc24Of(const Rig& rig) {
  return vrc24Of(rig.board);
}
const Vrc1& vrc1Of(const Rig& rig) {
  return vrc1Of(rig.board);
}
const Vrc3& vrc3Of(const Rig& rig) {
  return vrc3Of(rig.board);
}

// The library's shapes the cases run on. Ganbare Goemon Gaiden 2: 256 KB of PRG ROM as 32 banks,
// 256 KB of CHR ROM as 256 banks, horizontal, 8 KB of battery RAM; mapper 21 under submapper 0,
// the pairs (A1, A2) and (A6, A7), so its swap and RAM register is $9004 or $9080 and its
// interrupt registers $F000, $F002, $F004 and $F006. Ganbare Pennant Race: VRC2a. Crisis Force:
// mapper 23 under submapper 0, the pairs (A0, A1) and (A2, A3). Wai Wai World: VRC2b on 350926.
// Gradius II: mapper 25 under submapper 0, the pairs (A1, A0) and (A3, A2). Ganbare Goemon
// Gaiden: VRC2c on 351948 with 8 KB of battery RAM.
Rig goemon2() {
  return Rig(markedImage(vrcHeader(21, 16, 32, false, true), 32, 256));
}
Rig pennant() {
  return Rig(markedImage(vrcHeader(22, 8, 16), 16, 128));
}
Rig crisis() {
  return Rig(markedImage(vrcHeader(23, 8, 16), 16, 128));
}
Rig waiwai() {
  return Rig(markedImage(vrcHeader(23, 8, 16), 16, 128), {.submapper = 3});
}
Rig gradius() {
  return Rig(markedImage(vrcHeader(25, 8, 16), 16, 128));
}
Rig gaiden() {
  return Rig(markedImage(vrcHeader(25, 16, 32, false, true), 32, 256), {.submapper = 3});
}
Rig wired(std::uint8_t mapper, std::uint8_t submapper) {
  return Rig(markedImage(vrcHeader(mapper, 8, 16), 16, 128), {.submapper = submapper});
}
// Ganbare Goemon! Karakuri Douchuu: 128 KB of PRG ROM as 16 banks, 128 KB of CHR ROM as 128
// 1 KB banks, 32 of 4 KB, vertical.
Rig goemon() {
  return Rig(markedImage(vrcHeader(75, 8, 16, true), 16, 128));
}
// Salamander: 128 KB of PRG ROM as 16 marks, eight 16 KB banks, 8 KB of CHR RAM, vertical, the
// 8 KB of PRG RAM an iNES header infers.
Rig salamander() {
  return Rig(markedImage(vrcHeader(73, 8, 0, true), 16, 0));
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

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) (void)machine.step();
}

// A board built for `header` under `overrides` holds a VRC2 or VRC4 at power-on.
void expectVrc24Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Vrc24>(board));
  EXPECT_EQ(std::get<Vrc24>(board), Vrc24{});
}
void expectVrc1Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Vrc1>(board));
  EXPECT_EQ(std::get<Vrc1>(board), Vrc1{});
}
void expectVrc3Accepted(const Header& header, const CartridgeOverrides& overrides = {}) {
  const Board board = boardFor(cartridgeOf(header, overrides));
  ASSERT_TRUE(std::holds_alternative<Vrc3>(board));
  EXPECT_EQ(std::get<Vrc3>(board), Vrc3{});
}

bool required(const char* variable) {
  const char* raw = std::getenv(variable);
  return raw != nullptr && std::string(raw) == "1";
}

// Loads `relative` from `dir`, which the cache variable `option` sets, into `image`, or leaves
// it empty after skipping or failing the case: the case skips naming the option when it is
// unset and the file when it is absent, and either is a failure instead when the environment
// variable `require` is 1.
void loadOrSkip(const std::string& dir, const char* option, const char* require,
                const std::string& relative, std::optional<Bytes>& image) {
  image.reset();
  if (dir.empty()) {
    if (required(require)) {
      ADD_FAILURE() << relative << ": " << option << " is unset and " << require << " is 1";
      return;
    }
    GTEST_SKIP() << relative << ": set " << option << " to run it";
  }
  const std::string path = dir + "/" + relative;
  image = loadRom(path);
  if (!image) {
    if (required(require)) {
      ADD_FAILURE() << path << " is absent and " << require << " is 1";
      return;
    }
    GTEST_SKIP() << path << " is absent";
  }
}

// The VRC4 cycle-mode program: the frame interrupt inhibited; the latch's low nibble 0 through
// $F000 and its high nibble 0 through $F002; the control $07 through $F004, A, E and M set;
// CLI; a jump to itself at $E015. Its handler: INC $05; the acknowledge through $F006; RTI.
const Bytes kCycleIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D, 0x00, 0xF0,
                             0xA9, 0x00, 0x8D, 0x02, 0xF0, 0xA9, 0x07, 0x8D, 0x04, 0xF0,
                             0x58, 0x4C, 0x15, 0xE0};
const Bytes kVrcIrqHandler{0xE6, 0x05, 0xA9, 0x00, 0x8D, 0x06, 0xF0, 0x40};

// The scanline-mode program: the latch $FF, so every clock trips; the control $03, A and E set.
const Bytes kScanlineIrqProgram{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x0F, 0x8D, 0x00, 0xF0,
                                0xA9, 0x0F, 0x8D, 0x02, 0xF0, 0xA9, 0x03, 0x8D, 0x04, 0xF0,
                                0x58, 0x4C, 0x15, 0xE0};

// The VRC3 programs: the frame interrupt inhibited; the latch's four nibbles through $8000,
// $9000, $A000 and $B000; the control through $C000; CLI; a jump to itself at $E01F. The
// 16-bit program's latch is $FF00 and its control $03; the 8-bit program's $1200 and $07. Their
// handler: INC $05; a store to $D000; RTI.
const Bytes kVrc3IrqProgram16{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D, 0x00, 0x80,
                              0xA9, 0x00, 0x8D, 0x00, 0x90, 0xA9, 0x0F, 0x8D, 0x00, 0xA0,
                              0xA9, 0x0F, 0x8D, 0x00, 0xB0, 0xA9, 0x03, 0x8D, 0x00, 0xC0,
                              0x58, 0x4C, 0x1F, 0xE0};
const Bytes kVrc3IrqProgram8{0xA9, 0x40, 0x8D, 0x17, 0x40, 0xA9, 0x00, 0x8D, 0x00, 0x80,
                             0xA9, 0x00, 0x8D, 0x00, 0x90, 0xA9, 0x02, 0x8D, 0x00, 0xA0,
                             0xA9, 0x01, 0x8D, 0x00, 0xB0, 0xA9, 0x07, 0x8D, 0x00, 0xC0,
                             0x58, 0x4C, 0x1F, 0xE0};
const Bytes kVrc3IrqHandler{0xE6, 0x05, 0x8D, 0x00, 0xD0, 0x40};

// The VRC1 program: $8000 <- 5, $9000 <- 3, a jump to itself at $E00A.
const Bytes kVrc1Program{0xA9, 0x05, 0x8D, 0x00, 0x80, 0xA9, 0x03,
                         0x8D, 0x00, 0x90, 0x4C, 0x0A, 0xE0};

Bytes cycleIrqImage() {
  return programImage(vrcHeader(21, 8, 16), 16, kCycleIrqProgram, kVrcIrqHandler);
}
Bytes scanlineIrqImage() {
  return programImage(vrcHeader(21, 8, 16), 16, kScanlineIrqProgram, kVrcIrqHandler);
}
Bytes vrc3IrqImage16() {
  return programImage(vrcHeader(73, 8, 0, true), 16, kVrc3IrqProgram16, kVrc3IrqHandler);
}
Bytes vrc3IrqImage8() {
  return programImage(vrcHeader(73, 8, 0, true), 16, kVrc3IrqProgram8, kVrc3IrqHandler);
}
Bytes vrc1Image() {
  return programImage(vrcHeader(75, 8, 16, true), 16, kVrc1Program);
}

// A bus observer keeping, in order, each CPU write to $B001 and $B003 as an address and a value.
struct ChrWrites final : BusObserver {
  std::vector<std::pair<std::uint16_t, std::uint8_t>> writes;
  void access(const BusAccess& access) override {
    if (!access.write || access.source != AccessSource::Cpu) return;
    if (access.address == 0xB001 || access.address == 0xB003) {
      writes.emplace_back(access.address, access.value);
    }
  }
};

// The CHR banking test's palette 0, $3F00-$3F03 (its source, the palette it writes).
constexpr std::array<std::uint8_t, 4> kBankTestPalette{0x0F, 0x01, 0x23, 0x30};

// The dot the banking test draws at a position with 1 KB bank `bank` in the window at $0400 and
// `emphasis` in $2001's bits 7-5: inside columns 14-17 by rows 7-22, tile 16c + r of that bank,
// where tiles $40-$7F stand down the four columns; elsewhere tile 0 of the window at $0000,
// which holds bank 0; every attribute byte 0, so palette 0 (the program's source; "PPU pattern
// tables": the low plane at the tile's row, the high plane eight bytes on, the pixel bit 7 − x).
std::uint16_t bankTestDot(std::span<const std::uint8_t> chrRom, std::size_t bank,
                          std::uint8_t emphasis, int x, int y) {
  const int column = x / 8;
  const int row = y / 8;
  std::size_t base = 0;
  if (column >= 14 && column <= 17 && row >= 7 && row <= 22) {
    const auto tile = static_cast<std::size_t>(16 * (column - 14) + (row - 7));
    base = bank * 1024 + tile * 16;
  }
  const std::size_t offset = base + static_cast<std::size_t>(y & 7);
  const int bit = 7 - (x & 7);
  const unsigned colour =
      ((chrRom[offset] >> bit) & 1u) | (((chrRom[offset + 8] >> bit) & 1u) << 1);
  return static_cast<std::uint16_t>(kBankTestPalette[colour] | emphasis << 6);
}

// ---- Vrc24Board ----

// "VRC2 and VRC4": the infobox, VRC2 vs VRC4, Banks; "NES 2.0 submappers", 021 / 023 / 025;
// "iNES", Flags 6; "NES 2.0", byte 8.
TEST(Vrc24Board, BoardForRefusals) {
  const std::string vrc4Prg =
      "VRC4 carries a power of two from 16 KB to 256 KB of PRG ROM in 8 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(vrcHeader(21, 0, 1)), vrc4Prg + "0 bytes");
  EXPECT_EQ(refusal(vrcHeader(21, 3, 1)), vrc4Prg + "49152 bytes");
  EXPECT_EQ(refusal(vrcHeader(21, 32, 1)), vrc4Prg + "524288 bytes");
  const std::string vrc2Chr =
      "VRC2 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR RAM; the header declares ";
  const std::string vrc4Chr =
      "VRC4 carries 8 to 512 KB of CHR ROM in 1 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(vrcHeader(22, 8, 0)), vrc2Chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(22, 8, 64)), vrc2Chr + "524288 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(21, 8, 128)), vrc4Chr + "1048576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(21, 8, 3)), vrc4Chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  const std::string vrc4Ram =
      "VRC4 carries 2 KB of PRG RAM inside its own decode, 8 KB through an external circuit, or "
      "none; the header declares ";
  EXPECT_EQ(refusal(vrcHeader(21, 8, 16), {.prgRamBytes = 4096}), vrc4Ram + "4096 bytes");
  EXPECT_EQ(refusal(vrcHeader(21, 8, 16), {.prgRamBytes = 16384}), vrc4Ram + "16384 bytes");
  const std::string vrc2Ram =
      "VRC2's boards carry 8 KB of PRG RAM on 351948 or none; the header declares ";
  EXPECT_EQ(refusal(vrcHeader(22, 8, 16), {.prgRamBytes = 2048}), vrc2Ram + "2048 bytes");
  EXPECT_EQ(refusal(vrcHeader(23, 8, 16), {.submapper = 3, .prgRamBytes = 16384}),
            vrc2Ram + "16384 bytes");
  EXPECT_EQ(refusal(vrcHeader(21, 8, 16), {.mirroring = Mirroring::FourScreen}),
            "VRC4 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 16, .mapper = 22, .alternativeNametables = true})),
            "VRC2 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  const std::string noSingle =
      "VRC2 has no single-screen wiring; its nametable register selects the two arrangements";
  EXPECT_EQ(refusal(vrcHeader(22, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), noSingle);
  EXPECT_EQ(refusal(vrcHeader(25, 8, 16),
                    {.submapper = 3, .mirroring = Mirroring::SingleScreenUpper}),
            noSingle);
  EXPECT_EQ(refusal(vrcHeader(22, 8, 16), {.submapper = 1}),
            "submapper 1 is not one of mapper 22's");
  const std::string sub3of21 =
      "submapper 3 of mapper 21 is a VRC2 on VRC4a's address lines, a board the page knows no "
      "example of, which is not built";
  EXPECT_EQ(refusal(vrcHeader(21, 8, 16), {.submapper = 3}), sub3of21);
  EXPECT_EQ(refusal(vrcNes2Header(21, 8, 16, 3)), sub3of21);
  EXPECT_EQ(refusal(vrcHeader(21, 8, 16), {.submapper = 4}),
            "submapper 4 of mapper 21 is a VRC2 on VRC4c's address lines, a board the page knows "
            "no example of, which is not built");
  EXPECT_EQ(refusal(vrcHeader(23, 8, 16), {.submapper = 4}),
            "submapper 4 of mapper 23 is a VRC2 on VRC4e's address lines, a board the page knows "
            "no example of, which is not built");
  EXPECT_EQ(refusal(vrcHeader(23, 8, 16), {.submapper = 5}),
            "submapper 5 is not one of mapper 23's");
  EXPECT_EQ(refusal(vrcHeader(25, 8, 16), {.submapper = 4}),
            "submapper 4 of mapper 25 is a VRC2 on VRC4d's address lines, a board the page knows "
            "no example of, which is not built");
  EXPECT_EQ(refusal(vrcHeader(25, 8, 16), {.submapper = 15}),
            "submapper 15 is not one of mapper 25's");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("13 (CPROM), 16 (Bandai FCG), 18 (SS88006), 19 (Namco 163), "
                         "21 (VRC4), 22 (VRC2), 23 (VRC2, VRC4), 24 (VRC6), 25 (VRC2, VRC4), 26 (VRC6), 32 (G-101), "
                         "33 (TC0190), 34 (BNROM)"),
            std::string::npos)
      << unbuilt;
}

// "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 8 and 10.
TEST(Vrc24Board, BoardForAcceptsEveryShape) {
  expectVrc24Accepted(vrcHeader(21, 16, 32, false, true));
  expectVrc24Accepted(vrcHeader(21, 16, 16));
  expectVrc24Accepted(vrcHeader(22, 8, 16));
  expectVrc24Accepted(vrcHeader(23, 8, 16));
  expectVrc24Accepted(vrcHeader(23, 8, 32));
  expectVrc24Accepted(vrcHeader(23, 8, 16, true));
  expectVrc24Accepted(vrcHeader(25, 8, 16));
  expectVrc24Accepted(vrcHeader(25, 16, 32));
  expectVrc24Accepted(vrcHeader(25, 16, 32, false, true));
  for (std::uint8_t submapper : std::initializer_list<std::uint8_t>{1, 2}) {
    expectVrc24Accepted(vrcHeader(21, 8, 16), {.submapper = submapper});
  }
  for (std::uint8_t submapper : std::initializer_list<std::uint8_t>{1, 2, 3}) {
    expectVrc24Accepted(vrcHeader(23, 8, 16), {.submapper = submapper});
    expectVrc24Accepted(vrcHeader(25, 8, 16), {.submapper = submapper});
  }
  expectVrc24Accepted(vrcHeader(21, 1, 1));
  expectVrc24Accepted(vrcHeader(22, 1, 16));
  expectVrc24Accepted(vrcHeader(21, 16, 64));
  expectVrc24Accepted(vrcHeader(22, 8, 32));
  expectVrc24Accepted(vrcHeader(21, 8, 16), {.prgRamBytes = 0});
  expectVrc24Accepted(vrcHeader(21, 8, 16), {.prgRamBytes = 2048});
  expectVrc24Accepted(vrcHeader(21, 8, 16), {.mirroring = Mirroring::SingleScreenUpper});
  expectVrc24Accepted(vrcHeader(22, 8, 16), {.prgRamBytes = 0});
  expectVrc24Accepted(vrcNes2Header(23, 8, 16, 2));
  expectVrc24Accepted(vrcNes2Header(21, 16, 32, 2, 0, 7, true));

  const Cartridge goemon = cartridgeOf(vrcHeader(21, 16, 32, false, true));
  EXPECT_EQ(goemon.mapper, 21);
  EXPECT_EQ(goemon.submapper, 0);
  EXPECT_EQ(goemon.prgRom.size(), 262144u);
  EXPECT_EQ(goemon.chrRom.size(), 262144u);
  EXPECT_EQ(goemon.chrRamBytes, 0u);
  EXPECT_EQ(goemon.prgRamBytes, 8192u);
  EXPECT_TRUE(goemon.battery);
  EXPECT_EQ(goemon.mirroring, Mirroring::Horizontal);
  EXPECT_EQ(cartridgeOf(vrcHeader(23, 8, 16), {.submapper = 3}).submapper, 3);
}

// "VRC2 and VRC4", Banks, PRG Swap Mode and PRG RAM Control, Nametable Arrangement; every
// register 0 at power-on, the page giving no value.
TEST(Vrc24Board, PowerOnMapsBankZeroUnderTheLastTwoFixedWithTheRamDisabled) {
  const Vrc24 power{};
  EXPECT_EQ(power.prgBanks, (std::array<std::uint8_t, 2>{0, 0}));
  EXPECT_FALSE(power.swapMode);
  EXPECT_FALSE(power.prgRamEnabled);
  EXPECT_EQ(power.nametable, 0);
  EXPECT_EQ(power.chrBanks, (std::array<std::uint16_t, 8>{}));
  EXPECT_FALSE(power.latch);
  EXPECT_EQ(power.irq, VrcIrq{});
  EXPECT_EQ(power.irq.latch, 0);
  EXPECT_FALSE(power.irq.enableAfterAcknowledge);
  EXPECT_FALSE(power.irq.enabled);
  EXPECT_FALSE(power.irq.cycleMode);
  EXPECT_FALSE(power.irq.pending);
  EXPECT_EQ(power.irq.counter, 0);
  EXPECT_EQ(power.irq.prescaler, 341);

  Rig rig = goemon2();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0xDFF0), (CpuAnswer{true, 0xE1}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xE0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{false, 0x5A}));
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
  EXPECT_EQ(neasant::audioLevel(vrc24Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);

  Rig two = pennant();
  EXPECT_EQ(two.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(two.read(0xE000), (CpuAnswer{true, 15}));
}

// "VRC2 and VRC4", Variations, both tables, CHR Selects and its table; "NES 2.0 submappers",
// the two tables.
TEST(Vrc24Board, TheNineWiringsSelectTheRegistersByTwoAddressLines) {
  struct Case {
    const char* name;
    std::uint8_t mapper;
    std::uint8_t submapper;
    std::uint16_t p1;
    std::uint16_t p2;
    std::uint16_t p3;
  };
  const std::array<Case, 9> wirings{{
      {"VRC4a", 21, 1, 2, 4, 6},
      {"VRC4b", 25, 1, 2, 1, 3},
      {"VRC4c", 21, 2, 0x40, 0x80, 0xC0},
      {"VRC4d", 25, 2, 8, 4, 0xC},
      {"VRC4e", 23, 2, 4, 8, 0xC},
      {"VRC4f", 23, 1, 1, 2, 3},
      {"VRC2a", 22, 0, 2, 1, 3},
      {"VRC2b", 23, 3, 1, 2, 3},
      {"VRC2c", 25, 3, 2, 1, 3},
  }};
  for (const Case& w : wirings) {
    SCOPED_TRACE(w.name);
    Rig rig = wired(w.mapper, w.submapper);
    EXPECT_TRUE(rig.write(static_cast<std::uint16_t>(0xB000 + w.p1), 5));
    EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x50);
    EXPECT_TRUE(rig.write(static_cast<std::uint16_t>(0xB000 + w.p2), 0xA));
    EXPECT_EQ(vrc24Of(rig).chrBanks[1], 0x0A);
    EXPECT_TRUE(rig.write(static_cast<std::uint16_t>(0xB000 + w.p3), 3));
    EXPECT_EQ(vrc24Of(rig).chrBanks[1], 0x3A);
    EXPECT_TRUE(rig.write(0xB000, 0xF));
    EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x5F);
    const bool shifted = w.mapper == 22;
    EXPECT_EQ(rig.chr(0x0000), shifted ? 0x2F : 0x5F);
    EXPECT_EQ(rig.chr(0x0400), shifted ? 0x1D : 0x3A);
    // A line the wiring does not use lands at index 0, the low part of CHR register 0.
    const std::string_view name = w.name;
    if (name == "VRC4a" || name == "VRC4e") {
      rig.write(0xB001, 7);
      EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x57);
    } else if (name == "VRC4c") {
      rig.write(0xB006, 7);
      EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x57);
      rig.write(0xBF3F, 1);
      EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x51);
    } else if (name == "VRC2a") {
      rig.write(0xB004, 7);
      EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x57);
    }
  }
}

// "VRC2 and VRC4", iNES mappers; "NES 2.0 submappers", 021 / 023 / 025: 0.
TEST(Vrc24Board, UnderSubmapperZeroBothPairingsAnswerAsAVrc4) {
  Rig rig = crisis();
  rig.write(0xB001, 5);
  EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x50);
  rig.write(0xB004, 6);
  EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x60);
  rig.write(0xB002, 1);
  EXPECT_EQ(vrc24Of(rig).chrBanks[1], 0x01);
  rig.write(0xB008, 2);
  EXPECT_EQ(vrc24Of(rig).chrBanks[1], 0x02);
  rig.write(0xB003, 3);
  EXPECT_EQ(vrc24Of(rig).chrBanks[1], 0x32);
  rig.write(0xB00C, 4);
  EXPECT_EQ(vrc24Of(rig).chrBanks[1], 0x42);
  rig.write(0xB005, 7);
  EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x70);
  rig.write(0xB00F, 9);
  EXPECT_EQ(vrc24Of(rig).chrBanks[1], 0x92);
  rig.write(0x9002, 2);
  EXPECT_TRUE(vrc24Of(rig).swapMode);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 14}));
  rig.write(0x9008, 0);
  EXPECT_FALSE(vrc24Of(rig).swapMode);
  rig.write(0xB001, 0x1F);
  EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x1F0);
  EXPECT_EQ(rig.chr(0x0000), 112);
  EXPECT_EQ(rig.chr(0x0001), 0);
  rig.write(0x9000, 2);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::SingleScreenLower);
  rig.write(0xF002, 2);
  EXPECT_TRUE(vrc24Of(rig).irq.enabled);
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));

  Rig g = goemon2();
  g.write(0xB002, 5);
  EXPECT_EQ(vrc24Of(g).chrBanks[0], 0x50);
  g.write(0xB040, 6);
  EXPECT_EQ(vrc24Of(g).chrBanks[0], 0x60);
  g.write(0xB004, 1);
  EXPECT_EQ(vrc24Of(g).chrBanks[1], 0x01);
  g.write(0xB080, 2);
  EXPECT_EQ(vrc24Of(g).chrBanks[1], 0x02);
  g.write(0xB006, 3);
  EXPECT_EQ(vrc24Of(g).chrBanks[1], 0x32);
  g.write(0xB0C0, 4);
  EXPECT_EQ(vrc24Of(g).chrBanks[1], 0x42);
  g.write(0xB042, 8);
  EXPECT_EQ(vrc24Of(g).chrBanks[0], 0x80);

  Rig d = gradius();
  d.write(0xB002, 5);
  EXPECT_EQ(vrc24Of(d).chrBanks[0], 0x50);
  d.write(0xB008, 6);
  EXPECT_EQ(vrc24Of(d).chrBanks[0], 0x60);
  d.write(0xB001, 1);
  EXPECT_EQ(vrc24Of(d).chrBanks[1], 0x01);
  d.write(0xB004, 2);
  EXPECT_EQ(vrc24Of(d).chrBanks[1], 0x02);
  d.write(0xB003, 3);
  EXPECT_EQ(vrc24Of(d).chrBanks[1], 0x32);
  d.write(0xB00C, 4);
  EXPECT_EQ(vrc24Of(d).chrBanks[1], 0x42);
}

// "VRC2 and VRC4", Banks, PRG Select 0, PRG Select 1; "Mirroring", Memory Mirroring.
TEST(Vrc24Board, ThePrgSelectsBankTwoWindowsUnderTheFixedLastTwo) {
  Rig rig = goemon2();
  rig.write(0x8000, 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  rig.write(0x8001, 6);
  EXPECT_EQ(rig.read(0x8000).second, 6);
  rig.write(0x8002, 7);
  EXPECT_EQ(rig.read(0x8000).second, 7);
  rig.write(0x8003, 8);
  EXPECT_EQ(rig.read(0x8000).second, 8);
  rig.write(0x8040, 9);
  EXPECT_EQ(rig.read(0x8000).second, 9);
  rig.write(0xA000, 0x1E);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xE1}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  rig.write(0x8000, 0x3F);
  EXPECT_EQ(rig.read(0x8000).second, 31);
  rig.write(0x8000, 0x20);
  EXPECT_EQ(rig.read(0x8000).second, 0);
  rig.write(0x8000, 0xFF);
  EXPECT_EQ(rig.read(0x8000).second, 31);

  Rig two = pennant();
  two.write(0x8000, 0x1F);
  EXPECT_EQ(two.read(0x8000).second, 15);
  two.write(0xA000, 0x11);
  EXPECT_EQ(two.read(0xA000).second, 1);
  EXPECT_EQ(two.read(0xC000).second, 14);
  EXPECT_EQ(two.read(0xE000).second, 15);

  Rig small(markedImage(vrcHeader(21, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 0);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000).second, 1);
  small.write(0x8000, 2);
  EXPECT_EQ(small.read(0x8000).second, 0);
  small.write(0xA000, 1);
  EXPECT_EQ(small.read(0xA000).second, 1);
  small.write(0xA000, 0);
  EXPECT_EQ(small.read(0xA000).second, 0);
}

// "VRC2 and VRC4", PRG Swap Mode and PRG RAM Control, Nametable Arrangement ("VRC4 only has this
// register at $9000 only"), VRC4 External Select.
TEST(Vrc24Board, TheSwapModeExchangesTheTwoWindowsAndIndexOneLandsNowhere) {
  Rig rig = goemon2();
  rig.write(0x8000, 5);
  rig.write(0xA000, 6);
  rig.write(0x9004, 2);
  EXPECT_TRUE(vrc24Of(rig).swapMode);
  EXPECT_FALSE(vrc24Of(rig).prgRamEnabled);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 30}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 31}));
  rig.write(0x8000, 7);
  EXPECT_EQ(rig.read(0xC000).second, 7);
  EXPECT_EQ(rig.read(0x8000).second, 30);
  rig.write(0x9004, 3);
  EXPECT_TRUE(vrc24Of(rig).swapMode);
  EXPECT_TRUE(vrc24Of(rig).prgRamEnabled);
  EXPECT_EQ(rig.read(0xC000).second, 7);
  rig.write(0x9004, 1);
  EXPECT_FALSE(vrc24Of(rig).swapMode);
  EXPECT_EQ(rig.read(0x8000).second, 7);
  EXPECT_EQ(rig.read(0xC000).second, 30);
  rig.write(0x9080, 2);
  EXPECT_TRUE(vrc24Of(rig).swapMode);
  rig.write(0x9004, 0xFE);
  EXPECT_TRUE(vrc24Of(rig).swapMode);
  EXPECT_FALSE(vrc24Of(rig).prgRamEnabled);
  rig.write(0x9004, 0);
  EXPECT_FALSE(vrc24Of(rig).swapMode);
  EXPECT_FALSE(vrc24Of(rig).prgRamEnabled);
  for (std::uint16_t address :
       std::initializer_list<std::uint16_t>{0x9002, 0x9040, 0x9006, 0x90C0}) {
    SCOPED_TRACE(address);
    EXPECT_TRUE(rig.write(address, 3));
    EXPECT_FALSE(vrc24Of(rig).swapMode);
    EXPECT_FALSE(vrc24Of(rig).prgRamEnabled);
    EXPECT_EQ(vrc24Of(rig).nametable, 0);
  }

  Rig two = pennant();
  two.write(0x8000, 5);
  for (std::uint16_t address : std::initializer_list<std::uint16_t>{0x9002, 0x9001, 0x9003}) {
    two.write(address, 2);
  }
  EXPECT_FALSE(vrc24Of(two).swapMode);
  EXPECT_EQ(two.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(two.read(0xC000), (CpuAnswer{true, 14}));
}

// "VRC2 and VRC4", Nametable Arrangement; "Mirroring", Vertical, Horizontal, Single-Screen;
// "Cartridge connector", CIRAM A10 and /CE.
TEST(Vrc24Board, TheNametableRegisterDrivesCiramA10) {
  Rig rig = goemon2();
  const auto mirroringOf = [](Rig& r) { return boardMirroring(r.board, r.c); };
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(mirroringOf(rig), Mirroring::Vertical);
  rig.write(0x9000, 1);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(mirroringOf(rig), Mirroring::Horizontal);
  rig.write(0x9000, 2);
  EXPECT_EQ(lines(rig), kLowLines);
  EXPECT_EQ(mirroringOf(rig), Mirroring::SingleScreenLower);
  rig.write(0x9000, 3);
  EXPECT_EQ(lines(rig), kHighLines);
  EXPECT_EQ(mirroringOf(rig), Mirroring::SingleScreenUpper);
  rig.write(0x9000, 0xFC);
  EXPECT_EQ(mirroringOf(rig), Mirroring::Vertical);
  rig.write(0x9000, 3);
  for (std::uint16_t address :
       std::initializer_list<std::uint16_t>{0x9002, 0x9040, 0x9006, 0x90C0, 0x9FFF}) {
    rig.write(address, 0);
  }
  EXPECT_EQ(mirroringOf(rig), Mirroring::SingleScreenUpper);
  rig.write(0x9F00, 1);
  EXPECT_EQ(mirroringOf(rig), Mirroring::Horizontal);

  Rig b = waiwai();
  b.write(0x9000, 2);
  EXPECT_EQ(vrc24Of(b).nametable, 0);
  EXPECT_EQ(mirroringOf(b), Mirroring::Vertical);
  b.write(0x9000, 3);
  EXPECT_EQ(vrc24Of(b).nametable, 1);
  EXPECT_EQ(mirroringOf(b), Mirroring::Horizontal);
  b.write(0x9000, 0xFF);
  EXPECT_EQ(mirroringOf(b), Mirroring::Horizontal);
  b.write(0x9001, 0);
  EXPECT_EQ(mirroringOf(b), Mirroring::Vertical);
  b.write(0x9002, 1);
  EXPECT_EQ(mirroringOf(b), Mirroring::Horizontal);
  b.write(0x9003, 0);
  EXPECT_EQ(mirroringOf(b), Mirroring::Vertical);
  b.write(0x9002, 2);
  EXPECT_EQ(mirroringOf(b), Mirroring::Vertical);
  EXPECT_FALSE(vrc24Of(b).swapMode);
  EXPECT_FALSE(vrc24Of(b).prgRamEnabled);

  Rig a = pennant();
  a.write(0x9002, 1);
  EXPECT_EQ(mirroringOf(a), Mirroring::Horizontal);
  a.write(0x9001, 0);
  EXPECT_EQ(mirroringOf(a), Mirroring::Vertical);
  EXPECT_TRUE(a.ppuRead(0x3000).second.ciramEnable);
  EXPECT_FALSE(a.ppuRead(0x1000).second.ciramEnable);
}

// "VRC2 and VRC4", CHR Selects and its table; "Mirroring", Memory Mirroring.
TEST(Vrc24Board, TheChrRegistersAreNineBitsOnTheVrc4AndEightOnTheVrc2) {
  Rig rig = goemon2();
  const std::array<std::uint16_t, 8> low{0xB000, 0xB004, 0xC000, 0xC004,
                                         0xD000, 0xD004, 0xE000, 0xE004};
  const std::array<std::uint16_t, 8> high{0xB002, 0xB006, 0xC002, 0xC006,
                                          0xD002, 0xD006, 0xE002, 0xE006};
  const std::array<std::uint8_t, 8> values{0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF, 0x55, 0xAA};
  for (std::size_t i = 0; i < 8; ++i) {
    rig.write(low[i], values[i] & 0x0F);
    rig.write(high[i], values[i] >> 4);
  }
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x0800), 0x7F);
  EXPECT_EQ(rig.chr(0x0C00), 0x80);
  EXPECT_EQ(rig.chr(0x1000), 0xFE);
  EXPECT_EQ(rig.chr(0x13FF), 1);
  EXPECT_EQ(rig.chr(0x1400), 0xFF);
  EXPECT_EQ(rig.chr(0x17FF), 0);
  EXPECT_EQ(rig.chr(0x1800), 0x55);
  EXPECT_EQ(rig.chr(0x1C00), 0xAA);
  rig.write(0xB002, 0x10);
  EXPECT_EQ(vrc24Of(rig).chrBanks[0], 0x100);
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0001), 0);

  Rig big(markedImage(vrcHeader(21, 16, 64), 32, 512));
  big.write(0xB000, 1);
  big.write(0xB002, 0x10);
  EXPECT_EQ(vrc24Of(big).chrBanks[0], 0x101);
  EXPECT_EQ(big.chr(0x0000), 1);
  EXPECT_EQ(big.chr(0x0001), 1);
  EXPECT_EQ(big.chr(0x03FF), 0xFE);
  big.write(0xB002, 0x1F);
  EXPECT_EQ(vrc24Of(big).chrBanks[0], 0x1F1);
  EXPECT_EQ(big.chr(0x0000), 0xF1);
  EXPECT_EQ(big.chr(0x0001), 1);
  big.write(0xB002, 0xFF);
  EXPECT_EQ(vrc24Of(big).chrBanks[0], 0x1F1);
  big.write(0xB000, 0xF);
  EXPECT_EQ(vrc24Of(big).chrBanks[0], 0x1FF);

  Rig b = waiwai();
  b.write(0xB000, 0xF);
  b.write(0xB001, 0x1F);
  EXPECT_EQ(vrc24Of(b).chrBanks[0], 0xFF);
  EXPECT_EQ(b.chr(0x0000), 0x7F);
  EXPECT_EQ(b.chr(0x03FF), 0x80);
  b.write(0xB001, 0xF);
  EXPECT_EQ(vrc24Of(b).chrBanks[0], 0xFF);

  Rig a = pennant();
  a.write(0xB000, 0xB);
  a.write(0xB002, 0);
  EXPECT_EQ(vrc24Of(a).chrBanks[0], 0x0B);
  EXPECT_EQ(a.chr(0x0000), 5);
  a.write(0xB000, 0xA);
  EXPECT_EQ(vrc24Of(a).chrBanks[0], 0x0A);
  EXPECT_EQ(a.chr(0x0000), 5);
  a.write(0xB000, 0xF);
  a.write(0xB002, 0xF);
  EXPECT_EQ(vrc24Of(a).chrBanks[0], 0xFF);
  EXPECT_EQ(a.chr(0x0000), 0x7F);
  a.write(0xB001, 3);
  a.write(0xB003, 4);
  EXPECT_EQ(vrc24Of(a).chrBanks[1], 0x43);
  EXPECT_EQ(a.chr(0x0400), 0x21);
  EXPECT_EQ(a.chr(0x0401), 0);
  EXPECT_EQ(vrc24Of(a).chrBanks[0], 0xFF);
  const std::uint8_t before = a.c.chrRom[0];
  EXPECT_TRUE(a.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(a.c.chrRom[0], before);
}

// "VRC2 and VRC4", Banks (VRC4), VRC2 vs VRC4 (the RAM decoding sentence), PRG Swap Mode and
// PRG RAM Control.
TEST(Vrc24Board, ThePrgRamFollowsTheEnableAndTheChipsOwnDecode) {
  Rig rig = goemon2();
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  rig.write(0x9004, 1);
  EXPECT_TRUE(vrc24Of(rig).prgRamEnabled);
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(rig.write(0x7FFF, 0x42));
  EXPECT_EQ(rig.prgRam[8191], 0x42);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(rig.read(0x7000), (CpuAnswer{true, 0}));
  rig.write(0x9004, 3);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  rig.write(0x9004, 2);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 0x99));
  EXPECT_EQ(rig.prgRam[0], 0x41);

  Rig twoKb(markedImage(vrcHeader(21, 16, 32), 32, 256), {.prgRamBytes = 2048});
  twoKb.write(0x9004, 1);
  EXPECT_TRUE(twoKb.write(0x6000, 0x11));
  EXPECT_EQ(twoKb.prgRam[0], 0x11);
  EXPECT_EQ(twoKb.read(0x6800), (CpuAnswer{true, 0x11}));
  EXPECT_TRUE(twoKb.write(0x6FFF, 0x22));
  EXPECT_EQ(twoKb.prgRam[2047], 0x22);
  EXPECT_EQ(twoKb.read(0x67FF), (CpuAnswer{true, 0x22}));
  EXPECT_EQ(twoKb.read(0x7000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(twoKb.write(0x7000, 1));
  EXPECT_EQ(twoKb.read(0x7FFF), (CpuAnswer{false, 0x5A}));

  Rig none(markedImage(vrcHeader(21, 16, 32), 32, 256), {.prgRamBytes = 0});
  none.write(0x9004, 1);
  EXPECT_EQ(none.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(none.write(0x6000, 1));

  Rig c = crisis();
  c.write(0x9002, 1);
  EXPECT_TRUE(c.write(0x6000, 0x41));
  EXPECT_EQ(c.read(0x6000), (CpuAnswer{true, 0x41}));
}

// "VRC2 and VRC4", Microwire interface, every paragraph; "NES 2.0 submappers", 023: 3, 025: 3.
TEST(Vrc24Board, TheVrc2LatchAnswersAsEachBoardWiresIt) {
  const auto latchBoard = [](Rig rig) {
    EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x5A}));
    EXPECT_EQ(rig.readOpen(0x6000, 0xFF), (CpuAnswer{true, 0xFE}));
    EXPECT_TRUE(rig.write(0x6000, 0xFF));
    EXPECT_TRUE(vrc24Of(rig).latch);
    EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x5B}));
    EXPECT_EQ(rig.read(0x6100), (CpuAnswer{true, 0x5B}));
    EXPECT_EQ(rig.read(0x6FFF), (CpuAnswer{true, 0x5B}));
    EXPECT_EQ(rig.readOpen(0x6000, 0), (CpuAnswer{true, 1}));
    EXPECT_TRUE(rig.write(0x6FFF, 0xFE));
    EXPECT_FALSE(vrc24Of(rig).latch);
    EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x5A}));
    EXPECT_TRUE(rig.write(0x6000, 1));
    EXPECT_EQ(rig.read(0x7000), (CpuAnswer{false, 0x5A}));
    EXPECT_FALSE(rig.write(0x7000, 0));
    EXPECT_TRUE(vrc24Of(rig).latch);
    for (std::uint8_t byte : rig.prgRam) EXPECT_EQ(byte, 0);
  };
  latchBoard(waiwai());
  latchBoard(Rig(markedImage(vrcHeader(23, 8, 16), 16, 128), {.submapper = 3, .prgRamBytes = 0}));

  Rig a = pennant();
  EXPECT_TRUE(a.write(0x6000, 1));
  EXPECT_TRUE(vrc24Of(a).latch);
  EXPECT_EQ(a.read(0x6000), (CpuAnswer{true, 0x5A}));
  EXPECT_EQ(a.readOpen(0x6000, 0xFF), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(a.readOpen(0x6000, 1), (CpuAnswer{true, 0}));
  EXPECT_EQ(a.read(0x7000), (CpuAnswer{false, 0x5A}));

  Rig c = gaiden();
  EXPECT_EQ(c.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(c.write(0x6000, 0x41));
  EXPECT_EQ(c.prgRam[0], 0x41);
  EXPECT_TRUE(vrc24Of(c).latch);
  EXPECT_EQ(c.read(0x6000), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(c.readOpen(0x6000, 0xFF), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(c.write(0x7000, 0x42));
  EXPECT_EQ(c.prgRam[4096], 0x42);
  EXPECT_EQ(c.read(0x7FFF), (CpuAnswer{true, 0}));
  Rig bare(markedImage(vrcHeader(25, 16, 32), 32, 256), {.submapper = 3, .prgRamBytes = 0});
  EXPECT_TRUE(bare.write(0x6000, 1));
  EXPECT_TRUE(vrc24Of(bare).latch);
  EXPECT_EQ(bare.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(bare.read(0x7000), (CpuAnswer{false, 0x5A}));

  Rig four = crisis();
  EXPECT_FALSE(four.write(0x6000, 1));
  EXPECT_EQ(four.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(vrc24Of(four).latch);
}

// "VRC IRQ", IRQ Latch, IRQ Control, IRQ Acknowledge; "VRC2 and VRC4", IRQ Control ($F00x) VRC4.
// The unit moves before each presentation's access.
TEST(Vrc24Board, TheIrqRegistersLoadTheLatchInNibblesAndTheControlAndAcknowledge) {
  Rig rig = goemon2();
  const auto irq = [&rig] { return vrc24Of(rig).irq; };
  rig.write(0xF000, 0xA);
  EXPECT_EQ(irq().latch, 0x0A);
  rig.write(0xF002, 5);
  EXPECT_EQ(irq().latch, 0x5A);
  rig.write(0xF040, 0xB);
  EXPECT_EQ(irq().latch, 0xBA);
  rig.write(0xF000, 0xC);
  EXPECT_EQ(irq().latch, 0xBC);
  rig.write(0xF000, 0xFD);
  EXPECT_EQ(irq().latch, 0xBD);
  rig.write(0xF002, 0xF3);
  EXPECT_EQ(irq().latch, 0x3D);
  rig.write(0xF080, 7);
  EXPECT_TRUE(irq().enabled);
  EXPECT_TRUE(irq().enableAfterAcknowledge);
  EXPECT_TRUE(irq().cycleMode);
  EXPECT_EQ(irq().counter, 0x3D);
  EXPECT_EQ(irq().prescaler, 341);
  EXPECT_FALSE(irq().pending);
  rig.write(0xF0C0, 0);
  EXPECT_EQ(irq().counter, 0x3E);
  EXPECT_FALSE(irq().pending);
  EXPECT_TRUE(irq().enabled);
  rig.write(0xF004, 1);
  EXPECT_EQ(irq().counter, 0x3F);
  EXPECT_FALSE(irq().enabled);
  EXPECT_FALSE(irq().cycleMode);
  EXPECT_TRUE(irq().enableAfterAcknowledge);
  EXPECT_EQ(irq().prescaler, 341);
  cycles(rig, 5);
  EXPECT_EQ(irq().counter, 0x3F);
  EXPECT_EQ(irq().prescaler, 341);
  rig.write(0xF006, 0);
  EXPECT_TRUE(irq().enabled);
  EXPECT_EQ(irq().counter, 0x3F);
  EXPECT_EQ(irq().prescaler, 341);
  cycles(rig, 1);
  EXPECT_EQ(irq().prescaler, 338);
  EXPECT_EQ(irq().counter, 0x3F);
  rig.write(0xF004, 0xF8);
  EXPECT_EQ(irq().prescaler, 341);
  EXPECT_FALSE(irq().enabled);
  EXPECT_FALSE(irq().enableAfterAcknowledge);
  EXPECT_FALSE(irq().cycleMode);
  EXPECT_FALSE(irq().pending);
  EXPECT_EQ(irq().counter, 0x3F);
  rig.write(0xF006, 0);
  EXPECT_FALSE(irq().enabled);
  cycles(rig, 3);
  EXPECT_EQ(irq().counter, 0x3F);
  EXPECT_EQ(irq().prescaler, 341);
  rig.write(0xF004, 2);
  EXPECT_EQ(irq().counter, 0x3D);
  EXPECT_TRUE(irq().enabled);
  EXPECT_FALSE(irq().enableAfterAcknowledge);
  EXPECT_FALSE(irq().cycleMode);
}

// "VRC IRQ", Operation, IRQ Control, IRQ Acknowledge: the unit counts CPU cycles alone.
TEST(Vrc24Board, CycleModeClocksEveryCpuCycleAndTripsAtFF) {
  Rig rig = goemon2();
  const auto irq = [&rig] { return vrc24Of(rig).irq; };
  const auto expectAt = [&](std::uint8_t counter, bool pending) {
    EXPECT_EQ(irq().counter, counter);
    EXPECT_EQ(irq().pending, pending);
  };
  rig.write(0xF000, 0xE);
  rig.write(0xF002, 0xF);
  rig.write(0xF004, 6);
  expectAt(0xFE, false);
  cycles(rig, 1);
  expectAt(0xFF, false);
  cycles(rig, 1);
  expectAt(0xFE, true);
  EXPECT_TRUE(irqAsserted(vrc24Of(rig)));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 1);
  expectAt(0xFF, true);
  cycles(rig, 1);
  expectAt(0xFE, true);
  rig.write(0xF006, 0);
  expectAt(0xFF, false);
  EXPECT_FALSE(irq().enabled);
  cycles(rig, 5);
  expectAt(0xFF, false);
  rig.write(0xF004, 7);
  expectAt(0xFE, false);
  EXPECT_TRUE(irq().enabled);
  cycles(rig, 2);
  expectAt(0xFE, true);
  rig.write(0xF006, 0);
  expectAt(0xFF, false);
  EXPECT_TRUE(irq().enabled);
  cycles(rig, 1);
  expectAt(0xFE, true);
  rig.write(0xF000, 0);
  EXPECT_EQ(irq().counter, 0xFF);
  EXPECT_EQ(irq().latch, 0xF0);
  rig.write(0xF002, 0);
  expectAt(0xF0, true);
  EXPECT_EQ(irq().latch, 0);
  rig.write(0xF004, 7);
  expectAt(0, false);
  rig.write(0xF000, 0);
  rig.write(0xF002, 0xF);
  EXPECT_EQ(irq().latch, 0xF0);
  EXPECT_EQ(irq().counter, 2);
  rig.write(0xF004, 7);
  EXPECT_EQ(irq().counter, 0xF0);
  cycles(rig, 15);
  expectAt(0xFF, false);
  cycles(rig, 1);
  expectAt(0xF0, true);
  rig.write(0xF006, 0);
  expectAt(0xF1, false);
  cycles(rig, 14);
  EXPECT_EQ(irq().counter, 0xFF);
  cycles(rig, 1);
  expectAt(0xF0, true);
  rig.write(0xF000, 0);
  rig.write(0xF002, 0);
  rig.write(0xF004, 6);
  expectAt(0, false);
  cycles(rig, 255);
  expectAt(0xFF, false);
  cycles(rig, 1);
  expectAt(0, true);
  (void)rig.present(0x1000);
  (void)rig.ppuRead(0x0000);
  EXPECT_EQ(irq().counter, 0);
}

// "VRC IRQ", Operation ("it will be 114 CPU cycles before the IRQ counter will be clocked"),
// IRQ Control, IRQ Acknowledge.
TEST(Vrc24Board, ScanlineModeDividesBy114Then114Then113) {
  Rig rig = goemon2();
  const auto irq = [&rig] { return vrc24Of(rig).irq; };
  const auto expectAt = [&](std::int16_t prescaler, bool pending) {
    EXPECT_EQ(irq().prescaler, prescaler);
    EXPECT_EQ(irq().pending, pending);
  };
  rig.write(0xF000, 0xF);
  rig.write(0xF002, 0xF);
  rig.write(0xF004, 3);
  EXPECT_EQ(irq().counter, 0xFF);
  expectAt(341, false);
  EXPECT_FALSE(irq().cycleMode);
  cycles(rig, 113);
  expectAt(2, false);
  cycles(rig, 1);
  expectAt(340, true);
  EXPECT_EQ(irq().counter, 0xFF);
  rig.write(0xF006, 0);
  expectAt(337, false);
  EXPECT_TRUE(irq().enabled);
  cycles(rig, 112);
  expectAt(1, false);
  cycles(rig, 1);
  expectAt(339, true);
  rig.write(0xF006, 0);
  expectAt(336, false);
  cycles(rig, 111);
  expectAt(3, false);
  cycles(rig, 1);
  expectAt(341, true);
  rig.write(0xF006, 0);
  expectAt(338, false);
  cycles(rig, 112);
  expectAt(2, false);
  cycles(rig, 1);
  expectAt(340, true);
  cycles(rig, 10);
  expectAt(310, true);
  rig.write(0xF006, 0);
  expectAt(307, false);
  cycles(rig, 40);
  expectAt(187, false);
  rig.write(0xF004, 3);
  expectAt(341, false);
  EXPECT_EQ(irq().counter, 0xFF);
  cycles(rig, 113);
  expectAt(2, false);
  cycles(rig, 1);
  expectAt(340, true);
  cycles(rig, 20);
  EXPECT_EQ(irq().prescaler, 280);
  rig.write(0xF004, 1);
  expectAt(341, false);
  EXPECT_FALSE(irq().enabled);
  cycles(rig, 30);
  EXPECT_EQ(irq().prescaler, 341);
  rig.write(0xF006, 0);
  EXPECT_TRUE(irq().enabled);
  EXPECT_EQ(irq().prescaler, 341);
  cycles(rig, 113);
  EXPECT_EQ(irq().prescaler, 2);
  cycles(rig, 1);
  expectAt(340, true);
}

// "VRC2 and VRC4", VRC2 vs VRC4, Nametable Arrangement, IRQ Control ($F00x) VRC4; "NES 2.0
// submappers", 023: 3 and 025: 3: "should not implement the VRC4-only one-screen mirroring, PRG
// ROM banking modes, or IRQ capabilities".
TEST(Vrc24Board, TheVrc2HasNoInterruptUnitNoSwapAndNoSingleScreen) {
  Rig rig = waiwai();
  EXPECT_TRUE(rig.write(0xF000, 0xF));
  EXPECT_TRUE(rig.write(0xF001, 0xF));
  EXPECT_TRUE(rig.write(0xF002, 7));
  EXPECT_TRUE(rig.write(0xF003, 0));
  EXPECT_EQ(vrc24Of(rig).irq, VrcIrq{});
  cycles(rig, 300);
  EXPECT_EQ(vrc24Of(rig).irq, VrcIrq{});
  EXPECT_FALSE(irqAsserted(vrc24Of(rig)));
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  rig.write(0x8000, 5);
  rig.write(0x9002, 3);
  EXPECT_FALSE(vrc24Of(rig).swapMode);
  EXPECT_FALSE(vrc24Of(rig).prgRamEnabled);
  EXPECT_EQ(vrc24Of(rig).nametable, 1);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  rig.write(0x9000, 2);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);

  Rig a = pennant();
  EXPECT_TRUE(a.write(0xF002, 7));
  EXPECT_EQ(vrc24Of(a).irq, VrcIrq{});
  cycles(a, 300);
  EXPECT_FALSE(boardIrqAsserted(a.board));

  Rig c = gaiden();
  c.write(0xF001, 7);
  c.write(0xF002, 7);
  EXPECT_EQ(vrc24Of(c).irq, VrcIrq{});
}

TEST(Vrc24Board, TheBoardIsAValueWithItsUnit) {
  EXPECT_EQ(Vrc24{}, Vrc24{});
  EXPECT_NE((Vrc24{.prgBanks = {1, 0}}), Vrc24{});
  EXPECT_NE(Vrc24{.swapMode = true}, Vrc24{});
  EXPECT_NE(Vrc24{.prgRamEnabled = true}, Vrc24{});
  EXPECT_NE(Vrc24{.nametable = 1}, Vrc24{});
  EXPECT_NE((Vrc24{.chrBanks = {0, 0, 0, 0, 0, 0, 0, 1}}), Vrc24{});
  EXPECT_NE(Vrc24{.latch = true}, Vrc24{});
  EXPECT_NE(Vrc24{.irq = {.latch = 1}}, Vrc24{});
  EXPECT_NE(Vrc24{.irq = {.enableAfterAcknowledge = true}}, Vrc24{});
  EXPECT_NE(Vrc24{.irq = {.enabled = true}}, Vrc24{});
  EXPECT_NE(Vrc24{.irq = {.cycleMode = true}}, Vrc24{});
  EXPECT_NE(Vrc24{.irq = {.counter = 1}}, Vrc24{});
  EXPECT_NE(Vrc24{.irq = {.prescaler = 1}}, Vrc24{});
  EXPECT_NE(Vrc24{.irq = {.pending = true}}, Vrc24{});
  EXPECT_TRUE(irqAsserted(Vrc24{.irq = {.pending = true}}));
  Rig rig = goemon2();
  rig.write(0x8000, 5);
  rig.write(0xF004, 6);
  cycles(rig, 10);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(std::get<Vrc24>(copy).irq.counter, 10);
}

// "VRC IRQ", Operation, IRQ Control, IRQ Acknowledge; "CPU interrupts", Detailed interrupt
// behavior; "APU Frame Counter", bit 6. Cycle 1 is the reset sequence's first: the control
// write lands on 31, the counter passes $FF on 287, the jump spanning 286-288 polls before 288
// and sees the line, the sequence is 289-295, INC 296-300 and the acknowledging store 303-306;
// the second trip at 543 is seen by the jump spanning 544-546.
TEST(VrcMachine, TheVrc4InterruptReachesTheCpuInCycleMode) {
  ASSERT_EQ(kCycleIrqProgram.size(), 24u);
  Nes m(NesConfig{.rom = cycleIrqImage()});
  const auto irq = [&m] { return vrc24Of(m.state().board).irq; };
  stepCycles(m, 31);
  EXPECT_EQ(irq().counter, 0);
  EXPECT_TRUE(irq().enabled);
  EXPECT_TRUE(irq().cycleMode);
  EXPECT_TRUE(irq().enableAfterAcknowledge);
  EXPECT_FALSE(irq().pending);
  stepCycles(m, 286 - 31);
  EXPECT_EQ(irq().counter, 0xFF);
  EXPECT_FALSE(irq().pending);
  stepCycles(m, 1);
  EXPECT_EQ(irq().counter, 0);
  EXPECT_TRUE(irq().pending);
  stepCycles(m, 295 - 287);
  EXPECT_EQ(m.state().ram[5], 0);
  stepCycles(m, 300 - 295);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 305 - 300);
  EXPECT_TRUE(irq().pending);
  stepCycles(m, 1);
  EXPECT_FALSE(irq().pending);
  EXPECT_TRUE(irq().enabled);
  EXPECT_EQ(irq().counter, 19);
  stepCycles(m, 558 - 306);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 564 - 558);
  EXPECT_FALSE(irq().pending);
  EXPECT_EQ(irq().counter, 21);
  (void)m.run((2000 - 564) * 12);
  EXPECT_EQ(m.state().ram[5], 7);
  EXPECT_FALSE(irq().pending);
  EXPECT_EQ(irq().counter, 177);
}

// "VRC IRQ", Operation; "CPU interrupts"; "APU Frame Counter", bit 6. The control write on 31
// sets the prescaler to 341; the clocks fall at 145, 259, 372, 486, 600, 713, 827 and 941.
TEST(VrcMachine, TheVrc4InterruptReachesTheCpuInScanlineMode) {
  ASSERT_EQ(kScanlineIrqProgram.size(), 24u);
  Nes m(NesConfig{.rom = scanlineIrqImage()});
  const auto irq = [&m] { return vrc24Of(m.state().board).irq; };
  stepCycles(m, 31);
  EXPECT_EQ(irq().prescaler, 341);
  EXPECT_EQ(irq().counter, 0xFF);
  EXPECT_FALSE(irq().cycleMode);
  stepCycles(m, 144 - 31);
  EXPECT_EQ(irq().prescaler, 2);
  EXPECT_FALSE(irq().pending);
  stepCycles(m, 1);
  EXPECT_EQ(irq().prescaler, 340);
  EXPECT_TRUE(irq().pending);
  EXPECT_EQ(irq().counter, 0xFF);
  stepCycles(m, 159 - 145);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 165 - 159);
  EXPECT_FALSE(irq().pending);
  EXPECT_EQ(irq().prescaler, 280);
  stepCycles(m, 258 - 165);
  EXPECT_EQ(irq().prescaler, 1);
  EXPECT_FALSE(irq().pending);
  stepCycles(m, 1);
  EXPECT_EQ(irq().prescaler, 339);
  EXPECT_TRUE(irq().pending);
  stepCycles(m, 273 - 259);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 371 - 273);
  EXPECT_EQ(irq().prescaler, 3);
  stepCycles(m, 1);
  EXPECT_EQ(irq().prescaler, 341);
  EXPECT_TRUE(irq().pending);
  stepCycles(m, 387 - 372);
  EXPECT_EQ(m.state().ram[5], 3);
  (void)m.run((1000 - 387) * 12);
  EXPECT_EQ(m.state().ram[5], 8);
  EXPECT_FALSE(irq().pending);
  EXPECT_EQ(irq().prescaler, 162);
}

// ---- Vrc1Board ----

// "VRC1", the infobox, Banks, Registers; "Mirroring", 4-Screen; "iNES", Flags 6; "NES 2.0",
// byte 8.
TEST(Vrc1Board, BoardForRefusals) {
  const std::string prg =
      "VRC1 carries a power of two from 16 KB to 128 KB of PRG ROM in 8 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(vrcHeader(75, 0, 16)), prg + "0 bytes");
  EXPECT_EQ(refusal(vrcHeader(75, 3, 16)), prg + "49152 bytes");
  EXPECT_EQ(refusal(vrcHeader(75, 16, 16)), prg + "262144 bytes");
  const std::string chr =
      "VRC1 carries 8 to 128 KB of CHR ROM in 4 KB banks and no CHR RAM; the header declares ";
  EXPECT_EQ(refusal(vrcHeader(75, 8, 0)), chr + "0 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(75, 8, 3)), chr + "24576 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(75, 8, 32)), chr + "262144 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(75, 8, 16), {.chrRamBytes = 8192}),
            chr + "131072 bytes of CHR ROM and 8192 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(75, 8, 16), {.prgRamBytes = 2048}),
            "VRC1 carries no PRG RAM; the header declares 2048 bytes");
  EXPECT_EQ(refusal(vrcHeader(75, 8, 16), {.prgRamBytes = 16384}),
            "VRC1 carries no PRG RAM; the header declares 16384 bytes");
  const std::string noSingle =
      "VRC1 has no single-screen wiring; its mirroring register selects the two arrangements";
  EXPECT_EQ(refusal(vrcHeader(75, 8, 16), {.mirroring = Mirroring::SingleScreenUpper}), noSingle);
  EXPECT_EQ(refusal(vrcHeader(75, 8, 16), {.mirroring = Mirroring::SingleScreenLower}), noSingle);
  EXPECT_EQ(refusal(vrcNes2Header(75, 8, 16, 1)),
            "no submapper of mapper 75 is defined; the header names 1");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("69 (FME-7), 70 (Family Trainer, Kamen Rider Club), 72 (JF-17), "
                         "73 (VRC3), 75 (VRC1), 76 (NAMCOT-3446), "
                         "77 (Irem 74161), 78 (Holy Diver, Cosmo Carrier), 80 (X1-005), "
                         "82 (X1-017), 85 (VRC7), "
                         "86 (JF-13), 87 (J87), 88 (Namco 108, 128 KB CHR), "
                         "89 (Sunsoft-2, Sunsoft-3 board), 92 (JF-17, the bank at $C000), "
                         "93 (Sunsoft-2, Sunsoft-3R board), 95 (NAMCOT-3425), 97 (TAM-S1), "
                         "105 (NES-EVENT)"),
            std::string::npos)
      << unbuilt;
  for (const Board& board :
       {boardFor(cartridgeOf(vrcHeader(75, 8, 16), {.mirroring = Mirroring::FourScreen})),
        boardFor(cartridgeOf(inesHeader(
            {.prgUnits = 8, .chrUnits = 16, .mapper = 75, .alternativeNametables = true})))}) {
    EXPECT_TRUE(std::holds_alternative<Vrc1>(board));
  }
}

// "iNES", bytes 4, 5, 6 and 8.
TEST(Vrc1Board, BoardForAcceptsEveryShape) {
  expectVrc1Accepted(vrcHeader(75, 8, 16, true));
  expectVrc1Accepted(vrcHeader(75, 8, 16));
  expectVrc1Accepted(vrcHeader(75, 1, 1));
  expectVrc1Accepted(vrcHeader(75, 2, 2));
  expectVrc1Accepted(vrcHeader(75, 4, 8));
  expectVrc1Accepted(vrcHeader(75, 8, 16), {.prgRamBytes = 0});
  expectVrc1Accepted(vrcNes2Header(75, 8, 16, 0));
  const Cartridge atom = cartridgeOf(vrcHeader(75, 8, 16, true));
  EXPECT_EQ(atom.mapper, 75);
  EXPECT_EQ(atom.submapper, 0);
  EXPECT_EQ(atom.prgRom.size(), 131072u);
  EXPECT_EQ(atom.chrRom.size(), 131072u);
  EXPECT_EQ(atom.chrRamBytes, 0u);
  EXPECT_EQ(atom.prgRamBytes, 8192u);
  EXPECT_FALSE(atom.battery);
  EXPECT_EQ(atom.mirroring, Mirroring::Vertical);
}

// "VRC1", Banks, Mirroring Control, CHR bits; every register 0 at power-on, the page giving no
// value.
TEST(Vrc1Board, PowerOnMapsBankZeroInThreeWindowsUnderTheFixedLast) {
  const Vrc1 power{};
  EXPECT_EQ(power.prgBanks, (std::array<std::uint8_t, 3>{0, 0, 0}));
  EXPECT_FALSE(power.horizontal);
  EXPECT_EQ(power.chrBanks, (std::array<std::uint8_t, 2>{0, 0}));
  EXPECT_TRUE(std::all_of(power.fourScreenRam.begin(), power.fourScreenRam.end(),
                          [](std::uint8_t b) { return b == 0; }));
  Rig rig = goemon();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(rig.write(0x6000, 1));
  EXPECT_EQ(rig.prgRam[0], 0);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xFF);
  EXPECT_EQ(rig.chr(0x0400), 1);
  EXPECT_EQ(rig.chr(0x0C00), 3);
  EXPECT_EQ(rig.chr(0x1000), 0);
  EXPECT_EQ(rig.chr(0x1400), 1);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2400).second.ciramA10);
  EXPECT_FALSE(rig.ppuRead(0x1000).second.ciramEnable);
  EXPECT_TRUE(rig.ppuRead(0x3000).second.ciramEnable);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  Rig across(markedImage(vrcHeader(75, 8, 16), 16, 128));
  EXPECT_EQ(boardMirroring(across.board, across.c), Mirroring::Vertical);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(neasant::audioLevel(vrc1Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
}

// "VRC1", Banks, PRG Select 0, 1 and 2; "Mirroring", Memory Mirroring.
TEST(Vrc1Board, ThePrgSelectsBankThreeWindowsByAddressBits14To12) {
  Rig rig = goemon();
  EXPECT_TRUE(rig.write(0x8000, 5));
  EXPECT_EQ(vrc1Of(rig).prgBanks[0], 5);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 5}));
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFA}));
  EXPECT_EQ(rig.read(0xA000).second, 0);
  EXPECT_EQ(rig.read(0xC000).second, 0);
  rig.write(0xA000, 6);
  EXPECT_EQ(rig.read(0xA000).second, 6);
  EXPECT_EQ(rig.read(0xBFF0).second, 0xF9);
  rig.write(0xC000, 7);
  EXPECT_EQ(rig.read(0xC000).second, 7);
  EXPECT_EQ(rig.read(0xDFF0).second, 0xF8);
  EXPECT_EQ(rig.read(0xE000).second, 15);
  EXPECT_EQ(rig.read(0xFFF0).second, 0xF0);
  rig.write(0x8FFF, 8);
  EXPECT_EQ(rig.read(0x8000).second, 8);
  rig.write(0xAFFF, 9);
  EXPECT_EQ(rig.read(0xA000).second, 9);
  rig.write(0xCFFF, 0xA);
  EXPECT_EQ(rig.read(0xC000).second, 10);
  rig.write(0x8000, 0xF3);
  EXPECT_EQ(vrc1Of(rig).prgBanks[0], 3);
  rig.write(0x8000, 0x1F);
  EXPECT_EQ(vrc1Of(rig).prgBanks[0], 15);
  EXPECT_TRUE(rig.write(0xB000, 0xFF));
  EXPECT_TRUE(rig.write(0xD000, 0xFF));
  EXPECT_EQ(vrc1Of(rig).prgBanks, (std::array<std::uint8_t, 3>{15, 9, 10}));
  EXPECT_EQ(vrc1Of(rig).chrBanks, (std::array<std::uint8_t, 2>{0, 0}));
  EXPECT_FALSE(vrc1Of(rig).horizontal);

  Rig small(markedImage(vrcHeader(75, 1, 1), 2, 8));
  EXPECT_EQ(small.read(0x8000).second, 0);
  EXPECT_EQ(small.read(0xA000).second, 0);
  EXPECT_EQ(small.read(0xC000).second, 0);
  EXPECT_EQ(small.read(0xE000).second, 1);
  small.write(0x8000, 1);
  EXPECT_EQ(small.read(0x8000).second, 1);
  small.write(0x8000, 2);
  EXPECT_EQ(small.read(0x8000).second, 0);
  small.write(0xA000, 3);
  EXPECT_EQ(small.read(0xA000).second, 1);
  small.write(0xC000, 1);
  EXPECT_EQ(small.read(0xC000).second, 1);

  Rig mid(markedImage(vrcHeader(75, 4, 8), 8, 64));
  mid.write(0x8000, 9);
  EXPECT_EQ(mid.read(0x8000).second, 1);
  EXPECT_EQ(mid.read(0xE000).second, 7);
}

// "VRC1", CHR Select 0, CHR Select 1, Mirroring Control, CHR bits; "Mirroring", Memory
// Mirroring.
TEST(Vrc1Board, TheChrSelectsAndTheControlsHighBitsMakeFiveBitBanks) {
  Rig rig = goemon();
  const auto banks = [&rig] { return vrc1Of(rig).chrBanks; };
  rig.write(0xE000, 5);
  EXPECT_EQ(banks()[0], 5);
  EXPECT_EQ(rig.chr(0x0000), 20);
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x03FF), 0xEB);
  EXPECT_EQ(rig.chr(0x0400), 21);
  EXPECT_EQ(rig.chr(0x0C00), 23);
  EXPECT_EQ(banks()[1], 0);
  EXPECT_EQ(rig.chr(0x1000), 0);
  rig.write(0xF000, 7);
  EXPECT_EQ(banks()[1], 7);
  EXPECT_EQ(rig.chr(0x1000), 28);
  EXPECT_EQ(rig.chr(0x1FFF), 0xE0);
  rig.write(0x9000, 2);
  EXPECT_EQ(banks()[0], 0x15);
  EXPECT_EQ(rig.chr(0x0000), 84);
  EXPECT_EQ(banks()[1], 7);
  EXPECT_FALSE(vrc1Of(rig).horizontal);
  rig.write(0x9000, 4);
  EXPECT_EQ(banks()[0], 5);
  EXPECT_EQ(banks()[1], 0x17);
  EXPECT_EQ(rig.chr(0x0000), 20);
  EXPECT_EQ(rig.chr(0x1000), 92);
  rig.write(0x9000, 6);
  EXPECT_EQ(banks(), (std::array<std::uint8_t, 2>{0x15, 0x17}));
  rig.write(0xE000, 0xFA);
  EXPECT_EQ(banks()[0], 0x1A);
  EXPECT_EQ(rig.chr(0x0000), 104);
  rig.write(0xF000, 0xF0);
  EXPECT_EQ(banks()[1], 0x10);
  EXPECT_EQ(rig.chr(0x1000), 64);
  rig.write(0x9000, 0);
  EXPECT_EQ(banks()[0], 0x0A);
  EXPECT_EQ(banks()[1], 0);
  EXPECT_EQ(rig.chr(0x0000), 40);
  EXPECT_EQ(rig.chr(0x1000), 0);
  rig.write(0xEFFF, 1);
  EXPECT_EQ(banks()[0], 1);
  rig.write(0xFFFF, 2);
  EXPECT_EQ(banks()[1], 2);

  Rig sixteen(markedImage(vrcHeader(75, 8, 8), 16, 64));
  sixteen.write(0xE000, 3);
  sixteen.write(0x9000, 2);
  EXPECT_EQ(vrc1Of(sixteen).chrBanks[0], 0x13);
  EXPECT_EQ(sixteen.chr(0x0000), 12);
  Rig two(markedImage(vrcHeader(75, 8, 1), 16, 8));
  two.write(0xF000, 1);
  EXPECT_EQ(two.chr(0x1000), 4);
  two.write(0xF000, 2);
  EXPECT_EQ(two.chr(0x1000), 0);
  const std::uint8_t before = rig.c.chrRom[0];
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.c.chrRom[0], before);
}

// "VRC1", Mirroring Control, CHR bits; "Mirroring", Vertical, Horizontal, 4-Screen; "Cartridge
// connector", CIRAM A10 and /CE; the config's RAM seed.
TEST(Vrc1Board, TheMirroringBitDrivesCiramA10AndFourScreenRamIgnoresIt) {
  Rig rig = goemon();
  EXPECT_EQ(lines(rig), kVerticalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0x9000, 1);
  EXPECT_EQ(lines(rig), kHorizontalLines);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_TRUE(vrc1Of(rig).horizontal);
  EXPECT_EQ(vrc1Of(rig).chrBanks, (std::array<std::uint8_t, 2>{0, 0}));
  rig.write(0x9000, 0xF9);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Horizontal);
  EXPECT_EQ(vrc1Of(rig).chrBanks, (std::array<std::uint8_t, 2>{0, 0}));
  rig.write(0x9FFF, 0);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  rig.write(0x9000, 7);
  EXPECT_TRUE(vrc1Of(rig).horizontal);
  EXPECT_EQ(vrc1Of(rig).chrBanks, (std::array<std::uint8_t, 2>{0x10, 0x10}));

  const Bytes fourScreenImage = markedImage(
      inesHeader({.prgUnits = 8, .chrUnits = 16, .mapper = 75, .alternativeNametables = true}), 16,
      128);
  for (Rig four : {Rig(fourScreenImage),
                   Rig(markedImage(vrcHeader(75, 8, 16), 16, 128),
                       {.mirroring = Mirroring::FourScreen})}) {
    EXPECT_EQ(boardMirroring(four.board, four.c), Mirroring::FourScreen);
    const auto [answered, pins] = four.ppuRead(0x2000);
    EXPECT_TRUE(answered);
    EXPECT_EQ(pins.data, 0);
    EXPECT_FALSE(pins.ciramEnable);
    EXPECT_FALSE(pins.ciramA10);
    const std::array<std::pair<std::uint16_t, std::uint8_t>, 5> bytes{
        {{0x2000, 0x11}, {0x2400, 0x22}, {0x2800, 0x33}, {0x2C00, 0x44}, {0x2FFF, 0x55}}};
    for (const auto& [address, value] : bytes) {
      EXPECT_TRUE(four.ppuWrite(address, value).first);
      EXPECT_EQ(vrc1Of(four).fourScreenRam[address & 0xFFF], value);
    }
    for (const auto& [address, value] : bytes) EXPECT_EQ(four.chr(address), value);
    EXPECT_EQ(four.chr(0x3000), 0x11);
    EXPECT_EQ(four.chr(0x3C00), 0x44);
    EXPECT_EQ(four.chr(0x3F00), 0);
    EXPECT_EQ(four.chr(0x3FFF), 0x55);
    const auto before = vrc1Of(four).fourScreenRam;
    EXPECT_FALSE(four.present(0x2000).ciramEnable);
    EXPECT_EQ(vrc1Of(four).fourScreenRam, before);
    four.write(0x9000, 1);
    EXPECT_TRUE(vrc1Of(four).horizontal);
    EXPECT_EQ(boardMirroring(four.board, four.c), Mirroring::FourScreen);
    const PpuPins upper = four.ppuRead(0x2400).second;
    EXPECT_FALSE(upper.ciramEnable);
    EXPECT_FALSE(upper.ciramA10);
    EXPECT_EQ(four.chr(0x0000), 0);
    EXPECT_FALSE(four.ppuRead(0x0000).second.ciramEnable);
  }

  const std::array<std::uint8_t, 2> seed{0xA5, 0x5A};
  const Board seeded = boardFor(makeCartridge(fourScreenImage), seed);
  EXPECT_EQ(vrc1Of(seeded).fourScreenRam[0], 0xA5);
  EXPECT_EQ(vrc1Of(seeded).fourScreenRam[1], 0x5A);
  EXPECT_EQ(vrc1Of(seeded).fourScreenRam[4094], 0xA5);
  EXPECT_EQ(vrc1Of(seeded).fourScreenRam[4095], 0x5A);
  const Board plain = boardFor(rig.c, seed);
  EXPECT_EQ(vrc1Of(plain).fourScreenRam[0], 0xA5);
  Nes a(NesConfig{.rom = fourScreenImage, .ramSeed = seed});
  EXPECT_EQ(vrc1Of(a.state().board).fourScreenRam[0], 0xA5);
  EXPECT_EQ(a.state().ppu.ciram[0], 0xA5);
  Nes b(NesConfig{.rom = fourScreenImage});
  EXPECT_EQ(vrc1Of(b.state().board).fourScreenRam[0], 0);
  b.restore(a.state());
  EXPECT_EQ(b.state(), a.state());
}

TEST(Vrc1Board, TheBoardIsAValue) {
  EXPECT_EQ(Vrc1{}, Vrc1{});
  EXPECT_NE((Vrc1{.prgBanks = {1, 0, 0}}), Vrc1{});
  EXPECT_NE(Vrc1{.horizontal = true}, Vrc1{});
  EXPECT_NE((Vrc1{.chrBanks = {0, 1}}), Vrc1{});
  Vrc1 ram{};
  ram.fourScreenRam[7] = 1;
  EXPECT_NE(ram, Vrc1{});
  Rig rig = goemon();
  rig.write(0x8000, 5);
  rig.write(0x9000, 3);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(vrc1Of(copy).prgBanks[0], 5);
  EXPECT_TRUE(vrc1Of(copy).horizontal);
  EXPECT_EQ(vrc1Of(copy).chrBanks[0], 0x10);
}

// ---- Vrc3Board ----

// "VRC3", the infobox, Banks; "iNES", Flags 6; "NES 2.0", bytes 8 and 11.
TEST(Vrc3Board, BoardForRefusals) {
  const std::string prg =
      "VRC3 carries a power of two from 32 KB to 128 KB of PRG ROM in 16 KB banks; the header "
      "declares ";
  EXPECT_EQ(refusal(vrcHeader(73, 1, 0)), prg + "16384 bytes");
  EXPECT_EQ(refusal(vrcHeader(73, 3, 0)), prg + "49152 bytes");
  EXPECT_EQ(refusal(vrcHeader(73, 16, 0)), prg + "262144 bytes");
  const std::string chr = "VRC3 carries 8 KB of CHR RAM and no CHR ROM; the header declares ";
  EXPECT_EQ(refusal(vrcHeader(73, 8, 1)), chr + "8192 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcNes2Header(73, 8, 0, 0)), chr + "0 bytes of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(73, 8, 0), {.chrRamBytes = 16384}),
            chr + "0 bytes of CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(refusal(vrcHeader(73, 8, 0), {.prgRamBytes = 2048}),
            "VRC3 carries 8 KB of PRG RAM or none; the header declares 2048 bytes");
  EXPECT_EQ(refusal(vrcHeader(73, 8, 0), {.prgRamBytes = 16384}),
            "VRC3 carries 8 KB of PRG RAM or none; the header declares 16384 bytes");
  EXPECT_EQ(refusal(vrcHeader(73, 8, 0), {.mirroring = Mirroring::FourScreen}),
            "VRC3 has no four-screen RAM");
  EXPECT_EQ(refusal(inesHeader(
                {.prgUnits = 8, .chrUnits = 0, .mapper = 73, .alternativeNametables = true})),
            "VRC3 has no alternative nametable layout; a mirroring in the config overrides the "
            "header's bits");
  EXPECT_EQ(refusal(vrcHeader(73, 8, 0), {.mirroring = Mirroring::SingleScreenLower}),
            "VRC3 has no single-screen wiring; a solder pad fixes horizontal or vertical");
  EXPECT_EQ(refusal(vrcNes2Header(73, 8, 0, 1, 0, 0, false, true, 7)),
            "no submapper of mapper 73 is defined; the header names 1");
  const std::string unbuilt = refusal(inesHeader({.mapper = 255}));
  EXPECT_NE(unbuilt.find("69 (FME-7), 70 (Family Trainer, Kamen Rider Club), 72 (JF-17), "
                         "73 (VRC3), 75 (VRC1), 76 (NAMCOT-3446), "
                         "77 (Irem 74161), 78 (Holy Diver, Cosmo Carrier), 80 (X1-005), "
                         "82 (X1-017), 85 (VRC7), "
                         "86 (JF-13), 87 (J87), 88 (Namco 108, 128 KB CHR), "
                         "89 (Sunsoft-2, Sunsoft-3 board), 92 (JF-17, the bank at $C000), "
                         "93 (Sunsoft-2, Sunsoft-3R board), 95 (NAMCOT-3425), 97 (TAM-S1), "
                         "105 (NES-EVENT)"),
            std::string::npos)
      << unbuilt;
}

// "iNES", bytes 4, 5, 6 and 8; "NES 2.0", bytes 10 and 11.
TEST(Vrc3Board, BoardForAcceptsEveryShape) {
  expectVrc3Accepted(vrcHeader(73, 8, 0, true));
  expectVrc3Accepted(vrcHeader(73, 2, 0));
  expectVrc3Accepted(vrcHeader(73, 4, 0));
  expectVrc3Accepted(vrcHeader(73, 8, 0));
  expectVrc3Accepted(vrcHeader(73, 8, 0, true), {.prgRamBytes = 0});
  expectVrc3Accepted(vrcNes2Header(73, 8, 0, 0, 7, 0, false, true, 7));
  expectVrc3Accepted(vrcNes2Header(73, 8, 0, 0, 0, 0, false, true, 7));
  const Cartridge s = cartridgeOf(vrcHeader(73, 8, 0, true));
  EXPECT_EQ(s.mapper, 73);
  EXPECT_EQ(s.submapper, 0);
  EXPECT_EQ(s.prgRom.size(), 131072u);
  EXPECT_TRUE(s.chrRom.empty());
  EXPECT_EQ(s.chrRamBytes, 8192u);
  EXPECT_EQ(s.prgRamBytes, 8192u);
  EXPECT_FALSE(s.battery);
  EXPECT_EQ(s.mirroring, Mirroring::Vertical);
}

// "VRC3", the infobox, Banks; every register 0 at power-on, the page giving no value.
TEST(Vrc3Board, PowerOnMapsBankZeroUnderTheFixedLastWithTheRamAndChrRam) {
  const Vrc3 power{};
  EXPECT_EQ(power.prgBank, 0);
  EXPECT_EQ(power.latch, 0);
  EXPECT_FALSE(power.enableAfterAcknowledge);
  EXPECT_FALSE(power.enabled);
  EXPECT_FALSE(power.eightBit);
  EXPECT_FALSE(power.pending);
  EXPECT_EQ(power.counter, 0);
  Rig rig = salamander();
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 14}));
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(rig.read(0xFFF0), (CpuAnswer{true, 0xF0}));
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0}));
  EXPECT_TRUE(rig.write(0x6000, 0x41));
  EXPECT_EQ(rig.prgRam[0], 0x41);
  EXPECT_EQ(rig.read(0x6000), (CpuAnswer{true, 0x41}));
  EXPECT_TRUE(rig.write(0x7FFF, 0x42));
  EXPECT_EQ(rig.prgRam[8191], 0x42);
  EXPECT_EQ(rig.read(0x7FFF), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(rig.read(0x5FFF), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(rig.read(0x4020), (CpuAnswer{false, 0x5A}));
  Rig bare(markedImage(vrcHeader(73, 8, 0, true), 16, 0), {.prgRamBytes = 0});
  EXPECT_EQ(bare.read(0x6000), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(bare.write(0x6000, 1));
  EXPECT_EQ(rig.chr(0x0000), 0);
  EXPECT_TRUE(rig.ppuWrite(0x0000, 0x99).first);
  EXPECT_EQ(rig.chrRam[0], 0x99);
  EXPECT_EQ(rig.chr(0x0000), 0x99);
  EXPECT_TRUE(rig.ppuWrite(0x1FFF, 0x77).first);
  EXPECT_EQ(rig.chrRam[8191], 0x77);
  EXPECT_EQ(rig.chr(0x1FFF), 0x77);
  const auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_FALSE(answered);
  EXPECT_EQ(pins.data, 0x5A);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(pins.ciramA10);
  EXPECT_TRUE(rig.ppuRead(0x2400).second.ciramA10);
  EXPECT_EQ(boardMirroring(rig.board, rig.c), Mirroring::Vertical);
  Rig across(markedImage(vrcHeader(73, 8, 0), 16, 0));
  EXPECT_EQ(lines(across), kHorizontalLines);
  EXPECT_EQ(boardMirroring(across.board, across.c), Mirroring::Horizontal);
  EXPECT_FALSE(boardIrqAsserted(rig.board));
  EXPECT_EQ(neasant::audioLevel(vrc3Of(rig)), 0);
  EXPECT_EQ(boardAudioLevel(rig.board), 0);
}

// "VRC3", PRG Select, IRQ Latch 0 to 3; "Mirroring", Memory Mirroring.
TEST(Vrc3Board, ThePrgSelectAndTheLatchNibblesLandByAddressBits14To12) {
  Rig rig = salamander();
  EXPECT_TRUE(rig.write(0xF000, 3));
  EXPECT_EQ(vrc3Of(rig).prgBank, 3);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 6}));
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 7}));
  EXPECT_EQ(rig.read(0xC000).second, 14);
  rig.write(0xFFFF, 5);
  EXPECT_EQ(vrc3Of(rig).prgBank, 5);
  EXPECT_EQ(rig.read(0x8000).second, 10);
  rig.write(0xF000, 0xFF);
  EXPECT_EQ(vrc3Of(rig).prgBank, 7);
  EXPECT_EQ(rig.read(0x8000).second, 14);
  Rig small(markedImage(vrcHeader(73, 2, 0, true), 4, 0));
  small.write(0xF000, 3);
  EXPECT_EQ(small.read(0x8000).second, 2);
  EXPECT_EQ(small.read(0xC000).second, 2);
  EXPECT_EQ(small.read(0xE000).second, 3);

  const std::array<std::pair<std::uint16_t, std::uint8_t>, 8> writes{{{0x8000, 0xA},
                                                                     {0x9000, 0xB},
                                                                     {0xA000, 0xC},
                                                                     {0xB000, 0xD},
                                                                     {0x8FFF, 0xF1},
                                                                     {0x9FFF, 0},
                                                                     {0xAFFF, 0xFF},
                                                                     {0xBFFF, 0}}};
  const std::array<std::uint16_t, 8> latches{0x000A, 0x00BA, 0x0CBA, 0xDCBA,
                                             0xDCB1, 0xDC01, 0xDF01, 0x0F01};
  for (std::size_t i = 0; i < writes.size(); ++i) {
    rig.write(writes[i].first, writes[i].second);
    EXPECT_EQ(vrc3Of(rig).latch, latches[i]) << i;
    EXPECT_EQ(vrc3Of(rig).counter, 0);
    EXPECT_FALSE(vrc3Of(rig).enabled);
    EXPECT_FALSE(vrc3Of(rig).pending);
  }
  EXPECT_TRUE(rig.write(0xE000, 0xF8));
  EXPECT_EQ(vrc3Of(rig).latch, 0x0F01);
  EXPECT_EQ(vrc3Of(rig).prgBank, 7);
  EXPECT_EQ(vrc3Of(rig).counter, 0);
  EXPECT_FALSE(vrc3Of(rig).enableAfterAcknowledge);
  EXPECT_FALSE(vrc3Of(rig).enabled);
  EXPECT_FALSE(vrc3Of(rig).eightBit);
  EXPECT_FALSE(vrc3Of(rig).pending);
}

// "VRC3", IRQ Control, IRQ Acknowledge, IRQ Counter Operation. The counter moves before each
// presentation's access.
TEST(Vrc3Board, TheSixteenBitCounterClocksEveryCycleAndTripsFromFFFF) {
  Rig rig = salamander();
  const auto at = [&rig](std::uint16_t counter, bool pending) {
    EXPECT_EQ(vrc3Of(rig).counter, counter);
    EXPECT_EQ(vrc3Of(rig).pending, pending);
  };
  rig.write(0x8000, 0);
  rig.write(0x9000, 0);
  rig.write(0xA000, 0xF);
  rig.write(0xB000, 0xF);
  rig.write(0xC000, 3);
  EXPECT_TRUE(vrc3Of(rig).enabled);
  EXPECT_TRUE(vrc3Of(rig).enableAfterAcknowledge);
  EXPECT_FALSE(vrc3Of(rig).eightBit);
  at(0xFF00, false);
  cycles(rig, 1);
  at(0xFF01, false);
  cycles(rig, 253);
  at(0xFFFE, false);
  cycles(rig, 1);
  at(0xFFFF, false);
  cycles(rig, 1);
  at(0xFF00, true);
  EXPECT_TRUE(irqAsserted(vrc3Of(rig)));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  cycles(rig, 1);
  at(0xFF01, true);
  rig.write(0xD000, 0);
  at(0xFF02, false);
  EXPECT_TRUE(vrc3Of(rig).enabled);
  cycles(rig, 253);
  at(0xFFFF, false);
  cycles(rig, 1);
  at(0xFF00, true);
  rig.write(0x8000, 5);
  at(0xFF01, true);
  EXPECT_EQ(vrc3Of(rig).latch, 0xFF05);
  rig.write(0xD000, 0);
  at(0xFF02, false);
  cycles(rig, 253);
  at(0xFFFF, false);
  cycles(rig, 1);
  at(0xFF05, true);
  rig.write(0xC000, 0);
  at(0xFF06, false);
  EXPECT_FALSE(vrc3Of(rig).enabled);
  EXPECT_FALSE(vrc3Of(rig).enableAfterAcknowledge);
  EXPECT_FALSE(vrc3Of(rig).eightBit);
  cycles(rig, 10);
  at(0xFF06, false);
  rig.write(0xD000, 0);
  EXPECT_FALSE(vrc3Of(rig).enabled);
  at(0xFF06, false);
  rig.write(0xC000, 2);
  at(0xFF05, false);
  EXPECT_TRUE(vrc3Of(rig).enabled);
  EXPECT_FALSE(vrc3Of(rig).enableAfterAcknowledge);
  cycles(rig, 250);
  at(0xFFFF, false);
  cycles(rig, 1);
  at(0xFF05, true);
  rig.write(0xD000, 0);
  at(0xFF06, false);
  EXPECT_FALSE(vrc3Of(rig).enabled);
  cycles(rig, 5);
  at(0xFF06, false);
  rig.write(0x8000, 0);
  rig.write(0x9000, 0xF);
  rig.write(0xA000, 2);
  rig.write(0xB000, 1);
  EXPECT_EQ(vrc3Of(rig).latch, 0x12F0);
  rig.write(0xC000, 2);
  at(0x12F0, false);
  cycles(rig, 15);
  at(0x12FF, false);
  cycles(rig, 1);
  at(0x1300, false);
  cycles(rig, 1);
  at(0x1301, false);
  (void)rig.present(0x1000);
  (void)rig.ppuRead(0x0000);
  at(0x1301, false);
}

// "VRC3", IRQ Control, IRQ Counter Operation: "only the low 8 bits are reloaded", "will always
// reload all 16 bits, regardless of mode".
TEST(Vrc3Board, TheEightBitModeCountsTheLowByteAloneAndReloadsIt) {
  Rig rig = salamander();
  const auto at = [&rig](std::uint16_t counter, bool pending) {
    EXPECT_EQ(vrc3Of(rig).counter, counter);
    EXPECT_EQ(vrc3Of(rig).pending, pending);
  };
  rig.write(0x8000, 0);
  rig.write(0x9000, 0xF);
  rig.write(0xA000, 2);
  rig.write(0xB000, 1);
  rig.write(0xC000, 7);
  at(0x12F0, false);
  EXPECT_TRUE(vrc3Of(rig).eightBit);
  EXPECT_TRUE(vrc3Of(rig).enabled);
  EXPECT_TRUE(vrc3Of(rig).enableAfterAcknowledge);
  cycles(rig, 15);
  at(0x12FF, false);
  cycles(rig, 1);
  at(0x12F0, true);
  cycles(rig, 1);
  at(0x12F1, true);
  rig.write(0xD000, 0);
  at(0x12F2, false);
  EXPECT_TRUE(vrc3Of(rig).enabled);
  cycles(rig, 13);
  at(0x12FF, false);
  cycles(rig, 1);
  at(0x12F0, true);
  rig.write(0xD000, 0);
  at(0x12F1, false);
  rig.write(0x8000, 0);
  at(0x12F2, false);
  rig.write(0x9000, 0);
  at(0x12F3, false);
  EXPECT_EQ(vrc3Of(rig).latch, 0x1200);
  rig.write(0xC000, 7);
  at(0x1200, false);
  cycles(rig, 255);
  at(0x12FF, false);
  cycles(rig, 1);
  at(0x1200, true);
  cycles(rig, 256);
  at(0x1200, true);
  rig.write(0xA000, 5);
  EXPECT_EQ(vrc3Of(rig).counter, 0x1201);
  EXPECT_EQ(vrc3Of(rig).latch, 0x1500);
  rig.write(0xB000, 6);
  EXPECT_EQ(vrc3Of(rig).counter, 0x1202);
  EXPECT_EQ(vrc3Of(rig).latch, 0x6500);
  rig.write(0xC000, 7);
  at(0x6500, false);
  cycles(rig, 256);
  at(0x6500, true);
  rig.write(0xC000, 3);
  at(0x6500, false);
  EXPECT_FALSE(vrc3Of(rig).eightBit);
  cycles(rig, 255);
  at(0x65FF, false);
  cycles(rig, 1);
  at(0x6600, false);
}

// "VRC3", IRQ Control, IRQ Acknowledge. A trip and a write on one cycle leave the IRQ clear.
TEST(Vrc3Board, TheControlAndTheAcknowledgeMoveTheEnableAndTheCounterAsThePageSays) {
  Rig rig = salamander();
  const auto v = [&rig] { return vrc3Of(rig); };
  rig.write(0x8000, 4);
  rig.write(0xC000, 1);
  EXPECT_TRUE(v().enableAfterAcknowledge);
  EXPECT_FALSE(v().enabled);
  EXPECT_FALSE(v().eightBit);
  EXPECT_FALSE(v().pending);
  EXPECT_EQ(v().counter, 0);
  cycles(rig, 10);
  EXPECT_EQ(v().counter, 0);
  rig.write(0xD000, 0);
  EXPECT_TRUE(v().enabled);
  EXPECT_EQ(v().counter, 0);
  cycles(rig, 1);
  EXPECT_EQ(v().counter, 1);
  rig.write(0xD000, 0xFF);
  EXPECT_EQ(v().counter, 2);
  EXPECT_TRUE(v().enabled);
  rig.write(0xC000, 4);
  EXPECT_EQ(v().counter, 3);
  EXPECT_TRUE(v().eightBit);
  EXPECT_FALSE(v().enabled);
  EXPECT_FALSE(v().enableAfterAcknowledge);
  EXPECT_FALSE(v().pending);
  rig.write(0xD000, 0);
  EXPECT_FALSE(v().enabled);
  cycles(rig, 5);
  EXPECT_EQ(v().counter, 3);
  rig.write(0xC000, 6);
  EXPECT_EQ(v().counter, 4);
  EXPECT_TRUE(v().enabled);
  EXPECT_FALSE(v().enableAfterAcknowledge);
  cycles(rig, 1);
  EXPECT_EQ(v().counter, 5);
  rig.write(0xD000, 0);
  EXPECT_EQ(v().counter, 6);
  EXPECT_FALSE(v().enabled);
  cycles(rig, 3);
  EXPECT_EQ(v().counter, 6);
  rig.write(0x8000, 0xF);
  rig.write(0x9000, 0xF);
  EXPECT_EQ(v().latch, 0x00FF);
  rig.write(0xC000, 6);
  EXPECT_EQ(v().counter, 0x00FF);
  cycles(rig, 1);
  EXPECT_EQ(v().counter, 0x00FF);
  EXPECT_TRUE(v().pending);
  cycles(rig, 1);
  EXPECT_EQ(v().counter, 0x00FF);
  EXPECT_TRUE(v().pending);
  rig.write(0xC000, 6);
  EXPECT_FALSE(v().pending);
  EXPECT_EQ(v().counter, 0x00FF);
  cycles(rig, 1);
  EXPECT_TRUE(v().pending);
  rig.write(0xD000, 0);
  EXPECT_FALSE(v().pending);
  EXPECT_FALSE(v().enabled);
  EXPECT_EQ(v().counter, 0x00FF);
  cycles(rig, 4);
  EXPECT_EQ(v().counter, 0x00FF);
  EXPECT_FALSE(v().pending);
  rig.write(0xC000, 0xFB);
  EXPECT_TRUE(v().enableAfterAcknowledge);
  EXPECT_TRUE(v().enabled);
  EXPECT_FALSE(v().eightBit);
  EXPECT_EQ(v().counter, 0x00FF);
  EXPECT_FALSE(v().pending);
  cycles(rig, 1);
  EXPECT_EQ(v().counter, 0x0100);
  EXPECT_FALSE(v().pending);
  rig.write(0xCFFF, 0);
  EXPECT_EQ(v().counter, 0x0101);
  EXPECT_FALSE(v().enabled);
  rig.write(0xDFFF, 0);
  EXPECT_FALSE(v().enabled);
  EXPECT_EQ(v().counter, 0x0101);
}

TEST(Vrc3Board, TheBoardIsAValue) {
  EXPECT_EQ(Vrc3{}, Vrc3{});
  EXPECT_NE(Vrc3{.prgBank = 1}, Vrc3{});
  EXPECT_NE(Vrc3{.latch = 1}, Vrc3{});
  EXPECT_NE(Vrc3{.enableAfterAcknowledge = true}, Vrc3{});
  EXPECT_NE(Vrc3{.enabled = true}, Vrc3{});
  EXPECT_NE(Vrc3{.eightBit = true}, Vrc3{});
  EXPECT_NE(Vrc3{.counter = 1}, Vrc3{});
  EXPECT_NE(Vrc3{.pending = true}, Vrc3{});
  EXPECT_TRUE(irqAsserted(Vrc3{.pending = true}));
  Rig rig = salamander();
  rig.write(0xF000, 2);
  rig.write(0xC000, 2);
  cycles(rig, 10);
  const Board copy = rig.board;
  EXPECT_EQ(copy, rig.board);
  EXPECT_EQ(vrc3Of(copy).counter, 10);
  EXPECT_EQ(vrc3Of(copy).prgBank, 2);
}

// "VRC3", IRQ Counter Operation, IRQ Control, IRQ Acknowledge; "CPU interrupts", Detailed
// interrupt behavior; "APU Frame Counter", bit 6. The control write lands on cycle 43, the
// counter passes $FFFF on 299, the jump spanning 298-300 polls before 300 and sees the line,
// the sequence is 301-307, INC 308-312 and the acknowledging store 313-316; every later trip
// falls 256 cycles on.
TEST(VrcMachine, TheVrc3InterruptReachesTheCpuInSixteenBitMode) {
  ASSERT_EQ(kVrc3IrqProgram16.size(), 34u);
  Nes m(NesConfig{.rom = vrc3IrqImage16()});
  const auto v = [&m] { return vrc3Of(m.state().board); };
  stepCycles(m, 43);
  EXPECT_EQ(v().latch, 0xFF00);
  EXPECT_EQ(v().counter, 0xFF00);
  EXPECT_TRUE(v().enabled);
  EXPECT_TRUE(v().enableAfterAcknowledge);
  EXPECT_FALSE(v().eightBit);
  EXPECT_FALSE(v().pending);
  stepCycles(m, 298 - 43);
  EXPECT_EQ(v().counter, 0xFFFF);
  EXPECT_FALSE(v().pending);
  stepCycles(m, 1);
  EXPECT_EQ(v().counter, 0xFF00);
  EXPECT_TRUE(v().pending);
  stepCycles(m, 307 - 299);
  EXPECT_EQ(m.state().ram[5], 0);
  stepCycles(m, 312 - 307);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 315 - 312);
  EXPECT_TRUE(v().pending);
  stepCycles(m, 1);
  EXPECT_FALSE(v().pending);
  EXPECT_TRUE(v().enabled);
  EXPECT_EQ(v().counter, 0xFF11);
  stepCycles(m, 568 - 316);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 572 - 568);
  EXPECT_FALSE(v().pending);
  EXPECT_EQ(v().counter, 0xFF11);
  (void)m.run((2000 - 572) * 12);
  EXPECT_EQ(m.state().ram[5], 7);
  EXPECT_FALSE(v().pending);
  EXPECT_EQ(v().counter, 0xFFA5);
}

// "VRC3", IRQ Counter Operation: "the upper 8 bits of the counter are ignored (and never
// incremented)". The timeline is the 16-bit program's with the low byte alone counting.
TEST(VrcMachine, TheVrc3InterruptReachesTheCpuInEightBitMode) {
  ASSERT_EQ(kVrc3IrqProgram8.size(), 34u);
  Nes m(NesConfig{.rom = vrc3IrqImage8()});
  const auto v = [&m] { return vrc3Of(m.state().board); };
  stepCycles(m, 43);
  EXPECT_EQ(v().latch, 0x1200);
  EXPECT_EQ(v().counter, 0x1200);
  EXPECT_TRUE(v().eightBit);
  stepCycles(m, 298 - 43);
  EXPECT_EQ(v().counter, 0x12FF);
  stepCycles(m, 1);
  EXPECT_EQ(v().counter, 0x1200);
  EXPECT_TRUE(v().pending);
  stepCycles(m, 312 - 299);
  EXPECT_EQ(m.state().ram[5], 1);
  stepCycles(m, 316 - 312);
  EXPECT_FALSE(v().pending);
  EXPECT_EQ(v().counter, 0x1211);
  stepCycles(m, 568 - 316);
  EXPECT_EQ(m.state().ram[5], 2);
  stepCycles(m, 572 - 568);
  EXPECT_EQ(v().counter, 0x1211);
  (void)m.run((2000 - 572) * 12);
  EXPECT_EQ(m.state().ram[5], 7);
  EXPECT_FALSE(v().pending);
  EXPECT_EQ(v().counter, 0x12A5);
}

// "Cartridge connector", the pin list: no reset line reaches a board, so a reset leaves each
// one as it stood.
TEST(VrcMachine, ASnapshotCarriesEachBoardAndAnotherBoardsIsRefused) {
  const Bytes vrc1 = vrc1Image();
  const Bytes vrc3 = vrc3IrqImage16();
  const Bytes vrc4 = cycleIrqImage();
  Nes a(NesConfig{.rom = vrc1});
  Nes b(NesConfig{.rom = vrc3});
  Nes d(NesConfig{.rom = vrc4});
  (void)a.run(300 * 12);
  (void)b.run(300 * 12);
  (void)d.run(300 * 12);

  const Vrc1 one = vrc1Of(a.state().board);
  EXPECT_EQ(one.prgBanks, (std::array<std::uint8_t, 3>{5, 0, 0}));
  EXPECT_TRUE(one.horizontal);
  EXPECT_EQ(one.chrBanks, (std::array<std::uint8_t, 2>{0x10, 0}));
  Nes a2(NesConfig{.rom = vrc1});
  a2.restore(a.state());
  EXPECT_EQ(vrc1Of(a2.state().board), one);
  a.reset();
  EXPECT_EQ(vrc1Of(a.state().board), one);
  stepCycles(a, 7);
  EXPECT_EQ(vrc1Of(a.state().board), one);

  const Vrc3 three = vrc3Of(b.state().board);
  EXPECT_EQ(three.counter, 0xFF01);
  EXPECT_TRUE(three.pending);
  EXPECT_TRUE(three.enabled);
  EXPECT_EQ(b.state().ram[5], 0);
  Nes b2(NesConfig{.rom = vrc3});
  b2.restore(b.state());
  EXPECT_EQ(vrc3Of(b2.state().board), three);
  b.reset();
  EXPECT_EQ(vrc3Of(b.state().board), three);
  stepCycles(b, 7);
  EXPECT_EQ(vrc3Of(b.state().board).counter, 0xFF08);
  EXPECT_TRUE(vrc3Of(b.state().board).pending);

  const Vrc24 four = vrc24Of(d.state().board);
  EXPECT_EQ(four.irq.counter, 13);
  EXPECT_TRUE(four.irq.pending);
  EXPECT_TRUE(four.irq.enabled);
  EXPECT_TRUE(four.irq.cycleMode);
  EXPECT_EQ(d.state().ram[5], 1);
  Nes d2(NesConfig{.rom = vrc4});
  d2.restore(d.state());
  EXPECT_EQ(vrc24Of(d2.state().board), four);
  d.reset();
  EXPECT_EQ(vrc24Of(d.state().board), four);
  stepCycles(d, 7);
  EXPECT_EQ(vrc24Of(d.state().board).irq.counter, 20);

  // The VRC1 and the VRC4 carry no CHR RAM, so their snapshots reach the board's check; the
  // VRC3's 8 KB of CHR RAM is refused before it.
  const std::string refused = "a snapshot of another cartridge: its board is not this machine's";
  EXPECT_EQ(restoreRefusal(a, d.state()), refused);
  EXPECT_EQ(restoreRefusal(d, a.state()), refused);
  EXPECT_EQ(restoreRefusal(b, d.state()),
            "a snapshot of another cartridge: its CHR RAM is 0 bytes and this machine's is 8192");
}

// ---- VrcProgram ----

// "VRC2 and VRC4", CHR Selects: "On VRC2a (mapper 22), the low bit is ignored (right shift value
// by 1)"; the program's source and header source; "PPU pattern tables"; "PPU palettes"; "PPU
// registers", PPUMASK; "PPU frame timing", VBL Flag Timing. The startup's first wait for the
// vertical-blank flag reads $2002 on the cycle the flag rises, which reads it clear and
// suppresses it for that frame, so the wait ends in the second frame; main then reaches its
// first wait just after the sixth vertical blank's NMI. Step k of the program lands in vertical
// blank 7 + 8k, counted from 0, inside frame run 8 + 8k, so its eight pictures are 9 + 8k to
// 16 + 8k; steps 2b and 2b + 1 draw 1 KB bank b, and step 256 draws bank 0 again with no
// emphasis.
TEST(VrcProgram, TheChrBankingTestDrawsEachBankUnderTheShift) {
  constexpr std::uint64_t kFirstStep = 8;
  constexpr std::uint64_t kLastPicture = 2072;
  std::optional<Bytes> image;
  loadOrSkip(NEASANT_NES_TEST_ROMS, "NEASANT_NES_TEST_ROMS", "NEASANT_REQUIRE_NES_TEST_ROMS",
             "m22chrbankingtest/0-127.nes", image);
  if (!image) return;
  const auto header = parseCartridgeHeader(*image);
  ASSERT_TRUE(header);
  EXPECT_EQ(header->format, HeaderFormat::Nes2);
  EXPECT_EQ(header->mapper, 22);
  EXPECT_EQ(header->submapper, 0);
  EXPECT_EQ(header->prgRomBytes, 16384u);
  EXPECT_EQ(header->chrRomBytes, 131072u);
  EXPECT_EQ(header->prgRamBytes, 0u);
  EXPECT_EQ(header->prgNvramBytes, 0u);
  EXPECT_EQ(header->chrRamBytes, 0u);
  EXPECT_EQ(header->mirroring, Mirroring::Horizontal);
  EXPECT_FALSE(header->battery);
  const Cartridge c = makeCartridge(*image);
  EXPECT_EQ(c.prgRamBytes, 0u);
  ASSERT_TRUE(std::holds_alternative<Vrc24>(boardFor(c)));

  Nes m(NesConfig{.rom = *image});
  m.setJoypad(JoypadPort::One, Joypad{});
  m.setJoypad(JoypadPort::Two, Joypad{});
  PictureKeeper keeper;
  ChrWrites writes;
  m.setFrameObserver(&keeper);
  m.setObserver(&writes);
  int failingPictures = 0;
  for (std::uint64_t frame = 1; frame <= kLastPicture && failingPictures < 3; ++frame) {
    (void)m.run(kFrame);
    ASSERT_EQ(keeper.pictures, frame);
    const NesState& s = m.state();
    if (frame == kFirstStep) {
      ASSERT_EQ(writes.writes.size(), 2u);
      EXPECT_EQ(writes.writes[0], (std::pair<std::uint16_t, std::uint8_t>{0xB001, 0}));
      EXPECT_EQ(writes.writes[1], (std::pair<std::uint16_t, std::uint8_t>{0xB003, 0}));
      EXPECT_EQ(s.ppu.ctrl, 0x84);
      EXPECT_EQ(s.ppu.palette[0], 0x0F);
      EXPECT_EQ(s.ppu.palette[1], 0x01);
      EXPECT_EQ(s.ppu.palette[2], 0x23);
      EXPECT_EQ(s.ppu.palette[3], 0x30);
      EXPECT_EQ(s.ppu.ciram[0x0EE], 0x40);
      EXPECT_EQ(s.ppu.ciram[0x0EE + 480], 0x4F);
      EXPECT_EQ(s.ppu.ciram[0x0EF], 0x50);
      EXPECT_EQ(s.ppu.ciram[0x0F1 + 480], 0x7F);
    }
    if (frame >= kFirstStep && (frame - kFirstStep) % 8 == 0) {
      const std::uint64_t k = (frame - kFirstStep) / 8;
      SCOPED_TRACE("step " + std::to_string(k));
      ASSERT_EQ(writes.writes.size(), 2 * (k + 1));
      using Write = std::pair<std::uint16_t, std::uint8_t>;
      EXPECT_EQ(writes.writes[2 * k], (Write{0xB001, static_cast<std::uint8_t>(k & 15)}));
      EXPECT_EQ(writes.writes[2 * k + 1], (Write{0xB003, static_cast<std::uint8_t>((k >> 4) & 15)}));
      EXPECT_EQ(vrc24Of(s.board).chrBanks[1], k & 255);
      EXPECT_EQ(s.ppu.mask, 0x0E | (k & 7) << 5);
    }
    if (frame <= kFirstStep) continue;
    const std::uint64_t k = (frame - kFirstStep - 1) >> 3;
    const std::size_t bank = static_cast<std::size_t>((k & 255) >> 1);
    const auto emphasis = static_cast<std::uint8_t>(k & 7);
    ASSERT_EQ(keeper.dots.size(), kPictureDots);
    int mismatches = 0;
    for (int y = 0; y < 240; ++y) {
      for (int x = 0; x < 256; ++x) {
        const std::uint16_t want = bankTestDot(c.chrRom, bank, emphasis, x, y);
        const std::uint16_t got = keeper.dots[static_cast<std::size_t>(y * 256 + x)];
        if (got != want) {
          if (mismatches < 3) {
            ADD_FAILURE() << "picture " << frame << ": dot (" << x << ", " << y << ") is $"
                          << std::hex << got << ", expected $" << want << std::dec;
          }
          ++mismatches;
        }
      }
    }
    if (mismatches != 0) ++failingPictures;
  }
  m.setFrameObserver(nullptr);
  m.setObserver(nullptr);
}

}  // namespace
