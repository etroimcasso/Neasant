#pragma once

// The 2C02 as a register file over a state value: the eight ports the CPU reaches at
// $2000-$2007, with every latch a write passes through and the value and side effect
// of every read; the I/O bus behind them and its decay; the scroll file the ports fill;
// the port at $2007 over the chip's own 14-bit address space; the frame counter that
// runs 341 dots by 262 scanlines; the vertical-blank flag and the NMI output it drives;
// the warm-up window after power-on and reset; the memories the console and the chip
// hold, nametable RAM, palette RAM and object attribute memory; the background, each
// tile fetched through the board in four accesses of two dots, shifted out a pixel a
// dot and scrolled by `v`; the sprites, the eight of the next line found in OAM while a
// line is drawn and copied into secondary OAM, each fetched through the board and
// shifted out by an output unit, with the sprite 0 hit and sprite overflow flags; and
// the picture, 256 dots by 240 lines, each resolved on its dot: with rendering enabled
// the pixel the priority multiplexer takes from the background's and the sprites', or
// the backdrop where both are transparent, and with rendering disabled the backdrop or
// the palette entry `v` points at, under greyscale and emphasis.

#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/video_frame.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

// A frame is 341 dots by 262 scanlines with rendering disabled (NESdev wiki, "PPU frame
// timing", Even/Odd Frames).
inline constexpr std::uint16_t kDotsPerScanline = 341;
inline constexpr std::uint16_t kScanlinesPerFrame = 262;

// One sprite output unit: the two 8-bit shift registers holding its row, [0] the pixels'
// low bits and [1] their high bits, with the leftmost pixel at bit 0 and each shift
// moving every bit a place toward bit 0 with a 0 in at bit 7; its attribute byte, bits
// 1-0 the palette and bit 5 the priority, behind the background when set; and its X
// counter, which counts down a picture position at a time and lets the registers shift
// once it is 0. A unit loaded from a slot that holds no sprite for the line has its
// registers 0 (NESdev wiki, "PPU rendering", Cycles 257-320; "PPU OAM", Byte 2 -
// Attributes; Brad Taylor's NTSC 2C02 technical reference, Details of object pattern
// fetch & render).
struct SpriteUnit {
  std::array<std::uint8_t, 2> pattern{};
  std::uint8_t attribute = 0;
  std::uint8_t x = 0;
  [[nodiscard]] bool operator==(const SpriteUnit&) const noexcept = default;
};

// What a CPU access through $2007 is on its way to the chip's address space: a read or a
// write, or no access held.
enum class PpuDataAccessKind : std::uint8_t { None, Read, Write };

// A CPU access through $2007 that the chip has taken and not yet made. The chip takes the
// access in the dot under way and makes it on its own dots: the address dot, three dots
// on, where the address lines take `v`, the console's latch captures its low byte and
// the board is presented the address alone; and the strobe dot, two dots after that,
// where a read loads the read buffer from the latched address or a write lands there,
// and `v` steps. `data` is the byte a write carries; `dotsToAddress` and `dotsToStrobe`
// are the ticks still to go to each dot. A second access of the same kind taken on the
// first's address dot brings the first's strobe a dot nearer, or is dropped when it
// falls in that dot's last master cycle; an access of the other kind leaves the first as
// it is (Visual 2C02: ALE three dots after the port select falls and /RD or /WR two dots
// after that; NESdev wiki, "PPU registers", The PPUDATA read buffer: the chip's read is
// too slow to serve the CPU's).
struct PpuDataAccess {
  PpuDataAccessKind kind = PpuDataAccessKind::None;
  std::uint8_t data = 0;
  std::uint8_t dotsToAddress = 0;
  std::uint8_t dotsToStrobe = 0;
  [[nodiscard]] bool operator==(const PpuDataAccess&) const noexcept = default;
};

