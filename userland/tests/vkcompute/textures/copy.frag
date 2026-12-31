#version 450
// Colours each pixel of a 64 x 64 target with the texel of a 16 x 16 image under it.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
layout(set = 0, binding = 1) uniform sampler2D tex;
layout(location = 0) out uint color;
uint pack(vec4 v)
{
	uvec4 u = uvec4(v * 255.0 + 0.5);
	return u.r | (u.g << 8) | (u.b << 16) | (u.a << 24);
}
void main()
{
	color = pack(texelFetch(tex, ivec2(gl_FragCoord.xy) / 4, 0));
}
