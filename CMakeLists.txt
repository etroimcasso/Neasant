cmake_minimum_required(VERSION 3.24)

project(neasant VERSION 0.0.0 LANGUAGES CXX)

# ── Top-level detection ─────────────────────────────────────────────────────
# The suite and the command-line tools build only when this is the top-level
# project; a parent that vendors the library gets the library alone, and turns
# either on by its option.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(NEASANT_IS_TOP_LEVEL ON)
else()
  set(NEASANT_IS_TOP_LEVEL OFF)
endif()

option(NEASANT_BUILD_TESTS "Build the test suite" ${NEASANT_IS_TOP_LEVEL})
option(NEASANT_BUILD_TOOLS "Build the command-line tools" ${NEASANT_IS_TOP_LEVEL})
option(NEASANT_BUILD_PLAYER "Build the player, which needs SDL3" ${NEASANT_IS_TOP_LEVEL})

# Third-party reference data is never vendored. Each set is a path option the
# tests read; an unset path registers the test and skips it with a reason.
set(NEASANT_NES6502_VECTORS "" CACHE PATH
    "Directory holding the SingleStepTests 65x02/nes6502/v1 vector files")

set(NEASANT_NES_TEST_ROMS "" CACHE PATH
    "Directory holding a clone of christopherpow/nes-test-roms")

set(NEASANT_DMC_PROGRAMS_DIR "" CACHE PATH
    "Directory holding Fiskbit's dmc_dma_start_test/ and dmc_dma_start_test_v2/ and Damian Yerrick's dpcmletterbox/, each with its ROM; empty skips their cases")

set(NEASANT_240P_SUITE_DIR "" CACHE PATH
    "Directory holding the 240p Test Suite's NES release, 240pee.nes version 0.23; empty skips its cases")

# ── Build type ──────────────────────────────────────────────────────────────
# A build is optimized by default. Debug is an explicit, temporary opt-in.
if(NEASANT_IS_TOP_LEVEL AND NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Release Debug RelWithDebInfo MinSizeRel)
endif()

if(NEASANT_IS_TOP_LEVEL)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

  find_program(CCACHE_PROGRAM ccache)
  if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
  endif()
endif()

# ── Warning flags ───────────────────────────────────────────────────────────
# One list for the library and for every test executable, so a header compiles
# without a warning wherever its templates are instantiated.
if(MSVC)
  set(NEASANT_WARNING_FLAGS /W4 /permissive- /Zc:__cplusplus)
