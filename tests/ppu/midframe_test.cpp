#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/ppu/ppu.h"
#include "authored_image.h"
#include "rom_harness.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

#ifndef NEASANT_NES_TEST_ROMS
#define NEASANT_NES_TEST_ROMS ""
#endif
#ifndef NEASANT_DMC_PROGRAMS_DIR
#define NEASANT_DMC_PROGRAMS_DIR ""
#endif

// The ports written while the chip renders. On a bare chip: a $2001 write reaching the
// picture, greyscale on its second dot, the emphasis bits on its third and the rendering
// bits' choice of pixel on its fourth or fifth by the alignment and the direction; a $2006
// second write loading `v` on its third dot and, on a dot that steps `v`, leaving the
// stepped component of `v` and `t` the AND of the two; a $2007 access while rendering
// making no access of its own and stepping coarse X and Y together; a $2004 write while
// rendering landing three dots on as the byte on the OAM bus with a step of the address;
// the pre-render line's dot 0 copying the OAM address's row over the secondary pointer's;
// the pointer's value through a line and where rendering stops; rendering turned off
// copying the pointer's row over the address's row and leaving the address and the
// pointer as the chip does, alignment by alignment; and OAM's rows decaying after the
// count the machine is built with. On the machine: the decay count in the config; and the
// picture programs measured against their sources: blargg's nmi_sync demo's greyscale
// line, full_palette's and full_palette_smooth's rows of entries and tints, the scanline
// program's three areas, and Fiskbit's oam_flicker_test at its target. A case that checks
// a hardware rule names the document and section it is read from.

namespace {

using neasant::Board;
using neasant::boardFor;
using neasant::Cartridge;
using neasant::Joypad;
using neasant::JoypadPort;
using neasant::kPictureDots;
using neasant::kPictureWidth;
using neasant::makeCartridge;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesState;
using neasant::PpuDataAccessKind;
using neasant::PpuInputs;
using neasant::ppuRead;
using neasant::PpuState;
using neasant::ppuTickDot;
using neasant::ppuWrite;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::loadRom;
using neasant::nes_tests::PictureKeeper;

using Bytes = std::vector<std::uint8_t>;
using Row = std::array<std::uint8_t, 8>;

// One frame with rendering off, in master cycles: 341 x 262 dots x 4 (NESdev wiki, "PPU
// frame timing", Even/Odd Frames).
constexpr std::uint64_t kFrame = 357368;

// A value no dot takes, bits 15-9 of a dot being 0: what a picture's entries hold before
// the chip writes them.
constexpr std::uint16_t kBlank = 0xFFFF;

// The master cycle of the dot an access falls on under alignments 0, 1, 2 and 3, and the
// alignments themselves.
constexpr std::array<std::uint8_t, 4> kCycles{1, 0, 3, 2};
constexpr std::array<std::uint8_t, 4> kAlignments{0, 1, 2, 3};
constexpr std::array<std::uint8_t, 2> kTwoAlignments{0, 1};

// A bare chip over an NROM board with 8 KB of CHR RAM under horizontal mirroring, its
// warm-up closed, rendering enabled, every sprite hidden at Y = $F8, tile 0 opaque in
// every pixel (pattern 3) so the background shows palette 0's entry 3 everywhere, palette
// 0 holding $0F, $01, $02, $03, and a picture the chip writes into. Its accesses fall on
// the dot's master cycle 1, alignment 0, until a case sets `inputs.accessCycle`.
struct Chip {
  Bytes image;
  Cartridge cartridge;
  Board board;
  std::vector<std::uint8_t> chrRam;
  std::vector<std::uint16_t> picture = std::vector<std::uint16_t>(kPictureDots, kBlank);
  PpuState state;
  PpuInputs inputs;

  Chip()
      : image(authoredImage(inesHeader({.chrUnits = 0}), 16384, 0)),
        cartridge(makeCartridge(image)),
        board(boardFor(cartridge)),
        chrRam(cartridge.chrRamBytes),
        inputs{board, cartridge, chrRam, 115200u, picture} {
    state.warmingUp = false;
    state.mask = 0x1E;
    state.oam.fill(0xF8);
    for (std::size_t i = 0; i < 16; ++i) chrRam[i] = 0xFF;
    state.palette[0] = 0x0F;
    state.palette[1] = 0x01;
    state.palette[2] = 0x02;
    state.palette[3] = 0x03;
  }

  void write(std::uint8_t port, std::uint8_t value) { ppuWrite(state, port, value, inputs); }
  std::uint8_t read(std::uint8_t port) { return ppuRead(state, port, inputs); }
  void tick() { static_cast<void>(ppuTickDot(state, false, inputs)); }
  void tick(int dots) {
    for (int dot = 0; dot < dots; ++dot) tick();
  }

  // Puts the counter at `scanline`, `dot`: the next tick is the dot after it.
  void at(std::uint16_t scanline, std::uint16_t dot) {
    state.scanline = scanline;
    state.dot = dot;
  }

  // Ticks until the counter stands at `dot` of the scanline it is on.
  void tickTo(std::uint16_t dot) {
    while (state.dot != dot) tick();
  }

  // Runs the chip from the start of `scanline` to the start of `dot` of it, rendering, so
  // the fetches, the registers and the evaluation stand as a line has them there.
  void renderTo(std::uint16_t scanline, std::uint16_t dot) {
    at(scanline == 0 ? 261 : static_cast<std::uint16_t>(scanline - 1), 340);
    tick();  // dot 0 of `scanline`
    tickTo(dot);
  }

  // Sets the current address through the two writes to $2006 and the three dots to the
  // load.
  void address(std::uint16_t v) {
    write(6, static_cast<std::uint8_t>(v >> 8));
    write(6, static_cast<std::uint8_t>(v & 0xFFu));
    tick(3);
  }

