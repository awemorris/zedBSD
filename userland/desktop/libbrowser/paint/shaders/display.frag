// zedBSD browser: colors one pixel of a display item (paint/vulkan.c).
//
// The coverage rules are the CPU reference renderer's (paint/software.c): a
// rectangle covers a pixel by the area of the pixel square it overlaps, and a
// glyph's coverage is its bitmap's texel at the pixel (the glyph's rectangle is
// on whole pixels).  An image covers a pixel as a rectangle does, with the
// color of the image under the pixel's centre, the four texels around it mixed by
// their nearness (a bilinear sampler on texels premultiplied by their alpha; the same steps as the CPU
// renderer's, in single precision), and its alpha scaled by the item's.  Either is
// cut by the rounded corners of the clip around it, as the CPU renderer cuts them
// (one clip's: paint/vulkan.c picks it), each corner's share by area from a
// formula both renderers evaluate.  A rounded rectangle (kind 5) is also cut by
// its own corners, from its whole rectangle before the clip cut it.  A piece of a blurred
// shadow (kind 6) covers a pixel by the share of the shadow's rounded rectangle (item_shape,
// item_source and item_texels, not on whole pixels) that a Gaussian of deviation item_atlas.x
// centred on the pixel covers, in the same steps as paint/software.c's (an inset
// one without blur, item_atlas.x 0, by the area the rectangle covers), or for an
// inset shadow (item_atlas.w 1) the share the rectangle leaves.  A glyph that shows an image (item_atlas.w 1)
// takes the image's texel under the pixel's centre in place of its color (un-premultiplied): the image's place in the atlas and its
// tile's top left in item_shape, its size in texels and its texels to a pixel in item_texels, the tiles repeated.  The color goes out premultiplied (its
// alpha times the coverage, and the color times that), and the blend state
// (one, one minus source alpha) mixes it over the target.  The atlas is read
// through a bilinear sampler: a glyph's and a tile's texel at its centre (the same value as a nearest one), an
// image between its texels (no texelFetch, which the
// Raspberry Pi's V3D compiler does not take).  A large image is in a texture of its own, which the same
// sampler reads: its size in texels is item_texels.zw (0 for an image in the atlas).  No early return: an optimizer
// turns one into a break out of a switch, which some GPUs' compilers do not take.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The atlas: each glyph's coverage in every channel, and the images' pixels.
layout(set = 0, binding = 0) uniform sampler2D glyphs;

// The atlas's side in texels is the push constant's z (the atlas grows when a frame needs more; the vertex
// shader's block names the same bytes, whose x and y are the target's size).
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

layout(location = 5) noperspective in vec2 pixel_position;

layout(location = 0) flat in vec4 item_rect;
layout(location = 1) flat in vec4 item_color;
layout(location = 2) flat in vec4 item_atlas;
layout(location = 3) flat in vec4 item_source;
layout(location = 4) flat in vec4 item_texels;
layout(location = 6) flat in vec4 item_clip;
layout(location = 7) flat in vec4 item_radius_x;
layout(location = 8) flat in vec4 item_radius_y;
layout(location = 9) flat in vec4 item_shape;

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
			for (int row = 0; row < 8; row++) {
				float y = y_from + stride * (float(row) + 0.5);
				float left = box.x + shadow_inset(y, box.y, box.w, vec2(rx.x, ry.x), vec2(rx.w, ry.w));
				float right = box.z - shadow_inset(y, box.y, box.w, vec2(rx.y, ry.y), vec2(rx.z, ry.z));
				float t = (y - c.y) * k;
				sum += (shadow_erf((right - c.x) * k) - shadow_erf((left - c.x) * k)) * exp2(-(t * t) * 1.44269504);
			}
			value = sum * stride * k * 0.28209479;
		}
	}
	return clamp(value, 0.0, 1.0);
}

