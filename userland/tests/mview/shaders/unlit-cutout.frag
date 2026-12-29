/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Colours an unlit cut-out fragment: fragments whose alpha is below the
 * material's alpha cutoff are discarded, and the rest are written opaque
 * with the texture colour unchanged.
 */
#version 450

layout(set = 0, binding = 0) uniform sampler2D surface_texture;

layout(location = 0) in vec2 texture_coordinate;

layout(location = 0) out vec4 fragment_color;

layout(push_constant) uniform Material {
    layout(offset = 108) float alpha_cutoff;
    layout(offset = 112) vec4 color;
} material;

void main()
{
    vec4 base = texture(surface_texture, texture_coordinate) * material.color;

    if (base.a < material.alpha_cutoff) {
        discard;
    }

    fragment_color = vec4(base.rgb, 1.0);
}