  [[nodiscard]] std::uint16_t dotAt(std::size_t x, std::size_t y) const {
    return picture[y * kPictureWidth + x];
  }
  [[nodiscard]] std::uint16_t dotAt(std::size_t x) const { return dotAt(x, state.scanline); }
};

// Sprite `n`'s four bytes.
void setSprite(std::array<std::uint8_t, 256>& oam, std::size_t n, std::uint8_t y,
               std::uint8_t tile, std::uint8_t attribute, std::uint8_t x) {
  oam[4 * n] = y;
  oam[4 * n + 1] = tile;
  oam[4 * n + 2] = attribute;
  oam[4 * n + 3] = x;
}

// OAM holding the row pattern the readings used: sprite i is Y $F0, tile i, attribute i
// and X 8i, so every eight-byte row is its own, and `inRange` lists the sprites given Y
// 18, in range on line 20 for line 21.
void setRows(std::array<std::uint8_t, 256>& oam, std::initializer_list<int> inRange = {}) {
  for (std::size_t i = 0; i < 64; ++i) {
    bool ranged = false;
    for (const int sprite : inRange) ranged = ranged || static_cast<std::size_t>(sprite) == i;
    setSprite(oam, i, ranged ? 18 : 0xF0, static_cast<std::uint8_t>(i),
              static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(8 * i));
  }
}

// The eight bytes of OAM row `row`.
Row row(const PpuState& state, std::size_t row) {
  Row out{};
  for (std::size_t i = 0; i < out.size(); ++i) out[i] = state.oam[row * 8 + i];
  return out;
}

std::string romsDir() { return NEASANT_NES_TEST_ROMS; }
std::string programsDir() { return NEASANT_DMC_PROGRAMS_DIR; }

bool required(const char* variable) {
  const char* raw = std::getenv(variable);
  return raw != nullptr && std::string(raw) == "1";
}

// Loads a ROM under `dir` into `image`, or skips the case naming the option when `dir` is
// empty and the file when it is absent; either is a failure when `requireVariable` is set.
void loadOrSkip(const std::string& dir, const char* option, const char* requireVariable,
                const std::string& relative, std::optional<Bytes>& image) {
  image.reset();
  if (dir.empty()) {
    if (required(requireVariable)) {
      ADD_FAILURE() << relative << ": " << option << " is unset and " << requireVariable
                    << " is 1";
      return;
    }
    GTEST_SKIP() << relative << ": set " << option << " to run it";
  }
  const std::string path = dir + "/" + relative;
  image = loadRom(path);
  if (!image) {
    if (required(requireVariable)) {
      ADD_FAILURE() << path << " is absent and " << requireVariable << " is 1";
      return;
    }
    GTEST_SKIP() << path << " is absent";
  }
}

void loadTestRomOrSkip(const std::string& relative, std::optional<Bytes>& image) {
  loadOrSkip(romsDir(), "NEASANT_NES_TEST_ROMS", "NEASANT_REQUIRE_NES_TEST_ROMS", relative,
             image);
}

void loadProgramOrSkip(const std::string& relative, std::optional<Bytes>& image) {
  loadOrSkip(programsDir(), "NEASANT_DMC_PROGRAMS_DIR", "NEASANT_REQUIRE_DMC_PROGRAMS",
             relative, image);
}

// Runs `frames` frames with the pads `pads(frame)` names held on port 1, frame 1 first,
// keeping the last picture in `keeper`.
void runFrames(Nes& machine, PictureKeeper& keeper, int frames,
               const std::function<Joypad(int)>& pads = {}) {
  machine.setFrameObserver(&keeper);
  for (int frame = 1; frame <= frames; ++frame) {
    machine.setJoypad(JoypadPort::One, pads ? pads(frame) : Joypad{});
    machine.run(kFrame);
  }
}

// The entry at position `x` of line `y` of the kept picture.
std::uint16_t kept(const PictureKeeper& keeper, std::size_t x, std::size_t y) {
  return keeper.dots[y * kPictureWidth + x];
}

}  // namespace

// ---- The picture's readers of $2001 ----

// Greyscale reaches the picture on the second dot after the write's access, under every
// alignment (blargg's nmi_sync readme: the greyscale line begins at x = 80 and x = 81 on
// alternate frames; Fiskbit's oam_flicker_test readme: greyscale has no delay against the
// rendering bits' couple of dots; Visual 2C02: the gate one dot after the register).
TEST(PpuMidframe, GreyscaleReachesThePictureOnTheSecondDotAfterTheWrite) {
  for (const std::uint8_t cycle : kCycles) {
    Chip chip;
    chip.inputs.accessCycle = cycle;
    chip.renderTo(0, 100);
    EXPECT_EQ(chip.dotAt(96), 0x03) << "cycle " << int{cycle};
    chip.write(1, 0x1F);  // greyscale on, rendering kept
    chip.tick();
    EXPECT_EQ(chip.dotAt(97), 0x03) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(98), 0x00) << "cycle " << int{cycle};
    chip.write(1, 0x1E);  // greyscale off
    chip.tick();
    EXPECT_EQ(chip.dotAt(99), 0x00) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(100), 0x03) << "cycle " << int{cycle};
  }
}

// The emphasis bits reach the picture on the third dot after the write's access (Visual
// 2C02: the emphasis output follows its register by three dots).
TEST(PpuMidframe, TheEmphasisBitsReachThePictureOnTheThirdDot) {
  for (const std::uint8_t cycle : kCycles) {
    Chip chip;
    chip.inputs.accessCycle = cycle;
    chip.renderTo(0, 100);
    chip.write(1, 0x3E);  // red emphasis
    chip.tick();
    EXPECT_EQ(chip.dotAt(97), 0x03) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(98), 0x03) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(99), 0x43) << "cycle " << int{cycle};
    chip.write(1, 0x1E);
    chip.tick(2);
    EXPECT_EQ(chip.dotAt(101), 0x43) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(102), 0x03) << "cycle " << int{cycle};
  }
}

// Rendering turned off reaches the picture's choice of pixel on the fourth dot after the
// write's access, so the position whose number is the write's dot is the first backdrop,
// and on the fifth under alignment 1 (Visual 2C02: the rendering signal changes as the
// port select rises, inside the second dot after the access, and the pixel selected on
// that dot is gated in its second half; under alignment 1 the select rises in the dot's
// last quarter).
TEST(PpuMidframe, RenderingTurnedOffReachesThePictureOnTheFourthDotAndTheFifthUnderAlignment1) {
  for (const std::uint8_t cycle : kCycles) {
    Chip chip;
    chip.inputs.accessCycle = cycle;
    chip.renderTo(0, 100);
    chip.write(1, 0x00);
    chip.tick(3);
    EXPECT_EQ(chip.dotAt(99), 0x03) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(100), cycle == 0 ? 0x03 : 0x0F) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(101), 0x0F) << "cycle " << int{cycle};
  }
}

// Rendering turned on reaches the picture on the fifth dot after the write's access under
// alignment 0 and the sixth under alignments 1, 2 and 3, the shift registers holding what
// they held when rendering stopped (Visual 2C02: the pixel returns one dot later than the
// backdrop came, and later still unless the select rises in the dot's first quarter).
TEST(PpuMidframe,
     RenderingTurnedOnReachesThePictureOnTheFifthDotAndTheSixthUnderAlignments1To3) {
  for (const std::uint8_t cycle : kCycles) {
    Chip chip;
    chip.renderTo(0, 50);
    chip.write(1, 0x00);
    chip.tickTo(200);
    EXPECT_EQ(chip.dotAt(196), 0x0F) << "cycle " << int{cycle};
    chip.inputs.accessCycle = cycle;
    chip.write(1, 0x1E);
    chip.tick(4);
    EXPECT_EQ(chip.dotAt(200), 0x0F) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(201), cycle == 1 ? 0x03 : 0x0F) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(202), 0x03) << "cycle " << int{cycle};
  }
}

