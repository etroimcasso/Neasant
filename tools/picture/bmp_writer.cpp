#include "bmp_writer.h"

#include <cstddef>
#include <stdexcept>
#include <string>

namespace neasant::picture {
namespace {

constexpr std::uint16_t kBitsPerPixel = 24;
constexpr std::uint32_t kInfoHeaderBytes = 40;
// The bytes of a dot as given: red, green, blue and the unread fourth.
constexpr std::size_t kBytesPerDot = 4;

// Appends a 16-bit value, low byte first.
void putU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
}

// Appends a 32-bit value, low byte first.
void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
  }
}

}  // namespace

std::vector<std::uint8_t> writeBmp(std::span<const std::uint8_t> pixels, unsigned width,
                                   unsigned height) {
  const std::size_t dots = std::size_t{width} * height;
  if (pixels.size() != dots * kBytesPerDot) {
    throw std::invalid_argument("a pixel buffer of " + std::to_string(pixels.size()) +
                                " bytes; " + std::to_string(width) + " by " +
                                std::to_string(height) + " dots take " +
                                std::to_string(dots * kBytesPerDot));
  }
  // A row is three bytes a dot, run out to a four-byte boundary.
  const std::uint32_t rowBytes = (width * 3 + 3) & ~3u;
  const std::uint32_t imageBytes = rowBytes * height;

  std::vector<std::uint8_t> out;
  out.reserve(kBmpHeaderBytes + imageBytes);
  out.push_back('B');
  out.push_back('M');
  putU32(out, kBmpHeaderBytes + imageBytes);  // the whole file
  putU16(out, 0);                             // reserved
  putU16(out, 0);                             // reserved
  putU32(out, kBmpHeaderBytes);               // where the rows begin
  putU32(out, kInfoHeaderBytes);              // the information header's size
  putU32(out, width);                         // the width in dots
  putU32(out, height);                        // the height, positive: rows from the bottom up
  putU16(out, 1);                             // colour planes
  putU16(out, kBitsPerPixel);                 // bits a dot
  putU32(out, 0);                             // no compression
  putU32(out, imageBytes);                    // the rows' bytes
  putU32(out, 0);                             // no horizontal resolution stated
  putU32(out, 0);                             // no vertical resolution stated
  putU32(out, 0);                             // no colour table
  putU32(out, 0);                             // every colour significant

  for (unsigned row = height; row-- > 0;) {
    const std::size_t from = std::size_t{row} * width * kBytesPerDot;
    for (unsigned x = 0; x < width; ++x) {
      const std::size_t at = from + std::size_t{x} * kBytesPerDot;
      out.push_back(pixels[at + 2]);
      out.push_back(pixels[at + 1]);
      out.push_back(pixels[at]);
    }
    for (std::uint32_t pad = rowBytes - width * 3; pad > 0; --pad) out.push_back(0);
  }
  return out;
}

}  // namespace neasant::picture
