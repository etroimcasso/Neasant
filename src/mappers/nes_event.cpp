#include "neasant/mappers/nes_event.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// One PRG ROM chip's size (NESdev wiki, "NES-EVENT", Parts: "256K of PRG ROM as two
// 27C010 UV EPROMs").
constexpr std::size_t kChipBytes = 131072;

// The timer's 30 bits (NESdev wiki, "NES-EVENT", Disch Notes, IRQ Counter: "The IRQ
// counter is 30 bits wide").
constexpr std::uint32_t kTimerMask = 0x3FFFFFFF;

// The count the IRQ is raised at: bit 29 set and the four switches in bits 28-25, switch
// A the lowest (NESdev wiki, "NES-EVENT", Register: "DIP switches set bits 28-25 of the
// counter's initial value"; Disch Notes, IRQ Counter: "[1D CBAx xxxx ...]"). boardFor has
// refused a setting above four bits.
std::uint32_t irqCount(const Cartridge& cartridge) noexcept {
  const std::uint32_t switches =
      cartridge.dipSwitches.value_or(kNesEventTournamentSwitches) & 0x0Fu;
  return 0x20000000u | switches << 25;
}

// The CHR bank register that drives the board's lines: in 4 KB CHR mode the one PPU A12
// last selected, in 8 KB mode CHR bank 0 (NESdev wiki, "NES-EVENT", the first note after
// Disch Notes: "PPU A12 is still connected to the MMC1", the CHR mode bit making "the
// register at $C000 relevant"; "MMC1", Summary and SxROM connection variants: CHR bank 1
// is ignored in 8 KB mode).
std::uint8_t linesInEffect(const NesEvent& board) noexcept {
  const bool fourKb = (board.control & 0x10) != 0;
  return fourKb && board.ppuA12 ? board.chrBank1 : board.chrBank0;
}

// The 16 KB bank, 0 to 15, the MMC1 places at the window `address` falls in: modes 0 and
// 1 switch 32 KB ignoring the bank number's low bit, mode 2 fixes bank 0 at $8000, mode 3
// fixes bank 15 at $C000 (NESdev wiki, "MMC1", Control and PRG bank).
std::size_t mmc1Bank(const NesEvent& board, std::size_t address) noexcept {
  const std::size_t low = board.prgBank & 0x0Fu;
  const std::size_t high = (address & 0x4000) != 0 ? 1 : 0;
  switch ((board.control >> 2) & 3u) {
    case 0:
    case 1:
      return (low & 0x0Eu) | high;
    case 2:
      return high != 0 ? low : 0;
    default:
      return high != 0 ? 15 : low;
  }
}

// The byte a read of $8000-$FFFF answers. Unlocked with bit 3 of the lines set, the second
// chip under the MMC1's banking, its eight banks reached by the bank's bits 2-0 (NESdev
// wiki, "NES-EVENT", Disch Notes, PRG Setup: "O=1: Use second PRG chip (second 128k), use
// 'B' PRG Reg, MMC1 style swap", and the modes table's three O=1 rows). Otherwise the
// first chip, in the 32 KB bank bits 2-1 of the lines select once unlocked and in bank 0
// while locked, the 16 KB half within it the MMC1's bank bit 0 (PRG Setup: "O=0: Use first
// PRG chip (first 128k), use 'A' PRG Reg, 32k swap", and "if the mapper has not been
// 'unlocked', the first 32k of the first chip is always selected regardless (as if $A000
// contained $00)"; the second note after Disch Notes: "MMC1 PRG A14 is connected to both
// PRG ROMs").
std::uint8_t prgByte(const NesEvent& board, const Cartridge& cartridge, std::size_t address) {
  const std::uint8_t lines = linesInEffect(board);
  const std::size_t bank16 = mmc1Bank(board, address);
  const std::size_t offset = address & 0x3FFF;
  if (board.unlocked && (lines & 0x08) != 0) {
    return cartridge.prgRom[kChipBytes + (bank16 & 7u) * 16384 + offset];
  }
  const std::size_t bank32 = board.unlocked ? (lines >> 1) & 3u : 0;
  return cartridge.prgRom[bank32 * 32768 + (bank16 & 1u) * 16384 + offset];
}

// Whether the $6000-$7FFF window answers: bit 4 of the PRG bank register clear (NESdev
// wiki, "NES-EVENT", Disch Notes: the $E000 map, "W = WRAM disable (same as MMC1)";
// "MMC1", PRG bank, the MMC1B's bit 4). The CHR line SNROM wires as a second enable is the
// timer's bit on this board.
bool prgRamEnabled(const NesEvent& board) noexcept {
  return (board.prgBank & 0x10) == 0;
}

}  // namespace

bool cpuCycle(NesEvent& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // NESdev wiki, "MMC1", Consecutive-cycle writes: the chip is "believed to ignore all
  // consecutive write cycles after the first even if that first write does not target
  // the serial port", so every cycle moves the flag.
  const bool previousWrite = board.wroteLastCycle;
  board.wroteLastCycle = pins.write;
  // NESdev wiki, "NES-EVENT", Register: a 30-bit up counter clocked by M2, so one count a
  // CPU cycle, the DIP switches setting bits 28-25 of the count it fires at; Disch Notes,
  // IRQ Counter: cleared, the counter counts up every cycle; set, it is reset to 0 and
  // stays there and the pending IRQ is acknowledged; Powerup / Reset / Initialization: the
  // bit set to 0, then to 1, unlocks PRG swapping. The line is sampled once a cycle, before
  // the cycle's access, so a load that lands in this cycle acts from the next.
  const bool held = (linesInEffect(board) & 0x10) != 0;
  if (held) {
    board.timer = 0;
    board.irq = false;
  } else {
    board.timer = (board.timer + 1) & kTimerMask;
    if (board.timer == irqCount(cartridge)) board.irq = true;
  }
  if (held && !board.timerHeld) board.unlocked = true;
  board.timerHeld = held;

  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (!pins.write) {
      pins.data = prgByte(board, cartridge, address);
      return true;
    }
    if ((pins.data & 0x80) != 0) {
      // NESdev wiki, "MMC1", Load register and Reset: bit 7 clears the shift register and
      // ORs $0C into control; "the CHR bank mode and nametable arrangement are not
      // altered". Never ignored.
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
  if (address >= 0x6000 && !prgRam.empty() && prgRamEnabled(board)) {
    // NESdev wiki, "NES-EVENT", Parts: "8K of PRG RAM", at $6000-$7FFF.
    boards::accessPrgRam(pins, prgRam, address & 0x1FFF);
    return true;
  }
  return false;
}

bool ppuAccess(NesEvent& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  board.ppuA12 = (address & 0x1000) != 0;
  // NESdev wiki, "MMC1", Control, bits 1-0; "NES-EVENT", the infobox: "H, V, or 1,
  // switchable".
  boards::driveCiram(pins, mirroring(board, cartridge));
  if (address >= 0x2000) return false;
  // NESdev wiki, "NES-EVENT", Disch Notes: "This mapper has 8k CHR-RAM, and it is not
  // swappable"; Register: bit 0 "Not used".
  boards::accessChr(cartridge, pins, chrRam, address & 0x1FFF);
  return true;
}

Mirroring mirroring(const NesEvent& board, const Cartridge&) noexcept {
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

bool irqAsserted(const NesEvent& board) noexcept {
  // NESdev wiki, "NES-EVENT", the infobox: IRQ Yes; Disch Notes, IRQ Counter.
  return board.irq;
}

std::int16_t audioLevel(const NesEvent&) noexcept {
  return 0;
}

}  // namespace neasant
