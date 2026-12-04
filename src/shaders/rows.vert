#version 450
// Vertex shader for gpuppu.c's draws. Each quad covers two canvas rows, an even row and the next, across 256
// columns of the target. The GPU shades pixels in 2x2 blocks, which a quad one row high would leave half
// empty. The two lines' words (ppu.frag's W) are read here once for all their fragments, not by each one.

layout(set = 0, binding = 0) uniform usampler2D lines;  // R32UI, one line's words per row
layout(push_constant) uniform Rows {
	int first;          // the first row drawn (the scissor limits drawing to the rows asked for)
	int x;              // the first of the 256 columns
	int width, height;  // the target's
} rows;
// The even row's words, then the odd row's.
layout(location = 0) flat out uvec4 w0;
layout(location = 1) flat out uvec4 w1;
layout(location = 2) flat out uvec4 w2;
layout(location = 3) flat out uvec4 w3;
layout(location = 4) flat out uvec4 w4;
layout(location = 5) flat out uvec4 v0;
layout(location = 6) flat out uvec4 v1;
layout(location = 7) flat out uvec4 v2;
layout(location = 8) flat out uvec4 v3;
layout(location = 9) flat out uvec4 v4;

uvec4 words(int i, int row) {
	return uvec4(texelFetch(lines, ivec2(i, row), 0).r, texelFetch(lines, ivec2(i + 1, row), 0).r, texelFetch(lines, ivec2(i + 2, row), 0).r,
	             texelFetch(lines, ivec2(i + 3, row), 0).r);
}

void main() {
	// Six vertices per quad, two triangles.
	int quad = gl_VertexIndex / 6, corner = gl_VertexIndex - quad * 6;
	int row = (rows.first & ~1) + 2 * quad;
	ivec2 c = ivec2(corner == 1 || corner == 4 || corner == 5 ? 1 : 0, corner == 2 || corner == 3 || corner == 5 ? 1 : 0);
	vec2 at = vec2(float(rows.x + 256 * c.x) / float(rows.width), float(row + 2 * c.y) / float(rows.height));
	gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);
	w0 = words(0, row);
	w1 = words(4, row);
	w2 = words(8, row);
	w3 = words(12, row);
	w4 = words(16, row);
	v0 = words(0, row + 1);
	v1 = words(4, row + 1);
	v2 = words(8, row + 1);
	v3 = words(12, row + 1);
	v4 = words(16, row + 1);
}
