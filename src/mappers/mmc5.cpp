#include "neasant/mappers/mmc5.h"

#include "pins.h"

#include <cstddef>
#include <optional>

namespace neasant {

namespace {

// The address the last-read field holds for none: the chip's fourteen PPU address lines
// cannot carry it.
constexpr std::uint16_t kNoAddress = 0xFFFF;

// The CPU cycles without a PPU read that end the frame (NESdev wiki, "MMC5", Scanline
// Detection and Scanline IRQ: "PPU /RD has not been low during the last 3 M2 rises").
constexpr std::uint8_t kIdleCycles = 3;

// The detections a rendered frame makes: the 241st ends the frame (NESdev wiki, "MMC5",
// Scanline Detection and Scanline IRQ: "the 241st scanline is detected").
constexpr std::uint8_t kFrameEndScanline = 240;

// The reads after a detection that are the eight sprite slots' fetches, two nametable reads
// and two pattern reads each (NESdev wiki, "MMC5", CHR Bankswitching; "PPU rendering",
// Line-by-line timing: tile 0's two pattern reads and 31 tiles of four reads come first).
constexpr std::uint8_t kSpriteFetchFirst = 126;
constexpr std::uint8_t kSpriteFetchLast = 157;

// The reads after a detection that fetch the line below's tiles 0 and 1, the two dummy reads
// and tile 2's nametable and attribute reads, the last of them the next detection (NESdev
// wiki, "PPU rendering", Line-by-line timing: dots 321-340). The first steps the split's line.
constexpr std::uint8_t kNextLineFirst = 158;
constexpr std::uint8_t kNextLineLast = 169;

// The split's line that follows 239: the line counter skips the attribute table's rows
// (NESdev wiki, "MMC5", Vertical Split Mode, Vertical Behavior: "proper vertical mirroring of
// the split region nametable").
constexpr std::uint8_t kSplitLastLine = 239;

// The first byte of a nametable's attribute table, the low ten address bits (NESdev wiki,
// "PPU attribute tables").
constexpr std::size_t kAttributeTable = 0x3C0;

// The CPU cycles between two falls of the clock that runs the pulses' envelopes and length
// counters (NESdev wiki, "MMC5 audio", Pulse 1: "the M2 frequency divided by the simplified
// integer 7424").
constexpr std::uint16_t kAudioClockCycles = 7424;

// The length counter's table, indexed by bits 7-3 of a pulse's fourth register (NESdev wiki,
// "MMC5 audio", Pulse 1, the table; "APU Length Counter", Table structure).
constexpr std::array<std::uint8_t, 32> kLengthTable{
    0x0A, 0xFE, 0x14, 0x02, 0x28, 0x04, 0x50, 0x06, 0xA0, 0x08, 0x3C,
    0x0A, 0x0E, 0x0C, 0x1A, 0x0E, 0x0C, 0x10, 0x18, 0x12, 0x30, 0x14,
    0x60, 0x16, 0xC0, 0x18, 0x48, 0x1A, 0x10, 0x1C, 0x20, 0x1E};

// The four waveforms the sequencer reads, by duty, step 0 the top bit and step 7 the bottom
// (NESdev wiki, "APU Pulse", Duty Cycle Sequences: 12.5 %, 25 %, 50 % and 75 %).
constexpr std::array<std::uint8_t, 4> kDutyWaveforms{0b01000000, 0b01100000, 0b01111000,
                                                     0b10011111};

// The mixer's pulse curve in whole numbers, 95.88 / (8128 / n + 100) scaled to a sample's
// 32 767, as 9588 / (100 × (8128 + 100 n)) per unit of n (NESdev wiki, "APU Mixer", Lookup
// Table and the formula).
constexpr std::uint64_t kFullScale = 32767;
constexpr std::uint64_t kPulseNumerator = 9588;
constexpr std::uint64_t kPulseDivisor = 8128;

// The PCM level's step, 0.00335 of full scale a level as 335 of 100 000: the DMC's step in
// the mixer page's linear approximation (NESdev wiki, "APU Mixer", Linear Approximation;
// "MMC5 audio": "equivalent in volume to the APU with equivalent input").
constexpr std::uint64_t kPcmStep = 335;
constexpr std::uint64_t kPcmScale = 100000;

// The least the board's level carries, a sample's least.
constexpr int kLevelFloor = -32768;

// The CHR ROM's banks of 4 KB, 2 to 256; boardFor has refused anything else.
std::size_t chrBank4kCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 4096;
}

// The PRG ROM's banks of 8 KB, 2 to 128; boardFor has refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 8192;
}

