# Picture

`nes_picture` runs a cartridge on the [NES machine](../../docs/nes-machine.md) from power-on
and writes one of the pictures its [PPU](../../docs/ppu.md#the-picture) draws as a BMP file,
decoded through a palette. Beside it is the file-format piece it uses, the BMP writer.

## Contents

- [`nes_picture`](#nes_picture)
- [Taking a picture in code](#taking-a-picture-in-code)
- [The BMP writer](#the-bmp-writer)
- [See also](#see-also)

## `nes_picture`

```
nes_picture <in.nes> --frames N [--palette <file>] -o <out.bmp>
nes_picture --default-palette -o <out.pal>
```

`--frames` names the picture, the Nth the PPU finishes, N from 1, and `-o` the output. The
input is a `.nes` file, header included ([the cartridge](../../docs/nes-cartridge.md)). The
machine is built from it at power-on with both controller ports empty and run one frame's
master cycles at a time until the Nth picture has been handed over; no button is pressed, so
a program shows what it shows while it waits, its title screen or its attract mode. The first
picture is the PPU's first frame from power-on, before most programs have drawn anything.

Each dot of the picture is a palette entry and the three emphasis bits, and the file holds it
decoded through the built-in NTSC table of the [palette decoder](../../docs/palette-decoder.md),
or through the `.pal` file `--palette` names: 192 bytes, the 64 entries' red, green and blue
under no emphasis, or 1536 bytes, the 64 entries under each of the eight emphasis masks in
turn. The two files under [`palettes/`](../../palettes/README.md) are in that layout, and a
host's own file in it works the same way.

`nes_picture --default-palette -o ntsc.pal` writes the built-in table out as a 1536-byte
`.pal` file and runs nothing; the file is byte for byte `palettes/ntsc.pal`.

`nes_picture --help`, or `-h`, prints every argument with what it means and exits 0. An
argument that begins with `-` and is none of the options is refused, and `--` ends the
options, so an image whose name begins with `-` follows it.

```
nes_picture game.nes --frames 300 -o game.bmp
nes_picture game.nes --frames 300 --palette own.pal -o game.bmp
```

The output is an uncompressed 24-bit BMP, 256 by 240 dots, 184 374 bytes: the picture's
dots as the PPU drew them, each decoded to one colour, with no scaling, no aspect
correction and no filtering. A row of the picture is a row of the file, blue, green, red a
byte each, stored from the bottom row up as a BMP holds them.

The command exits 0 with the file written. It exits 1, saying which on stderr, when the
image or the palette file cannot be opened, when the machine refuses the image (a board the
machine does not build), when the decoder refuses the palette file (a length that is neither
192 nor 1536) or when the output cannot be written. It exits 2, with the usage and a line
naming `--help`, on arguments it cannot read: an option it does not have, the image, the
frame count or the output missing, a count that is not a whole number from 1, an option
given twice, or `--default-palette` beside an image, a count or a palette.

## Taking a picture in code

The command is this sequence over the public headers. The observer keeps the last picture:

```cpp
#include "neasant/nes/clock.h"
#include "neasant/nes/nes.h"
#include "neasant/nes/video_frame.h"
#include "neasant/palette/palette.h"
#include "picture/bmp_writer.h"

// The last picture the machine handed over, copied: the span handed over is the
// machine's own storage, valid for the call.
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
```

With `image` holding the file's bytes:

```cpp
const std::uint64_t frames = 3;

neasant::Nes machine{neasant::NesConfig{.rom = image}};
LastPicture last;
machine.setFrameObserver(&last);
// One frame's master cycles at a time, until the third picture has been handed over.
const neasant::ConsoleClock clock = neasant::consoleClock(machine.region());
while (last.pictures < frames) machine.run(clock.masterCyclesPerFrame);
// last.dots.size() == 61440: 256 by 240, row-major from the top line

const neasant::Palette palette{};  // the built-in NTSC table
std::vector<std::uint8_t> pixels(last.dots.size() * neasant::kPixelBytes);
palette.decode(last.dots, pixels);  // four bytes a dot: red, green, blue, 255
const std::vector<std::uint8_t> bmp =
    neasant::picture::writeBmp(pixels, last.width, last.height);
// bmp.size() == 184374: a whole file, for the caller to write
```

Construction throws `std::invalid_argument`, naming what the machine builds instead, for an
image it refuses, and `Palette`'s table constructor for a file of another length; the
command prints that text and exits 1.

## The BMP writer

```cpp
#include "picture/bmp_writer.h"

std::vector<std::uint8_t> file = neasant::picture::writeBmp(pixels, 256, 240);
```

Returns the whole file as bytes: a 14-byte file header, a 40-byte information header and
the rows from the bottom one up, each dot blue, green, red, each row run out to a four-byte
boundary. The caller writes them. `pixels` is four bytes a dot, red, green, blue and a
fourth the writer does not read, rows from the top, as `Palette::decode` fills a buffer;
a span that is not four bytes a dot throws `std::invalid_argument`. No dots give the
headers alone. A BMP's sizes are 32-bit, and the caller keeps the picture within them.

The library target is `neasant_picture`; `tools/` is on its public include path.

## See also

- [docs/ppu.md](../../docs/ppu.md#the-picture): the picture and what a dot holds.
- [docs/palette-decoder.md](../../docs/palette-decoder.md): the palette decoder and its table.
- [docs/nes-machine.md](../../docs/nes-machine.md): the machine a cartridge is run on and
  its frame observer.
- [palettes/README.md](../../palettes/README.md): the palette files that ship, and the
  `.pal` layout.
- [docs/nes-cartridge.md](../../docs/nes-cartridge.md): the image and its header.
- [tools/README.md](../README.md): every tool and how they build.
