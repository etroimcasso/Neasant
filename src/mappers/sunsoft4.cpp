#include "neasant/mappers/sunsoft4.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace neasant {

bool cpuCycle(Sunsoft4& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "INES Mapper 068", the registers by address bits 14-12: $8000-$BFFF the
      // four CHR pattern-table banks, $C000 and $D000 the nametable banks ("Only D6-D0 are
      // used"), $E000 the nametable control (bits 1-0 and 4), $F000 the PRG bank ("...E
      // BBBB").
      const std::uint8_t data = pins.data;
      switch ((address >> 12) & 7u) {
        case 0:
        case 1:
        case 2:
        case 3:
          board.chrBanks[(address >> 12) & 3u] = data;
          break;
        case 4:
        case 5:
          board.nametableBanks[(address >> 12) & 1u] = static_cast<std::uint8_t>(data & 0x7F);
          break;
        case 6:
          board.nametableControl = static_cast<std::uint8_t>(data & 0x13);
          break;
        default:
          board.prgBank = static_cast<std::uint8_t>(data & 0x1F);
          break;
      }
      return true;
    }
    // Banks: "CPU $8000-$BFFF: 16 KiB switchable PRG ROM bank", "CPU $C000-$FFFF: 16 KiB PRG
    // ROM bank, fixed to the last internal bank"; PRG-ROM bank, bits 3-0.
    const std::vector<std::uint8_t>& rom = cartridge.prgRom;
    const std::size_t offset = (address & 0x4000) != 0
                                   ? rom.size() - 16384 + (address & 0x3FFF)
                                   : (board.prgBank & 0x0Fu) * std::size_t{16384} +
                                         (address & 0x3FFF);
    pins.data = rom[offset & (rom.size() - 1)];
    return true;
  }
  // Banks: "CPU $6000-$7FFF: 8 KiB PRG RAM bank"; PRG-ROM bank, bit 4 "1:Enable PRG RAM";
  // $6000-$7FFF: Licensing IC: "While WRAM is disabled, reads from $6000-$7FFF return open bus
  // for all games."
  if (address < 0x6000 || (board.prgBank & 0x10) == 0 || prgRam.empty()) return false;
  boards::accessPrgRam(pins, prgRam, address & 0x1FFF);
  return true;
}

bool ppuAccess(Sunsoft4& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 068", Nametable control: bits 1-0 the arrangement, which
  // "works the same way in both CIRAM and CHR-ROM modes"; "Cartridge connector", CIRAM A10 and
  // /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  const std::size_t chrMask = cartridge.chrRom.size() - 1;
  if (address < 0x2000) {
    // Banks: four "2 KiB switchable CHR bank" windows; CHR Pattern Table ROM bank 0 to 3.
    const std::size_t offset =
        board.chrBanks[address >> 11] * std::size_t{2048} + (address & 0x7FF);
    boards::accessChr(cartridge, pins, chrRam, offset & chrMask);
    return true;
  }
  if ((board.nametableControl & 0x10) == 0) return false;
  // Nametable control, bit 4 "1 = CHR-ROM (Uses ROM bank selection registers $C000,
  // $D000.)"; CHR Nametable ROM bank 0 and 1: the bank for CIRAM $000-$3FF and for CIRAM
  // $400-$7FF, "D7 is ignored and treated as 1". The ROM stands wherever the console's RAM
  // would, $3000-$3FFF as $2000-$2FFF.
  pins.ciramEnable = false;
  const std::size_t bank = board.nametableBanks[pins.ciramA10 ? 1 : 0] | 0x80u;
  if (pins.read) pins.data = cartridge.chrRom[(bank * 1024 + (address & 0x3FF)) & chrMask];
  return true;
}

Mirroring mirroring(const Sunsoft4& board, const Cartridge&) noexcept {
  // NESdev wiki, "INES Mapper 068", Nametable Mirroring Behavior: %00 "Low NT, High NT, Low NT,
  // High NT", CIRAM A10 from PPU A10; %01 "Low NT, Low NT, High NT, High NT", from PPU A11;
  // %10 and %11 the two single screens.
  switch (board.nametableControl & 3u) {
    case 0:
      return Mirroring::Vertical;
    case 1:
      return Mirroring::Horizontal;
    case 2:
      return Mirroring::SingleScreenLower;
    default:
      return Mirroring::SingleScreenUpper;
  }
}

bool irqAsserted(const Sunsoft4&) noexcept {
  return false;
}

std::int16_t audioLevel(const Sunsoft4&) noexcept {
  return 0;
}

}  // namespace neasant
