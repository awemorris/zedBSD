/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the mview rig reader, keyframe blending and CPU reference
 * skinning.
 *
 * Exercises valid and malformed rig.txt inputs under AddressSanitizer and
 * UBSan, checks qs40/rig.txt walk foot contact, foot slide and periodic wrap,
 * and optionally compares all CPU-skinned vertices across every key against
 * a tool-generated reference binary dump within 0.1 mm.
 */

#include "rig.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* One malformed rig.txt input and a substring expected in rig.error. */
struct bad_rig_case {
	const char *name;
	const char *body;
	uint32_t expected_vertices;
	const char *reason;
};

/* Valid minimal two-bone, two-vertex, two-key rig used as a positive check. */
static const char valid_rig_body[] =
	"mview-rig 1\n"
	"bones 2\n"
	"b 0 root\n"
	"b 1 child\n"
	"weights 2\n"
	"w 1 0 1.000000\n"
	"w 2 0 0.250000 1 0.750000\n"
	"clip walk period 1.000000 keys 2\n"
	"key 0\n"
	"m 0 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 0.000000\n"
	"m 1 1.000000 0.000000 0.000000 1.000000 0.000000 1.000000 0.000000 2.000000 0.000000 0.000000 1.000000 3.000000\n"
	"key 1\n"
	"m 0 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 0.000000\n"
	"m 1 0.000000 -1.000000 0.000000 3.000000 1.000000 0.000000 0.000000 4.000000 0.000000 0.000000 1.000000 5.000000\n";

