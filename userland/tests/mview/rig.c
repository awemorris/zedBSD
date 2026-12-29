/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads mview-rig 1 (pre-baked bone matrices) and mview-rig 2 (skeleton
 * hierarchy, inverse bind matrices and per-bone TRS keyframe tracks),
 * evaluates and crossfades poses, and provides the CPU reference skinning
 * formula matching the vertex shaders.
 */

#include "rig.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most whitespace-separated words any rig line may carry. */
#define RIG_TOKEN_MAX		16U

/* The parser section active while reading rig.txt from top to bottom. */
enum rig_section {
	RIG_SECTION_HEADER = 0,
	RIG_SECTION_BONES_DECL,
	RIG_SECTION_BONES,
	RIG_SECTION_BONE_REST,
	RIG_SECTION_BONE_INV,
	RIG_SECTION_WEIGHTS_DECL,
	RIG_SECTION_WEIGHTS,
	RIG_SECTION_CLIP_DECL,
	RIG_SECTION_KEY_DECL,
	RIG_SECTION_MATRICES,
	RIG_SECTION_TRACK_DECL,
	RIG_SECTION_TRACK_KEYS
};

/*
 * The state of one rig.txt reading pass.
 *
 * Each section enforces strict counts and ascending indices so missing,
 * duplicated or trailing lines are refused immediately.
 */
struct rig_reader {
	struct mview_rig *rig;
	FILE *file;
	unsigned long line;
	uint32_t expected_vertices;
	enum rig_section section;
	char *tokens[RIG_TOKEN_MAX];
	uint32_t token_count;
	uint32_t bones_seen;
	uint32_t weights_seen;
	uint32_t keys_seen;
	uint32_t matrices_seen;
	uint32_t tracks_seen;
	uint32_t current_clip;
};

/* Pose-level operation table attached to every successfully loaded rig. */
static const struct mview_rig_ops rig_ops_table = {
	mview_rig_sample_pose,
	mview_rig_blend_pose,
	mview_rig_skin_pose
};

static int rig_read_text(struct mview_rig *rig, const char *path, uint32_t expected_vertices);
static int rig_line(struct rig_reader *reader, char *text);
static int rig_header(struct rig_reader *reader);
static int rig_bones_decl(struct rig_reader *reader);
static int rig_bone(struct rig_reader *reader);
static int rig_bone_rest(struct rig_reader *reader);
static int rig_bone_inv(struct rig_reader *reader);
static int rig_weights_decl(struct rig_reader *reader);
static int rig_weight(struct rig_reader *reader);
static int rig_clip_decl(struct rig_reader *reader);
static int rig_clip_decl_v1(struct rig_reader *reader);
static int rig_clip_decl_v2(struct rig_reader *reader);
static int rig_key_decl(struct rig_reader *reader);
static int rig_matrix(struct rig_reader *reader);
static int rig_track_decl(struct rig_reader *reader);
static int rig_track_key(struct rig_reader *reader);
static int rig_finish(struct rig_reader *reader);
static int rig_token_split(struct rig_reader *reader, char *text);
static int rig_expect(struct rig_reader *reader, uint32_t index, const char *word);
static int rig_unsigned(struct rig_reader *reader, uint32_t index, uint32_t maximum, uint32_t *number);
static int rig_float(struct rig_reader *reader, uint32_t index, float *number);
static int rig_name_valid(const char *name);
static int rig_strcasecmp(const char *left, const char *right);
static int rig_normalize_quat(float quat[4]);
static float rig_dot4(const float left[4], const float right[4]);
static void rig_affine_from_trs(const struct mview_rig_transform *transform, struct mview_bone_matrix *matrix);
static void rig_affine_mul(const struct mview_bone_matrix *left, const struct mview_bone_matrix *right, struct mview_bone_matrix *out);
static double rig_wrap_time(double seconds, double period);
static int rig_fail(struct rig_reader *reader, const char *format, ...);
static int rig_error(struct mview_rig *rig, const char *format, ...);

/*
 * Reads directory/rig.txt and checks every bone, vertex weight and clip.
 *
 * Supports both mview-rig 1 and mview-rig 2.  When expected_vertices is
 * nonzero, the rig's vertex count must equal it.  On failure rig->error names
 * the refused line and reason; mview_rig_free releases any partial allocations.
 */
int
mview_rig_load(
	struct mview_rig *rig,
	const char *directory,
	uint32_t expected_vertices)
{
	char path[MVIEW_PATH_MAX];
	int length;
	int status;

	/* No array is owned before reading starts. */
	memset(rig, 0, sizeof(*rig));

	/* The rig file lives at a fixed name beside model.txt. */
	length = snprintf(path, sizeof(path), "%s/rig.txt", directory);
	if (length < 0 || (size_t)length >= sizeof(path)) {
		status = rig_error(rig, "%s: model directory name is too long", directory);
		return status;
	}

	/* Reads and validates the entire text rig. */
	status = rig_read_text(rig, path, expected_vertices);
	if (status != 0)
		return -1;

	/* Publishes the pose operations table for callers using v2 playback. */
	rig->ops = &rig_ops_table;

	/* Succeeded: the rig holds bones, vertex weights and animation clips. */
	return 0;
}

/*
 * Releases every allocation a rig load produced, even after a failed load.
 */
void
mview_rig_free(
	struct mview_rig *rig)
{
	uint32_t index;
	uint32_t track;

	/* Each clip owns its v1 keyframe matrix array or v2 track tables. */
	if (rig->clips != NULL) {
		for (index = 0U; index < rig->clip_count; index++) {
			free(rig->clips[index].matrices);
			if (rig->clips[index].tracks != NULL) {
				for (track = 0U; track < rig->clips[index].track_count; track++) {
					free(rig->clips[index].tracks[track].times);
					free(rig->clips[index].tracks[track].values);
				}
				free(rig->clips[index].tracks);
			}
		}
	}

	/* The remaining tables are single allocations. */
	free(rig->clips);
	free(rig->vertices);
	free(rig->parents);
	free(rig->rest);
	free(rig->inverse_bind);
	free(rig->bone_names);

	/* Clears stale pointers so a second free is harmless. */
	memset(rig, 0, sizeof(*rig));

	/* Succeeded: the rig owns nothing. */
	return;
}

/*
 * Finds a clip by name (ASCII case-insensitive) and stores its index.
 *
 * Returns 0 when found and -1 otherwise.
 */
int
mview_rig_find_clip(
	const struct mview_rig *rig,
	const char *name,
	uint32_t *clip_index)
{
	uint32_t index;
	int match;

	/* Searches every loaded clip in file order. */
	for (index = 0U; index < rig->clip_count; index++) {
		match = rig_strcasecmp(rig->clips[index].name, name);
		if (match == 0) {
			*clip_index = index;
			return 0;
		}
	}

	/* Refuses an unknown clip name. */
	return -1;
}

/*
 * Fills count bone matrices with the 3x4 identity transform.
 */
void
mview_rig_identity(
	struct mview_bone_matrix *matrices,
	uint32_t count)
{
	uint32_t index;

	/* Zeros every entry, then sets the three diagonal ones. */
	memset(matrices, 0, (size_t)count * sizeof(*matrices));
	for (index = 0U; index < count; index++) {
		matrices[index].row[0][0] = 1.0f;
		matrices[index].row[1][1] = 1.0f;
		matrices[index].row[2][2] = 1.0f;
	}

	/* Succeeded: every matrix is identity. */
	return;
}

/*
 * Evaluates a clip at the given time in seconds into skinning matrices.
 *
 * Time wraps smoothly modulo the clip's period.  For mview-rig 1, adjacent
 * keyframe matrices are linearly blended; for mview-rig 2, local TRS tracks
 * are sampled and converted to world * inverseBind matrices.
 */
void
mview_rig_sample(
	const struct mview_rig *rig,
	uint32_t clip_index,
	double seconds,
	struct mview_bone_matrix *matrices)
{
	struct mview_rig_transform pose[MVIEW_RIG_BONE_MAX];
	const struct mview_rig_clip *clip;
	const struct mview_bone_matrix *first;
	const struct mview_bone_matrix *second;
	double period;
	double wrapped;
	double position;
	double base;
	float weight1;
	float weight0;
	uint32_t key0;
	uint32_t key1;
	uint32_t bone;
	uint32_t row;
	uint32_t column;

