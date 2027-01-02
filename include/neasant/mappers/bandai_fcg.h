#pragma once

// Bandai FCG-1, FCG-2 and LZ93D50, mapper 16: the boards of Dragon Ball 3, Famicom Jump, Dragon
// Ball Z II and eleven more Bandai titles. The FCG-1 and FCG-2 answer at CPU $6000-$7FFF and the
// LZ93D50 at $8000-$FFFF, each reading the address's low four bits as the register and nothing
// else of it, the same registers either way: eight select 1 KB CHR ROM banks over the pattern
// tables, one selects the 16 KB PRG ROM bank at $8000-$BFFF under the ROM's last bank, fixed at
// $C000, one selects the nametable arrangement, the two single screens among them, and three
// drive a 16-bit counter that counts down every CPU cycle while enabled and raises the IRQ
// output when it holds zero; on the FCG-1 and FCG-2 the two counter registers write the counter
// itself, on the LZ93D50 a latch the control register copies into it. The LZ93D50 can carry a
// 24C02 serial EEPROM of 256 bytes, the cartridge's save, driven bit by bit over I²C from a
// control register's clock, data and direction bits and read back through bit 4 of
// $6000-$7FFF. Under submapper 0 both ranges answer; under submapper 4 the FCG-1/2 alone and
// under 5 the LZ93D50 alone. Mapper 159 is the LZ93D50 with Xicor's X24C01, a serial EEPROM of
// 128 bytes, in the 24C02's place: the LZ93D50's range alone answers, as under submapper 5, and
// the control register drives the X24C01, whose command is a start and then one byte of seven
// address bits and the read/write bit, with no device-address byte before it. The chips have no
// sound (NESdev wiki, "INES Mapper 016": the lead, the submapper table, Game List, Banks,
// Registers; "NES 2.0 submappers", 016; "INES Mapper 159": the lead, Banks, Registers; Microchip
// 24C02C data sheet DS21202J, sections 2 to 8; Xicor X24C01 data sheet, Device Operation, Write
// Operations, Read Operations).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

// Where the 24C02 or the X24C01 is in a transfer (24C02C data sheet, 4.0 to 8.3; X24C01 data
// sheet, Device Operation to Read Operations): idle, awaiting a start; receiving the 24C02's
// control byte that follows a start; receiving the X24C01's address byte that follows a start;
// receiving the word address that follows a 24C02 write's control byte; receiving a data byte
// to write; transmitting a data byte read.
enum class I2cStage : std::uint8_t {
  Idle,         // no transfer: every clock is ignored until a start
  Control,      // the byte after a start: 1010, three chip-select bits and the read/write bit (5.0)
  AddressWithDirection,  // the byte after a start on the X24C01: the seven-bit word address in
                         // bits 7-1 and the read/write bit in bit 0 (X24C01 data sheet, Device
                         // Operation: "a seven bit word address and a R/W bit", Figures 4 and 7)
  WordAddress,  // the byte after a write's control byte: the address pointer (6.1)
  DataIn,       // a byte written into the array at the pointer, the pointer stepping within its
                // page (6.1, 6.2)
  DataOut,      // a byte read from the array at the pointer, most significant bit first, the
                // pointer stepping through the array (8.1 to 8.3)
};