// A layer switched alone leaves or returns to the picture at the position whose number is
// the write's dot, one later under alignment 1: the selection reads the layer bits from
// the second dot after the access, the third under that alignment (Visual 2C02: $2001 bit
// 3 off at dot 100 and on at dot 150, the backdrop from position 100 and the tile from
// 150, 101 and 151 when the select falls in the dot's last quarter).
TEST(PpuMidframe, ALayerSwitchedAloneLeavesAndReturnsAtTheWritesDot) {
  for (const std::uint8_t cycle : kCycles) {
    Chip chip;
    chip.inputs.accessCycle = cycle;
    chip.renderTo(0, 100);
    chip.write(1, 0x16);  // the background hidden, the sprites kept
    chip.tick(4);
    EXPECT_EQ(chip.dotAt(99), 0x03) << "cycle " << int{cycle};
    EXPECT_EQ(chip.dotAt(100), cycle == 0 ? 0x03 : 0x0F) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(101), 0x0F) << "cycle " << int{cycle};
    chip.tickTo(150);
    chip.write(1, 0x1E);
    chip.tick(4);
    EXPECT_EQ(chip.dotAt(149), 0x0F) << "cycle " << int{cycle};
    EXPECT_EQ(chip.dotAt(150), cycle == 0 ? 0x0F : 0x03) << "cycle " << int{cycle};
    chip.tick();
    EXPECT_EQ(chip.dotAt(151), 0x03) << "cycle " << int{cycle};
  }
}

// ---- The second $2006 write ----

// The second write loads `v` from `t` on the third dot after its access (NESdev wiki, "PPU
// scrolling", $2006 second write: 1 to 1.5 dots after the write completes; Visual 2C02:
// the load in the second half of the dot after the port select rises, the first dot that
// begins after the CPU's cycle ends).
TEST(PpuMidframe, ASecondAddressWriteLoadsVOnItsThirdDot) {
  Chip chip;
  chip.state.mask = 0;
  chip.write(6, 0x21);
  chip.write(6, 0x08);
  EXPECT_EQ(chip.state.t, 0x2108);
  EXPECT_EQ(chip.state.v, 0x0000);
  EXPECT_EQ(chip.state.addressLoadLag, 3);
  chip.tick(2);
  EXPECT_EQ(chip.state.v, 0x0000);
  chip.tick();
  EXPECT_EQ(chip.state.v, 0x2108);
  EXPECT_EQ(chip.state.addressLoadLag, 0);
}

// A load landing on a dot that steps coarse X leaves the horizontal bits of both `v` and
// `t`, coarse X and bit 10, the AND of the step's result and `t`'s, and the rest of `v`
// `t`'s (NESdev wiki, "Errata", PPU-internal bus conflicts; Visual 2C02: the reading $404E
// stepped to $404F and $24A3 giving $20A3 in both).
TEST(PpuMidframe, ALoadOnACoarseXStepDotAndsTheHorizontalBitsOfVAndT) {
  Chip chip;
  chip.renderTo(0, 101);
  EXPECT_EQ(chip.state.v, 0x000C);  // twelve steps, dots 8 to 96
  chip.write(6, 0x24);
  chip.write(6, 0xA3);
  chip.tick(2);
  EXPECT_EQ(chip.state.v, 0x000C);
  chip.tick();                      // dot 104 steps coarse X to 13, then the load
  EXPECT_EQ(chip.state.v, 0x20A1);  // $24A3 with its horizontal bits $0403 & $000D
  EXPECT_EQ(chip.state.t, 0x20A1);
}

// On dot 256, which steps coarse X and Y, both components are ANDed.
TEST(PpuMidframe, ALoadOnDot256AndsBothComponents) {
  Chip chip;
  chip.renderTo(0, 253);
  EXPECT_EQ(chip.state.v, 0x001F);
  chip.write(6, 0x24);
  chip.write(6, 0xA3);
  chip.tick(3);  // dot 256: coarse X wraps to 0 toggling bit 10, fine Y steps to 1
  EXPECT_EQ(chip.state.v, 0x0400);  // $1400 & $24A3
  EXPECT_EQ(chip.state.t, 0x0400);
}

// On dot 257, which copies the horizontal bits from `t`, `v` takes the whole of `t`.
TEST(PpuMidframe, ALoadOnDot257TakesTheWholeOfT) {
  Chip chip;
  chip.renderTo(0, 254);
  chip.write(6, 0x24);
  chip.write(6, 0xA3);
  chip.tick(3);
  EXPECT_EQ(chip.state.v, 0x24A3);
  EXPECT_EQ(chip.state.t, 0x24A3);
}

// ---- $2007 while the chip renders ----

// A read while rendering makes no access of the chip's own and leaves the read buffer; on
// its strobe dot `v` steps coarse X and Y together (NESdev wiki, "PPU scrolling", $2007
// reads and writes; Visual 2C02: no address of the access's own on the lines, the buffer
// unchanged, $404E stepped by the fetch to $404F on dot 104 and by the access to $5050 on
// dot 105).
TEST(PpuMidframe, ADataReadWhileRenderingMakesNoAccessAndStepsCoarseXAndYTogether) {
  Chip chip;
  chip.renderTo(0, 100);
  chip.state.readBuffer = 0x5A;
  EXPECT_EQ(chip.read(7), 0x5A);
  chip.tick(4);
  EXPECT_EQ(chip.state.v, 0x000D);  // the fetch's own step on dot 104
  EXPECT_EQ(chip.state.readBuffer, 0x5A);
  chip.tick();  // the strobe dot
  EXPECT_EQ(chip.state.v, 0x100E);
  EXPECT_EQ(chip.state.readBuffer, 0x5A);
  EXPECT_EQ(chip.state.dataAccess[0].kind, PpuDataAccessKind::None);
  EXPECT_EQ(chip.state.addressPins & 0x3F00u, 0x2000u);  // the fetches' lines, not v's
}

// A strobe landing on a dot that steps coarse X itself steps it once (NESdev wiki, "PPU
// scrolling", $2007 reads and writes: an access coinciding with the chip's own increment
// does not double it).
TEST(PpuMidframe, ADataReadWhileRenderingOnAStepDotStepsCoarseXOnce) {
  Chip chip;
  chip.renderTo(0, 99);
  static_cast<void>(chip.read(7));
  chip.tick(5);  // the strobe on dot 104, the dot's own coarse X step
  EXPECT_EQ(chip.state.v, 0x100D);
}

// A write while rendering lands nothing on the board and steps `v` as a read does; what
// the console writes and where is open on the page (Visual 2C02: /WR low with a hybrid
// address and a byte that is not the register's).
TEST(PpuMidframe, ADataWriteWhileRenderingMakesNoAccessAndStepsBoth) {
  Chip chip;
  chip.renderTo(0, 100);
  chip.write(7, 0x55);
  chip.tick(5);
  EXPECT_EQ(chip.state.v, 0x100E);
  EXPECT_EQ(chip.chrRam[0x0C], 0xFF);
  for (std::size_t i = 0; i < chip.chrRam.size(); ++i) {
    if (chip.chrRam[i] == 0x55) FAIL() << "the byte landed at " << i;
  }
}

// ---- $2004 while the chip renders ----

