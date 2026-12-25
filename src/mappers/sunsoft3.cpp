#include "neasant/mappers/sunsoft3.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace neasant {

bool cpuCycle(Sunsoft3& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // NESdev wiki, "INES Mapper 067", IRQ enable: "While bit 4 is true, the 16-bit count
  // decreases by 1 every CPU cycle. Whenever the count wraps from $0000 to $FFFF, the mapper
  // asserts an IRQ and pauses itself." The bit is read as it stands at the cycle's start, so
  // the write that sets it acts from the next cycle.
  if (board.counting) {
    const std::uint16_t before = board.counter;
    board.counter = static_cast<std::uint16_t>(before - 1u);
    if (before == 0) {
      board.irq = true;
      board.counting = false;
    }
  }

  // Overview: "PRG RAM: Unused"; nothing below $8000 is the board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.write) {
    // Banks: "CPU $8000-$BFFF: 16 KiB switchable PRG ROM bank", "CPU $C000-$FFFF: 16 KiB PRG
    // ROM bank, fixed to the last bank".
    const std::vector<std::uint8_t>& rom = cartridge.prgRom;
    const std::size_t offset = (address & 0x4000) != 0
                                   ? rom.size() - 16384 + (address & 0x3FFF)
                                   : board.prgBank * std::size_t{16384} + (address & 0x3FFF);
    pins.data = rom[offset & (rom.size() - 1)];
    return true;
  }
  // Interrupt Acknowledge, "Mask: $8800": "Any write to this address or any of its mirrors
  // acknowledges a pending IRQ."
  if ((address & 0x0800) == 0) {
    board.irq = false;
    return true;
  }
  // Registers, every one at "Mask: $F800", selected by address bits 14-12.
  const unsigned data = pins.data;
  switch ((address >> 12) & 7u) {
    case 0:
    case 1:
    case 2:
    case 3:
      // CHR bank 0…3: "the hardware only has six pins for CHR banking".
      board.chrBanks[(address >> 12) & 3u] = static_cast<std::uint8_t>(data & 0x3F);
      break;
    case 4:
      // IRQ load: "Write the high then low byte of a 16-bit CPU cycle count ... This directly
      // affects the current count, not a reload value."
      if (board.lowByteNext) {
        board.counter = static_cast<std::uint16_t>((board.counter & 0xFF00u) | data);
      } else {
        board.counter = static_cast<std::uint16_t>((board.counter & 0x00FFu) | data << 8);
      }
      board.lowByteNext = !board.lowByteNext;
      break;
    case 5:
      // IRQ enable: bit 4 "0: Pause counter; 1: Count"; "Writes reset a latch such that the
      // next $C800 write goes to the high byte of the count"; "writes to this register do not
      // acknowledge the IRQ".
      board.counting = (data & 0x10) != 0;
      board.lowByteNext = false;
      break;
    case 6:
      // Mirroring: ".... ..MM".
      board.nametable = static_cast<std::uint8_t>(data & 0x03);
      break;
    default:
      // PRG bank: bits 3-0 the bank; bit 4 "1 bit latch, present but unused".
      board.prgBank = static_cast<std::uint8_t>(data & 0x0F);
      break;
  }
  return true;
}

bool ppuAccess(Sunsoft3& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 067", Mirroring; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks: four "2 KiB switchable CHR bank" windows; CHR bank 0…3.
  const std::size_t offset = board.chrBanks[address >> 11] * std::size_t{2048} + (address & 0x7FF);
  boards::accessChr(cartridge, pins, chrRam, offset & (cartridge.chrRom.size() - 1));
  return true;
}

Mirroring mirroring(const Sunsoft3& board, const Cartridge&) noexcept {
  // NESdev wiki, "INES Mapper 067", Mirroring: "connect VRAM A10 to (0=PPU A10, 1=PPU A11,
  // 2=Gnd, 3=Vcc)".
  switch (board.nametable & 3u) {
    case 0:
      return Mirroring::Vertical;
    case 1:
      return Mirroring::Horizontal;
    case 2:
      return Mirroring::SingleScreenLower;
    default:
      return Mirroring::SingleScreenUpper;
  }
}

bool irqAsserted(const Sunsoft3& board) noexcept {
  // NESdev wiki, "INES Mapper 067", IRQ Operation: "When it wraps ($0000→FFFF), it disables
  // itself and triggers an IRQ."
  return board.irq;
}

std::int16_t audioLevel(const Sunsoft3&) noexcept {
  return 0;
}

}  // namespace neasant
