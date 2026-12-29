/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: the browser's GPU shaders through the Raspberry Pi's shader
 * compiler (src/drivers/gpu/videocore/compiler), which refuses a program that
 * does not fit its registers, holds a loop it does not take, or passes more
 * than 32 words from one stage to the next.  Built once with the V3D 4.2
 * compiler (the Raspberry Pi 4) and once with the V3D 7.1 one (the Raspberry
 * Pi 5); tests/v3d-paint-shader-host-test.sh builds and runs both.
 *
 *   PROGRAM SPVDIR PAIRS
 *
 * PAIRS holds a line "fragment vertex" for each pair, whose modules are
 * SPVDIR/<name>.spv.  Each pair's coordinate, vertex and fragment programs
 * are compiled, the fragment's inputs keying the vertex's outputs as the
 * driver does (vk/vulkan-pipeline-build.c), for both orders of red and blue
 * in the target.  A pair that is refused fails the test, unless its fragment
 * shader is listed below as one the compiler does not take; a listed one that
 * compiles fails it too, so that the list stays true.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "drivers/gpu/compiler/spirv.h"
#include "drivers/gpu/videocore/compiler/shader.h"

/* The longest name of a module and of its path. */
#define TEST_NAME_MAX		64
#define TEST_PATH_MAX		1024

/* The versions of the compiler a shader may be refused by. */
#define TEST_V3D_42		1U
#define TEST_V3D_71		2U

/* One fragment shader the compiler does not take, and by which versions. */
struct refusal {
	const char *fragment;
	unsigned versions;
};

/*
 * The fragment shaders the compiler refuses, for which the browser draws the
 * group on the CPU: the loops of the blur, the blend, the mirrored edges, and
 * a <filter> program's blur and transfer passes.
 */
static const struct refusal refusals[] = {
	{"paint_blur_frag", TEST_V3D_42},
	{"paint_filter_blur_frag", TEST_V3D_42},
	{"paint_filter_transfer_frag", TEST_V3D_42 | TEST_V3D_71},
	{"paint_blend_frag", TEST_V3D_42 | TEST_V3D_71},
	{"paint_mirror_frag", TEST_V3D_42}
};

static uint32_t *module_load(const char *directory, const char *name, size_t *count);
static int pair_key(const uint32_t *fragment, size_t count, uint32_t swap, struct bcm2711_shader_key *key);
static int pair_compile(const char *directory, const char *fragment_name, const char *vertex_name, uint32_t swap);
static int refusal_expected(const char *fragment);

/* Gives the compiler its zeroed memory. */
void *
kern_calloc(
	size_t count,
	size_t bytes)
{
	/* The host's allocator stands for the kernel's. */
	return calloc(count, bytes);
}

/* Gives the compiler its memory. */
void *
kern_malloc(
	size_t bytes)
{
	/* The host's allocator stands for the kernel's. */
	return malloc(bytes);
}

/* Grows the compiler's memory. */
void *
kern_realloc(
	void *pointer,
	size_t bytes)
{
	/* The host's allocator stands for the kernel's. */
	return realloc(pointer, bytes);
}

/* Releases the compiler's memory. */
void
kern_free(
	void *pointer)
{
	/* The host's allocator stands for the kernel's. */
	free(pointer);
}

/*
 * Compiles every pair of PAIRS and tells whether each is taken or refused as
 * the list says.
 */
