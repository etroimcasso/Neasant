#include "player/run.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "SDL3/SDL_error.h"
#include "SDL3/SDL_events.h"
#include "SDL3/SDL_hints.h"
#include "SDL3/SDL_keyboard.h"
#include "SDL3/SDL_keycode.h"
#include "SDL3/SDL_pixels.h"
#include "SDL3/SDL_scancode.h"
#include "SDL3/SDL_surface.h"
#include "SDL3/SDL_timer.h"
#include "player/default_nespad.h"

namespace neasant::player {
namespace {

// The bytes of a file, or nothing for one that cannot be opened.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::nullopt;
  return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>()};
}

// A refusal with exit code 1: the run's own, as against the command line's 2.
[[nodiscard]] Refusal refusal(std::string text) {
  return Refusal{.text = std::move(text) + "\n", .code = 1};
}

// The family SDL reports a pad as, which names the configuration's `[gamepad <family>]`
// section for it (SDL_gamepad.h, SDL_GamepadType).
[[nodiscard]] PadFamily familyOf(SDL_GamepadType type) {
  switch (type) {
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
      return PadFamily::Nintendo;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
      return PadFamily::Sony;
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE:
      return PadFamily::Xbox;
    case SDL_GAMEPAD_TYPE_GAMECUBE:
      return PadFamily::GameCube;
    case SDL_GAMEPAD_TYPE_STANDARD:
      return PadFamily::Standard;
    default:
      return PadFamily::Unknown;
  }
}

// The letters this pad prints at its four face positions (SDL_gamepad.h,
// SDL_GetGamepadButtonLabel). A pad that prints something else there, a cross or a
// circle, prints none of these, which is an ordinary answer: it is read by its
// positions instead.
[[nodiscard]] FaceLabels labelsOf(SDL_Gamepad* pad) {
  const auto letter = [pad](SDL_GamepadButton at) {
    switch (SDL_GetGamepadButtonLabel(pad, at)) {
      case SDL_GAMEPAD_BUTTON_LABEL_A: return FaceLabel::A;
      case SDL_GAMEPAD_BUTTON_LABEL_B: return FaceLabel::B;
      case SDL_GAMEPAD_BUTTON_LABEL_X: return FaceLabel::X;
      case SDL_GAMEPAD_BUTTON_LABEL_Y: return FaceLabel::Y;
      default: return FaceLabel::None;
    }
  };
  return FaceLabels{{letter(SDL_GAMEPAD_BUTTON_SOUTH), letter(SDL_GAMEPAD_BUTTON_EAST),
                     letter(SDL_GAMEPAD_BUTTON_WEST), letter(SDL_GAMEPAD_BUTTON_NORTH)}};
}

