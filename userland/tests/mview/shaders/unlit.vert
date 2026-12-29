/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Transforms one unlit model vertex to clip space without lighting.
 *
 * The clip transform arrives as four push-constant columns matching mview.vert,
 * and location 3 carries each copy's clip-space grid offset (--copies).
 */
#version 450

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 texture_position;
layout(location = 3) in vec4 copy_offset;

layout(location = 0) out vec2 texture_coordinate;

layout(push_constant) uniform View {
    vec4 clip_x;
    vec4 clip_y;
    vec4 clip_z;
    vec4 clip_w;
    vec4 normal_x;
    vec4 normal_y;
    vec4 normal_z;
    vec4 color;
} view;

void main()
{
    texture_coordinate = texture_position;
    gl_Position = position.x * view.clip_x +
                  position.y * view.clip_y +
                  position.z * view.clip_z +
                  view.clip_w +
                  vec4(copy_offset.xy, 0.0, 0.0);
}
