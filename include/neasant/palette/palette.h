#pragma once

// The palette decoder: a dot of the picture, a palette entry and the three emphasis bits,
// into a colour. The 2C02 makes no colour; it drives a composite video signal, a brightness
// level alternating at one of twelve phases of the colour subcarrier, and the television
// decodes it. A Palette is the table such a decoding makes of the chip's measured output,
// 64 entries under each of the eight emphasis masks, or a table of the host's own in the
// 64- or 512-entry `.pal` layout; decoding a span of dots into a caller's buffer is a pure
// function of the two. The library is built beside the core and includes nothing of it but
// the dot's layout.

#include "neasant/nes/video_frame.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace neasant {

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

 private:
  std::array<std::uint8_t, kPaletteBytes> table_{};
};

}  // namespace neasant
