#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/palette/palette.h"
#include "authored_image.h"
#include "picture/bmp_writer.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

// The still-picture tool: the BMP writer driven with pixels set by hand, every byte of its
// two headers written out from the format's fields and the rows from the bottom up as
// blue, green, red; a cartridge run as nes_picture runs it, an authored program on a
// machine at power-on run one frame's budget at a time until the PPU has handed over the
// pictures asked for, the picture decoded through the built-in table and through a table
// of the test's own; and the two palette files shipped under palettes/, read from
// NEASANT_PALETTES_DIR. A cycle below is a CPU cycle counted from power-on, whose first
// seven are the reset sequence.

namespace {

using neasant::consoleClock;
using neasant::FrameObserver;
using neasant::kPaletteBytes;
using neasant::kPictureDots;
using neasant::kPixelBytes;
using neasant::Nes;
using neasant::NesConfig;
using neasant::Palette;
using neasant::Rgb;
using neasant::VideoFrame;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::placeProgram;
using neasant::picture::kBmpHeaderBytes;
using neasant::picture::writeBmp;

using Bytes = std::vector<std::uint8_t>;

// The 16-bit value at an offset, low byte first.
std::uint16_t readU16(const Bytes& bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | bytes[at + 1] << 8);
}

// The 32-bit value at an offset, low byte first.
std::uint32_t readU32(const Bytes& bytes, std::size_t at) {
  return static_cast<std::uint32_t>(bytes[at]) | static_cast<std::uint32_t>(bytes[at + 1]) << 8 |
         static_cast<std::uint32_t>(bytes[at + 2]) << 16 |
         static_cast<std::uint32_t>(bytes[at + 3]) << 24;
}

// Four dots of four bytes each, red, green, blue and 255: a two-by-two picture whose top
// row is (1, 2, 3) and (4, 5, 6) and whose bottom row is (7, 8, 9) and (10, 11, 12).
const Bytes kFourDots{1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255, 10, 11, 12, 255};

// JMP $8000
const Bytes kJmpLoop{0x4C, 0x00, 0x80};

// Burns 57 871 cycles in a counted loop, then writes palette entry $3F00 = $16 and puts v
// back to $0000: LDY #$2D; LDX #$00; DEX; BNE -3; DEY; BNE -8 (44 passes of 1286 cycles
// and a last of 1285, after the LDY's 2), then LDA #$3F; STA $2006; LDA #$00; STA $2006;
// LDA #$16; STA $2007; LDA #$00; STA $2006; STA $2006; JMP self. With the reset
// sequence's seven cycles the first palette write lands at cycle 57 896, master cycle
// 694 752: inside the second vertical blank, which begins at master cycle 686 092 and
// ends at 713 372, after the warm-up's 29 658 cycles and after the second picture's
// report. So the first two pictures hold entry $00, the backdrop at power-on, and the
// third and every later one hold $16 (NESdev wiki, "PPU rendering", Rendering disabled;
// "PPU palettes", Backdrop color; "PPU power up state", Best practice).
const Bytes kBackdropProgram{0xA0, 0x2D, 0xA2, 0x00, 0xCA, 0xD0, 0xFD, 0x88, 0xD0, 0xF8,
                             0xA9, 0x3F, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20,
                             0xA9, 0x16, 0x8D, 0x07, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20,
                             0x8D, 0x06, 0x20, 0x4C, 0x21, 0x80};

// The same, with $2001 = $20 written after the loop: red emphasis on every dot (NESdev
// wiki, "PPU registers", PPUMASK). The write at cycle 57 884 is inside the same vertical
// blank, and the palette write moves to cycle 57 902; the JMP's target moves by the five
// bytes added.
const Bytes kEmphasisProgram{0xA0, 0x2D, 0xA2, 0x00, 0xCA, 0xD0, 0xFD, 0x88, 0xD0, 0xF8,
                             0xA9, 0x20, 0x8D, 0x01, 0x20, 0xA9, 0x3F, 0x8D, 0x06, 0x20,
                             0xA9, 0x00, 0x8D, 0x06, 0x20, 0xA9, 0x16, 0x8D, 0x07, 0x20,
                             0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0x4C, 0x26,
                             0x80};

