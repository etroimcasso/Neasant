#pragma once

// MMC5, mapper 5: Nintendo's ExROM boards. The chip banks the PRG ROM in one of four modes, one
// 32 KB bank, two 16 KB banks, a 16 KB bank over two 8 KB banks, or four 8 KB banks, through
// five registers at $5113-$5117; three of them map a page of PRG RAM in place of ROM when their
// bit 7 is clear, the RAM is up to 32 KB in 8 KB pages on one or two chips, and a pair of
// protect registers gates writes to it. It banks the CHR ROM in 1, 2, 4 or 8 KB units through
// twelve ten-bit registers at $5120-$512B, eight for the sprites and four for the background
// with 8x16 sprites, with two upper bits at $5130. A register at $5105 names each nametable's
// source: the console's two kilobytes, the chip's 1 KB of extended RAM at $5C00-$5FFF, or a
// fill tile and colour from $5106 and $5107; the extended RAM has four modes under $5104.
// Under mode 1 each background tile takes its palette and its 4 KB CHR bank from the extended
// RAM byte at the tile's own nametable address, and the vertical split, $5200-$5202, draws a
// region of tile columns counted from the picture's left edge from the extended RAM's
// nametable with its own vertical scroll and its own 4 KB bank. The chip hears the console's
// writes to $2000 and $2001 for the sprite size and the rendering bits, watches the PPU's
// reads to detect each scanline, keeping an in-frame flag and a scanline counter that raises
// the IRQ output on the line $5203 names while $5204 has enabled it, counts the reads since
// the detection to tell the sprites' fetches from the background's, and multiplies two bytes
// at $5205 and $5206. The chip's sound, mixed into the console's output on a Famicom: two
// pulse channels at $5000-$5007, the 2A03's without their sweep units and clocked by the
// chip's own 240 Hz divider; a PCM channel whose eight-bit level a write to $5011 or, in read
// mode, a CPU read of $8000-$BFFF sets, a byte of $00 raising its interrupt instead; and $5015
// enabling the pulses. The three leave the cartridge through one amplifier, reversed against
// the 2A03's output (NESdev wiki, "MMC5": Banks, Registers, CHR Bankswitching, Scanline
// Detection and Scanline IRQ, Extended attributes, Vertical Split Mode; "ExROM", Board Types;
// "MMC5 audio").

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

// One of the MMC5's two pulse channels, $5000-$5003 or $5004-$5007: the 2A03's pulse
// channel without its sweep unit, with no period that silences it, and clocked by the
// chip's own divider in place of the frame counter (NESdev wiki, "MMC5 audio", Pulse 1;
// "APU Pulse"; "APU Envelope"; "APU Length Counter"). Every field is 0 or false at
// power-on, values the page does not give.
struct Mmc5Pulse {
  // Bits 7-6 of the channel's first register: the waveform the sequencer reads, high for
  // one step of eight, two, four, or all but two ("APU Pulse", Duty Cycle Sequences).
  std::uint8_t duty = 0;
  // Bit 5: the length counter's halt flag and the envelope's loop flag.
  bool halt = false;
  // Bit 4: set, the channel's volume is `volume`; clear, it is the decay level ("APU
  // Envelope").
  bool constantVolume = false;
  // Bits 3-0: the constant volume, and the envelope divider's reload value, so the decay
  // level steps every `volume` + 1 clocks.
  std::uint8_t volume = 0;
  // The envelope's start flag, set by a write to the channel's fourth register: the next
  // clock loads the decay level with 15 and the divider with `volume` and clears it ("APU
  // Envelope").
  bool envelopeStart = false;
  // The envelope's divider: a clock counts it down, and at 0 reloads it with `volume` and
  // steps the decay level.
  std::uint8_t envelopeDivider = 0;
  // The decay level, 15 down to 0, and back to 15 from 0 while `halt` is set. It runs
  // whichever volume is selected.
  std::uint8_t decay = 0;
  // The timer's 11-bit period: the channel's third register its low eight bits, bits 2-0
  // of its fourth the high three. No value silences the channel ("MMC5 audio", Pulse 1:
  // "Frequency values less than 8 do not silence the MMC5 pulse channels").
  std::uint16_t period = 0;
  // The timer's count in CPU cycles, down to 0 and back to twice the period plus one, so
  // the sequencer steps every 2 × (period + 1) CPU cycles, the 2A03's rate ("APU Pulse",
  // Sequencer operation: the timer counts every second CPU cycle).
  std::uint16_t timer = 0;
  // The sequencer's position in the waveform, 0 to 7. A write to the channel's fourth
  // register returns it to 0; the timer's count is left as it is.
  std::uint8_t step = 0;
  // The channel's enable bit, $5015 bit 0 or 1: cleared, the length counter is 0 and a
  // load is ignored ("MMC5 audio", Status; "APU Length Counter", Clocking).
  bool enabled = false;
  // The length counter: loaded from the table by a write to the channel's fourth register
  // while the channel is enabled, counted down by each clock while above 0 and `halt` is
  // clear, and silencing the channel at 0 ("MMC5 audio", Pulse 1, the table: the 2A03's
  // entries, the chip's low bit always 0).
  std::uint8_t lengthCounter = 0;
  [[nodiscard]] bool operator==(const Mmc5Pulse&) const noexcept = default;
};