// The chip's whole mutable state as a value: snapshot by copy, restore by assignment.
struct PpuState {
  // $2000 as last written: bit 7 enables the NMI output, bit 5 makes every sprite 8x16,
  // bit 4 selects the half of the pattern table the background's tiles are read from,
  // $0000 or $1000, bit 3 the half 8x8 sprites are read from, bit 2 selects the step
  // the address takes after a $2007 access, 1 or 32, and bits 1-0 are copied into the
  // temporary address as the nametable select (NESdev wiki, "PPU registers", PPUCTRL;
  // "PPU pattern tables", Addressing; "PPU OAM", Byte 1 - Tile/index; "PPU scrolling",
  // $2000 write). Bit 6 is held for the EXT pins and drives nothing.
  std::uint8_t ctrl = 0;
  // $2001 as last written: bits 4 and 3 enable rendering, which runs the fetches, the
  // shift registers, `v`'s moves, the sprites' evaluation and units and the odd-frame
  // skip, and decides whether a position of the picture is the multiplexer's or `v`
  // names its entry; bit 4 shows the sprites and bit 3 the background, and bits 2 and 1
  // show each in the picture's eight leftmost positions; bit 0 is greyscale, which a
  // palette read and the picture apply; and bits 7-5 are the emphasis bits every dot of
  // the picture carries (NESdev wiki, "PPU registers", PPUMASK).
  std::uint8_t mask = 0;
  // A write to $2001 reaches the frame counter on the third dot after its access.
  // `maskLag` counts the dots still to pass, and while it is not zero the odd-frame
  // skip, the fetches, the shift registers and `v`'s moves read `maskBefore`, the two
  // rendering bits as they stood before the write (NESdev wiki, "PPU registers",
  // PPUMASK, Rendering control: toggling rendering takes effect approximately 3-4 dots
  // after the write; blargg's ppu_vbl_nmi, 10-even_odd_timing, whose four results place
  // the dot).
  std::uint8_t maskBefore = 0;
  std::uint8_t maskLag = 0;
  // The picture reads $2001 behind the counter. Greyscale reaches it from the second dot
  // after a write's access and the emphasis bits from the third; the rendering bits,
  // which choose between the multiplexer's pixel and the backdrop or `v`'s entry, reach
  // it from the fourth dot when the write disables rendering and the fifth when it
  // enables it, each a dot later under the alignments PpuInputs names. While a count
  // runs, its reader takes the bits as they stood before the write (blargg's nmi_sync
  // demo: its greyscale line begins at x = 80 and x = 81 on alternate frames; Visual
  // 2C02: the rendering signal changes as the port select rises and gates the pixel in
  // the second half of its dot, and the emphasis output follows its register by three
  // dots).
  std::uint8_t greyBefore = 0;
  std::uint8_t greyLag = 0;
  std::uint8_t emphasisBefore = 0;
  std::uint8_t emphasisLag = 0;
  std::uint8_t pictureMaskBefore = 0;
  std::uint8_t pictureMaskLag = 0;
  // The pixel's selection reads $2001 bits 4-1, the two layers and their left columns,
  // from the second dot after a write's access, and the third under alignment 1; while the
  // count runs it takes the bits as they stood before the write (Visual 2C02: a layer
  // switched alone leaves or returns to the picture at the position whose number is the
  // write's dot, one later under alignment 1).
  std::uint8_t layerBefore = 0;
  std::uint8_t layerLag = 0;
  // The vertical-blank flag, bit 7 of $2002: set at dot 1 of scanline 241, cleared at
  // dot 1 of scanline 261 and by a read of $2002 (NESdev wiki, "NMI", Operation). At
  // power-on it is what the config says.
  bool vblank = false;
  // The sprite 0 hit flag, bit 6 of $2002: set on the dot the chip selects a picture
  // position where sprite 0's pixel and the background's are both opaque. The sprite
  // overflow flag, bit 5: set when a line's evaluation finds a ninth sprite in range, by
  // its own faulty search. Both clear at dot 1 of scanline 261 and at no other time; a
  // read of $2002 answers them and leaves them (NESdev wiki, "PPU registers",
  // PPUSTATUS; "PPU OAM", Sprite 0 hits; "PPU sprite evaluation", Sprite overflow bug).
  bool sprite0Hit = false;
  bool spriteOverflow = false;
  // $2003 as last written, stepped by every write to $2004. While the chip renders it is
  // the evaluation's pointer into OAM, stepped as the evaluation reads, and it is held
  // at 0 on each of dots 257-320 of scanlines 0-239 and 261 (NESdev wiki, "PPU
  // registers", OAMADDR with its Values during rendering, and OAMDATA).
  std::uint8_t oamAddr = 0;
  // A write to $2004 taken while the chip renders, on its way to OAM: the dots to its
  // landing, three after the access and four under the alignment PpuInputs names, 0 for
  // none. Where it lands on a dot the chip reads OAM on, the byte on the OAM bus is
  // written at the OAM address in place of the read and the address steps as the
  // evaluation would step it, one byte inside a sprite's copy and a sprite otherwise; on
  // a dot the chip reads secondary OAM on, nothing changes; on dots 321-340 and the
  // pre-render line's dots 1-256 the address steps a sprite and no byte is written (NESdev
  // wiki, "PPU registers", OAMDATA: a write during rendering bumps the address; Visual
  // 2C02: the byte written and the dot).
  std::uint8_t oamWriteLag = 0;
  // A write to $2001 that turns rendering off on a picture line or the pre-render line,
  // on its way to the chip's address into OAM: the dots to the switch, 0 for none, and
  // the master cycle of the dot the write's access fell on. The chip addresses OAM
  // through the secondary pointer on the dots it reads or writes secondary OAM and
  // through the OAM address otherwise; the switch back to the OAM address lands as the
  // first dot after the write's access ends under alignment 0 and as the second ends
  // under alignment 1, and where that dot accesses secondary OAM the pointer's row is
  // copied over the OAM address's row; under alignments 2 and 3 it lands inside the
  // second dot and no row changes. The switch also ends the evaluation's step on the
  // second dot, and under alignments 1, 2 and 3 steps the OAM address or the pointer by
  // one more, except that under alignment 1 a write on an odd dot steps nothing and
  // under alignment 0 a write on an odd dot makes the first dot's step a step of one
  // (NESdev wiki, "Errata", OAM: the OAM1ADDR row corrupted on some alignments; Visual
  // 2C02: the alignments, the dots and the rows).
  std::uint8_t oamSwitchLag = 0;
  std::uint8_t oamSwitchCycle = 0;
  // The scroll file (NESdev wiki, "PPU scrolling", PPU internal registers): the current
  // address `v` and the temporary address `t`, 15 bits each, the fine X scroll `x`,
  // 3 bits, and the write toggle `w`, which says whether the next write to $2005 or
  // $2006 is the first or the second of its pair. A $2007 access reaches the low 14
  // bits of `v`.
  std::uint16_t v = 0;
  std::uint16_t t = 0;
  std::uint8_t x = 0;
  bool w = false;
  // A $2006 second write's load of `v` from `t` on its way: the dots still to pass before
  // it, 0 for none. The load falls on the third dot after the write's access, after that
  // dot's own moves of `v`; where the dot steps coarse X or Y, the stepped component of
  // both `v` and `t` becomes the AND of the step's result and `t`'s, and where the dot
  // copies from `t`, `v` takes the whole of `t` (NESdev wiki, "PPU scrolling", $2006
  // second write; "Errata", PPU-internal bus conflicts; Visual 2C02: the load in the dot
  // after the port select rises).
  std::uint8_t addressLoadLag = 0;
  // The byte the next read of $2007 answers, loaded on the strobe dot of the read before
  // it (NESdev wiki, "PPU registers", The PPUDATA read buffer).
  std::uint8_t readBuffer = 0;
  // The PPU's I/O bus: the byte every port write loads and every read of a write-only
  // port answers; a read of $2002 loads its bits 7-5, a read of $2004 or of $2007
  // through the read buffer loads it whole, and a palette read through $2007 loads its
  // bits 5-0 (NESdev wiki, "Open bus behavior", PPU open bus; "PPU registers", Reading
  // palette RAM).
  std::uint8_t ioLatch = 0;
  // For each bit of the I/O bus, bit 0 first, the dots left before it decays to zero:
  // reloaded by every access that drives the bit, from the count the machine was built
  // with, and 0 once the bit has decayed or when it has never been driven. A read of a
  // write-only port drives nothing and reloads nothing. A set bit decays to zero (NESdev
  // wiki, "PPU registers", MMIO registers: the bus is a dynamic latch, and at least one
  // bit of it decays after 3 to 30 ms; the ppudecay test program writes a byte to $2002
  // and counts until a read of $2000 answers another).
  std::array<std::uint32_t, 8> ioLatchDecay{};
  // The warm-up window: while it stands, writes to $2000, $2001, $2005 and $2006 have
  // no effect and the read buffer is held at zero. It opens at power-on and at reset
  // and closes at dot 1 of scanline 261 (NESdev wiki, "PPU power up state"; "PPU
  // registers", the opening paragraph).
  bool warmingUp = true;
  // Where the frame counter is: the dot within the scanline, 0-340, the scanline within
  // the frame, 0-261, and the parity, which toggles as each frame ends (NESdev wiki,
  // "PPU frame timing", Even/Odd Frames). At power-on and after reset the counter is
  // at dot 0 of scanline 0 of an even frame (NESdev wiki, "PPU power up state").
  std::uint16_t dot = 0;
  std::uint16_t scanline = 0;
  bool odd = false;
  // The console's 2 KB of nametable RAM, reached through the board's CIRAM lines (NESdev
  // wiki, "Cartridge connector", Signal descriptions: CIRAM /CE and CIRAM A10).
  std::array<std::uint8_t, 2048> ciram{};
  // The 32 entries of palette RAM at $3F00-$3F1F, repeated through $3FFF, six bits
  // each; entry 0 of each sprite palette is the storage of entry 0 of the background
  // palette beside it, so the array holds $3F10, $3F14, $3F18 and $3F1C at $3F00,
  // $3F04, $3F08 and $3F0C (NESdev wiki, "PPU palettes", Palette RAM; "PPU memory
  // map").
  std::array<std::uint8_t, 32> palette{};
  // The 256 bytes of object attribute memory, four to a sprite, reached through $2003
  // and $2004 (NESdev wiki, "PPU memory map", OAM). A sprite's byte 2 is five bits in
  // the chip, 7-5 and 1-0: the array keeps the byte as written, and a read of $2004
  // answers those five with bits 4-2 clear (NESdev wiki, "PPU OAM", Byte 2 -
  // Attributes).
  std::array<std::uint8_t, 256> oam{};
  // For each eight-byte row of OAM, the dots left before its bytes decay to 0: reloaded
  // by every access to the row, from the count the machine was built with, and 0 once
  // the row has decayed or when the count is 0, which holds every row for ever. The chip
  // accesses a row as the evaluation reads it, every row once a line while it renders,
  // and the row at the OAM address on every dot while it does not; a read or write of
  // $2004 accesses the row at the address (NESdev wiki, "PPU OAM", Dynamic RAM decay;
  // "Errata", OAM: the row at OAMADDR persists because the chip accesses it every dot).
  std::array<std::uint32_t, 32> oamRowDecay{};
  // What the chip keeps of the tile it is fetching, each from its read until the next
  // read of its kind: the nametable byte, which names the tile; the two bits of the
  // attribute byte that are the tile's palette, selected as the byte is read by bit 1
  // of `v`'s coarse X and bit 1 of its coarse Y; and the tile's row of pixels as its two
  // pattern bytes, [0] the byte of the pixels' low bits and [1] the byte of their high
  // bits (NESdev wiki, "PPU rendering", Cycles 1-256; "PPU attribute tables"; "PPU
  // pattern tables"; Brad Taylor's NTSC 2C02 technical reference, Playfield render
  // pipeline details: the palette select data is selected from the fetched byte as it
  // is latched).
  std::uint8_t nametableLatch = 0;
  std::uint8_t attributeLatch = 0;
  std::array<std::uint8_t, 2> patternLatch{};
  // The background's shift registers. `patternShift` is the two 16-bit registers, [0]
  // for the pixels' low bits and [1] for their high bits: a reload puts a pattern byte
  // in the high eight bits with the tile's leftmost pixel at bit 8, a shift moves every
  // bit one place toward bit 0, and bit 15 then takes a 0 in [0] and a 1 in [1].
  // `attributeShift` is the two 8-bit registers that carry a pixel's palette beside it,
  // each taking at bit 7 its bit of `attributeFeed`, the two 1-bit latches a reload
  // fills from `attributeLatch`. The fine X scroll picks the pixel: bit `x` of each
  // register (NESdev wiki, "PPU rendering", Picture region and its notes).
  std::array<std::uint16_t, 2> patternShift{};
  std::array<std::uint8_t, 2> attributeShift{};
  std::uint8_t attributeFeed = 0;
  // The pixels on their way to the picture: [0] the one selected on the last dot and [1]
  // the one selected on the dot before it. A pixel is a palette address: 0 when it is
  // transparent, and otherwise the pattern's two bits under the palette's two, with bit 4
  // set for a sprite's. A position's pixel is selected two dots behind the counter and
  // reaches the picture four behind it (NESdev wiki, "PPU rendering", Cycles 1-256: the
  // shifters first shift on cycle 2, where sprite 0 hit takes the image to start, and
  // the first pixel is output during cycle 4).
  std::array<std::uint8_t, 2> pixelPipeline{};
  // The address lines as the chip last drove them, and the console's address latch. On
  // the first dot of an access the chip drives all fourteen lines and the latch captures
  // the low eight; on the second the low eight lines carry the data, the chip drives the
  // high six, and the cartridge and the nametable RAM are addressed by those six over the
  // latch. On a dot the chip makes no access on, the lines carry the low fourteen bits
  // of `v` and the latch keeps what it captured. `addressPins` keeps its low eight bits
  // as an address last put them (NESdev wiki, "PPU rendering", PPU address bus contents;
  // "PPU pinout", Signal descriptions).
  std::uint16_t addressPins = 0;
  std::uint8_t addressLatch = 0;
  // The $2007 accesses the chip has taken and not yet made, two at most, each in the
  // first entry free when it was taken; an entry whose kind is None holds nothing.
  std::array<PpuDataAccess, 2> dataAccess{};
  // Secondary OAM, the 32 bytes a line's evaluation fills with the next line's sprites,
  // four bytes each in OAM's order, cleared to $FF on dots 1-64 and read into the output
  // units on dots 257-320. `secondaryAddress` is the chip's pointer into it: the byte the
  // clear writes next on dots 1-64, the byte the next copied byte goes to on dots 65-256,
  // 32 once eight sprites are found and the writes stop, the byte the slot reads reach on
  // dots 257-320 and 0 from dot 321; it keeps its value while rendering is disabled, and
  // names the row of OAM the pre-render line's dot 0 copies into (NESdev wiki, "PPU OAM",
  // Internal operation; "PPU sprite evaluation", Details; "Errata", OAM: the OAM1ADDR row
  // copied to the OAM2ADDR row on pre-render dot 0; Visual 2C02).
  std::array<std::uint8_t, 32> secondaryOam{};
  std::uint8_t secondaryAddress = 0;
  // The byte on the chip's OAM bus: what its last access to OAM or secondary OAM read,
  // and what a read of $2004 answers while the chip renders (NESdev wiki, "PPU
  // registers", OAMDATA; "PPU sprite evaluation", Details).
  std::uint8_t oamBus = 0;
  // Where a line's evaluation stands: the bytes of a sprite still to be read after its Y
  // was found in range, 3 to 0, and whether every sprite has been looked at, after which
  // the evaluation reads a Y every other dot and copies nothing (NESdev wiki, "PPU
  // sprite evaluation", Details).
  std::uint8_t copyLeft = 0;
  bool evaluationDone = false;
  // The chip's two sprite 0 flags: whether the first sprite a line's evaluation looked
  // at, sprite 0 while the OAM address is 0, was found in range for the next line, and
  // whether it was for the line being drawn, which dot 257 copies from the first and
  // the hit consults (NESdev wiki, "PPU OAM", Internal operation; "PPU registers",
  // OAMADDR, Values during rendering).
  bool sprite0Next = false;
  bool sprite0Current = false;
  // The eight sprite output units, unit 0 the frontmost, each loaded on dots 257-320
  // from its slot of secondary OAM for the next line (NESdev wiki, "PPU OAM", Internal
  // operation; "PPU sprite priority", Detailed internals of the sprite priority quirk).
  std::array<SpriteUnit, 8> spriteUnits{};
  [[nodiscard]] bool operator==(const PpuState&) const noexcept = default;
};

