#include "neasant/mappers/jf13.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The PRG ROM's banks of 32 KB; a power of two, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 32768;
}

// The CHR ROM's banks of 8 KB.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The byte a read of $8000-$FFFF answers: the register's 32 KB bank (NESdev wiki, "INES Mapper
// 086", PRG and CHR bank: "Select 32 KiB PRG bank at $8000").
std::uint8_t romByte(const Jf13& board, const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[std::size_t{board.prgBank} * 32768 + (address & 0x7FFF)];
}

}  // namespace

bool cpuCycle(Jf13& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    // A write to the ROM lands nowhere. The page's register copies at $E000-$FFFF take the data
    // bus at M2's rise, which the pins do not carry, and are not built (NESdev wiki, "INES Mapper
    // 086", Hardware: "accidental copies of the registers are present at $E000-$FFFF").
    if (pins.write) return true;
    pins.data = romByte(board, cartridge, address);
    return true;
  }
  // Hardware: "no PRG RAM (the mapper ports are mapped in $6000-$7FFF instead, but that means no
  // bus conflicts either)"; "Half the 74139 decodes when R/W is low". Reads of the window, and
  // every address below it, are nobody's; the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  if (address < 0x6000 || !pins.write) return false;
  if ((address & 0x1000) == 0) {
    // PRG and CHR bank ($6000-$6FFF): ".CPP ..CC", bit 6 the CHR bank's third bit. Each field
    // holds the bits its ROM has banks for.
    const std::uint8_t data = pins.data;
    board.prgBank = static_cast<std::uint8_t>(((data >> 4) & 0x03) &
                                              boards::bankMask(prgBankCount(cartridge)));
    board.chrBank = static_cast<std::uint8_t>((((data >> 6) & 0x01) << 2 | (data & 0x03)) &
                                              boards::bankMask(chrBankCount(cartridge)));
  } else {
    // Audio control ($7000-$7FFF): "..RP TTTT".
    board.speechTrack = static_cast<std::uint8_t>(pins.data & 0x0F);
    board.speechStartLine = (pins.data & 0x10) != 0;
    board.speechResetLine = (pins.data & 0x20) != 0;
  }
  return true;
}

bool ppuAccess(Jf13& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "INES Mapper 086", Hardware: the parts hold nothing that switches the
  // nametables, so the arrangement the cartridge names is fixed; "Cartridge connector", CIRAM A10
  // and /CE.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // PRG and CHR bank: "Select 8 KiB CHR bank at $0000". A write to the ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam,
                    std::size_t{board.chrBank} * 8192 + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Jf13&, const Cartridge& cartridge) noexcept {
  return cartridge.mirroring;
}

bool irqAsserted(const Jf13&) noexcept {
  return false;
}

std::int16_t audioLevel(const Jf13&) noexcept {
  return 0;
}

}  // namespace neasant
