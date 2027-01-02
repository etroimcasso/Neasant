#include "neasant/mappers/nes_event.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "authored_image.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// NES-EVENT on the pins and on the machine. Each case names the NESdev wiki page and
// section it is read from, "NES-EVENT", "MMC1", "Mirroring", "iNES", "NES 2.0", "APU Frame
// Counter" and "Cartridge connector".

namespace {

using neasant::Board;
using neasant::boardCpuCycle;
using neasant::boardFor;
using neasant::boardIrqAsserted;
using neasant::boardMirroring;
using neasant::boardPpuAccess;
using neasant::Cartridge;
using neasant::CartridgeOverrides;
using neasant::consoleClock;
using neasant::CpuPins;
using neasant::irqAsserted;
using neasant::makeCartridge;
using neasant::Mirroring;
using neasant::Nes;
using neasant::NesConfig;
using neasant::NesEvent;
using neasant::NesState;
using neasant::PpuPins;
using neasant::Region;
using neasant::nes_tests::authoredImage;
using neasant::nes_tests::inesHeader;
using neasant::nes_tests::nes2Header;
using neasant::nes_tests::placeProgram;
using neasant::nes_tests::prgAt;

using Bytes = std::vector<std::uint8_t>;
using Header = std::array<std::uint8_t, 16>;
using CpuAnswer = std::pair<bool, std::uint8_t>;

constexpr std::size_t kBank = 16384;

// One frame with rendering off, in master cycles.
constexpr std::uint64_t kFrame = consoleClock(Region::Ntsc).masterCyclesPerFrame;

// The prefix every refusal of a mapper that is not built opens with.
constexpr std::string_view kNotBuilt = " is not built; the boards built are 0 (NROM)";

// The count the timer raises its IRQ at under the tournament's switches.
constexpr std::uint32_t kTournamentCount = 0x28000000;

// The count the timer raises its IRQ at under `switches`: bit 29 set and the four switches
// in bits 28-25 (NESdev wiki, "NES-EVENT", Disch Notes, IRQ Counter).
constexpr std::uint32_t irqCountFor(std::uint8_t switches) {
  return 0x20000000u | static_cast<std::uint32_t>(switches) << 25;
}

Cartridge cartridgeFrom(const Header& header, std::size_t prgBytes, std::size_t chrBytes,
                        const CartridgeOverrides& overrides = {}) {
  const Bytes image = authoredImage(header, prgBytes, chrBytes);
  return makeCartridge(image, overrides);
}

// The message boardFor refuses a cartridge with.
std::string boardRefusal(const Cartridge& cartridge) {
  try {
    (void)boardFor(cartridge);
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return "(accepted)";
}

// The message the machine's construction refuses a config with.
std::string buildRefusal(const NesConfig& config) {
  try {
    (void)Nes(config);
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return "(accepted)";
}

// The message restore refuses a state with.
std::string restoreRefusal(Nes& machine, const NesState& state) {
  try {
    machine.restore(state);
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return "(accepted)";
}

// A CPU read on the pins with the data lines holding $5A beforehand, so a read the
// board leaves alone shows it.
CpuAnswer readCpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
                  std::span<std::uint8_t> prgRam) {
  CpuPins pins{.address = address, .data = 0x5A};
  const bool decoded = boardCpuCycle(board, cartridge, pins, prgRam);
  return {decoded, pins.data};
}

bool writeCpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
              std::uint8_t value, std::span<std::uint8_t> prgRam) {
  CpuPins pins{.address = address, .data = value, .write = true};
  return boardCpuCycle(board, cartridge, pins, prgRam);
}

std::pair<bool, PpuPins> readPpu(Board& board, const Cartridge& cartridge,
                                 std::uint16_t address, std::span<std::uint8_t> chrRam) {
  PpuPins pins{.address = address, .data = 0x5A, .read = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, chrRam);
  return {answered, pins};
}

std::pair<bool, PpuPins> writePpu(Board& board, const Cartridge& cartridge,
                                  std::uint16_t address, std::uint8_t value,
                                  std::span<std::uint8_t> chrRam) {
  PpuPins pins{.address = address, .data = value, .write = true};
  const bool answered = boardPpuAccess(board, cartridge, pins, chrRam);
  return {answered, pins};
}

// An address alone on the PPU's lines, with neither strobe low, as the chip presents it
// when the lines change.
PpuPins presentPpu(Board& board, const Cartridge& cartridge, std::uint16_t address,
                   std::span<std::uint8_t> chrRam) {
  PpuPins pins{.address = address, .data = static_cast<std::uint8_t>(address & 0xFF)};
  (void)boardPpuAccess(board, cartridge, pins, chrRam);
  return pins;
}

// The cycle the CPU spends between two stores, its next opcode fetch at the least: a read
// of $0000, which the board answers false, so the next write is not on the cycle after a
// write.
void tick(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam) {
  EXPECT_EQ(readCpu(board, cartridge, 0x0000, prgRam), (CpuAnswer{false, 0x5A}));
}

// One write to the serial port carrying `bit`, then a tick.
void writeBit(Board& board, const Cartridge& cartridge, std::uint16_t address, std::uint8_t bit,
              std::span<std::uint8_t> prgRam) {
  EXPECT_TRUE(writeCpu(board, cartridge, address, bit, prgRam));
  tick(board, cartridge, prgRam);
}

// The five writes that load `value` into the register `address` selects, bit 0 first,
// each followed by a tick: ten CPU cycles (NESdev wiki, "MMC1", Interface).
void load(Board& board, const Cartridge& cartridge, std::uint16_t address, std::uint8_t value,
          std::span<std::uint8_t> prgRam) {
  for (unsigned bit = 0; bit < 5; ++bit) {
    writeBit(board, cartridge, address, static_cast<std::uint8_t>((value >> bit) & 1u), prgRam);
  }
}

// A write of $80 to $8000, then a tick: two CPU cycles (NESdev wiki, "MMC1", Load
// register).
void resetPort(Board& board, const Cartridge& cartridge, std::span<std::uint8_t> prgRam) {
  EXPECT_TRUE(writeCpu(board, cartridge, 0x8000, 0x80, prgRam));
  tick(board, cartridge, prgRam);
}

// An iNES header naming mapper 105 with 256 KB of PRG ROM, no CHR ROM (8 KB of CHR RAM),
// horizontal mirroring and byte 8 zero (8 KB of PRG RAM), the library's shape.
Header eventHeader(bool battery = false) {
  return inesHeader({.prgUnits = 16, .chrUnits = 0, .mapper = 105, .battery = battery});
}

// Writes the NMI, reset and IRQ vectors at the top of 16 KB bank `bank`.
void writeVectors(Bytes& image, std::size_t bank, std::uint16_t nmi, std::uint16_t reset,
                  std::uint16_t irq) {
  const std::size_t top = bank * kBank + 0x3FFA;
  const std::array<std::uint16_t, 3> vectors{nmi, reset, irq};
  for (std::size_t slot = 0; slot < vectors.size(); ++slot) {
    prgAt(image, top + slot * 2) = static_cast<std::uint8_t>(vectors[slot] & 0xFF);
    prgAt(image, top + slot * 2 + 1) = static_cast<std::uint8_t>(vectors[slot] >> 8);
  }
}

// An image under `header` of sixteen 16 KB banks, bank b marked with $10 + b at its offset
// 0 and $40 + b at its offset $3FFF, then the three vectors written to `entry` at the top
// of bank 15 and of bank 1, the locked state's $FFFA-$FFFF, so banks 1 and 15 carry
// `entry`'s high byte at $3FFF in place of their mark.
Bytes markedImage(const Header& header, std::uint16_t entry = 0x8000) {
  Bytes image = authoredImage(header, 16 * kBank, 0, entry);
  for (std::size_t b = 0; b < 16; ++b) {
    prgAt(image, b * kBank) = static_cast<std::uint8_t>(0x10 + b);
    prgAt(image, b * kBank + 0x3FFF) = static_cast<std::uint8_t>(0x40 + b);
  }
  writeVectors(image, 15, entry, entry, entry);
  writeVectors(image, 1, entry, entry, entry);
  return image;
}

// A marked image entering at $C100 with `program` at offset $100 of every bank, and, when
// given, `irqHandler` at offset $180 of every bank with the IRQ vector of banks 1 and 15
// pointing at $C180, so the program runs whichever bank stands at $C000.
Bytes programImage(std::span<const std::uint8_t> program,
                   std::span<const std::uint8_t> irqHandler = {}) {
  Bytes image = markedImage(eventHeader(), 0xC100);
  for (std::size_t b = 0; b < 16; ++b) {
    placeProgram(image, b * kBank + 0x100, program);
    if (!irqHandler.empty()) placeProgram(image, b * kBank + 0x180, irqHandler);
  }
  if (!irqHandler.empty()) {
    writeVectors(image, 15, 0xC100, 0xC100, 0xC180);
    writeVectors(image, 1, 0xC100, 0xC100, 0xC180);
  }
  return image;
}

// The NES-EVENT a board holds.
const NesEvent& eventOf(const Board& board) {
  return std::get<NesEvent>(board);
}
NesEvent& eventOf(Board& board) {
  return std::get<NesEvent>(board);
}

// Appends the five stores of A to `address` that load A's low five bits into the register
// it selects, with LSR between them (`shifted`), or the same byte five times.
void appendLoad(Bytes& program, std::uint8_t value, std::uint16_t address, bool shifted) {
  program.insert(program.end(), {0xA9, value});
  const auto low = static_cast<std::uint8_t>(address & 0xFF);
  const auto high = static_cast<std::uint8_t>(address >> 8);
  for (int write = 0; write < 5; ++write) {
    program.insert(program.end(), {0x8D, low, high});
    if (shifted && write < 4) program.push_back(0x4A);
  }
}

// Appends LDA abs then STA zp: a byte of the window copied into work RAM.
void appendCopy(Bytes& program, std::uint16_t from, std::uint8_t to) {
  program.insert(program.end(), {0xAD, static_cast<std::uint8_t>(from & 0xFF),
                                 static_cast<std::uint8_t>(from >> 8), 0x85, to});
}

// The program case 15 runs: bit 4 written 0, then 1 (unlocked, held); the first chip's
// bank 0 read; the second chip selected and read under the MMC1's mode 3, then with the PRG
// bank register at 5; the first chip's 32 KB bank 1 read; the timer released; then a jump
// to itself at $C198.
Bytes bankingProgram() {
  Bytes program;
  appendLoad(program, 0x00, 0xA000, false);
  appendLoad(program, 0x10, 0xA000, true);
  appendCopy(program, 0x8000, 0x00);
  appendLoad(program, 0x18, 0xA000, true);
  appendCopy(program, 0x8000, 0x01);
  appendCopy(program, 0xC000, 0x02);
  appendLoad(program, 0x05, 0xE000, true);
  appendCopy(program, 0x8000, 0x03);
  appendLoad(program, 0x12, 0xA000, true);
  appendCopy(program, 0x8000, 0x04);
  appendCopy(program, 0xC000, 0x05);
  appendLoad(program, 0x08, 0xA000, true);
  program.insert(program.end(), {0x4C, 0x98, 0xC1});
  return program;
}

// NESdev wiki, "NES-EVENT": the infobox, Parts, Disch Notes, IRQ Counter; "NES 2.0
// submappers": no entry for mapper 105; "iNES", Flags 6.
TEST(NesEventBoard, BoardForRefusals) {
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 105}),
                                       8 * kBank, 0)),
            "NES-EVENT carries 256 KB of PRG ROM as two 128 KB chips; the header declares "
            "131072 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(
                nes2Header({.prgSize = 32, .chrSize = 0, .mapper = 105, .chrRamShift = 7}),
                32 * kBank, 0)),
            "NES-EVENT carries 256 KB of PRG ROM as two 128 KB chips; the header declares "
            "524288 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 16, .chrUnits = 1, .mapper = 105}),
                                       16 * kBank, 8192)),
            "NES-EVENT carries 8 KB of CHR RAM and no CHR ROM; the header declares 8192 bytes "
            "of CHR ROM and 0 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(eventHeader(), 16 * kBank, 0,
                                       {.chrRamBytes = std::size_t{16384}})),
            "NES-EVENT carries 8 KB of CHR RAM and no CHR ROM; the header declares 0 bytes of "
            "CHR ROM and 16384 of CHR RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(eventHeader(), 16 * kBank, 0,
                                       {.prgRamBytes = std::size_t{16384}})),
            "NES-EVENT carries 8 KB of PRG RAM or none; the header declares 16384 bytes");
  EXPECT_EQ(boardRefusal(cartridgeFrom(eventHeader(), 16 * kBank, 0,
                                       {.dipSwitches = std::uint8_t{16}})),
            "NES-EVENT's DIP switches are four bits, 0 to 15, bit 0 switch A to bit 3 switch D; "
            "the config names 16");
  EXPECT_EQ(boardRefusal(cartridgeFrom(eventHeader(), 16 * kBank, 0,
                                       {.mirroring = Mirroring::FourScreen})),
            "NES-EVENT has no four-screen RAM");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 16,
                                                   .chrUnits = 0,
                                                   .mapper = 105,
                                                   .alternativeNametables = true}),
                                       16 * kBank, 0)),
            "NES-EVENT has no alternative nametable layout; a mirroring in the config overrides "
            "the header's bits");
  EXPECT_EQ(boardRefusal(cartridgeFrom(nes2Header({.prgSize = 16,
                                                   .chrSize = 0,
                                                   .mapper = 105,
                                                   .submapper = 1,
                                                   .prgRamShift = 7,
                                                   .chrRamShift = 7}),
                                       16 * kBank, 0)),
            "no submapper of mapper 105 is defined; the header names 1");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.chrUnits = 1}), kBank, 8192,
                                       {.dipSwitches = std::uint8_t{4}})),
            "mapper 0 has no DIP switches; NES-EVENT, mapper 105, has four");
  EXPECT_EQ(boardRefusal(cartridgeFrom(inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 1}),
                                       8 * kBank, 0, {.dipSwitches = std::uint8_t{0}})),
            "mapper 1 has no DIP switches; NES-EVENT, mapper 105, has four");
  const std::string unbuilt = boardRefusal(cartridgeFrom(inesHeader({.mapper = 255}), kBank, 8192));
  EXPECT_TRUE(unbuilt.starts_with("mapper 255" + std::string(kNotBuilt))) << unbuilt;
  EXPECT_NE(unbuilt.find("66 (GxROM), 67 (Sunsoft-3), 68 (Sunsoft-4), 69 (FME-7), "
                         "70 (Family Trainer, Kamen Rider Club), 72 (JF-17), "
                         "73 (VRC3), 75 (VRC1), 76 (NAMCOT-3446), 77 (Irem 74161), "
                         "78 (Holy Diver, Cosmo Carrier), 80 (X1-005), 82 (X1-017), 85 (VRC7), "
                         "86 (JF-13), 87 (J87), "
                         "88 (Namco 108, 128 KB CHR), 89 (Sunsoft-2, Sunsoft-3 board), "
                         "92 (JF-17, the bank at $C000), 93 (Sunsoft-2, Sunsoft-3R board), "
                         "95 (NAMCOT-3425), 97 (TAM-S1), 105 (NES-EVENT), "
                         "118 (TxSROM)"),
            std::string::npos)
      << unbuilt;
}

