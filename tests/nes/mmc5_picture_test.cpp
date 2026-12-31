#include "neasant/apu/apu.h"
#include "neasant/mappers/mmc5.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "authored_image.h"
#include "rom_harness.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

// The MMC5's picture and sound side on the pins and on the machine: the extended attributes,
// the vertical split, the two pulses and the PCM channel. Each case names the NESdev wiki page
// and section it is read from, "MMC5", "MMC5 audio", "ExROM", "APU Pulse", "APU Envelope", "APU
// Length Counter" and "APU Mixer".

namespace {

using neasant::ApuFilter;
using neasant::ApuState;
using neasant::apuMix;
using neasant::Board;
using neasant::boardAudioLevel;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardPpuAccess;
using neasant::Cartridge;
using neasant::Console;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::dotEmphasis;
using neasant::dotEntry;
using neasant::kPictureWidth;
using neasant::makeCartridge;
using neasant::Mmc5;
using neasant::Mmc5Pulse;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::PictureKeeper;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;
using Frames = std::vector<std::int16_t>;
using Picture = std::vector<std::uint16_t>;

constexpr std::size_t kUnit = 16384;    // an iNES PRG unit
constexpr std::size_t kChrUnit = 8192;  // an iNES CHR unit
constexpr std::size_t kPrgBank = 8192;  // the MMC5's smallest PRG bank
constexpr std::size_t kChrBank = 1024;  // the MMC5's smallest CHR bank

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// A CPU read on the pins with the data lines holding $5A beforehand, so a read the board
// leaves alone shows it.
CpuAnswer readCpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
                  std::span<std::uint8_t> prgRam) {
  CpuPins pins{.address = address, .data = 0x5A};
  const bool decoded = boardCpuCycle(board, cartridge, pins, prgRam);
  return {decoded, pins.data};
}

bool writeCpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
              std::uint8_t value, std::span<std::uint8_t> prgRam) {
  CpuPins pins{.address = address, .data = value, .write = true};
  return boardCpuCycle(board, cartridge, pins, prgRam);
}

std::pair<bool, PpuPins> readPpu(Board& board, const Cartridge& cartridge,
                                 std::uint16_t address) {
  PpuPins pins{.address = address, .data = 0x5A, .read = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, {});
  return {answered, pins};
}

// The byte a pattern-table read of the CHR ROM answers.
std::uint8_t chrByte(Board& board, const Cartridge& cartridge, std::uint16_t address) {
  return readPpu(board, cartridge, address).second.data;
}

// An iNES header naming mapper 5 with `prgUnits` of 16 KB and `chrUnits` of 8 KB, byte 8
// zero, horizontal: the library's shape.
Header mmc5Header(std::uint8_t prgUnits, std::uint8_t chrUnits) {
  return inesHeader({.prgUnits = prgUnits, .chrUnits = chrUnits, .mapper = 5});
}

// An image under `header` with every bank marked: 8 KB PRG bank `b` holds `b` at its offset
// 0 and `b` ^ $FF at its offset $1FF0, clear of the vectors; 1 KB CHR bank `k` holds its low
// byte at offset 0, its high byte at offset 1 and its low byte ^ $FF at offset $3FF.
Bytes markedImage(const Header& header, std::size_t prgBanks, std::size_t chrBanks,
                  std::uint16_t entry = 0x8000) {
  Bytes image = authoredImage(header, prgBanks * kPrgBank, chrBanks * kChrBank, entry);
  for (std::size_t b = 0; b < prgBanks; ++b) {
    prgAt(image, b * kPrgBank) = static_cast<std::uint8_t>(b);
    prgAt(image, b * kPrgBank + 0x1FF0) = static_cast<std::uint8_t>(b ^ 0xFF);
  }
  const std::size_t chr = 16 + prgBanks * kPrgBank;
  for (std::size_t k = 0; k < chrBanks; ++k) {
    image[chr + k * kChrBank] = static_cast<std::uint8_t>(k & 0xFF);
    image[chr + k * kChrBank + 1] = static_cast<std::uint8_t>(k >> 8);
    image[chr + k * kChrBank + 0x3FF] = static_cast<std::uint8_t>((k & 0xFF) ^ 0xFF);
  }
  return image;
}

// The chip as the board holds it.
const Mmc5& mmc5Of(const Board& board) {
  return std::get<Mmc5>(board);
}
Mmc5& mmc5In(Board& board) {
  return std::get<Mmc5>(board);
}

// A board on a cartridge built from `image`, with the PRG RAM the cartridge declares.
struct Rig {
  Cartridge c;
  Board board;
  Bytes prgRam;
  explicit Rig(const Bytes& image)
      : c(makeCartridge(image)), board(boardFor(c)), prgRam(c.prgRamBytes) {}
  CpuAnswer read(std::uint16_t address) { return readCpu(board, c, address, prgRam); }
  bool write(std::uint16_t address, std::uint8_t value) {
    return writeCpu(board, c, address, value, prgRam);
  }
  std::pair<bool, PpuPins> ppuRead(std::uint16_t address) { return readPpu(board, c, address); }
  std::uint8_t chr(std::uint16_t address) { return chrByte(board, c, address); }
  Mmc5& chip() { return mmc5In(board); }
};

// A detector rig: the board on mapper 5 with 128 KB of PRG ROM and 8 KB of CHR ROM.
Rig detectorRig() {
  return Rig(authoredImage(mmc5Header(8, 1), 8 * kUnit, kChrUnit));
}

// `n` CPU presentations on the pins, each a read of $0000, which the board leaves alone.
void cycles(Rig& rig, int n) {
  for (int i = 0; i < n; ++i) (void)rig.read(0x0000);
}

// Four read presentations: $2000 three times and $23C0 once, the detection's run as the
// chip sees it at a line's start.
void detect(Rig& rig) {
  for (int i = 0; i < 3; ++i) (void)rig.ppuRead(0x2000);
  (void)rig.ppuRead(0x23C0);
}

// `n` read presentations of one address.
void reads(Rig& rig, int n, std::uint16_t address) {
  for (int i = 0; i < n; ++i) (void)rig.ppuRead(address);
}

// A read of $0010, which ends any run of matching reads a read of $2000 began, then a line's
// detection as the chip sees it and 158 read presentations of $0010, leaving the count at 158
// so the next read steps the split's line.
void nextLine(Rig& rig) {
  (void)rig.ppuRead(0x0010);
  detect(rig);
  reads(rig, 158, 0x0010);
}

// The extended RAM filled by hand: byte `i` below $3C0 with `i` & $FF, the attribute bytes
// $3C0-$3FF with $E4 (pairs 0, 1, 2 and 3 from the low bits up), and byte $3C0 with $1B.
void exramPattern(Rig& rig) {
  Mmc5& chip = rig.chip();
  for (std::size_t i = 0; i < 0x3C0; ++i) chip.exram[i] = static_cast<std::uint8_t>(i & 0xFF);
  for (std::size_t i = 0x3C0; i < 0x400; ++i) chip.exram[i] = 0xE4;
  chip.exram[0x3C0] = 0x1B;
}

// Cases 4-6's rig: 32 KB of CHR ROM, eight 4 KB banks; the extended RAM's pattern; 1 KB CHR
// banks with the sprites' register 0 at 9; mode 0; every nametable the console's first
// kilobyte; rendering on; the split's scroll 7 and bank 5.
Rig splitRig() {
  Rig rig(markedImage(mmc5Header(8, 4), 16, 32));
  exramPattern(rig);
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5120, 9);
  (void)rig.write(0x5104, 0);
  (void)rig.write(0x5105, 0);
  (void)rig.write(0x2001, 0x18);
  (void)rig.write(0x5201, 7);
  (void)rig.write(0x5202, 5);
  return rig;
}

// Sets the chip's clock to fall on the next presentation and makes that presentation.
void clock(Rig& rig) {
  rig.chip().audioDivider = 7423;
  cycles(rig, 1);
}

// A pulse made to sound by hand: duty 3 at step 0, high; enabled with its length counter at
// 1; the constant volume `volume`.
void sounding(Mmc5Pulse& pulse, std::uint8_t volume) {
  pulse.duty = 3;
  pulse.step = 0;
  pulse.enabled = true;
  pulse.lengthCounter = 1;
  pulse.constantVolume = true;
  pulse.volume = volume;
}

// A machine image of `prgBanks` 8 KB banks, every bank marked and the vectors kept:
// `program` at $E000, the last bank's offset 0, the reset vector there, NMI at `nmi` and IRQ
// at `irq`, and a handler at the last bank's offset $100.
Bytes programImage(const Header& header, std::size_t prgBanks, const Bytes& program,
                   std::uint16_t nmi = 0xE000, std::uint16_t irq = 0xE000,
                   const Bytes& atE100 = {}) {
  const std::size_t chrBanks = std::size_t{header[5]} * 8;
  Bytes image = markedImage(header, prgBanks, chrBanks, 0xE000);
  const std::size_t last = (prgBanks - 1) * kPrgBank;
  placeProgram(image, last, program);
  placeProgram(image, last + 0x100, atE100);
  prgAt(image, last + 0x1FFA) = static_cast<std::uint8_t>(nmi & 0xFF);
  prgAt(image, last + 0x1FFB) = static_cast<std::uint8_t>(nmi >> 8);
  prgAt(image, last + 0x1FFE) = static_cast<std::uint8_t>(irq & 0xFF);
  prgAt(image, last + 0x1FFF) = static_cast<std::uint8_t>(irq >> 8);
  return image;
}

// An image of `prgBanks` 8 KB banks and the header's CHR, zeroed and unmarked, its three
// vectors at $E000 and `program` placed at the last bank's offset 0.
Bytes plainProgramImage(const Header& header, std::size_t prgBanks, const Bytes& program) {
  Bytes image =
      authoredImage(header, prgBanks * kPrgBank, std::size_t{header[5]} * kChrUnit, 0xE000);
  placeProgram(image, (prgBanks - 1) * kPrgBank, program);
  return image;
}