// What the chip reaches through and does not hold: the board with its cartridge, for
// the PPU's address space; the CHR RAM the board writes; the dots a bit of the I/O bus
// holds its charge after an access drives it, from the machine's config, 0 holding it
// for ever; the picture's storage, kPictureDots entries the chip writes each dot's
// value into as it resolves the dot, or empty, with which the chip resolves every dot,
// stores none, and runs exactly as it does with the storage; and the master cycle of
// the dot under way that a CPU access to a port falls on, 0 to 3, which the machine
// takes from its alignment and a bare chip's caller leaves at 1: at 0 the dot has not
// ticked yet, a $2007 access counts one tick more to each of its dots, a $2004 write
// while the chip renders lands a dot later, and a $2001 write reaches the picture's choice
// of pixel and the pixel's selection's two layers' bits a dot later; at 3 a $2007 access
// of the same kind as one standing at its address dot is dropped (PpuDataAccess); at 2
// and 3 a $2001 write that enables rendering reaches the picture's choice a dot later.
// Last, the dots a row of OAM holds its bytes after the chip last accessed it, from the
// machine's config, 0 holding them for ever.
struct PpuInputs {
  Board& board;
  const Cartridge& cartridge;
  std::span<std::uint8_t> chrRam;
  std::uint32_t busDecayDots;
  std::span<std::uint16_t> picture{};
  std::uint8_t accessCycle = 1;
  std::uint32_t oamDecayDots = 0;
};