// NESdev wiki, "NES-EVENT": Parts and the infobox; "iNES", bytes 4, 5, 6 and 8; "NES 2.0",
// bytes 8, 10 and 11.
TEST(NesEventBoard, BoardForAcceptsTheCartridgesShape) {
  const std::array<Cartridge, 9> shapes{
      cartridgeFrom(eventHeader(), 16 * kBank, 0),
      cartridgeFrom(eventHeader(true), 16 * kBank, 0),
      cartridgeFrom(eventHeader(), 16 * kBank, 0, {.mirroring = Mirroring::SingleScreenUpper}),
      cartridgeFrom(eventHeader(), 16 * kBank, 0, {.mirroring = Mirroring::Vertical}),
      cartridgeFrom(eventHeader(), 16 * kBank, 0, {.prgRamBytes = std::size_t{0}}),
      cartridgeFrom(eventHeader(), 16 * kBank, 0, {.dipSwitches = std::uint8_t{0}}),
      cartridgeFrom(eventHeader(), 16 * kBank, 0, {.dipSwitches = std::uint8_t{15}}),
      cartridgeFrom(nes2Header({.prgSize = 16,
                                .chrSize = 0,
                                .mapper = 105,
                                .prgRamShift = 7,
                                .chrRamShift = 7}),
                    16 * kBank, 0),
      cartridgeFrom(nes2Header({.prgSize = 16, .chrSize = 0, .mapper = 105, .chrRamShift = 7}),
                    16 * kBank, 0),
  };
  for (const Cartridge& shape : shapes) {
    const Board board = boardFor(shape);
    ASSERT_TRUE(std::holds_alternative<NesEvent>(board));
    EXPECT_EQ(eventOf(board), NesEvent{});
  }
  const Cartridge& library = shapes[1];
  EXPECT_EQ(library.mapper, 105);
  EXPECT_EQ(library.submapper, 0);
  EXPECT_EQ(library.prgRom.size(), 262144u);
  EXPECT_TRUE(library.chrRom.empty());
  EXPECT_EQ(library.chrRamBytes, 8192u);
  EXPECT_EQ(library.prgRamBytes, 8192u);
  EXPECT_TRUE(library.battery);
  EXPECT_EQ(library.mirroring, Mirroring::Horizontal);
  EXPECT_FALSE(library.dipSwitches.has_value());
  const Cartridge stated =
      cartridgeFrom(eventHeader(true), 16 * kBank, 0, {.dipSwitches = std::uint8_t{9}});
  ASSERT_TRUE(stated.dipSwitches.has_value());
  EXPECT_EQ(*stated.dipSwitches, 9);
}

