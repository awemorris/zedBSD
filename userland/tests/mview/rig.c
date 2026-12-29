/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the mview-rig 1 text rig, evaluates periodic keyframed bone poses and
 * provides the CPU reference skinning formula matching the vertex shaders.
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
	RIG_SECTION_WEIGHTS_DECL,
	RIG_SECTION_WEIGHTS,
	RIG_SECTION_CLIP_DECL,
	RIG_SECTION_KEY_DECL,
	RIG_SECTION_MATRICES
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
	uint32_t current_clip;
};

static int rig_read_text(struct mview_rig *rig, const char *path, uint32_t expected_vertices);
static int rig_line(struct rig_reader *reader, char *text);
static int rig_header(struct rig_reader *reader);
static int rig_bones_decl(struct rig_reader *reader);
static int rig_bone(struct rig_reader *reader);
static int rig_weights_decl(struct rig_reader *reader);
static int rig_weight(struct rig_reader *reader);
static int rig_clip_decl(struct rig_reader *reader);
static int rig_key_decl(struct rig_reader *reader);
static int rig_matrix(struct rig_reader *reader);
static int rig_finish(struct rig_reader *reader);
static int rig_token_split(struct rig_reader *reader, char *text);
static int rig_expect(struct rig_reader *reader, uint32_t index, const char *word);
static int rig_unsigned(struct rig_reader *reader, uint32_t index, uint32_t maximum, uint32_t *number);
static int rig_float(struct rig_reader *reader, uint32_t index, float *number);
static int rig_name_valid(const char *name);
static int rig_fail(struct rig_reader *reader, const char *format, ...);
static int rig_error(struct mview_rig *rig, const char *format, ...);

/*
 * Reads directory/rig.txt and checks every bone, vertex weight and clip key.
 *
 * When expected_vertices is nonzero, the rig's vertex count must equal it.
 * On failure rig->error names the refused line and reason; mview_rig_free
 * releases any partial allocations.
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

	/* Each clip owns its keyframe matrix array. */
	if (rig->clips != NULL) {
		for (index = 0U; index < rig->clip_count; index++)
			free(rig->clips[index].matrices);
	}

	/* The remaining tables are single allocations. */
	free(rig->clips);
	free(rig->vertices);
	free(rig->bone_names);

	/* Clears stale pointers so a second free is harmless. */
	memset(rig, 0, sizeof(*rig));

	/* Succeeded: the rig owns nothing. */
	return;
}

/*
 * Finds a clip by its exact name and stores its index in clip_index.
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
		match = strcmp(rig->clips[index].name, name);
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
 * Evaluates a clip at the given time in seconds by blending two adjacent keys.
 *
 * Time wraps smoothly modulo the clip's period so the last key blends back
 * into key 0.  Writes rig->bone_count matrices to matrices[].
 */
void
mview_rig_sample(
	const struct mview_rig *rig,
	uint32_t clip_index,
	double seconds,
	struct mview_bone_matrix *matrices)
{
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
	int finite;

	/* Guards against an out-of-range clip or empty skeleton. */
	if (clip_index >= rig->clip_count || rig->bone_count == 0U)
		return;

	/* Wraps arbitrary or negative times into one period [0, period). */
	clip = &rig->clips[clip_index];
	period = (double)clip->period;
	finite = isfinite(seconds);
	if (finite == 0 || !(period > 0.0)) {
		wrapped = 0.0;
	} else {
		wrapped = fmod(seconds, period);
		if (wrapped < 0.0)
			wrapped += period;
		if (wrapped >= period)
			wrapped = 0.0;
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

	/* Succeeded: matrices[] holds the blended pose for the requested time. */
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

/* Accepts the only rig format version this viewer understands. */
static int
rig_header(
	struct rig_reader *reader)
{
	int status;

	/* The first line is exactly "mview-rig 1". */
	if (reader->token_count != 2U) {
		status = rig_fail(reader, "expected 'mview-rig 1' as the first line");
		return status;
	}

	/* Checks the format name. */
	status = rig_expect(reader, 0U, "mview-rig");
	if (status != 0)
		return -1;

	/* Refuses unknown format versions. */
	status = rig_expect(reader, 1U, "1");
	if (status != 0)
		return -1;

	/* The bone count declaration must follow immediately. */
	reader->section = RIG_SECTION_BONES_DECL;

	/* Succeeded: the file declares format mview-rig 1. */
	return 0;
}

/* Reads "bones <B>" and allocates the bone name table. */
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

	/* Enters the bone definition list. */
	reader->rig->bone_count = count;
	reader->bones_seen = 0U;
	reader->section = RIG_SECTION_BONES;

	/* Succeeded: ready for the B bone lines. */
	return 0;
}

/* Reads "b <index> <name>" in strict ascending bone order. */
static int
rig_bone(
	struct rig_reader *reader)
{
	uint32_t index;
	uint32_t earlier;
	size_t length;
	int match;
	int status;

	/* Checks the record keyword. */
	status = rig_expect(reader, 0U, "b");
	if (status != 0)
		return -1;

	/* Expects exactly three words. */
	if (reader->token_count != 3U) {
		status = rig_fail(reader, "expected 'b <index> <name>'");
		return status;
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

	/* Stores the bone name and advances to weights once all bones arrive. */
	strcpy(reader->rig->bone_names[index], reader->tokens[2]);
	reader->bones_seen++;
	if (reader->bones_seen == reader->rig->bone_count)
		reader->section = RIG_SECTION_WEIGHTS_DECL;

	/* Succeeded: the bone is recorded. */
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

/* Reads "clip <name> period <seconds> keys <K>" and allocates its matrix table. */
static int
rig_clip_decl(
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

	/* Checks clip name length, character set and uniqueness. */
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
		match = strcmp(reader->rig->clips[earlier].name, reader->tokens[1]);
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

/* Reads "key <k>" in strict ascending order for the current clip. */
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

/* Reads "m <bone> <12 floats>" for the next bone in the current keyframe. */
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

/* Checks that the file reached EOF at a valid boundary with at least one clip. */
static int
rig_finish(
	struct rig_reader *reader)
{
	int status;

	/* Empty or truncated before header. */
	if (reader->section == RIG_SECTION_HEADER) {
		status = rig_fail(reader, "missing 'mview-rig 1' header");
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
