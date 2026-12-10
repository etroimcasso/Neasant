#include "neasant/nes/nes.h"
#include "player/default_nespad.h"
#include "player/pad_config.h"
#include "player/pads.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The player's pads: the vocabulary a press on a modern pad is named by, the shipped
// configuration as the file on disk and as the text built in, a configuration read from
// text and each refusal by line, the two plain sections filled from the default and a
// family's section laid over them, the keyboard's keys resolved, the reset chord on a
// Mac's keyboard and on another, a chord pressed by exactly its modifiers, a pad's
// positions and sticks mapped onto the machine's eight buttons, a key held with a
// modifier, the keyboard and a pad sharing a port, and the ports filled as pads come and
// go. None of it opens a device: a pad's state is a value handed in and the letters a
// pad prints are reported by whoever owns it, so every case runs wherever the suite
// runs. Every expected value is derived from the shipped file's text and the section's
// rule, in the case that pins it.

namespace neasant::player {
namespace {

PadConfig parsed(std::string_view text) {
  std::string error;
  const std::optional<PadConfig> config = parsePadConfig(text, error);
  EXPECT_TRUE(config.has_value()) << error;
  return config.value_or(PadConfig{});
}

std::string refusal(std::string_view text) {
  std::string error;
  const std::optional<PadConfig> config = parsePadConfig(text, error);
  EXPECT_FALSE(config.has_value()) << "accepted: " << text;
  return error;
}

PadConfig theDefault() { return parsed(kDefaultPadConfig); }

// The eight key names the shipped configuration gives to buttons and the three the
// hotkey cases use, numbered as a program that owns a keyboard would number them. The
// names themselves are whoever owns the keyboard's business; what this pins is that each
// of the eight reaches exactly one button.
const std::map<std::string, KeyId>& keyNumbers() {
  static const std::map<std::string, KeyId> kKeys{
      {"z", 0},  {"x", 1},  {"return", 2}, {"backspace", 3}, {"up", 4}, {"down", 5},
      {"left", 6}, {"right", 7}, {"r", 8}, {"f9", 9}, {"f10", 10},
  };
  return kKeys;
}

std::optional<KeyId> numberFor(std::string_view name) {
  const auto found = keyNumbers().find(std::string(name));
  if (found == keyNumbers().end()) return std::nullopt;
  return found->second;
}

KeyboardMap defaultKeyboard() {
  std::string error;
  const std::optional<KeyboardMap> map = resolveKeyboard(theDefault(), numberFor, error);
  EXPECT_TRUE(map.has_value()) << error;
  return map.value_or(KeyboardMap{});
}

// A pad holding exactly one position.
PadInput holding(PadButton button) {
  PadInput input;
  input.press(button, true);
  return input;
}

// Which buttons a pad holds, as their names in the machine's own order (buttons() in
// nes.h: a b select start up down left right), so a failure reads.
std::string held(const Joypad& pad) {
  std::string out;
  for (const Button button : buttons()) {
    if (!pad.holds(button)) continue;
    if (!out.empty()) out.push_back(' ');
    out.append(buttonName(button));
  }
  return out.empty() ? "nothing" : out;
}

// The phrases a configuration may name a press by.
std::vector<std::string> namesOf(const std::vector<PadSource>& sources) {
  std::vector<std::string> names;
  for (const PadSource& source : sources) names.push_back(padSourceName(source));
  return names;
}

}  // namespace

// ---- the vocabulary ------------------------------------------------------------------

TEST(PlayerPads, EveryPadSourceHasOneName) {
  // The twenty-nine phrases: fifteen positions, two triggers, eight stick directions and
  // the four printed letters. Each reads back to the phrase it was read from, in any case
  // and with runs of spaces read as one.
  const std::string_view names[] = {
      "south", "east", "west", "north", "dpad up", "dpad down", "dpad left", "dpad right",
      "left shoulder", "right shoulder", "start", "back", "guide", "left stick click",
      "right stick click", "left trigger", "right trigger", "left stick up", "left stick down",
      "left stick left", "left stick right", "right stick up", "right stick down",
      "right stick left", "right stick right", "a", "b", "x", "y"};
  EXPECT_EQ(std::size(names), 29u);
  for (const std::string_view name : names) {
    const std::optional<PadSource> source = padSourceFromName(name);
    ASSERT_TRUE(source.has_value()) << name;
    EXPECT_EQ(padSourceName(*source), name);
  }
  EXPECT_EQ(padSourceFromName("Left  Stick   Up"), padSourceFromName("left stick up"));
  EXPECT_EQ(padSourceFromName("  SOUTH "), padSourceFromName("south"));
  // A position is a position and a letter a letter: `south` and `a` are two sources, and a
  // stick's up is its Y axis in the negative direction.
  EXPECT_NE(padSourceFromName("south"), padSourceFromName("a"));
  EXPECT_EQ(padSourceFromName("south")->kind, PadSource::Kind::Button);
  EXPECT_EQ(padSourceFromName("a")->kind, PadSource::Kind::Label);
  EXPECT_EQ(padSourceFromName("left stick up")->kind, PadSource::Kind::AxisLow);
  EXPECT_EQ(padSourceFromName("left stick down")->kind, PadSource::Kind::AxisHigh);
  EXPECT_EQ(padSourceFromName("left trigger")->kind, PadSource::Kind::AxisHigh);
  EXPECT_FALSE(padSourceFromName("elbow").has_value());
  EXPECT_FALSE(padSourceFromName("").has_value());
}

TEST(PlayerPads, EveryFamilyHasAConfigSectionName) {
  ASSERT_EQ(padFamilies().size(), 6u);
  for (const PadFamily family : padFamilies()) {
    const std::string_view name = padFamilyName(family);
    EXPECT_FALSE(name.empty());
    EXPECT_EQ(padFamilyFromName(name), family) << name;
    EXPECT_EQ(padFamilyFromName(std::string(name) + "  "), family) << "spaces around it";
  }
  // Each family by name, spelled out. The round trip above cannot see two families
  // swapping names, since it reads the same table both ways, and the name is what a
  // person writes in a section header.
  EXPECT_EQ(padFamilyName(PadFamily::Nintendo), "nintendo");
  EXPECT_EQ(padFamilyName(PadFamily::Sony), "sony");
  EXPECT_EQ(padFamilyName(PadFamily::Xbox), "xbox");
  EXPECT_EQ(padFamilyName(PadFamily::GameCube), "gamecube");
  EXPECT_EQ(padFamilyName(PadFamily::Standard), "standard");
  EXPECT_EQ(padFamilyName(PadFamily::Unknown), "unknown");
  EXPECT_FALSE(padFamilyFromName("dreamcast").has_value());
  EXPECT_FALSE(padFamilyFromName("").has_value());
}

// ---- the mapping -----------------------------------------------------------------------

TEST(PlayerPads, AGamepadMapsByPositionOnEveryFamily) {
  // The shipped [gamepad] section: south holds a, west b, start start, back select and the
  // d-pad the four directions; the east and north positions, the shoulders, the guide and
  // the stick clicks hold nothing. B is on the left and A on the right, as on the
  // console's own pad. The letters a pad prints are not read, so a pad that prints A at
  // the south (kAbxy), one that prints B there (kBayx), one that prints A at the south and
  // B at the west (kAxby) and one that prints nothing map the same.
  const PadConfig config = theDefault();
  for (const PadFamily family : padFamilies()) {
    for (const FaceLabels& labels : {kAbxy, kBayx, kAxby, kNoLabels}) {
      const GamepadMap map = resolve(config, family, labels);
      EXPECT_FALSE(map.unprintedLabel) << padFamilyName(family);
      EXPECT_EQ(map.port, PortChoice::Auto);
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::South), map)), "a") << padFamilyName(family);
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::West), map)), "b") << padFamilyName(family);
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::East), map)), "nothing") << padFamilyName(family);
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::North), map)), "nothing") << padFamilyName(family);
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::Start), map)), "start");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::Back), map)), "select");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::DpadUp), map)), "up");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::DpadDown), map)), "down");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::DpadLeft), map)), "left");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::DpadRight), map)), "right");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::LeftShoulder), map)), "nothing");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::RightShoulder), map)), "nothing");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::Guide), map)), "nothing");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::LeftStickClick), map)), "nothing");
      EXPECT_EQ(held(padFromGamepad(holding(PadButton::RightStickClick), map)), "nothing");
    }
  }
  EXPECT_EQ(held(padFromGamepad(PadInput{}, resolve(config, PadFamily::Standard, kAbxy))), "nothing")
      << "a pad holding nothing";
}

