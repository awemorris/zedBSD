// zedBSD browser: places the quad of an image drawn the short way
// (paint/vulkan.c), which image.frag fills: not a mask, not read by the
// nearest texel, on whole pixels.  Of the packed item it reads the rectangle,
// the alpha (paint.y), the unclipped top left and texels to a pixel (source),
// the image's size in texels and, for a texture of its own, the texture's
// (texels), and its place in the atlas (shape's first two).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size in pixels (x, y) and the atlas's side in texels (z).
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

layout(location = 0) in vec2 corner;
layout(location = 1) in vec4 rect;
layout(location = 2) in vec2 paint;
layout(location = 3) in vec4 source;
layout(location = 4) in vec4 texels;
layout(location = 5) in vec2 shape;

layout(location = 0) noperspective out vec2 pixel_position;
layout(location = 1) flat out vec4 item_source;
layout(location = 2) flat out vec4 item_place;
layout(location = 3) flat out vec3 item_reach;

void main()
{
	vec2 position = mix(floor(rect.xy), ceil(rect.zw), corner);
	float detail = floor(paint.y * (1.0 / 256.0));
	vec2 side = texels.z > 0.0 ? texels.zw : vec2(frame.size.z);

	gl_Position = vec4(position / frame.size.xy * 2.0 - 1.0, 0.0, 1.0);
	pixel_position = position;
	item_source = source;

	// The image's place and the side of what holds it, then the last texel's centre it may read and its alpha.
	item_place = vec4(shape, side);
	item_reach = vec3(texels.xy - 0.5, (paint.y - detail * 256.0) / 255.0);
}
