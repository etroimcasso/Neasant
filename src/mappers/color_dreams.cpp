#include "neasant/mappers/color_dreams.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The PRG ROM's banks of 32 KB, one to four; boardFor has refused anything else (NESdev
// wiki, "Color Dreams", the infobox).
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 32768;
}

// The CHR ROM's banks of 8 KB, one to sixteen; boardFor has refused anything else (NESdev
// wiki, "Color Dreams", the infobox).
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The byte a read of $8000-$FFFF answers: the register's 32 KB bank (NESdev wiki, "Color
// Dreams", Banks).
std::uint8_t romByte(const ColorDreams& board, const Cartridge& cartridge,
                     std::size_t address) {
  return cartridge.prgRom[std::size_t{board.prgBank} * 32768 + (address & 0x7FFF)];
}

}  // namespace

bool cpuCycle(ColorDreams& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "Color Dreams", Registers: any write to $8000-$FFFF loads the
      // register, bits 1-0 the PRG bank, bits 7-4 the CHR bank, bits 3-2 the lockout
      // defeat that reaches no memory; the submappers: 1 is a board that disables the ROM
      // while the CPU writes, 2 the board with the AND, and under 0 the AND, since every
      // commercially released cartridge is on that board; "74377": the eight lines are
      // copied on the clock while /WE is low.
      const std::uint8_t driven = boards::latchedByte(
          pins, romByte(board, cartridge, address),
          boards::conflictsBySubmapper(cartridge.submapper, true));
      board.prgBank =
          static_cast<std::uint8_t>(driven & 0x03 & boards::bankMask(prgBankCount(cartridge)));
      board.chrBank = static_cast<std::uint8_t>((driven >> 4) &
                                                boards::bankMask(chrBankCount(cartridge)));
      return true;
    }
    pins.data = romByte(board, cartridge, address);
    return true;
  }
  // NESdev wiki, "Color Dreams", the infobox: PRG RAM None; the window at $6000-$7FFF is
  // nobody's, and the 8 KB an iNES header infers is carried in the cartridge and decoded
  // by nothing.
  return false;
}

bool ppuAccess(ColorDreams& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "Color Dreams", the infobox: the arrangement fixed by solder pads.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // NESdev wiki, "Color Dreams", Banks: an 8 KB switchable CHR ROM bank. A write to the
  // ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam,
                    std::size_t{board.chrBank} * 8192 + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const ColorDreams&, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "Color Dreams", the infobox: the solder pads.
  return cartridge.mirroring;
}

bool irqAsserted(const ColorDreams&) noexcept {
  return false;
}

std::int16_t audioLevel(const ColorDreams&) noexcept {
  return 0;
}

}  // namespace neasant
