// Keiland compositor: one quad of a two-plane NV12 image, placed by push constants.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// rect and texture are quad.vert's; chroma_shift is a quarter of a pixel of
// the UV plane in its texture coordinates.
layout(push_constant) uniform Quad {
	vec4 rect;
	vec4 texture;
	float chroma_shift;
} quad;

layout(location = 0) in vec2 corner;

layout(location = 0) out vec2 texcoord;
layout(location = 1) out vec2 chroma;

void main()
{
	gl_Position = vec4(mix(quad.rect.xy, quad.rect.zw, corner), 0.0, 1.0);
	texcoord = mix(quad.texture.xy, quad.texture.zw, corner);

	// A chroma sample lies at the left one of its two columns of luma, where
	// a display's plane reads it too: a quarter of a chroma pixel left of the
	// middle of the pair, so the sample is asked for that much to the right.
	chroma = texcoord + vec2(quad.chroma_shift, 0.0);
}
