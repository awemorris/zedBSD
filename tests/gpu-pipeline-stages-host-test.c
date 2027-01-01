/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the shader stages a graphics pipeline of the i915, xe and
 * nvrtx drivers may leave out: a pipeline of a vertex stage alone (what
 * rasterizes nothing has no fragment stage) decodes and has a program for
 * every stage a draw sets, one that names a module the session does not
 * have is refused, and so is one without a vertex stage.  It is built once
 * for each driver (TEST_I915, TEST_XE or TEST_NVRTX).
 *
 * Nothing here is evidence about GPU execution.
 *
 * Build and run:
 *   sh tests/gpu-pipeline-stages-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(TEST_I915)

#include "drivers/gpu/i915/vk/vk-pipeline.c"
#include "drivers/gpu/i915/vk/vk-pipeline-prepare.c"
#define test_session		i915_render_session

#elif defined(TEST_XE)

#include "drivers/gpu/xe/vk/vk-pipeline.c"
#include "drivers/gpu/xe/vk/vk-pipeline-prepare.c"
#include "drivers/gpu/xe/compiler/eu.h"
#define test_session		xe_vk_session

#elif defined(TEST_NVRTX)

#include "drivers/gpu/nvrtx/vk/vk-pipeline.c"
#define test_session		nvrtx_vk_session

#endif

/* The identities of the modules, one of them of no module. */
#define TEST_VERTEX		0x1001U
#define TEST_FRAGMENT		0x1002U
#define TEST_UNKNOWN		0x1003U

/* The room of the command and of its decoding, and the words of a module at most. */
#define TEST_STREAM_WORDS	256U
#define TEST_SCRATCH		4096U
#define TEST_MODULE_WORDS	4096U

/* The command being written. */
static uint32_t test_stream[TEST_STREAM_WORDS];
static uint32_t test_words;

/* The words of the two modules. */
static uint32_t test_code[2][TEST_MODULE_WORDS];

/* The two modules of the session: the vertex one and the fragment one. */
#if defined(TEST_NVRTX)
static struct nvrtx_vk_shader test_modules[2];
#elif defined(TEST_XE)
static struct xe_gfx_shader test_modules[2];
#else
static struct i915_gfx_shader test_modules[2];
#endif

static void test_u32(uint32_t value);
static void test_u64(uint64_t value);
static void test_stage(VkShaderStageFlagBits stage, uint64_t module);
static unsigned test_case(const char *name, uint64_t vertex, uint64_t fragment, int wanted);
static int test_make(struct test_session *session, struct i915_wire_reader *reader);
static void *test_lookup(uint64_t identity);

/* Makes every pipeline. */
int
main(
	int argc,
	char **argv)
{
	FILE *file;
	size_t got;
	unsigned failures;
	unsigned index;

	/* The two modules' files. */
	if (argc != 3) {
		fprintf(stderr, "usage: gpu-pipeline-stages VERTEX.spv FRAGMENT.spv\n");
		return 2;
	}

	/* The session's modules. */
	for (index = 0U; index < 2U; index++) {
		file = fopen(argv[index + 1U], "rb");
		if (file == NULL) {
			printf("FAIL %s cannot be read\n", argv[index + 1U]);
			return 1;
		}
		got = fread(test_code[index], 4U, TEST_MODULE_WORDS, file);
		fclose(file);
		test_modules[index].words = test_code[index];
		test_modules[index].word_count = (uint32_t)got;
	}

	/* Each pipeline, an identity of 0 for a stage left out. */
	failures = 0U;
	failures += test_case("both stages", TEST_VERTEX, TEST_FRAGMENT, 1);
	failures += test_case("the vertex stage alone", TEST_VERTEX, 0U, 1);
	failures += test_case("a fragment stage of no module", TEST_VERTEX, TEST_UNKNOWN, 0);
	failures += test_case("a vertex stage of no module", TEST_UNKNOWN, TEST_FRAGMENT, 0);
	failures += test_case("the fragment stage alone", 0U, TEST_FRAGMENT, 0);

	/* A case that failed fails the run. */
	if (failures != 0U)
		return 1;

	/* Succeeded: every pipeline was made or refused as it must be. */
	return 0;
}

/* Writes one word of the command. */
static void
test_u32(
	uint32_t value)
{
	test_stream[test_words] = value;
	test_words++;
}

/* Writes one 64-bit value of the command. */
static void
test_u64(
	uint64_t value)
{
	test_u32((uint32_t)value);
	test_u32((uint32_t)(value >> 32));
}

