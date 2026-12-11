#pragma once

// The sound's figures: how many frames one run of the machine can yield, which sizes the
// buffer the run drains them into, and how far the sound may run ahead of the speakers
// before a chunk is left out. Both are values from the console's clock and the output
// rate (ConsoleClock, clock.h; NesConfig::audioRate, nes.h), so the suite checks them
// wherever it runs; the device that plays the frames is the run's.

#include "neasant/nes/clock.h"

#include <cstddef>
#include <cstdint>

namespace neasant::player {

// One machine cycle, one CPU cycle, is 12 master cycles (Nes, nes.h).
inline constexpr std::uint64_t kMasterCyclesPerMachineCycle = 12u;

// The bytes of one frame as the device takes it: one 16-bit sample of the console's one
// output (Nes::takeFrames, nes.h).
inline constexpr std::uint64_t kFrameBytes = sizeof(std::int16_t);

// How far the queued sound may run ahead of the speakers before a chunk is left out, as
// a fraction of a second: a quarter, which is latency a person notices.
inline constexpr std::uint64_t kQueueBoundParts = 4u;

// The most frames a run of `masterCycles` can yield at `rate` samples a second: the
// machine cycles the run can take, which is the budget in cycles rounded up (Nes::run,
// nes.h), each worth `rate` times the cycle's share of a second, 12 x 11 / 236 250 000
// on NTSC, rounded up again for the sample a cycle can complete (apuDecimate, apu.h). A
// quarter of an NTSC frame, 89 342 master cycles, yields at most 200 at 48 000 Hz and a
// whole frame 799; a rate of 0 yields nothing.
[[nodiscard]] constexpr std::size_t mostFramesIn(std::uint64_t masterCycles, std::uint32_t rate,
                                                 const ConsoleClock& clock) noexcept {
  const std::uint64_t cycles =
      (masterCycles + kMasterCyclesPerMachineCycle - 1u) / kMasterCyclesPerMachineCycle;
  const std::uint64_t units = cycles * kMasterCyclesPerMachineCycle * clock.hertzDenominator * rate;
  return static_cast<std::size_t>((units + clock.hertzNumerator - 1u) / clock.hertzNumerator);
}

// The bytes a quarter of a second of a mono 16-bit stream holds at `rate`: 24 000 at
// 48 000 Hz, 23 960 at the 47 921 Hz a run held to a 60.000 Hz display tells its device.
[[nodiscard]] constexpr int queueBoundBytes(std::uint32_t rate) noexcept {
  return static_cast<int>(rate * kFrameBytes / kQueueBoundParts);
}

}  // namespace neasant::player