// NESdev wiki, "NES-EVENT", Disch Notes, Powerup / Reset / Initialization and the modes
// table's Uninitialized row; "MMC1", Control's power-on note.
TEST(NesEventBoard, PowerOnLocksTheFirstChipsFirst32Kb) {
  const NesEvent fresh{};
  EXPECT_EQ(fresh.shift, 0);
  EXPECT_EQ(fresh.shiftCount, 0);
  EXPECT_EQ(fresh.control, 0x0C);
  EXPECT_EQ(fresh.chrBank0, 0);
  EXPECT_EQ(fresh.chrBank1, 0);
  EXPECT_EQ(fresh.prgBank, 0);
  EXPECT_FALSE(fresh.wroteLastCycle);
  EXPECT_FALSE(fresh.ppuA12);
  EXPECT_FALSE(fresh.unlocked);
  EXPECT_FALSE(fresh.timerHeld);
  EXPECT_EQ(fresh.timer, 0u);
  EXPECT_FALSE(fresh.irq);

  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Bytes chrRam(8192);
  Board board = boardFor(c);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x40}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x80}));
  EXPECT_EQ(eventOf(board).timer, 4u);
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenLower);
  EXPECT_FALSE(boardIrqAsserted(board));
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0x99, chrRam).first);
  EXPECT_EQ(chrRam[0], 0x99);
  const auto [patternAnswered, patternPins] = readPpu(board, c, 0x1FFF, chrRam);
  EXPECT_TRUE(patternAnswered);
  EXPECT_EQ(patternPins.data, 0);
  EXPECT_FALSE(patternPins.ciramEnable);
  const auto [nametableAnswered, nametablePins] = readPpu(board, c, 0x2000, chrRam);
  EXPECT_FALSE(nametableAnswered);
  EXPECT_TRUE(nametablePins.ciramEnable);
  EXPECT_EQ(eventOf(board).timer, 4u);
}

