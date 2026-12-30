// zedBSD browser: places one corner of a mapped layer's quad (paint/layer.c).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size in pixels (x, y) and, for the fragment shader, the
// composition's mode and opacity (z, w), its tint, and its counts (blur: the
// groups of four taps, the first tap's offset in texels and one texel's step in
// the layer's coordinates).  The block is the same in the three layer shaders.
layout(push_constant) uniform Frame {
	vec4 size;
	vec4 tint;
	vec4 extra;
} frame;

// The corner's place in the parent's pixels (xy: the quad's corner after the
// group's map, divided by its w) and in the layer (zw: its coordinates, 0 to 1),
// from the vertex buffer (no gl_VertexIndex, which i915's native compiler does not take).  Each
// quad has six vertices of its own, with the same clip in each: no
// instance-rate input, which the Raspberry Pi's V3D does not take.
layout(location = 0) in vec4 corner;

// The rounded clip that cuts the composition, as an item of the main pipeline's
// is cut: its rectangle in pixels (none when z is not past x) and its corners'
// horizontal and vertical radii (top left, top right, bottom right, bottom left).
layout(location = 1) in vec4 clip;
layout(location = 2) in vec4 radius_x;
layout(location = 3) in vec4 radius_y;

// The corner's w (x; the rest 0): 1 but for a group seen in perspective, whose
// picture it makes the interpolation of the layer's coordinates follow.  The
// position is divided by it already, so it is multiplied back.
layout(location = 4) in vec4 depth;

// The position in pixels (what gl_FragCoord is at the fragment shader, which the
// V3D's compiler does not take there) and the layer's coordinates.
layout(location = 0) noperspective out vec2 pixel_position;
layout(location = 1) out vec2 layer_position;

layout(location = 2) flat out vec4 item_clip;
layout(location = 3) flat out vec4 item_radius_x;
layout(location = 4) flat out vec4 item_radius_y;

void main()
{
	gl_Position = vec4((corner.xy / frame.size.xy * 2.0 - 1.0) * depth.x, 0.0, depth.x);
	pixel_position = corner.xy;
	layer_position = corner.zw;
	item_clip = clip;
	item_radius_x = radius_x;
	item_radius_y = radius_y;
}
