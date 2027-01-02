#include "neasant/mappers/mapper70.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// Whether the cartridge is on the one-screen board: mapper 152, or mapper 70 with the header's
// alternative-nametables bit as the header wrote it, which a mirroring in the config does not
// change (NESdev wiki, "INES Mapper 152", Registers; "INES Mapper 070", the note: "the version
// with 1-screen mirroring had been denoted by setting the "alternative nametables" bit in the
// iNES header").
bool oneScreen(const Cartridge& cartridge) noexcept {
  return cartridge.mapper == 152 || cartridge.header.alternativeNametables;
}

// The PRG ROM's banks of 16 KB; a power of two, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

// The CHR ROM's banks of 8 KB.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The bank at $8000-$BFFF: the latch's three PRG bits on the one-screen board, and with bit 7 as
// the fourth on mapper 70's, each reduced to the lines the ROM has (NESdev wiki, "INES Mapper
// 070", Registers: "PPPP"; "INES Mapper 152", Registers: "MPPP").
std::size_t prgBankAt(const Mapper70& board, const Cartridge& cartridge) noexcept {
  const std::size_t mask = boards::bankMask(prgBankCount(cartridge));
  if (oneScreen(cartridge)) return board.prgBank & mask;
  return (board.prgBank | (board.bit7 ? 0x08u : 0x00u)) & mask;
}

// The byte a read of $8000-$FFFF answers: the latch's bank below $C000, the last bank above
// (NESdev wiki, "INES Mapper 070" and "INES Mapper 152", PRG Setup: "$8000 $A000: $8000; $C000
// $E000: { -1}").
std::uint8_t romByte(const Mapper70& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t bank =
      (address & 0x4000) != 0 ? prgBankCount(cartridge) - 1 : prgBankAt(board, cartridge);
  return cartridge.prgRom[bank * 16384 + (address & 0x3FFF)];
}

}  // namespace

bool cpuCycle(Mapper70& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // Nothing below $8000 is the board's; the PRG RAM an iNES header infers is decoded by nothing.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    // Registers ($8000-$FFFF): "[PPPP CCCC]" on mapper 70, "[MPPP CCCC]" on mapper 152, both
    // marked "BUS CONFLICTS"; "Bus conflict", Emulating bus conflicts. Each field is kept whole.
    const std::uint8_t driven =
        boards::latchedByte(pins, romByte(board, cartridge, address), true);
    board.prgBank = static_cast<std::uint8_t>((driven >> 4) & 0x07);
    board.bit7 = (driven & 0x80) != 0;
    board.chrBank = static_cast<std::uint8_t>(driven & 0x0F);
    return true;
  }
  pins.data = romByte(board, cartridge, address);
  return true;
}

bool ppuAccess(Mapper70& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 152", Registers: "M = Mirroring"; "Cartridge connector", CIRAM
  // A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Registers: "C = Selects 8k CHR @ $0000", reduced to the lines the ROM has.
  const std::size_t bank = board.chrBank & boards::bankMask(chrBankCount(cartridge));
  boards::accessChr(cartridge, pins, chrRam, bank * 8192 + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Mapper70& board, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "INES Mapper 152", Registers: "0 = 1ScA, 1 = 1ScB"; on mapper 70's board the
  // arrangement is the board's wiring, which the cartridge value names.
  if (oneScreen(cartridge)) {
    return board.bit7 ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
  }
  return cartridge.mirroring;
}

bool irqAsserted(const Mapper70&) noexcept {
  return false;
}

std::int16_t audioLevel(const Mapper70&) noexcept {
  return 0;
}

}  // namespace neasant
