# Pad configuration

A pad configuration is a text file that says which keys and which places on a controller hold
each of the machine's eight buttons, which of the console's two controller ports a controller
goes to, and the chord that presses the console's reset button.
[`nes_player`](../tools/player/README.md) ships with one and uses it unless you hand it
another. The file's extension is `.nespad`.

## Contents

- [1. Form](#1-form)
- [2. The keyboard](#2-the-keyboard)
- [3. The gamepad](#3-the-gamepad)
- [4. A family of its own](#4-a-family-of-its-own)
- [5. Ports](#5-ports)
- [6. Hotkeys](#6-hotkeys)
- [7. Refusals](#7-refusals)
- [8. Library](#8-library)
- [9. Stability](#9-stability)
- [See also](#see-also)

## 1. Form

A configuration is text in the shape of a Unix configuration file:

```
# a comment, to the end of the line

[section]
key = value
key = value, second value
```

A `#` begins a comment, a blank line is nothing, and section headers and keys are read in any
case. A value is one or more entries separated by commas, and a button with more than one is
held when any of them is.

Start from the one the player ships with:

```
nes_player --default-config > mine.nespad
nes_player game.nes --config mine.nespad
```

`--default-config` prints the built-in configuration with its comments and exits, opening no
window. What it prints is the file the player was built from, so what you copy is what runs.

To have yours picked up with no flag at all, put it at `config/input/default.nespad` where your
files go. [user-files.md](user-files.md) says where that is, and `nes_player --user-files`
prints it:

```
mkdir -p "$(nes_player --user-files)/config/input"
nes_player --default-config > "$(nes_player --user-files)/config/input/default.nespad"
```

A `--config` on the command line still stands over it, and the run's first line names the
mapping it took.

The eight buttons are named as the machine names them:

```
a  b  select  start  up  down  left  right
```

## 2. The keyboard

```
[keyboard]
port = 1
b = z
a = x
start = return
select = backspace
up = up
down = down
left = left
right = right
```

Each button names one or more keys. **Keys are named as SDL names them**: `Z`, `Return`,
`Backspace`, `Up`, `Space`, `Left Shift`, read in any case. A name the keyboard does not have
refuses the run and says which one. A key is the key in that place on the keyboard, whatever
the keyboard's layout prints on it.

The default keeps the console pad's order: `Z` on the left is B and `X` on the right is A.

The keyboard is always in play, so a person with a pad in one hand and a hand on the keyboard
is one player: both feed the port, and a button either of them holds is held.

A key held with a modifier is another key. While Control, Shift, Alt (Option on a Mac) or
Command (the Windows or Super key elsewhere), left or right, is held and the mapping gives it to
no button, the keyboard holds no button at all: `Alt+Return` does not press Start. A modifier
key the mapping gives to a button is that button, held with the other keys as any key is. What
the keyboard holds is worked from the keys down at that moment, with nothing held back or
delayed.

## 3. The gamepad

```
[gamepad]
port = auto
a = south
b = west
start = start
select = back
up = dpad up, left stick up
down = dpad down, left stick down
left = dpad left, left stick left
right = dpad right, left stick right
```

**A pad is read by where its buttons sit.** The letters printed on a pad's face move between
families and the positions do not, so the button at the south position is the machine's A on
every pad, whichever letter that pad prints there, and the one to its west is B. One
configuration plays the same way round on every controller, and no pad needs a section of its
own to be usable.

The places a button may name:

| | |
|---|---|
| face positions | `south` `east` `west` `north` |
| d-pad | `dpad up` `dpad down` `dpad left` `dpad right` |
| shoulders | `left shoulder` `right shoulder` |
| triggers | `left trigger` `right trigger` |
| sticks | `left stick up` `left stick down` `left stick left` `left stick right`, and the same four for `right stick` |
| stick buttons | `left stick click` `right stick click` |
| the rest | `start` `back` `guide` |
| printed letters | `a` `b` `x` `y`, below |

A stick counts as pointing somewhere once it is past half of its range, and a trigger counts as
held past half of its travel. Runs of spaces in a phrase read as one, and a phrase is read in
any case.

The four **printed letters** read a pad by its face instead: `a` is the button this pad prints
an A on, wherever that is. They resolve per pad, from the letters the pad reports, and a pad
that prints something else on its face, a cross or a circle, prints no such letter; a button
bound to one there holds nothing, and the player says so once when the pad arrives:

```
  its configuration names a letter this pad does not print; nothing is held by it
```

## 4. A family of its own

A `[gamepad <family>]` section overrides the plain one **key by key** for the pads of that
family and leaves every key it does not name. The families are `nintendo`, `sony`, `xbox`,
`gamecube`, `standard` and `unknown`, and a pad's family is the type SDL reports for it:

| Family | Pads |
|---|---|
| `nintendo` | the Switch Pro Controller, a Joy-Con, a pair of Joy-Cons |
| `sony` | a PlayStation 3, 4 or 5 controller |
| `xbox` | an Xbox 360 or Xbox One controller |
| `gamecube` | a GameCube controller |
| `standard` | a pad SDL reports as a standard gamepad |
| `unknown` | every other pad |

The shipped configuration has no family section. One that reads a pad by its letters instead of
its positions, where the letters are the machine's own:

```
[gamepad nintendo]
a = a
b = b
```

A family section is also how one family gets a port of its own without repeating a whole
mapping:

```
[gamepad sony]
port = 2
```

## 5. Ports

`port` is `auto`, `1` or `2`. Under `[keyboard]` it is `1` or `2`, never `auto`: the keyboard
is on a port of its own, port 1 where the section does not say.

A pad set to `auto` takes the lowest port free when it is plugged in: the first pad to arrive
takes port 1, the next takes port 2, a third is said and left idle, and pulling one out frees
its port for the next to arrive. A pad whose family pins a port takes that one, even if it is
the first to arrive, and is said and left idle where that port is taken. A pad and the keyboard
on one port add together.

A port with no controller on it is **empty**, which a program tells apart from a controller
with nothing pressed ([the controller ports](nes-machine.md#the-controller-ports)).

## 6. Hotkeys

```
[hotkeys]
reset = cmdorctrl+r
```

The chord that works the console, where the other sections work a pad in one of its ports. The
one hotkey is `reset`, the reset button on the console's front: `Nes::reset()`
([the reset line](nes-machine.md#the-reset-line)).

A hotkey takes chords, as many as the line lists, separated by commas. A chord is a key, named
as `[keyboard]` names it, with any of the modifiers joined to its front by `+`:

| Modifier | The key |
|---|---|
| `cmdorctrl` | the key a platform's own shortcuts use: Command on a Mac, Control everywhere else, one of the two on any machine and never both |
| `cmd` | Command on a Mac; the Windows or Super key elsewhere |
| `ctrl` | Control |
| `alt` | Alt; Option on a Mac |
| `shift` | Shift |

Left and right of a modifier are one key. A chord is pressed by exactly its modifiers: `cmd+r`
is not pressed by `r` alone, nor by `cmd+shift+r`. A press is one reset; holding the chord down
does not repeat it. A key may stand with no modifier, unless `[keyboard]` gives it to a button.

The shipped file says `cmdorctrl+r`, so the reset button is Command and R on a Mac, where
Control and R does nothing, and Control and R everywhere else. A file that does not name
`reset`, with an empty `[hotkeys]` section or none, takes the shipped chord.

## 7. Refusals

A configuration is read whole before the window opens, and a line that cannot be read refuses
the run, naming the line:

- a line that is neither a `[section]` header nor `key = value`, or a header without its `]`;
- a section that is not one of the above, or any section given twice;
- a key before any section;
- a key that is not one of the eight buttons and is not `port`, or one given twice;
- a button given nothing to be held by, or an empty entry, a trailing comma included;
- a phrase that names no place on a pad, or a family that is not one of the six;
- a `port` that is not `auto`, `1` or `2`, or `auto` under `[keyboard]`;
- a family's section pinned to the keyboard's port, or two families' sections pinned to one
  port;
- a key under `[hotkeys]` that is not `reset`, `reset` given twice, or a chord with no key;
- a key name the keyboard does not have;
- a key with no modifier that `reset` and one of the eight buttons both name: one press would
  do both.

A present `[keyboard]` or `[gamepad]` section says what holds **every one of the eight**. Those
two sections are the whole mapping rather than a patch, so a section that leaves a button
unnamed is refused, naming the button. A `[gamepad <family>]` section is the patch, and says as
little as it likes.

```
$ nes_player game.nes --config mine.nespad
mine.nespad: line 4: `elbow` is not a place on a pad
```

The run exits 1. A file that leaves out `[keyboard]` or `[gamepad]` entirely takes that section
from the shipped default, so a file that changes one thing can be a few lines long. That and
an unnamed hotkey are the places the default reaches into a configuration of your own.

## 8. Library

The parsing and the mapping are the library `neasant_player`, from `player/pad_config.h` and
`player/pads.h`. It opens no device, reads no event and touches no file: an application that
owns a keyboard and some gamepads reports their state, and the library answers with the
`Joypad` the machine takes. The machine's own `Button`, `Joypad` and `JoypadPort` are the
[machine's](nes-machine.md#the-controller-ports).

With `text` holding the shipped configuration and `machine` a running machine:

```cpp
std::string error;
const std::optional<neasant::player::PadConfig> config =
    neasant::player::parsePadConfig(text, error);
if (!config) std::cerr << error << "\n";  // "line 4: `elbow` is not a place on a pad"

const neasant::player::GamepadMap map =
    neasant::player::resolve(*config, neasant::player::PadFamily::Xbox, neasant::player::kAbxy);
neasant::player::PadInput input;  // the pad's state as the application reads it
input.press(neasant::player::PadButton::South, true);
input.move(neasant::player::PadAxis::LeftY, -1.0f);  // the left stick pushed up
const neasant::Joypad held = neasant::player::padFromGamepad(input, map);
machine.setJoypad(neasant::JoypadPort::One, held);  // A and Up held
```

| Call | What it does |
|---|---|
| `parsePadConfig(text, error)` | reads a configuration, or answers nothing with `error` naming the line and what is wrong with it |
| `fillFrom(config, defaults)` | gives a configuration the plain sections and the hotkey it does not name, from `defaults` |
| `resolve(config, family, labels)` | the mapping for one pad: the plain `[gamepad]` section with its family's section laid over it, each printed letter answered by `labels`, the four letters the pad prints south, east, west and north (`kAbxy`, `kAxby`, `kBayx`, `kNoLabels`); `unprintedLabel` set where a letter it names is printed nowhere |
| `resolveKeyboard(config, idFor, error)` | the keyboard's mapping, each key name turned into the application's own key id by `idFor` |
| `resolveHotkeys(config, keyboard, kind, idFor, error)` | the hotkeys the same way, with `cmdorctrl` made Command for a Mac's keyboard and Control for any other |
| `pressed(chords, key, modifiers)` | whether a key pressed with exactly those modifiers is one of the chords |
| `padFromGamepad(input, map)` | the eight buttons a pad in this state holds |
| `padFromKeyboard(down, map)` | the eight buttons the keys down hold; its form that also takes the modifier keys holds no button while one the mapping gives to no button is down, as [The keyboard](#2-the-keyboard) describes |
| `either(a, b)` | every button either holds, for a port the keyboard and a pad share |
| `PortAssignment` | seats controllers as [Ports](#5-ports) describes: `plug(controller, choice)` answers the port taken, or nothing where the controller is left idle; `unplug` and `on(port)` take one out and say who is where |

## 9. Stability

This page defines a published surface: once a release reads a configuration, a later release
reads it to the same effect. New sections, new keys and new phrases may be added; the meaning
of a line this page describes does not change, and nothing described here is removed.

## See also

- [tools/player/README.md](../tools/player/README.md): the player, what it shows and what it
  takes on the command line.
- [user-files.md](user-files.md): where a mapping of your own is kept.
- [nes-machine.md](nes-machine.md#the-controller-ports): how the machine presents a controller
  to the program.
