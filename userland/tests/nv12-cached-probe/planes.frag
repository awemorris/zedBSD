// nv12-cached-probe: writes the two planes of a linear NV12 picture as they are (red Y, green Cb, blue Cr).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(set = 0, binding = 0) uniform sampler2D planeY;
layout(set = 0, binding = 1) uniform sampler2D planeUV;

layout(location = 0) in vec2 texcoord;
layout(location = 0) out vec4 color;

void main()
{
	color = vec4(texture(planeY, texcoord).r, texture(planeUV, texcoord).rg, 1.0);
}