	/* Guards against an out-of-range clip or empty skeleton. */
	if (clip_index >= rig->clip_count || rig->bone_count == 0U)
		return;

	/* Wraps arbitrary or negative times into one period [0, period). */
	clip = &rig->clips[clip_index];
	period = (double)clip->period;
	wrapped = rig_wrap_time(seconds, period);

	/* Evaluates mview-rig 2 via local TRS sampling and hierarchical skinning. */
	if (rig->version == 2U) {
		mview_rig_sample_pose(rig, clip_index, wrapped, pose);
		mview_rig_skin_pose(rig, pose, matrices);
		return;
	}

	/* Locates the two enclosing keys and the linear blend factor between them. */
	if (clip->key_count <= 1U) {
		key0 = 0U;
		key1 = 0U;
		weight1 = 0.0f;
	} else {
		position = (wrapped / period) * (double)clip->key_count;
		base = floor(position);
		key0 = (uint32_t)base % clip->key_count;
		key1 = (key0 + 1U) % clip->key_count;
		weight1 = (float)(position - base);
	}
	weight0 = 1.0f - weight1;

	/* Blends each bone's 3x4 affine matrix between key0 and key1. */
	first = &clip->matrices[(size_t)key0 * rig->bone_count];
	second = &clip->matrices[(size_t)key1 * rig->bone_count];
	for (bone = 0U; bone < rig->bone_count; bone++) {
		for (row = 0U; row < 3U; row++) {
			for (column = 0U; column < 4U; column++) {
				matrices[bone].row[row][column] =
					weight0 * first[bone].row[row][column] +
					weight1 * second[bone].row[row][column];
			}
		}
	}

	/* Succeeded: matrices[] holds the posed skinning transforms. */
	return;
}

/*
 * Samples an mview-rig 2 clip into per-bone local TRS transforms at seconds.
 *
 * Tracks respect LINEAR and STEP interpolation; timestamps outside the track's
 * range clamp to the first or last key.
 */
void
mview_rig_sample_pose(
	const struct mview_rig *rig,
	uint32_t clip_index,
	double seconds,
	struct mview_rig_transform *pose)
{
	const struct mview_rig_clip *clip;
	const struct mview_rig_track *track;
	const float *first;
	const float *second;
	float target[4];
	float *destination;
	float time;
	float span;
	float factor;
	float dot;
	uint32_t index;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t components;
	uint32_t component;
	int finite;

	/* Guards against non-v2 rigs, out-of-range clips or empty skeletons. */
	if (rig->version != 2U || clip_index >= rig->clip_count || rig->bone_count == 0U)
		return;

	/* Starts from the skeleton's rest pose for every unanimated bone channel. */
	memcpy(pose, rig->rest, (size_t)rig->bone_count * sizeof(*pose));

	/* Non-finite times fall back to the start of the clip. */
	finite = isfinite(seconds);
	if (finite == 0) {
		time = 0.0f;
	} else {
		time = (float)seconds;
	}

	/* Evaluates each animated track into its bone's local transform component. */
	clip = &rig->clips[clip_index];
	for (index = 0U; index < clip->track_count; index++) {
		track = &clip->tracks[index];
		if (track->path == MVIEW_RIG_PATH_ROTATION) {
			components = 4U;
			destination = pose[track->bone].rotation;
		} else if (track->path == MVIEW_RIG_PATH_TRANSLATION) {
			components = 3U;
			destination = pose[track->bone].translation;
		} else {
			components = 3U;
			destination = pose[track->bone].scale;
		}

		/* A single-key track holds a constant value for the entire clip. */
		if (track->key_count <= 1U) {
			memcpy(destination, track->values, (size_t)components * sizeof(float));
			continue;
		}

		/* Locates the enclosing key interval [low, high] via binary search. */
		low = 0U;
		high = track->key_count - 1U;
		while (high - low > 1U) {
			middle = low + (high - low) / 2U;
			if (track->times[middle] <= time) {
				low = middle;
			} else {
				high = middle;
			}
		}

		/* Computes the clamped interpolation factor, snapping STEP tracks. */
		span = track->times[high] - track->times[low];
		if (span > 0.0f) {
			factor = (time - track->times[low]) / span;
		} else {
			factor = 0.0f;
		}

		if (factor < 0.0f)
			factor = 0.0f;
		if (factor > 1.0f)
			factor = 1.0f;

		if (track->interp == MVIEW_RIG_INTERP_STEP) {
			if (factor >= 1.0f) {
				factor = 1.0f;
			} else {
				factor = 0.0f;
			}
		}

		/* Interpolates linearly, keeping quaternions on the shortest arc. */
		first = &track->values[(size_t)low * components];
		second = &track->values[(size_t)high * components];
		if (track->path == MVIEW_RIG_PATH_ROTATION) {
			dot = rig_dot4(first, second);
			for (component = 0U; component < 4U; component++) {
				if (dot < 0.0f) {
					target[component] = -second[component];
				} else {
					target[component] = second[component];
				}
				destination[component] = first[component] + (target[component] - first[component]) * factor;
			}
			rig_normalize_quat(destination);
		} else {
			for (component = 0U; component < 3U; component++)
				destination[component] = first[component] + (second[component] - first[component]) * factor;
		}
	}

	/* Succeeded: pose[] holds the local bone transforms at seconds. */
	return;
}

/*
 * Blends local TRS pose from[] toward pose[] by amount in [0, 1].
 *
 * Rotations use shortest-arc normalized linear interpolation so crossfading
 * between clips never shrinks bones or takes the long way around.
 */
void
mview_rig_blend_pose(
	const struct mview_rig *rig,
	const struct mview_rig_transform *from,
	float amount,
	struct mview_rig_transform *pose)
{
	float target[4];
	float dot;
	uint32_t bone;
	uint32_t component;

	/* Guards against an empty skeleton. */
	if (rig->bone_count == 0U)
		return;

	/* Clamps the blend weight into [0, 1]. */
	if (amount < 0.0f)
		amount = 0.0f;
	if (amount > 1.0f)
		amount = 1.0f;

	/* Blends translation, shortest-arc rotation and scale for every bone. */
	for (bone = 0U; bone < rig->bone_count; bone++) {
		for (component = 0U; component < 3U; component++) {
			pose[bone].translation[component] =
				from[bone].translation[component] +
				(pose[bone].translation[component] - from[bone].translation[component]) * amount;
			pose[bone].scale[component] =
				from[bone].scale[component] +
				(pose[bone].scale[component] - from[bone].scale[component]) * amount;
		}

		dot = rig_dot4(from[bone].rotation, pose[bone].rotation);
		for (component = 0U; component < 4U; component++) {
			if (dot < 0.0f) {
				target[component] = -pose[bone].rotation[component];
			} else {
				target[component] = pose[bone].rotation[component];
			}
			pose[bone].rotation[component] =
				from[bone].rotation[component] +
				(target[component] - from[bone].rotation[component]) * amount;
		}
		rig_normalize_quat(pose[bone].rotation);
	}

	/* Succeeded: pose[] holds the blended local bone transforms. */
	return;
}

/*
 * Builds world * inverseBind 3x4 skinning matrices from a local TRS pose.
 *
 * Relies on the validated parent-before-child ordering of mview-rig 2 bones.
 */
void
mview_rig_skin_pose(
	const struct mview_rig *rig,
	const struct mview_rig_transform *pose,
	struct mview_bone_matrix *matrices)
{
	struct mview_bone_matrix world[MVIEW_RIG_BONE_MAX];
	struct mview_bone_matrix local;
	uint32_t bone;
	int32_t parent;

	/* Guards against non-v2 rigs or out-of-range bone counts. */
	if (rig->version != 2U || rig->bone_count == 0U || rig->bone_count > MVIEW_RIG_BONE_MAX)
		return;

