# Neasant

A clean-room, MIT-licensed implementation of the NES — cycle-accurate, deterministic, and
embeddable. Pronounced "NESn't," like Peasant with an N.

## Contents

- [Design commitments](#design-commitments)
- [What is built](#what-is-built)
- [Getting started](#getting-started)
- [Documentation](#documentation)
- [License](#license)

## Design commitments

- **Clean-room.** Implemented from public hardware documentation, published hardware
  measurements and self-checking test programs only. No emulator source is consulted, and no
  copyrighted bytes (game ROMs, the Famicom Disk System BIOS) are ever included.
- **Cycle-accurate.** The machine advances in master clock cycles. Every CPU bus access, every
  PPU dot and every APU tick lands on the master cycle the hardware puts it on, and the
  cartridge sees the same pins the hardware drives.
- **Deterministic and steppable.** Components advance by an externally supplied cycle budget —
  no wall clock, no threads inside the core. Everything the hardware leaves to chance at
  power-on (the CPU/PPU clock alignment, the contents of RAM) is a documented value the host
  chooses. The same starting state and the same inputs produce the same bytes, every run;
  whole-machine state snapshots and restores as a value.
- **Embeddable.** A C++20 static library with a declarative API: no UI, no audio device, no file
  formats required at the boundary beyond the cartridge header. The host owns time, I/O, the
  picture and the output samples.
- **Accurate.** Behavior is held to public hardware documentation and validated against real
  program output. Accuracy is never traded away for API convenience.

## What is built

The CPU, the machine around it, the PPU, the APU and the cartridge are built and documented, and
NROM, MMC1, UxROM, CNROM, MMC3 with its TxSROM, TQROM and four-screen boards, MMC6, MMC5,
AxROM, MMC2, MMC4, Color Dreams, CPROM, the Namco 163 with its eight wavetable channels, the
Namco 175 and 340, the Namco 108 and the three boards that rewire its CHR lines, Irem's G-101,
H3001 and TAM-S1, Napoleon Senki's 74161 board, the board of Holy Diver and Cosmo Carrier,
Jaleco's SS88006, JF-17, JF-13 and JF-11, the mapper-92 board that banks the JF-17's latch at
$C000, the board of mapper 87 that Jaleco, Konami and Taito shared, Taito's TC0190, TC0690,
X1-005 on both of its wirings and X1-017, Bandai's FCG-1, FCG-2 and LZ93D50 with the 24C02 or
the X24C01 EEPROM as the save, the board of Family Trainer and Kamen Rider Club and the same
latch wired for one screen on Arkanoid II's board, VRC2 and VRC4 on every board Konami wired
them to,
VRC6 with its two pulses and sawtooth, VRC7 with its FM synthesis, BNROM, GxROM, Sunsoft-1,
Sunsoft-2 on the Sunsoft-3 and Sunsoft-3R boards, Sunsoft-3, Sunsoft-4, FME-7 with the 5B's sound, VRC3, VRC1 and NES-EVENT are the boards. The palette
decoder, a second library beside the core, turns the picture's dots into colour with a table
decoded from the chip's measured output or a `.pal` table of the host's own.
`nes_player` runs a cartridge in a window with its sound and your controller, and two command-line
tools, `nes_render` and `nes_picture`, write a cartridge's sound as a WAV file and one of its
pictures as a BMP file ([tools](tools/README.md)). This table gains a row's link and description as
each component lands.

| Component | Status |
|---|---|
| [6502 CPU core](docs/6502-cpu.md) | **complete** — 256 opcodes, cycle-stepped, every cycle checked against the SingleStepTests nes6502 vectors; the reset, interrupt and RDY-halt sequences cycle by cycle |
| [Machine (bus, RAM, cartridge boundary, controllers)](docs/nes-machine.md) | **complete** — the master-cycle budget, the console as a config value, an NES or a Famicom, the console's bus and open bus, the two controller ports, OAM DMA, the bus, save and frame observers, snapshot and restore; the CPU's, the APU's and the PPU's self-checking test programs pass on it |
| [PPU](docs/ppu.md) | **complete for NTSC** — the register file, the frame's timing and the NMI, the background fetched through the board and scrolled, the sprites found a line ahead with sprite 0 hit and the overflow flag, the picture of 9-bit dots handed to a frame observer, and the ports written mid-frame landing on the chip's own dots; blargg's PPU, sprite hit, sprite overflow and picture programs pass and the 240p Test Suite's patterns match their derivation from the suite's source; [where the documents disagree](docs/ppu-behavior.md); the 2C07 lands with the PAL variants |
| [Palette decoder](docs/palette-decoder.md) | **complete for NTSC** — the built-in table decoded from the 2C02's measured output levels, a `.pal` table of 64 or 512 entries of the host's own, a picture decoded into the host's buffer, the two palette files under `palettes/`; the PAL table lands with the PAL variants |
| [APU](docs/apu.md) | **complete** — the frame counter with its interrupt on the CPU's IRQ line, the length counters, the status register, the pulse, triangle and noise channels, the DMC with its sample fetch through the DMA unit, the mixer, the NES's or the Famicom's output filters with the seam a board's sound enters the mixer by, and the samples a host drains at the rate it names; blargg's APU, DMC and mixer test programs pass; [where the documents disagree](docs/apu-behavior.md) |
| [Boards](docs/boards.md) | **complete for Tier 1** — [the cartridge as a value](docs/nes-cartridge.md), the pin-level board boundary presented every cycle, NROM, MMC1, UxROM, CNROM, MMC3 with its TxSROM, TQROM and four-screen boards, MMC6, AxROM, MMC2, MMC4, Color Dreams, CPROM, BNROM, GxROM and NES-EVENT; blargg's MMC3 programs and Bregalad's MMC1 program pass; [where the documents disagree](docs/boards-behavior.md); the boards with expansion audio and the major Japanese boards are next |
| Peripherals | **not started** |
| [Player](tools/player/README.md) | **complete** — a cartridge in a window at an integer scale, the picture through the palette decoder, the run held to the display or paced to the console, the sound on the default playback device, the keyboard and gamepads on the two ports through a [controller mapping](docs/pad-config.md) with the reset chord, and a cartridge's battery save kept [where your files go](docs/user-files.md) |
| PAL and Dendy variants | **not started** |

## Getting started

### Building

Requires a C++20 toolchain and CMake 3.24 or later. A build is optimized by default.

```
cmake -B build
cmake --build build
ctest --test-dir build
```

The player builds on SDL3, a submodule at `third_party/sdl`. Clone with it, or fetch it into a
clone you have; `-DNEASANT_BUILD_PLAYER=OFF` builds everything else without it:

```
git clone --recurse-submodules <repository>
git submodule update --init third_party/sdl
```

### The tools

The build also makes the command-line tools. `nes_render` runs a cartridge from power-on and
writes its sound as a WAV file; `nes_picture` runs one and writes the picture its PPU finishes on a
given frame as a BMP file, through the palette decoder:

```
build/tools/render/nes_render game.nes --seconds 30 -o game.wav
build/tools/picture/nes_picture game.nes --frames 300 -o game.bmp
```

`nes_player` runs one in a window, with its sound and your keyboard or gamepad
([the player](tools/player/README.md)):

```
build/tools/player/nes_player game.nes
```

[tools/README.md](tools/README.md) lists the tools and the libraries behind them.

### Embedding the library

Vendor the repository (a git submodule works) and link the library target. The test suite and
the tools are off when the library is built inside a parent project.

```cmake
add_subdirectory(neasant)
target_link_libraries(your_target PRIVATE neasant::neasant)
```

The palette decoder is its own target, `neasant::palette`, linked by a host that wants colour.

### The test data

Third-party reference data is never vendored; the tests that use it register and skip, with a
visible reason, until they are pointed at a local copy.

| Option | Points at |
|---|---|
| `NEASANT_NES6502_VECTORS` | the SingleStepTests `65x02/nes6502/v1` directory |
| `NEASANT_NES_TEST_ROMS` | a clone of `christopherpow/nes-test-roms`, the self-checking NES test programs |

```
cmake -B build -DNEASANT_NES6502_VECTORS=/path/to/65x02/nes6502/v1 \
               -DNEASANT_NES_TEST_ROMS=/path/to/nes-test-roms
```

`NEASANT_BUILD_TESTS` turns the suite on or off explicitly, and `NEASANT_BUILD_TOOLS` the
command-line tools; the tools' libraries build with the suite, which links them.

## Documentation

[docs/README.md](docs/README.md) indexes every page. A page per component is added as the
component lands.

## License

MIT — see [LICENSE](LICENSE).