// NESdev wiki, "MMC1", Interface with both examples, Load register, Reset and
// Consecutive-cycle writes.
TEST(NesEventBoard, TheSerialPortLoadsTheFourRegisters) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Board board = boardFor(c);
  load(board, c, 0x9FFF, 0x13, prgRam);
  EXPECT_EQ(eventOf(board).control, 0x13);
  EXPECT_EQ(eventOf(board).shift, 0);
  EXPECT_EQ(eventOf(board).shiftCount, 0);
  load(board, c, 0xBFFF, 0x15, prgRam);
  EXPECT_EQ(eventOf(board).chrBank0, 0x15);
  load(board, c, 0xDFFF, 0x0A, prgRam);
  EXPECT_EQ(eventOf(board).chrBank1, 0x0A);
  load(board, c, 0xF000, 0x06, prgRam);
  EXPECT_EQ(eventOf(board).prgBank, 6);
  // $16 bit by bit, the fifth address alone selecting the register.
  const std::array<std::uint16_t, 5> addresses{0x8765, 0xFACE, 0xBA11, 0xAD2E, 0xEAD5};
  for (unsigned bit = 0; bit < 5; ++bit) {
    writeBit(board, c, addresses[bit], static_cast<std::uint8_t>((0x16 >> bit) & 1), prgRam);
  }
  EXPECT_EQ(eventOf(board).prgBank, 0x16);
  EXPECT_EQ(eventOf(board).control, 0x13);
  EXPECT_EQ(eventOf(board).chrBank1, 0x0A);
  for (int i = 0; i < 3; ++i) writeBit(board, c, 0x8000, 1, prgRam);
  EXPECT_EQ(eventOf(board).shift, 7);
  EXPECT_EQ(eventOf(board).shiftCount, 3);
  EXPECT_EQ(eventOf(board).control, 0x13);
  resetPort(board, c, prgRam);
  EXPECT_EQ(eventOf(board).shift, 0);
  EXPECT_EQ(eventOf(board).shiftCount, 0);
  EXPECT_EQ(eventOf(board).control, 0x1F);
  EXPECT_EQ(eventOf(board).prgBank, 0x16);
  EXPECT_EQ(eventOf(board).chrBank0, 0x15);

  Board b = boardFor(c);
  EXPECT_TRUE(writeCpu(b, c, 0x8000, 1, prgRam));
  EXPECT_TRUE(eventOf(b).wroteLastCycle);
  EXPECT_EQ(eventOf(b).shiftCount, 1);
  EXPECT_TRUE(writeCpu(b, c, 0x8000, 1, prgRam));
  EXPECT_EQ(eventOf(b).shiftCount, 1);
  tick(b, c, prgRam);
  EXPECT_FALSE(eventOf(b).wroteLastCycle);
  EXPECT_TRUE(writeCpu(b, c, 0x8000, 1, prgRam));
  EXPECT_EQ(eventOf(b).shiftCount, 2);

  Board d = boardFor(c);
  EXPECT_TRUE(writeCpu(d, c, 0x8000, 1, prgRam));
  EXPECT_TRUE(writeCpu(d, c, 0x8000, 0x80, prgRam));
  EXPECT_EQ(eventOf(d).shiftCount, 0);
  EXPECT_EQ(eventOf(d).control, 0x0C);

  Board e = boardFor(c);
  EXPECT_FALSE(writeCpu(e, c, 0x2007, 0x33, prgRam));
  EXPECT_TRUE(writeCpu(e, c, 0x8000, 1, prgRam));
  EXPECT_EQ(eventOf(e).shiftCount, 0);
  tick(e, c, prgRam);
  EXPECT_TRUE(writeCpu(e, c, 0x8000, 1, prgRam));
  EXPECT_EQ(eventOf(e).shiftCount, 1);
}

