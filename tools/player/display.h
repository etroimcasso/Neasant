#pragma once

// Holding a run to the display it is shown on.
//
// The console drives a television, which takes the frames it is sent at the console's
// own rate, 60.0988 a second on NTSC. A fixed-refresh display refreshes on a schedule
// of its own, 60.000 times a second on a common panel, so a run paced to the console
// alone lands a frame on the wrong side of a refresh about once every ten seconds, for
// as long as it runs, and nothing pulls the phase back once something has shifted it.
//
// What is here decides which of the two rates a run is held to, when each of its
// frames is owed, what the choice costs the sound, how big the window is and how long
// a run of so many seconds lasts. It opens nothing, reads no clock and names no
// windowing library: a program that owns a window reports what its display runs at,
// and these functions answer with values, so every one of them is checked wherever the
// suite runs.
//
// The machine is untouched either way. A run held to a display emulates every cycle
// exactly as an unheld one does; what changes is the wall-clock rate its frames are
// asked for, and the sound rate that follows from it.

#include "neasant/nes/clock.h"

#include <cstdint>
#include <cstdio>
#include <numeric>
#include <string>

namespace neasant::player {

inline constexpr std::uint64_t kNanosPerSecond = 1000000000ull;

// A rate as the exact ratio it is: `numerator / denominator` frames a second. Neither
// the console's rate nor a display's is a whole number of frames a second, and a run is
// held to a fraction of a nanosecond over hours, so the ratio is carried rather than a
// figure divided out of it. A rate with a zero in it is no rate at all, a display nobody
// could read one from, and is never held to.
struct FrameRate {
  std::uint64_t numerator = 0;
  std::uint64_t denominator = 0;
};

[[nodiscard]] constexpr bool isRate(FrameRate rate) noexcept {
  return rate.numerator != 0u && rate.denominator != 0u;
}

// The rate a console of this region draws frames at: its master clock over the master
// cycles one frame takes (ConsoleClock, clock.h). NTSC's is 236 250 000 / 3 931 048,
// 60.0988 frames a second; a region whose frame length reads as 0 is no rate.
[[nodiscard]] constexpr FrameRate consoleFrameRate(const ConsoleClock& clock) noexcept {
  return FrameRate{.numerator = clock.hertzNumerator,
                   .denominator = clock.hertzDenominator * clock.masterCyclesPerFrame};
}

// How close a display's rate must be to the console's before a run is held to the
// display instead: one part in a hundred. A 60.000 Hz display and the 60.0988 Hz console
// are a sixth of a per cent apart, which one refresh a frame absorbs; a 50 Hz display,
// or a 144 Hz one, is a different rate entirely, and holding a run to it would change
// the speed the game is played at. 59.5 Hz is inside the band and 61 Hz outside it.
inline constexpr std::uint64_t kLockParts = 100u;

// Whether a run shown on a display of this rate is held to the display rather than to
// the console.
[[nodiscard]] constexpr bool locksTo(FrameRate console, FrameRate display) noexcept {
  if (!isRate(console) || !isRate(display)) return false;
  const std::uint64_t theirs = display.numerator * console.denominator;
  const std::uint64_t ours = console.numerator * display.denominator;
  const std::uint64_t apart = theirs > ours ? theirs - ours : ours - theirs;
  return apart * kLockParts <= ours;
}

// When each frame of a run at a given rate is owed, in nanoseconds from the run's
// start. Like FrameDeadline (clock.h) it reads no clock and does not wait: a host asks
// when the next frame is due and waits however it waits. It splits the interval into
// whole nanoseconds and the fraction left over rather than multiplying the product out,
// so a deadline stays exact past the point a single product passes 64 bits. The rate it
// is built from is a real one (isRate).
class FramePace {
 public:
  explicit constexpr FramePace(FrameRate rate) noexcept
      : divisor_(rate.numerator),
        whole_(kNanosPerSecond * rate.denominator / rate.numerator),
        remainder_(kNanosPerSecond * rate.denominator % rate.numerator) {}

  // The nanosecond the Nth frame of the run is owed at.
  [[nodiscard]] constexpr std::uint64_t owedAt(std::uint64_t frames) const noexcept {
    return frames * whole_ + frames * remainder_ / divisor_;
  }

  // One frame's interval in whole nanoseconds, the fraction left over dropped.
  [[nodiscard]] constexpr std::uint64_t wholeNanos() const noexcept { return whole_; }

