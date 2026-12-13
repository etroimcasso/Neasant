#include "neasant/mappers/mmc3.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The CPU cycles PPU A12 stays low before a rise clocks the counter (NESdev wiki, "MMC3",
// IRQ Specifics: "a rising edge after the line has remained low for three falling edges
// of M2").
constexpr std::uint8_t kA12LowCycles = 3;

// The PRG ROM's banks of 8 KB, 2 to 64; boardFor has refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 8192;
}

// The CHR's banks of 1 KB, ROM or RAM, 8 to 256.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return (cartridge.chrRom.empty() ? cartridge.chrRamBytes : cartridge.chrRom.size()) / 1024;
}

// The 8 KB bank a read of $8000-$FFFF reaches (NESdev wiki, "MMC3", PRG Banks, the table):
// with bit 6 of the bank select clear, R6 at $8000 and the second-last bank at $C000; with
// it set, the other way; R7 at $A000 and the last bank at $E000 either way. A bank past the
// ROM's end repeats an earlier one ("Mirroring", Memory Mirroring).
std::size_t prgBank(const Mmc3& board, const Cartridge& cartridge, std::size_t address) noexcept {
  const std::size_t banks = prgBankCount(cartridge);
  const bool swapped = (board.bankSelect & 0x40u) != 0;
  std::size_t bank = 0;
  switch ((address >> 13) & 3u) {
    case 0:
      bank = swapped ? banks - 2 : board.banks[6];
      break;
    case 1:
      bank = board.banks[7];
      break;
    case 2:
      bank = swapped ? board.banks[6] : banks - 2;
      break;
    default:
      bank = banks - 1;
      break;
  }
  return bank & boards::bankMask(banks);
}

// The offset into the CHR a pattern-table address reaches (NESdev wiki, "MMC3", CHR Banks,
// the table): the 1 KB slot is address bits 12-10, its bit 2 inverted while bit 7 of the
// bank select is set; slots 0 and 1 read R0's pair, the odd slot the bank above the even,
// slots 2 and 3 R1's pair, and slots 4-7 R2-R5. A bank past the CHR's end repeats an
// earlier one ("Mirroring", Memory Mirroring).
std::size_t chrOffset(const Mmc3& board, const Cartridge& cartridge, std::size_t address) noexcept {
  std::size_t slot = (address >> 10) & 7u;
  if ((board.bankSelect & 0x80u) != 0) slot ^= 4u;
  const std::size_t bank =
      slot < 4 ? static_cast<std::size_t>(board.banks[slot >> 1]) | (slot & 1u)
               : static_cast<std::size_t>(board.banks[slot - 2]);
  return (bank & boards::bankMask(chrBankCount(cartridge))) * 1024 + (address & 0x3FFu);
}

// One clock of the scanline counter (NESdev wiki, "MMC3", IRQ Specifics, Counter
// operation: "If the IRQ counter is zero and IRQs are enabled ($E001), an IRQ is
// triggered. The 'alternate revision' checks the IRQ counter transition 1→0, whether from
// decrementing or reloading"; the two behaviours at a reload of $00; "NES 2.0
// submappers", 004: submapper 4 the MMC3A and NEC chips). A counter at zero, or a set
// reload flag, loads the latch; anything else counts down. A clock that finds the flag set
// clears it and blocks it until the next clock (IRQ Specifics: the flag "cannot be set
// again until the next clock").
void clockCounter(Mmc3& board, const Cartridge& cartridge) noexcept {
  const std::uint8_t before = board.irqCounter;
  if (board.irqCounter == 0 || board.irqReload) {
    board.irqCounter = board.irqLatch;
  } else {
    --board.irqCounter;
  }
  board.irqReloadBlocked = board.irqReload;
  board.irqReload = false;
  const bool alternate = cartridge.submapper == 4;
  if (board.irqEnabled && board.irqCounter == 0 && !(alternate && before == 0)) {
    board.irqFlag = true;
  }
}

