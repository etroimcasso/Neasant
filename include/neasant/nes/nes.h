#pragma once

// The NES as a machine around the 6502: the master clock and its budget, the bus as the
// console decodes it, the 2 KB of work RAM, the open bus, the PPU with its ports, its
// memories, its frame, its picture and its NMI output, the APU's frame counter, status
// register, five channels and mixer with the samples a host drains, the two controller
// ports with the pads plugged into them, the DMA unit on the CPU's RDY line, and the
// cartridge on its board behind the pins, which sees every cycle's address, data and
// R/W whatever the console decodes it to. The machine is built as an NES or a Famicom,
// which decides whether the board's sound reaches the output and which filters follow
// the DACs.
//
// A machine is built from one config value and is at power-on from then: the CPU's
// reset sequence is pending, every RAM holds the seed, and the first seven cycles run
// the sequence to the reset vector. step() runs one machine cycle; run() spends a
// master-cycle budget in whole machine cycles and carries the overshoot, so run(a) then
// run(b) lands where run(a + b) does. One machine cycle is one CPU cycle, twelve master
// cycles: the PPU runs every dot whose master cycle falls inside it, one every four,
// the cycle's one bus access lands after the dots that fall before M2 rises, the APU
// ticks and its output moves on a cycle, the board's level mixed in on a Famicom, and the
// CPU samples the PPU's NMI output and the IRQ line, the APU's output or the board's, as
// the cycle ends. The access is the CPU's, the OAM DMA unit's get or put while a transfer
// holds the bus, or the DMC's sample fetch.
//
// The whole mutable machine is one state value: state() answers it by reference,
// restore() replaces it, and a machine is copied whole. The image, the region, the
// console and the alignment are the machine's fixed identity and are not in the state. A
// host that wants to see the bus rather than the state sets a bus observer, told every
// access as it settles; a host keeping a save sets a save observer, told when the
// cartridge's battery-backed PRG RAM has changed; a host that wants the picture sets a
// frame observer, handed each picture the PPU finishes. All three are the host's objects,
// outside the state. The sound leaves as frames, one sample of the console's one output
// each, which a host drains with takeFrames(); they are output and outside the state too.

#include "neasant/apu/apu.h"
#include "neasant/cpu/cpu6502.h"
#include "neasant/nes/board.h"
#include "neasant/nes/cartridge.h"
#include "neasant/nes/clock.h"
#include "neasant/nes/video_frame.h"
#include "neasant/ppu/ppu.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace neasant {