// The register that maps a CPU address of $8000-$FFFF, its index into the five, and the
// window's size in KB (NESdev wiki, "MMC5", PRG Bankswitching, the combined table): mode 3
// four 8 KB windows of $5114-$5117; mode 2 a 16 KB window of $5115 over $8000-$BFFF and 8 KB
// windows of $5116 and $5117; mode 1 16 KB windows of $5115 and $5117; mode 0 one 32 KB
// window of $5117.
struct Window {
  std::size_t index = 0;
  std::size_t kilobytes = 8;
};

Window windowFor(const Mmc5& board, std::size_t address) noexcept {
  const std::size_t quarter = (address >> 13) & 3u;
  switch (board.prgMode & 3u) {
    case 3:
      return {.index = 1 + quarter, .kilobytes = 8};
    case 2:
      if (quarter < 2) return {.index = 2, .kilobytes = 16};
      return {.index = 1 + quarter, .kilobytes = 8};
    case 1:
      return {.index = quarter < 2 ? std::size_t{2} : std::size_t{4}, .kilobytes = 16};
    default:
      return {.index = 4, .kilobytes = 32};
  }
}

// Whether a window's register maps RAM (NESdev wiki, "MMC5", PRG Bankswitching: "Register
// $5113 always maps RAM"; bit 7 the RAM/ROM toggle on $5114-$5116; $5117 "is prevented from
// ever entering RAM mode").
bool mapsRam(const Mmc5& board, std::size_t index) noexcept {
  if (index == 0) return true;
  if (index == 4) return false;
  return (board.prgBanks[index] & 0x80u) == 0;
}

// The 8 KB ROM bank a CPU address reaches through a ROM window (NESdev wiki, "MMC5", PRG
// Bankswitching: in an 8 KB range bits 6-0 are PRG A19-A13; in a 16 KB range bits 6-1 are
// A19-A14 and CPU A13 drives A13; in a 32 KB range bits 6-2 are A19-A15 and CPU A14-A13 drive
// A14-A13). A bank past the ROM's end repeats an earlier one ("Mirroring", Memory Mirroring).
std::size_t romBank(const Mmc5& board, const Cartridge& cartridge, Window window,
                    std::size_t address) noexcept {
  const std::size_t value = board.prgBanks[window.index];
  std::size_t bank = value & 0x7Fu;
  if (window.kilobytes == 16) {
    bank = (value & 0x7Eu) | ((address >> 13) & 1u);
  } else if (window.kilobytes == 32) {
    bank = (value & 0x7Cu) | ((address >> 13) & 3u);
  }
  return bank & boards::bankMask(prgBankCount(cartridge));
}

// The offset into the PRG RAM a CPU address reaches through a RAM window, or none (NESdev
// wiki, "MMC5", PRG-RAM configurations, the table: bits 1-0 the page within a chip and bit 2
// the chip; "ExROM", Board Types). The page is the register's bits 2-0 in an 8 KB window and
// its bits 2-1 over CPU A13 in a 16 KB one. EKROM's 8 KB answers pages 0-3 with its one chip;
// ETROM's two 8 KB chips answer pages 0-3 and 4-7, the second's bytes after the first's;
// EWROM's 32 KB answers pages 0-3 each with its own 8 KB; every other page, and every page on
// ELROM, is nobody's.
std::optional<std::size_t> ramOffset(const Mmc5& board, std::span<std::uint8_t> prgRam,
                                     Window window, std::size_t address) noexcept {
  const std::size_t value = board.prgBanks[window.index];
  const std::size_t page =
      window.kilobytes == 16 ? (value & 0x06u) | ((address >> 13) & 1u) : value & 0x07u;
  const std::size_t low = address & 0x1FFFu;
  switch (prgRam.size()) {
    case 8192:
      if (page < 4) return low;
      return std::nullopt;
    case 16384:
      return (page < 4 ? 0 : std::size_t{8192}) + low;
    case 32768:
      if (page < 4) return page * 8192 + low;
      return std::nullopt;
    default:
      return std::nullopt;
  }
}

// A CPU access to a RAM page (NESdev wiki, "MMC5", PRG RAM Protect 1 and 2: a write lands
// only while $5102 holds 2 and $5103 holds 1). A page that is nobody's answers false, the
// console's open bus standing.
bool accessRam(const Mmc5& board, CpuPins& pins, std::span<std::uint8_t> prgRam, Window window,
               std::size_t address) noexcept {
  const std::optional<std::size_t> offset = ramOffset(board, prgRam, window, address);
  if (!offset) return false;
  std::uint8_t& byte = prgRam[*offset];
  if (pins.write) {
    if (board.ramProtect1 == 2 && board.ramProtect2 == 1) byte = pins.data;
  } else {
    pins.data = byte;
  }
  return true;
}

