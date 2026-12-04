/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gpuppu.h"

#include "ppu.frag.h"
#include "rows.vert.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Words per line (shaders/ppu.frag reads them at these positions), words for the sprites (two each), and
// VRAM with the number of versions a frame can keep. VRAM only changes while the picture is blanked or
// between frames, so a frame mostly has one version.
enum { LINE_WORDS = 32, SPRITE_WORDS = 2 * FAST_PPU_SPRITES, VRAM_WORDS = 32768, VRAM_VERSIONS = 4 };
enum { FLAG_BLANK = 1u << 17, FLAG_FIRST_BLACK = 1u << 18, FLAG_CPU = 1u << 19 };
// ANY_MODE is ppu.frag's MODE for rows of any mode. MOST_RUNS is the most runs of one mode a frame is drawn
// in before the whole frame is drawn as a single any-mode run. The STAGEs are ppu.frag's STAGE values.
enum { ANY_MODE = 8, MOST_RUNS = 8 };
enum { STAGE_LAYER, STAGE_OBJ, STAGE_MIX };
// How many BG layers each mode has, counting mode 7's EXTBG layer as its second.
static const int modeLayers[9] = { 4, 3, 2, 2, 2, 2, 2, 2, 4 };

struct GpuPpu {
	GfxDevice* device;
	int rows;
	GfxProgram* program;
	// layers holds each BG layer's pixels (256 columns each) and then the sprites'. The canvas is mixed from it.
	GfxTexture *lines, *sprites, *vram, *cgram, *cpuRows, *layers, *target;
	// What the frame has been given, staged for upload: rows of words, VRAM and CGRAM versions, and the
	// CPU's rows.
	uint32_t* lineWords;
	uint32_t* spriteWords;
	uint16_t* vramStage;
	uint16_t* cgramStage;
	uint32_t* cpuStage;
	bool* given;
	bool* cpu;
	int vramVersions, cgramVersions;
	bool hires;
	// The most sprites any given line has, so only that many sprites' words are uploaded.
	uint32_t mostSprites;
	// Rows drawn with their mode's own program and with the any-mode one, and the modes whose own program has
	// been asked for.
	unsigned long ownRows, anyRows;
	bool modePrepared[ANY_MODE];
	// Timers for the uploads, the layers and the mix, if the GPU has them (gpuPpuTimes), and their sums.
	GfxTimer* timers[3];
	uint64_t timeSums[3];
	unsigned long timed[3];
};

static GfxTexture* texture(GfxDevice* d, int width, int height, enum GfxFormat format, unsigned usage) {
	return gfxCreateTexture(d, &(struct GfxTextureInfo) { width, height, format, usage, 1 });
}

