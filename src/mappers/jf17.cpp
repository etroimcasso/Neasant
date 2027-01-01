#include "neasant/mappers/jf17.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The PRG ROM's banks of 16 KB; a power of two, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

// The CHR ROM's banks of 8 KB.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 8192;
}

// The 16 KB bank a window of $8000-$FFFF holds: on mapper 72 the select's bank at $8000-$BFFF
// and the ROM's last bank at $C000-$FFFF; on mapper 92 the ROM's first bank at $8000-$BFFF and
// the select's bank at $C000-$FFFF (NESdev wiki, "INES Mapper 072", PRG Setup: "$8000 $A000: PRG
// Reg; $C000 $E000: { -1}"; "INES Mapper 092", PRG Setup: "$8000 $A000: { 0 }; $C000 $E000: PRG
// Reg"). The select already holds no bit above the ROM's banks.
std::size_t bankAt(const Jf17& board, const Cartridge& cartridge, std::size_t address) noexcept {
  const bool upperWindow = (address & 0x4000) != 0;
  if (cartridge.mapper == 92) return upperWindow ? board.prgBank : 0;
  return upperWindow ? prgBankCount(cartridge) - 1 : board.prgBank;
}

// The byte a read of $8000-$FFFF answers.
std::uint8_t romByte(const Jf17& board, const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[bankAt(board, cartridge, address) * 16384 + (address & 0x3FFF)];
}

}  // namespace

bool cpuCycle(Jf17& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // NESdev wiki, "INES Mapper 072", Overview: "PRG RAM: None"; nothing below $8000 is the
  // board's, and the 8 KB an iNES header infers is carried in the cartridge and decoded by
  // nothing.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    // Overview: "Subject to bus conflicts: Yes"; "Bus conflict", Emulating bus conflicts;
    // "74161", Latch Implementation: the latch takes the data lines ANDed with the ROM's byte.
    const std::uint8_t driven =
        boards::latchedByte(pins, romByte(board, cartridge, address), true);
    const auto nibble = static_cast<std::uint8_t>(driven & 0x0F);
    const bool prgLine = (driven & 0x80) != 0;
    const bool chrLine = (driven & 0x40) != 0;
    // Hardware: "The top two output bits of the '161 connect to the CLOCK pins of two different
    // 74174s. The '174 latches the contents of the bottom 4 bits of the data bus when its CLOCK
    // pin goes from 0 to 1"; PRG Bank select and CHR Bank select: "When a 1 is written after a 0
    // was previously written, load the bank specified by D"; Disch's notes: "%11 = Set both
    // simultaneously". Each select holds the bits its ROM has banks for.
    if (prgLine && !board.prgStrobe) {
      board.prgBank =
          static_cast<std::uint8_t>(nibble & boards::bankMask(prgBankCount(cartridge)));
    }
    if (chrLine && !board.chrStrobe) {
      board.chrBank =
          static_cast<std::uint8_t>(nibble & boards::bankMask(chrBankCount(cartridge)));
    }
    board.prgStrobe = prgLine;
    board.chrStrobe = chrLine;
    // Hardware: "The bottom two output bits of the '161 connect to the /RESET and /START pins of
    // the µPD7756C sound IC"; Audio playback control: "xxRS ....".
    board.speechResetLine = (driven & 0x20) != 0;
    board.speechStartLine = (driven & 0x10) != 0;
    return true;
  }
  pins.data = romByte(board, cartridge, address);
  return true;
}

bool ppuAccess(Jf17& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "INES Mapper 072", Overview: "Cuttable trace selects vertical or horizontal
  // mirroring"; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, cartridge.mirroring);
  if (address >= 0x2000) return false;
  // CHR Bank select: "8 KB CHR ROM bank for PPU $0000-$1FFF". A write to the ROM changes
  // nothing.
  boards::accessChr(cartridge, pins, chrRam,
                    std::size_t{board.chrBank} * 8192 + (address & 0x1FFF));
  return true;
}

Mirroring mirroring(const Jf17&, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "INES Mapper 072", Overview: the cuttable trace.
  return cartridge.mirroring;
}

bool irqAsserted(const Jf17&) noexcept {
  return false;
}

std::int16_t audioLevel(const Jf17&) noexcept {
  return 0;
}

}  // namespace neasant