// A family's section naming the letters rather than the positions: `a = a` and `b = b`
// under `[gamepad xbox]`, laid over the shipped [gamepad] section.
PadConfig byLetters() {
  PadConfig config = parsed("[gamepad xbox]\na = a\nb = b\n");
  fillFrom(config, theDefault());
  return config;
}

TEST(PlayerPads, ALetterWordHoldsWhereverThePadPrintsThatLetter) {
  // On a pad printing A at the south and B at the east (kAbxy), `a = a` binds the south
  // and `b = b` the east; on one printing B at the south and A at the east (kBayx), the
  // other way round. The X and Y positions hold nothing, and what the section does not
  // name it takes from the plain section.
  const GamepadMap abxy = resolve(byLetters(), PadFamily::Xbox, kAbxy);
  EXPECT_FALSE(abxy.unprintedLabel);
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::South), abxy)), "a") << "the button printed A";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::East), abxy)), "b") << "the button printed B";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::West), abxy)), "nothing") << "the button printed X";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::North), abxy)), "nothing") << "the button printed Y";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::Start), abxy)), "start");
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::Back), abxy)), "select");
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::DpadLeft), abxy)), "left");
  PadInput triggers;
  triggers.move(PadAxis::LeftTrigger, 1.0f);
  triggers.move(PadAxis::RightTrigger, 1.0f);
  EXPECT_EQ(held(padFromGamepad(triggers, abxy)), "nothing") << "its triggers are bound to nothing";

  const GamepadMap bayx = resolve(byLetters(), PadFamily::Xbox, kBayx);
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::East), bayx)), "a") << "the button printed A";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::South), bayx)), "b") << "the button printed B";

  // Another family reads the plain section by position.
  const GamepadMap sony = resolve(byLetters(), PadFamily::Sony, kAbxy);
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::South), sony)), "a");
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::East), sony)), "nothing");
}

