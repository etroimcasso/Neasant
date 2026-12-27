#include "neasant/mappers/vrc7.h"

#include "opll.h"
#include "pins.h"
#include "vrc_irq.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The CPU cycles the chip takes after a write to its address port and after one to its data
// port: the manual's 12 and 84 cycles of the 3.579545 MHz clock at two a CPU cycle, the page's
// "at least 6 CPU clock cycles" and "at least 42 CPU clock cycles" (NESdev wiki, "VRC7 audio",
// Audio Register Select, Audio Register Write; Yamaha, "YM2413 Application Manual", II-4, Table
// II-2).
constexpr std::uint8_t kAddressWait = 6;
constexpr std::uint8_t kDataWait = 42;

// Whether a write's address has the register line set: CPU address line 4 on the board that
// reads it (submapper 2, Lagrange Point's VRC7a), line 3 on the other (submapper 1, Tiny Toon
// Adventures 2's VRC7b), and either under submapper 0, which names neither board (NESdev wiki,
// "VRC7", Registers: "VRC7b uses A3 to select registers ($x008)", "VRC7a uses A4 to select
// registers ($x010)"; "NES 2.0 submappers", 085).
bool registerLine(const Cartridge& cartridge, std::size_t address) noexcept {
  const bool line3 = (address & 0x08u) != 0;
  const bool line4 = (address & 0x10u) != 0;
  if (cartridge.submapper == 1) return line3;
  if (cartridge.submapper == 2) return line4;
  return line3 || line4;
}

// Whether the board carries the ceramic resonator the sound core needs: every board but Tiny
// Toon Adventures 2's, submapper 1 (NESdev wiki, "VRC7", Registers: "in the former board the
// ceramic resonator necessary for the sound hardware to work is missing"; "VRC7 audio", the
// lead).
bool hasResonator(const Cartridge& cartridge) noexcept {
  return cartridge.submapper != 1;
}

// A write to $9010 or $9030 and their pairs: the address port with CPU address line 5 clear, the
// data port with it set, each taken only while the chip's wait has run out, the reset bit is
// clear and the resonator is there, and then starting its own wait; otherwise nothing changes,
// the wait's count included (NESdev wiki, "VRC7 audio", Audio Register Select, Audio Register
// Write: "Addresses $9010 and $9030 differ in bit A5. This signal corresponds to A0 (pin 10) of
// a YM2413", "the program must not write"; Audio Reset: "Writes to $9010 and $9030 are
// disregarded while this bit is set"; Yamaha, "YM2413 Application Manual", II-3: the CS, WE, A0
// table; II-4: "If the wait time is not observed data will be uncertain").
void writeSoundPort(Vrc7& board, const Cartridge& cartridge, std::size_t address,
                    std::uint8_t data) noexcept {
  if (!hasResonator(cartridge) || board.audioReset || board.audioBusy != 0) return;
  if ((address & 0x20u) == 0) {
    board.audioRegister = data;
    board.audioBusy = kAddressWait;
  } else {
    boards::opllWrite(board.opll, board.audioRegister, data);
    board.audioBusy = kDataWait;
  }
}

// A write to $8000-$FFFF, by address bits 14-12 and the register line (NESdev wiki, "VRC7",
// Registers: PRG Select 0 "..PP PPPP", PRG Select 1, PRG Select 2, CHR Select 0…7 and its table,
// Nametable Arrangement Control "RS.. ..MM", IRQ Control "$E008, $E010: IRQ Latch; $F000: IRQ
// Control; $F008, $F010: IRQ Acknowledge"; "VRC7 audio", Audio Reset "RSxx xxMM": "Setting this
// bit will silence the expansion audio and clear its registers"; "VRC IRQ").
void writeRegister(Vrc7& board, const Cartridge& cartridge, std::size_t address,
                   std::uint8_t data) {
  const std::size_t line = registerLine(cartridge, address) ? 1 : 0;
  switch (static_cast<unsigned>(address >> 12) & 7u) {
    case 0:
      board.prgBanks[line] = static_cast<std::uint8_t>(data & 0x3Fu);
      break;
    case 1:
      if (line == 0) {
        board.prgBanks[2] = static_cast<std::uint8_t>(data & 0x3Fu);
      } else {
        writeSoundPort(board, cartridge, address, data);
      }
      break;
    case 2:
    case 3:
    case 4:
    case 5: {
      const std::size_t group = (static_cast<std::size_t>(address >> 12) & 7u) - 2;
      board.chrBanks[group * 2 + line] = data;
      break;
    }
    case 6:
      if (line == 0) {
        // Bits 1-0 the arrangement, bit 6 the sound reset, bit 7 the PRG RAM enable; bits 5-2
        // drive nothing.
        board.nametable = static_cast<std::uint8_t>(data & 0x03u);
        board.audioReset = (data & 0x40u) != 0;
        board.prgRamEnabled = (data & 0x80u) != 0;
        if (board.audioReset) boards::opllReset(board.opll);
      } else {
        boards::vrcIrqWriteLatch(board.irq, data);
      }
      break;
    default:
      if (line == 0) {
        boards::vrcIrqWriteControl(board.irq, data);
      } else {
        boards::vrcIrqAcknowledge(board.irq);
      }
      break;
  }
}