// How a machine is built. Every field has a default; the image is copied in, so the
// span need not outlive the call. Construction throws std::invalid_argument, naming
// what is supported instead, for a region other than NTSC, an alignment above 3, an
// apuPhase above 1, an audioRate above the CPU clock, and for everything makeCartridge
// and boardFor refuse.
struct NesConfig {
  std::span<const std::uint8_t> rom{};  // an iNES or NES 2.0 image, header included
  Region region = Region::Ntsc;         // NTSC; PAL and Dendy are refused
  // Which console the machine is: an NES, whose connector carries no audio from the
  // cartridge, or a Famicom, whose connector mixes the cartridge's sound into the
  // console's output (Console in clock.h). Under Nes a board's sound never reaches the
  // output and the output stage is the NES's two filters; under Famicom the board's level
  // is added to the mixer's every cycle and the stage is the Famicom's one high-pass
  // (apuFilter in apu.h). The console also decides the PPU's reset line: an NES drives
  // it at power-on and at reset, opening the PPU's warm-up window, and a Famicom drives
  // it at neither (Nes::Nes and Nes::reset). The header's console type says nothing about
  // it: an NES 2.0
  // header names the NES and the Famicom with one value, so a Vs. System or PlayChoice
  // image is refused as before and the field is the host's statement about the console
  // the cartridge is in, which decides the same cartridge's sound on the two.
  Console console = Console::Nes;
  // The master cycles from the start of the first CPU cycle to the PPU's first dot, 0
  // to 3, which the hardware settles by chance at power-on (NESdev wiki, "PPU frame
  // timing", CPU-PPU Clock Alignment); every later dot is four master cycles on.
  std::uint8_t alignment = 0;
  // Which half of the APU cycle the first CPU cycle falls in, 0 a get and 1 a put,
  // which the hardware settles by chance at power-on (NESdev wiki, "DMA", Summary and
  // Cadence).
  std::uint8_t apuPhase = 0;
  // Whether the PPU's vertical-blank flag is set at power-on, which the hardware
  // settles by chance, the flag often found set (NESdev wiki, "PPU power up state",
  // Initial Register Values and the note on the VBL flag); clear by default.
  bool vblankAtPowerOn = false;
  // Master cycles a bit of the PPU's I/O bus keeps the value an access drove onto it
  // before it decays to zero; 0 keeps it for ever. The hardware's time is 3 to 30 ms,
  // shorter as the PPU warms (NESdev wiki, "PPU registers", MMIO registers); the default
  // is the result lidnariq's ppudecay test program reports on its author's NTSC NES at
  // power-on, $A00 counts of 15 CPU cycles, 38 400 CPU cycles (its source and its
  // author's description).
  std::uint32_t ppuOpenBusDecay = 460800;
  // Master cycles a row of the PPU's OAM keeps its bytes after the chip last accessed it
  // before they decay to zero; 0 keeps them for ever. The hardware's time is at least a
  // vertical blank, about 1.3 ms, "but not much longer", and varies with the console and
  // its temperature (NESdev wiki, "PPU OAM", Dynamic RAM decay), so none is the default.
  std::uint32_t ppuOamDecay = 0;
  // The constant the CPU's ANE and LXA OR into the accumulator, which the hardware leaves
  // to the chip and its conditions (64doc, "6510/8502 Undocumented Commands"; No More
  // Secrets, "'Magic Constant' group"). The default is the 2A03's measured value: blargg's
  // instr_test-v5 expects LXA #imm to leave its operand in A and X, which only $FF gives
  // (its 03-immediate source: the checksum for ATX #n is TAX's).
  std::uint8_t unstableConstant = 0xFF;
  // The rate the console's output is converted to, in samples a second; 0 produces no
  // samples. Each sample is the output band-limited to half this rate, 16 samples behind
  // the machine, and the samples come at exactly this rate against the master clock
  // (apuSample in apu.h); takeFrames() drains them.
  std::uint32_t audioRate = 48000;
  // The pattern every RAM is filled with at power-on, repeated from its start; empty
  // fills with $00. The hardware leaves RAM unreliable at power-on (NESdev wiki, "CPU
  // power up state", RAM contents) and the PPU's memories unspecified (NESdev wiki,
  // "PPU power up state"). A palette entry keeps six bits of its byte.
  std::span<const std::uint8_t> ramSeed{};
  // Overrides on the header, each taken when set (CartridgeOverrides in cartridge.h).
  std::optional<std::uint16_t> mapper{};
  std::optional<std::uint8_t> submapper{};
  std::optional<Mirroring> mirroring{};
  // 0 for none; on mapper 19 the RAM beside the chip's 128 bytes, which the cartridge carries
  // whatever the value; on mappers 80, 207 and 82 the chip's own 128 or 5 120 bytes, which the
  // cartridge carries unless a value names otherwise, a value other than the chip's being
  // refused
  std::optional<std::size_t> prgRamBytes{};
  std::optional<std::size_t> chrRamBytes{};  // 0 for none
  std::optional<bool> battery{};
  // The DIP switches of a board that has them (NES-EVENT: four, bit 0 switch A to bit 3
  // switch D, a set bit a closed switch); empty takes the board's own setting, the
  // tournament's on NES-EVENT (nes_event.h). A value on a board without switches is
  // refused.
  std::optional<std::uint8_t> dipSwitches{};
};

// A standard controller's eight buttons, in the order the pad shifts them out on its
// port's data line (NESdev wiki, "Standard controller", Report). The set is the
// controller's, so it is fixed: a controller with other buttons is a different
// controller, not a longer list.
enum class Button : std::uint8_t { A, B, Select, Start, Up, Down, Left, Right };
inline constexpr std::size_t kButtonCount = 8;

// Every button, in that order, for a caller walking the set.
[[nodiscard]] std::span<const Button> buttons() noexcept;

