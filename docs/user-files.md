# Where your files are kept

[`nes_player`](../tools/player/README.md) keeps your files in one directory: the controller
mappings you write and the save a cartridge with a battery writes for itself. The directory is
the one your operating system sets aside for an application's per-user files; the player asks
the platform where that is, so it is the right place on every system the player runs on.

Ask it:

```
nes_player --user-files
```

It prints the directory and exits, opening no window. Asking makes the directory where it is
not there yet, and nothing under it, and every run asks. Everything below is relative to what it printed.

## Contents

- [The layout](#the-layout)
- [Your controller mapping](#your-controller-mapping)
- [A cartridge's save](#a-cartridges-save)
- [Keeping it somewhere else](#keeping-it-somewhere-else)
- [Using the store in code](#using-the-store-in-code)
- [See also](#see-also)

## The layout

| Directory | Holds | Written by |
|---|---|---|
| `config/input/` | `.nespad` files, controller mappings. `default.nespad` here is the mapping the player runs with when you give it no `--config` | you |
| `saves/` | `<cartridge>.sav`, a cartridge's battery-backed save | the player, while you play |

Each of the two is made by the first file put in it, so a cartridge without a battery leaves no
`saves/` behind.

## Your controller mapping

The player takes its mapping from the first of these it finds:

1. `--config <file>`, whatever you name.
2. `config/input/default.nespad`, where your files are kept.
3. The mapping built into the player.

The run's first line names the one it took. To begin from the shipped mapping and change it:

```
mkdir -p "$(nes_player --user-files)/config/input"
nes_player --default-config > "$(nes_player --user-files)/config/input/default.nespad"
```

The file's form is [pad-config.md](pad-config.md). A line it cannot read is refused by name, and
the run stops rather than starting with half a mapping.

## A cartridge's save

A cartridge whose header declares a battery keeps what it writes, in `saves/<cartridge>.sav`:
the image's own file name with `.sav` for its extension, so `game.nes` keeps `saves/game.sav`,
wherever you opened the image from. That is the file FCEUX, Mesen and Nestopia read and write
for a cartridge's save, so a save made here opens there and one made there opens here.

The file is read into the cartridge before its first instruction and written while you play.
The machine reports the save changed at the end of a frame that changed it and not at all in a
frame that did not; the player holds the latest report and writes it once a second, so a
cartridge whose save moves every frame, as the Namco 163's sound moves the chip RAM its battery
keeps, is written once a second and not sixty times. The reset chord writes what is held before
the program starts again, and closing the window writes whatever the last moments left. The run
says at the start which it found:

```
save: saves/game.sav
save: saves/game.sav, new
```

It writes only what is the cartridge's own. A file whose size is not the size the cartridge declares is **left
exactly as it is**: the cartridge boots on its power-on memory and that run keeps nothing, so a
save belonging to something else is never overwritten on a guess, and the player says so when
it starts, whatever `--quiet` asks:

```
save: saves/game.sav holds 2048 bytes and this cartridge keeps 8192; it is left alone and this run keeps nothing
```

And a save that would be written with the bytes it already holds is not written at all.

A file is written whole or not at all: the bytes go to a file beside it, `<cartridge>.sav.writing`,
which is closed and then renamed over the save, so the save holds the version before or the
version after and never half of either, and a run that dies mid-write leaves what was there. If
the disk refuses a write, the game carries on and the player tells you once.

Where the platform does not say where your files go, the run says so and keeps no save:

```
no user files: <reason>; this run keeps no save
```

## Keeping it somewhere else

`NEASANT_USER_FILES` replaces the directory whole:

```
NEASANT_USER_FILES=/Volumes/stick/neasant nes_player game.nes
```

Everything above then happens under that directory instead, and `--user-files` prints it. A
directory named this way is made by the first file put in it, as the two above are.

## Using the store in code

The store and the save are the library `neasant_player`, from `player/user_files.h`. They open
no device and read no environment: the application hands the store its root.

| Call | What it does |
|---|---|
| `UserFiles(root)` | a store rooted at `root`, made without touching the disk |
| `pathFor(name)` | where `name` lands under the root; a name that is empty, begins at a root, carries a drive or a `\`, or climbs out with `..` throws `std::invalid_argument` naming the name and why, so nothing the store writes lands outside its root |
| `write(name, bytes)` | writes the file whole or not at all, through the sibling `<name>.writing`, making the directories on the way; throws `std::runtime_error` naming the path when the disk refuses |
| `read(name)`, `exists(name)`, `remove(name)` | the file's bytes, or nothing where there is none; whether it is there; removes it |
| `UserFiles::saveNameFor(image)` | the save's name for an image: `saves/game.sav` for `game.nes`, from the file name alone |
| `chooseConfigPath(flag, files)` | the mapping to read, in the order [above](#your-controller-mapping): `flag`, else the store's `default.nespad`, else empty for the built-in one |
| `CartridgeSave(files, name)` | the machine's save observer ([the save observer](nes-machine.md#the-save-observer)): `loadInto` puts a kept save of the right size into the save's bytes before the machine runs and answers `NoFile`, `Loaded` or `WrongSize`; `changed` holds a reported save, each report replacing the one before, and touches no disk; `flush` writes what is held when it differs from what was last written or loaded, and keeps a disk's refusal in `error()` rather than throwing |
| `kSaveFlushIntervalNs` | how often the player calls `flush` while a run goes on: 1 000 000 000 ns of wall time, once a second |

## See also

- [pad-config.md](pad-config.md): the form of a `.nespad` mapping.
- [tools/player/README.md](../tools/player/README.md): the player and its save.
- [nes-machine.md](nes-machine.md#the-save-observer): the machine's own report that a save
  changed, which is what a program embedding the core watches.
