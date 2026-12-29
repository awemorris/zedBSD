/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the viewer's skeleton weights and keyframed animation clip owner.
 * Like model.h it needs neither Vulkan nor Wayland and builds on the host.
 */

#ifndef MVIEW_RIG_H
#define MVIEW_RIG_H

#include "model.h"

/* Bounds that keep a malformed or hostile rig file from exhausting memory. */
#define MVIEW_RIG_BONE_MAX		256U
#define MVIEW_RIG_CLIP_MAX		16U
#define MVIEW_RIG_KEY_MAX		1024U
#define MVIEW_RIG_INFLUENCE_MAX		4U
#define MVIEW_RIG_WEIGHT_TOLERANCE	1.0e-4f

/*
 * One bone's skinning matrix laid out as three four-float rows, matching the
 * std140 mat3x4 uniform block element read by the skinned vertex shaders.
 */
struct mview_bone_matrix {
	float row[3][4];
};

/*
 * One vertex's up to four bone indices and weights uploaded to the skinned
 * vertex buffer (binding 2, 32-byte stride).
 *
 * Indices are stored as exact IEEE 754 floats so every pipeline shares the
 * R32G32B32A32_SFLOAT vertex format already required by the viewer.
 */
struct mview_skin_vertex {
	float joints[MVIEW_RIG_INFLUENCE_MAX];
	float weights[MVIEW_RIG_INFLUENCE_MAX];
};

/*
 * One periodic keyframed animation clip.
 *
 * Matrices are stored in key-major order: matrices[key * bone_count + bone]
 * transforms a bind-pose vertex directly into the posed frame.
 */
struct mview_rig_clip {
	char name[MVIEW_NAME_MAX];
	float period;
	uint32_t key_count;
	struct mview_bone_matrix *matrices;
};

/*
 * A complete rig, as read from directory/rig.txt.
 *
 * Bone names, per-vertex skin weights and clip matrices are owned until
 * mview_rig_free releases them.
 */
struct mview_rig {
	char (*bone_names)[MVIEW_NAME_MAX];
	uint32_t bone_count;
	struct mview_skin_vertex *vertices;
	uint32_t vertex_count;
	struct mview_rig_clip *clips;
	uint32_t clip_count;
	char error[MVIEW_ERROR_MAX];
};

/* The rig owns every array it reads; free releases them after any failure. */
int mview_rig_load(struct mview_rig *rig, const char *directory, uint32_t expected_vertices);
void mview_rig_free(struct mview_rig *rig);
int mview_rig_find_clip(const struct mview_rig *rig, const char *name, uint32_t *clip_index);
void mview_rig_identity(struct mview_bone_matrix *matrices, uint32_t count);
void mview_rig_sample(const struct mview_rig *rig, uint32_t clip_index, double seconds, struct mview_bone_matrix *matrices);
void mview_rig_skin_vertex(const struct mview_vertex *vertex, const struct mview_skin_vertex *skin, const struct mview_bone_matrix *matrices, float out_position[3], float out_normal[3]);

#endif
