#include "neasant/mappers/tc0190.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

bool cpuCycle(Tc0190& board, const Cartridge& cartridge, CpuPins& pins, std::span<std::uint8_t>) {
  // The page lists no $6000 window: the 8 KB an iNES header infers is carried and decoded by
  // nothing, and nothing below $8000 is the board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.write) {
    // Disch's notes, PRG Setup: "$8000 | $8001 | { -2} | { -1}" over $8000 to $E000.
    const std::size_t banks = cartridge.prgRom.size() / 8192;
    std::size_t bank = 0;
    switch ((address >> 13) & 3u) {
      case 0:
        bank = board.prgBanks[0];
        break;
      case 1:
        bank = board.prgBanks[1];
        break;
      case 2:
        bank = banks - 2;
        break;
      default:
        bank = banks - 1;
        break;
    }
    pins.data = cartridge.prgRom[(bank & (banks - 1)) * 8192 + (address & 0x1FFFu)];
    return true;
  }
  // Disch's notes: "Range,Mask: $8000-BFFF, $A003". A write to $C000-$FFFF is the ROM's and
  // lands nowhere.
  if ((address & 0x4000u) != 0) return true;
  const unsigned data = pins.data;
  const std::size_t index = ((address >> 13) & 1u) << 2 | (address & 3u);
  switch (index) {
    case 0:
      // "$8000 [.MPP PPPP] M = Mirroring (0=Vert, 1=Horz) P = PRG Reg 0 (8k @ $8000)".
      board.prgBanks[0] = static_cast<std::uint8_t>(data & 0x3Fu);
      board.horizontalMirroring = (data & 0x40u) != 0;
      break;
    case 1:
      // "$8001 [..PP PPPP] PRG Reg 1 (8k @ $A000)".
      board.prgBanks[1] = static_cast<std::uint8_t>(data & 0x3Fu);
      break;
    default:
      // "$8002 [CCCC CCCC] CHR Reg 0 (2k @ $0000)", "$8003 … CHR Reg 1 (2k @ $0800)", "$A000 …
      // CHR Reg 2 (1k @ $1000)" through "$A003 … CHR Reg 5 (1k @ $1C00)".
      board.chrBanks[index - 2] = static_cast<std::uint8_t>(data);
      break;
  }
  return true;
}

bool ppuAccess(Tc0190& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Disch's notes, CHR Setup: "$8002 | $8003 | $A000 | $A001 | $A002 | $A003" over $0000 (2 KB),
  // $0800 (2 KB), $1000, $1400, $1800, $1C00; the note on the 2 KB banks: "the value written for
  // the two 2 KiB CHR banks do not drop the LSB", "the MSB of the register is implemented",
  // "The four 1 KiB CHR banks are limited to the first 256 KiB of CHR".
  std::size_t offset = 0;
  if (address < 0x1000) {
    const std::size_t banks = cartridge.chrRom.size() / 2048;
    const std::size_t bank = board.chrBanks[address >> 11] & (banks - 1);
    offset = bank * 2048 + (address & 0x7FFu);
  } else {
    const std::size_t banks = cartridge.chrRom.size() / 1024;
    const std::size_t bank = board.chrBanks[2 + ((address >> 10) & 3u)] & (banks - 1);
    offset = bank * 1024 + (address & 0x3FFu);
  }
  boards::accessChr(cartridge, pins, chrRam, offset);
  return true;
}

Mirroring mirroring(const Tc0190& board, const Cartridge&) noexcept {
  // Registers: "M = Mirroring (0=Vert, 1=Horz)".
  return board.horizontalMirroring ? Mirroring::Horizontal : Mirroring::Vertical;
}

bool irqAsserted(const Tc0190&) noexcept {
  return false;
}

std::int16_t audioLevel(const Tc0190&) noexcept {
  return 0;
}

}  // namespace neasant