// What a button is called, "a", "select", "left", or an empty view for a value past
// the last button; and the button a name stands for, or nothing for a word that names
// none, read in any case. This is the one place the eight are spelled: a tool that
// reads a button out of a file and a host that prints one both ask here, so no two of
// them can disagree.
[[nodiscard]] std::string_view buttonName(Button button) noexcept;
[[nodiscard]] std::optional<Button> buttonFromName(std::string_view name) noexcept;

// A standard controller's eight buttons as a value: true is pressed. A pad is presented
// to the machine with Nes::setJoypad and held in its state; the program reads it
// through its port's register one button a read, after strobing the ports (NESdev
// wiki, "Controller reading"). A pad with nothing pressed is not an empty port:
// setJoypad takes an optional, and nothing at all is a socket with no controller in
// it, which a program can tell apart from this.
struct Joypad {
  bool a = false;
  bool b = false;
  bool select = false;
  bool start = false;
  bool up = false;
  bool down = false;
  bool left = false;
  bool right = false;

  // One button by name, read and written, so a caller working from the Button set
  // does not repeat the eight fields to reach them.
  [[nodiscard]] bool holds(Button button) const noexcept;
  void hold(Button button, bool pressed) noexcept;

  // The eight bits the pad shifts out: bit 0 is A, the first bit on the line, up to
  // bit 7 for Right. A set bit is a pressed button, which is how the port reads it
  // (NESdev wiki, "Controller reading", $4016 / $4017 Read).
  [[nodiscard]] std::uint8_t bits() const noexcept;

  [[nodiscard]] bool operator==(const Joypad&) const noexcept = default;
};

// The two controller ports on the console's front.
enum class JoypadPort : std::uint8_t { One, Two };

// Who made a bus access. The CPU drives the bus on every cycle of its own, the cycles
// it is halted on included; the OAM DMA unit makes its gets and puts while the CPU is
// held off the bus (NESdev wiki, "DMA", Behavior). DmcDma is the DMC's sample fetch,
// one get a byte (NESdev wiki, "DMA", DMC DMA).
enum class AccessSource : std::uint8_t { Cpu, OamDma, DmcDma };

// One access as the machine made it: the address driven, the byte that crossed the bus
// (what the bus answered for a read, what the source drove for a write), which way it
// went, what the cycle was for as the CPU core drives it (CycleKind, cpu6502.h), and
// who made it. The DMA unit's accesses are plain data reads and writes; a read the
// halted CPU repeats carries CycleKind::Halted.
struct BusAccess {
  std::uint16_t address = 0;
  std::uint8_t value = 0;
  bool write = false;
  CycleKind kind = CycleKind::DataRead;
  AccessSource source = AccessSource::Cpu;
  [[nodiscard]] bool operator==(const BusAccess&) const noexcept = default;
};

// What a machine tells about every access it makes, one each machine cycle. The 6502
// drives the bus on every cycle, so the accesses from one opcode fetch to the next are
// that instruction's cycles, together with any an OAM DMA transfer or a DMC fetch puts
// among them: the reads the halted CPU repeats, of kind CycleKind::Halted, the OAM
// unit's gets and puts, of source AccessSource::OamDma, and the DMC's gets, of source
// AccessSource::DmcDma. From the stream a host derives which addresses were read and
// written, in what order, with what byte, and by whom.
class BusObserver {
 public:
  virtual ~BusObserver() = default;

  // An access that crossed the bus, after its value is settled: a register's read side
  // effect has happened when the read is told. Inside the report state() holds the
  // memories and the registers as the access left them and the CPU as the cycle began.
  // The report is made inside the machine cycle, between the access and the dots that
  // follow it, so it does not throw: a throw would leave the cycle half run.
  virtual void access(const BusAccess& access) = 0;
};

// What a machine tells about the cartridge's battery-backed PRG RAM, the save: that it
// has changed, and what it holds now. The machine says when and hands over the bytes;
// where a save is kept, and whether it is written at all, is the host's.
class SaveObserver {
 public:
  virtual ~SaveObserver() = default;

