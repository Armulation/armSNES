/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "libretro.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef CORETEST_GL
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#ifdef CORETEST_VK
#include "gfx-vulkan.h"
#include "ppu.vert.h"
#include "show.frag.h"
#endif

// coretest core game frames [picture.ppm]: loads the libretro core as a frontend would, runs it with
// nothing pressed, and writes the last picture it gave. SYSDIR is its system folder. FRAMELOG names a file
// that gets each frame's hash and size. The hash is of the picture as 8-bit RGB, with RGB565 converted the
// way a GPU reads a texture of it. HW=gl sets Renderer to OpenGL and runs it on a GLES context from EGL with
// no window, reading each frame back from its framebuffer. HW=vk sets Renderer to Vulkan and runs it on a
// gfx device that plays the frontend (gfxVkFrontend), reading each frame's image back. VALIDATION=1 turns
// on Khronos' validation layer and exits with 1 on any of its errors.

static uint8_t last[1024 * 1024 * 3];
static unsigned lastWidth, lastHeight;
static size_t samples;
static FILE* frameLog;
static unsigned frame;
static bool hardware, vulkanHw;
static struct retro_hw_render_callback hw;

static void logged(enum retro_log_level level, const char* format, ...) {
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
}

static void framed(void) {
	uint64_t h = 14695981039346656037ull;
	for (size_t n = 0; n < (size_t) lastWidth * lastHeight * 3; ++n) {
		h = (h ^ last[n]) * 1099511628211ull;
	}
	if (frameLog) {
		fprintf(frameLog, "%u %016llx %ux%u\n", frame, (unsigned long long) h, lastWidth, lastHeight);
	}
}

#ifdef CORETEST_GL
enum { FRAMEBUFFER = 0x8D40, TEXTURE_2D = 0x0DE1, COLOR_ATTACHMENT0 = 0x8CE0, RGBA8 = 0x8058, RGBA = 0x1908, UNSIGNED_BYTE = 0x1401, PACK_ALIGNMENT = 0x0D05 };
static struct {
	void (*GenFramebuffers)(int, unsigned*);
	void (*BindFramebuffer)(unsigned, unsigned);
	void (*GenTextures)(int, unsigned*);
	void (*BindTexture)(unsigned, unsigned);
	void (*TexStorage2D)(unsigned, int, unsigned, int, int);
	void (*FramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
	void (*ReadPixels)(int, int, int, int, unsigned, unsigned, void*);
	void (*PixelStorei)(unsigned, int);
} gl;
static unsigned framebuffer;

static uintptr_t currentFramebuffer(void) {
	return framebuffer;
}

static retro_proc_address_t procAddress(const char* name) {
	return (retro_proc_address_t) eglGetProcAddress(name);
}

// Makes a GLES 3 context with no window current, and a framebuffer for the core to draw into.
static bool glStart(void) {
	EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	EGLint const attributes[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
	if (display == EGL_NO_DISPLAY || !eglInitialize(display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API)) {
		return false;
	}
	EGLContext context = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes);
	if (context == EGL_NO_CONTEXT || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
		return false;
	}
	void** fns = (void**) &gl;
	static const char* const names[] = { "glGenFramebuffers", "glBindFramebuffer", "glGenTextures", "glBindTexture", "glTexStorage2D", "glFramebufferTexture2D",
		                                   "glReadPixels", "glPixelStorei" };
	for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
		if (!(fns[i] = (void*) eglGetProcAddress(names[i]))) {
			return false;
		}
	}
	unsigned texture;
	gl.GenTextures(1, &texture);
	gl.BindTexture(TEXTURE_2D, texture);
	gl.TexStorage2D(TEXTURE_2D, 1, RGBA8, 1024, 1024);
	gl.GenFramebuffers(1, &framebuffer);
	gl.BindFramebuffer(FRAMEBUFFER, framebuffer);
	gl.FramebufferTexture2D(FRAMEBUFFER, COLOR_ATTACHMENT0, TEXTURE_2D, texture, 0);
	return true;
}

