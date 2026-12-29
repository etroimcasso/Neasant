#pragma once

// A cartridge run in a window: the image read and the machine built from it, the palette
// the picture is decoded through, the pad configuration resolved against this keyboard,
// the window at an integer scale, the renderer and the texture the picture is uploaded
// to, the run held to the display or paced to the console, the keyboard and the gamepads
// on the two controller ports, the reset chord, the playback stream the sound goes to,
// the store the save is kept in, and the frame report, where each picture is shown, the
// next frame waited for and the pads read. nes_player is a host of one run:
//
//   player::Run run(options);
//   if (auto refused = run.prepare()) return refuse(*refused);  // no SDL needed
//   SDL_SetMainReady();
//   if (!SDL_Init(run.subsystems())) ...
//   if (auto refused = run.open()) return refuse(*refused);     // the window and the renderer
//   while (run.step()) {
//   }
//   return run.close();
//
// The object is the machine's frame observer: each picture arrives from inside `step`'s
// run of the machine, at the end of the cycle in which the picture's vertical blank
// begins (FrameObserver, video_frame.h), is decoded, uploaded and presented, the run is
// held to its rate, and the pads are read and set before the machine goes on, so the pad
// a frame's handler reads is the one held at that frame's start. The report never
// throws: an SDL call that fails inside it is said once on standard error and the run
// goes on. The save is read into the machine before its first instruction and written as
// the machine reports it changed; the frames the machine makes are drained after each
// run of it and queued on the stream.
//
// Every call is made on the thread that called SDL_Init, which owns the window. A refusal
// carries the line the run prints for it and exit code 1; a refused run is destroyed, not
// opened again. The stream, the window, the renderer, the texture and the gamepads are
// destroyed with the object, so a host destroys it before it calls SDL_Quit.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "SDL3/SDL_audio.h"
#include "SDL3/SDL_gamepad.h"
#include "SDL3/SDL_init.h"
#include "SDL3/SDL_render.h"
#include "SDL3/SDL_video.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/palette/palette.h"
#include "player/display.h"
#include "player/pad_config.h"
#include "player/pads.h"
#include "player/run_options.h"
#include "player/sound.h"
#include "player/user_files.h"

namespace neasant::player {

// Where the player keeps a person's files: NEASANT_USER_FILES where it is set and not
// empty, else the directory the platform sets aside for the application's per-user files
// (SDL_filesystem.h, SDL_GetPrefPath with "Neasant" as the application and no
// organization, which makes the directory if it is not there). Nothing, with `error`
// set, where the platform does not say. Needs no SDL subsystem.
[[nodiscard]] std::optional<std::filesystem::path> userFilesRoot(std::string& error);

class Run final : public FrameObserver {
 public:
  explicit Run(RunOptions options);
  ~Run() override;
  Run(const Run&) = delete;
  Run& operator=(const Run&) = delete;

  // The store found where the platform says, or said once where it does not; the pad
  // configuration, --config's, the store's own or the built-in one, read and resolved
  // against this keyboard's key names and said; the image read, the palette built, the
  // machine built at power-on; a kept save read into the machine when the cartridge
  // keeps one, and the save said. Needs no SDL subsystem. The refusals: the
  // configuration, the image or the palette file cannot be opened; the configuration
  // does not read (the line named) or names a key this keyboard does not have; the
  // machine refuses the image (the std::invalid_argument Nes's construction throws, its
  // text printed); the decoder refuses the palette file's length.
  [[nodiscard]] std::optional<Refusal> prepare();
  // The SDL subsystems the run uses: video, gamepads, and audio unless --mute.
  [[nodiscard]] SDL_InitFlags subsystems() const noexcept;
  // The window at the picture's size times the scale, hidden until the renderer and the
  // texture are made, then shown and raised; the pacing decided from the display the
  // window is on and said; the playback stream opened at the rate the pacing gives
  // unless --mute, a device that will not open said once; the frame observer set; the
  // pads already plugged in taken and both ports set before the first instruction runs.
  // Runs `prepare` first where it has not run. The refusals: a window, a renderer or a
  // texture cannot be made.
  [[nodiscard]] std::optional<Refusal> open();
  // One run of the machine, a quarter of a frame, after the console's reset where the
  // chord was pressed since the last; the frames it made drained, and queued on the
  // stream unless --mute or the queue stands past a quarter of a second. False, with
  // nothing run, once the window was closed or --seconds of the console's clock were
  // spent.
  [[nodiscard]] bool step();
  // The save written once more from the state value with the observer cleared and said;
  // the run's closing line, the frames it showed and the mean rate past its first frame;
  // the frame observer cleared. Answers the exit code, 0.
  [[nodiscard]] int close();

  // The machine's report: the picture decoded, uploaded and presented, the wait for the
  // frame's deadline, the events taken, the pads read and both ports set, a save the
  // disk refused said once, the title every thirtieth frame.
  void frame(const VideoFrame& picture) override;

