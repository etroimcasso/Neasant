#include "neasant/mappers/namco175.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// Which chip the board is, read off the cartridge at every call (NESdev wiki, "NES 2.0
// submappers", 210: "0 Namco 175 if the header specifies PRG RAM or if the battery flag is set
// in a NES 1.0 header; Namco 340 otherwise", "1 N175", "2 N340"; "INES Mapper 210", Notes).
bool isNamco175(const Cartridge& cartridge) noexcept {
  if (cartridge.submapper == 1) return true;
  if (cartridge.submapper == 2) return false;
  return cartridge.battery ||
         (cartridge.header.format == HeaderFormat::Nes2 && cartridge.prgRamBytes != 0);
}

// The 8 KB bank a read of $8000-$FFFF reaches (NESdev wiki, "INES Mapper 210", Banks): the three
// selects at $8000, $A000 and $C000 and the ROM's last bank at $E000, a bank above the ROM's
// count wrapping ("Mirroring", Memory Mirroring).
std::size_t prgBank(const Namco175& board, const Cartridge& cartridge,
                    std::size_t address) noexcept {
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  const std::size_t window = (address >> 13) & 3u;
  if (window == 3) return banks - 1;
  return board.prgBanks[window] & boards::bankMask(banks);
}

// A write to $8000-$FFFF lands by the address's bits 15-11 (NESdev wiki, "INES Mapper 210",
// Registers: "Each register occupies a range of $800 bytes"; CHR Select; External PRG RAM
// enable; PRG Select 1, 2 and 3). The ranges no register occupies take the write and change
// nothing.
void writeRegister(Namco175& board, const Cartridge& cartridge, std::size_t address,
                   std::uint8_t value) noexcept {
  const std::size_t group = (address - 0x8000u) >> 11;
  if (group < board.chrBanks.size()) {
    board.chrBanks[group] = value;
    return;
  }
  switch (group) {
    case 8:
      if (isNamco175(cartridge)) board.prgRamEnabled = (value & 0x01u) != 0;
      break;
    case 12:
      board.prgBanks[0] = static_cast<std::uint8_t>(value & 0x3Fu);
      board.arrangement = static_cast<std::uint8_t>(value >> 6);
      break;
    case 13:
      board.prgBanks[1] = static_cast<std::uint8_t>(value & 0x3Fu);
      break;
    case 14:
      board.prgBanks[2] = static_cast<std::uint8_t>(value & 0x3Fu);
      break;
    default:
      break;
  }
}

}  // namespace

bool cpuCycle(Namco175& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // A write to the ROM changes nothing in it.
      writeRegister(board, cartridge, address, pins.data);
    } else {
      pins.data =
          cartridge.prgRom[prgBank(board, cartridge, address) * 8192 + (address & 0x1FFFu)];
    }
    return true;
  }
  // NESdev wiki, "INES Mapper 210", Banks: "PRG RAM bank, mirrored if smaller than 8 KB (Namco
  // 175 only)"; External PRG RAM enable. A disabled window, and the 340's, is nobody's.
  if (address >= 0x6000 && isNamco175(cartridge) && !prgRam.empty() && board.prgRamEnabled) {
    boards::accessPrgRam(pins, prgRam, address - 0x6000);
    return true;
  }
  return false;
}

bool ppuAccess(Namco175& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 210", CHR Select and its table; "Cartridge connector", CIRAM A10
  // and /CE. A write to the ROM changes nothing.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  const std::size_t bank =
      board.chrBanks[address >> 10] & boards::bankMask(cartridge.chrRom.size() / 1024);
  boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const Namco175& board, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "INES Mapper 210", PRG Select 1: "0: One-screen A 1: Vertical 2: One-screen B
  // 3: Horizontal"; the 175's infobox: "H or V fixed".
  if (isNamco175(cartridge)) return cartridge.mirroring;
  switch (board.arrangement & 3u) {
    case 0:
      return Mirroring::SingleScreenLower;
    case 1:
      return Mirroring::Vertical;
    case 2:
      return Mirroring::SingleScreenUpper;
    default:
      return Mirroring::Horizontal;
  }
}

bool irqAsserted(const Namco175&) noexcept {
  return false;
}

std::int16_t audioLevel(const Namco175&) noexcept {
  return 0;
}

}  // namespace neasant
