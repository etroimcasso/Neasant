#include "neasant/nes/video_frame.h"
#include "neasant/palette/palette.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// The palette decoder: the built-in table at the measured levels, grey down its first
// column, black in its last two under every mask, the twelve hues where the page names them
// and each emphasis mask's tint; a host's table of each length taken as given, a 64-entry
// table's other masks derived through the signal, and the refusal of another length; a
// palette as a value and its table round-tripped; a picture decoded into a caller's buffer,
// a short buffer refused. Every expected byte is the "NTSC video" page's measurement
// through the decoding the page describes; a case that checks a hardware rule names the
// page's section.

namespace {

using neasant::kEmphasisMasks;
using neasant::kPaletteBytes;
using neasant::kPaletteEntries;
using neasant::kPaletteEntryBytes;
using neasant::kPictureDots;
using neasant::kPixelBytes;
using neasant::Palette;
using neasant::PaletteConfig;
using neasant::Region;
using neasant::Rgb;

using Bytes = std::vector<std::uint8_t>;

// A dot of `entry` under `mask`: the entry in bits 5-0 and the mask in bits 8-6.
constexpr std::uint16_t dotOf(unsigned entry, unsigned mask) {
  return static_cast<std::uint16_t>(entry | (mask << 6));
}

constexpr Rgb rgb(unsigned red, unsigned green, unsigned blue) {
  return Rgb{static_cast<std::uint8_t>(red), static_cast<std::uint8_t>(green),
             static_cast<std::uint8_t>(blue)};
}

// The 64 entries under no emphasis: the terminated levels of each row, the twelve hues'
// square waves, the greys of hues 0 and D and the blanking level of E and F, decoded
// between the 7.5 and 100 IRE points ("NTSC video", Brightness Levels, Color Phases,
// Composite decoding).
constexpr std::array<std::uint8_t, kPaletteEntryBytes> kPlain{
    0x61, 0x61, 0x61, 0x00, 0x11, 0xBF, 0x16, 0x00, 0xDA, 0x4D, 0x00, 0xBF,  // $00-$03
    0x75, 0x00, 0x78, 0x84, 0x00, 0x16, 0x75, 0x00, 0x00, 0x4D, 0x1B, 0x00,  // $04-$07
    0x16, 0x3C, 0x00, 0x00, 0x53, 0x00, 0x00, 0x59, 0x00, 0x00, 0x4E, 0x16,  // $08-$0B
    0x00, 0x33, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // $0C-$0F
    0xB7, 0xB7, 0xB7, 0x06, 0x4A, 0xFF, 0x51, 0x1D, 0xFF, 0x9C, 0x00, 0xFF,  // $10-$13
    0xD3, 0x00, 0xD7, 0xE7, 0x05, 0x51, 0xD3, 0x29, 0x00, 0x9C, 0x58, 0x00,  // $14-$17
    0x51, 0x85, 0x00, 0x06, 0xA4, 0x00, 0x00, 0xAD, 0x00, 0x00, 0x9D, 0x51,  // $18-$1B
    0x00, 0x79, 0xD7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // $1C-$1F
    0xFF, 0xFF, 0xFF, 0x64, 0xAB, 0xFF, 0xB2, 0x7C, 0xFF, 0xFF, 0x5C, 0xFF,  // $20-$23
    0xFF, 0x52, 0xFF, 0xFF, 0x63, 0xB2, 0xFF, 0x88, 0x27, 0xFF, 0xB9, 0x00,  // $24-$27
    0xB2, 0xE7, 0x00, 0x64, 0xFF, 0x00, 0x2B, 0xFF, 0x27, 0x16, 0xFF, 0xB2,  // $28-$2B
    0x2B, 0xDB, 0xFF, 0x48, 0x48, 0x48, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // $2C-$2F
    0xFF, 0xFF, 0xFF, 0xD2, 0xEE, 0xFF, 0xF1, 0xDB, 0xFF, 0xFF, 0xCE, 0xFF,  // $30-$33
    0xFF, 0xCB, 0xFF, 0xFF, 0xD1, 0xF1, 0xFF, 0xE0, 0xB9, 0xFF, 0xF4, 0x91,  // $34-$37
    0xF1, 0xFF, 0x82, 0xD2, 0xFF, 0x91, 0xBB, 0xFF, 0xB9, 0xB3, 0xFF, 0xF1,  // $38-$3B
    0xBB, 0xFF, 0xFF, 0xC7, 0xC7, 0xC7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // $3C-$3F
};

// A table of 192 or 1536 bytes with a pattern no entry of the built-in table has.
Bytes patterned(std::size_t length) {
  Bytes table(length);
  for (std::size_t i = 0; i < length; ++i) table[i] = static_cast<std::uint8_t>((7 * i + 3) % 256);
  return table;
}

// The colour a table holds for `entry` under `mask`.
Rgb entryOf(const Bytes& table, unsigned entry, unsigned mask) {
  const std::size_t at = (std::size_t{mask} * kPaletteEntries + entry) * 3;
  return Rgb{table[at], table[at + 1], table[at + 2]};
}

// The largest difference between two colours' channels.
int channelDifference(Rgb a, Rgb b) {
  return std::max({std::abs(a.red - b.red), std::abs(a.green - b.green),
                   std::abs(a.blue - b.blue)});
}

// The default config builds the NTSC table, 1536 bytes, whose first 64 entries are the
// plain colours.
TEST(PaletteDecoder, TheDefaultIsTheBuiltInNtscTable) {
  const Palette built{};
  EXPECT_EQ(built, Palette(PaletteConfig{}));
  EXPECT_EQ(built, Palette(PaletteConfig{.region = Region::Ntsc}));
  ASSERT_EQ(built.table().size(), 1536u);
  for (std::size_t i = 0; i < kPaletteEntryBytes; ++i) {
    EXPECT_EQ(built.table()[i], kPlain[i]) << "byte " << i;
  }
}

// The built-in table is the NTSC chip's; a config naming Pal or Dendy is refused, naming
// what is built.
TEST(PaletteDecoder, PalAndDendyAreRefused) {
  for (const Region region : {Region::Pal, Region::Dendy}) {
    std::string refusal = "(accepted)";
    try {
      (void)Palette(PaletteConfig{.region = region});
    } catch (const std::invalid_argument& error) {
      refusal = error.what();
    }
    EXPECT_EQ(refusal, "PAL and Dendy are not built; NTSC is");
  }
}

// The greys: $0F and $1D at the blanking level, 0 IRE, below the 7.5 IRE black point; $0D
// below blanking; $00 at 43 IRE, $10 at 74, $2D at 34, $3D at 80, and $20 and $30 at 110,
// past the 100 IRE white point ("NTSC video", Brightness Levels, Terminated measurement).
TEST(PaletteDecoder, TheGreysAtTheMeasuredLevels) {
  const Palette built{};
  EXPECT_EQ(built.colour(0x0F), rgb(0, 0, 0));
  EXPECT_EQ(built.colour(0x1D), rgb(0, 0, 0));
  EXPECT_EQ(built.colour(0x0D), rgb(0, 0, 0));
  EXPECT_EQ(built.colour(0x00), rgb(97, 97, 97));
  EXPECT_EQ(built.colour(0x10), rgb(183, 183, 183));
  EXPECT_EQ(built.colour(0x2D), rgb(72, 72, 72));
  EXPECT_EQ(built.colour(0x3D), rgb(199, 199, 199));
  EXPECT_EQ(built.colour(0x20), rgb(255, 255, 255));
  EXPECT_EQ(built.colour(0x30), rgb(255, 255, 255));
}

// Hue 0 is high on every half-clock and hue D low on every one: no chroma, so every row's
// $x0 and $xD are grey ("NTSC video", Color Phases).
TEST(PaletteDecoder, TheFirstColumnAndHueDAreGrey) {
  const Palette built{};
  for (unsigned row = 0; row < 4; ++row) {
    for (const std::uint16_t dot :
         {dotOf(row << 4, 0), dotOf(row << 4, 7), dotOf((row << 4) | 0x0D, 0)}) {
      const Rgb colour = built.colour(dot);
      EXPECT_EQ(colour.red, colour.green) << "dot " << dot;
      EXPECT_EQ(colour.green, colour.blue) << "dot " << dot;
    }
  }
}

// $xE and $xF hold the blanking level, the same as $1D, and emphasis does not reach them
// ("NTSC video", Brightness Levels; Color Tint Bits).
TEST(PaletteDecoder, ColumnsEAndFAreBlackUnderEveryMask) {
  const Palette built{};
  for (unsigned mask = 0; mask < kEmphasisMasks; ++mask) {
    for (unsigned row = 0; row < 4; ++row) {
      EXPECT_EQ(built.colour(dotOf((row << 4) | 0x0E, mask)), rgb(0, 0, 0));
      EXPECT_EQ(built.colour(dotOf((row << 4) | 0x0F, mask)), rgb(0, 0, 0));
    }
  }
}

// Row 1's twelve hues: each a square wave between 312 and 840 mV, high on the six
// half-clocks of its own wave, so the twelve share Y and differ in phase by 30 degrees,
// colourburst's phase (hue 8) decoding as -U, yellow ("NTSC video", Color Phases; "PPU
// palettes", Color names).
TEST(PaletteDecoder, TheTwelveHuesOfRowOne) {
  const Palette built{};
  const std::array<Rgb, 12> expected{
      rgb(6, 74, 255),  rgb(81, 29, 255), rgb(156, 0, 255), rgb(211, 0, 215),
      rgb(231, 5, 81),  rgb(211, 41, 0),  rgb(156, 88, 0),  rgb(81, 133, 0),
      rgb(6, 164, 0),   rgb(0, 173, 0),   rgb(0, 157, 81),  rgb(0, 121, 215),
  };
  for (unsigned hue = 1; hue <= 12; ++hue) {
    EXPECT_EQ(built.colour(static_cast<std::uint16_t>(0x10 | hue)), expected[hue - 1])
        << "hue " << hue;
  }
}

// Each emphasis bit attenuates the level on the half-clocks of its hue's wave, red on hue
// C's, green on 4's and blue on 8's, to the measured attenuated levels; the attenuated
// half of a grey's signal is a wave at the complementary hue, so a bit tints a grey toward
// its own colour and all three together darken it ("NTSC video", Color Tint Bits).
TEST(PaletteDecoder, EachEmphasisMaskTintsAndDarkens) {
  const Palette built{};
  const std::array<Rgb, 8> grey{
      rgb(97, 97, 97), rgb(103, 65, 45), rgb(46, 94, 45), rgb(59, 65, 30),
      rgb(74, 63, 133), rgb(74, 49, 74), rgb(45, 64, 74), rgb(52, 52, 52),
  };
  const std::array<Rgb, 8> white{
      rgb(255, 255, 255), rgb(255, 229, 193), rgb(194, 255, 193), rgb(218, 228, 166),
      rgb(244, 224, 255), rgb(243, 200, 244), rgb(193, 226, 244), rgb(205, 205, 205),
  };
  const std::array<Rgb, 8> red{
      rgb(211, 41, 0), rgb(214, 26, 0), rgb(146, 40, 0), rgb(152, 25, 0),
      rgb(173, 10, 0), rgb(172, 3, 0),  rgb(139, 13, 0), rgb(142, 7, 0),
  };
  for (unsigned mask = 0; mask < kEmphasisMasks; ++mask) {
    EXPECT_EQ(built.colour(dotOf(0x00, mask)), grey[mask]) << "mask " << mask;
    EXPECT_EQ(built.colour(dotOf(0x20, mask)), white[mask]) << "mask " << mask;
    EXPECT_EQ(built.colour(dotOf(0x16, mask)), red[mask]) << "mask " << mask;
  }
}

// Bits 15-9 of a dot are 0 by the picture's contract; a dot with them set reads as its
// entry and emphasis.
TEST(PaletteDecoder, ADotsUpperBitsAreNotRead) {
  const Palette built{};
  EXPECT_EQ(built.colour(static_cast<std::uint16_t>(0xFE00 | dotOf(0x16, 2))),
            built.colour(dotOf(0x16, 2)));
}

// A 1536-byte table is taken as given: every entry under every mask is its own bytes.
TEST(PaletteDecoder, ATableOf512EntriesIsTakenWhole) {
  const Bytes table = patterned(kPaletteBytes);
  const Palette palette{table};
  ASSERT_EQ(palette.table().size(), table.size());
  EXPECT_TRUE(std::equal(table.begin(), table.end(), palette.table().begin()));
  EXPECT_EQ(palette.colour(dotOf(0x00, 0)), entryOf(table, 0x00, 0));
  EXPECT_EQ(palette.colour(dotOf(0x3F, 0)), entryOf(table, 0x3F, 0));
  EXPECT_EQ(palette.colour(dotOf(0x16, 5)), entryOf(table, 0x16, 5));
  EXPECT_EQ(palette.colour(dotOf(0x3F, 7)), entryOf(table, 0x3F, 7));
}

// A 192-byte table gives the 64 colours under no emphasis as they are.
TEST(PaletteDecoder, ATableOf64EntriesGivesTheColoursUnderNoEmphasis) {
  const Bytes table = patterned(kPaletteEntryBytes);
  const Palette palette{table};
  EXPECT_TRUE(std::equal(table.begin(), table.end(), palette.table().begin()));
  for (unsigned entry = 0; entry < kPaletteEntries; ++entry) {
    EXPECT_EQ(palette.colour(dotOf(entry, 0)), entryOf(table, entry, 0)) << "entry " << entry;
  }
}

// A 64-entry table's seven other masks: each colour back to a sinusoid at its hue and
// saturation about its luminance, attenuated to 0.816328 of the ground-referenced voltage
// on the half-clocks where the mask's waves are high, decoded again ("NTSC video", Color
// Tint Bits; Composite decoding). White tints toward the bit's colour and darkens under all
// three; a grey likewise; a red loses little under red emphasis, whose wave is high where
// red's signal is low; black stays black, a half of nothing attenuated falling below the
// black point; a colour in column E is left as given.
TEST(PaletteDecoder, ATableOf64EntriesDerivesTheOtherMasksThroughTheSignal) {
  Bytes table(kPaletteEntryBytes, 0);
  const auto place = [&table](unsigned entry, Rgb colour) {
    table[entry * 3] = colour.red;
    table[entry * 3 + 1] = colour.green;
    table[entry * 3 + 2] = colour.blue;
  };
  place(0x20, rgb(255, 255, 255));
  place(0x00, rgb(128, 128, 128));
  place(0x16, rgb(255, 0, 0));
  place(0x12, rgb(0, 0, 255));
  place(0x2E, rgb(255, 255, 255));
  const Palette palette{table};
  const std::array<Rgb, 8> white{
      rgb(255, 255, 255), rgb(255, 204, 171), rgb(172, 251, 171), rgb(194, 204, 147),
      rgb(219, 200, 255), rgb(217, 178, 218), rgb(171, 202, 218), rgb(182, 182, 182),
  };
  const std::array<Rgb, 8> grey{
      rgb(128, 128, 128), rgb(135, 94, 71), rgb(72, 126, 71), rgb(87, 93, 54),
      rgb(103, 91, 168),  rgb(103, 76, 103), rgb(71, 92, 103), rgb(79, 79, 79),
  };
  const std::array<Rgb, 8> red{
      rgb(255, 0, 0), rgb(253, 0, 0), rgb(186, 0, 0), rgb(191, 0, 0),
      rgb(216, 0, 37), rgb(212, 0, 3), rgb(180, 0, 0), rgb(182, 0, 0),
  };
  const std::array<Rgb, 8> blue{
      rgb(0, 0, 255), rgb(2, 0, 194), rgb(0, 0, 196), rgb(0, 0, 177),
      rgb(0, 0, 255), rgb(0, 0, 201), rgb(0, 0, 205), rgb(0, 0, 182),
  };
  for (unsigned mask = 0; mask < kEmphasisMasks; ++mask) {
    EXPECT_EQ(palette.colour(dotOf(0x20, mask)), white[mask]) << "mask " << mask;
    EXPECT_EQ(palette.colour(dotOf(0x00, mask)), grey[mask]) << "mask " << mask;
    EXPECT_EQ(palette.colour(dotOf(0x16, mask)), red[mask]) << "mask " << mask;
    EXPECT_EQ(palette.colour(dotOf(0x12, mask)), blue[mask]) << "mask " << mask;
    EXPECT_EQ(palette.colour(dotOf(0x0F, mask)), rgb(0, 0, 0)) << "mask " << mask;
    EXPECT_EQ(palette.colour(dotOf(0x2E, mask)), rgb(255, 255, 255)) << "mask " << mask;
  }
}

// The built-in table's own 64 plain colours, given as a 64-entry table, derive masks that
// stand beside its measured ones: the same under no emphasis; within 6 of a channel where
// the plain colour has no channel at 0 or 255; and as far as 96 apart, at $21 under red
// and green, where the plain colour's blue was clipped at 255 and the signal behind it is
// lost ("NTSC video", Color Tint Bits; Normalizing signals).
TEST(PaletteDecoder, TheBuiltInPlainColoursDeriveMasksBesideTheMeasuredOnes) {
  const Palette built{};
  const Palette derived{built.table().first(kPaletteEntryBytes)};
  int largestUnclipped = 0;
  int largest = 0;
  for (unsigned entry = 0; entry < kPaletteEntries; ++entry) {
    EXPECT_EQ(derived.colour(dotOf(entry, 0)), built.colour(dotOf(entry, 0))) << "entry " << entry;
    const Rgb plain = built.colour(dotOf(entry, 0));
    const bool clipped = plain.red == 0 || plain.red == 255 || plain.green == 0 ||
                         plain.green == 255 || plain.blue == 0 || plain.blue == 255;
    for (unsigned mask = 1; mask < kEmphasisMasks; ++mask) {
      const int difference =
          channelDifference(derived.colour(dotOf(entry, mask)), built.colour(dotOf(entry, mask)));
      largest = std::max(largest, difference);
      if (!clipped) largestUnclipped = std::max(largestUnclipped, difference);
    }
  }
  EXPECT_EQ(largestUnclipped, 6);
  EXPECT_EQ(largest, 96);
  EXPECT_EQ(derived.colour(dotOf(0x21, 3)), rgb(63, 128, 159));
  EXPECT_EQ(built.colour(dotOf(0x21, 3)), rgb(61, 124, 255));
}

// A table of any length but 192 or 1536 bytes is refused, naming its length and the two
// it takes.
TEST(PaletteDecoder, AnotherLengthIsRefused) {
  for (const std::size_t length : {std::size_t{0}, std::size_t{191}, std::size_t{193},
                                   std::size_t{1535}, std::size_t{1537}}) {
    const Bytes table(length, 0);
    std::string refusal = "(accepted)";
    try {
      (void)Palette(table);
    } catch (const std::invalid_argument& error) {
      refusal = error.what();
    }
    EXPECT_EQ(refusal, "a palette table of " + std::to_string(length) +
                           " bytes; a table is 192 bytes, 64 entries, or 1536 bytes, 512");
  }
}

// A palette is a value: a copy equals it, and its table builds an equal palette again,
// a 64-entry table's derived masks included.
TEST(PaletteDecoder, APaletteIsAValueAndItsTableRoundTrips) {
  const Palette built{};
  const Palette copy = built;
  EXPECT_EQ(copy, built);
  EXPECT_EQ(Palette{built.table()}, built);

  const Palette whole{patterned(kPaletteBytes)};
  EXPECT_NE(whole, built);
  EXPECT_EQ(Palette{whole.table()}, whole);

  const Palette plain{patterned(kPaletteEntryBytes)};
  EXPECT_NE(plain, built);
  EXPECT_EQ(Palette{plain.table()}, plain);
}

// A dot decodes to four bytes: its colour's red, green and blue, then 255.
TEST(PaletteDecoder, ADotDecodesToFourBytes) {
  const Palette built{};
  const std::array<std::uint16_t, 3> dots{0x16, dotOf(0x20, 4), 0x0F};
  Bytes pixels(12, 0);
  built.decode(dots, pixels);
  EXPECT_EQ(pixels, (Bytes{211, 41, 0, 255, 244, 224, 255, 255, 0, 0, 0, 255}));
}

// A whole picture decodes into a caller's buffer as far as its dots reach; a longer buffer
// keeps its bytes past them, and a buffer of exactly four bytes a dot is filled.
TEST(PaletteDecoder, APictureDecodesIntoTheCallersBuffer) {
  const Palette built{};
  std::vector<std::uint16_t> dots(kPictureDots);
  for (std::size_t i = 0; i < kPictureDots; ++i) {
    dots[i] = dotOf(static_cast<unsigned>(i & 63), static_cast<unsigned>((i >> 6) & 7));
  }
  Bytes pixels(kPictureDots * kPixelBytes + 8, 0xEE);
  built.decode(dots, pixels);
  for (std::size_t i = 0; i < kPictureDots; ++i) {
    const Rgb colour = built.colour(dots[i]);
    const std::size_t at = i * kPixelBytes;
    ASSERT_EQ(pixels[at], colour.red) << "dot " << i;
    ASSERT_EQ(pixels[at + 1], colour.green) << "dot " << i;
    ASSERT_EQ(pixels[at + 2], colour.blue) << "dot " << i;
    ASSERT_EQ(pixels[at + 3], 255) << "dot " << i;
  }
  for (std::size_t at = kPictureDots * kPixelBytes; at < pixels.size(); ++at) {
    EXPECT_EQ(pixels[at], 0xEE) << "byte " << at;
  }

  Bytes exact(kPictureDots * kPixelBytes, 0xEE);
  ASSERT_EQ(exact.size(), 245760u);
  built.decode(dots, exact);
  EXPECT_EQ(exact.back(), 255);
}

// A buffer shorter than four bytes a dot is refused, naming both sizes, and nothing in it
// is written.
TEST(PaletteDecoder, AShortBufferIsRefusedAndNothingWritten) {
  const Palette built{};
  const std::array<std::uint16_t, 3> dots{0x16, 0x20, 0x0F};
  Bytes pixels(11, 0xEE);
  std::string refusal = "(accepted)";
  try {
    built.decode(dots, pixels);
  } catch (const std::invalid_argument& error) {
    refusal = error.what();
  }
  EXPECT_EQ(refusal, "a pixel buffer of 11 bytes; 3 dots take 12");
  EXPECT_EQ(pixels, Bytes(11, 0xEE));
}

// No dots decode into nothing, and a buffer given with them keeps its bytes.
TEST(PaletteDecoder, NoDotsDecodeNothing) {
  const Palette built{};
  Bytes empty;
  built.decode(std::span<const std::uint16_t>{}, empty);
  EXPECT_TRUE(empty.empty());
  Bytes four(4, 0xEE);
  built.decode(std::span<const std::uint16_t>{}, four);
  EXPECT_EQ(four, Bytes(4, 0xEE));
}

}  // namespace
