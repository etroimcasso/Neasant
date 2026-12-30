#include "neasant/mappers/tc0690.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The CPU cycles PPU A12 stays low before a rise clocks the counter (NESdev wiki, "MMC3", IRQ
// Specifics: "a rising edge after the line has remained low for three falling edges of M2").
constexpr std::uint8_t kA12LowCycles = 3;

// The CPU cycles from a clock that trips the counter to the output's rise (NESdev wiki, "INES
// Mapper 048", IRQs: "about a 4 CPU cycle delay from the normal MMC3 IRQ time").
constexpr std::uint8_t kIrqDelayCycles = 4;

// One clock of the scanline counter (NESdev wiki, "MMC3", IRQ Specifics, Counter operation:
// "When the IRQ is clocked (filtered A12 0→1), the counter value is checked - if zero or the
// reload flag is true, it's reloaded with the IRQ latched value at $C000; otherwise, it
// decrements. If the IRQ counter is zero and IRQs are enabled ($E001), an IRQ is triggered";
// "INES Mapper 048", IRQs: "exactly like MMC3's" with the trip "about a 4 CPU cycle delay"
// later). A clock that finds the reload flag set clears it and blocks it until the next clock
// (IRQ Specifics: the flag "cannot be set again until the next clock"). Every clock that leaves
// the counter at zero while the output is enabled starts the delay, a trip already on its way
// counting again from the start.
void clockCounter(Tc0690& board) noexcept {
  if (board.irqCounter == 0 || board.irqReload) {
    board.irqCounter = board.irqLatch;
  } else {
    --board.irqCounter;
  }
  board.irqReloadBlocked = board.irqReload;
  board.irqReload = false;
  if (board.irqEnabled && board.irqCounter == 0) board.irqDelay = kIrqDelayCycles;
}

// A write to $8000-$FFFF (NESdev wiki, "INES Mapper 048", Registers: "Range,Mask: $8000-FFFF,
// $E003"): address bits 14-13 name the group and bits 1-0 the register in it. The infobox has
// no bus conflicts, so the data lines are taken whole.
void writeRegister(Tc0690& board, std::size_t address, std::uint8_t value) noexcept {
  const std::size_t index = ((address >> 13) & 3u) << 2 | (address & 3u);
  switch (index) {
    case 0:
    case 1:
      // "$8000: PRG Reg 0 (8k @ $8000)", "$8001: PRG Reg 1 (8k @ $A000)": six bits, as the
      // TC0190's ("INES Mapper 033", Registers); bit 6 drives nothing, the mirroring having its
      // own register.
      board.prgBanks[index] = static_cast<std::uint8_t>(value & 0x3Fu);
      break;
    case 2:
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
      // "$8002: CHR Reg 0 (2k @ $0000)", "$8003: CHR Reg 1 (2k @ $0800)", "$A000: CHR Reg 2 (1k
      // @ $1000)" through "$A003: CHR Reg 5 (1k @ $1C00)", each the byte whole.
      board.chrBanks[index - 2] = value;
      break;
    case 8:
      // "$C000: IRQ Reload", the MMC3's $C000 with the byte inverted (IRQs: "You can simply XOR
      // the writes with $FF and it will work just like MMC3").
      board.irqLatch = static_cast<std::uint8_t>(value ^ 0xFFu);
      break;
    case 9:
      // "$C001: IRQ Clear", the MMC3's $C001: the counter set above 127 at once, the Sharp chip
      // ORing $80 into it, and the reload flag set unless the last clock found it set ("MMC3",
      // IRQ Specifics, Important points and the $C001 reload glitch).
      board.irqCounter = static_cast<std::uint8_t>(board.irqCounter | 0x80u);
      if (!board.irqReloadBlocked) board.irqReload = true;
      break;
    case 10:
      // "$C002: IRQ Enable", the MMC3's $E001: "Writing to $E001 will simply allow the MMC3 to
      // generate IRQs - the counter remains unaffected".
      board.irqEnabled = true;
      break;
    case 11:
      // "$C003: IRQ Acknowledge", the MMC3's $E000: "Writing any value to this register will
      // disable MMC3 interrupts AND acknowledge any pending interrupts"; a trip on its way is
      // acknowledged with the output.
      board.irqEnabled = false;
      board.irqFlag = false;
      board.irqDelay = 0;
      break;
    case 12:
      // "$E000: [.M.. ....] Mirroring 0 = Vert 1 = Horz".
      board.horizontalMirroring = (value & 0x40u) != 0;
      break;
    default:
      // $E001-$E003: the mask names them and the page lists nothing there.
      break;
  }
}

}  // namespace