// The ten bits a write to a CHR bank register stores under the CHR mode (NESdev wiki, "MMC5",
// CHR select $5120-$512B, the bit-source table; Upper CHR Bank bits): under 1 KB banks $5130's
// two bits above the byte; under 2 KB banks $5130's bit 0, the byte, and the byte's bit 0; under
// 4 KB banks the byte over a clear bit and the byte's bit 0; under 8 KB banks the byte's low
// seven bits over two clear bits and its bit 0. The bits the table marks unknown are written 0.
std::uint16_t chrRegisterValue(const Mmc5& board, std::uint8_t value) noexcept {
  const auto d = static_cast<unsigned>(value);
  const auto upper = static_cast<unsigned>(board.chrUpper);
  switch (board.chrMode & 3u) {
    case 3:
      return static_cast<std::uint16_t>(upper << 8 | d);
    case 2:
      return static_cast<std::uint16_t>((upper & 1u) << 9 | d << 1 | (d & 1u));
    case 1:
      return static_cast<std::uint16_t>(d << 2 | (d & 1u));
    default:
      return static_cast<std::uint16_t>((d & 0x7Fu) << 3 | (d & 1u));
  }
}

// Whether a pattern-table access reads through the sprites' registers (NESdev wiki, "MMC5",
// CHR Bankswitching; 8x16 mode enable; PPU Data Substitution Enable): with 8x8 sprites or both
// rendering bits clear, always; inside a frame, for the sprite fetches the read count names;
// outside a frame, when the sprites' set was written last, the rule for PPUDATA.
bool spriteSet(const Mmc5& board) noexcept {
  if (!board.sprites8x16 || !board.renderingBits) return true;
  if (board.inFrame) {
    return board.fetchCount >= kSpriteFetchFirst && board.fetchCount <= kSpriteFetchLast;
  }
  return !board.chrBackgroundSetLast;
}

// The offset into the CHR ROM a pattern-table address reaches (NESdev wiki, "MMC5", CHR
// select $5120-$512B, the PPU memory table and the address table): the register for the
// address's slot by mode and set; the bank the register's bits above the size in force, the
// size 1 KB under mode 3 doubling with each mode below, masked to the ROM's banks of that size,
// up to 1024 and so wider than a byte ("Mirroring", Memory Mirroring); the address's low bits
// under the size below it.
std::size_t chrOffset(const Mmc5& board, const Cartridge& cartridge,
                      std::size_t address) noexcept {
  const bool sprites = spriteSet(board);
  const std::size_t mode = board.chrMode & 3u;
  std::size_t slot = 0;
  switch (mode) {
    case 3:
      slot = sprites ? (address >> 10) & 7u : 8 + ((address >> 10) & 3u);
      break;
    case 2:
      slot = sprites ? ((address >> 11) & 3u) * 2 + 1 : 9 + ((address >> 11) & 1u) * 2;
      break;
    case 1:
      slot = sprites ? ((address >> 12) & 1u) * 4 + 3 : 11;
      break;
    default:
      slot = sprites ? 7 : 11;
      break;
  }
  const std::size_t shift = 3 - mode;
  const std::size_t size = std::size_t{1024} << shift;
  const std::size_t banks = cartridge.chrRom.size() / size;
  const std::size_t bank = (static_cast<std::size_t>(board.chrBanks[slot]) >> shift) & (banks - 1);
  return bank * size + (address & (size - 1));
}

// The two-bit source the nametable mapping register names for a PPU address of
// $2000-$3FFF: its bits 11-10 pick the field; bit 12 is not decoded, so $3000-$3FFF repeats
// $2000-$2FFF (NESdev wiki, "MMC5", Nametable mapping).
std::uint8_t nametableField(const Mmc5& board, std::size_t address) noexcept {
  const auto shift = static_cast<unsigned>(2 * ((address >> 10) & 3u));
  return static_cast<std::uint8_t>((board.nametableMap >> shift) & 3u);
}

// The picture's tile column a background read belongs to, 0 to 33, by the reads counted
// since the detection as they stand when it is presented, or none (NESdev wiki, "MMC5",
// Vertical Split Mode, Horizontal Behavior: the 34 nametable fetches of a line; "PPU
// rendering", Line-by-line timing): counts 0 and 1 are the pattern reads of the detecting
// tile, the picture's column 2; counts 2 to 125 are columns 3 to 33, four reads each; counts
// 158 to 169 are columns 0 and 1 of the line below and the reads of its column 2 up to the
// next detection; the sprite slots' reads and a count past a missed detection name none.
std::optional<std::size_t> tileOf(std::uint8_t count) noexcept {
  if (count <= 1) return 2;
  if (count <= 125) return (std::size_t{count} + 10) / 4;
  if (count >= kNextLineFirst && count <= kNextLineLast) {
    return (std::size_t{count} - kNextLineFirst) / 4;
  }
  return std::nullopt;
}