else()
  set(NEASANT_WARNING_FLAGS
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()

# ── The library ─────────────────────────────────────────────────────────────
add_library(neasant STATIC
  src/version.cpp
  src/cpu/cpu6502.cpp
  src/nes/cartridge.cpp
  src/nes/board.cpp
  src/mappers/nrom.cpp
  src/mappers/mmc1.cpp
  src/mappers/uxrom.cpp
  src/mappers/cnrom.cpp
  src/mappers/mmc3.cpp
  src/mappers/mmc5.cpp
  src/mappers/axrom.cpp
  src/mappers/mmc2.cpp
  src/mappers/mmc4.cpp
  src/mappers/color_dreams.cpp
  src/mappers/cprom.cpp
  src/mappers/bandai_fcg.cpp
  src/mappers/ss88006.cpp
  src/mappers/namco163.cpp
  src/mappers/vrc24.cpp
  src/mappers/vrc6.cpp
  src/mappers/g101.cpp
  src/mappers/tc0190.cpp
  src/mappers/bnrom.cpp
  src/mappers/tc0690.cpp
  src/mappers/h3001.cpp
  src/mappers/gxrom.cpp
  src/mappers/sunsoft3.cpp
  src/mappers/sunsoft4.cpp
  src/mappers/fme7.cpp
  src/mappers/mapper70.cpp
  src/mappers/jf17.cpp
  src/mappers/vrc3.cpp
  src/mappers/vrc1.cpp
  src/mappers/irem74161.cpp
  src/mappers/mapper78.cpp
  src/mappers/x1_005.cpp
  src/mappers/x1_017.cpp
  src/mappers/vrc7.cpp
  src/mappers/jf13.cpp
  src/mappers/mapper87.cpp
  src/mappers/sunsoft2.cpp
  src/mappers/tam_s1.cpp
  src/mappers/nes_event.cpp
  src/mappers/jf11.cpp
  src/mappers/sunsoft1.cpp
  src/mappers/namco108.cpp
  src/mappers/namco175.cpp
  src/ppu/ppu.cpp
  src/apu/apu.cpp
  src/nes/nes.cpp
)
add_library(neasant::neasant ALIAS neasant)

target_include_directories(neasant PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
)
target_compile_features(neasant PUBLIC cxx_std_20)
target_compile_options(neasant PRIVATE ${NEASANT_WARNING_FLAGS})

if(NOT MSVC)
  # Each function and datum in its own section so a consumer's final link
  # can drop what it never references.
  target_compile_options(neasant PRIVATE -ffunction-sections -fdata-sections)
endif()

# ── The palette decoder ─────────────────────────────────────────────────────
# A second library beside the core: the palette decoder turns the picture's
# dots into colour. It includes nothing of the core but the dot's layout, and
# the core neither includes nor links it.
add_library(neasant_palette STATIC
  src/palette/palette.cpp
)
add_library(neasant::palette ALIAS neasant_palette)

target_include_directories(neasant_palette PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
)
target_compile_features(neasant_palette PUBLIC cxx_std_20)
target_compile_options(neasant_palette PRIVATE ${NEASANT_WARNING_FLAGS})

if(NOT MSVC)
  target_compile_options(neasant_palette PRIVATE -ffunction-sections -fdata-sections)
endif()

# ── SDL3, for the player ────────────────────────────────────────────────────
# The player is the one target that reaches SDL; the library and the palette
# decoder never link it. A parent build that already has an SDL3::SDL3 target
# supplies it; otherwise the pinned submodule under third_party/sdl is built
# from source, statically, with the subsystems a window, a gamepad and a
# playback device do not need switched off.
if(NEASANT_BUILD_PLAYER AND NEASANT_BUILD_TOOLS AND NOT TARGET SDL3::SDL3)
  if(NOT EXISTS "${PROJECT_SOURCE_DIR}/third_party/sdl/CMakeLists.txt")
    message(FATAL_ERROR
      "The player builds on SDL3, and third_party/sdl is empty. Fetch it with\n"
      "  git submodule update --init third_party/sdl\n"
      "or configure without the player: -DNEASANT_BUILD_PLAYER=OFF")
  endif()
  set(SDL_SHARED       OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC       ON  CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_AUDIO        ON  CACHE BOOL "" FORCE)  # the playback device the run's sound goes to
  set(SDL_JOYSTICK     ON  CACHE BOOL "" FORCE)  # the gamepad API the pads are read through
  set(SDL_CAMERA       OFF CACHE BOOL "" FORCE)
  set(SDL_DIALOG       OFF CACHE BOOL "" FORCE)
  set(SDL_GPU          OFF CACHE BOOL "" FORCE)
  set(SDL_HAPTIC       OFF CACHE BOOL "" FORCE)
  set(SDL_POWER        OFF CACHE BOOL "" FORCE)
  set(SDL_SENSOR       OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/sdl EXCLUDE_FROM_ALL)
  # SDL's headers are system headers to the targets that include them: held to
  # SDL's own bar, not this project's warning flags.
  set_property(TARGET SDL3_Headers APPEND PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
    $<TARGET_PROPERTY:SDL3_Headers,INTERFACE_INCLUDE_DIRECTORIES>)
endif()

# ── Tools ───────────────────────────────────────────────────────────────────
# The command-line tools and the libraries behind them. The suite links those
# libraries, so the tools build whenever it does; the player's own target builds
# under NEASANT_BUILD_PLAYER as well.
if(NEASANT_BUILD_TOOLS OR NEASANT_BUILD_TESTS)
  add_subdirectory(tools)
endif()

# ── Tests ───────────────────────────────────────────────────────────────────
if(NEASANT_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