// A 24C02 or an X24C01 serial EEPROM on the two-wire bus the LZ93D50 drives, the chip told by
// the array's size, 256 bytes the 24C02 on mapper 16 and 128 the X24C01 on mapper 159: its
// stage, the bit in flight, the byte being shifted, its address pointer and the level it drives
// the data line to. The array is the tail of the cartridge's PRG RAM (BandaiFcg below), the save
// on a cartridge with a battery; the rules that move the unit on the lines' edges are the
// board's own (Microchip 24C02C data sheet DS21202J, 2.1, 3.0, 4.0 to 4.5, 5.0, 6.1 to 6.3, 8.1
// to 8.3; Xicor X24C01 data sheet, Device Operation, Write Operations, Read Operations).
struct I2cEeprom {
  // The transfer under way (I2cStage). Idle at power-on.
  I2cStage stage = I2cStage::Idle;
  // Where the device is in the byte: 0 to 7 the data bits clocked in or placed so far, 8 the
  // eighth bit clocked and the acknowledge clock not yet begun, 9 the acknowledge clock under
  // way, the device pulling the line low for a byte it received or releasing it for the master's
  // acknowledge of a byte it sent (4.5, Figure 4-2). 0 at power-on.
  std::uint8_t bit = 0;
  // The byte in flight: the bits shifted in from the data line, most significant first, or the
  // byte read from the array being shifted out (4.4). 0 at power-on.
  std::uint8_t shift = 0;
  // The address pointer. On the 24C02 the word address last received, one more within its
  // 16-byte page after each byte written and one more through the whole array after each byte
  // read, rolling over from $FF to $00 (24C02C data sheet, 6.2, 8.1, 8.3). On the X24C01 the
  // seven address bits of the byte after a start, one more within its four-byte page after each
  // byte written and one more through the array after each byte read, rolling over from 127 to 0
  // (X24C01 data sheet, Page Write, Sequential Read). 0 at power-on.
  std::uint8_t address = 0;
  // The level the device drives the data line to: false pulls it low, for an acknowledge or a 0
  // bit it transmits; true releases it, the line then the master's to drive or the pull-up's
  // (2.1, 4.5). Released at power-on.
  bool output = true;
  // The clock line as the device last saw it, from which it reads the clock's edges (4.4). Low
  // at power-on, the board's register driving it low.
  bool scl = false;
  // The data line as the device last saw it, the master's level and its own output together,
  // from which it reads a start and a stop (4.2, 4.3). Low at power-on.
  bool sda = false;
  [[nodiscard]] bool operator==(const I2cEeprom&) const noexcept = default;
};