NesConfig famicom(const Bytes& image) {
  return NesConfig{.rom = image, .console = Console::Famicom};
}

void stepCycles(Nes& machine, long n) {
  for (long i = 0; i < n; ++i) machine.step();
}

Bytes joined(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
  return out;
}

// The opening of the two picture programs: the frame interrupt inhibited, two vertical blanks
// waited out, PRG mode 3 and 1 KB CHR banks, extended RAM mode 2.
const Bytes kOpening{
    0x78,                                            // SEI
    0xA9, 0x40, 0x8D, 0x17, 0x40,                    // $4017 = $40
    0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
    0x2C, 0x02, 0x20, 0x10, 0xFB,                    // BIT $2002; BPL -5
    0xA9, 0x03, 0x8D, 0x00, 0x51, 0x8D, 0x01, 0x51,  // $5100 = $5101 = 3
    0xA9, 0x02, 0x8D, 0x04, 0x51,                    // $5104 = 2
};

// A palette entry written through the port: v = $3F00 | `entry`, then `value`.
Bytes paletteWrite(std::uint8_t entry, std::uint8_t value) {
  return {0xA9, 0x3F, 0x8D, 0x06, 0x20, 0xA9, entry, 0x8D,
          0x06, 0x20, 0xA9, value, 0x8D, 0x07, 0x20};
}

// OAM filled with $F0 from address 0: every sprite below the picture.
const Bytes kClearOam{
    0xA9, 0x00, 0x8D, 0x03, 0x20,                                // OAMADDR = 0
    0xA2, 0x00, 0xA9, 0xF0, 0x8D, 0x04, 0x20, 0xE8, 0xD0, 0xFA,  // 256 writes of $F0
};

// Case 8's program: tile row 1's first three tiles given extended attributes, mode 1, $5130
// at `upper`, three palette entries, OAM cleared, rendering on, a loop at $E084.
Bytes extendedAttributeProgram(std::uint8_t upper) {
  return joined({
      kOpening,
      {0xA9, 0x41, 0x8D, 0x20, 0x5C},   // $5C20 = $41: palette 1, bank 1
      {0xA9, 0x82, 0x8D, 0x21, 0x5C},   // $5C21 = $82: palette 2, bank 2
      {0xA9, 0xE1, 0x8D, 0x22, 0x5C},   // $5C22 = $E1: palette 3, bank $21
      {0xA9, 0x01, 0x8D, 0x04, 0x51},   // $5104 = 1
      {0xA9, upper, 0x8D, 0x30, 0x51},  // $5130 = upper
      paletteWrite(0x05, 0x16),
      paletteWrite(0x09, 0x2A),
      paletteWrite(0x0D, 0x12),
      kClearOam,
      {0xA9, 0x00, 0x8D, 0x00, 0x20},                    // $2000 = 0
      {0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20},  // v = 0
      {0xA9, 0x1E, 0x8D, 0x01, 0x20},                    // $2001 = $1E
      {0x4C, 0x84, 0xE0},                                // JMP $E084
  });
}

// Cases 9-13's program: the extended RAM below $3C0 written with each byte's nametable row,
// its attribute bytes with $E4 and row 2's column 8 with $42; $5104 = `mode`, $5200 =
// `control`, $5201 = `scroll`, $5202 = 1; four palette entries; OAM cleared; the console's
// horizontal scroll `scrollX`; rendering on; a loop at $E0E0.
Bytes splitProgram(std::uint8_t control, std::uint8_t scroll, std::uint8_t mode,
                   std::uint8_t scrollX) {
  // TXA; LSR five times: the index's bits 7-5, its row within the page.
  const Bytes row{0x8A, 0x4A, 0x4A, 0x4A, 0x4A, 0x4A};
  return joined({
      kOpening,
      {0xA2, 0x00},
      row,
      {0x9D, 0x00, 0x5C, 0xE8, 0xD0, 0xF4},  // STA $5C00,X; INX; BNE -12
      {0xA2, 0x00},
      row,
      {0x18, 0x69, 0x08, 0x9D, 0x00, 0x5D, 0xE8, 0xD0, 0xF1},  // +8; STA $5D00,X; BNE -15
      {0xA2, 0x00},
      row,
      {0x18, 0x69, 0x10, 0x9D, 0x00, 0x5E, 0xE8, 0xD0, 0xF1},  // +16; STA $5E00,X; BNE -15
      {0xA2, 0x00},
      row,
      {0x18, 0x69, 0x18, 0x9D, 0x00, 0x5F, 0xE8, 0xD0, 0xF1},  // +24; STA $5F00,X; BNE -15
      {0xA2, 0xC0, 0xA9, 0xE4, 0x9D, 0x00, 0x5F, 0xE8, 0xD0, 0xFA},  // $5FC0-$5FFF = $E4
      {0xA9, 0x42, 0x8D, 0x48, 0x5C},                                // $5C48 = $42
      {0xA9, mode, 0x8D, 0x04, 0x51},                                // $5104 = mode
      {0xA9, control, 0x8D, 0x00, 0x52},                             // $5200 = control
      {0xA9, scroll, 0x8D, 0x01, 0x52},                              // $5201 = scroll
      {0xA9, 0x01, 0x8D, 0x02, 0x52},                                // $5202 = 1
      paletteWrite(0x01, 0x01),
      paletteWrite(0x05, 0x05),
      paletteWrite(0x09, 0x09),
      paletteWrite(0x0D, 0x0D),
      kClearOam,
      {0xA9, 0x00, 0x8D, 0x00, 0x20},     // $2000 = 0
      {0xA9, scrollX, 0x8D, 0x05, 0x20},  // $2005 = scrollX
      {0xA9, 0x00, 0x8D, 0x05, 0x20},     // $2005 = 0
      {0xA9, 0x1E, 0x8D, 0x01, 0x20},     // $2001 = $1E
      {0x4C, 0xE0, 0xE0},                 // JMP $E0E0
  });
}

// Cases 9-13's image: 128 KB of PRG ROM and 128 KB of CHR ROM, zeroed but for tile `n` of
// 4 KB bank 1, whose even rows' low plane hold `n`, and tile 0 of 4 KB bank 2, solid colour 1.
Bytes splitImage(const Bytes& program) {
  Bytes image = plainProgramImage(mmc5Header(8, 16), 16, program);
  const std::size_t chr = 16 + 16 * kPrgBank;
  for (std::size_t n = 0; n < 32; ++n) {
    for (const std::size_t r : {0u, 2u, 4u, 6u}) {
      image[chr + 4096 + 16 * n + r] = static_cast<std::uint8_t>(n);
    }
  }
  for (std::size_t r = 0; r < 8; ++r) image[chr + 8192 + r] = 0xFF;
  return image;
}

// The palette entry a split column draws at (x, y) under the split program with scroll 19:
// the split's line L, 19 at line 0, one more a line, 239 followed by 0; its row L >> 3 as the
// tile; the PPU's own row y & 7 (CL mode), the even rows holding the tile's number and the odd
// ones 0; the attribute pair the chip takes from $E4 by L's bit 4 and the column's bit 1.
std::uint8_t splitEntry(unsigned x, unsigned y) {
  const unsigned line = y <= 220 ? 19 + y : y - 221;
  const unsigned row = line >> 3;
  const unsigned column = x >> 3;
  if ((y & 1u) != 0) return 0;
  if (((row >> (7 - (x & 7u))) & 1u) == 0) return 0;
  const unsigned pair = ((line >> 4) & 1u) * 2 + ((column >> 1) & 1u);
  return static_cast<std::uint8_t>(4 * pair + 1);
}

// Runs a machine on `image` four frames and answers its last picture, the chip as it stands
// after the run in `chip`.
Picture fourFrames(const Bytes& image, Mmc5& chip) {
  Nes m(NesConfig{.rom = image});
  PictureKeeper pictures;
  m.setFrameObserver(&pictures);
  m.run(4 * kFrame);
  chip = mmc5Of(m.state().board);
  return pictures.dots;
}

std::uint8_t entryAt(const Picture& picture, unsigned x, unsigned y) {
  return dotEntry(picture[y * kPictureWidth + x]);
}

// Every dot of lines 1-239 against `expected`, and no emphasis on any dot.
template <typename Expected>
void expectPicture(const Picture& picture, Expected expected) {
  ASSERT_EQ(picture.size(), std::size_t{kPictureWidth} * 240);
  for (unsigned y = 1; y < 240; ++y) {
    for (unsigned x = 0; x < kPictureWidth; ++x) {
      ASSERT_EQ(entryAt(picture, x, y), expected(x, y)) << x << " " << y;
    }
  }
  for (const std::uint16_t dot : picture) ASSERT_EQ(dotEmphasis(dot), 0);
}

// The sound programs. Case 22's: $5011 = $80 on cycle 12, a loop at $E005.
const Bytes kPcmProgram{
    0xA9, 0x80, 0x8D, 0x11, 0x50,  // LDA #$80; STA $5011
    0x4C, 0x05, 0xE0,              // JMP $E005
};

// Case 23's: $5000 = $BF on cycle 12, $5002 = $FF on 18, $5015 = 1 on 24, $5003 = $08 on 30,
// a loop at $E014.
const Bytes kPulseProgram{
    0xA9, 0xBF, 0x8D, 0x00, 0x50,  // duty 2, halt, constant volume 15
    0xA9, 0xFF, 0x8D, 0x02, 0x50,  // the period's low bits $FF
    0xA9, 0x01, 0x8D, 0x15, 0x50,  // pulse 1 enabled
    0xA9, 0x08, 0x8D, 0x03, 0x50,  // length entry 1, the period's high bits 0
    0x4C, 0x14, 0xE0,              // JMP $E014
};

