#include "neasant/mappers/vrc24.h"

#include "pins.h"
#include "vrc_irq.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// What a VRC2's read of $6000-$6FFF answers, by board: the VRC4 has no latch; on 350926 the
// latch's bit comes back on bit 0 over the open bus; on 351618 the chip's data-from-EEPROM pin
// is grounded, so bit 0 reads 0; on 351948 the PRG RAM answers the window (NESdev wiki, "VRC2
// and VRC4", Microwire interface).
enum class LatchRead : std::uint8_t { None, Latch, Zero, Ram };

// One board's wiring: the chip, whether its CHR value skips its lowest bit, the two address-line
// pairs, each the CPU line the chip reads as register bit 0 and the one it reads as bit 1 (the
// second pair repeating the first on a board with one wiring), and what a VRC2's latch read
// answers.
struct Wiring {
  bool vrc2 = false;
  bool shifted = false;
  unsigned bit0First = 0;
  unsigned bit1First = 1;
  unsigned bit0Second = 0;
  unsigned bit1Second = 1;
  LatchRead latchRead = LatchRead::None;
};

// The wiring a cartridge's mapper and submapper name, as boardFor has accepted the pair. Under
// submapper 0 mappers 21, 23 and 25 answer both of their boards' pairings as a VRC4: 21 VRC4a
// (A1, A2) and VRC4c (A6, A7); 23 VRC2b and VRC4f (A0, A1) and VRC4e (A2, A3); 25 VRC2c and
// VRC4b (A1, A0) and VRC4d (A3, A2). A submapper names one board: 21:1 VRC4a (352398), 21:2
// VRC4c (352889), 23:1 VRC4f, 23:2 VRC4e (352396), 23:3 VRC2b (350926), 25:1 VRC4b (351406),
// 25:2 VRC4d (352400), 25:3 VRC2c (351948). Mapper 22 is VRC2a (351618) alone, (A1, A0), its CHR
// lines shifted (NESdev wiki, "VRC2 and VRC4", Variations, both tables, iNES mappers; "NES 2.0
// submappers", 021 / 023 / 025).
Wiring wiringFor(const Cartridge& cartridge) noexcept {
  const auto pair = [](unsigned bit0, unsigned bit1) {
    return Wiring{.bit0First = bit0, .bit1First = bit1, .bit0Second = bit0, .bit1Second = bit1};
  };
  const auto both = [](unsigned a0, unsigned a1, unsigned b0, unsigned b1) {
    return Wiring{.bit0First = a0, .bit1First = a1, .bit0Second = b0, .bit1Second = b1};
  };
  switch (cartridge.mapper) {
    case 21:
      if (cartridge.submapper == 1) return pair(1, 2);
      if (cartridge.submapper == 2) return pair(6, 7);
      return both(1, 2, 6, 7);
    case 22: {
      Wiring wiring = pair(1, 0);
      wiring.vrc2 = true;
      wiring.shifted = true;
      wiring.latchRead = LatchRead::Zero;
      return wiring;
    }
    case 23:
      if (cartridge.submapper == 1) return pair(0, 1);
      if (cartridge.submapper == 2) return pair(2, 3);
      if (cartridge.submapper == 3) {
        Wiring wiring = pair(0, 1);
        wiring.vrc2 = true;
        wiring.latchRead = LatchRead::Latch;
        return wiring;
      }
      return both(0, 1, 2, 3);
    default:
      if (cartridge.submapper == 1) return pair(1, 0);
      if (cartridge.submapper == 2) return pair(3, 2);
      if (cartridge.submapper == 3) {
        Wiring wiring = pair(1, 0);
        wiring.vrc2 = true;
        wiring.latchRead = LatchRead::Ram;
        return wiring;
      }
      return both(1, 0, 3, 2);
  }
}

