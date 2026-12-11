# Tools

The command-line tools that ship with Neasant, and the libraries behind them. Each tool is a
thin `main` over the library's public headers and a library target of its own; a front end
that wants the same capability links that target and calls what the tool calls.

| Directory | Library | Command line | Page |
|---|---|---|---|
| [`render/`](render/README.md) | `neasant_render` | `nes_render` | [apu.md](../docs/apu.md) |
| [`picture/`](picture/README.md) | `neasant_picture` | `nes_picture` | [ppu.md](../docs/ppu.md#the-picture) |
| [`player/`](player/README.md) | `neasant_player` | `nes_player` | [pad-config.md](../docs/pad-config.md), [user-files.md](../docs/user-files.md) |

`nes_player` runs a cartridge in a window with its sound and your controller, held to the
display it is shown on or paced to the console's own rate. Its library, `neasant_player`, holds
the display arithmetic, the command line, the controller mapping, the store your files are kept
in and the save, and opens no device; the player itself is the one target that links SDL3,
which it takes from the submodule at `third_party/sdl` ([building it](player/README.md#building-it)).

## Contents

- [Building](#building)
- [See also](#see-also)

## Building

The tools build when `NEASANT_BUILD_TOOLS` is on, the default for a top-level build, and
whenever the tests are on (`NEASANT_BUILD_TESTS`), since the suite links the tools' libraries.
A parent build that vendors the library sets the first to have them without the suite. Each
tool is its own target:

```
cmake --build build --config Release --target nes_render
cmake --build build --config Release --target nes_picture
cmake --build build --config Release --target nes_player
```

The player builds when `NEASANT_BUILD_PLAYER` is on as well, the default for a top-level build.
The binaries land in `build/tools/render/`, `build/tools/picture/` and
`build/tools/player/`, or under `build\tools\<tool>\Release\` on Windows. Keep
`--config Release` there: a Visual Studio build is `Debug` without it.

`tools/` is on the public include path of each tool's library, so a header is included by
directory: `render/wav_writer.h`, `picture/bmp_writer.h`, `player/pad_config.h`.

## See also

- [docs/README.md](../docs/README.md): the documentation index.
- [The project README](../README.md): what is built and what is not.
