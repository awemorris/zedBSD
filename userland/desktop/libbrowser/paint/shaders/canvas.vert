// zedBSD browser: places one quad of a canvas's drawing (paint/canvas-gpu.c).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size in pixels (xy), and one over the width and height of the
// place the fragment shader reads (zw).
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

// The corner of the unit square (xy; zw unused), from the vertex buffer (no
// gl_VertexIndex), read per vertex; the quad below is read per instance.
layout(location = 0) in vec4 corner;

// The quad: its rectangle in pixels (left, top, right, bottom, whole
// numbers), the texel at its top left (xy) with the texels a pixel moves (z:
// 1, or 0 when every pixel reads that one texel; w unused), and its color
// premultiplied by its alpha and coverage.
layout(location = 1) in vec4 rect;
layout(location = 2) in vec4 texel;
layout(location = 3) in vec4 color;

// Where the pixel reads the place (the centre of a texel at the centre of a
// pixel), and the color (location 1, as flat.frag reads it).
layout(location = 0) out vec2 texel_position;
layout(location = 1) flat out vec4 item_color;

void main()
{
	vec2 position = mix(rect.xy, rect.zw, corner.xy);
	vec2 held = texel.xy + 0.5;
	vec2 moving = texel.xy + position - rect.xy;

	gl_Position = vec4(position / frame.size.xy * 2.0 - 1.0, 0.0, 1.0);
	texel_position = mix(held, moving, texel.z) * frame.size.zw;
	item_color = color;
}
