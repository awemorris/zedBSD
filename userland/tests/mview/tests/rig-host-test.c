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

/* Valid minimal two-bone, two-vertex, two-clip v2 rig testing LINEAR, STEP and crossfading. */
static const char valid_rig_v2_body[] =
	"mview-rig 2\n"
	"bones 2\n"
	"b 0 root parent -1\n"
	"rest 0 0.000000 0.000000 0.000000 0.000000 0.000000 0.000000 1.000000 1.000000 1.000000 1.000000\n"
	"inv 0 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 0.000000\n"
	"b 1 child parent 0\n"
	"rest 1 0.000000 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 1.000000 1.000000 1.000000\n"
	"inv 1 1.000000 0.000000 0.000000 0.000000 0.000000 1.000000 0.000000 -1.000000 0.000000 0.000000 1.000000 0.000000\n"
	"weights 2\n"
	"w 1 0 1.000000\n"
	"w 1 1 1.000000\n"
	"clip poseA duration 1.000000 tracks 3\n"
	"track 0 t linear keys 2\n"
	"k 0.000000 0.000000 0.000000 0.000000\n"
	"k 1.000000 2.000000 0.000000 0.000000\n"
	"track 1 r linear keys 2\n"
	"k 0.000000 0.000000 0.000000 0.000000 1.000000\n"
	"k 1.000000 0.000000 0.000000 -0.707107 -0.707107\n"
	"track 1 s step keys 2\n"
	"k 0.000000 1.000000 1.000000 1.000000\n"
	"k 1.000000 2.000000 2.000000 2.000000\n"
	"clip poseB duration 1.000000 tracks 1\n"
	"track 1 r linear keys 1\n"
	"k 0.000000 0.000000 0.000000 0.707107 0.707107\n";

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
	},
	{
		"v2-truncated-in-bones",
		"mview-rig 2\nbones 1\nb 0 root parent -1\n",
		1U,
		"incomplete section"
	},
	{
		"v2-truncated-in-rest",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\n",
		1U,
		"incomplete section"
	},
	{
		"v2-parent-self",
		"mview-rig 2\nbones 1\nb 0 root parent 0\n",
		1U,
		"must precede"
	},
	{
		"v2-parent-forward",
		"mview-rig 2\nbones 2\nb 0 root parent 1\n",
		1U,
		"must precede"
	},
	{
		"v2-parent-out-of-range",
		"mview-rig 2\nbones 2\nb 0 root parent 5\n",
		1U,
		"exceeds"
	},
	{
		"v2-rest-nan",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 nan 0 0 0 0 0 1 1 1 1\n",
		1U,
		"finite"
	},
	{
		"v2-rest-zero-quat",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 0 1 1 1\n",
		1U,
		"zero length"
	},
	{
		"v2-inv-nan",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 nan 0 0 0 0 1 0 0 0 0 1 0\n",
		1U,
		"finite"
	},
	{
		"v2-clip-duration-zero",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 0.0 tracks 0\n",
		1U,
		"positive"
	},
	{
		"v2-clip-duration-nan",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration nan tracks 0\n",
		1U,
		"finite"
	},
	{
		"v2-track-bone-out-of-range",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 1 t linear keys 1\n",
		1U,
		"exceeds"
	},
	{
		"v2-track-duplicate",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 2\ntrack 0 t linear keys 1\nk 0.0 0 0 0\ntrack 0 t linear keys 1\nk 0.0 0 0 0\n",
		1U,
		"duplicate track"
	},
	{
		"v2-track-bad-path",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 0 x linear keys 1\n",
		1U,
		"unknown track path"
	},
	{
		"v2-track-bad-interp",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 0 t cubic keys 1\n",
		1U,
		"unknown track interpolation"
	},
	{
		"v2-key-decreasing-time",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 0 t linear keys 2\nk 0.5 0 0 0\nk 0.2 0 0 0\n",
		1U,
		"non-decreasing"
	},
	{
		"v2-key-nan",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 0 t linear keys 1\nk 0.0 nan 0 0\n",
		1U,
		"finite"
	},
	{
		"v2-key-zero-quat",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 0 r linear keys 1\nk 0.0 0 0 0 0\n",
		1U,
		"zero length"
	},
	{
		"v2-truncated-in-tracks",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 2\ntrack 0 t linear keys 1\nk 0.0 0 0 0\n",
		1U,
		"incomplete section"
	},
	{
		"v2-truncated-in-keys",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 0 t linear keys 2\nk 0.0 0 0 0\n",
		1U,
		"incomplete section"
	},
	{
		"v2-trailing-line",
		"mview-rig 2\nbones 1\nb 0 root parent -1\nrest 0 0 0 0 0 0 0 1 1 1 1\ninv 0 1 0 0 0 0 1 0 0 0 0 1 0\nweights 1\nw 1 0 1.0\nclip idle duration 1.0 tracks 1\ntrack 0 t linear keys 1\nk 0.0 0 0 0\njunk 1 2 3\n",
		1U,
		"expected 'clip'"
	}
};