// A write while rendering is taken for the chip's own dots: on the third dot after its
// access, an odd dot of the evaluation, the byte on the OAM bus is written at the OAM
// address in place of the dot's read and the address steps a sprite, as the evaluation
// would (NESdev wiki, "PPU registers", OAMDATA: a write during rendering bumps the
// address; Visual 2C02: the byte and the dot).
TEST(PpuMidframe, AnOamWriteWhileRenderingLandsOnTheThirdDotAsTheBusByteAndStepsASprite) {
  Chip chip;
  setRows(chip.state.oam);
  chip.state.oam[0x10] = 0xF1;
  chip.renderTo(20, 70);
  EXPECT_EQ(chip.state.oamAddr, 0x0C);
  chip.write(4, 0x55);
  EXPECT_EQ(chip.state.oamWriteLag, 3);
  EXPECT_EQ(chip.state.oam[0x10], 0xF1);
  chip.tick(2);  // dots 71 and 72: the read of $0C and the step to $10
  EXPECT_EQ(chip.state.oamAddr, 0x10);
  chip.tick();                            // dot 73: the write lands
  EXPECT_EQ(chip.state.oam[0x10], 0xF0);  // the bus held sprite 3's Y
  EXPECT_EQ(chip.state.oamAddr, 0x14);
  chip.tick();  // dot 74: the step on the unchanged bus
  EXPECT_EQ(chip.state.oamAddr, 0x18);
  EXPECT_EQ(chip.state.oamWriteLag, 0);
}

// Landing inside a sprite's copy, the write steps the address one byte, and the copy's
// next byte is the one on the bus (Visual 2C02: the address $22 stepped to $23).
TEST(PpuMidframe, AnOamWriteLandingInsideACopyStepsOneByte) {
  Chip chip;
  setRows(chip.state.oam);
  setSprite(chip.state.oam, 0, 18, 0x11, 0x22, 0x33);
  chip.renderTo(20, 68);
  EXPECT_EQ(chip.state.oamAddr, 2);
  EXPECT_EQ(chip.state.copyLeft, 2);
  chip.write(4, 0x55);
  chip.tick(3);  // dots 69, 70 and the landing on 71
  EXPECT_EQ(chip.state.oam[3], 0x22);
  EXPECT_EQ(chip.state.oamAddr, 4);
  chip.tick();  // dot 72: the copy's last byte, from the bus
  EXPECT_EQ(chip.state.secondaryOam[3], 0x22);
  EXPECT_EQ(chip.state.oamAddr, 5);
  EXPECT_EQ(chip.state.copyLeft, 0);
}

// Landing on an even dot of the evaluation or in the sprite fetches, where the chip
// accesses secondary OAM, the write changes nothing (Visual 2C02).
TEST(PpuMidframe, AnOamWriteLandingOnAnEvenDotOrInTheSpriteFetchesChangesNothing) {
  std::array<std::uint8_t, 256> rows{};
  setRows(rows);
  Chip chip;
  setRows(chip.state.oam);
  chip.renderTo(20, 69);
  chip.write(4, 0x55);
  chip.tick(4);  // the landing on dot 72, an even dot
  EXPECT_EQ(chip.state.oamAddr, 0x10);
  for (std::size_t i = 0; i < rows.size(); ++i) EXPECT_EQ(chip.state.oam[i], rows[i]) << i;
  Chip fetch;
  setRows(fetch.state.oam);
  fetch.renderTo(20, 268);
  fetch.write(4, 0x55);
  fetch.tick(5);
  EXPECT_EQ(fetch.state.oamAddr, 0);
  for (std::size_t i = 0; i < rows.size(); ++i) EXPECT_EQ(fetch.state.oam[i], rows[i]) << i;
}

// Landing on an odd dot of the clear, the write puts the clear's $FF at the address and
// steps it a sprite (Visual 2C02: $FF at the address, the address up by four).
TEST(PpuMidframe, AnOamWriteLandingInTheClearWritesFF) {
  Chip chip;
  setRows(chip.state.oam);
  chip.renderTo(20, 30);
  chip.write(4, 0x55);
  chip.tick(3);
  EXPECT_EQ(chip.state.oam[0], 0xFF);
  EXPECT_EQ(chip.state.oamAddr, 4);
}

// Under alignment 1 the write lands a dot later, on the fourth dot after its access.
TEST(PpuMidframe, AnOamWriteUnderAlignment1LandsADotLater) {
  Chip chip;
  setRows(chip.state.oam);
  chip.state.oam[0x10] = 0xF1;
  chip.renderTo(20, 70);
  chip.inputs.accessCycle = 0;
  chip.write(4, 0x55);
  EXPECT_EQ(chip.state.oamWriteLag, 4);
  chip.tick(4);  // the landing on dot 74, an even dot: nothing
  EXPECT_EQ(chip.state.oam[0x10], 0xF1);
  EXPECT_EQ(chip.state.oamAddr, 0x14);
}

// Outside rendering a write lands at once and steps the address by one.
TEST(PpuMidframe, AnOamWriteOutsideRenderingLandsAtOnce) {
  Chip chip;
  chip.at(241, 100);
  chip.state.oamAddr = 0x10;
  chip.write(4, 0x55);
  EXPECT_EQ(chip.state.oam[0x10], 0x55);
  EXPECT_EQ(chip.state.oamAddr, 0x11);
  EXPECT_EQ(chip.state.oamWriteLag, 0);
}

// ---- The row copy and the secondary pointer ----

// On the pre-render line's dot 0 with rendering enabled, the eight-byte row the OAM
// address is in is copied over the row the secondary pointer names (NESdev wiki,
// "Errata", OAM: the OAM1ADDR row copied to the OAM2ADDR row on pre-render dot 0 of C, E,
// G and H chips; "PPU registers", OAMADDR precautions: the eight bytes at OAMADDR & $F8
// copied to the first eight when the address is eight or more; Visual 2C02: the pointer's
// row).
TEST(PpuMidframe, ThePreRenderLinesDot0CopiesTheOamAddressesRowOverThePointersRow) {
  Chip clean;
  setRows(clean.state.oam);
  Chip chip;
  setRows(chip.state.oam);
  const Row eighth = row(chip.state, 8);
  chip.state.oamAddr = 0x43;
  chip.state.secondaryAddress = 5;
  chip.at(260, 340);
  chip.tick();
  EXPECT_EQ(chip.state.dot, 0);
  EXPECT_EQ(chip.state.scanline, 261);
  EXPECT_EQ(row(chip.state, 5), eighth);
  EXPECT_EQ(row(chip.state, 8), eighth);
  Chip pointer0;
  setRows(pointer0.state.oam);
  pointer0.state.oamAddr = 0x20;
  pointer0.at(260, 340);
  pointer0.tick();
  EXPECT_EQ(row(pointer0.state, 0), row(clean.state, 4));  // sprites 8 and 9 over 0 and 1
  Chip off;
  setRows(off.state.oam);
  off.state.mask = 0;
  off.state.oamAddr = 0x43;
  off.state.secondaryAddress = 5;
  off.at(260, 340);
  off.tick();
  EXPECT_EQ(row(off.state, 5), row(clean.state, 5));
}

