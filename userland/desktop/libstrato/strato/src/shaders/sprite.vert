// vk2d-probe: places one corner of a quad and passes its texture places and weight.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 in_uv1;
layout(location = 2) in vec2 in_uv2;
layout(location = 3) in float in_weight;
layout(location = 0) out vec2 uv1;
layout(location = 1) out vec2 uv2;
layout(location = 2) out float weight;
void main() { gl_Position = vec4(position, 0.0, 1.0); uv1 = in_uv1; uv2 = in_uv2; weight = in_weight; }
