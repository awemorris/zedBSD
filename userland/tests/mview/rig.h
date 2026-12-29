/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the viewer's skeleton weights and keyframed animation clip owner.
 * Supports both mview-rig 1 (pre-baked 3x4 bone matrices) and mview-rig 2
 * (parent hierarchy, inverse bind matrices and per-bone TRS tracks for
 * crossfading).  Like model.h it needs neither Vulkan nor Wayland and builds
 * on the host.
 */

#ifndef MVIEW_RIG_H
#define MVIEW_RIG_H

#include "model.h"

/* Bounds that keep a malformed or hostile rig file from exhausting memory. */
#define MVIEW_RIG_BONE_MAX		256U
#define MVIEW_RIG_CLIP_MAX		16U
#define MVIEW_RIG_KEY_MAX		1024U
#define MVIEW_RIG_TRACK_MAX		(MVIEW_RIG_BONE_MAX * 3U)
#define MVIEW_RIG_INFLUENCE_MAX		4U
#define MVIEW_RIG_WEIGHT_TOLERANCE	1.0e-4f

/* Which component of a bone's local transform an mview-rig 2 track animates. */
enum mview_rig_path {
	MVIEW_RIG_PATH_TRANSLATION = 0,
	MVIEW_RIG_PATH_ROTATION = 1,
	MVIEW_RIG_PATH_SCALE = 2
};

/* How an mview-rig 2 track interpolates between adjacent keys. */
enum mview_rig_interp {
	MVIEW_RIG_INTERP_LINEAR = 0,
	MVIEW_RIG_INTERP_STEP = 1
};

/*
 * One bone's skinning matrix laid out as three four-float rows, matching the
 * std140 mat3x4 uniform block element read by the skinned vertex shaders.
 */
struct mview_bone_matrix {
	float row[3][4];
};

/*
 * One bone's local translation, unit quaternion rotation (x, y, z, w) and
 * scale used by mview-rig 2 sampling and crossfading before skin matrix build.
 */
struct mview_rig_transform {
	float translation[3];
	float rotation[4];
	float scale[3];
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
 * One animated channel of an mview-rig 2 clip.
 *
 * times holds key_count monotonically non-decreasing timestamps in seconds.
 * values holds key_count * components floats (3 for translation/scale, 4 for
 * rotation quaternion).
 */
struct mview_rig_track {
	uint32_t bone;
	enum mview_rig_path path;
	enum mview_rig_interp interp;
	uint32_t key_count;
	float *times;
	float *values;
};

/*
 * One animation clip, either mview-rig 1 pre-baked matrices or mview-rig 2
 * TRS tracks.
 *
 * In mview-rig 1, matrices[key * bone_count + bone] transforms a bind-pose
 * vertex directly into the posed frame.  In mview-rig 2, period holds the
 * clip duration in seconds and tracks holds the animated bone channels.
 */
struct mview_rig_clip {
	char name[MVIEW_NAME_MAX];
	float period;
	uint32_t key_count;
	struct mview_bone_matrix *matrices;
	struct mview_rig_track *tracks;
	uint32_t track_count;
};

struct mview_rig;

/*
 * Pose-level operations populated by mview_rig_load for mview-rig 2 playback.
 *
 * Reaching these operations through the loaded rig keeps the viewer's offscreen
 * host stub build linkable without linking rig.c.
 */
struct mview_rig_ops {
	void (*sample_pose)(const struct mview_rig *rig, uint32_t clip_index, double seconds, struct mview_rig_transform *pose);
	void (*blend_pose)(const struct mview_rig *rig, const struct mview_rig_transform *from, float amount, struct mview_rig_transform *pose);
	void (*skin_pose)(const struct mview_rig *rig, const struct mview_rig_transform *pose, struct mview_bone_matrix *matrices);
};

/*
 * A complete rig, as read from directory/rig.txt.
 *
 * Bone names, hierarchy, rest poses, inverse bind matrices, per-vertex skin
 * weights and clip tables are owned until mview_rig_free releases them.
 */
struct mview_rig {
	uint32_t version;
	char (*bone_names)[MVIEW_NAME_MAX];
	int32_t *parents;
	struct mview_rig_transform *rest;
	struct mview_bone_matrix *inverse_bind;
	uint32_t bone_count;
	struct mview_skin_vertex *vertices;
	uint32_t vertex_count;
	struct mview_rig_clip *clips;
	uint32_t clip_count;
	const struct mview_rig_ops *ops;
	char error[MVIEW_ERROR_MAX];
};

/* The rig owns every array it reads; free releases them after any failure. */
int mview_rig_load(struct mview_rig *rig, const char *directory, uint32_t expected_vertices);
void mview_rig_free(struct mview_rig *rig);
int mview_rig_find_clip(const struct mview_rig *rig, const char *name, uint32_t *clip_index);
void mview_rig_identity(struct mview_bone_matrix *matrices, uint32_t count);
void mview_rig_sample(const struct mview_rig *rig, uint32_t clip_index, double seconds, struct mview_bone_matrix *matrices);
void mview_rig_sample_pose(const struct mview_rig *rig, uint32_t clip_index, double seconds, struct mview_rig_transform *pose);
void mview_rig_blend_pose(const struct mview_rig *rig, const struct mview_rig_transform *from, float amount, struct mview_rig_transform *pose);
void mview_rig_skin_pose(const struct mview_rig *rig, const struct mview_rig_transform *pose, struct mview_bone_matrix *matrices);
void mview_rig_skin_vertex(const struct mview_vertex *vertex, const struct mview_skin_vertex *skin, const struct mview_bone_matrix *matrices, float out_position[3], float out_normal[3]);

#endif