// The pointer counts the clear's writes to 32, the evaluation's copies, the slots' bytes
// on dots 257-320 and stands at 0 from dot 321, and keeps its value where rendering stops
// (NESdev wiki, "PPU sprite evaluation", Details; Visual 2C02: the pointer at 15 after a
// write on dot 30 turning rendering off, and at 3 after one on dot 262).
TEST(PpuMidframe, ThePointerCountsThroughALineAndKeepsItsValueWhereRenderingStops) {
  Chip chip;
  setRows(chip.state.oam);
  chip.renderTo(20, 64);
  EXPECT_EQ(chip.state.secondaryAddress, 32);
  chip.tick();
  EXPECT_EQ(chip.state.secondaryAddress, 0);
  chip.tickTo(257);
  EXPECT_EQ(chip.state.secondaryAddress, 0);
  chip.tickTo(260);
  EXPECT_EQ(chip.state.secondaryAddress, 3);
  chip.tickTo(265);
  EXPECT_EQ(chip.state.secondaryAddress, 4);
  chip.tickTo(320);
  EXPECT_EQ(chip.state.secondaryAddress, 31);
  chip.tick();
  EXPECT_EQ(chip.state.secondaryAddress, 0);
  Chip clear;
  setRows(clear.state.oam);
  clear.renderTo(20, 30);
  clear.write(1, 0x00);
  clear.tick(4);
  EXPECT_EQ(clear.state.secondaryAddress, 15);
  Chip fetch;
  setRows(fetch.state.oam);
  fetch.renderTo(20, 262);
  fetch.write(1, 0x00);
  fetch.tick(4);
  EXPECT_EQ(fetch.state.secondaryAddress, 3);
}

// A write turning rendering off copies the pointer's row over the OAM address's row where
// the switch of the chip's address into OAM lands as a dot accessing secondary OAM ends:
// the first dot after the write's access under alignment 0, the second under alignment 1,
// and never under alignments 2 and 3 (NESdev wiki, "Errata", OAM: turning rendering off
// while OAM2 is accessed corrupts the OAM1ADDR row on some alignments; Visual 2C02: the
// twenty readings on dots 30, 100, 101, 280 and 330 of a picture line).
TEST(PpuMidframe, RenderingTurnedOffCopiesThePointersRowOverTheAddressesRow) {
  struct Reading {
    std::uint16_t dot;
    std::uint8_t cycle;
    int to;    // the row written, -1 for none
    int from;  // the row copied
  };
  constexpr std::array<Reading, 20> kReadings{{
      {30, 1, -1, 0},  {30, 0, 0, 15},  {30, 2, -1, 0},  {30, 3, -1, 0},
      {100, 1, -1, 0}, {100, 0, 9, 0},  {100, 2, -1, 0}, {100, 3, -1, 0},
      {101, 1, 9, 0},  {101, 0, -1, 0}, {101, 2, -1, 0}, {101, 3, -1, 0},
      {280, 1, 0, 12}, {280, 0, 0, 13}, {280, 2, -1, 0}, {280, 3, -1, 0},
      {330, 1, -1, 0}, {330, 0, -1, 0}, {330, 2, -1, 0}, {330, 3, -1, 0},
  }};
  Chip clean;
  setRows(clean.state.oam);
  for (const Reading& reading : kReadings) {
    Chip chip;
    setRows(chip.state.oam);
    chip.renderTo(20, reading.dot);
    chip.inputs.accessCycle = reading.cycle;
    chip.write(1, 0x00);
    chip.tick(4);
    for (std::size_t r = 0; r < 32; ++r) {
      const Row expected = reading.to == static_cast<int>(r)
                               ? row(clean.state, static_cast<std::size_t>(reading.from))
                               : row(clean.state, r);
      EXPECT_EQ(row(chip.state, r), expected)
          << "dot " << reading.dot << " cycle " << int{reading.cycle} << " row " << r;
    }
  }
}

// The same write leaves the OAM address and the pointer as the chip does: the
// evaluation's step on the second dot after the access is not taken, and a step of one is
// added under alignments 2 and 3, under alignment 1 after a write on an even dot, and in
// place of the first dot's step under alignment 0 after a write on an odd dot (Visual
// 2C02: the readings $48, $49, $49, $49 after dot 100 and $49, $4C, $4D, $4D after dot 101
// under alignments 0 to 3, 15 and 16 for the pointer after dot 30, 13 and 14 after dot
// 280).
TEST(PpuMidframe, RenderingTurnedOffLeavesTheAddressAndThePointerAsTheChipDoes) {
  struct Reading {
    std::uint16_t dot;
    std::uint8_t cycle;
    std::uint8_t address;
    std::uint8_t pointer;
  };
  constexpr std::array<Reading, 20> kReadings{{
      {30, 1, 0x00, 15},  {30, 0, 0x00, 16},  {30, 2, 0x00, 16},  {30, 3, 0x00, 16},
      {100, 1, 0x48, 0},  {100, 0, 0x49, 0},  {100, 2, 0x49, 0},  {100, 3, 0x49, 0},
      {101, 1, 0x49, 0},  {101, 0, 0x4C, 0},  {101, 2, 0x4D, 0},  {101, 3, 0x4D, 0},
      {280, 1, 0x00, 13}, {280, 0, 0x00, 14}, {280, 2, 0x00, 14}, {280, 3, 0x00, 14},
      {330, 1, 0x00, 0},  {330, 0, 0x00, 0},  {330, 2, 0x00, 0},  {330, 3, 0x00, 0},
  }};
  for (const Reading& reading : kReadings) {
    Chip chip;
    setRows(chip.state.oam);
    chip.renderTo(20, reading.dot);
    chip.inputs.accessCycle = reading.cycle;
    chip.write(1, 0x00);
    chip.tick(4);
    EXPECT_EQ(chip.state.oamAddr, reading.address)
        << "dot " << reading.dot << " cycle " << int{reading.cycle};
    EXPECT_EQ(chip.state.secondaryAddress, reading.pointer)
        << "dot " << reading.dot << " cycle " << int{reading.cycle};
  }
}

// ---- OAM's decay ----

// A row whose count runs out loses its bytes; while the chip is not rendering, the row at
// the OAM address is accessed every dot and holds (NESdev wiki, "PPU OAM", Dynamic RAM
// decay; "Errata", OAM: only the row pointed to by OAMADDR persists).
TEST(PpuMidframe, OamRowsDecayAfterTheirCountButTheRowAtTheAddressHolds) {
  Chip chip;
  setRows(chip.state.oam);
  const Row fourth = row(chip.state, 4);
  const Row seventh = row(chip.state, 7);
  chip.inputs.oamDecayDots = 100;
  chip.state.oamRowDecay.fill(100);
  chip.state.mask = 0;
  chip.state.oamAddr = 0x20;
  chip.at(241, 0);
  chip.tick(99);
  EXPECT_EQ(row(chip.state, 7), seventh);
  chip.tick();
  for (std::size_t r = 0; r < 32; ++r) {
    EXPECT_EQ(row(chip.state, r), r == 4 ? fourth : Row{}) << "row " << r;
  }
}

