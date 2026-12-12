#include "neasant/mappers/mmc1.h"

#include <algorithm>
#include <cstddef>

namespace neasant {

namespace {

// The PRG ROM's banks of 16 KB, 1 to 32; boardFor has refused anything else.
std::size_t bankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 16384;
}

// The CHR the board carries, ROM or RAM: 8, 16, 32, 64 or 128 KB.
std::size_t chrBytes(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.empty() ? cartridge.chrRamBytes : cartridge.chrRom.size();
}

// The SNROM wiring: at most 256 KB of PRG ROM, 8 KB of CHR, ROM or RAM, and 8 KB of PRG
// RAM, on which bit 4 of the CHR bank register in effect is a second PRG RAM enable
// (NESdev wiki, "MMC1", SNROM: "8 KiB of CHR-ROM/-RAM"; Summary: "the E bit also acts as
// a PRG-RAM disable for SNROM (PRG-ROM size <= 256 KiB, CHR-RAM size = 8 KiB, PRG-RAM size
// = 8 KiB)").
bool snromWiring(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() <= 262144 && chrBytes(cartridge) == 8192 &&
         cartridge.prgRamBytes == 8192;
}

// The CHR bank register whose upper bits reach the PRG RAM and PRG ROM lines: in 4 KB CHR
// mode the one PPU A12 last selected, in 8 KB mode CHR bank 0 (NESdev wiki, "MMC1",
// Summary: in 4 KB mode the two registers' bits "must be set to the same values, or the
// PRG-ROM and/or RAM will be bankswitched/enabled as the PPU renders"; SxROM connection
// variants: CHR bank 1 is ignored in 8 KB mode).
std::uint8_t registerInEffect(const Mmc1& board) noexcept {
  const bool fourKb = (board.control & 0x10) != 0;
  return fourKb && board.ppuA12 ? board.chrBank1 : board.chrBank0;
}

// Whether the $6000-$7FFF window answers: bit 4 of the PRG bank register clear, and on
// the SNROM wiring bit 4 of the register in effect clear as well (NESdev wiki, "MMC1",
// PRG bank, the MMC1B's bit 4: "0: PRG-RAM enabled", "1: PRG-RAM disabled"; SNROM).
bool prgRamEnabled(const Mmc1& board, const Cartridge& cartridge) noexcept {
  if ((board.prgBank & 0x10) != 0) return false;
  return !(snromWiring(cartridge) && (registerInEffect(board) & 0x10) != 0);
}

// The 8 KB bank of PRG RAM the window reaches. 8 KB: the one bank. 16 KB with 8 KB of
// CHR (SOROM): bit 3 of the register in effect is RAM A13. 16 KB with more CHR (SZROM):
// bit 4 is RAM A13. 32 KB (SXROM): bit 2 is RAM A13 and bit 3 RAM A14 (NESdev wiki,
// "MMC1", SOROM, SUROM and SXROM; SZROM; Summary).
std::size_t prgRamBank(const Mmc1& board, const Cartridge& cartridge) noexcept {
  const std::uint8_t lines = registerInEffect(board);
  switch (cartridge.prgRamBytes) {
    case 16384:
      return chrBytes(cartridge) == 8192 ? (lines >> 3) & 1u : (lines >> 4) & 1u;
    case 32768:
      return (lines >> 2) & 3u;
    default:
      return 0;
  }
}

// The byte a read of $8000-$FFFF answers (NESdev wiki, "MMC1", Control and PRG bank: modes
// 0 and 1 switch 32 KB at $8000 ignoring the bank number's low bit, mode 2 fixes the first
// bank at $8000, mode 3 fixes the last bank at $C000). The bank wraps at the ROM's count
// ("Mirroring", Memory Mirroring: "banks past the end of PRG or CHR ROM show up as mirrors
// of earlier banks"), the fixed last bank is the ROM's last, and on 512 KB bit 4 of the
// register in effect is PRG ROM A18 under the fixed bank as under the switched one
// (Summary: "The 256 KiB outer PRG bank selection applies to all the PRG area"). On the
// boards of submapper 5 the 32 KB are unbanked ("NES 2.0 submappers", 001: "PRG ROM A14
// is connected directly to CPU A14").
std::uint8_t prgByte(const Mmc1& board, const Cartridge& cartridge, std::size_t address) {
  if (cartridge.submapper == 5) return cartridge.prgRom[address & 0x7FFF];
  const std::size_t banks = bankCount(cartridge);
  const std::size_t inner = std::min<std::size_t>(banks, 16);
  const std::size_t low = board.prgBank & 0x0Fu;
  const std::size_t high = (address & 0x4000) != 0 ? 1 : 0;
  std::size_t bank = 0;
  switch ((board.control >> 2) & 3u) {
    case 0:
    case 1:
      bank = (low & 0x0Eu) | high;
      break;
    case 2:
      bank = high != 0 ? low : 0;
      break;
    default:
      bank = high != 0 ? inner - 1 : low;
      break;
  }
  bank %= inner;
  if (banks > 16 && (registerInEffect(board) & 0x10) != 0) bank += 16;
  bank %= banks;
  return cartridge.prgRom[bank * 16384 + (address & 0x3FFF)];
}

// The offset into the CHR a pattern-table address reaches: in 4 KB mode CHR bank 1 for
// $1000-$1FFF and CHR bank 0 below; in 8 KB mode CHR bank 0's even bank, its low bit
// ignored, and the odd one after it; the bank keeps the bits the CHR has lines for
// (NESdev wiki, "MMC1", CHR bank 0: "ANDed with 1" on 8 KB, the low bit "ignored in 8 KiB
// mode"; CHR bank 1; Summary).
std::size_t chrIndex(const Mmc1& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t a12 = (address & 0x1000) != 0 ? 1 : 0;
  const bool fourKb = (board.control & 0x10) != 0;
  std::size_t bank = fourKb ? (a12 != 0 ? board.chrBank1 : board.chrBank0)
                            : (board.chrBank0 & 0x1Eu) | a12;
  bank &= chrBytes(cartridge) / 4096 - 1;
  return bank * 4096 + (address & 0x0FFF);
}

// The two CIRAM lines: /CE from PPU /A13, A10 by the control register's arrangement, the
// lower kilobyte, the upper, PPU A10 or PPU A11 (NESdev wiki, "MMC1", Control;
// "Mirroring", Single-Screen, Vertical and Horizontal; "Cartridge connector", Signal
// descriptions).
void driveCiram(const Mmc1& board, PpuPins& pins) noexcept {
  const auto address = static_cast<std::size_t>(pins.address);
  pins.ciramEnable = (address & 0x2000) != 0;
  switch (board.control & 3u) {
    case 0:
      pins.ciramA10 = false;
      break;
    case 1:
      pins.ciramA10 = true;
      break;
    case 2:
      pins.ciramA10 = (address & 0x0400) != 0;
      break;
    default:
      pins.ciramA10 = (address & 0x0800) != 0;
      break;
  }
}

}  // namespace

