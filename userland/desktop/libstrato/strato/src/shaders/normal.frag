// vk2d-probe: the picture, its alpha scaled by the weight (normal, add and sub).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450
layout(location = 0) in vec2 uv1;
layout(location = 1) in vec2 uv2;
layout(location = 2) in float weight;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D image1;
layout(set = 0, binding = 1) uniform sampler2D image2;
void main() { color = texture(image1, uv1) * vec4(1.0, 1.0, 1.0, weight); }