// While the chip renders, the evaluation reads every row once a line, so a count longer
// than a line holds every row.
TEST(PpuMidframe, TheEvaluationRefreshesEveryRowOnceALine) {
  Chip chip;
  setRows(chip.state.oam);
  const Row last = row(chip.state, 31);
  const Row first = row(chip.state, 0);
  chip.inputs.oamDecayDots = 400;
  chip.state.oamRowDecay.fill(400);
  chip.renderTo(20, 0);
  chip.tickTo(340);
  chip.tick();
  chip.tickTo(340);
  chip.tick();
  chip.tickTo(340);
  EXPECT_EQ(row(chip.state, 31), last);
  EXPECT_EQ(row(chip.state, 0), first);
}

// A read or write of $2004 accesses the row at the address and reloads its count.
TEST(PpuMidframe, AnOamAccessThroughThePortRefreshesItsRow) {
  Chip chip;
  setRows(chip.state.oam);
  chip.inputs.oamDecayDots = 10;
  chip.state.oamRowDecay.fill(5);
  chip.state.mask = 0;
  chip.at(241, 0);
  chip.state.oamAddr = 0x18;
  chip.write(4, 0x11);  // row 3
  chip.state.oamAddr = 0x28;
  static_cast<void>(chip.read(4));  // row 5
  chip.state.oamAddr = 0;
  chip.tick(5);
  EXPECT_EQ(chip.state.oam[0x18], 0x11);
  EXPECT_EQ(chip.state.oam[0x29], 0x0A);
  EXPECT_EQ(row(chip.state, 7), Row{});
  chip.tick(5);
  EXPECT_EQ(row(chip.state, 3), Row{});
  EXPECT_EQ(row(chip.state, 5), Row{});
  EXPECT_NE(row(chip.state, 0), Row{});
}

// A count of 0 holds every row for ever.
TEST(PpuMidframe, ACountOf0HoldsEveryRowForEver) {
  Chip chip;
  setRows(chip.state.oam);
  const Row last = row(chip.state, 31);
  chip.state.mask = 0;
  chip.at(241, 0);
  chip.tick(2000);
  EXPECT_EQ(row(chip.state, 31), last);
  EXPECT_EQ(chip.state.oamRowDecay[31], 0u);
}

// The machine builds its chip with the config's count, every row's count started at
// power-on, and reads it back; the default holds OAM for ever.
TEST(NesMidframe, TheMachineBuildsItsChipWithTheOamDecay) {
  const Bytes image = authoredImage(inesHeader({}), 16384, 8192);
  Nes machine(NesConfig{.rom = image, .ppuOamDecay = 100000});
  EXPECT_EQ(machine.ppuOamDecay(), 100000u);
  for (const std::uint32_t count : machine.state().ppu.oamRowDecay) EXPECT_EQ(count, 25000u);
  Nes plain(NesConfig{.rom = image});
  EXPECT_EQ(plain.ppuOamDecay(), 0u);
  for (const std::uint32_t count : plain.state().ppu.oamRowDecay) EXPECT_EQ(count, 0u);
}

// ---- The picture programs ----

// blargg's nmi_sync demo draws a line with a timed greyscale write: its readme has the
// line's left edge at x = 80 on alternate frames and x = 81 on the others, aligned with the
// reference sprites at X = 80 above and below it, and the same after every reset.
TEST(NesMidframePrograms, NmiSyncDemoNtscDrawsItsGreyscaleLineFrom80And81) {
  std::optional<Bytes> image;
  loadTestRomOrSkip("nmi_sync/demo_ntsc.nes", image);
  if (!image) return;
  for (const std::uint8_t alignment : kAlignments) {
    Nes machine(NesConfig{.rom = *image, .alignment = alignment});
    PictureKeeper keeper;
    for (int picture = 0; picture < 2; ++picture) {
      runFrames(machine, keeper, picture == 0 ? 89 : 1);
      ASSERT_EQ(keeper.dots.size(), kPictureDots);
      const std::size_t edge = keeper.odd ? 81 : 80;
      for (std::size_t x = 76; x < 104; ++x) {
        EXPECT_EQ(kept(keeper, x, 119), x < 80 ? 0x3F : 0x30)
            << "alignment " << int{alignment} << " reference line position " << x;
        // The third reference sprite, tile 1, covers positions 96-103 of line 121 too.
        const bool grey = (x >= edge && x < edge + 18) || x >= 96;
        EXPECT_EQ(kept(keeper, x, 121), grey ? 0x30 : 0x3F)
            << "alignment " << int{alignment} << " odd " << keeper.odd << " position " << x;
      }
    }
  }
}

TEST(NesMidframePrograms, NmiSyncDemoPalSkipsNamingTheRegion) {
  std::optional<Bytes> image;
  loadTestRomOrSkip("nmi_sync/demo_pal.nes", image);
  if (!image) return;
  GTEST_SKIP() << "nmi_sync/demo_pal.nes needs the PAL region";
}

namespace {

// full_palette's picture, from its source: rendering is off from the frame's line 24, and
// each triplet of lines writes fourteen palette entries through $2007 with `v` left in the
// palette so the line shows the entry `v` names; the writes land eighteen dots apart from
// dot 16, 17 and 18 of the triplet's three lines, each cell showing the entry the previous
// line wrote there, so a line shows its triplet's hue row and tint except the first, which
// shows the triplet before's; the hue row is Y's bits 4-3 and the tint Y's bits 7-5, Y
// counting by four a triplet from 0; and from line 216 the last tint over entry $0F.
std::uint16_t fullPaletteDot(std::size_t x, std::size_t y, bool smooth) {
  constexpr std::array<std::uint8_t, 8> kTints{0xE0, 0xC0, 0xA0, 0x60, 0x20, 0x40, 0x80, 0x00};
  if (y <= 24) return 0x00F;
  if (y >= 216) {
    const std::uint8_t tint = smooth ? kTints[(0xFF >> 1) & 7] : 0xE0;
    return static_cast<std::uint16_t>((tint << 1) | 0x0F);
  }
  const std::size_t k = (y - 24) / 3;
  const std::size_t r = (y - 24) % 3;
  const std::size_t shown = r > 0 ? k : k - 1;
  const auto yy = static_cast<unsigned>(smooth ? 0xC0 + shown : 4 * shown);
  const auto base = static_cast<std::uint8_t>(smooth ? (yy & 0x30u) : ((yy & 0x18u) << 1));
  const std::uint8_t tint =
      smooth ? kTints[(yy >> 1) & 7] : static_cast<std::uint8_t>(yy & 0xE0u);
  const std::size_t first = 17 + r;
  std::uint8_t entry = 0x0F;
  if (x < first) {
    entry = base;
  } else if (x < first + 18 * 13) {
    entry = static_cast<std::uint8_t>(base + 1 + (x - first) / 18);
  }
  return static_cast<std::uint16_t>((tint << 1) | entry);
}

void expectFullPalette(const std::string& relative, bool smooth) {
  std::optional<Bytes> image;
  loadTestRomOrSkip(relative, image);
  if (!image) return;
  Nes machine(NesConfig{.rom = *image});
  PictureKeeper keeper;
  runFrames(machine, keeper, 120);
  ASSERT_EQ(keeper.dots.size(), kPictureDots);
  for (std::size_t y = 0; y < 240; ++y) {
    for (std::size_t x = 0; x < kPictureWidth; ++x) {
      const std::uint16_t want = fullPaletteDot(x, y, smooth);
      if (kept(keeper, x, y) != want) {
        ADD_FAILURE() << relative << ": position " << x << " of line " << y << " is "
                      << kept(keeper, x, y) << ", expected " << want;
        return;
      }
    }
  }
}

}  // namespace