bool cpuCycle(Tc0690& board, const Cartridge& cartridge, CpuPins& pins, std::span<std::uint8_t>) {
  // NESdev wiki, "MMC3", IRQ Specifics: the filter counts M2's falling edges while A12 is low,
  // one a CPU cycle, whatever the cycle's address.
  if (!board.ppuA12 && board.a12LowCycles < kA12LowCycles) ++board.a12LowCycles;
  // "INES Mapper 048", IRQs: the trip reaches the output some CPU cycles after the clock.
  if (board.irqDelay != 0) {
    --board.irqDelay;
    if (board.irqDelay == 0) board.irqFlag = true;
  }
  // The page lists no $6000 window: the 8 KB an iNES header infers is carried and decoded by
  // nothing, and nothing below $8000 is the board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    // A write to the ROM changes nothing in it.
    writeRegister(board, address, pins.data);
    return true;
  }
  // PRG Setup: "$8000 | $8001 | { -2} | { -1}" over $8000 to $E000. A bank past the ROM's end
  // repeats an earlier one ("Mirroring", Memory Mirroring).
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  std::size_t bank = 0;
  switch ((address >> 13) & 3u) {
    case 0:
      bank = board.prgBanks[0];
      break;
    case 1:
      bank = board.prgBanks[1];
      break;
    case 2:
      bank = banks - 2;
      break;
    default:
      bank = banks - 1;
      break;
  }
  pins.data = cartridge.prgRom[(bank & boards::bankMask(banks)) * 8192 + (address & 0x1FFFu)];
  return true;
}

bool ppuAccess(Tc0690& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "MMC3", IRQ Specifics: the counter is "clocked on each rising edge of filtered
  // A12, no matter what caused it"; a fall starts the count of cycles low again.
  const bool a12 = (address & 0x1000u) != 0;
  if (a12 && !board.ppuA12 && board.a12LowCycles >= kA12LowCycles) clockCounter(board);
  if (!a12 && board.ppuA12) board.a12LowCycles = 0;
  board.ppuA12 = a12;
  // "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  if (address >= 0x2000) return false;
  // CHR Setup: "$8002 | $8003 | $A000 | $A001 | $A002 | $A003" over $0000 (2 KB), $0800 (2 KB),
  // $1000, $1400, $1800, $1C00; "INES Mapper 033", the note on the 2 KB banks: "the value
  // written for the two 2 KiB CHR banks do not drop the LSB", "the MSB of the register is
  // implemented", "The four 1 KiB CHR banks are limited to the first 256 KiB of CHR".
  std::size_t offset = 0;
  if (address < 0x1000) {
    const std::size_t banks = cartridge.chrRom.size() / 2048;
    const std::size_t bank = board.chrBanks[address >> 11] & boards::bankMask(banks);
    offset = bank * 2048 + (address & 0x7FFu);
  } else {
    const std::size_t banks = cartridge.chrRom.size() / 1024;
    const std::size_t bank = board.chrBanks[2 + ((address >> 10) & 3u)] & boards::bankMask(banks);
    offset = bank * 1024 + (address & 0x3FFu);
  }
  boards::accessChr(cartridge, pins, chrRam, offset);
  return true;
}

Mirroring mirroring(const Tc0690& board, const Cartridge&) noexcept {
  // Registers: "$E000: [.M.. ....] Mirroring 0 = Vert 1 = Horz".
  return board.horizontalMirroring ? Mirroring::Horizontal : Mirroring::Vertical;
}

bool irqAsserted(const Tc0690& board) noexcept {
  return board.irqFlag;
}

std::int16_t audioLevel(const Tc0690&) noexcept {
  return 0;
}

}  // namespace neasant
