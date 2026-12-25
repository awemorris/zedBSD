// zedBSD browser: places one display item's quad (paint/vulkan.c).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size in pixels (x, y), and the atlas's side in texels (z, which the fragment shader reads); w is unused.
layout(push_constant) uniform Frame {
	vec4 size;
} frame;

// The corner of the unit square, from the vertex buffer (no gl_VertexIndex,
// which i915's native compiler does not take), read per vertex; the item
// below is read per instance, once for its six vertices.
layout(location = 0) in vec2 corner;

// The item (struct gpu_item, paint/instance.h): its exact rectangle in pixels
// (left, top, right, bottom); paint, the color's red, green and blue in 255ths
// (x) and its alpha with the detail word of its kind (y: alpha + 256 * detail);
// source, texels and shape, whose meaning the kind gives (the fragment
// shaders'); and the rounded clip that cuts it: its rectangle in pixels (none
// when z is not past x) and its corners' horizontal and vertical radii (top
// left, top right, bottom right, bottom left).  The vertex inputs are 32
// words, as many as the Raspberry Pi's GPU passes: one more would need
// another shader.
layout(location = 1) in vec4 rect;
layout(location = 2) in vec2 paint;
layout(location = 3) in vec4 source;
layout(location = 4) in vec4 texels;
layout(location = 5) in vec4 shape;
layout(location = 6) in vec4 clip;
layout(location = 7) in vec4 radius_x;
layout(location = 8) in vec4 radius_y;

layout(location = 0) flat out vec4 item_rect;

// The position in pixels (what gl_FragCoord is at the fragment shader, which the
// V3D's compiler does not take there): it interpolates linearly in the target.
layout(location = 1) noperspective out vec2 pixel_position;

layout(location = 2) flat out vec2 item_paint;
layout(location = 3) flat out vec4 item_source;
layout(location = 4) flat out vec4 item_texels;
layout(location = 5) flat out vec4 item_shape;
layout(location = 6) flat out vec4 item_clip;
layout(location = 7) flat out vec4 item_radius_x;
layout(location = 8) flat out vec4 item_radius_y;

void main()
{
	// The quad covers every pixel the rectangle touches, so that a partly
	// covered edge pixel is drawn and the fragment shader weighs it.
	vec2 position = mix(floor(rect.xy), ceil(rect.zw), corner);

	gl_Position = vec4(position / frame.size.xy * 2.0 - 1.0, 0.0, 1.0);
	pixel_position = position;
	item_rect = rect;
	item_paint = paint;
	item_source = source;
	item_texels = texels;
	item_shape = shape;
	item_clip = clip;
	item_radius_x = radius_x;
	item_radius_y = radius_y;
}
