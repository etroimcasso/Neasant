#include "neasant/mappers/x1_005.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// A write to the register page (NESdev wiki, "Taito X1-005", Registers: "All registers exist at
// $7EFx and mirrored at $7E7x because the CPU A7 line is ignored"): address bits 3-0 name the
// register. The infobox has no bus conflicts, so the data lines are taken whole.
void writeRegister(X1005& board, std::size_t address, std::uint8_t value) noexcept {
  const std::size_t index = address & 0x0Fu;
  switch (index) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
      // CHR bankings ($7EF0-$7EF5): "CCCC CCCc", the byte kept whole; the 2 KB registers drop
      // bit 0 at the access.
      board.chrBanks[index] = value;
      break;
    case 6:
      // Nametable arrangement ($7EF6): ".... ...M".
      board.verticalMirroring = (value & 0x01u) != 0;
      break;
    case 7:
      // Notes: the $7EF7 register "doesn't seem to do anything"; Nametable arrangement: "This
      // register is not mirrored at $7EF7".
      break;
    case 8:
    case 9:
      // Internal RAM permission ($7EF8): "Writing $A3 here enables reading and writing to
      // internal RAM, other values disable"; "This register is mirrored at $7EF9".
      board.ramEnabled = value == 0xA3u;
      break;
    default:
      // PRG bankings ($7EFA, $7EFC, $7EFE): "..PP PPPP"; "$7EFB is the mirror of $7EFA, $7EFD is
      // $7EFC's, so on".
      board.prgBanks[(index - 0x0Au) >> 1] = static_cast<std::uint8_t>(value & 0x3Fu);
      break;
  }
}

// The byte of PRG ROM a read of $8000-$FFFF reaches (Memory map): the three selected 8 KB banks
// and the ROM's last fixed at $E000-$FFFF. A bank past the ROM's end repeats an earlier one
// ("Mirroring", Memory Mirroring).
std::uint8_t prgByte(const X1005& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  const std::size_t window = (address >> 13) & 3u;
  const std::size_t bank = window < 3 ? board.prgBanks[window] : banks - 1;
  return cartridge.prgRom[(bank & boards::bankMask(banks)) * 8192 + (address & 0x1FFFu)];
}

// The board of mapper 207 ("INES Mapper 207", the lead: "the X1-005's CHR A17 output is
// connected to CIRAM A10").
bool wiresChrA17ToCiram(const Cartridge& cartridge) noexcept {
  return cartridge.mapper == 207;
}

// CIRAM A10 under mapper 207 for a PPU address: bit 7 of the CHR register the chip's CHR decode
// selects with address bit 13 not read, the 2 KB register by A11 with A12 clear and the 1 KB
// register by A11-A10 with A12 set; a register's bit 7 is the chip's CHR A17 ("INES Mapper 207",
// Registers and Mirroring: $2000-$27FF from $7EF0 and $2800-$2FFF from $7EF1, "Mirroring bit of
// appropriate reg selects NTA or NTB"; "Taito X1-005", CHR bankings).
bool chrA17At(const X1005& board, std::size_t address) noexcept {
  const std::uint8_t reg = (address & 0x1000u) == 0 ? board.chrBanks[(address >> 11) & 1u]
                                                    : board.chrBanks[2 + ((address >> 10) & 3u)];
  return (reg & 0x80u) != 0;
}

}  // namespace

bool cpuCycle(X1005& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    // A write to the ROM changes nothing in it; the registers are below $8000.
    if (!pins.write) pins.data = prgByte(board, cartridge, address);
    return true;
  }
  // Registers: "$7EFx and mirrored at $7E7x"; "All registers are write-only", and Notes: a read
  // of $7EF7 "returns open-bus".
  if ((address & 0xFF70u) == 0x7E70u) {
    if (!pins.write) return false;
    writeRegister(board, address, pins.data);
    return true;
  }
  // Memory map: "CPU $7F00-$7F7F: 128 B internal RAM; CPU $7F80-$7FFF: Mirror of $7F00-$7F7F",
  // open to reads and writes while the enable holds $A3.
  if ((address & 0xFF00u) == 0x7F00u && board.ramEnabled) {
    std::uint8_t& byte = prgRam[address & 0x7Fu];
    if (pins.write) {
      byte = pins.data;
    } else {
      pins.data = byte;
    }
    return true;
  }
  return false;
}

bool ppuAccess(X1005& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // "Cartridge connector", CIRAM A10 and /CE. Under mapper 207 the board drives A10 from the
  // CHR register itself: the two bits spell arrangements whose kilobytes a Mirroring value does
  // not place (the top pair's bit set alone puts $2000 in the upper kilobyte).
  if (wiresChrA17ToCiram(cartridge)) {
    pins.ciramEnable = (address & 0x2000u) != 0;
    pins.ciramA10 = chrA17At(board, address);
  } else {
    boards::driveCiram(pins, mirroring(board, cartridge));
  }
  if (address >= 0x2000) return false;
  // Memory map: two 2 KB banks over $0000-$0FFF and four 1 KB banks over $1000-$1FFF; CHR
  // bankings: "Bit 0 of written bank number is ignored when switching 2K banks ($7EF0, $7EF1),
  // just like other common mappers like MMC3", so a 2 KB bank is the 1 KB banks the register
  // names with its bit 0 replaced by PPU A10.
  std::size_t bank = 0;
  if (address < 0x1000) {
    const std::uint8_t reg = board.chrBanks[address >> 11];
    bank = static_cast<std::size_t>(reg & 0xFEu) | ((address >> 10) & 1u);
  } else {
    bank = board.chrBanks[2 + ((address >> 10) & 3u)];
  }
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  boards::accessChr(cartridge, pins, chrRam,
                    (bank & boards::bankMask(banks)) * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const X1005& board, const Cartridge& cartridge) noexcept {
  // "INES Mapper 207", the lead: "1scA/1scB/H controllable mirroring". Both bits equal put every
  // nametable in one kilobyte, a single screen; one set splits the top pair from the bottom,
  // Horizontal whichever pair has which kilobyte ("Mirroring", Horizontal and Single-Screen).
  if (wiresChrA17ToCiram(cartridge)) {
    const bool top = (board.chrBanks[0] & 0x80u) != 0;
    const bool bottom = (board.chrBanks[1] & 0x80u) != 0;
    if (top != bottom) return Mirroring::Horizontal;
    return top ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
  }
  // Nametable arrangement: "0: vertical (A11); 1: horizontal (A10)". The page names each
  // arrangement by how the nametables lie; Mirroring names it by the mirroring it gives, so
  // CIRAM A10 from PPU A11 is Horizontal ("Mirroring", Horizontal and Vertical).
  return board.verticalMirroring ? Mirroring::Vertical : Mirroring::Horizontal;
}

bool irqAsserted(const X1005&) noexcept {
  return false;
}

std::int16_t audioLevel(const X1005&) noexcept {
  return 0;
}

}  // namespace neasant