// One pad's state now, every position and axis the vocabulary names read from the
// device (SDL_gamepad.h, SDL_GetGamepadButton and SDL_GetGamepadAxis). A stick's axis
// runs -32 768 to 32 767 and a trigger's 0 to 32 767, scaled to the -1 to 1 and 0 to 1
// the mapping reads.
[[nodiscard]] PadInput readPad(SDL_Gamepad* pad) {
  constexpr std::pair<PadButton, SDL_GamepadButton> kButtons[] = {
      {PadButton::South, SDL_GAMEPAD_BUTTON_SOUTH},
      {PadButton::East, SDL_GAMEPAD_BUTTON_EAST},
      {PadButton::West, SDL_GAMEPAD_BUTTON_WEST},
      {PadButton::North, SDL_GAMEPAD_BUTTON_NORTH},
      {PadButton::DpadUp, SDL_GAMEPAD_BUTTON_DPAD_UP},
      {PadButton::DpadDown, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
      {PadButton::DpadLeft, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
      {PadButton::DpadRight, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
      {PadButton::LeftShoulder, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
      {PadButton::RightShoulder, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
      {PadButton::Start, SDL_GAMEPAD_BUTTON_START},
      {PadButton::Back, SDL_GAMEPAD_BUTTON_BACK},
      {PadButton::Guide, SDL_GAMEPAD_BUTTON_GUIDE},
      {PadButton::LeftStickClick, SDL_GAMEPAD_BUTTON_LEFT_STICK},
      {PadButton::RightStickClick, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
  };
  constexpr std::pair<PadAxis, SDL_GamepadAxis> kAxes[] = {
      {PadAxis::LeftX, SDL_GAMEPAD_AXIS_LEFTX},
      {PadAxis::LeftY, SDL_GAMEPAD_AXIS_LEFTY},
      {PadAxis::RightX, SDL_GAMEPAD_AXIS_RIGHTX},
      {PadAxis::RightY, SDL_GAMEPAD_AXIS_RIGHTY},
      {PadAxis::LeftTrigger, SDL_GAMEPAD_AXIS_LEFT_TRIGGER},
      {PadAxis::RightTrigger, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER},
  };

  PadInput input;
  for (const auto& [ours, theirs] : kButtons) input.press(ours, SDL_GetGamepadButton(pad, theirs));
  for (const auto& [ours, theirs] : kAxes) {
    input.move(ours, static_cast<float>(SDL_GetGamepadAxis(pad, theirs)) / 32767.0f);
  }
  return input;
}

// A key's name as the keyboard's own scancode, by SDL's names for keys (SDL_keyboard.h,
// SDL_GetScancodeFromName, read in any case); nothing for a name SDL does not know.
[[nodiscard]] std::optional<KeyId> keyIdFor(std::string_view name) {
  const SDL_Scancode code = SDL_GetScancodeFromName(std::string(name).c_str());
  if (code == SDL_SCANCODE_UNKNOWN) return std::nullopt;
  return static_cast<KeyId>(code);
}

// The modifiers held with a key, as a chord names them: the GUI key is `cmd`, Command on
// a Mac and the Windows or Super key elsewhere; left and right are one; the locks are no
// part of a chord (SDL_keycode.h, SDL_Keymod).
[[nodiscard]] std::uint8_t modifiersOf(SDL_Keymod held) {
  unsigned modifiers = 0;
  if ((held & SDL_KMOD_GUI) != 0) modifiers |= kModifierCmd;
  if ((held & SDL_KMOD_CTRL) != 0) modifiers |= kModifierCtrl;
  if ((held & SDL_KMOD_ALT) != 0) modifiers |= kModifierAlt;
  if ((held & SDL_KMOD_SHIFT) != 0) modifiers |= kModifierShift;
  return static_cast<std::uint8_t>(modifiers);
}

// The keyboard's eight modifier keys, which hold no button while one of them the
// mapping gives to no button is down (padFromKeyboard, pads.h; SDL_scancode.h).
constexpr KeyId kModifierKeys[] = {SDL_SCANCODE_LCTRL, SDL_SCANCODE_RCTRL, SDL_SCANCODE_LSHIFT,
                                   SDL_SCANCODE_RSHIFT, SDL_SCANCODE_LALT, SDL_SCANCODE_RALT,
                                   SDL_SCANCODE_LGUI, SDL_SCANCODE_RGUI};

}  // namespace

Run::Run(RunOptions options) : options_(std::move(options)) {}

// The gamepads first, then the texture before the renderer that made it, the renderer
// before the window it draws into; SDL_Quit is the host's, after this.
Run::~Run() {
  for (const Pad& pad : pads_) SDL_CloseGamepad(pad.handle);
  if (texture_ != nullptr) SDL_DestroyTexture(texture_);
  if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
  if (window_ != nullptr) SDL_DestroyWindow(window_);
}

void Run::say(const std::string& line) const {
  if (!options_.quiet) std::cerr << line;
}

std::optional<Refusal> Run::prepare() {
  if (machine_) return std::nullopt;
  // The pad configuration: the built-in one, or --config's filled from it, read before
  // anything opens so one that does not read refuses the run here. Its key names are
  // resolved against SDL's names for keys, which need no subsystem.
  std::string error;
  const std::optional<PadConfig> shipped = parsePadConfig(kDefaultPadConfig, error);
  if (!shipped) return refusal("the built-in configuration does not read: " + error);
  const std::string mapping =
      options_.configPath.empty() ? std::string("the built-in configuration") : options_.configPath;
  if (options_.configPath.empty()) {
    config_ = *shipped;
  } else {
    const std::optional<std::vector<std::uint8_t>> text = readFile(options_.configPath);
    if (!text) return refusal("cannot open " + options_.configPath);
    const std::optional<PadConfig> theirs =
        parsePadConfig(std::string(text->begin(), text->end()), error);
    if (!theirs) return refusal(options_.configPath + ": " + error);
    config_ = *theirs;
    fillFrom(config_, *shipped);
  }
  const std::optional<KeyboardMap> keys = resolveKeyboard(config_, keyIdFor, error);
  if (!keys) return refusal(mapping + ": " + error);
  const std::optional<HotkeyMap> hotkeys = resolveHotkeys(config_, *keys, thisKeyboard(), keyIdFor, error);
  if (!hotkeys) return refusal(mapping + ": " + error);
  keyboard_ = *keys;
  hotkeys_ = *hotkeys;
  keysDown_.reserve(SDL_SCANCODE_COUNT);
  say("input: " + mapping + "\n");

  const std::optional<std::vector<std::uint8_t>> image = readFile(options_.image);
  if (!image) return refusal("cannot open " + options_.image);
  rom_ = *image;
  if (!options_.palettePath.empty()) {
    const std::optional<std::vector<std::uint8_t>> table = readFile(options_.palettePath);
    if (!table) return refusal("cannot open " + options_.palettePath);
    try {
      palette_ = Palette{*table};
    } catch (const std::invalid_argument& refused) {
      return refusal("cannot use " + options_.palettePath + ": " + refused.what());
    }
  }
  try {
    machine_.emplace(NesConfig{.rom = rom_});
  } catch (const std::invalid_argument& refused) {
    return refusal("cannot run " + options_.image + ": " + refused.what());
  }
  clock_ = consoleClock(machine_->region());
  deadline_ = FrameDeadline(machine_->region());
  // One step runs a quarter of a frame, 89 342 master cycles on NTSC: short enough that a
  // request to close the window is answered within a few milliseconds.
  chunk_ = clock_.masterCyclesPerFrame / 4u;
  bound_ = secondsToMasterCycles(options_.seconds, clock_);
  pixels_.assign(static_cast<std::size_t>(kPictureDots) * kPixelBytes, 0u);
  stem_ = std::filesystem::path(options_.image).stem().string();
  return std::nullopt;
}

SDL_InitFlags Run::subsystems() const noexcept { return SDL_INIT_VIDEO | SDL_INIT_GAMEPAD; }

std::optional<Refusal> Run::open() {
  if (auto refused = prepare()) return refused;
  // The window is made hidden and shown once the renderer exists, so it does not flash
  // while the renderer settles (SDL_video.h, SDL_CreateWindowWithProperties).
  const WindowSize size = windowSize(kPictureWidth, kPictureHeight, options_.scale);
  window_ = SDL_CreateWindow(stem_.c_str(), static_cast<int>(size.width),
                             static_cast<int>(size.height), SDL_WINDOW_HIDDEN);
  if (window_ == nullptr) return refusal(std::string("cannot open a window: ") + SDL_GetError());
  renderer_ = SDL_CreateRenderer(window_, nullptr);
  if (renderer_ == nullptr) {
    return refusal(std::string("cannot draw into the window: ") + SDL_GetError());
  }
  // One texture the picture's size, uploaded every frame (SDL_render.h,
  // SDL_TEXTUREACCESS_STREAMING); its bytes are red, green, blue, alpha in memory on every
  // platform (SDL_pixels.h, SDL_PIXELFORMAT_RGBA32), which is what Palette::decode writes.
  texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                               static_cast<int>(kPictureWidth), static_cast<int>(kPictureHeight));
  if (texture_ == nullptr) return refusal(std::string("cannot make a texture: ") + SDL_GetError());
  // Each dot a block of `scale` by `scale` pixels, nothing filtered across dots
  // (SDL_surface.h, SDL_SCALEMODE_NEAREST).
  SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_NEAREST);
  SDL_ShowWindow(window_);
  // A window opened from a terminal does not take the keyboard on every platform; asking
  // costs nothing where it was already focused.
  SDL_RaiseWindow(window_);

  // What the run is held to, decided once the window is up and the display it opened on
  // can be asked what it runs at (display.h). Held to the display, the present waits for
  // the refresh (SDL_render.h, SDL_SetRenderVSync); on the console's own rate it is
  // handed straight back, set so whatever SDL_HINT_RENDER_VSYNC asked of the renderer
  // (SDL_hints.h).
  pacing_ = paceRun(consoleFrameRate(clock_), displayRate(), options_.vsync);
  display_.reset();
  if (pacing_.locked) {
    display_.emplace(pacing_.rate);
    if (!SDL_SetRenderVSync(renderer_, 1)) {
      // The rate still holds, the interval being the display's either way; only the phase
      // within a refresh is lost, so the run goes on and says what it lost.
      std::cerr << "the picture will not wait for a refresh: " << SDL_GetError() << "\n";
    }
  } else {
    SDL_SetRenderVSync(renderer_, SDL_RENDERER_VSYNC_DISABLED);
  }
  say(std::string(pacing_.locked ? "held to the display at " : "the console's own ") +
      rateText(milliFps(pacing_.rate)) + " Hz\n");

  const std::uint64_t now = SDL_GetTicksNS();
  anchor_ = now;
  lastFrame_ = now;
  firstFrameEnd_ = now;
  titleAt_ = now;
  machine_->setFrameObserver(this);
  // The pads plugged in when SDL started arrive as the events it queued then
  // (SDL_events.h, SDL_GamepadDeviceEvent), so both ports are set before the first
  // instruction runs and a program that looks for a controller at power-on finds one.
  pump();
  setPads();
  return std::nullopt;
}

bool Run::step() {
  if (closed_ || (bound_ != 0u && machine_->state().master >= bound_)) return false;
  // The reset button is pressed between two runs of the machine, where a cycle is whole
  // (Nes::reset, nes.h); the chord was seen inside the last report. The master counter
  // runs on through a reset, so --seconds counts straight across it.
  if (resetAsked_) {
    resetAsked_ = false;
    machine_->reset();
  }
  machine_->run(chunk_);
  return true;
}

int Run::close() {
  machine_->setFrameObserver(nullptr);
  // The first frame carries the window's and the machine's opening, so the mean is taken
  // from its end.
  const std::uint64_t mean = frames_ < 2u ? 0u : milliFps(lastFrame_ - firstFrameEnd_, frames_ - 1u);
  say(std::to_string(frames_) + " frames at " + rateText(mean) + " fps\n");
  return 0;
}

void Run::frame(const VideoFrame& picture) {
  palette_.decode(picture.dots, pixels_);
  if (!SDL_UpdateTexture(texture_, nullptr, pixels_.data(),
                         static_cast<int>(kPictureWidth * kPixelBytes))) {
    failedOnce("the picture could not be uploaded");
  }
  if (!SDL_RenderClear(renderer_) || !SDL_RenderTexture(renderer_, texture_, nullptr, nullptr) ||
      !SDL_RenderPresent(renderer_)) {
    failedOnce("the picture could not be shown");
  }
  ++frames_;
  // Each frame is held until its share of the run has passed, so a machine that emulates
  // faster than the console runs is watchable. The share is the display's where the run
  // is held to one and the console's where it is not, and it bounds the rate whether or
  // not the present waited (SDL_timer.h, SDL_DelayPrecise).
  const std::uint64_t due = anchor_ + owedAt(frames_ - anchorFrames_);
  const std::uint64_t before = SDL_GetTicksNS();
  if (before < due) {
    SDL_DelayPrecise(due - before);
  } else if (before - due > kForgivenDebt * interval()) {
    // The run lost real time, the window put away or the process descheduled, and does
    // not get it back: the deadlines count from here, so the frames after this one are
    // owed from now rather than run flat out against a schedule that has gone by.
    anchor_ = before;
    anchorFrames_ = frames_;
  }
  // The events are taken after the wait, so a request to close made during it ends the
  // run before another step, and the pads are read as the frame begins: what the ports
  // hold is what a person held after this frame's wait and ahead of the program's read.
  pump();
  setPads();
  const std::uint64_t now = SDL_GetTicksNS();
  lastFrame_ = now;
  if (frames_ == 1u) firstFrameEnd_ = now;
  // The rate over the frames since it was last told rather than over the whole run: a
  // mean since the run began takes half a minute to approach the truth and reads as the
  // machine speeding up.
  if (frames_ % kTitleFrames == 0u) {
    const std::string title =
        stem_ + " — " + rateText(milliFps(now - titleAt_, frames_ - titleFrames_)) + " fps";
    SDL_SetWindowTitle(window_, title.c_str());
    titleAt_ = now;
    titleFrames_ = frames_;
  }
}

void Run::failedOnce(const char* what) {
  if (failed_) return;
  failed_ = true;
  std::cerr << what << ": " << SDL_GetError() << "; the run goes on\n";
}

FrameRate Run::displayRate() const {
  const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
  if (mode == nullptr || mode->refresh_rate_numerator <= 0 || mode->refresh_rate_denominator <= 0) {
    return FrameRate{};
  }
  return FrameRate{.numerator = static_cast<std::uint64_t>(mode->refresh_rate_numerator),
                   .denominator = static_cast<std::uint64_t>(mode->refresh_rate_denominator)};
}

void Run::pump() {
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
      closed_ = true;
    } else if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
      padArrived(event.gdevice.which);
    } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
      padLeft(event.gdevice.which);
    } else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
      // A chord is pressed once, as its key goes down; holding it does not press it again
      // (SDL_events.h, SDL_KeyboardEvent).
      if (pressed(hotkeys_.reset, static_cast<KeyId>(event.key.scancode), modifiersOf(event.key.mod))) {
        resetAsked_ = true;
      }
    }
  }
}