  // The save differs from the bytes the machine last handed a save observer, or from the
  // save as the machine was built when none has been handed yet, and `save` is the whole
  // of it as it now stands, the size the cartridge declares. Told at the end of the
  // machine cycle in which a frame ended, however many stores the frame made, and once
  // by a restore() that leaves the save other than as last handed; not at all while the
  // bytes are as last handed. The span is the machine's own storage and is valid for
  // the call.
  //
  // A report arrives from inside step() or run(), after the cycle has closed and with
  // state() coherent at its end, or from inside restore(), with the state in place. It
  // may throw: the call returns through the throw with the machine so, and the report
  // is not made again. A run() interrupted this way has accounted for its whole
  // budget, so the next run() spends the remainder before its own and run(a) then
  // run(b) still lands where run(a + b) does.
  virtual void changed(std::span<const std::uint8_t> save) = 0;
};

// Where the OAM DMA unit is in a transfer (NESdev wiki, "DMA", Behavior and OAM DMA).
enum class DmaStage : std::uint8_t {
  Idle,  // no transfer
  Halt,  // a write to $4014 landed: RDY is held low until a read cycle halts the CPU
  Get,   // the next get cycle reads a byte of the page; a put cycle before it is an alignment cycle
  Put,   // this cycle writes the byte read to $2004
};

// Where the DMA unit is in a DMC sample fetch (NESdev wiki, "DMA", DMC DMA).
enum class DmcStage : std::uint8_t {
  Idle,   // no fetch
  Halt,   // the fetch is taken: the unit waits out a load's delay, then holds RDY low until a read cycle halts the CPU
  Dummy,  // the cycle after the halt cycle: the unit makes no access
  Get,    // the next get cycle reads the sample byte; a put cycle before it is an alignment cycle
};

// The DMA unit's state: the OAM transfer and the DMC fetch it carries, over one RDY line.
struct Dma {
  // The page a transfer copies from: the byte most recently written to $4014 (NESdev
  // wiki, "DMA", OAM DMA).
  std::uint8_t page = 0;
  DmaStage stage = DmaStage::Idle;
  std::uint8_t index = 0;  // the byte of the page the next get reads
  std::uint8_t byte = 0;   // the byte the last get read, carried to its put
  // The DMC fetch the unit is carrying out, taken from the APU's reader in the cycle after
  // it asked, and where the unit is in it. The fetch's get takes precedence over the OAM
  // unit's and pauses the transfer (NESdev wiki, "DMA", DMC DMA during OAM DMA).
  DmcFetch dmc = DmcFetch::None;
  DmcStage dmcStage = DmcStage::Idle;
  // Cycles before a load's halt is attempted: the get cycle of the second APU cycle after
  // the $4015 write, two cycles on from the get cycle after the write and three from a
  // put (NESdev wiki, "DMA", DMC DMA).
  std::uint8_t dmcDelay = 0;
  [[nodiscard]] bool operator==(const Dma&) const noexcept = default;
};

// The whole mutable machine as a value: snapshot by copy, restore by assignment. The
// image, the region, the console and the alignment are fixed identity and live in the
// machine, so restore() replaces everything here and keeps the cartridge in place.
struct NesState {
  Cpu6502State cpu{};
  // The 2 KB of work RAM at $0000-$07FF, repeated through $1FFF.
  std::array<std::uint8_t, 2048> ram{};
  // The last byte the CPU's data bus carried, which a read nothing drives answers
  // (NESdev wiki, "Open bus behavior", CPU open bus).
  std::uint8_t mdr = 0;
  std::uint64_t master = 0;  // the free-running master-cycle counter
  // The master-cycle point the calls so far have accounted for: run() moves it on by
  // its budget as the call begins and step() by the twelve master cycles it ran. master
  // - consumed is the overshoot the next run() is credited; inside a run(), and after
  // one a save report threw out of, consumed stands ahead of master by what the budget
  // still owes.
  std::uint64_t consumed = 0;
  // The master cycle the PPU's next dot falls on: the alignment at power-on, then four
  // more for every dot (NESdev wiki, "PPU frame timing", CPU-PPU Clock Alignment: the
  // PPU divides the master clock by four, and a CPU cycle begins 0 to 3 master cycles
  // before its nearest following dot).
  std::uint64_t dotClock = 0;
  // Which half of the APU cycle the next machine cycle is, 0 a get and 1 a put; it
  // toggles every machine cycle (NESdev wiki, "DMA", Cadence).
  std::uint8_t apuPhase = 0;
  // The APU: its frame counter, its length counters, its channels, its status, its IRQ
  // line, its output stage and its output's place in the sample under way.
  ApuState apu{};
  PpuState ppu{};
  // The cartridge's PRG RAM and CHR RAM, each sized at construction from the header or
  // the config and never resized; the PRG RAM is the save when the cartridge has a
  // battery.
  std::vector<std::uint8_t> prgRam{};
  std::vector<std::uint8_t> chrRam{};
  Board board{};  // the board's own state
  std::array<std::optional<Joypad>, 2> pads{};  // what is plugged into each port
  // $4016 bit 0 as last written: the controllers' strobe line (NESdev wiki, "Controller
  // reading", $4016 Write). While it is high each pad's shift register fills from the
  // buttons held, and the write that drops it leaves the buttons held at that moment.
  bool strobe = false;
  // Per port, the pad's shift register: bit 0 is the bit a read of the port's register
  // answers, and each clock of the port moves the next bit down and a 1 in at the top,
  // so from the ninth read on the pad answers 1 (NESdev wiki, "Standard controller",
  // Report and Hardware; "Controller reading", Clock timing). An empty socket's register
  // holds 0.
  std::array<std::uint8_t, 2> shift{};
  // Per port, whether its clock line is low: a read of the port's register was the
  // previous cycle's access. The line is low through a read of the register and stays
  // low across adjacent cycles that read it again, so one contiguous run of reads is
  // one clock; it rises, and the pad shifts, on the first access that is not such a
  // read (NESdev wiki, "Controller reading", Clock timing; "DMA", Register conflicts).
  std::array<bool, 2> clockLow{};
  Dma dma{};
  [[nodiscard]] bool operator==(const NesState&) const noexcept = default;
};

