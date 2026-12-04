cmake_minimum_required(VERSION 3.13)
project(arqSNES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# The whole program optimized together, where the compiler can. Off for quicker test builds.
option(ARQ_SNES_LTO "Link-time optimization" ON)
include(CheckIPOSupported)
check_ipo_supported(RESULT ARQ_SNES_IPO OUTPUT ARQ_SNES_IPO_ERROR)
if(ARQ_SNES_IPO AND ARQ_SNES_LTO)
	set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()
add_compile_options(-O3 -Wall -Wextra -Wno-unused-parameter -fwrapv)

# The Super Game Boy's Game Boy: arqGB, arqGBA's Game Boy core (arq_gb/, copied from arqGBA's src/gb).
file(GLOB ARQ_GB_SOURCES arq_gb/*.c)
add_library(arq_gb STATIC ${ARQ_GB_SOURCES})

# Fast mode's renderer, built once for each of its two threads, so each has registers and line buffers
# of its own, and again for CPUs with AVX2 (empty where those aren't built).
set(FASTPPU_OBJECTS)
foreach(copy 0 1 2 3)
	add_library(fastppu${copy} OBJECT src/fastppu_render.c)
	target_compile_definitions(fastppu${copy} PRIVATE FASTPPU_COPY=${copy})
	list(APPEND FASTPPU_OBJECTS $<TARGET_OBJECTS:fastppu${copy}>)
endforeach()

add_library(arq_snes STATIC
	src/bus.c
	src/cheat.c
	src/cart.c
	src/cpu.c
	src/dsp.c
	src/input.c
	src/mix.c
	src/sha256.c
	src/ppu.c
	src/fastppu.c
	${FASTPPU_OBJECTS}
	src/smp.c
	src/state.c
	src/system.c
	src/chips/necdsp.c
	src/chips/sa1.c
	src/chips/sa1fast.c
	src/chips/sa1block.c
	src/chips/gsu.c
	src/chips/cx4.c
	src/chips/spc7110.c
	src/chips/rtc.c
	src/chips/st018.c
	src/chips/bsx.c
	src/chips/sufami.c
	src/chips/icd.c
	src/chips/msu1.c
	src/chips/competition.c
	src/chips/pirate.c
	src/chips/sgb.c
	src/chips/obc1.c
	src/chips/sdd1.c
)

find_package(Threads REQUIRED)
target_link_libraries(arq_snes arq_gb Threads::Threads)

add_executable(snesrun tests/snesrun.c)
target_link_libraries(snesrun arq_snes)

# snesrun-dot: the PPU drawing one dot at a time, the reference the spans are checked against.
add_library(arq_snes-dot STATIC EXCLUDE_FROM_ALL src/bus.c src/cheat.c src/cart.c src/cpu.c src/dsp.c src/input.c src/mix.c src/sha256.c src/ppu.c src/fastppu.c ${FASTPPU_OBJECTS} src/smp.c src/state.c src/system.c src/chips/necdsp.c src/chips/sa1.c src/chips/sa1fast.c src/chips/sa1block.c src/chips/gsu.c src/chips/cx4.c src/chips/spc7110.c src/chips/rtc.c src/chips/st018.c src/chips/bsx.c src/chips/sufami.c src/chips/icd.c src/chips/msu1.c src/chips/competition.c src/chips/pirate.c src/chips/sgb.c src/chips/obc1.c src/chips/sdd1.c)
target_compile_definitions(arq_snes-dot PRIVATE ARQ_SNES_DOT)
target_link_libraries(arq_snes-dot arq_gb Threads::Threads)
add_executable(snesrun-dot EXCLUDE_FROM_ALL tests/snesrun.c)
target_link_libraries(snesrun-dot arq_snes-dot)

# The libretro core, with the Arqulators pieces it uses (libretro.h, core options) copied into shared/
# so it builds without the submodule.
# zlib: an MSU-1 game's files read from the zip it came in. libm: the frontend's color and composite
# video math.
find_package(ZLIB REQUIRED)
add_library(arq_snes_libretro SHARED libretro/libretro.c libretro/composite.c libretro/zip.c shared/libretro/options.c)
target_include_directories(arq_snes_libretro PRIVATE src shared/libretro)
target_link_libraries(arq_snes_libretro arq_snes ZLIB::ZLIB m)
set_target_properties(arq_snes_libretro PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
if(NOT APPLE AND NOT WIN32)
	target_link_options(arq_snes_libretro PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/shared/libretro/link.T -Wl,--no-undefined)
endif()

# arq_snes, the standalone app: Arqulators' (arqulators/app, the only part that needs the submodule) with
# the core linked in, named by app.cmake
option(ARQ_SNES_APP "Build arq_snes, the standalone SDL2 app" OFF)
if(ARQ_SNES_APP)
	add_subdirectory(arqulators)
	arqulators_app(arq_snes-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c libretro/composite.c libretro/zip.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src
		LIBS arq_snes arqulators-libretro ZLIB::ZLIB m)
endif()

add_executable(coretest tests/coretest.c)
target_include_directories(coretest PRIVATE shared/libretro)
target_link_libraries(coretest ${CMAKE_DL_LIBS})