// The register index a write's address selects: bit 0 from either pair's first line and bit 1
// from either pair's second, the two pairings never overlapping (NESdev wiki, "VRC2 and VRC4",
// iNES mappers: "each implements two address mappings at the same time").
unsigned registerIndex(const Wiring& wiring, std::size_t address) noexcept {
  const auto line = [address](unsigned n) { return static_cast<unsigned>(address >> n) & 1u; };
  const unsigned bit0 = line(wiring.bit0First) | line(wiring.bit0Second);
  const unsigned bit1 = line(wiring.bit1First) | line(wiring.bit1Second);
  return bit0 | bit1 << 1;
}

// A write to $8000-$FFFF, by address bits 14-12 and the register index (NESdev wiki, "VRC2 and
// VRC4", Registers: PRG Select 0 and 1, Nametable Arrangement, PRG Swap Mode and PRG RAM
// Control, VRC4 External Select, CHR Selects and its table, IRQ Control ($F00x) VRC4; "VRC IRQ").
void writeRegister(Vrc24& board, const Wiring& wiring, std::size_t address, std::uint8_t data) {
  const unsigned index = registerIndex(wiring, address);
  const unsigned group = static_cast<unsigned>(address >> 12) & 7u;
  switch (group) {
    case 0:
      // PRG Select 0: "...P PPPP", at every index.
      board.prgBanks[0] = static_cast<std::uint8_t>(data & 0x1Fu);
      break;
    case 2:
      // PRG Select 1: "...P PPPP", at every index.
      board.prgBanks[1] = static_cast<std::uint8_t>(data & 0x1Fu);
      break;
    case 1:
      if (wiring.vrc2) {
        // Nametable Arrangement: "VRC2 supports only horizontal or vertical arrangement, m bit
        // is ignored", at every index.
        board.nametable = static_cast<std::uint8_t>(data & 0x01u);
      } else if (index == 0) {
        // "VRC4 only has this register at $9000 only."
        board.nametable = static_cast<std::uint8_t>(data & 0x03u);
      } else if (index == 2) {
        // PRG Swap Mode, PRG RAM Control: ".... ..MW". Index 1 is no register on the VRC4, and
        // index 3, the external select, drives nothing on a cartridge.
        board.swapMode = (data & 0x02u) != 0;
        board.prgRamEnabled = (data & 0x01u) != 0;
      }
      break;
    case 3:
    case 4:
    case 5:
    case 6: {
      // CHR Selects: two registers a group, the low four bits at an even index and the high
      // part at an odd one, "VRC2 only has 4 high bits of CHR select, bit h is ignored".
      std::uint16_t& bank = board.chrBanks[2 * (group - 3) + (index >> 1)];
      if ((index & 1u) == 0) {
        bank = static_cast<std::uint16_t>((bank & ~0x000Fu) | (data & 0x0Fu));
      } else {
        const unsigned high = wiring.vrc2 ? (data & 0x0Fu) : (data & 0x1Fu);
        bank = static_cast<std::uint16_t>((bank & 0x000Fu) | high << 4);
      }
      break;
    }
    default:
      // IRQ Control ($F00x) VRC4: the latch's low nibble, its high nibble, the control and the
      // acknowledge; the VRC2 has no interrupt unit.
      if (wiring.vrc2) break;
      switch (index) {
        case 0:
          boards::vrcIrqWriteLatchLow(board.irq, data);
          break;
        case 1:
          boards::vrcIrqWriteLatchHigh(board.irq, data);
          break;
        case 2:
          boards::vrcIrqWriteControl(board.irq, data);
          break;
        default:
          boards::vrcIrqAcknowledge(board.irq);
          break;
      }
      break;
  }
}

