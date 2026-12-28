// zedBSD browser: one pass of a <filter>'s program over a picture (paint/layer.c).
//
// Every picture is stored in sRGB with the alpha multiplied in; a pass that
// works in linearRGB turns what it reads into that and what it puts out back,
// so that the dark colors keep their steps in eight bits.  A pixel is read by
// its own place in texels (the sampler reads a texel's centre), and past the
// picture's edges is transparent.  What a pass does is the mode in size.z, the
// numbers it takes are in the push constants and, for a matrix, the transfer
// functions and a blur's weights, in the uniform block.  The pixels are worked
// out as svg/svg-filter.c works them out.  Drawn with composite.vert.  There is
// no early return.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The first input's picture, and the second's (the first again for a pass of one).
layout(set = 0, binding = 0) uniform sampler2D picture_a;
layout(set = 2, binding = 0) uniform sampler2D picture_b;

// A matrix's rows (four vectors of factors and one of the offsets), the transfer
// functions (three vectors a channel: kind, first and count; slope, intercept,
// amplitude and exponent; offset; then the table values, four to a vector) or a
// blur's weights, four to a vector.
layout(set = 1, binding = 0) uniform Numbers {
	vec4 values[64];
} numbers;

// The target's size (the pictures', in texels), the mode and whether the pass
// works in linearRGB; a color or the composite's k1, k4, k5 and k6; a blur's
// vectors of weights and first tap, and one texel in the image's coordinates;
// the box the result is cut to; the composite's four factors of the two alphas;
// a move in texels and a blur's axis.
layout(push_constant) uniform Frame {
	vec4 size;
	vec4 tint;
	vec4 extra;
	vec4 box;
	vec4 factors;
	vec4 move;
} frame;

layout(location = 0) noperspective in vec2 pixel_position;

layout(location = 0) out vec4 color;

// The sRGB channels in linearRGB (IEC 61966-2-1).
vec3 linear_of(vec3 value)
{
	vec3 curved = pow((value + 0.055) / 1.055, vec3(2.4));
	return mix(value / 12.92, curved, step(vec3(0.04045), value));
}

// The linearRGB channels in sRGB.
vec3 srgb_of(vec3 value)
{
	vec3 curved = 1.055 * pow(value, vec3(1.0 / 2.4)) - 0.055;
	return mix(value * 12.92, curved, step(vec3(0.0031308), value));
}

// A stored pixel in the space the pass works in.
vec4 working(vec4 held)
{
	vec4 result = held;
	if (frame.size.w > 0.5 && held.a > 0.0)
		result = vec4(linear_of(clamp(held.rgb / held.a, 0.0, 1.0)) * held.a, held.a);
	return result;
}

// A pixel of the space the pass works in as it is stored.
vec4 stored(vec4 held)
{
	vec4 result = held;
	if (frame.size.w > 0.5 && held.a > 0.0)
		result = vec4(srgb_of(clamp(held.rgb / held.a, 0.0, 1.0)) * held.a, held.a);
	return result;
}

// A pixel of the first picture, transparent past its edges.
vec4 read_a(ivec2 at)
{
	bool inside = at.x >= 0 && at.y >= 0 && at.x < int(frame.size.x) && at.y < int(frame.size.y);
	return texture(picture_a, (vec2(at) + 0.5) * frame.extra.zw) * float(inside);
}

// A pixel of the second picture, transparent past its edges.
vec4 read_b(ivec2 at)
{
	bool inside = at.x >= 0 && at.y >= 0 && at.x < int(frame.size.x) && at.y < int(frame.size.y);
	return texture(picture_b, (vec2(at) + 0.5) * frame.extra.zw) * float(inside);
}

// One value of the transfer functions' tables (its place in its vector picked by a
// dot product, not a run-time index of a component).
float table_value(int index)
{
	vec4 group = numbers.values[12 + index / 4];
	return dot(group, 1.0 - step(0.5, abs(vec4(0.0, 1.0, 2.0, 3.0) - float(index % 4))));
}

// What one channel's transfer function makes of a value in 0 to 1.
float transfer_value(float value, int channel)
{
	vec4 kind_of = numbers.values[channel * 3];
	vec4 numbers_of = numbers.values[channel * 3 + 1];
	int kind = int(kind_of.x);
	int first = int(kind_of.y);
	int count = int(kind_of.z);
	float made = value;

	if (kind == 1 && count > 0) {
		// A table: a line between each two of the values at even steps.
		float at = value * float(count - 1);
		int entry = int(at);
		if (entry >= count - 1)
			made = table_value(first + count - 1);
		else
			made = mix(table_value(first + entry), table_value(first + entry + 1), at - float(entry));
	} else if (kind == 2 && count > 0) {
		// Discrete: each value a step of an even part of the input.
		made = table_value(first + min(int(value * float(count)), count - 1));
	} else if (kind == 3) {
		made = numbers_of.x * value + numbers_of.y;
	} else if (kind == 4) {
		// Gamma, with pow(0, e) as C has it.
		float powered = 0.0;
		if (value > 0.0)
			powered = pow(value, numbers_of.w);
		else if (numbers_of.w == 0.0)
			powered = 1.0;
		else if (numbers_of.w < 0.0)
			powered = 1.0e30;
		made = numbers_of.z * powered + numbers.values[channel * 3 + 2].x;
	}

	return clamp(made, 0.0, 1.0);
}

