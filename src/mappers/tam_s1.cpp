#include "neasant/mappers/tam_s1.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The PRG ROM's banks of 16 KB; a power of two, boardFor having refused anything else.
std::size_t bankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

}  // namespace

bool cpuCycle(TamS1& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // The page lists no PRG RAM; nothing below $8000 is the board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    // NESdev wiki, "INES Mapper 097", Registers: "This mapper does not have bus conflicts.
    // $8000-BFFF: [M..P PPPP]"; the range ends at $BFFF, so a write above lands nowhere.
    if ((address & 0x4000) == 0) {
      board.prgBank = static_cast<std::uint8_t>(pins.data & 0x1F);
      board.verticalMirroring = (pins.data & 0x80) != 0;
    }
    return true;
  }
  // PRG Setup: "$8000 $A000: { -1}; $C000 $E000: $8000".
  const std::size_t banks = bankCount(cartridge);
  const std::size_t bank =
      (address & 0x4000) != 0 ? (board.prgBank & boards::bankMask(banks)) : banks - 1;
  pins.data = cartridge.prgRom[bank * 16384 + (address & 0x3FFF)];
  return true;
}

bool ppuAccess(TamS1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 097", Registers; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  boards::accessChr(cartridge, pins, chrRam, address & 0x1FFF);
  return true;
}

Mirroring mirroring(const TamS1& board, const Cartridge&) noexcept {
  // NESdev wiki, "INES Mapper 097", Registers: "%0 = Horz (PPU A11), %1 = Vert (PPU A10)".
  return board.verticalMirroring ? Mirroring::Vertical : Mirroring::Horizontal;
}

bool irqAsserted(const TamS1&) noexcept {
  return false;
}

std::int16_t audioLevel(const TamS1&) noexcept {
  return 0;
}

}  // namespace neasant
