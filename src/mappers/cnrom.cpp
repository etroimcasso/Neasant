#include "neasant/mappers/cnrom.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The CHR ROM's banks of 8 KB, 1 to 16; boardFor has refused anything else.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The byte a read of $8000-$FFFF answers: the 32 KB unbanked, or the 16 KB repeated by
// the lines the smaller board leaves unconnected (NESdev wiki, "CNROM", Banks and Solder
// Pad Configuration).
std::uint8_t romByte(const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[address & (cartridge.prgRom.size() - 1)];
}

// Namco's board, the one CNROM with PRG RAM: 2 KB at $6000-$7FFF, which a NES 2.0 header
// or an override declares (NESdev wiki, "CNROM", Banks and the infobox).
bool namcoRam(const Cartridge& cartridge) noexcept {
  return cartridge.prgRamBytes == 2048;
}

}  // namespace

bool cpuCycle(Cnrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "CNROM", Registers: a write anywhere in $8000-$FFFF loads the latch,
      // and the original board "is always subject to AND-type bus conflicts"; "NES 2.0
      // submappers", 003: submapper 1 is the board without the conflict, 2 the board with
      // it, and 0 the iNES default, built as the board the page draws. The latch holds the
      // bits the CHR has banks for (Registers, the two drawings).
      const std::uint8_t driven = boards::latchedByte(
          pins, romByte(cartridge, address),
          boards::conflictsBySubmapper(cartridge.submapper, true));
      board.bank = static_cast<std::uint8_t>(driven & boards::bankMask(chrBankCount(cartridge)));
      return true;
    }
    pins.data = romByte(cartridge, address);
    return true;
  }
  if (address >= 0x6000 && namcoRam(cartridge)) {
    // NESdev wiki, "CNROM", Banks: 2 KB of PRG RAM, mirrored three times, on Hayauchi Super
    // Igo's board alone; every other CNROM decodes nothing at $6000-$7FFF.
    boards::accessPrgRam(pins, prgRam, address - 0x6000);
    return true;
  }
  return false;
}

bool ppuAccess(Cnrom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "CNROM", Solder Pad Configuration.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // NESdev wiki, "CNROM", Banks: an 8 KB window into the CHR ROM, the bank the latch
  // selects. A write to CHR ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam, board.bank * std::size_t{8192} + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Cnrom&, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "CNROM", Solder Pad Configuration.
  return cartridge.mirroring;
}

bool irqAsserted(const Cnrom&) noexcept {
  return false;
}

std::int16_t audioLevel(const Cnrom&) noexcept {
  return 0;
}

}  // namespace neasant
