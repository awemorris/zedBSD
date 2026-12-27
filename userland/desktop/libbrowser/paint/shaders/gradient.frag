// zedBSD browser: colors one pixel of a gradient's ramp item (paint/vulkan.c):
// the ramp's color at the place of the pixel's centre, as the CPU renderer
// finds it (paint/software.c), covered by the item's rectangle and cut by the
// clip's rounded corners as display.frag covers and cuts an image.  The ramp is
// IMG_RAMP_WIDTH (512) texels by item_shape.z rows, its texels premultiplied,
// each row's first texel the last of the row before; a row is read between its
// texels alone, at its centre.
//
// The item's words (paint/instance.h): item_source holds the pixel of the
// point's origin and what a pixel adds to the point; item_texels the factor
// and bias that give the place along the ramp and the size of the ramp's own
// texture (0 when it is in the atlas); item_shape the ramp's place in the
// atlas, its rows and its turn; item_paint.y the item's alpha in 255ths plus
// 256 times the detail word, 7 plus 8 for a radial ramp or 16 for a conic one,
// plus 32 for a repeating one.
//
// No loop, no texelFetch and no early return (the Raspberry Pi's V3D compiler),
// and the turn of a conic ramp by a polynomial rather than atan.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The atlas, or the ramp's own texture.
layout(set = 0, binding = 0) uniform sampler2D glyphs;

// The atlas's side in texels is the push constant's z (the atlas grows when a frame needs more; the vertex
// shader's block names the same bytes, whose x and y are the target's size).
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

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

// The share the rounded clip leaves of the share edge that the item's rectangle,
// cut to the clip, covers by its overlap, as the CPU renderer measures it: where a
// curve runs along the straight edge both measure the same strip, so the least of
// the two counts once, as a factor of edge (edge 0: the clip's share).
float within(float share, float edge)
{
	return edge > 0.0 ? (share < edge ? share / edge : 1.0) : share;
}

// The share of a whole turn that atan2(y, x) makes, -0.5 to 0.5 (0 at the origin), from a polynomial of the
// arctangent over 0 to 1 (Abramowitz and Stegun 4.4.47, within 1e-5 radian).
float turn(float y, float x)
{
	float ax = abs(x);
	float ay = abs(y);
	float high = max(ax, ay);
	float z = high > 0.0 ? min(ax, ay) / high : 0.0;
	float s = z * z;
	float a = z * (0.9998660 + s * (-0.3302995 + s * (0.1801410 + s * (-0.0851330 + s * 0.0208351)))) * 0.15915494309189535;
	a = ay > ax ? 0.25 - a : a;
	a = x < 0.0 ? 0.5 - a : a;
	return y < 0.0 ? -a : a;
}

void main()
{
	vec2 pixel = floor(pixel_position);
	float clip_share = rounded(pixel);
	vec2 overlap = clamp(min(item_rect.zw, pixel + 1.0) - max(item_rect.xy, pixel), 0.0, 1.0);
	float whole = overlap.x * overlap.y;
	float detail = floor(item_paint.y * (1.0 / 256.0));
	float alpha = (item_paint.y - detail * 256.0) / 255.0;
	float word = detail - 7.0;
	bool repeating = word > 31.5;
	word = repeating ? word - 32.0 : word;
	float kind = word * 0.125;
	vec2 p = (pixel + 0.5 - item_source.xy) * item_source.zw;
	float t = p.x + p.y;
	if (kind > 1.5) {
		t = turn(p.x, -p.y) - item_shape.w;
		t -= floor(t);
	} else if (kind > 0.5) {
		t = length(p);
	}
	float u = t * item_texels.x + item_texels.y;
	u = repeating ? u - floor(u) : clamp(u, 0.0, 1.0);
	float place = u * item_shape.z * 511.0;
	float row = min(floor(place * (1.0 / 511.0)), item_shape.z - 1.0);
	vec2 texel = vec2(place - row * 511.0 + 0.5, row + 0.5);
	vec2 side = item_texels.z > 0.0 ? item_texels.zw : vec2(frame.size.z);
	color = texture(glyphs, (item_shape.xy + texel) / side) * (alpha * whole * within(clip_share, whole));
}