int
main(
	int argc,
	char **argv)
{
	FILE *pairs;
	char fragment[TEST_NAME_MAX];
	char vertex[TEST_NAME_MAX];
	uint32_t swap;
	int expected;
	int refused;
	int failures;
	int compiled;
	int fields;

	/* The modules' directory and the pairs. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s SPVDIR PAIRS\n", argv[0]);
		return 2;
	}
	pairs = fopen(argv[2], "r");
	if (pairs == NULL) {
		perror(argv[2]);
		return 2;
	}

	/* Compiles each pair, for both orders of red and blue. */
	failures = 0;
	compiled = 0;
	for (;;) {
		fields = fscanf(pairs, "%63s %63s", fragment, vertex);
		if (fields != 2)
			break;
		expected = refusal_expected(fragment);
		for (swap = 0U; swap < 2U; swap++) {
			refused = pair_compile(argv[1], fragment, vertex, swap);
			compiled++;

			/* A refusal is a failure unless the list names it, and a listed one that compiles is one too. */
			if (refused && !expected) {
				printf("FAIL %s with %s: refused\n", fragment, vertex);
				failures++;
			} else if (!refused && expected) {
				printf("FAIL %s with %s: compiles, but is listed as refused\n", fragment, vertex);
				failures++;
			}
		}
	}
	(void)fclose(pairs);

	/* Nothing compiled says the pairs were not read. */
	if (compiled == 0) {
		printf("FAIL: no pair in %s\n", argv[2]);
		return 1;
	}

	/* Reports what was compiled and what failed. */
	printf("%d programs, %d failures\n", compiled, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: every pair as listed. */
	return 0;
}

/* Reads SPVDIR/name.spv, and tells its words; exits on a file that cannot be read. */
static uint32_t *
module_load(
	const char *directory,
	const char *name,
	size_t *count)
{
	char path[TEST_PATH_MAX];
	uint32_t *words;
	FILE *file;
	size_t read;
	long bytes;

	/* The module's file. */
	(void)snprintf(path, sizeof(path), "%s/%s.spv", directory, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}

	/* Its size. */
	(void)fseek(file, 0, SEEK_END);
	bytes = ftell(file);
	rewind(file);
	if (bytes <= 0) {
		fprintf(stderr, "%s: empty\n", path);
		exit(2);
	}

	/* Its words. */
	words = malloc((size_t)bytes);
	if (words == NULL) {
		fprintf(stderr, "out of memory\n");
		exit(2);
	}
	read = fread(words, 1, (size_t)bytes, file);
	(void)fclose(file);
	if (read != (size_t)bytes) {
		fprintf(stderr, "%s: cannot read\n", path);
		exit(2);
	}

	/* Succeeded: the words. */
	*count = (size_t)bytes / 4U;
	return words;
}

/* Fills the key of a pair from its fragment shader's inputs, in the order of their locations; nonzero when they are too many. */
static int
pair_key(
	const uint32_t *fragment,
	size_t count,
	uint32_t swap,
	struct bcm2711_shader_key *key)
{
	struct drv_gpu_shader_ir *ir;
	struct drv_gpu_compile_diagnostic diagnostic;
	struct bcm2711_shader_component *varying;
	uint32_t location;
	uint32_t index;
	uint32_t component;
	uint32_t features;
	int error;

	/* The fragment's interface, as the driver reads it. */
	memset(key, 0, sizeof(*key));
	key->swap_red_blue = swap;
	memset(&diagnostic, 0, sizeof(diagnostic));
	ir = NULL;
	features = bcm2711_shader_spirv_features();
	error = drv_gpu_shader_parse_features(fragment, count, DRV_GPU_STAGE_FRAGMENT, features, &ir, &diagnostic);
	if (error != 0) {
		printf("  fragment not parsed (%d): %s\n", error, diagnostic.reason != NULL ? diagnostic.reason : "no reason");
		return 1;
	}

	/* Every component of every input, location by location. */
	for (location = 0U; location < 16U; location++) {
		for (index = 0U; index < ir->input_count; index++) {
			if (ir->inputs[index].location != location)
				continue;
			for (component = 0U; component < ir->inputs[index].components; component++) {
				if (key->varying_count == BCM2711_SHADER_INTERFACE_WORDS) {
					printf("  more than 32 words into the fragment shader\n");
					drv_gpu_shader_ir_free(ir);
					return 1;
				}
				varying = &key->varyings[key->varying_count];
				varying->location = location;
				varying->component = component;
				varying->flat = ir->inputs[index].flat;
				varying->noperspective = ir->inputs[index].noperspective;
				key->varying_count++;
			}
		}
	}
	drv_gpu_shader_ir_free(ir);

	/* Succeeded: the key. */
	return 0;
}

/* Compiles the three programs of a pair, printing each one's size or why it is refused; nonzero when one is. */
static int
pair_compile(
	const char *directory,
	const char *fragment_name,
	const char *vertex_name,
	uint32_t swap)
{
	static const char *const stages[] = {"coord", "vert", "frag"};
	struct bcm2711_shader_key key;
	struct bcm2711_shader_binary *binary;
	struct bcm2711_shader_diagnostic diagnostic;
	uint32_t *fragment;
	uint32_t *vertex;
	size_t fragment_count;
	size_t vertex_count;
	const uint32_t *words;
	size_t count;
	int stage;
	int refused;
	int error;

	/* The two modules and the key the pair makes. */
	fragment = module_load(directory, fragment_name, &fragment_count);
	vertex = module_load(directory, vertex_name, &vertex_count);
	printf("%-28s %-28s swap %u:", fragment_name, vertex_name, swap);
	refused = pair_key(fragment, fragment_count, swap, &key);

	/* The coordinate, vertex and fragment programs. */
	for (stage = 0; stage < 3 && !refused; stage++) {
		words = stage == 2 ? fragment : vertex;
		count = stage == 2 ? fragment_count : vertex_count;
		binary = NULL;
		memset(&diagnostic, 0, sizeof(diagnostic));
		error = bcm2711_shader_compile(words, count, (enum bcm2711_shader_stage)stage, &key, &binary, &diagnostic);
		if (error != 0) {
			printf(" %s refused %d (%s)", stages[stage], error, diagnostic.reason != NULL ? diagnostic.reason : "no reason");
			refused = 1;
		} else {
			printf(" %s %u words t%u", stages[stage], binary->code_count, binary->threads);
			bcm2711_shader_binary_free(binary);
		}
	}
	printf("\n");
	free(fragment);
	free(vertex);

	/* Tells whether any was refused. */
	return refused;
}

/* Tells whether the compiler of this build is listed as refusing a fragment shader. */
static int
refusal_expected(
	const char *fragment)
{
	size_t index;

	/* The list's entry of this shader and version. */
	for (index = 0; index < sizeof(refusals) / sizeof(refusals[0]); index++) {
		if (strcmp(refusals[index].fragment, fragment) != 0)
			continue;
		if ((refusals[index].versions & V3D_VERSION) != 0U)
			return 1;
	}

	/* Not listed: it must compile. */
	return 0;
}