TEST(PlayerPads, ALabelWordOnAPadWithoutLabelsIsNothing) {
  const GamepadMap map = resolve(byLetters(), PadFamily::Xbox, kNoLabels);
  EXPECT_TRUE(map.unprintedLabel) << "the tool says so once rather than leaving them dead";
  for (const PadButton face :
       {PadButton::South, PadButton::East, PadButton::West, PadButton::North}) {
    EXPECT_EQ(held(padFromGamepad(holding(face), map)), "nothing");
  }
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::Start), map)), "start") << "the positions still hold";
}

TEST(PlayerPads, TheLeftStickPastTheThresholdIsADirection) {
  const GamepadMap map = resolve(theDefault(), PadFamily::Standard, kAbxy);
  PadInput input;
  input.move(PadAxis::LeftX, 0.51f);
  EXPECT_EQ(held(padFromGamepad(input, map)), "right");
  input.move(PadAxis::LeftX, 0.49f);
  EXPECT_EQ(held(padFromGamepad(input, map)), "nothing") << "short of the threshold";
  input.move(PadAxis::LeftX, -0.51f);
  EXPECT_EQ(held(padFromGamepad(input, map)), "left");

  // The two axes answer independently, and a stick adds to the d-pad rather than
  // replacing it.
  input.move(PadAxis::LeftY, -0.51f);
  EXPECT_EQ(held(padFromGamepad(input, map)), "up left") << "Y runs positive downward";
  input.move(PadAxis::LeftX, 0.0f);
  input.move(PadAxis::LeftY, 0.51f);
  PadInput both = input;
  both.press(PadButton::DpadRight, true);
  EXPECT_EQ(held(padFromGamepad(both, map)), "down right");
  // The right stick is bound to nothing in the shipped file.
  PadInput other;
  other.move(PadAxis::RightX, 1.0f);
  EXPECT_EQ(held(padFromGamepad(other, map)), "nothing");
}

// ---- the keyboard ----------------------------------------------------------------------

TEST(PlayerPads, TheKeyboardDefaultMapsTheConsolesPadByPosition) {
  // Z holds B and X holds A: B on the left and A on the right, as on the console's own
  // pad. Return is Start, Backspace is Select, the arrows the
  // directions. The reset chord's key, R, holds no button.
  const KeyboardMap map = defaultKeyboard();
  EXPECT_EQ(map.port, JoypadPort::One);
  const std::map<std::string, std::string> expected{
      {"z", "b"},   {"x", "a"},       {"return", "start"}, {"backspace", "select"},
      {"up", "up"}, {"down", "down"}, {"left", "left"},    {"right", "right"},
  };
  for (const auto& [name, button] : expected) {
    const KeyId key = keyNumbers().at(name);
    const KeyId one[1] = {key};
    EXPECT_EQ(held(padFromKeyboard(one, map)), button) << name;
  }
  const KeyId r[1] = {keyNumbers().at("r")};
  EXPECT_EQ(held(padFromKeyboard(r, map)), "nothing");
  EXPECT_EQ(held(padFromKeyboard({}, map)), "nothing") << "no key down";
}