struct GpuPpu* gpuPpuCreate(GfxDevice* device, int rows, char* error, size_t errorSize) {
	struct GpuPpu* g = calloc(1, sizeof *g);
	if (!g) {
		snprintf(error, errorSize, "out of memory");
		return NULL;
	}
	g->device = device, g->rows = rows;
	g->lineWords = calloc((size_t) rows * LINE_WORDS, sizeof *g->lineWords);
	g->spriteWords = calloc((size_t) rows * SPRITE_WORDS, sizeof *g->spriteWords);
	g->vramStage = calloc((size_t) VRAM_VERSIONS * VRAM_WORDS, sizeof *g->vramStage);
	g->cgramStage = calloc((size_t) rows * 256, sizeof *g->cgramStage);
	g->cpuStage = calloc((size_t) rows * 512, sizeof *g->cpuStage);
	g->given = calloc((size_t) rows, sizeof *g->given);
	g->cpu = calloc((size_t) rows, sizeof *g->cpu);
	g->program = gfxCreateProgram(device, &(struct GfxProgramInfo) {
	                                          .vertex = GFX_CODE(rows_vert),
	                                          .fragment = GFX_CODE(ppu_frag),
	                                          .bindings = { GFX_BIND_TEXTURE, GFX_BIND_TEXTURE, GFX_BIND_TEXTURE, GFX_BIND_TEXTURE, GFX_BIND_TEXTURE,
	                                                        GFX_BIND_TEXTURE },
	                                          .constantBytes = 16,
	                                          .specs = 3,
	                                          .name = "snes ppu",
	                                      });
	g->lines = texture(device, LINE_WORDS, rows, GFX_FORMAT_R32UI, GFX_TEXTURE_SAMPLED);
	g->sprites = texture(device, SPRITE_WORDS, rows, GFX_FORMAT_R32UI, GFX_TEXTURE_SAMPLED);
	g->vram = texture(device, 256, 128 * VRAM_VERSIONS, GFX_FORMAT_R16UI, GFX_TEXTURE_SAMPLED);
	g->cgram = texture(device, 256, rows, GFX_FORMAT_R16UI, GFX_TEXTURE_SAMPLED);
	g->cpuRows = texture(device, 256, rows, GFX_FORMAT_RG32UI, GFX_TEXTURE_SAMPLED);
	g->layers = texture(device, 5 * 256, rows, GFX_FORMAT_RG32UI, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED);
	g->target = texture(device, 256, rows, GFX_FORMAT_RG32UI, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED);
	if (!g->lineWords || !g->spriteWords || !g->vramStage || !g->cgramStage || !g->cpuStage || !g->given || !g->cpu || !g->program || !g->lines ||
	    !g->sprites || !g->vram || !g->cgram || !g->cpuRows || !g->layers || !g->target) {
		snprintf(error, errorSize, "%s", g->program && g->target ? "out of memory" : gfxError(device));
		gpuPpuDestroy(g);
		return NULL;
	}
	for (int t = 0; t < 3 && gfxCaps(device)->timers; ++t) {
		g->timers[t] = gfxCreateTimer(device);
	}
	// Make the pipelines for the sprites, the mix and the any-mode layers up front. Each mode's own pipelines
	// are made when a frame first uses the mode, and these draw in the meantime.
	struct GfxLayout const layout = { .colors = { GFX_FORMAT_RG32UI } };
	gfxPrepare(device, g->program, &(struct GfxState) { .specs = { ANY_MODE, STAGE_OBJ } }, &layout);
	gfxPrepare(device, g->program, &(struct GfxState) { .specs = { ANY_MODE, STAGE_MIX } }, &layout);
	for (int n = 0; n < modeLayers[ANY_MODE]; ++n) {
		gfxPrepare(device, g->program, &(struct GfxState) { .specs = { ANY_MODE, STAGE_LAYER, (uint32_t) n } }, &layout);
	}
	return g;
}

void gpuPpuDestroy(struct GpuPpu* g) {
	if (!g) {
		return;
	}
	GfxTexture* const textures[] = { g->lines, g->sprites, g->vram, g->cgram, g->cpuRows, g->layers, g->target };
	for (size_t i = 0; i < sizeof textures / sizeof *textures; ++i) {
		if (textures[i]) {
			gfxDestroyTexture(g->device, textures[i]);
		}
	}
	if (g->program) {
		gfxDestroyProgram(g->device, g->program);
	}
	for (int t = 0; t < 3; ++t) {
		if (g->timers[t]) {
			gfxDestroyTimer(g->device, g->timers[t]);
		}
	}
	free(g->lineWords);
	free(g->spriteWords);
	free(g->vramStage);
	free(g->cgramStage);
	free(g->cpuStage);
	free(g->given);
	free(g->cpu);
	free(g);
}

void gpuPpuBegin(struct GpuPpu* g) {
	memset(g->given, 0, (size_t) g->rows * sizeof *g->given);
	g->vramVersions = g->cgramVersions = 0;
	g->hires = false;
	g->mostSprites = 0;
}

// Returns the line's VRAM version: the last one kept, or a new one if VRAM changed. Returns -1 if there's no
// room for another.
static int vramVersion(struct GpuPpu* g, const uint16_t* vram, bool changed) {
	uint16_t* last = g->vramVersions ? g->vramStage + (size_t) (g->vramVersions - 1) * VRAM_WORDS : NULL;
	if (last && (!changed || !memcmp(last, vram, VRAM_WORDS * sizeof *vram))) {
		return g->vramVersions - 1;
	}
	if (g->vramVersions == VRAM_VERSIONS) {
		return -1;
	}
	memcpy(g->vramStage + (size_t) g->vramVersions * VRAM_WORDS, vram, VRAM_WORDS * sizeof *vram);
	return g->vramVersions++;
}

