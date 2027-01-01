#include "neasant/mappers/x1_017.h"

#include "pins.h"

#include <cstddef>
#include <cstdint>

namespace neasant {

namespace {

// The counter's value after a control write that disables counting (NESdev wiki, "Taito
// X1-017", IRQ Control: "Disable counting and reload counter, ([$7EFD]+2)*16 if [$7EFD] is
// nonzero; 17 if it's zero").
std::uint16_t disableReload(std::uint8_t latch) noexcept {
  return latch == 0 ? std::uint16_t{17} : static_cast<std::uint16_t>((latch + 2) * 16);
}

// The counter's value after a write to $7EFF (IRQ Acknowledge and reload: "if [$7EFD] is
// nonzero, the value reloaded is ([$7EFD]+1)*16. if [$7EFD] is zero, the value reloaded is 1").
std::uint16_t acknowledgeReload(std::uint8_t latch) noexcept {
  return latch == 0 ? std::uint16_t{1} : static_cast<std::uint16_t>((latch + 1) * 16);
}

// One CPU cycle of the counter (IRQ Control: "The IRQ will count down while counting is
// enabled"; "Counting only works if this bit is 0"): the count that reaches zero raises the
// pending interrupt, and a counter at zero stays there.
void stepCounter(X1017& board) noexcept {
  if (!board.irqCounting || board.irqCountBlocked || board.irqCounter == 0) return;
  --board.irqCounter;
  if (board.irqCounter == 0) board.irqFlag = true;
}

// A write to $7EF0-$7EFF (Registers): address bits 3-0 name the register. The infobox has no
// bus conflicts, so the data lines are taken whole.
void writeRegister(X1017& board, std::size_t address, std::uint8_t value) noexcept {
  const std::size_t index = address & 0x0Fu;
  switch (index) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
      // CHR bankings ($7EF0-$7EF5), the byte kept whole; the 2 KB registers drop bit 0 at the
      // access.
      board.chrBanks[index] = value;
      break;
    case 6:
      // CHR mode / Nametable arrangement ($7EF6): "xxxx xxCM".
      board.verticalMirroring = (value & 0x01u) != 0;
      board.chrInverted = (value & 0x02u) != 0;
      break;
    case 7:
      // PRG RAM enable 0 ($7EF7): "Write $CA to enable 2 KiB internal RAM from $6000 to $67FF,
      // write anything else to disable".
      board.ramEnabled[0] = value == 0xCAu;
      break;
    case 8:
      // PRG RAM enable 1 ($7EF8): "Write $69 to enable 2 KiB internal RAM from $6800 to $6FFF".
      board.ramEnabled[1] = value == 0x69u;
      break;
    case 9:
      // PRG RAM enable 2 ($7EF9): "Write $84 to enable 1 KiB RAM from $7000 to $73FF".
      board.ramEnabled[2] = value == 0x84u;
      break;
    case 0x0A:
    case 0x0B:
    case 0x0C:
      // PRG Select 0/1/2 ($7EFA, $7EFB, $7EFC), iNES Mapper 082: "xxDC BAxx", A the ROM's A13 to
      // D its A16.
      board.prgBanks[index - 0x0Au] = static_cast<std::uint8_t>((value >> 2) & 0x0Fu);
      break;
    case 0x0D:
      // IRQ Latch ($7EFD): "an eight-bit wide register, specifying the reload value".
      board.irqLatch = value;
      break;
    case 0x0E:
      // IRQ Control ($7EFE): "xxxx xMIC"; C clear disables counting and reloads the counter.
      board.irqCounting = (value & 0x01u) != 0;
      board.irqOutputEnabled = (value & 0x02u) != 0;
      board.irqCountBlocked = (value & 0x04u) != 0;
      if (!board.irqCounting) board.irqCounter = disableReload(board.irqLatch);
      break;
    default:
      // IRQ Acknowledge and reload ($7EFF): "Any write to this register will de-assert IRQ and
      // reload the counter".
      board.irqFlag = false;
      board.irqCounter = acknowledgeReload(board.irqLatch);
      break;
  }
}

// The byte of PRG ROM a read of $8000-$FFFF reaches (Banks): the three selected 8 KB banks and
// the ROM's last fixed at $E000-$FFFF. A bank past the ROM's end repeats an earlier one
// ("Mirroring", Memory Mirroring).
std::uint8_t prgByte(const X1017& board, const Cartridge& cartridge, std::size_t address) {
  const std::size_t banks = cartridge.prgRom.size() / 8192;
  const std::size_t window = (address >> 13) & 3u;
  const std::size_t bank = window < 3 ? board.prgBanks[window] : banks - 1;
  return cartridge.prgRom[(bank & boards::bankMask(banks)) * 8192 + (address & 0x1FFFu)];
}

}  // namespace