// Reads back the frame the core drew. GL's rows are bottom first.
static void glFrame(unsigned width, unsigned height) {
	static uint8_t rgba[1024 * 1024 * 4];
	gl.BindFramebuffer(FRAMEBUFFER, framebuffer);
	gl.PixelStorei(PACK_ALIGNMENT, 1);
	gl.ReadPixels(0, 0, (int) width, (int) height, RGBA, UNSIGNED_BYTE, rgba);
	for (unsigned y = 0; y < height; ++y) {
		const uint8_t* from = rgba + (size_t) (height - 1 - y) * width * 4;
		for (unsigned x = 0; x < width; ++x) {
			memcpy(&last[((size_t) y * width + x) * 3], from + x * 4, 3);
		}
	}
}
#endif

#ifdef CORETEST_VK
static GfxDevice* vkApp;
static GfxReadback* vkRead;
static GfxProgram* vkShow;
static GfxTexture* vkTarget;
static int vkTargetWidth, vkTargetHeight;

// Draws the core's image for this frame (the one from set_image) into a target on the device and reads it
// back, the same way the app takes its screenshots. Vulkan's rows are top first.
static void vkFrame(unsigned width, unsigned height) {
	GfxTexture* shown = gfxVkCorePicture(vkApp, (int) width, (int) height);
	const uint8_t* rgba = NULL;
	if (shown && (!vkTarget || vkTargetWidth != (int) width || vkTargetHeight != (int) height)) {
		if (vkTarget) {
			gfxDestroyTexture(vkApp, vkTarget);
		}
		vkTarget = gfxCreateTexture(vkApp, &(struct GfxTextureInfo) { (int) width, (int) height, GFX_FORMAT_R32UI, GFX_TEXTURE_TARGET, 1 });
		vkTargetWidth = (int) width, vkTargetHeight = (int) height;
	}
	if (shown && vkTarget) {
		gfxBeginPass(vkApp, &(struct GfxPass) { .colors = { { vkTarget, GFX_DISCARD, false, { 0 } } } });
		gfxUse(vkApp, vkShow, &(struct GfxState) { 0 });
		gfxBindTexture(vkApp, 0, shown, (struct GfxSampler) { 0 });
		gfxDraw(vkApp, 3, 0);
		gfxEndPass(vkApp);
		gfxReadTexture(vkApp, vkRead, vkTarget, 0, 0, (int) width, (int) height);
		rgba = gfxReadbackWait(vkApp, vkRead);
	}
	if (!rgba) {
		fprintf(stderr, "frame %u: no picture from the core: %s\n", frame, gfxError(vkApp));
		return;
	}
	for (size_t i = 0; i < (size_t) width * height; ++i) {
		memcpy(&last[i * 3], rgba + i * 4, 3);
	}
}
#endif

static bool environment(unsigned cmd, void* data) {
	switch (cmd) {
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		return *(enum retro_pixel_format*) data == RETRO_PIXEL_FORMAT_RGB565;
	case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char**) data = getenv("SYSDIR") ? getenv("SYSDIR") : ".";
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback*) data)->log = logged;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		// OPTIONS=key=value,key=value sets core options.
		struct retro_variable* v = data;
		static char value[128];
		const char* options = getenv("OPTIONS");
		size_t const length = strlen(v->key);
		for (const char* at = options; at && *at; at = strchr(at, ',') ? strchr(at, ',') + 1 : NULL) {
			if (!strncmp(at, v->key, length) && at[length] == '=') {
				size_t n = strcspn(at + length + 1, ",");
				snprintf(value, sizeof value, "%.*s", (int) n, at + length + 1);
				v->value = value;
				return true;
			}
		}
		if (hardware && !strcmp(v->key, "arq_snes_renderer")) {
			v->value = vulkanHw ? "Vulkan" : "OpenGL";
			return true;
		}
		return false;
	}
