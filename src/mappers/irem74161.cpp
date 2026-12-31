#include "neasant/mappers/irem74161.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The PRG ROM's banks of 32 KB; a power of two, boardFor having refused anything else.
std::size_t prgBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.prgRom.size() / 32768;
}

// The CHR ROM's banks of 2 KB.
std::size_t chrBankCount(const Cartridge& cartridge) noexcept {
  return cartridge.chrRom.size() / 2048;
}

// The byte a read of $8000-$FFFF answers: the latch's bank (NESdev wiki, "INES Mapper 077",
// Registers: "P = PRG Reg (32k @ $8000)").
std::uint8_t romByte(const Irem74161& board, const Cartridge& cartridge, std::size_t address) {
  return cartridge.prgRom[board.prgBank * std::size_t{32768} + (address & 0x7FFF)];
}

}  // namespace

bool cpuCycle(Irem74161& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t>) {
  // NESdev wiki, "INES Mapper 077", Hardware: no PRG RAM; nothing below $8000 is the board's.
  if (!pins.romSelect()) return false;
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.write) {
    // Registers, "(** BUS CONFLICTS **)": "$8000-FFFF: [CCCC PPPP]"; "Bus conflict", Emulating
    // bus conflicts; "74161", Latch Implementation. Each field holds the bits its ROM has banks
    // for.
    const std::uint8_t driven =
        boards::latchedByte(pins, romByte(board, cartridge, address), true);
    board.prgBank =
        static_cast<std::uint8_t>(driven & 0x0F & boards::bankMask(prgBankCount(cartridge)));
    board.chrBank =
        static_cast<std::uint8_t>((driven >> 4) & boards::bankMask(chrBankCount(cartridge)));
    return true;
  }
  pins.data = romByte(board, cartridge, address);
  return true;
}

bool ppuAccess(Irem74161& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  // NESdev wiki, "INES Mapper 077", Hardware: "A 74138 divides the PPU's 16KiB of address space
  // into eight 2KiB regions. One of these goes straight to the CHR ROM; another goes straight
  // to the CIRAM", the other four the 8 KB of RAM; CHR Setup, the table: "$2800-$2FFF Internal
  // VRAM | $3000-$3FFF Open Bus"; "Cartridge connector", CIRAM A10 and /CE.
  const auto address = static_cast<std::size_t>(pins.address);
  switch (address >> 11) {
    case 0:
      // "$0000-$07FF $8000,ROM": the latch's 2 KB bank.
      pins.ciramEnable = false;
      pins.ciramA10 = false;
      boards::accessChr(cartridge, pins, chrRam, board.chrBank * std::size_t{2048} +
                                                     (address & 0x7FF));
      return true;
    case 1:
    case 2:
    case 3:
    case 4: {
      // $0800-$27FF, the board's RAM; "you do not need to care about the specific order of the
      // CHR-RAM banks", so it answers in address order.
      pins.ciramEnable = false;
      pins.ciramA10 = false;
      std::uint8_t& byte = chrRam[address - 0x0800];
      if (pins.write) {
        byte = pins.data;
      } else if (pins.read) {
        pins.data = byte;
      }
      return true;
    }
    case 5:
      // $2800-$2FFF, the console's RAM, its A10 the PPU's.
      pins.ciramEnable = true;
      pins.ciramA10 = (address & 0x0400) != 0;
      return false;
    default:
      // $3000-$3FFF reaches nothing.
      pins.ciramEnable = false;
      pins.ciramA10 = false;
      return false;
  }
}

Mirroring mirroring(const Irem74161&, const Cartridge&) noexcept {
  // NESdev wiki, "INES Mapper 077", CHR Setup: two nametables in the board's RAM at
  // $2000-$27FF and the console's two at $2800-$2FFF.
  return Mirroring::FourScreen;
}

bool irqAsserted(const Irem74161&) noexcept {
  return false;
}

std::int16_t audioLevel(const Irem74161&) noexcept {
  return 0;
}

}  // namespace neasant