	/* Walks bones in parent-first order to build world transforms. */
	for (bone = 0U; bone < rig->bone_count; bone++) {
		parent = rig->parents[bone];
		if (parent < 0) {
			rig_affine_from_trs(&pose[bone], &world[bone]);
		} else {
			rig_affine_from_trs(&pose[bone], &local);
			rig_affine_mul(&world[parent], &local, &world[bone]);
		}
	}

	/* Post-multiplies each bone's world transform by its inverse bind matrix. */
	for (bone = 0U; bone < rig->bone_count; bone++)
		rig_affine_mul(&world[bone], &rig->inverse_bind[bone], &matrices[bone]);

	/* Succeeded: matrices[] holds the GPU-ready skinning transforms. */
	return;
}

/*
 * Skins one vertex position and unit normal using the vertex shader's formula.
 *
 * Blends up to four bone matrices by the vertex weights, multiplies the
 * bind-pose position and rotates and renormalizes the bind-pose normal.
 */
void
mview_rig_skin_vertex(
	const struct mview_vertex *vertex,
	const struct mview_skin_vertex *skin,
	const struct mview_bone_matrix *matrices,
	float out_position[3],
	float out_normal[3])
{
	float blended[3][4];
	float weight;
	float length;
	uint32_t influence;
	uint32_t bone;
	uint32_t row;
	uint32_t column;

	/* Accumulates the weighted sum of the four 3x4 bone matrices. */
	memset(blended, 0, sizeof(blended));
	for (influence = 0U; influence < MVIEW_RIG_INFLUENCE_MAX; influence++) {
		bone = (uint32_t)skin->joints[influence];
		weight = skin->weights[influence];
		for (row = 0U; row < 3U; row++) {
			for (column = 0U; column < 4U; column++)
				blended[row][column] += matrices[bone].row[row][column] * weight;
		}
	}

	/* Transforms the bind-pose position and rotates the bind-pose normal. */
	for (row = 0U; row < 3U; row++) {
		out_position[row] =
			blended[row][0] * vertex->position[0] +
			blended[row][1] * vertex->position[1] +
			blended[row][2] * vertex->position[2] +
			blended[row][3];
		out_normal[row] =
			blended[row][0] * vertex->normal[0] +
			blended[row][1] * vertex->normal[1] +
			blended[row][2] * vertex->normal[2];
	}

	/* Keeps the posed normal at unit length, falling back on a degenerate one. */
	length = sqrtf(out_normal[0] * out_normal[0] +
		       out_normal[1] * out_normal[1] +
		       out_normal[2] * out_normal[2]);
	if (length < 1.0e-6f) {
		out_normal[0] = 0.0f;
		out_normal[1] = 0.0f;
		out_normal[2] = 1.0f;
	} else {
		out_normal[0] /= length;
		out_normal[1] /= length;
		out_normal[2] /= length;
	}

	/* Succeeded: out_position and out_normal hold the skinned vertex. */
	return;
}

/* Reads and checks every line of rig.txt, then checks whole-file completeness. */
static int
rig_read_text(
	struct mview_rig *rig,
	const char *path,
	uint32_t expected_vertices)
{
	struct rig_reader reader;
	char text[MVIEW_LINE_MAX + 2U];
	char *read;
	int status;

	/* Starts before the format header with no section open. */
	memset(&reader, 0, sizeof(reader));
	reader.rig = rig;
	reader.expected_vertices = expected_vertices;
	reader.section = RIG_SECTION_HEADER;

	/* Opens the text rig for reading. */
	reader.file = fopen(path, "r");
	if (reader.file == NULL) {
		status = rig_error(rig, "%s: %s", path, strerror(errno));
		return status;
	}

	/* Applies each line in order; the first refused line stops the read. */
	status = 0;
	for (;;) {
		read = fgets(text, sizeof(text), reader.file);
		if (read == NULL)
			break;

		/* One line is consumed per read. */
		reader.line++;
		status = rig_line(&reader, text);
		if (status != 0)
			break;
	}

	/* A stream error is distinct from reaching the end of the file. */
	if (status == 0) {
		status = ferror(reader.file);
		if (status != 0)
			status = rig_fail(&reader, "read error");
	}

	/* Releases the stream regardless of the parse outcome. */
	fclose(reader.file);
	reader.file = NULL;
	if (status != 0)
		return -1;

	/* Checks that every declared section finished cleanly. */
	status = rig_finish(&reader);
	if (status != 0)
		return -1;

	/* Succeeded: the rig file is complete and valid. */
	return 0;
}

/* Dispatches one line according to the active section of the grammar. */
static int
rig_line(
	struct rig_reader *reader,
	char *text)
{
	size_t length;
	int status;

	/* A line without a newline inside the buffer exceeds the line limit. */
	length = strlen(text);
	if (length > MVIEW_LINE_MAX) {
		status = rig_fail(reader, "line longer than %u bytes", MVIEW_LINE_MAX);
		return status;
	}

	/* Splits the line into whitespace-separated tokens. */
	status = rig_token_split(reader, text);
	if (status != 0)
		return -1;

	/* Empty lines are refused so trailing garbage cannot hide in the file. */
	if (reader->token_count == 0U) {
		status = rig_fail(reader, "unexpected empty line");
		return status;
	}

	/* Applies the line to whichever record the grammar expects next. */
	switch (reader->section) {
	case RIG_SECTION_HEADER:
		status = rig_header(reader);
		break;
	case RIG_SECTION_BONES_DECL:
		status = rig_bones_decl(reader);
		break;
	case RIG_SECTION_BONES:
		status = rig_bone(reader);
		break;
	case RIG_SECTION_BONE_REST:
		status = rig_bone_rest(reader);
		break;
	case RIG_SECTION_BONE_INV:
		status = rig_bone_inv(reader);
		break;
	case RIG_SECTION_WEIGHTS_DECL:
		status = rig_weights_decl(reader);
		break;
	case RIG_SECTION_WEIGHTS:
		status = rig_weight(reader);
		break;
	case RIG_SECTION_CLIP_DECL:
		status = rig_clip_decl(reader);
		break;
	case RIG_SECTION_KEY_DECL:
		status = rig_key_decl(reader);
		break;
	case RIG_SECTION_MATRICES:
		status = rig_matrix(reader);
		break;
	case RIG_SECTION_TRACK_DECL:
		status = rig_track_decl(reader);
		break;
	case RIG_SECTION_TRACK_KEYS:
		status = rig_track_key(reader);
		break;
	default:
		status = rig_fail(reader, "internal parser state error");
		break;
	}

	/* Propagates any parse refusal. */
	if (status != 0)
		return -1;

	/* Succeeded: the line was accepted. */
	return 0;
}

/* Accepts format version 1 or 2 on the first line. */
static int
rig_header(
	struct rig_reader *reader)
{
	int match;
	int status;

	/* The first line is exactly "mview-rig 1" or "mview-rig 2". */
	if (reader->token_count != 2U) {
		status = rig_fail(reader, "expected 'mview-rig 1' or 'mview-rig 2' as the first line");
		return status;
	}

	/* Checks the format name. */
	status = rig_expect(reader, 0U, "mview-rig");
	if (status != 0)
		return -1;

	/* Selects version 1 or version 2 and refuses any other version. */
	match = strcmp(reader->tokens[1], "1");
	if (match == 0) {
		reader->rig->version = 1U;
	} else {
		match = strcmp(reader->tokens[1], "2");
		if (match != 0) {
			status = rig_fail(reader, "unsupported rig version '%s', expected '1' or '2'", reader->tokens[1]);
			return status;
		}
		reader->rig->version = 2U;
	}

	/* The bone count declaration must follow immediately. */
	reader->section = RIG_SECTION_BONES_DECL;

	/* Succeeded: the file declares a supported rig format version. */
	return 0;
}

/* Reads "bones <B>" and allocates the bone tables for the active version. */
static int
rig_bones_decl(
	struct rig_reader *reader)
{
	uint32_t count;
	int status;

	/* Checks the section keyword. */
	status = rig_expect(reader, 0U, "bones");
	if (status != 0)
		return -1;

	/* Expects exactly two words: keyword and bone count. */
	if (reader->token_count != 2U) {
		status = rig_fail(reader, "expected 'bones <count>'");
		return status;
	}

