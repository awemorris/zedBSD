// zedBSD browser: colors one pixel of a canvas's quad by its mask
// (paint/canvas-gpu.c): the color, premultiplied, times the coverage the mask
// gives the pixel.  A quad without a mask reads a texel of 1.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(set = 0, binding = 0) uniform sampler2D place;

layout(location = 0) in vec2 texel_position;
layout(location = 1) flat in vec4 item_color;

layout(location = 0) out vec4 color;

void main()
{
	color = item_color * texture(place, texel_position).r;
}
