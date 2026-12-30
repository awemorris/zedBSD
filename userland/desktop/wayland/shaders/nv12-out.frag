// Keiland compositor: four bytes of an NV12 picture in each texel (record-nv12.c).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
// Values referenced: ITU-R BT.709 (luma weights 0.2126 0.7152 0.0722 and the
// colour difference scales 1.8556 and 1.5748), limited range 8 bit codes.
#version 450

// picture: the visible width and height, the coded height, unused.
// packed: the packed picture's width and height, unused, unused.
layout(push_constant) uniform Nv12 {
	vec4 picture;
	vec4 packed;
} nv12;

// The picture read, of the visible size, sampled linearly.
layout(set = 0, binding = 0) uniform sampler2D source;

layout(location = 0) in vec2 place;
layout(location = 0) out vec4 bytes;

const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

// The limited range Y of the pixel at (column, row), from 0 to 1.
float luma(float column, float row)
{
	vec2 at = (vec2(column, row) + vec2(0.5)) / nv12.picture.xy;
	vec3 colour = textureLod(source, at, 0.0).rgb;

	return (16.0 + 219.0 * dot(colour, LUMA)) / 255.0;
}

// The Cb and Cr of the 2x2 pixels whose top left is (2 column, 2 row), from 0 to 1.
vec2 chroma(float column, float row)
{
	// The corner shared by the four pixels: one linear sample is their average.
	vec2 at = (2.0 * vec2(column, row) + vec2(1.0)) / nv12.picture.xy;
	vec3 colour = textureLod(source, at, 0.0).rgb;
	float weighted = dot(colour, LUMA);

	return vec2((128.0 + 224.0 * (colour.b - weighted) / 1.8556) / 255.0,
		    (128.0 + 224.0 * (colour.r - weighted) / 1.5748) / 255.0);
}

// One exit, with no early return (an early return becomes an OpSwitch).
void main()
{
	vec2 texel = floor(place);
	vec4 result;

	if (texel.y < nv12.picture.z) {
		// Four luma samples of one row; past the visible size the last repeats.
		float row = min(texel.y, nv12.picture.y - 1.0);
		float first = 4.0 * texel.x;
		float last = nv12.picture.x - 1.0;

		result = vec4(luma(min(first, last), row),
			      luma(min(first + 1.0, last), row),
			      luma(min(first + 2.0, last), row),
			      luma(min(first + 3.0, last), row));
	} else {
		// Two Cb Cr pairs of one chroma row; the last pair and row repeat.
		float row = min(texel.y - nv12.picture.z, nv12.picture.y * 0.5 - 1.0);
		float first = 2.0 * texel.x;
		float last = nv12.picture.x * 0.5 - 1.0;

		result = vec4(chroma(min(first, last), row), chroma(min(first + 1.0, last), row));
	}

	bytes = result;
}