// What a dot was, beyond one more of the frame: the dot that resolved the picture's
// first position, dot 4 of scanline 0; the dot the vertical blank begins on, dot 1 of
// scanline 241, where the flag is set; the dot that ended the frame, taking the counter
// to dot 0 of scanline 0; or none of these, as most dots are. No dot is two of them.
enum class PpuDotEvent : std::uint8_t { None, PictureBegun, VerticalBlank, FrameEnded };

// The chip after the reset line: $2000, $2001 with any write of it still short of the
// frame counter or the picture, the temporary address, the fine X scroll, the write
// toggle and the read buffer cleared, any $2007 access, $2006 load, $2004 write or switch
// of the chip's address into OAM on its way dropped, the counter at dot 0 of scanline 0
// of an even frame, and the warm-up window open; the vertical-blank, sprite 0 hit and
// sprite overflow flags, the OAM address, the current address, the I/O bus with its
// decay, the fetch latches, the shift registers, the pixels on their way to the picture,
// the address lines, secondary OAM with the evaluation's place and the pointer, the OAM
// bus, the sprite 0 flags, the output units, every memory and OAM's decay counts keep
// what they hold (NESdev wiki, "PPU power up state", Initial Register Values, the After
// Reset column and the note on the internal reset signal).
void ppuReset(PpuState& state) noexcept;

