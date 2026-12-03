/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// Checks Fast mode's line renderer on the GPU (src/gpuppu.c) against the CPU one (fastppu_render.c
// through fastPpuLine), without a game. It draws frames of random VRAM, CGRAM (changed between lines the
// way HDMA does), registers and sprites, and compares every canvas pixel. Some rows are passed through as
// the CPU drew them.
//
// GPUPPU_FRAMES (default 40), GPUPPU_SEED (default 1), GPUPPU_MODE (0-5 or 7, to test only that BG mode),
// GPUPPU_VULKAN=1 for Vulkan (otherwise GL through EGL with no window), GPUPPU_VALIDATION=1 for Khronos'
// validation layer. Exits with 1 if anything differs. GPUPPU_BREAK=1 gives the GPU each line's BG1 scroll
// off by one, which has to show up as a difference. That checks the test itself.
#include "gfx-host.h"
#include "gpuppu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ROWS = 239 };

static uint32_t state;

static uint32_t next(void) {
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

static unsigned pick(unsigned n) {
	return next() % n;
}

static bool chance(unsigned in) {
	return pick(in) == 0;
}

static int signed13(void) {
	return (int) ((next() & 0x1FFF) << 19) >> 19;
}

static uint16_t vram[0x10000];
static uint16_t cgram[ROWS][256];
static uint32_t drawn[ROWS][512];
static struct FastPpuLine lines[ROWS];

static const char* modeName(unsigned mode) {
	static const char* const names[8] = { "0", "1", "2 (offset-per-tile)", "3", "4 (offset-per-tile)", "5 (hires)", "6", "7" };
	return names[mode & 7];
}

// Fills a line with random registers and sprites. The mode is one of those Fast mode draws, or the one
// asked for.
static void randomLine(struct FastPpuLine* l, unsigned y, int mode) {
	static const unsigned modes[] = { 0, 1, 2, 3, 4, 5, 7 };
	memset(l, 0, sizeof *l);
	unsigned const m = mode >= 0 ? (unsigned) mode : modes[pick(7)];
	l->bgMode = (uint8_t) (m | pick(2) << 3 | pick(16) << 4);
	l->mosaic = chance(4) ? (uint8_t) (pick(16) << 4 | pick(16)) : 0;
	l->mosaicYOffset = (uint8_t) pick(16);
	for (int n = 0; n < 4; ++n) {
		l->bgsc[n] = (uint8_t) next();
		l->bghofs[n] = (uint16_t) (next() & 0x3FF);
		l->bgvofs[n] = (uint16_t) (next() & 0x3FF);
	}
	l->bgnba[0] = (uint8_t) next(), l->bgnba[1] = (uint8_t) next();
	l->m7sel = (uint8_t) (next() & 0xC3);
	for (int k = 0; k < 4; ++k) {
		l->m7Matrix[k] = (int16_t) next();
	}
	l->m7Center[0] = (int16_t) signed13(), l->m7Center[1] = (int16_t) signed13();
	l->m7hofs = (int16_t) signed13(), l->m7vofs = (int16_t) signed13();
	for (int k = 0; k < 3; ++k) {
		l->wmSettings[k] = (uint8_t) next();
	}
	for (int w = 0; w < 2; ++w) {
		l->windowPos[w][0] = (uint8_t) next(), l->windowPos[w][1] = (uint8_t) next();
	}
	l->wmLogic = (uint16_t) (next() & 0xFFF);
	l->msEnable = (uint8_t) (next() & 0x1F), l->ssEnable = (uint8_t) (next() & 0x1F);
	l->wmMainEnable = (uint8_t) (next() & 0x1F), l->wmSubEnable = (uint8_t) (next() & 0x1F);
	l->cgwsel = (uint8_t) (next() & 0xF3);
	l->cgadsub = (uint8_t) next();
	l->fixedColor = (uint16_t) (next() & 0x7FFF);
	l->screenMode = (uint8_t) (next() & 0x4F);
	l->hiresFirstBlack = chance(10);
	l->brightness = pick(16) << 15;
	l->blank = chance(25);
	l->y = (uint16_t) y;
	l->field = (uint8_t) pick(2);
	l->spriteCount = chance(4) ? pick(FAST_PPU_SPRITES + 1) : pick(35);
	for (uint32_t i = 0; i < l->spriteCount; ++i) {
		struct FastPpuSprite* s = &l->sprites[i];
		s->x = (int16_t) ((int) pick(300) - 20);
		s->priority = (uint8_t) pick(4);
		s->palette = (uint8_t) (128 + 16 * pick(8));
		s->hflip = chance(2);
		s->data = next();
	}
}

int main(void) {
	int const frames = getenv("GPUPPU_FRAMES") ? atoi(getenv("GPUPPU_FRAMES")) : 40;
	int const mode = getenv("GPUPPU_MODE") ? atoi(getenv("GPUPPU_MODE")) : -1;
	state = getenv("GPUPPU_SEED") ? (uint32_t) strtoul(getenv("GPUPPU_SEED"), NULL, 0) : 1;
	state = state ? state : 1;
	struct GfxOwnHost own = { .vulkan = getenv("GPUPPU_VULKAN") && strcmp(getenv("GPUPPU_VULKAN"), "0"),
		                      .validation = getenv("GPUPPU_VALIDATION") && strcmp(getenv("GPUPPU_VALIDATION"), "0"),
		                      .application = "gpuppu-test" };
	struct GfxHost host = gfxOwnHost(&own);
	char error[256] = "";
	GfxDevice* d = host.make(host.user, error, sizeof error);
	struct GpuPpu* g = d ? gpuPpuCreate(d, ROWS, error, sizeof error) : NULL;
	GfxReadback* readback = g ? gfxCreateReadback(d, 512 * ROWS * 4) : NULL;
	if (!readback) {
		fprintf(stderr, "gpuppu-test: %s\n", error[0] ? error : gfxError(d));
		return 1;
	}
	printf("gpuppu-test: %s, %d frames\n", gfxCaps(d)->renderer, frames);
	bool const broken = getenv("GPUPPU_BREAK") && strcmp(getenv("GPUPPU_BREAK"), "0");
	unsigned long rowsCompared = 0, rowsDiffering = 0, rowsDrawn = 0, byMode[8][2] = { { 0 } };
	int told = 0;
	for (int f = 0; f < frames; ++f) {
		// Make VRAM's upper half a copy of its lower half. The CPU renderer reads a tile's last planes past
		// 32768 words, and those wrap round on the console (and on the GPU).
		for (int i = 0; i < 0x8000; ++i) {
			vram[i] = vram[i + 0x8000] = (uint16_t) next();
		}
		for (int i = 0; i < 256; ++i) {
			cgram[0][i] = (uint16_t) (next() & 0x7FFF);
		}
		gpuPpuBegin(g);
		for (unsigned r = 0; r < ROWS; ++r) {
			if (r) {
				memcpy(cgram[r], cgram[r - 1], sizeof cgram[r]);
				for (unsigned k = chance(3) ? 1 + pick(8) : 0; k; --k) {
					cgram[r][pick(256)] = (uint16_t) (next() & 0x7FFF);
				}
			}
			struct FastPpuLine* l = &lines[r];
			randomLine(l, r + 1, mode);
			l->vram = vram, l->cgram = cgram[r], l->out = drawn[r];
			fastPpuLine(l);
			if (r % 37 == 5) {
				gpuPpuRow(g, r, drawn[r]);
			} else if (broken) {
				struct FastPpuLine off = *l;
				off.bghofs[0] = (uint16_t) ((off.bghofs[0] + 1) & 0x3FF);
				gpuPpuLine(g, r, &off, r == 0);
			} else {
				gpuPpuLine(g, r, l, r == 0);
			}
		}
		GfxTexture* picture = gpuPpuDraw(g, ROWS);
		gfxReadTexture(d, readback, picture, 0, 0, 256, ROWS);
		const uint32_t* got = gfxReadbackWait(d, readback);
		if (!got) {
			fprintf(stderr, "gpuppu-test: no readback: %s\n", gfxError(d));
			return 1;
		}
		for (unsigned r = 0; r < ROWS; ++r) {
			const uint32_t* row = got + (size_t) r * 512;
			unsigned const m = lines[r].bgMode & 7;
			++rowsCompared;
			++byMode[m][0];
			for (int x = 1; x < 512; ++x) {
				if (drawn[r][x] != drawn[r][0]) {
					++rowsDrawn;
					break;
				}
			}
			int x = 0;
			while (x < 512 && row[x] == drawn[r][x]) {
				++x;
			}
			if (x == 512) {
				continue;
			}
			++rowsDiffering;
			++byMode[m][1];
			if (told++ < 12) {
				const struct FastPpuLine* l = &lines[r];
				printf("frame %d row %u (mode %s%s%s%s%s, mosaic %02x, cgwsel %02x, cgadsub %02x, screen %02x, %u sprites): x %d CPU %08x GPU %08x\n", f, r,
				       modeName(m), l->blank ? ", blank" : "", r % 37 == 5 ? ", the CPU's row" : "", (l->bgMode & 0xF0) ? ", 16x16 tiles" : "",
				       l->hiresFirstBlack ? ", first black" : "", l->mosaic, l->cgwsel, l->cgadsub, l->screenMode, l->spriteCount, x, drawn[r][x], row[x]);
			}
		}
		gfxFlush(d);
	}
	printf("gpuppu-test: %lu of %lu rows differ (%lu rows not all one value)\n", rowsDiffering, rowsCompared, rowsDrawn);
	unsigned long ownRows, anyRows;
	gpuPpuCounts(g, &ownRows, &anyRows);
	printf("  rows drawn by their mode's program %lu, by any mode's %lu\n", ownRows, anyRows);
	double parts[3];
	if (gpuPpuTimes(g, parts)) {
		printf("  GPU ms a frame (each read back): uploads %.3f, layers %.3f, mix %.3f\n", parts[0], parts[1], parts[2]);
	}
	for (unsigned m = 0; m < 8; ++m) {
		if (byMode[m][0]) {
			printf("  mode %s: %lu of %lu\n", modeName(m), byMode[m][1], byMode[m][0]);
		}
	}
	gfxDestroyReadback(d, readback);
	gpuPpuDestroy(g);
	host.drop(host.user, d);
	return rowsDiffering ? 1 : 0;
}
