#include "neasant/mappers/vrc6.h"

#include "pins.h"
#include "vrc_irq.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// One step of the chip's 6-bit DAC in the mixer's units, negative. "At maximum volume, the
// pulse channels of the VRC6 are roughly equivalent to the pulse channels of the 2A03 (except
// inverted). The DAC of the VRC6, unlike the 2A03, appears to be linear": one 2A03 pulse at
// volume 15 is 95.88 / (8128 / 15 + 100) of full scale through the mixer's curve, 4895 of
// 32 767, and over the VRC6's fifteen steps that is 326 a step (NESdev wiki, "VRC6 audio",
// Output; "APU Mixer").
constexpr int kDacStep = 326;

// The sawtooth generator's steps: the accumulator "only reacts on every 2 clocks", and "on the
// 7th clock, instead of A being added, the internal accumulator is reset to zero", so a wave is
// fourteen divider clocks (NESdev wiki, "VRC6 audio", Sawtooth Channel and its table).
constexpr std::uint8_t kSawSteps = 14;

// The register index a write's address selects: on mapper 24 bit 0 is CPU address line 0 and
// bit 1 line 1; on mapper 26 the two lines are swapped (NESdev wiki, "VRC6", Registers: "Only
// address lines 0, 1, and 12-15 are used for registers", and the variants table, "VRC6a: A0,
// A1", "VRC6b: A1, A0").
unsigned registerIndex(const Cartridge& cartridge, std::size_t address) noexcept {
  const auto line0 = static_cast<unsigned>(address & 1u);
  const auto line1 = static_cast<unsigned>(address >> 1) & 1u;
  if (cartridge.mapper == 26) return line1 | line0 << 1;
  return line0 | line1 << 1;
}

// The period a divider reloads with: the 12-bit period shifted right by eight under the 256x
// flag, by four under the 16x flag alone (NESdev wiki, "VRC6 audio", Frequency Control: "The
// 256x flag overrides the 16x flag", "The 16x/256x flags effectively control a 4-bit and 8-bit
// right shift of the 12-bit period registers").
std::uint16_t reloadPeriod(const Vrc6& board, std::uint16_t period) noexcept {
  if (board.frequency256x) return static_cast<std::uint16_t>(period >> 8);
  if (board.frequency16x) return static_cast<std::uint16_t>(period >> 4);
  return period;
}

// One CPU cycle of a pulse's divider: down to 0, then the period again with the duty generator
// clocked, which moves only while the channel is enabled, 15 down to 0 and back to 15 (NESdev
// wiki, "VRC6 audio", Pulse Channels: "Every cycle the divider counts down until it reaches
// zero, at which point the divider resets and the duty cycle generator is clocked", "16 steps,
// counting down from 15 to 0").
void pulseCycle(const Vrc6& board, Vrc6Pulse& pulse) noexcept {
  if (pulse.timer != 0) {
    --pulse.timer;
    return;
  }
  pulse.timer = reloadPeriod(board, pulse.period);
  if (!pulse.enabled) return;
  pulse.step = pulse.step == 0 ? 15 : static_cast<std::uint8_t>(pulse.step - 1);
}

// One CPU cycle of the sawtooth's divider: down to 0, then the period again with the generator
// clocked while the channel is enabled; the generator's step runs 0 to 13, clearing the
// accumulator at step 0 and adding the rate in eight bits at each even step (NESdev wiki, "VRC6
// audio", Sawtooth Channel: "When clocked, the rate value A is added to an internal 8-bit
// accumulator", "the accumulator only reacts on every 2 clocks", "After A has been added 6
// times, on the 7th clock, instead of A being added, the internal accumulator is reset to
// zero", and its table for A = $08).
void sawCycle(Vrc6& board) noexcept {
  if (board.sawTimer != 0) {
    --board.sawTimer;
    return;
  }
  board.sawTimer = reloadPeriod(board, board.sawPeriod);
  if (!board.sawEnabled) return;
  board.sawStep = static_cast<std::uint8_t>((board.sawStep + 1) % kSawSteps);
  if (board.sawStep == 0) {
    board.sawAccumulator = 0;
  } else if ((board.sawStep & 1u) == 0) {
    board.sawAccumulator = static_cast<std::uint8_t>(board.sawAccumulator + board.sawRate);
  }
}

