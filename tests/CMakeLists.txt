# The suite. GoogleTest is fetched at a pinned release; nothing else is vendored.
include(FetchContent)

FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.18.0
  GIT_SHALLOW    TRUE
)
# Keep gtest's own settings from bleeding into the parent cache.
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

# Every test executable is built the same way: linked against the library and
# gtest_main, compiled under the library's warning flags, and registered test by
# test when the suite runs. A library of the tools' that calls into the core is
# named after LINK, so it is linked ahead of the core and the core is named once.
function(neasant_add_test target)
  cmake_parse_arguments(ARG "" "" "LINK" ${ARGN})
  add_executable(${target} ${ARG_UNPARSED_ARGUMENTS})
  target_link_libraries(${target} PRIVATE ${ARG_LINK} neasant::neasant GTest::gtest_main)
  target_compile_options(${target} PRIVATE ${NEASANT_WARNING_FLAGS})
  if(MSVC)
    # The tests read their environment through std::getenv, which MSVC's runtime marks
    # as unsafe in favour of its own _dupenv_s.
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  endif()
  gtest_discover_tests(${target} DISCOVERY_MODE PRE_TEST)
endfunction()

# One test executable per area of the library, so a failure names the area it is
# in.

# The library's version string.
neasant_add_test(version_test version_test.cpp)

# The 6502 core: its state value, bus concept, cycle stepping, power-on and reset
# sequence, and RDY halt.
neasant_add_test(cpu_state_test cpu/state_test.cpp)

# The 6502 core against the SingleStepTests nes6502 vector set, one test per opcode
# file, and the vector reader. An empty NEASANT_NES6502_VECTORS skips each opcode
# with the variable named.
neasant_add_test(cpu_vectors_test cpu/vectors_test.cpp cpu/vector_harness.cpp)
target_compile_definitions(cpu_vectors_test PRIVATE
  NEASANT_NES6502_VECTORS="${NEASANT_NES6502_VECTORS}")

# The 6502 core's addressing modes and control-flow sequences, one instruction at a
# time: cycle counts, every bus access with its kind, and the results. The recording
# bus is the vector harness's.
neasant_add_test(cpu_modes_test cpu/modes_test.cpp cpu/vector_harness.cpp)

# The 6502 core's official operations: the value each leaves and the flags it sets,
# checked against the programming manual's worked examples. The recording bus is the
# vector harness's.
neasant_add_test(cpu_operations_test cpu/operations_test.cpp cpu/vector_harness.cpp)

# The 6502 core's interrupt lines and its halt: when an NMI edge or an IRQ level is taken,
# the poll's timing, the vector a sequence takes when an NMI arrives inside it, and the DMA
# units' hold on the CPU through the RDY line. The recording bus is the vector harness's.
neasant_add_test(cpu_lines_test cpu/lines_test.cpp cpu/vector_harness.cpp)

# The 6502 core's unofficial opcodes: the combined operations' results and flags, the
# stores whose value passes through the high byte of their address, and the halt a JAM
# opcode brings. The recording bus is the vector harness's.
neasant_add_test(cpu_unofficial_test cpu/unofficial_test.cpp cpu/vector_harness.cpp)

# The cartridge as a value: the two header formats byte by byte, the image sliced and
# the overrides applied, the refusals, and NROM answering on the CPU and PPU pins.
neasant_add_test(nes_cartridge_test nes/cartridge_test.cpp)

# UxROM, mapper 2, on the pins: boardFor's acceptance of every shape and its refusals by
# message, the bank select register at power-on and under a write anywhere in $8000-$FFFF,
# the register holding the bits the ROM has banks for, the bus conflict's AND under
# submappers 0 and 2 and its absence under 1, the last bank fixed, the PRG RAM window and
# the open bus below it, CHR RAM and ROM, the CIRAM lines under each mirroring; on the
# machine a program switching banks through the register, a snapshot carrying it and a
# reset keeping it; and the 240p Test Suite booted to its credits screen, its register,
# its two ports, its palette and its text tilemap read out of the state, and the suite's
# BNROM build drawing the screen its UxROM build draws. The clone's UxROM build registers
# and skips, having no source. NEASANT_NES_TEST_ROMS
# as the CPU programs' test takes it; NEASANT_240P_SUITE_DIR with NEASANT_REQUIRE_240P_SUITE
# on the same terms. The harness and the authored-image helpers are the machine tests'.
neasant_add_test(nes_uxrom_test nes/uxrom_test.cpp nes/rom_harness.cpp)
target_compile_definitions(nes_uxrom_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}"
  NEASANT_240P_SUITE_DIR="${NEASANT_240P_SUITE_DIR}")

