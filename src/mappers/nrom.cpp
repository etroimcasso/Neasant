#include "neasant/mappers/nrom.h"

#include "pins.h"

namespace neasant {

bool cpuCycle(Nrom&, const Cartridge& cartridge, CpuPins& pins, std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    // NESdev wiki, "NROM", Registers: no mapping logic, so a write to the ROM changes nothing.
    if (pins.write) return true;
    // NESdev wiki, "NROM", Banks.
    pins.data = cartridge.prgRom[address & (cartridge.prgRom.size() - 1)];
    return true;
  }
  if (address >= 0x6000 && !prgRam.empty()) {
    // NESdev wiki, "NROM", Banks.
    boards::accessPrgRam(pins, prgRam, address - 0x6000);
    return true;
  }
  return false;
}

bool ppuAccess(Nrom&, const Cartridge& cartridge, PpuPins& pins, std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // The arrangement the cartridge's solder pad fixes (NESdev wiki, "NROM").
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // NESdev wiki, "NROM", Banks.
  boards::accessChr(cartridge, pins, chrRam, address & 0x1FFF);
  return true;
}

Mirroring mirroring(const Nrom&, const Cartridge& cartridge) noexcept {
  return cartridge.mirroring;
}

bool irqAsserted(const Nrom&) noexcept {
  return false;
}

std::int16_t audioLevel(const Nrom&) noexcept {
  return 0;
}

}  // namespace neasant
