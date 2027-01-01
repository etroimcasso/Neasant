#include "neasant/mappers/sunsoft2.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The PRG ROM's banks of 16 KB; two, four or eight, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

// The CHR ROM's banks of 8 KB on the Sunsoft-3 board; one to sixteen, a power of two.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// Whether the cartridge is the Sunsoft-3R board, whose CHR is RAM under the chip's line 0 and
// whose nametable arrangement is fixed (NESdev wiki, "INES Mapper 093", the lead).
bool onThreeRBoard(const Cartridge& cartridge) noexcept {
  return cartridge.mapper == 93;
}

// The byte a read of $8000-$FFFF answers: the selected 16 KB bank below $C000, reduced to the
// lines the ROM has, and the ROM's last bank above it (NESdev wiki, "INES Mapper 089" and "INES
// Mapper 093", PRG Setup: "$8000 $A000: $8000; $C000 $E000: { -1}").
std::uint8_t romByte(const Sunsoft2& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t banks = prgBankCount(cartridge);
  const std::size_t bank =
      (address & 0x4000) == 0 ? std::size_t{board.prgBank} & boards::bankMask(banks) : banks - 1;
  return cartridge.prgRom[bank * 16384 + (address & 0x3FFF)];
}

// Whether the Sunsoft-3R board's CHR RAM answers: the chip's CHR line 0, whatever the lines
// above it hold (NESdev wiki, "INES Mapper 093", Registers: "E = CHR RAM enable: 0 = RAM is
// disabled; writes are ignored and reads are open bus ... 1 = normal operation").
bool chrRamEnabled(const Sunsoft2& board) noexcept {
  return (board.chrLines & 0x01) != 0;
}

}  // namespace

bool cpuCycle(Sunsoft2& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // Neither page names PRG RAM; the 8 KB an iNES header infers is carried in the cartridge and
  // decoded by nothing, and every address below $8000 is nobody's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    // NESdev wiki, "INES Mapper 089" and "INES Mapper 093", Registers: "**BUS CONFLICTS**" on
    // every write, no submapper being defined; "Bus conflict", Emulating bus conflicts. 089's
    // "[CPPP MCCC]": bits 6-4 the PRG bank, bit 3 the screen, bit 7 and bits 2-0 the CHR lines.
    const std::uint8_t driven =
        boards::latchedByte(pins, romByte(board, cartridge, address), true);
    board.prgBank = static_cast<std::uint8_t>((driven >> 4) & 0x07);
    board.chrLines = static_cast<std::uint8_t>(((driven >> 7) << 3) | (driven & 0x07));
    board.upperScreen = (driven & 0x08) != 0;
    return true;
  }
  pins.data = romByte(board, cartridge, address);
  return true;
}

bool ppuAccess(Sunsoft2& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  const bool threeR = onThreeRBoard(cartridge);
  // NESdev wiki, "INES Mapper 089", Registers: "M = Mirroring: 0 = 1ScA, 1 = 1ScB"; "INES Mapper
  // 093", the lead: "fixed mirroring"; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  if (address >= 0x2000) return false;
  if (!threeR) {
    // "INES Mapper 089", Registers: "C = Select 8k CHR @ $0000". A write to the ROM changes
    // nothing.
    const std::size_t bank =
        std::size_t{board.chrLines} & boards::bankMask(chrBankCount(cartridge));
    boards::accessChr(cartridge, pins, chrRam, bank * 8192 + (address & 0x1FFF));
    return true;
  }
  // "INES Mapper 093", Registers: with the RAM disabled "writes are ignored and reads are open
  // bus": the board answers nothing and the PPU's data lines stand as they are.
  if (!chrRamEnabled(board)) return false;
  boards::accessChr(cartridge, pins, chrRam, address & 0x1FFF);
  return true;
}

Mirroring mirroring(const Sunsoft2& board, const Cartridge& cartridge) noexcept {
  if (onThreeRBoard(cartridge)) return cartridge.mirroring;
  return board.upperScreen ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
}

bool irqAsserted(const Sunsoft2&) noexcept {
  return false;
}

std::int16_t audioLevel(const Sunsoft2&) noexcept {
  return 0;
}

}  // namespace neasant