TEST(NesMidframePrograms, FullPaletteShowsEachHueRowWithItsTint) {
  expectFullPalette("full_palette/full_palette.nes", false);
}

// full_palette_smooth: Y counts by one from $C0, the hue row is Y's bits 5-4 and the tint
// its own table over Y's bits 3-1, in the order $E0, $C0, $A0, $60, $20, $40, $80, $00.
TEST(NesMidframePrograms, FullPaletteSmoothShowsEachHueRowWithItsTint) {
  expectFullPalette("full_palette/full_palette_smooth.nes", true);
}

TEST(NesMidframePrograms, FlowingPaletteSkipsForWantOfASource) {
  std::optional<Bytes> image;
  loadTestRomOrSkip("full_palette/flowing_palette.nes", image);
  if (!image) return;
  GTEST_SKIP() << "full_palette/flowing_palette.nes has no source to derive its picture from";
}

namespace {

// The scanline program: its text in nametable 0 at $2000, a tile a character code, drawn
// from the pattern table at $1000 with palette 0 as $00, $30, $30, $30; three areas of
// lines each toggle a port inside every line so that the six star tiles at columns 25 to
// 30 are not drawn, the first area $2001 bit 3 off from dot 200, 201 or 202 and on 66 dots
// later, the second $2000 bit 4 off from dot 182, 183 or 184 so the stars fetch from the
// blank table at $0000, the third `v` set through $2006 to the cleared nametable at $2400
// before the stars' fetches and the scroll restored in the blanking. Its own text says the
// stars denote errors.
std::uint16_t glyphDot(const Cartridge& cartridge, const NesState& state, std::size_t x,
                       std::size_t y) {
  const std::uint8_t tile = state.ppu.ciram[(y / 8) * 32 + x / 8];
  const std::size_t low = 0x1000 + static_cast<std::size_t>(tile) * 16 + (y % 8);
  const unsigned bit = 7 - static_cast<unsigned>(x % 8);
  const unsigned pixel = ((cartridge.chrRom[low] >> bit) & 1u) |
                         (((cartridge.chrRom[low + 8] >> bit) & 1u) << 1);
  return pixel == 0 ? 0x000 : 0x030;
}

}  // namespace

TEST(NesMidframePrograms, ScanlineHidesItsStarsAndKeepsItsText) {
  std::optional<Bytes> image;
  loadTestRomOrSkip("scanline/scanline.nes", image);
  if (!image) return;
  Nes machine(NesConfig{.rom = *image});
  PictureKeeper keeper;
  runFrames(machine, keeper, 120);
  ASSERT_EQ(keeper.dots.size(), kPictureDots);
  const Cartridge cartridge = makeCartridge(*image);
  const NesState& state = machine.state();
  struct Area {
    std::size_t first;
    std::size_t last;
    bool toggled;
  };
  constexpr std::array<Area, 4> kAreas{
      {{8, 38, false}, {48, 95, true}, {120, 167, true}, {192, 223, true}}};
  for (const Area& area : kAreas) {
    for (std::size_t y = area.first; y <= area.last; ++y) {
      // The first area hides the background from the position of its write's dot, 200,
      // 201 or 202 by the line, to the line's end; the other two draw blank tiles from
      // column 24.
      std::size_t hiddenFrom = area.toggled ? 192 : kPictureWidth;
      if (area.first == 48) hiddenFrom = 200 + (y - 48) % 3;
      for (std::size_t x = 0; x < kPictureWidth; ++x) {
        const std::uint16_t want = x >= hiddenFrom ? 0x000 : glyphDot(cartridge, state, x, y);
        if (kept(keeper, x, y) != want) {
          ADD_FAILURE() << "position " << x << " of line " << y << " is "
                        << kept(keeper, x, y) << ", expected " << want;
          return;
        }
      }
    }
  }
  for (const std::size_t y : {0u, 7u, 39u, 47u, 96u, 119u, 168u, 191u, 224u, 239u}) {
    for (std::size_t x = 0; x < kPictureWidth; ++x) {
      EXPECT_EQ(kept(keeper, x, y), 0x000) << "line " << y << " position " << x;
    }
  }
}

namespace {

// Fiskbit's oam_flicker_test: a grid of 64 sprite tiles, the shadow table at $D800 of its
// PRG ROM, written to OAM by DMA each vertical blank after $2003 = 0, and a $2001 write at
// a target the pads move, $01 by default, rendering off under greyscale from there to the
// next vertical blank. Its readme: the default target, the D-pad moving it a dot or three
// at a time, A toggling the write, Select the $2003 write, Start the DMA, B holding the
// directions.
constexpr const char* kOamFlicker = "oam_flicker_test/oam_flicker_test.nes";

std::array<std::uint8_t, 256> shadowTable(const Bytes& image) {
  std::array<std::uint8_t, 256> table{};
  for (std::size_t i = 0; i < table.size(); ++i) table[i] = image[16 + 0x1800 + i];
  return table;
}

Joypad pad(bool b, bool left, bool up, bool select, bool start) {
  Joypad held;
  held.b = b;
  held.left = left;
  held.up = up;
  held.select = select;
  held.start = start;
  return held;
}

}  // namespace

// At its default target, dot 338 or 339 of line 110 by the frame's parity, the write
// reaches the picture inside the line's blanking, so line 110 is drawn whole and every
// line from 111 is the greyscaled backdrop, entry $0F under greyscale.
TEST(NesMidframePrograms, OamFlickerDefaultTargetGreysTheRestOfTheFrame) {
  std::optional<Bytes> image;
  loadProgramOrSkip(kOamFlicker, image);
  if (!image) return;
  Nes machine(NesConfig{.rom = *image});
  PictureKeeper keeper;
  runFrames(machine, keeper, 120);
  ASSERT_EQ(keeper.dots.size(), kPictureDots);
  bool drawn = false;
  for (std::size_t x = 0; x < kPictureWidth; ++x) drawn = drawn || kept(keeper, x, 110) != 0;
  EXPECT_TRUE(drawn);
  for (std::size_t y = 111; y < 240; ++y) {
    for (std::size_t x = 0; x < kPictureWidth; ++x) {
      if (kept(keeper, x, y) != 0x000) {
        ADD_FAILURE() << "position " << x << " of line " << y << " is " << kept(keeper, x, y);
        return;
      }
    }
  }
  const std::array<std::uint8_t, 256> shadow = shadowTable(*image);
  for (std::size_t i = 0; i < shadow.size(); ++i) {
    EXPECT_EQ(machine.state().ppu.oam[i], shadow[i]) << "byte " << i;
  }
  EXPECT_EQ(machine.state().ppu.oamAddr, 0);
}

