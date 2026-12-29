// zedBSD browser: colors one pixel of a canvas's quad by its gradient
// (paint/canvas-gpu.c): the ramp's color at the place of the pixel's centre,
// found as the CPU finds it (paint/vector/vec-gradient.c), times the global
// alpha and the coverage the mask gives the pixel.
//
// The words (after the vertex shader's 16 bytes): matrix_x and matrix_y map
// the pixel's centre into gradient space (x from matrix_x.xyz, y from
// matrix_y.xyz), matrix_x.w is the global alpha and matrix_y.w the ramp's row
// in the place of the pictures.  shape.w is the kind: 0 linear (t = shape.x x
// + shape.y y + shape.z of the pixel's centre), 1 conic (shape.xy the centre,
// shape.z the start in turns), 3 painting nothing.
//
// No loop, no texelFetch and no early return (the Raspberry Pi's V3D
// compiler), and the turn of a conic gradient by a polynomial rather than atan.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The masks' place, and the pictures' place, whose last rows hold the ramps.
layout(set = 0, binding = 0) uniform sampler2D place;
layout(set = 1, binding = 0) uniform sampler2D ramps;

layout(push_constant) uniform Fill {
	layout(offset = 16) vec4 matrix_x;
	vec4 matrix_y;
	vec4 shape;
} fill;

layout(location = 0) in vec2 texel_position;
layout(location = 1) flat in vec4 item_color;
layout(location = 2) noperspective in vec2 pixel_position;

layout(location = 0) out vec4 color;

// The share of a whole turn that atan2(y, x) makes, -0.5 to 0.5 (0 at the origin), from a polynomial of the
// arctangent over 0 to 1 (Abramowitz and Stegun 4.4.47, within 1e-5 radian).
float turn(float y, float x)
{
	float ax = abs(x);
	float ay = abs(y);
	float high = max(ax, ay);
	float z = high > 0.0 ? min(ax, ay) / high : 0.0;
	float s = z * z;
	float a = z * (0.9998660 + s * (-0.3302995 + s * (0.1801410 + s * (-0.0851330 + s * 0.0208351)))) * 0.15915494309189535;
	a = ay > ax ? 0.25 - a : a;
	a = x < 0.0 ? 0.5 - a : a;
	return y < 0.0 ? -a : a;
}

void main()
{
	vec2 center = floor(pixel_position) + 0.5;
	vec2 point = vec2(fill.matrix_x.x * center.x + fill.matrix_x.y * center.y + fill.matrix_x.z,
			  fill.matrix_y.x * center.x + fill.matrix_y.y * center.y + fill.matrix_y.z);
	float kind = fill.shape.w;
	float painted = 1.0;
	float t = 0.0;

	if (kind > 2.5) {
		painted = 0.0;
	} else if (kind > 0.5) {
		// The angle from up, clockwise, less the start; the centre itself has t = 0.
		vec2 d = point - fill.shape.xy;
		if (max(abs(d.x), abs(d.y)) >= 0.000001) {
			t = turn(d.x, -d.y) - fill.shape.z;
			t -= floor(t);
		}
	} else {
		t = fill.shape.x * center.x + fill.shape.y * center.y + fill.shape.z;
	}

	// The ramp's texel, t = 1 the last one; the ramp is as wide as the place.
	t = clamp(t, 0.0, 1.0);
	float index = min(floor(t * 2048.0), 2047.0);
	vec4 ramp = texture(ramps, vec2((index + 0.5) / 2048.0, fill.matrix_y.w));
	color = ramp * (painted * fill.matrix_x.w * item_color.a * texture(place, texel_position).r);
}