// A write to a pulse's three registers, by index (NESdev wiki, "VRC6 audio", Pulse Control "MDDD
// VVVV", Freq Low "FFFF FFFF", Freq High "E... FFFF"; Pulse Channels: "When the channel is
// disabled by clearing the E bit, output is forced to 0, and the duty cycle is immediately
// reset and halted"). The divider's count and the step stand through every other write.
void writePulse(Vrc6Pulse& pulse, unsigned index, std::uint8_t data) noexcept {
  switch (index) {
    case 0:
      pulse.volume = static_cast<std::uint8_t>(data & 0x0Fu);
      pulse.duty = static_cast<std::uint8_t>((data >> 4) & 0x07u);
      pulse.mode = (data & 0x80u) != 0;
      break;
    case 1:
      pulse.period = static_cast<std::uint16_t>((pulse.period & 0x0F00u) | data);
      break;
    default:
      pulse.period = static_cast<std::uint16_t>((pulse.period & 0x00FFu) | (data & 0x0Fu) << 8);
      pulse.enabled = (data & 0x80u) != 0;
      if (!pulse.enabled) pulse.step = 15;
      break;
  }
}

// A write to $8000-$FFFF, by address bits 14-12 and the register index (NESdev wiki, "VRC6",
// Registers: 16k PRG Select, 8k PRG Select, PPU Banking Style "W.PN MMDD", CHR Select 0…7, IRQ
// control "$F000: LLLL LLLL - IRQ Latch; $F001: .... .MEA - IRQ Control; $F002: .... .... - IRQ
// Acknowledge"; "VRC6 audio", Registers: the map, Frequency Control ".... .ABH", Saw Accum Rate
// "..AA AAAA", Freq Low, Freq High; "VRC IRQ"). $A003 and $F003 name no register.
void writeRegister(Vrc6& board, const Cartridge& cartridge, std::size_t address,
                   std::uint8_t data) {
  const unsigned index = registerIndex(cartridge, address);
  switch (static_cast<unsigned>(address >> 12) & 7u) {
    case 0:
      board.prgBank16 = static_cast<std::uint8_t>(data & 0x0Fu);
      break;
    case 1:
      if (index == 3) {
        board.halt = (data & 0x01u) != 0;
        board.frequency16x = (data & 0x02u) != 0;
        board.frequency256x = (data & 0x04u) != 0;
      } else {
        writePulse(board.pulse[0], index, data);
      }
      break;
    case 2:
      if (index != 3) writePulse(board.pulse[1], index, data);
      break;
    case 3:
      switch (index) {
        case 0:
          board.sawRate = static_cast<std::uint8_t>(data & 0x3Fu);
          break;
        case 1:
          board.sawPeriod = static_cast<std::uint16_t>((board.sawPeriod & 0x0F00u) | data);
          break;
        case 2:
          // Sawtooth Channel: "If E is clear, the accumulator is forced to zero until E is
          // again set"; "Clearing E does not reset the frequency divider".
          board.sawPeriod =
              static_cast<std::uint16_t>((board.sawPeriod & 0x00FFu) | (data & 0x0Fu) << 8);
          board.sawEnabled = (data & 0x80u) != 0;
          if (!board.sawEnabled) {
            board.sawStep = 0;
            board.sawAccumulator = 0;
          }
          break;
        default:
          // PPU Banking Style: bits 1-0 the banking mode, 3-2 the mirroring, 4 the ROM
          // nametables, 5 the A10 rule, 7 the PRG RAM enable; bit 6 drives nothing.
          board.chrMode = static_cast<std::uint8_t>(data & 0x03u);
          board.mirroringMode = static_cast<std::uint8_t>((data >> 2) & 0x03u);
          board.romNametables = (data & 0x10u) != 0;
          board.a10FromMode = (data & 0x20u) != 0;
          board.prgRamEnabled = (data & 0x80u) != 0;
          break;
      }
      break;
    case 4:
      board.prgBank8 = static_cast<std::uint8_t>(data & 0x1Fu);
      break;
    case 5:
      board.chrBanks[index] = data;
      break;
    case 6:
      board.chrBanks[4 + index] = data;
      break;
    default:
      switch (index) {
        case 0:
          boards::vrcIrqWriteLatch(board.irq, data);
          break;
        case 1:
          boards::vrcIrqWriteControl(board.irq, data);
          break;
        case 2:
          boards::vrcIrqAcknowledge(board.irq);
          break;
        default:
          break;
      }
      break;
  }
}