// Returns the line's CGRAM version, adding a new one if it differs from the last line's. HDMA can change
// colors between lines.
static uint32_t cgramVersion(struct GpuPpu* g, const uint16_t* cgram) {
	uint16_t* last = g->cgramVersions ? g->cgramStage + (size_t) (g->cgramVersions - 1) * 256 : NULL;
	if (last && !memcmp(last, cgram, 256 * sizeof *cgram)) {
		return (uint32_t) g->cgramVersions - 1;
	}
	if (g->cgramVersions == g->rows) {
		return (uint32_t) g->cgramVersions - 1;
	}
	memcpy(g->cgramStage + (size_t) g->cgramVersions * 256, cgram, 256 * sizeof *cgram);
	return (uint32_t) g->cgramVersions++;
}

static uint32_t u16(int value) {
	return (uint32_t) (uint16_t) value;
}

bool gpuPpuGiven(struct GpuPpu* g, unsigned row) {
	return row < (unsigned) g->rows && g->given[row];
}

bool gpuPpuHires(struct GpuPpu* g) {
	return g->hires;
}

void gpuPpuCounts(struct GpuPpu* g, unsigned long* ownRows, unsigned long* anyRows) {
	*ownRows = g->ownRows, *anyRows = g->anyRows;
}

// Collects the times the GPU has finished measuring.
static void timesTaken(struct GpuPpu* g) {
	for (int t = 0; t < 3; ++t) {
		for (uint64_t ns; g->timers[t] && gfxTimerTake(g->device, g->timers[t], &ns); g->timeSums[t] += ns, ++g->timed[t]) {
		}
	}
}

bool gpuPpuTimes(struct GpuPpu* g, double ms[3]) {
	timesTaken(g);
	for (int t = 0; t < 3; ++t) {
		if (!g->timed[t]) {
			return false;
		}
		ms[t] = (double) g->timeSums[t] / 1e6 / (double) g->timed[t];
	}
	return true;
}

static void timerStart(struct GpuPpu* g, int t) {
	if (g->timers[t]) {
		gfxTimerStart(g->device, g->timers[t]);
	}
}

static void timerStop(struct GpuPpu* g, int t) {
	if (g->timers[t]) {
		gfxTimerStop(g->device, g->timers[t]);
	}
}

bool gpuPpuLine(struct GpuPpu* g, unsigned row, const struct FastPpuLine* l, bool vramChanged) {
	if (row >= (unsigned) g->rows) {
		return false;
	}
	int const version = l->blank ? 0 : vramVersion(g, l->vram, vramChanged || !g->vramVersions);
	if (version < 0) {
		return false;
	}
	uint32_t* w = g->lineWords + (size_t) row * LINE_WORDS;
	memset(w, 0, LINE_WORDS * sizeof *w);
	w[0] = l->bgMode | (uint32_t) l->mosaic << 8 | (uint32_t) l->mosaicYOffset << 16 | (uint32_t) l->screenMode << 24;
	w[1] = l->bgsc[0] | (uint32_t) l->bgsc[1] << 8 | (uint32_t) l->bgsc[2] << 16 | (uint32_t) l->bgsc[3] << 24;
	w[2] = l->bgnba[0] | (uint32_t) l->bgnba[1] << 8 | (uint32_t) l->m7sel << 16 | (uint32_t) l->cgwsel << 24;
	w[3] = l->bghofs[0] | (uint32_t) l->bghofs[1] << 16;
	w[4] = l->bghofs[2] | (uint32_t) l->bghofs[3] << 16;
	w[5] = l->bgvofs[0] | (uint32_t) l->bgvofs[1] << 16;
	w[6] = l->bgvofs[2] | (uint32_t) l->bgvofs[3] << 16;
	w[7] = u16(l->m7Matrix[0]) | u16(l->m7Matrix[1]) << 16;
	w[8] = u16(l->m7Matrix[2]) | u16(l->m7Matrix[3]) << 16;
	w[9] = u16(l->m7Center[0]) | u16(l->m7Center[1]) << 16;
	w[10] = u16(l->m7hofs) | u16(l->m7vofs) << 16;
	w[11] = l->wmSettings[0] | (uint32_t) l->wmSettings[1] << 8 | (uint32_t) l->wmSettings[2] << 16 | (uint32_t) l->cgadsub << 24;
	w[12] = l->windowPos[0][0] | (uint32_t) l->windowPos[0][1] << 8 | (uint32_t) l->windowPos[1][0] << 16 | (uint32_t) l->windowPos[1][1] << 24;
	w[13] = l->wmLogic | (uint32_t) l->fixedColor << 16;
	w[14] = l->msEnable | (uint32_t) l->ssEnable << 8 | (uint32_t) l->wmMainEnable << 16 | (uint32_t) l->wmSubEnable << 24;
	w[15] = l->y | (uint32_t) (l->field & 1) << 16 | (l->blank ? FLAG_BLANK : 0) | (l->hiresFirstBlack ? FLAG_FIRST_BLACK : 0);
	w[16] = l->brightness;
	uint32_t const count = l->spriteCount < FAST_PPU_SPRITES ? l->spriteCount : FAST_PPU_SPRITES;
	w[17] = count;
	g->mostSprites = count > g->mostSprites ? count : g->mostSprites;
	if (!l->blank) {
		w[18] = (uint32_t) version;
		w[19] = cgramVersion(g, l->cgram);
	}
	uint32_t* s = g->spriteWords + (size_t) row * SPRITE_WORDS;
	for (uint32_t i = 0; i < count; ++i) {
		const struct FastPpuSprite* t = &l->sprites[i];
		s[2 * i] = u16(t->x) | (uint32_t) (t->priority & 3) << 16 | (t->hflip ? 1u << 18 : 0) | (uint32_t) t->palette << 24;
		s[2 * i + 1] = t->data;
	}
	g->given[row] = true;
	g->cpu[row] = false;
	g->hires |= !l->blank && ((l->bgMode & 7) == 5 || (l->bgMode & 7) == 6 || (l->screenMode & 0x08));
	return true;
}

