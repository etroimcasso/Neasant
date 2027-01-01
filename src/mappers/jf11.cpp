#include "neasant/mappers/jf11.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The PRG ROM's banks of 32 KB; a power of two, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 32768;
}

// The CHR ROM's banks of 8 KB.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The byte a read of $8000-$FFFF answers: the register's 32 KB bank (NESdev wiki, "INES Mapper
// 140", Disch's notes: "P = Selects 32k PRG @ $8000").
std::uint8_t romByte(const Jf11& board, const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[std::size_t{board.prgBank} * 32768 + (address & 0x7FFF)];
}

}  // namespace

bool cpuCycle(Jf11& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    // NESdev wiki, "INES Mapper 140", the lead: the writable port is at $6000-$7FFF; a write to
    // the ROM lands nowhere.
    if (pins.write) return true;
    pins.data = romByte(board, cartridge, address);
    return true;
  }
  // Disch's notes: "Regs lie at $6000-7FFF, so there's no SRAM". Reads of the window, and every
  // address below it, are nobody's; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  if (address < 0x6000 || !pins.write) return false;
  // Disch's notes: "$6000-7FFF: [..PP CCCC]"; no ROM answers there, so the data lines are taken
  // whole. Each field holds the bits its ROM has banks for.
  const std::uint8_t data = pins.data;
  board.prgBank = static_cast<std::uint8_t>(((data >> 4) & 0x03) &
                                            boards::bankMask(prgBankCount(cartridge)));
  board.chrBank =
      static_cast<std::uint8_t>(data & 0x0F & boards::bankMask(chrBankCount(cartridge)));
  return true;
}

bool ppuAccess(Jf11& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "INES Mapper 140", the lead: "much like GNROM"; "GxROM", Solder pad config;
  // "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // Disch's notes: "C = Selects 8k CHR @ $0000". A write to the ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam,
                    std::size_t{board.chrBank} * 8192 + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Jf11&, const Cartridge& cartridge) noexcept {
  return cartridge.mirroring;
}

bool irqAsserted(const Jf11&) noexcept {
  return false;
}

std::int16_t audioLevel(const Jf11&) noexcept {
  return 0;
}

}  // namespace neasant
