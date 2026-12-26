#include "neasant/mappers/vrc1.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// Whether the cartridge carries four-screen nametable RAM: a mirroring of FourScreen, or the
// header's bit 3 of byte 6 with no mirroring named over it (NESdev wiki, "Mirroring", 4-Screen:
// "The iNES format can specify 4 nametables in the header").
bool fourScreen(const Cartridge& cartridge) noexcept {
  return cartridge.mirroring == Mirroring::FourScreen || cartridge.alternativeNametables;
}

}  // namespace

bool cpuCycle(Vrc1& board, const Cartridge& cartridge, CpuPins& pins, std::span<std::uint8_t>) {
  // NESdev wiki, "VRC1", the infobox: "PRG RAM capacity none"; nothing below $8000 is the
  // board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.write) {
    // Banks: three "8 KiB switchable PRG ROM bank" windows from $8000 and "$E000-$FFFF: 8 KiB
    // PRG ROM bank, fixed to the last bank".
    const std::size_t banks = cartridge.prgRom.size() / 8192;
    const std::size_t window = (address >> 13) & 3u;
    const std::size_t bank = window == 3 ? banks - 1 : board.prgBanks[window] & (banks - 1);
    pins.data = cartridge.prgRom[bank * 8192 + (address & 0x1FFFu)];
    return true;
  }
  // Registers, selected by address bits 14-12; the infobox: "Bus conflicts No", so the data
  // lines are taken whole.
  const unsigned data = pins.data;
  switch ((address >> 12) & 7u) {
    case 0:
      // PRG Select 0: ".... PPPP".
      board.prgBanks[0] = static_cast<std::uint8_t>(data & 0x0Fu);
      break;
    case 2:
      // PRG Select 1.
      board.prgBanks[1] = static_cast<std::uint8_t>(data & 0x0Fu);
      break;
    case 4:
      // PRG Select 2.
      board.prgBanks[2] = static_cast<std::uint8_t>(data & 0x0Fu);
      break;
    case 1:
      // Mirroring Control, CHR bits: ".... .BAM", M the mirroring, A the high bit of the bank
      // at PPU $0000, B the high bit of the bank at PPU $1000.
      board.horizontal = (data & 0x01u) != 0;
      board.chrBanks[0] =
          static_cast<std::uint8_t>((board.chrBanks[0] & 0x0Fu) | (data & 0x02u) << 3);
      board.chrBanks[1] =
          static_cast<std::uint8_t>((board.chrBanks[1] & 0x0Fu) | (data & 0x04u) << 2);
      break;
    case 6:
      // CHR Select 0: ".... CCCC Low 4 bits of 4 KB CHR bank at PPU $0000".
      board.chrBanks[0] = static_cast<std::uint8_t>((board.chrBanks[0] & 0x10u) | (data & 0x0Fu));
      break;
    case 7:
      // CHR Select 1: the low 4 bits of the bank at PPU $1000.
      board.chrBanks[1] = static_cast<std::uint8_t>((board.chrBanks[1] & 0x10u) | (data & 0x0Fu));
      break;
    default:
      // $B000-$BFFF and $D000-$DFFF: the page lists no register there.
      break;
  }
  return true;
}

bool ppuAccess(Vrc1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (fourScreen(cartridge)) {
    // NESdev wiki, "VRC1", Mirroring Control, CHR bits: "The mirroring bit is ignored if the
    // cartridge is wired for 4-screen VRAM"; "Mirroring", 4-Screen: the console's RAM replaced,
    // "4 KB of (normally unused) extra memory at $3000-$3EFF", so $3000-$3FFF repeats
    // $2000-$2FFF.
    pins.ciramEnable = false;
    pins.ciramA10 = false;
    if (address >= 0x2000) {
      std::uint8_t& byte = board.fourScreenRam[address & 0xFFFu];
      if (pins.write) {
        byte = pins.data;
      } else if (pins.read) {
        pins.data = byte;
      }
      return true;
    }
  } else {
    // Mirroring Control, CHR bits; "Cartridge connector", CIRAM A10 and /CE.
    boards::driveCiram(pins, mirroring(board, cartridge));
    if (address >= 0x2000) return false;
  }
  // Banks: "PPU $0000-$0FFF: 4 KiB switchable CHR bank", "$1000-$1FFF: 4 KiB switchable CHR
  // bank".
  const std::size_t banks = cartridge.chrRom.size() / 4096;
  const std::size_t bank = board.chrBanks[address >> 12] & (banks - 1);
  boards::accessChr(cartridge, pins, chrRam, bank * 4096 + (address & 0xFFFu));
  return true;
}

Mirroring mirroring(const Vrc1& board, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "VRC1", Mirroring Control, CHR bits: "Mirroring (0: Vertical; 1: Horizontal)".
  if (fourScreen(cartridge)) return Mirroring::FourScreen;
  return board.horizontal ? Mirroring::Horizontal : Mirroring::Vertical;
}

bool irqAsserted(const Vrc1&) noexcept {
  return false;
}

std::int16_t audioLevel(const Vrc1&) noexcept {
  return 0;
}

}  // namespace neasant