// Whether a background tile column lies in the split region (NESdev wiki, "MMC5", Vertical
// Split Mode: enabled by $5200 bit 7, the region the columns below the threshold on the left
// or the columns from it on the right; "RAM modes %10 or %11 disable split mode").
bool inSplit(const Mmc5& board, std::size_t tile) noexcept {
  if (!board.splitEnabled || board.exramMode >= 2) return false;
  return board.splitRight ? tile >= board.splitThreshold : tile < board.splitThreshold;
}

// A read of a split tile (NESdev wiki, "MMC5", Vertical Split Mode, its three subsections;
// Vertical Split Bank): the nametable byte from the extended RAM's row the split's line
// names and the tile's column; the attribute pair from that row's and column's attribute
// byte in the extended RAM's last 64, chosen by the line's bit 4 and the column's bit 1 and
// copied into all four pairs; a pattern byte from the 4 KB bank $5202 names, the CHR mode
// and $5130 unread, the row from the PPU's own lines, the boards being wired in CL mode
// ("ExROM", Solder Pad Config).
std::uint8_t splitRead(const Mmc5& board, const Cartridge& cartridge, std::size_t address,
                       std::size_t tile) noexcept {
  const std::size_t column = tile & 31u;
  const std::size_t line = board.splitLine;
  if ((address & 0x2000u) == 0) {
    const std::size_t bank = board.splitBank & (chrBank4kCount(cartridge) - 1);
    return cartridge.chrRom[bank * 4096 + (address & 0x0FFFu)];
  }
  if ((address & 0x3FFu) < kAttributeTable) return board.exram[(line >> 3) * 32 + column];
  const std::uint8_t byte = board.exram[kAttributeTable + (line >> 5) * 8 + (column >> 2)];
  const auto shift = static_cast<unsigned>(((line >> 4) & 1u) * 4 + (column & 2u));
  return static_cast<std::uint8_t>(((byte >> shift) & 3u) * 0x55u);
}

// A read of a tile under the extended attributes (NESdev wiki, "MMC5", Extended attributes
// and its address table; Fill-mode color: the register ignored under mode 1; Upper CHR Bank
// bits, Extended Attribute Background Rendering): the attribute pair from the latched byte's
// bits 7-6 in all four pairs, whatever $5105 names; a pattern byte from the 4 KB bank its
// bits 5-0 name under $5130's two bits as they stand at the fetch, the CHR mode and the
// twelve registers unread.
std::uint8_t extendedRead(const Mmc5& board, const Cartridge& cartridge,
                          std::size_t address) noexcept {
  if ((address & 0x2000u) != 0) {
    return static_cast<std::uint8_t>((board.extendedAttribute >> 6) * 0x55u);
  }
  const std::size_t value =
      (std::size_t{board.chrUpper} << 6) | (board.extendedAttribute & 0x3Fu);
  const std::size_t bank = value & (chrBank4kCount(cartridge) - 1);
  return cartridge.chrRom[bank * 4096 + (address & 0x0FFFu)];
}

// The clock the chip's 240 Hz divider gives both pulses (NESdev wiki, "MMC5 audio", Pulse 1:
// the envelope and the length counter "fixed to a 240Hz update rate"; "APU Envelope"; "APU
// Length Counter", Clocking): the envelope, then the length counter.
void clockPulse(Mmc5Pulse& pulse) noexcept {
  if (pulse.envelopeStart) {
    pulse.envelopeStart = false;
    pulse.decay = 15;
    pulse.envelopeDivider = pulse.volume;
  } else if (pulse.envelopeDivider > 0) {
    --pulse.envelopeDivider;
  } else {
    pulse.envelopeDivider = pulse.volume;
    if (pulse.decay > 0) {
      --pulse.decay;
    } else if (pulse.halt) {
      pulse.decay = 15;
    }
  }
  if (pulse.lengthCounter > 0 && !pulse.halt) --pulse.lengthCounter;
}

// A pulse's timer on one CPU cycle (NESdev wiki, "APU Pulse", Sequencer operation: the timer
// counts every second CPU cycle, which a count of twice the period plus one in CPU cycles
// gives): above 0 it counts down; at 0 it reloads and steps the sequencer.
void tickPulse(Mmc5Pulse& pulse) noexcept {
  if (pulse.timer > 0) {
    --pulse.timer;
    return;
  }
  pulse.timer = static_cast<std::uint16_t>(2 * pulse.period + 1);
  pulse.step = static_cast<std::uint8_t>((pulse.step + 1) & 7u);
}