TEST(PlayerPads, KeysHeldTogetherAreAllPressed) {
  const KeyboardMap map = defaultKeyboard();
  const KeyId down[3] = {keyNumbers().at("right"), keyNumbers().at("z"),
                         keyNumbers().at("return")};
  EXPECT_EQ(held(padFromKeyboard(down, map)), "b start right");
}

TEST(PlayerPads, TheKeyboardAndAPadShareAPort) {
  const KeyboardMap keys = defaultKeyboard();
  const GamepadMap pad = resolve(theDefault(), PadFamily::Standard, kAbxy);
  const KeyId down[1] = {keyNumbers().at("z")};
  const Joypad together =
      either(padFromKeyboard(down, keys), padFromGamepad(holding(PadButton::South), pad));
  EXPECT_EQ(held(together), "a b") << "a hand on each is one player";
  EXPECT_EQ(held(either(Joypad{}, Joypad{})), "nothing");
}

TEST(PlayerPads, AKeyHeldWithAModifierIsNotThatKey) {
  const KeyboardMap map = defaultKeyboard();
  // The keyboard's eight modifier keys, numbered past every key the mapping names.
  const KeyId modifiers[8] = {100, 101, 102, 103, 104, 105, 106, 107};
  const KeyId enter = keyNumbers().at("return");
  const KeyId alone[1] = {enter};
  EXPECT_EQ(held(padFromKeyboard(alone, map, modifiers)), "start");
  for (const KeyId modifier : modifiers) {
    const KeyId chord[2] = {modifier, enter};
    EXPECT_EQ(held(padFromKeyboard(chord, map, modifiers)), "nothing") << "modifier " << modifier;
    const KeyId beside[3] = {enter, keyNumbers().at("right"), modifier};
    EXPECT_EQ(held(padFromKeyboard(beside, map, modifiers)), "nothing") << "modifier " << modifier;
    // The form with no modifiers to name reads every key as itself.
    EXPECT_EQ(held(padFromKeyboard(chord, map)), "start") << "modifier " << modifier;
    EXPECT_EQ(held(padFromKeyboard(chord, map, {})), "start") << "modifier " << modifier;
  }

  // A modifier key the mapping gives to a button is that button and makes no chord.
  KeyboardMap shifted = map;
  shifted.keys[static_cast<std::size_t>(Button::Select)].assign(1u, modifiers[2]);
  const KeyId select[1] = {modifiers[2]};
  EXPECT_EQ(held(padFromKeyboard(select, shifted, modifiers)), "select");
  const KeyId both[2] = {modifiers[2], enter};
  EXPECT_EQ(held(padFromKeyboard(both, shifted, modifiers)), "select start");
  // Another modifier held beside them, one that is no button, is a chord again.
  const KeyId three[3] = {modifiers[2], enter, modifiers[5]};
  EXPECT_EQ(held(padFromKeyboard(three, shifted, modifiers)), "nothing");
}

// ---- the ports -------------------------------------------------------------------------

TEST(PlayerPads, ThePortsFillAsPadsArePluggedIn) {
  PortAssignment ports;
  EXPECT_EQ(ports.plug(10, PortChoice::Auto), JoypadPort::One);
  EXPECT_EQ(ports.plug(20, PortChoice::Auto), JoypadPort::Two);
  EXPECT_FALSE(ports.plug(30, PortChoice::Auto).has_value()) << "a third is left idle";
  EXPECT_EQ(ports.on(JoypadPort::One), 10);
  EXPECT_EQ(ports.on(JoypadPort::Two), 20);

  ports.unplug(20);
  EXPECT_FALSE(ports.on(JoypadPort::Two).has_value());
  EXPECT_EQ(ports.plug(30, PortChoice::Auto), JoypadPort::Two)
      << "the next takes the port that came free, not the one still held";
  EXPECT_EQ(ports.on(JoypadPort::One), 10);
  ports.unplug(40);
  EXPECT_EQ(ports.on(JoypadPort::One), 10) << "one that is not in does nothing";
}

TEST(PlayerPads, APinnedPortIsTakenBeforeAnAutoOne) {
  PortAssignment ports;
  EXPECT_EQ(ports.plug(10, PortChoice::Two), JoypadPort::Two) << "even as the first in";
  EXPECT_EQ(ports.plug(20, PortChoice::Auto), JoypadPort::One);
  EXPECT_FALSE(ports.plug(30, PortChoice::Two).has_value()) << "its port is taken";
  EXPECT_EQ(ports.plug(10, PortChoice::Two), JoypadPort::Two) << "one already in keeps its port";
  EXPECT_EQ(ports.plug(10, PortChoice::Auto), JoypadPort::Two) << "whatever it asks the second time";
}