// The 1 KB bank a 2 KB pattern bank's register gives at `address`: the register's bits 7-1 over
// PPU A10 while $B003 bit 5 is set, the register whole while it is clear (NESdev wiki, "VRC6",
// CHR Select 0…7: "When bit 5 of $B003 is set, 2 KiB pattern table banks pass PPU A10 through
// (ignoring the LSB of the register)"; "When bit 5 of $B003 is clear, CHR/CIRAM A10 will be
// controlled directly by the register LSB, causing 2 KiB banks to have duplicate 1 KiB
// halves").
std::size_t twoKilobyteBank(const Vrc6& board, std::uint8_t reg, std::size_t address) noexcept {
  if (!board.a10FromMode) return reg;
  return (reg & 0xFEu) | ((address >> 10) & 1u);
}

// The 1 KB bank at a pattern-table address, by the banking mode (NESdev wiki, "VRC6", CHR
// Select 0…7, the table by [$B003] & $03: mode 0 eight 1 KB banks R0-R7; mode 1 four 2 KB banks
// R0-R3; modes 2 and 3 R0-R3 as 1 KB banks below $1000 and R4, R5 as 2 KB banks above).
std::size_t patternBank(const Vrc6& board, std::size_t address) noexcept {
  switch (board.chrMode) {
    case 0:
      return board.chrBanks[address >> 10];
    case 1:
      return twoKilobyteBank(board, board.chrBanks[address >> 11], address);
    default:
      if (address < 0x1000) return board.chrBanks[address >> 10];
      return twoKilobyteBank(board, board.chrBanks[4 + ((address >> 11) & 1u)], address);
  }
}

// What a nametable address reads through: the register the mode names and the A10 bit, CHR
// A10 and CIRAM A10 at once.
struct NametableLine {
  std::uint8_t reg = 0;
  bool a10 = false;
};

// The register a nametable reads by [$B003] & $07 and its A10 bit: the register's own low bit
// while $B003 bit 5 is clear; while it is set, under banking mode 0 PPU A10, PPU A11, 0 or 1 as
// the mirroring bits count 0 to 3, under mode 3 PPU A11, PPU A10, 1 or 0, and under modes 1 and
// 2 the register's own low bit (NESdev wiki, "VRC6", CHR Select 0…7, the nametable table: 0, 6
// or 7 → R6, R6, R7, R7; 1 or 5 → R4, R5, R6, R7; 2, 3 or 4 → R6, R7, R6, R7; "CIRAM A10 is
// always connected to CHR A10"; Mirroring: Mode 0, Mode 1, Mode 2, Mode 3, and "With $B003:5
// clear, CHR/CIRAM A10 always directly uses the LSB of the register used to map that range").
NametableLine nametableLine(const Vrc6& board, std::size_t address) noexcept {
  static constexpr std::array<std::array<std::uint8_t, 4>, 8> kRegisters{{
      {6, 6, 7, 7},
      {4, 5, 6, 7},
      {6, 7, 6, 7},
      {6, 7, 6, 7},
      {6, 7, 6, 7},
      {4, 5, 6, 7},
      {6, 6, 7, 7},
      {6, 6, 7, 7},
  }};
  const auto nametable = static_cast<std::size_t>(address >> 10) & 3u;
  const unsigned row = board.chrMode | (board.mirroringMode & 1u) << 2;
  const std::uint8_t reg = board.chrBanks[kRegisters[row][nametable]];
  const bool ppuA10 = (address & 0x0400u) != 0;
  const bool ppuA11 = (address & 0x0800u) != 0;
  bool a10 = (reg & 1u) != 0;
  if (board.a10FromMode && board.chrMode == 0) {
    const std::array<bool, 4> rule{ppuA10, ppuA11, false, true};
    a10 = rule[board.mirroringMode];
  } else if (board.a10FromMode && board.chrMode == 3) {
    const std::array<bool, 4> rule{ppuA11, ppuA10, true, false};
    a10 = rule[board.mirroringMode];
  }
  return {reg, a10};
}

}  // namespace

