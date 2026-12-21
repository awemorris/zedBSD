// zedBSD browser: colors one pixel of a layer composed over its parent (paint/layer.c).
//
// The layer holds premultiplied colors (the main pipeline's output), read through a
// linear sampler: its one transparent texel around the picture makes an edge the
// weighted mix of its neighbors that the CPU reference renderer takes.  Mode 0 is
// the layer as it is, times the opacity.  Mode 1 gives the colors back from
// premultiplication and puts each of the filter functions of the uniform block
// through them in order, the CPU renderer's way: a 3 by 3 matrix and an offset, each
// result cut to 0 to 1, and the alpha scaled by the function's own factor (an
// opacity function).  Mode 2 is a shadow: the tint's color over the layer's
// alpha times the tint's.  The result is premultiplied, cut by the rounded corners
// of the clip around it as the main pipeline's items are (the same steps).  The
// block's functions are indexed at run time (memory is, a push constant is not),
// and there is no early return: an optimizer turns one into a break out of a
// switch, which some GPUs' compilers do not take.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The layer composed.
layout(set = 0, binding = 0) uniform sampler2D layer;

// The filter functions of mode 1: four vectors each, the first three the
// matrix's rows with the offset of that row in w, and x of the fourth the
// factor the alpha is scaled by.  The first function's vectors come first.
layout(set = 1, binding = 0) uniform Functions {
	vec4 values[32];
} functions;

// The target's size (unused here), the mode and opacity, the tint, and in x of
// the last the number of functions.
layout(push_constant) uniform Frame {
	vec4 size;
	vec4 tint;
	vec4 extra;
} frame;

layout(location = 0) noperspective in vec2 pixel_position;
layout(location = 1) in vec2 layer_position;

layout(location = 2) flat in vec4 item_clip;
layout(location = 3) flat in vec4 item_radius_x;
layout(location = 4) flat in vec4 item_radius_y;

layout(location = 0) out vec4 color;

// How far a corner's curve is in from the clip's side at a height, given how far
// down the corner the height is (0 at its straight end, 1 at the clip's edge).
float inset(float radius, float down)
{
	down = min(down, 1.0);
	return radius * (1.0 - sqrt(1.0 - down * down));
}

// The share of a pixel the rounded clip leaves (1 without one): the part of its
// row at its middle between the corners' curves, as the CPU renderer cuts it.
float rounded(vec2 pixel)
{
	float share = 1.0;
	if (item_clip.z > item_clip.x) {
		float y = pixel.y + 0.5;
		float left = item_clip.x;
		float right = item_clip.z;
		if (item_radius_x.x > 0.0 && item_radius_y.x > 0.0 && y < item_clip.y + item_radius_y.x)
			left = max(left, item_clip.x + inset(item_radius_x.x, (item_clip.y + item_radius_y.x - y) / item_radius_y.x));
		if (item_radius_x.y > 0.0 && item_radius_y.y > 0.0 && y < item_clip.y + item_radius_y.y)
			right = min(right, item_clip.z - inset(item_radius_x.y, (item_clip.y + item_radius_y.y - y) / item_radius_y.y));
		if (item_radius_x.z > 0.0 && item_radius_y.z > 0.0 && y > item_clip.w - item_radius_y.z)
			right = min(right, item_clip.z - inset(item_radius_x.z, (y - (item_clip.w - item_radius_y.z)) / item_radius_y.z));
		if (item_radius_x.w > 0.0 && item_radius_y.w > 0.0 && y > item_clip.w - item_radius_y.w)
			left = max(left, item_clip.x + inset(item_radius_x.w, (y - (item_clip.w - item_radius_y.w)) / item_radius_y.w));
		share = clamp(min(right, pixel.x + 1.0) - max(left, pixel.x), 0.0, 1.0);
	}
	return share;
}

void main()
{
	vec4 texel = texture(layer, layer_position);
	float mode = frame.size.z;
	float opacity = frame.size.w;
	vec4 result;

	if (mode > 1.5) {
		// A shadow: the tint over the layer's alpha.
		float alpha = frame.tint.a * texel.a;
		result = vec4(frame.tint.rgb * alpha, alpha);
	} else if (mode > 0.5) {
		// The filter functions, on the colors without the alpha multiplied in.
		float alpha = texel.a;
		vec3 rgb = texel.rgb / max(alpha, 0.0001);
		int count = int(frame.extra.x);
		for (int index = 0; index < count; index++) {
			vec4 row_red = functions.values[4 * index];
			vec4 row_green = functions.values[4 * index + 1];
			vec4 row_blue = functions.values[4 * index + 2];
			vec4 factor = functions.values[4 * index + 3];
			vec3 mixed = vec3(dot(row_red.xyz, rgb) + row_red.w,
			    dot(row_green.xyz, rgb) + row_green.w,
			    dot(row_blue.xyz, rgb) + row_blue.w);
			rgb = clamp(mixed, 0.0, 1.0);
			alpha = alpha * factor.x;
		}
		alpha = alpha * opacity;
		result = vec4(rgb * alpha, alpha);
	} else {
		// The layer as it is.
		result = texel * opacity;
	}

	color = result * rounded(floor(pixel_position));
}
