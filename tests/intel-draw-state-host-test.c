/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the commands the i915 and xe Vulkan executors write for a
 * draw.  A vertex kernel that reads no input is given one vertex element of
 * zeros and its draw is not refused.  The clipper tests filled triangles
 * against the viewport's sides, and neither points nor lines, whether they
 * come from the topology, the polygon mode or a geometry kernel.  It is
 * built once for each driver (TEST_XE for xe).
 *
 * Build and run:
 *   sh tests/intel-draw-state-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <string.h>

#ifdef TEST_XE
#include "drivers/gpu/xe/vk/vk-state.c"
#define test_batch		xe_gfx_batch
#define test_draw_state		xe_gfx_draw_state
#define test_pipeline		xe_gfx_pipeline
#define test_kernels		xe_gfx_kernels
#define test_vertex_input	drv_xe_gfx_emit_vertex_input
#define test_raster		drv_xe_gfx_emit_raster
#define test_memory		xe_gfx_memory
#define test_memory_va		drv_xe_gfx_memory_va
#else
#include "drivers/gpu/i915/vk/vk-state.c"
#define test_batch		i915_gfx_batch
#define test_draw_state		i915_gfx_draw_state
#define test_pipeline		i915_gfx_pipeline
#define test_kernels		i915_gfx_kernels
#define test_vertex_input	drv_i915_gfx_emit_vertex_input
#define test_raster		drv_i915_gfx_emit_raster
#define test_memory		i915_gfx_memory
#define test_memory_va		drv_i915_gfx_memory_va
#endif

/* The room of the batch, in dwords. */
#define TEST_DWORDS		512U

/* The commands looked for, and the bits checked in them, as the hardware names them. */
#define TEST_VERTEX_ELEMENTS	0x7809U
#define TEST_CLIP		0x7812U
#define TEST_CLIP_XY		(1U << 28)
#define TEST_ELEMENT_VALID	(1U << 25)
#define TEST_ELEMENT_ZEROS	0x22220000U

/* The geometry kernel's output types, as the hardware numbers them. */
#define TEST_OUTPUT_NONE	0U
#define TEST_OUTPUT_POINTS	1U
#define TEST_OUTPUT_TRIANGLES	5U

/* One rasterization: its topology, polygon mode and geometry output, and whether the viewport's sides are tested. */
struct test_clip {
	const char *name;
	uint32_t topology;
	uint32_t polygon_mode;
	uint32_t output;
	int tested;
};

static const struct test_clip test_clips[] = {
	{ "triangles", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_FILL, TEST_OUTPUT_NONE, 1 },
	{ "triangle strip", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_POLYGON_MODE_FILL, TEST_OUTPUT_NONE, 1 },
	{ "triangle fan", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_POLYGON_MODE_FILL, TEST_OUTPUT_NONE, 1 },
	{ "points", VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_POLYGON_MODE_FILL, TEST_OUTPUT_NONE, 0 },
	{ "lines", VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_POLYGON_MODE_FILL, TEST_OUTPUT_NONE, 0 },
	{ "line strip", VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_POLYGON_MODE_FILL, TEST_OUTPUT_NONE, 0 },
	{ "outlined triangles", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_LINE, TEST_OUTPUT_NONE, 0 },
	{ "dotted triangles", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_POINT, TEST_OUTPUT_NONE, 0 },
	{ "points made triangles", VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_POLYGON_MODE_FILL, TEST_OUTPUT_TRIANGLES, 1 },
	{ "triangles made points", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_FILL, TEST_OUTPUT_POINTS, 0 }
};

/* The batch, the records of the draw and the dwords written; the records are zeroed for each check. */
static uint32_t test_words[TEST_DWORDS];
static struct test_batch test_commands;
static struct test_draw_state test_state;
static struct test_pipeline test_draw_pipeline;
static struct test_kernels test_draw_kernels;

static void test_reset(void);
static const uint32_t *test_find(uint32_t opcode, uint32_t *dwords);
static unsigned test_no_input(void);
static unsigned test_viewport(const struct test_clip *clip);

/* Runs every check. */
int
main(void)
{
	unsigned failures;
	size_t index;

	/* The draw without inputs, and each rasterization. */
	failures = test_no_input();
	for (index = 0U; index < sizeof(test_clips) / sizeof(test_clips[0]); index++)
		failures += test_viewport(&test_clips[index]);

	/* A failure is the exit status. */
	if (failures != 0U)
		return 1;

	/* Succeeded: every command is as it should be. */
	printf("%u rasterizations ok\n", (unsigned)index);
	return 0;
}