// NESdev wiki, "NES-EVENT", the second note after Disch Notes: "writes to $E000 could cause
// either the first or second 16K of the first ROM to be mapped at both $8000 and $C000
// before the timer was unlocked"; Disch Notes, PRG Setup: "as if $A000 contained $00".
TEST(NesEventBoard, WhileLockedTheMmc1sPrgA14StillDrivesBothChips) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Board board = boardFor(c);
  load(board, c, 0xF000, 1, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  load(board, c, 0xF000, 2, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  load(board, c, 0x9FFF, 0x08, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
  load(board, c, 0xF000, 3, prgRam);
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  load(board, c, 0x9FFF, 0x00, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  load(board, c, 0xF000, 1, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  // The board's register is ignored while locked.
  load(board, c, 0xBFFF, 0x0E, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_FALSE(eventOf(board).unlocked);
  load(board, c, 0xBFFF, 0x06, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x40}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x80}));
}

// NESdev wiki, "NES-EVENT", Register: the first 32 KB stands "until the timer is started
// (write 0 then 1 to bit 4) for the first time"; Disch Notes, Powerup / Reset /
// Initialization.
TEST(NesEventBoard, ARiseOfBitFourUnlocksPrgSwapping) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);

  Board a = boardFor(c);
  load(a, c, 0xBFFF, 0x00, prgRam);
  EXPECT_FALSE(eventOf(a).unlocked);
  load(a, c, 0xBFFF, 0x10, prgRam);
  EXPECT_TRUE(eventOf(a).unlocked);
  EXPECT_TRUE(eventOf(a).timerHeld);
  EXPECT_EQ(eventOf(a).timer, 0u);
  load(a, c, 0xBFFF, 0x08, prgRam);
  EXPECT_TRUE(eventOf(a).unlocked);
  EXPECT_EQ(readCpu(a, c, 0x8000, prgRam), (CpuAnswer{true, 0x18}));
  EXPECT_EQ(readCpu(a, c, 0xC000, prgRam), (CpuAnswer{true, 0x1F}));

  // The power-on level counts as the low.
  Board b = boardFor(c);
  load(b, c, 0xBFFF, 0x10, prgRam);
  EXPECT_TRUE(eventOf(b).unlocked);

  Board d = boardFor(c);
  load(d, c, 0xBFFF, 0x08, prgRam);
  EXPECT_FALSE(eventOf(d).unlocked);
  EXPECT_EQ(readCpu(d, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  load(d, c, 0xBFFF, 0x18, prgRam);
  EXPECT_TRUE(eventOf(d).unlocked);
  EXPECT_EQ(readCpu(d, c, 0x8000, prgRam), (CpuAnswer{true, 0x18}));

  // The write's cycle samples the line before the load lands.
  Board e = boardFor(c);
  for (int i = 0; i < 4; ++i) writeBit(e, c, 0xBFFF, 0, prgRam);
  EXPECT_TRUE(writeCpu(e, c, 0xBFFF, 1, prgRam));
  EXPECT_FALSE(eventOf(e).unlocked);
  EXPECT_FALSE(eventOf(e).timerHeld);
  EXPECT_EQ(eventOf(e).chrBank0, 0x10);
  tick(e, c, prgRam);
  EXPECT_TRUE(eventOf(e).unlocked);
  EXPECT_TRUE(eventOf(e).timerHeld);
  EXPECT_EQ(eventOf(e).timer, 0u);

  // Open stays open.
  load(e, c, 0xBFFF, 0x00, prgRam);
  EXPECT_TRUE(eventOf(e).unlocked);
  load(e, c, 0xBFFF, 0x10, prgRam);
  EXPECT_TRUE(eventOf(e).unlocked);
  resetPort(e, c, prgRam);
  EXPECT_TRUE(eventOf(e).unlocked);
  EXPECT_FALSE(NesEvent{}.unlocked);
}

// NESdev wiki, "NES-EVENT", Register: bits 3-1 "0-3: Select 32 KiB bank in $8000-$FFFF
// from lower 128KB ROM", bit 0 not used; Disch Notes, PRG Setup: O=0; the second note after
// Disch Notes: the MMC1's PRG A14 on both chips.
TEST(NesEventBoard, BitThreeClearSelectsA32KbBankOfTheFirstChip) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Board board = boardFor(c);
  load(board, c, 0xBFFF, 0x10, prgRam);
  // Mode 3.
  load(board, c, 0xBFFF, 0x12, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x12}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x13}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x43}));
  load(board, c, 0xBFFF, 0x16, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x16}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  load(board, c, 0xF000, 1, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x17}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  load(board, c, 0xF000, 5, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x17}));
  load(board, c, 0xF000, 4, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x16}));
  // 32 KB mode.
  load(board, c, 0x9FFF, 0x00, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x16}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  load(board, c, 0xF000, 1, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x16}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  // Mode 2.
  load(board, c, 0x9FFF, 0x08, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x16}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x17}));
  load(board, c, 0xF000, 2, prgRam);
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x16}));
  load(board, c, 0xBFFF, 0x10, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
  // Bit 0 reaches no line.
  load(board, c, 0xBFFF, 0x11, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x10}));
}

// NESdev wiki, "NES-EVENT", Register: "4-7: Normal MMC1 behavior from upper 128KB ROM";
// Disch Notes, PRG Setup: O=1 and the modes table's three O=1 rows; "MMC1", Control and PRG
// bank.
TEST(NesEventBoard, BitThreeSetSelectsTheSecondChipUnderTheMmc1sModes) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Board board = boardFor(c);
  load(board, c, 0xBFFF, 0x18, prgRam);
  // Mode 3; bank 15 holds the vector's high byte at $3FFF.
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x18}));
  EXPECT_EQ(readCpu(board, c, 0xBFFF, prgRam), (CpuAnswer{true, 0x48}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1F}));
  EXPECT_EQ(readCpu(board, c, 0xFFFF, prgRam), (CpuAnswer{true, 0x80}));
  load(board, c, 0xF000, 5, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1D}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1F}));
  // The chip has eight banks: the register's bit 3 reaches no line.
  load(board, c, 0xF000, 0x0D, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1D}));
  load(board, c, 0xF000, 7, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1F}));
  load(board, c, 0xF000, 8, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x18}));
  // Mode 2.
  load(board, c, 0x9FFF, 0x08, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x18}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x18}));
  load(board, c, 0xF000, 5, prgRam);
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1D}));
  // 32 KB mode.
  load(board, c, 0x9FFF, 0x00, prgRam);
  load(board, c, 0xF000, 6, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1E}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1F}));
  load(board, c, 0xF000, 7, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1E}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1F}));
  load(board, c, 0xF000, 0, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x18}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x19}));
  load(board, c, 0xF000, 0x0C, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1C}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x1D}));
  // Bits 2-1 are ignored under bit 3.
  load(board, c, 0xBFFF, 0x1E, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x1C}));
}

// NESdev wiki, "NES-EVENT", Disch Notes: "8k CHR-RAM, and it is not swappable"; Register:
// bit 0 "Not used"; Parts.
TEST(NesEventBoard, TheChrRamIsUnbanked) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Bytes chrRam(8192);
  Board board = boardFor(c);
  EXPECT_TRUE(writePpu(board, c, 0x0000, 0xA1, chrRam).first);
  EXPECT_EQ(chrRam[0], 0xA1);
  EXPECT_TRUE(writePpu(board, c, 0x1005, 0xB2, chrRam).first);
  EXPECT_EQ(chrRam[0x1005], 0xB2);
  const auto [answered, pins] = readPpu(board, c, 0x1005, chrRam);
  EXPECT_TRUE(answered);
  EXPECT_EQ(pins.data, 0xB2);
  EXPECT_FALSE(pins.ciramEnable);
  load(board, c, 0x9FFF, 0x1C, prgRam);
  load(board, c, 0xBFFF, 0x01, prgRam);
  load(board, c, 0xDFFF, 0x01, prgRam);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0xA1);
  EXPECT_EQ(readPpu(board, c, 0x1005, chrRam).second.data, 0xB2);
  load(board, c, 0xBFFF, 0x10, prgRam);
  load(board, c, 0xDFFF, 0x1F, prgRam);
  EXPECT_EQ(readPpu(board, c, 0x0000, chrRam).second.data, 0xA1);
  EXPECT_EQ(readPpu(board, c, 0x1005, chrRam).second.data, 0xB2);
  for (const std::uint16_t address : {std::uint16_t{0x2000}, std::uint16_t{0x3F00}}) {
    const auto [above, abovePins] = readPpu(board, c, address, chrRam);
    EXPECT_FALSE(above) << address;
    EXPECT_TRUE(abovePins.ciramEnable) << address;
  }
  EXPECT_TRUE(c.chrRom.empty());
  EXPECT_EQ(c.chrRamBytes, 8192u);
}

