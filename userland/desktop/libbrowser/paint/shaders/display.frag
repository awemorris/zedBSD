// zedBSD browser: colors one pixel of a display item (paint/vulkan.c).
//
// The coverage rules are the CPU reference renderer's (paint/software.c): a
// rectangle covers a pixel by the area of the pixel square it overlaps, and a
// glyph's coverage is its bitmap's texel at the pixel (the glyph's rectangle is
// on whole pixels).  An image covers a pixel as a rectangle does, with the
// color of its texel under the pixel's centre (the same steps as the CPU
// renderer's, in single precision) and its alpha scaled by the item's.  Either is
// cut by the rounded corners of the clip around it, as the CPU renderer cuts them
// (one clip's: paint/vulkan.c picks it), each corner's share by area from a
// formula both renderers evaluate.  A rounded rectangle (kind 5) is also cut by
// its own corners, from its whole rectangle before the clip cut it.  The color goes out premultiplied (its
// alpha times the coverage, and the color times that), and the blend state
// (one, one minus source alpha) mixes it over the target.  The atlas is read
// through a nearest sampler at a texel's centre (no texelFetch, which the
// Raspberry Pi's V3D compiler does not take).  No early return: an optimizer
// turns one into a break out of a switch, which some GPUs' compilers do not take.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The atlas: each glyph's coverage in every channel, and the images' pixels.
layout(set = 0, binding = 0) uniform sampler2D glyphs;

// The atlas is this many texels on a side (PAINT_GPU_ATLAS_SIZE).
const float ATLAS = 2048.0;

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
	return texture(glyphs, (index + 0.5) / ATLAS);
}

// The share of a pixel one corner of a rounded rectangle leaves (1 outside the
// corner's box): the pixel's centre c, the corner's ellipse centre e and radii r,
// and the corner's box from low to high.  The distance of the centre to the
// ellipse to first order, d = g / (2 sqrt(q)) with g the ellipse's implicit
// function in the unit circle and q the squared length of its gradient in pixels,
// gives a ramp of half a pixel each side of the curve: paint/vector/vec-rrect.c's
// formula, which the CPU renderer evaluates.
float corner(vec2 c, vec2 e, vec2 r, vec2 low, vec2 high)
{
	float share = 1.0;
	if (r.x > 0.0 && r.y > 0.0 && c.x >= low.x && c.x < high.x && c.y >= low.y && c.y < high.y) {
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
	float share = corner(c, vec2(box.x + rx.x, box.y + ry.x), vec2(rx.x, ry.x), box.xy, vec2(box.x + rx.x, box.y + ry.x));
	share = min(share, corner(c, vec2(box.z - rx.y, box.y + ry.y), vec2(rx.y, ry.y), vec2(box.z - rx.y, box.y), vec2(box.z, box.y + ry.y)));
	share = min(share, corner(c, vec2(box.z - rx.z, box.w - ry.z), vec2(rx.z, ry.z), vec2(box.z - rx.z, box.w - ry.z), box.zw));
	share = min(share, corner(c, vec2(box.x + rx.w, box.w - ry.w), vec2(rx.w, ry.w), vec2(box.x, box.w - ry.w), vec2(box.x + rx.w, box.w)));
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

void main()
{
	vec2 pixel = floor(pixel_position);
	float coverage;

	if (item_atlas.z > 1.5 && item_atlas.z < 2.5) {
		// An image: the rectangle's overlap, and the texel under the pixel's centre.
		vec2 low = max(item_rect.xy, pixel);
		vec2 high = min(item_rect.zw, pixel + 1.0);
		vec2 overlap = clamp(high - low, 0.0, 1.0);
		vec2 place = floor((pixel + 0.5 - item_source.xy) * item_source.zw);
		place = clamp(place, vec2(0.0), item_texels.xy - 1.0);
		vec4 texel = fetch(floor(item_atlas.xy) + place);
		float alpha = texel.a * item_color.a * overlap.x * overlap.y * rounded(pixel);
		vec3 shade = item_atlas.w > 0.5 ? item_color.rgb : texel.rgb;
		color = vec4(shade * alpha, alpha);
	} else {
		if (item_atlas.z < 0.5) {
			// A rectangle: the overlap of [pixel, pixel + 1) with it, on each axis.
			vec2 low = max(item_rect.xy, pixel);
			vec2 high = min(item_rect.zw, pixel + 1.0);
			vec2 overlap = clamp(high - low, 0.0, 1.0);
			coverage = overlap.x * overlap.y;
		} else if (item_atlas.z > 4.5) {
			// A rounded rectangle: the overlap with the quad's rectangle (cut to its clip), and the share its own corners leave.
			vec2 low = max(item_rect.xy, pixel);
			vec2 high = min(item_rect.zw, pixel + 1.0);
			vec2 overlap = clamp(high - low, 0.0, 1.0);
			coverage = min(overlap.x * overlap.y, rrect(pixel, item_shape, item_source, item_texels));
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

		float alpha = item_color.a * coverage * rounded(pixel);
		color = vec4(item_color.rgb * alpha, alpha);
	}
}