// The color of a premultiplied pixel without the alpha multiplied in.
vec4 unpremultiplied(vec4 held)
{
	vec4 result = vec4(0.0, 0.0, 0.0, held.a);
	if (held.a > 0.0)
		result.rgb = clamp(held.rgb / held.a, 0.0, 1.0);
	return result;
}

// The second picture read a move back from a pixel, the four texels around it mixed.
vec4 moved_b(ivec2 pixel)
{
	vec2 from = vec2(pixel) - frame.move.xy;
	ivec2 first = ivec2(floor(from));
	vec2 share = from - floor(from);
	vec4 top = mix(working(read_b(first)), working(read_b(first + ivec2(1, 0))), share.x);
	vec4 bottom = mix(working(read_b(first + ivec2(0, 1))), working(read_b(first + ivec2(1, 1))), share.x);
	return mix(top, bottom, share.y);
}

// The first picture read a move back from a pixel, as moved_b.
vec4 moved_a(ivec2 pixel)
{
	vec2 from = vec2(pixel) - frame.move.xy;
	ivec2 first = ivec2(floor(from));
	vec2 share = from - floor(from);
	vec4 top = mix(working(read_a(first)), working(read_a(first + ivec2(1, 0))), share.x);
	vec4 bottom = mix(working(read_a(first + ivec2(0, 1))), working(read_a(first + ivec2(1, 1))), share.x);
	return mix(top, bottom, share.y);
}

// The sum of the first picture's texels along the blur's axis by its weights.
vec4 blurred(ivec2 pixel)
{
	vec4 sum = vec4(0.0);
	int groups = int(frame.extra.x);
	ivec2 axis = ivec2(frame.move.zw);

	for (int group = 0; group < groups; group++) {
		vec4 weight = numbers.values[group];
		ivec2 tap = pixel + axis * (int(frame.extra.y) + 4 * group);
		sum += weight.x * working(read_a(tap));
		sum += weight.y * working(read_a(tap + axis));
		sum += weight.z * working(read_a(tap + 2 * axis));
		sum += weight.w * working(read_a(tap + 3 * axis));
	}

	return sum;
}

// The two pictures put together: k1 A B + A (c0 + c1 B.a) + B (c2 + c3 A.a) + k4
// + k5 min(A B.a, B A.a) + k6 max(A B.a, B A.a), which says every operator of
// feComposite and every mode of feBlend.
vec4 combined(vec4 a, vec4 b)
{
	vec4 lower = min(a * b.a, b * a.a);
	vec4 higher = max(a * b.a, b * a.a);
	vec4 result = frame.tint.x * a * b + a * (frame.factors.x + frame.factors.y * b.a) + b * (frame.factors.z + frame.factors.w * a.a) +
		frame.tint.y + frame.tint.z * lower + frame.tint.w * higher;
	result = clamp(result, 0.0, 1.0);
	return vec4(min(result.rgb, vec3(result.a)), result.a);
}

void main()
{
	ivec2 pixel = ivec2(floor(pixel_position));
	int mode = int(frame.size.z);
	vec4 result = vec4(0.0);

	if (mode == 0) {
		// A flood, its color as it is stored.
		result = frame.tint;
	} else if (mode == 1) {
		result = stored(combined(working(read_a(pixel)), working(read_b(pixel))));
	} else if (mode == 2) {
		// A matrix on the colors without the alpha multiplied in.
		vec4 held = unpremultiplied(working(read_a(pixel)));
		vec4 offsets = numbers.values[4];
		vec4 made = clamp(vec4(dot(numbers.values[0], held) + offsets.x, dot(numbers.values[1], held) + offsets.y,
			dot(numbers.values[2], held) + offsets.z, dot(numbers.values[3], held) + offsets.w), 0.0, 1.0);
		result = stored(vec4(made.rgb * made.a, made.a));
	} else if (mode == 3) {
		// The four channels' transfer functions.
		vec4 held = unpremultiplied(working(read_a(pixel)));
		vec4 made = vec4(transfer_value(held.r, 0), transfer_value(held.g, 1), transfer_value(held.b, 2), transfer_value(held.a, 3));
		result = stored(vec4(made.rgb * made.a, made.a));
	} else if (mode == 4) {
		result = stored(blurred(pixel));
	} else if (mode == 5) {
		result = stored(moved_a(pixel));
	} else if (mode == 6) {
		// A shadow's shade: its color over the input's coverage.
		float alpha = read_a(pixel).a * frame.tint.a;
		result = stored(vec4(frame.tint.rgb * alpha, alpha));
	} else if (mode == 7) {
		// The input over its moved shade.
		vec4 input_pixel = working(read_a(pixel));
		result = stored(input_pixel + moved_b(pixel) * (1.0 - input_pixel.a));
	} else if (mode == 8) {
		// The picture as it is.
		result = read_a(pixel);
	} else {
		// The picture's coverage alone, its colors black.
		result = vec4(0.0, 0.0, 0.0, read_a(pixel).a);
	}

	// The box cuts the result.
	bool kept = pixel.x >= int(frame.box.x) && pixel.y >= int(frame.box.y) && pixel.x < int(frame.box.z) && pixel.y < int(frame.box.w);
	color = result * float(kept);
}
