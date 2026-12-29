// zedBSD browser: colors one pixel of a picture drawImage placed on a canvas
// (paint/canvas-gpu.c): the picture sampled as the CPU samples it
// (canvas/canvas-image.c), its texels premultiplied, times the coverage.
//
// The point of the pixel's centre is held inside the picture's part; smoothed,
// the four texels around it are blended by its distances, read one by one (the
// sampler takes the nearest) rather than by the sampler's linear filter.  No
// texelFetch and no early return (the Raspberry Pi's V3D compiler).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(set = 0, binding = 0) uniform sampler2D place;

layout(location = 0) noperspective in vec2 offset;
layout(location = 1) flat in vec4 item_color;
layout(location = 2) flat in vec4 item_map;
layout(location = 3) flat in vec4 item_bounds;
layout(location = 4) flat in vec2 place_scale;

layout(location = 0) out vec4 color;

vec4 texel(vec2 at)
{
	return texture(place, (clamp(at, item_bounds.xy, item_bounds.zw) + 0.5) * place_scale);
}

void main()
{
	vec2 point = item_map.xy + item_map.zw * (floor(offset) + 0.5);
	float smoothed = item_color.r;

	// Smoothed, from the texel centres around; otherwise the texel the point is in (a
	// point a hair below a whole number is that number's, as the CPU's double has it).
	vec2 moved = smoothed > 0.5 ? point - 0.5 : point + 1.0 / 1024.0;
	vec2 first = floor(moved);
	vec2 far = smoothed > 0.5 ? moved - first : vec2(0.0);
	vec4 upper = mix(texel(first), texel(first + vec2(1.0, 0.0)), far.x);
	vec4 lower = mix(texel(first + vec2(0.0, 1.0)), texel(first + vec2(1.0, 1.0)), far.x);
	color = mix(upper, lower, far.y) * item_color.a;
}
