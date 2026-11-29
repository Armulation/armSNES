/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Decodes the NTSC and PAL filter (libretro/composite.c) on the GPU with the app's Vulkan driver.
// The core then sends its frames unfiltered (compositeGpu) and says how to decode each one
// (compositeShown). The GPU decodes each new frame with the core's own tables (vk/composite.frag, the same
// way compositeLine does) into a picture of its own, three pixels per column and two rows per line, and
// draws it the way the core's picture would be drawn.

#include "frontend.h"
#include "app-hooks.h"

#include "../libretro/composite.h"

#ifdef APP_VULKAN

#include "draw.h"

#include <string.h>

#include "composite.frag.h"

// composite.frag's push constants.
struct Constants {
	int32_t x, y, width, height, columns, hires, interlace, pal, shift, scanlines;
};

// The program, the tables it decodes with for the current mode and region, the frame as the core sent it,
// and the decoded picture.
static struct {
	GfxDevice* device;
	GfxProgram* program;
	GfxBuffer *luma, *chroma;
	size_t tableBytes;
	int tablesMode;
	bool tablesPal, failed;
	GfxTexture *frame, *decoded;
	int frameWidth, frameHeight, decodedWidth, decodedHeight;
} C;

void compositeStop(void) {
	if (C.device) {
		gfxDestroyProgram(C.device, C.program);
		gfxDestroyBuffer(C.device, C.luma);
		gfxDestroyBuffer(C.device, C.chroma);
		gfxDestroyTexture(C.device, C.frame);
		gfxDestroyTexture(C.device, C.decoded);
	}
	memset(&C, 0, sizeof C);
	compositeGpu = false;
}

// If the program can't be made, the core goes back to filtering on the CPU.
static bool start(GfxDevice* d) {
	if (C.device == d && C.program) {
		return true;
	}
	compositeStop();
	C.device = d;
	C.program = drawVkProgram(&(struct GfxProgramInfo) {
		.fragment = { composite_frag, sizeof composite_frag },
		.bindings = { [0] = GFX_BIND_TEXTURE, [1] = GFX_BIND_STORAGE, [2] = GFX_BIND_STORAGE },
		.constantBytes = sizeof(struct Constants),
		.name = "the composite filter",
	});
	if (!C.program) {
		SDL_Log("Composite filter: %s", gfxError(d));
		compositeStop();
		C.failed = true;
		return false;
	}
	return true;
}

// Copies a table into a buffer in the GPU's own memory, its size rounded up to whole words.
static GfxBuffer* table(GfxDevice* d, const int16_t* values, size_t bytes) {
	GfxBuffer* const b = gfxCreateBuffer(d, &(struct GfxBufferInfo) { (bytes + 3) & ~(size_t) 3, GFX_BUFFER_STORAGE, GFX_MEMORY_GPU });
	if (b) {
		gfxUpdateBuffer(d, b, 0, values, bytes);
	}
	return b;
}

static bool decode(GfxDevice* d, const struct CompositeShown* s) {
	// Upload the tables, and again whenever the mode or the region changes.
	if (!C.luma || C.tablesMode != s->mode || C.tablesPal != s->pal) {
		gfxDestroyBuffer(d, C.luma);
		gfxDestroyBuffer(d, C.chroma);
		const int16_t *luma, *chroma;
		size_t const count = compositeTables(s->mode, s->pal, &luma, &chroma);
		C.tableBytes = count * sizeof(int16_t);
		C.luma = table(d, luma, C.tableBytes);
		C.chroma = chroma ? table(d, chroma, C.tableBytes) : NULL;
		C.tablesMode = s->mode, C.tablesPal = s->pal;
		if (!C.luma || (chroma && !C.chroma)) {
			return false;
		}
	}
	// Upload the frame's rows as the core sent them.
	int const width = (int) (s->hires ? 2 * s->columns : s->columns), height = (int) s->rows;
	if (!C.frame || C.frameWidth != width || C.frameHeight != height) {
		gfxDestroyTexture(d, C.frame);
		C.frame = gfxCreateTexture(d, &(struct GfxTextureInfo) { width, height, GFX_FORMAT_RGB565, GFX_TEXTURE_SAMPLED, 1 });
		C.frameWidth = width, C.frameHeight = height;
		if (!C.frame) {
			return false;
		}
	}
	gfxUploadTexture(d, C.frame, 0, 0, width, height, s->picture, (size_t) s->pitch * sizeof(uint16_t));
	// The decoded picture covers the part shown, in RGB565 like the core's.
	int const w = (int) s->width * 3, h = (int) s->height * 2;
	if (!C.decoded || C.decodedWidth != w || C.decodedHeight != h) {
		gfxDestroyTexture(d, C.decoded);
		C.decoded = gfxCreateTexture(d, &(struct GfxTextureInfo) { w, h, GFX_FORMAT_RGB565, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED, 1 });
		C.decodedWidth = w, C.decodedHeight = h;
		if (!C.decoded) {
			return false;
		}
	}
	struct GfxPass const pass = { .colors = { { C.decoded, GFX_DISCARD, false, { 0, 0, 0, 0 } } } };
	gfxBeginPass(d, &pass);
	struct GfxState const state = { .topology = GFX_TRIANGLE_STRIP };
	gfxUse(d, C.program, &state);
	struct Constants const k = { (int32_t) s->x, (int32_t) s->y, (int32_t) s->width, (int32_t) s->height, (int32_t) s->columns, s->hires,
		                         s->interlace, s->pal, (int32_t) s->shift, (int32_t) s->scanlines };
	gfxConstants(d, &k, sizeof k);
	gfxBindTexture(d, 0, C.frame, (struct GfxSampler) { GFX_NEAREST, GFX_CLAMP, GFX_CLAMP });
	gfxBindBuffer(d, 1, (GfxRef) { C.luma, 0 }, C.tableBytes);
	gfxBindBuffer(d, 2, (GfxRef) { C.chroma ? C.chroma : C.luma, 0 }, C.tableBytes);
	gfxDraw(d, 4, 0);
	gfxEndPass(d);
	return true;
}

bool compositePictureDrawVk(SDL_Rect to) {
	// The core sends its next frames unfiltered for this to decode.
	compositeGpu = !C.failed;
	int w, h;
	bool fresh;
	drawVkPictureTexture(&w, &h, &fresh);
	struct CompositeShown const s = compositeShown;
	if (C.failed || s.mode == COMPOSITE_OFF || !s.picture || !s.width || !s.height) {
		return false;
	}
	GfxDevice* const d = drawVkEffects();
	if (!start(d)) {
		return false;
	}
	if ((fresh || !C.decoded) && !decode(d, &s)) {
		// The core goes back to filtering on the CPU from the next frame.
		SDL_Log("Composite filter: %s", gfxError(d));
		C.failed = true;
		compositeGpu = false;
		return false;
	}
	drawVkTexture(C.decoded, to, settings.filter);
	return true;
}

#else

void compositeStop(void) {
}

bool compositePictureDrawVk(SDL_Rect to) {
	(void) to;
	return false;
}

#endif
