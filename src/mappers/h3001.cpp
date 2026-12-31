#include "neasant/mappers/h3001.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The two banks the page fixes, masked by the ROM's bank count at the access, so on every ROM
// the chip takes they are its last two (NESdev wiki, "INES Mapper 065", Registers: "bank at
// $C000 always $3E", "bank at $E000 always $3F").
constexpr std::uint8_t kSecondLastBank = 0x3E;
constexpr std::uint8_t kLastBank = 0x3F;

// A write to $8000-$BFFF, decoded by address bits 15-12 and 2-0 (NESdev wiki, "INES Mapper
// 065", Registers: "Mask: $F007").
void writeRegister(H3001& board, std::size_t address, std::uint8_t data) noexcept {
  const std::size_t index = address & 7u;
  switch ((address >> 12) & 0xFu) {
    case 0x8:
      // "$8000-$8007: PRG Reg 0".
      board.prgBanks[0] = data;
      break;
    case 0xA:
      // "$A000-$A007: PRG Reg 1".
      board.prgBanks[1] = data;
      break;
    case 0xB:
      // "$B000-$B007: CHR regs", one per 1 KB window.
      board.chrBanks[index] = data;
      break;
    case 0x9:
      switch (index) {
        case 0:
          // "$9000: [X... ....] PRG bank layout".
          board.prgSwap = (data & 0x80) != 0;
          break;
        case 1:
          // "$9001: [MM.. ....] Mirroring".
          board.nametable = static_cast<std::uint8_t>(data >> 6);
          break;
        case 3:
          // "$9003: [E... ....] IRQ Enable"; IRQs: "Any write to $9003 or $9004 will
          // acknowledge the pending IRQ."
          board.irqEnabled = (data & 0x80) != 0;
          board.irq = false;
          break;
        case 4:
          // "$9004: [.... ....] Reload IRQ counter"; IRQs: "Any write to $9004 will copy the
          // 16-bit reload value into the counter."
          board.irqCounter = board.irqReload;
          board.irq = false;
          break;
        case 5:
          // "$9005: [IIII IIII] High 8 bits of IRQ Reload value".
          board.irqReload = static_cast<std::uint16_t>((board.irqReload & 0x00FFu) |
                                                       static_cast<unsigned>(data) << 8);
          break;
        case 6:
          // "$9006: [IIII IIII] Low 8 bits of IRQ Reload value".
          board.irqReload = static_cast<std::uint16_t>((board.irqReload & 0xFF00u) | data);
          break;
        default:
          // $9002 and $9007: the page names no register.
          break;
      }
      break;
    default:
      // $C000-$FFFF: the page names no register.
      break;
  }
}

}  // namespace

bool cpuCycle(H3001& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // NESdev wiki, "INES Mapper 065", IRQs: "a 16-bit internal down counter which (when enabled),
  // decrements by 1 every CPU cycle. When the counter reaches 0, an IRQ is fired. The counter
  // stops at 0". The enable is read as it stands at the cycle's start, so the write that sets
  // it acts from the next cycle.
  if (board.irqEnabled && board.irqCounter != 0) {
    --board.irqCounter;
    if (board.irqCounter == 0) board.irq = true;
  }

  // The page lists no PRG RAM; nothing below $8000 is the board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    writeRegister(board, address, pins.data);
    return true;
  }
  // Registers, "$9000": bank 0 at $8000 and $3E at $C000, or the other way about; $A000 the
  // second select; $E000 always $3F.
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  std::uint8_t bank = kLastBank;
  switch ((address >> 13) & 3u) {
    case 0:
      bank = board.prgSwap ? kSecondLastBank : board.prgBanks[0];
      break;
    case 1:
      bank = board.prgBanks[1];
      break;
    case 2:
      bank = board.prgSwap ? board.prgBanks[0] : kSecondLastBank;
      break;
    default:
      break;
  }
  pins.data = cartridge.prgRom[(bank & boards::bankMask(banks)) * std::size_t{8192} +
                               (address & 0x1FFF)];
  return true;
}

bool ppuAccess(H3001& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 065", Registers, "$9001"; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // CHR Setup: eight 1 KB windows, $B000-$B007.
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  const std::size_t bank = board.chrBanks[address >> 10] & boards::bankMask(banks);
  boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FF));
  return true;
}

Mirroring mirroring(const H3001& board, const Cartridge&) noexcept {
  // NESdev wiki, "INES Mapper 065", Registers: "%00 = Vert. %10 = Horz. %01,%11 = 1scA".
  switch (board.nametable & 3u) {
    case 0:
      return Mirroring::Vertical;
    case 2:
      return Mirroring::Horizontal;
    default:
      return Mirroring::SingleScreenLower;
  }
}

bool irqAsserted(const H3001& board) noexcept {
  // NESdev wiki, "INES Mapper 065", IRQs: "When the counter reaches 0, an IRQ is fired."
  return board.irq;
}

std::int16_t audioLevel(const H3001&) noexcept {
  return 0;
}

}  // namespace neasant
