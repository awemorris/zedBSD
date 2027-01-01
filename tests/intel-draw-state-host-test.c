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
 * come from the topology, the polygon mode or a geometry kernel.  The i915
 * stages name their samplers by groups of four, and none on Gen11; xe
 * refuses a geometry kernel that samples.  It is built once for each driver
 * (TEST_XE for xe).
 *
 * Build and run:
 *   sh tests/intel-draw-state-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <string.h>

#ifdef TEST_XE
#include "drivers/gpu/xe/vk/vk-state.c"
#include "drivers/gpu/xe/vk/vk-pipeline-prepare.c"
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
#define TEST_VERTEX_STAGE	0x7810U
#define TEST_GEOMETRY_STAGE	0x7811U
#define TEST_CLIP		0x7812U
#define TEST_PIXEL_STAGE	0x7820U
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
#ifdef TEST_XE
static unsigned test_geometry_texture(void);
#else
static unsigned test_sampler_groups(unsigned graphics_ver, uint32_t vertex, uint32_t geometry, uint32_t pixel);
#endif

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

#ifdef TEST_XE
	/* The geometry stage that samples. */
	failures += test_geometry_texture();
#else
	/* The groups of samplers each generation is told of: one, two and three; none on Gen11. */
	failures += test_sampler_groups(9U, 1U, 2U, 3U);
	failures += test_sampler_groups(11U, 0U, 0U, 0U);
	failures += test_sampler_groups(12U, 1U, 2U, 3U);
#endif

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

#ifdef TEST_XE
/* A geometry kernel that samples an image is refused, as no draw gives it its textures. */
static unsigned
test_geometry_texture(void)
{
	static struct xe_shader_binary binary;
	int fits;

	/* A kernel that samples nothing is taken. */
	memset(&binary, 0, sizeof(binary));
	fits = xe_pipeline_geometry_fits(&binary);
	if (fits == 0) {
		printf("FAIL geometry: a kernel without images is refused\n");
		return 1U;
	}

	/* One that samples an image is not. */
	binary.sampler_count = 1U;
	fits = xe_pipeline_geometry_fits(&binary);
	if (fits != 0) {
		printf("FAIL geometry: a kernel that samples an image is taken\n");
		return 1U;
	}

	/* Succeeded: only the kernel the draw can serve is taken. */
	return 0U;
}
#else
/* The vertex, the geometry and the pixel stage name the groups of samplers to fetch ahead. */
static unsigned
test_sampler_groups(
	unsigned graphics_ver,
	uint32_t vertex,
	uint32_t geometry,
	uint32_t pixel)
{
	static const uint32_t opcodes[3] = { TEST_VERTEX_STAGE, TEST_GEOMETRY_STAGE, TEST_PIXEL_STAGE };
	static const uint32_t images[3] = { 3U, 5U, 9U };
	static const uint32_t code[4];
	const uint32_t *command;
	uint32_t expected[3];
	uint32_t dwords;
	uint32_t entries;
	uint32_t groups;
	unsigned failures;
	unsigned index;

	/* Three, five and nine images in the three stages. */
	test_reset();
	test_commands.graphics_ver = graphics_ver;
	test_draw_kernels.vs_samplers = images[0];
	test_draw_kernels.gs_code = code;
	test_draw_kernels.gs_samplers = images[1];
	test_draw_kernels.gs_output_vertex_hwords = 1U;
	test_draw_kernels.ps_samplers = images[2];

	/* The three stages' commands. */
	drv_i915_gfx_emit_vertex_shader(&test_commands, &test_draw_kernels);
	drv_i915_gfx_emit_geometry_shader(&test_commands, &test_draw_kernels);
	drv_i915_gfx_emit_pixel_shader(&test_commands, &test_draw_kernels);

	/* Each names its groups, and its binding table entries on every generation. */
	expected[0] = vertex;
	expected[1] = geometry;
	expected[2] = pixel;
	failures = 0U;
	for (index = 0U; index < 3U; index++) {
		command = test_find(opcodes[index], &dwords);
		if (command == NULL) {
			printf("FAIL samplers: Gen%u has no command 0x%x\n", graphics_ver, (unsigned)opcodes[index]);
			failures++;
			continue;
		}

		/* The two fields of dword 3. */
		groups = (command[3] >> 27) & 0x7U;
		entries = (command[3] >> 18) & 0xffU;
		if (groups != expected[index] || entries != 1U + images[index]) {
			printf("FAIL samplers: Gen%u 0x%x has %u groups and %u entries\n",
			       graphics_ver,
			       (unsigned)opcodes[index],
			       (unsigned)groups,
			       (unsigned)entries);
			failures++;
		}
	}

	/* How many stages were wrong. */
	return failures;
}
#endif
