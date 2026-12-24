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
// Bankswitching, Other Registers; the infobox: no bus conflicts, so the data lines are taken
// whole). The sound registers, the split registers and the MMC5A's are nobody's.
bool writeRegister(Mmc5& board, std::size_t address, std::uint8_t value) noexcept {
  const auto twoBits = static_cast<std::uint8_t>(value & 0x03u);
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
// Internal extended RAM mode, note 4: open bus under modes 0 and 1).
bool readRegister(Mmc5& board, std::size_t address, std::uint8_t& data) noexcept {
  const auto product =
      static_cast<unsigned>(board.multiplicand) * static_cast<unsigned>(board.multiplier);
  switch (address) {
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

  hearConsole(board, pins);
  const auto address = static_cast<std::size_t>(pins.address);
  if (address >= 0x8000) {
    const Window window = windowFor(board, address);
    if (mapsRam(board, window.index)) return accessRam(board, pins, prgRam, window, address);
    // A write to the ROM changes nothing in it.
    if (!pins.write) {
      pins.data = cartridge.prgRom[romBank(board, cartridge, window, address) * 8192 +
                                   (address & 0x1FFFu)];
    }
    return true;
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
  bool answered = true;
  if ((address & 0x2000u) != 0) {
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
  // the scanline IRQ enable flag and IRQ pending flag are set".
  return board.irqPending && board.irqEnabled;
}

std::int16_t audioLevel(const Mmc5&) noexcept {
  return 0;
}

}  // namespace neasant