// ---- the configuration -----------------------------------------------------------------

// What the file on disk says and what was built into the binary from it, compared: this
// is what says the build read the file it claims to have read, and would catch a stale
// copy, a truncated read or the wrong file entirely. The comparison is of content, with
// line endings set aside, because the endings belong to whoever checked the file out
// rather than to the file.
TEST(PlayerConfig, TheDefaultConfigParsesAndIsTheEmbeddedText) {
  const auto lines = [](std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
  };
  const std::string onDisk = [] {
    std::string text;
    std::ifstream in(NEASANT_DEFAULT_NESPAD, std::ios::binary);
    EXPECT_TRUE(in.good()) << "the shipped configuration is missing";
    text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text;
  }();
  EXPECT_FALSE(onDisk.empty());
  EXPECT_EQ(lines(onDisk), lines(std::string(kDefaultPadConfig)))
      << "the file and the built-in default say the same thing";
  std::string error;
  EXPECT_TRUE(parsePadConfig(onDisk, error).has_value()) << error;
  EXPECT_TRUE(parsePadConfig(kDefaultPadConfig, error).has_value()) << error;
}

TEST(PlayerConfig, TheShippedConfigIsPinnedKeyByKey) {
  // Every line of the shipped file, as the parse holds it: the keyboard on port 1 with
  // one key a button, the gamepad on auto with one position a button and two sources for
  // each direction, no family section, and the one chord.
  const PadConfig config = theDefault();
  EXPECT_TRUE(config.hasKeyboard);
  EXPECT_TRUE(config.hasGamepad);
  EXPECT_EQ(config.keyboard.port, PortChoice::One);
  const std::pair<Button, std::string> keys[] = {
      {Button::A, "x"},   {Button::B, "z"},       {Button::Select, "backspace"}, {Button::Start, "return"},
      {Button::Up, "up"}, {Button::Down, "down"}, {Button::Left, "left"},        {Button::Right, "right"},
  };
  for (const auto& [button, key] : keys) {
    const std::size_t at = static_cast<std::size_t>(button);
    EXPECT_TRUE(config.keyboard.given[at]) << buttonName(button);
    EXPECT_EQ(config.keyboard.keys[at], (std::vector<std::string>{key})) << buttonName(button);
  }
  EXPECT_EQ(config.gamepad.port, PortChoice::Auto);
  const std::pair<Button, std::vector<std::string>> sources[] = {
      {Button::A, {"south"}},
      {Button::B, {"west"}},
      {Button::Select, {"back"}},
      {Button::Start, {"start"}},
      {Button::Up, {"dpad up", "left stick up"}},
      {Button::Down, {"dpad down", "left stick down"}},
      {Button::Left, {"dpad left", "left stick left"}},
      {Button::Right, {"dpad right", "left stick right"}},
  };
  for (const auto& [button, named] : sources) {
    const std::size_t at = static_cast<std::size_t>(button);
    EXPECT_TRUE(config.gamepad.given[at]) << buttonName(button);
    EXPECT_EQ(namesOf(config.gamepad.sources[at]), named) << buttonName(button);
  }
  EXPECT_TRUE(config.families.empty());
  EXPECT_TRUE(config.hotkeys.resetGiven);
  EXPECT_EQ(config.hotkeys.reset, (std::vector<ChordName>{ChordName{.modifiers = kModifierCmdOrCtrl, .key = "r"}}));
}

TEST(PlayerConfig, AConfigReadsSectionsCommentsAndLists) {
  const PadConfig config = parsed(
      "# a comment\n"
      "\n"
      "[GamePad]          # read in any case\n"
      "port = AUTO\n"
      "b = South\n"
      "a = east\n"
      "start = start\n"
      "select = back\n"
      "up = dpad up,  left  stick  up\n"
      "down = dpad down\n"
      "left = dpad left\n"
      "right = dpad right\n");
  EXPECT_TRUE(config.hasGamepad);
  EXPECT_FALSE(config.hasKeyboard);
  const GamepadMap map = resolve(config, PadFamily::Standard, kAbxy);
  EXPECT_EQ(map.port, PortChoice::Auto);
  EXPECT_EQ(map.sourcesFor(Button::Up).size(), 2u) << "a comma-separated list, spaces collapsed";
  PadInput stick;
  stick.move(PadAxis::LeftY, -1.0f);
  EXPECT_EQ(held(padFromGamepad(stick, map)), "up");
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::South), map)), "b");
}

