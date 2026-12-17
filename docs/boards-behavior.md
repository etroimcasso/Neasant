# Boards behavior and provenance

A reference for the parts of the cartridge boards where the published hardware documentation is
incomplete, ambiguous or at odds with itself, and for what settles each case.

[`boards.md`](boards.md) is the usage guide: what each board is and how it answers the pins. This
page is the evidence behind it. Every claim below names its source, and where two sources
disagree it names the disagreement and what decided it.

## Contents

- [The evidentiary standard](#the-evidentiary-standard)
- [Sources](#sources)
- [MMC1](#mmc1)
  - [The chip powers on with the last bank fixed at $C000](#the-chip-powers-on-with-the-last-bank-fixed-at-c000)
  - [A write on the cycle after any write is ignored](#a-write-on-the-cycle-after-any-write-is-ignored)
  - [An iNES cartridge's 8 KB of PRG RAM is SNROM's, whose enable follows PPU A12](#an-ines-cartridges-8-kb-of-prg-ram-is-snroms-whose-enable-follows-ppu-a12)
  - [A bank count that is not a power of two wraps modulo the count](#a-bank-count-that-is-not-a-power-of-two-wraps-modulo-the-count)
- [MMC3](#mmc3)
  - [Two counters, selected by the submapper](#two-counters-selected-by-the-submapper)
  - [A $C001 write ORs $80 into the counter, the Sharp chips' value](#a-c001-write-ors-80-into-the-counter-the-sharp-chips-value)
  - [The reload flag cannot be set again until the next clock](#the-reload-flag-cannot-be-set-again-until-the-next-clock)
  - [The filter counts the CPU cycles the board is presented](#the-filter-counts-the-cpu-cycles-the-board-is-presented)
  - [The sprite fetch raises A12 on dot 261, and the pre-render line clocks twice with the tables swapped](#the-sprite-fetch-raises-a12-on-dot-261-and-the-pre-render-line-clocks-twice-with-the-tables-swapped)
  - [4-scanline_timing's figure falls inside a CPU cycle under alignment 0](#4-scanline_timings-figure-falls-inside-a-cpu-cycle-under-alignment-0)
  - [A 16 KB PRG ROM is two banks, both fixed windows](#a-16-kb-prg-rom-is-two-banks-both-fixed-windows)
  - [The MMC6 counts on the alternate revision's rule](#the-mmc6-counts-on-the-alternate-revisions-rule)
  - [Four-screen RAM is 4 KB, with $3000-$3EFF repeating $2000-$2EFF](#four-screen-ram-is-4-kb-with-3000-3eff-repeating-2000-2eff)
  - [TQROM's bit 7 is the CHR ROM's next line](#tqroms-bit-7-is-the-chr-roms-next-line)
- [The discrete boards](#the-discrete-boards)
  - [Bus conflicts under submapper 0 are each board's page's](#bus-conflicts-under-submapper-0-are-each-boards-pages)
  - [A single bank no register bit reaches is the same latch and ROM](#a-single-bank-no-register-bit-reaches-is-the-same-latch-and-rom)
  - [The PRG RAM an iNES header infers is decoded only where the page lists RAM](#the-prg-ram-an-ines-header-infers-is-decoded-only-where-the-page-lists-ram)
  - [CPROM is wired vertical](#cprom-is-wired-vertical)
- [MMC2 and MMC4](#mmc2-and-mmc4)
  - [A latch moves on a read, after the byte is answered](#a-latch-moves-on-a-read-after-the-byte-is-answered)
- [NES-EVENT](#nes-event)
  - [The lock opens on a rise of bit 4, and a reset leaves it open](#the-lock-opens-on-a-rise-of-bit-4-and-a-reset-leaves-it-open)
  - [The IRQ is held until bit 4 is set, and the count moves before the cycle's access](#the-irq-is-held-until-bit-4-is-set-and-the-count-moves-before-the-cycles-access)
  - [The board carries 8 KB of PRG RAM, and the header's battery bit stands](#the-board-carries-8-kb-of-prg-ram-and-the-headers-battery-bit-stands)
  - [The cartridge starts from controller 2](#the-cartridge-starts-from-controller-2)
- [Power-on and reset](#power-on-and-reset)
  - [Every register is 0 at power-on, and a reset leaves the board](#every-register-is-0-at-power-on-and-a-reset-leaves-the-board)
- [What remains open](#what-remains-open)
- [How a contested claim gets settled here](#how-a-contested-claim-gets-settled-here)

## The evidentiary standard

Three kinds of source appear here, and they do different work:

- **The documents** say what a board does: the NESdev wiki's board pages, its "NES 2.0
  submappers", "Mirroring", "Bus conflict" and "Cartridge connector" pages, and the logic chips'
  pages. Every rule in the code cites one.
- **The test programs** pass or fail on the machine. A program is evidence that a console behaved
  some way when its author ran it; it does not say why, so a program is never the rule itself.
  Where two documents disagree, the reading under which the programs pass is taken, and the pair
  is recorded here.
- **Retail cartridges**, read by their headers and run in the player, show which shapes the boards
  actually carry and what a game needs. A cartridge decides nothing about the chip's rule; it
  says which of two readings a shipped program can tell apart.

Three kinds of claim follow from them:

- **Documented and corroborated.** A document states it, and a program agrees.
- **Contested.** Two sources disagree, or one is silent where another speaks. Each such case
  names both, and what decided it.
- **Open.** No source here settles it. The board's choice is stated as a choice, with what would
  settle it, under [What remains open](#what-remains-open).

Every claim here rests on a public document, a test program with its own description, or a
cartridge's header. The boards are built from those and from no other implementation's source.

## Sources

| Source | Role |
|---|---|
| NESdev wiki, the board pages "NROM", "MMC1", "UxROM", "CNROM", "MMC3", "MMC6", "TxROM", "INES Mapper 118", "INES Mapper 119", "AxROM", "MMC2", "MMC4", "Color Dreams", "CPROM", "INES Mapper 034", "GxROM" and "NES-EVENT" | Primary. Each board's registers, banks, wirings and capacities. |
| NESdev wiki, "NES 2.0 submappers" | Primary for the submappers: which wiring or revision each number names, and the bus-conflict values 0, 1 and 2. |
| NESdev wiki, "Mirroring", "Bus conflict", "Cartridge connector", "74161" and "74377" | The nametable arrangements, the AND, the connector's lines (no reset), the latches' load. |
| blargg's `mmc3_test`, `mmc3_test_2` and `mmc3_irq_tests`, with their readmes and sources | Pass and fail for the MMC3's counter and its revisions; his readme's "MMC3 Operation" is the second account of the counter. |
| Bregalad's `MMC1_A12` | Pass and fail for SNROM's PRG RAM enable following PPU A12. |
| blargg's multi-test builds, `cpu_dummy_reads`, and Bisqwit's and blargg's `test_ppu_read_buffer` | Programs on MMC1 and CNROM whose shapes the boards must carry. |
| Retail cartridge images, by header | The shapes the boards carry; the gate cartridges run in the player. |

The programs come from the `christopherpow/nes-test-roms` repository at
`https://github.com/christopherpow/nes-test-roms` with their readmes and sources.

---

## MMC1

### The chip powers on with the last bank fixed at $C000

Documented, with the page's own hedge.

The "MMC1" page's power-on note: "all versions of the MMC1 seem to reliably power on in the last
bank (mode 3)", and beside it "other tests have found that this is fragile". The control register
is `$0C` at power-on, so the reset vector is read from the ROM's last 16 KB, and the CHR banks and
the PRG bank are 0. No other filed document states the chip's power-on state.

*Open:* a console that powers on in another mode would show it on a program that reads its
vector from the last bank without that write; none is filed.

### A write on the cycle after any write is ignored

Contested between two sentences of one page; the two readings select the same writes on the 6502.

The "MMC1" page, Consecutive-cycle writes: the chip "ignores every write after the first … This
restriction only applies to the data being written on bit 0; the bit 7 reset is never ignored",
and it is "believed to ignore all consecutive write cycles after the first even if that first
write does not target the serial port". The board keeps whether the previous cycle was a write,
to any address, and ignores a port write after one, its bit 7 reset excepted.

On this CPU a write cycle is followed by a write only inside a read-modify-write instruction,
whose two writes go to one address, and in the stack pushes of `JSR` and an interrupt, which a
read follows before any write could reach `$8000-$FFFF`. So the narrower reading, consecutive
writes to the port, and the wider one, a port write after any write, ignore the same writes: a
read-modify-write of the port lands its first write and loses its second. The board is presented
every cycle whatever its address, so it would hold under either.

*Corroborated by* the hand suite's read-modify-write case on the machine, and by the programs'
own resets: Bregalad's `MMC1_A12` writes the port with `INC`, whose two writes both carry bit 7.

### An iNES cartridge's 8 KB of PRG RAM is SNROM's, whose enable follows PPU A12

Contested; settled by a program measured on a console.

The "MMC1" page's Summary assigns the CHR registers' upper bits by the cartridge's CHR and PRG
RAM sizes, and its SNROM paragraph makes bit 4 a second PRG RAM enable on a board with 8 KB of
each; in 4 KB CHR mode the register driving it is the one PPU A12 selects, so "the PRG-ROM and/or
RAM will be bankswitched/enabled as the PPU renders". The same page offers 32 KB of PRG RAM as
"sufficient for compatibility with all known titles", under which the enable bit never acts.

An iNES header declares 8 KB, and the board is built as SNROM. Bregalad's `MMC1_A12` reads
`$6000` while the PPU renders in 4 KB CHR mode and expects the RAM to vanish during the sprite
fetches, the register PPU A12 selects then carrying the enable; under the 32 KB reading the bit
never acts and the program freezes. A SOROM or SXROM cartridge is another board and gets its RAM size
from the config's override.

### A bank count that is not a power of two wraps modulo the count

Open; the reading this project gives a shape no board carries.

The page's smallest board carries 32 KB of PRG ROM in powers of two. blargg's `cpu_interrupts`
multi-test build carries 80 KB, five banks, and Cadaver's scroll demo one bank of 16 KB. The
switched bank is the register's number modulo the count, the "Mirroring" page's "banks past the
end of PRG or CHR ROM show up as mirrors of earlier banks", and the fixed last bank is the file's
last, where the build's shell lives. Both programs run.

## MMC3

### Two counters, selected by the submapper

Documented and corroborated.

The "MMC3" page, IRQ Specifics, gives two behaviours at a reload of `$00`: the Sharp MMC3B and
MMC3C raise the IRQ "when the scanline counter is equal to 0" after a clock, and the Sharp MMC3A
and all NEC chips "only when the scanline counter changes (decrements) to zero from a non-zero
value", the alternate revision. "NES 2.0 submappers", 004, names the second submapper 4. The
board builds the first under submapper 0, every iNES cartridge's, and the second under 4.

*Corroborated by* blargg's eighteen programs: `6-MMC3_alt`, `5.MMC3_rev_A` and `6-MMC6` pass
under submapper 4 and the rest under 0, and two runs under the other revision fail where their sources
say: `6-MMC6` under submapper 0 fails its third test, and `5-MMC3` under submapper 4 its second.

### A $C001 write ORs $80 into the counter, the Sharp chips' value

Open between makers; no program or game tells them apart.

The page: a `$C001` write "instantly set[s] the counter to a value above 127", the Sharp chips by
ORing `$80`, the NEC MMC3A by ORing `$F0` and the NEC MMC3B and MMC3C by ORing `$FF`. The board
ORs `$80` under every submapper. The counter is above 127 under all three, and the clock after
the write reloads it from the latch, so the three differ only in a value no program reads.

### The reload flag cannot be set again until the next clock

Documented; the clock after a blocked write is contested, and observable by no program.

The page: a clock that finds the reload flag set reloads the counter and clears the flag, which
"cannot be set again until the next 'clock'", the `$C001` reload glitch. blargg's `mmc3_test`
readme describes the sequence `$C001`, a clock, `$C001` again: "on the next counter clock the
counter will be ORed with $80 (revision B)/frozen (revision A) and neither decremented nor
reloaded. If $C001 is written again at this point, on the next counter clock it will be reloaded
normally."

The board keeps the flag in three states: settable; set; and blocked after a clock that found it
set. A `$C001` write while blocked sets only the counter's bit 7, and the next clock, finding the
flag clear, counts down as the page's operation list says and unblocks it. blargg's reading of
that clock is the open alternative; it differs from the page's only in the counter's value
through the window. His programs clock twice before every test "to avoid pathological reload
behavior", and his readme reports that "none of the several games I tested ever caused this
situation".

### The filter counts the CPU cycles the board is presented

Contested in principle; the two samplings agree on every low period the PPU makes.

The page: the counter is clocked by A12 "rising edge after the line has remained low for three
falling edges of M2". M2 falls at the start of a CPU cycle; the board is presented each cycle at
its access, five master cycles in, and counts the cycles presented while A12 is low. The two
counts differ only for a low period between 31 and 36 master cycles, about eight or nine dots,
long enough for three cycles under one sampling and two under the other. The PPU makes no such
period: four dots between pattern halves, 68 across the sprite rows, 60 and more from one sprite
row to the next, 12 and more for a mix of 8x16 sprites, each a multiple of four dots, and three
or four across the end of the pre-render line. A `$2006` write pair on adjacent cycles would make
one, and no program makes it.

### The sprite fetch raises A12 on dot 261, and the pre-render line clocks twice with the tables swapped

Contested by one dot; settled by `4-scanline_timing`.

The page's A12 notes have the counter decrement "on PPU cycle 260" with the sprites' patterns at
`$1000` and the background's at `$0000`, and the other way round "on PPU cycle 324 of the
previous scanline", with the pre-render line counting twice "sometimes". The chip puts sprite
slot 0's pattern address on the lines on dot 261, the first dot A12 is high after the line's
background fetches; with the tables swapped, the first high presentation after the vertical blank
is dot 5 of the pre-render line, a rise after the whole blank low, and dot 325 clocks again on the
same line and on every picture line. So the pre-render line clocks twice every frame, 242 clocks a
frame against 241.

*Corroborated by* blargg's `4-scanline_timing`, whose figures put the swapped tables' first clock
256 dots before the pre-render line's `$08` clock and the second 320 dots after the first, its
`$08` figures stepping by 341 a line, and `2-details`, whose test 7 counts 241 clocks a frame.

### 4-scanline_timing's figure falls inside a CPU cycle under alignment 0

Open; the programs run under the default alignment.

The program's 6 976 is reached by a chain from the vertical-blank flag's dot. Under alignment 0
the rise it measures lands inside the cycle whose poll takes the IRQ, and the program passes.
Under alignments 1 to 3 the flag's dot sits one to three master cycles further into its cycle, and
the arithmetic has the six "later" tests read one cycle early. The readme does not say which
alignment the author's console had; the programs run under alignment 0, the config's default, and
no case pins the other three.

### A 16 KB PRG ROM is two banks, both fixed windows

Contested; settled by the programs.

The "TxROM" table's smallest board carries 32 KB. blargg's 2005 `mmc3_irq_tests` carry 16 KB. The
two fixed windows are the ROM's last two banks whatever their count, and R6 and R7 reach the two
banks there are, so the board accepts 16 KB and the six programs run.

### The MMC6 counts on the alternate revision's rule

Contested between two pages; settled by a program.

"NES 2.0 submappers", 004, gives submapper 1, the MMC6, the Sharp rule twice: "MMC6 also behaves
this way" and "Uses Sharp MMC3 IRQ behavior". The "MMC3" page, IRQ Specifics: "MMC6 so far seems
to exhibit some aspects of NEC behavior (single IRQ on reload value $00), but one report …
suggests that it may evaluate the value previously written to $2000; investigation is ongoing".
blargg's `6-MMC6`, which opens "Tests MMC6-specific behavior", passes under the alternate rule and
fails its third test under the Sharp one. The board counts on the alternate rule under submapper
1. The submappers page's reading, and the report's `$2000`, are recorded and not built.

### Four-screen RAM is 4 KB, with $3000-$3EFF repeating $2000-$2EFF

Contested between two pages; observable by no licensed program.

The "TxROM" page's notes on TR1ROM and TVROM: an 8 KB chip of which "only 4 KB is actually used",
the console's 2 KB "always disabled". The "Mirroring" page's 4-Screen section gives a second
method, an 8 KB chip giving "4 KB of (normally unused) extra memory at $3000-$3EFF". The board
carries 4 KB and answers `$3000-$3EFF` from it as a mirror of `$2000-$2EFF`. The TxROM table
stops at 64 KB of CHR on those boards; four screens are accepted with every CHR the MMC3 takes,
since the nametable RAM is independent of it and four-screen images carry 128 KB.

### TQROM's bit 7 is the CHR ROM's next line

Documented by one note.

The "INES Mapper 119" page gives TQROM 64 KB of CHR ROM beside 8 KB of CHR RAM, bit 6 of a bank
register choosing, and notes a 128 KiB ROM reached "between banks 0-63 and banks 128-191". The
board takes bit 7 as the ROM's line above bits 5-0, so a 64 KB ROM ignores it and a 128 KB ROM
reaches its upper half.

## The discrete boards

### Bus conflicts under submapper 0 are each board's page's

Contested, board by board; settled by each page's account of the boards made.

"NES 2.0 submappers" gives 0 as unspecified, 1 as no bus conflicts and 2 as the AND, on mappers 2,
3, 7 and 11. Under 0 each board takes its own page's reading:

- **UxROM.** The page's circuits enable the ROM by `/ROMSEL` alone: the AND.
- **CNROM.** The page: the original board "is always subject to AND-type bus conflicts": the AND.
- **Color Dreams.** The page says every commercially released cartridge is on the board with the
  conflict, and gives emulators the conflict-free reading "for safety". The board takes the
  hardware's: the AND.
- **AxROM.** The page draws four boards: ANROM and AN1ROM disable the ROM during a write, AMROM
  drives it, and AOROM is made either way. Submapper 0 cannot say which board a cartridge is;
  every retail program runs correctly without the AND and two glitch with it, so none is the one
  reading that reproduces every cartridge.

CPROM, BNROM and GxROM have the AND on every board their pages draw, and accept no submapper
that would lift it. The "Bus conflict" page settles the AND itself: "both the CPU and the mask
ROMs used in the NES era drive a 0 more strongly than a 1".

### A single bank no register bit reaches is the same latch and ROM

Contested against the pages' capacities; settled by the programs and the cartridges.

The pages give CNROM 16 KB of CHR and more, and AxROM, Color Dreams, BNROM and GxROM 64 KB of PRG
ROM and more. A cartridge with one 8 KB bank of CHR on CNROM, Color Dreams or GxROM, or one 32 KB
bank of PRG ROM on AxROM, Color Dreams, BNROM or GxROM, is the same latch and ROM with no register
bit reaching the ROM, and the boards accept it. blargg's `cpu_dummy_reads` carries one bank of
CHR on mapper 3 and passes. Mapper 185's chip selects, the one 8 KB wiring the CNROM page treats
apart, are refused by their own number.

### The PRG RAM an iNES header infers is decoded only where the page lists RAM

Contested against the iNES rule; settled by each page.

The "iNES" page has byte 8 at 0 infer 8 KB of PRG RAM "for compatibility". CNROM, AxROM, the
MMC2, Color Dreams, CPROM, BNROM, GxROM and TQROM list none, so the 8 KB is carried in the state
and decoded by nothing; the window answers the open bus. UxROM decodes it, its page listing boards
that carry RAM. CNROM decodes 2 KB, Namco's board, when a NES 2.0 header or an override declares
it. The CNROM page's Aerobics Studio speech chip, reached through `$6000-$7FFF` and "currently
unemulated" there, is not built: a write to the window answers nothing. Bisqwit's and blargg's
`test_ppu_read_buffer`, whose memory report reaches no RAM on CNROM, is read through the bus
observer instead.

### CPROM is wired vertical

Documented.

The "CPROM" page: "Nametable mirroring: Vertical", with no solder pad on the board it draws. Its
one cartridge's header carries the vertical bit. The board refuses a cartridge naming horizontal.

## MMC2 and MMC4

### A latch moves on a read, after the byte is answered

Documented; the revision the page names is open.

The "MMC2" page, CHR banking: "the latch is updated after either pattern table byte is fetched, so
the switching tiles themselves are drawn using the old CHR bank". The board answers a read
presentation from the bank in effect and then moves the latch; an address presented alone, or a
write, moves nothing, and a `$2007` read of a trigger address moves it as a fetch does. The MMC2's
left table moves on `$0FD8` and `$0FE8` alone, the page's four lines; the MMC4 page widens it to
every row of the tile.

*Corroborated by* the machine's picture in the hand suite: a trigger tile drawn from the old bank
and the tile after it from the new, and the 8x16 sprites' empty slots moving latch 1.

*Open:* the "MMC2" page names an MMC2-L revision and describes it nowhere.

## NES-EVENT

The "NES-EVENT" page and the notes on it give the board's register and its timer; it leaves the
points below to a reading. Each is recorded with the alternative, and no program tells them apart.

### The lock opens on a rise of bit 4, and a reset leaves it open

The page gives the unlock as "write 0 then 1 to bit 4", and its notes as the bit set to 0, then
to 1. The board samples the line once a cycle and opens the lock on a rise, the power-on level
counting as the low, so a first load of a 1 opens it too; the alternative needs a 0 written
first. The notes have the first 32 KB selected "On powerup and reset"; no reset line reaches the
cartridge ("Cartridge connector", the pin list), so the board leaves the lock open across a reset
and the timer counting.

### The IRQ is held until bit 4 is set, and the count moves before the cycle's access

The notes: setting bit 4 resets the counter and "the pending IRQ is acknowledged". The board sets
a flag when the 30-bit count reaches bit 29 with the switches in bits 28-25 and holds it until bit
4 is set, the count running on and wrapping after 2^30 cycles. The alternative, the output as a
decode of the count's bits 29-25, would be high for 2^25 cycles, 18.7 seconds, and then fall.
The count moves at the start of each cycle, before the access, so the cycle of the write that
clears bit 4 does not count; the page does not place the count against the write. The timer runs
from power-on until the program first sets bit 4, the MMC1 page stating no power-on value for
the CHR registers.

### The board carries 8 KB of PRG RAM, and the header's battery bit stands

The page's infobox lists no PRG RAM; its Parts list gives "8K of PRG RAM", and the cartridge's own
IRQ vector points at `$6010`. The board decodes 8 KB under the PRG bank register's bit 4. The
cartridge's header carries the battery bit, which the page never mentions, so the machine reports
the RAM as the save and the player writes it; the config's `battery = false` suppresses it.

### The cartridge starts from controller 2

Found by running the cartridge; no filed page states it. Nintendo World Championships 1990's title
loop reads the second port's new presses and leaves the title on Start there, reading the first
port without using it. With Start held on controller 2 the program leaves the title, releases the
timer and moves to the first chip's second bank.

## Power-on and reset

### Every register is 0 at power-on, and a reset leaves the board

Open; observable by no cartridge.

No filed page states a discrete latch's value at power-on. The "INES Mapper 034" page says BNROM's
and NINA-001's are undefined and that games carry their vectors in every bank; the "AxROM", "Color
Dreams", "GxROM" and "MMC2" pages flag their one reference on the initial state as inaccurate; the
other pages state none. Every register is 0 at power-on, the MMC2's and the MMC4's latches `$FD`,
and the MMC1's control register `$0C`, its page's note. Every retail AxROM program is written to
boot from any bank, BNROM's carry their vectors in every bank, and the MMC2's and the MMC4's write
their registers and draw their trigger tiles before they depend on a latch, which is why no
cartridge here observes the values.

The connector carries no reset line ("Cartridge connector", the pin list), so a reset leaves every
board as it stands: the banks, the MMC3's pending interrupt and NES-EVENT's lock and timer.

---

## What remains open

Stated plainly: what the boards do at each point below is fixed and tested, and no source here
says it is what a console does.

- **The MMC1's power-on mode.** The page's note is its only source and calls itself fragile.
- **The MMC3's counter by maker.** The NEC chips' `$F0` and `$FF` at a `$C001` write are not
  built; no program or game tells them from the Sharp chips' `$80`.
- **The clock after a blocked `$C001` write.** It counts down; blargg's readme has it ORed or
  frozen by revision.
- **`4-scanline_timing` under alignments 1 to 3.** The six "later" tests would read one cycle
  early; which alignment the author's console had is not stated.
- **The MMC6's counter.** The alternate rule, against the submappers page's Sharp rule and a
  report that the chip reads `$2000`.
- **Four-screen RAM above `$2FFF`.** 4 KB repeated, against an 8 KB chip with `$3000-$3EFF` of
  its own.
- **Bus conflicts under submapper 0 on AxROM.** None, for a cartridge whose board submapper 0
  cannot name.
- **A count of MMC1 banks that is not a power of two.** It wraps modulo the count.
- **The registers at power-on.** Every one 0, the latches `$FD`, the MMC1's control `$0C`.
- **The MMC2-L.** Named and not described.
- **NES-EVENT.** The lock's rise, the reset, the IRQ's hold, the count's place in a cycle, the PRG
  RAM against the infobox, the timer from power-on, and the battery bit.
- **The Aerobics Studio speech chip.** Not built.

## How a contested claim gets settled here

In three steps, in this order.

1. **Read every document that speaks to the point, and set down what each says in its own
   words.** Most disagreements end here: a page's capacity table against a shape a program
   carries, or one dot counted from two places.
2. **Run the programs that measure the point under each reading.** A reading under which a
   program fails is set aside, and the pair is recorded, as with the MMC6's counter and SNROM's
   enable. The MMC3's programs run under each revision their sources name.
3. **Where the documents are silent and no program tells two readings apart, the board takes the
   reading its page gives the boards as made, and the alternative goes on the open list** with
   what would settle it: a program run on a console through a flashcart, the cartridge itself on
   the console, or a page that states the value.

A program is never the rule: the rule is a document's, and the program picks between documents.
