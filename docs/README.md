# Neasant documentation

These pages describe what is built and how to use it. Every value in them is derived from public
hardware documentation and validated against it. Where the published documentation is incomplete,
ambiguous or wrong, a `*-behavior.md` page beside the component's page records what the hardware
does instead and the measurement that settles each case.

The [project README](../README.md) carries the status table — what is built, what is partial,
and what is unstarted.

## Pages

One row per page; each page lands with its component:

| Page | Covers |
|---|---|
| [6502-cpu.md](6502-cpu.md) | The 2A03's CPU core — its bus and state, stepping it a cycle or an instruction at a time, where every cycle of every addressing mode goes, the interrupt, reset and halt sequences, the unofficial opcodes, and the vector suite |
| [nes-machine.md](nes-machine.md) | The NES machine around the core — building it from a config value, the memory map and open bus, where the APU meets the console and the frames a host drains, stepping it by the cycle or by a master-cycle budget, the reset line, the clock, the controller ports, OAM DMA and the DMC's fetch, the bus, save and frame observers, snapshot and restore, and the test programs it runs |
| [nes-cartridge.md](nes-cartridge.md) | The cartridge as a value — the iNES and NES 2.0 headers byte by byte, the cartridge built from an image with a host's overrides and its submapper, the pins a board sees, and the board registry |
| [boards.md](boards.md) | The boards — how the console reaches a board every cycle, the submapper and what an iNES header builds, bus conflicts, and each board built: NROM, MMC1, UxROM, CNROM, MMC3 with TxSROM, TQROM, four screens and the MMC6, AxROM, MMC2 and MMC4, Color Dreams, CPROM, BNROM, GxROM and NES-EVENT, each with its registers, where an address lands and an example; every refusal, the test programs they pass, gotchas, what remains open |
| [boards-behavior.md](boards-behavior.md) | Boards behavior and provenance — the cases where the published documentation is silent or at odds with itself, each with the documents' own words and what settles it, and what remains open |
| [ppu.md](ppu.md) | The PPU's register file and picture — the eight ports with their latches and side effects, the I/O bus and its decay, the scroll file, the chip's address space and the palette, the pins as the board sees them, the frame counter with its flag and odd-frame skip, the background's accesses, scroll and shift registers, the sprites' evaluation, output units and multiplexer, the picture and what a dot holds, the ports written while the chip renders and the rows of OAM with their decay, the NMI output and the $2002 race, the warm-up, power-on and reset, and the test programs it passes |
| [ppu-behavior.md](ppu-behavior.md) | PPU behavior and provenance — the cases where the published documentation is silent or at odds with itself, each with the documents' own words, the readings of the simulation beside them and what settles it, and what remains open |
| [palette-decoder.md](palette-decoder.md) | The palette decoder — a dot's entry and emphasis into a colour: building a palette from the built-in NTSC table or a host's 64- or 512-entry `.pal` table, decoding a picture into a host's buffer, the table's derivation from the 2C02's measured output levels, a 64-entry table's other masks derived through the signal, what the signal carries beyond the table, and the two shipped palette files |
| [apu.md](apu.md) | The APU over a state value — the registers, the frame counter with its two sequences and its interrupt, the status register, the length counters, envelopes and sweeps, the pulse, triangle and noise channels, the DMC with its sample fetch, the mixer, the console's output filters and the decimator, power-on and reset, and the test programs it passes |
| [apu-behavior.md](apu-behavior.md) | APU behavior and provenance — the cases where the published documentation is silent or at odds with itself, each with the documents' own words and what settles it, and what remains open |
| [pad-config.md](pad-config.md) | The player's controller mapping, a `.nespad` file — the keyboard and the gamepad read by where a pad's buttons sit, a family's own section, the two ports, the reset chord, what a file is refused for, the library behind it, and the form's stability |
| [user-files.md](user-files.md) | Where the player keeps your files — the directory the platform names, your controller mapping, a cartridge's battery-backed save as `saves/<cartridge>.sav`, `NEASANT_USER_FILES`, and the store in code |

## Reading these pages

Each page opens with what its subject is and what it is for, then the surface, then worked
examples, then the gotchas worth knowing before they cost an afternoon. A page describes what the
code does now; where a subject is modelled in part, the page says so in place.
