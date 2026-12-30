// zedBSD browser: colors one pixel of a canvas's quad by the picture a pattern
// or a drawn picture samples (paint/canvas-gpu.c): the picture at the point the
// pixel's centre maps to, sampled as the CPU samples it (canvas/canvas-mask.c,
// canvas/canvas-image.c), times the global alpha and the coverage the mask
// gives the pixel.
//
// The words (after the vertex shader's 16 bytes): matrix_x and matrix_y map
// the pixel's centre into the pixels of the picture's part (u from
// matrix_x.xyz, v from matrix_y.xyz), matrix_x.w is the global alpha and
// matrix_y.w 1 when smoothed.  part is where the part is in the place of the
// placed pictures (xy) and its size (zw), wrap 1 for a direction that repeats,
// 0 for one that is nothing outside the part and -1 for one that holds the
// part's edge pixels (xy), one over the place's size (zw); limits keeps the
// point on a rectangle of the part's pixels (left, top, right, bottom).
//
// Smoothed, the four texels around the point are blended by its distances,
// read one by one (the sampler takes the nearest) rather than by the sampler's
// linear filter.  No loop, no texelFetch and no early return (the Raspberry
// Pi's V3D compiler).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The masks' place, and the placed pictures' place.
layout(set = 0, binding = 0) uniform sampler2D place;
layout(set = 1, binding = 0) uniform sampler2D pictures;

layout(push_constant) uniform Texture {
	layout(offset = 16) vec4 matrix_x;
	vec4 matrix_y;
	vec4 part;
	vec4 wrap;
	vec4 limits;
} fill;

layout(location = 0) in vec2 texel_position;
layout(location = 1) flat in vec4 item_color;
layout(location = 2) noperspective in vec2 pixel_position;

layout(location = 0) out vec4 color;

// The texel (i, j) of the part: wrapped, the edge's, or nothing outside.
vec4 texel(vec2 at)
{
	vec2 wrapped = at - floor((at + 0.5) / fill.part.zw) * fill.part.zw;
	vec2 inside = step(vec2(-0.5), at) * step(at, fill.part.zw - 0.5);
	vec2 repeats = step(vec2(0.5), fill.wrap.xy);
	vec2 holds = step(fill.wrap.xy, vec2(-0.5));
	vec2 used = mix(at, wrapped, repeats);
	vec2 seen = max(mix(inside, vec2(1.0), repeats), holds);
	vec2 held = clamp(used, vec2(0.0), fill.part.zw - 1.0);
	return texture(pictures, (fill.part.xy + held + 0.5) * fill.wrap.zw) * (seen.x * seen.y);
}

void main()
{
	vec2 center = floor(pixel_position) + 0.5;
	vec2 point = vec2(fill.matrix_x.x * center.x + fill.matrix_x.y * center.y + fill.matrix_x.z,
			  fill.matrix_y.x * center.x + fill.matrix_y.y * center.y + fill.matrix_y.z);
	float smoothed = fill.matrix_y.w;
	point = clamp(point, fill.limits.xy, fill.limits.zw);

	// Smoothed, from the texel centres around; otherwise the texel the point is in (a
	// point a hair below a whole number is that number's, as the CPU's double has it).
	vec2 moved = smoothed > 0.5 ? point - 0.5 : point + 1.0 / 1024.0;
	vec2 first = floor(moved);
	vec2 far = smoothed > 0.5 ? moved - first : vec2(0.0);
	vec4 upper = mix(texel(first), texel(first + vec2(1.0, 0.0)), far.x);
	vec4 lower = mix(texel(first + vec2(0.0, 1.0)), texel(first + vec2(1.0, 1.0)), far.x);
	color = mix(upper, lower, far.y) * (fill.matrix_x.w * item_color.a * texture(place, texel_position).r);
}
