/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Colours an unlit opaque or blended fragment: texel times material colour,
 * written unchanged without lighting.
 */
#version 450

layout(set = 0, binding = 0) uniform sampler2D surface_texture;

layout(location = 0) in vec2 texture_coordinate;

layout(location = 0) out vec4 fragment_color;

layout(push_constant) uniform Material {
    layout(offset = 112) vec4 color;
} material;

void main()
{
    fragment_color = texture(surface_texture, texture_coordinate) * material.color;
}
