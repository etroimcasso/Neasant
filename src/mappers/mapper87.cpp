#include "neasant/mappers/mapper87.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The CHR ROM's banks of 8 KB; one, two or four, boardFor having refused anything else.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The byte a read of $8000-$FFFF answers: the ROM unbanked, the 16 KB board's repeated by the
// address line it leaves unconnected (NESdev wiki, "INES Mapper 087", Banks: "if 16 KB PRG ROM
// used, then this is the same as $C000-$FFFF").
std::uint8_t romByte(const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[address & (cartridge.prgRom.size() - 1)];
}

}  // namespace

bool cpuCycle(Mapper87& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    // NESdev wiki, "INES Mapper 087", Banks: the PRG ROM is fixed; a write there lands nowhere.
    if (pins.write) return true;
    pins.data = romByte(cartridge, address);
    return true;
  }
  // The infobox: "PRG RAM capacity None", "Bus conflicts No". Reads of the window, and every
  // address below it, are nobody's; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  if (address < 0x6000 || !pins.write) return false;
  // Bank Select ($6000-$7FFF): "xxxx xxLH", "H = High CHR bit", "L = Low CHR bit"; the lead:
  // "All games with this mapper are emulated as the 32k variant", the bank holding the bits the
  // ROM has banks for.
  const std::uint8_t data = pins.data;
  board.chrBank = static_cast<std::uint8_t>(((data & 0x01) << 1 | ((data >> 1) & 0x01)) &
                                            boards::bankMask(chrBankCount(cartridge)));
  return true;
}

bool ppuAccess(Mapper87& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "INES Mapper 087", the infobox: "Fixed H or V, controlled by solder pads";
  // "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // Banks: "PPU $0000-$1FFF: 8 KB switchable CHR ROM bank". A write to the ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam,
                    std::size_t{board.chrBank} * 8192 + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Mapper87&, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "INES Mapper 087", the infobox: solder pads.
  return cartridge.mirroring;
}

bool irqAsserted(const Mapper87&) noexcept {
  return false;
}

std::int16_t audioLevel(const Mapper87&) noexcept {
  return 0;
}

}  // namespace neasant
