// zedBSD browser: places the quad of a plain rectangle or a glyph drawn the
// short way (paint/vulkan.c), whose color flat.frag or glyph.frag writes.  It
// reads the item's rectangle, its packed color (paint.x: red, green and blue in
// 255ths; paint.y: the alpha in 255ths plus 256 times the kind) and a source,
// a glyph's offset from a pixel to its texel; the other attributes go unread.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size in pixels (x, y).
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

layout(location = 0) in vec2 corner;
layout(location = 1) in vec4 rect;
layout(location = 2) in vec2 paint;
layout(location = 3) in vec2 source;

layout(location = 0) noperspective out vec2 pixel_position;
layout(location = 1) flat out vec4 item_color;
layout(location = 2) flat out vec2 item_source;

// The color of a paint word: red, green and blue in 255ths.
vec3 paint_color(float word)
{
	float red = floor(word * (1.0 / 65536.0));
	float rest = word - red * 65536.0;
	float green = floor(rest * (1.0 / 256.0));
	return vec3(red, green, rest - green * 256.0) / 255.0;
}

void main()
{
	vec2 position = mix(floor(rect.xy), ceil(rect.zw), corner);
	float detail = floor(paint.y * (1.0 / 256.0));

	gl_Position = vec4(position / frame.size.xy * 2.0 - 1.0, 0.0, 1.0);
	pixel_position = position;
	item_source = source;
	item_color = vec4(paint_color(paint.x), (paint.y - detail * 256.0) / 255.0);
}
