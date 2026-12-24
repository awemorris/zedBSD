// zedBSD browser: colors one pixel of a piece of a blurred box shadow (kind 6,
// paint/vulkan.c).  It covers the pixel by the share of the shadow's rounded
// rectangle (item_shape, item_source and item_texels: the box and its corners'
// horizontal and vertical radii, not on whole pixels) that a Gaussian centred on
// the pixel covers, in the same steps as paint/software.c's, or for an inset one
// the share the rectangle leaves; times the overlap with the quad's rectangle,
// cut by the rounded clip as the CPU renderer cuts it.  item_paint.x is the
// color's red, green and blue in 255ths, item_paint.y its alpha in 255ths plus
// 256 times the detail word, which is the flag of being inset plus twice the
// Gaussian's deviation in 64ths of a pixel (paint/instance.h).  The color goes
// out premultiplied.  The loop over the rows is written out: the Raspberry Pi's
// V3D compiler takes no loop.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(location = 0) flat in vec4 item_rect;
layout(location = 1) noperspective in vec2 pixel_position;
layout(location = 2) flat in vec2 item_paint;
layout(location = 3) flat in vec4 item_source;
layout(location = 4) flat in vec4 item_texels;
layout(location = 5) flat in vec4 item_shape;
layout(location = 6) flat in vec4 item_clip;
layout(location = 7) flat in vec4 item_radius_x;
layout(location = 8) flat in vec4 item_radius_y;

layout(location = 0) out vec4 color;

// The color of a paint word: red, green and blue in 255ths.
vec3 paint_color(float word)
{
	float red = floor(word * (1.0 / 65536.0));
	float rest = word - red * 65536.0;
	float green = floor(rest * (1.0 / 256.0));
	return vec3(red, green, rest - green * 256.0) / 255.0;
}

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
// item's rectangle, cut to the clip, covers by its overlap, as the CPU renderer
// measures it: where a curve runs along the straight edge both measure the same
// strip, so the least of the two counts once, as a factor of edge.
float rounded_within(vec2 pixel, float edge)
{
	float share = rounded(pixel);
	if (edge > 0.0)
		share = share < edge ? share / edge : 1.0;
	return share;
}

// The error function, by Abramowitz and Stegun's formula 7.1.26, as paint/vector/vec-rrect.c's
// vec_erf evaluates it.
float shadow_erf(float x)
{
	float m = abs(x);
	float t = 1.0 / (1.0 + 0.3275911 * m);
	float p = ((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t;
	float v = clamp(1.0 - p * exp2(-(m * m) * 1.44269504), 0.0, 1.0);
	return x < 0.0 ? -v : v;
}

// How far in from its side a rounded rectangle's edge is at the height y: the top
// corner's ellipse (its horizontal and vertical radius in upper) above its centre,
// else the bottom corner's (lower) below its centre.
float shadow_inset(float y, float top, float bottom, vec2 upper, vec2 lower)
{
	float inset = 0.0;
	if (upper.y > 0.0 && y < top + upper.y) {
		float d = (top + upper.y - y) / upper.y;
		inset = upper.x * (1.0 - sqrt(max(0.0, 1.0 - d * d)));
	} else if (lower.y > 0.0 && y > bottom - lower.y) {
		float d = (y - (bottom - lower.y)) / lower.y;
		inset = lower.x * (1.0 - sqrt(max(0.0, 1.0 - d * d)));
	}
	return inset;
}

// One row of the window at the height y: the weight of the row's span (its left
// and right ends from the corners' curves) integrated along x, times the
// Gaussian's weight at y; c is the pixel's centre and k 1 / (sigma sqrt 2).
float shadow_row(vec2 c, vec4 box, vec4 rx, vec4 ry, float k, float y)
{
	float left = box.x + shadow_inset(y, box.y, box.w, vec2(rx.x, ry.x), vec2(rx.w, ry.w));
	float right = box.z - shadow_inset(y, box.y, box.w, vec2(rx.y, ry.y), vec2(rx.z, ry.z));
	float t = (y - c.y) * k;
	return (shadow_erf((right - c.x) * k) - shadow_erf((left - c.x) * k)) * exp2(-(t * t) * 1.44269504);
}

// The share of a pixel's centre that a rounded rectangle (box, and its corners' radii rx
// and ry) blurred by a Gaussian of deviation sigma covers: where the three-deviation
// window meets no corner on one axis, the product of two error functions' differences;
// else the Gaussian's weight summed over 8 rows of the window, each row's span integrated
// along x exactly.
float shadow(vec2 pixel, vec4 box, vec4 rx, vec4 ry, float sigma)
{
	float k = 0.70710678 / sigma;
	vec2 c = pixel + 0.5;
	float reach = 3.0 * sigma;
	float band_top = box.y + max(ry.x, ry.y);
	float band_bottom = box.w - max(ry.z, ry.w);
	float band_left = box.x + max(rx.x, rx.w);
	float band_right = box.z - max(rx.y, rx.z);
	float y_from = max(box.y, c.y - reach);
	float y_to = min(box.w, c.y + reach);
	float value = 0.0;
	if (y_to > y_from) {
		if ((y_from >= band_top && y_to <= band_bottom) ||
		    (max(box.x, c.x - reach) >= band_left && min(box.z, c.x + reach) <= band_right)) {
			value = 0.25 * (shadow_erf((box.z - c.x) * k) - shadow_erf((box.x - c.x) * k)) *
			    (shadow_erf((box.w - c.y) * k) - shadow_erf((box.y - c.y) * k));
		} else {
			float stride = (y_to - y_from) / 8.0;
			float sum = 0.0;
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 0.5);
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 1.5);
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 2.5);
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 3.5);
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 4.5);
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 5.5);
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 6.5);
			sum += shadow_row(c, box, rx, ry, k, y_from + stride * 7.5);
			value = sum * stride * k * 0.28209479;
		}
	}
	return clamp(value, 0.0, 1.0);
}

void main()
{
	vec2 pixel = floor(pixel_position);
	float detail = floor(item_paint.y * (1.0 / 256.0));
	float alpha = (item_paint.y - detail * 256.0) / 255.0;
	float sigma = floor(detail * 0.5);
	bool inset = detail - sigma * 2.0 > 0.5;
	vec2 overlap = clamp(min(item_rect.zw, pixel + 1.0) - max(item_rect.xy, pixel), 0.0, 1.0);
	float whole = overlap.x * overlap.y;
	float share = shadow(pixel, item_shape, item_source, item_texels, sigma / 64.0);
	if (inset)
		share = 1.0 - share;
	float amount = alpha * (whole * share) * rounded_within(pixel, whole);
	color = vec4(paint_color(item_paint.x) * amount, amount);
}
