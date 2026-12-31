/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU drivers' SPIR-V front ends on the host (see
 * browser-wgsl-emit-front.h).  The shared parser is built into this object;
 * its warnings are not this test's to judge, and PowerVR's compiler is linked
 * beside it.  Each driver's features are copied from what that driver passes.
 */

#include "src/drivers/gpu/compiler/spirv.c"

#include "drivers/gpu/powervr/compiler/shader.h"
#include "browser-wgsl-emit-front.h"

#include <stdlib.h>
#include <string.h>

/* The most reasons a module may be refused with. */
#define FRONT_ALLOWED		8U

/* The room for the code PowerVR's compiler writes. */
#define FRONT_CODE_BYTES	(1U << 20)

/* What a driver of the shared parser is called and which features it asks for, in graphics and in compute. */
struct front_driver {
	const char *name;
	uint32_t features;
	uint32_t graphics;
};

/*
 * The five drivers: i915 (compiler.h's features and arrays, and the view
 * index its pipelines add), nvrtx (sm75.h's, and the view index), amdrdna
 * (gfx10-compile.h's and arrays), VideoCore (shader.h's, with the indirect
 * blocks of the newer core) and GHCI (gsi1-compile.c's).
 */
static const struct front_driver front_drivers[] = {
	{ "i915",
	  DRV_GPU_SPIRV_FEATURE_FRAG_DEPTH | DRV_GPU_SPIRV_FEATURE_SAMPLE_MASK |
	  DRV_GPU_SPIRV_FEATURE_QUERY_LOD | DRV_GPU_SPIRV_FEATURE_GEOMETRY_INVOCATIONS |
	  DRV_GPU_SPIRV_FEATURE_GEOMETRY_POINT_SIZE | DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES |
	  DRV_GPU_SPIRV_FEATURE_TEXEL_BUFFER_SIZE | DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_ATTACHMENTS |
	  DRV_GPU_SPIRV_FEATURE_INLINE_CALLS | DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS |
	  DRV_GPU_SPIRV_FEATURE_QUERY_SAMPLES | DRV_GPU_SPIRV_FEATURE_COMPUTE_IMAGES |
	  DRV_GPU_SPIRV_FEATURE_SAMPLER_ARRAYS | DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS,
	  DRV_GPU_SPIRV_FEATURE_VIEW_INDEX },
	{ "nvrtx",
	  DRV_GPU_SPIRV_FEATURE_SAMPLE_MASK | DRV_GPU_SPIRV_FEATURE_FRAG_DEPTH |
	  DRV_GPU_SPIRV_FEATURE_SAMPLER_ARRAYS | DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS |
	  DRV_GPU_SPIRV_FEATURE_QUERY_LOD | DRV_GPU_SPIRV_FEATURE_GEOMETRY_INVOCATIONS |
	  DRV_GPU_SPIRV_FEATURE_GEOMETRY_POINT_SIZE | DRV_GPU_SPIRV_FEATURE_TEXEL_BUFFER_SIZE |
	  DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_ATTACHMENTS | DRV_GPU_SPIRV_FEATURE_INLINE_CALLS,
	  DRV_GPU_SPIRV_FEATURE_VIEW_INDEX },
	{ "amdrdna",
	  DRV_GPU_SPIRV_FEATURE_FRAG_DEPTH | DRV_GPU_SPIRV_FEATURE_STENCIL_EXPORT |
	  DRV_GPU_SPIRV_FEATURE_SAMPLE_MASK | DRV_GPU_SPIRV_FEATURE_QUERY_LOD |
	  DRV_GPU_SPIRV_FEATURE_STORAGE_IMAGE | DRV_GPU_SPIRV_FEATURE_COMPUTE_IMAGES |
	  DRV_GPU_SPIRV_FEATURE_VIEW_INDEX | DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_ATTACHMENTS |
	  DRV_GPU_SPIRV_FEATURE_INLINE_CALLS | DRV_GPU_SPIRV_FEATURE_SAMPLER_ARRAYS |
	  DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS,
	  0U },
	{ "VideoCore",
	  DRV_GPU_SPIRV_FEATURE_SAMPLER_ARRAYS | DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS |
	  DRV_GPU_SPIRV_FEATURE_STORAGE_IMAGE | DRV_GPU_SPIRV_FEATURE_COMPUTE_IMAGES |
	  DRV_GPU_SPIRV_FEATURE_IMAGE_ARRAYS | DRV_GPU_SPIRV_FEATURE_FRAG_DEPTH |
	  DRV_GPU_SPIRV_FEATURE_VIEW_INDEX | DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_ATTACHMENTS |
	  DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_UNSIGNED | DRV_GPU_SPIRV_FEATURE_INLINE_CALLS |
	  DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS,
	  0U },
	{ "GHCI",
	  DRV_GPU_SPIRV_FEATURES_GHCI | DRV_GPU_SPIRV_FEATURE_SAMPLER_ARRAYS |
	  DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS | DRV_GPU_SPIRV_FEATURE_VIEW_INDEX |
	  DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS,
	  0U }
};

