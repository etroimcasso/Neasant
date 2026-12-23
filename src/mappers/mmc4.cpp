#include "neasant/mappers/mmc4.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The PRG ROM's banks of 16 KB; a power of two, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

// The byte a read of $8000-$FFFF answers: the register's 16 KB bank at $8000-$BFFF,
// wrapped at the ROM's end, and the ROM's last bank at $C000-$FFFF (NESdev wiki, "MMC4",
// Banks; "Mirroring", Memory Mirroring).
std::uint8_t prgByte(const Mmc4& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t banks = prgBankCount(cartridge);
  const std::size_t bank = address < 0xC000
                               ? std::size_t{board.prgBank} & boards::bankMask(banks)
                               : banks - 1;
  return cartridge.prgRom[bank * 16384 + (address & 0x3FFF)];
}

// The offset into the CHR a pattern-table address reaches: the 4 KB bank the table's
// latch selects from its two registers, wrapped at the ROM's end (NESdev wiki, "MMC4",
// Banks; "MMC2", CHR banking; "Mirroring", Memory Mirroring).
std::size_t chrOffset(const Mmc4& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t table = (address >> 12) & 1;
  const std::size_t bank = std::size_t{board.chrBank[table][board.latch[table] ? 1 : 0]} &
                           boards::bankMask(cartridge.chrRom.size() / 4096);
  return bank * 4096 + (address & 0x0FFF);
}

// The latch a read of `address` moves, after the byte is answered: latch 0 on any of
// $0FD8-$0FDF ($FD) or $0FE8-$0FEF ($FE), latch 1 on any of $1FD8-$1FDF ($FD) or
// $1FE8-$1FEF ($FE), every row of a trigger tile in both tables (NESdev wiki, "MMC4",
// Banks: the four ranges; "MMC2", Variants: the MMC4 "suppresses the different banking
// behavior of the left pattern table"; "MMC2", CHR banking: the latch is updated after
// the fetch).
void moveLatch(Mmc4& board, std::size_t address) noexcept {
  switch (address & 0x1FF8) {
    case 0x0FD8:
      board.latch[0] = false;
      break;
    case 0x0FE8:
      board.latch[0] = true;
      break;
    case 0x1FD8:
      board.latch[1] = false;
      break;
    case 0x1FE8:
      board.latch[1] = true;
      break;
    default:
      break;
  }
}

}  // namespace

bool cpuCycle(Mmc4& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // NESdev wiki, "MMC4", Registers: the PRG ROM bank select at $A000-$AFFF holds four
      // bits and the other five registers are the MMC2's ("MMC2", Registers): each CHR ROM
      // bank select at $B000-$EFFF five bits, the mirroring register at $F000-$FFFF one;
      // no register is at $8000-$9FFF, and the ROM is not written.
      switch (address >> 12) {
        case 0xA:
          board.prgBank = static_cast<std::uint8_t>(pins.data & 0x0F);
          break;
        case 0xB:
          board.chrBank[0][0] = static_cast<std::uint8_t>(pins.data & 0x1F);
          break;
        case 0xC:
          board.chrBank[0][1] = static_cast<std::uint8_t>(pins.data & 0x1F);
          break;
        case 0xD:
          board.chrBank[1][0] = static_cast<std::uint8_t>(pins.data & 0x1F);
          break;
        case 0xE:
          board.chrBank[1][1] = static_cast<std::uint8_t>(pins.data & 0x1F);
          break;
        case 0xF:
          board.horizontal = (pins.data & 0x01) != 0;
          break;
        default:
          break;
      }
      return true;
    }
    pins.data = prgByte(board, cartridge, address);
    return true;
  }
  // NESdev wiki, "MMC4", Banks: an 8 KB fixed PRG RAM bank at $6000-$7FFF, where the
  // cartridge carries one.
  if (address >= 0x6000 && !prgRam.empty()) {
    boards::accessPrgRam(pins, prgRam, address & 0x1FFF);
    return true;
  }
  return false;
}

bool ppuAccess(Mmc4& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "MMC4", Registers; "MMC2", Mirroring: the register's bit on CIRAM A10.
  boards::driveCiram(pins, mirroring(board, cartridge));
  if (address >= 0x2000) return false;
  // NESdev wiki, "MMC4", Banks: two 4 KB banks over each pattern table, the latch
  // choosing; a write to CHR ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam, chrOffset(board, cartridge, address));
  // NESdev wiki, "MMC4", Banks; "MMC2", CHR banking: a PPU read of a trigger address
  // moves the latch after the byte is fetched, so the byte answered is the old bank's;
  // an address alone or a write moves nothing.
  if (pins.read) moveLatch(board, address);
  return true;
}

Mirroring mirroring(const Mmc4& board, const Cartridge&) noexcept {
  // NESdev wiki, "MMC4", Registers; "MMC2", Mirroring.
  return board.horizontal ? Mirroring::Horizontal : Mirroring::Vertical;
}

bool irqAsserted(const Mmc4&) noexcept {
  return false;
}

std::int16_t audioLevel(const Mmc4&) noexcept {
  return 0;
}

}  // namespace neasant
