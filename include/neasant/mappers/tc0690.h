#pragma once

// Taito TC0690, mapper 48: the board of Bubble Bobble 2, Captain Saver, Don Doko Don 2,
// Bakushou!! Jinsei Gekijou 3 and the Japanese releases of The Flintstones and The Jetsons,
// whose dumps name mapper 33. The banking is the TC0190's: two registers select 8 KB PRG ROM
// banks at $8000-$9FFF and $A000-$BFFF under the ROM's last two banks, fixed at $C000 and
// $E000; two registers select 2 KB CHR ROM banks over $0000-$0FFF by their whole byte,
// reaching 512 KB, and four select 1 KB banks over $1000-$1FFF, reaching the first 256 KB. A
// register at $E000 drives CIRAM A10 from PPU A10 or PPU A11. A scanline counter clocked as
// the MMC3's is, by PPU A12 rising after three falling edges of M2 with the line low, reloads
// from a latch written inverted and counts down, and raises the IRQ output on the fourth CPU
// cycle after a clock that leaves it at zero while $C002 has enabled it, holding the output
// until $C003 acknowledges it. The chip reads address bits 14-13 and 1-0 of a write to
// $8000-$FFFF and nothing else of it; it has no sound (NESdev wiki, "INES Mapper 048": the
// lead, Notes, Registers, PRG Setup, CHR Setup, IRQs; "INES Mapper 033", the note on the 2 KB
// banks; "MMC3", IRQ Specifics).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

struct Tc0690 {
  // The two PRG select registers, bits 5-0 of $8000 and of $8001: the 8 KB bank at $8000-$9FFF
  // and the bank at $A000-$BFFF; $C000-$DFFF and $E000-$FFFF are the ROM's last two banks. A
  // bank above the ROM's count wraps as the address lines give (NESdev wiki, "INES Mapper 048",
  // Registers, PRG Setup; "INES Mapper 033", Registers, the six bits). 0 at power-on, a value
  // the page does not give.
  std::array<std::uint8_t, 2> prgBanks{};
  // The six CHR bank registers, $8002, $8003 and $A000-$A003 in turn: the first two the 2 KB
  // banks at $0000 and $0800, the byte whole as a count of 2 KB; the last four the 1 KB banks
  // at $1000, $1400, $1800 and $1C00. A bank above the ROM's count wraps as the address lines
  // give (NESdev wiki, "INES Mapper 048", Registers, CHR Setup; "INES Mapper 033", the note on
  // the 2 KB banks). 0 at power-on.
  std::array<std::uint8_t, 6> chrBanks{};
  // $E000 bit 6: clear, CIRAM A10 follows PPU A10, vertical mirroring; set, PPU A11, horizontal
  // (NESdev wiki, "INES Mapper 048", Registers: "$E000: [.M.. ....] Mirroring 0 = Vert 1 =
  // Horz"). False at power-on.
  bool horizontalMirroring = false;
  // The value the counter reloads with: the byte written to $C000 inverted, so a write of $06
  // loads $F9 as it would on an MMC3 (NESdev wiki, "INES Mapper 048", IRQs: "The written reload
  // value is inverted"; "MMC3", IRQ latch). 0 at power-on.
  std::uint8_t irqLatch = 0;
  // The scanline counter, clocked by filtered A12 as the MMC3's is (NESdev wiki, "INES Mapper
  // 048", IRQs; "MMC3", IRQ Specifics). 0 at power-on.
  std::uint8_t irqCounter = 0;
  // The reload flag a write to $C001 sets: the next clock reloads the counter and clears it
  // (NESdev wiki, "INES Mapper 048", Registers: "$C001: IRQ Clear", the MMC3's $C001; "MMC3",
  // IRQ reload and IRQ Specifics). False at power-on.
  bool irqReload = false;
  // Whether the flag cannot be set: a clock that found it set leaves it so until the next
  // clock, and a write to $C001 in between sets only the counter's bit 7 (NESdev wiki, "MMC3",
  // IRQ Specifics: the flag "cannot be set again until the next clock"; blargg's mmc3_test
  // readme, MMC3 Operation). False at power-on.
  bool irqReloadBlocked = false;
  // Whether a write to $C002 has enabled the output since the last write to $C003 (NESdev wiki,
  // "INES Mapper 048", Registers and IRQs: $C002 the MMC3's $E001 and $C003 its $E000; "MMC3",
  // IRQ disable and IRQ enable). False at power-on.
  bool irqEnabled = false;
  // The CPU cycles left before a clock's trip raises the output, 0 with none on its way: a
  // clock that leaves the counter at zero while the output is enabled sets 4, each CPU cycle
  // presented counts one off, and the cycle that reaches 0 raises the output; a write to $C003
  // clears it, and a second clock on the way starts it over (NESdev wiki, "INES Mapper 048",
  // IRQs: "about a 4 CPU cycle delay from the normal MMC3 IRQ time"). 0 at power-on.
  std::uint8_t irqDelay = 0;
  // The pending interrupt, the /IRQ output: raised when the delay runs out, cleared by a write
  // to $C003 and by nothing else, a reset included (NESdev wiki, "INES Mapper 048", Registers:
  // "$C003: IRQ Acknowledge"; "MMC3", IRQ disable: "acknowledge any pending interrupts";
  // "Cartridge connector", the pin list: no reset line). False at power-on.
  bool irqFlag = false;
  // PPU A12 as the chip last presented it, and the CPU cycles presented while it has been low,
  // held at three: the filter clocks the counter on a rise after three (NESdev wiki, "MMC3", IRQ
  // Specifics: "a rising edge after the line has remained low for three falling edges of M2").
  bool ppuA12 = false;
  std::uint8_t a12LowCycles = 0;
  [[nodiscard]] bool operator==(const Tc0690&) const noexcept = default;
};