void main()
{
	vec2 pixel = floor(pixel_position);
	float coverage;
	float edge = 0.0;

	if (item_atlas.z > 1.5 && item_atlas.z < 2.5) {
		// An image: the rectangle's overlap, and the texel under the pixel's centre
		// (an image with item_shape.x of 1 reads the centre of the texel under it: the nearest one).
		vec2 low = max(item_rect.xy, pixel);
		vec2 high = min(item_rect.zw, pixel + 1.0);
		vec2 overlap = clamp(high - low, 0.0, 1.0);
		vec2 place = (pixel + 0.5 - item_source.xy) * item_source.zw;
		place = mix(place, floor(place) + 0.5, item_shape.x);
		place = clamp(place, vec2(0.5), item_texels.xy - 0.5);
		vec2 side = item_texels.z > 0.0 ? item_texels.zw : vec2(frame.size.z);
		vec4 texel = texture(glyphs, (floor(item_atlas.xy) + place) / side);
		float share = item_color.a * overlap.x * overlap.y * rounded_within(pixel, overlap.x * overlap.y);
		color = item_atlas.w > 0.5 ? vec4(item_color.rgb, 1.0) * (texel.a * share) : texel * share;
	} else {
		if (item_atlas.z < 0.5) {
			// A rectangle: the overlap of [pixel, pixel + 1) with it, on each axis.
			vec2 low = max(item_rect.xy, pixel);
			vec2 high = min(item_rect.zw, pixel + 1.0);
			vec2 overlap = clamp(high - low, 0.0, 1.0);
			coverage = overlap.x * overlap.y;
			edge = coverage;
		} else if (item_atlas.z > 4.5) {
			// A rounded rectangle (kind 5): the overlap with the quad's rectangle (cut to its clip), and the share its
			// own corners leave.  A piece of a shadow (kind 6): the overlap, times the shadow's Gaussian coverage (an
			// inset one without blur, item_atlas.x 0, its rectangle's by area), or what that leaves for an inset one.
			vec2 low = max(item_rect.xy, pixel);
			vec2 high = min(item_rect.zw, pixel + 1.0);
			vec2 overlap = clamp(high - low, 0.0, 1.0);
			float share;
			edge = overlap.x * overlap.y;
			if (item_atlas.z > 5.5 && item_atlas.x > 0.0)
				share = shadow(pixel, item_shape, item_source, item_texels, item_atlas.x);
			else
				share = rrect(pixel, item_shape, item_source, item_texels);
			if (item_atlas.w > 0.5)
				share = 1.0 - share;
			if (item_atlas.z > 5.5)
				coverage = overlap.x * overlap.y * share;
			else
				coverage = min(overlap.x * overlap.y, share);
		} else if (item_atlas.z > 3.5) {
			// A counterclockwise sideways glyph: destination x runs through source rows, destination y through columns backwards.
			ivec2 offset = ivec2(pixel - item_source.xy);
			ivec2 texel = ivec2(item_atlas.xy) + ivec2(int(item_source.z) - 1 - offset.y, offset.x);
			coverage = fetch(vec2(texel)).a;
		} else if (item_atlas.z > 2.5) {
			// A clockwise sideways glyph: destination x runs through source rows backwards.
			ivec2 offset = ivec2(pixel - item_source.xy);
			ivec2 texel = ivec2(item_atlas.xy) + ivec2(offset.y, int(item_source.z) - 1 - offset.x);
			coverage = fetch(vec2(texel)).a;
		} else {
			// A glyph: its texel at this pixel.
			ivec2 texel = ivec2(item_atlas.xy + pixel - item_rect.xy);
			coverage = fetch(vec2(texel)).a;
		}

		// A glyph that shows an image (item_atlas.w 1): the texel of the tiles under the pixel's centre (one before the
		// first tile is the first's), its alpha scaled by the item's, in place of the color, as the CPU renderer finds it.
		vec4 shade = item_color;
		if (item_atlas.z > 0.5 && item_atlas.z < 4.5 && item_atlas.w > 0.5) {
			vec2 place = max(floor((pixel + 0.5 - item_shape.zw) * item_texels.zw), vec2(0.0));
			place -= item_texels.xy * floor((place + 0.5) / item_texels.xy);
			vec4 texel = fetch(floor(item_shape.xy) + place);
			shade = vec4(texel.a > 0.0 ? texel.rgb / texel.a : vec3(0.0), texel.a * item_color.a);
		}
		float alpha = shade.a * coverage * rounded_within(pixel, edge);
		color = vec4(shade.rgb * alpha, alpha);
	}
}