// Case 24's: read mode with the interrupt enabled on cycle 12, ROM bank 0 at $8000 on 18,
// CLI, reads of $9FF0 on 24 and $8000 on 28, a loop at $E011; the handler reads $5010 into
// zero page 2.
const Bytes kReadModeProgram{
    0xA9, 0x81, 0x8D, 0x10, 0x50,  // $5010 = $81
    0xA9, 0x80, 0x8D, 0x14, 0x51,  // $5114 = $80
    0x58,                          // CLI
    0xAD, 0xF0, 0x9F,              // LDA $9FF0: the bank's $FF mark
    0xAD, 0x00, 0x80,              // LDA $8000: the bank's 0 mark
    0x4C, 0x11, 0xE0,              // JMP $E011
};
const Bytes kReadModeHandler{
    0xAD, 0x10, 0x50,  // LDA $5010
    0x85, 0x02,        // STA $02
    0x40,              // RTI
};

// ---- Mmc5Picture ----

TEST(Mmc5Picture, TheSplitRegistersLoadAndPowerOnClearsThem) {
  // NESdev wiki, "MMC5", Vertical Split Mode, Vertical Split Scroll, Vertical Split Bank:
  // write only; the first two cleared at reset.
  const Mmc5 fresh{};
  EXPECT_EQ(fresh.extendedAttribute, 0);
  EXPECT_FALSE(fresh.splitEnabled);
  EXPECT_FALSE(fresh.splitRight);
  EXPECT_EQ(fresh.splitThreshold, 0);
  EXPECT_EQ(fresh.splitScroll, 0);
  EXPECT_EQ(fresh.splitBank, 0);
  EXPECT_EQ(fresh.splitLine, 0);

  Rig rig = detectorRig();
  const auto expectSplit = [&](bool enabled, bool right, int threshold) {
    EXPECT_EQ(rig.chip().splitEnabled, enabled);
    EXPECT_EQ(rig.chip().splitRight, right);
    EXPECT_EQ(rig.chip().splitThreshold, threshold);
  };
  EXPECT_TRUE(rig.write(0x5200, 0xFF));
  expectSplit(true, true, 31);
  EXPECT_TRUE(rig.write(0x5200, 0x88));
  expectSplit(true, false, 8);
  EXPECT_TRUE(rig.write(0x5200, 0x5F));
  expectSplit(false, true, 31);
  EXPECT_TRUE(rig.write(0x5200, 0x20));  // bit 5 dropped
  expectSplit(false, false, 0);
  EXPECT_TRUE(rig.write(0x5201, 0xEF));
  EXPECT_EQ(rig.chip().splitScroll, 0xEF);
  EXPECT_TRUE(rig.write(0x5202, 0xA5));
  EXPECT_EQ(rig.chip().splitBank, 0xA5);
  const Mmc5 before = rig.chip();
  for (const std::uint16_t address :
       std::initializer_list<std::uint16_t>{0x5200, 0x5201, 0x5202}) {
    EXPECT_EQ(rig.read(address), (CpuAnswer{false, 0x5A})) << std::hex << address;
  }
  // Every presentation moves the idle count, the sound's divider and the pulses' timers; the
  // reads change nothing else.
  Mmc5 after = rig.chip();
  after.idleCycles = before.idleCycles;
  after.ppuReadSeen = before.ppuReadSeen;
  after.audioDivider = before.audioDivider;
  after.pulse = before.pulse;
  EXPECT_EQ(after, before);
}

TEST(Mmc5Picture, TheExtendedAttributesColourAndBankEachTile) {
  // NESdev wiki, "MMC5", Extended attributes and its address table; Fill-mode color; Upper
  // CHR Bank bits, Extended Attribute Background Rendering; Internal extended RAM mode, the
  // table's last column; PPU Data Substitution Enable. Every count here stays below 126.
  Rig rig(markedImage(mmc5Header(8, 128), 16, 1024));  // 1 MB of CHR
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5120, 1);
  (void)rig.write(0x5128, 2);  // the background's set written last
  rig.chip().exram[0x041] = 0xE7;
  (void)rig.write(0x2000, 0x20);  // 8x16 sprites, so a frame's background reads take $5128
  (void)rig.write(0x2001, 0x18);
  detect(rig);  // count 0

  // Mode 3, the power-on mode: the latch is taken and nothing is substituted.
  auto [answered, pins] = rig.ppuRead(0x2041);
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_EQ(rig.chip().extendedAttribute, 0xE7);
  EXPECT_FALSE(rig.ppuRead(0x23D0).first);
  EXPECT_EQ(rig.chr(0x0000), 2);  // count 2, the background's register 8

  (void)rig.write(0x5104, 1);
  EXPECT_FALSE(rig.ppuRead(0x2041).first);  // count 3, tile 3's nametable byte
  EXPECT_EQ(rig.chip().extendedAttribute, 0xE7);
  std::tie(answered, pins) = rig.ppuRead(0x23D0);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0xFF);  // palette 3 in four pairs
  EXPECT_FALSE(pins.ciramEnable);
  EXPECT_EQ(rig.chr(0x0000), 0x9C);  // 4 KB bank $27, 1 KB bank 156
  EXPECT_EQ(rig.chr(0x0001), 0);
  EXPECT_EQ(rig.chr(0x1000), 0x9C);  // A12 from the byte
  EXPECT_EQ(rig.chr(0x0400), 0x9D);
  EXPECT_EQ(rig.chr(0x0FFF), 0x60);  // 1 KB bank 159's last byte
  (void)rig.write(0x5130, 1);
  EXPECT_EQ(rig.chr(0x0000), 0x9C);  // bank $67, 1 KB bank $19C: $5130 as it stands
  EXPECT_EQ(rig.chr(0x0001), 1);
  (void)rig.write(0x5130, 3);
  EXPECT_EQ(rig.chr(0x0000), 0x9C);  // bank $E7, 1 KB bank $39C
  EXPECT_EQ(rig.chr(0x0001), 3);

  // Fill mode: the fill tile, and the extended attribute's palette in place of the colour.
  (void)rig.write(0x5105, 0xFF);
  (void)rig.write(0x5107, 2);
  std::tie(answered, pins) = rig.ppuRead(0x2041);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0);
  std::tie(answered, pins) = rig.ppuRead(0x23D0);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0xFF);  // not the colour's $AA

  // The extended RAM as the nametable: the byte as the tile index.
  (void)rig.write(0x5105, 0xAA);
  std::tie(answered, pins) = rig.ppuRead(0x2041);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0xE7);
  EXPECT_EQ(rig.chip().extendedAttribute, 0xE7);

  // Mode 2: a nametable in the extended RAM reads zeros, and no extended attributes.
  (void)rig.write(0x5104, 2);
  std::tie(answered, pins) = rig.ppuRead(0x23D0);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0);
  EXPECT_EQ(rig.chr(0x0000), 2);
  (void)rig.write(0x5104, 1);
  (void)rig.write(0x5105, 0);

  // The rendering bits clear: nothing substituted, the sprites' set.
  (void)rig.write(0x2001, 0);
  detect(rig);
  EXPECT_FALSE(rig.ppuRead(0x2041).first);
  EXPECT_FALSE(rig.ppuRead(0x23D0).first);
  EXPECT_EQ(rig.chr(0x0000), 1);

  // Outside a frame: nothing substituted, the set written last.
  (void)rig.write(0x2001, 0x18);
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_FALSE(rig.ppuRead(0x23D0).first);
  EXPECT_EQ(rig.chr(0x0000), 2);
}

TEST(Mmc5Picture, TheSpriteWindowKeepsTheSpritesBanksUnderTheExtendedAttributes) {
  // NESdev wiki, "MMC5", CHR Bankswitching; Extended attributes.
  Rig rig(markedImage(mmc5Header(8, 128), 16, 1024));
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5120, 1);
  (void)rig.write(0x5128, 2);
  rig.chip().exram[0x041] = 0xE7;
  (void)rig.write(0x5104, 1);
  (void)rig.write(0x2001, 0x18);
  detect(rig);
  reads(rig, 126, 0x0010);
  EXPECT_EQ(rig.chr(0x0000), 1);  // count 126, the window's first read: register 0
  const auto [answered, pins] = rig.ppuRead(0x2041);  // count 127, a slot's dummy read
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_EQ(rig.chip().extendedAttribute, 0xE7);
  EXPECT_FALSE(rig.ppuRead(0x23D0).first);  // count 128: no tile
  reads(rig, 28, 0x0010);
  EXPECT_EQ(rig.chr(0x0000), 1);     // 157, the window's last
  EXPECT_EQ(rig.chr(0x0000), 0x9C);  // 158, the line below's tile 0

  (void)rig.write(0x2000, 0x20);  // 8x16 sprites
  detect(rig);
  reads(rig, 126, 0x0010);
  EXPECT_EQ(rig.chr(0x0000), 1);
  reads(rig, 31, 0x0010);
  // The detection's three reads of $2000 latched exram[$000], 0: 4 KB bank 0, neither the
  // sprites' register (1) nor the background's (2).
  EXPECT_EQ(rig.chr(0x0000), 0);
}

