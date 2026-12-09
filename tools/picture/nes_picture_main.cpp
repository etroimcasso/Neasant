// nes_picture: boots a cartridge image on the NES machine, runs it from power-on until the
// PPU has finished a requested number of pictures and writes the last one, decoded
// through a palette, as a 24-bit BMP file.
//
//   nes_picture <in.nes> --frames N [--palette <file>] -o <out.bmp>
//   nes_picture --default-palette -o <out.pal>
//   nes_picture --help
//
// The cartridge's own code draws the picture, so a run shows what the program shows with
// both controller ports empty: its title screen, its attract mode, a test pattern. The
// run starts at power-on and ends on the machine cycle in which the Nth picture is handed
// over, each frame's budget the console's own (clock.h), so picture N is the one the
// chip's Nth vertical blank reports. Each dot, a palette entry and the emphasis bits, is
// decoded through the built-in table (palette.h), or through the 64- or 512-entry `.pal`
// file --palette names, into red, green and blue. --default-palette writes the built-in
// table out as a 1536-byte `.pal` file instead of running a cartridge.
//
// The command exits 0 with the file written; 1 when the image or the palette file cannot
// be opened, the machine or the decoder refuses it or the output cannot be written,
// saying which on stderr; and 2, with the usage, on arguments it cannot read. --help
// prints every argument with what it means and exits 0.

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/palette/palette.h"
#include "bmp_writer.h"

namespace {

// The command line in two lines, as the usage and the help both open.
void usageLines(std::ostream& out, const char* prog) {
  out << "usage: " << prog << " <in.nes> --frames N [--palette <file>] -o <out.bmp>\n"
      << "       " << prog << " --default-palette -o <out.pal>\n";
}

[[noreturn]] void usage(const char* prog) {
  usageLines(std::cerr, prog);
  std::cerr << "try '" << prog << " --help' for the arguments\n";
  std::exit(2);
}

// Every argument with what it means, the run it makes and the exit statuses.
void help(const char* prog) {
  usageLines(std::cout, prog);
  std::cout
      << "\n"
         "Runs a cartridge image on the NES machine from power-on until its PPU has\n"
         "finished N pictures and writes the Nth, decoded through a palette, as a\n"
         "24-bit BMP file.\n"
         "\n"
         "  <in.nes>           the cartridge image, header included\n"
         "  --frames N         the picture to write: the Nth the PPU finishes, N from 1\n"
         "  --palette <file>   a .pal file to decode with, 192 bytes (64 entries) or\n"
         "                     1536 (512); the built-in NTSC table without it\n"
         "  --default-palette  write the built-in table as a 1536-byte .pal file and\n"
         "                     run nothing\n"
         "  -o <out>           the file to write\n"
         "  -h, --help         print this help and exit\n"
         "  --                 every argument after it is the image, whatever it\n"
         "                     begins with\n"
         "\n"
         "The run starts at power-on with both controller ports empty and no button\n"
         "pressed, and ends when the Nth picture is handed over. The file is 256 by\n"
         "240 dots, rows from the bottom up as a BMP holds them.\n"
         "\n"
         "Exit status: 0 with the file written; 1 when the image or the palette file\n"
         "cannot be opened, the machine or the decoder refuses it or the output cannot\n"
         "be written; 2 on arguments it cannot read.\n"
         "\n"
         "Examples:\n"
         "  "
      << prog << " game.nes --frames 300 -o game.bmp\n"
      << "  " << prog << " game.nes --frames 300 --palette own.pal -o game.bmp\n"
      << "  " << prog << " --default-palette -o ntsc.pal\n";
}

// The whole number `text` spells in decimal digits, or nothing for any other text.
std::optional<std::uint64_t> wholeNumber(std::string_view text) {
  std::uint64_t value = 0;
  const char* const end = text.data() + text.size();
  const auto [ptr, error] = std::from_chars(text.data(), end, value);
  if (error != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return value;
}

// The bytes of a file, or nothing for one that cannot be opened.
std::optional<std::vector<std::uint8_t>> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>()};
}

// Writes `bytes` to `path` whole; false when the file cannot be opened or written.
bool writeFile(const std::string& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  if (out) {
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.flush();
  }
  return out.good();
}