void gpuPpuRow(struct GpuPpu* g, unsigned row, const uint32_t* pixels) {
	if (row >= (unsigned) g->rows) {
		return;
	}
	uint32_t* w = g->lineWords + (size_t) row * LINE_WORDS;
	memset(w, 0, LINE_WORDS * sizeof *w);
	w[15] = FLAG_CPU;
	memcpy(g->cpuStage + (size_t) row * 512, pixels, 512 * sizeof *pixels);
	g->given[row] = true;
	g->cpu[row] = true;
}

// Draws the program over columns x to x + 255 and rows y to y + rows - 1 of a target width wide and height
// high. rows.vert makes a quad for each pair of rows, an even row and the one after it.
static void draw(GfxDevice* d, GfxProgram* program, const struct GfxState* state, GfxTexture* const bound[6], int x, int y, int rows, int width,
                 int height) {
	gfxUse(d, program, state);
	for (int b = 0; b < 6; ++b) {
		gfxBindTexture(d, b, bound[b], (struct GfxSampler) { 0 });
	}
	int32_t const at[4] = { y, x, width, height };
	gfxConstants(d, at, sizeof at);
	gfxScissor(d, x, y, 256, rows);
	gfxDraw(d, 6 * ((y + rows + 1) / 2 - y / 2), 0);
}

