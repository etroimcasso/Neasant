// nes_player: runs a cartridge image on the NES machine in a window, from power-on, the
// picture decoded through a palette and shown at an integer scale, the run held to the
// display it is shown on or paced to the console's own rate, the keyboard and the
// gamepads on the two controller ports.
//
//   nes_player <image> [--scale N] [--palette <file>] [--config <file>] [--vsync on|off|auto]
//              [--seconds N] [--quiet]
//   nes_player --default-config
//   nes_player --help
//
// The window shows each picture the PPU finishes, 256 by 240 dots times the scale, every
// dot square, and every thirtieth frame its title shows the rate the run holds. Where the
// display refreshes within one part in a hundred of the console's 60.0988 Hz the run is
// held to the display: the present waits for the refresh and each refresh carries one
// new frame, so no frame is shown twice and none is torn, and on a 60.000 Hz display the
// run is a sixth of a per cent slow by the wall clock with every cycle still emulated
// exactly. A display at another rate leaves the run on the console's own, each frame
// waited for against the console's clock; --vsync names either arrangement outright.
// Which one the run took is the first thing it says after the mapping (display.h).
//
// The keyboard and every gamepad plugged in drive the controller ports through a pad
// configuration, the built-in one, which --default-config prints with its comments, or
// the file --config names. A pad is read by where its buttons sit, so one configuration
// plays the same way round on every pad; the keyboard and a pad on one port add
// together; the configuration's one chord presses the console's reset button. The run
// ends when the window is closed or when --seconds of the console's clock have been
// spent.
//
// The command exits 0 when the run ends; 1 when the image, the palette file or the
// configuration cannot be opened or read, the machine or the decoder refuses it, or SDL
// cannot start or open the window, saying which on stderr; and 2, with the usage, on
// arguments it cannot read. --help prints every argument with what it means and exits 0.

#include <iostream>
#include <string>
#include <variant>
#include <vector>

#include "SDL3/SDL_error.h"
#include "SDL3/SDL_init.h"
#include "SDL3/SDL_main.h"  // SDL_SetMainReady: the tool keeps a main() of its own under SDL_MAIN_HANDLED
#include "player/default_nespad.h"
#include "player/run.h"
#include "player/run_options.h"

namespace {

namespace player = neasant::player;

// Whether this player was compiled without optimization. Every optimized build type
// defines NDEBUG and Debug does not. A Debug build runs the machine several times slower,
// and its frame rates say nothing about the emulator's own speed.
#ifdef NDEBUG
constexpr bool kDebugBuild = false;
#else
constexpr bool kDebugBuild = true;
#endif

}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::string> arguments(argv + 1, argv + argc);
  const auto parsed = player::parseCommandLine(arguments, argv[0]);
  if (const auto* refusal = std::get_if<player::Refusal>(&parsed)) {
    std::cerr << refusal->text;
    return refusal->code;
  }
  if (const auto* request = std::get_if<player::Request>(&parsed)) {
    // The built-in configuration is printed as the file the tool was built from, so
    // what is copied is what runs.
    if (*request == player::Request::PrintDefaultConfig) {
      std::cout << player::kDefaultPadConfig;
    } else {
      std::cout << player::helpText(argv[0]);
    }
    return 0;
  }
  const player::RunOptions& options = std::get<player::RunOptions>(parsed);

  // Said first, under --quiet too: every rate the run reports after it is the build's,
  // not the emulator's.
  if constexpr (kDebugBuild) {
    std::cerr << "this player is a Debug build: the machine runs several times slower than a "
                 "Release build, so expect frame rates below the console's. Build with "
                 "-DCMAKE_BUILD_TYPE=Release, or --config Release on Windows.\n";
  }

  // SDL is shut down by this once it has started. It is declared before the run, which
  // holds the window, the renderer, the texture and the gamepads SDL gave out, so the
  // run is destroyed first on every path out of main.
  struct Shutdown {
    bool started = false;
    ~Shutdown() {
      if (started) SDL_Quit();
    }
  } shutdown;
  player::Run run(options);
  const auto refuse = [](const player::Refusal& refusal) {
    std::cerr << refusal.text;
    return refusal.code;
  };
  if (const auto refused = run.prepare()) return refuse(*refused);

  SDL_SetMainReady();
  if (!SDL_Init(run.subsystems())) {
    std::cerr << "cannot start SDL: " << SDL_GetError() << "\n";
    return 1;
  }
  shutdown.started = true;
  if (const auto refused = run.open()) return refuse(*refused);
  while (run.step()) {
  }
  return run.close();
}