	/* Bounds the bone count to the uniform buffer's capacity. */
	status = rig_unsigned(reader, 1U, MVIEW_RIG_BONE_MAX, &count);
	if (status != 0)
		return -1;

	/* A rig must declare at least one bone. */
	if (count == 0U) {
		status = rig_fail(reader, "rig must have at least one bone");
		return status;
	}

	/* Allocates storage for the bone names. */
	reader->rig->bone_names = calloc(count, sizeof(*reader->rig->bone_names));
	if (reader->rig->bone_names == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}

	/* Version 2 also stores parent indices, rest TRS poses and inverse bind matrices. */
	if (reader->rig->version == 2U) {
		reader->rig->parents = calloc(count, sizeof(*reader->rig->parents));
		if (reader->rig->parents == NULL) {
			status = rig_fail(reader, "out of memory");
			return status;
		}

		reader->rig->rest = calloc(count, sizeof(*reader->rig->rest));
		if (reader->rig->rest == NULL) {
			status = rig_fail(reader, "out of memory");
			return status;
		}

		reader->rig->inverse_bind = calloc(count, sizeof(*reader->rig->inverse_bind));
		if (reader->rig->inverse_bind == NULL) {
			status = rig_fail(reader, "out of memory");
			return status;
		}
	}

	/* Enters the bone definition list. */
	reader->rig->bone_count = count;
	reader->bones_seen = 0U;
	reader->section = RIG_SECTION_BONES;

	/* Succeeded: ready for the B bone records. */
	return 0;
}

/* Reads "b <index> <name>" (v1) or "b <index> <name> parent <p>" (v2). */
static int
rig_bone(
	struct rig_reader *reader)
{
	uint32_t index;
	uint32_t earlier;
	uint32_t parent_index;
	size_t length;
	int match;
	int status;

	/* Checks the record keyword. */
	status = rig_expect(reader, 0U, "b");
	if (status != 0)
		return -1;

	/* Enforces the exact token count for the active format version. */
	if (reader->rig->version == 1U) {
		if (reader->token_count != 3U) {
			status = rig_fail(reader, "expected 'b <index> <name>'");
			return status;
		}
	} else {
		if (reader->token_count != 5U) {
			status = rig_fail(reader, "expected 'b <index> <name> parent <parent>'");
			return status;
		}
	}

	/* Bones are numbered densely starting at zero. */
	status = rig_unsigned(reader, 1U, reader->rig->bone_count - 1U, &index);
	if (status != 0)
		return -1;

	/* Refuses gaps or out-of-order bone indices. */
	if (index != reader->bones_seen) {
		status = rig_fail(reader, "bone %u out of order, expected %u", index, reader->bones_seen);
		return status;
	}

	/* Checks bone name length and character set. */
	length = strlen(reader->tokens[2]);
	if (length == 0U || length >= MVIEW_NAME_MAX) {
		status = rig_fail(reader, "bone name length is out of range");
		return status;
	}

	status = rig_name_valid(reader->tokens[2]);
	if (status != 0) {
		status = rig_fail(reader, "bone name '%s' contains an invalid character", reader->tokens[2]);
		return status;
	}

	/* Refuses duplicate bone names. */
	for (earlier = 0U; earlier < reader->bones_seen; earlier++) {
		match = strcmp(reader->rig->bone_names[earlier], reader->tokens[2]);
		if (match == 0) {
			status = rig_fail(reader, "duplicate bone name '%s'", reader->tokens[2]);
			return status;
		}
	}

	/* Stores the bone name. */
	strcpy(reader->rig->bone_names[index], reader->tokens[2]);

	/* Version 1 advances straight to the next bone or weights section. */
	if (reader->rig->version == 1U) {
		reader->bones_seen++;
		if (reader->bones_seen == reader->rig->bone_count)
			reader->section = RIG_SECTION_WEIGHTS_DECL;
		return 0;
	}

	/* Version 2 reads the parent index, which must be -1 or strictly precede this bone. */
	status = rig_expect(reader, 3U, "parent");
	if (status != 0)
		return -1;

	match = strcmp(reader->tokens[4], "-1");
	if (match == 0) {
		reader->rig->parents[index] = -1;
	} else {
		status = rig_unsigned(reader, 4U, reader->rig->bone_count - 1U, &parent_index);
		if (status != 0)
			return -1;

		if (parent_index >= index) {
			status = rig_fail(reader, "bone %u parent %u must precede bone", index, parent_index);
			return status;
		}
		reader->rig->parents[index] = (int32_t)parent_index;
	}

	/* Expects the rest pose line for this bone next. */
	reader->section = RIG_SECTION_BONE_REST;

	/* Succeeded: the bone header and parent are recorded. */
	return 0;
}

/* Reads "rest <index> <tx> <ty> <tz> <rx> <ry> <rz> <rw> <sx> <sy> <sz>" (v2). */
static int
rig_bone_rest(
	struct rig_reader *reader)
{
	struct mview_rig_transform *rest;
	uint32_t index;
	uint32_t component;
	int status;

	/* Checks the record keyword and exact token count. */
	status = rig_expect(reader, 0U, "rest");
	if (status != 0)
		return -1;

	if (reader->token_count != 12U) {
		status = rig_fail(reader, "expected 'rest <bone> <tx> <ty> <tz> <rx> <ry> <rz> <rw> <sx> <sy> <sz>'");
		return status;
	}

	/* The rest line must belong to the current bone. */
	status = rig_unsigned(reader, 1U, reader->rig->bone_count - 1U, &index);
	if (status != 0)
		return -1;

	if (index != reader->bones_seen) {
		status = rig_fail(reader, "rest for bone %u out of order, expected %u", index, reader->bones_seen);
		return status;
	}

	/* Reads finite translation, rotation quaternion and scale. */
	rest = &reader->rig->rest[index];
	for (component = 0U; component < 3U; component++) {
		status = rig_float(reader, 2U + component, &rest->translation[component]);
		if (status != 0)
			return -1;
	}

	for (component = 0U; component < 4U; component++) {
		status = rig_float(reader, 5U + component, &rest->rotation[component]);
		if (status != 0)
			return -1;
	}

	status = rig_normalize_quat(rest->rotation);
	if (status != 0) {
		status = rig_fail(reader, "rest rotation for bone %u has zero length", index);
		return status;
	}

	for (component = 0U; component < 3U; component++) {
		status = rig_float(reader, 9U + component, &rest->scale[component]);
		if (status != 0)
			return -1;
	}

	/* Expects the inverse bind matrix for this bone next. */
	reader->section = RIG_SECTION_BONE_INV;

	/* Succeeded: the bone rest transform is stored. */
	return 0;
}

/* Reads "inv <index> <12 floats>" for the current bone (v2). */
static int
rig_bone_inv(
	struct rig_reader *reader)
{
	struct mview_bone_matrix *matrix;
	uint32_t index;
	uint32_t row;
	uint32_t column;
	int status;

	/* Checks the record keyword and exact token count. */
	status = rig_expect(reader, 0U, "inv");
	if (status != 0)
		return -1;

	if (reader->token_count != 14U) {
		status = rig_fail(reader, "expected 'inv <bone> <12 matrix entries>'");
		return status;
	}

	/* The inverse bind line must belong to the current bone. */
	status = rig_unsigned(reader, 1U, reader->rig->bone_count - 1U, &index);
	if (status != 0)
		return -1;

	if (index != reader->bones_seen) {
		status = rig_fail(reader, "inv for bone %u out of order, expected %u", index, reader->bones_seen);
		return status;
	}

	/* Reads all twelve finite floats into row-major 3x4 storage. */
	matrix = &reader->rig->inverse_bind[index];
	for (row = 0U; row < 3U; row++) {
		for (column = 0U; column < 4U; column++) {
			status = rig_float(reader, 2U + row * 4U + column, &matrix->row[row][column]);
			if (status != 0)
				return -1;
		}
	}

	/* Advances to the next bone or to the vertex weights section. */
	reader->bones_seen++;
	if (reader->bones_seen == reader->rig->bone_count) {
		reader->section = RIG_SECTION_WEIGHTS_DECL;
	} else {
		reader->section = RIG_SECTION_BONES;
	}