class Nes {
 public:
  // Builds the machine at power-on: the CPU with its reset sequence pending, every RAM
  // holding the seed, the APU at its power-on state (ApuState's defaults), the open bus
  // zero, the PPU with its registers at their power-on values, its
  // vertical-blank flag as the config says, its counter at the first dot and, on an NES,
  // its warm-up window open, a Famicom's PPU taking register writes from the first cycle
  // (NESdev wiki, "PPU power up state"; "Errata", Reset), the ports empty with their
  // registers clear, the DMA unit idle, no observer set, no frame queued, the picture's
  // storage allocated, and the master counter at zero. The first seven cycles run the
  // reset sequence to the reset vector. Throws std::invalid_argument as NesConfig says. A
  // machine is copied and moved whole: the state, the image, the board, the observer
  // pointers, the picture's storage and the frames not yet drained go with it.
  explicit Nes(NesConfig config);

  // The whole machine as a value. state() answers the machine's own state without
  // copying it, coherent between calls at any cycle, mid-instruction included.
  // restore() replaces the mutable machine and resumes exactly there, keeping the
  // image, the region, the console, the alignment and the observers. It throws
  // std::invalid_argument, and leaves the machine as it was, for a state whose PRG RAM
  // or CHR RAM is another size than this machine's or whose board is another kind:
  // those are the cartridge's, fixed for the machine's life, so such a state is a
  // snapshot of another cartridge. A restore discards the frames not yet drained and
  // drops the picture in progress, and one that leaves the save other than as the save
  // observer last received it is reported to that observer, with the state in place.
  [[nodiscard]] const NesState& state() const noexcept { return state_; }
  void restore(const NesState& state);

  // The console's reset line, pulled and let go. On an NES it resets the CPU and the PPU
  // together, as a front-loading console's does; on a Famicom it resets the CPU alone,
  // and the PPU and the picture in progress run on untouched (NESdev wiki, "PPU power up
  // state": "On top-loaders (Famicom, NES-101), only the CPU is reset"). The
  // CPU's reset sequence is pending again and runs on the next cycles, keeping A, X, Y
  // and every flag but I, and a jammed core is released (NESdev wiki, "CPU power up
  // state", CPU). A transfer or a fetch the DMA unit has under way ends there and the CPU
  // is released (NESdev wiki, "CPU pinout", /RST). The APU is as apuReset leaves it:
  // every channel disabled with its counter at 0, the DMC's sample stopped with its
  // level's low bit kept, the frame interrupt flag clear, the triangle at its first step,
  // the sequence restarting in the mode last written. On an NES the PPU is as ppuReset
  // leaves it: its counter back at the top of the picture and its warm-up window open,
  // its flag, its address and its memories kept. Work RAM, PRG RAM, CHR RAM, the open
  // bus, the strobe, the shift registers, the pads, the DMA page, the master counters
  // and the observers keep what they hold, and the output keeps its place in the sample
  // under way; the frames not yet drained are discarded, and on an NES the picture in
  // progress is dropped. Call it between step() and run() calls.
  void reset();

