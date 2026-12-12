#include "neasant/mappers/uxrom.h"

namespace neasant {

namespace {

// The PRG ROM's banks of 16 KB; a power of two, boardFor having refused anything else.
std::size_t bankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

// The byte a read of $8000-$FFFF answers: the register's bank below $C000, the last
// bank above (NESdev wiki, "UxROM", Banks).
std::uint8_t romByte(const Uxrom& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t bank = (address & 0x4000) != 0 ? bankCount(cartridge) - 1 : board.bank;
  return cartridge.prgRom[bank * 16384 + (address & 0x3FFF)];
}

}  // namespace

bool cpuCycle(Uxrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "UxROM", Registers and Hardware: any write to $8000-$FFFF loads the
      // register, and the ROM, enabled by /ROMSEL alone, drives its byte onto the data
      // lines with the CPU's, so the register takes the AND; "NES 2.0 submappers", 002:
      // submapper 1 is the board without the conflict, 2 the board with it, and 0 the
      // iNES default, built as the boards the page draws.
      const std::uint8_t driven =
          cartridge.submapper == 1
              ? pins.data
              : static_cast<std::uint8_t>(pins.data & romByte(board, cartridge, address));
      // The register holds the bits the ROM has banks for ("UxROM", Registers).
      board.bank = static_cast<std::uint8_t>(driven & (bankCount(cartridge) - 1));
      return true;
    }
    pins.data = romByte(board, cartridge, address);
    return true;
  }
  if (address >= 0x6000 && !prgRam.empty()) {
    // NESdev wiki, "UxROM", Variants: PRG RAM at $6000-$7FFF on the boards that carry it.
    std::uint8_t& byte = prgRam[(address - 0x6000) & (prgRam.size() - 1)];
    if (pins.write) {
      byte = pins.data;
    } else {
      pins.data = byte;
    }
    return true;
  }
  return false;
}

bool ppuAccess(Uxrom&, const Cartridge& cartridge, PpuPins& pins, std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "Cartridge connector", Signal descriptions: CIRAM /CE from PPU /A13.
  pins.ciramEnable = (address & 0x2000) != 0;
  // NESdev wiki, "Mirroring", Horizontal and Vertical: CIRAM A10 from PPU A11 or PPU A10.
  const std::size_t line = cartridge.mirroring == Mirroring::Horizontal ? 0x0800 : 0x0400;
  pins.ciramA10 = (address & line) != 0;
  if (address >= 0x2000) return false;
  // NESdev wiki, "UxROM", the board table: 8 KB of CHR over the pattern tables.
  const std::size_t index = address & 0x1FFF;
  if (!cartridge.chrRom.empty()) {
    if (pins.read) pins.data = cartridge.chrRom[index];
  } else if (pins.write) {
    chrRam[index] = pins.data;
  } else if (pins.read) {
    pins.data = chrRam[index];
  }
  return true;
}

Mirroring mirroring(const Uxrom&, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "UxROM", Solder pad config.
  return cartridge.mirroring;
}

bool irqAsserted(const Uxrom&) noexcept {
  return false;
}

}  // namespace neasant