TEST(PlayerConfig, AFamilySectionOverridesKeyByKey) {
  PadConfig config = parsed(
      "[gamepad sony]\n"
      "port = 2\n"
      "b = east\n");
  fillFrom(config, theDefault());

  const GamepadMap sony = resolve(config, PadFamily::Sony, kAbxy);
  EXPECT_EQ(sony.port, PortChoice::Two);
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::East), sony)), "b") << "east now holds B";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::West), sony)), "nothing")
      << "b was replaced, not added to";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::South), sony)), "a") << "a stands from the section above";
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::Start), sony)), "start") << "every other key stands";

  const GamepadMap xbox = resolve(config, PadFamily::Xbox, kAbxy);
  EXPECT_EQ(xbox.port, PortChoice::Auto);
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::West), xbox)), "b") << "untouched by it";
}

TEST(PlayerConfig, AConfigOmittingASectionTakesTheDefaults) {
  PadConfig config = parsed("[gamepad sony]\nport = 2\n");
  EXPECT_FALSE(config.hasKeyboard);
  EXPECT_FALSE(config.hasGamepad);
  fillFrom(config, theDefault());
  EXPECT_TRUE(config.hasKeyboard);
  EXPECT_TRUE(config.hasGamepad);

  const GamepadMap map = resolve(config, PadFamily::Sony, kAbxy);
  EXPECT_EQ(map.port, PortChoice::Two);
  EXPECT_EQ(held(padFromGamepad(holding(PadButton::South), map)), "a");
  std::string error;
  const std::optional<KeyboardMap> keys = resolveKeyboard(config, numberFor, error);
  ASSERT_TRUE(keys.has_value()) << error;
  const KeyId one[1] = {keyNumbers().at("z")};
  EXPECT_EQ(held(padFromKeyboard(one, *keys)), "b");
  EXPECT_EQ(config.hotkeys.reset, theDefault().hotkeys.reset);
}

TEST(PlayerConfig, AConfigRefusesWhatItCannotRead) {
  const std::string whole =
      "[gamepad]\nport = auto\nb = south\na = east\nstart = start\nselect = back\n"
      "up = dpad up\ndown = dpad down\nleft = dpad left\nright = dpad right\n";

  EXPECT_NE(refusal("[mouse]\n").find("not a section"), std::string::npos);
  EXPECT_NE(refusal("[gamepad dreamcast]\n").find("not a pad family"), std::string::npos);
  EXPECT_NE(refusal(whole + "trigger = south\n").find("not a button of the machine"),
            std::string::npos);
  EXPECT_NE(refusal(whole + "y = north\n").find("`y` is not a button of the machine"),
            std::string::npos) << "the machine has eight";
  EXPECT_NE(refusal(whole + "b = east\n").find("given twice"), std::string::npos);
  EXPECT_NE(refusal("[gamepad]\nb =\n").find("given nothing"), std::string::npos);
  EXPECT_NE(refusal("[gamepad]\nb = elbow\n").find("not a place on a pad"), std::string::npos);
  EXPECT_NE(refusal("[gamepad]\nport = 3\n").find("not a port"), std::string::npos);
  EXPECT_NE(refusal("[keyboard]\nport = auto\n").find("never auto"), std::string::npos);
  EXPECT_NE(refusal("[hotkeys]\nquit = escape\n").find("`quit` is not a hotkey; the one is `reset`"),
            std::string::npos);
  EXPECT_NE(refusal("[hotkeys]\npause = cmdorctrl+p\n").find("`pause` is not a hotkey; the one is `reset`"),
            std::string::npos);
  EXPECT_NE(refusal("[hotkeys]\nreset =\n").find("given nothing"), std::string::npos);
  EXPECT_NE(refusal("[hotkeys]\nreset = f5\nreset = f6\n").find("`reset` is given twice"), std::string::npos);
  EXPECT_NE(refusal("[hotkeys]\nreset = f5,\n").find("empty key"), std::string::npos);
  EXPECT_EQ(refusal("[gamepad]\nb = south\n"), "`[gamepad]` does not say what holds a")
      << "a plain section is the whole mapping, not a patch";
  EXPECT_EQ(refusal("[keyboard]\nport = 1\nb = z\na = x\n"), "`[keyboard]` does not say what holds select");
  EXPECT_NE(refusal(whole + whole).find("`[gamepad]` is given twice"), std::string::npos);
  EXPECT_NE(refusal("b = south\n").find("before any section"), std::string::npos);
  EXPECT_NE(refusal("[gamepad]\nnonsense\n").find("`[section]` header or `key = value`"),
            std::string::npos);
  EXPECT_EQ(refusal("[mouse]\n").find("line 1"), 0u) << "the error names the line";
  EXPECT_EQ(refusal(whole + "b = east\n").find("line 11"), 0u);

  const std::string pinned =
      "[keyboard]\nport = 2\nb = z\na = x\nstart = return\nselect = backspace\n"
      "up = up\ndown = down\nleft = left\nright = right\n"
      "[gamepad sony]\nport = 2\n";
  EXPECT_NE(refusal(pinned).find("both pinned to port 2"), std::string::npos);
  EXPECT_NE(refusal("[gamepad sony]\nport = 1\n[gamepad xbox]\nport = 1\n").find("both pinned to port 1"),
            std::string::npos);
}

