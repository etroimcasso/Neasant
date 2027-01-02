#include "neasant/mappers/bandai_fcg.h"

#include "i2c_eeprom.h"
#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The EEPROM's array: the X24C01's 128 bytes on mapper 159 and the 24C02's 256 on mapper 16, the
// whole of the PRG RAM on a cartridge that carries one ("INES Mapper 159", the lead: "a 128-byte
// serial EEPROM (X24C01)"; "INES Mapper 016", the lead: "the LZ93D50 ASIC with no or 256 bytes
// of EEPROM"; 24C02C data sheet, Description: "256 x 8-bit memory").
std::size_t eepromBytes(const Cartridge& cartridge) noexcept {
  return cartridge.mapper == 159 ? 128 : 256;
}

// Whether the LZ93D50 answers alone, the FCG-1/2's range nobody's: under submapper 5, and on
// mapper 159 ("INES Mapper 016", the submapper table, 5: "Responds only in the CPU $8000-$FFFF
// address range"; "INES Mapper 159", Registers: "the same way as INES Mapper 016, submapper 5").
bool lz93d50Alone(const Cartridge& cartridge) noexcept {
  return cartridge.submapper == 5 || cartridge.mapper == 159;
}

// Whether the board leaves the EEPROM's data line to the device and the pull-up: with the
// direction bit set, whatever bit 6 holds, or with bit 6 set; with both clear it pulls the line
// low ("INES Mapper 016", EEPROM Control: "Direction bit (1=Enable Read)", "I²C SDA"; 24C02C
// data sheet, 2.1: "It is an open drain terminal").
bool releasesDataLine(const BandaiFcg& board) noexcept {
  return board.eepromRead || board.eepromData;
}

// One CPU cycle of the counter ("INES Mapper 016", IRQ Latch/Counter: "If counting is enabled,
// the counter decreases on every M2 cycle. When it holds a value of zero, an IRQ is generated").
// The enable is read as it stands at the cycle's start, so a write acts from the next cycle; the
// counter runs on past zero, wrapping to $FFFF.
void counterCycle(BandaiFcg& board) noexcept {
  if (!board.irqEnabled) return;
  board.irqCounter = static_cast<std::uint16_t>(board.irqCounter - 1u);
  if (board.irqCounter == 0) board.irq = true;
}

// A write to the control register, nibble $A ("INES Mapper 016", IRQ Control: "Writing to this
// register acknowledges a pending IRQ"; "On the LZ93D50 (Submapper 5), writing to this register
// also copies the latch to the actual counter"; "If a write to this register enables counting
// while the counter is holding a value of zero, an IRQ is generated immediately"), the three in
// that order.
void controlWrite(BandaiFcg& board, unsigned data, bool lz93d50) noexcept {
  board.irq = false;
  board.irqEnabled = (data & 0x01u) != 0;
  if (lz93d50) board.irqCounter = board.irqLatch;
  if (board.irqEnabled && board.irqCounter == 0) board.irq = true;
}