// NESdev wiki, "NES-EVENT", Disch Notes: the $E000 map, "W = WRAM disable (same as MMC1)";
// "MMC1", PRG bank; Parts. The cartridge's IRQ vector points inside the window.
TEST(NesEventBoard, ThePrgRamWindowFollowsBitFourOfThePrgBankRegister) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Board board = boardFor(c);
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 0x41, prgRam));
  tick(board, c, prgRam);
  EXPECT_TRUE(writeCpu(board, c, 0x7FFF, 0x42, prgRam));
  tick(board, c, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(readCpu(board, c, 0x7FFF, prgRam), (CpuAnswer{true, 0x42}));
  EXPECT_EQ(prgRam[0], 0x41);
  EXPECT_EQ(prgRam[8191], 0x42);
  EXPECT_EQ(readCpu(board, c, 0x4020, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_EQ(readCpu(board, c, 0x5FFF, prgRam), (CpuAnswer{false, 0x5A}));
  load(board, c, 0xF000, 0x10, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{false, 0x5A}));
  EXPECT_FALSE(writeCpu(board, c, 0x6000, 0x99, prgRam));
  tick(board, c, prgRam);
  EXPECT_EQ(prgRam[0], 0x41);
  load(board, c, 0xF000, 0, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  // The board's bit 4 leaves the window alone.
  load(board, c, 0xBFFF, 0x10, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  load(board, c, 0xBFFF, 0x00, prgRam);
  EXPECT_EQ(readCpu(board, c, 0x6000, prgRam), (CpuAnswer{true, 0x41}));
  EXPECT_EQ(readCpu(board, c, 0x6010, prgRam), (CpuAnswer{true, 0x00}));

  const Cartridge none =
      makeCartridge(markedImage(eventHeader()), {.prgRamBytes = std::size_t{0}});
  Board bare = boardFor(none);
  EXPECT_EQ(readCpu(bare, none, 0x6000, {}), (CpuAnswer{false, 0x5A}));
}

// NESdev wiki, "NES-EVENT", Register: "a 30-bit up counter clocked by M2"; Disch Notes, IRQ
// Counter: "counts up every cycle", "reset to 0 and stays there".
TEST(NesEventBoard, TheTimerCountsWhileBitFourIsClearAndIsHeldAtZeroWhileSet) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Bytes chrRam(8192);
  Board board = boardFor(c);
  EXPECT_EQ(eventOf(board).timer, 0u);
  for (int i = 0; i < 3; ++i) tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 3u);
  (void)readCpu(board, c, 0x8000, prgRam);
  EXPECT_EQ(eventOf(board).timer, 4u);
  EXPECT_TRUE(writeCpu(board, c, 0x6000, 1, prgRam));
  EXPECT_EQ(eventOf(board).timer, 5u);
  // A PPU presentation is no CPU cycle.
  (void)presentPpu(board, c, 0x1000, chrRam);
  (void)readPpu(board, c, 0x0000, chrRam);
  EXPECT_EQ(eventOf(board).timer, 5u);
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 6u);
  // $10 into the board's register, cycle by cycle.
  for (unsigned bit = 0; bit < 4; ++bit) writeBit(board, c, 0xBFFF, 0, prgRam);
  EXPECT_EQ(eventOf(board).timer, 14u);
  EXPECT_TRUE(writeCpu(board, c, 0xBFFF, 1, prgRam));
  EXPECT_EQ(eventOf(board).timer, 15u);
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0u);
  EXPECT_FALSE(eventOf(board).irq);
  EXPECT_TRUE(eventOf(board).timerHeld);
  EXPECT_TRUE(eventOf(board).unlocked);
  for (int i = 0; i < 5; ++i) tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0u);
  // $00, held through the fifth write's cycle.
  for (unsigned bit = 0; bit < 4; ++bit) writeBit(board, c, 0xBFFF, 0, prgRam);
  EXPECT_TRUE(writeCpu(board, c, 0xBFFF, 0, prgRam));
  EXPECT_EQ(eventOf(board).timer, 0u);
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 1u);
  for (int i = 0; i < 10; ++i) tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 11u);
  // The MMC1's reset leaves the board's register.
  resetPort(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 13u);
  EXPECT_EQ(eventOf(board).chrBank0, 0x00);
  // The 30 bits wrap.
  eventOf(board).timer = 0x3FFFFFFF;
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0u);
  EXPECT_FALSE(eventOf(board).irq);
}

// NESdev wiki, "NES-EVENT", Disch Notes, IRQ Counter: the three values and "the pending IRQ
// is acknowledged"; the infobox: IRQ Yes.
TEST(NesEventBoard, TheIrqRisesAtTheSwitchesValueAndHoldsUntilBitFourIsSet) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  ASSERT_FALSE(c.dipSwitches.has_value());
  Bytes prgRam(8192);
  Board board = boardFor(c);
  eventOf(board).timer = kTournamentCount - 2;
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0x27FFFFFFu);
  EXPECT_FALSE(eventOf(board).irq);
  EXPECT_FALSE(boardIrqAsserted(board));
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0x28000000u);
  EXPECT_TRUE(eventOf(board).irq);
  EXPECT_TRUE(boardIrqAsserted(board));
  EXPECT_TRUE(irqAsserted(eventOf(board)));
  // The counter runs on, and the flag holds.
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0x28000001u);
  EXPECT_TRUE(eventOf(board).irq);
  resetPort(board, c, prgRam);
  EXPECT_TRUE(eventOf(board).irq);
  load(board, c, 0xF000, 0, prgRam);
  EXPECT_TRUE(eventOf(board).irq);
  load(board, c, 0xBFFF, 0x10, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0u);
  EXPECT_FALSE(eventOf(board).irq);
  load(board, c, 0xBFFF, 0x00, prgRam);
  EXPECT_EQ(eventOf(board).timer, 1u);
  EXPECT_FALSE(eventOf(board).irq);

  for (std::uint8_t s = 0; s < 16; ++s) {
    Cartridge set = c;
    set.dipSwitches = s;
    Board reaching = boardFor(set);
    eventOf(reaching).timer = irqCountFor(s) - 1;
    tick(reaching, set, prgRam);
    EXPECT_TRUE(eventOf(reaching).irq) << int{s};
    EXPECT_EQ(eventOf(reaching).timer, irqCountFor(s)) << int{s};
    Board short_ = boardFor(set);
    eventOf(short_).timer = irqCountFor(s) - 2;
    tick(short_, set, prgRam);
    EXPECT_FALSE(eventOf(short_).irq) << int{s};
  }
  EXPECT_EQ(irqCountFor(0), 0x20000000u);
  EXPECT_EQ(irqCountFor(4), 0x28000000u);
  EXPECT_EQ(irqCountFor(15), 0x3E000000u);
}

