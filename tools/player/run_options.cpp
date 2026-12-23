#include "player/run_options.h"

#include <charconv>
#include <cstddef>
#include <optional>
#include <system_error>
#include <utility>

namespace neasant::player {
namespace {

// The whole number `text` spells in decimal digits, or nothing for any other text, a
// sign or a space included.
[[nodiscard]] std::optional<std::uint64_t> wholeNumber(std::string_view text) {
  std::uint64_t value = 0;
  const char* const end = text.data() + text.size();
  const auto [ptr, error] = std::from_chars(text.data(), end, value);
  if (error != std::errc{} || ptr != end) return std::nullopt;
  return value;
}

// The refusal for `why`: the option list, then the program's name and what was wrong,
// last, where it is read.
[[nodiscard]] Refusal refuse(std::string_view program, const std::string& why) {
  std::string text = helpText(program);
  text += '\n';
  text += program;
  text += ": ";
  text += why;
  text += '\n';
  return Refusal{.text = std::move(text), .code = 2};
}

}  // namespace

std::string usageText(std::string_view program) {
  std::string text = "usage: ";
  text += program;
  text += " <image> [options]\n";
  return text;
}

std::string helpText(std::string_view program) {
  std::string text = usageText(program);
  text +=
      "\n"
      "  --scale N            how big the window is, in multiples of the picture\n"
      "                       (default 3)\n"
      "  --palette <file>     decode the picture through your own .pal file, 64 or\n"
      "                       512 entries (default: the built-in NTSC table)\n"
      "  --config <file>      use your own controller mapping (--default-config shows\n"
      "                       the format)\n"
      "  --vsync on|off|auto  sync to the display, run at the console's own rate, or\n"
      "                       let the player choose based on your display\n"
      "                       (default auto)\n"
      "  --seconds N          quit after N seconds of game time\n"
      "  --mute               don't play the sound\n"
      "  --quiet              don't print the run's status lines\n"
      "  --mapper N           build the cartridge as mapper N, whatever the header\n"
      "                       says (0 to 4095)\n"
      "  --submapper N        build it under submapper N, the board's wiring or\n"
      "                       revision (0 to 15)\n"
      "  --prg-ram BYTES      give it BYTES of PRG RAM in place of the header's\n"
      "                       (0 for none)\n"
      "  --chr-ram BYTES      give it BYTES of CHR RAM in place of the header's\n"
      "                       (0 for none)\n"
      "  --mirroring h|v|a|b|4\n"
      "                       wire its nametables horizontal, vertical, single-screen\n"
      "                       on screen A or on screen B, or four-screen\n"
      "  --battery on|off     keep a save for it, or none, whatever the header says\n"
      "  --console nes|famicom\n"
      "                       which console the machine is: an NES, or a Famicom, whose\n"
      "                       cartridges can add their own sound (default nes)\n"
      "  --default-config     print the built-in controller mapping and exit\n"
      "  --user-files         print where the player keeps its files and exit\n"
      "  -h, --help           print this list and exit\n"
      "  --                   everything after it is the image, whatever it starts\n"
      "                       with\n";
  return text;
}

std::variant<RunOptions, Request, Refusal> parseCommandLine(std::span<const std::string> arguments,
                                                            std::string_view program) {
  RunOptions options;
  bool scaleGiven = false;
  bool paletteGiven = false;
  bool configGiven = false;
  bool vsyncGiven = false;
  bool secondsGiven = false;
  bool quietGiven = false;
  bool muteGiven = false;
  bool mapperGiven = false;
  bool submapperGiven = false;
  bool prgRamGiven = false;
  bool chrRamGiven = false;
  bool mirroringGiven = false;
  bool batteryGiven = false;
  bool consoleGiven = false;
  bool operandsOnly = false;

  for (std::size_t at = 0; at < arguments.size(); ++at) {
    const std::string& arg = arguments[at];
    // The image is the first operand; a second is refused.
    const auto image = [&]() -> std::optional<Refusal> {
      if (!options.image.empty()) {
        return refuse(program, "`" + arg + "` is a second image after `" + options.image +
                                   "`; give one, and put a path with spaces in quotes");
      }
      options.image = arg;
      return std::nullopt;
    };
    // The value after `arg`, or the refusal where the command line ends first.
    const auto next = [&]() -> std::variant<std::string, Refusal> {
      if (at + 1u >= arguments.size()) return refuse(program, arg + " needs a value");
      return arguments[++at];
    };
    // An option read once already is refused.
    const auto once = [&](bool& given) -> std::optional<Refusal> {
      if (given) return refuse(program, arg + " is given twice");
      given = true;
      return std::nullopt;
    };

    if (operandsOnly) {
      if (const auto refused = image()) return *refused;
    } else if (arg == "-h" || arg == "--help") {
      return Request::PrintHelp;
    } else if (arg == "--default-config") {
      return Request::PrintDefaultConfig;
    } else if (arg == "--user-files") {
      return Request::PrintUserFiles;
    } else if (arg == "--") {
      operandsOnly = true;
    } else if (arg == "--scale") {
      if (const auto refused = once(scaleGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::optional<std::uint64_t> scale = wholeNumber(std::get<std::string>(value));
      if (!scale || *scale > kMaxScale) {
        return refuse(program, "--scale needs a whole number from 0 to 8388607");
      }
      options.scale = *scale == 0u ? 1u : static_cast<unsigned>(*scale);
    } else if (arg == "--palette") {
      if (const auto refused = once(paletteGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      options.palettePath = std::get<std::string>(value);
    } else if (arg == "--config") {
      if (const auto refused = once(configGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      options.configPath = std::get<std::string>(value);
    } else if (arg == "--vsync") {
      if (const auto refused = once(vsyncGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::string& choice = std::get<std::string>(value);
      if (choice == "on") {
        options.vsync = Vsync::On;
      } else if (choice == "off") {
        options.vsync = Vsync::Off;
      } else if (choice == "auto") {
        options.vsync = Vsync::Auto;
      } else {
        return refuse(program, "--vsync is on, off or auto, not `" + choice + "`");
      }
    } else if (arg == "--seconds") {
      if (const auto refused = once(secondsGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::optional<std::uint64_t> seconds = wholeNumber(std::get<std::string>(value));
      if (!seconds || *seconds > kMaxSeconds) {
        return refuse(program, "--seconds needs a whole number up to 78081456396");
      }
      options.seconds = *seconds;
    } else if (arg == "--quiet") {
      if (const auto refused = once(quietGiven)) return *refused;
      options.quiet = true;
    } else if (arg == "--mute") {
      if (const auto refused = once(muteGiven)) return *refused;
      options.mute = true;
    } else if (arg == "--mapper") {
      if (const auto refused = once(mapperGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::optional<std::uint64_t> mapper = wholeNumber(std::get<std::string>(value));
      if (!mapper || *mapper > kMaxMapper) {
        return refuse(program, "--mapper needs a whole number from 0 to 4095");
      }
      options.mapper = static_cast<std::uint16_t>(*mapper);
    } else if (arg == "--submapper") {
      if (const auto refused = once(submapperGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::optional<std::uint64_t> submapper = wholeNumber(std::get<std::string>(value));
      if (!submapper || *submapper > 15u) {
        return refuse(program, "--submapper needs a whole number from 0 to 15");
      }
      options.submapper = static_cast<std::uint8_t>(*submapper);
    } else if (arg == "--prg-ram" || arg == "--chr-ram") {
      const bool prg = arg == "--prg-ram";
      if (const auto refused = once(prg ? prgRamGiven : chrRamGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::optional<std::uint64_t> bytes = wholeNumber(std::get<std::string>(value));
      if (!bytes || *bytes > kMaxRamBytes) {
        return refuse(program, arg + " needs a whole number of bytes up to 4194304");
      }
      (prg ? options.prgRamBytes : options.chrRamBytes) = static_cast<std::size_t>(*bytes);
    } else if (arg == "--mirroring") {
      if (const auto refused = once(mirroringGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::string& choice = std::get<std::string>(value);
      if (choice == "h") {
        options.mirroring = Mirroring::Horizontal;
      } else if (choice == "v") {
        options.mirroring = Mirroring::Vertical;
      } else if (choice == "a") {
        options.mirroring = Mirroring::SingleScreenLower;
      } else if (choice == "b") {
        options.mirroring = Mirroring::SingleScreenUpper;
      } else if (choice == "4") {
        options.mirroring = Mirroring::FourScreen;
      } else {
        return refuse(program, "--mirroring is h, v, a, b or 4, not `" + choice + "`");
      }
    } else if (arg == "--battery") {
      if (const auto refused = once(batteryGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::string& choice = std::get<std::string>(value);
      if (choice == "on") {
        options.battery = true;
      } else if (choice == "off") {
        options.battery = false;
      } else {
        return refuse(program, "--battery is on or off, not `" + choice + "`");
      }
    } else if (arg == "--console") {
      if (const auto refused = once(consoleGiven)) return *refused;
      const auto value = next();
      if (const auto* refused = std::get_if<Refusal>(&value)) return *refused;
      const std::string& choice = std::get<std::string>(value);
      if (choice == "nes") {
        options.console = Console::Nes;
      } else if (choice == "famicom") {
        options.console = Console::Famicom;
      } else {
        return refuse(program, "--console is nes or famicom, not `" + choice + "`");
      }
    } else if (!arg.empty() && arg.front() == '-') {
      return refuse(program, "`" + arg + "` is not an option");
    } else {
      if (const auto refused = image()) return *refused;
    }
  }
  if (options.image.empty()) return refuse(program, "no image: give the cartridge to play");
  return options;
}

}  // namespace neasant::player
