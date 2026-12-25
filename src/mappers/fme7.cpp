#include "neasant/mappers/fme7.h"

#include "pins.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace neasant {

namespace {

// The bits each sound register keeps, by the page's table: the tones' low bytes whole and
// high periods four bits, the noise period five, the mixer six, the three levels five, the
// envelope period's two bytes whole, its shape four, and nothing in the two I/O ports (NESdev
// wiki, "Sunsoft 5B audio", Internal audio registers; YM2149 data sheet, Table 3).
constexpr std::array<std::uint8_t, 16> kRegisterMasks{0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F,
                                                      0x1F, 0x3F, 0x1F, 0x1F, 0x1F, 0xFF,
                                                      0xFF, 0x0F, 0x00, 0x00};

// The logarithmic DAC's level for each 5-bit level, in the mixer's units: 10 922 at level 31,
// each level below it 10^(-1.5/20) of the one above, rounded to the nearest whole number, and
// levels 1 and 0 silent (NESdev wiki, "Sunsoft 5B audio", Output: "increases by 1.5 decibels
// for each step in the 5-bit signal"; Envelope: "envelope levels 0 and 1 are both equivalent
// to volume 0 (silent)"; YM2149 data sheet, D-A Convertor, Fig. 1).
constexpr std::array<std::int16_t, 32> kDacLevels{
    0,    0,    73,   87,   103,  123,  146,  173,  206,  245,  291,
    345,  410,  488,  580,  689,  819,  973,  1157, 1375, 1634, 1942,
    2308, 2743, 3261, 3875, 4606, 5474, 6506, 7732, 9190, 10922};

// The generator's divider counts CPU cycles 0 to 31: the tones and the envelope step when its
// low four bits return to 0, every 16th cycle, and the noise when it returns to 0, every 32nd
// (NESdev wiki, "Sunsoft 5B audio", Sound: "a counter that counts up on every 16th clock
// cycle"; Noise: "a new random bit every 32 clocks").
constexpr std::uint8_t kToneCadence = 16;
constexpr std::uint8_t kDividerWrap = 32;

// Whether the board carries the 5B's sound generator: the image has Gimmick!'s shape, read
// from the header's own fields so an override of the arrangement changes no chip (NESdev
// wiki, "Sunsoft 5B audio", the lead: "only used in one game, Gimmick!"; "Sunsoft FME-7",
// Differences between FME-7, 5A and 5B).
bool hasFiveB(const Cartridge& cartridge) noexcept {
  return cartridge.header.prgRomBytes == 262144 && cartridge.header.chrRomBytes == 131072 &&
         cartridge.header.mirroring == Mirroring::Vertical;
}

// Whether the cartridge's PRG RAM is a chip with no +CE input, on which command $8's enable
// bit does nothing (NESdev wiki, "Sunsoft FME-7", PRG Bank 0: "the enable bit is NOT
// functional with 2048x8, 32768x8, and 524288x8 RAMs, because those RAMs don't have a +CE
// input").
bool ramWithoutEnable(const Cartridge& cartridge) noexcept {
  const std::size_t bytes = cartridge.prgRamBytes;
  return bytes == 2048 || bytes == 32768 || bytes == 524288;
}

// A period as the comparison takes it: 0 counts as 1 (NESdev wiki, "Sunsoft 5B audio", Sound:
// "A period value of 0 appears to produce the same result as a period value of 1, for tone,
// noise and envelope").
std::uint32_t atLeastOne(std::uint32_t period) noexcept {
  return period == 0 ? 1u : period;
}

// A tone's 12-bit period: its low byte and its high register's four bits (NESdev wiki,
// "Sunsoft 5B audio", Internal audio registers).
std::uint32_t tonePeriod(const Fme7& board, std::size_t channel) noexcept {
  return static_cast<std::uint32_t>(board.registers[2 * channel + 1]) << 8 |
         board.registers[2 * channel];
}

// The envelope's move at one of its steps (NESdev wiki, "Sunsoft 5B audio", Envelope, Shape
// and its table; YM2149 data sheet, Table 4). Within a ramp the level steps toward its end.
// At the end: with continue clear the level is 0 and held; with hold set it is held, at the
// other end when alternate is set too; with alternate alone the direction reverses and the
// level stands for this step, so a triangle is 64 steps; with both clear the ramp restarts.
void moveEnvelope(Fme7& board) noexcept {
  if (board.envelopeHolding) return;
  if (board.envelopeRising && board.envelopeLevel < 31) {
    ++board.envelopeLevel;
    return;
  }
  if (!board.envelopeRising && board.envelopeLevel > 0) {
    --board.envelopeLevel;
    return;
  }
  const std::uint8_t shape = board.registers[0x0D];
  const bool continues = (shape & 0x08) != 0;
  const bool alternate = (shape & 0x02) != 0;
  const bool hold = (shape & 0x01) != 0;
  if (!continues) {
    board.envelopeLevel = 0;
    board.envelopeHolding = true;
  } else if (hold) {
    board.envelopeHolding = true;
    if (alternate) board.envelopeLevel = board.envelopeRising ? 0 : 31;
  } else if (alternate) {
    board.envelopeRising = !board.envelopeRising;
  } else {
    board.envelopeLevel = board.envelopeRising ? 0 : 31;
  }
}

// One CPU cycle of the generator. Every generator runs whatever the volumes and the mixer
// say (NESdev wiki, "Sunsoft 5B audio", Sound: "None of the various generators (tone, noise,
// envelope) can be halted"). Each counter counts up at its step until it reaches its period,
// when the tone's output flips, the noise register shifts or the envelope moves, and the
// counter returns to 0 (Sound, the counter form; Tone; Noise; Envelope, Period).
void stepGenerator(Fme7& board) noexcept {
  board.audioDivider = static_cast<std::uint8_t>((board.audioDivider + 1) % kDividerWrap);
  if (board.audioDivider % kToneCadence != 0) return;
  for (std::size_t channel = 0; channel < 3; ++channel) {
    std::uint16_t& counter = board.toneCounters[channel];
    ++counter;
    if (counter >= atLeastOne(tonePeriod(board, channel))) {
      board.toneOutputs[channel] = !board.toneOutputs[channel];
      counter = 0;
    }
  }
  ++board.envelopeCounter;
  const std::uint32_t envelopePeriod =
      static_cast<std::uint32_t>(board.registers[0x0C]) << 8 | board.registers[0x0B];
  if (board.envelopeCounter >= atLeastOne(envelopePeriod)) {
    moveEnvelope(board);
    board.envelopeCounter = 0;
  }
  if (board.audioDivider != 0) return;
  ++board.noiseCounter;
  if (board.noiseCounter >= atLeastOne(board.registers[0x06])) {
    // Noise: "a 17-bit linear feedback shift register with taps at bits 16 and 13", here
    // numbered from the output end, bits 0 and 3.
    const std::uint32_t feedback = (board.noise ^ (board.noise >> 3)) & 1u;
    board.noise = ((board.noise >> 1) | feedback << 16) & 0x1FFFFu;
    board.noiseCounter = 0;
  }
}

// A write through the data port to the register the select names (NESdev wiki, "Sunsoft 5B
// audio", Audio Register Select: bits 7-4 "Disable writes to $E000 if nonzero"; Audio
// Register Write; Envelope, Shape: "Writing register $0D resets the envelope and chooses its
// shape").
void writeSound(Fme7& board, std::uint8_t data) noexcept {
  if ((board.audioSelect & 0xF0) != 0) return;
  const std::size_t index = board.audioSelect & 0x0Fu;
  const auto value = static_cast<std::uint8_t>(data & kRegisterMasks[index]);
  board.registers[index] = value;
  if (index == 0x0D) {
    const bool attack = (value & 0x04) != 0;
    board.envelopeLevel = attack ? 0 : 31;
    board.envelopeRising = attack;
    board.envelopeHolding = false;
    board.envelopeCounter = 0;
  }
}

// The command the parameter register's write invokes (NESdev wiki, "Sunsoft FME-7",
// Parameter Register and each command's section).
void invoke(Fme7& board, std::uint8_t data) noexcept {
  const std::uint8_t command = board.command;
  if (command <= 0x07) {
    board.chrBanks[command] = data;
  } else if (command == 0x08) {
    board.prgBank0 = data;
  } else if (command <= 0x0B) {
    board.prgBanks[command - 0x09] = static_cast<std::uint8_t>(data & 0x3F);
  } else if (command == 0x0C) {
    board.nametable = static_cast<std::uint8_t>(data & 0x03);
  } else if (command == 0x0D) {
    // IRQ Control: "All writes to this register acknowledge an active IRQ."
    board.irqEnabled = (data & 0x01) != 0;
    board.counterEnabled = (data & 0x80) != 0;
    board.irq = false;
  } else if (command == 0x0E) {
    // IRQ Counter Low Byte: "Writes to the IRQ counter registers directly set the lower or
    // upper eight bits of the counter."
    const unsigned byte = data;
    board.counter = static_cast<std::uint16_t>((board.counter & 0xFF00u) | byte);
  } else {
    const unsigned byte = data;
    board.counter = static_cast<std::uint16_t>((board.counter & 0x00FFu) | byte << 8);
  }
}

}  // namespace