// NESdev wiki, "NES-EVENT", the first note after Disch Notes: "PPU A12 is still connected
// to the MMC1", the CHR mode bit "would make the register at $C000 relevant"; "MMC1",
// Summary.
TEST(NesEventBoard, InFourKbChrModeTheLinesFollowPpuA12) {
  const Cartridge c = makeCartridge(markedImage(eventHeader()));
  Bytes prgRam(8192);
  Bytes chrRam(8192);
  Board board = boardFor(c);
  load(board, c, 0x9FFF, 0x10, prgRam);
  load(board, c, 0xDFFF, 0x10, prgRam);
  EXPECT_FALSE(eventOf(board).unlocked);
  (void)presentPpu(board, c, 0x0000, chrRam);
  EXPECT_FALSE(eventOf(board).ppuA12);
  std::uint32_t before = eventOf(board).timer;
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, before + 1);
  EXPECT_FALSE(eventOf(board).unlocked);
  (void)presentPpu(board, c, 0x1000, chrRam);
  EXPECT_TRUE(eventOf(board).ppuA12);
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 0u);
  EXPECT_TRUE(eventOf(board).timerHeld);
  EXPECT_TRUE(eventOf(board).unlocked);
  (void)presentPpu(board, c, 0x0FFF, chrRam);
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, 1u);
  // Banking follows too.
  load(board, c, 0xDFFF, 0x18, prgRam);
  (void)presentPpu(board, c, 0x0000, chrRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x11}));
  (void)presentPpu(board, c, 0x1000, chrRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x18}));
  EXPECT_EQ(eventOf(board).timer, 0u);
  EXPECT_EQ(readCpu(board, c, 0xC000, prgRam), (CpuAnswer{true, 0x19}));
  // 8 KB mode: CHR bank 0 drives the lines whatever A12 is.
  load(board, c, 0x9FFF, 0x00, prgRam);
  (void)presentPpu(board, c, 0x1000, chrRam);
  EXPECT_EQ(readCpu(board, c, 0x8000, prgRam), (CpuAnswer{true, 0x10}));
  before = eventOf(board).timer;
  tick(board, c, prgRam);
  EXPECT_EQ(eventOf(board).timer, before + 1);
}