// A write to a register in either range ("INES Mapper 016", Registers, the masks $E00F and
// $800F: the address's low nibble names the register and nothing else of it counts).
void registerWrite(BandaiFcg& board, const Cartridge& cartridge, std::size_t address,
                   unsigned data, bool lz93d50, std::span<std::uint8_t> prgRam) noexcept {
  const auto nibble = static_cast<unsigned>(address) & 0x0Fu;
  switch (nibble) {
    case 0x0:
    case 0x1:
    case 0x2:
    case 0x3:
    case 0x4:
    case 0x5:
    case 0x6:
    case 0x7:
      // CHR Bank Select: "CCCC CCCC: 1 KiB CHR bank number".
      board.chrBanks[nibble] = static_cast<std::uint8_t>(data);
      break;
    case 0x8:
      // PRG-ROM Bank Select: ".... PPPP".
      board.prgBank = static_cast<std::uint8_t>(data & 0x0Fu);
      break;
    case 0x9:
      // Nametable Arrangement Select: ".... ..MM".
      board.nametable = static_cast<std::uint8_t>(data & 0x03u);
      break;
    case 0xA:
      controlWrite(board, data, lz93d50);
      break;
    case 0xB:
      // IRQ Latch/Counter, the low byte: the LZ93D50's latch, the FCG-1/2's counter itself.
      if (lz93d50) {
        board.irqLatch = static_cast<std::uint16_t>((board.irqLatch & 0xFF00u) | data);
      } else {
        board.irqCounter = static_cast<std::uint16_t>((board.irqCounter & 0xFF00u) | data);
      }
      break;
    case 0xC:
      // IRQ Latch/Counter, the high byte likewise.
      if (lz93d50) {
        board.irqLatch = static_cast<std::uint16_t>((board.irqLatch & 0x00FFu) | data << 8);
      } else {
        board.irqCounter = static_cast<std::uint16_t>((board.irqCounter & 0x00FFu) | data << 8);
      }
      break;
    case 0xD:
      // EEPROM Control: "RDC. ....", bit 5 "I²C SCL", bit 6 "I²C SDA", bit 7 "Direction bit
      // (1=Enable Read)"; "This register only exists on the LZ93D50 (Submapper 5), and only has an
      // effect if a 24C02 EEPROM is present". The direction bit releases the board's drive of the
      // data line, the bus being open-drain (24C02C data sheet, 2.1).
      if (!lz93d50) break;
      board.eepromClock = (data & 0x20u) != 0;
      board.eepromData = (data & 0x40u) != 0;
      board.eepromRead = (data & 0x80u) != 0;
      if (cartridge.prgRamBytes == eepromBytes(cartridge)) {
        boards::i2cPresent(board.eeprom, board.eepromClock, releasesDataLine(board), prgRam);
      }
      break;
    default:
      // $E and $F: the page names no register there.
      break;
  }
}

}  // namespace

bool cpuCycle(BandaiFcg& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  counterCycle(board);

  const auto address = static_cast<std::size_t>(pins.address);
  const std::uint8_t submapper = cartridge.submapper;
  if (pins.romSelect()) {
    // The submapper table: under 4 the FCG-1/2 "Responds only in the CPU $6000-$7FFF address
    // range", under 5 the LZ93D50 "only in the CPU $8000-$FFFF address range", under 0 both "in
    // their respective CPU address ranges"; mapper 159 as submapper 5.
    if (pins.write) {
      if (submapper != 4) registerWrite(board, cartridge, address, pins.data, true, prgRam);
      return true;
    }
    // Banks: "CPU $8000-$BFFF: 16 KiB switchable PRG ROM bank; CPU $C000-$FFFF: 16 KiB PRG ROM
    // bank, fixed to the last bank".
    const std::size_t banks = cartridge.prgRom.size() / 16384;
    const std::size_t bank =
        (address & 0x4000u) != 0 ? banks - 1 : board.prgBank & boards::bankMask(banks);
    pins.data = cartridge.prgRom[bank * 16384 + (address & 0x3FFFu)];
    return true;
  }
  if (address < 0x6000) return false;
  if (pins.write) {
    if (lz93d50Alone(cartridge)) return false;
    registerWrite(board, cartridge, address, pins.data, false, prgRam);
    return true;
  }
  // Read Serial EEPROM ("$6000-$7FFF read, Submapper 5 only"): bit 4 "Data out from I²C
  // EEPROM", the other seven "Open bus"; answered while the direction bit is set on a cartridge
  // that carries the EEPROM, the line as the device and the board's released drive leave it.
  if (submapper == 4 || cartridge.prgRamBytes != eepromBytes(cartridge) || !board.eepromRead) {
    return false;
  }
  const bool line = boards::i2cDataLine(board.eeprom, releasesDataLine(board));
  pins.data = static_cast<std::uint8_t>((pins.data & ~0x10u) | (line ? 0x10u : 0x00u));
  return true;
}

bool ppuAccess(BandaiFcg& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // Nametable Arrangement Select; "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks: eight "1 KiB switchable CHR bank" windows from $0000.
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  const std::size_t bank = board.chrBanks[address >> 10] & boards::bankMask(banks);
  boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const BandaiFcg& board, const Cartridge&) noexcept {
  // Nametable Arrangement Select: "0: Horizontal (A10), 1: Vertical (A11), 2: One-screen, page 0
  // (GND), 3: One-screen, page 1 (VCC)", the PPU line CIRAM A10 follows in parentheses.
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

bool irqAsserted(const BandaiFcg& board) noexcept {
  return board.irq;
}

std::int16_t audioLevel(const BandaiFcg&) noexcept {
  // The Bandai chips have no sound hardware.
  return 0;
}

}  // namespace neasant