// A byte reaching the PCM channel (NESdev wiki, "MMC5 audio", PCM description: "If you try
// to assign a value of $00, the DAC is not changed; an IRQ is generated instead"; IRQ
// operation: irqTrip is 1 for a value of 0 and 0 otherwise).
void pcmByte(Mmc5& board, std::uint8_t value) noexcept {
  if (value == 0) {
    board.pcmIrqPending = true;
    return;
  }
  board.pcmLevel = value;
  board.pcmIrqPending = false;
}

// A pulse's level, 0 to 15 (NESdev wiki, "APU Pulse", Mixer output, less the sweep's and the
// short period's silences; "MMC5 audio", Pulse 1): the volume or the decay level while the
// waveform is high at the step and the length counter is above 0.
std::uint64_t pulseLevel(const Mmc5Pulse& pulse) noexcept {
  const bool high = ((kDutyWaveforms[pulse.duty & 3u] >> (7u - (pulse.step & 7u))) & 1u) != 0;
  if (!high || pulse.lengthCounter == 0) return 0;
  return pulse.constantVolume ? pulse.volume : pulse.decay;
}

// Ends the frame the chip is in, as the idle cycles and a $2001 write with both rendering
// bits clear do: the in-frame flag and the run of matching reads alone (NESdev wiki, "MMC5",
// Scanline Detection and Scanline IRQ, the pseudocode's M2 and write clauses).
void leaveFrame(Mmc5& board) noexcept {
  board.inFrame = false;
  board.lastPpuAddress = kNoAddress;
  board.matchCount = 0;
}

// Ends the frame with the scanline IRQ acknowledged and the counter reset (NESdev wiki,
// "MMC5", Scanline Detection and Scanline IRQ, the first list).
void resetFrame(Mmc5& board) noexcept {
  leaveFrame(board);
  board.irqPending = false;
  board.scanline = 0;
}

// The console's own addresses as the chip hears them (NESdev wiki, "MMC5", 8x16 mode enable;
// PPU Data Substitution Enable: "The MMC5 only listens to the fully decoded address $2001";
// Scanline Detection and Scanline IRQ, the two lists and the pseudocode's write and read
// clauses). A write to $4014 is not heard, the page's "believed but not tested".
void hearConsole(Mmc5& board, const CpuPins& pins) noexcept {
  if (pins.write) {
    if (pins.address == 0x2000) {
      board.sprites8x16 = (pins.data & 0x20u) != 0;
    } else if (pins.address == 0x2001) {
      const bool rendering = (pins.data & 0x18u) != 0;
      if (!rendering) {
        board.renderingBits = false;
        leaveFrame(board);
      } else if (!board.renderingBits) {
        // "when the MMC5 believes that $2001 bits 3 and 4 are both clear and then either one
        // of them gets set"; "The transition from disabled to enabled resets the scanline
        // counter".
        board.renderingBits = true;
        resetFrame(board);
      }
    }
  } else if (pins.address == 0xFFFA || pins.address == 0xFFFB) {
    // "CPU reads the interrupt vector from addresses $FFFA and $FFFB"; "the user program
    // intentionally reads from CPU addresses $FFFA or $FFFB".
    resetFrame(board);
  }
}