void Run::padArrived(SDL_JoystickID id) {
  for (const Pad& pad : pads_) {
    if (pad.id == id) return;
  }
  SDL_Gamepad* handle = SDL_OpenGamepad(id);
  if (handle == nullptr) {
    std::cerr << "a pad could not be opened: " << SDL_GetError() << "\n";
    return;
  }
  const PadFamily family = familyOf(SDL_GetGamepadType(handle));
  const GamepadMap map = resolve(config_, family, labelsOf(handle));
  const std::optional<JoypadPort> port = ports_.plug(static_cast<int>(id), map.port);
  // The pad as the run names it: its family, then the system's own name for it where the
  // system has one (SDL_gamepad.h, SDL_GetGamepadName).
  const char* name = SDL_GetGamepadName(handle);
  const std::string described = std::string(padFamilyName(family)) + " pad" +
                                (name != nullptr ? std::string(" (") + name + ")" : std::string());
  if (!port) {
    say("no free port: " + described + "; it is left idle\n");
    SDL_CloseGamepad(handle);
    return;
  }
  say(std::string(*port == JoypadPort::One ? "port 1: " : "port 2: ") + described + "\n");
  if (map.unprintedLabel) {
    say("  its configuration names a letter this pad does not print; nothing is held by it\n");
  }
  pads_.push_back(Pad{.id = id, .handle = handle, .map = map, .port = *port, .described = described});
}