// Its second case: with Select pressed once the $2003 write stops, and the OAM address
// rendering left behind, $BC after the write on dot 158 of line 110 and $BD after one on
// dot 159 under alignment 0, is where the next DMA begins, so the table lands rotated; the
// pre-render line then copies the row the address is in, row 23, over the pointer's row,
// row 0 (its readme: the address retained from rendering, and incremented by one on some
// frames; Visual 2C02: the frozen address by alignment).
TEST(NesMidframePrograms, OamFlickerRetainsTheOamAddressAndRotatesTheNextDma) {
  std::optional<Bytes> image;
  loadProgramOrSkip(kOamFlicker, image);
  if (!image) return;
  const std::array<std::uint8_t, 256> shadow = shadowTable(*image);
  for (const std::uint8_t alignment : kTwoAlignments) {
    Nes machine(NesConfig{.rom = *image, .alignment = alignment});
    PictureKeeper keeper;
    runFrames(machine, keeper, 100, [](int frame) {
      if (frame == 30) return pad(false, false, false, true, false);
      if (frame >= 31 && frame <= 90) return pad(true, true, false, false, false);
      return Joypad{};
    });
    // The DMA at this frame's start began at the address the frame before left, that
    // frame's parity being the other one: its write on dot 158 on even frames, 159 on odd.
    const bool writeOnEvenDot = !keeper.odd;
    std::uint8_t address = 0;
    if (alignment == 0) address = writeOnEvenDot ? 0xBC : 0xBD;
    if (alignment == 1) address = writeOnEvenDot ? 0xBD : 0xC0;
    std::array<std::uint8_t, 256> expected{};
    for (std::size_t i = 0; i < shadow.size(); ++i) expected[(address + i) & 0xFFu] = shadow[i];
    const std::size_t from = address & 0xF8u;
    for (std::size_t i = 0; i < 8; ++i) expected[i] = expected[from + i];
    for (std::size_t i = 0; i < expected.size(); ++i) {
      EXPECT_EQ(machine.state().ppu.oam[i], expected[i])
          << "alignment " << int{alignment} << " byte " << i << " address " << int{address};
    }
    // Dots 257-320 of the pre-render line hold the address at 0.
    EXPECT_EQ(machine.state().ppu.oamAddr, 0) << "alignment " << int{alignment};
  }
}

// Its third case: with the target moved onto a sprite tile, dot 101 or 102 of line 35,
// greyscale reaches the picture two positions before the write's dot and the backdrop at
// the dot's own position, so two greyscaled pixels of the tile show before the grey (its
// readme: a couple of dots of greyscale sprite pixels before the solid grey).
TEST(NesMidframePrograms, OamFlickerShowsGreyscaleBeforeTheGrey) {
  std::optional<Bytes> image;
  loadProgramOrSkip(kOamFlicker, image);
  if (!image) return;
  Nes machine(NesConfig{.rom = *image});
  PictureKeeper keeper;
  runFrames(machine, keeper, 29);
  const std::vector<std::uint16_t> before = keeper.dots;
  runFrames(machine, keeper, 141, [](int frame) {
    if (frame <= 75) return pad(true, false, true, false, false);   // B and Up, 75 frames
    if (frame <= 129) return pad(true, true, false, false, false);  // B and Left, 54 frames
    return Joypad{};
  });
  // Sprite 0's tile and the dotted background around it, positions 88-111: the text's
  // digits change with the pads, and the target's way across the grid corrupts rows of OAM
  // as its first case says, moving sprites 24 and 25 at positions 120-127.
  const std::size_t s = keeper.odd ? 102 : 101;
  for (std::size_t x = 88; x < 112; ++x) {
    const std::uint16_t drawn = before[35 * kPictureWidth + x];
    std::uint16_t want = drawn;
    if (x >= s - 2) want = static_cast<std::uint16_t>(drawn & 0x30u);
    if (x >= s) want = 0x000;
    EXPECT_EQ(kept(keeper, x, 35), want) << "position " << x << " odd " << keeper.odd;
    EXPECT_EQ(kept(keeper, x, 34), before[34 * kPictureWidth + x]) << "position " << x;
    EXPECT_EQ(kept(keeper, x, 36), 0x000) << "position " << x;
  }
}

// Its first case: with the target moved into a line's first 64 dots, dot 29 or 30 of line
// 110, the secondary pointer freezes at 15 as the clear stops, and the next pre-render
// line copies the row at the OAM address, row 0 after the DMA, over row 15: sprites 30 and
// 31 take sprites 0 and 1's bytes on the frame after, DMA or no DMA (its readme: one row
// of two tiles flickering on the following frame even with OAM set up in the vertical
// blank; NESdev wiki, "Errata", OAM).
TEST(NesMidframePrograms, OamFlickerCorruptsARowAtTheNextPreRenderLine) {
  std::optional<Bytes> image;
  loadProgramOrSkip(kOamFlicker, image);
  if (!image) return;
  const std::array<std::uint8_t, 256> shadow = shadowTable(*image);
  Nes machine(NesConfig{.rom = *image});
  PictureKeeper keeper;
  runFrames(machine, keeper, 140, [](int frame) {
    if (frame >= 30 && frame <= 132) return pad(true, true, false, false, false);  // 103 frames
    return Joypad{};
  });
  for (std::size_t i = 0; i < 8; ++i) {
    EXPECT_EQ(machine.state().ppu.oam[0x78 + i], shadow[i]) << "byte " << i;
  }
  EXPECT_EQ(machine.state().ppu.oam[0x08], shadow[0x08]);
  EXPECT_NE(machine.state().ppu.oam[0x78], shadow[0x78]);
}

// Its fourth case: with Start pressed once the DMA stops, and a machine built with a decay
// count shorter than the time rendering is off each frame loses every row of OAM but the
// one at the OAM address (its readme: decay when rendering and DMA are both off; NESdev
// wiki, "PPU OAM", Dynamic RAM decay).
TEST(NesMidframePrograms, OamFlickerDecaysOamWithTheDmaOff) {
  std::optional<Bytes> image;
  loadProgramOrSkip(kOamFlicker, image);
  if (!image) return;
  const std::array<std::uint8_t, 256> shadow = shadowTable(*image);
  Nes machine(NesConfig{.rom = *image, .ppuOamDecay = 100000});
  PictureKeeper keeper;
  runFrames(machine, keeper, 60, [](int frame) {
    if (frame == 30) return pad(false, false, false, false, true);
    return Joypad{};
  });
  const std::size_t keptRow = machine.state().ppu.oamAddr >> 3;
  for (std::size_t r = 0; r < 32; ++r) {
    for (std::size_t i = 0; i < 8; ++i) {
      const std::size_t at = r * 8 + i;
      EXPECT_EQ(machine.state().ppu.oam[at], r == keptRow ? shadow[at] : 0) << "byte " << at;
    }
  }
}