TEST(Mmc5Picture, TheSplitTakesTheColumnsItsSideNames) {
  // NESdev wiki, "MMC5", Vertical Split Mode, Horizontal Behavior and Vertical Behavior;
  // Vertical Split Bank.
  Rig rig = splitRig();
  (void)rig.write(0x5200, 0x88);  // left, 8
  detect(rig);
  EXPECT_EQ(rig.chip().splitLine, 7);
  EXPECT_EQ(rig.chip().fetchCount, 0);
  // Tile 2: the split's bank, 4 KB bank 5, 1 KB bank 20, A12 from the register.
  EXPECT_EQ(rig.chr(0x0000), 20);
  EXPECT_EQ(rig.chr(0x1000), 20);
  // Tile 3: row 0, column 3; the attribute pair at bits 3-2 of $1B.
  auto [answered, pins] = rig.ppuRead(0x2003);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 3);
  EXPECT_FALSE(pins.ciramEnable);
  std::tie(answered, pins) = rig.ppuRead(0x23C0);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0xAA);
  EXPECT_EQ(rig.chr(0x0C00), 23);
  EXPECT_EQ(rig.chr(0x0FFF), 0xE8);
  // Tile 8, the first normal column.
  reads(rig, 16, 0x0010);
  std::tie(answered, pins) = rig.ppuRead(0x2008);
  EXPECT_FALSE(answered);
  EXPECT_TRUE(pins.ciramEnable);
  EXPECT_FALSE(rig.ppuRead(0x23C2).first);
  EXPECT_EQ(rig.chr(0x0000), 9);  // the sprites' register, 8x8
  reads(rig, 101, 0x0010);
  EXPECT_EQ(rig.chr(0x0000), 9);  // count 126, the window
  reads(rig, 31, 0x0010);
  // Count 158: the step before the answer; tile 0, line 8: row 1.
  std::tie(answered, pins) = rig.ppuRead(0x2000);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x20);
  EXPECT_EQ(rig.chip().splitLine, 8);
  EXPECT_EQ(rig.ppuRead(0x23C0).second.data, 0xFF);  // the pair at bits 1-0 of $1B
  EXPECT_EQ(rig.chr(0x0000), 20);
  reads(rig, 1, 0x0010);
  EXPECT_EQ(rig.ppuRead(0x2001).second.data, 0x21);  // tile 1
  reads(rig, 3, 0x0010);
  for (int i = 0; i < 3; ++i) EXPECT_EQ(rig.ppuRead(0x2002).second.data, 0x22) << i;
  EXPECT_EQ(rig.chip().matchCount, 2);
  EXPECT_EQ(rig.ppuRead(0x23C0).second.data, 0xAA);  // tile 2's pair, bits 3-2
  EXPECT_EQ(rig.chip().scanline, 1);
  EXPECT_EQ(rig.chip().fetchCount, 0);
  EXPECT_EQ(rig.chip().splitLine, 8);

  // Right, from column 24.
  (void)rig.write(0x5200, 0xD8);
  EXPECT_EQ(rig.chr(0x0000), 9);  // tile 2, normal
  reads(rig, 85, 0x0010);
  EXPECT_EQ(rig.ppuRead(0x2018).second.data, 0x38);  // tile 24: exram[32 + 24]
  std::tie(answered, pins) = rig.ppuRead(0x23C6);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0);  // $E4's pair at bits 1-0
  EXPECT_EQ(rig.chr(0x0400), 21);
  reads(rig, 33, 0x0010);
  EXPECT_EQ(rig.ppuRead(0x2021).second.data, 0x21);  // tile 33: column 33 & 31 = 1

  // The thresholds' ends, each from a fresh tile 2.
  (void)rig.write(0x5200, 0x80);  // left, 0: nothing split
  reads(rig, 3, 0x2000);
  (void)rig.ppuRead(0x23C0);
  EXPECT_EQ(rig.chr(0x0000), 9);
  (void)rig.write(0x5200, 0xC0);  // right, 0: every tile split
  EXPECT_EQ(rig.chr(0x0000), 20);
  (void)rig.write(0x5200, 0x58);  // bit 7 clear
  EXPECT_EQ(rig.chr(0x0000), 9);
}

TEST(Mmc5Picture, TheSplitLineLoadsEachFrameAndWraps) {
  // NESdev wiki, "MMC5", Vertical Split Mode, Vertical Behavior; Vertical Split Scroll.
  Rig rig = splitRig();
  (void)rig.write(0x5200, 0x88);
  (void)rig.write(0x5201, 238);
  rig.chip().exram[928] = 0xAB;  // row 29, column 0
  rig.chip().exram[0] = 0xCD;    // row 0, column 0
  detect(rig);
  EXPECT_EQ(rig.chip().splitLine, 238);
  reads(rig, 158, 0x0010);
  auto [answered, pins] = rig.ppuRead(0x2000);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0xAB);
  EXPECT_EQ(rig.chip().splitLine, 239);
  nextLine(rig);
  EXPECT_EQ(rig.ppuRead(0x2000).second.data, 0xCD);
  EXPECT_EQ(rig.chip().splitLine, 0);  // 239 followed by 0
  // A write takes effect at the next frame's first detection.
  (void)rig.write(0x5201, 240);
  EXPECT_EQ(rig.chip().splitLine, 0);
  nextLine(rig);
  (void)rig.ppuRead(0x2000);
  EXPECT_EQ(rig.chip().splitLine, 1);
  cycles(rig, 4);
  EXPECT_FALSE(rig.chip().inFrame);
  detect(rig);
  EXPECT_EQ(rig.chip().splitLine, 240);
  for (int i = 1; i <= 16; ++i) {
    nextLine(rig);
    const std::uint8_t data = rig.ppuRead(0x2000).second.data;
    EXPECT_EQ(rig.chip().splitLine, (240 + i) & 0xFF) << i;
    if (i == 1) {
      EXPECT_EQ(data, 0x1B);  // exram[30 × 32], the attribute table read as tiles
    }
  }
  EXPECT_EQ(rig.chip().splitLine, 0);
  (void)rig.write(0x5200, 0);  // the split disabled: the counter steps all the same
  nextLine(rig);
  (void)rig.ppuRead(0x2000);
  EXPECT_EQ(rig.chip().splitLine, 1);
}

TEST(Mmc5Picture, TheSplitIsOffUnderModesTwoAndThreeTheMaskAndOutsideAFrame) {
  // NESdev wiki, "MMC5", Vertical Split Mode: "RAM modes %10 or %11 disable split mode",
  // "Split mode is automatically disabled based on PPUMASK monitoring".
  Rig rig = splitRig();
  (void)rig.write(0x5200, 0xC0);  // right, 0: every tile
  detect(rig);
  EXPECT_EQ(rig.chr(0x0000), 20);
  auto [answered, pins] = rig.ppuRead(0x2003);  // count 1, tile 2: row 0, column 2
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 2);
  (void)rig.write(0x5104, 2);
  EXPECT_EQ(rig.chr(0x0000), 9);
  EXPECT_FALSE(rig.ppuRead(0x2003).first);
  (void)rig.write(0x5104, 3);
  EXPECT_EQ(rig.chr(0x0000), 9);
  EXPECT_FALSE(rig.ppuRead(0x2003).first);
  (void)rig.write(0x5104, 1);
  EXPECT_EQ(rig.chr(0x0000), 20);
  std::tie(answered, pins) = rig.ppuRead(0x2003);  // count 7, tile 4: column 4
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 4);
  (void)rig.write(0x2001, 0);  // the frame left, the bits clear
  detect(rig);
  EXPECT_EQ(rig.chr(0x0000), 9);
  EXPECT_FALSE(rig.ppuRead(0x2003).first);
  (void)rig.write(0x2001, 0x08);  // the frame reset
  EXPECT_FALSE(rig.chip().inFrame);
  EXPECT_EQ(rig.chr(0x0000), 9);
  EXPECT_FALSE(rig.ppuRead(0x2003).first);
  detect(rig);
  EXPECT_EQ(rig.chr(0x0000), 20);
}

TEST(Mmc5Picture, TheSplitAndTheExtendedAttributesShareTheRam) {
  // NESdev wiki, "MMC5", Vertical Split Mode: "the non-split region gains extended
  // attributes, and the split region does not use extended attributes"; Upper CHR Bank bits,
  // its three subsections.
  Rig rig(markedImage(mmc5Header(8, 128), 16, 1024));
  exramPattern(rig);
  (void)rig.write(0x5101, 3);
  (void)rig.write(0x5120, 9);
  (void)rig.write(0x5104, 1);
  (void)rig.write(0x5105, 0);
  (void)rig.write(0x2001, 0x18);
  (void)rig.write(0x5200, 0xD0);  // right, 16
  (void)rig.write(0x5201, 7);
  (void)rig.write(0x5202, 5);
  (void)rig.write(0x5130, 2);
  detect(rig);
  reads(rig, 2, 0x0010);
  // Tile 3, normal, with the extended attributes.
  EXPECT_FALSE(rig.ppuRead(0x2043).first);
  EXPECT_EQ(rig.chip().extendedAttribute, 0x43);
  auto [answered, pins] = rig.ppuRead(0x23D0);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0x55);        // palette 1
  EXPECT_EQ(rig.chr(0x0000), 0x0C);  // bank $83: 1 KB bank $20C
  EXPECT_EQ(rig.chr(0x0001), 2);
  reads(rig, 48, 0x0010);
  // Tile 16, split.
  std::tie(answered, pins) = rig.ppuRead(0x2050);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 16);
  std::tie(answered, pins) = rig.ppuRead(0x23C4);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0);
  EXPECT_EQ(rig.chr(0x0000), 20);  // bank 5: $5130 unread
  EXPECT_EQ(rig.chr(0x0001), 0);
}