bool cpuCycle(Fme7& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // NESdev wiki, "Sunsoft FME-7", IRQ Operation: "When enabled the 16-bit IRQ counter is
  // decremented once per CPU cycle. When the IRQ counter is decremented from $0000 to $FFFF an
  // IRQ is generated." The enables are read as they stand at the cycle's start, so a write
  // that sets them acts from the next cycle.
  if (board.counterEnabled) {
    const std::uint16_t before = board.counter;
    board.counter = static_cast<std::uint16_t>(before - 1u);
    if (before == 0 && board.irqEnabled) board.irq = true;
  }
  const bool fiveB = hasFiveB(cartridge);
  if (fiveB) stepGenerator(board);

  const auto address = static_cast<std::size_t>(pins.address);
  const std::vector<std::uint8_t>& rom = cartridge.prgRom;
  const std::size_t romMask = rom.size() - 1;
  if (pins.romSelect()) {
    const std::size_t window = (address >> 13) & 3u;
    if (pins.write) {
      // Registers: the command register at $8000-$9FFF, the parameter register at
      // $A000-$BFFF; "Sunsoft 5B audio", Registers: the select at $C000-$DFFF and the data
      // port at $E000-$FFFF.
      switch (window) {
        case 0:
          board.command = static_cast<std::uint8_t>(pins.data & 0x0F);
          break;
        case 1:
          invoke(board, pins.data);
          break;
        case 2:
          if (fiveB) board.audioSelect = pins.data;
          break;
        default:
          if (fiveB) writeSound(board, pins.data);
          break;
      }
      return true;
    }
    // Banks: three switchable 8 KB windows and "CPU $E000-$FFFF: 8 KiB PRG ROM bank, fixed
    // to the last bank"; PRG Bank 1-3.
    const std::size_t offset = window == 3 ? rom.size() - 8192 + (address & 0x1FFF)
                                           : board.prgBanks[window] * std::size_t{8192} +
                                                 (address & 0x1FFF);
    pins.data = rom[offset & romMask];
    return true;
  }
  if (address < 0x6000) return false;
  // PRG Bank 0: bits 5-0 the bank, bit 6 "RAM / ROM Select", bit 7 "RAM Enable"; "Open bus
  // occurs if the RAM / ROM Select Bit is 1 (RAM selected), but the RAM Enable Bit is 0".
  const std::size_t offset = (board.prgBank0 & 0x3Fu) * std::size_t{8192} + (address & 0x1FFF);
  if ((board.prgBank0 & 0x40) == 0) {
    if (!pins.write) pins.data = rom[offset & romMask];
    return true;
  }
  const bool enabled = (board.prgBank0 & 0x80) != 0 || ramWithoutEnable(cartridge);
  if (!enabled || prgRam.empty()) return false;
  boards::accessPrgRam(pins, prgRam, offset);
  return true;
}

