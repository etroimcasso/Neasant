#include "neasant/mappers/cprom.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The byte a read of $8000-$FFFF answers: the 32 KB of PRG ROM, not bankswitched (NESdev
// wiki, "CPROM", Overview).
std::uint8_t romByte(const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[address & 0x7FFF];
}

}  // namespace

bool cpuCycle(Cprom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "CPROM", Registers: any write to $8000-$FFFF loads the register, bits
      // 1-0 the page at $1000-$1FFF; Overview: subject to bus conflicts, so the register
      // takes the AND of the data lines and the ROM's byte at the written address;
      // "74161", Latch Implementation. The four pages are always present, so the two bits
      // are kept whole.
      const std::uint8_t driven =
          boards::latchedByte(pins, romByte(cartridge, address), true);
      board.chrBank = static_cast<std::uint8_t>(driven & 0x03);
      return true;
    }
    pins.data = romByte(cartridge, address);
    return true;
  }
  // NESdev wiki, "CPROM", Overview: PRG RAM None; the window at $6000-$7FFF is nobody's,
  // and the 8 KB an iNES header infers is carried in the cartridge and decoded by nothing.
  return false;
}

bool ppuAccess(Cprom& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "CPROM", Overview: "Nametable mirroring: Vertical".
  boards::driveCiram(pins, Mirroring::Vertical);
  if (address >= 0x2000) return false;
  // NESdev wiki, "CPROM", Banks: the first 4 KB page fixed at $0000-$0FFF, the register's
  // page at $1000-$1FFF. The cartridge carries the RAM and no ROM, so the RAM answers.
  const std::size_t offset = address < 0x1000
                                 ? (address & 0x0FFF)
                                 : std::size_t{board.chrBank} * 4096 + (address & 0x0FFF);
  boards::accessChr(cartridge, pins, chrRam, offset);
  return true;
}

Mirroring mirroring(const Cprom&, const Cartridge&) noexcept {
  // NESdev wiki, "CPROM", Overview: "Nametable mirroring: Vertical".
  return Mirroring::Vertical;
}

bool irqAsserted(const Cprom&) noexcept {
  return false;
}

std::int16_t audioLevel(const Cprom&) noexcept {
  return 0;
}

}  // namespace neasant
