#include "neasant/nes/board.h"

#include <stdexcept>
#include <string>

namespace neasant {

namespace {

// Refuses the CHR shape both boards lack: 8 KB of ROM or of RAM and nothing else.
void requireChr8K(const char* board, const Cartridge& cartridge) {
  const std::size_t chrRom = cartridge.chrRom.size();
  const std::size_t chrRam = cartridge.chrRamBytes;
  if (chrRom + chrRam != 8192 || (chrRom != 0 && chrRam != 0)) {
    throw std::invalid_argument(std::string(board) +
                                " carries 8 KB of CHR, ROM or RAM; the header declares " +
                                std::to_string(chrRom) + " bytes of CHR ROM and " +
                                std::to_string(chrRam) + " of CHR RAM");
  }
}

// Refuses a PRG RAM the $6000-$7FFF window cannot hold repeated: above 8 KB, or not a
// power of two.
void requirePrgRamWindow(const char* board, const Cartridge& cartridge) {
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam > 8192 || (prgRam & (prgRam - 1)) != 0) {
    throw std::invalid_argument(
        std::string(board) +
        "'s PRG RAM window holds at most 8 KB in a power-of-two size; the header declares " +
        std::to_string(prgRam) + " bytes");
  }
}

// Refuses a nametable layout a solder pad cannot give: four-screen RAM, or the
// alternative-nametable bit with no mirroring named over it.
void requireFixedMirroring(const char* board, const Cartridge& cartridge) {
  if (cartridge.mirroring == Mirroring::FourScreen) {
    throw std::invalid_argument(std::string(board) + " has no four-screen RAM");
  }
  if (cartridge.alternativeNametables) {
    throw std::invalid_argument(std::string(board) +
                                " has no alternative nametable layout; a mirroring in the "
                                "config overrides the header's bits");
  }
}

// Mapper 0 and what NROM can carry (NESdev wiki, "NROM": the board table and Banks).
Board nromFor(const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom != 8192 && prgRom != 16384 && prgRom != 32768) {
    throw std::invalid_argument("NROM carries 8, 16 or 32 KB of PRG ROM; the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  requireChr8K("NROM", cartridge);
  requirePrgRamWindow("NROM", cartridge);
  requireFixedMirroring("NROM", cartridge);
  return Board{Nrom{}};
}

// Mapper 2 and what UxROM can carry (NESdev wiki, "UxROM": the board table, Banks and
// Registers).
Board uxromFor(const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 16384 || prgRom > 4194304 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "UxROM carries a power of two from 16 KB to 4 MB of PRG ROM; the header declares " +
        std::to_string(prgRom) + " bytes");
  }
  requireChr8K("UxROM", cartridge);
  requirePrgRamWindow("UxROM", cartridge);
  requireFixedMirroring("UxROM", cartridge);
  return Board{Uxrom{}};
}

}  // namespace

Board boardFor(const Cartridge& cartridge) {
  switch (cartridge.mapper) {
    case 0:
      return nromFor(cartridge);
    case 2:
      return uxromFor(cartridge);
    default:
      throw std::invalid_argument("mapper " + std::to_string(cartridge.mapper) +
                                  " is not built; NROM (0) and UxROM (2) are");
  }
}

bool boardCpuCycle(Board& board, const Cartridge& cartridge, CpuPins& pins,
                   std::span<std::uint8_t> prgRam) {
  return std::visit([&](auto& held) { return cpuCycle(held, cartridge, pins, prgRam); }, board);
}

bool boardPpuAccess(Board& board, const Cartridge& cartridge, PpuPins& pins,
                    std::span<std::uint8_t> chrRam) {
  return std::visit([&](auto& held) { return ppuAccess(held, cartridge, pins, chrRam); }, board);
}

Mirroring boardMirroring(const Board& board, const Cartridge& cartridge) noexcept {
  return std::visit([&](const auto& held) { return mirroring(held, cartridge); }, board);
}

}  // namespace neasant