# MMC1, mapper 1, on the pins: boardFor's acceptance of every shape and its refusals by
# message, the serial port's five writes and the register bits 14-13 of the address
# select, the bit 7 reset, the write ignored on the cycle after a write, the PRG bank
# modes, the CHR modes and the bits the CHR has, the arrangement on the CIRAM lines, the
# PRG RAM window under both enables and the SNROM enable following PPU A12, SUROM's
# outer bank and SOROM's, SXROM's and SZROM's RAM banks, the submapper in the cartridge
# value, single-screen refused on the fixed boards, the IRQ query; on the machine a
# program loading the registers, a read-modify-write landing one bit, the board seeing
# a cycle below the cartridge, the save under the enable, a snapshot and a reset;
# Bregalad's mmc1_a12 program with its enable following the chip's fetches and
# Cadaver's scroll demo on one bank, parked in its wait for the NMI the PPU's warm-up
# window withholds, both from NEASANT_NES_TEST_ROMS on the CPU programs' terms. The
# harness and the authored-image helpers are the machine tests'.
neasant_add_test(nes_mmc1_test nes/mmc1_test.cpp nes/rom_harness.cpp)
target_compile_definitions(nes_mmc1_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# CNROM, mapper 3, on the pins: boardFor's acceptance of every shape and its refusals by
# message, mapper 185 and the chip-select submappers refused by name, the latch at
# power-on and under a write anywhere in $8000-$FFFF, the bits it keeps for 8 to 128 KB
# of CHR ROM, the bus conflict's AND under submappers 0 and 2 and its absence under 1,
# 16 KB of PRG ROM repeated, the CHR banks on the PPU pins with the ROM unwritable, the
# PRG RAM window nobody's but on Namco's 2 KB board, the CIRAM lines under each
# mirroring, the IRQ query; on the machine a program selecting banks through ROM bytes
# holding their numbers and reading them through $2007, the open bus the undecoded
# window answers, a snapshot and a reset. The authored-image helpers are the machine
# tests'.
neasant_add_test(nes_cnrom_test nes/cnrom_test.cpp)

# MMC3, mapper 4, on the pins: boardFor's acceptance of every shape and its refusals by
# message, the MC-ACC and T9552 submappers refused by name, the bank select and bank data
# ports loading each register with the bits it keeps, the two PRG windows swapped by the
# mode bit over the two fixed banks, the CHR halves swapped by the inversion bit over ROM
# and over RAM, the PRG RAM window under the protect register's enable and
# write-protection bits, the CIRAM lines following the nametable register and the pad
# under submapper 2, the A12 filter counting CPU cycles low on the pins, the counter
# reloading, counting down and raising the output under both revisions, the reload flag's
# block after a reload, the output held until acknowledged; on the machine a program
# banking through the windows, the interrupt reaching the CPU through $2006, the counter
# clocked once a line by the sprite fetches, a snapshot and a reset keeping the pending
# interrupt; and blargg's eighteen MMC3 programs, each under the submapper its revision
# names, the memory reports caught on the bus and the 2005 suite's read from the screen,
# with two run under the other revision for the failure they report. NEASANT_NES_TEST_ROMS
# and NEASANT_REQUIRE_NES_TEST_ROMS as the CPU programs' test takes them. The harness and
# the authored-image helpers are the machine tests'.
neasant_add_test(nes_mmc3_test nes/mmc3_test.cpp nes/rom_harness.cpp)
target_compile_definitions(nes_mmc3_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The MMC3's wirings on the pins and on the machine: TxSROM, mapper 118, bit 7 of each
# CHR bank register driving CIRAM A10 for the nametable in its slot with the register at
# $A000 bypassed and the arrangement named from the four slots; TQROM, mapper 119, bit 6
# of each register selecting the 8 KB of CHR RAM over the ROM for its slot and the
# parser carrying that RAM for an iNES header; the four-screen boards answering every
# nametable from the board's own 4 KB, seeded with every RAM and carried in the value;
# the MMC6 under submapper 1, its kilobyte at $7000-$7FFF enabled by bit 5 of the bank
# select and gated in two halves by the protect register's four bits, its counter the
# alternate revision's, with blargg's 6-MMC6 program passing under it; boardFor's
# acceptance of each shape and its refusals by message, the mapper-255 message naming
# the two new mappers, and a mirroring of Other refused on every board; on the machine a
# program reaching four nametables, TxSROM's nametables following the bank registers,
# TQROM's RAM taking the data port's writes, an MMC6 cartridge's save in its kilobyte,
# and the config's overrides building each wiring as the player's switches do.
# NEASANT_NES_TEST_ROMS and NEASANT_REQUIRE_NES_TEST_ROMS as the CPU programs' test takes
# them. The harness and the authored-image helpers are the machine tests'.
neasant_add_test(nes_mmc3_boards_test nes/mmc3_boards_test.cpp nes/rom_harness.cpp)
target_compile_definitions(nes_mmc3_boards_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# AxROM, mapper 7, on the pins: boardFor's acceptance of every shape and its refusals by
# message, the register at power-on and under a write anywhere in $8000-$FFFF, the 32 KB
# bank's bits for 32 to 256 KB of PRG ROM and bit 4 as the nametable page on the CIRAM
# lines, the bus conflict's AND under submapper 2 and its absence under 0 and 1, the
# AND over the bank in effect, the CHR RAM on the PPU pins, the PRG RAM window nobody's,
# the arrangement answered from the register with the header's bit ignored, the IRQ
# query, the library's shapes; on the machine a program switching banks and the page
# through the register from every bank, the page reaching the nametables through the
# data port, the open bus the undecoded window answers, a snapshot and a reset. The
# authored-image helpers are the machine tests'.
neasant_add_test(nes_axrom_test nes/axrom_test.cpp)

# MMC2, mapper 9, and MMC4, mapper 10, on the pins: boardFor's acceptance of every shape
# and its refusals by message, the registers at power-on and loaded from their ranges
# with $8000-$9FFF reaching none, the switched PRG bank over the fixed banks with the
# register's bits kept and the ROM wrapped, the four CHR registers selecting 4 KB banks
# under the two latches, a read of a trigger address answering the old bank's byte and
# then moving its latch, the MMC2's latch 0 on one address a bank and the MMC4's on the
# whole range, an address alone, a write and a nametable address moving nothing, the
# mirroring register on the CIRAM lines with the header's bit ignored, the PRG RAM
# window nobody's on the MMC2 and decoded on the MMC4, the IRQ query, the library's
# shapes; on the machine a program loading the registers and moving a latch through the
# data port, the trigger tile drawn from the old bank and the tile after it from the new
# on the MMC2's top row alone and on the MMC4's every row, a sprite's fetch moving
# latch 1, the empty slots' fetches under 8x16 sprites moving it at a line's end, the
# MMC4's save, a snapshot and a reset. The harness and the authored-image helpers are
# the machine tests'.
neasant_add_test(nes_mmc2_test nes/mmc2_test.cpp nes/rom_harness.cpp)

# The four discrete latches, Color Dreams (mapper 11), CPROM (13), BNROM (34) and GxROM
# (66), on the pins: boardFor's acceptance of every shape and its refusals by message,
# NINA-001 refused by its CHR size and its submapper, each register at power-on and
# under a write anywhere in $8000-$FFFF with the bits each field keeps and the banks the
# ROMs have, the bus conflict's AND by submapper on Color Dreams and always on the other
# three, the AND over the bank in effect, the CHR ROM banks and CPROM's fixed and banked
# pages of CHR RAM on the PPU pins, the PRG RAM window nobody's, the arrangement from
# the solder pad or CPROM's vertical wiring on the CIRAM lines, the IRQ query, the
# library's shapes; on the machine a program on each board switching its banks and
# reading them through the bus and the data port, the open bus the undecoded window
# answers, a snapshot and a reset on each. The authored-image helpers are the machine
# tests'.
neasant_add_test(nes_discrete_test nes/discrete_test.cpp)

# NES-EVENT, mapper 105, on the pins: boardFor's acceptance of the cartridge's shape and
# its refusals by message, the DIP switches refused above four bits and on every other
# board, the MMC1's serial port loading the four registers with the bit 7 reset and the
# write ignored on the cycle after a write, the first chip's first 32 KB locked at
# power-on with the MMC1's PRG A14 still reaching both chips, the lock opened by a rise
# of the board's bit 4, bit 3 selecting the second chip under the MMC1's modes or a
# 32 KB bank of the first chip by bits 2-1, the CHR RAM unbanked, the PRG RAM window
# under bit 4 of the PRG bank register alone, the timer counting every CPU cycle while
# bit 4 is clear and held at zero while it is set, the IRQ raised at the switches'
# value and held until the bit is set, the lines following PPU A12 in 4 KB CHR mode,
# the arrangement on the CIRAM lines, the value; on the machine a program unlocking and
# banking through the port with the timer's count pinned to the cycle, the timer's
# interrupt reaching the CPU and acknowledged by its handler, the switches from the
# config and refused on another board, a snapshot and a reset. The authored-image
# helpers are the machine tests'.
neasant_add_test(nes_nes_event_test nes/nes_event_test.cpp)

# The console as a config value and the seam a board's sound enters the output by: the
# field and its default, the console read back and standing outside the state, the stage
# it selects and nothing else of the machine changed by it; every board's audio level 0;
# the mixer with a negative term down to a sample's least and the term in a sample under
# the Famicom's stage; the Famicom's one high-pass driven a cycle at a time from rest, its
# step, a standing level settling, a fall, the answer held within a sample, reset keeping
# it; on the machine an idle Famicom's silence, a step through the one filter, the stage in
# a snapshot, across a reset, at a rate of 0, and two machines run differently equal. The
# authored-image helpers are the machine tests'.
neasant_add_test(nes_console_test nes/console_test.cpp)

# The MMC5 on the pins and on the machine: every shape boardFor accepts and each refusal by
# message, the chip's power-on state, the four PRG modes over the ROM and the RAM pages with
# the RAM/ROM bit, the four RAM configurations, the protect pair, the four CHR modes with the
# ten-bit registers' bit sources and $5130, the sprites' set and the background's by the
# sprite size, the rendering bits and the set written last, the nametable mapping with the
# fill tile and colour and the extended RAM in its four modes on both buses, the multiplier,
# the status register's read and write, the unmapped addresses, the scanline detector on
# authored reads (three matching nametable reads and the next, the counter and the target,
# the first detection's acknowledgement, the idle cycles, the console's own writes and reads,
# the 241st detection, the reads that do not count, the fetch count naming the sprites'
# reads), the board as a value; on the machine a program banking through the windows and
# reading CHR through the data port, the detector following the chip's lines dot by dot, the
# scanline interrupt reaching the CPU and acknowledged, the vector fetch ending the frame,
# 8x16 sprites drawn from their own banks, snapshot and reset; the iNES RAM default from the
# battery bit; the MMC5 CHR bank test driven through the pad and read from the nametable,
# Quietust's ExRAM program running its raster code from the chip's RAM with its bars, and
# the first bank test skipping for want of a source.
neasant_add_test(nes_mmc5_test nes/mmc5_test.cpp nes/rom_harness.cpp)
target_compile_definitions(nes_mmc5_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The MMC5's picture and sound side on the pins and on the machine: the three split
# registers, the extended attributes' latch, palette and 4 KB bank under $5130 with fill
# mode and the sprite window kept apart, the vertical split's columns by side and
# threshold, its line counter loaded each frame and wrapping, its bank, the split off under
# modes 2 and 3, the mask and outside a frame, the split and the extended attributes sharing
# the RAM; on the machine the extended attributes drawing each tile from its own bank and
# palette, the left and right splits drawn from the chip's RAM under the console's
# horizontal scroll; the sound registers, the length counters and envelopes at the chip's
# 7424-cycle clock, the timers stepping the sequencers with no period silencing them, the
# status byte, the PCM level in write mode with a $00 raising the interrupt, read mode
# taking the level from the bytes read below $C000, the level as the pulse curve and the
# PCM step reversed; on a Famicom the PCM step and a pulse entering the output and on an
# NES not, read mode's interrupt reaching the CPU, two machines agreeing and a snapshot
# carrying the split and the sound.
neasant_add_test(nes_mmc5_picture_test nes/mmc5_picture_test.cpp nes/rom_harness.cpp)

# The Sunsoft boards on the pins and on the machine: the FME-7's acceptance of every shape
# and its refusals by message, its power-on state, the command port and the parameter port,
# the eight CHR banks, the three PRG windows under the fixed last bank, command $8 mapping
# ROM, a RAM page or open bus at $6000 with the enable read by the RAM's chip, the
# arrangement on the CIRAM lines, the 16-bit counter stepping every CPU cycle while enabled
# and the IRQ raised on its wrap and held until a control write, the select port reaching the
# 5B alone; the 5B's sixteen registers through the two ports under the select's disable bits,
# the tones flipping every sixteenth cycle times their period with 0 as 1, the noise register
# shifting every thirty-second cycle times its period, the envelope stepping at its period
# through every shape and reset by a shape write, the mixer register gating tone and noise,
# the logarithmic DAC over the three channels, nothing halting a generator and the FME-7
# carrying none; the Sunsoft-3's refusals, shapes and power-on state, its registers by
# address bits 14-12 under bit 11, the counter loaded high then low and counting under bit 4,
# its wrap raising the IRQ, pausing the counter and acknowledged by a write with bit 11 clear,
# the arrangement; the Sunsoft-4's refusals with submapper 1 named, its shapes and power-on
# state, the four CHR banks and the PRG bank with its RAM enable, the two nametable ROM banks
# standing in for CIRAM under $E000 bit 4, the arrangement; each board as a value; on the
# machine the FME-7's and the Sunsoft-3's interrupts reaching the CPU and acknowledged by
# their handlers, the Sunsoft-4 drawing its nametables from CHR ROM, the 5B's level entering
# a Famicom's output and not an NES's, a tone at the chip's clock, two Famicoms agreeing, a
# snapshot carrying each board and another board's refused. The authored-image helpers are
# the machine tests'.
neasant_add_test(nes_sunsoft_test nes/sunsoft_test.cpp nes/rom_harness.cpp)

# The VRC boards without sound on the pins and on the machine: the VRC2 and VRC4 on one
# struct, boardFor's acceptance of every shape and its refusals by message with the
# submappers the page knows no board for refused by name, the power-on state, the nine
# wirings selecting the registers by two address lines and both pairings answering under
# submapper 0, the two PRG selects under the fixed last two banks and the VRC4's swap mode,
# the nametable register on the CIRAM lines, the CHR registers in two nibbles, nine bits on
# the VRC4 and eight on the VRC2 with mapper 22's shift, the PRG RAM under the VRC4's enable
# and the chip's own decode, the VRC2's latch read as each board wires it, the interrupt
# unit's latch in nibbles, control and acknowledge, cycle mode and scanline mode clock by
# clock, the VRC2 without the VRC4's features; the VRC1's refusals, shapes and power-on
# state, its three PRG selects, the CHR selects with the control register's high bits, the
# mirroring bit on the CIRAM lines and the four-screen RAM that ignores it; the VRC3's
# refusals, shapes and power-on state, its PRG select and the latch's four nibbles, the
# 16-bit counter tripping from $FFFF and the 8-bit mode counting the low byte alone, the
# control and acknowledge registers; each board as a value; on the machine the VRC4's
# interrupt reaching the CPU in cycle mode and in scanline mode, the VRC3's in both widths,
# a snapshot carrying each board and another board's refused; and the VRC2a CHR banking
# test drawing every bank frame by frame against its source, from NEASANT_NES_TEST_ROMS on
# the CPU programs' terms. The harness and the authored-image helpers are the machine
# tests'.
neasant_add_test(nes_vrc_test nes/vrc_test.cpp nes/rom_harness.cpp)
target_compile_definitions(nes_vrc_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The VRC6 on the pins and on the machine: boardFor's acceptance of every shape and its
# refusals by message, the power-on state, the two variants reading address lines 0 and 1 the
# other way about, the 16 KB and 8 KB PRG selects under the fixed last bank, the PRG RAM under
# $B003's enable, the four CHR modes over the eight registers with PPU A10 passed through a
# 2 KB bank or the register's low bit twice over, each nametable's register by mode, the
# mirroring modes on the CIRAM lines and the ROM nametables answered from CHR ROM with the
# console's RAM disabled, the interrupt unit's latch, control and acknowledge on both variants,
# the board as a value; the sound registers' bits, a pulse stepping sixteen steps at its
# period, the duty and the mode bit, the enable's reset of the phase with the divider kept,
# the frequency control's halt and shifts, the sawtooth accumulating on every second clock and
# clearing on the fourteenth step with the wrap above 42, the level as the linear DAC over the
# three channels reversed; on the machine the interrupt reaching the CPU on mapper 26, a
# pulse's level entering a Famicom's output and not an NES's, two Famicoms agreeing, a snapshot
# carrying the board and another board's refused. The authored-image helpers are the machine
# tests'.
neasant_add_test(nes_vrc6_test nes/vrc6_test.cpp)

# The VRC7 on the pins and on the machine: boardFor's acceptance of every shape and its
# refusals by message, the power-on state, the three wirings reading address line 3, line 4
# or either as the register line, the three PRG selects under the fixed last bank, the PRG RAM
# under $E000's enable, the eight CHR selects over CHR ROM and over CHR RAM, the nametable
# register on the CIRAM lines, the interrupt unit's latch, control and acknowledge on every
# wiring, the two sound ports with the chip's waits of 6 and 42 cycles, the reset bit closing
# them and the board without the resonator taking nothing, the board as a value; the core's
# registers through the ports, the fixed patch set, a sample every 72 clocks, a keyed note's
# sine from phase zero at its frequency, the envelope's attack, decay, sustain and release at
# the key-scaled rates, the modulator's bend and the feedback, the total level, volume, key
# level scaling and rectification, the two oscillators and the test register, the level as the
# six carriers summed, the reset bit clearing the core but the vibrato; on the machine the
# interrupt reaching the CPU, a snapshot carrying the board and another board's refused, a
# note's level entering a Famicom's output and not an NES's, two Famicoms agreeing. The
# authored-image helpers are the machine tests'.
neasant_add_test(nes_vrc7_test nes/vrc7_test.cpp)

# The Namco 163 and the Namco 108 on the pins and on the machine: boardFor's acceptance of
# every shape and its refusals by message with the chip's 128 bytes carried after the PRG
# RAM, the power-on state, the three PRG selects under the fixed last bank, the twelve select
# registers over CHR ROM, CHR RAM and the console's nametable RAM by value and by $E800's two
# bits, the arrangement the nametable registers spell, the 15-bit counter counting up to $7FFF
# and stopping with the acknowledge on writes alone, the chip RAM through the address and
# data ports with the increment stopping at $7F, the write protect by window, the board as a
# value; the chip's eight channels out of its RAM, one updated every fifteenth presentation in
# series from the eighth down by the enabled count, the waveform in 4-bit samples from the
# wave address with 8 the centre, the 18-bit frequency added to the 24-bit phase modulo the
# length and written back, the halt stopping the unit and silencing the level, the level by
# the submapper's band; the 108's two ports and eight registers with their bits and no mode
# bits, its 2 KB and 1 KB CHR banks, its solder-pad arrangement and four screens, submapper 1
# unbanked, the board as a value; the 108's three rewired boards: NAMCOT-3446's 2 KB banks
# from the four 1 KB registers, mapper 88's PPU A12 as CHR A16 over 128 KB and as the 108's
# own over 64, NAMCOT-3425's CIRAM A10 from each 2 KB register's bit 5 with horizontal or a
# single screen; the Namco 175 and 340 on the pins: boardFor's acceptance of every shape and
# its refusals by message, the chip told by the submapper or the header's battery bit and PRG
# RAM, the eight CHR selects, the three PRG selects under the fixed last bank, the 340's
# arrangement bits and the 175's solder pad, the 175's RAM enable over 8 KB or 2 KB repeated,
# the board as a value; on the machine the 163's interrupt reaching the CPU, the chip RAM as
# the save's tail, a snapshot of each board carrying it with another board's refused, the
# 175's RAM as the save and the 340 taking none, a square's level entering a Famicom's output
# and not an NES's, two Famicoms agreeing, the phase bytes moving the save every frame. The
# authored-image helpers are the machine tests'.
neasant_add_test(nes_namco_test nes/namco_test.cpp)

# Irem's G-101, Jaleco's SS88006 and Taito's TC0190 on the pins and on the machine: boardFor's
# acceptance of every shape and its refusals by message, each board's power-on state; the
# G-101's two PRG selects with the mode bit swapping the first against the second-last bank,
# its eight CHR registers by address bits 2-0, its mirroring bit on the CIRAM lines, and Major
# League's board with CIRAM A10 tied high and the mode register disconnected; the SS88006's
# three PRG selects and eight CHR selects written in two nibbles from the byte's low four bits,
# the PRG RAM under its enable and write-protect bits, the four arrangements, the reload value
# in four nibbles, the reload register loading it whole and acknowledging, the counter counting
# down every cycle in 16, 12, 8 or 4 bits with the bits above standing and the interrupt at the
# pass from zero, the sound register latched and driving nothing; the TC0190's two PRG selects
# with the mirroring bit, its two 2 KB CHR registers keeping their whole byte over 512 KB and
# its four 1 KB ones over the first 256 KB, writes above $BFFF landing nowhere; each board as
# a value; on the machine the SS88006's interrupt reaching the CPU counted to the cycle, a
# snapshot of each board carrying it with another board's refused, two machines agreeing; a
# Famicom's PPU taking register writes from power-on, where an NES's warm-up window drops them,
# and running on through a reset. The authored-image helpers are the machine tests'.
neasant_add_test(nes_irem_jaleco_taito_test nes/irem_jaleco_taito_test.cpp)

# Taito's TC0690 on the pins and on the machine: boardFor's acceptance of every shape, under
# a mapper-33 header with the mapper overridden among them, and its refusals by message; the
# power-on state; the two PRG selects under the fixed last two banks with the mask $E003, the
# two 2 KB CHR registers keeping their whole byte and the four 1 KB ones, the mirroring
# register at $E000 on the CIRAM lines; the latch written inverted, the clear setting the
# counter's bit 7 and arming the reload flag once until the next clock, the A12 filter's three
# cycles low, the counter reloading and counting down, the output rising four CPU cycles after
# the clock that trips it, the acknowledge clearing the output and a trip on its way, the
# board as a value; on the machine the interrupt through $2006 counted to the cycle beside an
# MMC3 running the same program, the sprite fetches clocking the counter once a line, a
# snapshot carrying the chip, a reset keeping the pending interrupt and a TC0190's snapshot
# refused. The authored-image helpers are the machine tests'.
neasant_add_test(nes_tc0690_test nes/tc0690_test.cpp)

# Bandai's FCG-1, FCG-2 and LZ93D50 on the pins and on the machine: boardFor's acceptance of
# every shape, the EEPROM carried by the header's battery bit or an override and refused on
# the FCG-1/2, and its refusals by message naming mappers 153, 157 and 159; the power-on
# state; the eight CHR registers, the PRG register and the arrangement register written from
# either range under the masks $E00F and $800F, the single screens among the arrangements;
# the counter written directly in the FCG-1/2's range and through the latch the control
# register copies in the LZ93D50's, counting down every cycle and raising the output at zero
# and at an enabling write with the counter at zero, the acknowledge; submappers 4 and 5
# answering one range alone; the EEPROM's read bit under the direction bit, the 24C02 taking
# byte and page writes with an acknowledge on every byte and none on a wrong control code,
# answering current-address, random and sequential reads with the pointer rolling over, a
# start and a stop read from the data line while the clock is high; the board as a value; on
# the machine the interrupt counted to the cycle in both ranges, a byte written and read back
# through the control register by a program with the bytes as the save, the save's size by
# the battery, a snapshot carrying the board with another board's refused and two machines
# agreeing. The authored-image helpers are the machine tests'.
neasant_add_test(nes_bandai_test nes/bandai_test.cpp)

# Irem's H3001, Napoleon Senki's 74161 board, Holy Diver's and Cosmo Carrier's board and
# Irem's TAM-S1 on the pins and on the machine: boardFor's acceptance of every shape and its
# refusals by message; the H3001's power-on selects of $00 and $01, its two PRG selects under
# the layout bit with the fixed last two banks, its eight CHR registers, its mirroring
# register's three arrangements, its 16-bit counter loaded from the reload value, counting
# down while enabled, raising the output at zero and stopping there, its acknowledges, and
# the interrupt reaching the CPU counted to the cycle; the 74161 board's latch through the
# bus conflict and the PPU space its decoder lays out, the 2 KB of CHR ROM, its own 8 KB of
# RAM with two nametables inside it, the console's RAM behind it and open bus above, the
# 8 KB of CHR RAM an iNES header cannot declare; the mapper-78 latch through the bus
# conflict, its bit 3 on CIRAM A10 through either wiring, the wiring read from the
# submapper or the header's alternative-nametables bit, the two boards' nametables on the
# machine; the TAM-S1's register banking $C000-$FFFF under the fixed last bank, the vectors
# read from the bank in at power-on; snapshots, resets and another board's snapshot refused.
# The authored-image helpers are the machine tests'.
neasant_add_test(nes_irem_test nes/irem_test.cpp)

# Jaleco's JF-17 board and mapper 92's, Jaleco's JF-13, the board of mapper 87 and Jaleco's
# JF-11 on the pins and on the machine: boardFor's acceptance of every shape and its
# refusals by message; the JF-17's 74161 latch through the bus conflict, its PRG and CHR
# selects loading the written nibble when their strobe bits rise and holding when a bit
# stays high or falls, both loading on one write, the speech IC's two lines held and
# driving nothing, the selected bank under the fixed last on mapper 72 and over the fixed
# first on mapper 92, a program switching its bank through the conflict; the JF-13's bank
# register at $6000-$6FFF with the CHR bank's third bit in bit 6 and its speech register at
# $7000-$7FFF, no conflict, reads of the window answering nothing; mapper 87's register with
# bit 0 the CHR bank's high bit and bit 1 its low over 16 KB repeated or 32 KB unbanked; the
# JF-11's register with GNROM's fields at $6000-$7FFF; snapshots, resets and another
# board's snapshot refused. The authored-image helpers are the machine tests'.
neasant_add_test(nes_jaleco_test nes/jaleco_test.cpp)

# Taito's X1-005 and X1-017 on the pins and on the machine: boardFor's acceptance of every
# shape, the chip's own RAM in the cartridge value under either header, and the refusals by
# message; the X1-005's eleven write-only registers answering at $7EFx and $7E7x with line 7
# ignored, the three PRG selects at their even and odd addresses under the fixed last bank,
# the 2 KB CHR registers with bit 0 ignored and the 1 KB ones, the nametable register on the
# CIRAM lines with $7EF7 landing nowhere, the 128 bytes under the $A3 enable and its mirror
# with line 7 ignored, a program writing them as the save; the X1-017's PRG selects in iNES
# mapper 82's bit order, its CHR halves swapped by the mode register, its three RAM regions
# under $CA, $69 and $84, its counter from the two reload values with the output under the
# control register's bit 1 and the acknowledge, a program's interrupt counted to the cycle,
# the regions written as the save, and the pull-downs reading the console's open bus as 0
# where an X1-005 reads the bus; snapshots, resets and another cartridge's snapshot refused.
# The authored-image helpers are the machine tests'.
neasant_add_test(nes_taito_test nes/taito_test.cpp)

# Mapper 207, the X1-005 wired for Fudou Myouou Den, on the pins and on the machine: boardFor's
# acceptance and refusals by message with mapper 80's single-screen message, the chip's 128
# bytes in the cartridge value under the header and the override, CIRAM A10 from bit 7 of the
# two 2 KB CHR registers (the first over $2000-$27FF, the second over $2800-$2FFF, the 1 KB
# registers over $3000-$3FFF) on every presentation, the arrangement the two bits spell, the
# nametable register latching and moving no line, bit 7 banking the CHR and driving the line
# at once, the rest of the board mapper 80's; a program writing a kilobyte under each bit and
# reading it back through $2007, snapshots, a reset and a mapper-80 machine's snapshot taken.
# The authored-image helpers are the machine tests'.
neasant_add_test(nes_mapper207_test nes/mapper207_test.cpp)

# Sunsoft-1 and Sunsoft-2 on the pins and on the machine: boardFor's acceptance of every
# shape and its refusals by message, a Sunsoft-1 cartridge with CHR RAM refused naming
# mapper 93; the Sunsoft-1's register at $6000-$7FFF selecting the 4 KB CHR bank of each
# pattern-table window, the upper window's from banks 4 to 7 whatever bit 6 holds, over
# 16 KB repeated or 32 KB unbanked, reads of the window answering nothing; the Sunsoft-2's
# register loaded through the bus conflict, its PRG bank under the fixed last bank on both
# boards, on the Sunsoft-3 board its 8 KB CHR ROM bank from bit 7 and bits 2-0 and the
# screen its bit 3 drives onto CIRAM A10, on the Sunsoft-3R board its line 0 enabling the
# 8 KB of CHR RAM, the RAM disabled taking no write and answering no read, the screen bit
# latched and driving nothing; a program on each board, snapshots, resets and another
# board's snapshot refused. The authored-image helpers are the machine tests'.
neasant_add_test(nes_sunsoft1_2_test nes/sunsoft1_2_test.cpp)

# The board of mappers 70 and 152 and the LZ93D50 with the X24C01, mapper 159, on the pins
# and on the machine: boardFor's acceptance of every shape and its refusals by message, the
# X24C01's 128 bytes carried under either header and held to by the refusals; the latch
# loaded through the bus conflict with its 16 KB PRG bank under the fixed last and its 8 KB
# CHR bank, bit 7 as PRG A17 on mapper 70's board and as the single screen on mapper 152's
# and on mapper 70's under the header's alternative-nametables bit; mapper 159 answering the
# LZ93D50's range alone with the FCG-1/2's nobody's, the X24C01 taking an address byte and
# then data in pages of four, answering a byte read and a sequential read rolling over at
# 127, a start and a stop read from the data line while the clock is high; a program on each
# board, a byte written and read back through the control register by a program with the
# 128 bytes as the save and the same program landing nowhere on a 24C02, the save's size by
# the battery, snapshots, resets and another board's snapshot refused. The authored-image
# helpers are the machine tests'.
neasant_add_test(nes_bandai_boards_test nes/bandai_boards_test.cpp)

# The machine around the core: construction from a config value and its refusals, one
# CPU cycle a step with the reset sequence over the first seven, the master-cycle budget
# and its overshoot, the bus decode over work RAM, the cartridge, open bus, the PPU's
# latch and the APU's bytes, the reset line, snapshot and restore, and the clock values.
neasant_add_test(nes_machine_test nes/machine_test.cpp)

# The PPU without its picture: the eight ports with their latches, values and side
# effects, the scroll file, the port at $2007 over the chip's address space and the
# console's nametable RAM, the palette and OAM, the read buffer, the warm-up window,
# the frame counter with its flag and its odd-frame skip, the NMI output and the cycle
# the CPU takes the interrupt on, a read of $2002 against the flag's dot under each
# alignment, power-on and reset. The authored-image helpers are the machine tests'.
neasant_add_test(ppu_registers_test ppu/registers_test.cpp)
target_include_directories(ppu_registers_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The controller ports and OAM DMA: the strobe and the registers it fills, a pad read
# bit by bit through its port's clock line, a run of reads as one clock, an empty
# socket, the open-bus bits above the lines; the OAM DMA unit halting the CPU through
# RDY for 513 or 514 cycles, its gets and puts through the one bus, the halted read on
# its no-operation cycles, the halt waiting for a write cycle, a reset ending a
# transfer, a snapshot carrying one, and an NMI arriving inside one.
neasant_add_test(nes_input_dma_test nes/input_dma_test.cpp)

# The observers, the save and determinism: the bus observer told every access with its
# byte, kind and source over an instruction mix, a register read and an OAM DMA transfer;
# the save observer told at the end of a frame that changed the battery-backed PRG RAM
# and after a restore that changes it, with the terms a report throws on; two machines
# built alike, run differently and restored one from the other, equal state by state and
# access by access.
neasant_add_test(nes_observers_test nes/observers_test.cpp)

# The CPU proven on the self-checking test programs: each ROM booted on the machine, run
# frame by frame to its report, and the report read out of the state value, the status
# byte and text at $6000 for the programs that write them and the console's nametable for
# the ones that print. An empty NEASANT_NES_TEST_ROMS skips each case with the variable
# named; a program that needs hardware the machine does not hold skips naming it.
neasant_add_test(nes_blargg_cpu_test nes/blargg_cpu_test.cpp nes/rom_harness.cpp)
target_compile_definitions(nes_blargg_cpu_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The APU's frame counter, length counters and status: the two sequences' steps from a
# write on either APU half, the flag's three ticks and the status read against them, the
# IRQ line one cycle behind the flag, the restart with its delay and its immediate clocks,
# the length table, the halt bit a tick late, the reload against a clock, the enable bits,
# power-on and reset; and blargg's APU, reset, frame-counter and interrupt programs run on
# the machine, read out of the state value. The harness and the authored-image helpers are
# the machine tests'.
neasant_add_test(apu_frame_test apu/frame_test.cpp nes/rom_harness.cpp)
target_include_directories(apu_frame_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
target_compile_definitions(apu_frame_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The APU's pulse, triangle and noise channels: the pulses' timers on the get half, the four
# duty waveforms, the sequencer's restart and the period floor; the envelopes' start, divider,
# loop and constant volume; the sweeps' two negates, their divider and reload, the target
# that silences and the period it leaves; the quarter- and half-frame clocks on those units
# in both sequences; the triangle's 32 steps, its linear counter and the counters that stop
# it; the noise's shift register in both modes, its period table and its output; reset and
# the enables; and two programs on the machine. The authored-image helpers are the machine
# tests'.
neasant_add_test(apu_channels_test apu/channels_test.cpp)
target_include_directories(apu_channels_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The DMC: its registers, the reader's restart, address and count, the output unit's level
# steps and clamps, the rate table and the timer's half, the loop, the interrupt flag with
# its two clears and the IRQ line, the request that lapses, reset; on the machine the load's
# halt on the third or fourth cycle, a write delaying it, the reload's four cycles, the
# interrupt reaching the CPU, the fetch inside an OAM transfer and at its end, the fetch
# abandoned after its halt cycle, reset and a snapshot mid-fetch; and blargg's and Fiskbit's
# DMC programs on the machine, read out of the state value and through the bus observer.
# The harness and the authored-image helpers are the machine tests'.
neasant_add_test(apu_dmc_test apu/dmc_test.cpp nes/rom_harness.cpp)
target_include_directories(apu_dmc_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
target_compile_definitions(apu_dmc_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}"
  NEASANT_DMC_PROGRAMS_DIR="${NEASANT_DMC_PROGRAMS_DIR}")

# The APU's output: the mixer's level for each channel alone and together against the mixer
# page's two formulas, the cartridge's level added and held at a sample's top; the
# conversion's 37 and 38 cycles a sample at 48 000 Hz, a step reaching the samples 16
# periods on, its highest rate and a rate of 0; on the machine a write's step in the frames,
# the frames of a picture, the two drains, the frames a restore and a reset discard, a
# copy's frames and two machines' equal frames; and blargg's mixer programs on the machine,
# each measured in its drained frames. The harness and the authored-image helpers are the
# machine tests'.
neasant_add_test(apu_mixer_test apu/mixer_test.cpp nes/rom_harness.cpp)
target_include_directories(apu_mixer_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
target_compile_definitions(apu_mixer_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The console's output stage: the level it holds at power-on, one cycle's move of each
# filter, a step's rise and decay, a standing level settling to 0, a fall, a square wave's
# sag, the answer held within a sample and the reset keeping the stage, driven through
# apu.h; on the machine an idle program's silence, the stage in a snapshot, across a reset
# and at a rate of 0. The authored-image helpers are the machine tests'.
neasant_add_test(apu_filter_test apu/filter_test.cpp)
target_include_directories(apu_filter_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The output's conversion to samples, band-limited to half the rate: the sample clock, a
# standing level passing whole with its midpoint 16 periods on, the band-limited step's
# symmetry, a step at half a period and between two phases, an ultrasonic staircase
# leaving the samples at rest, a square in the band keeping its level and ringing at its
# edges, the answer held within a sample, a rate of 0 and the highest rate, driven through
# apu.h; on the machine a triangle at timer period 0 silent on both consoles, a snapshot
# inside the window and a step's ripple and settling as a Famicom. The authored-image
# helpers are the machine tests'.
neasant_add_test(apu_band_test apu/band_test.cpp)
target_include_directories(apu_band_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The render tool: the WAV writer's header byte by byte for no samples and for some, at
# two rates, and its samples in order, low byte first; and a cartridge rendered as
# nes_render renders it: the run queueing exactly the samples asked for at four rates, the
# same bytes from the same image twice, and an authored beep whose period is the one its
# registers set. The authored-image helpers are the machine tests'.
neasant_add_test(render_test tools/render_test.cpp)
target_link_libraries(render_test PRIVATE neasant_render)
target_include_directories(render_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The PPU's register file on its test programs: the vertical-blank flag and the NMI to one
# PPU clock, the odd frame's skipped dot against a write to $2001, palette RAM, the read
# buffer, the I/O bus bit by bit, and OAM through $2003, $2004 and $4014, each program
# booted on the machine and read out of the state value; and beside them a sprite's byte 2
# read back as five bits and the dot a $2001 write reaches the skip on, as hand cases. The
# harness and the authored-image helpers are the machine tests'.
neasant_add_test(ppu_programs_test ppu/programs_test.cpp nes/rom_harness.cpp)
target_include_directories(ppu_programs_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
target_compile_definitions(ppu_programs_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The picture and its observer: on a bare chip the dot each position is resolved on, the
# picture's 240 lines and nothing past them, the three marked dots, the skip's frame end,
# the backdrop and the entry v points at with rendering disabled, greyscale, each
# emphasis bit, the backdrop alone with rendering enabled over a blank pattern table, an
# entry changed mid-line, and
# the chip the same with no picture held; on the machine the observer as the host's
# object, the report in the cycle the vertical blank begins and before the frame's NMI
# with a pad set inside it, an observer set mid-picture handed the next, the three drops,
# a throw with the budget owed, two machines equal watched and unwatched with the
# parity, a copy with its own picture, and whole pictures as the chip drew them. The
# harness and the authored-image helpers are the machine tests'.
neasant_add_test(ppu_picture_test ppu/picture_test.cpp nes/rom_harness.cpp)
target_include_directories(ppu_picture_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The background: on a bare chip a tile's four accesses of two dots with the address
# lines, the console's latch and the fetch latches dot by dot, the pattern table's half,
# the kilobyte of nametable RAM the board selects, the address alone the board is
# presented on a fetch's first dot, a line's accesses in eights, the scanlines the
# background runs on, the nametable fetches of dots 257-320 and 337-340, dot 0's address
# and the read an odd frame's skip leaves in its place, the steps and copies of v, the
# shift registers' shifts and reloads, the pixel the fine X scroll picks and its two dots
# to the picture, the palette beside it, the hidden background and left column, rendering
# disabled, and a $2001 write reaching it all on its third dot; on the machine a tile where
# the nametable puts it, an attribute byte's quarters, each fine X and fine Y, a scroll
# across both nametable seams, coarse Y past 29, the left column, the pattern table's
# half, the sprites alone, a program drawing through the ports, and machines equal watched,
# unwatched and restored. The harness and the authored-image helpers are the machine
# tests'.
neasant_add_test(ppu_background_test ppu/background_test.cpp nes/rom_harness.cpp)
target_include_directories(ppu_background_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The sprites: on a bare chip secondary OAM's clear, a line's evaluation dot by dot with
# the sprites in range copied in order, the first marked as sprite 0, the height and the
# line deciding the range, the ninth sprite setting the overflow flag on its dot, the
# search's diagonal walk and its end at sprite 63, the OAM address as the pointer, held at
# 0 on dots 257-320 and copied over OAM's first row by the 2C02G, the units loaded from
# secondary OAM with each flip, $2000 bit 3, 8x16 sprites, a slot out of range and the
# pre-render line loading transparent registers, the units counting down and shifting,
# the frontmost opaque unit, the priority multiplexer, sprite 0 hit on the selection's
# dot with the conditions it needs, the flags' clear and the $2002 read, $2004 answering
# the OAM bus, and rendering disabled; on the machine a sprite a line below its Y, the
# flips, an 8x16 sprite, the sprites' order and priority against the background, the
# left column, nine on a line, the first line, the hit's cycle, a program through the
# ports and machines equal watched, unwatched and restored; then blargg's eleven
# sprite_hit_tests and five sprite_overflow_tests. NEASANT_NES_TEST_ROMS and
# NEASANT_REQUIRE_NES_TEST_ROMS as the CPU programs' test takes them.
neasant_add_test(ppu_sprites_test ppu/sprites_test.cpp nes/rom_harness.cpp)
target_include_directories(ppu_sprites_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
target_compile_definitions(ppu_sprites_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}")

# The pins to the board: on a bare chip the lines following v while the chip makes no
# access and the latch keeping its byte, a $2007 read and a write taken in the dot under
# way and made on the chip's third and fifth dots after it, the palette's write with no
# strobe and its read underneath, two reads or two writes three dots apart with the first's
# strobe a dot early and the second dropped when the access falls in the dot's last master
# cycle, a read and a write keeping their dots, an access on a dot's first master cycle
# counting a dot more, the warm-up, reset, the lines on the pre-render line's dot 0 and after
# the post-render line's, address line 13's 43 rises a line with the latch capturing on dot
# 0, and the pre-render line's sprite fetch rows; on the machine the dot's master cycle an
# access falls on by the alignment, read through two adjacent reads, and a snapshot carrying
# an access on its way.
# The authored-image helpers are the machine tests'.
neasant_add_test(ppu_bus_test ppu/bus_test.cpp)
target_include_directories(ppu_bus_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)

# The ports written while the chip renders: on a bare chip a $2001 write reaching the
# picture, greyscale on its second dot, emphasis on its third and the rendering bits'
# choice of pixel on its fourth or fifth by alignment and direction; a $2006 second write
# loading v on its third dot with the stepped component of v and t ANDed; a $2007 access
# while rendering making no access and stepping coarse X and Y together; a $2004 write
# while rendering landing on its third dot as the byte on the OAM bus with a step of the
# address; the pre-render line's dot 0 copying the OAM address's row over the pointer's;
# the pointer through a line and where rendering stops; rendering turned off copying the
# pointer's row over the address's and leaving the address and the pointer as the chip
# does, alignment by alignment; OAM's rows decaying after the machine's count. On the
# machine the count in the config, and the picture programs measured against their
# sources: blargg's nmi_sync demo, full_palette and full_palette_smooth, the scanline
# program, and Fiskbit's oam_flicker_test, which NEASANT_DMC_PROGRAMS_DIR holds beside his
# DMC programs; flowing_palette and demo_pal register and skip. NEASANT_NES_TEST_ROMS and
# NEASANT_DMC_PROGRAMS_DIR with their require variables as the DMC test takes them.
neasant_add_test(ppu_midframe_test ppu/midframe_test.cpp nes/rom_harness.cpp)
target_include_directories(ppu_midframe_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
target_compile_definitions(ppu_midframe_test PRIVATE
  NEASANT_NES_TEST_ROMS="${NEASANT_NES_TEST_ROMS}"
  NEASANT_DMC_PROGRAMS_DIR="${NEASANT_DMC_PROGRAMS_DIR}")

# The palette decoder: the built-in table at the measured levels, grey down its first
# column, black in its last two under every mask, the twelve hues and each emphasis mask's
# tint; a host's table of each length, a 64-entry table's other masks derived through the
# signal, and the refusal of another length; a palette as a value and its table round-
# tripped; a picture decoded into a caller's buffer and a short buffer refused.
neasant_add_test(palette_test palette/palette_test.cpp)
target_link_libraries(palette_test PRIVATE neasant::palette)

# The still-picture tool: the BMP writer's two headers byte by byte, the rows from the
# bottom up as blue, green, red and run out to four bytes, the chip's picture's size, no
# dots, and a buffer of another size refused; and a cartridge run as nes_picture runs it,
# the pictures counted, the frame count choosing the picture, a dot through the built-in
# table and through a 64-entry table, the same bytes twice; and the two shipped palette
# files under palettes/, the default equal to the built-in table and the no-setup table
# at its levels. The authored-image helpers are the machine tests'.
neasant_add_test(picture_test tools/picture_test.cpp)
target_link_libraries(picture_test PRIVATE neasant_picture neasant::palette)
target_include_directories(picture_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
target_compile_definitions(picture_test PRIVATE
  NEASANT_PALETTES_DIR="${PROJECT_SOURCE_DIR}/palettes")

# The player's device-free layer: which rate a run is held to at and past one part in a
# hundred of the console's, the frames' deadlines against the machine's own, the sample
# rate a held run tells its device, the pacing under each --vsync choice, the window's
# size, a rate as text and a run's length in master cycles; and the command line, every
# option read, the six header overrides among them, the help, and each refusal by its text
# and exit code. Nothing here opens a window or a device, so every case runs on a runner
# with no display.
neasant_add_test(player_display_test tools/player_display_test.cpp)
target_link_libraries(player_display_test PRIVATE neasant_player)

# The player's pads: the vocabulary a press on a modern pad is named by, the shipped
# configuration as the file and as the text built in, a configuration read from text and
# each refusal by line, the plain sections filled from the default and a family's section
# laid over them, the keyboard's keys resolved, the reset chord on a Mac's keyboard and on
# another, a chord pressed by exactly its modifiers, a pad's positions and sticks mapped
# onto the eight buttons, a key held with a modifier, the keyboard and a pad sharing a
# port, and the ports filled as pads come and go. Nothing here opens a device, so every
# case runs on a runner with no display.
neasant_add_test(player_pads_test tools/player_pads_test.cpp LINK neasant_player)
target_compile_definitions(player_pads_test PRIVATE
  NEASANT_DEFAULT_NESPAD="${PROJECT_SOURCE_DIR}/tools/player/default.nespad")

# The player's files and sound: the store rooted at a directory of the case's own, a name
# refused where it could leave the store, a write made whole through a sibling and read
# back, the save named for the image's file name alone, the mapping taken in its order;
# the cartridge's save through the machine on an authored battery cartridge, a kept file
# loaded before the first instruction and not written back, a file of another size left
# alone, the file written at the end of the frame that changed it, the same bytes not
# written again, a disk that refuses kept and not thrown, the close's last write; and the
# sound's figures, the most frames a step yields and the queue's bound, against the
# machine's own drains. Nothing here opens a device, so every case runs on a runner with
# no display. The authored-image helpers are the machine tests'.
neasant_add_test(player_files_test tools/player_files_test.cpp LINK neasant_player)
target_include_directories(player_files_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/nes)
