#pragma once

// The command line a cartridge is run from, read into the values a run takes. Every
// option nes_player takes is read here, with nothing opened and no window made: the
// parse answers the run's options, a request to print and exit, or a refusal with the
// text to print and the code to exit with.
//
//   const std::vector<std::string> arguments(argv + 1, argv + argc);
//   const auto parsed = player::parseCommandLine(arguments, argv[0]);
//   if (const auto* refusal = std::get_if<player::Refusal>(&parsed)) {
//     std::cerr << refusal->text;
//     return refusal->code;
//   }
//
// The arguments are read in order and the first that settles the parse wins: `--help`,
// `-h`, `--default-config` or `--user-files` answers the request as soon as it is read,
// and an argument that does not read answers the refusal as soon as it is reached,
// whatever follows either. After the last argument a command line without an image is
// refused. A refusal's text is the whole of what the tool prints for it, ending in a
// newline: the option list, then the program's name and what was wrong, last; its code
// is 2.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "player/display.h"

namespace neasant::player {

// Everything a run is started with.
struct RunOptions {
  std::string image;          // the cartridge image, header included; never empty once parsed
  std::string palettePath;    // --palette: a .pal file for the decoder; empty takes the built-in table
  std::string configPath;     // --config: the pad configuration; empty takes the built-in one
  Vsync vsync = Vsync::Auto;  // --vsync: held to the display, the console's own, or decided by the display
  std::uint64_t seconds = 0;  // --seconds of the console's clock; 0 runs until the window closes
  unsigned scale = 3u;        // --scale: the window, in multiples of the picture; never 0
  bool quiet = false;         // --quiet: the status lines held back
  bool mute = false;          // --mute: no playback device is opened; the frames are drained and dropped
  // The header's overrides, each taken into the machine's config when given and into
  // nothing else (CartridgeOverrides in cartridge.h).
  std::optional<std::uint16_t> mapper{};      // --mapper N: the board, whatever the header names
  std::optional<std::uint8_t> submapper{};    // --submapper N: the board's wiring or revision
  std::optional<Mirroring> mirroring{};       // --mirroring h|v|a|b|4
  std::optional<std::size_t> prgRamBytes{};   // --prg-ram BYTES; 0 for none
  std::optional<std::size_t> chrRamBytes{};   // --chr-ram BYTES; 0 for none
  std::optional<bool> battery{};              // --battery on|off: whether a save is kept
  // Which console the machine is: the NES by default, or a Famicom, whose cartridges can
  // add their own sound (Console in clock.h); read into the machine's config and nothing
  // else.
  Console console = Console::Nes;  // --console nes|famicom
};

// The largest scale the parser accepts: the window at it is 2 147 483 392 pixels across,
// the widest an `int`, which a window's size is asked in, holds.
inline constexpr unsigned kMaxScale = 8388607u;

// The most seconds the parser accepts: the run's length in master cycles
// (secondsToMasterCycles, display.h) at the NTSC clock is then the largest a 64-bit count
// holds.
inline constexpr std::uint64_t kMaxSeconds = 78081456396ull;

// The largest mapper number a NES 2.0 header names: twelve bits (NESdev wiki, "NES 2.0",
// byte 8).
inline constexpr std::uint16_t kMaxMapper = 4095;

// The most RAM a NES 2.0 header can declare for one memory: two fields of 64 << 15 bytes
// (NESdev wiki, "NES 2.0", bytes 10 and 11).
inline constexpr std::size_t kMaxRamBytes = 4194304;

// What the tool prints for a command line it refuses, and the code it exits with.
struct Refusal {
  std::string text;
  int code = 2;
};

// The requests that print and exit: the help, the built-in pad configuration, and where the
// player keeps its files.
enum class Request : std::uint8_t { PrintHelp, PrintDefaultConfig, PrintUserFiles };

// Reads `arguments`, the command line after the program's name; `program` is the name
// the usage, the help and the refusals print.
[[nodiscard]] std::variant<RunOptions, Request, Refusal> parseCommandLine(
    std::span<const std::string> arguments, std::string_view program);

// The usage line, `usage: <program> <image> [options]`, with its newline.
[[nodiscard]] std::string usageText(std::string_view program);

// What `--help` prints, and what a refusal opens with: the usage line and every option
// with what it means.
[[nodiscard]] std::string helpText(std::string_view program);

}  // namespace neasant::player