struct BandaiFcg {
  // The eight CHR bank registers, the address's low nibble 0 to 7 in either range: the 1 KB bank
  // at $0000, $0400, $0800, $0C00, $1000, $1400, $1800 and $1C00 in turn, the byte whole. A bank
  // above the ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 016", Banks,
  // CHR Bank Select). 0 at power-on, a value the page does not give.
  std::array<std::uint8_t, 8> chrBanks{};
  // The PRG bank register, nibble 8, bits 3-0: the 16 KB bank at $8000-$BFFF; $C000-$FFFF is the
  // ROM's last bank. A bank above the ROM's count wraps as the address lines give (NESdev wiki,
  // "INES Mapper 016", Banks, PRG-ROM Bank Select). 0 at power-on.
  std::uint8_t prgBank = 0;
  // The arrangement register, nibble 9, bits 1-0: 0 CIRAM A10 from PPU A10, vertical mirroring;
  // 1 from PPU A11, horizontal; 2 held low, the lower single screen; 3 held high, the upper
  // (NESdev wiki, "INES Mapper 016", Nametable Arrangement Select: "0: Horizontal (A10), 1:
  // Vertical (A11), 2: One-screen, page 0 (GND), 3: One-screen, page 1 (VCC)"). 0 at power-on.
  std::uint8_t nametable = 0;
  // Nibble $A bit 0: whether the counter counts (NESdev wiki, "INES Mapper 016", IRQ Control: "0:
  // Counting disabled, 1: Counting enabled"). False at power-on.
  bool irqEnabled = false;
  // The 16-bit counter: one less every CPU cycle while enabled, running on past zero; written
  // byte by byte through nibbles $B and $C in the FCG-1/2's range, loaded from the latch by a
  // write to the LZ93D50's control register (NESdev wiki, "INES Mapper 016", IRQ Latch/Counter:
  // "the counter decreases on every M2 cycle", "directly modifies the counter itself"). 0 at
  // power-on.
  std::uint16_t irqCounter = 0;
  // The LZ93D50's latch: nibble $B its low byte and $C its high in that chip's range, copied into
  // the counter by a write to $800A (NESdev wiki, "INES Mapper 016", IRQ Latch/Counter: "a latch
  // that will only be copied to the actual counter when register $800A is written to"). 0 at
  // power-on.
  std::uint16_t irqLatch = 0;
  // The IRQ output: raised when the enabled counter holds zero after a cycle's step, and when a
  // write to the control register enables counting with the counter at zero; held until a write
  // to the control register in either range (NESdev wiki, "INES Mapper 016", IRQ Control:
  // "Writing to this register acknowledges a pending IRQ", "an IRQ is generated immediately"; IRQ
  // Latch/Counter: "When it holds a value of zero, an IRQ is generated"). False at power-on.
  bool irq = false;
  // $800D bit 5, the EEPROM's clock line SCL as the board drives it (NESdev wiki, "INES Mapper
  // 016", EEPROM Control: "I²C SCL"). Low at power-on.
  bool eepromClock = false;
  // $800D bit 6, the board's drive of the EEPROM's data line SDA: clear, pulled low; set,
  // released, the line then the device's or the pull-up's, the bus being open-drain (NESdev wiki,
  // "INES Mapper 016", EEPROM Control: "I²C SDA"; 24C02C data sheet, 2.1). Low at power-on.
  bool eepromData = false;
  // $800D bit 7, the direction bit: set, the board releases the data line whatever bit 6 holds
  // and a read of $6000-$7FFF answers the line in bit 4; clear, the board drives the line from
  // bit 6 and the read is open bus (NESdev wiki, "INES Mapper 016", EEPROM Control: "Direction
  // bit (1=Enable Read)"; Read Serial EEPROM). False at power-on.
  bool eepromRead = false;
  // The 24C02 or the X24C01 on the bus, moved by every write to $800D on a cartridge that carries
  // it, the 256 or the 128 bytes of PRG RAM; standing idle on one that does not (NESdev wiki,
  // "INES Mapper 016", EEPROM Control: "only has an effect if a 24C02 EEPROM is present"; "INES
  // Mapper 159", Registers).
  I2cEeprom eeprom{};
  [[nodiscard]] bool operator==(const BandaiFcg&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the counter. Before the access the counter
// moves: while enabled, one less, and the IRQ output raised when it then holds zero. Then the
// access. Answers true when the board decodes the address. At $8000-$FFFF, the LZ93D50's range:
// a read drives the byte of the window's bank, the PRG register's 16 KB bank at $8000 and the
// ROM's last at $C000; a write lands in the register the address's low nibble names, nothing
// else of the address counting: 0 to 7 the CHR banks, 8 the PRG bank, 9 the arrangement, $A the
// control register, which acknowledges the interrupt, takes the enable, copies the latch into
// the counter and raises the interrupt at once when it has enabled counting with the counter at
// zero, $B and $C the latch's two bytes, $D the EEPROM control, whose three bits move the lines
// the device reads, $E and $F nowhere; under submapper 4 the writes land nowhere. At
// $6000-$7FFF, the FCG-1/2's range: a write lands likewise by the low nibble, $A acknowledging,
// taking the enable and raising the interrupt at once with the counter at zero, $B and $C the
// counter's own two bytes, $D to $F nowhere; under submapper 5, and under mapper 159, the writes
// are nobody's. A read of $6000-$7FFF answers bit 4 from the data line, the other bits as the
// bus holds them, while the cartridge carries the EEPROM and the direction bit is set, under
// submappers 0 and 5 and under mapper 159; every
// other read there, and every access below $6000, is nobody's on this board and answers false
// with `data` untouched. Every cycle moves the counter, whatever its address.
bool cpuCycle(BandaiFcg& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the arrangement register says, and answers the pattern tables from the
// 1 KB CHR ROM bank each window's register names: true for $0000-$1FFF, false above. A write to
// the ROM changes nothing; a presentation with neither strobe low, an address alone, moves the
// lines and nothing else.
bool ppuAccess(BandaiFcg& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the register holds: Vertical, Horizontal, or one of the two single screens.
// The cartridge's own mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const BandaiFcg& board, const Cartridge&) noexcept;

// The board's IRQ output: the counter's, held from its zero until a write to the control
// register.
[[nodiscard]] bool irqAsserted(const BandaiFcg& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the Bandai chips have none, so 0.
[[nodiscard]] std::int16_t audioLevel(const BandaiFcg&) noexcept;

}  // namespace neasant
