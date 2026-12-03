# Tools

The command-line tools that ship with Neasant, and the libraries behind them. Each tool is a
thin `main` over the library's public headers and a library target of its own; a front end
that wants the same capability links that target and calls what the tool calls.

| Directory | Library | Command line | Page |
|---|---|---|---|
| [`render/`](render/README.md) | `neasant_render` | `nes_render` | [apu.md](../docs/apu.md) |
| [`picture/`](picture/README.md) | `neasant_picture` | `nes_picture` | [ppu.md](../docs/ppu.md#the-picture) |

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
```

The binaries land in `build/tools/render/` and `build/tools/picture/`, or under
`build\tools\<tool>\Release\` on Windows. Keep `--config Release` there: a Visual Studio build
is `Debug` without it.

`tools/` is on the public include path of each tool's library, so a header is included by
directory: `render/wav_writer.h`, `picture/bmp_writer.h`.

## See also

- [docs/README.md](../docs/README.md): the documentation index.
- [The project README](../README.md): what is built and what is not.