/* Malformed rig files covering truncation, range errors, NaN, bad sums and extra lines. */
static const struct bad_rig_case bad_rig_cases[] = {
	{
		"empty",
		"",
		0U,
		"missing 'mview-rig 1'"
	},
	{
		"bad-version",
		"mview-rig 3\n",
		0U,
		"expected '1' or '2'"
	},
	{
		"zero-bones",
		"mview-rig 1\nbones 0\n",
		0U,
		"at least one bone"
	},
	{
		"too-many-bones",
		"mview-rig 1\nbones 257\n",
		0U,
		"exceeds"
	},
	{
		"bone-out-of-order",
		"mview-rig 1\nbones 2\nb 1 root\n",
		0U,
		"out of order"
	},
	{
		"bone-duplicate-name",
		"mview-rig 1\nbones 2\nb 0 root\nb 1 root\n",
		0U,
		"duplicate bone"
	},
	{
		"truncated-in-bones",
		"mview-rig 1\nbones 2\nb 0 root\n",
		0U,
		"incomplete section"
	},
	{
		"extra-bone-line",
		"mview-rig 1\nbones 1\nb 0 root\nb 1 extra\n",
		0U,
		"expected 'weights'"
	},
	{
		"weights-count-mismatch",
		"mview-rig 1\nbones 1\nb 0 root\nweights 2\n",
		3U,
		"model has 3"
	},
	{
		"truncated-in-weights",
		"mview-rig 1\nbones 1\nb 0 root\nweights 2\nw 1 0 1.0\n",
		2U,
		"incomplete section"
	},
	{
		"bone-index-out-of-range",
		"mview-rig 1\nbones 1\nb 0 root\nweights 1\nw 1 1 1.0\n",
		1U,
		"exceeds"
	},
	{
		"bone-index-negative",
		"mview-rig 1\nbones 1\nb 0 root\nweights 1\nw 1 -1 1.0\n",
		1U,
		"not a decimal"
	},
	{
		"weight-count-five",
		"mview-rig 1\nbones 5\nb 0 a\nb 1 b\nb 2 c\nb 3 d\nb 4 e\nweights 1\nw 5 0 0.2 1 0.2 2 0.2 3 0.2 4 0.2\n",
		1U,
		"exceeds"
	},
	{
		"weight-duplicate-bone",
		"mview-rig 1\nbones 2\nb 0 a\nb 1 b\nweights 1\nw 2 0 0.5 0 0.5\n",
		1U,
		"duplicate bone"
	},
	{
		"weight-nan",
		"mview-rig 1\nbones 1\nb 0 root\nweights 1\nw 1 0 nan\n",
		1U,
		"finite"
	},
	{
		"weight-inf",
		"mview-rig 1\nbones 1\nb 0 root\nweights 1\nw 1 0 inf\n",
		1U,
		"finite"
	},
	{
		"weight-negative",
		"mview-rig 1\nbones 2\nb 0 a\nb 1 b\nweights 1\nw 2 0 -0.2 1 1.2\n",
		1U,
		"outside 0..1"
	},
	{
		"weight-sum-low",
		"mview-rig 1\nbones 2\nb 0 a\nb 1 b\nweights 1\nw 2 0 0.4 1 0.4\n",
		1U,
		"expected 1.0"
	},
	{
		"weight-sum-high",
		"mview-rig 1\nbones 2\nb 0 a\nb 1 b\nweights 1\nw 2 0 0.6 1 0.6\n",
		1U,
		"expected 1.0"
	},
	{
		"weight-sum-near-miss",
		"mview-rig 1\nbones 2\nb 0 a\nb 1 b\nweights 1\nw 2 0 0.5 1 0.495\n",
		1U,
		"expected 1.0"
	},
	{
		"weight-extra-token",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0 99\n",
		1U,
		"expected 4 tokens"
	},
	{
		"no-clips",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\n",
		1U,
		"no clips"
	},
	{
		"clip-period-zero",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period 0.0 keys 1\n",
		1U,
		"positive"
	},
	{
		"clip-period-nan",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period nan keys 1\n",
		1U,
		"finite"
	},
	{
		"truncated-in-keys",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period 1.0 keys 2\nkey 0\nm 0 1 0 0 0 0 1 0 0 0 0 1 0\n",
		1U,
		"incomplete section"
	},
	{
		"truncated-in-matrices",
		"mview-rig 1\nbones 2\nb 0 a\nb 1 b\nweights 1\nw 1 0 1.0\nclip walk period 1.0 keys 1\nkey 0\nm 0 1 0 0 0 0 1 0 0 0 0 1 0\n",
		1U,
		"incomplete section"
	},
	{
		"matrix-bone-out-of-range",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period 1.0 keys 1\nkey 0\nm 1 1 0 0 0 0 1 0 0 0 0 1 0\n",
		1U,
		"exceeds"
	},
	{
		"matrix-nan",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period 1.0 keys 1\nkey 0\nm 0 nan 0 0 0 0 1 0 0 0 0 1 0\n",
		1U,
		"finite"
	},
	{
		"extra-trailing-line",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period 1.0 keys 1\nkey 0\nm 0 1 0 0 0 0 1 0 0 0 0 1 0\njunk 1 2 3\n",
		1U,
		"expected 'clip'"
	},
	{
		"extra-matrix-line",
		"mview-rig 1\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period 1.0 keys 1\nkey 0\nm 0 1 0 0 0 0 1 0 0 0 0 1 0\nm 0 1 0 0 0 0 1 0 0 0 0 1 0\n",
		1U,
		"expected 'clip'"
	},
	{
		"empty-line",
		"mview-rig 1\n\nbones 1\nb 0 a\nweights 1\nw 1 0 1.0\nclip walk period 1.0 keys 1\nkey 0\nm 0 1 0 0 0 0 1 0 0 0 0 1 0\n",
		1U,
		"empty line"
	}
};

/* Running counts of assertions executed and failed. */
static int failures;
static int checks;

static void check(int condition, const char *what);
static int write_text(const char *path, const char *body, size_t bytes);
static void test_valid_rig(const char *scratch);
static void test_bad_rigs(const char *scratch);
static void test_model_rig(const char *label, const char *model_dir, const char *ref_dump_path, uint32_t max_triangles, uint32_t max_influences, uint32_t expected_bones);

