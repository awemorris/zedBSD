// Keiland compositor: samples a linear two-plane NV12 image.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(set = 0, binding = 0) uniform sampler2D planeY;
layout(set = 0, binding = 1) uniform sampler2D planeUV;

layout(location = 0) in vec2 texcoord;
layout(location = 0) out vec4 color;

void main()
{
	// A chroma sample lies at the left one of its two columns of luma, where a
	// display's plane reads it too: a quarter of a chroma pixel left of the
	// middle of the pair, so the sample is asked for that much to the right.
	vec2 chroma = texcoord + vec2(0.25 / float(textureSize(planeUV, 0).x), 0.0);
	float y = texture(planeY, texcoord).r;
	vec2 uv = texture(planeUV, chroma).rg - vec2(0.5, 0.5);
	y = (y - 16.0 / 255.0) * (255.0 / 219.0);
	float u = uv.x * (255.0 / 224.0);
	float v = uv.y * (255.0 / 224.0);
	float r = y + 1.5748 * v;
	float g = y - 0.187324 * u - 0.468124 * v;
	float b = y + 1.8556 * u;
	color = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);
}
