#include "neasant/mappers/namco163.h"

#include "pins.h"

#include <cstddef>

namespace neasant {

namespace {

// The chip's bytes are the last 128 of `prgRam`, after the PRG RAM the cartridge carries beside
// them (NESdev wiki, "INES Mapper 019", the lead: "These chips contain 128 bytes of internal
// RAM"; Notes; makeCartridge carries them on mapper 19).
constexpr std::size_t kChipRamBytes = 128;

// The highest count, where the counter stops and the IRQ output rises (NESdev wiki, "INES Mapper
// 019", IRQ Operation: "Upon reaching $7FFF, an IRQ is asserted and the counter stops").
constexpr std::uint16_t kCounterTop = 0x7FFF;

// The presentations between channel updates (NESdev wiki, "Namco 163 audio", Channel Update:
// "It takes exactly 15 CPU cycles to update and output one channel").
constexpr std::uint8_t kCyclesPerUpdate = 15;

// The chip RAM address of channel 0's eight bytes; channel n's are 8 n above it, channel 7's at
// $78-$7F (NESdev wiki, "Namco 163 audio", Other Channels).
constexpr std::size_t kChannelBase = 0x40;

// The places of a channel's eight bytes (NESdev wiki, "Namco 163 audio", Sound RAM $78 to $7F):
// the frequency's low byte, the phase's low byte, the frequency's middle byte, the phase's middle
// byte, the length with the frequency's two high bits, the phase's high byte, the wave address,
// and the volume with the enabled count.
constexpr std::size_t kFrequencyLow = 0;
constexpr std::size_t kPhaseLow = 1;
constexpr std::size_t kFrequencyMid = 2;
constexpr std::size_t kPhaseMid = 3;
constexpr std::size_t kLengthAndFrequencyHigh = 4;
constexpr std::size_t kPhaseHigh = 5;
constexpr std::size_t kWaveAddress = 6;
constexpr std::size_t kVolume = 7;

// The step of the mixer's units for each unit of sample times volume, by submapper (NESdev
// wiki, "Namco 163 audio", Mixing and the submapper table; "INES Mapper 019", the submapper
// table; "APU Mixer"): the band's lower figure in decibels above the 2A03's loudest square,
// 4895 × 10^(dB / 20) / 225 rounded to the nearest, 4895 being one 2A03 pulse at volume 15
// through the mixer's pulse curve and 225 the chip's loudest square's swing from -120 to +105.
// Submapper 3, 11.0 dB: 77; submapper 4, 16.0 dB: 137; submapper 5, 18.0 dB: 173; submapper 0,
// whose volume the page leaves unspecified, the middle band's 137; submappers 1 and 2 carry no
// expansion sound, 0.
std::int32_t stepOf(const Cartridge& cartridge) noexcept {
  switch (cartridge.submapper) {
    case 3:
      return 77;
    case 5:
      return 173;
    case 1:
    case 2:
      return 0;
    default:
      return 137;
  }
}

// The chip's 128 bytes inside the PRG RAM.
std::span<std::uint8_t> chipRam(std::span<std::uint8_t> prgRam) noexcept {
  return prgRam.subspan(prgRam.size() - kChipRamBytes);
}

// Sample `x` of the chip RAM, taken modulo 256: the byte at x / 2, its low nibble for an even x
// and its high nibble for an odd one (NESdev wiki, "Namco 163 audio", Waveform: "Two samples
// are stored to a byte, which is little-endian"; Channel Update, the pseudocode's sample(x)).
std::uint8_t sampleAt(std::span<const std::uint8_t> ram, std::size_t x) noexcept {
  const std::size_t index = x & 0xFFu;
  return static_cast<std::uint8_t>((ram[index >> 1] >> ((index & 1u) * 4)) & 0x0Fu);
}

// One channel's update (NESdev wiki, "Namco 163 audio", Channel Update and its pseudocode; Sound
// RAM $78 to $7F): the 18-bit frequency added to the 24-bit phase modulo the length shifted left
// by 16, the phase written back into its three bytes, and the output the sample at the phase's
// bits 23-16 plus the wave address, less 8, times the volume, times the submapper's step.
void updateChannel(Namco163& board, std::span<std::uint8_t> ram, std::size_t channel,
                   std::int32_t step) noexcept {
  const std::span<std::uint8_t> bytes = ram.subspan(kChannelBase + 8 * channel, 8);
  const std::uint32_t phase = std::uint32_t{bytes[kPhaseHigh]} << 16 |
                              std::uint32_t{bytes[kPhaseMid]} << 8 | bytes[kPhaseLow];
  const std::uint32_t frequency = (std::uint32_t{bytes[kLengthAndFrequencyHigh]} & 0x03u) << 16 |
                                  std::uint32_t{bytes[kFrequencyMid]} << 8 |
                                  bytes[kFrequencyLow];
  // Sound RAM $7C: "the waveform length = 256 - %LLLLLL00 samples".
  const std::uint32_t length = 256u - (bytes[kLengthAndFrequencyHigh] & 0xFCu);
  const std::uint32_t moved = (phase + frequency) % (length << 16);
  bytes[kPhaseLow] = static_cast<std::uint8_t>(moved & 0xFFu);
  bytes[kPhaseMid] = static_cast<std::uint8_t>((moved >> 8) & 0xFFu);
  bytes[kPhaseHigh] = static_cast<std::uint8_t>((moved >> 16) & 0xFFu);
  const std::int32_t sample = sampleAt(ram, (moved >> 16) + bytes[kWaveAddress]);
  const std::int32_t volume = bytes[kVolume] & 0x0F;
  board.soundOutput = static_cast<std::int16_t>((sample - 8) * volume * step);
}

// The sound unit's cycle, at the presentation's start (NESdev wiki, "Namco 163 audio", the lead,
// Channel Update and Sound RAM $7F; "INES Mapper 019", PRG Select 1 / Sound Control): while the
// sound is not halted the count moves, and on every fifteenth presentation the next channel is
// updated, the one below the last while it is enabled and channel 7 otherwise, C read from the
// chip RAM's byte $7F bits 6-4 as it stands. While the sound is halted nothing of the unit
// moves.
void soundCycle(Namco163& board, const Cartridge& cartridge,
                std::span<std::uint8_t> prgRam) noexcept {
  if (board.soundHalted) return;
  if (board.soundCycle < kCyclesPerUpdate - 1) {
    ++board.soundCycle;
    return;
  }
  board.soundCycle = 0;
  const std::span<std::uint8_t> ram = chipRam(prgRam);
  const unsigned enabled = (ram[0x7F] >> 4) & 0x07u;
  const unsigned last = board.soundChannel;
  const unsigned next = (last >= 1 && last - 1 >= 7 - enabled) ? last - 1 : 7;
  updateChannel(board, ram, next, stepOf(cartridge));
  board.soundChannel = static_cast<std::uint8_t>(next);
}

// The counter's cycle (NESdev wiki, "INES Mapper 019", IRQ Operation: "The IRQ counter
// increments on each CPU cycle while enabled ($5800.7 == 1). Upon reaching $7FFF, an IRQ is
// asserted and the counter stops."): before the access, whatever the address, the enable read as
// it stands.
void counterCycle(Namco163& board) noexcept {
  if (!board.irqEnabled || board.irqCounter >= kCounterTop) return;
  ++board.irqCounter;
  if (board.irqCounter == kCounterTop) board.irq = true;
}

// A write to $8000-$FFFF lands by the address's bits 15-11 (NESdev wiki, "INES Mapper 019",
// Registers: "Each register occupies a range of $800 bytes"; CHR and NT Select; PRG Select 1,
// 2 and 3; Write Protect for External RAM and Chip RAM Address Port).
void writeRegister(Namco163& board, std::size_t address, std::uint8_t value) noexcept {
  const std::size_t group = (address - 0x8000u) >> 11;
  if (group < board.chrBanks.size()) {
    board.chrBanks[group] = value;
    return;
  }
  switch (group) {
    case 12:
      board.prgBanks[0] = static_cast<std::uint8_t>(value & 0x3Fu);
      board.soundHalted = (value & 0x40u) != 0;
      board.pin22Output = (value & 0x80u) != 0;
      break;
    case 13:
      board.prgBanks[1] = static_cast<std::uint8_t>(value & 0x3Fu);
      board.highValuesChr[0] = (value & 0x40u) != 0;
      board.highValuesChr[1] = (value & 0x80u) != 0;
      break;
    case 14:
      board.prgBanks[2] = static_cast<std::uint8_t>(value & 0x3Fu);
      board.pin44 = static_cast<std::uint8_t>(value & 0xC0u);
      break;
    default:
      board.chipRamIncrement = (value & 0x80u) != 0;
      board.chipRamAddress = static_cast<std::uint8_t>(value & 0x7Fu);
      break;
  }
}

// The 8 KB bank a read of $8000-$FFFF reaches (NESdev wiki, "INES Mapper 019", Banks): the three
// selects at $8000, $A000 and $C000 and the ROM's last bank at $E000, a bank above the ROM's
// count wrapping ("Mirroring", Memory Mirroring).
std::size_t prgBank(const Namco163& board, const Cartridge& cartridge,
                    std::size_t address) noexcept {
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  const std::size_t window = (address >> 13) & 3u;
  if (window == 3) return banks - 1;
  return board.prgBanks[window] & boards::bankMask(banks);
}

// Whether the write protect lets a write land at `address` in $6000-$7FFF (NESdev wiki, "INES
// Mapper 019", Write Protect for External RAM and Chip RAM Address Port: "the upper nybble must
// be equal to b0100 to enable writes"; bits 0 to 3 each protect a 2 KB window).
bool writable(const Namco163& board, std::size_t address) noexcept {
  if (board.chipRamIncrement || (board.chipRamAddress & 0x70u) != 0x40u) return false;
  return (board.chipRamAddress & (1u << ((address >> 11) & 3u))) == 0;
}

}  // namespace

bool cpuCycle(Namco163& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  counterCycle(board);
  soundCycle(board, cartridge, prgRam);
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
  if (address >= 0x6000) {
    // NESdev wiki, "INES Mapper 019", Banks: "8 KiB PRG RAM bank (optional)".
    if (prgRam.size() <= kChipRamBytes) return false;
    std::uint8_t& byte = prgRam[address - 0x6000];
    if (!pins.write) {
      pins.data = byte;
    } else if (writable(board, address)) {
      byte = pins.data;
    }
    return true;
  }
  if (address >= 0x5800) {
    // NESdev wiki, "INES Mapper 019", IRQ Counter and IRQ Enable: the high half with the enable;
    // bit 7 reads pin 22, at ground on every board made.
    if (pins.write) {
      board.irqCounter = static_cast<std::uint16_t>((pins.data & 0x7Fu) << 8 |
                                                    (board.irqCounter & 0xFFu));
      board.irqEnabled = (pins.data & 0x80u) != 0;
      board.irq = false;
    } else {
      pins.data = static_cast<std::uint8_t>((board.irqCounter >> 8) & 0x7Fu);
    }
    return true;
  }
  if (address >= 0x5000) {
    // NESdev wiki, "INES Mapper 019", IRQ Counter and IRQ Enable: the low half.
    if (pins.write) {
      board.irqCounter = static_cast<std::uint16_t>((board.irqCounter & 0x7F00u) | pins.data);
      board.irq = false;
    } else {
      pins.data = static_cast<std::uint8_t>(board.irqCounter & 0xFFu);
    }
    return true;
  }
  if (address >= 0x4800) {
    // NESdev wiki, "Namco 163 audio", Data Port and Address Port: the byte the address names,
    // the address stepping after the access while the increment bit is set, stopping at $7F.
    std::uint8_t& byte = chipRam(prgRam)[board.chipRamAddress];
    if (pins.write) {
      byte = pins.data;
    } else {
      pins.data = byte;
    }
    if (board.chipRamIncrement && board.chipRamAddress < 0x7F) ++board.chipRamAddress;
    return true;
  }
  return false;
}

bool ppuAccess(Namco163& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 019", CHR and NT Select, its table and note; "Cartridge
  // connector", CIRAM A10 and /CE. $3000-$3FFF reads as $2000-$2FFF.
  const auto address = static_cast<std::size_t>(pins.address);
  const std::size_t page = address < 0x2000 ? address >> 10 : 8 + ((address >> 10) & 3u);
  const std::uint8_t value = board.chrBanks[page];
  if (value >= 0xE0 && (page >= 8 || !board.highValuesChr[page >> 2])) {
    pins.ciramEnable = true;
    pins.ciramA10 = (value & 0x01u) != 0;
    return false;
  }
  pins.ciramEnable = false;
  pins.ciramA10 = false;
  // CHR Memory Configurations: "Only CHR-ROM" or "Only CHR-RAM".
  const std::size_t banks =
      (cartridge.chrRom.empty() ? cartridge.chrRamBytes : cartridge.chrRom.size()) / 1024;
  const std::size_t bank = value & boards::bankMask(banks);
  boards::accessChr(cartridge, pins, chrRam, bank * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const Namco163& board, const Cartridge&) noexcept {
  // NESdev wiki, "Mirroring", Vertical, Horizontal, Single-Screen and Other: the kilobyte each
  // of $2000, $2400, $2800 and $2C00 reaches, read as an arrangement.
  std::array<bool, 4> upper{};
  for (std::size_t i = 0; i < upper.size(); ++i) {
    const std::uint8_t value = board.chrBanks[8 + i];
    if (value < 0xE0) return Mirroring::Other;
    upper[i] = (value & 0x01u) != 0;
  }
  const bool a = upper[0];
  const bool b = upper[1];
  const bool c = upper[2];
  const bool d = upper[3];
  if (a == b && b == c && c == d) {
    return a ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
  }
  if (a == b && c == d) return Mirroring::Horizontal;
  if (a == c && b == d) return Mirroring::Vertical;
  return Mirroring::Other;
}

bool irqAsserted(const Namco163& board) noexcept {
  return board.irq;
}

std::int16_t audioLevel(const Namco163& board) noexcept {
  return board.soundHalted ? std::int16_t{0} : board.soundOutput;
}

}  // namespace neasant
