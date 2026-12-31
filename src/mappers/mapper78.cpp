#include "neasant/mappers/mapper78.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// Whether the cartridge is on Holy Diver's board: submapper 3 names it and submapper 1 Cosmo
// Carrier's; under submapper 0 the header's alternative-nametables bit as the header wrote it,
// set for Holy Diver and clear for Cosmo Carrier, which a mirroring in the config does not
// change (NESdev wiki, "NES 2.0 submappers", 078: "1 Cosmo Carrier", "3 Holy Diver"; "INES
// Mapper 078": "iNES1 ROM image headers often set the "alternative nametables" flag for Holy
// Diver and cleared it for Cosmo Carrier").
bool holyDiver(const Cartridge& cartridge) noexcept {
  if (cartridge.submapper == 3) return true;
  if (cartridge.submapper == 1) return false;
  return cartridge.header.alternativeNametables;
}

// The PRG ROM's banks of 16 KB; a power of two, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

// The CHR ROM's banks of 8 KB.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The byte a read of $8000-$FFFF answers: the latch's bank below $C000, the last bank above
// (NESdev wiki, "INES Mapper 078", Banks).
std::uint8_t romByte(const Mapper78& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t bank =
      (address & 0x4000) != 0 ? prgBankCount(cartridge) - 1 : board.prgBank;
  return cartridge.prgRom[bank * 16384 + (address & 0x3FFF)];
}

}  // namespace

bool cpuCycle(Mapper78& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // NESdev wiki, "INES Mapper 078", Overview: "PRG RAM: No"; nothing below $8000 is the board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    // Bank Select ($8000-$FFFF): "CCCC MPPP"; Overview: "Subject to bus conflicts: Yes"; "Bus
    // conflict", Emulating bus conflicts. Each field holds the bits its ROM has banks for.
    const std::uint8_t driven =
        boards::latchedByte(pins, romByte(board, cartridge, address), true);
    board.prgBank =
        static_cast<std::uint8_t>(driven & 0x07 & boards::bankMask(prgBankCount(cartridge)));
    board.nametableBit = (driven & 0x08) != 0;
    board.chrBank =
        static_cast<std::uint8_t>((driven >> 4) & boards::bankMask(chrBankCount(cartridge)));
    return true;
  }
  pins.data = romByte(board, cartridge, address);
  return true;
}

bool ppuAccess(Mapper78& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 078", Bank Select, Hardware; "Cartridge connector", CIRAM A10 and
  // /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks: "PPU $0000-$1FFF: 8KiB switchable CHR ROM bank".
  boards::accessChr(cartridge, pins, chrRam, board.chrBank * std::size_t{8192} +
                                                 (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Mapper78& board, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "INES Mapper 078", Bank Select: "Holy Diver: 0 = H, 1 = V. Cosmo Carrier: 0 =
  // 1scA, 1 = 1scB."
  if (holyDiver(cartridge)) {
    return board.nametableBit ? Mirroring::Vertical : Mirroring::Horizontal;
  }
  return board.nametableBit ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
}

bool irqAsserted(const Mapper78&) noexcept {
  return false;
}

std::int16_t audioLevel(const Mapper78&) noexcept {
  return 0;
}

}  // namespace neasant