bool cpuCycle(Mmc1& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // NESdev wiki, "MMC1", Consecutive-cycle writes: the chip is "believed to ignore all
  // consecutive write cycles after the first even if that first write does not target
  // the serial port", so every cycle moves the flag.
  const bool previousWrite = board.wroteLastCycle;
  board.wroteLastCycle = pins.write;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (!pins.write) {
      pins.data = prgByte(board, cartridge, address);
      return true;
    }
    if ((pins.data & 0x80) != 0) {
      // NESdev wiki, "MMC1", Load register and Reset: bit 7 clears the shift register and
      // ORs $0C into control, "locking PRG-ROM at $C000-$FFFF to the last bank"; "the
      // CHR bank mode and nametable arrangement are not altered". Never ignored.
      board.shift = 0;
      board.shiftCount = 0;
      board.control = static_cast<std::uint8_t>(board.control | 0x0C);
      return true;
    }
    // NESdev wiki, "MMC1", Consecutive-cycle writes: "it ignores every write after the
    // first"; "This restriction only applies to the data being written on bit 0".
    if (previousWrite) return true;
    // NESdev wiki, "MMC1", Interface and Load register: bit 0 shifts in, the low bit
    // first; the fifth write copies the five into the register bits 14 and 13 of the
    // address select, "only bits 14 and 13 of the address matter", and clears the port.
    board.shift = static_cast<std::uint8_t>(board.shift | (pins.data & 1u) << board.shiftCount);
    ++board.shiftCount;
    if (board.shiftCount == 5) {
      switch ((address >> 13) & 3u) {
        case 0:
          board.control = board.shift;
          break;
        case 1:
          board.chrBank0 = board.shift;
          break;
        case 2:
          board.chrBank1 = board.shift;
          break;
        default:
          board.prgBank = board.shift;
          break;
      }
      board.shift = 0;
      board.shiftCount = 0;
    }
    return true;
  }
  if (address >= 0x6000 && !prgRam.empty() && prgRamEnabled(board, cartridge)) {
    // NESdev wiki, "MMC1", Banks: an 8 KB PRG RAM bank at $6000-$7FFF, where the board
    // carries one.
    std::uint8_t& byte =
        prgRam[(prgRamBank(board, cartridge) * 8192 + (address & 0x1FFF)) & (prgRam.size() - 1)];
    if (pins.write) {
      byte = pins.data;
    } else {
      pins.data = byte;
    }
    return true;
  }
  return false;
}

bool ppuAccess(Mmc1& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  board.ppuA12 = (address & 0x1000) != 0;
  driveCiram(board, pins);
  if (address >= 0x2000) return false;
  // NESdev wiki, "MMC1", Banks: a switchable 4 KB CHR bank at $0000-$0FFF and another
  // at $1000-$1FFF. A write to CHR ROM changes nothing.
  const std::size_t index = chrIndex(board, cartridge, address);
  if (!cartridge.chrRom.empty()) {
    if (pins.read) pins.data = cartridge.chrRom[index];
  } else if (pins.write) {
    chrRam[index] = pins.data;
  } else if (pins.read) {
    pins.data = chrRam[index];
  }
  return true;
}

Mirroring mirroring(const Mmc1& board, const Cartridge&) noexcept {
  // NESdev wiki, "MMC1", Control, bits 1-0.
  switch (board.control & 3u) {
    case 0:
      return Mirroring::SingleScreenLower;
    case 1:
      return Mirroring::SingleScreenUpper;
    case 2:
      return Mirroring::Vertical;
    default:
      return Mirroring::Horizontal;
  }
}

bool irqAsserted(const Mmc1&) noexcept {
  return false;
}

}  // namespace neasant