// A 16 KB NROM image with 8 KB of CHR ROM, `program` at $8000 and every vector there.
Bytes imageWith(const Bytes& program) {
  Bytes image = authoredImage(inesHeader({}), 16384, 8192);
  placeProgram(image, 0, program);
  return image;
}

// The last picture the machine handed over, and how many it has.
struct LastPicture final : FrameObserver {
  std::vector<std::uint16_t> dots;
  unsigned width = 0;
  unsigned height = 0;
  std::uint64_t pictures = 0;

  void frame(const VideoFrame& frame) override {
    dots.assign(frame.dots.begin(), frame.dots.end());
    width = frame.width;
    height = frame.height;
    ++pictures;
  }
};

// Runs `image` as nes_picture runs it: a machine built from the image at power-on with a
// frame observer, run one frame's master cycles at a time until `frames` pictures have
// been handed over; the last is answered.
LastPicture pictureOf(const Bytes& image, std::uint64_t frames) {
  LastPicture last;
  Nes machine{NesConfig{.rom = image}};
  machine.setFrameObserver(&last);
  const neasant::ConsoleClock clock = consoleClock(machine.region());
  while (last.pictures < frames) machine.run(clock.masterCyclesPerFrame);
  return last;
}

// The picture decoded through `palette` and written as nes_picture writes it.
Bytes bmpOf(const LastPicture& last, const Palette& palette) {
  Bytes pixels(last.dots.size() * kPixelBytes);
  palette.decode(last.dots, pixels);
  return writeBmp(pixels, last.width, last.height);
}

// Whether every dot of a 256 by 240 BMP is `colour`.
bool everyDotIs(const Bytes& bmp, Rgb colour) {
  if (bmp.size() != 184374) return false;
  for (std::size_t at = kBmpHeaderBytes; at < bmp.size(); at += 3) {
    if (bmp[at] != colour.blue || bmp[at + 1] != colour.green || bmp[at + 2] != colour.red) {
      return false;
    }
  }
  return true;
}

// A table of 192 bytes with a pattern no entry of the built-in table has.
Bytes patterned() {
  Bytes table(192);
  for (std::size_t i = 0; i < table.size(); ++i) {
    table[i] = static_cast<std::uint8_t>((7 * i + 3) % 256);
  }
  return table;
}

