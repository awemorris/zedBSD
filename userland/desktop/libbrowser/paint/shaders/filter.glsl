// zedBSD browser: one pass of a <filter>'s program over a picture (paint/layer.c),
// included by filter*.frag, each of which draws the modes of one part
// (FILTER_PART), so that no compiler meets more of them than it can hold.
//
// The pixels and the modes are compared as floats, which the Raspberry Pi's
// compiler takes (it takes no integer comparison).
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

// The parts, as paint/layer.c's pipelines of them.
#define FILTER_POINT	0
#define FILTER_COMBINE	1
#define FILTER_TRANSFER	2
#define FILTER_BLUR	3
#define FILTER_MOVE	4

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
	vec2 centre = vec2(at) + 0.5;
	bool inside = centre.x >= 0.0 && centre.y >= 0.0 && centre.x < frame.size.x && centre.y < frame.size.y;
	return texture(picture_a, centre * frame.extra.zw) * float(inside);
}

// A pixel of the second picture, transparent past its edges.
vec4 read_b(ivec2 at)
{
	vec2 centre = vec2(at) + 0.5;
	bool inside = centre.x >= 0.0 && centre.y >= 0.0 && centre.x < frame.size.x && centre.y < frame.size.y;
	return texture(picture_b, centre * frame.extra.zw) * float(inside);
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
	// The two values a table's or a discrete function's answer lies between (one
	// for a discrete one), found without branches so that each is read once.
	int last = max(count - 1, 0);
	float at = value * float(last);
	int entry = min(int(at), max(last - 1, 0));
	int step_at = min(int(value * float(count)), last);
	int low = kind == 2 ? step_at : entry;
	int high = kind == 2 ? step_at : min(entry + 1, last);
	float share = kind == 2 ? 0.0 : at - float(entry);
	float ends[2];
	for (int side = 0; side < 2; side++)
		ends[side] = table_value(first + (side == 0 ? low : high));
	float looked = mix(ends[0], ends[1], share);

	// Gamma, with pow(0, e) as C has it.
	float powered = value > 0.0 ? pow(value, numbers_of.w) : (numbers_of.w == 0.0 ? 1.0 : (numbers_of.w < 0.0 ? 1.0e30 : 0.0));

	float made = value;
	if ((kind == 1 || kind == 2) && count > 0)
		made = looked;
	else if (kind == 3)
		made = numbers_of.x * value + numbers_of.y;
	else if (kind == 4)
		made = numbers_of.z * powered + numbers.values[channel * 3 + 2].x;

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
	vec4 result = vec4(0.0);

#if FILTER_PART == FILTER_POINT
	float mode = frame.size.z;
	if (mode < 0.5) {
		// A flood, its color as it is stored.
		result = frame.tint;
	} else if (mode < 2.5) {
		// A matrix on the colors without the alpha multiplied in.
		vec4 held = unpremultiplied(working(read_a(pixel)));
		vec4 offsets = numbers.values[4];
		vec4 made = clamp(vec4(dot(numbers.values[0], held) + offsets.x, dot(numbers.values[1], held) + offsets.y,
			dot(numbers.values[2], held) + offsets.z, dot(numbers.values[3], held) + offsets.w), 0.0, 1.0);
		result = stored(vec4(made.rgb * made.a, made.a));
	} else if (mode < 6.5) {
		// A shadow's shade: its color over the input's coverage.
		float alpha = read_a(pixel).a * frame.tint.a;
		result = stored(vec4(frame.tint.rgb * alpha, alpha));
	} else if (mode < 8.5) {
		// The picture as it is.
		result = read_a(pixel);
	} else {
		// The picture's coverage alone, its colors black.
		result = vec4(0.0, 0.0, 0.0, read_a(pixel).a);
	}
#elif FILTER_PART == FILTER_COMBINE
	result = stored(combined(working(read_a(pixel)), working(read_b(pixel))));
#elif FILTER_PART == FILTER_TRANSFER
	// The four channels' transfer functions.
	vec4 held = unpremultiplied(working(read_a(pixel)));
	// The channels in turn in a loop, and the table's two values in one, so that
	// a compiler sees one lookup, not one for each.
	vec4 turn = held;
	vec4 made = vec4(0.0);
	for (int channel = 0; channel < 4; channel++) {
		made = vec4(made.yzw, transfer_value(turn.x, channel));
		turn = turn.yzwx;
	}
	result = stored(vec4(made.rgb * made.a, made.a));
#elif FILTER_PART == FILTER_BLUR
	result = stored(blurred(pixel));
#else
	if (frame.size.z < 6.0) {
		// The picture moved.
		result = stored(moved_a(pixel));
	} else {
		// The input over its moved shade.
		vec4 input_pixel = working(read_a(pixel));
		result = stored(input_pixel + moved_b(pixel) * (1.0 - input_pixel.a));
	}
#endif

	// The box cuts the result.
	vec2 centre = vec2(pixel) + 0.5;
	bool kept = centre.x >= frame.box.x && centre.y >= frame.box.y && centre.x < frame.box.z && centre.y < frame.box.w;
	color = result * float(kept);
}