// A write to $4020-$5FFF (NESdev wiki, "MMC5", Configuration, PRG Bankswitching, CHR
// Bankswitching, Other Registers, Vertical Split Mode, Vertical Split Scroll, Vertical Split
// Bank; "MMC5 audio", Pulse 1, Pulse 2, PCM Mode/IRQ, Raw PCM, Status; "APU Pulse",
// Registers; "APU Length Counter"; the infobox: no bus conflicts, so the data lines are taken
// whole). $5001 and $5005 are decoded and hold nothing, the chip having no sweep units; the
// MMC5A's registers are nobody's.
bool writeRegister(Mmc5& board, std::size_t address, std::uint8_t value) noexcept {
  const auto twoBits = static_cast<std::uint8_t>(value & 0x03u);
  if (address >= 0x5000 && address <= 0x5007) {
    Mmc5Pulse& pulse = board.pulse[(address >> 2) & 1u];
    switch (address & 3u) {
      case 0:
        pulse.duty = static_cast<std::uint8_t>(value >> 6);
        pulse.halt = (value & 0x20u) != 0;
        pulse.constantVolume = (value & 0x10u) != 0;
        pulse.volume = static_cast<std::uint8_t>(value & 0x0Fu);
        break;
      case 2:
        pulse.period = static_cast<std::uint16_t>((pulse.period & 0x700u) | value);
        break;
      case 3:
        pulse.period =
            static_cast<std::uint16_t>((pulse.period & 0xFFu) | ((value & 0x07u) << 8));
        pulse.step = 0;
        pulse.envelopeStart = true;
        if (pulse.enabled) pulse.lengthCounter = kLengthTable[value >> 3];
        break;
      default:
        break;
    }
    return true;
  }
  switch (address) {
    case 0x5010:
      board.pcmIrqEnabled = (value & 0x80u) != 0;
      board.pcmReadMode = (value & 0x01u) != 0;
      return true;
    case 0x5011:
      // "Ignores direct writes in PCM read-mode".
      if (!board.pcmReadMode) pcmByte(board, value);
      return true;
    case 0x5015:
      for (std::size_t i = 0; i < board.pulse.size(); ++i) {
        Mmc5Pulse& pulse = board.pulse[i];
        pulse.enabled = ((value >> i) & 1u) != 0;
        if (!pulse.enabled) pulse.lengthCounter = 0;
      }
      return true;
    case 0x5200:
      board.splitEnabled = (value & 0x80u) != 0;
      board.splitRight = (value & 0x40u) != 0;
      board.splitThreshold = static_cast<std::uint8_t>(value & 0x1Fu);
      return true;
    case 0x5201:
      board.splitScroll = value;
      return true;
    case 0x5202:
      board.splitBank = value;
      return true;
    default:
      break;
  }
  switch (address) {
    case 0x5100:
      board.prgMode = twoBits;
      return true;
    case 0x5101:
      board.chrMode = twoBits;
      return true;
    case 0x5102:
      board.ramProtect1 = twoBits;
      return true;
    case 0x5103:
      board.ramProtect2 = twoBits;
      return true;
    case 0x5104:
      board.exramMode = twoBits;
      return true;
    case 0x5105:
      board.nametableMap = value;
      return true;
    case 0x5106:
      board.fillTile = value;
      return true;
    case 0x5107:
      board.fillColor = twoBits;
      return true;
    case 0x5130:
      board.chrUpper = twoBits;
      return true;
    case 0x5203:
      board.irqTarget = value;
      return true;
    case 0x5204:
      board.irqEnabled = (value & 0x80u) != 0;
      return true;
    case 0x5205:
      board.multiplicand = value;
      return true;
    case 0x5206:
      board.multiplier = value;
      return true;
    default:
      break;
  }
  if (address >= 0x5113 && address <= 0x5117) {
    board.prgBanks[address - 0x5113] = value;
    return true;
  }
  if (address >= 0x5120 && address <= 0x512B) {
    board.chrBanks[address - 0x5120] = chrRegisterValue(board, value);
    board.chrBackgroundSetLast = address >= 0x5128;
    return true;
  }
  if (address >= 0x5C00 && address <= 0x5FFF) {
    // NESdev wiki, "MMC5", Internal extended RAM mode, the table and note 3: writable under
    // mode 2, under modes 0 and 1 while the PPU renders, ignored outside it, and read-only
    // under mode 3.
    const bool lands =
        board.exramMode == 2 || (board.exramMode < 2 && board.inFrame);
    if (lands) board.exram[address & 0x3FFu] = value;
    return true;
  }
  return false;
}

// A read of $4020-$5FFF (NESdev wiki, "MMC5", Scanline IRQ Status, Read: bit 7 the pending
// flag, bit 6 the in-frame flag, the read acknowledging; Unsigned 8x8 to 16 Multiplier;
// Internal extended RAM mode, note 4: open bus under modes 0 and 1; "MMC5 audio", PCM
// Mode/IRQ: bit 7 the interrupt, bit 0 the revision, 0 on the letterless chip, the read
// acknowledging; Status: the two pulses' length counters in bits 1-0). The pulse registers,
// $5011 and the split registers are write-only.
bool readRegister(Mmc5& board, std::size_t address, std::uint8_t& data) noexcept {
  const auto product =
      static_cast<unsigned>(board.multiplicand) * static_cast<unsigned>(board.multiplier);
  switch (address) {
    case 0x5010:
      data = static_cast<std::uint8_t>(board.pcmIrqPending && board.pcmIrqEnabled ? 0x80u : 0u);
      board.pcmIrqPending = false;
      return true;
    case 0x5015:
      data = static_cast<std::uint8_t>((board.pulse[0].lengthCounter > 0 ? 1u : 0u) |
                                       (board.pulse[1].lengthCounter > 0 ? 2u : 0u));
      return true;
    case 0x5204:
      data = static_cast<std::uint8_t>((board.irqPending ? 0x80u : 0u) |
                                       (board.inFrame ? 0x40u : 0u));
      board.irqPending = false;
      return true;
    case 0x5205:
      data = static_cast<std::uint8_t>(product & 0xFFu);
      return true;
    case 0x5206:
      data = static_cast<std::uint8_t>(product >> 8);
      return true;
    default:
      break;
  }
  if (address >= 0x5C00 && address <= 0x5FFF && board.exramMode >= 2) {
    data = board.exram[address & 0x3FFu];
    return true;
  }
  return false;
}