#ifdef CORETEST_VK
	case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
		if (!vkApp) {
			return false;
		}
		*(const struct retro_hw_render_interface**) data = (const struct retro_hw_render_interface*) gfxVkFrontend(vkApp);
		return true;
#endif
#if defined CORETEST_GL || defined CORETEST_VK
	case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
		*(unsigned*) data = vulkanHw ? RETRO_HW_CONTEXT_VULKAN : RETRO_HW_CONTEXT_OPENGLES3;
		return hardware;
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		struct retro_hw_render_callback* callback = data;
		if (vulkanHw && callback->context_type == RETRO_HW_CONTEXT_VULKAN) {
			hw = *callback;
			return true;
		}
		if (!hardware || vulkanHw || callback->context_type != RETRO_HW_CONTEXT_OPENGLES3) {
			return false;
		}
#ifdef CORETEST_GL
		callback->get_current_framebuffer = currentFramebuffer;
		callback->get_proc_address = procAddress;
		hw = *callback;
		return true;
#else
		return false;
#endif
	}
#endif
	default:
		return false;
	}
}

static void video(const void* data, unsigned width, unsigned height, size_t pitch) {
	if (!data) {
		return;
	}
	lastWidth = width;
	lastHeight = height;
#ifdef CORETEST_VK
	if (data == RETRO_HW_FRAME_BUFFER_VALID && vulkanHw) {
		vkFrame(width, height);
		framed();
		return;
	}
#endif
#ifdef CORETEST_GL
	if (data == RETRO_HW_FRAME_BUFFER_VALID) {
		glFrame(width, height);
		framed();
		return;
	}
#endif
	for (unsigned y = 0; y < height; ++y) {
		const uint16_t* row = (const uint16_t*) ((const uint8_t*) data + y * pitch);
		for (unsigned x = 0; x < width; ++x) {
			uint16_t p = row[x];
			uint8_t* to = &last[((size_t) y * width + x) * 3];
			// Each channel is its fraction of 31 or 63, rounded to 8 bits.
			to[0] = (uint8_t) (((p >> 11) * 510 + 31) / 62);
			to[1] = (uint8_t) (((p >> 5 & 63) * 510 + 63) / 126);
			to[2] = (uint8_t) (((p & 31) * 510 + 31) / 62);
		}
	}
	framed();
}

static size_t audio(const int16_t* data, size_t frames) {
	(void) data;
	samples += frames;
	return frames;
}

static void inputPoll(void) {
}

static int16_t inputState(unsigned port, unsigned device, unsigned index, unsigned id) {
	return 0;
}

