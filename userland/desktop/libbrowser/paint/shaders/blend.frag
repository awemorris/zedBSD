// zedBSD browser: colors one pixel of a layer blended with what is under it (paint/layer.c).
//
// The layer is a group's picture (premultiplied), read as composite.frag mode 0 or 1
// reads it (the opacity, and the filter functions of the uniform block when the
// extra's x counts any).  The pixels under it are read from a second picture: a copy
// of the parent's drawing so far, its texel 0 at the place's xy in the parent's
// pixels, the place's zw one over its image size.  The source is blended with that
// backdrop as the compositing spec's separable and non-separable modes do (the mode
// in the extra's y, a paint_item blend number) and its share is put out
// premultiplied: the pipeline lays it over the target as a normal composition, which
// adds what the source leaves of the backdrop.  The clip cuts it as composite.frag's
// does.  There is no early return.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The group's picture.
layout(set = 0, binding = 0) uniform sampler2D layer;

// The filter functions, as composite.frag reads them.
layout(set = 1, binding = 0) uniform Functions {
	vec4 values[32];
} functions;

// The copy of what is under the picture.
layout(set = 2, binding = 0) uniform sampler2D under;

// composite.frag's block, and the place of the copy under the picture.
layout(push_constant) uniform Frame {
	vec4 size;
	vec4 tint;
	vec4 extra;
	vec4 shape;
	vec4 shape_x;
	vec4 shape_y;
	vec4 edges;
	vec4 place;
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

// The share of a pixel the rounded clip's corners leave of the share edge that the
// clip's rectangle covers by its overlap, as the CPU renderer measures it: the least
// of the two counts once, as a factor of edge.
float rounded_within(vec2 pixel, float edge)
{
	float share = rounded(pixel);
	if (edge > 0.0)
		share = share < edge ? share / edge : 1.0;
	return share;
}

// The luminosity of a color (Lum).
float lum(vec3 c)
{
	return dot(c, vec3(0.3, 0.59, 0.11));
}

// A color brought inside 0 to 1 with its luminosity kept (ClipColor).
vec3 clip_color(vec3 c)
{
	float l = lum(c);
	float n = min(min(c.r, c.g), c.b);
	float x = max(max(c.r, c.g), c.b);
	vec3 result = c;
	if (n < 0.0 && l - n > 0.0)
		result = l + (result - l) * l / (l - n);
	if (x > 1.0 && x - l > 0.0)
		result = l + (result - l) * (1.0 - l) / (x - l);
	return result;
}

// A color given a luminosity (SetLum).
vec3 set_lum(vec3 c, float l)
{
	return clip_color(c + (l - lum(c)));
}

// The saturation of a color (Sat).
float sat(vec3 c)
{
	return max(max(c.r, c.g), c.b) - min(min(c.r, c.g), c.b);
}

// A color given a saturation, its hue kept (SetSat): the middle channel scaled
// between the least and the greatest.
vec3 set_sat(vec3 c, float s)
{
	float low = min(min(c.r, c.g), c.b);
	float high = max(max(c.r, c.g), c.b);
	vec3 result = vec3(0.0);
	if (high > low)
		result = (c - low) * s / (high - low);
	return result;
}

// One channel of color-dodge, color-burn and soft-light.
float dodge(float b, float s)
{
	float result = min(1.0, b / max(1.0 - s, 0.000001));
	if (s >= 1.0)
		result = 1.0;
	if (b <= 0.0)
		result = 0.0;
	return result;
}

float burn(float b, float s)
{
	float result = 1.0 - min(1.0, (1.0 - b) / max(s, 0.000001));
	if (s <= 0.0)
		result = 0.0;
	if (b >= 1.0)
		result = 1.0;
	return result;
}

float soft_light(float b, float s)
{
	float d = b <= 0.25 ? ((16.0 * b - 12.0) * b + 4.0) * b : sqrt(b);
	float result = b + (2.0 * s - 1.0) * (d - b);
	if (s <= 0.5)
		result = b - (1.0 - 2.0 * s) * b * (1.0 - b);
	return result;
}

// The blend of a source color with a backdrop color by a mode (2 multiply to 16 luminosity).
vec3 mix_color(int mode, vec3 b, vec3 s)
{
	vec3 result = s;
	if (mode == 2) {
		result = b * s;
	} else if (mode == 3) {
		result = b + s - b * s;
	} else if (mode == 4) {
		vec3 low = s * 2.0 * b;
		vec3 high = s + (2.0 * b - 1.0) - s * (2.0 * b - 1.0);
		result = mix(high, low, step(b, vec3(0.5)));
	} else if (mode == 5) {
		result = min(b, s);
	} else if (mode == 6) {
		result = max(b, s);
	} else if (mode == 7) {
		result = vec3(dodge(b.r, s.r), dodge(b.g, s.g), dodge(b.b, s.b));
	} else if (mode == 8) {
		result = vec3(burn(b.r, s.r), burn(b.g, s.g), burn(b.b, s.b));
	} else if (mode == 9) {
		vec3 low = b * 2.0 * s;
		vec3 high = b + (2.0 * s - 1.0) - b * (2.0 * s - 1.0);
		result = mix(high, low, step(s, vec3(0.5)));
	} else if (mode == 10) {
		result = vec3(soft_light(b.r, s.r), soft_light(b.g, s.g), soft_light(b.b, s.b));
	} else if (mode == 11) {
		result = abs(b - s);
	} else if (mode == 12) {
		result = b + s - 2.0 * b * s;
	} else if (mode == 13) {
		result = set_lum(set_sat(s, sat(b)), lum(b));
	} else if (mode == 14) {
		result = set_lum(set_sat(b, sat(s)), lum(b));
	} else if (mode == 15) {
		result = set_lum(s, lum(b));
	} else if (mode == 16) {
		result = set_lum(b, lum(s));
	}
	return result;
}

void main()
{
	vec4 texel = texture(layer, layer_position);
	vec2 pixel = floor(pixel_position);
	vec4 backdrop = texture(under, (pixel + 0.5 - frame.place.xy) * frame.place.zw);
	float opacity = frame.size.w;
	float alpha = texel.a;
	vec3 rgb = texel.rgb / max(alpha, 0.0001);

	// The filter functions the composition applies, as composite.frag's mode 1.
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

	// The clip's rectangle and rounded corners cut the source's share.
	float edge = 1.0;
	if (frame.edges.z > frame.edges.x) {
		vec2 overlap = clamp(min(frame.edges.zw, pixel + 1.0) - max(frame.edges.xy, pixel), 0.0, 1.0);
		edge = overlap.x * overlap.y;
	}
	alpha = alpha * edge * rounded_within(pixel, edge);

	// The backdrop's color without its alpha, and the source's share of the blend: (1 - ab) Cs + ab B(Cb, Cs).
	float under_alpha = backdrop.a;
	vec3 under_rgb = clamp(backdrop.rgb / max(under_alpha, 0.0001), 0.0, 1.0);
	vec3 blended = mix_color(int(frame.extra.y), under_rgb, rgb);
	vec3 part = (1.0 - under_alpha) * rgb + under_alpha * blended;
	color = vec4(part * alpha, alpha);
}