// The bytes of a shipped palette file, by its name under palettes/.
Bytes shipped(const std::string& name) {
  std::ifstream in(std::string(NEASANT_PALETTES_DIR) + "/" + name, std::ios::binary);
  return Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// ---- BmpWriter ----

// The file header and the information header, each field at its offset.
TEST(BmpWriter, WritesTheFileAndInformationHeaders) {
  const Bytes bmp = writeBmp(kFourDots, 2, 2);
  ASSERT_EQ(bmp.size(), 70u);
  EXPECT_EQ(bmp[0], 'B');
  EXPECT_EQ(bmp[1], 'M');
  EXPECT_EQ(readU32(bmp, 2), 70u);   // the whole file
  EXPECT_EQ(readU16(bmp, 6), 0u);    // reserved
  EXPECT_EQ(readU16(bmp, 8), 0u);    // reserved
  EXPECT_EQ(readU32(bmp, 10), 54u);  // where the rows begin
  EXPECT_EQ(readU32(bmp, 14), 40u);  // the information header's size
  EXPECT_EQ(readU32(bmp, 18), 2u);   // the width
  EXPECT_EQ(readU32(bmp, 22), 2u);   // the height, positive: rows from the bottom up
  EXPECT_EQ(readU16(bmp, 26), 1u);   // colour planes
  EXPECT_EQ(readU16(bmp, 28), 24u);  // bits a dot
  EXPECT_EQ(readU32(bmp, 30), 0u);   // no compression
  EXPECT_EQ(readU32(bmp, 34), 16u);  // the rows' bytes
  EXPECT_EQ(readU32(bmp, 38), 0u);
  EXPECT_EQ(readU32(bmp, 42), 0u);
  EXPECT_EQ(readU32(bmp, 46), 0u);
  EXPECT_EQ(readU32(bmp, 50), 0u);
}

// The bottom row first, each dot blue, green, red, two pad bytes a row.
TEST(BmpWriter, StoresRowsBottomUpAsBlueGreenRed) {
  const Bytes bmp = writeBmp(kFourDots, 2, 2);
  ASSERT_EQ(bmp.size(), 70u);
  EXPECT_EQ(Bytes(bmp.begin() + 54, bmp.end()),
            (Bytes{9, 8, 7, 12, 11, 10, 0, 0, 3, 2, 1, 6, 5, 4, 0, 0}));
}

// A row of three bytes a dot is run out to a four-byte boundary with zeros.
TEST(BmpWriter, RunsEachRowOutToFourBytes) {
  EXPECT_EQ(writeBmp(Bytes(4, 0xFF), 1, 1).size(), 58u);
  const Bytes three = writeBmp(Bytes(12, 0xFF), 3, 1);
  ASSERT_EQ(three.size(), 66u);
  EXPECT_EQ(readU32(three, 34), 12u);
  EXPECT_EQ(three[63], 0);
  EXPECT_EQ(three[64], 0);
  EXPECT_EQ(three[65], 0);
  EXPECT_EQ(writeBmp(Bytes(16, 0xFF), 4, 1).size(), 66u);
  EXPECT_EQ(writeBmp(Bytes(16, 0xFF), 1, 4).size(), 70u);
}

// The chip's picture, 256 by 240 dots: rows of 768 bytes with no padding.
TEST(BmpWriter, ThePicturesShapeIs184374Bytes) {
  const Bytes bmp = writeBmp(Bytes(kPictureDots * kPixelBytes, 0), 256, 240);
  ASSERT_EQ(bmp.size(), 184374u);
  EXPECT_EQ(readU32(bmp, 2), 184374u);
  EXPECT_EQ(readU32(bmp, 18), 256u);
  EXPECT_EQ(readU32(bmp, 22), 240u);
  EXPECT_EQ(readU32(bmp, 34), 184320u);
}

// No dots give the two headers alone.
TEST(BmpWriter, NoDotsGiveTheHeadersAlone) {
  const Bytes bmp = writeBmp({}, 0, 0);
  ASSERT_EQ(bmp.size(), 54u);
  EXPECT_EQ(readU32(bmp, 2), 54u);
  EXPECT_EQ(readU32(bmp, 18), 0u);
  EXPECT_EQ(readU32(bmp, 22), 0u);
  EXPECT_EQ(readU32(bmp, 34), 0u);
}

// A span that is not four bytes a dot is refused, naming its size and the size it takes.
TEST(BmpWriter, ABufferOfAnotherSizeIsRefused) {
  for (const std::size_t size : {std::size_t{0}, std::size_t{15}, std::size_t{17}}) {
    std::string refusal = "(accepted)";
    try {
      (void)writeBmp(Bytes(size, 0), 2, 2);
    } catch (const std::invalid_argument& error) {
      refusal = error.what();
    }
    EXPECT_EQ(refusal, "a pixel buffer of " + std::to_string(size) + " bytes; 2 by 2 dots take 16");
  }
}

// ---- NesPicture ----

// The run ends when the count of pictures handed over reaches the count asked for, and
// the last is a whole picture.
TEST(NesPicture, TheRunHandsOverExactlyTheFramesAskedFor) {
  const Bytes image = imageWith(kJmpLoop);
  for (const std::uint64_t frames : {std::uint64_t{1}, std::uint64_t{2}, std::uint64_t{10}}) {
    const LastPicture last = pictureOf(image, frames);
    EXPECT_EQ(last.pictures, frames);
    EXPECT_EQ(last.dots.size(), 61440u);
    EXPECT_EQ(last.width, 256u);
    EXPECT_EQ(last.height, 240u);
  }
}

// The frame count picks the picture: the backdrop is $00 until the program's write lands
// in the second vertical blank, $16 from the third picture on; the built-in table gives
// (97, 97, 97) for $00 and (211, 41, 0) for $16.
TEST(NesPicture, TheFrameCountChoosesThePicture) {
  const Bytes image = imageWith(kBackdropProgram);
  const Palette built{};
  EXPECT_TRUE(everyDotIs(bmpOf(pictureOf(image, 1), built), Rgb{97, 97, 97}));
  EXPECT_TRUE(everyDotIs(bmpOf(pictureOf(image, 2), built), Rgb{97, 97, 97}));
  EXPECT_TRUE(everyDotIs(bmpOf(pictureOf(image, 3), built), Rgb{211, 41, 0}));
  EXPECT_TRUE(everyDotIs(bmpOf(pictureOf(image, 4), built), Rgb{211, 41, 0}));
}

// The emphasis bits ride with the dot: $16 under red emphasis is (214, 26, 0).
TEST(NesPicture, EmphasisReachesTheFile) {
  const Bytes image = imageWith(kEmphasisProgram);
  EXPECT_TRUE(everyDotIs(bmpOf(pictureOf(image, 3), Palette{}), Rgb{214, 26, 0}));
}

// A 64-entry table of the host's own decodes the same picture: entry $16's bytes in the
// pattern are 209, 216 and 223.
TEST(NesPicture, AHostsTableDecodesThePicture) {
  const Bytes image = imageWith(kBackdropProgram);
  EXPECT_TRUE(everyDotIs(bmpOf(pictureOf(image, 3), Palette{patterned()}), Rgb{209, 216, 223}));
}

// The same image and frame count give the same file, byte for byte.
TEST(NesPicture, SameImageAndFramesProduceIdenticalBytes) {
  const Bytes image = imageWith(kBackdropProgram);
  const Bytes first = bmpOf(pictureOf(image, 3), Palette{});
  const Bytes second = bmpOf(pictureOf(image, 3), Palette{});
  EXPECT_EQ(first.size(), 184374u);
  EXPECT_EQ(first, second);
}

// ---- ShippedPalettes ----

// palettes/ntsc.pal is the built-in table written out, byte for byte.
TEST(ShippedPalettes, TheDefaultIsTheBuiltInTable) {
  const Bytes file = shipped("ntsc.pal");
  const Palette built{};
  ASSERT_EQ(file.size(), kPaletteBytes);
  EXPECT_EQ(file, Bytes(built.table().begin(), built.table().end()));
  EXPECT_EQ(Palette{file}, built);
}

// palettes/ntsc-no-setup.pal decodes the same measured levels with the black point at the
// blanking level, 0 IRE, as a television without the 7.5 IRE setup shows them (NESdev
// wiki, "PPU palettes", 2C02): $0F and $1D stay black and $20 white, every other entry is
// at least as bright in every channel, $00 is (109, 109, 109) against the default's 97,
// $10 (188, 188, 188), $2D (86, 86, 86), $3D (203, 203, 203), $16 (214, 57, 0), and $00
// under red emphasis (114, 80, 61).
TEST(ShippedPalettes, TheNoSetupTableMovesTheBlackPointToBlanking) {
  const Bytes file = shipped("ntsc-no-setup.pal");
  ASSERT_EQ(file.size(), kPaletteBytes);
  const Palette noSetup{file};
  EXPECT_EQ(noSetup.colour(0x0F), (Rgb{0, 0, 0}));
  EXPECT_EQ(noSetup.colour(0x1D), (Rgb{0, 0, 0}));
  EXPECT_EQ(noSetup.colour(0x0D), (Rgb{0, 0, 0}));
  EXPECT_EQ(noSetup.colour(0x20), (Rgb{255, 255, 255}));
  EXPECT_EQ(noSetup.colour(0x00), (Rgb{109, 109, 109}));
  EXPECT_EQ(noSetup.colour(0x10), (Rgb{188, 188, 188}));
  EXPECT_EQ(noSetup.colour(0x2D), (Rgb{86, 86, 86}));
  EXPECT_EQ(noSetup.colour(0x3D), (Rgb{203, 203, 203}));
  EXPECT_EQ(noSetup.colour(0x16), (Rgb{214, 57, 0}));
  EXPECT_EQ(noSetup.colour(0x00 | 1 << 6), (Rgb{114, 80, 61}));
  const Palette built{};
  for (std::size_t i = 0; i < kPaletteBytes; ++i) {
    EXPECT_GE(file[i], built.table()[i]) << "byte " << i;
  }
}

}  // namespace