// A CPU write to port `port`, 0-7, the address's low three bits. Every write loads the
// I/O bus whole. $2000, $2001, $2005 and $2006 then take the value as PpuState says,
// unless the warm-up window stands, a $2001 write reaching the frame counter and the
// picture's readers on their own dots and a $2006 second write loading `v` on its third;
// $2003 sets the OAM address; $2004 stores at the OAM address and steps it, or while the
// chip renders is taken for the chip's own dots (PpuState::oamWriteLag); $2007 takes a
// write through the chip's address space at `v`, which the chip makes on its own dots
// and steps `v` with (PpuDataAccess), or while the chip renders lands nothing and steps
// `v` as the fetches do; a write to $2002 loads the bus and nothing else.
void ppuWrite(PpuState& state, std::uint8_t port, std::uint8_t value, const PpuInputs& inputs);

// A CPU read of port `port`. $2002 answers the vertical-blank flag in bit 7, the sprite 0
// hit flag in bit 6 and the sprite overflow flag in bit 5 over the I/O bus's low five
// bits, then clears the vertical-blank flag and the write toggle; $2004 answers the OAM
// byte at the OAM address, a sprite's byte 2 with bits 4-2 clear, or the byte on the
// chip's OAM bus while the chip renders; $2007 answers the read buffer, or a palette
// entry at once under the bus's top two bits, and takes a read through the chip's
// address space at `v`, which the chip makes on its own dots, refilling the buffer and
// stepping `v` (PpuDataAccess), or while the chip renders makes no access and steps `v`'s
// coarse X and Y together; every other port answers the I/O bus as it stands.
[[nodiscard]] std::uint8_t ppuRead(PpuState& state, std::uint8_t port, const PpuInputs& inputs);