TEST(Mmc5Picture, TheExtendedAttributesDrawEachTileFromItsOwnBankAndPalette) {
  // NESdev wiki, "MMC5", Extended attributes and its address table; Upper CHR Bank bits,
  // Extended Attribute Background Rendering; "PPU palettes". Line 8, not line 0, so that every
  // one of the three tiles is fetched inside the frame.
  for (const std::uint8_t upper : {std::uint8_t{0}, std::uint8_t{1}}) {
    SCOPED_TRACE(upper);
    Nes m(NesConfig{.rom = programImage(mmc5Header(8, 64), 16, extendedAttributeProgram(upper))});
    PictureKeeper pictures;
    m.setFrameObserver(&pictures);
    m.run(4 * kFrame);
    const Picture& picture = pictures.dots;
    ASSERT_EQ(picture.size(), std::size_t{kPictureWidth} * 240);
    for (unsigned x = 0; x < kPictureWidth; ++x) {
      std::uint8_t expected = 0;
      if (x == 5) expected = 0x16;
      if (x == 12) expected = 0x2A;
      if (x == 16 || x == 21) expected = 0x12;
      EXPECT_EQ(entryAt(picture, x, 8), expected) << x;
    }
    if (upper == 0) {
      for (unsigned y = 0; y < 32; ++y) {
        if (y == 8) continue;
        for (unsigned x = 0; x < kPictureWidth; ++x) {
          EXPECT_EQ(entryAt(picture, x, y), 0) << x << " " << y;
        }
      }
    } else {
      for (unsigned x = 0; x < kPictureWidth; ++x) {
        std::uint8_t expected = 0;
        if (x == 7) expected = 0x16;
        if (x == 15) expected = 0x2A;
        if (x == 23) expected = 0x12;
        EXPECT_EQ(entryAt(picture, x, 9), expected) << x;
      }
    }
    for (unsigned y = 0; y < 100; ++y) {
      for (unsigned x = 0; x < kPictureWidth; ++x) {
        EXPECT_EQ(dotEmphasis(picture[y * kPictureWidth + x]), 0);
      }
    }
    EXPECT_EQ(mmc5Of(m.state().board).exramMode, 1);
  }
}

TEST(Mmc5Picture, TheLeftSplitDrawsItsRegionFromTheChipsRam) {
  // NESdev wiki, "MMC5", Vertical Split Mode, Horizontal Behavior and Vertical Behavior;
  // Vertical Split Scroll; Vertical Split Bank. Line 0 is not asserted: its first three
  // tiles are fetched before the frame's first detection.
  Mmc5 chip;
  const Picture picture = fourFrames(splitImage(splitProgram(0x88, 19, 0, 0)), chip);
  expectPicture(picture, [](unsigned x, unsigned y) {
    return (x >> 3) < 8 ? splitEntry(x, y) : std::uint8_t{0};
  });
  EXPECT_EQ(entryAt(picture, 6, 2), 0x09);
  EXPECT_EQ(entryAt(picture, 22, 2), 0x0D);
  EXPECT_EQ(entryAt(picture, 62, 2), 0x0D);
  EXPECT_EQ(entryAt(picture, 70, 2), 0);
  for (const unsigned x : {3u, 4u, 5u, 7u}) EXPECT_EQ(entryAt(picture, x, 218), 0x01) << x;
  for (unsigned x = 0; x < kPictureWidth; ++x) {
    EXPECT_EQ(entryAt(picture, x, 219), 0) << x;
    EXPECT_EQ(entryAt(picture, x, 221), 0) << x;
  }
  EXPECT_EQ(entryAt(picture, 7, 230), 0x01);
  EXPECT_EQ(entryAt(picture, 23, 230), 0x05);
  EXPECT_EQ(chip.splitLine, 19);
  EXPECT_EQ(chip.exramMode, 0);
}

TEST(Mmc5Picture, TheRightSplitDrawsItsRegionFromTheChipsRam) {
  // NESdev wiki, "MMC5", Vertical Split Mode, Horizontal Behavior: "Right Split: ... Tiles T
  // and on are the split region".
  Mmc5 chip;
  const Picture picture = fourFrames(splitImage(splitProgram(0xD8, 19, 0, 0)), chip);
  expectPicture(picture, [](unsigned x, unsigned y) {
    return (x >> 3) >= 24 ? splitEntry(x, y) : std::uint8_t{0};
  });
  EXPECT_EQ(entryAt(picture, 198, 2), 0x09);
  EXPECT_EQ(entryAt(picture, 6, 2), 0);
  EXPECT_EQ(entryAt(picture, 199, 230), 0x01);
  EXPECT_EQ(entryAt(picture, 215, 230), 0x05);
}

TEST(Mmc5Picture, TheSplitAndTheExtendedAttributesDrawTogether) {
  // NESdev wiki, "MMC5", Vertical Split Mode: the non-split region gains extended
  // attributes, the split region does not; Extended attributes. Row 2's bytes name bank 2,
  // whose tile 0 is solid, column 8's with palette 1; every other row names a bank whose
  // tile 0 is zero.
  Mmc5 chip;
  const Picture picture = fourFrames(splitImage(splitProgram(0x88, 19, 1, 0)), chip);
  expectPicture(picture, [](unsigned x, unsigned y) {
    const unsigned column = x >> 3;
    if (column < 8) return splitEntry(x, y);
    if (y < 16 || y > 23) return std::uint8_t{0};
    return column == 8 ? std::uint8_t{0x05} : std::uint8_t{0x01};
  });
  EXPECT_EQ(entryAt(picture, 5, 16), 0x01);
  EXPECT_EQ(entryAt(picture, 6, 16), 0);
  EXPECT_EQ(entryAt(picture, 64, 16), 0x05);
  EXPECT_EQ(entryAt(picture, 71, 16), 0x05);
  EXPECT_EQ(entryAt(picture, 72, 16), 0x01);
  EXPECT_EQ(entryAt(picture, 255, 16), 0x01);
  EXPECT_EQ(entryAt(picture, 72, 24), 0);
}

TEST(Mmc5Picture, TheSplitKeepsItsColumnsUnderTheConsolesHorizontalScroll) {
  // NESdev wiki, "MMC5", Vertical Split Mode, Horizontal Behavior: "Coarse horizontal
  // scrolling can still be used for the non-split region". Handed the attribute byte whole,
  // the console's v would pick the pair for columns 2 and 3 at x = 22.
  Mmc5 chip;
  const Picture picture = fourFrames(splitImage(splitProgram(0x88, 19, 0, 16)), chip);
  expectPicture(picture, [](unsigned x, unsigned y) {
    return (x >> 3) < 8 ? splitEntry(x, y) : std::uint8_t{0};
  });
  EXPECT_EQ(entryAt(picture, 6, 2), 0x09);
  EXPECT_EQ(entryAt(picture, 22, 2), 0x0D);
}

TEST(Mmc5Picture, TwoMachinesAgreeAndASnapshotCarriesTheSplit) {
  // The machine is one value: two built from one config and run alike agree, and a snapshot
  // restored into a third runs on as the original does.
  const Bytes image = splitImage(splitProgram(0x88, 19, 0, 0));
  Nes a(NesConfig{.rom = image});
  Nes b(NesConfig{.rom = image});
  for (int i = 0; i < 4; ++i) {
    a.run(kFrame);
    b.run(kFrame);
    EXPECT_EQ(a.state(), b.state()) << i;
  }
  Nes c(NesConfig{.rom = image});
  c.restore(a.state());
  EXPECT_EQ(c.state(), a.state());
  const Mmc5& chip = mmc5Of(c.state().board);
  EXPECT_EQ(chip.splitLine, 19);
  EXPECT_TRUE(chip.splitEnabled);
  EXPECT_EQ(chip.splitThreshold, 8);
  EXPECT_EQ(chip.splitScroll, 19);
  EXPECT_EQ(chip.splitBank, 1);
  EXPECT_EQ(chip.extendedAttribute, 0);
  // Each of the seven fields is part of the state's value: a state that differs in it alone
  // compares unequal.
  const std::array<void (*)(Mmc5&), 7> flips{
      [](Mmc5& m) { m.extendedAttribute = static_cast<std::uint8_t>(m.extendedAttribute ^ 1u); },
      [](Mmc5& m) { m.splitEnabled = !m.splitEnabled; },
      [](Mmc5& m) { m.splitRight = !m.splitRight; },
      [](Mmc5& m) { m.splitThreshold = static_cast<std::uint8_t>(m.splitThreshold ^ 1u); },
      [](Mmc5& m) { m.splitScroll = static_cast<std::uint8_t>(m.splitScroll ^ 1u); },
      [](Mmc5& m) { m.splitBank = static_cast<std::uint8_t>(m.splitBank ^ 1u); },
      [](Mmc5& m) { m.splitLine = static_cast<std::uint8_t>(m.splitLine ^ 1u); },
  };
  for (std::size_t i = 0; i < flips.size(); ++i) {
    NesState other = a.state();
    flips[i](mmc5In(other.board));
    EXPECT_NE(other, a.state()) << i;
  }
  c.run(kFrame);
  a.run(kFrame);
  EXPECT_EQ(c.state(), a.state());
}

// ---- Mmc5Sound ----