/* Running counts of assertions executed and failed. */
static int failures;
static int checks;

static void check(int condition, const char *what);
static int write_text(const char *path, const char *body, size_t bytes);
static void test_valid_rig(const char *scratch);
static void test_valid_rig_v2(const char *scratch);
static void test_bad_rigs(const char *scratch);
static void test_model_rig(const char *label, const char *model_dir, const char *ref_dump_path, uint32_t max_triangles, uint32_t max_influences, uint32_t expected_bones);
static void test_aurora_rig(const char *model_dir, const char *ref_samples_path);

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
	const char *aurora_dir;
	const char *aurora_ref;

	/* Requires a scratch directory and qs40 directory; remaining assets are optional. */
	if (argc < 3 || argc > 8) {
		fprintf(stderr, "usage: rig-host-test SCRATCH_DIR QS40_DIR [REF_KEYS.bin [QS40_LITE_DIR [LITE_REF_KEYS.bin [AURORA_DIR [AURORA_REF.bin]]]]]\n");
		return 2;
	}

	/* Keeps output line-buffered. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	ref_dump = NULL;
	lite_dir = NULL;
	lite_ref = NULL;
	aurora_dir = NULL;
	aurora_ref = NULL;
	if (argc >= 4 && argv[3][0] != '\0')
		ref_dump = argv[3];
	if (argc >= 5 && argv[4][0] != '\0')
		lite_dir = argv[4];
	if (argc >= 6 && argv[5][0] != '\0')
		lite_ref = argv[5];
	if (argc >= 7 && argv[6][0] != '\0')
		aurora_dir = argv[6];
	if (argc >= 8 && argv[7][0] != '\0')
		aurora_ref = argv[7];

	/* Runs each independent test suite. */
	mkdir(argv[1], 0755);
	test_valid_rig(argv[1]);
	test_valid_rig_v2(argv[1]);
	test_bad_rigs(argv[1]);
	test_model_rig("qs40", argv[2], ref_dump, 0U, MVIEW_RIG_INFLUENCE_MAX, 87U);
	if (lite_dir != NULL)
		test_model_rig("qs40-lite", lite_dir, lite_ref, 9000U, 2U, 0U);
	if (aurora_dir != NULL)
		test_aurora_rig(aurora_dir, aurora_ref);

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

