#pragma once

// The board a cartridge is on, as one value. Every board is a struct holding its own
// state, and `Board` is the variant over them; a board is added by declaring its struct,
// its three functions, its two queries, the IRQ output and the audio level, and, on a board
// whose chip pulls the data lines down, the query that says so, in its own header and naming
// it here. The console reaches a board only through the pins
// (cartridge.h): each CPU cycle and each PPU access is presented as it happens, and the
// board answers on the lines.

#include "neasant/mappers/axrom.h"
#include "neasant/mappers/bandai_fcg.h"
#include "neasant/mappers/bnrom.h"
#include "neasant/mappers/cnrom.h"
#include "neasant/mappers/color_dreams.h"
#include "neasant/mappers/cprom.h"
#include "neasant/mappers/fme7.h"
#include "neasant/mappers/g101.h"
#include "neasant/mappers/gxrom.h"
#include "neasant/mappers/h3001.h"
#include "neasant/mappers/irem74161.h"
#include "neasant/mappers/jf11.h"
#include "neasant/mappers/jf13.h"
#include "neasant/mappers/jf17.h"
#include "neasant/mappers/mapper70.h"
#include "neasant/mappers/mapper78.h"
#include "neasant/mappers/mapper87.h"
#include "neasant/mappers/mmc1.h"
#include "neasant/mappers/mmc2.h"
#include "neasant/mappers/mmc3.h"
#include "neasant/mappers/mmc4.h"
#include "neasant/mappers/mmc5.h"
#include "neasant/mappers/namco108.h"
#include "neasant/mappers/namco163.h"
#include "neasant/mappers/namco175.h"
#include "neasant/mappers/nes_event.h"
#include "neasant/mappers/nrom.h"
#include "neasant/mappers/ss88006.h"
#include "neasant/mappers/sunsoft1.h"
#include "neasant/mappers/sunsoft2.h"
#include "neasant/mappers/sunsoft3.h"
#include "neasant/mappers/sunsoft4.h"
#include "neasant/mappers/tam_s1.h"
#include "neasant/mappers/tc0190.h"
#include "neasant/mappers/tc0690.h"
#include "neasant/mappers/uxrom.h"
#include "neasant/mappers/vrc1.h"
#include "neasant/mappers/vrc24.h"
#include "neasant/mappers/vrc3.h"
#include "neasant/mappers/vrc6.h"
#include "neasant/mappers/vrc7.h"
#include "neasant/mappers/x1_005.h"
#include "neasant/mappers/x1_017.h"
#include "neasant/nes/cartridge.h"

#include <cstdint>
#include <span>
#include <variant>

namespace neasant {

using Board = std::variant<Nrom, Mmc1, Uxrom, Cnrom, Mmc3, Mmc5, Axrom, Mmc2, Mmc4, ColorDreams,
                           Cprom, BandaiFcg, Ss88006, Namco163, Vrc24, Vrc6, G101, Tc0190,
                           Bnrom, Tc0690, H3001, Gxrom, Sunsoft3, Sunsoft4, Fme7, Mapper70, Jf17,
                           Vrc3, Vrc1, Irem74161, Mapper78, X1005, X1017, Vrc7, Jf13, Mapper87,
                           Sunsoft2, TamS1, NesEvent, Namco108, Jf11, Sunsoft1, Namco175>;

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

// The level the board's sound hardware adds to the console's output, in the mixer's
// units, positive in the direction the 2A03's DACs rise in (ApuInputs::expansion in
// apu.h), as its sound unit holds it at the end of the cycle's presentation; a board with
// no sound hardware answers 0. On a Famicom the machine adds it to the mixer's sum every
// cycle; on an NES it is never asked, the 72-pin connector carrying no audio from the
// cartridge (NESdev wiki, "Cartridge connector", Comparison).
[[nodiscard]] std::int16_t boardAudioLevel(const Board& board) noexcept;

// Whether a board holds every data line low that nothing drives, which a board states by
// declaring `bool pullsDataLinesDown(const <Board>&) noexcept` beside its queries; a board
// that declares none leaves the lines floating, the console's last byte standing on them
// (NESdev wiki, "Open bus behavior", CPU open bus; "Taito X1-017", the lead, the one chip
// built that pulls them down).
template <class BoardType>
[[nodiscard]] constexpr bool pullsDataLinesDown(const BoardType&) noexcept {
  return false;
}

// Whether the board held pulls every undriven data line low, so a read the console and the
// board both leave alone answers 0 in place of the bus's last byte, the 2A03's own undriven
// bits included: $4015's bit 5, the ports' bits 7-5, the write-only registers and
// $4018-$401F. The machine asks once at construction, the answer fixed for the board's life.
[[nodiscard]] bool boardPullsDataLinesDown(const Board& board) noexcept;

}  // namespace neasant
