#include "neasant/mappers/bnrom.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The PRG ROM's banks of 32 KB, one to four; boardFor has refused anything else (NESdev
// wiki, "INES Mapper 034", BNROM's infobox).
std::size_t bankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 32768;
}

// The byte a read of $8000-$FFFF answers: the register's 32 KB bank (NESdev wiki, "INES
// Mapper 034", BNROM, Banks).
std::uint8_t romByte(const Bnrom& board, const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[std::size_t{board.bank} * 32768 + (address & 0x7FFF)];
}

}  // namespace

bool cpuCycle(Bnrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "INES Mapper 034", BNROM, Register: a write anywhere in $8000-$FFFF
      // loads the register, bits 1-0 PRG A16-A15, and the original board is always
      // subject to AND-type bus conflicts, the value written ANDed with the ROM's byte at
      // the written address; "74161", Latch Implementation.
      const std::uint8_t driven =
          boards::latchedByte(pins, romByte(board, cartridge, address), true);
      board.bank =
          static_cast<std::uint8_t>(driven & 0x03 & boards::bankMask(bankCount(cartridge)));
      return true;
    }
    pins.data = romByte(board, cartridge, address);
    return true;
  }
  // NESdev wiki, "INES Mapper 034", BNROM's infobox: PRG RAM None; the window at
  // $6000-$7FFF is nobody's, and the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  return false;
}

bool ppuAccess(Bnrom&, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "INES Mapper 034", BNROM, Banks: the arrangement a solder pad selects.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // NESdev wiki, "INES Mapper 034", BNROM, Banks: 8 KB of unbanked CHR, RAM or ROM.
  boards::accessChr(cartridge, pins, chrRam, address & 0x1FFF);
  return true;
}

Mirroring mirroring(const Bnrom&, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "INES Mapper 034", BNROM, Banks: the solder pad.
  return cartridge.mirroring;
}

bool irqAsserted(const Bnrom&) noexcept {
  return false;
}

std::int16_t audioLevel(const Bnrom&) noexcept {
  return 0;
}

}  // namespace neasant
