// zedBSD browser: places one quad of a canvas's drawing that a gradient paints
// (paint/canvas-gpu.c): canvas.vert's outputs, and the pixel's position.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size in pixels (xy), and one over the width and height of the
// masks' place (zw).  The fragment shader's words follow these.
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

// The corner of the unit square (xy; zw unused), from the vertex buffer (no
// gl_VertexIndex), read per vertex; the quad below is read per instance.
layout(location = 0) in vec4 corner;

// The quad, as canvas.vert reads it; of the color, the alpha is its coverage.
layout(location = 1) in vec4 rect;
layout(location = 2) in vec4 texel;
layout(location = 3) in vec4 color;

layout(location = 0) out vec2 texel_position;
layout(location = 1) flat out vec4 item_color;
// The pixel's position in the canvas (the fragment's centre at a pixel's centre).
layout(location = 2) noperspective out vec2 pixel_position;

void main()
{
	vec2 position = mix(rect.xy, rect.zw, corner.xy);
	vec2 held = texel.xy + 0.5;
	vec2 moving = texel.xy + position - rect.xy;

	gl_Position = vec4(position / frame.size.xy * 2.0 - 1.0, 0.0, 1.0);
	texel_position = mix(held, moving, texel.z) * frame.size.zw;
	item_color = color;
	pixel_position = position;
}
