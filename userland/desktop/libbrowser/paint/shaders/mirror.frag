// zedBSD browser: one box of a backdrop's blur along an axis, into another layer (paint/layer.c).
//
// A backdrop is blurred as the CPU reference renderer blurs it: three boxes along
// each axis, the pixels past the edges of the region the backdrop reads mirrored
// into it (the edge pixel repeated, then the line backwards).  The region is at
// the layer's top left; each pixel is the mean of the layer's texels from the
// first tap's offset on, a tap per texel along the axis, the offset of each
// tap past the region's edges turned back into it here (the sampler's addresses
// cannot, the layer being larger than the region).  The loop's count is the
// number of taps; there is no early return.  Drawn with composite.vert.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The layer blurred.
layout(set = 0, binding = 0) uniform sampler2D layer;

// The target's size (unused here); in tint, the region's size in texels (xy) and
// the layer's image size (zw); in extra, the number of taps (x), the first tap's
// offset in texels (y) and the axis (zw: 1 0 along the rows, 0 1 down the columns).
layout(push_constant) uniform Frame {
	vec4 size;
	vec4 tint;
	vec4 extra;
} frame;

layout(location = 1) in vec2 layer_position;

layout(location = 0) out vec4 color;

void main()
{
	vec2 image_size = frame.tint.zw;
	vec2 axis = frame.extra.zw;
	vec2 pixel = floor(layer_position * image_size);
	float count = dot(frame.tint.xy, axis);
	float period = 2.0 * count;
	float along = dot(pixel, axis);
	vec2 across = (pixel + 0.5) * (vec2(1.0) - axis);
	int taps = int(frame.extra.x);
	vec4 sum = vec4(0.0);

	for (int tap = 0; tap < taps; tap++) {
		// The texel the tap reads: the offset turned back into the region by the mirror.
		float at = along + frame.extra.y + float(tap);
		float turns = floor((at + 0.5) / period);
		float wrapped = at - period * turns;
		float inside = wrapped < count ? wrapped : period - 1.0 - wrapped;
		sum += texture(layer, (across + axis * (inside + 0.5)) / image_size);
	}

	color = sum / float(taps);
}
