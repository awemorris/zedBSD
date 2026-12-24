// zedBSD browser: a glyph drawn the short way (paint/vulkan.c): the atlas's
// coverage at the pixel's place plus the item's offset, in the item's color
// (plain.vert), premultiplied.  The same pixels as display.frag's for an
// upright glyph with no rounded clip.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The atlas: each glyph's coverage in every channel.
layout(set = 0, binding = 0) uniform sampler2D glyphs;

// The atlas's side in texels is the push constant's z.
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

layout(location = 0) noperspective in vec2 pixel_position;
layout(location = 1) flat in vec4 item_color;
layout(location = 2) flat in vec2 item_source;

layout(location = 0) out vec4 color;

void main()
{
	float alpha = item_color.a * texture(glyphs, (floor(pixel_position) + item_source + 0.5) / frame.size.z).a;

	color = vec4(item_color.rgb * alpha, alpha);
}