	/* Succeeded: the inverse bind matrix is stored. */
	return 0;
}

/* Reads "weights <V>" and allocates the per-vertex skinning buffer. */
static int
rig_weights_decl(
	struct rig_reader *reader)
{
	uint32_t count;
	int status;

	/* Checks the section keyword. */
	status = rig_expect(reader, 0U, "weights");
	if (status != 0)
		return -1;

	/* Expects exactly two words. */
	if (reader->token_count != 2U) {
		status = rig_fail(reader, "expected 'weights <count>'");
		return status;
	}

	/* Bounds the vertex count like model.txt. */
	status = rig_unsigned(reader, 1U, MVIEW_VERTEX_MAX, &count);
	if (status != 0)
		return -1;

	/* A rig must carry at least one vertex weight line. */
	if (count == 0U) {
		status = rig_fail(reader, "rig must have at least one vertex weight");
		return status;
	}

	/* When paired with a model, the vertex count must match model.txt exactly. */
	if (reader->expected_vertices != 0U && count != reader->expected_vertices) {
		status = rig_fail(reader, "rig has %u vertices, model has %u", count, reader->expected_vertices);
		return status;
	}

	/* Allocates zeroed vertex records so unused influence slots stay (0, 0.0). */
	reader->rig->vertices = calloc(count, sizeof(*reader->rig->vertices));
	if (reader->rig->vertices == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}

	/* Enters the per-vertex weight list. */
	reader->rig->vertex_count = count;
	reader->weights_seen = 0U;
	reader->section = RIG_SECTION_WEIGHTS;

	/* Succeeded: ready for the V weight lines. */
	return 0;
}

/* Reads "w <n> <j0> <w0> ..." for the next vertex in model order. */
static int
rig_weight(
	struct rig_reader *reader)
{
	struct mview_skin_vertex *vertex;
	uint32_t seen_bones[MVIEW_RIG_INFLUENCE_MAX];
	uint32_t count;
	uint32_t index;
	uint32_t earlier;
	uint32_t bone;
	float weight;
	float sum;
	int status;

	/* Checks the record keyword. */
	status = rig_expect(reader, 0U, "w");
	if (status != 0)
		return -1;

	/* Needs at least "w <n> <j0> <w0>". */
	if (reader->token_count < 4U) {
		status = rig_fail(reader, "weight line is too short");
		return status;
	}

	/* Each vertex carries between one and four bone influences. */
	status = rig_unsigned(reader, 1U, MVIEW_RIG_INFLUENCE_MAX, &count);
	if (status != 0)
		return -1;

	if (count == 0U) {
		status = rig_fail(reader, "vertex must reference at least one bone");
		return status;
	}

	/* Refuses missing or trailing tokens on the weight line. */
	if (reader->token_count != 2U + 2U * count) {
		status = rig_fail(reader, "expected %u tokens for %u bone weights", 2U + 2U * count, count);
		return status;
	}

	/* Reads each (bone, weight) pair and checks range, uniqueness and sum. */
	vertex = &reader->rig->vertices[reader->weights_seen];
	sum = 0.0f;
	for (index = 0U; index < count; index++) {
		status = rig_unsigned(reader, 2U + 2U * index, reader->rig->bone_count - 1U, &bone);
		if (status != 0)
			return -1;

		/* Refuses listing the same bone twice on one vertex. */
		for (earlier = 0U; earlier < index; earlier++) {
			if (seen_bones[earlier] == bone) {
				status = rig_fail(reader, "duplicate bone %u on vertex %u", bone, reader->weights_seen);
				return status;
			}
		}
		seen_bones[index] = bone;

		/* Reads one finite weight in [0, 1]. */
		status = rig_float(reader, 3U + 2U * index, &weight);
		if (status != 0)
			return -1;

		if (weight < 0.0f || weight > 1.0f) {
			status = rig_fail(reader, "vertex weight outside 0..1");
			return status;
		}

		vertex->joints[index] = (float)bone;
		vertex->weights[index] = weight;
		sum += weight;
	}

	/* Refuses weights that are not normalized to one. */
	if (fabsf(sum - 1.0f) > MVIEW_RIG_WEIGHT_TOLERANCE) {
		status = rig_fail(reader, "vertex weights sum to %.6f, expected 1.0", (double)sum);
		return status;
	}

	/* Advances to the first clip once all vertices have weights. */
	reader->weights_seen++;
	if (reader->weights_seen == reader->rig->vertex_count)
		reader->section = RIG_SECTION_CLIP_DECL;

	/* Succeeded: the vertex weights are stored. */
	return 0;
}

/* Dispatches clip header parsing for format version 1 or version 2. */
static int
rig_clip_decl(
	struct rig_reader *reader)
{
	int status;

	/* Selects the version-specific clip header grammar. */
	if (reader->rig->version == 2U) {
		status = rig_clip_decl_v2(reader);
	} else {
		status = rig_clip_decl_v1(reader);
	}

	if (status != 0)
		return -1;

	/* Succeeded: the clip header was accepted. */
	return 0;
}

/* Reads "clip <name> period <seconds> keys <K>" (v1) and allocates matrices. */
static int
rig_clip_decl_v1(
	struct rig_reader *reader)
{
	struct mview_rig_clip *clips;
	struct mview_rig_clip *clip;
	float period;
	uint32_t keys;
	uint32_t earlier;
	size_t length;
	size_t matrix_count;
	int match;
	int status;

	/* Checks the section keyword first so extra trailing lines report clearly. */
	status = rig_expect(reader, 0U, "clip");
	if (status != 0)
		return -1;

	/* Expects six tokens in fixed order. */
	if (reader->token_count != 6U) {
		status = rig_fail(reader, "expected 'clip <name> period <seconds> keys <count>'");
		return status;
	}

	/* Checks the remaining keywords. */
	status = rig_expect(reader, 2U, "period");
	if (status != 0)
		return -1;

	status = rig_expect(reader, 4U, "keys");
	if (status != 0)
		return -1;

	/* Enforces the upper bound on clip count. */
	if (reader->rig->clip_count >= MVIEW_RIG_CLIP_MAX) {
		status = rig_fail(reader, "more than %u clips", MVIEW_RIG_CLIP_MAX);
		return status;
	}

	/* Checks clip name length, character set and case-insensitive uniqueness. */
	length = strlen(reader->tokens[1]);
	if (length == 0U || length >= MVIEW_NAME_MAX) {
		status = rig_fail(reader, "clip name length is out of range");
		return status;
	}

	status = rig_name_valid(reader->tokens[1]);
	if (status != 0) {
		status = rig_fail(reader, "clip name '%s' contains an invalid character", reader->tokens[1]);
		return status;
	}

	for (earlier = 0U; earlier < reader->rig->clip_count; earlier++) {
		match = rig_strcasecmp(reader->rig->clips[earlier].name, reader->tokens[1]);
		if (match == 0) {
			status = rig_fail(reader, "duplicate clip name '%s'", reader->tokens[1]);
			return status;
		}
	}

	/* Reads the positive finite cycle duration. */
	status = rig_float(reader, 3U, &period);
	if (status != 0)
		return -1;

	if (!(period > 0.0f)) {
		status = rig_fail(reader, "clip period must be positive");
		return status;
	}

	/* Reads the bounded keyframe count. */
	status = rig_unsigned(reader, 5U, MVIEW_RIG_KEY_MAX, &keys);
	if (status != 0)
		return -1;

	if (keys == 0U) {
		status = rig_fail(reader, "clip must have at least one key");
		return status;
	}

	/* Grows the clip table by one entry. */
	clips = realloc(reader->rig->clips, (size_t)(reader->rig->clip_count + 1U) * sizeof(*clips));
	if (clips == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}
	reader->rig->clips = clips;

	/* Allocates the clip's key * bone matrix table. */
	clip = &clips[reader->rig->clip_count];
	memset(clip, 0, sizeof(*clip));
	strcpy(clip->name, reader->tokens[1]);
	clip->period = period;
	clip->key_count = keys;
	reader->current_clip = reader->rig->clip_count;
	reader->rig->clip_count++;

