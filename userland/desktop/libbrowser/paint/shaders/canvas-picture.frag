// zedBSD browser: colors one pixel of a canvas's quad that shows a picture
// (paint/canvas-gpu.c): the picture's texel, premultiplied, times the quad's
// coverage (the alpha of its color).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(set = 0, binding = 0) uniform sampler2D place;

layout(location = 0) in vec2 texel_position;
layout(location = 1) flat in vec4 item_color;

layout(location = 0) out vec4 color;

void main()
{
	color = texture(place, texel_position) * item_color.a;
}