// Whether the sound core takes a clock: on the board with the resonator while the reset bit is
// clear (NESdev wiki, "VRC7 audio", Audio Reset: "Setting this bit will silence the expansion
// audio"; Yamaha, "YM2413 Application Manual", II-3 IC).
bool coreRuns(const Vrc7& board, const Cartridge& cartridge) noexcept {
  return hasResonator(cartridge) && !board.audioReset;
}

}  // namespace

bool cpuCycle(Vrc7& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // NESdev wiki, "VRC IRQ", Operation: the unit counts CPU cycles whatever the address; "VRC7
  // audio", Channels: the chip's clock runs at "roughly twice the NTSC NES CPU clock rate", two
  // clocks a CPU cycle, one each side of the access. The unit, the wait and the first clock move
  // before the access, so a write in this cycle acts on them from the next; the second clock
  // reads the reset bit as the access left it.
  boards::vrcIrqCycle(board.irq);
  if (board.audioBusy != 0) --board.audioBusy;
  if (coreRuns(board, cartridge)) boards::opllClock(board.opll);

  const bool decoded = [&] {
    const auto address = static_cast<std::size_t>(pins.address);
    if (!pins.romSelect()) {
      // Banks: "$6000-$7FFF: 8 KiB PRG-RAM bank, fixed"; Nametable Arrangement Control, bit 7
      // "PRG RAM enable (1: enable PRG RAM, 0: protect)".
      if (address < 0x6000 || !board.prgRamEnabled || cartridge.prgRamBytes == 0) return false;
      boards::accessPrgRam(pins, prgRam, address - 0x6000);
      return true;
    }
    if (pins.write) {
      writeRegister(board, cartridge, address, pins.data);
      return true;
    }
    // Banks: three "8 KiB switchable PRG-ROM bank" windows from $8000, and "$E000-$FFFF: 8 KiB
    // PRG-ROM bank, fixed to the last bank".
    const std::size_t banks = cartridge.prgRom.size() / 8192;
    const std::size_t window = (address >> 13) & 3u;
    const std::size_t bank =
        window == 3 ? banks - 1 : (board.prgBanks[window] & boards::bankMask(banks));
    pins.data = cartridge.prgRom[bank * 8192 + (address & 0x1FFFu)];
    return true;
  }();

  if (coreRuns(board, cartridge)) boards::opllClock(board.opll);
  return decoded;
}

bool ppuAccess(Vrc7& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "VRC7", Nametable Arrangement Control; "Cartridge connector", CIRAM A10 and
  // /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks, PPU: eight "1 KiB switchable CHR bank" windows from $0000; "If CHR-RAM is used
  // instead of CHR-ROM, the banking feature is still functional".
  const std::size_t chrBytes =
      cartridge.chrRom.empty() ? cartridge.chrRamBytes : cartridge.chrRom.size();
  const std::size_t bank = board.chrBanks[address >> 10] & boards::bankMask(chrBytes / 1024);
  boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const Vrc7& board, const Cartridge&) noexcept {
  // Nametable Arrangement Control: "0: Horizontal (PPU A10) 1: Vertical (PPU A11) 2:
  // Single-screen A (GND) 3: Single-screen B (VCC)", named here by the line CIRAM A10 follows
  // ("Mirroring": Vertical, CIRAM A10 from PPU A10; Horizontal, from PPU A11; Single-Screen).
  switch (board.nametable) {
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

bool irqAsserted(const Vrc7& board) noexcept {
  return board.irq.pending;
}

std::int16_t audioLevel(const Vrc7& board) noexcept {
  return boards::opllLevel(board.opll);
}

}  // namespace neasant
