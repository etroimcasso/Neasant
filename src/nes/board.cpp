#include "neasant/nes/board.h"

#include <stdexcept>
#include <string>

namespace neasant {

namespace {

// Refuses a CHR other than the one shape NROM and UxROM carry: 8 KB of ROM or of RAM.
void requireChr8K(const char* board, const Cartridge& cartridge) {
  const std::size_t chrRom = cartridge.chrRom.size();
  const std::size_t chrRam = cartridge.chrRamBytes;
  if (chrRom + chrRam != 8192 || (chrRom != 0 && chrRam != 0)) {
    throw std::invalid_argument(std::string(board) +
                                " carries 8 KB of CHR, ROM or RAM; the header declares " +
                                std::to_string(chrRom) + " bytes of CHR ROM and " +
                                std::to_string(chrRam) + " of CHR RAM");
  }
}

// Refuses a PRG RAM the $6000-$7FFF window cannot hold repeated: above 8 KB, or not a
// power of two.
void requirePrgRamWindow(const char* board, const Cartridge& cartridge) {
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam > 8192 || (prgRam & (prgRam - 1)) != 0) {
    throw std::invalid_argument(
        std::string(board) +
        "'s PRG RAM window holds at most 8 KB in a power-of-two size; the header declares " +
        std::to_string(prgRam) + " bytes");
  }
}

// Refuses the nametable layouts a board's own wiring cannot give: four-screen RAM, or
// the alternative-nametable bit with no mirroring named over it.
void requireNoExtraNametables(const char* board, const Cartridge& cartridge) {
  if (cartridge.mirroring == Mirroring::FourScreen) {
    throw std::invalid_argument(std::string(board) + " has no four-screen RAM");
  }
  if (cartridge.alternativeNametables) {
    throw std::invalid_argument(std::string(board) +
                                " has no alternative nametable layout; a mirroring in the "
                                "config overrides the header's bits");
  }
}

// Refuses a nametable layout a solder pad cannot give: the two above, or single-screen
// (NESdev wiki, "Mirroring", Single-Screen: a board whose register selects it).
void requireFixedMirroring(const char* board, const Cartridge& cartridge) {
  requireNoExtraNametables(board, cartridge);
  if (cartridge.mirroring == Mirroring::SingleScreenLower ||
      cartridge.mirroring == Mirroring::SingleScreenUpper) {
    throw std::invalid_argument(std::string(board) +
                                " has no single-screen wiring; a solder pad fixes horizontal "
                                "or vertical");
  }
}

// The CHR shape as the refusals name it.
std::string chrDeclared(const Cartridge& cartridge) {
  return std::to_string(cartridge.chrRom.size()) + " bytes of CHR ROM and " +
         std::to_string(cartridge.chrRamBytes) + " of CHR RAM";
}

// Whether a size is a power of two from `least` to `most`.
bool powerOfTwoWithin(std::size_t bytes, std::size_t least, std::size_t most) noexcept {
  return bytes >= least && bytes <= most && (bytes & (bytes - 1)) == 0;
}

// Mapper 0 and what NROM can carry (NESdev wiki, "NROM": the board table and Banks).
Board nromFor(const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom != 8192 && prgRom != 16384 && prgRom != 32768) {
    throw std::invalid_argument("NROM carries 8, 16 or 32 KB of PRG ROM; the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  requireChr8K("NROM", cartridge);
  requirePrgRamWindow("NROM", cartridge);
  requireFixedMirroring("NROM", cartridge);
  return Board{Nrom{}};
}

// Mapper 2 and what UxROM can carry (NESdev wiki, "UxROM": the board table, Banks and
// Registers).
Board uxromFor(const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 16384 || prgRom > 4194304 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "UxROM carries a power of two from 16 KB to 4 MB of PRG ROM; the header declares " +
        std::to_string(prgRom) + " bytes");
  }
  requireChr8K("UxROM", cartridge);
  requirePrgRamWindow("UxROM", cartridge);
  requireFixedMirroring("UxROM", cartridge);
  return Board{Uxrom{}};
}

// Mapper 3 and what CNROM can carry (NESdev wiki, "CNROM": the infobox, Banks, Registers,
// Solder Pad Configuration; "NES 2.0 submappers", 003).
Board cnromFor(const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom != 16384 && prgRom != 32768) {
    throw std::invalid_argument("CNROM carries 16 or 32 KB of PRG ROM; the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  // The CHR: 8 KB banks of ROM, one bank to sixteen, and no RAM. A single 8 KB bank is the
  // same latch and ROM with no latch bit reaching the ROM.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || (chrRom != 8192 && chrRom != 16384 && chrRom != 32768 &&
                                     chrRom != 65536 && chrRom != 131072)) {
    throw std::invalid_argument("CNROM carries 8, 16, 32, 64 or 128 KB of CHR ROM and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none, or Namco's 2 KB, which the window decodes; the 8 KB an iNES header
  // infers is carried in the cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 2048 && prgRam != 8192) {
    throw std::invalid_argument(
        "CNROM carries no PRG RAM, or 2 KB on Namco's board; the header declares " +
        std::to_string(prgRam) + " bytes");
  }
  requireFixedMirroring("CNROM", cartridge);
  switch (cartridge.submapper) {
    case 0:
    case 1:
    case 2:
      break;
    case 4:
    case 5:
    case 6:
    case 7:
      throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                  " of mapper 3 is mapper 185's chip-select wiring, which is "
                                  "not built");
    default:
      throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                  " is not one of mapper 3's");
  }
  return Board{Cnrom{}};
}

// Fills a board's own RAM from the seed as the machine fills every RAM: repeated from its
// start, an empty seed filling with $00.
void fillFromSeed(std::span<std::uint8_t> ram, std::span<const std::uint8_t> seed) noexcept {
  for (std::size_t i = 0; i < ram.size(); ++i) {
    ram[i] = seed.empty() ? std::uint8_t{0} : seed[i % seed.size()];
  }
}

// Whether a cartridge names four-screen nametable RAM: the mirroring, or the header's bit
// with no mirroring named over it (NESdev wiki, "MMC3", Nametable arrangement).
bool namesFourScreen(const Cartridge& cartridge) noexcept {
  return cartridge.mirroring == Mirroring::FourScreen || cartridge.alternativeNametables;
}

// Whether a cartridge names a single screen, which a board's register selects.
bool namesSingleScreen(const Cartridge& cartridge) noexcept {
  return cartridge.mirroring == Mirroring::SingleScreenLower ||
         cartridge.mirroring == Mirroring::SingleScreenUpper;
}

// Refuses a PRG ROM the MMC3 cannot bank: 8 KB banks behind six address lines, up to
// 512 KB; the two fixed windows are the ROM's last two banks whatever their count, so two
// banks are enough (NESdev wiki, "MMC3", Banks and Bank data).
void requireMmc3PrgRom(const char* board, const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 16384 || prgRom > 524288 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        std::string(board) +
        " carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
}

// Mapper 4 and what the MMC3's and the MMC6's boards can carry (NESdev wiki, "MMC3": the
// infobox, Banks, Bank data, iNES Mapper 004 and MMC6; "MMC6", the infobox and Banks;
// "TxROM", the board table and Various notes; "NES 2.0 submappers", 004).
Board mmc3For(const Cartridge& cartridge, std::span<const std::uint8_t> ramSeed) {
  requireMmc3PrgRom("MMC3", cartridge);
  // The CHR: 8 to 256 KB of ROM, or 8 KB of RAM on TGROM and TNROM.
  const std::size_t chrRom = cartridge.chrRom.size();
  const std::size_t chrRam = cartridge.chrRamBytes;
  const bool romShape =
      chrRam == 0 && chrRom >= 8192 && chrRom <= 262144 && (chrRom & (chrRom - 1)) == 0;
  const bool ramShape = chrRom == 0 && chrRam == 8192;
  if (!romShape && !ramShape) {
    throw std::invalid_argument("MMC3 carries 8 to 256 KB of CHR ROM, or 8 KB of CHR RAM, in "
                                "1 KB banks; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: under submapper 1 the MMC6's kilobyte, or the 8 KB an iNES header infers
  // with the submapper named over it, of which the first kilobyte is decoded; otherwise the
  // 8 KB the protect register enables, or none.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (cartridge.submapper == 1) {
    if (prgRam != 1024 && prgRam != 8192) {
      throw std::invalid_argument(
          "the MMC6 carries 1 KB of PRG RAM inside the chip, or the 8 KB an iNES header "
          "infers; the header declares " + std::to_string(prgRam) + " bytes");
    }
  } else if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("MMC3 carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The nametables: the register drives CIRAM A10, so horizontal and vertical stand aside;
  // four-screen RAM is on the TR1ROM and TVROM boards, which neither the MMC6's board nor
  // the solder-pad boards are.
  if (namesFourScreen(cartridge)) {
    if (cartridge.submapper == 1) {
      throw std::invalid_argument("the MMC6's board (HKROM) has no four-screen RAM");
    }
    if (cartridge.submapper == 2) {
      throw std::invalid_argument("submapper 2 of mapper 4 is a board with solder pads "
                                  "(TEROM, TFROM), which has no four-screen RAM");
    }
  }
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("MMC3 has no single-screen wiring; its nametable register "
                                "selects the two arrangements");
  }
  switch (cartridge.submapper) {
    case 0:
    case 1:
    case 2:
    case 4:
      break;
    case 3:
      throw std::invalid_argument(
          "submapper 3 of mapper 4 is Acclaim's MC-ACC, which is not built");
    case 5:
      throw std::invalid_argument(
          "submapper 5 of mapper 4 is the T9552 scrambling chip, which is not built");
    default:
      throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                  " is not one of mapper 4's");
  }
  Mmc3 board;
  fillFromSeed(board.fourScreenRam, ramSeed);
  return Board{board};
}