struct Mmc5 {
  // The PRG mode, $5100 bits 1-0: 0 one 32 KB bank at $8000, 1 two 16 KB banks, 2 a 16 KB
  // bank at $8000 and 8 KB banks at $C000 and $E000, 3 four 8 KB banks (NESdev wiki, "MMC5",
  // PRG mode). 3 at power-on, the chip's reset value.
  std::uint8_t prgMode = 3;
  // The CHR mode, $5101 bits 1-0: 8, 4, 2 or 1 KB banks for 0 to 3; it decides which bits a
  // write to a CHR bank register stores and which of the register's bits reach the CHR
  // address lines (NESdev wiki, "MMC5", CHR mode and CHR select). 0 at power-on, a value the
  // page does not give.
  std::uint8_t chrMode = 0;
  // The two PRG RAM protect registers, $5102 and $5103 bits 1-0: a write to the PRG RAM lands
  // only while the first holds 2 and the second holds 1 (NESdev wiki, "MMC5", PRG RAM Protect
  // 1 and PRG RAM Protect 2). 1 and 2 at power-on, the chip's reset values, so the RAM is
  // protected.
  std::uint8_t ramProtect1 = 1;
  std::uint8_t ramProtect2 = 2;
  // The extended RAM mode, $5104 bits 1-0. Under 0 and 1 the RAM is a nametable, a CPU write
  // lands while the chip is in a frame and a CPU read answers open bus; under 2 the CPU reads
  // and writes it; under 3 the CPU reads it alone; under 2 and 3 a nametable mapped to it
  // reads as zeros and takes no write (NESdev wiki, "MMC5", Internal extended RAM mode, the
  // table and its notes; Nametable mapping). 3 at power-on, the chip's reset value.
  std::uint8_t exramMode = 3;
  // The nametable mapping register, $5105, two bits for each nametable: bits 1-0 for $2000,
  // 3-2 for $2400, 5-4 for $2800 and 7-6 for $2C00; 0 and 1 the console's two kilobytes, 2 the
  // extended RAM, 3 the fill tile and colour (NESdev wiki, "MMC5", Nametable mapping). 0 at
  // power-on, a value the page does not give.
  std::uint8_t nametableMap = 0;
  // The fill-mode tile, $5106: the byte every nametable fetch of a nametable mapped to fill
  // mode answers (NESdev wiki, "MMC5", Fill-mode tile). 0 at power-on, a value the page does
  // not give.
  std::uint8_t fillTile = 0;
  // The fill-mode colour, $5107 bits 1-0: the palette index every attribute fetch of a
  // nametable mapped to fill mode answers, copied into the byte's four pairs (NESdev wiki,
  // "MMC5", Fill-mode color). 0 at power-on, a value the page does not give.
  std::uint8_t fillColor = 0;
  // The five PRG bank registers $5113-$5117 as written. The first maps PRG RAM at $6000-$7FFF
  // and its bits 7-4 do nothing; the next three map ROM when their bit 7 is set and RAM when
  // it is clear; the last maps ROM alone, its bit 7 doing nothing. In an 8 KB window bits 6-0
  // are the ROM bank; in a 16 KB window bits 6-1 are the bank and bit 0 does nothing, CPU A13
  // taking its place; in the 32 KB window bits 6-2 are the bank and bits 1-0 do nothing. A RAM
  // page is the value's bits 2-0 in an 8 KB window, or bits 2-1 over CPU A13 in a 16 KB one:
  // bits 1-0 the page within a chip and bit 2 the chip (NESdev wiki, "MMC5", PRG Bankswitching
  // and PRG-RAM configurations). 0, 0, 0, 0 and $FF at power-on: the last is the chip's reset
  // value and puts the ROM's last bank at $E000; the page gives none for the others.
  std::array<std::uint8_t, 5> prgBanks{0, 0, 0, 0, 0xFF};
  // The twelve CHR bank registers $5120-$512B, ten bits each. $5120-$5127 are the sprites'
  // banks, and every pattern-table access reads through them with 8x8 sprites or with both
  // rendering bits clear; $5128-$512B are the background's banks with 8x16 sprites. The bits
  // a write stores depend on the CHR mode: under 1 KB banks $5130's two bits above the byte
  // written; under 2 KB banks $5130's bit 0, the byte, and the byte's bit 0 again below it;
  // under 4 KB banks the byte over a clear bit and the byte's bit 0; under 8 KB banks the
  // byte's low seven bits over two clear bits and its bit 0. Bits 9-3 drive CHR A19-A13; bits
  // 2-0 drive A12-A10 under 1 KB banks and give way to PPU A10, A11 and A12 one at a time as
  // the banks grow, so a register holds the bank index of the size in force and none of its
  // bits is ignored (NESdev wiki, "MMC5", CHR select $5120-$512B, the two tables; Upper CHR
  // Bank bits). 0 at power-on, a value the page does not give.
  std::array<std::uint16_t, 12> chrBanks{};
  // The upper CHR bank bits, $5130 bits 1-0, stored into a CHR bank register as it is written
  // under 1 KB and 2 KB banks; a later change leaves the registers as they are (NESdev wiki,
  // "MMC5", Upper CHR Bank bits). 0 at power-on, the chip's reset value.
  std::uint8_t chrUpper = 0;
  // Whether the CHR bank register written last was one of the background's, $5128-$512B: with
  // 8x16 sprites and a rendering bit set, a pattern-table access outside a frame reads through
  // the set written last (NESdev wiki, "MMC5", CHR Bankswitching: "the last set of registers
  // written to … will be used for I/O via PPUDATA"). False at power-on.
  bool chrBackgroundSetLast = false;
  // The PPU reads since the scanline was detected, held at 255. Inside a frame with 8x16
  // sprites and a rendering bit set, the 32 reads from the 126th to the 157th after a
  // detection are the sprite fetches and their sixteen pattern reads are answered through the
  // sprites' bank registers; every other pattern read is the background's and is answered
  // through its four (NESdev wiki, "MMC5", CHR Bankswitching: the chip tells sprite fetches by
  // counting the fetches since the last detected scanline start; "PPU rendering", Line-by-line
  // timing: tile 0's attribute read, the detection, is followed by its two pattern reads, 31
  // tiles of four reads, the eight sprite slots of four and two more tiles). 0 at power-on.
  std::uint8_t fetchCount = 0;
  // The extended attribute of the background tile under fetch: the extended RAM byte at the
  // low ten bits of the last nametable byte the PPU read, taken on every read of a
  // nametable's first 960 bytes. Under extended RAM mode 1, inside a frame with a rendering
  // bit set, the tile's attribute read answers its bits 7-6 in all four pairs and its two
  // pattern reads are answered from the 4 KB CHR bank its bits 5-0 name under $5130's two
  // bits (NESdev wiki, "MMC5", Extended attributes; Upper CHR Bank bits, Extended Attribute
  // Background Rendering). 0 at power-on.
  std::uint8_t extendedAttribute = 0;
  // The vertical split, $5200: bit 7 enables it, bit 6 puts the split region at the
  // threshold and to its right rather than to its left, and bits 4-0 are the threshold, a
  // count of tile columns from the picture's left edge (NESdev wiki, "MMC5", Vertical Split
  // Mode). All clear at power-on, the chip's reset value.
  bool splitEnabled = false;
  bool splitRight = false;
  std::uint8_t splitThreshold = 0;
  // The split region's vertical scroll, $5201: the line of the extended RAM's nametable the
  // region draws on the picture's first line (NESdev wiki, "MMC5", Vertical Split Scroll). 0
  // at power-on, the chip's reset value.
  std::uint8_t splitScroll = 0;
  // The split region's CHR bank, $5202: the 4 KB bank that answers every pattern read of a
  // split tile, whatever the CHR mode and $5130 (NESdev wiki, "MMC5", Vertical Split Bank). 0
  // at power-on, a value the page does not give.
  std::uint8_t splitBank = 0;
  // The split region's own scanline counter: $5201's value at the frame's first detected
  // scanline, one more as each line's first tile is fetched, 239 followed by 0; its bits 7-3
  // are the row of the extended RAM's nametable the split tiles read (NESdev wiki, "MMC5",
  // Vertical Split Mode, Vertical Behavior). 0 at power-on.
  std::uint8_t splitLine = 0;
  // The multiplier's two factors, $5205 and $5206 as written; a read of either answers a byte
  // of their unsigned product, the low byte at $5205 and the high byte at $5206 (NESdev wiki,
  // "MMC5", Unsigned 8x8 to 16 Multiplier). 0 at power-on, values the page does not give.
  std::uint8_t multiplicand = 0;
  std::uint8_t multiplier = 0;
  // The two pulse channels, $5000-$5003 and $5004-$5007 (NESdev wiki, "MMC5 audio", Pulse 1
  // and Pulse 2).
  std::array<Mmc5Pulse, 2> pulse{};
  // CPU cycles counted toward the clock that runs the two envelopes and length counters, 0
  // to 7423: the clock falls as the count returns to 0, every 7424 CPU cycles, 241.08 Hz
  // (NESdev wiki, "MMC5 audio", Pulse 1: "fixed to a 240Hz update rate", "the M2 frequency
  // divided by the simplified integer 7424", which the page says no bench test has
  // confirmed). 0 at power-on, a phase the page does not give.
  std::uint16_t audioDivider = 0;
  // The PCM mode, $5010 bit 0: clear, a write to $5011 sets the PCM level; set, a CPU read of
  // $8000-$BFFF sets it to the byte read and a write to $5011 does nothing (NESdev wiki,
  // "MMC5 audio", PCM Mode/IRQ; Raw PCM). False at power-on, the chip's reset value.
  bool pcmReadMode = false;
  // The PCM interrupt enable, $5010 bit 7 (NESdev wiki, "MMC5 audio", PCM Mode/IRQ). False at
  // power-on, the chip's reset value.
  bool pcmIrqEnabled = false;
  // The PCM interrupt flag: set when a byte of $00 reaches the channel, cleared when any
  // other byte does and by a read of $5010, whose bit 7 answers it with the enable; the IRQ
  // output is low while it and the enable are both set (NESdev wiki, "MMC5 audio", IRQ
  // operation). False at power-on, the chip's reset value.
  bool pcmIrqPending = false;
  // The PCM level, the eight bits the DAC holds: the byte written to $5011 in write mode or
  // read from $8000-$BFFF in read mode, a byte of $00 leaving it as it is (NESdev wiki, "MMC5
  // audio", Raw PCM; PCM description). 0 at power-on, a value the page calls effectively
  // random, $EF or $FF as measured on one MMC5A.
  std::uint8_t pcmLevel = 0;
  // The scanline the IRQ is raised on, $5203: the pending flag is set when the scanline
  // counter reaches it, and never for 0 (NESdev wiki, "MMC5", IRQ Scanline Compare Value). 0
  // at power-on, a value the page does not give.
  std::uint8_t irqTarget = 0;
  // Whether $5204 bit 7 has enabled the IRQ output, which is low while this and the pending
  // flag are both set (NESdev wiki, "MMC5", Scanline IRQ Status, Write). False at power-on,
  // the chip's reset value.
  bool irqEnabled = false;
  // The scanline IRQ pending flag, bit 7 of a $5204 read: set when the scanline counter
  // matches $5203 whether or not the output is enabled, cleared by a read of $5204, by the
  // first detection of a frame, by a read of $FFFA or $FFFB, by a write to $2001 that sets a
  // rendering bit after both were clear and by the 241st detection of a frame (NESdev wiki,
  // "MMC5", Scanline IRQ Status, Read; Scanline Detection and Scanline IRQ). False at
  // power-on.
  bool irqPending = false;
  // The in-frame flag, bit 6 of a $5204 read: set when a scanline is detected, cleared when
  // three CPU cycles pass with no PPU read, when $2001 is written with bits 3 and 4 clear or
  // with one of them set after both were clear, when $FFFA or $FFFB is read, and at the 241st
  // detection of a frame (NESdev wiki, "MMC5", Scanline IRQ Status, Read; Scanline Detection
  // and Scanline IRQ, the pseudocode and the two lists). False at power-on.
  bool inFrame = false;
  // The scanline counter: 0 at the frame's first detected scanline, one more at each detected
  // after it, compared with $5203, and 0 again when a frame ends with an acknowledgement
  // (NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ). 0 at power-on.
  std::uint8_t scanline = 0;
  // The PPU address last read and how many reads in a row have repeated it, 0 to 2: a
  // scanline is detected on the read after three of one address in $2000-$2FFF, the
  // attribute read at dot 4 of a rendered line, and the count starts over at the detection;
  // $FFFF stands for none, an address the chip's fourteen lines cannot carry (NESdev wiki,
  // "MMC5", Scanline Detection and Scanline IRQ: three consecutive reads and then the next
  // read, at PPU cycle 4). None and 0 at power-on.
  std::uint16_t lastPpuAddress = 0xFFFF;
  std::uint8_t matchCount = 0;
  // The CPU cycles passed with no PPU read, held at three, and whether the PPU has read since
  // the last CPU cycle: the count moves as a CPU cycle is presented, before its access, and
  // the third cycle without a read ends the frame (NESdev wiki, "MMC5", Scanline Detection and
  // Scanline IRQ: "PPU /RD has not been low during the last 3 M2 rises"). 0 and false at
  // power-on.
  std::uint8_t idleCycles = 0;
  bool ppuReadSeen = false;
  // Bit 5 of the last write to $2000, the sprite size, as the chip hears it on the fully
  // decoded address alone (NESdev wiki, "MMC5", 8x16 mode enable). False at power-on.
  bool sprites8x16 = false;
  // Whether the last write to $2001, heard on the fully decoded address alone, had bit 3 or
  // bit 4 set: with both clear the chip reads every pattern-table access through the sprites'
  // bank registers (NESdev wiki, "MMC5", PPU Data Substitution Enable). False at power-on.
  bool renderingBits = false;
  // The 1 KB of extended RAM at $5C00-$5FFF: a nametable, the extended attributes, the split
  // region's nametable or the CPU's work RAM by the mode (NESdev wiki, "MMC5", Internal
  // extended RAM). Filled from the config's RAM seed at power-on like every RAM.
  std::array<std::uint8_t, 1024> exram{};
  [[nodiscard]] bool operator==(const Mmc5&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the PRG ROM bank the mode and the window's register select,
// or of the PRG RAM page the register selects while its bit 7 is clear, and a write to such a
// page lands while the protect pair allows it; a read of $6000-$7FFF drives the RAM page
// $5113 selects and a write lands likewise; a RAM page the board's configuration has no chip
// for is nobody's and answers false. A write to $5100-$5107, $5113-$5117, $5120-$5130 or
// $5200-$5206 loads the register; a read of $5204 drives the status and clears the pending
// flag; a read of $5205 or $5206 drives a byte of the product; $5C00-$5FFF is the extended
// RAM under its mode, a read under modes 0 and 1 answering false and a write under them
// landing while the chip is in a frame. A write to $5000-$5007 loads a pulse channel's
// registers, to $5010 the PCM mode and its interrupt enable, to $5011 the PCM level in write
// mode, and to $5015 the two pulses' enables, a cleared enable zeroing its length counter; a
// read of $5010 drives the PCM interrupt flag in bit 7 and clears it, and a read of $5015 the
// two length counters' states in bits 1-0. Every other address is nobody's and answers false
// with `data` untouched. Every presentation first moves the chip's sound: the divider that
// clocks the two envelopes and length counters every 7424 cycles and each pulse's timer, so a
// write lands behind them; and in PCM read mode a read of $8000-$BFFF, whoever makes it, also
// hands the PCM channel the byte the data lines carry after the access, a byte of $00 setting
// the interrupt flag in place of the level. The chip also hears the console's own addresses:
// bit 5 of a write to $2000 and bits 4-3 of a write to $2001 are kept; a write to $2001 with
// both rendering bits clear ends the frame the chip is in, one that sets either after both
// were clear ends it with the pending flag cleared and the scanline counter at 0, and so does
// a read of $FFFA or $FFFB, the interrupt vector's bytes, whoever reads them. Every
// presentation also counts the CPU cycles since the PPU last read, and the third without a
// read ends the frame (NESdev wiki, "MMC5": Scanline Detection and Scanline IRQ, PPU Data
// Substitution Enable, 8x16 mode enable, Vertical Split Mode; "MMC5 audio", Pulse 1, PCM
// Mode/IRQ, Raw PCM, PCM description, Status).
bool cpuCycle(Mmc5& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam);

// The PPU's access on the pins. Drives the CIRAM lines on every presentation from the
// nametable mapping register: for an address in $2000-$3FFF whose nametable's two bits are 0
// or 1 the console's RAM is enabled with A10 as the bit and the access is answered false; with
// 2 the extended RAM answers, read and written under modes 0 and 1 and reading zeros under 2
// and 3; with 3 the fill tile answers the nametable's first 960 bytes and the fill colour,
// copied into four pairs, its last 64; true for those. A pattern-table access, $0000-$1FFF, is
// answered from the CHR ROM bank the mode and the register for its slot select: the sprites'
// registers with 8x8 sprites or with both rendering bits clear; otherwise, inside a frame, the
// sprites' for the sprite fetches the read count names and the background's for every other
// read, and outside a frame the set written last; a write leaves the ROM as it is: true.
// Inside a frame with a rendering bit set the chip places each background read by the count
// in a tile column of the picture, 0 to 33. A column the vertical split covers reads its
// nametable byte from the extended RAM's row the split's own line counter names and its
// column, its attribute pair from the extended RAM's last 64 bytes for that row and column
// copied into four pairs, and its pattern bytes from the 4 KB bank $5202 names at the row the
// PPU's lines carry; under extended RAM mode 1 every other column reads its attribute pair
// from bits 7-6 of the extended RAM byte at its own nametable address and its pattern bytes
// from the 4 KB bank that byte's bits 5-0 name under $5130, whatever $5105, the CHR mode and
// the twelve bank registers say. Every read of a nametable byte also keeps that byte's
// extended RAM entry for the reads that follow it. Every read presentation also feeds the
// scanline detector: three reads in a row of one address in $2000-$2FFF and then any read
// detect a scanline, which on the first detection of a frame sets the in-frame flag with the
// counter at 0, the pending flag cleared and the split's line at $5201, and otherwise counts
// the line, setting the pending flag when the count reaches $5203 and ending the frame when it
// reaches 240; the reads since the detection are counted for the pattern access above, and the
// 159th steps the split's line (NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ; CHR
// Bankswitching; Extended attributes; Vertical Split Mode). A presentation with neither strobe
// low, an address alone, drives the lines and reads and writes nothing.
bool ppuAccess(Mmc5& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the nametable mapping register spells over the console's two kilobytes: a
// single screen when the four nametables name one kilobyte, Horizontal when $2000 and $2400
// share one and $2800 and $2C00 the other, Vertical when $2000 and $2800 share one and $2400
// and $2C00 the other, and Other for every other pattern and whenever a nametable is mapped to
// the extended RAM or to fill mode.
[[nodiscard]] Mirroring mirroring(const Mmc5& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: low while the scanline interrupt's pending flag and enable are both
// set, or the PCM interrupt's flag and enable are (NESdev wiki, "MMC5", Scanline IRQ Status;
// "MMC5 audio", IRQ operation).
[[nodiscard]] bool irqAsserted(const Mmc5& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): the two pulses' levels through the 2A03's pulse curve,
// 95.88 / (8128 / (pulse 1 + pulse 2) + 100) of 32 767, plus the PCM level times 0.00335 of
// 32 767, the 2A03's DMC step in the mixer page's linear approximation; the sum negated, the
// chip's outputs being reversed against the 2A03's, and held at -32 768. The cartridge's
// amplifier sums the 2A03's audio and the chip's two outputs through equal resistors, so it
// scales neither against the other (NESdev wiki, "MMC5 audio": the lead, Hardware; "APU
// Mixer"; "ExROM", the sound circuitry).
[[nodiscard]] std::int16_t audioLevel(const Mmc5& board) noexcept;

}  // namespace neasant
