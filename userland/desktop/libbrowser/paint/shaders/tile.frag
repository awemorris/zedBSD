// zedBSD browser: colors one pixel of a glyph that shows an image (kinds 1, 3
// and 4 with 8 added, paint/vulkan.c).  The glyph's coverage is its bitmap's
// texel at the pixel, as display.frag reads a glyph's (item_source is the offset
// from the pixel's place, turned for a sideways one, to the texel).  Its color
// is the texel of the image's tiles under the pixel's centre (one before the
// first tile is the first's), un-premultiplied, its alpha scaled by the item's,
// as the CPU renderer finds it: the image's place in the atlas in item_shape.xy
// and its tile's top left in item_shape.zw, its size in texels in item_texels.xy
// and its texels to a pixel in item_texels.zw, the tiles repeated.  item_paint.y
// is the item's alpha in 255ths plus 256 times the detail word, the kind plus 8.
// The atlas is read through a bilinear sampler at texel centres (the same value
// as a nearest one; no texelFetch, which the Raspberry Pi's V3D compiler does
// not take).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The atlas: each glyph's coverage in every channel, and the images' pixels.
layout(set = 0, binding = 0) uniform sampler2D glyphs;

// The atlas's side in texels is the push constant's z.
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

layout(location = 1) noperspective in vec2 pixel_position;
layout(location = 2) flat in vec2 item_paint;
layout(location = 3) flat in vec4 item_source;
layout(location = 4) flat in vec4 item_texels;
layout(location = 5) flat in vec4 item_shape;
layout(location = 6) flat in vec4 item_clip;
layout(location = 7) flat in vec4 item_radius_x;
layout(location = 8) flat in vec4 item_radius_y;

layout(location = 0) out vec4 color;

// The texel at an index of the atlas.
vec4 fetch(vec2 index)
{
	return texture(glyphs, (index + 0.5) / frame.size.z);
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

void main()
{
	vec2 pixel = floor(pixel_position);
	float share = rounded(pixel);
	float detail = floor(item_paint.y * (1.0 / 256.0));
	float alpha = (item_paint.y - detail * 256.0) / 255.0;
	float kind = detail - 8.0;

	// The glyph's coverage, the place turned for a sideways one.
	vec2 place = pixel;
	if (kind > 3.5)
		place = vec2(-pixel.y, pixel.x);
	else if (kind > 2.5)
		place = vec2(pixel.y, -pixel.x);
	float coverage = fetch(item_source.xy + place).a;

	// The image's texel of the tiles under the pixel's centre.
	place = max(floor((pixel + 0.5 - item_shape.zw) * item_texels.zw), vec2(0.0));
	place -= item_texels.xy * floor((place + 0.5) / item_texels.xy);
	vec4 texel = fetch(item_shape.xy + place);
	vec3 shade = texel.a > 0.0 ? texel.rgb / texel.a : vec3(0.0);
	float amount = texel.a * alpha * coverage * share;
	color = vec4(shade * amount, amount);
}
