/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Skins one model vertex with up to four bone matrices, transforms it to clip
 * space and lights it per vertex.
 *
 * Each bone entry in set 1 binding 0 is a std140 mat3x4 whose three columns
 * hold the three rows of a row-major 3x4 affine bind-to-posed transform.
 * Vertex indices arrive as exact floats at location 4 with normalized weights
 * at location 5.  Lighting and push constants match mview.vert exactly.
 */
#version 450

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 texture_position;
layout(location = 3) in vec4 copy_offset;
layout(location = 4) in vec4 joints;
layout(location = 5) in vec4 weights;

layout(location = 0) out vec2 texture_coordinate;
layout(location = 1) out float shade;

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
    vec3 posed_normal = vec3(dot(m[0].xyz, normal),
                             dot(m[1].xyz, normal),
                             dot(m[2].xyz, normal));

    vec3 turned = normalize(posed_normal.x * view.normal_x.xyz +
                            posed_normal.y * view.normal_y.xyz +
                            posed_normal.z * view.normal_z.xyz);
    float lambert = max(dot(turned, vec3(0.267261, 0.534522, 0.801784)), 0.0);

    shade = 0.35 + 0.65 * lambert;
    texture_coordinate = texture_position;
    gl_Position = posed.x * view.clip_x +
                  posed.y * view.clip_y +
                  posed.z * view.clip_z +
                  view.clip_w +
                  vec4(copy_offset.xy, 0.0, 0.0);
}