// The scanline detector on a PPU read (NESdev wiki, "MMC5", Scanline Detection and Scanline
// IRQ: "three consecutive PPU reads from the same nametable address in the range $2xxx. Once
// this has been seen, the next PPU read, regardless of address, is the point at which the
// scanline is detected"; IRQ Scanline Compare Value: "$00 is a special case"). The first
// detection of a frame acknowledges the IRQ; the 241st ends the frame.
void detectorRead(Mmc5& board, std::uint16_t address) noexcept {
  board.ppuReadSeen = true;
  if (board.matchCount == 2) {
    board.matchCount = 0;
    board.fetchCount = 0;
    if (!board.inFrame) {
      board.inFrame = true;
      board.scanline = 0;
      board.irqPending = false;
      // "a separate v-split scanline counter that resets to the vertical scrolling value in
      // $5201 each v-blank" (Vertical Split Mode, Vertical Behavior): the frame's first line.
      board.splitLine = board.splitScroll;
    } else {
      ++board.scanline;
      if (board.scanline == kFrameEndScanline) {
        resetFrame(board);
        return;
      }
      if (board.scanline == board.irqTarget) board.irqPending = true;
    }
  } else {
    const bool nametable = address >= 0x2000 && address <= 0x2FFF;
    if (nametable && address == board.lastPpuAddress) {
      ++board.matchCount;
    } else {
      board.matchCount = 0;
    }
    if (board.fetchCount < 0xFF) ++board.fetchCount;
  }
  board.lastPpuAddress = address;
}

}  // namespace

bool cpuCycle(Mmc5& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ, the pseudocode's M2 clause: the
  // count moves as the cycle is presented, before its access.
  if (board.ppuReadSeen) {
    board.idleCycles = 0;
  } else if (board.idleCycles < kIdleCycles) {
    ++board.idleCycles;
    if (board.idleCycles == kIdleCycles) leaveFrame(board);
  }
  board.ppuReadSeen = false;

  // NESdev wiki, "MMC5 audio", Pulse 1: the envelopes and length counters at the M2
  // frequency divided by 7424; "APU Pulse", Sequencer operation. The sound moves before the
  // access, so a write lands behind the cycle's clock and ticks.
  if (++board.audioDivider == kAudioClockCycles) {
    board.audioDivider = 0;
    for (Mmc5Pulse& pulse : board.pulse) clockPulse(pulse);
  }
  for (Mmc5Pulse& pulse : board.pulse) tickPulse(pulse);

  hearConsole(board, pins);
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x8000) {
    const Window window = windowFor(board, address);
    bool decoded = true;
    if (mapsRam(board, window.index)) {
      decoded = accessRam(board, pins, prgRam, window, address);
    } else if (!pins.write) {
      // A write to the ROM changes nothing in it.
      pins.data = cartridge.prgRom[romBank(board, cartridge, window, address) * 8192 +
                                   (address & 0x1FFFu)];
    }
    // NESdev wiki, "MMC5 audio", Raw PCM: "Write-by-read writes to this register in PCM
    // read-mode"; PCM description: "reading a value from $8000-BFFF (in read mode)". The
    // byte is the one the data lines carry after the access, whoever reads.
    if (board.pcmReadMode && !pins.write && address < 0xC000) pcmByte(board, pins.data);
    return decoded;
  }
  if (address >= 0x6000) return accessRam(board, pins, prgRam, {.index = 0}, address);
  if (address >= 0x4020) {
    if (pins.write) return writeRegister(board, address, pins.data);
    return readRegister(board, address, pins.data);
  }
  return false;
}