// Mapper 5 and what the ExROM boards can carry (NESdev wiki, "MMC5": the infobox, Banks, PRG
// Bankswitching, PRG-RAM configurations; "ExROM", Board Types; "NES 2.0 submappers": no entry
// for mapper 5).
Board mmc5For(const Cartridge& cartridge, std::span<const std::uint8_t> ramSeed) {
  // The PRG ROM: a power of two in 8 KB banks up to the chip's seven bank lines. The $E000
  // window is the ROM's last 8 KB bank whatever their count, so 16 KB is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 16384 || prgRom > 1048576 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "MMC5 carries a power of two from 16 KB to 1 MB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM on every ExROM board, a power of two up to the ten-bit registers' 1 MB.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || chrRom < 8192 || chrRom > 1048576 ||
      (chrRom & (chrRom - 1)) != 0) {
    throw std::invalid_argument("MMC5 carries a power of two from 8 KB to 1 MB of CHR ROM in "
                                "1 KB banks and no CHR RAM; the header declares " +
                                chrDeclared(cartridge));
  }
  // The PRG RAM: ELROM's none, EKROM's 8 KB, ETROM's two 8 KB chips or EWROM's 32 KB.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192 && prgRam != 16384 && prgRam != 32768) {
    throw std::invalid_argument("MMC5's boards carry 0, 8, 16 or 32 KB of PRG RAM; the header "
                                "declares " + std::to_string(prgRam) + " bytes");
  }
  // The nametables: the mapping register selects each nametable's source, the single
  // screens among them, so horizontal, vertical and both single screens stand aside.
  requireNoExtraNametables("MMC5", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 5 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  Mmc5 board;
  fillFromSeed(board.exram, ramSeed);
  return Board{board};
}

// Mapper 7 and what AxROM can carry (NESdev wiki, "AxROM": the infobox, Board types,
// Overview, Banks, Registers, Variants; "NES 2.0 submappers", 007).
Board axromFor(const Cartridge& cartridge) {
  // The PRG ROM: 32 KB banks up to 256 KB, the boards made carrying 64, 128 and 256 KB; a
  // single 32 KB bank is the same latch and ROM with no register bit reaching the ROM.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 32768 || prgRom > 262144 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "AxROM carries a power of two from 32 KB to 256 KB of PRG ROM in 32 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  if (cartridge.chrRamBytes != 8192 || !cartridge.chrRom.empty()) {
    throw std::invalid_argument(
        "AxROM carries 8 KB of CHR RAM and no CHR ROM; the header declares " +
        chrDeclared(cartridge));
  }
  // The PRG RAM: none; the 8 KB an iNES header infers is carried in the cartridge and
  // decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("AxROM carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The register drives CIRAM A10, so any arrangement the cartridge names stands aside;
  // only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("AxROM", cartridge);
  switch (cartridge.submapper) {
    case 0:
    case 1:
    case 2:
      break;
    default:
      throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                  " is not one of mapper 7's");
  }
  return Board{Axrom{}};
}

// Mapper 9 and what the MMC2's boards can carry (NESdev wiki, "MMC2": the infobox, Banks,
// Registers; "NES 2.0 submappers": no entry for mapper 9).
Board mmc2For(const Cartridge& cartridge) {
  // The PRG ROM: 8 KB banks behind the register's four bits, up to 128 KB; one switched
  // bank and the last three fixed, so four banks are the smallest ROM the windows cover.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 32768 || prgRom > 131072 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "MMC2 carries a power of two from 32 KB to 128 KB of PRG ROM in 8 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: 4 KB banks of ROM behind the registers' five bits, up to 128 KB, and no RAM.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || chrRom < 8192 || chrRom > 131072 ||
      (chrRom & (chrRom - 1)) != 0) {
    throw std::invalid_argument("MMC2 carries 8 to 128 KB of CHR ROM in 4 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none on the boards made for the console; the 8 KB an iNES header infers
  // is carried in the cartridge and decoded by nothing, and the PlayChoice board's RAM is
  // on an image makeCartridge refuses.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument(
        "MMC2 carries no PRG RAM on the PNROM and PEEOROM boards; the header declares " +
        std::to_string(prgRam) + " bytes");
  }
  // The mirroring register drives CIRAM A10, so the arrangement the cartridge names stands
  // aside; only a layout the register cannot give is refused.
  requireNoExtraNametables("MMC2", cartridge);
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("MMC2 has no single-screen wiring; its mirroring register "
                                "selects the two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 9 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Mmc2{}};
}

