/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Skins one unlit model vertex with up to four bone matrices and transforms it
 * to clip space without lighting.
 *
 * Each bone entry in set 1 binding 0 is a std140 mat3x4 whose three columns
 * hold the three rows of a row-major 3x4 affine bind-to-posed transform.
 */
#version 450

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 texture_position;
layout(location = 3) in vec4 copy_offset;
layout(location = 4) in vec4 joints;
layout(location = 5) in vec4 weights;

layout(location = 0) out vec2 texture_coordinate;

layout(std140, set = 1, binding = 0) uniform Bones {
    mat3x4 bone[256];
} rig;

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
    mat3x4 m = rig.bone[uint(joints.x)] * weights.x +
               rig.bone[uint(joints.y)] * weights.y +
               rig.bone[uint(joints.z)] * weights.z +
               rig.bone[uint(joints.w)] * weights.w;

    vec4 bind_pos = vec4(position, 1.0);
    vec3 posed = vec3(dot(m[0], bind_pos), dot(m[1], bind_pos), dot(m[2], bind_pos));

    texture_coordinate = texture_position;
    gl_Position = posed.x * view.clip_x +
                  posed.y * view.clip_y +
                  posed.z * view.clip_z +
                  view.clip_w +
                  vec4(copy_offset.xy, 0.0, 0.0);
}