 private:
  std::uint64_t divisor_;
  std::uint64_t whole_;
  std::uint64_t remainder_;
};

// A 60.000 Hz display's frame, worked out by hand; and the console's own rate through
// this, which is the machine's own deadline to the nanosecond: the two are one
// arithmetic, and a rearrangement that parted them does not compile.
static_assert(FramePace(FrameRate{.numerator = 60u, .denominator = 1u}).owedAt(1u) == 16666666ull);
static_assert(FramePace(consoleFrameRate(consoleClock(Region::Ntsc))).owedAt(1u) ==
              FrameDeadline(Region::Ntsc).owedAt(1u));
static_assert(FramePace(consoleFrameRate(consoleClock(Region::Ntsc))).owedAt(4693u) ==
              FrameDeadline(Region::Ntsc).owedAt(4693u));

// Dividing a ratio's two halves by what they share.
constexpr void reduce(std::uint64_t& top, std::uint64_t& bottom) noexcept {
  const std::uint64_t common = std::gcd(top, bottom);
  if (common == 0u) return;
  top /= common;
  bottom /= common;
}

// The rate to open a playback device's stream at, for a run held to `paced` on a
// machine that makes `made` samples a second of its own time (NesConfig::audioRate). A
// run held to a display a sixth of a per cent slower than the console makes its samples
// that fraction slower too, and a device consuming exactly `made` a second would run dry
// every few minutes; telling the device the stream arrives at this rate instead keeps
// the sound on the same clock as the picture. Rounded to the nearest whole rate, which
// is what a device is asked in. A run held to the console's own rate, or to a rate that
// is no rate, answers `made`.
[[nodiscard]] constexpr std::uint32_t pacedSampleRate(std::uint32_t made, FrameRate console,
                                                      FrameRate paced) noexcept {
  if (!isRate(console) || !isRate(paced)) return made;
  // `made` x paced / console, with the ratio divided down before any of it is
  // multiplied out. The console's rate is a nine-figure number over a seven-figure one,
  // so a run held to the console's own rate multiplies one by the other and passes 64
  // bits; reduced first, that same run is the ratio one to one.
  std::uint64_t theirs = paced.numerator;
  std::uint64_t ours = console.denominator;
  std::uint64_t perTheirs = paced.denominator;
  std::uint64_t perOurs = console.numerator;
  reduce(theirs, perOurs);
  reduce(ours, perTheirs);
  reduce(theirs, perTheirs);
  reduce(ours, perOurs);
  const std::uint64_t top = static_cast<std::uint64_t>(made) * theirs * ours;
  const std::uint64_t bottom = perTheirs * perOurs;
  return static_cast<std::uint32_t>((top + bottom / 2u) / bottom);
}

// What a run was asked for: `Auto` holds the run to the display where the two rates are
// within kLockParts; `On` and `Off` name the arrangement outright.
enum class Vsync : std::uint8_t { Auto, On, Off };

// Which rate a run takes, and whether that rate is the display's, which is also whether
// the present is asked to wait for a refresh.
struct Pacing {
  FrameRate rate;
  bool locked = false;
};

// The rate a run takes on a display of rate `display` under `choice`: `On` holds to any
// real display rate, `Off` to none, `Auto` to one locksTo accepts.
[[nodiscard]] constexpr Pacing paceRun(FrameRate console, FrameRate display,
                                       Vsync choice) noexcept {
  const bool locked = choice == Vsync::Off  ? false
                      : choice == Vsync::On ? isRate(display)
                                            : locksTo(console, display);
  return Pacing{.rate = locked ? display : console, .locked = locked};
}

// ---- the window's size ---------------------------------------------------------------

// The window a picture of `width` by `height` dots fills at an integer `scale`: the
// picture's own dots times the scale, so a present that copies the picture to the window
// with nearest-neighbour sampling makes each dot exactly `scale` pixels square and the
// picture keeps its grid.
struct WindowSize {
  unsigned width = 0;
  unsigned height = 0;
  friend constexpr bool operator==(const WindowSize&, const WindowSize&) = default;
};

[[nodiscard]] constexpr WindowSize windowSize(unsigned width, unsigned height,
                                              unsigned scale) noexcept {
  return WindowSize{.width = width * scale, .height = height * scale};
}

// ---- rates as text, and a run's length -----------------------------------------------

// A rate in thousandths of a frame a second. The ratio's, rounded to the nearest
// thousandth: 60099 for the NTSC console's 60.0988, and 0 for a rate that is no rate.
[[nodiscard]] constexpr std::uint64_t milliFps(FrameRate rate) noexcept {
  if (!isRate(rate)) return 0u;
  return (rate.numerator * 1000u + rate.denominator / 2u) / rate.denominator;
}

// A measured rate in thousandths: `frames` in `nanos`, the fraction dropped, 60098 for
// one frame in 16 639 356 ns and 0 for no time. The quotient and the remainder are taken
// apart so the count stays exact however long the run.
[[nodiscard]] constexpr std::uint64_t milliFps(std::uint64_t nanos,
                                               std::uint64_t frames) noexcept {
  if (nanos == 0u) return 0u;
  const std::uint64_t perSecond = frames * kNanosPerSecond;
  return (perSecond / nanos) * 1000u + (perSecond % nanos) * 1000u / nanos;
}

// A rate in thousandths as text: `60.098` for 60098.
[[nodiscard]] inline std::string rateText(std::uint64_t milli) {
  char text[32];
  std::snprintf(text, sizeof(text), "%llu.%03llu",
                static_cast<unsigned long long>(milli / 1000u),
                static_cast<unsigned long long>(milli % 1000u));
  return text;
}

// The master cycles a run of `seconds` lasts: the seconds times the console's clock, the
// fraction rounded up, so the run ends on or after the second asked for; 0 for 0. NTSC's
// 236 250 000 / 11 Hz makes 21 477 273 of one second and 214 772 728 of ten.
[[nodiscard]] constexpr std::uint64_t secondsToMasterCycles(std::uint64_t seconds,
                                                             const ConsoleClock& clock) noexcept {
  return (seconds * clock.hertzNumerator + clock.hertzDenominator - 1u) / clock.hertzDenominator;
}

}  // namespace neasant::player
