#include "neasant/mappers/axrom.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The PRG ROM's banks of 32 KB; a power of two, boardFor having refused anything else.
std::size_t bankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 32768;
}

// The byte a read of $8000-$FFFF answers: the register's 32 KB bank (NESdev wiki,
// "AxROM", Banks).
std::uint8_t romByte(const Axrom& board, const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[std::size_t{board.bank} * 32768 + (address & 0x7FFF)];
}

}  // namespace

bool cpuCycle(Axrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "AxROM", Registers: any write to $8000-$FFFF loads the register;
      // Hardware and Various notes: ANROM and AN1ROM disable the ROM during a write, AMROM
      // drives its byte onto the data lines with the CPU's, and AOROM is wired either way,
      // so the register takes the AND on a board with the conflict; "NES 2.0 submappers",
      // 007: submapper 1 is a board without the conflict, 2 a board with it, and under 0,
      // which cannot say which board the cartridge is, no conflict, as every retail game
      // runs on the console and two glitch with the AND. Bits 2-0 hold the bits the ROM
      // has banks for, bit 4 the nametable page (Registers).
      const std::uint8_t driven = boards::latchedByte(
          pins, romByte(board, cartridge, address),
          boards::conflictsBySubmapper(cartridge.submapper, false));
      board.bank = static_cast<std::uint8_t>(driven & boards::bankMask(bankCount(cartridge)));
      board.upperPage = (driven & 0x10) != 0;
      return true;
    }
    pins.data = romByte(board, cartridge, address);
    return true;
  }
  // NESdev wiki, "AxROM", the infobox and Overview: PRG RAM None; the window at
  // $6000-$7FFF is nobody's, and the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  return false;
}

bool ppuAccess(Axrom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "AxROM", Registers, bit 4; "Mirroring", Single-Screen: the register's
  // page on CIRAM A10.
  boards::driveCiram(pins, mirroring(board, cartridge));
  if (address >= 0x2000) return false;
  // NESdev wiki, "AxROM", Overview: 8 KB of CHR RAM, not bankswitched.
  boards::accessChr(cartridge, pins, chrRam, address & 0x1FFF);
  return true;
}

Mirroring mirroring(const Axrom& board, const Cartridge&) noexcept {
  // NESdev wiki, "AxROM", Registers, bit 4.
  return board.upperPage ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
}

bool irqAsserted(const Axrom&) noexcept {
  return false;
}

std::int16_t audioLevel(const Axrom&) noexcept {
  return 0;
}

}  // namespace neasant
