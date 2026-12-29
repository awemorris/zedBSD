/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Skins one model vertex with up to four bone matrices for per-pixel lighting
 * (--shading=pixel --animate).
 *
 * Bone matrices arrive in set 1 binding 0 as std140 mat3x4 (three four-float
 * rows of each 3x4 affine bind-to-posed transform).  The posed position and
 * unit normal are then transformed identically to pixel.vert.
 */
#version 450

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 texture_position;
layout(location = 3) in vec4 copy_offset;
layout(location = 4) in vec4 joints;
layout(location = 5) in vec4 weights;

layout(location = 0) out vec2 texture_coordinate;
layout(location = 1) out vec3 view_position;
layout(location = 2) out vec3 view_normal;

layout(set = 0, binding = 1) uniform Scene {
    mat4 model;
    mat4 view;
    mat4 projection;
    mat4 normal_matrix;
    vec4 ambient;
    vec4 light_position[3];
    vec4 light_color[3];
    vec4 light_factors[3];
} scene;

layout(std140, set = 1, binding = 0) uniform Bones {
    mat3x4 bone[256];
} rig;

void main()
{
    mat3x4 m = rig.bone[uint(joints.x)] * weights.x +
               rig.bone[uint(joints.y)] * weights.y +
               rig.bone[uint(joints.z)] * weights.z +
               rig.bone[uint(joints.w)] * weights.w;

    vec4 bind_pos = vec4(position, 1.0);
    vec3 posed = vec3(dot(m[0], bind_pos), dot(m[1], bind_pos), dot(m[2], bind_pos));
    vec3 posed_normal = normalize(vec3(dot(m[0].xyz, normal),
                                       dot(m[1].xyz, normal),
                                       dot(m[2].xyz, normal)));

    vec4 eye = scene.view * (scene.model * vec4(posed, 1.0)) + vec4(copy_offset.zw, 0.0, 0.0);

    view_position = eye.xyz;
    view_normal = (scene.normal_matrix * vec4(posed_normal, 0.0)).xyz;
    texture_coordinate = texture_position;
    gl_Position = scene.projection * eye;
}