/* The reasons the next module may be refused with, and by which driver (NULL: any); emptied by each read. */
static const char *front_allowed[FRONT_ALLOWED];
static const char *front_allowed_driver[FRONT_ALLOWED];

/* How many reasons front_allowed holds. */
static unsigned front_allowed_count;

/* What PowerVR's compiler answered for the last module read. */
static int front_powervr_error;

/* The code PowerVR's compiler writes, which the test does not read. */
static uint8_t front_code[FRONT_CODE_BYTES];

void *kern_malloc(size_t size);
void *kern_calloc(size_t count, size_t size);
void kern_free(void *pointer);

static int front_is_allowed(const char *driver, const char *reason);
static int front_powervr(const uint32_t *words, size_t count, int stage);

/* The kernel's allocator, which the parser uses, is the host's. */
void *
kern_malloc(
	size_t size)
{
	void *memory;

	/* The host's memory. */
	memory = malloc(size);

	/* Succeeded: the memory, or NULL. */
	return memory;
}

/* The kernel's zeroing allocator. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *memory;

	/* The host's memory, zeroed. */
	memory = calloc(count, size);

	/* Succeeded: the memory, or NULL. */
	return memory;
}

/* The kernel's release. */
void
kern_free(
	void *pointer)
{
	/* The host's release. */
	free(pointer);
}

/*
 * Lets the next module read be refused with this reason.
 */
void
emit_front_allow(
	const char *reason)
{
	/* Any driver may refuse with it. */
	emit_front_allow_driver(NULL, reason);
}

/*
 * Lets the next module read be refused with this reason by this driver.
 */
void
emit_front_allow_driver(
	const char *driver,
	const char *reason)
{
	/* More than the room is left out. */
	if (front_allowed_count < FRONT_ALLOWED) {
		front_allowed[front_allowed_count] = reason;
		front_allowed_driver[front_allowed_count] = driver;
		front_allowed_count++;
	}
}

/*
 * Reads a module as each driver does.
 */
