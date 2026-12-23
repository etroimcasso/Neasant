#include "neasant/mappers/gxrom.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The PRG ROM's banks of 32 KB, one to four; boardFor has refused anything else (NESdev
// wiki, "GxROM", Board Types).
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 32768;
}

// The CHR ROM's banks of 8 KB, one to four; boardFor has refused anything else (NESdev
// wiki, "GxROM", Board Types).
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The byte a read of $8000-$FFFF answers: the register's 32 KB bank (NESdev wiki,
// "GxROM", Banks).
std::uint8_t romByte(const Gxrom& board, const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[std::size_t{board.prgBank} * 32768 + (address & 0x7FFF)];
}

}  // namespace

bool cpuCycle(Gxrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "GxROM", Registers: any write to $8000-$FFFF loads the register, bits
      // 5-4 the PRG bank and bits 1-0 the CHR bank, bit 5 driving nothing on MHROM's
      // 64 KB; the infobox: bus conflicts, so the register takes the AND of the data lines
      // and the ROM's byte at the written address; "74161", Latch Implementation.
      const std::uint8_t driven =
          boards::latchedByte(pins, romByte(board, cartridge, address), true);
      board.prgBank = static_cast<std::uint8_t>(((driven >> 4) & 0x03) &
                                                boards::bankMask(prgBankCount(cartridge)));
      board.chrBank =
          static_cast<std::uint8_t>(driven & 0x03 & boards::bankMask(chrBankCount(cartridge)));
      return true;
    }
    pins.data = romByte(board, cartridge, address);
    return true;
  }
  // NESdev wiki, "GxROM", the infobox: PRG RAM None; the window at $6000-$7FFF is
  // nobody's, and the 8 KB an iNES header infers is carried in the cartridge and decoded
  // by nothing.
  return false;
}

bool ppuAccess(Gxrom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "GxROM", Solder pad config.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // NESdev wiki, "GxROM", Banks: an 8 KB switchable CHR ROM bank. A write to the ROM
  // changes nothing.
  boards::accessChr(cartridge, pins, chrRam,
                    std::size_t{board.chrBank} * 8192 + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Gxrom&, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "GxROM", Solder pad config.
  return cartridge.mirroring;
}

bool irqAsserted(const Gxrom&) noexcept {
  return false;
}

std::int16_t audioLevel(const Gxrom&) noexcept {
  return 0;
}

}  // namespace neasant
