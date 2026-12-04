#version 450
// Draws one triangle over the whole target (libretro/gpu.c's present pass) from three vertices, with no
// vertex buffer.

void main() {
	vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
