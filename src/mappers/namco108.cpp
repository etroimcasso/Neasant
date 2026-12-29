#include "neasant/mappers/namco108.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// Whether the cartridge carries four-screen nametable RAM: a mirroring of FourScreen, or the
// header's bit 3 of byte 6 with no mirroring named over it (NESdev wiki, "INES Mapper 206", the
// lead; "MMC3", Nametable arrangement: "identified through bit 3 of byte $06"). NAMCOT-3425
// refuses both in boardFor.
bool fourScreen(const Cartridge& cartridge) noexcept {
  return cartridge.mirroring == Mirroring::FourScreen || cartridge.alternativeNametables;
}

// The 8 KB bank a read of $8000-$FFFF reaches (NESdev wiki, "MMC3", PRG Banks, the table with
// bit 6 clear; "INES Mapper 206", the lead and Submappers): R6 at $8000, R7 at $A000, the
// second-last bank at $C000 and the last at $E000; under submapper 1 the address's bits 14-13,
// the ROM's four banks in order ("connect CPU A13 and CPU A14 directly to the PRG ROM"). A bank
// above the ROM's count wraps ("Mirroring", Memory Mirroring).
std::size_t prgBank(const Namco108& board, const Cartridge& cartridge,
                    std::size_t address) noexcept {
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  const std::size_t window = (address >> 13) & 3u;
  if (cartridge.submapper == 1) return window & boards::bankMask(banks);
  std::size_t bank = 0;
  switch (window) {
    case 0:
      bank = board.banks[6];
      break;
    case 1:
      bank = board.banks[7];
      break;
    case 2:
      bank = banks - 2;
      break;
    default:
      bank = banks - 1;
      break;
  }
  return bank & boards::bankMask(banks);
}

// The CHR bank register's value for an address's 1 KB slot, address bits 12-10 with A13 ignored
// (NESdev wiki, "MMC3", CHR Banks, the table with bit 7 clear; "INES Mapper 206", the lead):
// slots 0 and 1 read R0's pair, the odd slot the bank above the even, slots 2 and 3 R1's pair,
// and slots 4-7 R2-R5.
std::uint8_t chrRegister(const Namco108& board, std::size_t address) noexcept {
  const std::size_t slot = (address >> 10) & 7u;
  return slot < 4 ? static_cast<std::uint8_t>(board.banks[slot >> 1] | (slot & 1u))
                  : board.banks[slot - 2];
}

// The offset into the CHR ROM a pattern-table address reaches, by the board's wiring. On
// NAMCOT-3446 (mapper 76) the 2 KB slot is address bits 12-11 and its bank R2-R5 ("INES Mapper
// 076", Registers and CHR Setup; "INES Mapper 206", Variants: "inflating the 1KiB CHR banks to
// 2KiB and making the originally-2KiB banks inaccessible"). On mapper 88's board the slots of
// $1000-$1FFF take $40 into the bank, PPU A12 driving the ROM's A16, before the mask, so a ROM
// of 64 KB or less banks as the 108's own ("INES Mapper 088": "mask the 1 KiB CHR-ROM bank
// output from the mapper by ANDing with $3F, and then OR it with $40 for Namco 108 registers 2,
// 3, 4, and 5"). Otherwise the 108's 1 KB slots. A bank above the ROM's count wraps
// ("Mirroring", Memory Mirroring).
std::size_t chrOffset(const Namco108& board, const Cartridge& cartridge,
                      std::size_t address) noexcept {
  if (cartridge.mapper == 76) {
    const std::size_t slot = (address >> 11) & 3u;
    const std::size_t bank =
        board.banks[2 + slot] & boards::bankMask(cartridge.chrRom.size() / 2048);
    return bank * 2048 + (address & 0x7FFu);
  }
  std::size_t bank = chrRegister(board, address);
  if (cartridge.mapper == 88 && (address & 0x1000u) != 0) bank |= 0x40u;
  return (bank & boards::bankMask(cartridge.chrRom.size() / 1024)) * 1024 + (address & 0x3FFu);
}

}  // namespace

bool cpuCycle(Namco108& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "INES Mapper 206", the infobox: "PRG RAM capacity None"; $6000-$7FFF and
  // below are nobody's.
  if (!pins.romSelect()) return false;
  if (!pins.write) {
    pins.data =
        cartridge.prgRom[prgBank(board, cartridge, address) * 8192 + (address & 0x1FFFu)];
    return true;
  }
  // NESdev wiki, "INES Mapper 206", Registers: "Register mask: $E001"; "There are no control
  // registers in the $A000-$FFFF range". A write to the ROM changes nothing in it.
  if (address >= 0xA000) return true;
  if ((address & 1u) == 0) {
    // Bank select: bits 2-0 alone.
    board.bankSelect = static_cast<std::uint8_t>(pins.data & 0x07u);
    return true;
  }
  // Bank data: bits 5-1 for R0 and R1, bits 5-0 for R2-R5, bits 3-0 for R6 and R7.
  switch (board.bankSelect) {
    case 0:
    case 1:
      board.banks[board.bankSelect] = static_cast<std::uint8_t>(pins.data & 0x3Eu);
      break;
    case 6:
    case 7:
      board.banks[board.bankSelect] = static_cast<std::uint8_t>(pins.data & 0x0Fu);
      break;
    default:
      board.banks[board.bankSelect] = static_cast<std::uint8_t>(pins.data & 0x3Fu);
      break;
  }
  return true;
}

bool ppuAccess(Namco108& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  const bool nametables = address >= 0x2000;
  if (fourScreen(cartridge)) {
    // NESdev wiki, "TxROM", Various notes: the console's VRAM always disabled and the board's
    // 4 KB answering, $3000-$3EFF repeating $2000-$2EFF.
    pins.ciramEnable = false;
    pins.ciramA10 = false;
    if (nametables) {
      std::uint8_t& byte = board.fourScreenRam[address & 0xFFFu];
      if (pins.write) {
        byte = pins.data;
      } else if (pins.read) {
        pins.data = byte;
      }
      return true;
    }
  } else if (cartridge.mapper == 95) {
    // NESdev wiki, "INES Mapper 095", Bank data and the pseudocode: "ciram_addr =
    // ((namco108_chrmap(ppu_addr&0x1FFF)>>15)<<10)", CHR A15 being bit 5 of the register for
    // the address's slot, A13 ignored.
    pins.ciramEnable = nametables;
    pins.ciramA10 = (chrRegister(board, address) & 0x20u) != 0;
    if (nametables) return false;
  } else {
    // NESdev wiki, "INES Mapper 206", the infobox: "Fixed H/V".
    boards::driveCiram(pins, cartridge.mirroring);
    if (nametables) return false;
  }
  boards::accessChr(cartridge, pins, chrRam, chrOffset(board, cartridge, address));
  return true;
}

Mirroring mirroring(const Namco108& board, const Cartridge& cartridge) noexcept {
  if (fourScreen(cartridge)) return Mirroring::FourScreen;
  if (cartridge.mapper == 95) {
    // NESdev wiki, "INES Mapper 095": "Only horizontal mirroring and 1-screen mirroring are
    // possible"; R0 drives $2000-$27FF and R1 $2800-$2FFF.
    const bool a = (board.banks[0] & 0x20u) != 0;
    const bool c = (board.banks[1] & 0x20u) != 0;
    if (a == c) return a ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
    return Mirroring::Horizontal;
  }
  return cartridge.mirroring;
}

bool irqAsserted(const Namco108&) noexcept {
  return false;
}

std::int16_t audioLevel(const Namco108&) noexcept {
  return 0;
}

}  // namespace neasant