	matrix_count = (size_t)keys * (size_t)reader->rig->bone_count;
	clip->matrices = calloc(matrix_count, sizeof(*clip->matrices));
	if (clip->matrices == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}

	/* Enters keyframe parsing for this clip. */
	reader->keys_seen = 0U;
	reader->matrices_seen = 0U;
	reader->section = RIG_SECTION_KEY_DECL;

	/* Succeeded: ready for key 0. */
	return 0;
}

/* Reads "clip <name> duration <seconds> tracks <T>" (v2) and allocates tracks. */
static int
rig_clip_decl_v2(
	struct rig_reader *reader)
{
	struct mview_rig_clip *clips;
	struct mview_rig_clip *clip;
	float duration;
	uint32_t tracks;
	uint32_t earlier;
	uint32_t max_tracks;
	size_t length;
	int match;
	int status;

	/* Checks the section keyword first so extra trailing lines report clearly. */
	status = rig_expect(reader, 0U, "clip");
	if (status != 0)
		return -1;

	/* Expects six tokens in fixed order. */
	if (reader->token_count != 6U) {
		status = rig_fail(reader, "expected 'clip <name> duration <seconds> tracks <count>'");
		return status;
	}

	/* Checks the remaining keywords. */
	status = rig_expect(reader, 2U, "duration");
	if (status != 0)
		return -1;

	status = rig_expect(reader, 4U, "tracks");
	if (status != 0)
		return -1;

	/* Enforces the upper bound on clip count. */
	if (reader->rig->clip_count >= MVIEW_RIG_CLIP_MAX) {
		status = rig_fail(reader, "more than %u clips", MVIEW_RIG_CLIP_MAX);
		return status;
	}

	/* Checks clip name length, character set and case-insensitive uniqueness. */
	length = strlen(reader->tokens[1]);
	if (length == 0U || length >= MVIEW_NAME_MAX) {
		status = rig_fail(reader, "clip name length is out of range");
		return status;
	}

	status = rig_name_valid(reader->tokens[1]);
	if (status != 0) {
		status = rig_fail(reader, "clip name '%s' contains an invalid character", reader->tokens[1]);
		return status;
	}

	for (earlier = 0U; earlier < reader->rig->clip_count; earlier++) {
		match = rig_strcasecmp(reader->rig->clips[earlier].name, reader->tokens[1]);
		if (match == 0) {
			status = rig_fail(reader, "duplicate clip name '%s'", reader->tokens[1]);
			return status;
		}
	}

	/* Reads the positive finite clip duration. */
	status = rig_float(reader, 3U, &duration);
	if (status != 0)
		return -1;

	if (!(duration > 0.0f)) {
		status = rig_fail(reader, "clip duration must be positive");
		return status;
	}

	/* Reads the bounded track count (at most three paths per bone). */
	max_tracks = reader->rig->bone_count * 3U;
	if (max_tracks > MVIEW_RIG_TRACK_MAX)
		max_tracks = MVIEW_RIG_TRACK_MAX;

	status = rig_unsigned(reader, 5U, max_tracks, &tracks);
	if (status != 0)
		return -1;

	/* Grows the clip table by one entry. */
	clips = realloc(reader->rig->clips, (size_t)(reader->rig->clip_count + 1U) * sizeof(*clips));
	if (clips == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}
	reader->rig->clips = clips;

	/* Initializes the new clip record. */
	clip = &clips[reader->rig->clip_count];
	memset(clip, 0, sizeof(*clip));
	strcpy(clip->name, reader->tokens[1]);
	clip->period = duration;
	clip->track_count = tracks;
	reader->current_clip = reader->rig->clip_count;
	reader->rig->clip_count++;

	/* A zero-track clip stays at rest pose and expects the next clip or EOF. */
	if (tracks == 0U) {
		reader->section = RIG_SECTION_CLIP_DECL;
		return 0;
	}

	/* Allocates the track table and enters track parsing. */
	clip->tracks = calloc(tracks, sizeof(*clip->tracks));
	if (clip->tracks == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}

	reader->tracks_seen = 0U;
	reader->keys_seen = 0U;
	reader->section = RIG_SECTION_TRACK_DECL;

	/* Succeeded: ready for track 0. */
	return 0;
}

/* Reads "key <k>" in strict ascending order for the current v1 clip. */
static int
rig_key_decl(
	struct rig_reader *reader)
{
	const struct mview_rig_clip *clip;
	uint32_t key;
	int status;

	/* Checks the record keyword. */
	status = rig_expect(reader, 0U, "key");
	if (status != 0)
		return -1;

	/* Expects exactly two words. */
	if (reader->token_count != 2U) {
		status = rig_fail(reader, "expected 'key <index>'");
		return status;
	}

	/* Keys are numbered densely starting at zero. */
	clip = &reader->rig->clips[reader->current_clip];
	status = rig_unsigned(reader, 1U, clip->key_count - 1U, &key);
	if (status != 0)
		return -1;

	if (key != reader->keys_seen) {
		status = rig_fail(reader, "key %u out of order, expected %u", key, reader->keys_seen);
		return status;
	}

	/* Expects B bone matrix lines immediately after the key header. */
	reader->matrices_seen = 0U;
	reader->section = RIG_SECTION_MATRICES;

	/* Succeeded: ready for bone matrix 0. */
	return 0;
}

/* Reads "m <bone> <12 floats>" for the next bone in the current v1 keyframe. */
static int
rig_matrix(
	struct rig_reader *reader)
{
	struct mview_rig_clip *clip;
	struct mview_bone_matrix *matrix;
	uint32_t bone;
	uint32_t row;
	uint32_t column;
	uint32_t slot;
	int status;

	/* Checks the record keyword. */
	status = rig_expect(reader, 0U, "m");
	if (status != 0)
		return -1;

	/* Expects the keyword, bone index and twelve affine entries. */
	if (reader->token_count != 14U) {
		status = rig_fail(reader, "expected 'm <bone> <12 matrix entries>'");
		return status;
	}

	/* Matrices are numbered densely in bone order. */
	status = rig_unsigned(reader, 1U, reader->rig->bone_count - 1U, &bone);
	if (status != 0)
		return -1;

	if (bone != reader->matrices_seen) {
		status = rig_fail(reader, "matrix for bone %u out of order, expected %u", bone, reader->matrices_seen);
		return status;
	}

	/* Reads all twelve finite floats into row-major 3x4 storage. */
	clip = &reader->rig->clips[reader->current_clip];
	slot = reader->keys_seen * reader->rig->bone_count + bone;
	matrix = &clip->matrices[slot];
	for (row = 0U; row < 3U; row++) {
		for (column = 0U; column < 4U; column++) {
			status = rig_float(reader, 2U + row * 4U + column, &matrix->row[row][column]);
			if (status != 0)
				return -1;
		}
	}

	/* Advances to the next bone, the next key or the next clip declaration. */
	reader->matrices_seen++;
	if (reader->matrices_seen == reader->rig->bone_count) {
		reader->keys_seen++;
		if (reader->keys_seen == clip->key_count) {
			reader->section = RIG_SECTION_CLIP_DECL;
		} else {
			reader->section = RIG_SECTION_KEY_DECL;
		}
	}

	/* Succeeded: the bone matrix is stored. */
	return 0;
}

/* Reads "track <bone> <t|r|s> <linear|step> keys <K>" for the current v2 clip. */
static int
rig_track_decl(
	struct rig_reader *reader)
{
	struct mview_rig_clip *clip;
	struct mview_rig_track *track;
	enum mview_rig_path path;
	enum mview_rig_interp interp;
	uint32_t bone;
	uint32_t keys;
	uint32_t earlier;
	uint32_t components;
	int match;
	int status;

	/* Checks the record keyword and exact token count. */
	status = rig_expect(reader, 0U, "track");
	if (status != 0)
		return -1;

	if (reader->token_count != 6U) {
		status = rig_fail(reader, "expected 'track <bone> <t|r|s> <linear|step> keys <count>'");
		return status;
	}

	/* Reads the target bone index within the declared skeleton. */
	status = rig_unsigned(reader, 1U, reader->rig->bone_count - 1U, &bone);
	if (status != 0)
		return -1;

