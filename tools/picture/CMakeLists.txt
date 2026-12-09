# The BMP writer as a library, so nes_picture and the suite link one copy of it. tools/ is
# on its public include path, so its header is included as picture/bmp_writer.h.
add_library(neasant_picture STATIC bmp_writer.cpp)
target_include_directories(neasant_picture PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/tools>
)
target_compile_features(neasant_picture PUBLIC cxx_std_20)
target_compile_options(neasant_picture PRIVATE ${NEASANT_WARNING_FLAGS})

# nes_picture: a cartridge run from power-on and one of its pictures written as a BMP
# file through the palette decoder.
add_executable(nes_picture nes_picture_main.cpp)
target_link_libraries(nes_picture PRIVATE neasant_picture neasant::palette neasant::neasant)
target_compile_options(nes_picture PRIVATE ${NEASANT_WARNING_FLAGS})

# The command is linked lean: code nothing references is dropped, and outside a Debug
# build the symbol table is left out. MSVC's Release link does both unasked.
if(NOT MSVC)
  target_compile_options(neasant_picture PRIVATE -ffunction-sections -fdata-sections)
  target_compile_options(nes_picture PRIVATE -ffunction-sections -fdata-sections)
endif()
if(APPLE)
  target_link_options(nes_picture PRIVATE
    -Wl,-dead_strip $<$<NOT:$<CONFIG:Debug>>:-Wl,-x>)
elseif(NOT MSVC)
  target_link_options(nes_picture PRIVATE
    -Wl,--gc-sections $<$<NOT:$<CONFIG:Debug>>:-Wl,-s>)
endif()