bool cpuCycle(X1017& board, const Cartridge& cartridge, CpuPins& pins,
              std::span<std::uint8_t> prgRam) {
  // IRQ Control: the counter moves once a CPU cycle, before the cycle's access.
  stepCounter(board);
  const auto address = static_cast<std::size_t>(pins.address);
  if (pins.romSelect()) {
    // A write to the ROM changes nothing in it; the registers are below $8000.
    if (!pins.write) pins.data = prgByte(board, cartridge, address);
    return true;
  }
  // Registers: the sixteen at $7EF0-$7EFF, all write-only.
  if ((address & 0xFFF0u) == 0x7EF0u) {
    if (!pins.write) return false;
    writeRegister(board, address, pins.data);
    return true;
  }
  // Banks: "CPU $6000-$73FF: 5 KiB PRG RAM divided into 3 protection regions", $6000-$67FF,
  // $6800-$6FFF and $7000-$73FF, each open while its enable holds its value.
  if (address >= 0x6000 && address < 0x7400) {
    const std::size_t offset = address - 0x6000;
    if (!board.ramEnabled[offset >> 11]) return false;
    std::uint8_t& byte = prgRam[offset];
    if (pins.write) {
      byte = pins.data;
    } else {
      pins.data = byte;
    }
    return true;
  }
  return false;
}

bool ppuAccess(X1017& board, const Cartridge& cartridge, PpuPins& pins,
               std::span<std::uint8_t> chrRam) {
  const auto address = static_cast<std::size_t>(pins.address);
  // "Cartridge connector", CIRAM A10 and /CE.
  boards::driveCiram(pins, mirroring(board, cartridge));
  if (address >= 0x2000) return false;
  // Banks: the two 2 KB banks over $0000-$0FFF "(or $1000-$17FF)" and the four 1 KB banks over
  // $1000-$1FFF "(or $0000-$0FFF)", by CHR A12 inversion; CHR bankings: "Bit 0 of written bank
  // number is ignored when switching 2K banks", so a 2 KB bank is the 1 KB banks the register
  // names with its bit 0 replaced by PPU A10.
  std::size_t bank = 0;
  if (((address & 0x1000u) != 0) == board.chrInverted) {
    const std::uint8_t reg = board.chrBanks[(address >> 11) & 1u];
    bank = static_cast<std::size_t>(reg & 0xFEu) | ((address >> 10) & 1u);
  } else {
    bank = board.chrBanks[2 + ((address >> 10) & 3u)];
  }
  const std::size_t banks = cartridge.chrRom.size() / 1024;
  boards::accessChr(cartridge, pins, chrRam,
                    (bank & boards::bankMask(banks)) * 1024 + (address & 0x3FFu));
  return true;
}

Mirroring mirroring(const X1017& board, const Cartridge&) noexcept {
  // CHR mode / Nametable arrangement: "0: vertical (A11); 1: horizontal (A10)". The page names
  // each arrangement by how the nametables lie; Mirroring names it by the mirroring it gives, so
  // CIRAM A10 from PPU A11 is Horizontal ("Mirroring", Horizontal and Vertical).
  return board.verticalMirroring ? Mirroring::Vertical : Mirroring::Horizontal;
}

bool irqAsserted(const X1017& board) noexcept {
  // IRQ Control: "1: Enable asserting /IRQ, 0: don't".
  return board.irqFlag && board.irqOutputEnabled;
}

std::int16_t audioLevel(const X1017&) noexcept {
  return 0;
}

bool pullsDataLinesDown(const X1017&) noexcept {
  // The lead: "all reads from locations that would be open bus read back as 0, including
  // disabled RAM and both ASIC and 2A03 registers".
  return true;
}

}  // namespace neasant