	/* Selects the animated transform component. */
	match = strcmp(reader->tokens[2], "t");
	if (match == 0) {
		path = MVIEW_RIG_PATH_TRANSLATION;
		components = 3U;
	} else {
		match = strcmp(reader->tokens[2], "r");
		if (match == 0) {
			path = MVIEW_RIG_PATH_ROTATION;
			components = 4U;
		} else {
			match = strcmp(reader->tokens[2], "s");
			if (match != 0) {
				status = rig_fail(reader, "unknown track path '%s'", reader->tokens[2]);
				return status;
			}
			path = MVIEW_RIG_PATH_SCALE;
			components = 3U;
		}
	}

	/* Selects linear or step interpolation. */
	match = strcmp(reader->tokens[3], "linear");
	if (match == 0) {
		interp = MVIEW_RIG_INTERP_LINEAR;
	} else {
		match = strcmp(reader->tokens[3], "step");
		if (match != 0) {
			status = rig_fail(reader, "unknown track interpolation '%s'", reader->tokens[3]);
			return status;
		}
		interp = MVIEW_RIG_INTERP_STEP;
	}

	/* Checks the keys keyword and bounded key count. */
	status = rig_expect(reader, 4U, "keys");
	if (status != 0)
		return -1;

	status = rig_unsigned(reader, 5U, MVIEW_RIG_KEY_MAX, &keys);
	if (status != 0)
		return -1;

	if (keys == 0U) {
		status = rig_fail(reader, "track must have at least one key");
		return status;
	}

	/* Refuses duplicate (bone, path) tracks within the same clip. */
	clip = &reader->rig->clips[reader->current_clip];
	for (earlier = 0U; earlier < reader->tracks_seen; earlier++) {
		if (clip->tracks[earlier].bone == bone && clip->tracks[earlier].path == path) {
			status = rig_fail(reader, "duplicate track for bone %u", bone);
			return status;
		}
	}

	/* Allocates timestamp and value tables separately with individual checks. */
	track = &clip->tracks[reader->tracks_seen];
	track->bone = bone;
	track->path = path;
	track->interp = interp;
	track->key_count = keys;

	track->times = calloc(keys, sizeof(*track->times));
	if (track->times == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}

	track->values = calloc((size_t)keys * (size_t)components, sizeof(*track->values));
	if (track->values == NULL) {
		status = rig_fail(reader, "out of memory");
		return status;
	}

	/* Enters key reading for this track. */
	reader->keys_seen = 0U;
	reader->section = RIG_SECTION_TRACK_KEYS;

	/* Succeeded: ready for key 0 of the track. */
	return 0;
}

/* Reads "k <time> <values...>" for the next key of the active v2 track. */
static int
rig_track_key(
	struct rig_reader *reader)
{
	struct mview_rig_clip *clip;
	struct mview_rig_track *track;
	float *destination;
	float timestamp;
	uint32_t components;
	uint32_t component;
	int status;

	/* Checks the record keyword. */
	status = rig_expect(reader, 0U, "k");
	if (status != 0)
		return -1;

	/* Expects 5 tokens for translation/scale and 6 for rotation. */
	clip = &reader->rig->clips[reader->current_clip];
	track = &clip->tracks[reader->tracks_seen];
	if (track->path == MVIEW_RIG_PATH_ROTATION) {
		components = 4U;
	} else {
		components = 3U;
	}

	if (reader->token_count != 2U + components) {
		status = rig_fail(reader, "expected %u tokens on track key line", 2U + components);
		return status;
	}

	/* Reads a non-negative, non-decreasing finite timestamp. */
	status = rig_float(reader, 1U, &timestamp);
	if (status != 0)
		return -1;

	if (timestamp < 0.0f) {
		status = rig_fail(reader, "key timestamp must be non-negative");
		return status;
	}

	if (reader->keys_seen > 0U && timestamp < track->times[reader->keys_seen - 1U]) {
		status = rig_fail(reader, "key timestamps must be non-decreasing");
		return status;
	}

	track->times[reader->keys_seen] = timestamp;

	/* Reads the finite components and normalizes rotation quaternions. */
	destination = &track->values[(size_t)reader->keys_seen * components];
	for (component = 0U; component < components; component++) {
		status = rig_float(reader, 2U + component, &destination[component]);
		if (status != 0)
			return -1;
	}

	if (track->path == MVIEW_RIG_PATH_ROTATION) {
		status = rig_normalize_quat(destination);
		if (status != 0) {
			status = rig_fail(reader, "track rotation key has zero length");
			return status;
		}
	}

	/* Advances to the next key, the next track or the next clip declaration. */
	reader->keys_seen++;
	if (reader->keys_seen == track->key_count) {
		reader->tracks_seen++;
		if (reader->tracks_seen == clip->track_count) {
			reader->section = RIG_SECTION_CLIP_DECL;
		} else {
			reader->section = RIG_SECTION_TRACK_DECL;
		}
	}

	/* Succeeded: the track key is stored. */
	return 0;
}

/* Checks that the file reached EOF at a valid boundary with at least one clip. */
static int
rig_finish(
	struct rig_reader *reader)
{
	int status;

	/* Empty or truncated before header. */
	if (reader->section == RIG_SECTION_HEADER) {
		status = rig_fail(reader, "missing 'mview-rig 1' or 'mview-rig 2' header");
		return status;
	}

	/* Any incomplete section at EOF is a truncated file. */
	if (reader->section != RIG_SECTION_CLIP_DECL) {
		status = rig_fail(reader, "unexpected end of file in incomplete section");
		return status;
	}

	/* A rig must define at least one animation clip. */
	if (reader->rig->clip_count == 0U) {
		status = rig_fail(reader, "rig has no clips");
		return status;
	}

	/* Succeeded: every declared section completed cleanly. */
	return 0;
}

/* Splits one line into whitespace-separated words without comments. */
static int
rig_token_split(
	struct rig_reader *reader,
	char *text)
{
	char *position;
	int status;

	/* Walks the line, terminating each token in place. */
	reader->token_count = 0U;
	position = text;
	for (;;) {
		/* Skips spaces, tabs and line endings between tokens. */
		while (*position == ' ' || *position == '\t' || *position == '\r' || *position == '\n')
			position++;

		/* Stops at the end of the line. */
		if (*position == '\0')
			break;

		/* Refuses a line carrying more words than any record permits. */
		if (reader->token_count == RIG_TOKEN_MAX) {
			status = rig_fail(reader, "too many words");
			return status;
		}

		/* Records the start of the token and scans to its end. */
		reader->tokens[reader->token_count] = position;
		reader->token_count++;
		while (*position != '\0' &&
		       *position != ' ' &&
		       *position != '\t' &&
		       *position != '\r' &&
		       *position != '\n')
			position++;

		/* Stops if the token reached the end of the line. */
		if (*position == '\0')
			break;

		/* Terminates the token and continues past it. */
		*position = '\0';
		position++;
	}

	/* Succeeded: reader->tokens holds the line's words. */
	return 0;
}

/* Refuses a line whose word at index differs from the expected keyword. */
static int
rig_expect(
	struct rig_reader *reader,
	uint32_t index,
	const char *word)
{
	int match;
	int status;

	/* Compares the word with the required keyword. */
	match = strcmp(reader->tokens[index], word);
	if (match != 0) {
		status = rig_fail(reader, "expected '%s', found '%s'", word, reader->tokens[index]);
		return status;
	}

	/* Succeeded: the keyword matches. */
	return 0;
}

/* Reads a plain decimal unsigned integer no larger than maximum. */
static int
rig_unsigned(
	struct rig_reader *reader,
	uint32_t index,
	uint32_t maximum,
	uint32_t *number)
{
	const char *text;
	uint32_t parsed;
	uint32_t digit;
	int status;

	/* Accepts only plain decimal digits: no sign and no base prefix. */
	text = reader->tokens[index];
	parsed = 0U;
	if (*text == '\0') {
		status = rig_fail(reader, "empty number");
		return status;
	}

	/* Extends the integer one digit at a time, refusing overflow first. */
	while (*text != '\0') {
		if (*text < '0' || *text > '9') {
			status = rig_fail(reader, "'%s' is not a decimal number", reader->tokens[index]);
			return status;
		}

		digit = (uint32_t)(*text - '0');
		if (parsed > maximum / 10U ||
		    (parsed == maximum / 10U && digit > maximum % 10U)) {
			status = rig_fail(reader, "'%s' exceeds %u", reader->tokens[index], maximum);
			return status;
		}

		parsed = parsed * 10U + digit;
		text++;
	}

	/* Publishes the checked value. */
	*number = parsed;

	/* Succeeded: the number is within its bound. */
	return 0;
}

