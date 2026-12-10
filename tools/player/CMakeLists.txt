# The player's device-free library, so nes_player and the suite link one copy of it: the
# display arithmetic (which rate a run is held to, when each frame is owed, the sample
# rate a held run tells its device, the window's size, a run's length), the command line
# read into a run's options, and the pads (the vocabulary a press on a modern pad is
# named by, the configuration file that gives the machine's eight buttons their keys and
# pad positions, which port a controller takes), the store a person's files are kept in
# with the cartridge's save as the machine's save observer, and the sound's two figures.
# It opens no device, reads no event and includes nothing of SDL, so every case over it
# runs wherever the suite runs. tools/ is on its public include path, so a header is
# included as player/display.h.
add_library(neasant_player STATIC run_options.cpp pads.cpp pad_config.cpp user_files.cpp)
# It reads the library's headers and calls the button names nes.h declares, and links
# nothing: a target that links it names neasant::neasant after it, once.
target_include_directories(neasant_player PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/tools>
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
)
target_compile_features(neasant_player PUBLIC cxx_std_20)
target_compile_options(neasant_player PRIVATE ${NEASANT_WARNING_FLAGS})
if(NOT MSVC)
  target_compile_options(neasant_player PRIVATE -ffunction-sections -fdata-sections)
endif()

# The shipped configuration, embedded as the built-in default: read at configure time
# into a generated header, so the file and the default cannot say different things and
# --default-config prints the file the tool was built from. Editing the file
# re-configures; nothing generated is committed.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/default.nespad")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/default.nespad" NEASANT_DEFAULT_NESPAD)
file(CONFIGURE
  OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/player/default_nespad.h"
  CONTENT "#pragma once

// The shipped tools/player/default.nespad, as the text the player parses when it is
// handed no configuration of its own, written at configure time from that file.

namespace neasant::player {

inline constexpr const char* kDefaultPadConfig = R\"NESPAD(${NEASANT_DEFAULT_NESPAD})NESPAD\";

}  // namespace neasant::player
"
  NEWLINE_STYLE LF)
target_include_directories(neasant_player PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated>)

# nes_player: a cartridge run in a window through the public headers, the one target that
# reaches SDL. It builds with the player's switch and the tools'.
if(NEASANT_BUILD_PLAYER AND NEASANT_BUILD_TOOLS)
  add_executable(nes_player nes_player_main.cpp run.cpp)
  target_link_libraries(nes_player PRIVATE
    neasant_player neasant::palette neasant::neasant SDL3::SDL3)
  # SDL_MAIN_HANDLED keeps SDL's headers from redefining main; the tool calls
  # SDL_SetMainReady before SDL_Init and keeps a plain main() of its own.
  target_compile_definitions(nes_player PRIVATE SDL_MAIN_HANDLED)
  target_compile_options(nes_player PRIVATE ${NEASANT_WARNING_FLAGS})

  # The command is linked lean: code nothing references is dropped, and outside a Debug
  # build the symbol table is left out. MSVC's Release link does both unasked.
  if(NOT MSVC)
    target_compile_options(nes_player PRIVATE -ffunction-sections -fdata-sections)
  endif()
  if(APPLE)
    target_link_options(nes_player PRIVATE
      -Wl,-dead_strip $<$<NOT:$<CONFIG:Debug>>:-Wl,-x>)
  elseif(NOT MSVC)
    target_link_options(nes_player PRIVATE
      -Wl,--gc-sections $<$<NOT:$<CONFIG:Debug>>:-Wl,-s>)
  endif()
endif()
