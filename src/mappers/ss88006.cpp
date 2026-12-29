#include "neasant/mappers/ss88006.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// One CPU cycle of the counter (NESdev wiki, "INES Mapper 018", IRQ counter size: "When
// enabled, the counter counts down", bits 3-1 "Don't propagate counter borrow to bit 12 / bit 8
// / bit 4; instead assert IRQ", "F overrides E overrides T. If none are set, the counter is 16
// bits wide"; Disch's Notes, IRQ: "If the counter is less than 16 bits, the high bits are not
// altered by IRQ counter clocking; they retain their value", the $1232 example). The flags are
// read as they stand at the cycle's start, so a write acts from the next cycle.
void counterCycle(Ss88006& board) noexcept {
  if (!board.irqEnabled) return;
  unsigned mask = 0xFFFFu;
  if ((board.irqCounterSize & 0x4u) != 0) {
    mask = 0x000Fu;
  } else if ((board.irqCounterSize & 0x2u) != 0) {
    mask = 0x00FFu;
  } else if ((board.irqCounterSize & 0x1u) != 0) {
    mask = 0x0FFFu;
  }
  const unsigned counter = board.irqCounter;
  if ((counter & mask) == 0) {
    board.irqCounter = static_cast<std::uint16_t>((counter & ~mask) | mask);
    board.irqPending = true;
  } else {
    board.irqCounter = static_cast<std::uint16_t>((counter & ~mask) | ((counter - 1u) & mask));
  }
}

// A write to $8000-$FFFF (the lead: "connected only to A12-A14, A0-A1, and D0-D3"; Disch's
// Notes: "Range,Mask: $8000-FFFF, $F003", "Only low 4 bits of written value significant", "2
// regs combined to get an 8-bit page number").
void registerWrite(Ss88006& board, std::size_t address, unsigned data) noexcept {
  const unsigned nibble = data & 0x0Fu;
  const auto group = static_cast<unsigned>(address >> 12) & 7u;
  const auto index = static_cast<unsigned>(address) & 3u;
  // A select's low nibble at the even address of its pair and its high part at the odd one,
  // within the bits the select keeps.
  const auto pair = [&](std::uint8_t& select, unsigned highBits) {
    if ((index & 1u) == 0) {
      select = static_cast<std::uint8_t>((select & 0xF0u) | nibble);
    } else {
      select = static_cast<std::uint8_t>((select & 0x0Fu) | (nibble & highBits) << 4);
    }
  };
  switch (group) {
    case 0:
      // PRG Select 0 low ($8000), high ($8001): "LLLL Low 4 bits", "..HH High 2 bits"; PRG
      // Select 1 ($8002, $8003).
      pair(board.prgBanks[index >> 1], 0x3u);
      break;
    case 1:
      if (index < 2) {
        // PRG Select 2 ($9000, $9001).
        pair(board.prgBanks[2], 0x3u);
      } else if (index == 2) {
        // PRG RAM protect ($9002): ".... ..WR", "PRG RAM chip enable (0: disable; 1: enable)",
        // "Write protection (0: deny writes; 1: allow writes)".
        board.prgRamEnabled = (nibble & 0x1u) != 0;
        board.prgRamWritable = (nibble & 0x2u) != 0;
      }
      // $9003: the page lists no register there.
      break;
    case 2:
    case 3:
    case 4:
    case 5:
      // CHR Select 0 low ($A000), high ($A001): "LLLL Low 4 bits", "HHHH High 4 bits"; CHR
      // Selects 1…7 ($A002-$DFFF) and their table.
      pair(board.chrBanks[2 * (group - 2) + (index >> 1)], 0xFu);
      break;
    case 6: {
      // IRQ reload value ($E000-$EFFF): "a 16-bit reload value, split into four four-bit
      // numbers, least significant four bits first".
      const unsigned shift = 4 * index;
      board.irqReload = static_cast<std::uint16_t>((board.irqReload & ~(0x000Fu << shift)) |
                                                   nibble << shift);
      break;
    }
    default:
      switch (index) {
        case 0:
          // IRQ reload ($F000): "Any write to this register will immediately reload the IRQ
          // counter from the above reload value and acknowledge the IRQ"; Disch's Notes: "full
          // 16 bits are copied, regardless of current 'S' value".
          board.irqCounter = board.irqReload;
          board.irqPending = false;
          break;
        case 1:
          // IRQ counter size ($F001): ".... FETC", "Writes to this register also acknowledge
          // the IRQ".
          board.irqEnabled = (nibble & 0x1u) != 0;
          board.irqCounterSize = static_cast<std::uint8_t>(nibble >> 1);
          board.irqPending = false;
          break;
        case 2:
          // Mirroring Control ($F002): ".... ..MM".
          board.nametable = static_cast<std::uint8_t>(nibble & 0x3u);
          break;
        default:
          // Expansion sound ($F003): "NNNN NNRS", the speech IC's lines, held whole.
          board.sound = static_cast<std::uint8_t>(data);
          break;
      }
      break;
  }
}

}  // namespace

bool cpuCycle(Ss88006& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  counterCycle(board);

  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.romSelect()) {
    // Banks: "CPU $6000-$7FFF: 8 KB PRG RAM bank (optional)"; PRG RAM protect: the chip enable
    // and the write protection, a denied write taken and landing nowhere (the MMC3's reading).
    if (address < 0x6000 || !board.prgRamEnabled || cartridge.prgRamBytes == 0) return false;
    if (!pins.write || board.prgRamWritable) {
      boards::accessPrgRam(pins, prgRam, address - 0x6000);
    }
    return true;
  }
  if (pins.write) {
    registerWrite(board, address, pins.data);
    return true;
  }
  // Banks: "$8000-$9FFF", "$A000-$BFFF", "$C000-$DFFF" each "8 KB switchable PRG ROM bank",
  // "$E000-$FFFF: 8 KB PRG ROM bank, fixed to the last bank".
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  const std::size_t window = (address >> 13) & 3u;
  const std::size_t bank = window == 3 ? banks - 1 : board.prgBanks[window] & (banks - 1);
  pins.data = cartridge.prgRom[bank * 8192 + (address & 0x1FFFu)];
  return true;
}

bool ppuAccess(Ss88006& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // Mirroring Control; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks: eight "1 KiB switchable CHR bank" windows from $0000.
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  const std::size_t bank = board.chrBanks[address >> 10] & (banks - 1);
  boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const Ss88006& board, const Cartridge&) noexcept {
  // Mirroring Control: "0: Horizontal (A11)", "1: Vertical (A10)", "2: 1scA (Ground)", "3:
  // 1scB (Vcc)".
  switch (board.nametable & 3u) {
    case 0:
      return Mirroring::Horizontal;
    case 1:
      return Mirroring::Vertical;
    case 2:
      return Mirroring::SingleScreenLower;
    default:
      return Mirroring::SingleScreenUpper;
  }
}

bool irqAsserted(const Ss88006& board) noexcept {
  return board.irqPending;
}

std::int16_t audioLevel(const Ss88006&) noexcept {
  // The infobox: "Audio No"; the speech IC's samples are in a ROM inside it that no image
  // carries.
  return 0;
}

}  // namespace neasant