  // The region the machine was built for, the console it is, the CPU-PPU alignment it was
  // built with, the I/O bus decay it was built with, in master cycles, the constant its
  // CPU's ANE and LXA OR into the accumulator, and the output rate it was built with, all
  // fixed for its life like the image.
  [[nodiscard]] Region region() const noexcept { return region_; }
  [[nodiscard]] Console console() const noexcept { return console_; }
  [[nodiscard]] std::uint8_t alignment() const noexcept { return alignment_; }
  [[nodiscard]] std::uint32_t ppuOpenBusDecay() const noexcept { return ppuOpenBusDecay_; }
  [[nodiscard]] std::uint32_t ppuOamDecay() const noexcept { return ppuOamDecay_; }
  [[nodiscard]] std::uint8_t unstableConstant() const noexcept { return cpu_.unstableConstant(); }
  [[nodiscard]] std::uint32_t audioRate() const noexcept { return audioRate_; }

  // Runs one machine cycle, one CPU cycle, and returns its master cycles, twelve: the PPU
  // runs the dots that fall inside the cycle, one bus access lands among them, the APU
  // ticks and its output moves on a cycle, the board's level mixed in on a Famicom,
  // queueing a frame when one completes, and the CPU samples the PPU's NMI output and the
  // IRQ line, the APU's output or the board's, as the cycle ends. The access is the CPU's;
  // while the DMA unit holds the bus it is the OAM transfer's get or put or the DMC's
  // fetch, and on the unit's halt, dummy and alignment cycles the halted CPU repeats its
  // read. A jammed core repeats its idle read. A fresh machine's first seven cycles are
  // the reset sequence. The overshoot run() carries is unchanged. A cycle in which the
  // picture's vertical blank begins is followed by the frame observer's report and a cycle
  // that ends a frame by the save observer's; either may throw (FrameObserver,
  // SaveObserver) after the cycle and its twelve master cycles are accounted for.
  std::uint64_t step();

  // Runs whole machine cycles until the machine stands at least `budget` master cycles
  // past the point the previous call reported, and returns the master cycles the
  // machine advanced in this call. A budget that ends inside a machine cycle finishes
  // the cycle; the overshoot is credited to the next call, so run(a) then run(b) lands
  // where run(a + b) does, and run(0) runs nothing. The budget is accounted for as the
  // call begins: a frame observer's or a save observer's report made inside the call may
  // throw (FrameObserver, SaveObserver), and the cycles not yet run are then owed to the
  // next call, which spends them first.
  std::uint64_t run(std::uint64_t budget);

  // The controller in a port: a pad, or nothing, which is how the machine starts. The
  // pad is part of the state: a snapshot carries it and restore() puts it back. The
  // program sees a change when the port's register next fills from the buttons: at every
  // write to $4016 but one that leaves the strobe low, and at every read and every clock
  // of the port while the strobe is high.
  void setJoypad(JoypadPort port, std::optional<Joypad> pad) noexcept;
  [[nodiscard]] const std::optional<Joypad>& joypad(JoypadPort port) const noexcept;

  // The observer told every access the machine makes (BusObserver, above), or none,
  // which is how the machine starts. It is the host's object and outlives every step
  // it is set for; it is not part of the state, so a snapshot does not carry it,
  // restore() leaves it in place and a copied machine points at the same one. With
  // none set an access costs one test, and the machine runs exactly as it does with
  // one.
  void setObserver(BusObserver* observer) noexcept { observer_ = observer; }
  [[nodiscard]] BusObserver* observer() const noexcept { return observer_; }