int
emit_front_read(
	const uint32_t *words,
	size_t count,
	int stage,
	const char **driver,
	const char **reason)
{
	struct drv_gpu_shader_ir *ir;
	struct drv_gpu_compile_diagnostic diagnostic;
	enum drv_gpu_shader_stage parse_stage;
	uint32_t features;
	const char *why;
	size_t index;
	int error;
	int allowed;
	int status;

	/* The parser's name of the stage. */
	parse_stage = DRV_GPU_STAGE_COMPUTE;
	if (stage == EMIT_STAGE_VERTEX)
		parse_stage = DRV_GPU_STAGE_VERTEX;
	if (stage == EMIT_STAGE_FRAGMENT)
		parse_stage = DRV_GPU_STAGE_FRAGMENT;

	/* Every driver of the shared parser, with its features. */
	status = 0;
	*driver = NULL;
	*reason = NULL;
	for (index = 0U; index < sizeof(front_drivers) / sizeof(front_drivers[0]); index++) {
		features = front_drivers[index].features;
		if (stage != EMIT_STAGE_COMPUTE)
			features |= front_drivers[index].graphics;
		ir = NULL;
		memset(&diagnostic, 0, sizeof(diagnostic));
		error = drv_gpu_shader_parse_features(words, count, parse_stage, features, &ir, &diagnostic);
		if (error == 0) {
			drv_gpu_shader_ir_free(ir);
			continue;
		}

		/* A refusal, unless the test said this reason may be given. */
		why = diagnostic.reason;
		if (why == NULL)
			why = "no reason given";
		allowed = front_is_allowed(front_drivers[index].name, why);
		if (!allowed && status == 0) {
			*driver = front_drivers[index].name;
			*reason = why;
			status = -1;
		}
	}

	/* PowerVR's compiler. */
	error = front_powervr(words, count, stage);
	front_powervr_error = error;
	if (error != 0) {
		allowed = front_is_allowed("PowerVR", EMIT_POWERVR_REFUSED);
		if (!allowed && status == 0) {
			*driver = "PowerVR";
			*reason = EMIT_POWERVR_REFUSED;
			status = -1;
		}
	}

	/* The allowance was for this module alone. */
	front_allowed_count = 0U;

	/* Reports a refusal nobody allowed. */
	if (status != 0)
		return -1;

	/* Succeeded: every driver reads the module. */
	return 0;
}

/*
 * What PowerVR's compiler answered for the last module read.
 */
int
emit_front_powervr_error(void)
{
	/* 0 when it took the module, else its error. */
	return front_powervr_error;
}

/* Whether a driver's reason was allowed for this module: the same text, for that driver. */
static int
front_is_allowed(
	const char *driver,
	const char *reason)
{
	const char *allowed;
	unsigned index;
	int differs;
	int common;

	/* A reason that was given, for any driver, this one, or the shared parser's drivers. */
	for (index = 0U; index < front_allowed_count; index++) {
		differs = strcmp(front_allowed[index], reason);
		if (differs != 0)
			continue;
		allowed = front_allowed_driver[index];
		if (allowed == NULL)
			return 1;
		differs = strcmp(allowed, driver);
		if (differs == 0)
			return 1;
		common = strcmp(allowed, EMIT_DRIVER_COMMON);
		differs = strcmp(driver, "PowerVR");
		if (common == 0 && differs != 0)
			return 1;
	}

	/* Not allowed. */
	return 0;
}

/* Compiles a module with PowerVR's compiler and keeps nothing: its error, 0 when it takes it. */
static int
front_powervr(
	const uint32_t *words,
	size_t count,
	int stage)
{
	static const struct powervr_shader_key key;
	static struct powervr_shader_program program;
	struct powervr_shader_workspace *workspace;
	const struct powervr_shader_key *given;
	uint32_t powervr_stage;
	int error;

	/* A compute program takes no key; the others one of all zeros. */
	powervr_stage = POWERVR_SHADER_COMPUTE;
	given = NULL;
	if (stage == EMIT_STAGE_VERTEX) {
		powervr_stage = POWERVR_SHADER_VERTEX;
		given = &key;
	} else if (stage == EMIT_STAGE_FRAGMENT) {
		powervr_stage = POWERVR_SHADER_FRAGMENT;
		given = &key;
	}

	/* The compiler's memory is the caller's. */
	workspace = calloc(1U, powervr_shader_workspace_size());
	if (workspace == NULL)
		return 1;

	/* One compile. */
	error = powervr_shader_compile(words, count, powervr_stage, given, workspace, &program, front_code, sizeof(front_code));
	free(workspace);

	/* Succeeded or not: the compiler's answer. */
	return error;
}