 private:
  // One gamepad on a port: SDL's id and handle for it, the mapping resolved for its
  // family and the letters it prints, the port it took, and how the run names it.
  struct Pad {
    SDL_JoystickID id;
    SDL_Gamepad* handle;
    GamepadMap map;
    JoypadPort port;
    std::string described;
  };

  static constexpr std::uint64_t kTitleFrames = 30u;
  // How far behind the run may fall before its lateness is written off rather than
  // chased, in frame intervals. Under this a single short frame settles it; over it, the
  // time is gone, and chasing it would play seconds of the game at the wrong speed.
  static constexpr std::uint64_t kForgivenDebt = 2u;

  // A status line to standard error, held back by --quiet.
  void say(const std::string& line) const;
  // A failure inside the report, said once with SDL's reason; the run goes on.
  void failedOnce(const char* what);
  // The rate the display the window is on reports, as the exact ratio; no rate where the
  // display reports none.
  [[nodiscard]] FrameRate displayRate() const;
  // Every event waiting taken: a request to close the window ends the run, a gamepad
  // arrives or leaves, the reset chord is noted for the next step.
  void pump();
  // A gamepad SDL announced: opened, its mapping resolved, its port taken and said; a
  // third pad is said and left idle. One SDL announced pulled out: closed, its port
  // freed and said.
  void padArrived(SDL_JoystickID id);
  void padLeft(SDL_JoystickID id);
  // What a port holds now: the keyboard on its own port, every pad on the port it took,
  // added together; nothing where neither is there.
  [[nodiscard]] std::optional<Joypad> portHeld(JoypadPort which);
  // The buttons the keyboard holds now, under the mapping's modifier rule.
  [[nodiscard]] Joypad keysDown();
  // Both ports set from what is held.
  void setPads();
  // The playback stream on the default device, one 16-bit channel at the rate the run
  // delivers frames at: the machine's own where the run is on the console's rate, a shade
  // under it where the run is held to a slower display (pacedSampleRate, display.h); the
  // device resumed. A device that will not open is said and the run goes on silent.
  void openSound();
  // The frames the machine has made since the last drain, into the buffer and on to the
  // stream, unless the sound queued stands past the bound, in which case they are left
  // out. Under --mute the frames are drained and dropped.
  void drainSound();
  // When the Nth frame is owed, and one frame's interval: the display's where the run is
  // held to it, the console's otherwise.
  [[nodiscard]] std::uint64_t owedAt(std::uint64_t frames) const noexcept;
  [[nodiscard]] std::uint64_t interval() const noexcept;

  RunOptions options_;
  std::vector<std::uint8_t> rom_;
  Palette palette_{};
  std::optional<Nes> machine_;
  ConsoleClock clock_{};
  FrameDeadline deadline_{Region::Ntsc};
  std::string stem_;  // the image's file name without its extension: the window's title

  PadConfig config_;              // the configuration the run took, filled from the built-in one
  KeyboardMap keyboard_;          // its keyboard section, as this keyboard's scancodes
  HotkeyMap hotkeys_;             // its reset chords, as this keyboard's
  PortAssignment ports_;          // which pad is on which port
  std::vector<Pad> pads_;         // the gamepads open, each on a port
  std::vector<KeyId> keysDown_;   // the keys down at the last reading, allocated once
  bool resetAsked_ = false;       // the reset chord was pressed since the last step

  std::optional<std::filesystem::path> filesRoot_;  // where the person's files go; nothing where the platform did not say
  std::optional<CartridgeSave> save_;               // the cartridge's save in the store; nothing without a battery or a store
  bool saveSaid_ = false;                           // the disk's refusal of the save has been said
  std::uint64_t flushedAt_ = 0;                     // when the save was last flushed

  SDL_AudioStream* stream_ = nullptr;   // the playback stream; null under --mute or where no device opened
  std::vector<std::int16_t> samples_;   // the frames one step yields at most, plus one, allocated once
  int queueBound_ = 0;                  // the bytes queued past which a chunk is left out

  SDL_Window* window_ = nullptr;
  SDL_Renderer* renderer_ = nullptr;
  SDL_Texture* texture_ = nullptr;
  std::vector<std::uint8_t> pixels_;  // the picture decoded, kPictureDots x kPixelBytes, allocated once

  Pacing pacing_;                     // the rate the run is held to
  std::optional<FramePace> display_;  // and its deadlines, where that is the display's
  std::uint64_t chunk_ = 0;           // the master cycles one step runs
  std::uint64_t bound_ = 0;           // the master cycles --seconds allows; 0 is no bound
  bool closed_ = false;               // the window was closed
  bool failed_ = false;               // a report has said its failure

  std::uint64_t frames_ = 0;         // pictures shown
  std::uint64_t anchor_ = 0;         // the moment the deadlines count from
  std::uint64_t anchorFrames_ = 0;   // and the frames shown by then
  std::uint64_t lastFrame_ = 0;      // when the last report ended
  std::uint64_t firstFrameEnd_ = 0;  // where the run proper begins, past the first frame
  std::uint64_t titleAt_ = 0;        // when the rate was last told
  std::uint64_t titleFrames_ = 0;    // and the frames shown by then
};

}  // namespace neasant::player
