// zedBSD browser: places one part of a picture drawImage placed on a canvas
// (paint/canvas-gpu.c).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size in pixels (xy), and one over the width and height of the
// place the fragment shader reads (zw).
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

// The corner of the unit square (xy; zw unused), from the vertex buffer (no
// gl_VertexIndex), read per vertex; the part below is read per instance.
layout(location = 0) in vec4 corner;

// The part: its rectangle in pixels (whole numbers); the point of the place
// its left and top edges read (xy) with the texels a pixel moves (zw, 0 where
// every pixel of an edge column or row reads one point); whether it is
// smoothed (color.r) and its coverage (color.a); and the picture's first and
// last texels in the place.
layout(location = 1) in vec4 rect;
layout(location = 2) in vec4 map;
layout(location = 3) in vec4 color;
layout(location = 4) in vec4 bounds;

layout(location = 0) noperspective out vec2 offset;
layout(location = 1) flat out vec4 item_color;
layout(location = 2) flat out vec4 item_map;
layout(location = 3) flat out vec4 item_bounds;
layout(location = 4) flat out vec2 place_scale;

void main()
{
	vec2 position = mix(rect.xy, rect.zw, corner.xy);

	gl_Position = vec4(position / frame.size.xy * 2.0 - 1.0, 0.0, 1.0);
	offset = position - rect.xy;
	item_color = color;
	item_map = map;
	item_bounds = bounds;
	place_scale = frame.size.zw;
}