GfxTexture* gpuPpuDraw(struct GpuPpu* g, unsigned rows) {
	GfxDevice* const d = g->device;
	rows = rows < (unsigned) g->rows ? rows : (unsigned) g->rows;
	if (!rows) {
		return g->target;
	}
	// Rows that weren't given come out black: a blank line with nothing in its words gives zeros, the same as
	// a row of black from the CPU, without uploading one.
	for (unsigned r = 0; r < rows; ++r) {
		if (!g->given[r]) {
			uint32_t* w = g->lineWords + (size_t) r * LINE_WORDS;
			memset(w, 0, LINE_WORDS * sizeof *w);
			w[15] = FLAG_BLANK;
			g->given[r] = true;
			g->cpu[r] = false;
		}
	}
	timesTaken(g);
	timerStart(g, 0);
	gfxUploadTexture(d, g->lines, 0, 0, LINE_WORDS, (int) rows, g->lineWords, 0);
	if (g->mostSprites) {
		gfxUploadTexture(d, g->sprites, 0, 0, (int) (2 * g->mostSprites), (int) rows, g->spriteWords, SPRITE_WORDS * sizeof *g->spriteWords);
	}
	if (g->vramVersions) {
		gfxUploadTexture(d, g->vram, 0, 0, 256, 128 * g->vramVersions, g->vramStage, 0);
	}
	if (g->cgramVersions) {
		gfxUploadTexture(d, g->cgram, 0, 0, 256, g->cgramVersions, g->cgramStage, 0);
	}
	// The CPU's rows go up a run of them at a time.
	for (unsigned r = 0; r < rows;) {
		if (!g->cpu[r]) {
			++r;
			continue;
		}
		unsigned end = r + 1;
		while (end < rows && g->cpu[end]) {
			++end;
		}
		gfxUploadTexture(d, g->cpuRows, 0, (int) r, 256, (int) (end - r), g->cpuStage + (size_t) r * 512, 0);
		r = end;
	}
	timerStop(g, 0);
	// Split the rows into runs of one BG mode, each drawn with that mode's program. Rows the CPU drew and blank
	// rows go with whatever run they fall in. The any-mode program draws instead if a mode's own isn't made
	// yet, or if there are too many runs.
	unsigned starts[MOST_RUNS + 1];
	uint32_t modes[MOST_RUNS];
	int runs = 0;
	for (unsigned r = 0; r < rows; ++r) {
		const uint32_t* w = g->lineWords + (size_t) r * LINE_WORDS;
		if (w[15] & (FLAG_CPU | FLAG_BLANK)) {
			continue;
		}
		uint32_t const mode = w[0] & 7;
		if (!runs || mode != modes[runs - 1]) {
			if (runs == MOST_RUNS) {
				runs = 0;
				break;
			}
			starts[runs] = runs ? r : 0, modes[runs++] = mode;
		}
	}
	if (!runs) {
		starts[0] = 0, modes[0] = ANY_MODE, runs = 1;
	}
	starts[runs] = rows;
	// Draw the layers' pixels, one draw for each layer of each run into that layer's 256 columns, and then the
	// sprites'. Then mix the canvas from them. While the layers are drawn, layerTex's binding holds a stand-in.
	struct GfxLayout const layout = { .colors = { GFX_FORMAT_RG32UI } };
	GfxTexture* bound[] = { g->lines, g->sprites, g->vram, g->cgram, g->cpuRows, g->cpuRows };
	for (int run = 0; run < runs; ++run) {
		uint32_t const mode = modes[run];
		if (mode != ANY_MODE && !g->modePrepared[mode]) {
			g->modePrepared[mode] = true;
			for (int n = 0; n < modeLayers[mode]; ++n) {
				gfxPrepare(d, g->program, &(struct GfxState) { .specs = { mode, STAGE_LAYER, (uint32_t) n } }, &layout);
			}
		}
	}
	timerStart(g, 1);
	gfxBeginPass(d, &(struct GfxPass) { .colors = { { g->layers, GFX_DISCARD, false, { 0 } } } });
	for (int run = 0; run < runs; ++run) {
		int const count = (int) (starts[run + 1] - starts[run]);
		uint32_t const mode = modes[run];
		for (int n = 0; n < modeLayers[mode]; ++n) {
			struct GfxState state = { .specs = { mode, STAGE_LAYER, (uint32_t) n } };
			if (!gfxPrepared(d, g->program, &state, &layout)) {
				state.specs[0] = ANY_MODE;
			}
			if (n == 0) {
				*(state.specs[0] == ANY_MODE ? &g->anyRows : &g->ownRows) += (unsigned long) count;
			}
			draw(d, g->program, &state, bound, n * 256, (int) starts[run], count, 5 * 256, g->rows);
		}
	}
	draw(d, g->program, &(struct GfxState) { .specs = { ANY_MODE, STAGE_OBJ } }, bound, 4 * 256, 0, (int) rows, 5 * 256, g->rows);
	gfxEndPass(d);
	timerStop(g, 1);
	bound[5] = g->layers;
	timerStart(g, 2);
	gfxBeginPass(d, &(struct GfxPass) { .colors = { { g->target, GFX_DISCARD, false, { 0 } } } });
	draw(d, g->program, &(struct GfxState) { .specs = { ANY_MODE, STAGE_MIX } }, bound, 0, 0, (int) rows, 256, g->rows);
	gfxEndPass(d);
	timerStop(g, 2);
	return g->target;
}
