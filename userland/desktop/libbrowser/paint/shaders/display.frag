// zedBSD browser: colors one pixel of a display item (paint/vulkan.c): a
// rectangle, a glyph, an image, a rounded rectangle or a shadow without blur
// (a blurred shadow is drawn by shadow.frag, a glyph that shows an image by
// tile.frag).
//
// The coverage rules are the CPU reference renderer's (paint/software.c): a
// rectangle covers a pixel by the area of the pixel square it overlaps, and a
// glyph's coverage is its bitmap's texel at the pixel (the glyph's rectangle is
// on whole pixels).  An image covers a pixel as a rectangle does, with the
// color of the image under the pixel's centre, the four texels around it mixed by
// their nearness (a bilinear sampler on texels premultiplied by their alpha; the same steps as the CPU
// renderer's, in single precision), and its alpha scaled by the item's.  Either is
// cut by the rounded corners of the clips around it, as the CPU renderer cuts them
// (one box, each corner one clip's: paint/vulkan.c makes it), each corner's share by
// area from a formula both renderers evaluate.  A rounded rectangle (kind 5) is also cut by
// its own corners, from its whole rectangle before the clip cut it, and one that
// is a ring covers only what its outer shape covers beyond the shape inset by the
// ring (paint/vector/vec-rrect.c's ring coverage).  A shadow
// without blur (kind 6) covers a pixel by the area its rounded rectangle covers, or
// for an inset one the share the rectangle leaves.  The color goes out premultiplied (its
// alpha times the coverage, and the color times that), and the blend state
// (one, one minus source alpha) mixes it over the target.  The atlas is read
// through a bilinear sampler: a glyph's texel at its centre (the same value as a
// nearest one), an image between its texels (no texelFetch, which the Raspberry
// Pi's V3D compiler does not take).  A large image is in a texture of its own,
// which the same sampler reads: its size in texels is item_texels.zw (0 for an
// image in the atlas).  No early return: an optimizer turns one into a break out
// of a switch, which some GPUs' compilers do not take.
//
// The item's packed words (paint/instance.h): item_paint.x is the color's red,
// green and blue in 255ths, item_paint.y its alpha in 255ths plus 256 times the
// detail word, which is the kind (0 rectangle, 1 glyph, 2 image, 3 sideways
// glyph, 4 the other way, 5 rounded rectangle, 6 shadow) plus 8 for a mask or an
// inset shadow, plus 16 for an image that reads the nearest texel, plus 32 times
// a ring's width in pixels.  item_source
// holds a glyph's offset from a pixel to its texel (or an image's unclipped top
// left and texels to a pixel, or the radii of a rounded rectangle),
// item_shape an image's place in the atlas or a rounded rectangle before the
// clip cut it.
//
// The order of the steps below keeps the registers within the V3D's: the rounded
// clip first, and one texture read.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The atlas: each glyph's coverage in every channel, and the images' pixels.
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

// The share of a pixel a rounded rectangle covers: the rectangle's overlap with
// the pixel, cut by each corner.
float rrect(vec2 pixel, vec4 box, vec4 rx, vec4 ry)
{
	vec2 overlap = clamp(min(box.zw, pixel + 1.0) - max(box.xy, pixel), 0.0, 1.0);
	return min(overlap.x * overlap.y, corners(pixel, box, rx, ry));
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
// the two counts once, as a factor of edge (edge 0: a glyph, the clip's share).
float within(float share, float edge)
{
	return edge > 0.0 ? (share < edge ? share / edge : 1.0) : share;
}

void main()
{
	vec2 pixel = floor(pixel_position);
	float clip_share = rounded(pixel);
	vec2 overlap = clamp(min(item_rect.zw, pixel + 1.0) - max(item_rect.xy, pixel), 0.0, 1.0);
	float whole = overlap.x * overlap.y;

	// The detail word and the alpha.
	float detail = floor(item_paint.y * (1.0 / 256.0));
	float alpha = (item_paint.y - detail * 256.0) / 255.0;
	// A rounded rectangle's ring in whole pixels (0 without one), which the rest of the word does not reach.
	float ring = floor(detail * (1.0 / 32.0));
	detail -= ring * 32.0;
	bool nearest = detail > 15.5;
	detail = nearest ? detail - 16.0 : detail;
	bool other = detail > 7.5;
	float kind = other ? detail - 8.0 : detail;
	bool image = kind > 1.5 && kind < 2.5;
	float edge = whole;
	float coverage = whole;

	if (kind > 4.5) {
		// A rounded rectangle (kind 5): the overlap with the quad's rectangle (cut to its clip), and the share its
		// own corners leave.  A shadow without blur (kind 6): the overlap, times its rectangle's share by area, or what
		// that leaves for an inset one.
		float share = rrect(pixel, item_shape, item_source, item_texels);
		if (ring > 0.5)
			share = clamp(share - rrect(pixel, item_shape + vec4(ring, ring, -ring, -ring), max(item_source - ring, 0.0), max(item_texels - ring, 0.0)), 0.0, 1.0);
		if (other)
			share = 1.0 - share;
		coverage = kind > 5.5 ? whole * share : min(whole, share);
	}
	vec4 texel = vec4(1.0);
	if (kind > 0.5 && kind < 4.5) {
		// The place read, in texels.
		vec2 place;
		vec2 side = vec2(frame.size.z);
		if (image) {
			// An image: the texel under the pixel's centre (the nearest one for an image that reads it).
			place = (pixel + 0.5 - item_source.xy) * item_source.zw;
			place = mix(place, floor(place) + 0.5, nearest ? 1.0 : 0.0);
			place = item_shape.xy + clamp(place, vec2(0.5), item_texels.xy - 0.5);
			side = item_texels.z > 0.0 ? item_texels.zw : side;
		} else {
			// A glyph: its texel at this pixel, the place turned for a sideways one (a clockwise one's x runs through
			// source rows backwards, a counterclockwise one's y through columns backwards).
			place = pixel;
			if (kind > 3.5)
				place = vec2(-pixel.y, pixel.x);
			else if (kind > 2.5)
				place = vec2(pixel.y, -pixel.x);
			place += item_source.xy + 0.5;
			coverage = 1.0;
			edge = 0.0;
		}
		texel = texture(glyphs, place / side);
	}
	float amount = alpha * coverage * within(clip_share, edge);

	// An image's own colors, else the item's color covered by the texel's alpha (a mask, a glyph or none).
	if (image && !other)
		color = texel * amount;
	else
		color = vec4(paint_color(item_paint.x), 1.0) * (texel.a * amount);
}
