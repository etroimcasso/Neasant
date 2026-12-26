#include "neasant/mappers/vrc3.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// One CPU cycle of the counter (NESdev wiki, "VRC3", IRQ Counter Operation: "incremented each
// CPU cycle (if enabled). When it overflows from $FFFF, an IRQ is generated, and the counter is
// reloaded with the 16-bit latch value"; "When the IRQ mode bit (M) is set, the upper 8 bits of
// the counter are ignored (and never incremented) and IRQs are generated when the lower 8 bits
// overflow from $FF. When the IRQ is triggered, only the low 8 bits are reloaded from the latch
// value."; "When IRQs are disabled (E control bit clear), the IRQ counter does not increment.").
// The flags are read as they stand at the cycle's start, so a control write acts from the next
// cycle.
void counterCycle(Vrc3& board) noexcept {
  if (!board.enabled) return;
  if (!board.eightBit) {
    if (board.counter == 0xFFFF) {
      board.counter = board.latch;
      board.pending = true;
    } else {
      board.counter = static_cast<std::uint16_t>(board.counter + 1u);
    }
    return;
  }
  const unsigned high = board.counter & 0xFF00u;
  if ((board.counter & 0x00FFu) == 0x00FF) {
    board.counter = static_cast<std::uint16_t>(high | (board.latch & 0x00FFu));
    board.pending = true;
  } else {
    board.counter = static_cast<std::uint16_t>(high | ((board.counter + 1u) & 0x00FFu));
  }
}

}  // namespace

bool cpuCycle(Vrc3& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  counterCycle(board);

  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.romSelect()) {
    // Banks: "CPU $6000-$7FFF: optional 8 KiB PRG RAM bank"; the infobox: "PRG RAM window 8K,
    // fixed", no register enabling it.
    if (address < 0x6000 || cartridge.prgRamBytes == 0) return false;
    boards::accessPrgRam(pins, prgRam, address - 0x6000);
    return true;
  }
  if (!pins.write) {
    // Banks: "$8000-$BFFF: 16 KiB switchable PRG ROM bank", "$C000-$FFFF: 16 KiB PRG ROM bank,
    // fixed to the last bank".
    const std::size_t banks = cartridge.prgRom.size() / 16384;
    const std::size_t bank = (address & 0x4000u) != 0 ? banks - 1 : board.prgBank & (banks - 1);
    pins.data = cartridge.prgRom[bank * 16384 + (address & 0x3FFFu)];
    return true;
  }
  // Registers, selected by address bits 14-12; the infobox: "Bus conflicts No".
  const unsigned data = pins.data;
  const unsigned group = static_cast<unsigned>(address >> 12) & 7u;
  switch (group) {
    case 0:
    case 1:
    case 2:
    case 3: {
      // IRQ Latch 0 to 3: ".... LLLL", bits 0-3, 4-7, 8-11 and 12-15 of the latch in turn.
      const unsigned shift = 4 * group;
      board.latch = static_cast<std::uint16_t>((board.latch & ~(0x000Fu << shift)) |
                                               (data & 0x0Fu) << shift);
      break;
    }
    case 4:
      // IRQ Control: ".... .MEA"; "Any write to this register will acknowledge the pending IRQ.
      // If this register is written to with the E bit set, the 16-bit IRQ counter is reloaded
      // with the 16-bit Latch value"; "Reloading with a write to $C000 with E set will always
      // reload all 16 bits, regardless of mode." With E clear the counter stands, as "VRC IRQ",
      // IRQ Control, has it for the other VRCs.
      board.enableAfterAcknowledge = (data & 0x01u) != 0;
      board.enabled = (data & 0x02u) != 0;
      board.eightBit = (data & 0x04u) != 0;
      board.pending = false;
      if (board.enabled) board.counter = board.latch;
      break;
    case 5:
      // IRQ Acknowledge: "the A control bit moves to the E control bit"; "Writes to this
      // register do not affect the current state of the IRQ counter."
      board.pending = false;
      board.enabled = board.enableAfterAcknowledge;
      break;
    case 7:
      // PRG Select: ".... .PPP".
      board.prgBank = static_cast<std::uint8_t>(data & 0x07u);
      break;
    default:
      // $E000-$EFFF: the page lists no register there.
      break;
  }
  return true;
}

bool ppuAccess(Vrc3&, const Cartridge& cartridge, PpuPins& pins, std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "VRC3", the infobox: "Nametable arrangement Fixed H or V, controlled by solder
  // pads", "CHR capacity 8K RAM", "CHR window 8K, fixed"; "Cartridge connector", CIRAM A10 and
  // /CE.
  boards::driveCiram(pins, cartridge.mirroring);
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  boards::accessChr(cartridge, pins, chrRam, address & 0x1FFFu);
  return true;
}

Mirroring mirroring(const Vrc3&, const Cartridge& cartridge) noexcept {
  return cartridge.mirroring;
}

bool irqAsserted(const Vrc3& board) noexcept {
  return board.pending;
}

std::int16_t audioLevel(const Vrc3&) noexcept {
  return 0;
}

}  // namespace neasant