// What a read of port `port` would answer, with nothing moved: the flag, the toggle,
// the read buffer, the address and the I/O bus all stay as they are.
[[nodiscard]] std::uint8_t ppuPeekRegister(const PpuState& state, std::uint8_t port) noexcept;

// One dot. Steps the frame counter, going from dot 339 of scanline 261 straight to dot
// 0 of scanline 0 on an odd frame with rendering enabled; sets the vertical-blank flag
// at dot 1 of scanline 241 unless a read of $2002 is under way on the CPU's bus, and
// clears it, the sprite 0 hit flag and the sprite overflow flag and closes the warm-up
// window at dot 1 of scanline 261.
//
// With rendering enabled, on scanlines 0-239 and 261, runs the background's dot. An
// access through the board is two dots, the address and then the read. Dots 1-256 and
// 321-336 fetch a tile every eight: its nametable byte, its attribute byte and its two
// pattern bytes. Each eight dots from 257 to 320 open with two nametable fetches, the
// first kept and the second dropped, as dots 337-340 are; the four dots that follow
// them in each eight fetch a sprite's two pattern bytes. Dot 0 of scanlines 0-240
// drives the address of the next pattern fetch and reads nothing, and the dot an odd
// frame reaches by its skip makes the read dot 340 would have. The shift registers
// shift on dots 2-257 and 322-337 and reload on every eighth dot from 9 to 257 and on
// dots 329 and 337. `v` steps its coarse X on every eighth dot from 8 to 256 and on
// dots 328 and 336, steps its Y on dot 256, takes `t`'s horizontal bits on dot 257 and,
// on scanline 261, `t`'s vertical bits on each of dots 280-304. A write to $2001 counts
// for the skip and for all of this from the third dot after its access.
//
// With rendering enabled, on scanlines 0-239, runs the sprites' evaluation beside the
// background: dots 1-64 clear secondary OAM to $FF, and from dot 65 each odd dot reads
// OAM at the OAM address and each even dot copies a sprite found in range for the next
// line into secondary OAM, eight at most, a ninth found setting the overflow flag by
// the search's own fault. On dots 257-320 of scanlines 0-239 and 261 each eight reads a
// slot of secondary OAM into an output unit, its attribute on the third dot, its X on
// the fourth and its two pattern bytes by the fetches, 0 for a slot whose sprite has no
// row on the line, and holds the OAM address at 0. On each of dots 2-257 of scanlines
// 0-239 the units count down and shift, the frontmost opaque sprite pixel meets the
// background's in the priority multiplexer, and sprite 0 hit is set where both are
// opaque with sprite 0 in the first unit, at every position but 255.
//
// Makes the dots of the $2007 accesses the chip holds: on an access's address dot
// drives the lines and the latch from `v` and presents the board the address alone; on
// its strobe dot reads the latched address into the read buffer, held at zero through
// the warm-up, or writes the byte there, a palette entry taking it with no strobe to
// the board, and steps `v`. On a dot that makes no access, the lines take `v` as it
// stands and the board is presented the new address when they change; the accesses are
// a fetch's two dots, dot 0 of scanlines 0-240 and a $2007 access's two. While the chip
// renders a $2007 access makes no dots of its own: on its strobe dot `v` steps coarse X
// and Y together, a step the dot makes itself not made twice, and the buffer and the
// board are untouched.
//
// Lands the writes on their way (PpuState's lag counts): a $2006 second write's load of
// `v` on its third dot, after the dot's own moves of `v`, a component the dot stepped
// becoming in `v` and `t` the AND of the step's result and `t`'s; a $2004 write taken
// while the chip renders on its third dot, the byte on the OAM bus written at the OAM
// address where the dot reads OAM, with the step the evaluation would make; and the
// switch of the chip's address into OAM a write turning rendering off makes, on the
// first or second dot after the access by the alignment, copying the pointer's row over
// the OAM address's row where the dot accesses secondary OAM. On the pre-render line's
// dot 0 with rendering enabled copies the OAM address's row over the pointer's. Counts
// each row of OAM a dot closer to its decay, recharging the row the evaluation reads and,
// while the chip is not rendering, the row at the OAM address.
//
// Resolves the picture's position for the dot on dots 4-259 of scanlines 0-239, and
// stores it when `inputs` carries the picture: position x of line y on dot x + 4 of
// scanline y. With rendering enabled its value is the multiplexer's pixel, selected two
// dots earlier, or the backdrop, palette entry 0, where that pixel is transparent; with
// rendering disabled the backdrop, or the entry the low 14 bits of `v` name while they
// are in $3F00-$3FFF; each under greyscale as $2001 stood two dots before and the
// emphasis bits as they stood three before, the choice itself as the rendering bits
// stood four or five before (PpuState: the picture's readers). Counts each bit of the I/O
// bus a dot closer to its decay, and answers what the dot was (PpuDotEvent).
//
// NESdev wiki, "NMI", Operation; "PPU frame timing", Even/Odd Frames and VBL Flag
// Timing; "PPU power up state"; "PPU registers", PPUMASK, PPUSTATUS and OAMADDR; "PPU
// rendering", Drawing overview, Rendering disabled, Line-by-line timing and PPU address
// bus contents, and its frame timing diagram with its notes; "PPU scrolling", Register
// controls, Wrapping around, $2006 second write and $2007 reads and writes; "PPU
// palettes", Backdrop override; "PPU OAM", Dynamic RAM decay; "PPU sprite evaluation";
// "PPU sprite priority"; "PPU pinout", Signal descriptions; "Errata", OAM and PPU-internal
// bus conflicts; blargg's nmi_sync demo and Fiskbit's oam_flicker_test, their readmes;
// Visual 2C02.
PpuDotEvent ppuTickDot(PpuState& state, bool statusRead, const PpuInputs& inputs);

// The chip's NMI output, true while it is pulled low: the vertical-blank flag set and
// $2000 bit 7 set (NESdev wiki, "NMI", Operation).
[[nodiscard]] constexpr bool ppuNmiAsserted(const PpuState& state) noexcept {
  return state.vblank && (state.ctrl & 0x80u) != 0;
}

}  // namespace neasant
