/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Colours a fragment without a texture: the material colour, which the
 * viewer has already multiplied by the mean colour of the material's
 * texture, lit by the per-vertex shade.  The texture coordinate is
 * declared to match the vertex stage's outputs and is not read.
 */
#version 450

layout(location = 0) in vec2 texture_coordinate;
layout(location = 1) in float shade;

layout(location = 0) out vec4 fragment_color;

layout(push_constant) uniform Material {
    layout(offset = 112) vec4 color;
} material;

void main()
{
    fragment_color = vec4(material.color.rgb * shade, material.color.a);
}