// Mapper 10 and what the MMC4's boards can carry (NESdev wiki, "MMC4": the infobox, Banks,
// Registers; "NES 2.0 submappers": no entry for mapper 10).
Board mmc4For(const Cartridge& cartridge) {
  // The PRG ROM: 16 KB banks behind the register's four bits, up to 256 KB; one switched
  // bank and the last fixed, so two banks are the smallest ROM the windows cover.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 32768 || prgRom > 262144 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "MMC4 carries a power of two from 32 KB to 256 KB of PRG ROM in 16 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: 4 KB banks of ROM behind the registers' five bits, up to 128 KB, and no RAM.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || chrRom < 8192 || chrRom > 131072 ||
      (chrRom & (chrRom - 1)) != 0) {
    throw std::invalid_argument("MMC4 carries 8 to 128 KB of CHR ROM in 4 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the 8 KB fixed bank, or none under a header that names none, the window
  // then nobody's.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("MMC4 carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The mirroring register drives CIRAM A10, so the arrangement the cartridge names stands
  // aside; only a layout the register cannot give is refused.
  requireNoExtraNametables("MMC4", cartridge);
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("MMC4 has no single-screen wiring; its mirroring register "
                                "selects the two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 10 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Mmc4{}};
}

// Mapper 11 and what the Color Dreams board can carry (NESdev wiki, "Color Dreams": the
// infobox, the submappers, Banks, Registers; "NES 2.0 submappers", 011).
Board colorDreamsFor(const Cartridge& cartridge) {
  // The PRG ROM: 32 KB banks up to 128 KB; a single 32 KB bank is the same latch and ROM
  // with no register bit reaching the ROM.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 32768 || prgRom > 131072 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "Color Dreams carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; "
        "the header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: 8 KB banks of ROM up to 128 KB, and no RAM; a single 8 KB bank is the same
  // latch and ROM with no register bit reaching the ROM.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || chrRom < 8192 || chrRom > 131072 ||
      (chrRom & (chrRom - 1)) != 0) {
    throw std::invalid_argument("Color Dreams carries 8 to 128 KB of CHR ROM in 8 KB banks and "
                                "no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none; the 8 KB an iNES header infers is carried in the cartridge and
  // decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("Color Dreams carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireFixedMirroring("Color Dreams", cartridge);
  switch (cartridge.submapper) {
    case 0:
    case 1:
    case 2:
      break;
    default:
      throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                  " is not one of mapper 11's");
  }
  return Board{ColorDreams{}};
}

// Mapper 13 and what CPROM carries (NESdev wiki, "CPROM": Overview, Banks, Registers; "NES
// 2.0 submappers": no entry for mapper 13).
Board cpromFor(const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom != 32768) {
    throw std::invalid_argument("CPROM carries 32 KB of PRG ROM; the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  // The CHR: 16 KB of RAM in four 4 KB pages, and no ROM.
  if (!cartridge.chrRom.empty() || cartridge.chrRamBytes != 16384) {
    throw std::invalid_argument("CPROM carries 16 KB of CHR RAM in four 4 KB pages and no CHR "
                                "ROM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none; the 8 KB an iNES header infers is carried in the cartridge and
  // decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("CPROM carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireFixedMirroring("CPROM", cartridge);
  // Overview: "Nametable mirroring: Vertical"; Hardware names no solder pad.
  if (cartridge.mirroring != Mirroring::Vertical) {
    throw std::invalid_argument("CPROM is wired for vertical mirroring with no solder pad; the "
                                "header declares horizontal");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 13 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Cprom{}};
}

// Mapper 16 and what the Bandai FCG-1, FCG-2 and LZ93D50 boards carry, the chip by submapper and
// the EEPROM by the cartridge's RAM (NESdev wiki, "INES Mapper 016": the lead, the submapper
// table, Game List, Banks, Similar Mappers; "NES 2.0 submappers", 016).
Board bandaiFcgFor(const Cartridge& cartridge) {
  // The PRG ROM: the register's four bits; the last bank is fixed whatever the count, so one bank
  // is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 262144)) {
    throw std::invalid_argument(
        "Bandai FCG carries a power of two from 16 KB to 256 KB of PRG ROM in 16 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, the registers' eight bits; the boards with CHR RAM are the page's Similar
  // Mappers.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("Bandai FCG carries 8 to 256 KB of CHR ROM in 1 KB banks and no "
                                "CHR RAM, the boards with CHR RAM being mapper 153's and 157's, "
                                "which are not built; the header declares " +
                                chrDeclared(cartridge));
  }
  // The PRG RAM: the LZ93D50's 24C02, or nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 256) {
    throw std::invalid_argument(
        "Bandai FCG carries the LZ93D50's 256-byte 24C02 EEPROM or no RAM; the cartridge carries " +
        std::to_string(prgRam) + " bytes");
  }
  // The arrangement register selects the single screens, so every arrangement the config names
  // stands aside; only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("Bandai FCG", cartridge);
  switch (cartridge.submapper) {
    case 0:
    case 4:
    case 5:
      break;
    case 1:
      throw std::invalid_argument("submapper 1 of mapper 16 is the LZ93D50 with a 128-byte 24C01, "
                                  "mapper 159; build the cartridge as mapper 159");
    case 2:
      throw std::invalid_argument("submapper 2 of mapper 16 is the Datach Joint ROM System, "
                                  "mapper 157, which is not built");
    case 3:
      throw std::invalid_argument("submapper 3 of mapper 16 is the LZ93D50 with 8 KB of PRG RAM in "
                                  "place of the EEPROM, mapper 153, which is not built");
    default:
      throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                  " is not one of mapper 16's");
  }
  if (cartridge.submapper == 4 && prgRam != 0) {
    throw std::invalid_argument("the FCG-1 and FCG-2 (submapper 4 of mapper 16) carry no EEPROM; "
                                "the cartridge carries " + std::to_string(prgRam) + " bytes");
  }
  return Board{BandaiFcg{}};
}

// Mapper 18 and what the SS88006 boards carry (NESdev wiki, "INES Mapper 018": the infobox,
// Banks, Registers; "NES 2.0 submappers": no entry for mapper 18).
Board ss88006For(const Cartridge& cartridge) {
  // The PRG ROM: the selects' six bits; the last bank is fixed whatever the count, so two banks
  // are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "SS88006 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, the infobox's 256K in 1Kx8.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("SS88006 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's 8K, "optional", decoded under the protect register's enable.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("SS88006 carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The mirroring register selects the single screens, so every arrangement the config names
  // stands aside; only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("SS88006", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 18 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Ss88006{}};
}

// Mapper 19 and what the Namco 129 and 163 boards carry (NESdev wiki, "INES Mapper 019": the
// infobox, the lead, Banks, CHR Memory Configurations; "NES 2.0 submappers", 019).
Board namco163For(const Cartridge& cartridge) {
  // The PRG ROM: the six bits of a select; the last bank is fixed whatever the count, so two
  // banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "Namco 163 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: the infobox's 256K, "Only CHR-ROM" or "Only CHR-RAM".
  const std::size_t chrRom = cartridge.chrRom.size();
  const std::size_t chrRam = cartridge.chrRamBytes;
  if ((chrRom != 0 && chrRam != 0) || !powerOfTwoWithin(chrRom + chrRam, 8192, 262144)) {
    throw std::invalid_argument("Namco 163 carries 8 to 256 KB of CHR, ROM or RAM and not both, "
                                "in 1 KB banks; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the chip's 128 bytes, which makeCartridge carries on mapper 19, beside none or
  // the infobox's 8K.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 128 && prgRam != 8320) {
    throw std::invalid_argument("Namco 163 carries 128 bytes of RAM inside the chip and 8 KB of "
                                "PRG RAM or none beside it, 128 or 8320 bytes in all; the "
                                "cartridge carries " + std::to_string(prgRam) + " bytes");
  }
  // The twelve select registers drive every nametable, so horizontal, vertical and both single
  // screens stand aside.
  requireNoExtraNametables("Namco 163", cartridge);
  if (cartridge.submapper > 5) {
    throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                " is not one of mapper 19's");
  }
  return Board{Namco163{}};
}

// Mappers 21, 22, 23 and 25 and what the VRC2 and VRC4 boards carry, the chip and the wiring by
// submapper (NESdev wiki, "VRC2 and VRC4": the infobox, Variations, VRC2 vs VRC4, iNES mappers,
// Banks; "NES 2.0 submappers", 021 / 023 / 025).
Board vrc24For(const Cartridge& cartridge) {
  const unsigned mapper = cartridge.mapper;
  const unsigned submapper = cartridge.submapper;
  const auto notOne = [&] {
    return std::invalid_argument("submapper " + std::to_string(submapper) +
                                 " is not one of mapper " + std::to_string(mapper) + "'s");
  };
  // "NES 2.0 submappers", 021 / 023 / 025: "3. Lower addressing, VRC2 (no known examples for
  // mapper 21); 4. Higher addressing, VRC2 (no known examples)"; mapper 22 "does not require
  // submapper disambiguation".
  const auto unbuiltVrc2 = [&](const char* wiring) {
    return std::invalid_argument("submapper " + std::to_string(submapper) + " of mapper " +
                                 std::to_string(mapper) + " is a VRC2 on " + wiring +
                                 "'s address lines, a board the page knows no example of, which "
                                 "is not built");
  };
  if (mapper == 22 && submapper != 0) throw notOne();
  if (mapper == 21) {
    if (submapper == 3) throw unbuiltVrc2("VRC4a");
    if (submapper == 4) throw unbuiltVrc2("VRC4c");
  }
  if (mapper == 23 && submapper == 4) throw unbuiltVrc2("VRC4e");
  if (mapper == 25 && submapper == 4) throw unbuiltVrc2("VRC4d");
  if (submapper > 4) throw notOne();
  const bool vrc2 = mapper == 22 || submapper == 3;
  const std::string chip = vrc2 ? "VRC2" : "VRC4";
  // The PRG ROM: the five bank bits' 256 KB; the two fixed windows are the ROM's last two banks
  // whatever their count, so 16 KB is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 262144)) {
    throw std::invalid_argument(chip + " carries a power of two from 16 KB to 256 KB of PRG ROM in "
                                       "8 KB banks; the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, VRC2 vs VRC4: "CHR limit of 256 KiB" and "CHR limit of 512 KiB".
  if (cartridge.chrRamBytes != 0 ||
      !powerOfTwoWithin(cartridge.chrRom.size(), 8192, vrc2 ? 262144 : 524288)) {
    throw std::invalid_argument(chip + (vrc2 ? " carries 8 to 256 KB" : " carries 8 to 512 KB") +
                                " of CHR ROM in 1 KB banks and no CHR RAM; the header declares " +
                                chrDeclared(cartridge));
  }
  // The PRG RAM: Banks, the VRC4's "2 KiB PRG RAM bank (mirrored once)" inside its own decode
  // or "8 KiB PRG RAM bank (via extra circuit)"; the VRC2's 8 KB on 351948 alone. The 8 KB an
  // iNES header infers is carried on every board and decoded as each board decodes it.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (!vrc2 && prgRam != 0 && prgRam != 2048 && prgRam != 8192) {
    throw std::invalid_argument("VRC4 carries 2 KB of PRG RAM inside its own decode, 8 KB through "
                                "an external circuit, or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  if (vrc2 && prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("VRC2's boards carry 8 KB of PRG RAM on 351948 or none; the header "
                                "declares " + std::to_string(prgRam) + " bytes");
  }
  // The nametable register drives CIRAM A10; VRC2 vs VRC4: the VRC2 has "Only horizontal or
  // vertical nametable arrangement".
  requireNoExtraNametables(chip.c_str(), cartridge);
  if (vrc2 && namesSingleScreen(cartridge)) {
    throw std::invalid_argument("VRC2 has no single-screen wiring; its nametable register selects "
                                "the two arrangements");
  }
  return Board{Vrc24{}};
}

// Mappers 24 and 26 and what the VRC6 boards carry (NESdev wiki, "VRC6": the infobox, Banks, 16k
// PRG Select, 8k PRG Select, PPU Banking Style; "NES 2.0 submappers": no entry for mappers 24
// and 26).
Board vrc6For(const Cartridge& cartridge) {
  // The PRG ROM: the 16 KB select's four bits; the last 8 KB bank is fixed whatever the count,
  // so one 16 KB bank is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 262144)) {
    throw std::invalid_argument(
        "VRC6 carries a power of two from 16 KB to 256 KB of PRG ROM in 16 KB and 8 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, behind the eight-bit registers' 256 KB.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("VRC6 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's 8K, decoded under the control register's enable.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("VRC6 carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The control register drives CIRAM A10 and selects the single screens, so any arrangement
  // the cartridge names stands aside; "the three commercial VRC6 games neither provided extra
  // nametable RAM, nor used ROM nametables".
  requireNoExtraNametables("VRC6", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper " + std::to_string(cartridge.mapper) +
                                " is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Vrc6{}};
}

// Mapper 32 and what the G-101 boards carry, Major League's wiring by submapper (NESdev wiki,
// "INES Mapper 032": Banks, Registers, Notes; "NES 2.0 submappers", 032).
Board g101For(const Cartridge& cartridge) {
  // The PRG ROM: the selects' five bits; the last two banks are fixed whatever the count, so
  // two banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 262144)) {
    throw std::invalid_argument(
        "G-101 carries a power of two from 16 KB to 256 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, behind the eight-bit registers of CHR-ROM Bank Select.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("G-101 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the board's 8 KB at $6000-$7FFF, which the chip does not decode and Image
  // Fight keeps its map in, or none.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("G-101's board carries 8 KB of PRG RAM or none; the header "
                                "declares " + std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("G-101", cartridge);
  // The register selects the two arrangements; on Major League's board CIRAM A10 is tied high,
  // so every arrangement the config names stands aside.
  if (cartridge.submapper == 0 && namesSingleScreen(cartridge)) {
    throw std::invalid_argument("G-101 has no single-screen wiring; its mirroring register "
                                "selects the two arrangements");
  }
  if (cartridge.submapper > 1) {
    throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                " is not one of mapper 32's");
  }
  return Board{G101{}};
}

// Mapper 33 and what the TC0190 boards carry (NESdev wiki, "INES Mapper 033": the lead, Disch's
// notes, the note on the 2 KB banks; "NES 2.0 submappers": no entry for mapper 33).
Board tc0190For(const Cartridge& cartridge) {
  // The PRG ROM: the selects' six bits; the last two banks are fixed whatever the count, so two
  // banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "TC0190 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, the 2 KB registers' whole byte reaching 512 KB.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 524288)) {
    throw std::invalid_argument("TC0190 carries 8 to 512 KB of CHR ROM in 2 KB and 1 KB banks and "
                                "no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none on the page; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("TC0190 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("TC0190", cartridge);
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("TC0190 has no single-screen wiring; its mirroring bit selects "
                                "the two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 33 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Tc0190{}};
}

// Mapper 34 and what BNROM carries, NINA-001 refused by name (NESdev wiki, "INES Mapper
// 034": the opening's rule by CHR size and submapper, BNROM's infobox, Banks and Register;
// "NES 2.0 submappers", 034).
Board bnromFor(const Cartridge& cartridge) {
  if (cartridge.submapper == 1) {
    throw std::invalid_argument(
        "submapper 1 of mapper 34 is the NINA-001 board, which is not built");
  }
  // The opening: with no submapper, CHR ROM above 8 KB is NINA-001, BNROM having no CHR
  // banking.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.submapper == 0 && chrRom > 8192) {
    throw std::invalid_argument("mapper 34 with " + std::to_string(chrRom) +
                                " bytes of CHR ROM is the NINA-001 board, which is not built; "
                                "BNROM carries 8 KB of CHR");
  }
  if (cartridge.submapper != 0 && cartridge.submapper != 2) {
    throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                " is not one of mapper 34's");
  }
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 32768 || prgRom > 131072 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "BNROM carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  requireChr8K("BNROM", cartridge);
  // The PRG RAM: none; the 8 KB an iNES header infers is carried in the cartridge and
  // decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("BNROM carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireFixedMirroring("BNROM", cartridge);
  return Board{Bnrom{}};
}

// Mapper 48 and what the TC0690 boards carry (NESdev wiki, "INES Mapper 048": the lead,
// Registers, PRG Setup, CHR Setup; "INES Mapper 033", the note on the 2 KB banks; "NES 2.0
// submappers": no entry for mapper 48).
Board tc0690For(const Cartridge& cartridge) {
  // The PRG ROM: the selects' six bits; the last two banks are fixed whatever the count, so two
  // banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "TC0690 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, the 2 KB registers' whole byte reaching 512 KB.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 524288)) {
    throw std::invalid_argument("TC0690 carries 8 to 512 KB of CHR ROM in 2 KB and 1 KB banks and "
                                "no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none on the page; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("TC0690 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("TC0690", cartridge);
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("TC0690 has no single-screen wiring; its mirroring register "
                                "selects the two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 48 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Tc0690{}};
}

// Mapper 65 and what the H3001 boards carry (NESdev wiki, "INES Mapper 065": the lead,
// Registers, On Powerup, CHR Setup; "NES 2.0 submappers": no entry for mapper 65).
Board h3001For(const Cartridge& cartridge) {
  // The PRG ROM: the fixed banks $3E and $3F reach 64 banks of 8 KB; the last two are fixed
  // whatever the count, so two banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "H3001 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, the registers' byte of 1 KB banks reaching 256 KB.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("H3001 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none on the page; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("H3001 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The mirroring register drives CIRAM A10 and selects the lower single screen, so any other
  // arrangement the cartridge names stands aside.
  requireNoExtraNametables("H3001", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 65 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{H3001{}};
}

// Mapper 66 and what GxROM carries (NESdev wiki, "GxROM": the infobox, Board Types, Banks,
// Registers, Variants; "NES 2.0 submappers": no entry for mapper 66).
Board gxromFor(const Cartridge& cartridge) {
  // The PRG ROM: 32 KB banks up to GNROM's 128 KB; a single 32 KB bank is the same latch
  // and ROM with no register bit reaching the ROM.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom < 32768 || prgRom > 131072 || (prgRom & (prgRom - 1)) != 0) {
    throw std::invalid_argument(
        "GxROM carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: 8 KB banks of ROM up to 32 KB, and no RAM.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || (chrRom != 8192 && chrRom != 16384 && chrRom != 32768)) {
    throw std::invalid_argument("GxROM carries 8, 16 or 32 KB of CHR ROM and no CHR RAM; the "
                                "header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none; the 8 KB an iNES header infers is carried in the cartridge and
  // decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("GxROM carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireFixedMirroring("GxROM", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 66 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Gxrom{}};
}

// Mapper 67 and what the Sunsoft-3 board carries (NESdev wiki, "INES Mapper 067": Overview,
// Banks, CHR bank 0…3, PRG bank; "NES 2.0 submappers": no entry for mapper 67).
Board sunsoft3For(const Cartridge& cartridge) {
  // The PRG ROM: one switched 16 KB bank and the fixed last, up to the page's 256 KB.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 32768, 262144)) {
    throw std::invalid_argument(
        "Sunsoft-3 carries a power of two from 32 KB to 256 KB of PRG ROM in 16 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, behind the six bank pins' 128 KB.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 131072)) {
    throw std::invalid_argument("Sunsoft-3 carries 8 to 128 KB of CHR ROM in 2 KB banks and no "
                                "CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none; the 8 KB an iNES header infers is carried in the cartridge and decoded
  // by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("Sunsoft-3 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The mirroring register drives CIRAM A10, so any arrangement the cartridge names stands
  // aside; only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("Sunsoft-3", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 67 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Sunsoft3{}};
}

// Mapper 68 and what the Sunsoft-4 board carries, the licensing IC refused by submapper
// (NESdev wiki, "INES Mapper 068": Overview, Banks, $6000-$7FFF: Licensing IC, $F000-$FFFF:
// PRG-ROM bank; "NES 2.0 submappers", 068).
Board sunsoft4For(const Cartridge& cartridge) {
  if (cartridge.submapper == 1) {
    throw std::invalid_argument(
        "submapper 1 of mapper 68 is Nantettatte!! Baseball's licensing IC and external ROM, "
        "which are not in the image and not built");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                " is not one of mapper 68's");
  }
  // The PRG ROM: one switched 16 KB bank and the fixed last, up to the page's 256 KB.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 32768, 262144)) {
    throw std::invalid_argument(
        "Sunsoft-4 carries a power of two from 32 KB to 256 KB of PRG ROM in 16 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("Sunsoft-4 carries 8 to 256 KB of CHR ROM in 2 KB banks and no "
                                "CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the page's "Up to 8 KiB", or none under a header that names none, the window
  // then nobody's.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("Sunsoft-4 carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The nametable control drives CIRAM A10, so any arrangement the cartridge names stands
  // aside; only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("Sunsoft-4", cartridge);
  return Board{Sunsoft4{}};
}

// Mapper 69 and what the FME-7, 5A and 5B boards carry (NESdev wiki, "Sunsoft FME-7": the
// infobox, Differences between FME-7, 5A and 5B, Banks, PRG Bank 0; "NES 2.0 submappers": no
// entry for mapper 69).
Board fme7For(const Cartridge& cartridge) {
  // The PRG ROM: 8 KB banks behind six bank bits, up to 512 KB; one switched bank and the
  // fixed last, so 16 KB is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "FME-7 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("FME-7 carries 8 to 256 KB of CHR ROM in 1 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none, or a chip from 2 KB to the infobox's 512 KB, paged through the 8 KB
  // window by command $8's bank bits.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && !powerOfTwoWithin(prgRam, 2048, 524288)) {
    throw std::invalid_argument("FME-7 carries no PRG RAM, or a power of two from 2 KB to "
                                "512 KB banked in 8 KB pages; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // Command $C drives CIRAM A10, so any arrangement the cartridge names stands aside; only a
  // layout the console's RAM cannot give is refused.
  requireNoExtraNametables("FME-7", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 69 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Fme7{}};
}

// Mappers 70 and 152 and what the board of Family Trainer, Kamen Rider Club and Space Shadow
// carries, and the same latch wired for one screen on Arkanoid II's and Gegege no Kitarou 2's
// board (NESdev wiki, "INES Mapper 070": Registers, PRG Setup, the note; "INES Mapper 152":
// Registers, PRG Setup; "NES 2.0 submappers": no entry for either).
Board mapper70For(const Cartridge& cartridge) {
  const bool mapper152 = cartridge.mapper == 152;
  const std::string board = mapper152 ? "Mapper 152's board" : "Mapper 70's board";
  // The PRG ROM: the latch's four PRG bits on mapper 70 and three on mapper 152; the last bank
  // is fixed whatever the count, so one bank is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, mapper152 ? 131072 : 262144)) {
    throw std::invalid_argument(board + " carries a power of two from 16 KB to " +
                                (mapper152 ? "128 KB" : "256 KB") +
                                " of PRG ROM in 16 KB banks; the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  // The CHR: the latch's four CHR bits of 8 KB banks, ROM alone.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 131072)) {
    throw std::invalid_argument(board +
                                " carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; "
                                "the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: none on either page; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument(board + " carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The header's alternative-nametables bit tells the wiring and is never refused; only a layout
  // the console's RAM cannot give is.
  if (cartridge.mirroring == Mirroring::FourScreen) {
    throw std::invalid_argument(board + " has no four-screen RAM");
  }
  // On the one-screen wiring the latch drives CIRAM A10 and every arrangement stands aside; on
  // mapper 70's the arrangement is the board's, fixed.
  const bool oneScreen = mapper152 || cartridge.header.alternativeNametables;
  if (!oneScreen && namesSingleScreen(cartridge)) {
    throw std::invalid_argument(
        "Mapper 70's board has no single-screen wiring; its nametable arrangement is fixed, and "
        "the board wired for one screen is mapper 152");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper " + std::to_string(cartridge.mapper) +
                                " is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Mapper70{}};
}

// Mappers 72 and 92 and what Jaleco's JF-17 board carries, mapper 92 the same latch with its
// bank at $C000 (NESdev wiki, "INES Mapper 072": Overview, Registers, Hardware; "INES Mapper
// 092", PRG Setup; "NES 2.0 submappers": no entry for either).
Board jf17For(const Cartridge& cartridge) {
  const std::string board = cartridge.mapper == 92 ? "Mapper 92's board" : "JF-17";
  // The PRG ROM: the select's four bits of 16 KB banks; a single bank is both windows.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 262144)) {
    throw std::invalid_argument(board +
                                " carries a power of two from 16 KB to 256 KB of PRG ROM in 16 KB "
                                "banks; the header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: Overview's "128 KiB ROM", the select's four bits of 8 KB banks.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 131072)) {
    throw std::invalid_argument(board +
                                " carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR RAM; "
                                "the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: Overview's "PRG RAM: None"; the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument(board + " carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables(board.c_str(), cartridge);
  // Overview: "Cuttable trace selects vertical or horizontal mirroring".
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument(board +
                                " has no single-screen wiring; a cuttable trace fixes horizontal "
                                "or vertical");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper " + std::to_string(cartridge.mapper) +
                                " is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Jf17{}};
}

// Mapper 73 and what the VRC3 board carries (NESdev wiki, "VRC3": the infobox, Banks, PRG
// Select; "NES 2.0 submappers": no entry for mapper 73).
Board vrc3For(const Cartridge& cartridge) {
  // The PRG ROM: one switched 16 KB bank behind three bank bits and the fixed last.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 32768, 131072)) {
    throw std::invalid_argument(
        "VRC3 carries a power of two from 32 KB to 128 KB of PRG ROM in 16 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: the infobox's "8K RAM".
  if (!cartridge.chrRom.empty() || cartridge.chrRamBytes != 8192) {
    throw std::invalid_argument(
        "VRC3 carries 8 KB of CHR RAM and no CHR ROM; the header declares " +
        chrDeclared(cartridge));
  }
  // The PRG RAM: the "optional 8 KiB PRG RAM bank".
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("VRC3 carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The infobox: "Fixed H or V, controlled by solder pads".
  requireFixedMirroring("VRC3", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 73 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Vrc3{}};
}

// Mapper 75 and what the VRC1 boards carry (NESdev wiki, "VRC1": the infobox, Banks, Registers;
// "Mirroring", 4-Screen; "NES 2.0 submappers": no entry for mapper 75).
Board vrc1For(const Cartridge& cartridge, std::span<const std::uint8_t> ramSeed) {
  // The PRG ROM: 8 KB banks behind four bank bits, up to 128 KB; the $E000 window is the ROM's
  // last bank whatever their count, so 16 KB is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 131072)) {
    throw std::invalid_argument(
        "VRC1 carries a power of two from 16 KB to 128 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: 4 KB banks of ROM behind five bank bits, up to 128 KB, and no RAM.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 131072)) {
    throw std::invalid_argument("VRC1 carries 8 to 128 KB of CHR ROM in 4 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's none; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("VRC1 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The control register drives CIRAM A10, so horizontal and vertical stand aside; a cartridge
  // wired for four screens carries its own RAM, which the mirroring bit leaves alone.
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("VRC1 has no single-screen wiring; its mirroring register selects "
                                "the two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 75 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  Vrc1 board;
  fillFromSeed(board.fourScreenRam, ramSeed);
  return Board{board};
}

// Mapper 77 and what Napoleon Senki's 74161 board carries (NESdev wiki, "INES Mapper 077": the
// lead, Registers, CHR Setup, Hardware; "NES 2.0 submappers": no entry for mapper 77).
Board irem74161For(const Cartridge& cartridge) {
  // The PRG ROM: the latch's four bits of 32 KB banks.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 32768, 524288)) {
    throw std::invalid_argument(
        "Irem 74161 carries a power of two from 32 KB to 512 KB of PRG ROM in 32 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM behind the latch's four bits of 2 KB banks, beside the board's 8 KB of RAM.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 8192 ||
      (chrRom != 8192 && chrRom != 16384 && chrRom != 32768)) {
    throw std::invalid_argument("Irem 74161 carries 8, 16 or 32 KB of CHR ROM in 2 KB banks "
                                "beside 8 KB of CHR RAM; the header declares " +
                                chrDeclared(cartridge));
  }
  // The PRG RAM: none in the Hardware section; the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("Irem 74161 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The board's decoder lays out its nametables, so four screens, horizontal, vertical and the
  // header's bit all stand aside.
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("Irem 74161 has no single-screen wiring; its nametables are the "
                                "first two in its CHR RAM and the console's two");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 77 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Irem74161{}};
}

// Mapper 78 and what Holy Diver's and Cosmo Carrier's board carries, the wiring by submapper or
// by the header's bit (NESdev wiki, "INES Mapper 078": Overview, Banks, Bank Select, the
// paragraph on iNES headers; "NES 2.0 submappers", 078).
Board mapper78For(const Cartridge& cartridge) {
  // The PRG ROM: Overview's 128 KiB, the latch's three bits; the last bank is fixed whatever
  // the count.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 131072)) {
    throw std::invalid_argument(
        "Mapper 78's board carries a power of two from 16 KB to 128 KB of PRG ROM in 16 KB banks; "
        "the header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: Overview: "CHR capacity: 128KiB ROM".
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 131072)) {
    throw std::invalid_argument("Mapper 78's board carries 8 to 128 KB of CHR ROM in 8 KB banks "
                                "and no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: Overview: "PRG RAM: No"; the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("Mapper 78's board carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The latch drives CIRAM A10, so horizontal, vertical and the single screens stand aside; the
  // header's alternative-nametables bit tells the wiring and is never refused.
  if (cartridge.mirroring == Mirroring::FourScreen) {
    throw std::invalid_argument(
        "Mapper 78's board has no four-screen RAM; its latch drives CIRAM A10");
  }
  // "NES 2.0 submappers", 078: 1 Cosmo Carrier, 3 Holy Diver, 2 "Deprecated".
  if (cartridge.submapper == 2) {
    throw std::invalid_argument(
        "submapper 2 of mapper 78 is a deprecated variant with fixed vertical mirroring and PRG "
        "RAM, which no cartridge used and which is not built");
  }
  if (cartridge.submapper > 3) {
    throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                " is not one of mapper 78's");
  }
  return Board{Mapper78{}};
}

// Mappers 80 and 207 and what the X1-005 boards carry (NESdev wiki, "Taito X1-005": the infobox,
// the lead, Memory map; "INES Mapper 207": the lead; "NES 2.0 submappers": no entry for mapper 80
// or 207).
Board x1005For(const Cartridge& cartridge) {
  // The PRG ROM: the registers' six bits; the last bank is fixed whatever the count, so two
  // banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "X1-005 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: the infobox's "CHR capacity 256K", ROM alone.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("X1-005 carries 8 to 256 KB of CHR ROM in 2 KB and 1 KB banks and "
                                "no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's "PRG RAM capacity 128B", inside the chip; the cartridge carries
  // it under either header format.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 128) {
    throw std::invalid_argument(
        "X1-005 carries 128 bytes of RAM inside the chip and no other PRG RAM; the cartridge "
        "carries " + std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("X1-005", cartridge);
  // The lead: "Board wiring variant for single screen nametable arrangement exists and is
  // allocated at iNES Mapper 207"; under mapper 80 the register selects the two arrangements,
  // and under mapper 207 the two 2 KB CHR registers' bit 7 drives CIRAM A10 ("INES Mapper 207",
  // Mirroring), so horizontal and vertical in the header or the config stand aside there.
  if (namesSingleScreen(cartridge)) {
    if (cartridge.mapper == 207) {
      throw std::invalid_argument(
          "X1-005 under mapper 207 drives CIRAM A10 from bit 7 of its two 2 KB CHR registers, "
          "not from a single-screen value in the config");
    }
    throw std::invalid_argument(
        "X1-005 under mapper 80 has no single-screen wiring; its nametable register selects the "
        "two arrangements, and the board wired for one screen is mapper 207");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper " + std::to_string(cartridge.mapper) +
                                " is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{X1005{}};
}

// Mapper 82 and what the X1-017 boards carry under iNES mapper 82's bank order (NESdev wiki,
// "Taito X1-017": the infobox, the lead, Banks, PRG Select 0/1/2; "NES 2.0 submappers": no
// entry for mapper 82).
Board x1017For(const Cartridge& cartridge) {
  // The PRG ROM: the four bank bits iNES mapper 82 reads, "iNES Mapper 082 does not support
  // more than 128 KiB of PRG"; the last bank is fixed whatever the count.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 131072)) {
    throw std::invalid_argument(
        "X1-017 under mapper 82 carries a power of two from 16 KB to 128 KB of PRG ROM in 8 KB "
        "banks, the four bank bits the mapper reads; the header declares " +
        std::to_string(prgRom) + " bytes");
  }
  // The CHR: the infobox's "CHR capacity 256K", ROM alone.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("X1-017 carries 8 to 256 KB of CHR ROM in 2 KB and 1 KB banks and "
                                "no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's "PRG RAM capacity 5K", inside the chip in three regions; the
  // cartridge carries it under either header format.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 5120) {
    throw std::invalid_argument(
        "X1-017 carries 5 KB of RAM inside the chip, 5120 bytes in three regions, and no other "
        "PRG RAM; the cartridge carries " + std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("X1-017", cartridge);
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("X1-017 has no single-screen wiring; its nametable register "
                                "selects the two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 82 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{X1017{}};
}

// Mapper 85 and what the VRC7 boards carry, the wiring by submapper (NESdev wiki, "VRC7": the
// infobox, Banks, Registers; "NES 2.0 submappers", 085).
Board vrc7For(const Cartridge& cartridge) {
  // The PRG ROM: the six bits of a select; the last 8 KB bank is fixed whatever the count, so two
  // banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "VRC7 carries a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM or RAM behind the eight-bit registers, "If CHR-RAM is used instead of CHR-ROM,
  // the banking feature is still functional".
  const std::size_t chrRom = cartridge.chrRom.size();
  const std::size_t chrRam = cartridge.chrRamBytes;
  if ((chrRom != 0 && chrRam != 0) || !powerOfTwoWithin(chrRom + chrRam, 8192, 262144)) {
    throw std::invalid_argument("VRC7 carries 8 to 256 KB of CHR, ROM or RAM, in 1 KB banks; the "
                                "header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's 8K, decoded under the control register's enable.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("VRC7 carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The control register drives CIRAM A10 and selects the single screens, so any arrangement the
  // cartridge names stands aside.
  requireNoExtraNametables("VRC7", cartridge);
  if (cartridge.submapper > 2) {
    throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                " is not one of mapper 85's");
  }
  return Board{Vrc7{}};
}

// Mapper 86 and what Jaleco's JF-13 board carries (NESdev wiki, "INES Mapper 086": the lead,
// Hardware, PRG and CHR bank; "NES 2.0 submappers": no entry for mapper 86).
Board jf13For(const Cartridge& cartridge) {
  // The PRG ROM: the register's two bits of 32 KB banks; a single bank with no bit reaching it.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 32768, 131072)) {
    throw std::invalid_argument(
        "JF-13 carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: Hardware's "64 KiB CHR ROM", the register's three bits of 8 KB banks.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 65536)) {
    throw std::invalid_argument("JF-13 carries 8 to 64 KB of CHR ROM in 8 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: Hardware's "no PRG RAM"; the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("JF-13 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("JF-13", cartridge);
  // Hardware: the parts list holds nothing that switches the nametables.
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument(
        "JF-13 has no single-screen wiring; its nametable arrangement is fixed");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 86 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Jf13{}};
}

// Mapper 87 and what the J87 boards carry (NESdev wiki, "INES Mapper 087": the infobox, the
// lead, Banks, Bank Select; "NES 2.0 submappers": no entry for mapper 87).
Board mapper87For(const Cartridge& cartridge) {
  // The PRG ROM: the infobox's 32K, or Banks' 16 KB repeated.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom != 16384 && prgRom != 32768) {
    throw std::invalid_argument("Mapper 87's board carries 16 or 32 KB of PRG ROM; the header "
                                "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: the infobox's 16k and 32K of ROM; a single 8 KB bank is the same register and ROM
  // with no bit reaching it.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || (chrRom != 8192 && chrRom != 16384 && chrRom != 32768)) {
    throw std::invalid_argument("Mapper 87's board carries 8, 16 or 32 KB of CHR ROM and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's "PRG RAM capacity None"; the 8 KB an iNES header infers is
  // carried in the cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("Mapper 87's board carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The infobox: "Fixed H or V, controlled by solder pads".
  requireFixedMirroring("Mapper 87's board", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 87 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Mapper87{}};
}

// Mappers 89 and 93 and what the Sunsoft-2's two boards carry: the Sunsoft-3 board with CHR ROM
// and a register-selected screen, the Sunsoft-3R board with CHR RAM under the chip's enable
// (NESdev wiki, "INES Mapper 089": the lead, Registers; "INES Mapper 093": the lead, Registers;
// "NES 2.0 submappers": no entry for either).
Board sunsoft2For(const Cartridge& cartridge) {
  const bool threeR = cartridge.mapper == 93;
  const std::string board =
      threeR ? "Sunsoft-2 on the Sunsoft-3R board" : "Sunsoft-2 on the Sunsoft-3 board";
  // The PRG ROM: the register's three bits of 16 KB banks; one switched bank and the fixed last
  // are the least a board holds.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 32768, 131072)) {
    throw std::invalid_argument(board +
                                " carries a power of two from 32 KB to 128 KB of PRG ROM in 16 KB "
                                "banks; the header declares " + std::to_string(prgRom) + " bytes");
  }
  if (threeR) {
    // The CHR: "INES Mapper 093", the lead: CHR RAM, its enable on the chip's CHR line.
    if (!cartridge.chrRom.empty() || cartridge.chrRamBytes != 8192) {
      throw std::invalid_argument(board + " carries 8 KB of CHR RAM and no CHR ROM; the header "
                                          "declares " + chrDeclared(cartridge));
    }
  } else if (cartridge.chrRamBytes != 0 ||
             !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 131072)) {
    // The CHR: "INES Mapper 089", Registers: the four C lines of 8 KB banks of ROM.
    throw std::invalid_argument(board + " carries 8 to 128 KB of CHR ROM in 8 KB banks and no "
                                        "CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: neither page names any; the 8 KB an iNES header infers is carried in the
  // cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument(board + " carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables(board.c_str(), cartridge);
  // "INES Mapper 093", the lead: "fixed mirroring". On the Sunsoft-3 board the register's bit 3
  // drives CIRAM A10, so every arrangement the cartridge names stands aside.
  if (threeR && namesSingleScreen(cartridge)) {
    throw std::invalid_argument(board +
                                " has no single-screen wiring; its nametable arrangement is fixed");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper " + std::to_string(cartridge.mapper) +
                                " is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Sunsoft2{}};
}

// Mapper 97 and what the TAM-S1 board carries (NESdev wiki, "INES Mapper 097": the lead,
// Registers, PRG Setup; "NES 2.0 submappers": no entry for mapper 97).
Board tamS1For(const Cartridge& cartridge) {
  // The PRG ROM: the register's five bits; the fixed bank is the last whatever the count.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "TAM-S1 carries a power of two from 16 KB to 512 KB of PRG ROM in 16 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: the one cartridge carries 8 KB of RAM; the page names no CHR banking.
  requireChr8K("TAM-S1", cartridge);
  // The PRG RAM: none on the page; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("TAM-S1 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("TAM-S1", cartridge);
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("TAM-S1 has no single-screen wiring; its register selects the "
                                "two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 97 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{TamS1{}};
}

// Mapper 105 and what NES-EVENT carries (NESdev wiki, "NES-EVENT": the infobox, Parts,
// Register, Disch Notes; "NES 2.0 submappers": no entry for mapper 105).
Board nesEventFor(const Cartridge& cartridge) {
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom != 262144) {
    throw std::invalid_argument(
        "NES-EVENT carries 256 KB of PRG ROM as two 128 KB chips; the header declares " +
        std::to_string(prgRom) + " bytes");
  }
  // The CHR: 8 KB of RAM, unbanked, and no ROM.
  if (!cartridge.chrRom.empty() || cartridge.chrRamBytes != 8192) {
    throw std::invalid_argument("NES-EVENT carries 8 KB of CHR RAM and no CHR ROM; the header "
                                "declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: 8 KB, or none under a header that names none, the window then nobody's.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("NES-EVENT carries 8 KB of PRG RAM or none; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // Disch Notes, IRQ Counter: four switches, bits 28-25 of the count.
  if (cartridge.dipSwitches && *cartridge.dipSwitches > 15) {
    throw std::invalid_argument("NES-EVENT's DIP switches are four bits, 0 to 15, bit 0 switch A "
                                "to bit 3 switch D; the config names " +
                                std::to_string(*cartridge.dipSwitches));
  }
  // The control register drives CIRAM A10, so any arrangement the cartridge names stands
  // aside; only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("NES-EVENT", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 105 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{NesEvent{}};
}

// Mapper 118 and what TxSROM carries (NESdev wiki, "INES Mapper 118"; "TxROM", the board
// table: TKSROM and TLSROM; "MMC3", Board wiring variants).
Board txsromFor(const Cartridge& cartridge) {
  requireMmc3PrgRom("TxSROM", cartridge);
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || chrRom < 8192 || chrRom > 262144 ||
      (chrRom & (chrRom - 1)) != 0) {
    throw std::invalid_argument("TxSROM carries 8 to 256 KB of CHR ROM and no CHR RAM, bit 7 "
                                "of each bank selecting a nametable; the header declares " +
                                chrDeclared(cartridge));
  }
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument(
        "TxSROM carries 8 KB of PRG RAM on TKSROM or none on TLSROM; the header declares " +
        std::to_string(prgRam) + " bytes");
  }
  if (namesFourScreen(cartridge)) {
    throw std::invalid_argument(
        "TxSROM has no four-screen RAM; its CHR bank registers select the nametables");
  }
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("TxSROM's nametables follow its CHR bank registers, not a "
                                "single-screen value in the config");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 118 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Mmc3{}};
}

// Mapper 119 and what TQROM carries (NESdev wiki, "INES Mapper 119"; "TxROM", the board
// table and the last page; "MMC3", Board wiring variants).
Board tqromFor(const Cartridge& cartridge) {
  requireMmc3PrgRom("TQROM", cartridge);
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 8192 || chrRom < 8192 || chrRom > 131072 ||
      (chrRom & (chrRom - 1)) != 0) {
    throw std::invalid_argument("TQROM carries 8 to 128 KB of CHR ROM beside 8 KB of CHR RAM, "
                                "bit 6 of each bank selecting between them; the header "
                                "declares " + chrDeclared(cartridge));
  }
  // The 8 KB an iNES header infers is carried in the cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("TQROM carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  if (namesFourScreen(cartridge)) {
    throw std::invalid_argument("TQROM has no four-screen RAM");
  }
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("TQROM has no single-screen wiring; its nametable register "
                                "selects the two arrangements");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 119 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Mmc3{}};
}

// Mapper 140 and what Jaleco's JF-11 and JF-14 boards carry (NESdev wiki, "INES Mapper 140": the
// lead, Disch's notes; "NES 2.0 submappers": no entry for mapper 140).
Board jf11For(const Cartridge& cartridge) {
  // The PRG ROM: the register's two bits of 32 KB banks.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 32768, 131072)) {
    throw std::invalid_argument(
        "JF-11 carries a power of two from 32 KB to 128 KB of PRG ROM in 32 KB banks; the header "
        "declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: the register's four bits of 8 KB banks of ROM.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 131072)) {
    throw std::invalid_argument("JF-11 carries 8 to 128 KB of CHR ROM in 8 KB banks and no CHR "
                                "RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: Disch's notes, "so there's no SRAM"; the 8 KB an iNES header infers is carried
  // in the cartridge and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("JF-11 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("JF-11", cartridge);
  // The page names no nametable hardware; the board's register switches none.
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument(
        "JF-11 has no single-screen wiring; its nametable arrangement is fixed");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 140 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Jf11{}};
}

// Mapper 159 and what the LZ93D50's board with the X24C01 carries, the chip's 128 bytes on every
// cartridge made (NESdev wiki, "INES Mapper 159": the lead, Banks, Registers; "INES Mapper 016":
// the submapper table, Similar Mappers; "NES 2.0 submappers": no entry for mapper 159).
Board mapper159For(const Cartridge& cartridge) {
  // The PRG ROM: the register's four bits; the last bank is fixed whatever the count, so one bank
  // is enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 262144)) {
    throw std::invalid_argument(
        "LZ93D50 with the X24C01 carries a power of two from 16 KB to 256 KB of PRG ROM in 16 KB "
        "banks; the header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, the registers' eight bits of 1 KB banks.
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("LZ93D50 with the X24C01 carries 8 to 256 KB of CHR ROM in 1 KB "
                                "banks and no CHR RAM; the header declares " +
                                chrDeclared(cartridge));
  }
  // The PRG RAM: the X24C01's 128 bytes and nothing else.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 128) {
    throw std::invalid_argument("LZ93D50 with the X24C01 carries the X24C01's 128 bytes and no "
                                "other RAM; the cartridge carries " + std::to_string(prgRam) +
                                " bytes");
  }
  // The arrangement register selects the single screens, so every arrangement the config names
  // stands aside; only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("LZ93D50 with the X24C01", cartridge);
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 159 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{BandaiFcg{}};
}

// Mapper 184 and what the Sunsoft-1's board carries (NESdev wiki, "INES Mapper 184": the lead,
// Register, Fantasy Zone; "NES 2.0 submappers": no entry for mapper 184).
Board sunsoft1For(const Cartridge& cartridge) {
  // The PRG ROM: the three dumps' 32 KB, unbanked; 16 KB is the same board with the ROM
  // repeated by the line it leaves unconnected.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom != 16384 && prgRom != 32768) {
    throw std::invalid_argument("Sunsoft-1 carries 16 or 32 KB of PRG ROM; the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  // The CHR: the lower window's three bits of 4 KB banks of ROM; 8 KB is the same register and
  // ROM with one line reaching it. The page's SUNSOFT-4 PCB, with CHR RAM, is not built: its one
  // program runs on mapper 93's board.
  const std::size_t chrRom = cartridge.chrRom.size();
  if (cartridge.chrRamBytes != 0 || (chrRom != 8192 && chrRom != 16384 && chrRom != 32768)) {
    throw std::invalid_argument(
        "Sunsoft-1 carries 8, 16 or 32 KB of CHR ROM in 4 KB banks and no CHR RAM; a Fantasy Zone "
        "dump with CHR RAM is the Sunsoft-3R board, mapper 93; the header declares " +
        chrDeclared(cartridge));
  }
  // The PRG RAM: "This mapper precludes iNES-default RAM because the register is mapped into
  // $6000-7FFF"; the 8 KB an iNES header infers is carried in the cartridge and decoded by
  // nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument(
        "Sunsoft-1 carries no PRG RAM; its register answers $6000-$7FFF; the header declares " +
        std::to_string(prgRam) + " bytes");
  }
  requireNoExtraNametables("Sunsoft-1", cartridge);
  // The lead's parts list switches no nametable.
  if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument(
        "Sunsoft-1 has no single-screen wiring; its nametable arrangement is fixed");
  }
  if (cartridge.submapper != 0) {
    throw std::invalid_argument("no submapper of mapper 184 is defined; the header names " +
                                std::to_string(cartridge.submapper));
  }
  return Board{Sunsoft1{}};
}

// Mapper 206 and what the Namco 108's boards carry, the unbanked boards by submapper; the three
// boards that rewire the chip's CHR lines by mapper number (NESdev wiki, "INES Mapper 206": the
// infobox, the lead, Bank data, Submappers, Variants; "INES Mapper 076"; "INES Mapper 088";
// "INES Mapper 095"; "NES 2.0 submappers", 206).
Board namco108For(const Cartridge& cartridge, std::span<const std::uint8_t> ramSeed) {
  const unsigned mapper = cartridge.mapper;
  // The PRG ROM: the four bits of a register; the two fixed windows are the ROM's last two banks
  // whatever their count, so two banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 131072)) {
    throw std::invalid_argument(
        "Namco 108 carries a power of two from 16 KB to 128 KB of PRG ROM in 8 KB banks; the "
        "header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: ROM alone, the 108's 64K, or 128K where a board rewires the lines.
  const bool chrRomOnly = cartridge.chrRamBytes == 0;
  const std::size_t chrRom = cartridge.chrRom.size();
  if (mapper == 76 && (!chrRomOnly || !powerOfTwoWithin(chrRom, 8192, 131072))) {
    throw std::invalid_argument("NAMCOT-3446 (mapper 76) carries 8 to 128 KB of CHR ROM in 2 KB "
                                "banks and no CHR RAM; the header declares " +
                                chrDeclared(cartridge));
  }
  if (mapper == 88 && (!chrRomOnly || !powerOfTwoWithin(chrRom, 8192, 131072))) {
    throw std::invalid_argument("mapper 88's board carries 8 to 128 KB of CHR ROM, PPU A12 as the "
                                "ROM's A16, and no CHR RAM; the header declares " +
                                chrDeclared(cartridge));
  }
  if (mapper == 95 && (!chrRomOnly || !powerOfTwoWithin(chrRom, 8192, 65536))) {
    throw std::invalid_argument("NAMCOT-3425 (mapper 95) carries 8 to 64 KB of CHR ROM in 2 KB and "
                                "1 KB banks and no CHR RAM; the header declares " +
                                chrDeclared(cartridge));
  }
  if (mapper == 206 && (!chrRomOnly || !powerOfTwoWithin(chrRom, 8192, 65536))) {
    throw std::invalid_argument("Namco 108 carries 8 to 64 KB of CHR ROM in 2 KB and 1 KB banks "
                                "and no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the infobox's none; the 8 KB an iNES header infers is carried in the cartridge
  // and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192) {
    throw std::invalid_argument("Namco 108 carries no PRG RAM; the header declares " +
                                std::to_string(prgRam) + " bytes");
  }
  // The nametables: a solder pad or four screens of the board's own; on NAMCOT-3425 the CHR
  // bank registers.
  if (mapper == 95) {
    if (namesFourScreen(cartridge)) {
      throw std::invalid_argument(
          "NAMCOT-3425 has no four-screen RAM; its CHR bank registers select the nametables");
    }
    if (namesSingleScreen(cartridge)) {
      throw std::invalid_argument("NAMCOT-3425's nametables follow its CHR bank registers, not a "
                                  "single-screen value in the config");
    }
  } else if (namesSingleScreen(cartridge)) {
    throw std::invalid_argument("Namco 108 has no single-screen wiring; a solder pad fixes "
                                "horizontal or vertical, or the board carries four screens of "
                                "its own RAM");
  }
  const unsigned submapper = cartridge.submapper;
  if (mapper != 206 && submapper != 0) {
    throw std::invalid_argument("no submapper of mapper " + std::to_string(mapper) +
                                " is defined; the header names " + std::to_string(submapper));
  }
  if (mapper == 206 && submapper == 1 && prgRom != 32768) {
    throw std::invalid_argument("submapper 1 of mapper 206 is a board with 32 KB of PRG ROM "
                                "unbanked (3407, 3417, 3451); the header declares " +
                                std::to_string(prgRom) + " bytes");
  }
  if (mapper == 206 && submapper > 1) {
    throw std::invalid_argument("submapper " + std::to_string(submapper) +
                                " is not one of mapper 206's");
  }
  Namco108 board;
  fillFromSeed(board.fourScreenRam, ramSeed);
  return Board{board};
}

// Whether a mapper-210 board is the Namco 175 (NESdev wiki, "NES 2.0 submappers", 210: 0, 1 and
// 2), the rule namco175.cpp reads at every call.
bool isNamco175(const Cartridge& cartridge) noexcept {
  if (cartridge.submapper == 1) return true;
  if (cartridge.submapper == 2) return false;
  return cartridge.battery ||
         (cartridge.header.format == HeaderFormat::Nes2 && cartridge.prgRamBytes != 0);
}

// Mapper 210 and what the Namco 175 and 340 boards carry, the chip by submapper or by the
// header's tell (NESdev wiki, "INES Mapper 210": the infoboxes, the comparison table, Banks,
// Notes; "NES 2.0 submappers", 210).
Board namco175For(const Cartridge& cartridge) {
  // The PRG ROM: the infobox's 512K, the six bits of a select; the last bank is fixed whatever
  // the count, so two banks are enough.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (!powerOfTwoWithin(prgRom, 16384, 524288)) {
    throw std::invalid_argument(
        "Namco 175 and 340 carry a power of two from 16 KB to 512 KB of PRG ROM in 8 KB banks; "
        "the header declares " + std::to_string(prgRom) + " bytes");
  }
  // The CHR: the infobox's 256K, "Selects 1KB page of CHR-ROM".
  if (cartridge.chrRamBytes != 0 || !powerOfTwoWithin(cartridge.chrRom.size(), 8192, 262144)) {
    throw std::invalid_argument("Namco 175 and 340 carry 8 to 256 KB of CHR ROM in 1 KB banks and "
                                "no CHR RAM; the header declares " + chrDeclared(cartridge));
  }
  // The PRG RAM: the 175's 8K, or the 2 KiB the game list gives Family Circuit '91; the 340's
  // none, the 8 KB an iNES header infers carried and decoded by nothing.
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 2048 && prgRam != 8192) {
    throw std::invalid_argument("Namco 175 carries 2 KB or 8 KB of PRG RAM or none, and Namco 340 "
                                "none; the cartridge carries " + std::to_string(prgRam) +
                                " bytes");
  }
  if (cartridge.submapper > 2) {
    throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                " is not one of mapper 210's");
  }
  // The 175's arrangement is a solder pad's; the 340's register selects every arrangement, so
  // horizontal, vertical and both single screens stand aside.
  if (isNamco175(cartridge)) {
    requireFixedMirroring("Namco 175", cartridge);
  } else {
    requireNoExtraNametables("Namco 340", cartridge);
  }
  return Board{Namco175{}};
}

// Mapper 1 and what MMC1's boards can carry, each refusal the first that applies (NESdev
// wiki, "MMC1": the infobox, the board table, SxROM connection variants, Summary and
// SZROM; "NES 2.0 submappers", 001).
Board mmc1For(const Cartridge& cartridge) {
  // The PRG ROM: a whole number of 16 KB banks up to the 512 KB SUROM and SXROM bank;
  // one bank, or a count that is not a power of two, repeats as the address lines give.
  const std::size_t prgRom = cartridge.prgRom.size();
  if (prgRom == 0 || prgRom % 16384 != 0 || prgRom > 524288) {
    throw std::invalid_argument(
        "MMC1 carries 16 KB to 512 KB of PRG ROM in 16 KB banks; the header declares " +
        std::to_string(prgRom) + " bytes");
  }
  // The CHR: 8 KB of ROM or RAM, or 16 to 128 KB of ROM, and never both.
  const std::size_t chrRom = cartridge.chrRom.size();
  const std::size_t chrRam = cartridge.chrRamBytes;
  const std::size_t chr = chrRom + chrRam;
  if ((chrRom != 0 && chrRam != 0) ||
      (chr != 8192 && chr != 16384 && chr != 32768 && chr != 65536 && chr != 131072)) {
    throw std::invalid_argument("MMC1 carries 8, 16, 32, 64 or 128 KB of CHR, ROM or RAM; "
                                "the header declares " + chrDeclared(cartridge));
  }
  const std::size_t prgRam = cartridge.prgRamBytes;
  if (prgRam != 0 && prgRam != 8192 && prgRam != 16384 && prgRam != 32768) {
    throw std::invalid_argument(
        "MMC1's boards carry 0, 8, 16 or 32 KB of PRG RAM; the header declares " +
        std::to_string(prgRam) + " bytes");
  }
  // The CHR registers' upper bits do one thing each on a board: PRG ROM A18 and the
  // RAM's two lines need 8 KB of CHR, and SZROM's RAM line leaves four bits of CHR bank.
  if (prgRom > 262144 && chr != 8192) {
    throw std::invalid_argument("MMC1 banks 512 KB of PRG ROM through a CHR line, on a board "
                                "with 8 KB of CHR; the header declares " +
                                chrDeclared(cartridge));
  }
  if (prgRam == 32768 && chr != 8192) {
    throw std::invalid_argument("MMC1 banks 32 KB of PRG RAM through two CHR lines, on a "
                                "board with 8 KB of CHR; the header declares " +
                                chrDeclared(cartridge));
  }
  if (prgRam == 16384 && chr > 65536) {
    throw std::invalid_argument("MMC1 banks 16 KB of PRG RAM through a CHR line, on a board "
                                "with at most 64 KB of CHR; the header declares " +
                                chrDeclared(cartridge));
  }
  // The control register drives CIRAM A10, so any arrangement the cartridge names stands
  // aside; only a layout the console's RAM cannot give is refused.
  requireNoExtraNametables("MMC1", cartridge);
  switch (cartridge.submapper) {
    case 0:
    case 1:
    case 2:
    case 4:
      // "NES 2.0 submappers", 001: 1, 2 and 4 are "a redundancy" emulated together in 0.
      break;
    case 5:
      if (prgRom != 32768) {
        throw std::invalid_argument(
            "submapper 5 of mapper 1 (SEROM, SHROM and SH1ROM) carries 32 KB of PRG ROM "
            "unbanked; the header declares " + std::to_string(prgRom) + " bytes");
      }
      break;
    case 3:
      throw std::invalid_argument(
          "submapper 3 of mapper 1 is the MMC1A, mapper 155, which is not built");
    case 6:
      throw std::invalid_argument("submapper 6 of mapper 1 (2ME) is not built");
    case 7:
      throw std::invalid_argument("submapper 7 of mapper 1 (KS-7058) is not built");
    default:
      throw std::invalid_argument("submapper " + std::to_string(cartridge.submapper) +
                                  " is not one of mapper 1's");
  }
  return Board{Mmc1{}};
}

}  // namespace

Board boardFor(const Cartridge& cartridge, std::span<const std::uint8_t> ramSeed) {
  // NESdev wiki, "Mirroring", Other: an arrangement a board's registers make, refused when
  // a config names it.
  if (cartridge.mirroring == Mirroring::Other) {
    throw std::invalid_argument(
        "a mirroring of Other is a board's own arrangement, made by a register per nametable "
        "(TxSROM), not one the config names; name horizontal, vertical, a single screen or "
        "four screens");
  }
  // NESdev wiki, "NES-EVENT", Disch Notes: the one board built with switches; a value the
  // board cannot honour is refused.
  if (cartridge.dipSwitches && cartridge.mapper != 105) {
    throw std::invalid_argument("mapper " + std::to_string(cartridge.mapper) +
                                " has no DIP switches; NES-EVENT, mapper 105, has four");
  }
  switch (cartridge.mapper) {
    case 0:
      return nromFor(cartridge);
    case 1:
      return mmc1For(cartridge);
    case 2:
      return uxromFor(cartridge);
    case 3:
      return cnromFor(cartridge);
    case 4:
      return mmc3For(cartridge, ramSeed);
    case 5:
      return mmc5For(cartridge, ramSeed);
    case 7:
      return axromFor(cartridge);
    case 9:
      return mmc2For(cartridge);
    case 10:
      return mmc4For(cartridge);
    case 11:
      return colorDreamsFor(cartridge);
    case 13:
      return cpromFor(cartridge);
    case 16:
      return bandaiFcgFor(cartridge);
    case 18:
      return ss88006For(cartridge);
    case 19:
      return namco163For(cartridge);
    case 21:
    case 22:
    case 23:
    case 25:
      return vrc24For(cartridge);
    case 24:
    case 26:
      return vrc6For(cartridge);
    case 32:
      return g101For(cartridge);
    case 33:
      return tc0190For(cartridge);
    case 34:
      return bnromFor(cartridge);
    case 48:
      return tc0690For(cartridge);
    case 65:
      return h3001For(cartridge);
    case 66:
      return gxromFor(cartridge);
    case 67:
      return sunsoft3For(cartridge);
    case 68:
      return sunsoft4For(cartridge);
    case 69:
      return fme7For(cartridge);
    case 70:
    case 152:
      return mapper70For(cartridge);
    case 72:
    case 92:
      return jf17For(cartridge);
    case 73:
      return vrc3For(cartridge);
    case 75:
      return vrc1For(cartridge, ramSeed);
    case 76:
      return namco108For(cartridge, ramSeed);
    case 77:
      return irem74161For(cartridge);
    case 78:
      return mapper78For(cartridge);
    case 80:
      return x1005For(cartridge);
    case 82:
      return x1017For(cartridge);
    case 85:
      return vrc7For(cartridge);
    case 86:
      return jf13For(cartridge);
    case 87:
      return mapper87For(cartridge);
    case 88:
    case 95:
      return namco108For(cartridge, ramSeed);
    case 89:
    case 93:
      return sunsoft2For(cartridge);
    case 97:
      return tamS1For(cartridge);
    case 105:
      return nesEventFor(cartridge);
    case 118:
      return txsromFor(cartridge);
    case 119:
      return tqromFor(cartridge);
    case 140:
      return jf11For(cartridge);
    case 159:
      return mapper159For(cartridge);
    case 184:
      return sunsoft1For(cartridge);
    case 185:
      throw std::invalid_argument(
          "mapper 185 is CNROM with chip-select copy protection on 8 KB of CHR ROM, "
          "which is not built");
    case 206:
      return namco108For(cartridge, ramSeed);
    case 207:
      return x1005For(cartridge);
    case 210:
      return namco175For(cartridge);
    default:
      throw std::invalid_argument("mapper " + std::to_string(cartridge.mapper) +
                                  " is not built; the boards built are 0 (NROM), 1 (MMC1), "
                                  "2 (UxROM), 3 (CNROM), 4 (MMC3), 5 (MMC5), 7 (AxROM), "
                                  "9 (MMC2), 10 (MMC4), 11 (Color Dreams), 13 (CPROM), "
                                  "16 (Bandai FCG), 18 (SS88006), 19 (Namco 163), 21 (VRC4), "
                                  "22 (VRC2), 23 (VRC2, VRC4), 24 (VRC6), 25 (VRC2, VRC4), "
                                  "26 (VRC6), 32 (G-101), 33 (TC0190), 34 (BNROM), 48 (TC0690), "
                                  "65 (H3001), 66 (GxROM), 67 (Sunsoft-3), 68 (Sunsoft-4), "
                                  "69 (FME-7), 70 (Family Trainer, Kamen Rider Club), "
                                  "72 (JF-17), 73 (VRC3), 75 (VRC1), "
                                  "76 (NAMCOT-3446), 77 (Irem 74161), "
                                  "78 (Holy Diver, Cosmo Carrier), 80 (X1-005), 82 (X1-017), "
                                  "85 (VRC7), 86 (JF-13), "
                                  "87 (J87), 88 (Namco 108, 128 KB CHR), "
                                  "89 (Sunsoft-2, Sunsoft-3 board), "
                                  "92 (JF-17, the bank at $C000), "
                                  "93 (Sunsoft-2, Sunsoft-3R board), 95 (NAMCOT-3425), "
                                  "97 (TAM-S1), 105 (NES-EVENT), 118 (TxSROM), 119 (TQROM), "
                                  "140 (JF-11, JF-14), 152 (Arkanoid II, Gegege no Kitarou 2), "
                                  "159 (LZ93D50, X24C01), 184 (Sunsoft-1), 206 (Namco 108), "
                                  "207 (X1-005, Fudou Myouou Den), "
                                  "210 (Namco 175, Namco 340)");
  }
}

bool boardCpuCycle(Board& board, const Cartridge& cartridge, CpuPins& pins,
                   std::span<std::uint8_t> prgRam) {
  return std::visit([&](auto& held) { return cpuCycle(held, cartridge, pins, prgRam); }, board);
}

bool boardPpuAccess(Board& board, const Cartridge& cartridge, PpuPins& pins,
                    std::span<std::uint8_t> chrRam) {
  return std::visit([&](auto& held) { return ppuAccess(held, cartridge, pins, chrRam); }, board);
}

Mirroring boardMirroring(const Board& board, const Cartridge& cartridge) noexcept {
  return std::visit([&](const auto& held) { return mirroring(held, cartridge); }, board);
}

bool boardIrqAsserted(const Board& board) noexcept {
  return std::visit([](const auto& held) { return irqAsserted(held); }, board);
}

std::int16_t boardAudioLevel(const Board& board) noexcept {
  return std::visit([](const auto& held) { return audioLevel(held); }, board);
}

bool boardPullsDataLinesDown(const Board& board) noexcept {
  return std::visit([](const auto& held) { return pullsDataLinesDown(held); }, board);
}

}  // namespace neasant