TEST(PlayerConfig, AKeyTheKeyboardDoesNotHaveIsRefusedWhenItIsResolved) {
  PadConfig config = parsed(
      "[keyboard]\nport = 1\nb = nonesuch\na = x\nstart = return\nselect = backspace\n"
      "up = up\ndown = down\nleft = left\nright = right\n");
  fillFrom(config, theDefault());
  std::string error;
  EXPECT_FALSE(resolveKeyboard(config, numberFor, error).has_value());
  EXPECT_EQ(error, "`nonesuch` is not a key this keyboard has");
}

// ---- the hotkey ------------------------------------------------------------------------

TEST(PlayerConfig, TheShippedResetChordIsCommandOnAMacAndControlElsewhereAndNeverBoth) {
  std::string error;
  const std::optional<KeyboardMap> keys = resolveKeyboard(theDefault(), numberFor, error);
  ASSERT_TRUE(keys.has_value()) << error;
  const KeyId r = keyNumbers().at("r");

  const std::optional<HotkeyMap> mac =
      resolveHotkeys(theDefault(), *keys, KeyboardKind::Mac, numberFor, error);
  ASSERT_TRUE(mac.has_value()) << error;
  const std::vector<Chord> command = {Chord{.modifiers = kModifierCmd, .key = r}};
  EXPECT_EQ(mac->reset, command);
  EXPECT_TRUE(pressed(mac->reset, r, kModifierCmd));
  EXPECT_FALSE(pressed(mac->reset, r, kModifierCtrl)) << "Control and R is not a Mac's reset";

  const std::optional<HotkeyMap> other =
      resolveHotkeys(theDefault(), *keys, KeyboardKind::Other, numberFor, error);
  ASSERT_TRUE(other.has_value()) << error;
  const std::vector<Chord> control = {Chord{.modifiers = kModifierCtrl, .key = r}};
  EXPECT_EQ(other->reset, control);
  EXPECT_TRUE(pressed(other->reset, r, kModifierCtrl));
  EXPECT_FALSE(pressed(other->reset, r, kModifierCmd)) << "nor the Windows key and R anyone else's";
}

TEST(PlayerConfig, CmdOrCtrlKeepsTheModifiersWrittenBesideIt) {
  PadConfig config = parsed("[hotkeys]\nreset = shift+CmdOrCtrl+r, cmd+f9\n");
  fillFrom(config, theDefault());
  std::string error;
  const std::optional<KeyboardMap> keys = resolveKeyboard(config, numberFor, error);
  ASSERT_TRUE(keys.has_value()) << error;
  const std::optional<HotkeyMap> other =
      resolveHotkeys(config, *keys, KeyboardKind::Other, numberFor, error);
  ASSERT_TRUE(other.has_value()) << error;
  const std::vector<Chord> resolved = {
      Chord{.modifiers = static_cast<std::uint8_t>(kModifierShift | kModifierCtrl),
            .key = keyNumbers().at("r")},
      Chord{.modifiers = kModifierCmd, .key = keyNumbers().at("f9")}};  // a plain `cmd` stays Command
  EXPECT_EQ(other->reset, resolved);
}

TEST(PlayerConfig, AChordIsPressedByExactlyItsModifiers) {
  const KeyId r = keyNumbers().at("r");
  const std::vector<Chord> chords = {Chord{.modifiers = kModifierCmd, .key = r},
                                     Chord{.modifiers = kModifierCtrl, .key = r}};
  EXPECT_TRUE(pressed(chords, r, kModifierCmd));
  EXPECT_TRUE(pressed(chords, r, kModifierCtrl));
  EXPECT_FALSE(pressed(chords, r, 0u)) << "the key alone is not the chord";
  EXPECT_FALSE(pressed(chords, r, static_cast<std::uint8_t>(kModifierCmd | kModifierShift)))
      << "nor is the chord with another modifier held";
  EXPECT_FALSE(pressed(chords, keyNumbers().at("z"), kModifierCmd)) << "nor another key";
  EXPECT_FALSE(pressed({}, r, kModifierCmd)) << "no chord at all";
}

