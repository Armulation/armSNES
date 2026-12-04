/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_SNES_LIBRETRO_GPU_H
#define ARQ_SNES_LIBRETRO_GPU_H

#include "libretro.h"

#include <stdbool.h>
#include <stdint.h>

// Renderer set to OpenGL or Vulkan (gpu.c). Asks for the frontend's GL context or Vulkan device as the game
// loads. Fast mode's lines are drawn on it (src/gpuppu.c), and every picture goes to the frontend as a
// hardware frame without a copy through the CPU. A picture the CPU made (for the filter, HD mode 7,
// widescreen, or crosshairs over it) is uploaded instead.
bool gpuAsk(retro_environment_t environment, retro_log_printf_t log, bool vulkan);
// Whether the context is there, so that frames go to it.
bool gpuOn(void);
// Starts a frame. Fast mode's lines go to the GPU, unless lines is false because the CPU makes the picture.
void gpuFrameStart(bool lines);
// Whether this frame's lines go to the GPU.
bool gpuLines(void);
// Makes the frame's picture from the canvas, h rows from row y at column x. Rows the GPU didn't draw (the
// S-PPU's) are taken from the canvas, colors come out as libretro.c's table makes them, and hi-res pairs are
// handled as blend says: 0 leaves them as they are, 1 blends them, 2 merges them into 256 columns. Returns
// the picture's width, 512, or 256 if it has no hi-res pixels.
unsigned gpuCanvasFrame(const uint32_t* canvas, unsigned width, unsigned x, unsigned y, unsigned h, int blend, const uint16_t colors[16][32]);
// Puts the part shown (libretro.c's shownPart, in the picture's pixels) into the frontend's picture.
void gpuCanvasShow(unsigned x, unsigned y, unsigned width, unsigned height);
// Puts a picture the CPU made (RGB565, pitch in pixels) into the frontend's picture instead.
void gpuShowPicture(const uint16_t* picture, unsigned pitch, unsigned width, unsigned height);

#endif
