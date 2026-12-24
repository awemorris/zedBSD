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
// alpha times the tint's.  Mode 3 is a backdrop's filtered pixels: opaque, covered
// by the opacity and by the rounded corners of the item's own shape.  The result is
// premultiplied, cut by the fractional edges of the clip's
// rectangle and by the rounded corners of the clip around it as the main pipeline's items are (the same steps).  The
// block's eight functions have a step each (no loop and no index known only at
// run time, which cost more registers than some GPUs have), and there is no
// early return: an optimizer turns one into a break out of a switch, which some
// GPUs' compilers do not take.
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
// the extra the number of functions; of a backdrop (mode 3) the item's own shape:
// its rectangle in pixels (none when z is not past x) and its corners' horizontal
// and vertical radii; last the edges of the clip's rectangle in pixels (left,
// top, right, bottom; none when z is not past x).
layout(push_constant) uniform Frame {
	vec4 size;
	vec4 tint;
	vec4 extra;
	vec4 shape;
	vec4 shape_x;
	vec4 shape_y;
	vec4 edges;
} frame;

layout(location = 0) noperspective in vec2 pixel_position;
layout(location = 1) in vec2 layer_position;

layout(location = 2) flat in vec4 item_clip;
layout(location = 3) flat in vec4 item_radius_x;
layout(location = 4) flat in vec4 item_radius_y;

layout(location = 0) out vec4 color;

// The share of a pixel one corner of a rounded rectangle leaves (1 outside the
// corner's box): the pixel's centre c, the corner's ellipse centre e and radii r,
// and the side of e the corner is on (1 or -1 on each axis).  The corner's box
// reaches from e out past the rectangle's edges, so a centre outside the
// rectangle beside the corner is cut by the curve too, not left to the edge's
// overlap alone.  The distance of the centre to the
// ellipse to first order, d = g / (2 sqrt(q)) with g the ellipse's implicit
// function in the unit circle and q the squared length of its gradient in pixels,
// gives a ramp of half a pixel each side of the curve: paint/vector/vec-rrect.c's
// formula, which the CPU renderer evaluates.
float corner(vec2 c, vec2 e, vec2 r, vec2 side)
{
	float share = 1.0;
	bool in_x = side.x > 0.0 ? c.x >= e.x : c.x < e.x;
	bool in_y = side.y > 0.0 ? c.y >= e.y : c.y < e.y;
	if (r.x > 0.0 && r.y > 0.0 && in_x && in_y) {
		vec2 uv = (c - e) / r;
		float g = uv.x * uv.x + uv.y * uv.y - 1.0;
		float q = uv.x * uv.x / (r.x * r.x) + uv.y * uv.y / (r.y * r.y);
		float d = -0.5 * min(r.x, r.y);
		if (q > 0.0)
			d = g / (2.0 * sqrt(q));
		share = clamp(0.5 - d, 0.0, 1.0);
	}
	return share;
}

// The share of a pixel the four corners of a rounded rectangle leave: the box
// (left, top, right, bottom) and its corners' horizontal and vertical radii (top
// left, top right, bottom right, bottom left), each corner's share the least.
float corners(vec2 pixel, vec4 box, vec4 rx, vec4 ry)
{
	vec2 c = pixel + 0.5;
	float share = corner(c, vec2(box.x + rx.x, box.y + ry.x), vec2(rx.x, ry.x), vec2(-1.0, -1.0));
	share = min(share, corner(c, vec2(box.z - rx.y, box.y + ry.y), vec2(rx.y, ry.y), vec2(1.0, -1.0)));
	share = min(share, corner(c, vec2(box.z - rx.z, box.w - ry.z), vec2(rx.z, ry.z), vec2(1.0, 1.0)));
	share = min(share, corner(c, vec2(box.x + rx.w, box.w - ry.w), vec2(rx.w, ry.w), vec2(-1.0, 1.0)));
	return share;
}