/* Reads one finite floating-point number. */
static int
rig_float(
	struct rig_reader *reader,
	uint32_t index,
	float *number)
{
	char *end;
	float parsed;
	int finite;
	int status;

	/* The entire token must parse as one floating-point number. */
	parsed = strtof(reader->tokens[index], &end);
	if (end == reader->tokens[index] || *end != '\0') {
		status = rig_fail(reader, "'%s' is not a number", reader->tokens[index]);
		return status;
	}

	/* Rejects NaN and infinities. */
	finite = isfinite(parsed);
	if (finite == 0) {
		status = rig_fail(reader, "'%s' is not a finite number", reader->tokens[index]);
		return status;
	}

	/* Publishes the accepted value. */
	*number = parsed;

	/* Succeeded: the number is finite. */
	return 0;
}

/* Accepts a bone or clip name composed of ASCII letters, digits, '.', '-' or '_'. */
static int
rig_name_valid(
	const char *name)
{
	const char *position;

	/* Walks every character of the name. */
	for (position = name; *position != '\0'; position++) {
		if ((*position >= 'a' && *position <= 'z') ||
		    (*position >= 'A' && *position <= 'Z') ||
		    (*position >= '0' && *position <= '9') ||
		    *position == '.' ||
		    *position == '-' ||
		    *position == '_')
			continue;

		/* Refuses any character outside the sanitized identifier set. */
		return -1;
	}

	/* Succeeded: the name uses only permitted ASCII characters. */
	return 0;
}

/* Compares two ASCII strings ignoring case without relying on non-standard extensions. */
static int
rig_strcasecmp(
	const char *left,
	const char *right)
{
	unsigned char a;
	unsigned char b;

	/* Folds ASCII uppercase letters to lowercase while walking both strings. */
	while (*left != '\0' && *right != '\0') {
		a = (unsigned char)*left;
		b = (unsigned char)*right;
		if (a >= 'A' && a <= 'Z')
			a = (unsigned char)(a + ('a' - 'A'));
		if (b >= 'A' && b <= 'Z')
			b = (unsigned char)(b + ('a' - 'A'));
		if (a != b)
			return (int)a - (int)b;
		left++;
		right++;
	}

	/* Distinguishes prefixes from exact matches. */
	return (int)(unsigned char)*left - (int)(unsigned char)*right;
}

/* Normalizes a quaternion to unit length; returns -1 on a degenerate input. */
static int
rig_normalize_quat(
	float quat[4])
{
	float length;
	float scale;

	/* Computes the Euclidean norm. */
	length = sqrtf(quat[0] * quat[0] +
		       quat[1] * quat[1] +
		       quat[2] * quat[2] +
		       quat[3] * quat[3]);
	if (length < 1.0e-6f)
		return -1;

	/* Scales all four components to unit length. */
	scale = 1.0f / length;
	quat[0] *= scale;
	quat[1] *= scale;
	quat[2] *= scale;
	quat[3] *= scale;

	/* Succeeded: quat is unit length. */
	return 0;
}

/* Computes the four-component dot product of two quaternions. */
static float
rig_dot4(
	const float left[4],
	const float right[4])
{
	float sum;

	/* Multiplies matching components and sums them. */
	sum = left[0] * right[0] +
	      left[1] * right[1] +
	      left[2] * right[2] +
	      left[3] * right[3];

	/* Reports the dot product. */
	return sum;
}

/* Builds a row-major 3x4 affine matrix from translation, unit rotation and scale. */
static void
rig_affine_from_trs(
	const struct mview_rig_transform *transform,
	struct mview_bone_matrix *matrix)
{
	float x;
	float y;
	float z;
	float w;
	float sx;
	float sy;
	float sz;

	/* Reads the quaternion and scale factors once. */
	x = transform->rotation[0];
	y = transform->rotation[1];
	z = transform->rotation[2];
	w = transform->rotation[3];
	sx = transform->scale[0];
	sy = transform->scale[1];
	sz = transform->scale[2];

	/* Fills row 0 of R * diag(s) + T. */
	matrix->row[0][0] = (1.0f - 2.0f * (y * y + z * z)) * sx;
	matrix->row[0][1] = 2.0f * (x * y - z * w) * sy;
	matrix->row[0][2] = 2.0f * (x * z + y * w) * sz;
	matrix->row[0][3] = transform->translation[0];

	/* Fills row 1 of R * diag(s) + T. */
	matrix->row[1][0] = 2.0f * (x * y + z * w) * sx;
	matrix->row[1][1] = (1.0f - 2.0f * (x * x + z * z)) * sy;
	matrix->row[1][2] = 2.0f * (y * z - x * w) * sz;
	matrix->row[1][3] = transform->translation[1];

	/* Fills row 2 of R * diag(s) + T. */
	matrix->row[2][0] = 2.0f * (x * z - y * w) * sx;
	matrix->row[2][1] = 2.0f * (y * z + x * w) * sy;
	matrix->row[2][2] = (1.0f - 2.0f * (x * x + y * y)) * sz;
	matrix->row[2][3] = transform->translation[2];

	/* Succeeded: matrix holds the local affine transform. */
	return;
}

/* Multiplies two row-major 3x4 affine matrices into a distinct output matrix. */
static void
rig_affine_mul(
	const struct mview_bone_matrix *left,
	const struct mview_bone_matrix *right,
	struct mview_bone_matrix *out)
{
	uint32_t row;
	uint32_t column;

	/* Computes each row of left * right assuming implicit bottom row (0, 0, 0, 1). */
	for (row = 0U; row < 3U; row++) {
		for (column = 0U; column < 4U; column++) {
			out->row[row][column] =
				left->row[row][0] * right->row[0][column] +
				left->row[row][1] * right->row[1][column] +
				left->row[row][2] * right->row[2][column];
		}
		out->row[row][3] += left->row[row][3];
	}

	/* Succeeded: out holds the composed affine transform. */
	return;
}

/* Wraps an arbitrary time in seconds into [0, period), falling back to 0. */
static double
rig_wrap_time(
	double seconds,
	double period)
{
	double wrapped;
	int finite;

	/* Non-finite times or non-positive periods clamp to zero. */
	finite = isfinite(seconds);
	if (finite == 0 || !(period > 0.0))
		return 0.0;

	/* Reduces modulo period and shifts negative remainders into [0, period). */
	wrapped = fmod(seconds, period);
	if (wrapped < 0.0)
		wrapped += period;
	if (wrapped >= period)
		wrapped = 0.0;

	/* Succeeded: reports the wrapped time in [0, period). */
	return wrapped;
}

/* Records a line-numbered rig.txt error and reports failure. */
static int
rig_fail(
	struct rig_reader *reader,
	const char *format,
	...)
{
	char message[MVIEW_ERROR_MAX - 48U];
	va_list arguments;

	/* Formats the detail string. */
	va_start(arguments, format);
	vsnprintf(message, sizeof(message), format, arguments);
	va_end(arguments);

	/* Prefixes the file name and line number. */
	snprintf(reader->rig->error, sizeof(reader->rig->error), "rig.txt:%lu: %s", reader->line, message);

	/* Reports the refusal to the caller. */
	return -1;
}

/* Records an error not tied to a line of rig.txt and reports failure. */
static int
rig_error(
	struct mview_rig *rig,
	const char *format,
	...)
{
	va_list arguments;

	/* Formats the error message into the rig structure. */
	va_start(arguments, format);
	vsnprintf(rig->error, sizeof(rig->error), format, arguments);
	va_end(arguments);

	/* Reports the refusal to the caller. */
	return -1;
}
