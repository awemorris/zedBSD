// zedBSD browser: one pixel of a video drawn from the two planes of its
// picture, luma (R8) and interleaved Cb and Cr (R8G8), cut by a rounded clip
// (video.frag draws one without).  The video covers a pixel by the area of the
// pixel square its rectangle overlaps, cut by the clip's corners, as an image
// does.  The place read is the pixel's centre in the luma plane's texels, held
// within them; chroma is sited at the left of each pair of luma columns and
// between each pair of rows, and read bilinearly.  The colour is converted
// after the filtering, clamped, and goes out premultiplied by its share.  No
// loop, early return, gl_FragCoord or texelFetch, which some GPUs' compilers
// do not take.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(set = 0, binding = 0) uniform sampler2D luma_plane;
layout(set = 0, binding = 1) uniform sampler2D chroma_plane;

layout(push_constant) uniform Video {
	vec4 target;
	vec4 rect;
	vec4 source;
	vec4 clip;
	vec4 radius;
	vec4 luma;
	vec4 chroma;
} video;

layout(location = 0) noperspective in vec2 pixel_position;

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

// The share the rounded clip leaves of the share edge the video's rectangle,
// cut to the clip, covers by its overlap (display.frag's within); the clip's
// radii are circular.
float rounded_within(vec2 pixel, float edge)
{
	float share = corners(pixel, video.clip, video.radius, video.radius);
	return edge > 0.0 ? (share < edge ? share / edge : 1.0) : share;
}

void main()
{
	// A quarter of a pixel more, so that the floor of a centre that lands on a
	// whole number (in a picture drawn shrunk) does not fall a pixel short.
	vec2 pixel = floor(pixel_position + 0.25);
	vec2 size = video.target.zw;
	vec2 overlap = clamp(min(video.rect.zw, pixel + 1.0) - max(video.rect.xy, pixel), 0.0, 1.0);
	float edge = overlap.x * overlap.y;

	// The place in the luma plane, and in the chroma plane of pairs.  A
	// picture turned a quarter turn or three is read down its columns: source
	// is then the rows' first.
	vec2 at = mix(pixel + 0.5, pixel.yx + 0.5, video.luma.w);
	vec2 place = clamp((at - video.source.xy) * video.source.zw, vec2(0.5), size - 0.5);
	vec2 pairs = floor((size + 1.0) * 0.5);
	vec2 pair = clamp(vec2(place.x * 0.5 + 0.25, place.y * 0.5), vec2(0.5), pairs - 0.5);

	// YCbCr to RGB.
	float y = texture(luma_plane, place / size).r;
	vec2 c = texture(chroma_plane, pair / pairs).rg - 128.0 / 255.0;
	float light = video.luma.x * (y - video.luma.y);
	vec3 rgb = vec3(light + video.chroma.x * c.y, light + video.chroma.y * c.x + video.chroma.z * c.y, light + video.chroma.w * c.x);
	rgb = clamp(rgb, 0.0, 1.0);

	float share = edge * rounded_within(pixel, edge) * video.luma.z;
	color = vec4(rgb * share, share);
}
