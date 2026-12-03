#version 450
// Turns a frame's canvas rows (gpuppu.c's picture) into the frontend's picture, the same way libretro.c's
// videoFrame turns them into RGB565. Each pixel's brightness and 15-bit color go through the color table
// (makeColors, with the brightness scale and Deep Black Boost's gamma). The picture is 512 wide, or 256 for
// a frame with no hi-res pixels or with Merge, and hi-res pairs are blended as blendRow blends them. The
// RGB565 color is then output the way a frontend shows an RGB565 picture: as a texture of that format, with
// each channel as its fraction of 31 or 63.

layout(set = 0, binding = 0) uniform usampler2D canvas;  // RG32UI, 256 pixel pairs a row
layout(set = 0, binding = 1) uniform usampler2D colors;  // R16UI, 32 x 16: libretro.c's channel[brightness][color]
layout(push_constant) uniform Show {
	int top;    // the canvas row the picture starts at
	int left;   // the picture's first column, in its own columns
	int wide;   // 512 wide, else 256
	int blend;  // hi-res pairs: 0 as they are, 1 blended, 2 blended into one (256 wide)
} show;
layout(location = 0) out vec4 color;

uint rgb565(uint p) {
	int l = int((p >> 15) & 15u);
	uint r = texelFetch(colors, ivec2(int(p & 31u), l), 0).r;
	uint g = texelFetch(colors, ivec2(int((p >> 5) & 31u), l), 0).r;
	uint b = texelFetch(colors, ivec2(int((p >> 10) & 31u), l), 0).r;
	return (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3);
}

uint at(int x, int row) {
	uvec2 pair = texelFetch(canvas, ivec2(x >> 1, row), 0).rg;
	return rgb565((x & 1) != 0 ? pair.y : pair.x);
}

uint mixed(uint a, uint b) {
	return (a & b) + (((a ^ b) & 0xF7DEu) >> 1);
}

void main() {
	int x = show.left + int(gl_FragCoord.x), row = show.top + int(gl_FragCoord.y);
	uint c;
	if (show.wide == 0 || show.blend == 2) {
		c = show.blend == 2 ? mixed(at(2 * x, row), at(2 * x + 1, row)) : at(2 * x, row);
	} else {
		c = show.blend == 1 ? mixed(at(x & ~1, row), at(x | 1, row)) : at(x, row);
	}
	// Work out each channel's 8-bit value here, rounded, and add a quarter step. A GPU that truncates as it
	// stores to 8 bits and one that rounds then both keep the same value.
	uvec3 v = (uvec3(c >> 11, (c >> 5) & 63u, c & 31u) * 510u + uvec3(31u, 63u, 31u)) / uvec3(62u, 126u, 62u);
	color = vec4((vec3(v) + 0.25) / 255.0, 1.0);
}