/*
 * Runs all rig reader, sampling, walk metric and CPU-vs-tool checks.
 */
int
main(
	int argc,
	char **argv)
{
	const char *ref_dump;
	const char *lite_dir;
	const char *lite_ref;

	/* Requires a scratch directory and qs40 directory; reference dump and qs40-lite are optional. */
	if (argc < 3 || argc > 6) {
		fprintf(stderr, "usage: rig-host-test SCRATCH_DIR QS40_DIR [REF_KEYS.bin [QS40_LITE_DIR [LITE_REF_KEYS.bin]]]\n");
		return 2;
	}

	/* Keeps output line-buffered. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	ref_dump = NULL;
	lite_dir = NULL;
	lite_ref = NULL;
	if (argc >= 4 && argv[3][0] != '\0')
		ref_dump = argv[3];
	if (argc >= 5 && argv[4][0] != '\0')
		lite_dir = argv[4];
	if (argc >= 6 && argv[5][0] != '\0')
		lite_ref = argv[5];

	/* Runs each independent test suite. */
	mkdir(argv[1], 0755);
	test_valid_rig(argv[1]);
	test_bad_rigs(argv[1]);
	test_model_rig("qs40", argv[2], ref_dump, 0U, MVIEW_RIG_INFLUENCE_MAX, 87U);
	if (lite_dir != NULL)
		test_model_rig("qs40-lite", lite_dir, lite_ref, 9000U, 2U, 0U);

	/* Reports a single machine-readable verdict line. */
	if (failures != 0) {
		printf("MVIEW RIG HOST FAIL checks=%d failures=%d\n", checks, failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("MVIEW RIG HOST PASS checks=%d\n", checks);
	return 0;
}

/* Counts one assertion and prints a diagnostic on failure. */
static void
check(
	int condition,
	const char *what)
{
	/* Tracks total and failing checks. */
	checks++;
	if (condition == 0) {
		failures++;
		printf("FAIL: %s\n", what);
	}

	/* Succeeded: check recorded. */
	return;
}

/* Writes an exact byte buffer to path. */
static int
write_text(
	const char *path,
	const char *body,
	size_t bytes)
{
	FILE *file;
	size_t written;

	/* Opens the scratch file for overwriting. */
	file = fopen(path, "wb");
	if (file == NULL)
		return -1;

	/* Writes the complete payload. */
	written = fwrite(body, 1U, bytes, file);
	fclose(file);
	if (written != bytes)
		return -1;

	/* Succeeded: file written. */
	return 0;
}

/* Exercises a valid synthetic rig, keyframe blending and CPU skinning. */
static void
test_valid_rig(
	const char *scratch)
{
	struct mview_rig rig;
	struct mview_bone_matrix pose[2];
	struct mview_bone_matrix wrap_pose[2];
	struct mview_vertex vertex;
	float out_pos[3];
	float out_nrm[3];
	char path[1024];
	uint32_t clip_index;
	int status;

	/* Writes the minimal valid rig into scratch/rig.txt. */
	snprintf(path, sizeof(path), "%s/rig.txt", scratch);
	status = write_text(path, valid_rig_body, sizeof(valid_rig_body) - 1U);
	check(status == 0, "valid rig file written");

	/* Loads and verifies counts and bone names. */
	status = mview_rig_load(&rig, scratch, 2U);
	if (status != 0)
		printf("valid rig error: %s\n", rig.error);
	check(status == 0, "valid rig loads");
	if (status != 0) {
		mview_rig_free(&rig);
		return;
	}

	check(rig.bone_count == 2U, "valid rig has 2 bones");
	check(rig.vertex_count == 2U, "valid rig has 2 vertices");
	check(rig.clip_count == 1U, "valid rig has 1 clip");
	check(strcmp(rig.bone_names[0], "root") == 0, "bone 0 is root");
	check(strcmp(rig.bone_names[1], "child") == 0, "bone 1 is child");
	check(rig.vertices[0].joints[0] == 0.0f && rig.vertices[0].weights[0] == 1.0f, "vertex 0 weight matches");
	check(rig.vertices[0].weights[1] == 0.0f && rig.vertices[0].weights[3] == 0.0f, "unused slots are zero");
	check(rig.vertices[1].joints[1] == 1.0f && fabsf(rig.vertices[1].weights[1] - 0.75f) < 1.0e-6f, "vertex 1 weight matches");

	/* Looks up the clip and rejects an unknown name. */
	status = mview_rig_find_clip(&rig, "walk", &clip_index);
	check(status == 0 && clip_index == 0U, "walk clip found");
	status = mview_rig_find_clip(&rig, "run", &clip_index);
	check(status != 0, "unknown clip refused");

	/* Checks midpoint blending between key 0 (t=0) and key 1 (t=0.5) at t=0.25. */
	mview_rig_sample(&rig, 0U, 0.25, pose);
	check(fabsf(pose[1].row[0][3] - 2.0f) < 1.0e-6f &&
	      fabsf(pose[1].row[1][3] - 3.0f) < 1.0e-6f &&
	      fabsf(pose[1].row[2][3] - 4.0f) < 1.0e-6f,
	      "t=0.25 blends halfway between key 0 and key 1");

	/* Checks periodic wrap: t=1.0 equals t=0.0 and t=0.75 blends key 1 back to key 0. */
	mview_rig_sample(&rig, 0U, 0.0, pose);
	mview_rig_sample(&rig, 0U, 1.0, wrap_pose);
	check(memcmp(pose, wrap_pose, sizeof(pose)) == 0, "t=period wraps bit-for-bit to t=0");

	mview_rig_sample(&rig, 0U, 0.75, pose);
	check(fabsf(pose[1].row[0][3] - 2.0f) < 1.0e-6f, "t=0.75 blends key 1 back toward key 0");

	/* Checks negative time wraps smoothly too. */
	mview_rig_sample(&rig, 0U, -0.25, wrap_pose);
	check(memcmp(pose, wrap_pose, sizeof(pose)) == 0, "negative time wraps to t=0.75");

	/* Checks CPU reference skinning on vertex 1 at key 0 (0.25*I + 0.75*T(1,2,3)). */
	mview_rig_sample(&rig, 0U, 0.0, pose);
	memset(&vertex, 0, sizeof(vertex));
	vertex.position[0] = 1.0f;
	vertex.position[1] = 2.0f;
	vertex.position[2] = 3.0f;
	vertex.normal[2] = 1.0f;
	mview_rig_skin_vertex(&vertex, &rig.vertices[1], pose, out_pos, out_nrm);
	check(fabsf(out_pos[0] - 1.75f) < 1.0e-6f &&
	      fabsf(out_pos[1] - 3.50f) < 1.0e-6f &&
	      fabsf(out_pos[2] - 5.25f) < 1.0e-6f,
	      "CPU skinning blends position linearly");
	check(fabsf(out_nrm[2] - 1.0f) < 1.0e-6f, "CPU skinning preserves unit normal");

	/* Double free must remain safe. */
	mview_rig_free(&rig);
	mview_rig_free(&rig);
	check(rig.vertices == NULL, "mview_rig_free clears state");

	/* Succeeded: valid rig checks completed. */
	return;
}

/* Exercises every malformed rig case and verifies refusal without leaks or crashes. */
static void
test_bad_rigs(
	const char *scratch)
{
	struct mview_rig rig;
	char path[1024];
	char long_line[2048];
	char what[512];
	uint32_t index;
	int status;

	/* Tests every table-driven malformed rig file. */
	for (index = 0U; index < sizeof(bad_rig_cases) / sizeof(bad_rig_cases[0]); index++) {
		snprintf(path, sizeof(path), "%s/rig.txt", scratch);
		write_text(path, bad_rig_cases[index].body, strlen(bad_rig_cases[index].body));
		status = mview_rig_load(&rig, scratch, bad_rig_cases[index].expected_vertices);
		snprintf(what, sizeof(what), "bad rig %s refused", bad_rig_cases[index].name);
		check(status != 0, what);
		snprintf(what, sizeof(what), "bad rig %s reports '%s' (got '%s')", bad_rig_cases[index].name, bad_rig_cases[index].reason, rig.error);
		check(strstr(rig.error, bad_rig_cases[index].reason) != NULL, what);
		mview_rig_free(&rig);
	}

	/* Refuses an over-long line cleanly. */
	snprintf(path, sizeof(path), "%s/rig.txt", scratch);
	memset(long_line, 'a', sizeof(long_line));
	memcpy(long_line, "mview-rig 1\n", 12U);
	long_line[sizeof(long_line) - 1U] = '\n';
	write_text(path, long_line, sizeof(long_line));
	status = mview_rig_load(&rig, scratch, 0U);
	check(status != 0 && strstr(rig.error, "longer than") != NULL, "bad rig over-long line refused");
	mview_rig_free(&rig);

	/* Refuses a missing rig.txt cleanly. */
	status = mview_rig_load(&rig, "/nonexistent-mview-rig-dir", 0U);
	check(status != 0, "missing rig.txt refused");
	mview_rig_free(&rig);

	/* Succeeded: all malformed rig tests completed. */
	return;
}

/* Validates one model's rig.txt against model.txt, walk bounds and optional tool reference dump. */
static void
test_model_rig(
	const char *label,
	const char *model_dir,
	const char *ref_dump_path,
	uint32_t max_triangles,
	uint32_t max_influences,
	uint32_t expected_bones)
{
	struct mview_model model;
	struct mview_rig rig;
	struct mview_bone_matrix pose[MVIEW_RIG_BONE_MAX];
	struct mview_bone_matrix pose0[MVIEW_RIG_BONE_MAX];
	struct mview_bone_matrix pose_last[MVIEW_RIG_BONE_MAX];
	uint8_t *is_lshoe;
	uint8_t *is_rshoe;
	float *min_wx;
	float *max_wx;
	float *min_wz;
	float *max_wz;
	uint32_t *contact_count;
	float *ref_positions;
	FILE *ref_file;
	char what[256];
	float out_pos[3];
	float out_nrm[3];
	float p0[3];
	float p1[3];
	float plast[3];
	float ntmp[3];
	float min_y_l;
	float min_y_r;
	float max_slide_l;
	float max_slide_r;
	float max_ref_err;
	float max_wrap_step;
	float max_adj_step;
	float dx;
	float dy;
	float dz;
	float dist;
	float wx;
	float wz;
	double ph;
	double ph_s;
	const struct mview_group *group;
	uint32_t clip_index;
	uint32_t key_count;
	uint32_t key;
	uint32_t g;
	uint32_t i;
	uint32_t vi;
	uint32_t slot;
	uint32_t used;
	uint32_t max_used_slots;
	uint32_t max_tex_side;
	size_t expected_floats;
	size_t got_floats;
	int status;

	/* Loads model.txt and rig.txt together. */
	status = mview_model_load(&model, model_dir);
	snprintf(what, sizeof(what), "%s model.txt loads", label);
	check(status == 0, what);
	if (status != 0) {
		mview_model_free(&model);
		return;
	}

	if (max_triangles != 0U) {
		snprintf(what, sizeof(what), "%s triangles (%u) <= %u", label, model.triangle_count, max_triangles);
		check(model.triangle_count <= max_triangles, what);

		/* Verifies lightweight textures stay within 512 pixels on the longer side. */
		max_tex_side = 0U;
		for (i = 0U; i < model.texture_count; i++) {
			if (model.textures[i].width > max_tex_side)
				max_tex_side = model.textures[i].width;
			if (model.textures[i].height > max_tex_side)
				max_tex_side = model.textures[i].height;
		}
		snprintf(what, sizeof(what), "%s texture max side (%u) <= 512", label, max_tex_side);
		check(max_tex_side <= 512U, what);
	}

	status = mview_rig_load(&rig, model_dir, model.vertex_count);
	if (status != 0)
		printf("%s rig error: %s\n", label, rig.error);
	snprintf(what, sizeof(what), "%s rig.txt loads", label);
	check(status == 0, what);
	if (status != 0) {
		mview_rig_free(&rig);
		mview_model_free(&model);
		return;
	}

	if (expected_bones != 0U) {
		snprintf(what, sizeof(what), "%s rig has %u weighted bones", label, expected_bones);
		check(rig.bone_count == expected_bones, what);
	} else {
		snprintf(what, sizeof(what), "%s rig bone count (%u) within 1..%u", label, rig.bone_count, MVIEW_RIG_BONE_MAX);
		check(rig.bone_count >= 1U && rig.bone_count <= MVIEW_RIG_BONE_MAX, what);
	}

	snprintf(what, sizeof(what), "%s rig vertex count matches model", label);
	check(rig.vertex_count == model.vertex_count, what);

	/* Verifies the per-vertex bone influence limit. */
	max_used_slots = 0U;
	for (vi = 0U; vi < rig.vertex_count; vi++) {
		used = 0U;
		for (slot = 0U; slot < MVIEW_RIG_INFLUENCE_MAX; slot++) {
			if (rig.vertices[vi].weights[slot] > 0.0f)
				used++;
		}
		if (used > max_used_slots)
			max_used_slots = used;
	}
	snprintf(what, sizeof(what), "%s max influences per vertex (%u) <= %u", label, max_used_slots, max_influences);
	check(max_used_slots >= 1U && max_used_slots <= max_influences, what);

	status = mview_rig_find_clip(&rig, "walk", &clip_index);
	snprintf(what, sizeof(what), "%s rig has walk clip", label);
	check(status == 0, what);
	if (status != 0) {
		mview_rig_free(&rig);
		mview_model_free(&model);
		return;
	}

	key_count = rig.clips[clip_index].key_count;
	snprintf(what, sizeof(what), "%s walk clip has 60 keys", label);
	check(key_count == 60U, what);
	snprintf(what, sizeof(what), "%s walk period is 1.0 s", label);
	check(fabsf(rig.clips[clip_index].period - 1.0f) < 1.0e-6f, what);

	/* Marks left and right shoe vertices from the Shoes material group. */
	is_lshoe = calloc(model.vertex_count, sizeof(*is_lshoe));
	is_rshoe = calloc(model.vertex_count, sizeof(*is_rshoe));
	min_wx = calloc(model.vertex_count, sizeof(*min_wx));
	max_wx = calloc(model.vertex_count, sizeof(*max_wx));
	min_wz = calloc(model.vertex_count, sizeof(*min_wz));
	max_wz = calloc(model.vertex_count, sizeof(*max_wz));
	contact_count = calloc(model.vertex_count, sizeof(*contact_count));
	if (is_lshoe == NULL || is_rshoe == NULL || min_wx == NULL || max_wx == NULL ||
	    min_wz == NULL || max_wz == NULL || contact_count == NULL) {
		snprintf(what, sizeof(what), "%s test buffers allocated", label);
		check(0, what);
		free(is_lshoe);
		free(is_rshoe);
		free(min_wx);
		free(max_wx);
		free(min_wz);
		free(max_wz);
		free(contact_count);
		mview_rig_free(&rig);
		mview_model_free(&model);
		return;
	}

	for (g = 0U; g < model.group_count; g++) {
		group = &model.groups[g];
		if (strstr(model.materials[group->material].name, "Shoes") == NULL)
			continue;
		for (i = 0U; i < group->count; i++) {
			vi = model.indices[group->first + i];
			if (model.vertices[vi].position[0] > 0.0f)
				is_lshoe[vi] = 1U;
			else
				is_rshoe[vi] = 1U;
		}
	}

	/* Opens optional binary dump of tool-computed posed vertices (key_count * V * 3 float32). */
	ref_positions = NULL;
	if (ref_dump_path != NULL) {
		expected_floats = (size_t)key_count * (size_t)model.vertex_count * 3U;
		ref_positions = malloc(expected_floats * sizeof(*ref_positions));
		ref_file = fopen(ref_dump_path, "rb");
		got_floats = 0U;
		if (ref_positions != NULL && ref_file != NULL)
			got_floats = fread(ref_positions, sizeof(*ref_positions), expected_floats, ref_file);
		if (ref_file != NULL)
			fclose(ref_file);
		snprintf(what, sizeof(what), "%s tool reference vertex dump loaded", label);
		check(ref_positions != NULL && got_floats == expected_floats, what);
		if (got_floats != expected_floats) {
			free(ref_positions);
			ref_positions = NULL;
		}
	}

	/* Evaluates every key using the CPU reference skinning formula. */
	min_y_l = 1.0e9f;
	min_y_r = 1.0e9f;
	max_ref_err = 0.0f;
	for (key = 0U; key < key_count; key++) {
		ph = (double)key / (double)key_count;
		mview_rig_sample(&rig, clip_index, ph * (double)rig.clips[clip_index].period, pose);
		for (vi = 0U; vi < model.vertex_count; vi++) {
			mview_rig_skin_vertex(&model.vertices[vi], &rig.vertices[vi], pose, out_pos, out_nrm);

			/* Compares against the tool's directly computed vertex position. */
			if (ref_positions != NULL) {
				i = (key * model.vertex_count + vi) * 3U;
				dx = out_pos[0] - ref_positions[i + 0U];
				dy = out_pos[1] - ref_positions[i + 1U];
				dz = out_pos[2] - ref_positions[i + 2U];
				dist = sqrtf(dx * dx + dy * dy + dz * dz);
				if (dist > max_ref_err)
					max_ref_err = dist;
			}

			/* Tracks lowest shoe height and planted horizontal slide during stance. */
			if (is_lshoe[vi] != 0U || is_rshoe[vi] != 0U) {
				if (is_lshoe[vi] != 0U) {
					if (out_pos[1] < min_y_l)
						min_y_l = out_pos[1];
					ph_s = ph;
				} else {
					if (out_pos[1] < min_y_r)
						min_y_r = out_pos[1];
					ph_s = fmod(ph + 0.5, 1.0);
				}
				if (ph_s < 0.62 && out_pos[1] <= 0.004f) {
					wx = out_pos[0];
					wz = out_pos[2] + (float)(2.0 * 0.44 * ph_s);
					if (contact_count[vi] == 0U) {
						min_wx[vi] = wx;
						max_wx[vi] = wx;
						min_wz[vi] = wz;
						max_wz[vi] = wz;
					} else {
						if (wx < min_wx[vi])
							min_wx[vi] = wx;
						if (wx > max_wx[vi])
							max_wx[vi] = wx;
						if (wz < min_wz[vi])
							min_wz[vi] = wz;
						if (wz > max_wz[vi])
							max_wz[vi] = wz;
					}
					contact_count[vi]++;
				}
			}
		}
	}

	/* Computes worst planted foot vertex slide across stance. */
	max_slide_l = 0.0f;
	max_slide_r = 0.0f;
	for (vi = 0U; vi < model.vertex_count; vi++) {
		if (contact_count[vi] < 2U)
			continue;
		dx = max_wx[vi] - min_wx[vi];
		dz = max_wz[vi] - min_wz[vi];
		dist = sqrtf(dx * dx + dz * dz);
		if (is_lshoe[vi] != 0U && dist > max_slide_l)
			max_slide_l = dist;
		if (is_rshoe[vi] != 0U && dist > max_slide_r)
			max_slide_r = dist;
	}

	/* Checks cycle continuity across the wrap from key K-1 to key 0. */
	mview_rig_sample(&rig, clip_index, 0.0, pose0);
	mview_rig_sample(&rig, clip_index, (double)(key_count - 1U) / (double)key_count * (double)rig.clips[clip_index].period, pose_last);
	mview_rig_sample(&rig, clip_index, 1.0 / (double)key_count * (double)rig.clips[clip_index].period, pose);
	max_wrap_step = 0.0f;
	max_adj_step = 0.0f;
	for (vi = 0U; vi < model.vertex_count; vi++) {
		mview_rig_skin_vertex(&model.vertices[vi], &rig.vertices[vi], pose0, p0, ntmp);
		mview_rig_skin_vertex(&model.vertices[vi], &rig.vertices[vi], pose_last, plast, ntmp);
		mview_rig_skin_vertex(&model.vertices[vi], &rig.vertices[vi], pose, p1, ntmp);

		dist = sqrtf((p0[0] - plast[0]) * (p0[0] - plast[0]) +
			     (p0[1] - plast[1]) * (p0[1] - plast[1]) +
			     (p0[2] - plast[2]) * (p0[2] - plast[2]));
		if (dist > max_wrap_step)
			max_wrap_step = dist;

		dist = sqrtf((p1[0] - p0[0]) * (p1[0] - p0[0]) +
			     (p1[1] - p0[1]) * (p1[1] - p0[1]) +
			     (p1[2] - p0[2]) * (p1[2] - p0[2]));
		if (dist > max_adj_step)
			max_adj_step = dist;
	}

	/* Verifies sample(period) matches sample(0) bit for bit. */
	mview_rig_sample(&rig, clip_index, (double)rig.clips[clip_index].period, pose);
	snprintf(what, sizeof(what), "%s sample(period) equals sample(0)", label);
	check(memcmp(pose, pose0, (size_t)rig.bone_count * sizeof(*pose)) == 0, what);

	printf("%s walk CPU check: sink_L=%.3fmm sink_R=%.3fmm slide_L=%.3fmm slide_R=%.3fmm wrap_step=%.2fmm adj_step=%.2fmm\n",
	       label,
	       (double)(-min_y_l * 1000.0f),
	       (double)(-min_y_r * 1000.0f),
	       (double)(max_slide_l * 1000.0f),
	       (double)(max_slide_r * 1000.0f),
	       (double)(max_wrap_step * 1000.0f),
	       (double)(max_adj_step * 1000.0f));
	snprintf(what, sizeof(what), "%s foot sink <= 2.0 mm", label);
	check(-min_y_l <= 0.002f && -min_y_r <= 0.002f, what);
	snprintf(what, sizeof(what), "%s planted foot slide <= 5.0 mm", label);
	check(max_slide_l <= 0.005f && max_slide_r <= 0.005f, what);
	snprintf(what, sizeof(what), "%s cycle wrap step is continuous", label);
	check(max_wrap_step <= max_adj_step * 1.25f + 0.001f, what);

	if (ref_positions != NULL) {
		printf("%s CPU vs tool max vertex error across all %u keys (%u verts): %.6f mm\n",
		       label,
		       key_count,
		       model.vertex_count,
		       (double)(max_ref_err * 1000.0f));
		snprintf(what, sizeof(what), "%s CPU skinned vertices match tool within 0.1 mm across all keys", label);
		check(max_ref_err <= 0.0001f, what);
	}

	/* Releases all temporary arrays and loaded models. */
	free(ref_positions);
	free(is_lshoe);
	free(is_rshoe);
	free(min_wx);
	free(max_wx);
	free(min_wz);
	free(max_wz);
	free(contact_count);
	mview_rig_free(&rig);
	mview_model_free(&model);

	/* Succeeded: model rig checks completed. */
	return;
}
