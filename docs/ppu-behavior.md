# PPU behavior and provenance

A reference for the parts of the 2C02 where the published hardware documentation is
incomplete, ambiguous or at odds with itself, and for what settles each case.

[`ppu.md`](ppu.md) is the usage guide: what the chip's surface is and how to drive it. This
page is the evidence behind it. Every claim below names its source, and where two sources
disagree it names the disagreement and what decided it.

## Contents

- [The evidentiary standard](#the-evidentiary-standard)
- [Sources](#sources)
- [The frame and the flag](#the-frame-and-the-flag)
  - [The $2002 race is the "PPU frame timing" page's under alignment 0, and derived under the others](#the-2002-race-is-the-ppu-frame-timing-pages-under-alignment-0-and-derived-under-the-others)
  - [The NMI is suppressed on the two dots the "PPU frame timing" page gives, and on one under the other alignments](#the-nmi-is-suppressed-on-the-two-dots-the-ppu-frame-timing-page-gives-and-on-one-under-the-other-alignments)
  - [A $2001 write reaches the frame counter on the third dot after its access](#a-2001-write-reaches-the-frame-counter-on-the-third-dot-after-its-access)
  - [The warm-up window closes at the first pre-render line's dot 1](#the-warm-up-window-closes-at-the-first-pre-render-lines-dot-1)
  - [The video output runs four dots behind the counter](#the-video-output-runs-four-dots-behind-the-counter)
- [The ports](#the-ports)
  - [The I/O bus decays in about 21 ms, one count for every bit](#the-io-bus-decays-in-about-21-ms-one-count-for-every-bit)
  - [A $2007 access is made three and five dots after the CPU's cycle, and two on adjacent cycles meet](#a-2007-access-is-made-three-and-five-dots-after-the-cpus-cycle-and-two-on-adjacent-cycles-meet)
  - [The second of two adjacent $2007 reads answers the buffer as it stood](#the-second-of-two-adjacent-2007-reads-answers-the-buffer-as-it-stood)
  - [The second $2006 write loads v on the third dot after its access, and a load that meets a step leaves the AND](#the-second-2006-write-loads-v-on-the-third-dot-after-its-access-and-a-load-that-meets-a-step-leaves-the-and)
  - [A $2007 access while the chip renders makes no access and steps coarse X and Y together](#a-2007-access-while-the-chip-renders-makes-no-access-and-steps-coarse-x-and-y-together)
  - [A $2004 write while the chip renders lands the OAM bus's byte three dots on](#a-2004-write-while-the-chip-renders-lands-the-oam-buss-byte-three-dots-on)
  - [A $2003 write leaves OAM as it is](#a-2003-write-leaves-oam-as-it-is)
- [The picture's readers of $2001](#the-pictures-readers-of-2001)
  - [Greyscale reaches the picture on the second dot after the write's access](#greyscale-reaches-the-picture-on-the-second-dot-after-the-writes-access)
  - [The emphasis bits, the layers' bits and the rendering bits each read the register on their own dot](#the-emphasis-bits-the-layers-bits-and-the-rendering-bits-each-read-the-register-on-their-own-dot)
- [The background](#the-background)
  - [Dot 0 drives an address with its strobe, and address line 13 rises 43 times a picture line](#dot-0-drives-an-address-with-its-strobe-and-address-line-13-rises-43-times-a-picture-line)
  - [v moves after the latch captures the low byte and before the high six lines and a read](#v-moves-after-the-latch-captures-the-low-byte-and-before-the-high-six-lines-and-a-read)
  - [The attribute byte's two bits are selected as the byte is read](#the-attribute-bytes-two-bits-are-selected-as-the-byte-is-read)
- [The sprites](#the-sprites)
  - [The pre-render line's sprite fetches take 261 for the line, and the units load as for a line of −1](#the-pre-render-lines-sprite-fetches-take-261-for-the-line-and-the-units-load-as-for-a-line-of-1)
  - [The 2C02G's row copy is on the pre-render line's dot 0, into the pointer's row, and none on dot 65](#the-2c02gs-row-copy-is-on-the-pre-render-lines-dot-0-into-the-pointers-row-and-none-on-dot-65)
  - [The evaluation copies nothing after it passes sprite 63](#the-evaluation-copies-nothing-after-it-passes-sprite-63)
  - [The overflow flag is set on the even dot the ninth sprite's Y is acted on](#the-overflow-flag-is-set-on-the-even-dot-the-ninth-sprites-y-is-acted-on)
  - [Rendering turned off inside a line switches the chip's address into OAM, and copies a row under two alignments](#rendering-turned-off-inside-a-line-switches-the-chips-address-into-oam-and-copies-a-row-under-two-alignments)
  - [Rendering turned on inside a line copies no row](#rendering-turned-on-inside-a-line-copies-no-row)
  - [OAM decays only as the config says, to zeros](#oam-decays-only-as-the-config-says-to-zeros)
- [Power-on and reset](#power-on-and-reset)
  - [The vertical-blank flag is clear at power-on by default](#the-vertical-blank-flag-is-clear-at-power-on-by-default)
  - [The sprite flags, the OAM address and v survive the reset line](#the-sprite-flags-the-oam-address-and-v-survive-the-reset-line)
- [What remains open](#what-remains-open)
- [How a contested claim gets settled here](#how-a-contested-claim-gets-settled-here)

## The evidentiary standard

Four kinds of source appear here, and they do different work:

- **The documents** say what the 2C02 does: the NESdev wiki's pages and Brad Taylor's 2C02
  technical reference. Every rule in the code cites one.
- **Published measurements** say what a console did, dot by dot: the tables blargg's
  `ppu_vbl_nmi` readme prints for each of its programs, the second row his `02-vbl_set_time`
  gives "after some resets", the positions his `nmi_sync` readme gives for its greyscale line,
  the four patterns his `oam_read` readme shows and the one alignment his `oam_stress` readme
  passes on, the four outputs his `double_2007_read` lists in its source, and the cases
  Fiskbit's `oam_flicker_test` readme describes. A measurement is a document for this purpose.
- **The test programs** pass or fail on the machine. A program is evidence that a console
  behaved some way when its author ran it; it does not say why, so a program is never the
  rule itself. Where two documents disagree, the reading under which the programs pass is
  taken, and the pair is recorded here.
- **Visual 2C02**, the transistor-level simulation of the 2C02 made from photographs of the
  die, is read as an instrument: a trace of named nodes, half a master cycle at a time, for a
  question the documents leave open. Where a reading and a program written against a console
  disagree, the program's figure is taken and both are recorded.

Three kinds of claim follow from them:

- **Documented and corroborated.** A document states it, and a measurement or a program
  agrees.
- **Contested.** Two sources disagree, or one is silent where another speaks. Each such case
  names both, and what decided it.
- **Open.** No source here settles it. The chip's choice is stated as a choice, with what
  would settle it, under [What remains open](#what-remains-open).

Every claim here rests on a public document, a published measurement, a test program with
its own description, or a reading of the simulation. The chip is built from those and from
no other implementation's source.

## Sources

| Source | Role |
|---|---|
| NESdev wiki, "PPU registers", "PPU scrolling", "PPU rendering" with its frame timing diagram, "PPU OAM", "PPU sprite evaluation", "PPU sprite priority", "PPU palettes", "PPU pinout" and "PPU memory map" | Primary. The ports, the scroll file, the frame's dots, the background, the sprites, the pins. |
| NESdev wiki, "PPU frame timing", "NMI" and "CPU pinout" | Primary for the vertical-blank flag, its race against a `$2002` read and the alignment of a CPU cycle's access against the dots. |
| NESdev wiki, "PPU power up state" | The chip at power-on and after reset. Its table marks the vertical-blank flag "often set" and the sprite flags unknown after reset. |
| NESdev wiki, "Errata" | The chip's documented faults in one list: the OAM rows copied and corrupted, the second `$2006` write's AND, the palette corruption, the `$2000` bit 0 race, the first `$2005` write's fine X. |
| NESdev wiki, "NTSC video" | The video output's delay and the scanline's regions; the decoder's measurement is [the decoder's page's](palette-decoder.md). |
| NESdev wiki, "Consistent frame synchronization" | What `nmi_sync`'s demo and `oam_flicker_test` rest on: how a program finds the dot. |
| Brad Taylor, NTSC 2C02 technical reference (2004) | Secondary; decisive once, on where the attribute byte's two bits are selected, and the second account of the output units' counters and of address line 13's count. |
| blargg's readmes: `ppu_vbl_nmi` with its tables, `vbl_nmi_timing`, `blargg_ppu_tests_2005.09.15b`, `oam_read`, `oam_stress`, `ppu_open_bus`, `sprite_hit_tests_2005.10.05`, `sprite_overflow_tests` and `nmi_sync`; the source of `double_2007_read` | Published measurements. The first says the console "often" starts in another alignment and fails some of them. |
| Fiskbit's `oam_flicker_test` readme | A published measurement of the console with rendering turned off at a chosen dot: the row corrupted, the OAM address kept and stepped, the toggle's delay against greyscale's, the decay. |
| lidnariq's `ppudecay` program, its source and its author's description | The I/O bus's decay measured on his NTSC NES. |
| The test programs | Pass and fail: blargg's `ppu_vbl_nmi`, `vbl_nmi_timing`, the 2005 PPU set, `ppu_open_bus`, `oam_read`, `oam_stress`, `sprite_hit_tests`, `sprite_overflow_tests`, `double_2007_read` and `dma_2007_read`; the picture programs `nmi_sync`'s `demo_ntsc`, `full_palette`, `full_palette_smooth`, `scanline` and `oam_flicker_test`, each measured against its own source. |
| Visual 2C02 | Instrument. It settles the `$2007` access's dots, the idle lines, dot 0's address strobe, the pre-render line's sprite fetch rows, the dots the ports land on while the chip renders, the OAM address's switch when rendering turns off and the pre-render line's row copy; the programs contradict it three times, on greyscale's dot, on the second adjacent read's byte and on rendering turned on inside a line. |

The blargg programs and the `scanline` program come from the `christopherpow/nes-test-roms`
repository at `https://github.com/christopherpow/nes-test-roms` with their readmes and sources.
Brad Taylor's reference is at `http://nesdev.org/2C02%20technical%20reference.TXT`. Fiskbit's
`oam_flicker_test` (2020) is published at `https://forums.nesdev.org/viewtopic.php?p=250170`
and is cited by its readme; lidnariq's `ppudecay` (2023, public domain) is published at
`https://forums.nesdev.org/viewtopic.php?t=24639` and is cited by its source and its author's
description. Quietust's Visual 2C02 is at `https://www.qmtpro.com/~nes/chipimages/visual2c02/`.

---

## The frame and the flag

### The $2002 race is the "PPU frame timing" page's under alignment 0, and derived under the others

Documented under one alignment; derived under three; one row measured.

A read of `$2002` answers the flag as the dots before its access left it, a set that lands
inside the access is lost for the frame, and the NMI line is sampled as the cycle ends. Under
alignment 0 the five outcomes of the "PPU frame timing" page fall out in order; under
alignments 1 to 3 a read loses the flag on two dots where alignment 0 loses it on one.

"PPU frame timing", VBL Flag Timing: "Reading one PPU clock before reads it as clear and never
sets the flag or generates NMI for that frame. Reading on the same PPU clock or one later reads
it as set, clears it, and suppresses the NMI for that frame. Reading two or more PPU clocks
before/after it's set behaves normally (reads flag's value, clears it, and doesn't affect NMI
operation)." Its CPU-PPU Clock Alignment: "The beginning of a CPU tick could be offset by 0-3
master clock ticks from the nearest following PPU tick. The results below only cover one
particular set of alignments, namely the one which gives the fewest number of special cases,
where a read will see a change to a flag if and only if it starts at or after the PPU tick
where the flag changes. (Other alignments might cause the change to be visible 1 PPU tick
earlier or later …)." "NMI", Race condition: "If 1 and 3 happen simultaneously, PPUSTATUS bit 7 is
read as false, and vblank_flag is set to false anyway." "CPU pinout", M2: the duty cycle of
15/24, which puts the access in the cycle's second half.

The machine's cycle holds three dots, the access falls at master cycle 5 of the twelve, and the
dots fall at the alignment and every four master cycles after it; the five positions of the set
against the read give the page's five outcomes under alignment 0 and no other alignment gives
them, since alignment 0 alone puts one dot boundary inside the access ([the PPU page's
table](ppu.md#the-2002-race)). The other alignments' columns follow from the page's sentence on
the offset and from M2's duty and are derived, not measured, except one row:
`02-vbl_set_time`'s readme prints "03 - V ; after some resets this is - -", and the machine
prints `03 - -` under each of alignments 1, 2 and 3. `ppu_vbl_nmi`'s readme: "Note that often
the NES starts up with a different value in the clock divider, causing PPU timing to be
slightly different and fail some of the tests." The chip's alignment is `NesConfig::alignment`,
0 by default.

*Corroborated by* `ppu_vbl_nmi`'s `02-vbl_set_time`, `03-vbl_clear_time` and `05-nmi_timing`
and `vbl_nmi_timing`'s `2.vbl_timing`, `4.vbl_clear_timing` and `7.nmi_timing` under alignment
0, and by `02-vbl_set_time`'s second row under the other three.

### The NMI is suppressed on the two dots the "PPU frame timing" page gives, and on one under the other alignments

Contested between two pages; programs settle it under alignment 0.

A read of `$2002` on the dot the flag sets or the dot after it answers the flag set and
suppresses the frame's NMI; a read one dot before it loses the flag and the NMI with it.
Under alignments 1 to 3 one dot suppresses.

"PPU frame timing", VBL Flag Timing: "Reading on the same PPU clock or one later reads it as
set, clears it, and suppresses the NMI for that frame." "PPU registers", Vblank flag: "Reading
the flag on the dot before it is set (scanling 241, dot 0) causes it to read as 0 and be
cleared" and "NMI is also suppressed when this occurs, and may even be suppressed by reads
landing on the following dot or two." The two widths differ by a dot.

`06-suppression`'s table (`- -` at its row 04, `V -` at 05 and 06, `V N` from 07) and
`5.nmi_suppression` measure the frame-timing page's two dots on the console, and the chip gives
them under alignment 0 with no rule for suppression at all: the CPU samples the NMI line as the
cycle ends, after the access, so a line the read pulled back up inside the cycle is not seen.
Under the other alignments the same mechanism suppresses on one dot, derived as [case 1](#the-2002-race-is-the-ppu-frame-timing-pages-under-alignment-0-and-derived-under-the-others)'s
columns are.

*Corroborated by* `06-suppression` and `5.nmi_suppression`.

### A $2001 write reaches the frame counter on the third dot after its access

Documented as a range; a program fixes the dot; the simulation agrees under every alignment.

The odd frame's skip, the fetches, the evaluation and the output units read a write to `$2001`
from the third dot after the write's access, under every alignment. Until then they read the
two rendering bits as they stood before the write.

"PPU registers", PPUMASK, Rendering control: "Toggling rendering takes effect approximately 3-4
dots after the write. This delay is required by Battletoads to avoid a crash."

`10-even_odd_timing`'s four results, `08 08 09 07`, say the console's skip followed a write at
its `n = 4` and not at `n = 5`; on the machine the two writes' accesses fall 11 and 7 master
cycles before the tick that leaves dot 339, so exactly one count meets the boundary: the first
dot after the access and the second still read the old bits and the third reads the write, 16
master cycles after the write's cycle begins under alignment 0, the page's "3-4 dots". Visual
2C02, a `$2001` write with its select in each of dots 334 to 340 of an odd frame's pre-render
line at each of four half-steps, rendering turned on or off: the skip reads the write on the
third dot after the access under every alignment. On the chip: `maskBefore` and `maskLag`, a
count of 3.

*Corroborated by* `10-even_odd_timing` and the reading.

### The warm-up window closes at the first pre-render line's dot 1

Documented; the page's figure is approximate and the chip's is the dot's.

Writes to `$2000`, `$2001`, `$2005` and `$2006` land nothing until dot 1 of scanline 261 of
the first frame after power-on or reset, which from power-on is machine cycle 29 667, 29 660
cycles after the reset sequence ends.

"PPU power up state": writes to those registers "are ignored if earlier than ~29658 CPU clocks
after reset"; "There is an internal reset signal that clears PPUCTRL, PPUMASK, PPUSCROLL,
PPUADDR, the PPUSCROLL/PPUADDR latch, and the PPUDATA read buffer. … This reset signal is set
on reset and cleared at the end of VBlank, by the same signal that clears the VBlank, sprite 0,
and overflow flags."; "It is known that after power and reset, it is as if the APU's $4017 were
written 10 clocks before the first code starts executing. This delay is probably the same
source of the 9 clock difference in the times for PPU writes being ignored."

The chip opens the window at power-on and at reset and closes it on the dot the page names, dot
1 of the pre-render line, so the count from the first instruction is the dot's position less
the reset sequence's seven cycles, 29 660, the page's figure plus the nine it accounts for. On
the chip: `warmingUp`.

*Corroborated by* every program of `ppu_vbl_nmi` and `vbl_nmi_timing`, which wait through the
window before their measurements.

### The video output runs four dots behind the counter

Contested between two pages; the simulation settles it.

Position `x` of a line is driven on dot `x + 4` of its scanline: a line's 256 positions take
dots 4 to 259.

"PPU rendering", Cycles 1-256: "Sprite 0 hit acts as if the image starts at cycle 2 (which is
the same cycle that the shifters shift for the first time), so the sprite 0 flag will be raised
at this point at the earliest. Actual pixel output is delayed further due to internal render
pipelining, and the first pixel is output during cycle 4."; its frame timing diagram's notes:
"Setting sprite 0 hit has a 2-dot delay, while actual pixel output has a 4-dot delay". "NTSC
video", Scanline Timing: "The video output of the PPU is delayed by 1 pixel clock" and its
table's start times "relative to cycle 0, taking into account the delay", which puts the
picture's first position on dot 1.

Visual 2C02, tile 0 with its first pixel alone set and every half-step logged, drives the video
output for position x on dot x + 4. The two "PPU rendering" statements agree with each other
and with the reading; the "NTSC video" table counts from another point and is not reconciled by
any document here. On the chip: `pixelPipeline`, two entries between the selection on dot `x +
2` and the output.

*Settled by* the reading, for "PPU rendering".

## The ports

### The I/O bus decays in about 21 ms, one count for every bit

Documented as a range; a program's author measured one console; the chip takes his figure.

Each bit of the I/O bus holds for `NesConfig::ppuOpenBusDecay` master cycles after the access
that drove it, 460 800 by default, about 21 ms, and then reads 0.

"PPU registers", MMIO registers: "At least one bit in this value decays after 3ms to 30ms,
faster when the PPU is warm." lidnariq's `ppudecay`, its author's description: "My NTSC NES
starts with fastest raw counts around 0xA00 (21ms) and as it warms up speeds up to 0x900
(19ms)."; the program writes a value to `$2002` and polls `$2000` every fifteen CPU cycles
until the byte changes, and `$A00` polls are 38 400 CPU cycles. `ppu_open_bus`'s readme gives
"about 600 milliseconds" for the whole byte and allows "some decay sooner"; its tests wait one
second for a decay or read a bit within a few cycles of driving it, so none needs a bit to
outlast 21 ms.

The page's range and the program's figure agree on the order, and the one figure measured with
its method is the default; a page or a program that gives which value a decayed bit takes, or
how the time differs from bit to bit, is not here, so the chip ages every bit by one count and
a decayed bit reads 0. On the chip: `ioLatchDecay`, one count a bit.

*Taken from* `ppudecay`'s reading; the per-bit spread is [open](#what-remains-open).

### A $2007 access is made three and five dots after the CPU's cycle, and two on adjacent cycles meet

The documents are silent on the dots; the simulation settles them.

The chip takes a `$2007` access in the dot under way and drives its address, with the address
latch's strobe, on the third dot after it and the read or write strobe on the fifth, when the
buffer loads or the byte lands and `v` steps. A select that falls in a dot's last master cycle
counts for the next dot, so under alignment 1 each count is one more. Two reads, or two
writes, on adjacent CPU cycles meet: the first's strobe moves a dot early and the second
follows its own cycle, and under alignment 2 the second is dropped. A read and a write keep
their own dots.

"PPU registers", The PPUDATA read buffer: "PPU bus reads are too slow and cannot complete in
time to service the CPU read." Brad Taylor's reference: the chip fetches "at the PPU's earliest
convenience (according to PPU read cycle timings)". "DMA", Register conflicts: `$2007` reads on
adjacent cycles "may have unexpected behavior". None gives a dot.

Visual 2C02, a read or a write with its select falling at each of the 24 half-steps of a dot:
the address latch's strobe high through the third dot after the select's, the read strobe low
through the fifth with the data on the low eight lines, the write strobe from the fourth's
second half to the fifth's first, `v` stepping in the fifth's second half; a select in the
dot's last master cycle counting for the next dot; two reads with the second's select in the
first's address dot bringing the first's strobe a dot early and the second following its own
select by three and five dots, and the second making no access when its select falls in that
dot's third master cycle, the offset alignment 2 puts it at. On the chip: `dataAccess`, two
slots, with `PpuInputs::accessCycle` naming the dot's master cycle the access fell on.

*Settled by* the reading; corroborated by `double_2007_read`'s and `dma_2007_read`'s CRCs ([case 8](#the-second-of-two-adjacent-2007-reads-answers-the-buffer-as-it-stood)).

### The second of two adjacent $2007 reads answers the buffer as it stood

Contested between the simulation and a program's four console outputs; the program.

The second of two `$2007` reads on adjacent CPU cycles answers the read buffer as it stood
before either, whether the second's access is made or dropped.

`double_2007_read`'s source lists four outputs for its second test, one per alignment on its
author's console: `22 44 55 66 77` (CRC `85CFD627`), `22 33 44 55 66` (`F018C287`), `02 44 55
66 77` (`440EF923`) and `32 44 55 66 77` (`E52F41A5`); the first byte is the second adjacent
read's, and in three of the four both reads were made and in one the second was dropped. Visual
2C02 has the first access's byte on the CPU's data bus for the second read at every offset but
the dropped one, a byte the console never shows.

The chip's digital rule gives the two first bytes the console shows as data, `22` under the
made and the dropped case, so the machine prints `85CFD627` under alignments 0, 1 and 3 and
`F018C287` under 2, and the program accepts both; the console's `02` is the address's low byte,
which the lines carry during the first access's address dot, and its `32` is `$33` with bit 0
still `$22`'s, a byte caught as the lines settle, and the chip, which resolves a dot whole,
does not carry either. `dma_2007_read` follows: its halt, dummy and alignment cycles are three
reads three dots apart, so under alignments 0, 1 and 3 all are made and it prints `5E3DF9C4`,
and under alignment 2 the second is dropped and it prints `159A7A8F`, the two CRCs its source
lists.

*Taken from* the program's outputs; which alignment prints which on a console is
[open](#what-remains-open).

### The second $2006 write loads v on the third dot after its access, and a load that meets a step leaves the AND

Documented twice with two figures; the simulation settles the dot, and both pages are met.

`v` takes `t` in the second half of the third dot after the second `$2006` write's access,
after that dot's own move of `v`. Where that dot steps coarse X, the horizontal component of
both `v` and `t` becomes the AND of the stepped `v` and `t`; where it steps Y, on dot 256,
the vertical component; on dot 257 and dots 280–304 of the pre-render line `v` takes the
whole of `t`. Outside rendering `v` holds `t` from the third dot.

"PPU scrolling", $2006 second write: "(wait 1 to 1.5 dots after the write completes)".
"Errata", PPU-internal bus conflicts: "the t->v copy occurs about 3 dots after the register
write begins", and "If v is updated both from a horizontal or vertical increment and from t at
the same time, the incremented component(s) of both t and v are set to the bitwise AND of the
two sources." "PPU registers", Bus conflict: "at most one axis of scrolling will be set to the
bitwise AND of the written value and the current value."

Visual 2C02, the second write with its select in dot 100 at every odd half-step and in dots 101
to 106 and 253 to 255: the load in the second half of the third dot after the select's under
every alignment, which is one to one and a half dots after the CPU's cycle ends and about three
after it begins, both pages' figures; on dot 104, a step dot, `v` `$404E` stepped to `$404F`
and `t` `$24A3` both read `$20A3`; on dot 256 both components AND; on dot 257 `v` is `t` whole.
On the chip: `addressLoadLag`, a count of 3.

*Settled by* the reading.

### A $2007 access while the chip renders makes no access and steps coarse X and Y together

Documented for the step; the simulation settles the access and leaves the write's address open.

A `$2007` read or write while the chip renders drives no address and no strobe of its own,
leaves the read buffer as it was, and on its strobe dot steps coarse X and Y together, once,
a step the dot makes itself not doubled; a write lands nothing.

"PPU scrolling", $2007 reads and writes: during rendering an access "will update v in an odd
way, triggering a coarse X increment and a Y increment simultaneously (with normal wrapping
behavior)", and "If the $2007 access happens to coincide with a standard VRAM address increment
(either horizontal or vertical), it will presumably not double-increment the relevant counter."
"PPU registers", PPUDATA: an access during rendering "will cause graphical glitches, and if
writing, write to an unpredictable address in VRAM."

Visual 2C02, a read with its select in dot 100 or 101 of a rendered line with the nametable
holding `$40 + i` at `$2000 + i`: no address strobe and no read strobe of the read's own, the
buffer unchanged, `v` stepped by the fetch to `$404F` on dot 104 and by the access to `$5050`
on dot 105; a strobe on a step dot steps once. A write pulls the write strobe low with an
address mixed from the fetch's and `v`'s and a byte that is not the register's; the chip lands
nothing there. On the chip: `dataAccess` with the line rendering.

*Settled by* the reading for the read; the write's address is [open](#what-remains-open).

### A $2004 write while the chip renders lands the OAM bus's byte three dots on

Documented as a step and no byte; the simulation settles the byte, the dot and the step.

A `$2004` write while the chip renders lands on the third dot after its access, the fourth
under alignment 1, as the byte on the chip's OAM bus: on an odd dot of the evaluation the byte
the dot before read is written at the OAM address in place of the dot's read, and the address
steps as the evaluation would have stepped it, four, or one inside a copy; on an odd dot of
the clear `$FF` at the address and a step of four; on an even dot and on dots 257–320 nothing;
on dots 321–340 and the pre-render line's dots 1–256 a step of four and nothing written.

"PPU registers", OAMDATA: "Writes to OAMDATA during rendering (on the pre-render line and the
visible lines 0–239, provided either sprite or background rendering is enabled) do not modify
values in OAM, but do perform a glitchy increment of OAMADDR, bumping only the high 6 bits",
and "For emulation purposes, it is probably best to completely ignore writes during rendering."

Visual 2C02, a write with its select in each of dots 30, 31, 70, 71, 100, 101, 150, 268, 330
and 331 at the half-steps logged, OAM dumped at dot 64 and after the run: the landing on the
third dot, the byte and the step as stated (`$22` stepped to `$23` inside a copy). The page's
step is built as the reading has it and the byte the reading shows is written; the page's
advice to ignore the write is not followed. On the chip: `oamWriteLag`, a count of 3 plus one
at `accessCycle` 0.

*Settled by* the reading.

### A $2003 write leaves OAM as it is

Documented as a corruption without its bytes; the simulation gives one pattern and the
console's programs another; the chip builds neither.

A write to `$2003` sets the OAM address and changes no byte of OAM.

"PPU registers", OAMADDR precautions: "On the 2C02G, writes to OAMADDR corrupt OAM. The exact
corruption isn't fully described, but this usually seems to copy sprites 8 and 9 (address $20)
over the 8-byte row at the target address." "Errata", OAM: "Writing to OAMADDR ($2003) while it
is in use will change the OAM1 address mid-access on some CPU/PPU alignments because writes to
this register are not synchronized"; "This corruption typically copies the entire old row to
the new row, but may instead cause analog corruption of the new row depending on the timing of
the address change."; the register "is also affected by the PPU early write glitch", so
"writing once can corrupt 2 rows." `oam_read`'s readme shows four patterns its author's console
gives "at random after power/reset"; `oam_stress`'s: "On an NTSC NES, this passes only for one
of the four random PPU-CPU synchronizations at power/reset." Visual 2C02: a write in the
vertical blank copies the old address's row over the new address's row under alignments 1 and 2
and not under 0 and 3; a write inside a line's evaluation copies under every alignment; the
early-write glitch is not in the simulation.

Nothing settles it. The simulator's pattern is not among `oam_read`'s four and does not give
`oam_stress` one passing alignment, and no document states which bytes change on which
alignment, so the chip changes none and both programs pass under all four alignments where the
console passes under one.

*Open*: recorded, not built.

## The picture's readers of $2001

### Greyscale reaches the picture on the second dot after the write's access

Contested between a program's console and the simulation; the program's figure.

The picture reads `$2001` bit 0 from the second dot after a write's access, under every
alignment.

`nmi_sync`'s readme, a published measurement of its author's console: the demo's timed `$2001`
write "will occur at y=121 x=80" and on the frame of the other parity "one pixel LATER (x=81 in
the example)", and the picture's greyscale line begins there against the reference sprites the
demo draws above and below it. Visual 2C02, greyscale alone switched on at dot 100 and off at
dot 150 of a rendered line at each half-step: the greyscale gate follows its register by one
dot. `oam_flicker_test`'s readme corroborates the order, not the dot: "Greyscale does not have
this delay", the rendering toggle's delay being a couple of dots.

With the write's dot derived from the demo's source and the machine's alignment, the line
begins at position 80 on even-parity pictures and 81 on odd when greyscale is read from the
second dot after the access, and a position earlier from the first; the chip takes the
console's figure. On the chip: `greyBefore` and `greyLag`, the count `kGreyLagDots` 2 in
`ppu.cpp`.

*Taken from* `demo_ntsc`; [open](#what-remains-open) until the demo's own write is read on the
simulation or the demo is run on another console.

### The emphasis bits, the layers' bits and the rendering bits each read the register on their own dot

Documented as one range; the simulation settles each reader.

The picture reads the emphasis bits from the third dot after a `$2001` write's access; the
two layers' bits and their left-column bits from the second, the third under alignment 1; the
rendering bits' choice between the multiplexer's pixel and the backdrop or `v`'s entry from
the fourth when the write turns rendering off, the fifth under alignment 1, and the fifth when
it turns rendering on, the sixth under alignments 1 to 3. The frame counter, the fetches, the
evaluation and the output units read it from the third ([case 3](#a-2001-write-reaches-the-frame-counter-on-the-third-dot-after-its-access)).

"PPU registers", PPUMASK, Rendering control: "approximately 3-4 dots after the write".
`oam_flicker_test`'s readme: the rendering toggle's delay of a couple of dots.

Visual 2C02, with every pixel of tile 0 opaque so the last rendered position before the
backdrop shows: the emphasis output follows its register by three dots under every alignment;
the rendering signal changes as the select rises inside the second dot after the select's and
gates the pixel of the position selected on that dot in its second half when rendering goes
off, so the backdrop shows from the position numbered by the write's dot (one more under
alignment 1), and on the dot after when it comes on, so the pixel returns from the next
position (two on under alignments 1 to 3); bit 3 switched alone leaves and returns at the
position numbered by the write's dot (one more under alignment 1). The picture resolves
position `x` on dot `x + 4` and selects it on dot `x + 2`, which turns those positions into the
dots above. On the chip: `emphasisLag`, `layerLag` and `pictureMaskLag` with their "before"
copies, the counts `kEmphasisLagDots` 3, `kLayerLagDots` 2, `kPictureOffLagDots` 4 and
`kPictureOnLagDots` 5, each one more under the alignment named.

*Settled by* the reading; corroborated by `scanline`, whose first area hides the background
from a timed write in every line, and by `oam_flicker_test`'s third case, greyscale showing two
positions before the grey.

## The background

### Dot 0 drives an address with its strobe, and address line 13 rises 43 times a picture line

Documented as an appearance; the simulation settles it, and Taylor's count is the pre-render
line's.

On dot 0 of scanlines 0 to 240, with rendering enabled, the chip drives the address of the
next low pattern fetch with the address latch's strobe and makes no read; on dot 0 of the
pre-render line the lines carry `v` and no strobe. A picture line has 171 address strobes and
43 rises of address line 13; the pre-render line 170 and, with `v`'s bit 13 set, 42.

"PPU rendering", Cycle 0: the value on the address bus during this dot "appears to be" the
address of the low background tile byte the chip fetches from dot 5; its frame timing diagram
marks dot 0 of scanlines 0 to 240 "BG lsbit address only" and leaves the pre-render line's dot
0 blank. Brad Taylor's reference, under the MMC3's scanline counter: 42 rises of address line
13 a scanline.

Visual 2C02, a rendered frame logged on lines 261, 0, 10, 239, 240 and 241: on line 10, 171
strobes and 43 rises, dot 0 driving the low pattern byte's address with the strobe and dot 1's
nametable fetch raising the line; on line 240, dot 0's strobe and then `v`; on the pre-render
line no strobe on dot 0, 170 strobes and 42 rises with `v`'s bit 13 set. Taylor's 42 is the
pre-render line's count when `v` points into the nametables, not a picture line's. On the chip:
`addressPins` and `addressLatch` on dot 0.

*Settled by* the reading.

### v moves after the latch captures the low byte and before the high six lines and a read

Documented for one dot; the chip applies the order to every dot.

On the first dot of an access the chip puts the low byte of the address in the console's
latch, then moves `v` if the dot moves it, then drives the high six lines from `v` as it then
stands; on the second dot the dot's move of `v` comes first and the read is made at the high
six bits as they then stand over the latched low eight.

"PPU rendering", Cycles 257-320: "The first garbage nametable fetch is a mix due to the PPU's
bus being multiplexed, where the lower eight bits reflect both increments of v that happen on
dot 256 but the upper six bits have already been reloaded."; its notes: "Reads come from an
address composed of the latched low 8 bits and the current high 6 bits."

Dot 257 is both the first dot of that fetch and the dot of the horizontal copy, so the sentence
fixes the order on a first dot, and the chip applies the same mechanism, lines that follow `v`
through the dot, to every dot. No document states the second dot's half; it differs from the
other order only when `t` or `v` is written between the two dots of an access on a dot that
moves `v`, a write inside dots 280–304 of the pre-render line.

*Documented* for the first dot; the second dot's order is [open](#what-remains-open).

### The attribute byte's two bits are selected as the byte is read

Contested between a page's drawing and the reference; the reference.

The two attribute bits of a tile are chosen from the fetched byte by bit 1 of coarse X and
bit 1 of coarse Y as `v` stands on the dot the byte is read, and the chosen pair is what the
reload later puts in the 1-bit latches.

"PPU rendering", Picture region, draws the selector between the fetched byte and the 1-bit
latches at the reload. Brad Taylor's reference, Playfield render pipeline details: "the palette
select data is selected from the fetched byte via a 2-bit 1-of-4 selector" as it is loaded into
the internal latches.

The reload's dot follows the tile's own step of coarse X, so the two bits must be chosen before
that step either way, and Taylor's is the statement that says when; the two differ only if bit
1 of coarse X or of coarse Y changes between the read and the reload other than by the chip's
own step. On the chip: `attributeLatch`, two bits.

*Settled by* the reference; the difference is [open](#what-remains-open).

## The sprites

### The pre-render line's sprite fetches take 261 for the line, and the units load as for a line of −1

Documented under two names; the simulation settles the pins and a program the loading.

On the pre-render line the addresses the sprite fetches drive carry the row 261 less the
slot's Y gives, flipped by the slot's attribute, and every output unit loads 0, as it would
for a line numbered −1.

"PPU rendering" names the line "Pre-render scanline (-1 or 261)" and has its sprite fetches use
"whatever data is currently in secondary OAM (e.g., the results from scanline 239's sprite
evaluation from the previous frame)". "PPU OAM": "Sprites are never displayed on the first line
of the picture." `07.screen_bottom`'s second test: a sprite at Y = 239 "should always miss".

Visual 2C02, a rendered frame with OAM written: the pre-render line's fetches drive
`$0FF1`/`$0FF9` for a slot of `$FF` bytes and `$0FF2`/`$0FFA` for a slot whose Y is `$F0`, the
rows 261 less Y, flipped; and against 261 the clear's `$FF` slots would be in range and show
tile `$FF` at position 255 of line 0 on every frame, and a sprite scanline 239 found, Y = 232
to 239, would be drawn on line 0, which the program denies. So the address takes the counter's
261 and the range test takes −1. On the chip: `spriteUnits` loaded by the range test at the
fetch.

*Settled by* the reading for the pins and by `07.screen_bottom` for the loading; whether the
chip's units load by that comparison or by another means the pins do not show
([open](#what-remains-open)).

### The 2C02G's row copy is on the pre-render line's dot 0, into the pointer's row, and none on dot 65

Contested between three pages; the simulation settles it for the "Errata" page.

On dot 0 of the pre-render line with rendering enabled, the eight bytes of the row the OAM
address is in replace the row the secondary pointer names: row 0 after a frame rendered whole,
and the row where rendering stopped otherwise. No row is copied at the start of a line's
evaluation.

"PPU sprite evaluation", Notes: "On the 2C02G and 2C02H, if the sprite address (OAMADDR, $2003)
is not zero, the process of starting sprite evaluation triggers an OAM hardware refresh bug
that causes the 8 bytes beginning at OAMADDR & $F8 to be copied and replace the first 8 bytes
of OAM." "PPU registers", OAMADDR precautions: "if OAMADDR is not less than eight when
rendering starts, the eight bytes starting at OAMADDR & 0xF8 are copied to the first eight
bytes of OAM". "Errata", OAM: on the C, E, G and H chips "the OAM1ADDR row is reliably copied
to the OAM2ADDR row on pre-render dot 0". The first two put the copy at the evaluation's start,
tick 65, and over OAM's first row; the third on the pre-render line's dot 0 and over the row
the secondary pointer names.

Visual 2C02, rendering turned off at a chosen dot and on again in the vertical blank, OAM
dumped around the next pre-render line's dot 0: the copy on dot 0 with rendering enabled, into
the pointer's row, the pointer 15 after rendering stopped on dot 30 and 3 after dot 262 and 0
after a frame rendered whole; and with one, seven, eight and nine sprites in range, no copy on
dot 65 of any line. The two other pages' statement is the dot-0 copy seen from a program that
leaves rendering off through a frame, the pointer at 0 and the copy landing on the first row.
On the chip: `secondaryAddress` as the chip's pointer through the line.

*Settled by* the reading, for the "Errata" page.

### The evaluation copies nothing after it passes sprite 63

Documented; a first reading seemed to contradict it and a second confirmed it.

After the evaluation's pointer wraps past sprite 63, each remaining even dot moves the pointer
a sprite and copies nothing into secondary OAM.

"PPU sprite evaluation", step 4: "Attempt (and fail) to copy OAM[n][0] into the next free slot
in secondary OAM, and increment n (repeat until HBLANK is reached)". A first reading of Visual
2C02, with OAM written on consecutive cycles, showed sprite 0 copied into the next free slot a
second time after the wrap.

A second reading, from a state with rendering off through the frame so the evaluation begins
with the pointer at 0, settles it: past sprite 63 the in-range signal rises for sprite 0 and
neither copy signal rises, writes to secondary OAM stay disabled and the pointer stays where it
was; the first reading's second copy was OAM row 4 holding row 0's bytes, which the rendering
start's row copy ([case 19](#the-2c02gs-row-copy-is-on-the-pre-render-lines-dot-0-into-the-pointers-row-and-none-on-dot-65)) had put there, found in range as sprite 8. On the chip:
`evaluationDone`.

*Corroborated by* the reading.

### The overflow flag is set on the even dot the ninth sprite's Y is acted on

Documented without the dot; a program bounds it to a CPU cycle or two.

The ninth sprite in range sets the overflow flag on the even dot that acts on its Y, 130 for
nine sprites from sprite 0 and 240 for nine that begin at sprite 55; the search then reads
the three bytes after it diagonally and the evaluation ends.

"PPU sprite evaluation", step 3a: "If the value is in range, set the sprite overflow flag in
$2002 and read the next 3 entries of OAM"; its odd and even cycles: "On odd cycles, data is
read from (primary) OAM; On even cycles, data is written to secondary OAM". `3.Timing`'s
source: "1873 and 1875 work reliably, 1872 and 1876 fail part of the time", a CPU cycle or two
inside which an odd and an even dot are one.

The even dot is where the page's step acts on the byte the odd dot read, and the two timings
the program does pin, derived and then measured, fall out: nine sprites from sprite 0 take 32
pairs for the first eight and the ninth's Y is acted on at dot 130; nine from sprite 55, or
sprites 0 to 7 and 63, reach the ninth at dot 240, and the program's two delays differ by 37
CPU cycles, 111 dots. What follows the ninth sprite's three bytes the page does not say; the
chip ends the evaluation there.

*Corroborated by* `3.Timing` and `4.Obscure`; the search's end is [open](#what-remains-open).

### Rendering turned off inside a line switches the chip's address into OAM, and copies a row under two alignments

Documented as a corruption on some alignments; the simulation gives the alignments, the dots
and the rows; a program corroborates the rows.

A `$2001` write that turns rendering off on a picture line or the pre-render line switches the
chip's address into OAM from the secondary pointer back to the OAM address as a dot ends: the
first dot after the write's access under alignment 0, the second under alignment 1, and inside
the second under alignments 2 and 3. Where the dot the switch lands on accesses secondary OAM,
the row the pointer names is copied over the row the OAM address is in. The switch takes the
clear's or the evaluation's step away from the second dot after the access and adds a step of
one under alignments 2 and 3, under alignment 1 after a write on an even dot, and under
alignment 0 after a write on an odd dot in place of the first dot's step. The address and the
pointer then keep their values until rendering runs again.

"Errata", OAM: "Turning rendering off while OAM2 is being accessed immediately changes to the
OAM1 address. On some alignments, this happens" mid-access and corrupts the row. "PPU sprite
evaluation", Rendering disable or enable during active scanline: "If rendering is disabled
during an active scanline before evaluation completes, a corruption of OAMADDR logic may cause
sprites to be lost during OAMDMA on the following frame." `oam_flicker_test`'s readme: one row
of two tiles flickering on the following frame, and the OAM address retained from rendering and
sometimes stepped by one.

Visual 2C02, rendering on from the vertical blank with OAM's rows distinct, a write of `$00`
with its select in each of dots 30, 100, 101, 280 and 330 of line 20 at four half-steps, OAM
dumped after: the OAM address `$48`, `$49`, `$49`, `$49` after dot 100 and `$49`, `$4C`, `$4D`,
`$4D` after dot 101 under alignments 0 to 3; the pointer 15, 16, 16, 16 after dot 30 and 13,
14, 14, 14 after dot 280; the rows copied: dot 30 under alignment 1 row 0 from row 15, dot 100
under alignment 1 row 9 from row 0, dot 101 under alignment 0 row 9 from row 0, dot 280 under
alignments 0 and 1 row 0 from rows 12 and 13, and none under alignments 2 and 3. A write on an
odd dot of the clear under alignment 0 is not among the readings and the chip adds no step
there. On the chip: `oamSwitchLag` and `oamSwitchCycle`.

*Settled by* the reading; corroborated by `oam_flicker_test`'s first two cases, the corrupted
row and the retained address.

### Rendering turned on inside a line copies no row

Contested between the simulation and a program's console; the program.

A `$2001` write that turns rendering on inside a line changes no byte of OAM.

Visual 2C02, rendering off from the start and `$1E` written with its select in a dot of line 20
at each half-step: the OAM address's row is copied over the pointer's row under alignments 0
and 1, on every dot read. blargg's `sprite_overflow_tests`, `5.Emulator`, which passes on the
console, turns rendering on at dot 35 of line 138 with the pointer at 7, and with that copy
built two of its nine sprites at Y = 230 move and its third test fails.

A program's result on a console stands against a reading: the chip makes no copy, and both
are recorded.

*Taken from* `5.Emulator`; [open](#what-remains-open) until `5.Emulator` or `oam_flicker_test`
is run on another console.

### OAM decays only as the config says, to zeros

Documented as a range with random bits; the chip takes a count from the config and zeros.

A row of OAM holds its eight bytes for `NesConfig::ppuOamDecay` master cycles after the chip
last accessed it, 0 by default, which holds every row for ever; a row whose count runs out
reads as zeros.

"PPU OAM", Dynamic RAM decay: the data "will quickly begin to decay into random bits if it is
not being refreshed"; "It will last at least as long as an NTSC vertical blank interval
(~1.3ms), but not much longer than this."; the decay is "more or less random, and with timing
that is sensitive to temperature or other environmental factors". "Errata", OAM: "Only the row
pointed to by OAMADDR ($2003) will persist, because the PPU accesses that address every dot."
`oam_flicker_test`'s readme, its fourth case: the decay with rendering and OAM DMA both off.

The page gives a range and a spread, so no figure is the default and the count is the host's;
the chip refreshes a row on every access the pages name, the evaluation's reads once a line
while rendering, the row at the OAM address on every dot while not, and a `$2004` read or
write, and zeros a row whose count runs out, since no document says which bits a decayed row
takes. `oam_flicker_test`'s fourth case runs on a machine built with 100 000 master cycles and
loses every row but the one at the address, as its readme describes. On the chip:
`oamRowDecay`, one count a row.

*Taken from* the pages' range; the figure and the bits are [open](#what-remains-open).

## Power-on and reset

### The vertical-blank flag is clear at power-on by default

Documented as random; the chip's default is a choice, and two cartridges show what the other
setting does.

`NesConfig::vblankAtPowerOn` sets the flag at power-on and is false by default.

"PPU power up state": "The VBL flag (PPUSTATUS bit 7) is random at power, and unchanged by
reset. It is next set around 27384, then around 57165."; its table marks PPUSTATUS's bit 7 at
power "often set"; its Best practice opens with `bit PPUSTATUS ; clear the VBL flag if it was
set at reset time` before its two waits.

The default rests on two cartridges: Donkey Kong and the `tvpassfail` program wait for the flag
twice without that clearing read, so with the flag set at power-on their first wait passes at
once and their second at the first vertical blank, and the writes to `$2000` and `$2006` they
make then land inside the warm-up window and are lost: a title on a field of zeros and a flat
grey picture. With the flag clear both waits end where the page's figures put them and both
pictures are the cartridges'. No document here says what the console shows on a power-on that
finds the flag set.

*Taken as* the default; the console's behaviour on a flag-set power-on is
[open](#what-remains-open).

### The sprite flags, the OAM address and v survive the reset line

Documented with unknowns; the chip keeps what the page does not clear.

The reset line clears `$2000`, `$2001`, `t`, `x`, the write toggle and the read buffer,
restarts the counter at dot 0 of scanline 0 of an even frame and reopens the warm-up window;
it keeps the vertical-blank flag, the sprite 0 hit and overflow flags, the OAM address, `v`,
the I/O bus and the three memories.

"PPU power up state", Initial Register Values, After Reset: PPUCTRL and PPUMASK 0, PPUSTATUS
"U??x xxxx" with U unchanged and ? unknown, OAMADDR "unchanged", PPUADDR "unchanged", the read
buffer `$00`, the odd frame "no"; its note: the internal reset signal clears "PPUCTRL, PPUMASK,
PPUSCROLL, PPUADDR, the PPUSCROLL/PPUADDR latch, and the PPUDATA read buffer", and "Note that
the VRAM address itself (V) is not cleared."

The column, read field by field, settles it; the two unknowns, the sprite flags, are kept as
the flag beside them is, since the page names nothing that clears them but dot 1 of the
pre-render line, which the restarted counter reaches in its first frame. The page's other
statement, "On front-loading consoles (NES-001), the Reset button on the Control Deck resets
both the CPU and PPU. On top-loaders (Famicom, NES-101), only the CPU is reset.", is the
machine's: its reset line resets both chips.

*Documented*; the top-loader's reset is [open](#what-remains-open).

## What remains open

Stated plainly: what the chip does at each point below is fixed and tested, and no source
here says it is what a console does.

- **The flag's race and the NMI's suppression under alignments 1 to 3.** Derived from the
  "PPU frame timing" page's sentence on the offset and from M2's duty, and measured on one row
  (`02-vbl_set_time`'s second); the rest of the columns wait on a console started in another
  alignment, which `ppu_vbl_nmi`'s readme says happens "often".
- **The second dot's order against `v`'s move** ([case 16](#v-moves-after-the-latch-captures-the-low-byte-and-before-the-high-six-lines-and-a-read)).
  A reading of the address lines with `t` written between the two dots of an access on a dot
  that moves `v` would settle it.
- **Where the attribute's two bits are selected** ([case 17](#the-attribute-bytes-two-bits-are-selected-as-the-byte-is-read)).
  Taylor's statement is built; the page's drawing differs only when bit 1 of coarse X or Y
  changes between the read and the reload other than by the chip's own step.
- **The I/O bus's bits.** One count for every bit and a decayed bit reading 0; the "PPU
  registers" page says "at least one bit" decays in its range and `ppudecay`'s author reports
  a spread between consoles and with warmth. Which value a decayed bit takes, and how the time
  differs from bit to bit, no document here states.
- **The second adjacent `$2007` read's other two bytes.** The console's `02` and `32`
  ([case 8](#the-second-of-two-adjacent-2007-reads-answers-the-buffer-as-it-stood)) are not
  carried, and which alignment prints which of the four outputs on a console is not known.
- **A `$2007` write while the chip renders.** The simulation pulls the write strobe low with an
  address mixed from the fetch's and `v`'s and a byte that is not the register's; the "PPU
  registers" page has the write land "at an unpredictable address". The chip lands nothing and
  steps `v`.
- **The `$2003` write's corruption** ([case 12](#a-2003-write-leaves-oam-as-it-is)). Neither the
  simulator's rows nor `oam_read`'s four patterns are built. The `cpu_dummy_writes_oam`
  program's text has OAM reads unreliable on the console, which the "PPU registers" page puts
  down to this corruption; the chip's `$2004` answers every byte it holds.
- **Greyscale's dot** ([case 13](#greyscale-reaches-the-picture-on-the-second-dot-after-the-writes-access)).
  The console's second dot over the simulation's first. A reading of the demo's own write on
  the simulation, or the demo on another console, decides.
- **Rendering turned on inside a line** ([case 23](#rendering-turned-on-inside-a-line-copies-no-row)).
  No copy, for `5.Emulator`'s pass on the console, against the simulation's copy under
  alignments 0 and 1. `5.Emulator` and `oam_flicker_test`'s first and fourth cases run on
  another console settle it.
- **A write on an odd dot of the clear under alignment 0.** The readings of rendering turned
  off are of dots 30, 100, 101, 280 and 330; the switch's step of one in place of the first
  dot's step is read for a write inside the evaluation and the chip adds none on an odd clear
  dot under alignment 0.
- **OAM's decayed bits and its figure** ([case 24](#oam-decays-only-as-the-config-says-to-zeros)).
  Zeros where the page has random bits, and no default count; `oam_flicker_test`'s fourth case
  on a console sets a figure.
- **The search after the ninth sprite** ([case 21](#the-overflow-flag-is-set-on-the-even-dot-the-ninth-sprites-y-is-acted-on)).
  The chip ends the evaluation after the three bytes the page reads; only the bytes `$2004`
  answers on the line's remaining dots would differ from a search that went on.
- **The pre-render line's units** ([case 18](#the-pre-render-lines-sprite-fetches-take-261-for-the-line-and-the-units-load-as-for-a-line-of-1)).
  The pins show the row; whether the chip's units load 0 by a comparison against −1 or by
  another means they do not.
- **Position 255.** The "PPU OAM" page has sprite 0 hit never set there "for an obscure reason
  related to the pixel pipeline" and the "Errata" page "Sprite 0 hit does not occur at X=255.";
  the chip skips the position by rule, and `06.right_edge` and `11.edge_timing` pass.
- **The units on the dots no pixel is selected on.** Brad Taylor's reference has a unit's
  counter "decremented every time the PPU renders a pixel (the first 256 cc's of a scanline)";
  the chip steps the units on dots 2–257 of the picture's lines and not on dots 322–337 or the
  pre-render line, where the background's registers shift and no pixel is selected. Dots
  257–320 reload every unit before anything it held could show, so no picture differs.
- **The registers' decay.** The "PPU rendering" page has the fetch latches, the shift
  registers and the 1-bit latches "decay to 0 on a time scale of probably around 2 frames";
  here they hold what they have for ever.
- **What rendering toggled inside a line does to the fetch circuit.** The "PPU rendering" page:
  "If rendering is toggled, these can become desynced, producing a hybrid address sourced from
  two different addresses and reading from an address the PPU itself never actually outputted",
  and "toggling rendering mid-frame may cause more than 8 shifts between loads, allowing these
  constants to be rendered." With rendering disabled the chip's registers neither shift nor
  load and its lines follow `v`.
- **The palette corruption when rendering turns off.** The "PPU registers" page: "Turning
  rendering off mid-screen can corrupt palette RAM if the low 14 bits of the internal v register
  have a value between $3C00-$3FFF."; the "Errata" page: "This can occur on one CPU/PPU
  alignment when turning rendering off mid-screen if v points into palette RAM and the palette
  address from the rendering pipeline differs from the v palette address." Neither gives the
  bytes; the chip corrupts no entry.
- **The `$2000` write across dots 257 and 258.** The "PPU registers" page, Bit 0 race
  condition: "For specific CPU-PPU alignments, a write that starts on dot 257 will cause only
  the next scanline to be erroneously drawn from the left nametable", the write putting "the
  value of open bus" into the register. Not built; the chip's `$2000` takes the byte written
  on every dot.
- **The first `$2005` write inside a line.** The "Errata" page: "A 1st write to PPUSCROLL
  ($2005) mid-scanline causes fine x to briefly use the CPU open bus value, potentially
  selecting the wrong pixel for one dot." Not built.
- **The palette read's revision.** The "PPU registers" page's immediate palette read "is
  supported by the 2C02G, 2C02H, and PAL PPUs"; earlier revisions answered the read buffer. The
  chip is the 2C02G's and the earlier answer is not selectable; the page's corruption "on one
  of the 4 CPU/PPU alignments" on some consoles is not built.
- **The vertical-blank flag found set at power-on** ([case 25](#the-vertical-blank-flag-is-clear-at-power-on-by-default)).
  A cold power-on of Donkey Kong or `tvpassfail` on a console would show whether the console's
  picture is the cartridge's or the zeros a set flag gives here.
- **The top-loader's reset.** The "PPU power up state" page: "On top-loaders (Famicom,
  NES-101), only the CPU is reset." The machine's reset line is the front-loader's and resets
  both chips.
- **The warm power-on.** The same page's values for a console off under twenty seconds,
  "PPUSTATUS = $80 (VBlank flag set), OAMADDR = $2F or $01, and PPUADDR = $0001", are not
  modelled; a host that wants them writes the state.
- **The PAL chip.** The "PPU OAM" page's forced refresh of OAM on scanlines 265 to 310, the
  "PPU power up state" page's 33 132 cycles and the "PPU frame timing" page's "TO DO" on the
  flag's clear are the 2C07's and are not built; construction refuses the region.

## How a contested claim gets settled here

In four steps, in this order.

1. **Read every document that speaks to the point, and set down what each says in its own
   words.** Most disagreements end here: two pages counting one delay from two ends of the
   CPU's cycle, as with the second `$2006` write, or a page describing from a program's view
   what another states at the dot, as with the row of OAM copied on the pre-render line.
2. **Run the programs that measure the point under each reading.** A reading under which a
   program fails is set aside, and the pair is recorded. The programs run under both halves of
   the APU cycle, and under each CPU-PPU alignment where a readme says a result turns on it.
3. **Derive a picture program's picture from its source before it is run.** For the programs
   that draw rather than report, the positions each line must hold are worked out from the
   program's own code and the chip's rules, and the picture the machine draws is compared to
   that derivation position by position; a picture is never stored and called correct because
   the machine drew it.
4. **Where the documents are silent and no program tells two readings apart, read the
   simulation.** A short program runs on Visual 2C02 with the nodes of interest traced half a
   master cycle at a time, the port's select placed at each half-step of a dot so every
   alignment is seen, and the reading is cited as a measurement of the die's netlist, with the
   dot, the half-step and the dot of each change.

A program is never the rule: the rule is a document's, and the program picks between
documents. Where a reading and a program written against a console disagree, as on
greyscale's dot, on the second adjacent read's byte and on rendering turned on inside a line,
the program's figure is taken and both are recorded. What none of the four settles stays on the
open list with what would: for most of it, a console started in another alignment, or a
cartridge run from a cold power-on, with the result read off the picture.