bool ppuAccess(Fme7& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "Sunsoft FME-7", Nametable Arrangement; "Cartridge connector", CIRAM A10
  // and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x2000) return false;
  // Banks: eight "1 KiB switchable CHR bank" windows; CHR Bank 0-7.
  const std::size_t offset = board.chrBanks[address >> 10] * std::size_t{1024} + (address & 0x3FF);
  boards::accessChr(cartridge, pins, chrRam, offset & (cartridge.chrRom.size() - 1));
  return true;
}

Mirroring mirroring(const Fme7& board, const Cartridge&) noexcept {
  // NESdev wiki, "Sunsoft FME-7", Nametable Arrangement: value 0 connects CIRAM A10 to PPU
  // A10, value 1 to PPU A11, 2 to ground and 3 to the supply.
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

bool irqAsserted(const Fme7& board) noexcept {
  // NESdev wiki, "Sunsoft FME-7", the infobox: "IRQ CPU cycle counter"; IRQ Operation: "The
  // IRQ line is held low until it is acknowledged."
  return board.irq;
}

std::int16_t audioLevel(const Fme7& board) noexcept {
  // NESdev wiki, "Sunsoft 5B audio", Tone: a bit of 0 in register $07 enables the channel's
  // noise or tone, "If both bits are 1, the channel outputs a constant signal", and "If both
  // bits are 0, the result is the logical and of noise and tone"; bit 4 of a level register
  // selects the envelope, otherwise the 4-bit volume, which the Envelope table pairs with level
  // 2v + 1, "Volume 0 is completely silent"; Output: "The three output channels are mixed
  // together linearly." YM2149 data sheet, (3) Settings of mixer and (4) Level control.
  const std::uint8_t mixer = board.registers[0x07];
  const bool noiseHigh = (board.noise & 1u) != 0;
  int sum = 0;
  for (std::size_t channel = 0; channel < 3; ++channel) {
    const bool tone = board.toneOutputs[channel] || (mixer & (1u << channel)) != 0;
    const bool noise = noiseHigh || (mixer & (8u << channel)) != 0;
    if (!tone || !noise) continue;
    const std::uint8_t levelRegister = board.registers[8 + channel];
    const std::uint8_t volume = levelRegister & 0x0F;
    const std::size_t level = (levelRegister & 0x10) != 0 ? board.envelopeLevel
                              : volume == 0              ? 0u
                                                         : 2u * volume + 1u;
    sum += kDacLevels[level];
  }
  return static_cast<std::int16_t>(sum);
}

}  // namespace neasant
