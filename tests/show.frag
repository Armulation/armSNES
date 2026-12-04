#version 450
// For coretest's HW=vk. Copies the core's image pixel for pixel into a target that coretest reads back.
// The core's image itself is only sampled, the same way the app draws it for its screenshots. The bytes
// are packed here so they round as the spec says, because a GPU storing floats to 8 bits may truncate.
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) out uint packed;

void main() {
	packed = packUnorm4x8(texelFetch(picture, ivec2(gl_FragCoord.xy), 0));
}