TEST(Mmc5Sound, TheSoundRegistersLoadAndPowerOnClearsThem) {
  // NESdev wiki, "MMC5 audio", Pulse 1, Pulse 2, PCM Mode/IRQ, Raw PCM, Status.
  const Mmc5 fresh{};
  EXPECT_EQ(fresh.pulse[0], Mmc5Pulse{});
  EXPECT_EQ(fresh.pulse[1], Mmc5Pulse{});
  EXPECT_EQ(fresh.audioDivider, 0);
  EXPECT_FALSE(fresh.pcmReadMode);
  EXPECT_FALSE(fresh.pcmIrqEnabled);
  EXPECT_FALSE(fresh.pcmIrqPending);
  EXPECT_EQ(fresh.pcmLevel, 0);
  EXPECT_EQ(neasant::audioLevel(fresh), 0);
  EXPECT_FALSE(neasant::irqAsserted(fresh));

  Rig rig = detectorRig();
  const Mmc5Pulse& p0 = rig.chip().pulse[0];
  const Mmc5Pulse& p1 = rig.chip().pulse[1];
  EXPECT_TRUE(rig.write(0x5000, 0xBF));
  EXPECT_EQ(p0.duty, 2);
  EXPECT_TRUE(p0.halt);
  EXPECT_TRUE(p0.constantVolume);
  EXPECT_EQ(p0.volume, 15);
  EXPECT_TRUE(rig.write(0x5001, 0xFF));
  EXPECT_EQ(p0.duty, 2);
  EXPECT_TRUE(p0.halt);
  EXPECT_TRUE(p0.constantVolume);
  EXPECT_EQ(p0.volume, 15);
  EXPECT_EQ(p0.period, 0);
  EXPECT_EQ(p0.lengthCounter, 0);
  EXPECT_TRUE(rig.write(0x5002, 0x34));
  EXPECT_EQ(p0.period, 0x034);
  EXPECT_TRUE(rig.write(0x5003, 0x0A));
  EXPECT_EQ(p0.period, 0x234);
  EXPECT_EQ(p0.step, 0);
  EXPECT_TRUE(p0.envelopeStart);
  EXPECT_EQ(p0.lengthCounter, 0);  // disabled
  EXPECT_TRUE(rig.write(0x5015, 0x02));
  EXPECT_TRUE(p1.enabled);
  EXPECT_FALSE(p0.enabled);
  EXPECT_TRUE(rig.write(0x5007, 0x0A));
  EXPECT_EQ(p1.period, 0x200);
  EXPECT_EQ(p1.lengthCounter, 254);  // entry 1
  EXPECT_TRUE(rig.write(0x5004, 0x7F));
  EXPECT_EQ(p1.duty, 1);
  EXPECT_TRUE(p1.halt);
  EXPECT_TRUE(p1.constantVolume);
  EXPECT_EQ(p1.volume, 15);
  EXPECT_TRUE(rig.write(0x5006, 0xFF));
  EXPECT_EQ(p1.period, 0x2FF);
  EXPECT_TRUE(rig.write(0x5010, 0x81));
  EXPECT_TRUE(rig.chip().pcmIrqEnabled);
  EXPECT_TRUE(rig.chip().pcmReadMode);
  EXPECT_TRUE(rig.write(0x5010, 0x7E));  // bits 6-1 dropped
  EXPECT_FALSE(rig.chip().pcmIrqEnabled);
  EXPECT_FALSE(rig.chip().pcmReadMode);
  EXPECT_TRUE(rig.write(0x5011, 0xC3));
  EXPECT_EQ(rig.chip().pcmLevel, 0xC3);
  EXPECT_FALSE(rig.chip().pcmIrqPending);
  for (const std::uint16_t address : std::initializer_list<std::uint16_t>{
           0x5000, 0x5001, 0x5002, 0x5003, 0x5004, 0x5005, 0x5006, 0x5007, 0x5011}) {
    EXPECT_EQ(rig.read(address), (CpuAnswer{false, 0x5A})) << std::hex << address;
  }
  EXPECT_EQ(rig.read(0x5010), (CpuAnswer{true, 0}));
  EXPECT_EQ(rig.read(0x5015), (CpuAnswer{true, 2}));
}

TEST(Mmc5Sound, TheLengthCounterLoadsWhileEnabledAndCountsAtTheChipsClock) {
  // NESdev wiki, "MMC5 audio", Pulse 1, Status; "APU Length Counter", Clocking.
  Rig rig = detectorRig();
  const Mmc5Pulse& p0 = rig.chip().pulse[0];
  (void)rig.write(0x5003, 0x18);  // presentation 1: disabled
  EXPECT_EQ(p0.lengthCounter, 0);
  (void)rig.write(0x5015, 1);  // 2: no immediate effect
  EXPECT_TRUE(p0.enabled);
  EXPECT_EQ(p0.lengthCounter, 0);
  (void)rig.write(0x5003, 0x18);  // 3: entry 3
  EXPECT_EQ(p0.lengthCounter, 2);
  EXPECT_EQ(rig.chip().audioDivider, 3);
  cycles(rig, 7420);
  EXPECT_EQ(rig.chip().audioDivider, 7423);
  EXPECT_EQ(p0.lengthCounter, 2);
  cycles(rig, 1);  // 7424
  EXPECT_EQ(rig.chip().audioDivider, 0);
  EXPECT_EQ(p0.lengthCounter, 1);
  EXPECT_EQ(rig.read(0x5015), (CpuAnswer{true, 1}));
  cycles(rig, 7422);
  EXPECT_EQ(rig.chip().audioDivider, 7423);
  EXPECT_EQ(p0.lengthCounter, 1);
  cycles(rig, 1);
  EXPECT_EQ(p0.lengthCounter, 0);
  EXPECT_EQ(rig.read(0x5015), (CpuAnswer{true, 0}));

  // The halt.
  (void)rig.write(0x5000, 0x20);
  (void)rig.write(0x5003, 0x18);
  EXPECT_EQ(p0.lengthCounter, 2);
  clock(rig);
  EXPECT_EQ(p0.lengthCounter, 2);
  (void)rig.write(0x5000, 0);
  clock(rig);
  EXPECT_EQ(p0.lengthCounter, 1);

  // Disabling.
  (void)rig.write(0x5015, 0);
  EXPECT_EQ(p0.lengthCounter, 0);
  EXPECT_FALSE(p0.enabled);
  (void)rig.write(0x5003, 0x18);
  EXPECT_EQ(p0.lengthCounter, 0);
  (void)rig.write(0x5015, 1);
  (void)rig.write(0x5003, 0x18);
  EXPECT_EQ(p0.lengthCounter, 2);

  // The clock counts 1 to 0 first; the load lands after.
  rig.chip().pulse[0].lengthCounter = 1;
  rig.chip().audioDivider = 7423;
  (void)rig.write(0x5003, 0x18);
  EXPECT_EQ(rig.chip().audioDivider, 0);
  EXPECT_EQ(p0.lengthCounter, 2);
}

TEST(Mmc5Sound, TheEnvelopeRunsAtTheChipsClockAndLoopsOnTheHaltBit) {
  // NESdev wiki, "APU Envelope"; "MMC5 audio", Pulse 1: "the envelope ... the same as their
  // APU counterparts".
  Rig rig = detectorRig();
  Mmc5Pulse& p0 = rig.chip().pulse[0];
  (void)rig.write(0x5000, 0x00);
  (void)rig.write(0x5003, 0x08);
  EXPECT_TRUE(p0.envelopeStart);
  EXPECT_EQ(p0.decay, 0);
  clock(rig);  // the first clock: the start
  EXPECT_FALSE(p0.envelopeStart);
  EXPECT_EQ(p0.decay, 15);
  EXPECT_EQ(p0.envelopeDivider, 0);
  // The divider at 0 reloads with 0 and steps the level on every clock after: 16 - n after
  // the n-th, held at 0 with the halt clear.
  for (int n = 2; n <= 18; ++n) {
    clock(rig);
    EXPECT_EQ(p0.decay, n <= 16 ? 16 - n : 0) << n;
  }
  (void)rig.write(0x5000, 0x20);
  clock(rig);
  EXPECT_EQ(p0.decay, 15);  // the loop
  (void)rig.write(0x5000, 0x03);
  clock(rig);
  EXPECT_EQ(p0.decay, 14);
  EXPECT_EQ(p0.envelopeDivider, 3);
  for (int i = 0; i < 3; ++i) clock(rig);
  EXPECT_EQ(p0.decay, 14);
  EXPECT_EQ(p0.envelopeDivider, 0);
  clock(rig);
  EXPECT_EQ(p0.decay, 13);  // one step every four clocks
  EXPECT_EQ(p0.envelopeDivider, 3);

  // The volume's source.
  (void)rig.write(0x5000, 0x1A);
  sounding(p0, 10);
  EXPECT_EQ(p0.decay, 13);
  EXPECT_EQ(neasant::audioLevel(rig.chip()), -3442);  // constant 10
  p0.constantVolume = false;
  p0.decay = 7;
  EXPECT_EQ(neasant::audioLevel(rig.chip()), -2491);
}

TEST(Mmc5Sound, TheTimerStepsTheSequencerAndNoPeriodSilencesIt) {
  // NESdev wiki, "APU Pulse", Sequencer operation, Duty Cycle Sequences; "MMC5 audio", Pulse
  // 1: no silence below 8. The timer followed from power-on: period 0, a step every second
  // presentation.
  Rig rig = detectorRig();
  const Mmc5Pulse& p0 = rig.chip().pulse[0];
  const auto level = [&] { return neasant::audioLevel(rig.chip()); };
  (void)rig.write(0x5000, 0xBF);  // 1: reload 1, step 1
  (void)rig.write(0x5015, 1);     // 2: timer 0
  (void)rig.write(0x5002, 3);     // 3: reload 1, step 2, then period 3
  (void)rig.write(0x5003, 0x08);  // 4: timer 0, then step 0, length 254
  EXPECT_EQ(level(), 0);          // duty 2 is low at step 0
  cycles(rig, 1);                 // 5: reload 7, step 1
  EXPECT_EQ(level(), -4895);
  cycles(rig, 7);  // 12
  EXPECT_EQ(p0.step, 1);
  EXPECT_EQ(level(), -4895);
  cycles(rig, 1);  // 13: step 2
  EXPECT_EQ(p0.step, 2);
  cycles(rig, 23);  // 36: step 4
  EXPECT_EQ(p0.step, 4);
  EXPECT_EQ(level(), -4895);
  cycles(rig, 1);  // 37: step 5
  EXPECT_EQ(level(), 0);
  cycles(rig, 31);  // 68: step 0
  EXPECT_EQ(p0.step, 0);
  EXPECT_EQ(level(), 0);
  cycles(rig, 1);  // 69: step 1, every 8 presentations at a period the 2A03 would silence
  EXPECT_EQ(level(), -4895);

  // Period 0.
  (void)rig.write(0x5002, 0);  // 70: timer 6
  EXPECT_EQ(p0.timer, 6);
  cycles(rig, 6);  // 76: timer 0, step 1
  EXPECT_EQ(p0.timer, 0);
  EXPECT_EQ(level(), -4895);
  cycles(rig, 1);  // 77: reload 1, step 2
  cycles(rig, 2);  // 79: 3
  EXPECT_EQ(p0.step, 3);
  cycles(rig, 2);  // 81: 4
  EXPECT_EQ(level(), -4895);
  cycles(rig, 2);  // 83: 5
  EXPECT_EQ(level(), 0);
  cycles(rig, 8);  // 91: step 1
  EXPECT_EQ(level(), -4895);

  // The high bits.
  cycles(rig, 1);                 // 92
  (void)rig.write(0x5002, 0xFF);  // 93
  (void)rig.write(0x5003, 0x0F);  // 94: timer 0, then period $7FF, step 0
  EXPECT_EQ(p0.period, 0x7FF);
  cycles(rig, 1);  // 95: reload 4095, step 1
  EXPECT_EQ(p0.step, 1);
  EXPECT_EQ(p0.timer, 4095);
  cycles(rig, 4095);  // 4190: timer 0
  EXPECT_EQ(p0.step, 1);
  cycles(rig, 1);  // 4191
  EXPECT_EQ(p0.step, 2);
}

