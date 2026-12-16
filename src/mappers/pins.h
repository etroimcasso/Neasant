#pragma once

// What the boards share on the pins: the console's two CIRAM lines driven from the
// arrangement a solder pad or a register names, a byte of CHR ROM or RAM answered on
// the PPU pins, the PRG RAM window answered on the CPU pins, the byte a latch takes
// from a write on a board with bus conflicts, the submapper's word on those conflicts,
// and the mask a bank register keeps. Each board decides which to call and with what;
// nothing here holds state.

#include "neasant/nes/cartridge.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace neasant::boards {

// Drives CIRAM /CE from PPU /A13 and CIRAM A10 from the arrangement: PPU A11 under
// horizontal mirroring, PPU A10 under vertical, low on every address under the lower
// single-screen value and high under the upper. Under four-screen the console's RAM
// is not reached: the board carries its own (NESdev wiki, "Cartridge connector",
// Signal descriptions; "Mirroring", Horizontal, Vertical, Single-Screen and 4-Screen).
// `Other` is answered by a board that drives the lines itself and is never passed here;
// the switch takes it with the lower single screen.
inline void driveCiram(PpuPins& pins, Mirroring arrangement) noexcept {
  const auto address = static_cast<std::size_t>(pins.address);
  pins.ciramEnable = (address & 0x2000) != 0;
  switch (arrangement) {
    case Mirroring::Horizontal:
      pins.ciramA10 = (address & 0x0800) != 0;
      break;
    case Mirroring::Vertical:
      pins.ciramA10 = (address & 0x0400) != 0;
      break;
    case Mirroring::SingleScreenLower:
    case Mirroring::Other:
      pins.ciramA10 = false;
      break;
    case Mirroring::SingleScreenUpper:
      pins.ciramA10 = true;
      break;
    case Mirroring::FourScreen:
      pins.ciramEnable = false;
      pins.ciramA10 = false;
      break;
  }
}

// Answers a pattern-table access from the byte at `offset` into the cartridge's CHR: a
// read drives the data lines from the ROM, or from `chrRam` when the cartridge carries
// RAM in place of ROM; a write lands in the RAM and leaves the ROM as it is. An
// address alone, with neither strobe low, moves nothing. The caller has reduced the
// address to the offset its banking gives.
inline void accessChr(const Cartridge& cartridge, PpuPins& pins,
                      std::span<std::uint8_t> chrRam, std::size_t offset) {
  if (!cartridge.chrRom.empty()) {
    if (pins.read) pins.data = cartridge.chrRom[offset];
  } else if (pins.write) {
    chrRam[offset] = pins.data;
  } else if (pins.read) {
    pins.data = chrRam[offset];
  }
}

// Answers a CPU access to the PRG RAM window from the byte at `offset` into `prgRam`,
// which repeats through the window when it is smaller: a write lands and a read drives
// the data lines. The RAM's size is a power of two, the board's refusals having seen
// to it.
inline void accessPrgRam(CpuPins& pins, std::span<std::uint8_t> prgRam, std::size_t offset) {
  std::uint8_t& byte = prgRam[offset & (prgRam.size() - 1)];
  if (pins.write) {
    byte = pins.data;
  } else {
    pins.data = byte;
  }
}

// Whether a board built from a header has bus conflicts: none under submapper 1, the
// AND under submapper 2, and under submapper 0 what the board's own page states for
// the board as made, `underZero` (NESdev wiki, "NES 2.0 submappers", 002, 003, 007 and 011:
// 0 unspecified, 1 no bus conflicts, 2 AND-type bus conflicts).
[[nodiscard]] inline bool conflictsBySubmapper(std::uint8_t submapper, bool underZero) noexcept {
  if (submapper == 1) return false;
  return submapper == 2 || underZero;
}

// The byte a latch takes from a write to $8000-$FFFF: the data lines as the CPU drives
// them, ANDed with the ROM's byte at the written address on a board with bus conflicts,
// where the ROM, enabled by /ROMSEL alone, drives its byte onto the same lines and both
// parts drive a 0 harder than a 1 (NESdev wiki, "Bus conflict", Emulating bus
// conflicts; "CNROM", Registers: "the value being written bitwise-AND'd with the PRG-ROM
// content at the address being written to"; "74161", Latch Implementation: the latch
// loads on /ROMSEL's rise while R/W is low).
[[nodiscard]] inline std::uint8_t latchedByte(const CpuPins& pins, std::uint8_t romByte,
                                              bool conflicts) noexcept {
  return conflicts ? static_cast<std::uint8_t>(pins.data & romByte) : pins.data;
}

// The bits a bank register keeps on a board with `banks` banks, a power of two: the
// lines the ROM has, a bit above them driving nothing (NESdev wiki, "UxROM", Registers:
// UNROM's register holds bits 2-0 and UOROM's bits 3-0; "CNROM", Registers: two bits on
// the board with up to 32 KB of CHR and four on the oversize board).
[[nodiscard]] inline std::uint8_t bankMask(std::size_t banks) noexcept {
  return static_cast<std::uint8_t>(banks - 1);
}

}  // namespace neasant::boards