// An access to $6000-$7FFF (NESdev wiki, "VRC2 and VRC4", Banks; PRG Swap Mode and PRG RAM
// Control; VRC2 vs VRC4: "the RAM decoding circuit that's part of the VRC4 itself only decodes
// RAM from $6000-$6FFF"; Microwire interface; "NES 2.0 submappers", 023: 3 and 025: 3).
bool accessWindow(Vrc24& board, const Cartridge& cartridge, const Wiring& wiring, CpuPins& pins,
                  std::span<std::uint8_t> prgRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  const bool latchRange = address < 0x7000;
  const bool carried = cartridge.prgRamBytes != 0;
  if (!wiring.vrc2) {
    // PRG RAM Enable "0: $6000-$7FFF is unmapped, returns open bus PRG RAM cannot be written".
    if (!board.prgRamEnabled || !carried) return false;
    // 2 KB inside the chip's own decode, "mirrored once"; 8 KB through the external circuit.
    if (cartridge.prgRamBytes == 2048 && !latchRange) return false;
    boards::accessPrgRam(pins, prgRam, address - 0x6000);
    return true;
  }
  // Microwire interface: ".... ...L 1-bit latch value (r/w)"; "Reads from $7000-7FFF only ever
  // return open bus"; "only 351948 contains any RAM".
  if (pins.write && latchRange) board.latch = (pins.data & 0x01u) != 0;
  if (wiring.latchRead == LatchRead::Ram) {
    if (carried) {
      boards::accessPrgRam(pins, prgRam, address - 0x6000);
      return true;
    }
    return pins.write && latchRange;
  }
  if (!latchRange) return false;
  if (!pins.write) {
    // "the LSB agrees with the last value written and the upper seven bits are open bus" on
    // 350926; on 351618 the pin is grounded.
    const bool bit = wiring.latchRead == LatchRead::Latch && board.latch;
    pins.data = static_cast<std::uint8_t>((pins.data & 0xFEu) | (bit ? 1u : 0u));
  }
  return true;
}

}  // namespace

bool cpuCycle(Vrc24& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  const Wiring wiring = wiringFor(cartridge);
  // NESdev wiki, "VRC IRQ", Operation: the unit counts CPU cycles whatever the address. It
  // moves before the access, so a control or acknowledge write in this cycle acts on the unit
  // as the step left it.
  if (!wiring.vrc2) boards::vrcIrqCycle(board.irq);

  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.romSelect()) {
    if (address < 0x6000) return false;
    return accessWindow(board, cartridge, wiring, pins, prgRam);
  }
  if (pins.write) {
    writeRegister(board, wiring, address, pins.data);
    return true;
  }
  // Banks: "$8000-$9FFF (or $C000-$DFFF): 8 KiB switchable PRG ROM bank", "$A000-$BFFF: 8 KiB
  // switchable PRG ROM bank", "$C000-$DFFF (or $8000-$9FFF): 8 KiB PRG ROM bank, fixed to the
  // second-to-last bank", "$E000-$FFFF: 8 KiB PRG ROM bank, fixed to the last bank".
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  std::size_t bank = 0;
  switch ((address >> 13) & 3u) {
    case 0:
      bank = board.swapMode ? banks - 2 : board.prgBanks[0];
      break;
    case 1:
      bank = board.prgBanks[1];
      break;
    case 2:
      bank = board.swapMode ? board.prgBanks[0] : banks - 2;
      break;
    default:
      bank = banks - 1;
      break;
  }
  pins.data = cartridge.prgRom[(bank & (banks - 1)) * 8192 + (address & 0x1FFFu)];
  return true;
}

bool ppuAccess(Vrc24& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "VRC2 and VRC4", Nametable Arrangement; "Cartridge connector", CIRAM A10 and
  // /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks, Common: eight "1 KiB switchable CHR bank" windows; CHR Selects: "On VRC2a (mapper
  // 22), the low bit is ignored (right shift value by 1)".
  std::size_t bank = board.chrBanks[address >> 10];
  if (cartridge.mapper == 22) bank >>= 1;
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  boards::accessChr(cartridge, pins, chrRam, (bank & (banks - 1)) * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const Vrc24& board, const Cartridge&) noexcept {
  // NESdev wiki, "VRC2 and VRC4", Nametable Arrangement: "0: Horizontal (PPU A10) 1: Vertical
  // (PPU A11) 2: Single-screen A (GND), VRC4 only 3: Single-screen B (VCC), VRC4 only", the
  // page naming each value by the line CIRAM A10 follows.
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

bool irqAsserted(const Vrc24& board) noexcept {
  return board.irq.pending;
}

std::int16_t audioLevel(const Vrc24&) noexcept {
  return 0;
}

}  // namespace neasant
