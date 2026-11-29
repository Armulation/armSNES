#version 450
// The NTSC and PAL filter (libretro/composite.c) on the GPU. Each fragment is one of compositeLine's
// output pixels, worked out the same way in integers from the core's own tables, so the picture matches
// the CPU's to the bit. The output has three pixels per column and, as in filterFrame, two rows per line,
// the second being the scanline. In an interlaced frame the two rows belong to its two fields instead. The
// output is RGB565 like the core's.
layout(set = 0, binding = 0) uniform sampler2D picture;
// The tables, with two int16 values per word. Luma holds NTSC's table (luma with chroma) or PAL's luma,
// and Chroma holds PAL's chroma.
layout(std430, set = 0, binding = 1) readonly buffer Luma {
	uint luma[];
};
layout(std430, set = 0, binding = 2) readonly buffer Chroma {
	uint chroma[];
};
layout(location = 0) out vec4 color;
layout(push_constant) uniform Constants {
	// The part shown, in columns and in a field's lines. Then the frame's columns, whether it's hires,
	// interlaced or PAL, its carrier phase in lines, and how many 256ths of brightness its scanlines keep.
	int x, y, width, height;
	int columns, hires, interlace, pal;
	int shift, scanlines;
} k;

const int PADDED = 56, PAD = 6, VALUES_PER_PART = 128;

int lumaAt(int i) {
	return bitfieldExtract(int(luma[i >> 1]), (i & 1) * 16, 16);
}

int chromaAt(int i) {
	return bitfieldExtract(int(chroma[i >> 1]), (i & 1) * 16, 16);
}

// Wraps v to 16 bits the way an int16_t keeps it.
int wrap16(int v) {
	return bitfieldExtract(v, 0, 16);
}

int pixelAt(int column, int row) {
	vec3 c = texelFetch(picture, ivec2(column, row), 0).rgb;
	return int(round(c.r * 31.0)) << 11 | int(round(c.g * 63.0)) << 5 | int(round(c.b * 31.0));
}

// Returns where a table's values start for phase p, part (0 for a whole pixel, 1 and 2 for a hires pair's
// left and right) and value (red's, green's and blue's in a row). On PAL it also takes the line's flip.
int tableAt(int flip, int p, int part, int value) {
	int row = k.pal != 0 ? ((flip * 6 + p) * 3 + part) * VALUES_PER_PART + value : (p * 3 + part) * VALUES_PER_PART + value;
	return row * PADDED + PAD;
}

// Returns output pixel o's red, green and blue on a line. It adds up the 5 columns around it, each the sum
// of its pixels' tables (makeKernel's, kept as int16) read at the output pixel's place (as gather reads
// them). With chromaToo it reads PAL's chroma instead, since NTSC's tables hold both.
ivec3 decodeLine(int o, int row, int at, bool chromaToo) {
	int phase0 = k.pal != 0 ? (at * 2) % 12 : (at % 3) * 4;
	int advance = k.pal != 0 ? 10 : 8, step = k.pal != 0 ? 2 : 4;
	int flip = at & 1;
	int c0 = o / 3;
	ivec3 sum = ivec3(0);
	for (int c = c0 - 2; c <= c0 + 2; ++c) {
		if (c < 0 || c >= k.columns) {
			continue;
		}
		int p = ((phase0 + advance * c) % 12) / step;
		int place = (o - 3 * c + 4) * 3;
		int left = pixelAt(k.hires != 0 ? 2 * c : c, row), right = k.hires != 0 ? pixelAt(2 * c + 1, row) : left;
		int values[6] = int[6](left >> 11, 32 + (left >> 5 & 63), 96 + (left & 31), right >> 11, 32 + (right >> 5 & 63), 96 + (right & 31));
		ivec3 kernel = ivec3(0);
		int parts = left == right ? 1 : 2;
		for (int side = 0; side < parts; ++side) {
			int part = left == right ? 0 : 1 + side;
			for (int n = 0; n < 3; ++n) {
				int i = tableAt(flip, p, part, values[side * 3 + n]) + place;
				kernel += chromaToo ? ivec3(chromaAt(i), chromaAt(i + 1), chromaAt(i + 2)) : ivec3(lumaAt(i), lumaAt(i + 1), lumaAt(i + 2));
			}
		}
		sum = ivec3(wrap16(sum.r + wrap16(kernel.r)), wrap16(sum.g + wrap16(kernel.g)), wrap16(sum.b + wrap16(kernel.b)));
	}
	return sum;
}

void main() {
	ivec2 out_ = ivec2(gl_FragCoord.xy);
	int o = 3 * k.x + out_.x;
	// The output row's line (within a field), its field, and whether it's the scanline.
	int r = 2 * k.y + out_.y;
	int line = r >> 1, field = 0, frameRow = line;
	bool dim = false;
	if (k.interlace != 0) {
		field = r & 1;
		frameRow = r;
	} else {
		dim = (r & 1) != 0;
	}
	int shift = k.interlace != 0 || k.pal != 0 ? field : k.shift;
	ivec3 v = decodeLine(o, frameRow, line + shift, false);
	if (k.pal != 0) {
		// Average the line's chroma with the line before it. The first line is averaged with itself.
		int before = line > 0 ? line - 1 : line;
		int beforeRow = k.interlace != 0 ? before * 2 + field : before;
		ivec3 current = decodeLine(o, frameRow, line + shift, true);
		ivec3 previous = decodeLine(o, beforeRow, before + shift, true);
		ivec3 averaged = (current + previous) >> 1;
		v = ivec3(wrap16(v.r + averaged.r), wrap16(v.g + averaged.g), wrap16(v.b + averaged.b));
	}
	ivec3 value = clamp(v, ivec3(0), ivec3(4095));
	ivec3 packed = ivec3(value.r >> 7, value.g >> 6, value.b >> 7);
	if (dim) {
		packed = (packed * k.scanlines) >> 8;
	}
	color = vec4(vec3(packed) / vec3(31.0, 63.0, 31.0), 1.0);
}
