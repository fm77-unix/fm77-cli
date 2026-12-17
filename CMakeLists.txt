cmake_minimum_required(VERSION 3.16)
project(fm77-cli LANGUAGES CXX)

# ---------------------------------------------------------------------------
# fm77-cli: standalone FM-8 / FM-7 / FM-77 emulator with a pure CLI frontend.
#
# Build options:
#   -DFM77CLI_MACHINE=_FM77   target machine: _FM8, _FM7, _FMNEW7,
#                              _FM77, _FM77L4, _FM77AV, _FM77AV40
#   -DWITH_SDL=ON             compile the optional SDL2 display backend
#                              (default OFF: zero GUI dependencies)
# ---------------------------------------------------------------------------
set(FM77CLI_MACHINE "_FM77" CACHE STRING "Target Fujitsu FM machine macro")
set_property(CACHE FM77CLI_MACHINE PROPERTY STRINGS
    _FM8 _FM7 _FMNEW7 _FM77 _FM77L4 _FM77AV _FM77AV40)
option(WITH_SDL "Build optional SDL2 display backend" OFF)
option(WITH_PULSEAUDIO "Build optional PulseAudio sound backend" OFF)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------------------
# Source sets (trimmed from the original multi-machine common-src-project)
# ---------------------------------------------------------------------------
set(FRAMEWORK_SRCS
    src/common.cpp
    src/config.cpp
    src/emu.cpp
    src/fifo.cpp
    src/fileio.cpp
    src/debugger.cpp
)

set(DEVICE_SRCS
    src/vm/and.cpp
    src/vm/ay_3_891x.cpp
    src/vm/beep.cpp
    src/vm/datarec.cpp
    src/vm/disk.cpp
    src/vm/event.cpp
    src/vm/i8251.cpp
    src/vm/mb8877.cpp
    src/vm/mc6809.cpp
    src/vm/mc6809_base.cpp
    src/vm/memory.cpp
    src/vm/noise.cpp
    src/vm/or.cpp
    src/vm/pcm1bit.cpp
    src/vm/prnfile.cpp
    src/vm/ym2203.cpp
    src/vm/z80.cpp
)

set(FMGEN_SRCS
    src/vm/fmgen/fmgen.cpp
    src/vm/fmgen/fmtimer.cpp
    src/vm/fmgen/opna.cpp
    src/vm/fmgen/psg.cpp
)

set(FM7_SRCS
    src/vm/fm7/display.cpp
    src/vm/fm7/dummydevice.cpp
    src/vm/fm7/floppy.cpp
    src/vm/fm7/fm7.cpp
    src/vm/fm7/fm7_mainio.cpp
    src/vm/fm7/fm7_mainmem.cpp
    src/vm/fm7/joystick.cpp
    src/vm/fm7/kanjirom.cpp
    src/vm/fm7/keyboard.cpp
    src/vm/fm7/mainmem_mmr.cpp
    src/vm/fm7/mainmem_page2.cpp
    src/vm/fm7/mainmem_readseq.cpp
    src/vm/fm7/mainmem_utils.cpp
    src/vm/fm7/mainmem_writeseq.cpp
    src/vm/fm7/sound.cpp
    src/vm/fm7/vram.cpp
)

# Machine-specific devices, mirroring the original per-model VC++ projects.
if(FM77CLI_MACHINE STREQUAL "_FM8")
    list(APPEND FM7_SRCS
        src/vm/fm7/fm8_mainio.cpp
        src/vm/fm7/fm_bubblecasette.cpp)
else()
    list(APPEND FM7_SRCS src/vm/fm7/jcommcard.cpp)
endif()

if(FM77CLI_MACHINE MATCHES "^_FM77(L2|L4)?$")
    list(APPEND FM7_SRCS src/vm/fm7/floppy_2HD.cpp)
endif()

if(FM77CLI_MACHINE MATCHES "AV")
    list(APPEND FM7_SRCS src/vm/fm7/mb61vh010.cpp)
endif()

if(FM77CLI_MACHINE MATCHES "AV40|AV20EX")
    list(APPEND FM7_SRCS src/vm/fm7/hd6844.cpp)
endif()

set(CLI_SRCS
    src/cli/osd.cpp
)

# The emulator core is an object library so that extra headless tools can drive
# the real devices (see tools/probe.cpp) without duplicating the source list.
add_library(fm77core OBJECT
    ${FRAMEWORK_SRCS}
    ${DEVICE_SRCS}
    ${FMGEN_SRCS}
    ${FM7_SRCS}
    ${CLI_SRCS}
)

target_include_directories(fm77core PUBLIC
    src
    src/vm
    src/vm/fm7
    src/vm/fmgen
    src/cli
    src/cli/compat
)

target_compile_definitions(fm77core PUBLIC
    FM77CLI_CLI_BUILD
    ${FM77CLI_MACHINE}
)

# The upstream sources use C++ methods inside anonymous C typedef unions,
# which clang faithfully warns about but is harmless here.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(fm77core PUBLIC
    -Wno-non-c-typedef-for-linkage
    -Wno-deprecated-declarations
    -Wno-unused-result
  )
endif()

add_executable(fm77cli src/cli/main.cpp)
target_link_libraries(fm77cli PRIVATE fm77core)

# Headless, device-level memory-map probes: no 6809 toolchain required.
# Emits one "probe <name> <STATUS> k=v ..." line per test for the kernel's
# hardware-validation matrix (xv6-fm77/fm_hwval).
add_executable(fmprobe tools/probe.cpp)
target_link_libraries(fmprobe PRIVATE fm77core)

# Bare-metal loader: injects a CMOC-built raw binary into RAM and runs it on
# the emulated machine, so kernel models can be exercised on a 6809 without
# owning hardware.  Reports through a RAM mailbox.
add_executable(run6809 tools/run6809.cpp)
target_link_libraries(run6809 PRIVATE fm77core)

# Two-CPU boot: kernel on the main 6809, console driver on the sub 6809, with
# an ASCII readback of the 80x25 console RAM ($C000 on the sub side).  This is
# the only way to observe a real kernel boot on this machine.
add_executable(bootfm tools/bootfm.cpp)
target_link_libraries(bootfm PRIVATE fm77core)

if(WITH_SDL)
  find_package(SDL2 REQUIRED)
  target_compile_definitions(fm77cli PRIVATE WITH_SDL_BACKEND)
  target_include_directories(fm77cli PRIVATE ${SDL2_INCLUDE_DIRS})
  target_link_libraries(fm77cli PRIVATE ${SDL2_LIBRARIES})
  target_sources(fm77cli PRIVATE src/cli/sdl_backend.cpp)
endif()

find_package(Threads REQUIRED)
target_link_libraries(fm77cli PRIVATE Threads::Threads)
target_link_libraries(fmprobe PRIVATE Threads::Threads)
target_link_libraries(run6809 PRIVATE Threads::Threads)
target_link_libraries(bootfm PRIVATE Threads::Threads)

install(TARGETS fm77cli fmprobe run6809 bootfm RUNTIME DESTINATION bin)