TEST(Mmc5Sound, TheStatusByteReportsTheCountersAndItsWriteSilences) {
  // NESdev wiki, "MMC5 audio", Status: "only the bottom 2 bits are used"; "APU Length
  // Counter", Clocking.
  Rig rig = detectorRig();
  const Mmc5Pulse& p0 = rig.chip().pulse[0];
  const Mmc5Pulse& p1 = rig.chip().pulse[1];
  (void)rig.write(0x5015, 3);
  (void)rig.write(0x5003, 0xF8);  // entry 31, 30
  (void)rig.write(0x5007, 0x18);  // 2
  EXPECT_EQ(p0.lengthCounter, 30);
  EXPECT_EQ(rig.read(0x5015), (CpuAnswer{true, 3}));
  (void)rig.write(0x5015, 2);
  EXPECT_EQ(p0.lengthCounter, 0);
  EXPECT_EQ(p1.lengthCounter, 2);
  EXPECT_EQ(rig.read(0x5015), (CpuAnswer{true, 2}));
  (void)rig.write(0x5015, 0xFD);  // bits 7-2 dropped
  EXPECT_TRUE(p0.enabled);
  EXPECT_EQ(p0.lengthCounter, 0);
  EXPECT_FALSE(p1.enabled);
  EXPECT_EQ(p1.lengthCounter, 0);
  EXPECT_EQ(rig.read(0x5015), (CpuAnswer{true, 0}));
  (void)rig.write(0x5003, 0x18);
  EXPECT_EQ(p0.lengthCounter, 2);
  EXPECT_EQ(rig.read(0x5015), (CpuAnswer{true, 1}));
  (void)rig.write(0x5007, 0x18);
  EXPECT_EQ(p1.lengthCounter, 0);
}

TEST(Mmc5Sound, ThePcmLevelLoadsInWriteModeAndAZeroRaisesTheInterrupt) {
  // NESdev wiki, "MMC5 audio", Raw PCM, PCM description, IRQ operation; "MMC5", Scanline IRQ
  // Status.
  Rig rig = detectorRig();
  const Mmc5& chip = rig.chip();
  (void)rig.write(0x5011, 0x80);
  EXPECT_EQ(chip.pcmLevel, 0x80);
  EXPECT_FALSE(chip.pcmIrqPending);
  EXPECT_FALSE(neasant::irqAsserted(chip));
  (void)rig.write(0x5011, 0);
  EXPECT_EQ(chip.pcmLevel, 0x80);
  EXPECT_TRUE(chip.pcmIrqPending);
  EXPECT_FALSE(neasant::irqAsserted(chip));  // the enable clear
  EXPECT_EQ(rig.read(0x5010), (CpuAnswer{true, 0}));
  EXPECT_FALSE(chip.pcmIrqPending);
  (void)rig.write(0x5010, 0x80);
  (void)rig.write(0x5011, 0);
  EXPECT_TRUE(chip.pcmIrqPending);
  EXPECT_TRUE(neasant::irqAsserted(chip));
  EXPECT_TRUE(boardIrqAsserted(rig.board));
  EXPECT_EQ(rig.read(0x5010), (CpuAnswer{true, 0x80}));
  EXPECT_FALSE(chip.pcmIrqPending);
  EXPECT_FALSE(neasant::irqAsserted(chip));
  EXPECT_EQ(rig.read(0x5010), (CpuAnswer{true, 0}));
  (void)rig.write(0x5011, 0);
  EXPECT_TRUE(chip.pcmIrqPending);
  (void)rig.write(0x5011, 1);  // a byte other than $00 clears it
  EXPECT_EQ(chip.pcmLevel, 1);
  EXPECT_FALSE(chip.pcmIrqPending);
  (void)rig.write(0x5011, 0);
  EXPECT_TRUE(chip.pcmIrqPending);
  (void)rig.write(0x5010, 0);
  EXPECT_FALSE(neasant::irqAsserted(chip));
  EXPECT_TRUE(chip.pcmIrqPending);
  (void)rig.write(0x5010, 0x80);
  EXPECT_TRUE(neasant::irqAsserted(chip));  // the flag held
  EXPECT_EQ(rig.read(0x5010), (CpuAnswer{true, 0x80}));

  // The two interrupts on one output.
  rig.chip().irqPending = true;
  rig.chip().irqEnabled = true;
  EXPECT_FALSE(chip.pcmIrqPending);
  EXPECT_TRUE(neasant::irqAsserted(chip));
}

TEST(Mmc5Sound, ReadModeTakesTheLevelFromTheBytesReadBelowC000) {
  // NESdev wiki, "MMC5 audio", PCM Mode/IRQ, Raw PCM, PCM description, IRQ operation;
  // "MMC5", PRG Bankswitching.
  Rig rig(markedImage(mmc5Header(8, 1), 16, 8));
  const Mmc5& chip = rig.chip();
  (void)rig.write(0x5010, 1);
  // $5114 at 0 maps RAM page 0, which this header has no chip for: the lines' own byte.
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(chip.pcmLevel, 0x5A);
  (void)rig.write(0x5114, 0x80);
  (void)rig.write(0x5115, 0x81);
  EXPECT_EQ(rig.read(0x8000), (CpuAnswer{true, 0}));
  EXPECT_EQ(chip.pcmLevel, 0x5A);
  EXPECT_TRUE(chip.pcmIrqPending);
  EXPECT_EQ(rig.read(0x9FF0), (CpuAnswer{true, 0xFF}));
  EXPECT_EQ(chip.pcmLevel, 0xFF);
  EXPECT_FALSE(chip.pcmIrqPending);
  EXPECT_EQ(rig.read(0xA000), (CpuAnswer{true, 1}));
  EXPECT_EQ(chip.pcmLevel, 1);
  EXPECT_EQ(rig.read(0xBFF0), (CpuAnswer{true, 0xFE}));
  EXPECT_EQ(chip.pcmLevel, 0xFE);
  (void)rig.write(0x5116, 0x82);
  EXPECT_EQ(rig.read(0xC000), (CpuAnswer{true, 2}));  // above the half
  EXPECT_EQ(chip.pcmLevel, 0xFE);
  EXPECT_FALSE(chip.pcmIrqPending);
  EXPECT_EQ(rig.read(0xE000), (CpuAnswer{true, 15}));
  EXPECT_EQ(chip.pcmLevel, 0xFE);
  EXPECT_TRUE(rig.write(0xA000, 0));  // a write hands nothing
  EXPECT_EQ(chip.pcmLevel, 0xFE);
  EXPECT_FALSE(chip.pcmIrqPending);
  EXPECT_TRUE(rig.write(0x5011, 0x33));  // ignored in read mode
  EXPECT_EQ(chip.pcmLevel, 0xFE);
  EXPECT_TRUE(rig.write(0x5011, 0));
  EXPECT_FALSE(chip.pcmIrqPending);
  (void)rig.write(0x5010, 0);
  (void)rig.read(0x9FF0);  // a read hands nothing in write mode
  EXPECT_EQ(chip.pcmLevel, 0xFE);
  (void)rig.write(0x5011, 0x33);
  EXPECT_EQ(chip.pcmLevel, 0x33);

  // The interrupt.
  (void)rig.write(0x5010, 0x81);
  (void)rig.read(0x8000);
  EXPECT_TRUE(chip.pcmIrqPending);
  EXPECT_TRUE(neasant::irqAsserted(chip));
  EXPECT_EQ(rig.read(0x5010), (CpuAnswer{true, 0x80}));  // bit 0 the revision, not the mode
  EXPECT_FALSE(chip.pcmIrqPending);
}