/* Writes one stage: [sType][pNext][flags][stage][module][name][specialization]. */
static void
test_stage(
	VkShaderStageFlagBits stage,
	uint64_t module)
{
	test_u32((uint32_t)VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
	test_u64(0U);
	test_u32(0U);
	test_u32((uint32_t)stage);
	test_u64(module);

	/* The name "main" with its end, in whole words. */
	test_u64(5U);
	test_u32(0x6e69616dU);
	test_u32(0U);
	test_u64(0U);
}

/* Makes one pipeline of the stages given, and compares whether it was made.  Returns 1 for a failure. */
static unsigned
test_case(
	const char *name,
	uint64_t vertex,
	uint64_t fragment,
	int wanted)
{
	static uint64_t scratch[TEST_SCRATCH / 8U];
	struct i915_wire_reader reader;
	struct test_session *session;
	uint64_t stages;
	int made;

	/* The head of the create info and its stages. */
	stages = 0U;
	if (vertex != 0U)
		stages++;
	if (fragment != 0U)
		stages++;
	test_words = 0U;
	test_u32((uint32_t)VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
	test_u64(0U);
	test_u32(0U);
	test_u32((uint32_t)stages);
	test_u64(stages);
	if (vertex != 0U)
		test_stage(VK_SHADER_STAGE_VERTEX_BIT, vertex);
	if (fragment != 0U)
		test_stage(VK_SHADER_STAGE_FRAGMENT_BIT, fragment);

	/* A session with its decoding scratch, and the reader over the command. */
	session = calloc(1U, sizeof(*session));
	if (session == NULL)
		return 1U;
	session->arena.base = (uint8_t *)scratch;
	session->arena.size = sizeof(scratch);
	memset(&reader, 0, sizeof(reader));
	reader.base = (const uint8_t *)test_stream;
	reader.size = test_words * 4U;

	/* Made, or refused. */
	made = test_make(session, &reader);
	free(session);
	if (made != wanted) {
		printf("FAIL %s: made %d, expected %d\n", name, made, wanted);
		return 1U;
	}

	/* Succeeded: as expected. */
	printf("ok   %s\n", name);
	return 0U;
}

#if defined(TEST_I915) || defined(TEST_XE)

/* Decodes the stages and compiles the pipeline.  Returns 1 when every stage a draw sets has its kernel, 0 when refused. */
static int
test_make(
	struct test_session *session,
	struct i915_wire_reader *reader)
{
#if defined(TEST_XE)
	struct xe_gfx_pipeline *pipeline;
	struct xe_vk_device device;
#else
	struct i915_gfx_pipeline *pipeline;
	struct i915_render_device device;
	struct i915_device gpu;
#endif
	int error;
	int made;

	/* The device the kernels are for: Meteor Lake for the xe, a Gen12 for the i915. */
	memset(&device, 0, sizeof(device));
#if defined(TEST_XE)
	device.shader_target = &xe_eu_target_gen125;
	device.gen = drv_xe_vk_gen(1270U);
#else
	memset(&gpu, 0, sizeof(gpu));
	gpu.gt.graphics_ver = 12U;
	device.i915 = &gpu;
#endif
	session->vk = &device;

	/* The pipeline, which rasterizes nothing. */
	pipeline = calloc(1U, sizeof(*pipeline));
	if (pipeline == NULL)
		return -1;
	pipeline->rasterizer_discard = 1U;

	/* Decoded and compiled. */
#if defined(TEST_XE)
	error = xe_gfx_decode_stages(session, reader, pipeline);
	if (error == 0)
		error = drv_xe_gfx_pipeline_prepare(session, pipeline);
#else
	error = i915_gfx_decode_stages(session, reader, pipeline);
	if (error == 0)
		error = drv_i915_gfx_pipeline_prepare(session, pipeline);
#endif

	/* A pipeline that was made has both kernels. */
	made = 0;
	if (error == 0 && pipeline->vs_binary != NULL && pipeline->fs_binary != NULL && pipeline->kernels_ready != 0)
		made = 1;

	/* What was made goes. */
#if defined(TEST_XE)
	drv_xe_gfx_pipeline_release(pipeline);
#else
	drv_i915_gfx_pipeline_release(pipeline);
#endif
	free(pipeline);

	/* Succeeded: whether it was made. */
	return made;
}

#else

/* Decodes the stages and compiles the two programs.  Returns 1 when a draw has both, 0 when refused. */
static int
test_make(
	struct test_session *session,
	struct i915_wire_reader *reader)
{
	struct pipeline_build build;
	uint32_t reads_view;
	int error;

	/* Decoded. */
	memset(&build, 0, sizeof(build));
	error = pipeline_decode_stages(session, reader, &build);

	/* Compiled for Turing. */
	if (error == 0)
		error = pipeline_compile_stage(build.vertex_module, DRV_GPU_STAGE_VERTEX, NVRTX_SM_TURING, 0U, 0U, &reads_view, &build.vertex);
	if (error == 0)
		error = pipeline_compile_stage(build.fragment_module, DRV_GPU_STAGE_FRAGMENT, NVRTX_SM_TURING, 0U, 0U, &reads_view, &build.fragment);
	pipeline_build_free(&build);

	/* A pipeline that did not decode or compile was refused. */
	if (error != 0)
		return 0;

	/* Succeeded: both programs are there. */
	return 1;
}

#endif

/* Finds a module of the session; NULL for one it does not have. */
static void *
test_lookup(
	uint64_t identity)
{
	if (identity == TEST_VERTEX)
		return &test_modules[0];
	if (identity == TEST_FRAGMENT)
		return &test_modules[1];

	/* Not one of the two. */
	return NULL;
}

/* The driver's object table, of the two modules. */
#if defined(TEST_I915)
void *
drv_i915_object_lookup(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
#elif defined(TEST_XE)
void *
drv_xe_vk_object_lookup(
	struct xe_vk_session *session,
	enum xe_vk_object_kind kind,
	i915_vk_handle handle)
#else
void *
nvrtx_vk_payload(
	struct nvrtx_vk_session *session,
	enum i915_vk_object_kind kind,
	uint64_t handle)
#endif
{
	(void)session;
	(void)kind;

	/* Succeeded: the module, or NULL. */
	return test_lookup((uint64_t)handle);
}

/* The kernel's allocator and log, on the host. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void *
kern_malloc(
	size_t size)
{
	return malloc(size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}
