// Keiland compositor: the quad that covers the packed NV12 picture (record-nv12.c).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// picture: the visible width and height, the coded height, unused.
// packed: the packed picture's width and height, unused, unused.
layout(push_constant) uniform Nv12 {
	vec4 picture;
	vec4 packed;
} nv12;

// The quad's corner, from the pass's vertex buffer of two triangles.
layout(location = 0) in vec2 corner;

// The fragment's place in the packed picture, in its texels (instead of
// gl_FragCoord, which i915's native compiler does not take).
layout(location = 0) out vec2 place;

void main()
{
	gl_Position = vec4(corner * 2.0 - vec2(1.0), 0.0, 1.0);
	place = corner * nv12.packed.xy;
}
