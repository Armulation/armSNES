/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_SNES_GPUPPU_H
#define ARQ_SNES_GPUPPU_H

#include "fastppu.h"
#include "gfx.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Fast mode's line renderer on the GPU, through Arqulators' gfx on Vulkan or GL. It takes the lines in the
// form Fast mode's CPU renderer takes them (fastppu.h's FastPpuLine) and draws the frame's canvas rows to
// the values the CPU renderer would put in the canvas. shaders/ppu.frag draws each BG layer's pixels and the
// sprites' in one pass, in runs of rows with one BG mode, then mixes the screens in another pass. The CPU
// only keeps each line's registers and sprites, plus VRAM and CGRAM where they changed.
struct GpuPpu;

// rows is the most canvas rows a frame may give (576 at most).
struct GpuPpu* gpuPpuCreate(GfxDevice* device, int rows, char* error, size_t errorSize);
void gpuPpuDestroy(struct GpuPpu* g);

// Starts a frame with no rows given yet.
void gpuPpuBegin(struct GpuPpu* g);
// Gives a canvas row to draw from line, with VRAM and CGRAM as they are now. vramChanged is set when VRAM
// may differ from the last line's, and a frame's first line always counts as changed. Doesn't take hdScale
// or wide lines. Returns false if the row can't be drawn because it would need more VRAM versions than are
// kept. The CPU then draws the row and gives it with gpuPpuRow.
bool gpuPpuLine(struct GpuPpu* g, unsigned row, const struct FastPpuLine* line, bool vramChanged);
// Whether the frame has been given the row yet.
bool gpuPpuGiven(struct GpuPpu* g, unsigned row);
// Whether any line given this frame is hi-res (modes 5 and 6, or pseudo hi-res), so its pixel pairs may
// differ.
bool gpuPpuHires(struct GpuPpu* g);
// Gives a canvas row the CPU drew. Its 512 pixels are passed through as they are.
void gpuPpuRow(struct GpuPpu* g, unsigned row, const uint32_t* pixels);
// Draws the frame. Returns the canvas values of rows 0 to rows - 1 in an RG32UI texture 256 wide, with 0 in
// rows that weren't given. Each texel holds a pair of canvas pixels, so its bytes read as an R32UI texture
// 512 wide. The texture is the GPU's own and holds the frame until the next draw.
GfxTexture* gpuPpuDraw(struct GpuPpu* g, unsigned rows);
// Counts the rows drawn so far with their BG mode's own program and with the any-mode one. The any-mode
// program draws while a mode's own is being made, and in frames that change mode many times.
void gpuPpuCounts(struct GpuPpu* g, unsigned long* ownRows, unsigned long* anyRows);
// If the GPU has timers, gives the average milliseconds per frame so far for the uploads, the layers' pass
// and the mix pass. Returns false until each of them has a time.
bool gpuPpuTimes(struct GpuPpu* g, double ms[3]);

#endif
