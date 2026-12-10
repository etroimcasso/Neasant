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
#include "SDL3/SDL_pixels.h"
#include "SDL3/SDL_surface.h"
#include "SDL3/SDL_timer.h"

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

}  // namespace

Run::Run(RunOptions options) : options_(std::move(options)) {}

// The texture before the renderer that made it, the renderer before the window it draws
// into; SDL_Quit is the host's, after this.
Run::~Run() {
  if (texture_ != nullptr) SDL_DestroyTexture(texture_);
  if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
  if (window_ != nullptr) SDL_DestroyWindow(window_);
}

void Run::say(const std::string& line) const {
  if (!options_.quiet) std::cerr << line;
}

std::optional<Refusal> Run::prepare() {
  if (machine_) return std::nullopt;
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

SDL_InitFlags Run::subsystems() const noexcept { return SDL_INIT_VIDEO; }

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
  return std::nullopt;
}

bool Run::step() {
  if (closed_ || (bound_ != 0u && machine_->state().master >= bound_)) return false;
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
  // The events are taken after the wait: a request to close made during it ends the run
  // before another step.
  pump();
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
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) closed_ = true;
  }
}

std::uint64_t Run::owedAt(std::uint64_t frames) const noexcept {
  return display_ ? display_->owedAt(frames) : deadline_.owedAt(frames);
}

std::uint64_t Run::interval() const noexcept {
  return display_ ? display_->wholeNanos() : deadline_.wholeNanos();
}

}  // namespace neasant::player
