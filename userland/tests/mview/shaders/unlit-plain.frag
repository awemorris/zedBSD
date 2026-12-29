/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Colours an unlit fragment without sampling a texture (--texture=off):
 * writes the material's pre-mixed colour directly.
 */
#version 450

layout(location = 0) in vec2 texture_coordinate;

layout(location = 0) out vec4 fragment_color;

layout(push_constant) uniform Material {
    layout(offset = 112) vec4 color;
} material;

void main()
{
    fragment_color = material.color;
}
