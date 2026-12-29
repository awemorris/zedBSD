// vk2d-probe: two pictures, each thinned by its own alpha, added (premultiplied).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450
layout(location = 0) in vec2 uv1;
layout(location = 1) in vec2 uv2;
layout(location = 2) in float weight;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D image1;
layout(set = 0, binding = 1) uniform sampler2D image2;
vec4 pick(sampler2D image, vec2 uv)
{
	vec2 inside = step(vec2(0.0), uv) * step(uv, vec2(1.0));
	return texture(image, uv) * (inside.x * inside.y);
}
void main()
{
	vec4 p1 = pick(image1, uv1);
	vec4 p2 = pick(image2, uv2);
	float a1 = p1.a * weight;
	float a2 = p2.a * (1.0 - weight);
	color = vec4(p1.rgb * a1 + p2.rgb * a2, a1 + a2);
}