bool ppuAccess(Mmc5& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t>) {
  const auto address = static_cast<std::size_t>(pins.address);
  // NESdev wiki, "MMC5", Vertical Split Mode, Vertical Behavior: the split's line steps as a
  // line's first tile is fetched, before that read is answered, whether or not the split is
  // on; 239 is followed by 0, the attribute rows skipped, and a loaded 240 to 255 counts on
  // through 255.
  if (pins.read && board.inFrame && board.fetchCount == kNextLineFirst) {
    board.splitLine = board.splitLine == kSplitLastLine
                          ? std::uint8_t{0}
                          : static_cast<std::uint8_t>(board.splitLine + 1);
  }
  // NESdev wiki, "MMC5", PPU Data Substitution Enable; Method of Operation: the chip
  // substitutes background reads inside a frame with a rendering bit set, placing each by
  // the reads counted since the detection.
  const std::optional<std::size_t> tile =
      pins.read && board.renderingBits && board.inFrame ? tileOf(board.fetchCount)
                                                        : std::nullopt;
  bool answered = true;
  if (tile && inSplit(board, *tile)) {
    pins.ciramEnable = false;
    pins.ciramA10 = false;
    pins.data = splitRead(board, cartridge, address, *tile);
  } else if (tile && board.exramMode == 1 &&
             ((address & 0x2000u) == 0 || (address & 0x3FFu) >= kAttributeTable)) {
    pins.ciramEnable = false;
    pins.ciramA10 = false;
    pins.data = extendedRead(board, cartridge, address);
  } else if ((address & 0x2000u) != 0) {
    // NESdev wiki, "MMC5", Nametable mapping; Fill-mode tile; Fill-mode color; Internal
    // extended RAM mode, the table: a nametable reads as zeros under modes 2 and 3.
    const std::uint8_t field = nametableField(board, address);
    const std::size_t low = address & 0x3FFu;
    pins.ciramEnable = field < 2;
    pins.ciramA10 = field == 1;
    if (field < 2) {
      answered = false;
    } else if (field == 2) {
      if (board.exramMode < 2) {
        if (pins.write) {
          board.exram[low] = pins.data;
        } else if (pins.read) {
          pins.data = board.exram[low];
        }
      } else if (pins.read) {
        pins.data = 0;
      }
    } else if (pins.read) {
      pins.data = low < 0x3C0 ? board.fillTile
                              : static_cast<std::uint8_t>(board.fillColor * 0x55u);
    }
  } else {
    pins.ciramEnable = false;
    pins.ciramA10 = false;
    // NESdev wiki, "MMC5", CHR Bankswitching; a write to the ROM changes nothing.
    if (pins.read) pins.data = cartridge.chrRom[chrOffset(board, cartridge, address)];
  }
  // NESdev wiki, "MMC5", Extended attributes: each extended RAM byte enhances "the background
  // tile at the corresponding nametable address", and "the extended attributes are 1-screen
  // mirrored". Every nametable byte read keeps its entry, after the byte is answered.
  if (pins.read && (address & 0x2000u) != 0 && (address & 0x3FFu) < kAttributeTable) {
    board.extendedAttribute = board.exram[address & 0x3FFu];
  }
  if (pins.read) detectorRead(board, pins.address);
  return answered;
}

Mirroring mirroring(const Mmc5& board, const Cartridge&) noexcept {
  // NESdev wiki, "MMC5", Nametable mapping; "Mirroring", Horizontal, Vertical, Single-Screen
  // and Other.
  std::array<std::uint8_t, 4> fields{};
  for (std::size_t i = 0; i < fields.size(); ++i) {
    fields[i] = nametableField(board, 0x2000 + i * 0x400);
    if (fields[i] > 1) return Mirroring::Other;
  }
  const auto [a, b, c, d] = fields;
  if (a == b && b == c && c == d) {
    return a != 0 ? Mirroring::SingleScreenUpper : Mirroring::SingleScreenLower;
  }
  if (a == b && c == d) return Mirroring::Horizontal;
  if (a == c && b == d) return Mirroring::Vertical;
  return Mirroring::Other;
}

bool irqAsserted(const Mmc5& board) noexcept {
  // NESdev wiki, "MMC5", Scanline IRQ Status: "an actual IRQ is only sent to the CPU if both
  // the scanline IRQ enable flag and IRQ pending flag are set"; "MMC5 audio", IRQ operation:
  // "Cart /IRQ line= NOT(irqTrip AND irqEnable)". The two share the one output.
  return (board.irqPending && board.irqEnabled) ||
         (board.pcmIrqPending && board.pcmIrqEnabled);
}

std::int16_t audioLevel(const Mmc5& board) noexcept {
  // NESdev wiki, "APU Mixer": pulse_out = 95.88 / (8128 / (pulse1 + pulse2) + 100), 0 with
  // both at 0, half the divisor added so the value rounds to the nearest; the linear
  // approximation's 0.00335 a DMC step for the PCM level ("MMC5 audio": the pulses
  // "equivalent in volume to the corresponding APU channels", the PCM "similarly equivalent
  // in volume to the APU with equivalent input", "the polarity of all MMC5 channels is
  // reversed"; "ExROM", the sound circuitry: equal resistors into one amplifier).
  const std::uint64_t pulses = pulseLevel(board.pulse[0]) + pulseLevel(board.pulse[1]);
  const std::uint64_t pulseDivisor = 100 * (kPulseDivisor + 100 * pulses);
  const std::uint64_t pulseOut =
      (kFullScale * kPulseNumerator * pulses + pulseDivisor / 2) / pulseDivisor;
  const std::uint64_t pcmOut =
      (kFullScale * kPcmStep * board.pcmLevel + kPcmScale / 2) / kPcmScale;
  const int level = -static_cast<int>(pulseOut + pcmOut);
  return static_cast<std::int16_t>(level < kLevelFloor ? kLevelFloor : level);
}

}  // namespace neasant