void Run::padLeft(SDL_JoystickID id) {
  for (std::size_t i = 0; i < pads_.size(); ++i) {
    if (pads_[i].id != id) continue;
    say(std::string(pads_[i].port == JoypadPort::One ? "port 1: " : "port 2: ") + pads_[i].described +
        " pulled out\n");
    SDL_CloseGamepad(pads_[i].handle);
    pads_.erase(pads_.begin() + static_cast<std::ptrdiff_t>(i));
    break;
  }
  ports_.unplug(static_cast<int>(id));
}

std::optional<Joypad> Run::portHeld(JoypadPort which) {
  std::optional<Joypad> held;
  if (keyboard_.port == which) held = keysDown();
  for (const Pad& pad : pads_) {
    if (pad.port != which) continue;
    const Joypad from = padFromGamepad(readPad(pad.handle), pad.map);
    held = held ? either(*held, from) : from;
  }
  return held;
}

Joypad Run::keysDown() {
  // The keys down as SDL last heard them (SDL_keyboard.h, SDL_GetKeyboardState), by
  // scancode, which is how the mapping's keys were resolved.
  int count = 0;
  const bool* state = SDL_GetKeyboardState(&count);
  keysDown_.clear();
  for (int code = 0; code < count; ++code) {
    if (state[code]) keysDown_.push_back(code);
  }
  return padFromKeyboard(keysDown_, keyboard_, kModifierKeys);
}

// A port with neither the keyboard nor a pad is left empty, which a program reads as an
// empty socket rather than as a controller holding nothing (Nes::setJoypad, nes.h).
void Run::setPads() {
  machine_->setJoypad(JoypadPort::One, portHeld(JoypadPort::One));
  machine_->setJoypad(JoypadPort::Two, portHeld(JoypadPort::Two));
}

std::uint64_t Run::owedAt(std::uint64_t frames) const noexcept {
  return display_ ? display_->owedAt(frames) : deadline_.owedAt(frames);
}

std::uint64_t Run::interval() const noexcept {
  return display_ ? display_->wholeNanos() : deadline_.wholeNanos();
}

}  // namespace neasant::player
