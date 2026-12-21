// zedBSD browser: one axis of a layer's blur, into another layer (paint/layer.c).
//
// The kernel is the three box blurs of the CPU reference renderer made one: its
// weights are in the uniform block, four to a vector (the host pads the last
// vector with zeros), and the pixel takes the weighted sum of the layer's texels
// along the axis, a step apart, from the first tap's offset.  The layer's
// premultiplied colors are summed as they are, and the sampler clamps to the edge
// (a layer's border is transparent).  The number of vectors is the loop's count;
// the weights are indexed at run time (memory is, a push constant is not), and
// the loop takes four taps at a time so that no component is picked by a
// run-time index.  Drawn with composite.vert.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The layer blurred.
layout(set = 0, binding = 0) uniform sampler2D layer;

// The kernel's weights, four to a vector, up to 64 vectors (256 taps).
layout(set = 1, binding = 0) uniform Weights {
	vec4 values[64];
} weights;

// The target's size (unused here), and in extra: the number of weight vectors (x),
// the first tap's offset from the pixel in texels (y), one texel's step along the
// axis in the layer's coordinates (zw).
layout(push_constant) uniform Frame {
	vec4 size;
	vec4 tint;
	vec4 extra;
} frame;

layout(location = 1) in vec2 layer_position;

layout(location = 0) out vec4 color;

void main()
{
	vec4 sum = vec4(0.0);
	int groups = int(frame.extra.x);
	vec2 step_size = frame.extra.zw;

	for (int group = 0; group < groups; group++) {
		vec4 weight = weights.values[group];
		float tap = frame.extra.y + float(4 * group);
		sum += weight.x * texture(layer, layer_position + tap * step_size);
		sum += weight.y * texture(layer, layer_position + (tap + 1.0) * step_size);
		sum += weight.z * texture(layer, layer_position + (tap + 2.0) * step_size);
		sum += weight.w * texture(layer, layer_position + (tap + 3.0) * step_size);
	}

	color = sum;
}
