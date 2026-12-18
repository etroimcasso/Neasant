# The boards

A board is the logic on a cartridge between the connector's pins and its memories: the latch or
the chip that banks the PRG ROM and the CHR, the wiring that decides which of the console's two
nametable kilobytes an address reaches, the PRG RAM window, and on some boards an IRQ output.
`board.h` builds the board a [cartridge value](nes-cartridge.md) names, and the board answers the
console's accesses on [the pins](nes-cartridge.md#the-pins), each CPU cycle and each PPU access as
it happens. Every board is a plain struct holding its own registers, and `Board` is the variant
over them, so a board is part of the machine's state and is copied, compared and restored with it.

Fifteen mapper numbers are built, on thirteen structs: NROM (0), MMC1 (1), UxROM (2), CNROM (3),
MMC3 (4) with its TxSROM (118), TQROM (119) and four-screen wirings and the MMC6, AxROM (7), MMC2
(9), MMC4 (10), Color Dreams (11), CPROM (13), BNROM (34), GxROM (66) and NES-EVENT (105). Where
the published documents leave a board's behaviour open or disagree,
[the boards' behavior page](boards-behavior.md) sets the sources side by side and says what
settles each case.

The status table in the [README](../README.md) carries the boards as a row.

## Contents

- [The surface](#the-surface)
- [How the console reaches a board](#how-the-console-reaches-a-board)
- [Building a board](#building-a-board)
  - [The submapper and the overrides](#the-submapper-and-the-overrides)
  - [What an iNES header builds](#what-an-ines-header-builds)
  - [Bus conflicts](#bus-conflicts)
- [NROM](#nrom)
  - [Where an address lands](#where-an-address-lands)
  - [Mirroring](#mirroring)
- [MMC1](#mmc1)
  - [The serial port and the registers](#the-serial-port-and-the-registers)
  - [The wirings by size](#the-wirings-by-size)
- [UxROM](#uxrom)
  - [The register](#the-register)
  - [Where a UxROM address lands](#where-a-uxrom-address-lands)
- [CNROM](#cnrom)
- [MMC3](#mmc3)
  - [The registers](#the-registers)
  - [The scanline counter](#the-scanline-counter)
  - [TxSROM, TQROM, four screens and the MMC6](#txsrom-tqrom-four-screens-and-the-mmc6)
- [AxROM](#axrom)
- [MMC2 and MMC4](#mmc2-and-mmc4)
- [Color Dreams](#color-dreams)
- [CPROM](#cprom)
- [BNROM](#bnrom)
- [GxROM](#gxrom)
- [NES-EVENT](#nes-event)
- [What is refused](#what-is-refused)
- [Testing against the programs](#testing-against-the-programs)
- [Gotchas](#gotchas)
- [What remains open](#what-remains-open)
- [See also](#see-also)
- [Where to look](#where-to-look)
- [Sources](#sources)

## The surface

Everything lives in `neasant`. `boardFor` builds the board, and four functions present the pins
to whichever board the variant holds and ask it what it drives:

```cpp
using Board = std::variant<Nrom, Mmc1, Uxrom, Cnrom, Mmc3, Axrom, Mmc2, Mmc4, ColorDreams, Cprom,
                           Bnrom, Gxrom, NesEvent>;

// The board a cartridge's mapper number names, ready to answer. Throws
// std::invalid_argument for a mapper that is not built, for a cartridge whose sizes or
// layout the named board does not have, naming what it does have, and for a DIP switch
// setting on a board that has none. `ramSeed` fills the RAM a board carries of its own,
// the four-screen boards' nametable RAM, as the machine fills every RAM from it: repeated
// from its start, an empty seed filling with $00.
[[nodiscard]] Board boardFor(const Cartridge& cartridge,
                             std::span<const std::uint8_t> ramSeed = {});

// One CPU cycle on the pins, dispatched to the board held. True when the board decoded
// the address; false leaves the console's bus as it was.
bool boardCpuCycle(Board& board, const Cartridge& cartridge, CpuPins& pins,
                   std::span<std::uint8_t> prgRam);

// One presentation of the PPU's pins, dispatched likewise: an access with its strobe,
// or the address alone that opens a fetch. The board drives the CIRAM lines every time;
// true when the address is one the board answers itself.
bool boardPpuAccess(Board& board, const Cartridge& cartridge, PpuPins& pins,
                    std::span<std::uint8_t> chrRam);

// The mirroring the board drives on CIRAM A10, for a host that asks by name.
[[nodiscard]] Mirroring boardMirroring(const Board& board, const Cartridge& cartridge) noexcept;

// Whether the board drives the connector's /IRQ line (NESdev wiki, "Cartridge connector",
// the pin list), as the CPU samples it at a cycle's end; a board with no IRQ output
// answers false.
[[nodiscard]] bool boardIrqAsserted(const Board& board) noexcept;
```

Each board's header declares its struct and the same four functions over it, `cpuCycle`,
`ppuAccess`, `mirroring` and `irqAsserted`, which the dispatch calls. A board is added by
declaring them in its own header and naming the struct in the variant. The cartridge's PRG RAM
and CHR RAM are not the board's: they are handed in as spans on every call, sized from the
cartridge, so the machine keeps them in its state beside the board.

The examples on this page build their images and present the pins with three helpers. The first
is [the cartridge page's](nes-cartridge.md#the-surface); the second marks the bytes so a read
says which bank answered; the third holds a cartridge, its board and its two RAMs and presents
one access at a time:

```cpp
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <variant>
#include <vector>

// An image: the sixteen header bytes given, then 16 KB of PRG ROM and 8 KB of CHR ROM, every
// byte zero.
std::vector<std::uint8_t> imageWithHeader(std::initializer_list<std::uint8_t> header) {
  std::vector<std::uint8_t> image(header);
  image.resize(16 + 16384 + 8192);
  return image;
}

// An iNES image naming `mapper`, with `prgKb` kilobytes of PRG ROM and `chrKb` of CHR ROM (0
// for the 8 KB of CHR RAM an iNES header then declares) and `flags6` as byte 6's low nibble.
// Every byte is $FF but the first of each 8 KB of PRG ROM, which holds that 8 KB's number,
// and the first of each kilobyte of CHR ROM, which holds the kilobyte's number.
std::vector<std::uint8_t> boardImage(std::uint8_t mapper, std::size_t prgKb, std::size_t chrKb,
                                     std::uint8_t flags6 = 0) {
  std::vector<std::uint8_t> image{0x4E, 0x45, 0x53, 0x1A,
                                  static_cast<std::uint8_t>(prgKb / 16),
                                  static_cast<std::uint8_t>(chrKb / 8),
                                  static_cast<std::uint8_t>((mapper & 0x0F) << 4 | (flags6 & 0x0F)),
                                  static_cast<std::uint8_t>(mapper & 0xF0)};
  image.resize(16);
  image.resize(16 + (prgKb + chrKb) * 1024, 0xFF);
  for (std::size_t bank = 0; bank < prgKb / 8; ++bank) {
    image[16 + bank * 8192] = static_cast<std::uint8_t>(bank);
  }
  for (std::size_t kilobyte = 0; kilobyte < chrKb; ++kilobyte) {
    image[16 + prgKb * 1024 + kilobyte * 1024] = static_cast<std::uint8_t>(kilobyte);
  }
  return image;
}

// A cartridge, its board and its two RAMs, presented one CPU cycle or one PPU access at a
// time as the machine presents them.
struct Bench {
  neasant::Cartridge cartridge;
  neasant::Board board;
  std::vector<std::uint8_t> prgRam;
  std::vector<std::uint8_t> chrRam;

  explicit Bench(std::span<const std::uint8_t> image,
                 const neasant::CartridgeOverrides& overrides = {})
      : cartridge(neasant::makeCartridge(image, overrides)),
        board(neasant::boardFor(cartridge)),
        prgRam(cartridge.prgRamBytes),
        chrRam(cartridge.chrRamBytes) {}

  // A CPU read: the byte the board drives, or $5A, the open bus, where it decodes nothing.
  std::uint8_t read(std::uint16_t address) {
    neasant::CpuPins pins{.address = address, .data = 0x5A};
    neasant::boardCpuCycle(board, cartridge, pins, prgRam);
    return pins.data;
  }

  // A CPU write, then a read of $0000, as the CPU follows a write with a read.
  void write(std::uint16_t address, std::uint8_t value) {
    neasant::CpuPins pins{.address = address, .data = value, .write = true};
    neasant::boardCpuCycle(board, cartridge, pins, prgRam);
    read(0x0000);
  }

  // A PPU read as a fetch makes it: the address alone, then the read.
  std::uint8_t ppuRead(std::uint16_t address) {
    neasant::PpuPins opening{.address = address};
    neasant::boardPpuAccess(board, cartridge, opening, chrRam);
    neasant::PpuPins pins{.address = address, .read = true};
    neasant::boardPpuAccess(board, cartridge, pins, chrRam);
    return pins.data;
  }

  // A PPU write: the address alone, then the write.
  void ppuWrite(std::uint16_t address, std::uint8_t value) {
    neasant::PpuPins opening{.address = address};
    neasant::boardPpuAccess(board, cartridge, opening, chrRam);
    neasant::PpuPins pins{.address = address, .data = value, .write = true};
    neasant::boardPpuAccess(board, cartridge, pins, chrRam);
  }

  // CIRAM A10 as the board drives it for an address: which kilobyte of the console's
  // nametable RAM the address reaches.
  bool ciramA10(std::uint16_t address) {
    neasant::PpuPins pins{.address = address};
    neasant::boardPpuAccess(board, cartridge, pins, chrRam);
    return pins.ciramA10;
  }
};
```

Every later example on this page uses these helpers and needs no further `#include`.

## How the console reaches a board

The board sees the connector and nothing else (NESdev wiki, "Cartridge connector", Signal
descriptions):

- **Every CPU cycle.** The machine presents each cycle's address, data and R/W, whatever the
  console decodes the address to. At `$4020-$FFFF` the board's answer is the bus's: a read it
  decodes drives the data lines, and one it leaves alone answers the open bus. Below `$4020` the
  console's own RAM or device has answered, and the board's return is not read back; a board
  still sees the cycle, which the MMC1's write rule and the MMC3's A12 filter count and
  NES-EVENT's timer counts.
- **Every PPU presentation.** A fetch is two presentations, its address alone and then its read; a
  `$2007` access is its address alone three dots after the CPU's cycle and its strobe two dots
  later; and the lines take `v` on the dots the chip makes no access on, presented when they
  change ([the PPU page](ppu.md#the-pins)). The board drives `CIRAM /CE` and `CIRAM A10` on every
  presentation, so a board that follows PPU A12 sees each rise and fall.
- **The IRQ line.** At the end of every cycle the CPU's IRQ line is the APU's output or the
  board's, `boardIrqAsserted`; a board holds its output until the program acknowledges it.
- **The board's own RAM.** The four-screen boards' 4 KB of nametable RAM is the board's, filled
  from the config's `ramSeed` at power-on like every RAM. The PRG RAM and CHR RAM are the
  machine's, in `state().prgRam` and `state().chrRam`, and the PRG RAM is the save when the
  cartridge has a battery ([the machine page](nes-machine.md#the-save-observer)).
- **No reset line.** The connector carries none, so `reset()` leaves every board as it stands.

## Building a board

`boardFor` reads the cartridge's mapper number, after any override, and builds the board it
names, or throws `std::invalid_argument` naming what is built instead
([What is refused](#what-is-refused)). Each board then checks the cartridge's sizes, its
arrangement and its submapper against the boards made, the first refusal that applies thrown.
Two refusals come before any board's: a mirroring of `Other`, which is a board's own arrangement
and never a config's, and DIP switches on a board without them.

| Mapper | Board | Struct |
|---|---|---|
| 0 | NROM | `Nrom` |
| 1 | MMC1 (SxROM) | `Mmc1` |
| 2 | UxROM | `Uxrom` |
| 3 | CNROM | `Cnrom` |
| 4 | MMC3 (TxROM), the MMC6 under submapper 1 | `Mmc3` |
| 7 | AxROM | `Axrom` |
| 9 | MMC2 (PNROM, PEEOROM) | `Mmc2` |
| 10 | MMC4 (FJROM, FKROM) | `Mmc4` |
| 11 | Color Dreams | `ColorDreams` |
| 13 | CPROM | `Cprom` |
| 34 | BNROM | `Bnrom` |
| 66 | GxROM | `Gxrom` |
| 105 | NES-EVENT | `NesEvent` |
| 118 | TxSROM, the MMC3 with its nametables from the CHR registers | `Mmc3` |
| 119 | TQROM, the MMC3 with CHR RAM beside the ROM | `Mmc3` |

(NESdev wiki, each board's page; "NES 2.0 submappers".)

### The submapper and the overrides

A NES 2.0 header names a submapper, which says which wiring or revision of a mapper number the
cartridge is; an iNES header names none, and its cartridges are submapper 0. The config's
`submapper` names one over the header, as `mapper`, `mirroring`, `prgRamBytes`, `chrRamBytes`
and `battery` name theirs ([the cartridge page's overrides](nes-cartridge.md#the-overrides)), so
a cartridge whose iNES header cannot say which board it is is built as that board: StarTropics
as the MMC6 under `submapper = 1`, a SOROM cartridge with `prgRamBytes = 16384`. `dipSwitches`
sets a board's DIP switches, which no header names; NES-EVENT is the one board with them.

The submappers each board reads:

| Mapper | Submappers built | Refused by name |
|---|---|---|
| 1 | 0, and 1, 2 and 4, which the "NES 2.0 submappers" page has emulated together as 0; 5, the SEROM, SHROM and SH1ROM boards with 32 KB unbanked | 3 (the MMC1A, mapper 155), 6 (2ME), 7 (KS-7058) |
| 2, 3, 7, 11 | 0; 1, no bus conflicts; 2, the AND ([Bus conflicts](#bus-conflicts)) | 4 to 7 on mapper 3 (mapper 185's chip-select wiring) |
| 4 | 0, the Sharp MMC3B and MMC3C counter; 1, the MMC6; 2, the boards with the mirroring fixed by solder pads (TEROM, TFROM); 4, the MMC3A and NEC counter | 3 (Acclaim's MC-ACC), 5 (the T9552) |
| 34 | 0 and 2, BNROM | 1 (NINA-001) |
| 0, 9, 10, 13, 66, 105, 118, 119 | 0 | — |

Any other submapper is refused as not one of the mapper's (NESdev wiki, "NES 2.0 submappers",
001, 002, 003, 004, 007, 011 and 034).

### What an iNES header builds

An iNES header declares 8 KB of PRG RAM whenever its byte 8 is 0, every image in the NES library
among them, and CHR RAM only as 8 KB with no CHR ROM ([the cartridge page's iNES
section](nes-cartridge.md#ines)). The boards take those sizes as follows:

| Board | PRG RAM under an iNES header | CHR |
|---|---|---|
| NROM, UxROM | the 8 KB, decoded at `$6000-$7FFF` | as declared |
| MMC1 | the 8 KB, decoded under the PRG bank register's bit 4: the SNROM board when the PRG ROM is at most 256 KB and the CHR 8 KB | as declared |
| CNROM | the 8 KB, carried in the cartridge and decoded by nothing; 2 KB, Namco's board, decoded when a NES 2.0 header or an override names it | as declared |
| MMC3 | the 8 KB, decoded under the protect register; under submapper 1 the MMC6's kilobyte is the 8 KB's first | as declared |
| AxROM, MMC2, Color Dreams, CPROM, BNROM, GxROM, TQROM | the 8 KB, carried and decoded by nothing | CPROM: 16 KB of CHR RAM; TQROM: 8 KB of CHR RAM beside the ROM |
| MMC4, NES-EVENT, TxSROM | the 8 KB, decoded | as declared |

A RAM carried and decoded by nothing is in `state().prgRam` and reported as the save when the
battery flag is set, and the window answers the open bus. `prgRamBytes = 0` in the overrides
removes it. CPROM's 16 KB and TQROM's 8 KB are what their boards carry and an iNES header cannot
declare; `makeCartridge` fills them in for those two mappers unless the overrides name a size
(NESdev wiki, "CPROM", Overview; "INES Mapper 119", Hardware).

### Bus conflicts

On a board whose ROM is enabled by `/ROMSEL` alone, a write to `$8000-$FFFF` finds the ROM
driving its own byte onto the data lines beside the CPU's, and both drive a 0 harder than a 1, so
the latch takes the AND of the CPU's byte and the ROM's byte at the written address; the ROM's
byte is the one a read of that address gives with the latch as it stands before the write
(NESdev wiki, "Bus conflict", Emulating bus conflicts; "74161", Latch Implementation). The
submapper says which board a cartridge is: 1 a board without the conflict, 2 a board with it,
and 0 unspecified, which each board resolves as its own page states the boards made:

| Board | Submapper 0 | 1 | 2 |
|---|---|---|---|
| UxROM | the AND, the boards the page draws | none | the AND |
| CNROM | the AND: "always subject to AND-type bus conflicts" | none | the AND |
| AxROM | none: the four boards disagree, and every retail cartridge runs without the AND | none | the AND |
| Color Dreams | the AND: every cartridge released is on that board | none | the AND |
| CPROM, BNROM, GxROM | the AND, always | — | the AND on BNROM |

(NESdev wiki, "UxROM", "CNROM", "AxROM", "Color Dreams", "CPROM", "INES Mapper 034" and
"GxROM", each page's Registers and Hardware; "NES 2.0 submappers", 002, 003, 007 and 011.) The
MMC chips and NES-EVENT take the CPU's byte whole. A program written for a board with the
conflict stores each value over a ROM byte that holds the same value, so the AND passes it
unchanged.

## NROM

NROM is mapper 0, the board with no mapping logic: 16 KB of PRG ROM repeated across
`$8000-$FFFF`, or 32 KB, or 8 KB four times; 8 KB of CHR, ROM or RAM, over the pattern tables;
the mirroring fixed by a solder pad; and a Family BASIC board's PRG RAM at `$6000-$7FFF`, repeated
to fill the window. A write to the ROM changes nothing (NESdev wiki, "NROM", Banks, Solder pad
config, Registers and Variants; "Mirroring", Memory Mirroring). `Nrom` holds no state.

```cpp
struct Nrom {
  [[nodiscard]] bool operator==(const Nrom&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$FFFF drives the PRG ROM byte, a read of $6000-$7FFF drives the PRG RAM byte
// when the board has RAM, a write to that RAM lands, and a write to the ROM changes
// nothing. Every other address is nobody's on this board and answers false with `data`
// untouched.
bool cpuCycle(Nrom&, const Cartridge& cartridge, CpuPins& pins, std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical —
// and answers the pattern tables, $0000-$1FFF, from the CHR ROM or RAM: true for those
// addresses, false above them. A presentation with neither strobe low, an address alone,
// moves the CIRAM lines and reads and writes nothing.
bool ppuAccess(Nrom&, const Cartridge& cartridge, PpuPins& pins, std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Nrom&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: NROM has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Nrom&) noexcept;
```

### Where an address lands

Each address the board is presented with lands here:

| Address | On NROM |
|---|---|
| CPU `$4020-$5FFF` | nothing: the data lines keep their byte |
| CPU `$6000-$7FFF` | PRG RAM, repeated to fill the window, when the cartridge has any; nothing otherwise |
| CPU `$8000-$BFFF` | the first 16 KB of PRG ROM |
| CPU `$C000-$FFFF` | the last 16 KB, or the first again on a 16 KB cartridge; an 8 KB image repeats four times |
| PPU `$0000-$1FFF` | CHR ROM, or CHR RAM when the header declares no CHR ROM |
| PPU `$2000-$3FFF` | the console's nametable RAM: `CIRAM /CE` enabled, `CIRAM A10` from PPU A11 under horizontal mirroring and PPU A10 under vertical |

(NESdev wiki, "NROM", Banks; "2A03", 2A03 register map; "Cartridge connector", Signal
descriptions.) A 16 KB cartridge read
at both halves of the ROM range:

```cpp
std::vector<std::uint8_t> image =
    imageWithHeader({0x4E, 0x45, 0x53, 0x1A, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
image[16] = 0x11;
const neasant::Cartridge cartridge = neasant::makeCartridge(image);
neasant::Board board = neasant::boardFor(cartridge);
std::vector<std::uint8_t> prgRam(cartridge.prgRamBytes);
neasant::CpuPins low{.address = 0x8000};
neasant::CpuPins high{.address = 0xC000};
neasant::boardCpuCycle(board, cartridge, low, prgRam);
neasant::boardCpuCycle(board, cartridge, high, prgRam);
// low.data == 0x11 and high.data == 0x11: 16 KB of PRG ROM repeats across $8000-$FFFF
// neasant::boardMirroring(board, cartridge) == neasant::Mirroring::Horizontal
```

### Mirroring

The board wires `CIRAM A10` to PPU A11 for horizontal mirroring, so `$2000` and `$2400` reach the
first kilobyte and `$2800` and `$2C00` the second, the two nametables one above the other; or to
PPU A10 for vertical mirroring, so `$2000` and `$2800` reach the first and `$2400` and `$2C00` the
second, side by side. `$3000-$3EFF` repeats `$2000-$2EFF` through the same lines (NESdev wiki,
"Mirroring", Nametable Mirroring; "Cartridge connector", CIRAM A10).

| PPU address | Horizontal mirroring | Vertical mirroring |
|---|---|---|
| `$2000-$23FF` | the first kilobyte | the first kilobyte |
| `$2400-$27FF` | the first | the second |
| `$2800-$2BFF` | the second | the first |
| `$2C00-$2FFF` | the second | the second |

(NESdev wiki, "Mirroring", Nametable Mirroring.) A cartridge with vertical mirroring:

```cpp
// flags 6 bit 0 set: vertical mirroring
std::vector<std::uint8_t> image =
    imageWithHeader({0x4E, 0x45, 0x53, 0x1A, 1, 1, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0});
const neasant::Cartridge cartridge = neasant::makeCartridge(image);
neasant::Board board = neasant::boardFor(cartridge);
std::vector<std::uint8_t> chrRam;
neasant::PpuPins left{.address = 0x2000, .read = true};
neasant::PpuPins right{.address = 0x2400, .read = true};
neasant::boardPpuAccess(board, cartridge, left, chrRam);
neasant::boardPpuAccess(board, cartridge, right, chrRam);
// left.ciramA10 == false and right.ciramA10 == true: under vertical mirroring CIRAM A10 is
// PPU A10, so $2000 and $2400 reach the two kilobytes
```

The single-screen values take one kilobyte for every nametable, `SingleScreenLower` the first
and `SingleScreenUpper` the second; a board whose register selects one answers it from
`boardMirroring` (MMC1, AxROM, NES-EVENT), and no solder pad gives one, so a board wired by pads
refuses a config naming it.

## MMC1

MMC1 is mapper 1, the chip on Nintendo's SxROM boards. It is written through a serial port, and
its four registers bank the PRG ROM in 16 KB units and the CHR in 4 KB units, select the
nametable arrangement among four, and enable the PRG RAM; on the boards with more PRG ROM or PRG
RAM than the chip has lines for, the CHR registers' upper bits drive the extra lines. `Mmc1`
holds the port, the four registers, whether the previous cycle was a write, and PPU A12 as last
presented (NESdev wiki, "MMC1"; "NES 2.0 submappers", 001).

```cpp
struct Mmc1 {
  // The serial port: the bits received since the port was last cleared, the first in
  // bit 0, and how many, 0 to 4; the fifth write lands all five in a register and
  // clears both (NESdev wiki, "MMC1", Interface and Load register).
  std::uint8_t shift = 0;
  std::uint8_t shiftCount = 0;
  // The control register: bits 1-0 the nametable arrangement (0 one screen, the lower
  // kilobyte; 1 one screen, the upper; 2 vertical, CIRAM A10 from PPU A10; 3 horizontal,
  // from PPU A11), bits 3-2 the PRG bank mode (0 and 1 switch 32 KB at $8000; 2 fixes
  // the first bank at $8000 and switches $C000; 3 fixes the last bank at $C000 and
  // switches $8000), bit 4 the CHR bank mode (0 one 8 KB bank, 1 two 4 KB banks). $0C at
  // power-on, the last bank fixed at $C000 as the page finds every revision powers on
  // (NESdev wiki, "MMC1", Control and its power-on note); a write with bit 7 set ORs
  // $0C into it.
  std::uint8_t control = 0x0C;
  // The two CHR bank registers, five bits each: the 4 KB bank at $0000 and at $1000, or
  // in 8 KB mode the first's even bank over both. The bits above the lines the CHR has
  // are the board's other lines: the PRG RAM's address on SOROM, SXROM and SZROM, PRG
  // ROM A18 on SUROM and SXROM, and on SNROM a second PRG RAM enable, bit 4 set
  // disabling it (NESdev wiki, "MMC1", CHR bank 0, CHR bank 1, SxROM connection
  // variants and Summary). 0 at power-on.
  std::uint8_t chrBank0 = 0;
  std::uint8_t chrBank1 = 0;
  // The PRG bank register: bits 3-0 the 16 KB bank, bit 4 the PRG RAM disable of the
  // MMC1B, set disabling it (NESdev wiki, "MMC1", PRG bank and ASIC Revisions). 0 at
  // power-on.
  std::uint8_t prgBank = 0;
  // Whether the previous CPU cycle was a write, to any address: a write to the port
  // on the cycle after a write is ignored, its bit 7 reset excepted (NESdev wiki,
  // "MMC1", Consecutive-cycle writes).
  bool wroteLastCycle = false;
  // PPU A12 as the chip last drove it, which selects the CHR bank register whose upper
  // bits reach the PRG RAM and PRG ROM lines in 4 KB CHR mode (NESdev wiki, "MMC1",
  // Summary: the two registers' bits "must be set to the same values, or the PRG-ROM
  // and/or RAM will be bankswitched/enabled as the PPU renders").
  bool ppuA12 = false;
  [[nodiscard]] bool operator==(const Mmc1&) const noexcept = default;
};
```

### The serial port and the registers

A write to `$8000-$FFFF` with bit 7 set clears the port and ORs `$0C` into the control register,
fixing the last bank at `$C000` and leaving the CHR mode and the arrangement as they are. A write
with bit 7 clear shifts its bit 0 in, the low bit first; the fifth lands the five bits in the
register bits 14 and 13 of its address select, and clears the port. A write on the cycle after a
write, to any address, is ignored, its bit 7 reset excepted: of a read-modify-write's two writes
to the port the first lands and the second does not (NESdev wiki, "MMC1", Interface, Load
register, Reset and Consecutive-cycle writes).

| Address | Register |
|---|---|
| `$8000-$9FFF` | control: the arrangement, the PRG mode, the CHR mode |
| `$A000-$BFFF` | CHR bank 0: the 4 KB bank at `$0000`, or the 8 KB pair's even bank |
| `$C000-$DFFF` | CHR bank 1: the 4 KB bank at `$1000`; unused in 8 KB mode |
| `$E000-$FFFF` | PRG bank: the 16 KB bank, bit 4 the PRG RAM disable |

The PRG ROM is a whole number of 16 KB banks, 1 to 32. A bank the register names past the ROM's
end reaches the bank its number gives modulo the count, and the fixed last bank is the ROM's
last, or on 512 KB the last of the 256 KB the outer bit selects; a count that is not a power of
two, which no board carries, banks the same way (NESdev
wiki, "MMC1", Control and PRG bank; "Mirroring", Memory Mirroring). The CHR keeps the bits it has
lines for. Under submapper 5 the 32 KB of PRG ROM are unbanked, CPU A14 wired to the ROM ("NES
2.0 submappers", 001).

### The wirings by size

The board is read from the cartridge's sizes, as the page's Summary assigns the CHR registers'
upper bits. The register whose upper bits drive those lines is CHR bank 0 in 8 KB CHR mode, and
in 4 KB mode the one PPU A12 selects, so the lines follow the PPU's fetches while it renders
(NESdev wiki, "MMC1", SxROM connection variants, SNROM, SOROM, SUROM and SXROM, SZROM and
Summary).

| Cartridge | Board | The upper bits |
|---|---|---|
| 8 KB of CHR, 8 KB of PRG RAM, PRG ROM up to 256 KB | SNROM | bit 4 a second PRG RAM enable, set disabling it |
| 512 KB of PRG ROM, 8 KB of CHR | SUROM | bit 4 PRG ROM A18, under the fixed bank as under the switched one |
| 16 KB of PRG RAM, 8 KB of CHR | SOROM | bit 3 PRG RAM A13 |
| 16 KB of PRG RAM, 16 to 64 KB of CHR | SZROM | bit 4 PRG RAM A13 |
| 32 KB of PRG RAM, 8 KB of CHR | SXROM | bits 3-2 PRG RAM A14-A13, and bit 4 PRG ROM A18 on 512 KB |

The PRG RAM answers at `$6000-$7FFF` while the PRG bank register's bit 4 is clear and, on SNROM,
while the register in effect has bit 4 clear; a disabled window answers the open bus. A 128 KB
cartridge with 8 KB of CHR RAM, the SNROM shape an iNES header builds:

```cpp
Bench bench(boardImage(1, 128, 0));
// A load of one register: five writes, bit 0 first, each followed by a read.
const auto load = [&bench](std::uint16_t address, std::uint8_t value) {
  for (int bit = 0; bit < 5; ++bit) bench.write(address, static_cast<std::uint8_t>(value >> bit));
};
// bench.read(0x8000) == 0x00 and bench.read(0xC000) == 0x0E: bank 0, and the last bank fixed
load(0xE000, 3);
// bench.read(0x8000) == 0x06: the PRG bank register selects bank 3, the ROM's 8 KB 6 and 7
load(0x8000, 0x0E);
// neasant::boardMirroring(bench.board, bench.cartridge) == neasant::Mirroring::Vertical
bench.write(0x6000, 0x33);
// bench.read(0x6000) == 0x33 and bench.prgRam[0] == 0x33
load(0xA000, 0x10);
// bench.read(0x6000) == 0x5A: CHR bank 0's bit 4 disables SNROM's RAM, and the bus floats
```

## UxROM

UxROM is mapper 2, the board with one register: 16 KB banks of PRG ROM, a power of two of
them from one to 256, the last fixed at `$C000-$FFFF` and the one the register selects at
`$8000-$BFFF`; 8 KB of CHR, ROM or RAM, over the pattern tables; the mirroring fixed by a
solder pad; and, on the boards that add it, PRG RAM at `$6000-$7FFF`, repeated to fill the
window. A write anywhere in `$8000-$FFFF` loads the register (NESdev wiki, "UxROM": Banks,
Solder pad config, Registers, Hardware and Variants). `Uxrom` holds the register and nothing
else.

```cpp
struct Uxrom {
  // The bank select register: the 16 KB bank at $8000-$BFFF, holding the bits the
  // cartridge's PRG ROM has banks for (NESdev wiki, "UxROM", Registers: UNROM's register
  // holds bits 2-0 and UOROM's bits 3-0). 0 at power-on; a reset leaves it, no reset line
  // reaching the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  [[nodiscard]] bool operator==(const Uxrom&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read
// of $8000-$BFFF drives the byte of the selected bank, a read of $C000-$FFFF the byte of
// the last bank, a write to $8000-$FFFF loads the register with the data lines ANDed
// with the ROM's byte at that address unless the cartridge's submapper is 1, a read of
// $6000-$7FFF drives the PRG RAM byte when the cartridge has RAM, and a write to that
// RAM lands. Every other address is nobody's on this board and answers false with `data`
// untouched.
bool cpuCycle(Uxrom& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation — enabled
// for $2000-$3FFF, A10 from PPU A11 under horizontal mirroring and PPU A10 under vertical —
// and answers the pattern tables, $0000-$1FFF, from the CHR RAM or ROM: true for those
// addresses, false above them. A presentation with neither strobe low, an address alone,
// moves the CIRAM lines and reads and writes nothing.
bool ppuAccess(Uxrom&, const Cartridge& cartridge, PpuPins& pins, std::span<std::uint8_t> chrRam);

// The mirroring the board is wired for.
[[nodiscard]] Mirroring mirroring(const Uxrom&, const Cartridge& cartridge) noexcept;

// The board's IRQ output: UxROM has none, so never asserted.
[[nodiscard]] bool irqAsserted(const Uxrom&) noexcept;
```

### The register

The register holds the bits the cartridge's PRG ROM has banks for: the value written is
ANDed with the bank count less one, so a 128 KB cartridge keeps three bits as UNROM does, a
256 KB cartridge four as UOROM does, and a 4 MB cartridge all eight. It is 0 at power-on,
and a reset leaves it as it stands: no reset line reaches the board (NESdev wiki, "UxROM",
Registers; "Cartridge connector", the pin list). The reset vector is read from the fixed
bank, so a program never depends on the register before it has written it.

On the boards the "UxROM" page draws, the ROM is enabled by `/ROMSEL` alone, so during a
write it drives its own byte onto the data lines beside the CPU's and the register takes
the AND of the two; the ROM's byte is the one a read of that address gives with the
register as it stands before the write. A NES 2.0 header's submapper names the board:
1 takes the CPU's byte alone, 2 the AND, and 0, which every iNES header carries, is built
with the AND, the boards the page draws (NESdev wiki, "UxROM", Registers and Hardware;
"NES 2.0 submappers", 002). Programs written for the board store each bank number over a
ROM byte that holds the same number, so the AND passes it unchanged. A 64 KB cartridge
with the register selecting, the last bank fixed and a bit no bank answers dropped:

```cpp
// flags 6 $21: mapper 2's low nibble and vertical mirroring; byte 4: four 16 KB banks
std::vector<std::uint8_t> image =
    imageWithHeader({0x4E, 0x45, 0x53, 0x1A, 4, 1, 0x21, 0, 0, 0, 0, 0, 0, 0, 0, 0});
image.resize(16 + 65536 + 8192);
for (std::size_t bank = 0; bank < 4; ++bank) {
  image[16 + bank * 16384] = static_cast<std::uint8_t>(0xB0 + bank);  // each bank's first byte
  image[16 + bank * 16384 + 1] = 0xFF;  // offset 1, which a write through it passes whole
}
const neasant::Cartridge cartridge = neasant::makeCartridge(image);
neasant::Board board = neasant::boardFor(cartridge);
std::vector<std::uint8_t> prgRam(cartridge.prgRamBytes);
neasant::CpuPins low{.address = 0x8000};
neasant::CpuPins high{.address = 0xC000};
neasant::boardCpuCycle(board, cartridge, low, prgRam);
neasant::boardCpuCycle(board, cartridge, high, prgRam);
// low.data == 0xB0 and high.data == 0xB3: bank 0 at power-on, the last bank fixed
neasant::CpuPins select{.address = 0x8001, .data = 0x01, .write = true};
neasant::boardCpuCycle(board, cartridge, select, prgRam);
neasant::boardCpuCycle(board, cartridge, low, prgRam);
// low.data == 0xB1 and std::get<neasant::Uxrom>(board).bank == 1
neasant::CpuPins wide{.address = 0xC001, .data = 0x05, .write = true};  // bit 2 has no bank
neasant::boardCpuCycle(board, cartridge, wide, prgRam);
// std::get<neasant::Uxrom>(board).bank == 1: the two bits four banks have are kept
```

The same image with `$05` at bank 0's offset 1, written through under each submapper:

```cpp
image[16 + 1] = 0x05;
const neasant::Cartridge conflicting = neasant::makeCartridge(image);  // iNES: submapper 0
neasant::Board withConflict = neasant::boardFor(conflicting);
neasant::CpuPins three{.address = 0x8001, .data = 0x03, .write = true};
neasant::boardCpuCycle(withConflict, conflicting, three, prgRam);
// std::get<neasant::Uxrom>(withConflict).bank == 1: $03 AND $05, the byte the ROM drives

// A NES 2.0 header naming submapper 1: byte 7 $08, byte 8 $10, byte 11 7 for 8 KB of CHR RAM
std::vector<std::uint8_t> nes2 = image;
nes2[5] = 0;
nes2[7] = 0x08;
nes2[8] = 0x10;
nes2[11] = 0x07;
nes2.resize(16 + 65536);
const neasant::Cartridge free = neasant::makeCartridge(nes2);
neasant::Board noConflict = neasant::boardFor(free);
neasant::boardCpuCycle(noConflict, free, three, prgRam);
// std::get<neasant::Uxrom>(noConflict).bank == 3: the CPU's byte alone
```

### Where a UxROM address lands

| Address | On UxROM |
|---|---|
| CPU `$4020-$5FFF` | nothing: the data lines keep their byte |
| CPU `$6000-$7FFF` | PRG RAM, repeated to fill the window, when the cartridge has any; nothing otherwise |
| CPU `$8000-$BFFF` | the 16 KB bank the register selects; a write loads the register |
| CPU `$C000-$FFFF` | the last 16 KB bank; a write loads the register |
| PPU `$0000-$1FFF` | CHR ROM, or CHR RAM when the header declares no CHR ROM |
| PPU `$2000-$3FFF` | the console's nametable RAM: `CIRAM /CE` enabled, `CIRAM A10` from PPU A11 under horizontal mirroring and PPU A10 under vertical |

(NESdev wiki, "UxROM", Banks and Registers; "2A03", 2A03 register map; "Cartridge
connector", Signal descriptions.) A 16 KB cartridge is one bank, switchable and fixed alike,
and reads the same at both halves of the ROM range. The 240p Test Suite runs on this board
([the PPU page](ppu.md#testing-against-the-programs)).

## CNROM

CNROM is mapper 3, the board with one latch over its CHR ROM: 16 KB of PRG ROM repeated across
`$8000-$FFFF`, or 32 KB; 8 KB banks of CHR ROM, one to sixteen, one at a time over the pattern
tables as the latch selects; the mirroring fixed by a solder pad; and on Namco's board 2 KB of
PRG RAM at `$6000-$7FFF`, repeated through the window. A write anywhere in `$8000-$FFFF` loads the
latch, ANDed with the ROM's byte under submappers 0 and 2 (NESdev wiki, "CNROM": the infobox,
Banks, Registers, Hardware, Solder Pad Configuration; "NES 2.0 submappers", 003).

```cpp
struct Cnrom {
  // The bank select latch: the 8 KB bank of CHR ROM over the pattern tables, holding
  // the bits the cartridge's CHR has banks for: bits 1-0 on the board with up to 32 KB
  // and bits 3-0 on the oversize board (NESdev wiki, "CNROM", Registers). The two bits
  // that drive the security diodes on the 32 KB board are not kept: "Emulators need
  // not emulate the functionality of security diodes" (Hardware, Security diodes). 0 at
  // power-on; a reset leaves it, no reset line reaching the board (NESdev wiki,
  // "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  [[nodiscard]] bool operator==(const Cnrom&) const noexcept = default;
};
```

A cartridge with one 8 KB bank of CHR is the same latch and ROM with no latch bit reaching the
ROM. The PRG RAM window answers only on a cartridge declaring Namco's 2 KB; the 8 KB an iNES
header infers is carried and decoded by nothing. Mapper 185, CNROM with the CHR ROM's chip
selects as copy protection, and submappers 4 to 7 of mapper 3, which name its wiring, are
refused. 32 KB of PRG ROM and four banks of CHR, a bank selected and then a write the conflict
reduces:

```cpp
Bench bench(boardImage(3, 32, 32));
// bench.ppuRead(0x0000) == 0x00: bank 0 at power-on
bench.write(0x8001, 0x02);  // the ROM holds $FF at $8001
// bench.ppuRead(0x0000) == 0x10: bank 2, the CHR's kilobyte 16
bench.write(0x8000, 0x03);  // the ROM holds $00 at $8000
// bench.ppuRead(0x0000) == 0x00: $03 AND $00 selects bank 0
// bench.read(0x6000) == 0x5A: the 8 KB an iNES header infers is decoded by nothing
```

## MMC3

MMC3 is mapper 4, the chip on Nintendo's TxROM boards: eight bank registers behind two ports, the
PRG ROM in 8 KB units and the CHR in 1 KB units, a nametable register, 8 KB of PRG RAM with a
protect register, and a scanline counter clocked by PPU A12 that drives the connector's IRQ line.
Four other wirings share the struct: the four-screen boards, TxSROM (mapper 118), TQROM (mapper
119) and the MMC6 (submapper 1) (NESdev wiki, "MMC3"; "TxROM"; "MMC6"; "INES Mapper 118";
"INES Mapper 119"; "NES 2.0 submappers", 004).

```cpp
struct Mmc3 {
  // The bank select register: bits 2-0 name the bank register the next write to $8001
  // loads; bit 6 swaps the PRG windows, $8000 switchable and $C000 the second-last bank
  // while clear and the other way while set; bit 7 swaps the CHR halves, the two 2 KB banks
  // at $0000 and the four 1 KB banks at $1000 while clear and the other way while set; bits
  // 4-3 do nothing; bit 5 enables the MMC6's RAM under submapper 1 and does nothing on the
  // MMC3 (NESdev wiki, "MMC3", Bank select; "MMC6", Bank select). 0 at power-on.
  std::uint8_t bankSelect = 0;
  // The eight bank registers R0-R7 as the bank data port loaded them: R0 and R1 the 2 KB
  // CHR banks, their bit 0 ignored and kept clear; R2-R5 the 1 KB CHR banks; R6 and R7 the
  // 8 KB PRG banks, keeping bits 5-0, the chip's six PRG ROM address lines; on TxSROM bit 7
  // of a CHR register also drives CIRAM A10 for the nametable in its slot, and on TQROM bit
  // 6 selects the CHR RAM (NESdev wiki, "MMC3", Bank data; "INES Mapper 118" and "INES Mapper
  // 119", Bank data). 0 at power-on.
  std::array<std::uint8_t, 8> banks{};
  // The nametable arrangement register's bit 0: clear, CIRAM A10 follows PPU A10, the
  // page's horizontal arrangement and the Vertical value; set, PPU A11, the Horizontal
  // value (NESdev wiki, "MMC3", Nametable arrangement). 0 at power-on. Bypassed on TxSROM
  // and on a four-screen board.
  std::uint8_t nametable = 0;
  // The PRG RAM protect register: on the MMC3 its bits 7 and 6, bit 7 enabling the RAM at
  // $6000-$7FFF, which is nobody's while it is clear, and bit 6 denying writes; on the MMC6
  // its bits 7-4, read and write enables for the half at $7200-$73FF (bits 7 and 6) and the
  // half at $7000-$71FF (bits 5 and 4), held at zero while bit 5 of the bank select is clear
  // (NESdev wiki, "MMC3", PRG RAM protect; "MMC6", PRG RAM protect and Hardware). 0 at
  // power-on, the window disabled.
  std::uint8_t prgRamProtect = 0;
  // The IRQ latch: the value the counter reloads with (NESdev wiki, "MMC3", IRQ latch).
  std::uint8_t irqLatch = 0;
  // The scanline counter, clocked by filtered A12 (NESdev wiki, "MMC3", IRQ Specifics).
  std::uint8_t irqCounter = 0;
  // The reload flag a write to $C001 sets: the next clock reloads the counter and clears
  // it (NESdev wiki, "MMC3", IRQ reload and IRQ Specifics).
  bool irqReload = false;
  // Whether the flag cannot be set: a clock that found it set leaves it so until the next
  // clock, and a write to $C001 in between sets only the counter's bit 7 (NESdev wiki,
  // "MMC3", IRQ Specifics: the flag "cannot be set again until the next clock"; blargg's
  // mmc3_test readme, MMC3 Operation).
  bool irqReloadBlocked = false;
  // Whether a write to $E001 has enabled the output since the last write to $E000 (NESdev
  // wiki, "MMC3", IRQ disable and IRQ enable).
  bool irqEnabled = false;
  // The pending interrupt, the /IRQ output: set by a clock as the submapper's revision has
  // it, cleared by a write to $E000 and by nothing else, a reset included (NESdev wiki,
  // "MMC3", IRQ disable: "acknowledge any pending interrupts"; "Cartridge connector", the
  // pin list: no reset line).
  bool irqFlag = false;
  // PPU A12 as the chip last presented it, and the CPU cycles presented while it has been
  // low, held at three: the filter clocks the counter on a rise after three (NESdev wiki,
  // "MMC3", IRQ Specifics: "a rising edge after the line has remained low for three falling
  // edges of M2").
  bool ppuA12 = false;
  std::uint8_t a12LowCycles = 0;
  // The four-screen boards' nametable RAM: on a cartridge naming four screens (bit 3 of the
  // header's byte 6, or FourScreen in the config) every presentation of $2000-$3FFF is
  // answered from it at the address's low twelve bits, with the console's 2 KB disabled and
  // CIRAM A10 low. Filled from the config's RAM seed at power-on like every RAM, and carried
  // unused on every other cartridge (NESdev wiki, "TxROM", Various notes: an 8 KB chip of
  // which 4 KB is used, the console's VRAM always disabled, the chip's CIRAM A10 going
  // nowhere; "MMC3", Nametable arrangement: the register has no effect with four-screen
  // VRAM).
  std::array<std::uint8_t, 4096> fourScreenRam{};
  [[nodiscard]] bool operator==(const Mmc3&) const noexcept = default;
};
```

### The registers

A write to `$8000-$FFFF` loads the register bits 14 and 13 of its address and its bit 0 name; the
chip has no bus conflicts, so the CPU's byte is taken whole (NESdev wiki, "MMC3", Registers).

| Address | Even | Odd |
|---|---|---|
| `$8000-$9FFF` | bank select: the register `$8001` loads, the two swap bits | bank data: the register bank select names |
| `$A000-$BFFF` | the nametable arrangement | PRG RAM protect |
| `$C000-$DFFF` | the IRQ latch | IRQ reload |
| `$E000-$FFFF` | IRQ disable, acknowledging the pending interrupt | IRQ enable |

The PRG ROM's windows, by bank select's bit 6, and the CHR's 1 KB slots, by its bit 7:

| CPU window | Bit 6 clear | Bit 6 set |
|---|---|---|
| `$8000-$9FFF` | R6 | the second-last bank |
| `$A000-$BFFF` | R7 | R7 |
| `$C000-$DFFF` | the second-last bank | R6 |
| `$E000-$FFFF` | the last bank | the last bank |

| PPU slots | Bit 7 clear | Bit 7 set |
|---|---|---|
| `$0000-$07FF` | R0, a 2 KB pair | R2, R3 |
| `$0800-$0FFF` | R1, a 2 KB pair | R4, R5 |
| `$1000-$17FF` | R2, R3 | R0, a 2 KB pair |
| `$1800-$1FFF` | R4, R5 | R1, a 2 KB pair |

(NESdev wiki, "MMC3", Bank select, Bank data, PRG Banks and CHR Banks.) A bank past the ROM's
end reaches an earlier one, the register's bits masked to the bank count ("Mirroring", Memory
Mirroring). The PRG ROM is a power of two from 16 KB to 512 KB: the two fixed windows are the
ROM's last two banks whatever their count. The CHR is 8 to 256 KB of ROM, or 8 KB of RAM. The PRG
RAM's window is enabled by the protect register's bit 7 and is nobody's while it is clear, its
power-on state; bit 6 set denies writes. Under submapper 2, the boards with solder pads, the
arrangement is the cartridge's and the nametable register drives nothing.

### The scanline counter

The counter is clocked by a rise of PPU A12 after the line has stayed low through three falling
edges of M2. The board counts the CPU cycles it is presented while A12 is low, up to three, and a
fall starts the count again; so the counter clocks once on each line where the sprites' patterns
are fetched from `$1000` and the background's from `$0000`, on dot 261, and the pattern fetches'
four-dot lows inside a line clock nothing (NESdev wiki, "MMC3", IRQ Specifics). A clock reloads
the counter from the latch when it is zero or a `$C001` write asked for a reload, and otherwise
counts down; a `$C001` write also ORs `$80` into the counter at once. A clock that finds the
reload flag set clears it, and the flag cannot be set again until the next clock.

The IRQ output follows the revision the submapper names. Under 0, the Sharp MMC3B and MMC3C, a
clock that leaves the counter at zero raises it while `$E001` has enabled it, so a latch of 0
interrupts on every line. Under 4, the Sharp MMC3A and the NEC chips, and under 1, the MMC6, only
a clock that takes the counter to zero from another value raises it. The output stays raised until
a write to `$E000`, which also disables it; `$E001` enables it again ("MMC3", IRQ Specifics, the
two behaviours at a reload of $00; "NES 2.0 submappers", 004). A counter that reaches zero on
three lines:

```cpp
Bench bench(boardImage(4, 128, 128));
// bench.read(0xC000) == 0x0E and bench.read(0xE000) == 0x0F: the last two banks, fixed
bench.write(0x8000, 0x06);
bench.write(0x8001, 0x05);
// bench.read(0x8000) == 0x05: R6
bench.write(0x8000, 0x46);
// bench.read(0x8000) == 0x0E and bench.read(0xC000) == 0x05: bit 6 swaps the two windows
bench.write(0xC000, 2);  // the latch
bench.write(0xC001, 0);  // a reload at the next clock
bench.write(0xE001, 0);  // the output enabled
// A line's A12: low for three CPU cycles, then the rise.
const auto line = [&bench] {
  bench.ppuRead(0x0000);
  for (int cycle = 0; cycle < 3; ++cycle) bench.read(0x0000);
  bench.ppuRead(0x1000);
};
line();  // the counter reloads to 2
line();  // 1
// neasant::boardIrqAsserted(bench.board) == false
line();  // 0: the output is raised
// neasant::boardIrqAsserted(bench.board) == true
bench.write(0xE000, 0);
// neasant::boardIrqAsserted(bench.board) == false: acknowledged
```

With the background's patterns at `$1000` and the sprites' at `$0000` the pre-render line clocks
twice, on dots 5 and 325, and each picture line once, on dot 325. With 8x16 sprites A12 follows
each sprite's tile, and the `$FF` fetches of unused sprite slots reach `$1000-$1FFF`. A `$2006`
write or a `$2007` access that moves A12 clocks it as a fetch does ([the PPU page](ppu.md#the-pins)).

### TxSROM, TQROM, four screens and the MMC6

- **Four screens.** A cartridge naming four screens, by the header's bit 3 of byte 6 or by
  `FourScreen` in the config, is TR1ROM or TVROM: the board's 4 KB answers every presentation of
  `$2000-$3FFF` at the address's low twelve bits, so `$3000-$3EFF` repeats `$2000-$2EFF`; the
  console's RAM is disabled and `boardMirroring` answers `FourScreen`. The 4 KB is filled from the
  config's `ramSeed` at power-on and carried in the board's value (NESdev wiki, "TxROM", Various
  notes; "MMC3", Nametable arrangement). Submappers 0 and 4 carry it.
- **TxSROM (mapper 118).** Bit 7 of the CHR bank register for a nametable's slot drives CIRAM A10:
  a nametable address reaches the register of the pattern-table slot below it, the CHR circuit
  ignoring A13, and the nametable register is bypassed. With bank select's bit 7 clear, R0 serves
  `$2000-$27FF` and R1 `$2800-$2FFF`; with it set, R2 to R5 serve one nametable each.
  `boardMirroring` answers the arrangement the four kilobytes spell: a single screen when all four
  agree, `Horizontal` or `Vertical` when the pairs do, and `Other` for a diagonal or a
  three-and-one layout (NESdev wiki, "INES Mapper 118", Registers; "Mirroring", Other).
- **TQROM (mapper 119).** Bit 6 of a CHR bank register selects the board's 8 KB of CHR RAM for its
  slot, the 1 KB bank bits 2-0 name; with bit 6 clear the slot reads the ROM, bits 5-0 and bit 7
  above them as the ROM's next line, which a 64 KB ROM does not have and a 128 KB ROM takes as its
  upper half. The board has no PRG RAM (NESdev wiki, "INES Mapper 119", Bank data and Hardware;
  "TxROM", the board table).
- **The MMC6 (submapper 1).** The chip's 1 KB of RAM sits at `$7000-$7FFF` as two 512-byte halves,
  address bit 9 choosing, repeated through the window. Bank select's bit 5 enables it; while bit 5
  is clear the protect register is held at zero and a write to `$A001` is ignored. The protect
  register's bits 7 and 6 are the read and write enables of the half at `$7200`, bits 5 and 4 those
  of the half at `$7000`: with neither half readable the window answers the open bus, a half with
  its read enable clear reads 0, and a write lands where its half is readable and writable.
  `$6000-$6FFF` is nobody's. The counter is the alternate revision's (NESdev wiki, "MMC6", Banks,
  PRG RAM protect and Hardware; "MMC3", IRQ Specifics; blargg's `mmc3_test`, `6-MMC6`). Under an
  iNES header with the submapper named over it, the RAM is the first kilobyte of the 8 KB the
  header infers.

## AxROM

AxROM is mapper 7, the board with one register over its PRG ROM and its nametables: 32 KB banks
of PRG ROM, one to eight, one at a time over `$8000-$FFFF` as bits 2-0 select; bit 4 selects the
kilobyte of the console's nametable RAM that every nametable reaches; 8 KB of CHR RAM; and no PRG
RAM. The register is ANDed with the ROM's byte under submapper 2 alone (NESdev wiki, "AxROM": the
infobox, Board types, Overview, Banks, Registers, Hardware; "Mirroring", Single-Screen; "NES 2.0
submappers", 007).

```cpp
struct Axrom {
  // Bits 2-0 of the bank select register: the 32 KB bank at $8000-$FFFF, holding the
  // bits the cartridge's PRG ROM has banks for (NESdev wiki, "AxROM", Registers and
  // Board types: one bit on the 64 KB board, two on 128 KB, three on 256 KB). 0 at
  // power-on; a reset leaves it, no reset line reaching the board (NESdev wiki,
  // "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  // Bit 4 of the register: the kilobyte of the console's nametable RAM every nametable
  // reaches, false the lower and true the upper, driven onto CIRAM A10 on every PPU
  // presentation (NESdev wiki, "AxROM", Registers: "Select 1 KB VRAM page for all 4
  // nametables"; "Mirroring", Single-Screen: "AxROM latches PRG D4"). false at
  // power-on; a reset leaves it.
  bool upperPage = false;
  [[nodiscard]] bool operator==(const Axrom&) const noexcept = default;
};
```

The arrangement is the register's, so `boardMirroring` answers `SingleScreenLower` or
`SingleScreenUpper` whatever the header or the config names; only a layout the console's RAM
cannot give, four screens or the alternative-nametable bit, is refused. 128 KB with a bank and
the upper page selected:

```cpp
Bench bench(boardImage(7, 128, 0));
// bench.read(0x8000) == 0x00
bench.write(0x8001, 0x12);  // bits 2-0 bank 2, bit 4 the upper page
// bench.read(0x8000) == 0x08: the third 32 KB bank, the ROM's 8 KB 8
// neasant::boardMirroring(bench.board, bench.cartridge) == neasant::Mirroring::SingleScreenUpper
// bench.ciramA10(0x2000) == true and bench.ciramA10(0x2C00) == true
// bench.read(0x6000) == 0x5A: no PRG RAM
```

## MMC2 and MMC4

MMC2 is mapper 9, on Nintendo's PNROM and PEEOROM boards, and MMC4 is mapper 10, on FJROM and
FKROM. Both bank the CHR ROM in 4 KB units through two latches, one a pattern table, that move as
the PPU reads particular tiles, so a program switches a table's bank partway through the picture
by placing a tile. Each table has two bank registers, one for each value of its latch, `$FD` and
`$FE`. The MMC2 banks 8 KB of PRG ROM at `$8000-$9FFF` with the ROM's last three 8 KB fixed above
it and carries no PRG RAM; the MMC4 banks 16 KB at `$8000-$BFFF` with the last 16 KB fixed and
carries 8 KB of PRG RAM at `$6000-$7FFF` (NESdev wiki, "MMC2": the infobox, Banks, Registers,
CHR banking, Hardware; "MMC4": the infobox, Banks, Registers). `Mmc2` and `Mmc4` hold the same
fields:

```cpp
struct Mmc2 {
  // Bits 3-0 of the register at $A000-$AFFF: the 8 KB PRG ROM bank at $8000-$9FFF
  // (NESdev wiki, "MMC2", PRG ROM bank select). A bank past the ROM's end reaches the
  // bank its low bits name (NESdev wiki, "Mirroring", Memory Mirroring). 0 at power-on;
  // a reset leaves it, no reset line reaching the board (NESdev wiki, "Cartridge
  // connector", the pin list).
  std::uint8_t prgBank = 0;
  // The four CHR bank registers, bits 4-0 of a write to $B000-$BFFF, $C000-$CFFF,
  // $D000-$DFFF or $E000-$EFFF: [table][latch] is the 4 KB bank pattern table `table`
  // reads through, 0 for $0000-$0FFF and 1 for $1000-$1FFF, while its latch holds $FD
  // (0) or $FE (1) (NESdev wiki, "MMC2", the four CHR ROM bank select registers). A bank
  // past the ROM's end reaches the bank its low bits name (NESdev wiki, "Mirroring",
  // Memory Mirroring). 0 at power-on; a reset leaves them.
  std::array<std::array<std::uint8_t, 2>, 2> chrBank{};
  // The two latches, one a pattern table: false is $FD and true $FE, selecting the
  // register the table reads through; latch 0 moves on a read of $0FD8 or $0FE8 and
  // latch 1 on a read of $1FD8-$1FDF or $1FE8-$1FEF, after the byte is answered
  // (NESdev wiki, "MMC2", CHR banking). Both $FD at power-on; a reset leaves them.
  std::array<bool, 2> latch{};
  // Bit 0 of the register at $F000-$FFFF: false vertical mirroring, CIRAM A10 from PPU
  // A10, and true horizontal, from PPU A11 (NESdev wiki, "MMC2", Mirroring;
  // "Mirroring", Horizontal and Vertical). false at power-on; a reset leaves it.
  bool horizontal = false;
  [[nodiscard]] bool operator==(const Mmc2&) const noexcept = default;
};
```

| Address | Register |
|---|---|
| `$8000-$9FFF` | nothing |
| `$A000-$AFFF` | the PRG bank, four bits |
| `$B000-$BFFF` | table 0's bank under `$FD` |
| `$C000-$CFFF` | table 0's bank under `$FE` |
| `$D000-$DFFF` | table 1's bank under `$FD` |
| `$E000-$EFFF` | table 1's bank under `$FE` |
| `$F000-$FFFF` | the mirroring, bit 0: 0 vertical, 1 horizontal |

A latch moves when the PPU reads a trigger address, after the byte is answered from the bank in
effect: the tile whose fetch moves it is drawn from the old bank, and the tiles after it from
the new. An address alone or a write moves nothing. The triggers:

| Latch | `$FD` | `$FE` |
|---|---|---|
| 0 on the MMC2 | `$0FD8` alone | `$0FE8` alone |
| 0 on the MMC4 | `$0FD8-$0FDF` | `$0FE8-$0FEF` |
| 1 on both | `$1FD8-$1FDF` | `$1FE8-$1FEF` |

(NESdev wiki, "MMC2", CHR banking: "the latch is updated after either pattern table byte is
fetched"; "MMC4", Banks.) The MMC2's left table moves on the one row the page names; the MMC4's
on every row of the trigger tile. A sprite fetch reaches the triggers as a background fetch does,
and under 8x16 sprites the unused slots' `$FF` fetches read `$1FE0-$1FFF`, which moves latch 1.
128 KB of each on the MMC2:

```cpp
Bench bench(boardImage(9, 128, 128));
// bench.read(0x8000) == 0x00, bench.read(0xA000) == 0x0D and bench.read(0xE000) == 0x0F:
// the switched bank, then the ROM's last three 8 KB
bench.write(0xB000, 1);  // table 0 under $FD
bench.write(0xC000, 2);  // table 0 under $FE
// bench.ppuRead(0x0000) == 0x04: the 4 KB bank 1, the CHR's kilobyte 4
// bench.ppuRead(0x0FE8) == 0xFF: answered from bank 1, then latch 0 moves to $FE
// bench.ppuRead(0x0000) == 0x08: bank 2
```

On the MMC4 the same reads with `$0FE9` in place of `$0FE8` move the latch, and the PRG RAM
answers:

```cpp
Bench bench(boardImage(10, 128, 128));
// bench.read(0x8000) == 0x00 and bench.read(0xC000) == 0x0E: the last 16 KB fixed
bench.write(0xA000, 3);
// bench.read(0x8000) == 0x06: the 16 KB bank 3
bench.write(0xB000, 1);
bench.write(0xC000, 2);
bench.ppuRead(0x0FE9);
// bench.ppuRead(0x0000) == 0x08: every row of the trigger tile moves latch 0
bench.write(0x6000, 0x44);
// bench.read(0x6000) == 0x44
```

## Color Dreams

Color Dreams is mapper 11, the board with one eight-bit register over its PRG ROM and its CHR
ROM: 32 KB banks of PRG ROM, one to four, as bits 1-0 select; 8 KB banks of CHR ROM, one to
sixteen, as bits 7-4 select; bits 3-2 drive the board's lockout defeat and reach no memory; the
mirroring fixed by solder pads; no PRG RAM. The register is ANDed with the ROM's byte under
submappers 0 and 2 (NESdev wiki, "Color Dreams": the infobox, the submappers, Banks, Registers,
Hardware; "74377"; "NES 2.0 submappers", 011).

```cpp
struct ColorDreams {
  // Bits 1-0 of the bank select register: the 32 KB bank at $8000-$FFFF, holding the
  // bits the cartridge's PRG ROM has banks for (NESdev wiki, "Color Dreams", Registers
  // and the infobox: up to four banks). 0 at power-on; a reset leaves it, no reset line
  // reaching the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bits 7-4 of the register: the 8 KB bank of CHR ROM over the pattern tables, holding
  // the bits the cartridge's CHR ROM has banks for (Registers and the infobox: up to
  // sixteen banks). 0 at power-on; a reset leaves it.
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const ColorDreams&) const noexcept = default;
};
```

```cpp
Bench bench(boardImage(11, 64, 32));
bench.write(0x8001, 0x21);  // bits 1-0 PRG bank 1, bits 7-4 CHR bank 2
// bench.read(0x8000) == 0x04: the second 32 KB bank
// bench.ppuRead(0x0000) == 0x10: CHR bank 2, the CHR's kilobyte 16
```

## CPROM

CPROM is mapper 13, the board with one register over its CHR RAM: 32 KB of PRG ROM, unbanked;
16 KB of CHR RAM in four 4 KB pages, the first fixed at `$0000-$0FFF` and the page bits 1-0 select
at `$1000-$1FFF`; the nametables wired vertical; no PRG RAM. The register always takes the AND
(NESdev wiki, "CPROM": Overview, Banks, Registers, Hardware; "74161", Latch Implementation).

```cpp
struct Cprom {
  // Bits 1-0 of the bank select register: the 4 KB page of CHR RAM over $1000-$1FFF,
  // page 0 being the page $0000-$0FFF always reaches (NESdev wiki, "CPROM", Banks and
  // Registers). 0 at power-on; a reset leaves it, no reset line reaching the board
  // (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Cprom&) const noexcept = default;
};
```

The board's page states vertical mirroring and names no solder pad, so a cartridge naming
horizontal is refused. The 16 KB of CHR RAM is what an iNES header on mapper 13 builds:

```cpp
Bench bench(boardImage(13, 32, 0, 0x01));  // flags 6 bit 0: vertical
// bench.chrRam.size() == 16384
bench.write(0x8001, 0x02);
bench.ppuWrite(0x1000, 0x77);
// bench.chrRam[8192] == 0x77: page 2 at $1000
bench.ppuWrite(0x0000, 0x66);
bench.write(0x8001, 0x00);
// bench.ppuRead(0x1000) == 0x66: page 0 at both tables
```

## BNROM

BNROM is mapper 34 with 8 KB of CHR: 32 KB banks of PRG ROM, one to four, as bits 1-0 of the
register select; 8 KB of CHR, ROM or RAM, unbanked; the mirroring fixed by a solder pad; no PRG
RAM. The register always takes the AND. Mapper 34 also names the NINA-001 board, which is not
built: a cartridge with more than 8 KB of CHR ROM and no submapper, or submapper 1, is refused
(NESdev wiki, "INES Mapper 034": the opening, BNROM's infobox, Banks and Register; "NES 2.0
submappers", 034).

```cpp
struct Bnrom {
  // Bits 1-0 of the bank select register: the 32 KB bank at $8000-$FFFF, holding the
  // bits the cartridge's PRG ROM has banks for (NESdev wiki, "INES Mapper 034", BNROM,
  // Register: PRG A16-A15). 0 at power-on; a reset leaves it, no reset line reaching
  // the board (NESdev wiki, "Cartridge connector", the pin list).
  std::uint8_t bank = 0;
  [[nodiscard]] bool operator==(const Bnrom&) const noexcept = default;
};
```

```cpp
Bench bench(boardImage(34, 128, 8));
bench.write(0x8001, 0x03);
// bench.read(0x8000) == 0x0C: the fourth 32 KB bank
bench.write(0x8000, 0x01);  // that bank holds $0C at $8000
// bench.read(0x8000) == 0x00: $01 AND $0C selects bank 0
try {
  Bench nina(boardImage(34, 128, 16));
} catch (const std::invalid_argument& refusal) {
  // refusal.what() is "mapper 34 with 16384 bytes of CHR ROM is the NINA-001 board, which
  // is not built; BNROM carries 8 KB of CHR"
}
```

## GxROM

GxROM is mapper 66, the board with one register over its PRG ROM and its CHR ROM: 32 KB banks of
PRG ROM, one to four, as bits 5-4 select; 8 KB banks of CHR ROM, one to four, as bits 1-0 select;
the mirroring fixed by a solder pad; no PRG RAM. The register always takes the AND (NESdev wiki,
"GxROM": the infobox, Board Types, Banks, Registers, Solder pad config, Hardware; "74161", Latch
Implementation).

```cpp
struct Gxrom {
  // Bits 5-4 of the bank select register: the 32 KB bank at $8000-$FFFF, holding the
  // bits the cartridge's PRG ROM has banks for (NESdev wiki, "GxROM", Registers and
  // Board Types: one bit on MHROM's 64 KB, two on GNROM's 128 KB). 0 at power-on; a
  // reset leaves it, no reset line reaching the board (NESdev wiki, "Cartridge
  // connector", the pin list).
  std::uint8_t prgBank = 0;
  // Bits 1-0 of the register: the 8 KB bank of CHR ROM over the pattern tables, holding
  // the bits the cartridge's CHR ROM has banks for (Registers and Board Types: 16 or
  // 32 KB). 0 at power-on; a reset leaves it.
  std::uint8_t chrBank = 0;
  [[nodiscard]] bool operator==(const Gxrom&) const noexcept = default;
};
```

```cpp
Bench bench(boardImage(66, 128, 32));
bench.write(0x8001, 0x23);  // bits 5-4 PRG bank 2, bits 1-0 CHR bank 3
// bench.read(0x8000) == 0x08 and bench.ppuRead(0x0000) == 0x18
```

## NES-EVENT

NES-EVENT is mapper 105, the MMC1 board of Nintendo World Championships 1990: two 128 KB PRG ROM
chips, 8 KB of CHR RAM, 8 KB of PRG RAM, four DIP switches and a 30-bit timer of CPU cycles whose
IRQ ends a round. The MMC1 is written through its serial port as on every SxROM board, and its
control register, PRG bank register and PRG RAM enable keep their meanings; its CHR bank lines
reach no CHR and drive the board's own register instead (NESdev wiki, "NES-EVENT": the infobox,
Parts, Register, Disch Notes and the two notes after them; "MMC1": Interface, Consecutive-cycle
writes, Registers).

| Bit of the CHR bank register in effect | On NES-EVENT |
|---|---|
| 4 | the timer: clear, it counts a CPU cycle at a time; set, it is held at 0 and the IRQ is acknowledged |
| 3 | the chip: set, the second chip under the MMC1's PRG banking, its eight 16 KB banks; clear, the first chip |
| 2-1 | the first chip's 32 KB bank, the MMC1's PRG bank bit 0 choosing the 16 KB half |
| 0 | nothing |

The register in effect is CHR bank 0, or in 4 KB CHR mode the one PPU A12 selects. From power-on
the first chip's first 32 KB stands at `$8000-$FFFF` whatever the registers hold; the lock opens
once bit 4 rises, and the board samples the line once a cycle, before the cycle's access. The
timer runs from power-on until the program first sets bit 4. It raises the IRQ when its count
reaches bit 29 with the four switches in bits 28-25, and holds the IRQ until bit 4 is set; the
count runs on. The switches are the cartridge value's `dipSwitches`, bit 0 switch A to bit 3
switch D, a set bit a closed switch; empty takes the official tournament's setting, switch C
closed, `kNesEventTournamentSwitches`, an IRQ at `$28000000` cycles, 6 minutes 15 seconds. The
PRG RAM answers while the PRG bank register's bit 4 is clear. No reset line reaches the board, so
a reset leaves the lock open and the timer counting (NESdev wiki, "NES-EVENT", Register; Disch
Notes, IRQ Counter, PRG Setup and Powerup / Reset / Initialization).

```cpp
// The DIP switches as the official tournament set them: switch C closed and the others
// open, so the timer raises its IRQ at a count of $28000000 (NESdev wiki, "NES-EVENT",
// Disch Notes, IRQ Counter). Bit 0 is switch A and bit 3 switch D, a set bit a closed
// switch; the four land in bits 28-25 of the count the IRQ is raised at, above a set
// bit 29.
inline constexpr std::uint8_t kNesEventTournamentSwitches = 0x04;
```

`NesEvent` holds the MMC1's port and four registers, the write flag and PPU A12 as `Mmc1` does,
and `unlocked`, `timerHeld`, `timer` and `irq` for the board's lock, its line, its count and its
output ([`nes_event.h`](../include/neasant/mappers/nes_event.h)). The lock, the chip and the
timer:

```cpp
Bench bench(boardImage(105, 256, 0));
const auto load = [&bench](std::uint16_t address, std::uint8_t value) {
  for (int bit = 0; bit < 5; ++bit) bench.write(address, static_cast<std::uint8_t>(value >> bit));
};
// bench.read(0x8000) == 0x00 and bench.read(0xC000) == 0x02: the first chip's first 32 KB
load(0xA000, 0x04);
// bench.read(0x8000) == 0x00: bits 2-1 name the third 32 KB, and the lock holds
load(0xA000, 0x14);
// bench.read(0x8000) == 0x08: bit 4 has risen, the lock is open, and the timer is held
load(0xA000, 0x08);
// bench.read(0x8000) == 0x10 and bench.read(0xC000) == 0x1E: the second chip under mode 3
// std::get<neasant::NesEvent>(bench.board).timer == 3: one count a cycle since bit 4 fell
```

The config's `dipSwitches` reaches the board through the cartridge value, and a value above 15,
or one given for any other mapper, is refused. The cartridge's title screen waits for Start on
controller 2 ([Gotchas](#gotchas)).

## What is refused

`boardFor` throws `std::invalid_argument` naming what is built or what the board carries instead,
and the machine's construction passes it on ([the machine page](nes-machine.md#what-construction-refuses)).
Before any board's own checks:

| | Message |
|---|---|
| a mapper that is not built | `mapper 255 is not built; the boards built are 0 (NROM), 1 (MMC1), 2 (UxROM), 3 (CNROM), 4 (MMC3), 7 (AxROM), 9 (MMC2), 10 (MMC4), 11 (Color Dreams), 13 (CPROM), 34 (BNROM), 66 (GxROM), 105 (NES-EVENT), 118 (TxSROM), 119 (TQROM)` |
| mapper 185 | `mapper 185 is CNROM with chip-select copy protection on 8 KB of CHR ROM, which is not built` |
| a mirroring of `Other` | `a mirroring of Other is a board's own arrangement, made by a register per nametable (TxSROM), not one the config names; name horizontal, vertical, a single screen or four screens` |
| DIP switches on a board without them | `mapper 0 has no DIP switches; NES-EVENT, mapper 105, has four` |

Each board's, in the order it checks them; a message carries the figure the cartridge holds, and
the figures below are one case each:

| Board | Refused | Message |
|---|---|---|
| NROM | PRG ROM other than 8, 16 or 32 KB | `NROM carries 8, 16 or 32 KB of PRG ROM; the header declares 49152 bytes` |
| NROM, UxROM, BNROM | CHR other than 8 KB of ROM or of RAM | `NROM carries 8 KB of CHR, ROM or RAM; the header declares 16384 bytes of CHR ROM and 0 of CHR RAM` |
| NROM, UxROM | PRG RAM above 8 KB or not a power of two | `NROM's PRG RAM window holds at most 8 KB in a power-of-two size; the header declares 16384 bytes` |
| every board but MMC3, TxSROM and TQROM | four screens | `NROM has no four-screen RAM` |
| every board but MMC3, TxSROM and TQROM | the alternative-nametable bit with no mirroring named | `NROM has no alternative nametable layout; a mirroring in the config overrides the header's bits` |
| NROM, UxROM, CNROM, Color Dreams, CPROM, BNROM, GxROM | a single screen | `NROM has no single-screen wiring; a solder pad fixes horizontal or vertical` |
| MMC1 | PRG ROM not a whole number of 16 KB banks up to 512 KB | `MMC1 carries 16 KB to 512 KB of PRG ROM in 16 KB banks; the header declares 1048576 bytes` |
| MMC1 | CHR not 8, 16, 32, 64 or 128 KB, or both ROM and RAM | `MMC1 carries 8, 16, 32, 64 or 128 KB of CHR, ROM or RAM; the header declares 262144 bytes of CHR ROM and 0 of CHR RAM` |
| MMC1 | PRG RAM not 0, 8, 16 or 32 KB | `MMC1's boards carry 0, 8, 16 or 32 KB of PRG RAM; the header declares 4096 bytes` |
| MMC1 | 512 KB of PRG ROM with more than 8 KB of CHR | `MMC1 banks 512 KB of PRG ROM through a CHR line, on a board with 8 KB of CHR; the header declares 16384 bytes of CHR ROM and 0 of CHR RAM` |
| MMC1 | 32 KB of PRG RAM with more than 8 KB of CHR | `MMC1 banks 32 KB of PRG RAM through two CHR lines, on a board with 8 KB of CHR; the header declares 16384 bytes of CHR ROM and 0 of CHR RAM` |
| MMC1 | 16 KB of PRG RAM with more than 64 KB of CHR | `MMC1 banks 16 KB of PRG RAM through a CHR line, on a board with at most 64 KB of CHR; the header declares 131072 bytes of CHR ROM and 0 of CHR RAM` |
| MMC1 | submapper 5 on other than 32 KB | `submapper 5 of mapper 1 (SEROM, SHROM and SH1ROM) carries 32 KB of PRG ROM unbanked; the header declares 65536 bytes` |
| MMC1 | submappers 3, 6 and 7 | `submapper 3 of mapper 1 is the MMC1A, mapper 155, which is not built`; `submapper 6 of mapper 1 (2ME) is not built`; `submapper 7 of mapper 1 (KS-7058) is not built` |
| UxROM | PRG ROM not a power of two from 16 KB to 4 MB | `UxROM carries a power of two from 16 KB to 4 MB of PRG ROM; the header declares 49152 bytes` |
| CNROM | PRG ROM other than 16 or 32 KB | `CNROM carries 16 or 32 KB of PRG ROM; the header declares 65536 bytes` |
| CNROM | CHR not 8 to 128 KB of ROM | `CNROM carries 8, 16, 32, 64 or 128 KB of CHR ROM and no CHR RAM; the header declares 0 bytes of CHR ROM and 8192 of CHR RAM` |
| CNROM | PRG RAM other than none, 2 KB or the inferred 8 KB | `CNROM carries no PRG RAM, or 2 KB on Namco's board; the header declares 4096 bytes` |
| CNROM | submappers 4 to 7 | `submapper 4 of mapper 3 is mapper 185's chip-select wiring, which is not built` |
| MMC3, TxSROM, TQROM | PRG ROM not a power of two from 16 KB to 512 KB | `MMC3 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header declares 49152 bytes` |
| MMC3 | CHR not 8 to 256 KB of ROM or 8 KB of RAM | `MMC3 carries 8 to 256 KB of CHR ROM, or 8 KB of CHR RAM, in 1 KB banks; the header declares 524288 bytes of CHR ROM and 0 of CHR RAM` |
| MMC3 | under submapper 1, PRG RAM other than 1 KB or the inferred 8 KB | `the MMC6 carries 1 KB of PRG RAM inside the chip, or the 8 KB an iNES header infers; the header declares 2048 bytes` |
| MMC3 | otherwise, PRG RAM other than none or 8 KB | `MMC3 carries 8 KB of PRG RAM or none; the header declares 16384 bytes` |
| MMC3 | four screens under submapper 1 or 2 | `the MMC6's board (HKROM) has no four-screen RAM`; `submapper 2 of mapper 4 is a board with solder pads (TEROM, TFROM), which has no four-screen RAM` |
| MMC3 | a single screen | `MMC3 has no single-screen wiring; its nametable register selects the two arrangements` |
| MMC3 | submappers 3 and 5 | `submapper 3 of mapper 4 is Acclaim's MC-ACC, which is not built`; `submapper 5 of mapper 4 is the T9552 scrambling chip, which is not built` |
| TxSROM | CHR not 8 to 256 KB of ROM | `TxSROM carries 8 to 256 KB of CHR ROM and no CHR RAM, bit 7 of each bank selecting a nametable; the header declares 0 bytes of CHR ROM and 8192 of CHR RAM` |
| TxSROM | PRG RAM other than none or 8 KB | `TxSROM carries 8 KB of PRG RAM on TKSROM or none on TLSROM; the header declares 4096 bytes` |
| TxSROM | four screens; a single screen | `TxSROM has no four-screen RAM; its CHR bank registers select the nametables`; `TxSROM's nametables follow its CHR bank registers, not a single-screen value in the config` |
| TQROM | CHR not 8 to 128 KB of ROM beside 8 KB of RAM | `TQROM carries 8 to 128 KB of CHR ROM beside 8 KB of CHR RAM, bit 6 of each bank selecting between them; the header declares 262144 bytes of CHR ROM and 8192 of CHR RAM` |
| TQROM | PRG RAM other than none or the inferred 8 KB | `TQROM carries no PRG RAM; the header declares 4096 bytes` |
| TQROM | four screens; a single screen | `TQROM has no four-screen RAM`; `TQROM has no single-screen wiring; its nametable register selects the two arrangements` |
| AxROM | PRG ROM not a power of two from 32 KB to 256 KB | `AxROM carries a power of two from 32 KB to 256 KB of PRG ROM in 32 KB banks; the header declares 524288 bytes` |
| AxROM | CHR other than 8 KB of RAM | `AxROM carries 8 KB of CHR RAM and no CHR ROM; the header declares 8192 bytes of CHR ROM and 0 of CHR RAM` |
| AxROM, Color Dreams, CPROM, BNROM, GxROM | PRG RAM other than none or the inferred 8 KB | `AxROM carries no PRG RAM; the header declares 4096 bytes` |
| MMC2 | PRG ROM not a power of two from 32 KB to 128 KB | `MMC2 carries a power of two from 32 KB to 128 KB of PRG ROM in 8 KB banks; the header declares 262144 bytes` |
| MMC2, MMC4 | CHR not 8 to 128 KB of ROM | `MMC2 carries 8 to 128 KB of CHR ROM in 4 KB banks and no CHR RAM; the header declares 0 bytes of CHR ROM and 8192 of CHR RAM` |
| MMC2 | PRG RAM other than none or the inferred 8 KB | `MMC2 carries no PRG RAM on the PNROM and PEEOROM boards; the header declares 4096 bytes` |
| MMC2, MMC4 | a single screen | `MMC2 has no single-screen wiring; its mirroring register selects the two arrangements` |
| MMC4 | PRG ROM not a power of two from 32 KB to 256 KB | `MMC4 carries a power of two from 32 KB to 256 KB of PRG ROM in 16 KB banks; the header declares 524288 bytes` |
| MMC4, NES-EVENT | PRG RAM other than none or 8 KB | `MMC4 carries 8 KB of PRG RAM or none; the header declares 4096 bytes` |
| Color Dreams | PRG ROM not a power of two from 32 KB to 128 KB | `Color Dreams carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the header declares 262144 bytes` |
| Color Dreams | CHR not 8 to 128 KB of ROM | `Color Dreams carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; the header declares 0 bytes of CHR ROM and 8192 of CHR RAM` |
| CPROM | PRG ROM other than 32 KB | `CPROM carries 32 KB of PRG ROM; the header declares 65536 bytes` |
| CPROM | CHR other than 16 KB of RAM | `CPROM carries 16 KB of CHR RAM in four 4 KB pages and no CHR ROM; the header declares 8192 bytes of CHR ROM and 0 of CHR RAM` |
| CPROM | horizontal mirroring | `CPROM is wired for vertical mirroring with no solder pad; the header declares horizontal` |
| BNROM | submapper 1; more than 8 KB of CHR ROM under submapper 0 | `submapper 1 of mapper 34 is the NINA-001 board, which is not built`; `mapper 34 with 16384 bytes of CHR ROM is the NINA-001 board, which is not built; BNROM carries 8 KB of CHR` |
| BNROM, GxROM | PRG ROM not a power of two from 32 KB to 128 KB | `BNROM carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the header declares 262144 bytes` |
| GxROM | CHR other than 8, 16 or 32 KB of ROM | `GxROM carries 8, 16 or 32 KB of CHR ROM and no CHR RAM; the header declares 65536 bytes of CHR ROM and 0 of CHR RAM` |
| NES-EVENT | PRG ROM other than 256 KB | `NES-EVENT carries 256 KB of PRG ROM as two 128 KB chips; the header declares 131072 bytes` |
| NES-EVENT | CHR other than 8 KB of RAM | `NES-EVENT carries 8 KB of CHR RAM and no CHR ROM; the header declares 8192 bytes of CHR ROM and 0 of CHR RAM` |
| NES-EVENT | DIP switches above four bits | `NES-EVENT's DIP switches are four bits, 0 to 15, bit 0 switch A to bit 3 switch D; the config names 16` |
| every board | a submapper not its own | `submapper 3 is not one of mapper 7's`, or `no submapper of mapper 9 is defined; the header names 1` on the boards with none |

The board's name leads each shared message: the same refusal on UxROM reads `UxROM has no
four-screen RAM`. An unbuilt mapper's message from the machine:

```cpp
std::vector<std::uint8_t> image =
    imageWithHeader({0x4E, 0x45, 0x53, 0x1A, 1, 1, 0xF0, 0xF0, 0, 0, 0, 0, 0, 0, 0, 0});
try {
  Bench unbuilt(image);
} catch (const std::invalid_argument& refusal) {
  // refusal.what() starts "mapper 255 is not built; the boards built are 0 (NROM), 1 (MMC1)"
}
```

## Testing against the programs

The boards are proven on authored images, each expected value derived from the board's page, and
on the self-checking test programs that run on them, booted on [the
machine](nes-machine.md#testing-against-the-programs) and run to their reports:

- **MMC1.** Bregalad's `mmc1_a12` reads `$6000` while the PPU renders in 4 KB CHR mode and
  passes only when SNROM's RAM enable follows PPU A12; Cadaver's scroll demo boots on one 16 KB
  bank and parks with the chip set up. The multi-test builds of blargg's CPU, APU and PPU suites
  run on MMC1 with 8 KB of CHR RAM, one of them on five banks.
- **CNROM.** blargg's `cpu_dummy_reads`, on one bank of CHR, and Bisqwit's and blargg's
  `test_ppu_read_buffer`, on four.
- **MMC3.** blargg's `mmc3_test` (2005), `mmc3_test_2` and `mmc3_irq_tests`, eighteen programs,
  each run under the submapper its source names: `4-scanline_timing` measures the dot the counter
  clocks on under both pattern-table assignments, and `6-MMC3_alt`, `5.MMC3_rev_A` and `6-MMC6`
  pass under submapper 4. Two runs under the other revision fail as their sources say they must:
  `6-MMC6` under submapper 0 fails its third test, and `5-MMC3` under submapper 4 its second.
  `6-MMC6` passes under submapper 1.
- **UxROM and BNROM.** The 240p Test Suite's patterns are compared against the suite's source
  ([the PPU page](ppu.md#testing-against-the-programs)); its BNROM build draws the screen its
  UxROM build draws.

The hand-derived suites, by executable:

- `nes_cartridge_test` — NROM on the pins, with the headers and the cartridge value.
- `nes_mmc1_test` — the serial port and its write rule, the registers, each SxROM wiring on an
  image of its size, the enable following PPU A12, the single screens, the submapper, and the two
  programs.
- `nes_uxrom_test` — UxROM on the pins and on the machine, and the 240p Test Suite.
- `nes_cnrom_test` — the latch, the AND by submapper, the bank sizes, Namco's RAM, and mapper 185.
- `nes_mmc3_test` — the registers, the PRG and CHR tables, the protect register, the filter and
  the counter under both revisions, the counter on the machine's sprite fetches, and the
  programs.
- `nes_mmc3_boards_test` — TxSROM, TQROM, the four-screen boards and the MMC6 on the pins and on
  the machine, the config's overrides building each wiring, and `6-MMC6`.
- `nes_axrom_test` — the bank, the page on CIRAM A10, the AND under submapper 2 alone, and the
  machine.
- `nes_mmc2_test` — both boards' registers and latches, the trigger tiles drawn in the old bank
  on the machine's picture, and the 8x16 sprites' empty slots moving latch 1.
- `nes_discrete_test` — Color Dreams, CPROM, BNROM and GxROM on the pins and on the machine.
- `nes_nes_event_test` — the serial port, the lock, the two chips, the timer counted to the cycle,
  its IRQ taken and acknowledged, and the switches from the config.

## Gotchas

- **An iNES cartridge names no wiring.** Every image in the NES library carries an iNES header,
  so StarTropics needs `submapper = 1`, a SOROM or SXROM cartridge its PRG RAM size, and a
  cartridge with the older MMC3 counter `submapper = 4`; the player takes the same overrides as
  switches ([the player's page](../tools/player/README.md)).
- **An iNES header's 8 KB of PRG RAM is carried on boards that have none.** It is in the state
  and in the save when the battery flag is set, and decoded by nothing; `prgRamBytes = 0` removes
  it. UxROM decodes it.
- **The MMC1 ignores a write on the cycle after a write.** A read-modify-write instruction's
  second write is lost, and a host or a test that presents two writes on adjacent cycles loses the
  second; this page's `Bench::write` presents a read after each write for that reason.
- **The MMC1's and NES-EVENT's extra lines follow PPU A12 in 4 KB CHR mode.** Set both CHR
  registers' upper bits alike, or the PRG RAM and banks change as the PPU renders.
- **A board with a register-driven arrangement ignores the header's.** MMC1, MMC2, MMC3, MMC4,
  AxROM and NES-EVENT answer `boardMirroring` from their registers; the cartridge's value stands
  aside.
- **`boardMirroring` can answer `Other`.** A TxSROM cartridge's registers can spell a layout none
  of the five names; a config cannot name `Other`.
- **A latch moves after the read that triggers it.** On the MMC2 and MMC4 the byte of a trigger
  tile is read from the bank before the move; an address alone does not move it.
- **The MMC3's IRQ stays raised until `$E000` is written.** Disabling the counter with `$E000` is
  also the acknowledgement; `$E001` alone leaves a pending interrupt pending.
- **Nintendo World Championships 1990 starts from controller 2.** Its title screen waits for Start
  on the second port; a host or a [controller mapping](pad-config.md) must put a pad there.
- **A reset leaves every board as it stands.** No reset line reaches the cartridge: the banks, the
  MMC3's pending interrupt and NES-EVENT's lock and timer carry through.

## What remains open

What the code does at each point below is fixed and tested; what the hardware does is not settled
by the documents the boards are built from. [The behavior page](boards-behavior.md) sets the
sources out case by case.

1. **Bus conflicts on NROM.** The "NROM" page lists them as present and irrelevant to software; a
   write to the ROM changes nothing and drives nothing back.
2. **Single-screen and four-screen.** No header names a single screen, which the MMC1, AxROM and
   NES-EVENT registers select; four screens are built on the MMC3's TR1ROM and TVROM boards with
   their 4 KB, `$3000-$3EFF` repeating `$2000-$2EFF`, and refused on every other board.
3. **The registers at power-on.** No document states the discrete latches', the MMC2's and the
   MMC4's, NES-EVENT's or the MMC3's registers at power-on; each is 0, the MMC2's and the MMC4's
   latches `$FD`, and the MMC1's control register `$0C`, the page's note.
4. **Bus conflicts under submapper 0.** The "NES 2.0 submappers" page leaves submapper 0
   unspecified; the AND on UxROM, CNROM and Color Dreams, none on AxROM
   ([Bus conflicts](#bus-conflicts)).
5. **UxROM's relatives.** Mappers 94 and 180, UNROM 512's CHR RAM banking and flash, the Camerica
   variant's lockout circuitry and PRG RAM beyond what the cartridge value carries are not built;
   `boardFor` refuses the two mapper numbers as not built.
6. **The MMC3's counter by maker.** The `$C001` write ORs `$80`, the Sharp chips' value, under
   every submapper; the NEC chips' `$F0` and `$FF` are not built.
7. **The MMC6's counter.** The alternate revision's rule, which blargg's `6-MMC6` requires; the
   "NES 2.0 submappers" page gives the MMC6 the Sharp rule.
8. **A count of MMC1 banks that is not a power of two.** No board carries one; the bank number
   wraps modulo the count, and blargg's five-bank `cpu_interrupts` build runs on it.
9. **NES-EVENT.** The lock's opening, the IRQ's hold, the count's place in a cycle, the PRG RAM
   and the header's battery bit are the board's readings of its page
   ([the behavior page](boards-behavior.md#nes-event)).
10. **Expansion audio, mapper 185, NINA-001 and the unlicensed boards.** None is built here; the
    cartridge's audio input is 0.

## See also

- [The cartridge](nes-cartridge.md) — the header, the cartridge value with its overrides, and the
  pins.
- [Boards behavior and provenance](boards-behavior.md) — the cases the documents leave open or
  contradict, and what settles each.
- [The NES machine](nes-machine.md) — the bus that presents every cycle, the IRQ line, and the
  save.
- [The PPU](ppu.md) — the presentations the board sees on its PPU side.

## Where to look

- `include/neasant/nes/board.h` — the variant, `boardFor` and the dispatch.
- `include/neasant/mappers/` — one header a board: `nrom.h`, `mmc1.h`, `uxrom.h`, `cnrom.h`,
  `mmc3.h`, `axrom.h`, `mmc2.h`, `mmc4.h`, `color_dreams.h`, `cprom.h`, `bnrom.h`, `gxrom.h`,
  `nes_event.h`.
- `src/nes/board.cpp` — `boardFor`'s refusals and the dispatch.
- `src/mappers/` — each board on both pin sets, and `pins.h`, what the boards share: the CIRAM
  lines, the CHR and PRG RAM access, the AND by submapper and the bank mask.
- `tests/nes/` — the board suites named under
  [Testing against the programs](#testing-against-the-programs).

## Sources

- **NESdev wiki** — the pages "NROM", "MMC1", "UxROM", "CNROM", "MMC3", "MMC6", "TxROM", "INES
  Mapper 118", "INES Mapper 119", "AxROM", "MMC2", "MMC4", "Color Dreams", "CPROM", "INES Mapper
  034", "GxROM", "NES-EVENT", "NES 2.0 submappers", "Mirroring", "Bus conflict", "74161",
  "74377", "Cartridge connector" and "2A03", at `https://www.nesdev.org/wiki/`.
- **The test programs** — blargg's `mmc3_test`, `mmc3_test_2`, `mmc3_irq_tests` and CPU suites,
  Bregalad's `MMC1_A12`, Cadaver's `scrolltest` and Bisqwit's and blargg's `ppu_read_buffer`, as
  the `christopherpow/nes-test-roms` repository at
  `https://github.com/christopherpow/nes-test-roms` collects them with their readmes and sources;
  the 240p Test Suite, Damian Yerrick's NES port, from its release.