// The CPU's access on the pins, and one cycle of the output's delay. Before the access a trip
// on its way comes one cycle closer and raises the output when it arrives. Then the access.
// Answers true when the board decodes the address: a read of $8000-$FFFF drives the byte of the
// window's bank, the two selects' banks and the ROM's last two; a write to $8000-$FFFF lands in
// the register address bits 14-13 and 1-0 name, nothing else of the address counting: $8000 and
// $8001 the PRG selects, $8002 and $8003 the 2 KB CHR registers, $A000-$A003 the 1 KB ones,
// $C000 the latch, $C001 the clear, $C002 the enable, $C003 the acknowledge, $E000 the
// mirroring register; $E001-$E003 land nowhere. Every other address, $6000-$7FFF among them, is
// nobody's on this board and answers false with `data` untouched. Every cycle counts toward the
// A12 filter while A12 is low, whatever its address.
bool cpuCycle(Tc0690& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Runs the A12 filter on the address, clocking the counter on a
// rise after three CPU cycles low; drives the CIRAM lines on every presentation, enabled for
// $2000-$3FFF and A10 as the mirroring register says, and answers the pattern tables from the
// CHR ROM bank each window's register names, 2 KB below $1000 and 1 KB above: true for
// $0000-$1FFF, false above. A write to the ROM changes nothing; a presentation with neither
// strobe low, an address alone, moves the filter and the lines and nothing else.
bool ppuAccess(Tc0690& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the mirroring register holds, Vertical or Horizontal. The cartridge's own
// mirroring value is not consulted.
[[nodiscard]] Mirroring mirroring(const Tc0690& board, const Cartridge&) noexcept;

// The board's IRQ output: the pending interrupt, held until a write to $C003.
[[nodiscard]] bool irqAsserted(const Tc0690& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the TC0690 has none, so 0.
[[nodiscard]] std::int16_t audioLevel(const Tc0690&) noexcept;

}  // namespace neasant