// The share of a pixel the rounded clip's corners leave (1 without one), as the
// CPU renderer cuts it; the clip's straight edges are the rectangle clip's.
float rounded(vec2 pixel)
{
	float share = 1.0;
	if (item_clip.z > item_clip.x)
		share = corners(pixel, item_clip, item_radius_x, item_radius_y);
	return share;
}

// One filter function on a color without the alpha multiplied in: a row of the
// matrix with its offset for each of red, green and blue, each result cut to 0
// to 1, and the alpha times the function's factor.
vec4 apply(vec4 held, vec4 red, vec4 green, vec4 blue, float factor)
{
	return vec4(clamp(vec3(dot(red.xyz, held.rgb) + red.w, dot(green.xyz, held.rgb) + green.w, dot(blue.xyz, held.rgb) + blue.w), 0.0, 1.0), held.a * factor);
}

void main()
{
	// The rounded clip's share is taken first, while the registers are free.
	vec2 pixel = floor(pixel_position);
	float share = rounded(pixel);
	vec4 texel = texture(layer, layer_position);
	float mode = frame.size.z;
	float opacity = frame.size.w;
	vec4 result;

	if (mode > 2.5) {
		// A backdrop: the pixels are opaque, covered by the item's opacity and its own rounded corners.
		float cover = opacity;
		if (frame.shape.z > frame.shape.x)
			cover = cover * corners(floor(pixel_position), frame.shape, frame.shape_x, frame.shape_y);
		result = vec4(texel.rgb, 1.0) * cover;
	} else if (mode > 1.5) {
		// A shadow: the tint over the layer's alpha.
		float alpha = frame.tint.a * texel.a;
		result = vec4(frame.tint.rgb * alpha, alpha);
	} else if (mode > 0.5) {
		// The filter functions, on the colors without the alpha multiplied in.
		float alpha = texel.a;
		vec3 rgb = texel.rgb / max(alpha, 0.0001);
		vec4 held = vec4(rgb, alpha);
		if (frame.extra.x > 0.5)
			held = apply(held, functions.values[0], functions.values[1], functions.values[2], functions.values[3].x);
		if (frame.extra.x > 1.5)
			held = apply(held, functions.values[4], functions.values[5], functions.values[6], functions.values[7].x);
		if (frame.extra.x > 2.5)
			held = apply(held, functions.values[8], functions.values[9], functions.values[10], functions.values[11].x);
		if (frame.extra.x > 3.5)
			held = apply(held, functions.values[12], functions.values[13], functions.values[14], functions.values[15].x);
		if (frame.extra.x > 4.5)
			held = apply(held, functions.values[16], functions.values[17], functions.values[18], functions.values[19].x);
		if (frame.extra.x > 5.5)
			held = apply(held, functions.values[20], functions.values[21], functions.values[22], functions.values[23].x);
		if (frame.extra.x > 6.5)
			held = apply(held, functions.values[24], functions.values[25], functions.values[26], functions.values[27].x);
		if (frame.extra.x > 7.5)
			held = apply(held, functions.values[28], functions.values[29], functions.values[30], functions.values[31].x);
		rgb = held.rgb;
		alpha = held.a;
		alpha = alpha * opacity;
		result = vec4(rgb * alpha, alpha);
	} else {
		// The layer as it is.
		result = texel * opacity;
	}

	// The clip's rectangle cuts the pixel by its overlap (none given for a backdrop).
	float edge = 1.0;
	if (frame.edges.z > frame.edges.x) {
		vec2 overlap = clamp(min(frame.edges.zw, pixel + 1.0) - max(frame.edges.xy, pixel), 0.0, 1.0);
		edge = overlap.x * overlap.y;
	}
	// The rounded clip's corners leave their share of what the rectangle covers, as the CPU renderer measures it: the least of the two counts once, as a factor of edge.
	color = result * edge * (edge > 0.0 ? (share < edge ? share / edge : 1.0) : share);
}