/* Stands in for the kernel's log, which a refusal writes to. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* Stands in for the driver's memory: no check binds a vertex buffer. */
uint64_t
test_memory_va(
	struct test_memory *memory,
	uint64_t offset)
{
	(void)memory;
	(void)offset;

	/* No storage. */
	return 0U;
}

/* Empties the batch and the records of the draw. */
static void
test_reset(void)
{
	/* An empty batch of the generation under test. */
	memset(test_words, 0, sizeof(test_words));
	memset(&test_commands, 0, sizeof(test_commands));
	test_commands.cmds = test_words;
	test_commands.capacity = TEST_DWORDS;
#ifdef TEST_XE
	test_commands.gen = &xe_vk_gen_xe2;
#else
	test_commands.graphics_ver = 12U;
#endif

	/* A draw of a pipeline that says nothing yet. */
	memset(&test_state, 0, sizeof(test_state));
	memset(&test_draw_pipeline, 0, sizeof(test_draw_pipeline));
	memset(&test_draw_kernels, 0, sizeof(test_draw_kernels));
	test_state.pipeline = &test_draw_pipeline;
}

/* Finds the first 3D command of an opcode in the batch, with its dwords; NULL when there is none. */
static const uint32_t *
test_find(
	uint32_t opcode,
	uint32_t *dwords)
{
	unsigned at;

	/* Steps from command to command: the low byte of a header is its length less two. */
	at = 0U;
	while (at < test_commands.count) {
		*dwords = (test_words[at] & 0xffU) + 2U;

		/* The one asked for. */
		if ((test_words[at] >> 16) == opcode)
			return &test_words[at];

		/* 3DSTATE_VF_STATISTICS alone is one dword long. */
		if ((test_words[at] >> 16) == 0x680bU)
			*dwords = 1U;
		at += *dwords;
	}

	/* The batch has none. */
	return NULL;
}

/* A vertex kernel without inputs draws, with one vertex element of zeros. */
static unsigned
test_no_input(void)
{
	const uint32_t *command;
	uint32_t dwords;
	int error;

	/* A list of points without a binding or an attribute. */
	test_reset();
	test_draw_pipeline.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
	error = test_vertex_input(&test_commands, &test_state, &test_draw_kernels, 0U);
	if (error != 0) {
		printf("FAIL no input: refused with error %d\n", error);
		return 1U;
	}

	/* The element is one, valid, and four zeros. */
	command = test_find(TEST_VERTEX_ELEMENTS, &dwords);
	if (command == NULL || dwords != 3U) {
		printf("FAIL no input: not one vertex element\n");
		return 1U;
	}
	if ((command[1] & TEST_ELEMENT_VALID) == 0U || command[2] != TEST_ELEMENT_ZEROS) {
		printf("FAIL no input: element 0x%x 0x%x\n", (unsigned)command[1], (unsigned)command[2]);
		return 1U;
	}

	/* Succeeded: the draw goes on. */
	return 0U;
}

/* The clipper tests the viewport's sides for one rasterization, or leaves them. */
static unsigned
test_viewport(
	const struct test_clip *clip)
{
	static const uint32_t code[4];
	const uint32_t *command;
	uint32_t dwords;
	int tested;

	/* The pipeline, with a geometry kernel when it has an output type. */
	test_reset();
	test_draw_pipeline.topology = clip->topology;
	test_draw_pipeline.polygon_mode = clip->polygon_mode;
	if (clip->output != TEST_OUTPUT_NONE) {
		test_draw_kernels.gs_code = code;
		test_draw_kernels.gs_output_topology = clip->output;
	}

	/* The clipper's state. */
	test_raster(&test_commands, &test_state, &test_draw_kernels);
	command = test_find(TEST_CLIP, &dwords);
	if (command == NULL) {
		printf("FAIL %s: no clipper state\n", clip->name);
		return 1U;
	}

	/* Whether it tests the sides. */
	tested = 0;
	if ((command[2] & TEST_CLIP_XY) != 0U)
		tested = 1;
	if (tested != clip->tested) {
		printf("FAIL %s: the viewport's sides tested %d\n", clip->name, tested);
		return 1U;
	}

	/* Succeeded: as the hardware should be told. */
	return 0U;
}
