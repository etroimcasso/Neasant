# The palette decoder

The palette decoder turns the picture's dots into colour. The 2C02 drives a composite video
signal: for each dot a brightness level that alternates between two values at one of twelve
angles of the colour subcarrier, and the television decodes that signal into red, green and
blue. A `Palette` is the table such a decoding makes, 64 palette entries under each of the eight
emphasis masks, computed from the chip's measured output levels, or a table of the host's own in
the 64- or 512-entry `.pal` layout; decoding a span of dots into a caller's buffer is a pure
function of the two.

The decoder is a library beside the core, `neasant::palette`, and it includes nothing of the
core but the dot's layout ([what a dot holds](ppu.md#what-a-dot-holds)). A host that wants
colour links it and decodes each picture its frame observer is handed; a host with a table of
its own builds a palette from the table's bytes and decodes the same way.

The status table in the [README](../README.md) is the component's status row.

## Contents

- [The surface](#the-surface)
- [Building a palette](#building-a-palette)
  - [A table of the host's own](#a-table-of-the-hosts-own)
  - [The shipped files](#the-shipped-files)
- [Decoding a picture](#decoding-a-picture)
- [The table's derivation](#the-tables-derivation)
  - [The measured levels](#the-measured-levels)
  - [The twelve waves](#the-twelve-waves)
  - [Emphasis](#emphasis)
  - [From the signal to a colour](#from-the-signal-to-a-colour)
  - [The black point](#the-black-point)
- [A 64-entry table's other masks](#a-64-entry-tables-other-masks)
- [Beyond the table](#beyond-the-table)
- [Testing](#testing)
- [Gotchas](#gotchas)
- [What remains open](#what-remains-open)
- [See also](#see-also)
- [Where to look](#where-to-look)
- [Sources](#sources)

## The surface

A palette is one value, `Palette`, 1536 bytes: the colour of every entry under every emphasis
mask in the `.pal` layout. Two constructors build one, from a config value or from a table, and
three functions read it:

| Function | What it is |
|---|---|
| `Palette(const PaletteConfig&)` | the built-in table for a region ([Building a palette](#building-a-palette)) |
| `Palette(std::span<const std::uint8_t>)` | a table of the host's own, 192 or 1536 bytes ([A table of the host's own](#a-table-of-the-hosts-own)) |
| `colour` | the colour of one dot ([Decoding a picture](#decoding-a-picture)) |
| `decode` | a span of dots into a caller's buffer, four bytes a dot ([Decoding a picture](#decoding-a-picture)) |
| `table` | the whole table in the `.pal` layout: what a host writes to keep a palette as a file |

```cpp
// A colour, one byte a channel.
struct Rgb {
  std::uint8_t red = 0;
  std::uint8_t green = 0;
  std::uint8_t blue = 0;

  bool operator==(const Rgb&) const = default;
};

// A table's dimensions: 64 palette entries, eight emphasis masks, three bytes an entry. A
// 64-entry table is kPaletteEntryBytes long and a 512-entry table kPaletteBytes.
inline constexpr std::size_t kPaletteEntries = 64;
inline constexpr std::size_t kEmphasisMasks = 8;
inline constexpr std::size_t kPaletteEntryBytes = 192;
inline constexpr std::size_t kPaletteBytes = 1536;
// A decoded dot: four bytes, red, green, blue, then 255.
inline constexpr std::size_t kPixelBytes = 4;

// What the built-in table is built for: the region whose chip's output it decodes. NTSC is
// built; Pal and Dendy are refused at construction.
struct PaletteConfig {
  Region region = Region::Ntsc;
};

// The colour of every entry under every emphasis mask, held as 1536 bytes in the `.pal`
// layout: the eight masks' tables of 64 entries one after another, each entry red, green,
// blue; a mask's bit 0 is red emphasis, bit 1 green and bit 2 blue, as dotEmphasis has
// them. A palette is a value: copied, compared and kept by the host.
class Palette {
 public:
  // The built-in table for the config's region. For NTSC it is the 2C02's terminated
  // output levels decoded as a television decodes them: the twelve half-clocks of a dot's
  // signal into Y, U and V, normalized between a black point 7.5 IRE above the blanking
  // level and a white point 100 IRE above it, through the standard's matrix to red, green
  // and blue (NESdev wiki, "NTSC video", Brightness Levels, Color Phases, Color Tint Bits
  // and Composite decoding). Throws std::invalid_argument for Pal and Dendy.
  explicit Palette(const PaletteConfig& config = {});

  // A table of the host's own: 192 bytes, 64 entries, or 1536 bytes, 512. A 64-entry
  // table gives the colours under no emphasis; each of the seven other masks is derived
  // from them by taking a colour back to the composite signal it decodes from, attenuating
  // the signal where the mask's emphasis waves are high and decoding it again (NESdev wiki,
  // "NTSC video", Color Tint Bits). Throws std::invalid_argument for any other length.
  explicit Palette(std::span<const std::uint8_t> table);

  // The colour of a dot: its entry (dotEntry) under its emphasis (dotEmphasis).
  [[nodiscard]] Rgb colour(std::uint16_t dot) const noexcept;

  // Decodes `dots` into `pixels`, four bytes a dot in the dots' order: red, green, blue,
  // 255. `pixels` holds at least kPixelBytes times the dots, and bytes past that are left
  // as they were. Throws std::invalid_argument, writing nothing, when it is shorter.
  void decode(std::span<const std::uint16_t> dots, std::span<std::uint8_t> pixels) const;

  // The whole table in the `.pal` layout: what a host writes to keep a palette as a file,
  // and what the table constructor reads back.
  [[nodiscard]] std::span<const std::uint8_t, kPaletteBytes> table() const noexcept;

  bool operator==(const Palette&) const = default;
};
```

Every example on this page uses these includes and needs no other:

```cpp
#include "neasant/palette/palette.h"

#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>
```

## Building a palette

`Palette{}` is the built-in table: the NTSC chip's measured output decoded ([The table's
derivation](#the-tables-derivation)). `PaletteConfig` names the region the table is for, NTSC by
default; `Region::Pal` and `Region::Dendy` are refused at construction with
`std::invalid_argument`, "PAL and Dendy are not built; NTSC is", and the 2C07's table lands with
the PAL variants. A palette is a value: copied, compared with `==` and kept by the host, and two
palettes built from one config are equal.

```cpp
const neasant::Palette built{};  // the built-in NTSC table
// built == neasant::Palette{neasant::PaletteConfig{.region = neasant::Region::Ntsc}}
// built.table().size() == 1536: the eight masks' 64 entries, each red, green, blue
// built.colour(0x16) == neasant::Rgb{211, 41, 0}: entry $16 under no emphasis
try {
  neasant::Palette pal{neasant::PaletteConfig{.region = neasant::Region::Pal}};
} catch (const std::invalid_argument& refusal) {
  // refusal.what() is "PAL and Dendy are not built; NTSC is"
}
```

### A table of the host's own

The table constructor takes the bytes of a `.pal` file: 192 bytes, the 64 entries' red, green
and blue under no emphasis in index order, `$00` to `$3F`; or 1536 bytes, the 64 entries under
each of the eight emphasis masks in turn, mask 0 to mask 7, a mask's bit 0 red emphasis, bit 1
green and bit 2 blue, as `dotEmphasis` has them. A 1536-byte table is taken whole. A 64-entry
table gives the colours under no emphasis as given, and each of the seven other masks is
derived from them through the signal ([A 64-entry table's other
masks](#a-64-entry-tables-other-masks)). Any other length is refused with
`std::invalid_argument` naming the length and the two taken. `table()` answers the 1536 bytes
back, so a palette round-trips through a file, the derived masks included.

```cpp
std::vector<std::uint8_t> table(192, 0);  // 64 entries, red, green, blue, under no emphasis
table[0x20 * 3] = table[0x20 * 3 + 1] = table[0x20 * 3 + 2] = 255;  // $20 white
const neasant::Palette own{table};
// own.colour(0x20) == neasant::Rgb{255, 255, 255}: the entry as given
// own.colour(0x20 | (1 << 6)) == neasant::Rgb{255, 204, 171}: under red emphasis, derived
// own.colour(0x20 | (7 << 6)) == neasant::Rgb{182, 182, 182}: under all three bits
// own.table().size() == 1536: the seven derived masks follow the 64 given
std::vector<std::uint8_t> odd(193, 0);
try {
  neasant::Palette refused{odd};
} catch (const std::invalid_argument& refusal) {
  // refusal.what() is "a palette table of 193 bytes; a table is 192 bytes, 64 entries, or
  //                    1536 bytes, 512"
}
```

### The shipped files

[`palettes/`](../palettes/README.md) holds two 1536-byte files, this project's own: `ntsc.pal`,
the built-in table written out, byte for byte what `table()` answers for `Palette{}`; and
`ntsc-no-setup.pal`, the same measured levels decoded with the black point at the blanking level
([The black point](#the-black-point)). `nes_picture --default-palette` writes the first, and its
`--palette <file>` decodes through either or through a host's own
([the picture tool](../tools/picture/README.md)).

## Decoding a picture

A dot is a palette entry in bits 5–0 and the emphasis bits in bits 8–6, as the PPU drives it
([what a dot holds](ppu.md#what-a-dot-holds)); bits 15–9 are not read. `colour` answers one
dot's `Rgb`, the three bytes at its entry under its mask. `decode` takes a span of dots and a
span of bytes and writes four bytes a dot in the dots' order, red, green, blue, then 255; the
buffer holds at least `kPixelBytes` times the dots, bytes past that are left as they were, and a
shorter buffer is refused with `std::invalid_argument` before anything is written. Greyscale is
the chip's: a dot's entry already carries it, and the decoder reads the entry as given.

```cpp
const neasant::Palette built{};
const std::uint16_t dots[]{0x16, 0x20 | (4 << 6), 0x0F};  // $16; $20 under blue emphasis; $0F
std::vector<std::uint8_t> pixels(3 * neasant::kPixelBytes);
built.decode(dots, pixels);
// pixels == {211, 41, 0, 255, 244, 224, 255, 255, 0, 0, 0, 255}
// built.colour(dots[1]) == neasant::Rgb{244, 224, 255}
std::vector<std::uint8_t> small(11, 0xEE);
try {
  built.decode(dots, small);
} catch (const std::invalid_argument& refusal) {
  // refusal.what() is "a pixel buffer of 11 bytes; 3 dots take 12", and small is as it was
}
```

A frame observer's picture goes in as `frame.dots`, `kPictureDots` of them, and comes out as
245 760 bytes, 256 by 240 dots of four bytes, rows from the top line as the dots are
([the frame observer](nes-machine.md#the-frame-observer)):

```cpp
// Each picture the machine hands over, decoded into one buffer the host keeps.
struct Colour final : neasant::FrameObserver {
  neasant::Palette palette{};
  std::vector<std::uint8_t> pixels =
      std::vector<std::uint8_t>(neasant::kPictureDots * neasant::kPixelBytes);
  void frame(const neasant::VideoFrame& picture) override {
    palette.decode(picture.dots, pixels);  // 256 by 240 dots, four bytes each
  }
};
```

## The table's derivation

Every entry of the built-in table is the "NTSC video" page's measurement of the 2C02's output
put through the decoding the page describes, in exact arithmetic; the page's own `.pal` files are
a program's output and are not read. The steps, each with its section of the page:

### The measured levels

A palette entry is a row, its high two bits, and a hue, its low four. The chip's output for a
dot over the twelve half-clocks of its colour generator is a square wave between two levels of
the entry's row: "$x1-$xC output a square wave alternating between levels for $xD and $x0"; hue 0
holds the high level on every half-clock and hue D the low one; and "$xE/$xF output the same
voltage as $1D", the blanking level. "Colors $20 and $30 are exactly the same." The levels are
the page's terminated measurement, millivolts into a 75 Ω load (Brightness Levels, Terminated
measurement):

| Row | Low, `$xD` | High, `$x0` | Low, attenuated | High, attenuated |
|---|---|---|---|---|
| 0 | 228 | 616 | 192 | 500 |
| 1 | 312 | 840 | 256 | 676 |
| 2 | 552 | 1100 | 448 | 896 |
| 3 | 880 | 1100 | 712 | 896 |

312 mV, `$1D`'s level, is the blanking level, 0 IRE. The page's IRE column puts `$00` at 43 IRE,
`$10` at 74, `$2D` at 34, `$3D` at 80, `$20` at 110 and `$0D` at −12, below blanking.

### The twelve waves

The colour generator runs at twice the master clock, and a dot's signal is twelve of its
half-clocks, one cycle of the subcarrier: "There are 12 color square waves, spaced at regular
phases." Hue c's wave is high on half-clock p when (c + p) mod 12 is 1 to 6, the page's diagram
read row by row (Color Phases):

```
111111------
22222------2
3333------33
444------444
55------5555
6------66666
------777777
-----888888-
----999999--
---AAAAAA---
--BBBBBB----
-CCCCCC-----
```

"NTSC colorburst (pure shade -U) is the same phase as phase 8." Hue 8's wave is centred between
half-clocks 7 and 8, so that centre is the −U axis, 180° round from +U, and each hue lies 30° on
from the one before it: hue c at 180° + 30° (c − 8), which puts hue 2 at 0°, blue, hue 6 at 120°,
red, hue 8 at 180°, yellow, and hue A at 240°, green, the order the "PPU palettes" page's colour
names give. Half-clock p's centre is then at 405° − 30° p: 45°, 15°, −15° and on round to 75°.

### Emphasis

The three emphasis bits attenuate the signal: "Each channel uses one of the color square waves
(see above diagram) and enables attenuation of the video signal when the color square wave is
high. A single attenuator is shared by all channels. It is active for 6 out of 12 half-clocks if
one bit is set, 10 half-clocks if two bits are set, or all 12 if all three bits are set." (Color
Tint Bits). Bit 0 of a dot's emphasis, `$2001` bit 5, attenuates on hue C's wave; bit 1, `$2001`
bit 6, on hue 4's; bit 2, `$2001` bit 7, on hue 8's. Where the attenuator is active the level is
the row's attenuated one, the table's last two columns, and "emphasis does not affect the black
colors in columns $E or $F, but it does affect all other columns, including the blacks and greys
in column $D". The attenuated half of a grey's signal is a wave at the complementary hue, so a
bit tints a grey toward its own colour and all three bits together darken it.

```cpp
const neasant::Palette built{};
const neasant::Rgb red = built.colour(0x00 | (1 << 6));    // $00 under red emphasis
const neasant::Rgb green = built.colour(0x00 | (2 << 6));  // under green
const neasant::Rgb blue = built.colour(0x00 | (4 << 6));   // under blue
const neasant::Rgb all = built.colour(0x00 | (7 << 6));    // under all three
const neasant::Rgb black = built.colour(0x0F | (7 << 6));  // $0F under all three
// red == neasant::Rgb{103, 65, 45}, green == neasant::Rgb{46, 94, 45},
// blue == neasant::Rgb{74, 63, 133}: the grey of $00, (97, 97, 97), tinted toward each bit's
//                                    colour
// all == neasant::Rgb{52, 52, 52}: attenuated on every half-clock, so darker and still grey
// black == neasant::Rgb{0, 0, 0}: column F is not attenuated
```

### From the signal to a colour

The twelve levels decode as the page's Composite decoding section describes. Y is their mean. U
and V are the levels multiplied by the subcarrier reference and its quadrature, the cosine and
the sine of each half-clock's angle, averaged and doubled: "a factor of 2 must be applied to the
demodulator to achieve correct chroma amplitudes and therefore saturation." The three are
normalized between a black point and a white point, "Most TVs use the range 7.5 IRE to 100 IRE
for normalizing the signal" (Normalizing signals): with 1 IRE 1000 / 140 mV, the black point is
365.571 mV, 7.5 IRE above the blanking level, the white point 1026.286 mV and the span between
them 660.714 mV. The page's matrix, from its base matrix and the reduction factors 0.492111 for
U and 0.877283 for V (Converting YUV to signal RGB), gives R = Y + V / 0.877283, B = Y + U /
0.492111 and G = (Y − 0.299 R − 0.114 B) / 0.587, with R and B as computed, before they are
clipped. Each channel is then clipped to the range and scaled to a byte, 255 at the white point,
rounded to the nearest whole number, a half upward; no channel of the 512 colours lies near a
half, so the rounding decides no byte.

So `$00`, 616 mV on every half-clock, is (616 − 365.571) / 660.714 = 0.379027 of the range, 96.65
of 255, and (97, 97, 97); `$10` at 840 mV is 0.718054, (183, 183, 183); `$20` and `$30` at 1100 mV
are 1.111568, past the white point, and clip to (255, 255, 255); `$0F` and `$1D` at the blanking
level are below the black point and are (0, 0, 0), as is `$0D` below them. Row 1's twelve hues are
each a square wave between 312 and 840 mV, so the twelve share Y, 0.318486, and a chroma
magnitude of 0.514604, which is 528 / 660.714 × (cos 15° + cos 45° + cos 75°) / 3, the box
demodulation of a square wave, and differ in angle by 30°: `$16` at 120° has U = −0.257302 and
V = 0.445660, so R = 0.318486 + 0.445660 / 0.877283 = 0.826, G = 0.161 and B below 0, and the
colour is (211, 41, 0).

```cpp
const neasant::Palette built{};
// The greys, decoded between the 7.5 and 100 IRE points:
// built.colour(0x0F) == neasant::Rgb{0, 0, 0}: 312 mV, the blanking level, below the black point
// built.colour(0x00) == neasant::Rgb{97, 97, 97}: 616 mV, 0.379 of the way from black to white
// built.colour(0x10) == neasant::Rgb{183, 183, 183}: 840 mV, 0.718
// built.colour(0x20) == neasant::Rgb{255, 255, 255}: 1100 mV, past the white point, clipped
// built.colour(0x30) == built.colour(0x20): the same level
// Row 1's hues, one Y and twelve angles 30 degrees apart:
// built.colour(0x12) == neasant::Rgb{81, 29, 255}: hue 2 at 0 degrees, blue
// built.colour(0x16) == neasant::Rgb{211, 41, 0}: hue 6 at 120, red
// built.colour(0x18) == neasant::Rgb{81, 133, 0}: hue 8 at 180, colourburst's angle, yellow
// built.colour(0x1A) == neasant::Rgb{0, 173, 0}: hue A at 240, green
const neasant::Rgb yellow = built.colour(0x18);
```

### The black point

The 7.5 IRE black point is a US television's: "US NTSC is supposed to have a "setup", a
difference between blanking and black level. Japanese NTSC does not." The chip makes no setup of
its own: "The 2C02 composite output does not output a 7.5 IRE black setup, instead having 0 IRE
for black ($0F). Some TVs or NTSC regions (such as NTSC in Japan) also do not use the 7.5 IRE
setup black level, instead directly using the blank level. This results in colors that may appear
brighter near the dark row colors." ("PPU palettes", 2C02). `palettes/ntsc-no-setup.pal` is the
same measurement decoded with the black point at the blanking level, 312 mV: `$00` is (109, 109,
109) against the default's (97, 97, 97), `$10` (188, 188, 188), `$16` (214, 57, 0), `$0F` and
`$1D` still black and `$20` still white, and every byte of the file is at or above the default's.
The page's other alternative, `$20`'s level as the white point in place of 100 IRE, is not built
([What remains open](#what-remains-open)).

## A 64-entry table's other masks

A 64-entry table carries no emphasis, so the decoder derives the seven other masks for it through
the signal. For each mask and each entry the colour is taken back to the signal it decodes from:
Y, U and V by the forward matrix, then a sinusoid Y + U cos θ + V sin θ over the twelve
half-clocks' angles. The samples where the mask's waves are high are attenuated to 0.816328 of
their ground-referenced voltage, the page's average over the measured levels ("resulting
attenuated absolute voltage is on average 0.816328 times the un-attenuated absolute voltage",
Color Tint Bits), which on a normalized sample is a scale of 0.816328 and a drop of 0.051062 of
the range below the black point; and the twelve samples decode again as above. An entry in
column E or F is left as given. The arithmetic is whole numbers in units of 2⁻²⁴ of the range,
each constant rounded to the nearest unit and each division rounded half up, so a derived colour
is the same on every platform. Under no emphasis the round trip is exact for every colour.

A colour the table holds at 0 or 255 in a channel has lost part of its signal, and its derived
masks carry the loss. The built-in table's own 64 plain colours, given as a 64-entry table,
derive masks within 6 of a channel of the measured ones where the plain colour has no channel at
0 or 255, and as far as 96 apart where one has: `$21` under red and green emphasis derives to
(63, 128, 159) where the measured table holds (61, 124, 255), the plain `$21`'s blue having been
clipped at 255. A black given as (0, 0, 0) in a column from 0 to D gains a faint tint under a
mask, (4, 0, 0) under red emphasis, since the drop below the black point on the mask's half-clocks
is itself a wave; a black in column E or F is left as given. A host that has the 512 colours gives
the 1536-byte form, and nothing is derived.

```cpp
const neasant::Palette built{};
const neasant::Palette derived{built.table().first(192)};  // the built-in's 64 plain colours
// derived.colour(0x16) == built.colour(0x16): under no emphasis the two agree on every entry
// derived.colour(0x21 | (3 << 6)) == neasant::Rgb{63, 128, 159}
// built.colour(0x21 | (3 << 6)) == neasant::Rgb{61, 124, 255}: $21's blue was clipped at 255
//                                                              before the masks were derived
```

## Beyond the table

The table is one colour an entry: what a television shows of a large flat area of it. The 2C02's
signal carries more, and the pages record it:

- **The artifacts between dots.** A dot is eight half-clocks of the colour generator and a
  subcarrier cycle is twelve, so "some color information has to be shared with a neighbouring
  pixel"; the alignment of a dot to the cycle moves by four half-clocks a line and by eight or
  four a frame, and a vertical edge shows a pattern of colour fringes that repeats every three
  lines ("NTSC video", Color Artifacts). The decoder reads each dot alone. `VideoFrame::odd`,
  the frame's parity, is what a decoder of the signal itself would need.
- **The differential phase distortion.** The chip's output impedance varies with the level, which
  rotates the hue of the brighter rows; the page estimates two and a half degrees on the 2C02E
  and five on the 2C02G of further rotation for each row of the palette (Differential Phase
  Distortion). The table gives every row the same twelve angles.
- **The television.** The "PPU palettes" page names four sources of variation between consoles
  and sets, the impedance match, the set's hue and saturation controls, how it decodes composite
  and the colours of its phosphors, and concludes that "no single composite palette can match the
  intended display of every possible game title" (2C02). The table takes the page's decoding, the
  standard's matrix and the 7.5 to 100 IRE range, and takes the decoded signal as display colour
  with no further matrix and no transfer curve (Converting signal RGB to display RGB).
- **The border.** The chip drives the backdrop around the picture and the sync and colourburst
  beside it; the picture is the 256 by 240 dots, and the decoder sees those.
- **The other chips.** The 2C07's signal has "a -15 degree hue shift relative to the 2C02", and
  its table lands with the PAL variants; the 2C03, 2C04 and 2C05 drive red, green and blue
  directly from tables of their own ("PPU palettes", 2C07, 2C03 and 2C05, 2C04). Construction
  refuses `Region::Pal` and `Region::Dendy`.

## Testing

The decoder's suite is `palette_test`, 18 cases on the library alone: the built-in table at the
measured levels, grey down its first column and under all three bits, black in columns E and F
under every mask, row 1's twelve hues, each emphasis mask's tint of `$00`, `$20` and `$16`, a
dot's upper bits unread; a 512-entry table taken whole, a 64-entry table's colours as given and
its other masks derived, the built-in's own plain colours derived beside the measured masks, the
refusal of another length; a palette as a value and its table round-tripped; a dot decoded to
four bytes, a whole picture into a caller's buffer, a short buffer refused with nothing written,
and no dots decoding nothing. `picture_test` reads the two shipped files: `ntsc.pal` equal to the
built-in table byte for byte, and `ntsc-no-setup.pal` at the values above with every byte at or
above the default's. Every value they assert is the "NTSC video" page's measurement through the
decoding the page describes.

## Gotchas

- **`$20` and `$30` are one white, and `$0D`, `$0F`, `$1D` and columns E and F one black.** Both
  whites clip at the white point and every black lies at or below the black point, so a decoded
  picture does not tell them apart.
- **A 64-entry table's masks are derived, not measured.** They stand within 6 of a channel of the
  built-in table's measured masks where the plain colour is not clipped and far from them where
  it is; a host with 512 colours gives the 1536-byte form.
- **Greyscale is already in the dot.** The chip applies `$2001` bit 0 before the dot leaves it;
  the decoder changes no entry.
- **Bits 15–9 of a dot are not read.** A dot with them set decodes as its entry and emphasis.
- **`decode` writes four bytes a dot and the fourth is always 255.** A buffer of three bytes a
  dot is refused, before anything is written.
- **A palette is 1536 bytes by value.** Build it once and keep it; compare two with `==`.
- **The file layout is mask-major.** The 64 entries under no emphasis come first, then the 64
  under red, green, red and green, blue, blue and red, blue and green, and all three.

## What remains open

What the code does at each point below is fixed and tested; at each the "NTSC video" page
leaves a choice to the television or the decoder, and the table takes the page's stated
default.

1. **The hue angles.** Each hue's angle rests on the page's statement that colourburst is hue 8's
   wave and on the colour names' order; a set's hue control turns every angle together, and the
   page's own decoder adds an offset of its own. No measurement of a television's decoding is
   here.
2. **The differential phase distortion.** The page's estimates are not applied; every row shares
   the twelve angles.
3. **The saturation reference.** The page's optional correction against the colourburst's 40 IRE
   reference is not applied; the measured burst, 148 to 524 mV, is 53 IRE peak to peak, and the
   correction would scale U and V by 0.760.
4. **The white point.** 100 IRE, under which `$20` and `$30` clip; the page's alternative, `$20`'s
   own level as the white point, would scale every entry by 0.900 and leave `$20` at 255.
5. **The byte.** Rounded to the nearest, a half upward; the page quantizes once with a truncation
   and once with a rounding, and no colour lies at a half.
6. **The attenuation of a host's table.** One factor, 0.816328, the page's average, where the
   measured rows attenuate by 0.805 to 0.842 each; the built-in's own plain colours derive masks
   within 6 of a channel of the measured ones where nothing clipped.
7. **The display.** The decoded signal is taken as display colour, with no correction for a
   display's primaries and no transfer curve; the page's last section names the matrix such a
   display needs.

## See also

- [The PPU](ppu.md#the-picture) — the picture and what a dot holds.
- [The NES machine](nes-machine.md#the-frame-observer) — the frame observer the pictures arrive
  through.
- [The picture tool](../tools/picture/README.md) — a cartridge's picture as a BMP file through
  the decoder.
- [The palette files](../palettes/README.md) — the two shipped `.pal` files and the layout.

## Where to look

- `include/neasant/palette/palette.h` — `Rgb`, the table's dimensions, `PaletteConfig`,
  `Palette`.
- `src/palette/palette.cpp` — the built-in table, the twelve angles' cosines and sines, the
  matrix's constants, the attenuation, a 64-entry table's derived masks, the two refusals.
- `tests/palette/palette_test.cpp` — the hand-derived suite.
- `tests/tools/picture_test.cpp` — the two shipped files.
- `palettes/` — the two files and their page.

## Sources

- **NESdev wiki** — the pages "NTSC video" (Brightness Levels with its terminated measurement,
  Color Phases, Color Tint Bits, Composite decoding, Converting YUV to signal RGB, Normalizing
  signals, Converting signal RGB to display RGB, Color Artifacts and Differential Phase
  Distortion), "PPU palettes" (2C02, 2C07, 2C03 and 2C05, 2C04, Color names) and "PPU registers"
  (PPUMASK), at `https://www.nesdev.org/wiki/`.