// The last picture the machine handed over, copied, and how many it has handed over.
struct LastPicture final : neasant::FrameObserver {
  std::vector<std::uint16_t> dots;
  unsigned width = 0;
  unsigned height = 0;
  std::uint64_t pictures = 0;

  void frame(const neasant::VideoFrame& frame) override {
    dots.assign(frame.dots.begin(), frame.dots.end());
    width = frame.width;
    height = frame.height;
    ++pictures;
  }
};

}  // namespace

int main(int argc, char** argv) {
  std::string inPath;
  std::string outPath;
  std::string palettePath;
  std::optional<std::uint64_t> frames;
  bool defaultPalette = false;
  bool operandsOnly = false;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    // The argument after the option, or the usage when there is none.
    auto next = [&]() -> std::string_view {
      if (i + 1 >= argc) {
        std::cerr << arg << " needs a value\n";
        usage(argv[0]);
      }
      return argv[++i];
    };
    // The option's path taken once into `into`.
    auto path = [&](std::string& into) {
      if (!into.empty()) {
        std::cerr << arg << " is given twice\n";
        usage(argv[0]);
      }
      into = next();
    };

    if (operandsOnly) {
      if (!inPath.empty()) {
        usage(argv[0]);
      }
      inPath = arg;
    } else if (arg == "-h" || arg == "--help") {
      help(argv[0]);
      return 0;
    } else if (arg == "--") {
      operandsOnly = true;
    } else if (arg == "--frames") {
      if (frames) {
        std::cerr << "--frames is given twice\n";
        usage(argv[0]);
      }
      frames = wholeNumber(next());
      if (!frames || *frames == 0) {
        std::cerr << "--frames needs a count from 1\n";
        usage(argv[0]);
      }
    } else if (arg == "--palette") {
      path(palettePath);
    } else if (arg == "--default-palette") {
      defaultPalette = true;
    } else if (arg == "-o") {
      path(outPath);
    } else if (arg.starts_with('-')) {
      std::cerr << "unknown option " << arg << "\n";
      usage(argv[0]);
    } else if (inPath.empty()) {
      inPath = arg;
    } else {
      usage(argv[0]);
    }
  }

  if (outPath.empty()) {
    usage(argv[0]);
  }
  if (defaultPalette) {
    if (!inPath.empty() || frames || !palettePath.empty()) {
      usage(argv[0]);
    }
    const neasant::Palette built{};
    if (!writeFile(outPath, {built.table().begin(), built.table().end()})) {
      std::cerr << "cannot write " << outPath << "\n";
      return 1;
    }
    return 0;
  }
  if (inPath.empty() || !frames) {
    usage(argv[0]);
  }

  const std::optional<std::vector<std::uint8_t>> image = readFile(inPath);
  if (!image) {
    std::cerr << "cannot open " << inPath << "\n";
    return 1;
  }

  neasant::Palette palette{};
  if (!palettePath.empty()) {
    const std::optional<std::vector<std::uint8_t>> table = readFile(palettePath);
    if (!table) {
      std::cerr << "cannot open " << palettePath << "\n";
      return 1;
    }
    try {
      palette = neasant::Palette{*table};
    } catch (const std::invalid_argument& refusal) {
      std::cerr << "cannot use " << palettePath << ": " << refusal.what() << "\n";
      return 1;
    }
  }

  LastPicture last;
  try {
    neasant::Nes machine{neasant::NesConfig{.rom = *image}};
    machine.setFrameObserver(&last);
    // One frame's master cycles at a time, until the Nth picture has been handed over.
    const neasant::ConsoleClock clock = neasant::consoleClock(machine.region());
    while (last.pictures < *frames) machine.run(clock.masterCyclesPerFrame);
  } catch (const std::invalid_argument& refusal) {
    std::cerr << "cannot run " << inPath << ": " << refusal.what() << "\n";
    return 1;
  }

  std::vector<std::uint8_t> pixels(last.dots.size() * neasant::kPixelBytes);
  palette.decode(last.dots, pixels);
  if (!writeFile(outPath, neasant::picture::writeBmp(pixels, last.width, last.height))) {
    std::cerr << "cannot write " << outPath << "\n";
    return 1;
  }
  return 0;
}
