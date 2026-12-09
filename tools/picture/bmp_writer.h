#pragma once

// The BMP writer: encodes a picture's decoded pixels as an uncompressed 24-bit BMP file.
// The file is a 14-byte file header and a 40-byte information header, then the rows from
// the bottom one up, each pixel blue, green, red, each row run out to a four-byte
// boundary. The pixels given are the palette decoder's, four bytes a dot, red, green,
// blue and 255, rows from the top; nothing is scaled, gamma-corrected or stated as a
// resolution.

#include <cstdint>
#include <span>
#include <vector>

namespace neasant::picture {

// The two headers' bytes, before the first row.
inline constexpr std::uint32_t kBmpHeaderBytes = 54;

// Encodes `pixels`, `width` by `height` dots of four bytes each, red, green, blue and an
// unread fourth, rows from the top, and returns the whole file as bytes; the caller writes
// them. No dots give the headers alone. Throws std::invalid_argument when the span is not
// four bytes a dot. The file's sizes are 32-bit, and the caller keeps the picture within
// them.
[[nodiscard]] std::vector<std::uint8_t> writeBmp(std::span<const std::uint8_t> pixels,
                                                 unsigned width, unsigned height);

}  // namespace neasant::picture