/* Exercises a valid synthetic mview-rig 2 file: LINEAR, STEP, shortest-arc quat and blend. */
static void
test_valid_rig_v2(
	const char *scratch)
{
	struct mview_rig rig;
	struct mview_rig_transform pose_a[2];
	struct mview_rig_transform pose_b[2];
	struct mview_bone_matrix mats[2];
	struct mview_vertex vertex;
	float out_pos[3];
	float out_nrm[3];
	float length;
	char path[1024];
	uint32_t clip_index;
	int status;

	/* Writes the minimal valid v2 rig into scratch/rig.txt. */
	snprintf(path, sizeof(path), "%s/rig.txt", scratch);
	status = write_text(path, valid_rig_v2_body, sizeof(valid_rig_v2_body) - 1U);
	check(status == 0, "valid v2 rig file written");

	/* Loads and checks metadata, hierarchy and operations table. */
	status = mview_rig_load(&rig, scratch, 2U);
	if (status != 0)
		printf("valid v2 rig error: %s\n", rig.error);
	check(status == 0, "valid v2 rig loads");
	if (status != 0) {
		mview_rig_free(&rig);
		return;
	}

	check(rig.version == 2U, "valid v2 rig version is 2");
	check(rig.bone_count == 2U, "valid v2 rig has 2 bones");
	check(rig.clip_count == 2U, "valid v2 rig has 2 clips");
	check(rig.parents[0] == -1 && rig.parents[1] == 0, "valid v2 parent hierarchy matches");
	check(rig.ops != NULL, "valid v2 rig populates ops table");

	/* Case-insensitive clip lookup. */
	status = mview_rig_find_clip(&rig, "POSEA", &clip_index);
	check(status == 0 && clip_index == 0U, "v2 clip lookup is case-insensitive (poseA)");
	status = mview_rig_find_clip(&rig, "poseb", &clip_index);
	check(status == 0 && clip_index == 1U, "v2 clip lookup is case-insensitive (poseB)");

	/* Checks LINEAR translation, shortest-arc rotation and STEP scale at t=0.5. */
	mview_rig_sample_pose(&rig, 0U, 0.5, pose_a);
	check(fabsf(pose_a[0].translation[0] - 1.0f) < 1.0e-5f, "v2 LINEAR translation midpoint is 1.0");
	check(fabsf(pose_a[1].scale[0] - 1.0f) < 1.0e-5f, "v2 STEP scale holds key 0 before t=1.0");
	check(pose_a[1].rotation[2] > 0.35f && pose_a[1].rotation[3] > 0.90f,
	      "v2 rotation takes shortest arc despite negated quaternion");

	/* Checks STEP scale snaps at t=1.0. */
	mview_rig_sample_pose(&rig, 0U, 1.0, pose_a);
	check(fabsf(pose_a[1].scale[0] - 2.0f) < 1.0e-5f, "v2 STEP scale snaps to key 1 at t=1.0");

	/* Checks hierarchical skinning and non-shrinking quaternion crossfade between poseA(0) and poseB(0). */
	mview_rig_sample_pose(&rig, 0U, 0.0, pose_a);
	mview_rig_sample_pose(&rig, 1U, 0.0, pose_b);
	mview_rig_blend_pose(&rig, pose_a, 0.5f, pose_b);
	mview_rig_skin_pose(&rig, pose_b, mats);

	/* Child vertex at bind (0, 2, 0) sits 1.0 m above child pivot (0, 1, 0); a 45-degree Z rotation preserves radius 1.0. */
	memset(&vertex, 0, sizeof(vertex));
	vertex.position[1] = 2.0f;
	vertex.normal[1] = 1.0f;
	mview_rig_skin_vertex(&vertex, &rig.vertices[1], mats, out_pos, out_nrm);
	length = sqrtf(out_pos[0] * out_pos[0] + (out_pos[1] - 1.0f) * (out_pos[1] - 1.0f) + out_pos[2] * out_pos[2]);
	check(fabsf(length - 1.0f) < 1.0e-4f, "v2 TRS crossfade preserves bone length without shrinking");

	/* Double free must remain safe. */
	mview_rig_free(&rig);
	mview_rig_free(&rig);
	check(rig.clips == NULL, "v2 mview_rig_free clears state");

	/* Succeeded: synthetic v2 rig checks completed. */
	return;
}

/* Computes the maximum Euclidean displacement across all vertices between two poses. */
static float
max_pose_step(
	const struct mview_model *model,
	const struct mview_rig *rig,
	const struct mview_bone_matrix *prev_mats,
	const struct mview_bone_matrix *next_mats)
{
	float p0[3];
	float p1[3];
	float ntmp[3];
	float dx;
	float dy;
	float dz;
	float dist;
	float max_dist;
	uint32_t vi;

	/* Evaluates every vertex under both matrix sets and tracks the peak jump. */
	max_dist = 0.0f;
	for (vi = 0U; vi < model->vertex_count; vi++) {
		mview_rig_skin_vertex(&model->vertices[vi], &rig->vertices[vi], prev_mats, p0, ntmp);
		mview_rig_skin_vertex(&model->vertices[vi], &rig->vertices[vi], next_mats, p1, ntmp);
		dx = p1[0] - p0[0];
		dy = p1[1] - p0[1];
		dz = p1[2] - p0[2];
		dist = sqrtf(dx * dx + dy * dy + dz * dz);
		if (dist > max_dist)
			max_dist = dist;
	}

	/* Returns the peak vertex displacement in metres. */
	return max_dist;
}

