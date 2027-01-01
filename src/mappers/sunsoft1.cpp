#include "neasant/mappers/sunsoft1.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The CHR ROM's banks of 4 KB; two, four or eight, boardFor having refused anything else.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 4096;
}

// The byte a read of $8000-$FFFF answers: the ROM unbanked, the 16 KB board's repeated by the
// address line it leaves unconnected.
std::uint8_t romByte(const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[address & (cartridge.prgRom.size() - 1)];
}

// The 4 KB CHR ROM bank over the window holding `address`: the lower field below $1000, and
// above it the upper field with bit 2 held high, each reduced to the lines the ROM has (NESdev
// wiki, "INES Mapper 184", Register: "only banks 4-7 selectable"; the lead: a 74174 holding the
// fields and a 74157 selecting between them by PPU A12, its upper-window A14 input tied high).
std::size_t chrBankAt(const Sunsoft1& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t mask = boards::bankMask(chrBankCount(cartridge));
  if ((address & 0x1000) == 0) return std::size_t{board.lowerBank} & mask;
  return (std::size_t{0x04} | board.upperBank) & mask;
}

}  // namespace

bool cpuCycle(Sunsoft1& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    // The PRG ROM is fixed; a write there lands nowhere.
    if (pins.write) return true;
    pins.data = romByte(cartridge, address);
    return true;
  }
  // NESdev wiki, "INES Mapper 184", Register: "This mapper precludes iNES-default RAM because the
  // register is mapped into $6000-7FFF". Reads of the window, and every address below it, are
  // nobody's; the 8 KB an iNES header infers is carried in the cartridge and decoded by nothing.
  if (address < 0x6000 || !pins.write) return false;
  // Register: ".1HH .LLL". No ROM answers here, so the data lines are taken whole; bits 7, 6
  // and 3 are dropped.
  const std::uint8_t data = pins.data;
  board.lowerBank = static_cast<std::uint8_t>(data & 0x07);
  board.upperBank = static_cast<std::uint8_t>((data >> 4) & 0x03);
  return true;
}

bool ppuAccess(Sunsoft1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "INES Mapper 184", the lead: the parts list switches no nametable, so the
  // arrangement is the board's wiring; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // Register: a 4 KB bank over each pattern-table window. A write to the ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam,
                    chrBankAt(board, cartridge, address) * 4096 + (address & 0x0FFF));
  return true;
}

Mirroring mirroring(const Sunsoft1&, const Cartridge& cartridge) noexcept {
  return cartridge.mirroring;
}

bool irqAsserted(const Sunsoft1&) noexcept {
  return false;
}

std::int16_t audioLevel(const Sunsoft1&) noexcept {
  return 0;
}

}  // namespace neasant