#define LOAD(name) \
	__typeof__(&name) p_##name = (__typeof__(&name)) dlsym(core, #name); \
	if (!p_##name) { \
		fprintf(stderr, "no %s\n", #name); \
		return 1; \
	}

int main(int argc, char** argv) {
	if (argc < 4) {
		fprintf(stderr, "usage: coretest core game frames [picture.ppm]\n");
		return 2;
	}
	void* core = dlopen(argv[1], RTLD_NOW);
	if (!core) {
		fprintf(stderr, "%s\n", dlerror());
		return 1;
	}
	LOAD(retro_set_environment);
	LOAD(retro_set_video_refresh);
	LOAD(retro_set_audio_sample_batch);
	LOAD(retro_set_input_poll);
	LOAD(retro_set_input_state);
	LOAD(retro_init);
	LOAD(retro_load_game);
	LOAD(retro_get_system_av_info);
	LOAD(retro_run);
	LOAD(retro_unload_game);
	LOAD(retro_deinit);

	vulkanHw = getenv("HW") && !strcmp(getenv("HW"), "vk");
	hardware = vulkanHw || (getenv("HW") && !strcmp(getenv("HW"), "gl"));
	frameLog = getenv("FRAMELOG") ? fopen(getenv("FRAMELOG"), "w") : NULL;
	if (vulkanHw) {
#ifdef CORETEST_VK
		char error[256] = "";
		bool const validation = getenv("VALIDATION") && strcmp(getenv("VALIDATION"), "0");
		vkApp = gfxVkCreate(&(struct GfxVkOptions) { .application = "coretest", .validation = validation }, error, sizeof error);
		vkRead = vkApp ? gfxCreateReadback(vkApp, 1024 * 1024 * 4) : NULL;
		vkShow = vkRead ? gfxCreateProgram(vkApp, &(struct GfxProgramInfo) { .vertex = GFX_CODE(ppu_vert), .fragment = GFX_CODE(show_frag),
		                                                                    .bindings = { GFX_BIND_TEXTURE }, .name = "coretest show" })
		                : NULL;
		if (!vkShow) {
			fprintf(stderr, "no Vulkan device: %s\n", error[0] ? error : gfxError(vkApp));
			return 1;
		}
#else
		fprintf(stderr, "coretest was built without Vulkan\n");
		return 1;
#endif
	} else if (hardware) {
#ifdef CORETEST_GL
		if (!glStart()) {
			fprintf(stderr, "no GLES context from EGL\n");
			return 1;
		}
#else
		fprintf(stderr, "coretest was built without GL\n");
		return 1;
#endif
	}
	p_retro_set_environment(environment);
	p_retro_set_video_refresh(video);
	p_retro_set_audio_sample_batch(audio);
	p_retro_set_input_poll(inputPoll);
	p_retro_set_input_state(inputState);
	p_retro_init();

	FILE* file = fopen(argv[2], "rb");
	if (!file) {
		return 1;
	}
	fseek(file, 0, SEEK_END);
	long size = ftell(file);
	fseek(file, 0, SEEK_SET);
	void* data = malloc(size);
	if (fread(data, 1, size, file) != (size_t) size) {
		return 1;
	}
	fclose(file);

	struct retro_game_info game = { argv[2], data, size, NULL };
	if (!p_retro_load_game(&game)) {
		fprintf(stderr, "the core didn't load the game\n");
		return 1;
	}
	if (hw.context_reset) {
		hw.context_reset();
	}
	struct retro_system_av_info av;
	p_retro_get_system_av_info(&av);
	printf("%ux%u aspect %.4f, %.4f fps, %.1f Hz\n", av.geometry.base_width, av.geometry.base_height, av.geometry.aspect_ratio,
	       av.timing.fps, av.timing.sample_rate);

	int frames = atoi(argv[3]);
	for (int n = 0; n < frames; ++n) {
		frame = (unsigned) n;
		p_retro_run();
	}
	printf("%d frames, %zu samples (%.1f a frame), last picture %ux%u\n", frames, samples, (double) samples / frames, lastWidth, lastHeight);

	if (argc > 4) {
		FILE* out = fopen(argv[4], "wb");
		fprintf(out, "P6\n%u %u\n255\n", lastWidth, lastHeight);
		fwrite(last, 3, (size_t) lastWidth * lastHeight, out);
		fclose(out);
	}

#ifdef CORETEST_VK
	if (vkApp) {
		gfxVkCoreDone(vkApp);
	}
#endif
	if (hw.context_destroy) {
		hw.context_destroy();
	}
	p_retro_unload_game();
	p_retro_deinit();
	if (frameLog) {
		fclose(frameLog);
	}
#ifdef CORETEST_VK
	if (vkApp) {
		int const errors = gfxVkValidationErrors(vkApp);
		if (vkTarget) {
			gfxDestroyTexture(vkApp, vkTarget);
		}
		gfxDestroyProgram(vkApp, vkShow);
		gfxDestroyReadback(vkApp, vkRead);
		gfxDestroy(vkApp);
		if (errors) {
			fprintf(stderr, "coretest: %d validation errors\n", errors);
			return 1;
		}
	}
#endif
	return 0;
}