/* Validates Aurora's model.txt, mview-rig 2 rig.txt, tool vertex agreement and crossfade continuity. */
static void
test_aurora_rig(
	const char *model_dir,
	const char *ref_samples_path)
{
	static const char *const expected_clips[8] = {
		"Idle", "Walk", "Run", "Jump", "Wave", "Dance", "Twirl", "Cheer"
	};
	struct mview_model model;
	struct mview_rig rig;
	struct mview_rig_transform trs_pose[MVIEW_RIG_BONE_MAX];
	struct mview_rig_transform trs_from[MVIEW_RIG_BONE_MAX];
	struct mview_bone_matrix mats[MVIEW_RIG_BONE_MAX];
	struct mview_bone_matrix prev_mats[MVIEW_RIG_BONE_MAX];
	float *ref_verts;
	FILE *ref_file;
	char what[256];
	float out_pos[3];
	float out_nrm[3];
	float sample_time;
	float max_ref_err;
	float normal_max_step;
	float tour_fade_max_step;
	float switch_frame_max_step;
	float midfade_max_step;
	float step;
	float fade_f;
	float amount;
	double dt;
	double clip_time;
	double fade;
	double duration;
	double target;
	double wrapped;
	uint32_t header[2];
	uint32_t sample_count;
	uint32_t sample_idx;
	uint32_t clip_idx;
	uint32_t cur_clip;
	uint32_t frame;
	uint32_t total_frames;
	uint32_t vi;
	uint32_t slot;
	uint32_t used;
	uint32_t max_used;
	uint32_t found;
	int switched;
	int parents_ok;
	int status;

	/* Loads Aurora's model.txt and checks unlit cutout geometry properties. */
	status = mview_model_load(&model, model_dir);
	check(status == 0, "aurora model.txt loads");
	if (status != 0) {
		mview_model_free(&model);
		return;
	}

	check(model.vertex_count == 141U, "aurora has 141 vertices");
	check(model.triangle_count == 99U, "aurora has 99 triangles");
	check(model.material_count == 1U, "aurora has 1 material");
	check(model.texture_count == 1U, "aurora has 1 texture");
	check(model.textures[0].width == 256U && model.textures[0].height == 256U, "aurora texture is 256x256");
	check(model.materials[0].unlit == 1, "aurora material is unlit");
	check(model.materials[0].alpha == MVIEW_ALPHA_CUTOUT, "aurora material is alpha cutout");
	check(fabsf(model.materials[0].alpha_cutoff - 0.5f) < 1.0e-6f, "aurora material cutoff is 0.5");
	check(model.materials[0].cull == MVIEW_CULL_NONE, "aurora material is double-sided");

	/* Loads Aurora's mview-rig 2 skeleton and eight clips. */
	status = mview_rig_load(&rig, model_dir, model.vertex_count);
	if (status != 0)
		printf("aurora rig error: %s\n", rig.error);
	check(status == 0, "aurora rig.txt loads");
	if (status != 0) {
		mview_rig_free(&rig);
		mview_model_free(&model);
		return;
	}

	check(rig.version == 2U, "aurora rig version is 2");
	check(rig.bone_count == 29U, "aurora has 29 bones");
	check(rig.vertex_count == 141U, "aurora rig has 141 vertices");
	check(rig.clip_count == 8U, "aurora has 8 clips");
	check(rig.ops != NULL, "aurora rig ops table is set");

	/* Checks topological parent ordering and 1 bone per vertex. */
	parents_ok = 1;
	for (vi = 0U; vi < rig.bone_count; vi++) {
		if (rig.parents[vi] < -1 || rig.parents[vi] >= (int32_t)vi)
			parents_ok = 0;
	}
	check(parents_ok != 0, "aurora bone parents precede children");

	max_used = 0U;
	for (vi = 0U; vi < rig.vertex_count; vi++) {
		used = 0U;
		for (slot = 0U; slot < MVIEW_RIG_INFLUENCE_MAX; slot++) {
			if (rig.vertices[vi].weights[slot] > 0.0f)
				used++;
		}
		if (used > max_used)
			max_used = used;
	}
	check(max_used == 1U, "aurora uses exactly 1 bone per vertex");

	/* Checks all eight clip names in tour order and case-insensitive lookup. */
	for (clip_idx = 0U; clip_idx < 8U; clip_idx++) {
		snprintf(what, sizeof(what), "aurora clip %u is %s", clip_idx, expected_clips[clip_idx]);
		check(strcmp(rig.clips[clip_idx].name, expected_clips[clip_idx]) == 0, what);
		status = mview_rig_find_clip(&rig, expected_clips[clip_idx], &found);
		check(status == 0 && found == clip_idx, "aurora clip lookup matches index");
	}
	status = mview_rig_find_clip(&rig, "twirl", &found);
	check(status == 0 && found == 6U, "aurora lowercase clip lookup finds Twirl");

	/* Compares CPU-skinned vertices against glb2mview.py reference across all 8 clips' keys and midpoints. */
	if (ref_samples_path != NULL) {
		ref_file = fopen(ref_samples_path, "rb");
		check(ref_file != NULL, "aurora tool reference samples file opens");
		if (ref_file != NULL) {
			status = fread(header, sizeof(header[0]), 2U, ref_file) == 2U ? 0 : -1;
			check(status == 0 && header[0] > 0U && header[1] == model.vertex_count, "aurora reference header matches");
			sample_count = header[0];
			ref_verts = malloc((size_t)model.vertex_count * 3U * sizeof(*ref_verts));
			max_ref_err = 0.0f;
			if (status == 0 && ref_verts != NULL) {
				for (sample_idx = 0U; sample_idx < sample_count; sample_idx++) {
					if (fread(&clip_idx, sizeof(clip_idx), 1U, ref_file) != 1U ||
					    fread(&sample_time, sizeof(sample_time), 1U, ref_file) != 1U ||
					    fread(ref_verts, sizeof(*ref_verts), (size_t)model.vertex_count * 3U, ref_file) != (size_t)model.vertex_count * 3U) {
						check(0, "aurora reference sample record read");
						break;
					}
					mview_rig_sample_pose(&rig, clip_idx, (double)sample_time, trs_pose);
					mview_rig_skin_pose(&rig, trs_pose, mats);
					for (vi = 0U; vi < model.vertex_count; vi++) {
						mview_rig_skin_vertex(&model.vertices[vi], &rig.vertices[vi], mats, out_pos, out_nrm);
						step = sqrtf(
							(out_pos[0] - ref_verts[vi * 3U + 0U]) * (out_pos[0] - ref_verts[vi * 3U + 0U]) +
							(out_pos[1] - ref_verts[vi * 3U + 1U]) * (out_pos[1] - ref_verts[vi * 3U + 1U]) +
							(out_pos[2] - ref_verts[vi * 3U + 2U]) * (out_pos[2] - ref_verts[vi * 3U + 2U]));
						if (step > max_ref_err)
							max_ref_err = step;
					}
				}
				printf("aurora CPU vs tool max vertex error across %u key/midpoint samples (8 clips, 141 verts): %.6f mm\n",
				       sample_count,
				       (double)(max_ref_err * 1000.0f));
				check(max_ref_err <= 0.0001f, "aurora CPU skinned vertices match tool within 0.1 mm across all keys and midpoints");
			}
			free(ref_verts);
			fclose(ref_file);
		}
	}

	/* Measures maximum normal 60 Hz per-frame vertex motion across all 8 clips without crossfading. */
	dt = 1.0 / 60.0;
	normal_max_step = 0.0f;
	for (clip_idx = 0U; clip_idx < rig.clip_count; clip_idx++) {
		duration = (double)rig.clips[clip_idx].period;
		total_frames = (uint32_t)ceil(duration * 60.0) + 1U;
		for (frame = 0U; frame <= total_frames; frame++) {
			wrapped = duration > 0.0 ? fmod((double)frame * dt, duration) : 0.0;
			mview_rig_sample_pose(&rig, clip_idx, wrapped, trs_pose);
			mview_rig_skin_pose(&rig, trs_pose, mats);
			if (frame > 0U) {
				step = max_pose_step(&model, &rig, prev_mats, mats);
				if (step > normal_max_step)
					normal_max_step = step;
			}
			memcpy(prev_mats, mats, (size_t)rig.bone_count * sizeof(*mats));
		}
	}

	/* Simulates a full 8-clip sequential tour at 60 Hz and checks every crossfade frame for jumps. */
	cur_clip = 0U;
	clip_time = 0.0;
	fade = 1.0;
	tour_fade_max_step = 0.0f;
	switch_frame_max_step = 0.0f;
	memcpy(trs_pose, rig.rest, (size_t)rig.bone_count * sizeof(*trs_pose));
	memcpy(trs_from, rig.rest, (size_t)rig.bone_count * sizeof(*trs_from));
	for (frame = 0U; frame < 1950U; frame++) {
		switched = 0;
		if (frame > 0U)
			clip_time += dt;
		duration = (double)rig.clips[cur_clip].period;
		target = duration * ceil(3.0 / (duration > 0.1 ? duration : 0.1));
		if (clip_time >= target) {
			memcpy(trs_from, trs_pose, (size_t)rig.bone_count * sizeof(*trs_from));
			cur_clip = (cur_clip + 1U) % rig.clip_count;
			clip_time = 0.0;
			fade = 0.0;
			switched = 1;
		}
		duration = (double)rig.clips[cur_clip].period;
		wrapped = duration > 0.0 ? fmod(clip_time, duration) : 0.0;
		mview_rig_sample_pose(&rig, cur_clip, wrapped, trs_pose);
		if (fade < 1.0) {
			fade += dt / 0.2;
			if (fade > 1.0)
				fade = 1.0;
			fade_f = (float)fade;
			amount = fade_f * fade_f * (3.0f - 2.0f * fade_f);
			mview_rig_blend_pose(&rig, trs_from, amount, trs_pose);
		}
		mview_rig_skin_pose(&rig, trs_pose, mats);
		if (frame > 0U) {
			step = max_pose_step(&model, &rig, prev_mats, mats);
			if (switched != 0 && step > switch_frame_max_step)
				switch_frame_max_step = step;
			if ((switched != 0 || fade < 1.0) && step > tour_fade_max_step)
				tour_fade_max_step = step;
		}
		memcpy(prev_mats, mats, (size_t)rig.bone_count * sizeof(*mats));
	}

	/* Simulates mid-crossfade switches (Idle -> Jump -> Cheer -> Twirl while fade < 1). */
	cur_clip = 0U;
	clip_time = 0.0;
	fade = 1.0;
	midfade_max_step = 0.0f;
	for (frame = 0U; frame < 45U; frame++) {
		if (frame > 0U)
			clip_time += dt;
		if (frame == 10U || frame == 15U || frame == 20U) {
			memcpy(trs_from, trs_pose, (size_t)rig.bone_count * sizeof(*trs_from));
			if (frame == 10U)
				cur_clip = 3U;
			else if (frame == 15U)
				cur_clip = 7U;
			else
				cur_clip = 6U;
			clip_time = 0.0;
			fade = 0.0;
		}
		duration = (double)rig.clips[cur_clip].period;
		wrapped = duration > 0.0 ? fmod(clip_time, duration) : 0.0;
		mview_rig_sample_pose(&rig, cur_clip, wrapped, trs_pose);
		if (fade < 1.0) {
			fade += dt / 0.2;
			if (fade > 1.0)
				fade = 1.0;
			fade_f = (float)fade;
			amount = fade_f * fade_f * (3.0f - 2.0f * fade_f);
			mview_rig_blend_pose(&rig, trs_from, amount, trs_pose);
		}
		mview_rig_skin_pose(&rig, trs_pose, mats);
		if (frame > 0U) {
			step = max_pose_step(&model, &rig, prev_mats, mats);
			if (step > midfade_max_step)
				midfade_max_step = step;
		}
		memcpy(prev_mats, mats, (size_t)rig.bone_count * sizeof(*mats));
	}

	printf("aurora 60Hz motion check: normal_max=%.2fmm tour_fade_max=%.2fmm switch_frame_max=%.2fmm midfade_switch_max=%.2fmm\n",
	       (double)(normal_max_step * 1000.0f),
	       (double)(tour_fade_max_step * 1000.0f),
	       (double)(switch_frame_max_step * 1000.0f),
	       (double)(midfade_max_step * 1000.0f));
	check(switch_frame_max_step <= normal_max_step + 0.03f, "aurora crossfade switch frame does not jump");
	check(tour_fade_max_step <= normal_max_step * 1.5f + 0.03f, "aurora tour crossfade stays smooth");
	check(midfade_max_step <= normal_max_step * 1.5f + 0.03f, "aurora mid-crossfade switch stays smooth");

	/* Releases Aurora model and rig. */
	mview_rig_free(&rig);
	mview_model_free(&model);

	/* Succeeded: Aurora checks completed. */
	return;
}