  // The observer told that the save has changed (SaveObserver, above), or none, which
  // is how the machine starts; the host's object on the bus observer's terms. The
  // bytes a report is measured against are the save as the machine was built, until a
  // report hands the save over, whichever observer received it; so an observer set
  // after the program has run is told, at the next frame's end, of everything stored
  // since the last report, or since power-on when none has been made. With none set the
  // save is never compared, and a cartridge without a battery never reports.
  void setSaveObserver(SaveObserver* observer) noexcept { saveObserver_ = observer; }
  [[nodiscard]] SaveObserver* saveObserver() const noexcept { return saveObserver_; }

  // The observer handed every picture the PPU finishes (FrameObserver, video_frame.h),
  // or none, which is how the machine starts; the host's object on the bus observer's
  // terms: not part of the state, kept by restore(), pointed at by a copy. The chip
  // stores a dot's value only while one is set, and resolves every dot and runs exactly
  // the same with none. A picture is handed over whole or not at all: one every dot of
  // which was resolved while an observer was set, with no restore() or reset() inside
  // it. Every call here drops the picture in progress, with the same pointer or another,
  // null included, so the first report after a call is the first picture begun after
  // it, as it is after a restore() or a reset(); a picture begins on dot 4 of scanline 0.
  void setFrameObserver(FrameObserver* observer) noexcept;
  [[nodiscard]] FrameObserver* frameObserver() const noexcept { return frameObserver_; }

  // The save's size: the PRG RAM's on a cartridge with a battery, 0 on one without. A
  // save observer is handed this many bytes.
  [[nodiscard]] std::size_t saveDataSize() const noexcept;

  // The frames the APU has produced since the last drain, oldest first, leaving none
  // queued. One frame is one sample of the console's one output: the mixer's level
  // through the console's output filters, resting at 0 and within -32 768 and 32 767,
  // band-limited to half the config's audioRate and 16 frames behind the machine (apuMix,
  // apuFilter and apuSample in apu.h), 798 or 799 of them in the 357 368 master cycles of
  // one picture at 48 000 Hz.
  // A machine queues frames as its cycles run, so a caller drains periodically to bound
  // the queue. Frames are output, not state: a snapshot does not carry them, and
  // restore() and reset() discard any that are pending. A machine built with an
  // audioRate of 0 produces none.
  [[nodiscard]] std::vector<std::int16_t> takeFrames();

  // The frames produced since the last drain, into the caller's own storage, and how
  // many were written. Frames past the end of `into` stay queued for the next drain, and
  // nothing is allocated, so a host draining on a callback that must not allocate uses
  // this form.
  [[nodiscard]] std::size_t takeFrames(std::span<std::int16_t> into) noexcept;

 private:
  // The CPU's view of the console: the two members the core's bus concept names, each
  // one access on the machine's bus made in the CPU's name.
  struct Bus {
    Nes& m;
    std::uint8_t read(std::uint16_t address, CycleKind kind) {
      return m.busRead(address, kind, AccessSource::Cpu);
    }
    void write(std::uint16_t address, std::uint8_t value, CycleKind kind) {
      m.busWrite(address, value, kind, AccessSource::Cpu);
    }
  };

  // What an address reaches, as the console decodes it (NESdev wiki, "CPU memory map";
  // "2A03", 2A03 register map). Every read and every write resolves through decode()
  // and nothing else.
  enum class Target : std::uint8_t {
    WorkRam,    // $0000-$1FFF
    Ppu,        // $2000-$3FFF, the eight ports repeating every eight bytes
    Apu,        // $4000-$4013
    OamDma,     // $4014
    ApuStatus,  // $4015
    JoypadOne,  // $4016: the strobe on a write, port one on a read
    JoypadTwo,  // $4017: the frame counter on a write, port two on a read
    Unused,     // $4018-$401F, nothing on a retail console
    Cartridge,  // $4020-$FFFF, the board's
  };
  [[nodiscard]] static Target decode(std::uint16_t address) noexcept;

  // One access each way, made by `source`. Every read but $4015's, and every write,
  // leaves its byte on the open bus. Every access moves the controller ports' clock
  // lines first and is told to the bus observer last. Every access is presented to the
  // board, the console's own addresses included.
  std::uint8_t busRead(std::uint16_t address, CycleKind kind, AccessSource source);
  void busWrite(std::uint16_t address, std::uint8_t value, CycleKind kind, AccessSource source);
  // Tells the bus observer one access, when one is set.
  void observe(std::uint16_t address, std::uint8_t value, bool write, CycleKind kind,
               AccessSource source);