TEST(PlayerConfig, AChordReadsItsModifiersInAnyCaseAndOrder) {
  const PadConfig config = parsed("[hotkeys]\nreset = Shift + CTRL+f9, f10, alt+cmd+r\n");
  const std::vector<ChordName> read = {
      ChordName{.modifiers = static_cast<std::uint8_t>(kModifierShift | kModifierCtrl), .key = "f9"},
      ChordName{.modifiers = 0u, .key = "f10"},
      ChordName{.modifiers = static_cast<std::uint8_t>(kModifierAlt | kModifierCmd), .key = "r"}};
  EXPECT_EQ(config.hotkeys.reset, read);

  // A word that is not a modifier begins the key's name, so a key named with a `+` of
  // its own still reads, and a modifier nobody has is a key nobody has.
  const PadConfig keypad = parsed("[hotkeys]\nreset = ctrl+keypad +\n");
  const std::vector<ChordName> plus = {ChordName{.modifiers = kModifierCtrl, .key = "keypad +"}};
  EXPECT_EQ(keypad.hotkeys.reset, plus);
  EXPECT_EQ(parsed("[hotkeys]\nreset = hyper+r\n").hotkeys.reset[0].key, "hyper+r");
}

TEST(PlayerConfig, AHotkeyAFileDoesNotNameComesFromTheDefault) {
  // A file with an empty section carries no chord, and still has a reset button once
  // filled; one that names the key has its own, and as many as it lists.
  PadConfig silent = parsed("[hotkeys]\n");
  EXPECT_TRUE(silent.hotkeys.reset.empty());
  EXPECT_FALSE(silent.hotkeys.resetGiven);
  fillFrom(silent, theDefault());
  EXPECT_EQ(silent.hotkeys.reset, theDefault().hotkeys.reset);
  EXPECT_EQ(silent.hotkeys.reset.size(), 1u);
  EXPECT_TRUE(silent.hotkeys.resetGiven);

  PadConfig named = parsed("[HotKeys]\nReset = f9, cmd+f10\n");
  fillFrom(named, theDefault());
  const std::vector<ChordName> own = {ChordName{.modifiers = 0u, .key = "f9"},
                                      ChordName{.modifiers = kModifierCmd, .key = "f10"}};
  EXPECT_EQ(named.hotkeys.reset, own);
}

TEST(PlayerConfig, AHotkeyIsRefusedWhenTheKeyboardDoesNotHaveItOrAButtonAlreadyDoes) {
  PadConfig unknown = parsed("[hotkeys]\nreset = cmd+nonesuch\n");
  fillFrom(unknown, theDefault());
  std::string error;
  const std::optional<KeyboardMap> keys = resolveKeyboard(unknown, numberFor, error);
  ASSERT_TRUE(keys.has_value()) << error;
  EXPECT_FALSE(resolveHotkeys(unknown, *keys, KeyboardKind::Mac, numberFor, error).has_value());
  EXPECT_EQ(error, "`nonesuch` is not a key this keyboard has");

  // `z` holds B in the shipped keyboard section; alone, one press would do both. Inside a
  // chord it is a different press, and stands.
  PadConfig shared = parsed("[hotkeys]\nreset = z\n");
  fillFrom(shared, theDefault());
  error.clear();
  EXPECT_FALSE(resolveHotkeys(shared, *keys, KeyboardKind::Mac, numberFor, error).has_value());
  EXPECT_EQ(error, "`z` is the reset hotkey and holds b as well; give `reset` a chord or another key under `[hotkeys]`");

  PadConfig chorded = parsed("[hotkeys]\nreset = ctrl+z\n");
  fillFrom(chorded, theDefault());
  EXPECT_TRUE(resolveHotkeys(chorded, *keys, KeyboardKind::Mac, numberFor, error).has_value()) << error;
}

TEST(PlayerConfig, AKeyUnderHotkeysThatIsNotResetIsRefusedNamingIt) {
  const std::string error = refusal("[hotkeys]\nreset = f9\nstop = f10\n");
  EXPECT_EQ(error, "line 3: `stop` is not a hotkey; the one is `reset`");
}

TEST(PlayerConfig, ThisKeyboardIsThePlatforms) {
#if defined(__APPLE__)
  EXPECT_EQ(thisKeyboard(), KeyboardKind::Mac);
#else
  EXPECT_EQ(thisKeyboard(), KeyboardKind::Other);
#endif
}

}  // namespace neasant::player