TEST(Mmc5Sound, TheLevelIsThePulseCurveAndThePcmStepReversed) {
  // NESdev wiki, "APU Mixer", the pulse formula and the linear approximation's DMC term;
  // "MMC5 audio", the lead.
  Mmc5 chip{};
  const auto level = [&] { return neasant::audioLevel(chip); };
  sounding(chip.pulse[0], 15);
  EXPECT_EQ(level(), -4895);
  sounding(chip.pulse[1], 15);
  EXPECT_EQ(level(), -8470);
  ApuState apu{};
  apu.pulse[0].output = 15;
  apu.pulse[1].output = 15;
  apu.triangle.output = 0;
  apu.noise.output = 0;
  apu.dmc.output = 0;
  EXPECT_EQ(apuMix(apu, 0), 8470);  // the 2A03's own
  chip.pulse[1].volume = 1;
  EXPECT_EQ(level(), -5167);
  chip.pulse[1].volume = 0;
  const std::array<std::pair<std::uint8_t, int>, 7> curve{
      {{1, -382}, {2, -754}, {4, -1474}, {6, -2160}, {8, -2815}, {12, -4042}, {14, -4616}}};
  for (const auto& [volume, expected] : curve) {
    chip.pulse[0].volume = volume;
    EXPECT_EQ(level(), expected) << int{volume};
  }
  chip.pulse[0].constantVolume = false;
  chip.pulse[0].decay = 7;
  EXPECT_EQ(level(), -2491);
  chip.pulse[0].lengthCounter = 0;
  EXPECT_EQ(level(), 0);
  chip.pulse[0].lengthCounter = 1;
  chip.pulse[0].step = 1;
  EXPECT_EQ(level(), 0);  // duty 3 is low at step 1
  chip.pulse[0].step = 0;
  chip.pulse[0].duty = 0;
  EXPECT_EQ(level(), 0);  // low at step 0
  chip.pulse[0].duty = 3;
  EXPECT_EQ(level(), -2491);

  Mmc5 pcm{};
  const std::array<std::pair<std::uint8_t, int>, 5> steps{
      {{1, -110}, {0x40, -7025}, {0x7F, -13941}, {0x80, -14050}, {0xFF, -27991}}};
  for (const auto& [value, expected] : steps) {
    pcm.pcmLevel = value;
    EXPECT_EQ(neasant::audioLevel(pcm), expected) << int{value};
  }
  pcm.pcmLevel = 0x40;
  sounding(pcm.pulse[0], 15);
  EXPECT_EQ(neasant::audioLevel(pcm), -11920);
  sounding(pcm.pulse[1], 15);
  pcm.pcmLevel = 0xDD;
  EXPECT_EQ(neasant::audioLevel(pcm), -32729);
  pcm.pcmLevel = 0xDE;
  EXPECT_EQ(neasant::audioLevel(pcm), -32768);
  pcm.pcmLevel = 0xFF;
  EXPECT_EQ(neasant::audioLevel(pcm), -32768);  // the floor
}

// ---- Mmc5SoundMachine ----

TEST(Mmc5SoundMachine, ThePcmStepEntersAFamicomsOutputAndNotAnNess) {
  // NESdev wiki, "MMC5 audio", Raw PCM; the board's term, apuMix's expansion, on a Famicom
  // alone. The mixer's level steps from 8074 to -5976 on cycle 12 and the Famicom's
  // high-pass moves its 2179 / 16 777 216 of the step. A frame holds the output 16 periods
  // before its instant, so the step, 0.32 periods into the first, rings in frames 0 to 15
  // and stands in frames 16 and 17 (apuSample in apu.h); the 672 cycles make 18 frames.
  const Bytes image = programImage(mmc5Header(8, 1), 16, kPcmProgram);
  Nes m(famicom(image));
  stepCycles(m, 12);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  EXPECT_EQ(mmc5Of(m.state().board).pcmLevel, 0);
  m.step();
  EXPECT_EQ(mmc5Of(m.state().board).pcmLevel, 0x80);
  EXPECT_EQ(boardAudioLevel(m.state().board), -14050);
  EXPECT_EQ(m.state().apu.filter.highPass, 135428627034);
  EXPECT_TRUE(m.takeFrames().empty());
  stepCycles(m, 659);
  EXPECT_EQ(m.takeFrames(), (Frames{0, -1, 2, -4, 8, -14, 22, -34, 50, -73, 105, -152, 225,
                                   -359, 695, -2755, -14395, -13651}));

  Nes nes(NesConfig{.rom = image});
  stepCycles(nes, 672);
  EXPECT_EQ(boardAudioLevel(nes.state().board), -14050);  // the board holds its level
  EXPECT_EQ(nes.takeFrames(), Frames(18, 0));
  EXPECT_EQ(nes.state().apu.filter, ApuFilter{});
}

TEST(Mmc5SoundMachine, APulseSoundsOnAFamicomAndNotOnAnNes) {
  // NESdev wiki, "APU Pulse", Sequencer operation; "MMC5 audio", the lead. The timer reloads
  // 511 on cycle 20 and reaches 0 on 531; cycle 30's write sets the step to 0; cycle 532
  // steps to 1, and every 512 cycles after it one more. A frame holds the output 16
  // periods before its instant (apuSample in apu.h), so frames 0 to 13, more than 16
  // periods ahead of the step on cycle 532, are 0, frames 14 to 28 ring ahead of it and
  // frame 30, whose instant falls in cycle 1155, holds the output at cycle 559.
  const Bytes image = programImage(mmc5Header(8, 1), 16, kPulseProgram);
  Nes m(famicom(image));
  const auto pulse = [&]() -> const Mmc5Pulse& { return mmc5Of(m.state().board).pulse[0]; };
  stepCycles(m, 532);
  EXPECT_EQ(pulse().period, 0x0FF);
  EXPECT_EQ(pulse().lengthCounter, 254);
  EXPECT_EQ(pulse().step, 0);
  EXPECT_EQ(pulse().timer, 0);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  m.step();
  EXPECT_EQ(pulse().step, 1);
  EXPECT_EQ(boardAudioLevel(m.state().board), -4895);
  stepCycles(m, 2047);  // through 2579
  const Frames frames = m.takeFrames();
  ASSERT_EQ(frames.size(), 69u);
  for (std::size_t i = 0; i < 14; ++i) EXPECT_EQ(frames[i], 0) << i;
  EXPECT_EQ(Frames(frames.begin() + 14, frames.begin() + 31),
            (Frames{0, 0, 1, -2, 3, -6, 9, -14, 21, -31, 45, -64, 96, -152, 292, -1188, -5109}));
  EXPECT_EQ(pulse().step, 4);
  EXPECT_EQ(boardAudioLevel(m.state().board), -4895);
  m.step();
  EXPECT_EQ(pulse().step, 5);
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  stepCycles(m, 2047);  // through 4627
  EXPECT_EQ(boardAudioLevel(m.state().board), 0);
  m.step();
  EXPECT_EQ(pulse().step, 1);
  EXPECT_EQ(boardAudioLevel(m.state().board), -4895);

  Nes nes(NesConfig{.rom = image});
  stepCycles(nes, 1157);
  EXPECT_EQ(boardAudioLevel(nes.state().board), -4895);
  EXPECT_EQ(nes.takeFrames(), Frames(31, 0));
  EXPECT_EQ(nes.state().apu.filter, ApuFilter{});
}

TEST(Mmc5SoundMachine, ReadModeStreamsTheRomAndItsInterruptReachesTheCpu) {
  // NESdev wiki, "MMC5 audio", PCM description, IRQ operation; "MMC5", PRG Bankswitching.
  const Bytes image =
      programImage(mmc5Header(8, 1), 16, kReadModeProgram, 0xE000, 0xE100, kReadModeHandler);
  Nes m(famicom(image));
  const auto chip = [&]() -> const Mmc5& { return mmc5Of(m.state().board); };
  stepCycles(m, 25);
  EXPECT_EQ(chip().pcmLevel, 0xFF);
  EXPECT_FALSE(chip().pcmIrqPending);
  EXPECT_EQ(boardAudioLevel(m.state().board), -27991);
  stepCycles(m, 4);
  EXPECT_EQ(chip().pcmLevel, 0xFF);  // the $00 left it
  EXPECT_TRUE(chip().pcmIrqPending);
  EXPECT_TRUE(boardIrqAsserted(m.state().board));
  EXPECT_EQ(m.state().ram[2], 0);
  // The interrupt sequence follows the JMP; the handler's read of $5010 acknowledges and its
  // store lands within these cycles.
  long acknowledged = -1;
  for (long cycle = 29; cycle < 60; ++cycle) {
    m.step();
    if (acknowledged < 0 && !chip().pcmIrqPending) acknowledged = cycle;
  }
  std::cout << "[ measured ] the handler's $5010 read on cycle " << acknowledged << "\n";
  EXPECT_EQ(m.state().ram[2], 0x80);
  EXPECT_FALSE(chip().pcmIrqPending);
  EXPECT_FALSE(boardIrqAsserted(m.state().board));
  EXPECT_EQ(chip().pcmLevel, 0xFF);
  stepCycles(m, 1000);  // the loop's own fetches at $E011 move nothing
  EXPECT_EQ(chip().pcmLevel, 0xFF);
  EXPECT_FALSE(chip().pcmIrqPending);
}

TEST(Mmc5SoundMachine, TwoMachinesAgreeAndASnapshotCarriesTheSound) {
  // The machine is one value: two built from one config and run alike agree, and a snapshot
  // restored into a third runs on as the original does.
  const Bytes image = programImage(mmc5Header(8, 1), 16, kPulseProgram);
  Nes a(famicom(image));
  Nes b(famicom(image));
  Frames joinedFrames;
  for (int i = 0; i < 3; ++i) {
    a.run(kFrame);
    const Frames frames = a.takeFrames();
    joinedFrames.insert(joinedFrames.end(), frames.begin(), frames.end());
  }
  stepCycles(b, 1000);
  b.run(3 * kFrame - 12000);
  EXPECT_EQ(b.takeFrames(), joinedFrames);
  EXPECT_EQ(b.state(), a.state());
  Nes c(famicom(image));
  c.restore(a.state());
  EXPECT_EQ(c.state(), a.state());
  const Mmc5& chip = mmc5Of(c.state().board);
  EXPECT_EQ(chip.pulse[0].period, 0x0FF);
  EXPECT_EQ(chip.pulse[0].lengthCounter, 254);  // halted
  EXPECT_TRUE(chip.pulse[0].enabled);
  EXPECT_TRUE(chip.pulse[0].halt);
  EXPECT_EQ(chip.audioDivider, 254);
  c.run(kFrame);
  a.run(kFrame);
  EXPECT_EQ(c.state(), a.state());
  EXPECT_EQ(c.takeFrames(), a.takeFrames());
}

}  // namespace