// A write to $8000-$FFFF: bits 14-13 of the address name the pair and bit 0 the register
// (NESdev wiki, "MMC3", Registers: "even addresses select the low register and odd
// addresses the high register"). The infobox has no bus conflicts, so the data lines are
// taken whole.
void writeRegister(Mmc3& board, std::size_t address, std::uint8_t value) noexcept {
  const bool odd = (address & 1u) != 0;
  switch ((address >> 13) & 3u) {
    case 0:
      if (!odd) {
        // Bank select.
        board.bankSelect = value;
        break;
      }
      // Bank data: "R6 and R7 will ignore the top two bits, as the MMC3 has only 6 PRG ROM
      // address lines. R0 and R1 ignore the bottom bit".
      switch (board.bankSelect & 7u) {
        case 0:
        case 1:
          board.banks[board.bankSelect & 7u] = static_cast<std::uint8_t>(value & 0xFEu);
          break;
        case 6:
        case 7:
          board.banks[board.bankSelect & 7u] = static_cast<std::uint8_t>(value & 0x3Fu);
          break;
        default:
          board.banks[board.bankSelect & 7u] = value;
          break;
      }
      break;
    case 1:
      if (!odd) {
        // Nametable arrangement, bit 0.
        board.nametable = static_cast<std::uint8_t>(value & 0x01u);
      } else {
        // PRG RAM protect, bits 7 and 6.
        board.prgRamProtect = static_cast<std::uint8_t>(value & 0xC0u);
      }
      break;
    case 2:
      if (!odd) {
        // IRQ latch.
        board.irqLatch = value;
      } else {
        // IRQ reload: the counter set above 127 at once, the Sharp chip ORing $80 into it,
        // and the reload flag set unless the last clock found it set (IRQ Specifics,
        // Important points and the $C001 reload glitch).
        board.irqCounter = static_cast<std::uint8_t>(board.irqCounter | 0x80u);
        if (!board.irqReloadBlocked) board.irqReload = true;
      }
      break;
    default:
      if (!odd) {
        // IRQ disable: "disable MMC3 interrupts AND acknowledge any pending interrupts".
        board.irqEnabled = false;
        board.irqFlag = false;
      } else {
        // IRQ enable.
        board.irqEnabled = true;
      }
      break;
  }
}

}  // namespace

bool cpuCycle(Mmc3& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // NESdev wiki, "MMC3", IRQ Specifics: the filter counts M2's falling edges while A12 is
  // low, one a CPU cycle, whatever the cycle's address.
  if (!board.ppuA12 && board.a12LowCycles < kA12LowCycles) ++board.a12LowCycles;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    if (pins.write) {
      // A write to the ROM changes nothing in it.
      writeRegister(board, address, pins.data);
    } else {
      pins.data =
          cartridge.prgRom[prgBank(board, cartridge, address) * 8192 + (address & 0x1FFFu)];
    }
    return true;
  }
  // NESdev wiki, "MMC3", Banks: 8 KB of PRG RAM at $6000-$7FFF; PRG RAM protect: bit 7
  // enables the chip, a disabled window reading open bus, and bit 6 denies writes.
  if (address >= 0x6000 && !prgRam.empty() && (board.prgRamProtect & 0x80u) != 0) {
    if (!pins.write || (board.prgRamProtect & 0x40u) == 0) {
      boards::accessPrgRam(pins, prgRam, address - 0x6000);
    }
    return true;
  }
  return false;
}

bool ppuAccess(Mmc3& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "MMC3", IRQ Specifics: the counter is "clocked on each rising edge of
  // filtered A12, no matter what caused it"; a fall starts the count of cycles low again.
  const bool a12 = (address & 0x1000u) != 0;
  if (a12 && !board.ppuA12 && board.a12LowCycles >= kA12LowCycles) {
    clockCounter(board, cartridge);
  }
  if (!a12 && board.ppuA12) board.a12LowCycles = 0;
  board.ppuA12 = a12;
  // NESdev wiki, "MMC3", Nametable arrangement.
  boards::driveCiram(pins, mirroring(board, cartridge));
  if (address >= 0x2000) return false;
  // NESdev wiki, "MMC3", Banks: eight 1 KB CHR windows. A write to CHR ROM changes nothing.
  boards::accessChr(cartridge, pins, chrRam, chrOffset(board, cartridge, address));
  return true;
}

Mirroring mirroring(const Mmc3& board, const Cartridge& cartridge) noexcept {
  // NESdev wiki, "NES 2.0 submappers", 004: submapper 2 has hard-wired mirroring, the
  // TEROM and TFROM solder pads ("TxROM", Solder pad config); "MMC3", Nametable
  // arrangement: "0: horizontal (A10); 1: vertical (A11)".
  if (cartridge.submapper == 2) return cartridge.mirroring;
  return (board.nametable & 0x01u) != 0 ? Mirroring::Horizontal : Mirroring::Vertical;
}

bool irqAsserted(const Mmc3& board) noexcept {
  return board.irqFlag;
}

}  // namespace neasant
