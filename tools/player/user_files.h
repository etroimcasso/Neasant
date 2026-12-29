#pragma once

// Where the player keeps a person's files: the controller mappings they write and the
// save a cartridge with a battery writes for itself. The platform names the directory
// (SDL_GetPrefPath, SDL_filesystem.h), the run asks it once and hands the answer here,
// and the store does the rest: it names files under its root, refuses a name that could
// land outside it, and writes a file whole or not at all, so a file holds either the
// bytes it held before or the bytes being written and never half of either.
//
// The store opens no device and reads no environment. The machine says when a
// cartridge's save has changed and hands over the bytes (SaveObserver, nes.h); where
// they are kept, and whether they are written at all, is decided here.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "neasant/nes/nes.h"

namespace neasant::player {

// The layout every file the player keeps lives in, relative to the root:
//
//   config/input/   the mappings a person writes; default.nespad here is the mapping
//                   the player runs with when it is handed no --config
//   saves/          <cartridge>.sav, a cartridge's battery-backed save, the file
//                   other emulators read and write for the same cartridge
//
// Each directory is made by the first write into it, not by starting the player.
inline constexpr const char* kConfigInputDir = "config/input";
inline constexpr const char* kSavesDir = "saves";

// The file a person's own mapping goes in for the player to find with no --config.
inline constexpr const char* kDefaultPadConfigName = "config/input/default.nespad";

// The extension a cartridge's save takes: what FCEUX, Mesen and Nestopia read and write
// for the same cartridge, so a save made here opens there.
inline constexpr const char* kSaveExtension = ".sav";

class UserFiles {
 public:
  // Rooted at a directory handed in. Constructing a store makes no directory, the root
  // included, and touches no disk.
  explicit UserFiles(std::filesystem::path root) : root_(std::move(root)) {}

  [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }

  // Where `name` lands: the root with the name under it. A name is a relative path
  // under the root; an empty name, one that begins at a root, carries a drive or a
  // backslash, or climbs with `..` throws std::invalid_argument naming the name and
  // why, so no file this store writes can land outside root(). Touches no disk.
  [[nodiscard]] std::filesystem::path pathFor(const std::string& name) const;

  // Writes `bytes` to `name`, whole or not at all: the bytes go to a sibling file,
  // `<name>.writing`, which is closed and then renamed over the target, so a reader
  // sees one version or the other and a run that dies mid-write leaves what was there.
  // Directories on the way are made. Throws std::invalid_argument for a name pathFor
  // refuses and std::runtime_error, naming the path, when the disk refuses; a sibling
  // the rename left behind is removed.
  void write(const std::string& name, std::span<const std::uint8_t> bytes) const;

  // The bytes of `name`, or nothing when there is no such file.
  [[nodiscard]] std::optional<std::vector<std::uint8_t>> read(const std::string& name) const;

  // Whether `name` is a regular file.
  [[nodiscard]] bool exists(const std::string& name) const;

  // Removes `name`, answering whether there was a file to remove.
  bool remove(const std::string& name) const;

  // The two directories of the layout, named without being made.
  [[nodiscard]] std::filesystem::path configInput() const { return pathFor(kConfigInputDir); }
  [[nodiscard]] std::filesystem::path saves() const { return pathFor(kSavesDir); }

  // The name a cartridge's save takes: the image's own file name with `.sav` for its
  // extension, under the save directory, `game.nes` becoming `saves/game.sav`. Only the
  // file name is taken, so where the image was opened from never reaches the store and
  // an image named through any path keeps its save in the one place.
  [[nodiscard]] static std::string saveNameFor(const std::filesystem::path& image);

 private:
  std::filesystem::path root_;
};

// Which mapping the player runs with, in the order a person expects: what they named
// with --config, else `config/input/default.nespad` in their store, else the one built
// in. `flag` is --config's value, empty when it was not given; `files` is the store, or
// null when the platform would not say where a person's files go. Answers the path to
// read, or empty for the built-in text.
[[nodiscard]] std::string chooseConfigPath(const std::string& flag, const UserFiles* files);

// How often a run hands a changed save to the disk, in nanoseconds of wall time: once a
// second. A cartridge whose save moves every frame, as the Namco 163's sound does in the
// chip RAM its battery keeps, is written once a second rather than sixty times.
inline constexpr std::uint64_t kSaveFlushIntervalNs = 1'000'000'000u;

// A cartridge's save kept in the store as the file other emulators read: the machine's
// save observer. The machine says the save changed and hands over the bytes; this holds
// the latest of them and writes them where they belong when the run flushes it, and that
// is the whole of what either side knows about the other.
class CartridgeSave final : public SaveObserver {
 public:
  // What loading found, which the run says once at start.
  enum class Load : std::uint8_t {
    NoFile,     // nothing kept yet: the cartridge boots on its power-on RAM
    Loaded,     // the file went into the save
    WrongSize,  // a file is there and is not the size this cartridge declares
  };

  CartridgeSave(UserFiles files, std::string name)
      : files_(std::move(files)), name_(std::move(name)) {}

  // Puts a kept save into `save` before the machine runs, when there is one and it is
  // exactly as large as the cartridge declares; `found` and `kept` carry the file's
  // size and the cartridge's for the report. A file of another size is left as it is
  // and `save` untouched: the cartridge boots on what it had, and nothing of a
  // person's is overwritten on a guess. A file loaded is what the file holds, so a
  // report of those bytes writes nothing back.
  Load loadInto(std::vector<std::uint8_t>& save, std::size_t& found, std::size_t& kept);

  // The machine's report (SaveObserver, nes.h). Holds the bytes for the next flush,
  // each report replacing the one before; touches no disk. An empty report holds
  // nothing.
  void changed(std::span<const std::uint8_t> save) override;

  // Writes the held bytes when they differ from what was last written or loaded, and
  // nothing when they do not or when nothing is held. The run calls it every
  // kSaveFlushIntervalNs, before a reset and at its close. A disk that refuses is kept
  // here rather than thrown: the call is made between two runs of the machine, and a
  // person mid-game is told once that their save is not reaching the disk rather than
  // dropped out of the run. error() carries the first refusal.
  void flush();

  // Whether anything has been written to the file this run.
  [[nodiscard]] bool wrote() const noexcept { return wrote_; }

  // The first refusal the disk gave, or empty when it has given none.
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

  [[nodiscard]] const std::string& name() const noexcept { return name_; }

 private:
  UserFiles files_;
  std::string name_;
  std::vector<std::uint8_t> held_;  // the latest report, waiting for the next flush
  std::vector<std::uint8_t> last_;  // what the file holds, as far as this run knows
  std::string error_;               // the first refusal the disk gave
  bool wrote_ = false;
};

}  // namespace neasant::player
