cmake_minimum_required(VERSION 3.13)
project(armSNES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# The whole program optimized together, where the compiler can. Off for quicker test builds.
option(ARMSNES_LTO "Link-time optimization" ON)
include(CheckIPOSupported)
check_ipo_supported(RESULT ARMSNES_IPO OUTPUT ARMSNES_IPO_ERROR)
if(ARMSNES_IPO AND ARMSNES_LTO)
	set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()
add_compile_options(-O3 -Wall -Wextra -Wno-unused-parameter -fwrapv)

# The Super Game Boy's Game Boy: armGB, armGBA's Game Boy core (armgb/, copied from armGBA's src/gb).
file(GLOB ARMGB_SOURCES armgb/*.c)
add_library(armgb STATIC ${ARMGB_SOURCES})

# Fast mode's renderer, built once for each of its two threads, so each has registers and line buffers
# of its own, and again for CPUs with AVX2 (empty where those aren't built).
set(FASTPPU_OBJECTS)
foreach(copy 0 1 2 3)
	add_library(fastppu${copy} OBJECT src/fastppu_render.c)
	target_compile_definitions(fastppu${copy} PRIVATE FASTPPU_COPY=${copy})
	list(APPEND FASTPPU_OBJECTS $<TARGET_OBJECTS:fastppu${copy}>)
endforeach()

add_library(armsnes STATIC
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
target_link_libraries(armsnes armgb Threads::Threads)

# Fast mode's GPU renderer (src/gpuppu.c, src/shaders) draws through Armulators' gfx on Vulkan or GL, with
# its shaders compiled to SPIR-V and GLSL during the build. It needs the armulators submodule (git submodule
# update --init), and gfx needs C++ for AMD's Vulkan Memory Allocator. gpuppu-test checks the GPU renderer
# against the CPU one without loading a game.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/armulators/cmake/gfx.cmake)
	option(ARMSNES_GPU "Fast mode's renderer on the GPU (Armulators' gfx)" ON)
else()
	set(ARMSNES_GPU OFF)
endif()
if(ARMSNES_GPU)
	enable_language(CXX)
	include(armulators/cmake/gfx.cmake)
	armulators_gfx()
	add_library(armsnes-gpu STATIC src/gpuppu.c)
	target_include_directories(armsnes-gpu PUBLIC src)
	armulators_spirv(armsnes-gpu src/shaders/rows.vert src/shaders/ppu.frag)
	target_link_libraries(armsnes-gpu PUBLIC armulators-gfx)
	add_executable(gpuppu-test tests/gpuppu-test.c)
	set_target_properties(gpuppu-test PROPERTIES LINKER_LANGUAGE CXX)
	target_link_libraries(gpuppu-test armsnes-gpu armsnes)
endif()

add_executable(snesrun tests/snesrun.c)
target_link_libraries(snesrun armsnes)
# snesrun's FASTGPU draws Fast mode's lines on the GPU, so its hashes are of the GPU's picture.
if(ARMSNES_GPU)
	target_compile_definitions(snesrun PRIVATE SNESRUN_GPU)
	set_target_properties(snesrun PROPERTIES LINKER_LANGUAGE CXX)
	target_link_libraries(snesrun armsnes-gpu)
endif()

# snesrun-dot: the PPU drawing one dot at a time, the reference the spans are checked against.
add_library(armsnes-dot STATIC EXCLUDE_FROM_ALL src/bus.c src/cheat.c src/cart.c src/cpu.c src/dsp.c src/input.c src/mix.c src/sha256.c src/ppu.c src/fastppu.c ${FASTPPU_OBJECTS} src/smp.c src/state.c src/system.c src/chips/necdsp.c src/chips/sa1.c src/chips/sa1fast.c src/chips/sa1block.c src/chips/gsu.c src/chips/cx4.c src/chips/spc7110.c src/chips/rtc.c src/chips/st018.c src/chips/bsx.c src/chips/sufami.c src/chips/icd.c src/chips/msu1.c src/chips/competition.c src/chips/pirate.c src/chips/sgb.c src/chips/obc1.c src/chips/sdd1.c)
target_compile_definitions(armsnes-dot PRIVATE ARMSNES_DOT)
target_link_libraries(armsnes-dot armgb Threads::Threads)
add_executable(snesrun-dot EXCLUDE_FROM_ALL tests/snesrun.c)
target_link_libraries(snesrun-dot armsnes-dot)

# The libretro core, with the Armulators pieces it uses (libretro.h, core options) copied into shared/
# so it builds without the submodule.
# zlib: an MSU-1 game's files read from the zip it came in. libm: the frontend's color and composite
# video math.
find_package(ZLIB REQUIRED)
add_library(armsnes_libretro SHARED libretro/libretro.c libretro/composite.c libretro/zip.c shared/libretro/options.c)
target_include_directories(armsnes_libretro PRIVATE src shared/libretro)
target_link_libraries(armsnes_libretro armsnes ZLIB::ZLIB m)
set_target_properties(armsnes_libretro PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
if(NOT APPLE AND NOT WIN32)
	target_link_options(armsnes_libretro PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/shared/libretro/link.T -Wl,--no-undefined)
endif()
# Renderer set to OpenGL or Vulkan (libretro/gpu.c) draws Fast mode's lines on the frontend's GPU and hands
# the picture over as a hardware frame.
if(ARMSNES_GPU)
	target_sources(armsnes_libretro PRIVATE libretro/gpu.c)
	target_compile_definitions(armsnes_libretro PRIVATE ARMSNES_HW)
	armulators_spirv(armsnes_libretro src/shaders/ppu.vert src/shaders/present.frag)
	target_link_libraries(armsnes_libretro armsnes-gpu)
	set_target_properties(armsnes_libretro PROPERTIES LINKER_LANGUAGE CXX)
endif()

# armsnes, the standalone app: Armulators' (armulators/app, the only part that needs the submodule) with
# the core linked in, named by app.cmake
option(ARMSNES_APP "Build armsnes, the standalone SDL2 app" OFF)
if(ARMSNES_APP)
	# The app's Vulkan and OpenGL drivers (gfx) are built on C++. Without a C++ compiler the app draws with
	# SDL's renderer only, and the NTSC and PAL filter runs on the CPU.
	include(CheckLanguage)
	check_language(CXX)
	if(CMAKE_CXX_COMPILER)
		enable_language(CXX)
	endif()
	add_subdirectory(armulators)
	armulators_app(armsnes-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c libretro/composite.c libretro/zip.c app/hooks.c app/composite-gfx.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src
		LIBS armsnes armulators-libretro ZLIB::ZLIB m)
	# Shader for the NTSC and PAL filter on the Vulkan and OpenGL drivers (app/composite-gfx.c).
	if(ARMULATORS_APP_GFX)
		armulators_spirv(armsnes-app ${CMAKE_CURRENT_SOURCE_DIR}/app/gfx/composite.frag)
	endif()
	# The app gets Renderer OpenGL and Vulkan too (libretro/gpu.c), using its drivers' context or device.
	if(ARMSNES_GPU)
		target_sources(armsnes-app PRIVATE libretro/gpu.c)
		target_compile_definitions(armsnes-app PRIVATE ARMSNES_HW)
		armulators_spirv(armsnes-app ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/ppu.vert ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/present.frag)
		target_link_libraries(armsnes-app armsnes-gpu)
	endif()
endif()

add_executable(coretest tests/coretest.c)
target_include_directories(coretest PRIVATE shared/libretro)
target_link_libraries(coretest ${CMAKE_DL_LIBS})
# coretest's HW=gl runs the core's Renderer OpenGL on an EGL context with no window.
find_library(CORETEST_EGL EGL)
if(ARMSNES_GPU AND CORETEST_EGL)
	target_compile_definitions(coretest PRIVATE CORETEST_GL)
	target_link_libraries(coretest ${CORETEST_EGL})
endif()
# coretest's HW=vk runs the core's Renderer Vulkan on a gfx device that plays the part of the frontend.
if(ARMSNES_GPU)
	target_compile_definitions(coretest PRIVATE CORETEST_VK)
	target_link_libraries(coretest armulators-gfx)
	armulators_spirv(coretest src/shaders/ppu.vert tests/show.frag)
	set_target_properties(coretest PROPERTIES LINKER_LANGUAGE CXX)
endif()