// NESdev wiki, "MMC1", Control bits 1-0; "Mirroring", Single-Screen, Horizontal and
// Vertical; "Cartridge connector", CIRAM A10 and /CE; "NES-EVENT", the infobox: "H, V, or
// 1, switchable".
TEST(NesEventBoard, TheArrangementFollowsTheControlRegisterAndTheBoardIsAValue) {
  const Cartridge c = makeCartridge(markedImage(
      inesHeader({.prgUnits = 16, .chrUnits = 0, .mapper = 105, .verticalMirroring = true})));
  Bytes prgRam(8192);
  Bytes chrRam(8192);
  Board board = boardFor(c);
  const auto lines = [&] {
    std::array<bool, 4> a10{};
    const std::array<std::uint16_t, 4> nametables{0x2000, 0x2400, 0x2800, 0x2C00};
    for (std::size_t i = 0; i < nametables.size(); ++i) {
      const auto [answered, pins] = readPpu(board, c, nametables[i], chrRam);
      EXPECT_FALSE(answered);
      EXPECT_TRUE(pins.ciramEnable);
      EXPECT_EQ(pins.data, 0x5A);
      a10[i] = pins.ciramA10;
    }
    return a10;
  };
  EXPECT_EQ(lines(), (std::array<bool, 4>{false, false, false, false}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenLower);
  load(board, c, 0x9FFF, 0x0D, prgRam);
  EXPECT_EQ(lines(), (std::array<bool, 4>{true, true, true, true}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::SingleScreenUpper);
  load(board, c, 0x9FFF, 0x0E, prgRam);
  EXPECT_EQ(lines(), (std::array<bool, 4>{false, true, false, true}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Vertical);
  load(board, c, 0x9FFF, 0x0F, prgRam);
  EXPECT_EQ(lines(), (std::array<bool, 4>{false, false, true, true}));
  EXPECT_EQ(boardMirroring(board, c), Mirroring::Horizontal);
  EXPECT_FALSE(readPpu(board, c, 0x1000, chrRam).second.ciramEnable);
  EXPECT_TRUE(readPpu(board, c, 0x3000, chrRam).second.ciramEnable);

  EXPECT_EQ(NesEvent{}, NesEvent{});
  EXPECT_NE((NesEvent{.unlocked = true}), NesEvent{});
  EXPECT_NE((NesEvent{.timerHeld = true}), NesEvent{});
  EXPECT_NE((NesEvent{.timer = 1}), NesEvent{});
  EXPECT_NE((NesEvent{.irq = true}), NesEvent{});
  EXPECT_TRUE(irqAsserted(NesEvent{.irq = true}));
  const Board copy = board;
  EXPECT_EQ(copy, board);
  EXPECT_TRUE(std::holds_alternative<NesEvent>(copy));
}

// NESdev wiki, "MMC1", Interface's first example; "NES-EVENT", Disch Notes, PRG Setup and
// IRQ Counter.
TEST(NesEventMachine, AProgramUnlocksAndBanksThroughThePortWithTheTimersCountPinnedToTheCycle) {
  const Bytes program = bankingProgram();
  ASSERT_EQ(program.size(), 155u);
  const Bytes image = programImage(program);
  Nes m(NesConfig{.rom = image});
  // The reset sequence is seven cycles and the fifth write of $08 is cycle 221.
  for (int cycle = 0; cycle < 221; ++cycle) (void)m.step();
  EXPECT_EQ(eventOf(m.state().board).timer, 0u);
  EXPECT_TRUE(eventOf(m.state().board).timerHeld);
  EXPECT_TRUE(eventOf(m.state().board).unlocked);
  EXPECT_EQ(eventOf(m.state().board).chrBank0, 0x08);
  (void)m.step();
  EXPECT_EQ(eventOf(m.state().board).timer, 1u);
  (void)m.run((400 - 222) * 12);
  const NesState& s = m.state();
  EXPECT_EQ(s.ram[0], 0x10);
  EXPECT_EQ(s.ram[1], 0x18);
  EXPECT_EQ(s.ram[2], 0x1F);
  EXPECT_EQ(s.ram[3], 0x1D);
  EXPECT_EQ(s.ram[4], 0x13);
  EXPECT_EQ(s.ram[5], 0x13);
  EXPECT_EQ(eventOf(s.board).timer, 179u);
  EXPECT_FALSE(eventOf(s.board).irq);
  EXPECT_EQ(eventOf(s.board).prgBank, 5);
  EXPECT_EQ(eventOf(s.board).control, 0x0C);
  EXPECT_EQ(eventOf(s.board).shiftCount, 0);
}

// NESdev wiki, "NES-EVENT", Disch Notes, IRQ Counter; "Cartridge connector", /IRQ; "APU
// Frame Counter", bit 6.
TEST(NesEventMachine, TheTimersIrqReachesTheCpuAndIsAcknowledged) {
  Bytes program{0xA9, 0x40, 0x8D, 0x17, 0x40};
  appendLoad(program, 0x00, 0xA000, false);
  appendLoad(program, 0x10, 0xA000, true);
  appendLoad(program, 0x08, 0xA000, true);
  program.insert(program.end(), {0x58, 0x4C, 0x41, 0xC1});
  ASSERT_EQ(program.size(), 68u);
  Bytes handler{0xE6, 0x05};
  appendLoad(handler, 0x10, 0xA000, true);
  handler.push_back(0x40);
  const Bytes image = programImage(program, handler);
  Nes m(NesConfig{.rom = image});
  (void)m.run(300 * 12);
  EXPECT_EQ(m.state().ram[5], 0);
  EXPECT_TRUE(eventOf(m.state().board).unlocked);
  EXPECT_FALSE(eventOf(m.state().board).irq);
  EXPECT_GT(eventOf(m.state().board).timer, 0u);
  NesState s = m.state();
  eventOf(s.board).timer = kTournamentCount - 50;
  m.restore(s);
  (void)m.run(200 * 12);
  EXPECT_EQ(m.state().ram[5], 1);
  EXPECT_FALSE(eventOf(m.state().board).irq);
  EXPECT_EQ(eventOf(m.state().board).timer, 0u);
  EXPECT_TRUE(eventOf(m.state().board).timerHeld);
  EXPECT_EQ(eventOf(m.state().board).chrBank0, 0x10);
  EXPECT_FALSE(boardIrqAsserted(m.state().board));
  (void)m.run(kFrame);
  EXPECT_EQ(m.state().ram[5], 1);
}

// NESdev wiki, "NES-EVENT", Disch Notes, IRQ Counter.
TEST(NesEventMachine, TheSwitchesAreTheConfigsAndRefusedOnAnotherBoard) {
  const Bytes image = programImage(bankingProgram());
  // One step from a count one short of `count`, on a machine built with `switches`.
  const auto raisedAt = [&](std::optional<std::uint8_t> switches, std::uint32_t count) {
    Nes machine(NesConfig{.rom = image, .dipSwitches = switches});
    (void)machine.run(300 * 12);
    NesState s = machine.state();
    EXPECT_EQ(eventOf(s.board).chrBank0, 0x08);
    eventOf(s.board).timer = count - 1;
    machine.restore(s);
    (void)machine.step();
    return eventOf(machine.state().board).irq;
  };
  EXPECT_TRUE(raisedAt(std::uint8_t{15}, irqCountFor(15)));
  EXPECT_TRUE(raisedAt(std::uint8_t{0}, irqCountFor(0)));
  EXPECT_TRUE(raisedAt(std::nullopt, kTournamentCount));
  EXPECT_FALSE(raisedAt(std::nullopt, irqCountFor(0)));
  EXPECT_EQ(buildRefusal(NesConfig{.rom = image, .dipSwitches = std::uint8_t{16}}),
            "NES-EVENT's DIP switches are four bits, 0 to 15, bit 0 switch A to bit 3 switch D; "
            "the config names 16");
  const Bytes nrom = authoredImage(inesHeader({.chrUnits = 1}), kBank, 8192);
  EXPECT_EQ(buildRefusal(NesConfig{.rom = nrom, .dipSwitches = std::uint8_t{4}}),
            "mapper 0 has no DIP switches; NES-EVENT, mapper 105, has four");
  EXPECT_EQ(buildRefusal(NesConfig{.rom = nrom}), "(accepted)");
}

// NESdev wiki, "Cartridge connector", the pin list: no reset line reaches the board.
TEST(NesEventMachine, ASnapshotCarriesTheBoardAndAResetKeepsIt) {
  const Bytes image = programImage(bankingProgram());
  Nes a(NesConfig{.rom = image});
  (void)a.run(400 * 12);
  const NesEvent ran = eventOf(a.state().board);
  EXPECT_EQ(ran.timer, 179u);
  EXPECT_TRUE(ran.unlocked);
  EXPECT_EQ(ran.chrBank0, 0x08);
  EXPECT_EQ(ran.prgBank, 5);

  Nes b(NesConfig{.rom = image});
  b.restore(a.state());
  EXPECT_EQ(eventOf(b.state().board), ran);
  EXPECT_EQ(eventOf(b.state().board).timer, 179u);
  const Cartridge c = makeCartridge(image);
  Board copy = b.state().board;
  Bytes prgRam(8192);
  EXPECT_EQ(readCpu(copy, c, 0x8000, prgRam), (CpuAnswer{true, 0x1D}));
  EXPECT_EQ(eventOf(copy).timer, 180u);

  a.reset();
  EXPECT_EQ(eventOf(a.state().board), ran);
  for (int cycle = 0; cycle < 7; ++cycle) (void)a.step();
  EXPECT_EQ(eventOf(a.state().board).timer, 186u);
  EXPECT_TRUE(eventOf(a.state().board).unlocked);

  Nes mmc1(NesConfig{.rom = authoredImage(inesHeader({.prgUnits = 8, .chrUnits = 0, .mapper = 1}),
                                          8 * kBank, 0)});
  EXPECT_EQ(restoreRefusal(mmc1, a.state()),
            "a snapshot of another cartridge: its board is not this machine's");
}

}  // namespace
