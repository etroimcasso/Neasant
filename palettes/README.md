# Palettes

The palette files that ship with Neasant, in the `.pal` layout the palette decoder reads and
writes: a headerless file of red, green and blue, one byte a channel, one triplet a palette
entry in index order, 192 bytes for the 64 entries or 1536 bytes for the 64 entries under
each of the eight emphasis masks in turn (no emphasis, red, green, red and green, blue, blue
and red, blue and green, all three). The decoder builds a `Palette` from the bytes of either
length; a 64-entry file's seven other masks are derived from its colours ([palette.h](../include/neasant/palette/palette.h)).

| File | What it holds |
|---|---|
| `ntsc.pal` | The decoder's built-in table, written out: the 2C02's measured composite output levels decoded as a television decodes them, with the black point 7.5 IRE above the blanking level and the white point 100 IRE above it (NESdev wiki, "NTSC video", Brightness Levels, Color Phases, Color Tint Bits, Composite decoding). 1536 bytes. What `nes_picture --default-palette` writes, and what every tool decodes with when no file is named. |
| `ntsc-no-setup.pal` | The same levels decoded with the black point at the blanking level, 0 IRE, as a television without the 7.5 IRE setup shows them, which NTSC sets in Japan and some others use (NESdev wiki, "PPU palettes", 2C02): the dark rows come out brighter, `$00` at (109, 109, 109) against `ntsc.pal`'s (97, 97, 97), and every other entry at least as bright in every channel. 1536 bytes. |

Both are this project's own, derived from the measurements the pages state and under the
project's MIT licence. A table from elsewhere in the same layout, 192 or 1536 bytes, is used
the same way.

## Using one

`nes_picture` takes a file by switch ([tools/picture](../tools/picture/README.md)):

```
nes_picture game.nes --frames 300 --palette palettes/ntsc-no-setup.pal -o game.bmp
```

In code, the file's bytes build a palette:

```cpp
neasant::Palette palette{bytes};  // 192 or 1536 bytes; any other length throws
```

## See also

- [docs/palette-decoder.md](../docs/palette-decoder.md): the decoder's page, and how the table
  is derived from the measurement.
- [tools/picture/README.md](../tools/picture/README.md): the still-picture tool.
- [docs/ppu.md](../docs/ppu.md#the-picture): the picture and what a dot holds.