  // The controller ports' clock lines for one access: `reading` is the port whose
  // register the access reads, if any. That port's line falls or stays low; every
  // other port's line rises if it was low, which clocks its pad.
  void clockJoypads(std::optional<std::size_t> reading) noexcept;
  // One clock of a port's pad: the register shifts, or fills from the buttons while the
  // strobe is high.
  void clockJoypad(std::size_t port) noexcept;
  // Fills a port's register from its pad's buttons, or with 0 for an empty socket.
  void fillJoypad(std::size_t port) noexcept;
  // The bit a read of a port's register answers on its first data line.
  [[nodiscard]] std::uint8_t joypadBit(std::size_t port) noexcept;

  // One machine cycle: the dots that fall before M2 rises, the cycle's one bus access,
  // the dots that fall after, the APU's tick and its output's cycle, the NMI and IRQ
  // lines, then the counters. A dot that begins a picture marks it whole or not by
  // whether a frame observer is set. Answers the vertical blank's dot or the frame's end
  // when one of its dots was that, else none; the three dots of a cycle hold at most one.
  PpuDotEvent machineCycle();
  // The cycle's one bus access: the DMC's fetch on its get cycle, else the OAM DMA
  // unit's get or put while a transfer holds the bus, else the CPU's, held when a unit
  // halts or holds it.
  void busCycle();
  // The CPU's cycle on the bus, halted or not.
  void cpuCycle();

  // The reports a cycle's dot owes: the picture's after the vertical blank's dot, the
  // save's after the frame's end.
  void report(PpuDotEvent event);
  // Hands the frame observer the picture, when one is set and the picture is whole; a
  // throw out of the report leaves the picture reported. Made after the cycle in which
  // the vertical blank began.
  void reportPicture();
  // Tells the save observer the save, when one is set and the save differs from the
  // bytes it last received, and keeps those bytes as what it received. Made after a
  // cycle that ended a frame and by restore().
  void reportSave();

  // The chip's inputs as this machine supplies them: its board and cartridge, its CHR
  // RAM, the I/O bus decay in whole dots, and the picture's storage while a frame
  // observer is set.
  [[nodiscard]] PpuInputs ppuInputs() noexcept;
  // The master cycle of the dot under way that this cycle's access falls on, 0 to 3.
  [[nodiscard]] std::uint8_t accessCycle() const noexcept;

  NesState state_;
  Cpu6502 cpu_;
  Cartridge cartridge_;
  Region region_;
  Console console_;
  std::uint8_t alignment_;
  std::uint32_t ppuOpenBusDecay_;
  std::uint32_t ppuOamDecay_;
  std::uint32_t audioRate_;
  // Whether the board pulls every undriven data line low (boardPullsDataLinesDown), asked once
  // at construction: a read nothing drives then answers 0 in place of `state_.mdr`, on the
  // cartridge space and on the 2A03's own undriven bits alike.
  bool dataLinesPulledDown_ = false;
  BusObserver* observer_ = nullptr;
  SaveObserver* saveObserver_ = nullptr;
  FrameObserver* frameObserver_ = nullptr;
  // The picture's storage, kPictureDots values the chip writes as it resolves each dot
  // while a frame observer is set: output, not part of the state, sized at construction
  // and never resized; a copy of the machine copies it.
  std::vector<std::uint16_t> picture_ = std::vector<std::uint16_t>(kPictureDots);
  // Whether the picture in progress is whole so far: true from its first dot resolved
  // with a frame observer set, false after setFrameObserver(), restore() or reset(). Not
  // part of the state.
  bool pictureWhole_ = false;
  // The save as the save observer last received it: the seed at construction, then
  // what each report hands over. Sized with the PRG RAM on a cartridge with a battery,
  // empty on one without; the host's view of the save, not part of the state.
  std::vector<std::uint8_t> saveReference_;
  // The frames produced and not yet drained, oldest first: output, not part of the
  // state. The queue grows as frames are produced and keeps its storage across a drain.
  std::vector<std::int16_t> frames_;
  // Whether the cycle under way is reading $2002, which the dots that tick after the
  // read are told. Meaningful inside one machineCycle call and not part of the state.
  bool statusRead_ = false;
};

}  // namespace neasant
