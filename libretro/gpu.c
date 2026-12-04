/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gpu.h"

#include "gfx-gl.h"
#include "gfx-vulkan.h"
#include "gpuppu.h"
#include "snes.h"

#include "ppu.vert.h"
#include "present.frag.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static retro_environment_t environment;
static retro_log_printf_t logPrintf;
static struct retro_hw_render_callback hw;
static const struct retro_hw_render_interface_vulkan* vulkan;
static GfxDevice* device;
static struct GpuPpu* lines;
static GfxProgram* present;
// libretro.c's color table as last uploaded, and the texture holding it.
static GfxTexture* colorTable;
static uint16_t colorsSent[16][32];
static bool colorsReady;
// A picture the CPU made, on its way to the frontend's.
static GfxTexture* cpuPicture;
static int cpuPictureWidth, cpuPictureHeight;
static bool linesOn;
// Compiled GPU programs (GL program binaries, Vulkan pipelines) are kept in system/arqSNES/cache, the way
// arqPSX keeps its own, so a game started again doesn't compile them again.
static char cacheDir[4096];

static void gfxSaid(void* user, const char* message) {
	(void) user;
	if (logPrintf) {
		logPrintf(RETRO_LOG_WARN, "arqSNES: gfx: %s\n", message);
	}
}

static void* glProc(const char* name) {
	return (void*) hw.get_proc_address(name);
}

static void stop(void) {
	ppuSetGpuSink(NULL);
	linesOn = false;
	if (device) {
		gpuPpuDestroy(lines);
		if (present) {
			gfxDestroyProgram(device, present);
		}
		if (colorTable) {
			gfxDestroyTexture(device, colorTable);
		}
		if (cpuPicture) {
			gfxDestroyTexture(device, cpuPicture);
		}
		gfxDestroy(device);
	}
	device = NULL, lines = NULL, present = NULL, colorTable = NULL, cpuPicture = NULL;
	cpuPictureWidth = cpuPictureHeight = 0;
	colorsReady = false;
}

static void start(GfxDevice* made, const char* error) {
	if (!made) {
		if (logPrintf) {
			logPrintf(RETRO_LOG_ERROR, "arqSNES: GPU renderer: %s; nothing is shown\n", error);
		}
		return;
	}
	char why[256] = "";
	device = made;
	lines = gpuPpuCreate(made, CANVAS_HEIGHT, why, sizeof why);
	present = gfxCreateProgram(made, &(struct GfxProgramInfo) { .vertex = GFX_CODE(ppu_vert),
	                                                           .fragment = GFX_CODE(present_frag),
	                                                           .bindings = { GFX_BIND_TEXTURE, GFX_BIND_TEXTURE },
	                                                           .constantBytes = 16,
	                                                           .name = "snes present" });
	colorTable = gfxCreateTexture(made, &(struct GfxTextureInfo) { 32, 16, GFX_FORMAT_R16UI, GFX_TEXTURE_SAMPLED, 1 });
	if (!lines || !present || !colorTable) {
		if (logPrintf) {
			logPrintf(RETRO_LOG_ERROR, "arqSNES: GPU renderer: %s\n", why[0] ? why : gfxError(made));
		}
		stop();
		return;
	}
	if (logPrintf) {
		logPrintf(RETRO_LOG_INFO, "arqSNES: Fast mode's lines drawn on %s\n", gfxCaps(made)->renderer);
	}
}

static void glReset(void) {
	char error[256] = "";
	struct GfxGlOptions const options = { .getProcAddress = glProc, .log = gfxSaid, .cacheDirectory = cacheDir[0] ? cacheDir : NULL };
	stop();
	start(gfxGlCreate(&options, error, sizeof error), error);
}

static void vulkanReset(void) {
	char error[256] = "the frontend's Vulkan interface is missing or of another version";
	stop();
	vulkan = NULL;
	if (!environment(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*) &vulkan) || !vulkan ||
	    vulkan->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN || vulkan->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION) {
		start(NULL, error);
		return;
	}
	start(gfxVkCreateLibretro(vulkan, &(struct GfxVkOptions) { .log = gfxSaid, .cacheDirectory = cacheDir[0] ? cacheDir : NULL }, error, sizeof error),
	      error);
}

