#include "neasant/mappers/g101.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// Whether the cartridge is Major League's board (NESdev wiki, "NES 2.0 submappers", 032: "1
// Major League CIRAM A10 is tied high (fixed one-screen mirroring) and PRG banking style is
// fixed as 8+8+16F"; "INES Mapper 032", Notes), read at each call.
bool majorLeague(const Cartridge& cartridge) noexcept {
  return cartridge.submapper == 1;
}

}  // namespace

bool cpuCycle(G101& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.romSelect()) {
    // The chip decodes no $6000 window (Banks); the board's RAM answers $6000-$7FFF on its
    // own whenever the cartridge carries it, as Image Fight's map buffer there requires.
    if (address < 0x6000 || cartridge.prgRamBytes == 0) return false;
    boards::accessPrgRam(pins, prgRam, address - 0x6000);
    return true;
  }
  if (!pins.write) {
    // Banks: "CPU $8000-$9FFF (or $C000-$DFFF): 8 KiB switchable PRG ROM bank", "CPU
    // $A000-$BFFF: 8 KiB switchable PRG ROM bank", "CPU $C000-$DFFF (or $8000-$9FFF): 8 KiB PRG
    // ROM bank, fixed to the second-to-last bank", "CPU $E000-$FFFF: 8 KiB PRG ROM bank, fixed
    // to the last bank"; Mirroring Control, PRG Mode: "When 'P' is set: the 8 KiB page at $8000
    // is fixed to the second-to-last 8 KiB in the ROM; the 8 KiB page at $C000 is controlled by
    // the $800x register".
    const std::size_t banks = cartridge.prgRom.size() / 8192;
    std::size_t bank = 0;
    switch ((address >> 13) & 3u) {
      case 0:
        bank = board.prgMode ? banks - 2 : board.prgBanks[0];
        break;
      case 1:
        bank = board.prgBanks[1];
        break;
      case 2:
        bank = board.prgMode ? board.prgBanks[0] : banks - 2;
        break;
      default:
        bank = banks - 1;
        break;
    }
    pins.data = cartridge.prgRom[(bank & (banks - 1)) * 8192 + (address & 0x1FFFu)];
    return true;
  }
  // Registers, selected by address bits 15-12, each section's "Mask: $F000" or "Mask: $F007".
  const unsigned data = pins.data;
  switch ((address >> 12) & 0xFu) {
    case 0x8:
      // PRG Select 0: "...P PPPP Select 8 KB PRG ROM at $8000-$9FFF or $C000-$DFFF".
      board.prgBanks[0] = static_cast<std::uint8_t>(data & 0x1Fu);
      break;
    case 0x9:
      // Mirroring Control, PRG Mode: ".... ..PM", "Mirroring (0: Vertical; 1: Horizontal)".
      // Notes: on Major League "the register at $9000 is entirely disabled: the game can only
      // request "PRG mode 0"".
      if (!majorLeague(cartridge)) {
        board.horizontalMirroring = (data & 0x01u) != 0;
        board.prgMode = (data & 0x02u) != 0;
      }
      break;
    case 0xA:
      // PRG Select 1: "...P PPPP Select 8 KB PRG ROM at $A000-$BFFF".
      board.prgBanks[1] = static_cast<std::uint8_t>(data & 0x1Fu);
      break;
    case 0xB:
      // CHR-ROM Bank Select: "Mask: $F007", "CCCC CCCC Select 1 KiB CHR bank".
      board.chrBanks[address & 7u] = static_cast<std::uint8_t>(data);
      break;
    default:
      // $C000-$FFFF: the page lists no register there; the write is the ROM's and lands
      // nowhere.
      break;
  }
  return true;
}

bool ppuAccess(G101& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // Mirroring Control; Notes; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks: eight "1 KiB switchable CHR bank" windows from $0000; CHR-ROM Bank Select's table,
  // $B000 for $0000-$03FF through $B007 for $1C00-$1FFF.
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  const std::size_t bank = board.chrBanks[address >> 10] & (banks - 1);
  boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const G101& board, const Cartridge& cartridge) noexcept {
  // Notes: on Major League "CIRAM A10 is tied to +5V on this game"; Mirroring Control:
  // "Mirroring (0: Vertical; 1: Horizontal)".
  if (majorLeague(cartridge)) return Mirroring::SingleScreenUpper;
  return board.horizontalMirroring ? Mirroring::Horizontal : Mirroring::Vertical;
}

bool irqAsserted(const G101&) noexcept {
  return false;
}

std::int16_t audioLevel(const G101&) noexcept {
  return 0;
}

}  // namespace neasant
