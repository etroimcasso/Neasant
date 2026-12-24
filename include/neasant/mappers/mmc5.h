#pragma once

// MMC5, mapper 5: Nintendo's ExROM boards. The chip banks the PRG ROM in one of four modes, one
// 32 KB bank, two 16 KB banks, a 16 KB bank over two 8 KB banks, or four 8 KB banks, through
// five registers at $5113-$5117; three of them map a page of PRG RAM in place of ROM when their
// bit 7 is clear, the RAM is up to 32 KB in 8 KB pages on one or two chips, and a pair of
// protect registers gates writes to it. It banks the CHR ROM in 1, 2, 4 or 8 KB units through
// twelve ten-bit registers at $5120-$512B, eight for the sprites and four for the background
// with 8x16 sprites, with two upper bits at $5130. A register at $5105 names each nametable's
// source: the console's two kilobytes, the chip's 1 KB of extended RAM at $5C00-$5FFF, or a
// fill tile and colour from $5106 and $5107; the extended RAM has four modes under $5104. The
// chip hears the console's writes to $2000 and $2001 for the sprite size and the rendering
// bits, watches the PPU's reads to detect each scanline, keeping an in-frame flag and a
// scanline counter that raises the IRQ output on the line $5203 names while $5204 has enabled
// it, counts the reads since the detection to tell the sprites' fetches from the background's,
// and multiplies two bytes at $5205 and $5206 (NESdev wiki, "MMC5": Banks, Registers, CHR
// Bankswitching, Scanline Detection and Scanline IRQ; "ExROM", Board Types).

#include "neasant/nes/cartridge.h"

#include <array>
#include <cstdint>
#include <span>

namespace neasant {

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
  // The multiplier's two factors, $5205 and $5206 as written; a read of either answers a byte
  // of their unsigned product, the low byte at $5205 and the high byte at $5206 (NESdev wiki,
  // "MMC5", Unsigned 8x8 to 16 Multiplier). 0 at power-on, values the page does not give.
  std::uint8_t multiplicand = 0;
  std::uint8_t multiplier = 0;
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
  // The 1 KB of extended RAM at $5C00-$5FFF: a nametable or the CPU's work RAM by the mode
  // (NESdev wiki, "MMC5", Internal extended RAM). Filled from the config's RAM seed at
  // power-on like every RAM.
  std::array<std::uint8_t, 1024> exram{};
  [[nodiscard]] bool operator==(const Mmc5&) const noexcept = default;
};

// The CPU's access on the pins. Answers true when the board decodes the address: a read of
// $8000-$FFFF drives the byte of the PRG ROM bank the mode and the window's register select,
// or of the PRG RAM page the register selects while its bit 7 is clear, and a write to such a
// page lands while the protect pair allows it; a read of $6000-$7FFF drives the RAM page
// $5113 selects and a write lands likewise; a RAM page the board's configuration has no chip
// for is nobody's and answers false. A write to $5100-$5107, $5113-$5117, $5120-$5130 or
// $5203-$5206 loads the register; a read of $5204 drives the status and clears the pending
// flag; a read of $5205 or $5206 drives a byte of the product; $5C00-$5FFF is the extended
// RAM under its mode, a read under modes 0 and 1 answering false and a write under them
// landing while the chip is in a frame. Every other address, the sound registers and the
// split registers among them, is nobody's and answers false with `data` untouched. The chip
// also hears the console's own addresses: bit 5 of a write to $2000 and bits 4-3 of a write
// to $2001 are kept; a write to $2001 with both rendering bits clear ends the frame the chip
// is in, one that sets either after both were clear ends it with the pending flag cleared and
// the scanline counter at 0, and so does a read of $FFFA or $FFFB, the interrupt vector's
// bytes, whoever reads them. Every presentation also counts the CPU cycles since the PPU last
// read, and the third without a read ends the frame (NESdev wiki, "MMC5": Scanline Detection
// and Scanline IRQ, PPU Data Substitution Enable, 8x16 mode enable).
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
// Every read presentation also feeds the scanline detector: three reads in a row of one
// address in $2000-$2FFF and then any read detect a scanline, which on the first detection of
// a frame sets the in-frame flag with the counter at 0 and the pending flag cleared, and
// otherwise counts the line, setting the pending flag when the count reaches $5203 and ending
// the frame when it reaches 240; the reads since the detection are counted for the pattern
// access above (NESdev wiki, "MMC5", Scanline Detection and Scanline IRQ; CHR Bankswitching).
// A presentation with neither strobe low, an address alone, drives the lines and reads and
// writes nothing.
bool ppuAccess(Mmc5& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam);

// The arrangement the nametable mapping register spells over the console's two kilobytes: a
// single screen when the four nametables name one kilobyte, Horizontal when $2000 and $2400
// share one and $2800 and $2C00 the other, Vertical when $2000 and $2800 share one and $2400
// and $2C00 the other, and Other for every other pattern and whenever a nametable is mapped to
// the extended RAM or to fill mode.
[[nodiscard]] Mirroring mirroring(const Mmc5& board, const Cartridge& cartridge) noexcept;

// The board's IRQ output: low while the pending flag and the enable are both set.
[[nodiscard]] bool irqAsserted(const Mmc5& board) noexcept;

// The level the board's sound hardware adds to the console's output, in the mixer's units
// (ApuInputs::expansion in apu.h): 0.
[[nodiscard]] std::int16_t audioLevel(const Mmc5&) noexcept;

}  // namespace neasant