static void contextDestroy(void) {
	stop();
	vulkan = NULL;
}

bool gpuAsk(retro_environment_t env, retro_log_printf_t log, bool wantVulkan) {
	environment = env, logPrintf = log;
	const char* system = NULL;
	cacheDir[0] = 0;
	if (env(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system) && system) {
		snprintf(cacheDir, sizeof cacheDir, "%s/arqSNES", system);
		mkdir(cacheDir, 0755);
		snprintf(cacheDir, sizeof cacheDir, "%s/arqSNES/cache", system);
		mkdir(cacheDir, 0755);
	}
	hw = (struct retro_hw_render_callback) { 0 };
	hw.context_destroy = contextDestroy;
	if (wantVulkan) {
		hw.context_type = RETRO_HW_CONTEXT_VULKAN;
		hw.version_major = VK_API_VERSION_1_0;
		hw.context_reset = vulkanReset;
		if (!env(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
			hw.context_type = RETRO_HW_CONTEXT_NONE;
			return false;
		}
		// Where the frontend lets the core have a say in making the device, ask for what gfx draws better with.
		struct retro_hw_render_context_negotiation_interface support = { RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN, 0 };
		if (env(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support) && support.interface_version >= 2) {
			static const VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "arqSNES", 1, "arqSNES", 1, VK_API_VERSION_1_1 };
			env(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void*) gfxVkNegotiation(&app));
		}
		return true;
	}
	// Ask for a context like the frontend's: GLES 3.0, or a 3.3 core profile. Both run GLSL ES 3.00 shaders.
	unsigned preferred = RETRO_HW_CONTEXT_NONE;
	env(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
	bool const core = preferred == RETRO_HW_CONTEXT_OPENGL_CORE || preferred == RETRO_HW_CONTEXT_OPENGL;
	hw.context_type = core ? RETRO_HW_CONTEXT_OPENGL_CORE : RETRO_HW_CONTEXT_OPENGLES3;
	hw.version_major = 3;
	hw.version_minor = core ? 3 : 0;
	hw.context_reset = glReset;
	hw.bottom_left_origin = true;
	if (env(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		return true;
	}
	hw.context_type = core ? RETRO_HW_CONTEXT_OPENGLES3 : RETRO_HW_CONTEXT_OPENGL_CORE;
	hw.version_minor = core ? 0 : 3;
	if (env(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		return true;
	}
	hw.context_type = RETRO_HW_CONTEXT_NONE;
	return false;
}

bool gpuOn(void) {
	return device != NULL;
}

static bool lineToGpu(const struct FastPpuLine* line, unsigned row, unsigned column, bool vramChanged) {
	(void) column;
	return gpuPpuLine(lines, row, line, vramChanged);
}

void gpuFrameStart(bool linesWanted) {
	if (!device) {
		return;
	}
	// The frontend has drawn in its context since the last frame.
	if (hw.context_type != RETRO_HW_CONTEXT_VULKAN) {
		gfxGlForget(device);
	}
	gpuPpuBegin(lines);
	if (linesWanted != linesOn) {
		ppuSetGpuSink(linesWanted ? lineToGpu : NULL);
		linesOn = linesWanted;
	}
}

bool gpuLines(void) {
	return device && linesOn;
}

// Returns the frontend's picture for this frame, width by height. On GL it's the framebuffer, drawn upside
// down the way GL shows it. On Vulkan it's the image that set_image hands over. pictureGiven passes it on.
static GfxTexture* pictureTarget(unsigned width, unsigned height) {
	if (hw.context_type == RETRO_HW_CONTEXT_VULKAN) {
		return gfxVkPicture(device, (int) width, (int) height, GFX_FORMAT_RGBA8);
	}
	return gfxGlScreen(device, (unsigned) hw.get_current_framebuffer(), (int) width, (int) height);
}

static void pictureGiven(GfxTexture* picture) {
	if (hw.context_type == RETRO_HW_CONTEXT_VULKAN) {
		gfxVkShow(device, picture);
	} else {
		gfxGlPresent(device);
	}
}

// The frame gpuCanvasFrame drew, kept for gpuCanvasShow.
static GfxTexture* canvasDrawn;
static int32_t canvasTop, canvasWide, canvasBlend;

unsigned gpuCanvasFrame(const uint32_t* canvas, unsigned width, unsigned x, unsigned y, unsigned h, int blend, const uint16_t colors[16][32]) {
	canvasDrawn = NULL;
	if (!device) {
		return 256;
	}
	// Take the S-PPU's rows (the ones the GPU didn't draw) from the canvas, and check whether any row has a
	// pixel pair that differs.
	bool wide = gpuPpuHires(lines);
	for (unsigned r = y; r < y + h && r < CANVAS_HEIGHT; ++r) {
		if (gpuPpuGiven(lines, r)) {
			continue;
		}
		const uint32_t* row = canvas + (size_t) r * width + x;
		gpuPpuRow(lines, r, row);
		for (unsigned n = 0; !wide && n < 256; ++n) {
			wide = row[2 * n] != row[2 * n + 1];
		}
	}
	wide = wide && blend != 2;
	if (!colorsReady || memcmp(colorsSent, colors, sizeof colorsSent)) {
		memcpy(colorsSent, colors, sizeof colorsSent);
		gfxUploadTexture(device, colorTable, 0, 0, 32, 16, colorsSent, 0);
		colorsReady = true;
	}
	canvasDrawn = gpuPpuDraw(lines, y + h);
	canvasTop = (int32_t) y, canvasWide = wide, canvasBlend = blend;
	return wide ? 512 : 256;
}

void gpuCanvasShow(unsigned x, unsigned y, unsigned width, unsigned height) {
	GfxTexture* target = canvasDrawn && width && height ? pictureTarget(width, height) : NULL;
	if (!target) {
		return;
	}
	gfxBeginPass(device, &(struct GfxPass) { .colors = { { target, GFX_DISCARD, false, { 0 } } } });
	gfxUse(device, present, &(struct GfxState) { 0 });
	gfxBindTexture(device, 0, canvasDrawn, (struct GfxSampler) { 0 });
	gfxBindTexture(device, 1, colorTable, (struct GfxSampler) { 0 });
	int32_t const show[4] = { canvasTop + (int32_t) y, (int32_t) x, canvasWide, canvasBlend };
	gfxConstants(device, show, sizeof show);
	gfxDraw(device, 3, 0);
	gfxEndPass(device);
	pictureGiven(target);
	canvasDrawn = NULL;
}

void gpuShowPicture(const uint16_t* picture, unsigned pitch, unsigned width, unsigned height) {
	if (!device || !picture || !width || !height) {
		return;
	}
	if ((int) width > cpuPictureWidth || (int) height > cpuPictureHeight) {
		if (cpuPicture) {
			gfxDestroyTexture(device, cpuPicture);
		}
		cpuPictureWidth = (int) width > cpuPictureWidth ? (int) width : cpuPictureWidth;
		cpuPictureHeight = (int) height > cpuPictureHeight ? (int) height : cpuPictureHeight;
		cpuPicture = gfxCreateTexture(device, &(struct GfxTextureInfo) { cpuPictureWidth, cpuPictureHeight, GFX_FORMAT_RGB565, GFX_TEXTURE_SAMPLED, 1 });
		if (!cpuPicture) {
			cpuPictureWidth = cpuPictureHeight = 0;
			return;
		}
	}
	gfxUploadTexture(device, cpuPicture, 0, 0, (int) width, (int) height, picture, (size_t) pitch * sizeof *picture);
	GfxTexture* target = pictureTarget(width, height);
	if (!target) {
		return;
	}
	int const rect[4] = { 0, 0, (int) width, (int) height };
	gfxBlitTexture(device, target, rect, cpuPicture, rect, GFX_NEAREST);
	pictureGiven(target);
}