bool cpuCycle(Vrc6& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // NESdev wiki, "VRC IRQ", Operation: the unit counts CPU cycles whatever the address; "VRC6
  // audio", Pulse Channels and Sawtooth Channel: the CPU clock drives each divider; Frequency
  // Control: the halt "halts all oscillators, stopping them in their current state". Both move
  // before the access, so a write in this cycle acts from the next.
  boards::vrcIrqCycle(board.irq);
  if (!board.halt) {
    pulseCycle(board, board.pulse[0]);
    pulseCycle(board, board.pulse[1]);
    sawCycle(board);
  }

  const auto address = static_cast<std::size_t>(pins.address);
  if (!pins.romSelect()) {
    // Banks: "$6000-$7FFF: 8 KB PRG-RAM bank, fixed"; PPU Banking Style, bit 7 "PRG RAM
    // enable".
    if (address < 0x6000 || !board.prgRamEnabled || cartridge.prgRamBytes == 0) return false;
    boards::accessPrgRam(pins, prgRam, address - 0x6000);
    return true;
  }
  if (pins.write) {
    writeRegister(board, cartridge, address, pins.data);
    return true;
  }
  // Banks: "$8000-$BFFF: 16 KB switchable PRG ROM bank", "$C000-$DFFF: 8 KB switchable PRG ROM
  // bank", "$E000-$FFFF: 8 KB PRG ROM bank, fixed to the last bank".
  const std::size_t banks8 = cartridge.prgRom.size() / 8192;
  std::size_t offset = 0;
  if (address < 0xC000) {
    const std::size_t banks16 = cartridge.prgRom.size() / 16384;
    offset = (board.prgBank16 & boards::bankMask(banks16)) * std::size_t{16384} +
             (address & 0x3FFFu);
  } else if (address < 0xE000) {
    offset = (board.prgBank8 & boards::bankMask(banks8)) * std::size_t{8192} + (address & 0x1FFFu);
  } else {
    offset = (banks8 - 1) * 8192 + (address & 0x1FFFu);
  }
  pins.data = cartridge.prgRom[offset];
  return true;
}

bool ppuAccess(Vrc6& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  if (address < 0x2000) {
    // NESdev wiki, "VRC6", Banks: eight "1 KB switchable CHR ROM bank" windows; PPU Banking
    // Style: "CIRAM A10 is always connected to CHR A10", so the line carries the bank's low
    // bit; "Cartridge connector", /CE: the console's RAM answers $2000-$3FFF alone.
    const std::size_t bank = patternBank(board, address) & boards::bankMask(banks);
    pins.ciramEnable = false;
    pins.ciramA10 = (bank & 1u) != 0;
    boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FFu));
    return true;
  }
  const NametableLine line = nametableLine(board, address);
  pins.ciramA10 = line.a10;
  if (!board.romNametables) {
    pins.ciramEnable = true;
    return false;
  }
  // PPU Banking Style, bit 4 "1: Nametables come from CHRROM"; Mirroring, the ROM table: the
  // register with its low bit as the rule's A10. The ROM stands wherever the console's RAM
  // would, $3000-$3FFF as $2000-$2FFF.
  pins.ciramEnable = false;
  const std::size_t bank =
      ((line.reg & 0xFEu) | (line.a10 ? 1u : 0u)) & boards::bankMask(banks);
  if (pins.read) pins.data = cartridge.chrRom[bank * 1024 + (address & 0x3FFu)];
  return true;
}

Mirroring mirroring(const Vrc6& board, const Cartridge&) noexcept {
  // The four nametables' A10 bits, each read at the nametable's own kilobyte (NESdev wiki,
  // "Mirroring": Vertical, CIRAM A10 from PPU A10; Horizontal, from PPU A11; Single-Screen;
  // Other).
  std::array<bool, 4> a10{};
  for (std::size_t n = 0; n < a10.size(); ++n) {
    a10[n] = nametableLine(board, 0x2000 + n * 0x400).a10;
  }
  if (!a10[0] && a10[1] && !a10[2] && a10[3]) return Mirroring::Vertical;
  if (!a10[0] && !a10[1] && a10[2] && a10[3]) return Mirroring::Horizontal;
  if (!a10[0] && !a10[1] && !a10[2] && !a10[3]) return Mirroring::SingleScreenLower;
  if (a10[0] && a10[1] && a10[2] && a10[3]) return Mirroring::SingleScreenUpper;
  return Mirroring::Other;
}

bool irqAsserted(const Vrc6& board) noexcept {
  return board.irq.pending;
}

std::int16_t audioLevel(const Vrc6& board) noexcept {
  // NESdev wiki, "VRC6 audio", Pulse Channels: "When the current step is less than or equal to
  // the given duty cycle D, the channel volume V is output, otherwise 0 is output", "When the
  // mode bit M is true, the channel ignores the duty cycle generator"; Sawtooth Channel: "The
  // high 5 bits of the accumulator are then output (provided the channel is enabled"; Output:
  // "The final mix is a 6-bit DAC summing the two 4-bit pulse outputs and the high 5 bits of the
  // saw accumulator".
  int steps = 0;
  for (const Vrc6Pulse& pulse : board.pulse) {
    if (pulse.enabled && (pulse.mode || pulse.step <= pulse.duty)) steps += pulse.volume;
  }
  if (board.sawEnabled) steps += board.sawAccumulator >> 3;
  return static_cast<std::int16_t>(-kDacStep * steps);
}

}  // namespace neasant
