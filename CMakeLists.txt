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

# Fast mode's GPU renderer (src/gpuppu.c, src/shaders) draws through Arqulators' gfx on Vulkan or GL, with
# its shaders compiled to SPIR-V and GLSL during the build. It needs the arqulators submodule (git submodule
# update --init), and gfx needs C++ for AMD's Vulkan Memory Allocator. gpuppu-test checks the GPU renderer
# against the CPU one without loading a game.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/cmake/gfx.cmake)
	option(ARQ_SNES_GPU "Fast mode's renderer on the GPU (Arqulators' gfx)" ON)
else()
	set(ARQ_SNES_GPU OFF)
endif()
if(ARQ_SNES_GPU)
	enable_language(CXX)
	include(arqulators/cmake/gfx.cmake)
	arqulators_gfx()
	add_library(arq_snes-gpu STATIC src/gpuppu.c)
	target_include_directories(arq_snes-gpu PUBLIC src)
	arqulators_spirv(arq_snes-gpu src/shaders/rows.vert src/shaders/ppu.frag)
	target_link_libraries(arq_snes-gpu PUBLIC arqulators-gfx)
	add_executable(gpuppu-test tests/gpuppu-test.c)
	set_target_properties(gpuppu-test PROPERTIES LINKER_LANGUAGE CXX)
	target_link_libraries(gpuppu-test arq_snes-gpu arq_snes)
endif()

add_executable(snesrun tests/snesrun.c)
target_link_libraries(snesrun arq_snes)
# snesrun's FASTGPU draws Fast mode's lines on the GPU, so its hashes are of the GPU's picture.
if(ARQ_SNES_GPU)
	target_compile_definitions(snesrun PRIVATE SNESRUN_GPU)
	set_target_properties(snesrun PROPERTIES LINKER_LANGUAGE CXX)
	target_link_libraries(snesrun arq_snes-gpu)
endif()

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
# Renderer set to OpenGL or Vulkan (libretro/gpu.c) draws Fast mode's lines on the frontend's GPU and hands
# the picture over as a hardware frame.
if(ARQ_SNES_GPU)
	target_sources(arq_snes_libretro PRIVATE libretro/gpu.c)
	target_compile_definitions(arq_snes_libretro PRIVATE ARQ_SNES_HW)
	arqulators_spirv(arq_snes_libretro src/shaders/ppu.vert src/shaders/present.frag)
	target_link_libraries(arq_snes_libretro arq_snes-gpu)
	set_target_properties(arq_snes_libretro PROPERTIES LINKER_LANGUAGE CXX)
endif()

# arq_snes, the standalone app: Arqulators' (arqulators/app, the only part that needs the submodule) with
# the core linked in, named by app.cmake
option(ARQ_SNES_APP "Build arq_snes, the standalone SDL2 app" OFF)
if(ARQ_SNES_APP)
	# The app's Vulkan and OpenGL drivers (gfx) are built on C++. Without a C++ compiler the app draws with
	# SDL's renderer only, and the NTSC and PAL filter runs on the CPU.
	include(CheckLanguage)
	check_language(CXX)
	if(CMAKE_CXX_COMPILER)
		enable_language(CXX)
	endif()
	add_subdirectory(arqulators)
	arqulators_app(arq_snes-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c libretro/composite.c libretro/zip.c app/hooks.c app/composite-gfx.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src
		LIBS arq_snes arqulators-libretro ZLIB::ZLIB m)
	# Shader for the NTSC and PAL filter on the Vulkan and OpenGL drivers (app/composite-gfx.c).
	if(ARQULATORS_APP_GFX)
		arqulators_spirv(arq_snes-app ${CMAKE_CURRENT_SOURCE_DIR}/app/gfx/composite.frag)
	endif()
	# The app gets Renderer OpenGL and Vulkan too (libretro/gpu.c), using its drivers' context or device.
	if(ARQ_SNES_GPU)
		target_sources(arq_snes-app PRIVATE libretro/gpu.c)
		target_compile_definitions(arq_snes-app PRIVATE ARQ_SNES_HW)
		arqulators_spirv(arq_snes-app ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/ppu.vert ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/present.frag)
		target_link_libraries(arq_snes-app arq_snes-gpu)
	endif()
endif()

add_executable(coretest tests/coretest.c)
target_include_directories(coretest PRIVATE shared/libretro)
target_link_libraries(coretest ${CMAKE_DL_LIBS})
# coretest's HW=gl runs the core's Renderer OpenGL on an EGL context with no window.
find_library(CORETEST_EGL EGL)
if(ARQ_SNES_GPU AND CORETEST_EGL)
	target_compile_definitions(coretest PRIVATE CORETEST_GL)
	target_link_libraries(coretest ${CORETEST_EGL})
endif()
# coretest's HW=vk runs the core's Renderer Vulkan on a gfx device that plays the part of the frontend.
if(ARQ_SNES_GPU)
	target_compile_definitions(coretest PRIVATE CORETEST_VK)
	target_link_libraries(coretest arqulators-gfx)
	arqulators_spirv(coretest src/shaders/ppu.vert tests/show.frag)
	set_target_properties(coretest PROPERTIES LINKER_LANGUAGE CXX)
endif()
