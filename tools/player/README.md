# The player

`nes_player` runs a cartridge on the [NES machine](../../docs/nes-machine.md) in a window, from
power-on, with its sound and your controller. The picture is decoded through the
[palette decoder](../../docs/palette-decoder.md) and shown at a whole multiple of its size, and
the run is held to the display it is shown on or paced to the console's own rate.

```
nes_player <image> [--scale N] [--palette <file>] [--config <file>] [--vsync on|off|auto]
           [--seconds N] [--mute] [--quiet] [--mapper N] [--submapper N]
           [--prg-ram BYTES] [--chr-ram BYTES] [--mirroring h|v|a|b|4]
           [--battery on|off] [--console nes|famicom]
nes_player --default-config
nes_player --user-files
nes_player --help
```

The image is a `.nes` file, header included ([the cartridge](../../docs/nes-cartridge.md)). The
run ends when the window is closed, or when `--seconds` of the console's clock have been spent:
game time, counted in the machine's master cycles, whatever the wall clock says.

The six switches after `--quiet` stand in for the header where it cannot name the board.
`--mapper` and `--submapper` name the board and its wiring or revision: StarTropics is an MMC6,
`--submapper 1`, Major League a G-101 wired with one screen and no mode register,
`--submapper 1`, and a cartridge with the older MMC3 counter is `--submapper 4`. `--prg-ram`
and `--chr-ram` give the RAM in bytes, 0 for none. `--mirroring` wires the nametables: `h`
horizontal, `v` vertical, `a` and `b` single-screen on screen A or screen B, `4` four-screen.
`--battery on` or `off` says whether a save is kept. Each replaces that one field of the header
and nothing else ([the overrides](../../docs/nes-cartridge.md#the-overrides)), and a board the
machine cannot build from the result is refused as the header's own would be. On a Namco 163
cartridge `--prg-ram` names the RAM beside the chip's own 128 bytes, which the cartridge carries
whatever the value, so `--prg-ram 0` leaves the chip's bytes as the save. Twelve Namco 175 and
340 cartridges carry a header naming mapper 19 (Chibi Maruko-chan, Famista '91 to '94, Family
Circuit '91, Heisei Tensai Bakabon, Dream Master, Splatterhouse: Wanpaku Graffiti, Top Striker,
Wagan Land 2 and 3); each runs as its board under `--mapper 210`, with `--submapper 1` naming
the 175 and `--submapper 2` the 340 where the header's battery bit would tell otherwise, and
Family Circuit '91 takes `--prg-ram 2048` beside them, the 2 KB its board repeats through the
window. Six Taito cartridges carry a header naming mapper 33 whose board is the TC0690, mapper
48, the TC0190's banking with a scanline counter the TC0190 lacks: Bakushou!! Jinsei Gekijou 3,
Bubble Bobble 2, Captain Saver, Don Doko Don 2 and the Japanese releases of The Flintstones: The
Rescue of Dino & Hoppy and The Jetsons: Cogswell's Caper; each runs under `--mapper 48`.
Fudou Myouou Den carries a header naming mapper 80, the X1-005, on a board that wires the chip's
CHR A17 output to CIRAM A10 and so selects each pair of nametables by a CHR register's bit 7,
mapper 207; it runs under `--mapper 207`.
Bandai's mapper-16 cartridges are two chips under one number, which the header does not tell
apart: the FCG-1 and FCG-2 answer at `$6000-$7FFF` and the LZ93D50 at `$8000-$FFFF`, so
`--submapper 4` names the FCG-1/2 and `--submapper 5` the LZ93D50, and both answer under
neither. Four LZ93D50 cartridges carry a 24C02 EEPROM their dumps' headers do not mark, Dragon
Ball Z II and III, Dragon Ball Z Gaiden and Rokudenashi Blues; each takes `--prg-ram 256
--battery on`, the EEPROM's 256 bytes as the save. Without them none of the four keeps a save,
and Rokudenashi Blues stops at its first access to the EEPROM. Four more LZ93D50 cartridges
carry a 128-byte X24C01 in the 24C02's place, mapper 159, under a header naming mapper 16:
Dragon Ball Z: Kyoushuu! Saiya-jin, Magical Taruruuto-kun (Rev 1), Magical Taruruuto-kun 2 and
SD Gundam Gaiden: Knight Gundam Monogatari; each runs under `--mapper 159`, the chip's 128 bytes
carried whatever the header says. Three dumps carry no battery bit and take `--battery on` for
the bytes to be the save: Dragon Ball Z: Kyoushuu! Saiya-jin and the two whose header names
mapper 159, Magical Taruruuto-kun and SD Gundam Gaiden (Rev 1). Gegege no Kitarou 2 and Pocket
Zaurus carry a header naming mapper 70, the latch of Family Trainer and Kamen Rider Club, on the
board that wires the latch's bit 7 to the single screen, mapper 152; each runs under
`--mapper 152`. Holy
Diver and Uchuusen: Cosmo Carrier share mapper 78 on two wirings of the same board, one driving
horizontal or vertical mirroring and the other a single screen, which the header's
alternative-nametables bit tells apart: set is Holy Diver's board and clear Cosmo Carrier's.
Both dumps carry the bit, so Cosmo Carrier runs under `--submapper 1`; `--submapper 3` names
Holy Diver's board outright.

`--console famicom` runs the cartridge in a Famicom, whose cartridge connector carries the
board's own sound back into the console's output; the default, `nes`, is an NES, whose
connector carries none, so a board with sound hardware of its own is heard under `famicom` and
silent under `nes`, as it is on the two consoles. The Famicom follows its sound with one
high-pass filter at 37 Hz where the NES has a high-pass at 90 Hz and a low-pass at 14 kHz
([the APU page](../../docs/apu.md#the-output-stage)); the picture and everything else are the
same machine. The MMC5, the VRC6, the VRC7, the 5B and the Namco 163 answer sound of their own;
every other board built answers none, so under either console its sound is the 2A03's through
that console's filters. The JF-17 and JF-13 boards carry a µPD7756C speech chip whose samples
are in a ROM inside it that no image carries, so Moero!! Pro Tennis and Moero!! Pro Yakyuu,
and the two mapper-92 titles where they call on it, play none of their speech under either
console; the board's lines to the chip are kept and drive nothing.

## Contents

- [The rate it runs at](#the-rate-it-runs-at)
- [Playing it](#playing-it)
- [The sound](#the-sound)
- [Keeping a save](#keeping-a-save)
- [The window](#the-window)
- [What it says](#what-it-says)
- [What it is built on](#what-it-is-built-on)
- [Building it](#building-it)
- [See also](#see-also)

## The rate it runs at

The console draws 60.0988 frames a second on NTSC and a television takes them at that rate. A
fixed-refresh display refreshes on a schedule of its own, 60.000 times a second on a common
panel, so a run paced to the console alone puts a frame on the wrong side of a refresh about
once every ten seconds, shown twice or torn, for as long as it runs.

So a run is held to the display wherever the display refreshes within one part in a hundred of
the console's rate: the present waits for the refresh and each refresh carries one new frame.
Once the window is open the run says which of the two rates it took:

```
held to the display at 60.000 Hz
the console's own 60.099 Hz
```

**A held run is a sixth of a per cent slow by the wall clock and exact in every other sense.**
Every cycle is emulated as it is in an unheld run; what changes is the rate the frames are
asked for, and the rate the sound is told it arrives at ([The sound](#the-sound)). A display at
another rate entirely, 50 Hz or 144 Hz, is outside the band, and the run keeps the console's own
rate there, each frame waited for against the console's clock.

`--vsync` names the arrangement outright: `on` holds the run to whatever rate the display
reports, `off` keeps the console's rate with the present handed straight back, and `auto`, the
default, decides by the band above. On macOS the present waits for the display's next refresh
with vsync off as with it on, so a run on the console's own rate on a 60 Hz display lands on
that display's refreshes all the same.

A run that falls more than two frame intervals behind, the process put aside by the system,
does not chase the time it lost: the frames after it are owed from where the run stands, so
the game never plays seconds of itself at the wrong speed to catch up.

## Playing it

The keyboard and every gamepad plugged in drive the console's two controller ports. A pad is
taken as it arrives, given the lowest port free, and named on the way in with its port, its
family and the name the system gives it:

```
port 1: nintendo pad (Pro Controller)
```

Pulling one out empties its port, and the next pad plugged in takes the port that came free. A
third pad is said and left idle. The keyboard is on port 1 unless the mapping puts it on 2,
and the keyboard and a pad on one port add together, so a hand on each is one player. A port that neither drives is empty, which
a program tells apart from a controller with nothing pressed
([the controller ports](../../docs/nes-machine.md#the-controller-ports)).

A pad is read by **where its buttons sit** rather than by the letters printed on them, so every
pad plays the same way round: the button at the south position is A and the one to its west is
B, so B is on the left and A on the right, as on the console's own pad. Start is the pad's
start button, Select its back button, and the d-pad and the left stick both steer. The
keyboard keeps the same order: `Z` is B, `X` is A, `Return` is Start, `Backspace` is Select,
and the arrows are the d-pad.

A key held with a modifier is another key: while Control, Shift, Alt (Option) or Command, left
or right, is down and the mapping gives it to no button, the keyboard holds no button, so
`Alt+Return` does not press Start ([pad-config.md](../../docs/pad-config.md#2-the-keyboard)).

Command and `R` on a Mac, Control and `R` everywhere else, is the console's reset button. The
program starts again from its reset vector with work RAM and the cartridge's save as they were,
as it does on the console ([the reset line](../../docs/nes-machine.md#the-reset-line)). One
press is one reset; holding the chord down does not repeat it.

`--config <file>` hands the player a mapping of your own, and `--default-config` prints the one
it ships with, comments and all, so there is something to copy:

```
nes_player --default-config > mine.nespad
nes_player game.nes --config mine.nespad
```

With no `--config`, a mapping kept at `config/input/default.nespad` where your files go is the
one the run takes, and the built-in one where there is none; the first line the run says names
the one it took. The whole form is [pad-config.md](../../docs/pad-config.md), and where your
files go is [user-files.md](../../docs/user-files.md).

## The sound

The sound goes to the default playback device as the machine makes it: one 16-bit channel, the
console's one output through its own output filters, the NES's two or the Famicom's one by
`--console` ([the APU](../../docs/apu.md)), at the machine's 48 000 samples a second. A run held to a slower display makes its samples that much
slower, so the device is told the stream arrives a shade under the machine's rate, 47 921 a
second on a 60.000 Hz display, and the sound stays with the picture rather than running dry
every few minutes.

The frames the machine makes are drained after each quarter of a frame and queued on the
device. The queue is held to a quarter of a second: where the sound queued already stands past
that, the quarter frame just made is left out, which brings the queue back and keeps the sound
from falling behind the picture.

`--mute` opens no device: the machine runs and its frames are drained and dropped. A device
that will not open is said once, `no sound: <reason>`, and the run goes on silent.

## Keeping a save

A cartridge whose header declares a battery keeps what it writes, in `saves/<cartridge>.sav`
where your files go: the image's own file name with `.sav` for its extension, wherever the
image was opened from. It is read into the machine before the cartridge's first instruction.
The machine reports the save changed at the end of a frame that changed it, and the player
holds the latest report and writes it once a second; the reset chord writes what is held before
the program starts again, and closing the window writes whatever the last moments left. A file whose size is
not the size the cartridge declares is left exactly as it is, and that run keeps nothing. A
disk that refuses a write is said once and the game goes on. The whole of it is
[user-files.md](../../docs/user-files.md#a-cartridges-save).

## The window

The window is the picture's 256 by 240 dots times `--scale`, 3 by default, so 768 by 720:
every one of the picture's 240 lines, each dot a square block of `--scale` pixels with nothing
filtered across dots. `--scale 0` reads as 1. The picture is decoded through the built-in NTSC
table, or through the `.pal` file `--palette` names: 192 bytes, the 64 entries under no
emphasis, or 1536 bytes, the 64 entries under each of the eight emphasis masks in turn
([palette-decoder.md](../../docs/palette-decoder.md)).

The window's title is the image's name, and every thirtieth frame the rate the run holds over
the frames since it was last shown:

```
game — 60.000 fps
```

The window asks to be raised when it opens. A window opened from a terminal does not take the
keyboard on every platform; if the keys go to the terminal, click the window once.

The run is one thread, the window's. While the system holds that thread, a menu held open or
the title bar dragged on macOS, the game stands still until it is let go. While the system
holds the window's presents back, with the window in the background or while Mission Control
moves the windows, the run falls behind the console's rate and the sound breaks up.

## What it says

Each status line goes to standard error, and `--quiet` holds them back:

| Line | When |
|---|---|
| `input: <mapping>` | the mapping the run took: `--config`'s file, the one kept where your files go, or `the built-in configuration` |
| `no user files: <reason>; this run keeps no save` | the platform did not say where your files go |
| `save: saves/<cartridge>.sav` | a kept save was read into the machine |
| `save: saves/<cartridge>.sav, new` | the cartridge keeps a save and there is none yet |
| `held to the display at <rate> Hz` or `the console's own <rate> Hz` | the rate the run took |
| `no sound: <reason>` | the playback device would not open |
| `port 1: <family> pad (<name>)` | a pad arrived and took a port; `pulled out` after it when it leaves |
| `no free port: <family> pad (<name>); it is left idle` | a pad arrived with both ports taken |
| `save: kept in saves/<cartridge>.sav` | the window closed and the run wrote the save |
| `<n> frames at <rate> fps` | the window closed: the frames shown and the mean rate after the first |

A few lines are said whatever `--quiet` asks, because each is about something of yours or
something lost: a save file of the wrong size left alone, a save the disk refused, a pad that
would not open, a picture or a sound that could not be handed to SDL (said once, the run going
on), the picture that will not wait for a refresh, and a Debug build ([Building it](#building-it)).

The command exits 0 when the run ends. It exits 1, saying which on standard error, when the
image, the palette file or the configuration cannot be opened or read, the configuration names
a line it cannot read or a key the keyboard does not have, the machine refuses the image (a
board it does not build), the decoder refuses the palette file's length, or SDL cannot start or
open the window. It exits 2, with the option list and what was wrong, on arguments it cannot
read: an option it does not have, one given twice, a value missing or out of range, a second
image or none. `--help`, or `-h`, prints every option with what it means and exits 0; `--`
ends the options, so an image whose name begins with `-` follows it. `--user-files` prints the
directory your files go in and exits 0, or 1 where the platform does not say.

## What it is built on

The player is two layers. `neasant_player` is a library with no device in it: the display
arithmetic in `display.h` (which rate a run is held to, when each frame is owed, the rate to
tell the sound device, the window's size), the command line, the pad mapping, the store your
files are kept in and the save, and the sound's figures. It opens nothing, reads no event and
includes nothing of SDL, so the suite checks all of it on a machine with no display. `nes_player`
is the device layer over it, `run.cpp` and the `main`: the one target that links SDL.

The run is the machine's frame observer, and the whole of it rests on the public headers. The
machine is built from one config value at power-on and run a quarter of a frame at a time. Each
picture arrives in the frame observer's report as its vertical blank begins; the report decodes
it, uploads and presents it, waits for the frame's deadline, and then reads the keyboard and the
pads and sets both ports, so what a frame's program reads is what was held as that frame
began. After each run of the machine its frames are drained into a buffer the run allocated
once and queued on the device.

```cpp
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/palette/palette.h"

// The run's frame report: the picture decoded for the window, then the pads set, so a
// frame's program reads what was held as the frame began.
struct Window final : neasant::FrameObserver {
  explicit Window(neasant::Nes& nes) : machine(nes) {}
  neasant::Nes& machine;
  neasant::Palette palette{};  // the built-in NTSC table, or a .pal file's
  std::vector<std::uint8_t> pixels =
      std::vector<std::uint8_t>(neasant::kPictureDots * neasant::kPixelBytes);
  neasant::Joypad held;  // what the keyboard and the pads hold
  std::uint64_t pictures = 0;
  void frame(const neasant::VideoFrame& picture) override {
    palette.decode(picture.dots, pixels);  // then uploaded, presented and waited for
    machine.setJoypad(neasant::JoypadPort::One, held);
    ++pictures;
  }
};
```

With `image` holding the file's bytes:

```cpp
neasant::Nes machine{neasant::NesConfig{.rom = image}};
Window window{machine};
machine.setFrameObserver(&window);
const neasant::ConsoleClock clock = neasant::consoleClock(machine.region());
std::vector<std::int16_t> samples(201);  // the most a quarter of a frame yields, and one more
while (window.pictures < 60) {
  machine.run(clock.masterCyclesPerFrame / 4);
  const std::size_t count = machine.takeFrames(samples);
  // the first `count` samples go on to the playback device
}
// window.pictures == 60: a second of the console's pictures, each decoded
```

A cartridge with a battery adds the save. Before the first instruction a kept save goes into a
copy of `machine.state()`'s `prgRam` and in through `machine.restore()`, and the store's
`CartridgeSave` is set as the save observer after that restore
([the save observer](../../docs/nes-machine.md#the-save-observer)). A press of the reset chord
calls `machine.reset()` between two runs of the machine, where every cycle is whole.

## Building it

The player builds on SDL3, pinned as a submodule at `third_party/sdl` and built from source,
statically, with the subsystems a window, a gamepad and a playback device do not need switched
off; the library and the palette decoder never link it. Clone with the submodule, or fetch it
into a clone you have:

```
git clone --recurse-submodules <repository>
git submodule update --init third_party/sdl
```

The player builds when `NEASANT_BUILD_PLAYER` and `NEASANT_BUILD_TOOLS` are both on, the default
for a top-level build. A configure with the player on and `third_party/sdl` empty stops and
names the command that fetches it; `-DNEASANT_BUILD_PLAYER=OFF` builds everything else without
it. A parent build that already defines `SDL3::SDL3` supplies SDL itself.

**Run a Release build.** A Debug build of the machine is several times slower, so its rate in
the window's title reads as a slow emulator when it is only the build; a Debug player says so
before anything else. A build is Release by default, and these commands build the player as
Release on every platform:

```
cmake -B build
cmake --build build --config Release --target nes_player
```

The player is then `build/tools/player/nes_player`, or `build\tools\player\Release\nes_player.exe`
on Windows, where `--config Release` is the flag that matters: a Visual Studio build is Debug
without it.

## See also

- [docs/pad-config.md](../../docs/pad-config.md): the controller mapping, its form and its
  refusals.
- [docs/user-files.md](../../docs/user-files.md): where your files and saves are kept.
- [docs/nes-machine.md](../../docs/nes-machine.md): the machine, its controller ports and its
  observers.
- [docs/palette-decoder.md](../../docs/palette-decoder.md): the palette decoder and the `.pal`
  layout.
- [tools/README.md](../README.md): every tool and how they build.
