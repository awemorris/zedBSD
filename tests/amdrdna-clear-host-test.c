/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the amdrdna Vulkan executor's vkCmdClearColorImage: an image
 * of one or two unorm bytes a texel is filled by the command processor,
 * every level and slice the ranges name, with the colour's texel; an image
 * of a format the colour unit draws into is cleared by a quad over each of
 * them, the colour's four words passed as they are.
 *
 * The expected words are the Vulkan conversion of a float to unorm, and
 * the expected offsets GFX10's linear mip chain (the smallest level first,
 * each level's stored sides halved and rounded up, each row rounded up to
 * 256 bytes), worked out here by hand.
 *
 * Build and run:
 *   sh tests/amdrdna-clear-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>

#include "drivers/gpu/amdrdna/vk/vk-execute.c"
#include <kern/klog.h>

/* The GPU address of the test's image memory, and of its run. */
#define TEST_IMAGE_VA		0x200000000ULL
#define TEST_RUN_VA		0x100000000ULL

/* The most fills one check records. */
#define TEST_FILLS_MAX		64U

/* One fill the executor wrote: where from the image memory's start, what and how much. */
struct test_fill {
	uint64_t offset;
	uint32_t value;
	uint32_t bytes;
};

/* The fills of the check that runs. */
static struct test_fill test_fills[TEST_FILLS_MAX];
static uint32_t test_fill_count;

/* The checks that failed. */
static unsigned test_failures;

/* The executor the clears are written into, its run and its packets. */
static struct amdrdna_vk_execute test_execute;
static struct execute_state test_state;
static uint8_t test_run[EXECUTE_RUN_BYTES];
static uint32_t test_words[EXECUTE_BUFFER_WORDS];

/* A program without code, which every quad is given. */
static struct amdrdna_gfx10_program test_program;

void __wrap_amdrdna_vk_pm4_fill(struct amdrdna_vk_pm4 *pm4, uint64_t destination, uint32_t value, uint32_t bytes);

static void test_check(const char *name, const char *what, uint64_t actual, uint64_t expected);
static void test_clear(const char *name, struct amdrdna_vk_image *image, const uint32_t *colour);
static void test_image(struct amdrdna_vk_image *image, uint32_t format, uint32_t texel_bytes, uint32_t width, uint32_t height, uint32_t levels, uint32_t slices);
static uint32_t test_colours_found(const uint32_t *colour);
static void test_fill_is(const char *name, uint32_t index, uint64_t offset, uint32_t value, uint32_t bytes);
static void test_narrow(void);
static void test_drawn(void);
static void test_row_widths(void);

/* The executor's log and allocations, which the test does not look at. */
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

/* The node's GPU, which no clear of the test reaches: its buffers never fill. */
int
amdrdna_vk_gpu_alloc_system(
	void *owner,
	uint64_t bytes,
	void **token,
	uint8_t **cpu,
	uint64_t *va)
{
	(void)owner;
	(void)bytes;
	(void)token;
	(void)cpu;
	(void)va;
	abort();
}

int
amdrdna_vk_gpu_submit(
	void *owner,
	uint64_t va,
	uint32_t bytes,
	bool kernel_queue,
	struct amdrdna_vk_ticket *ticket)
{
	(void)owner;
	(void)va;
	(void)bytes;
	(void)kernel_queue;
	(void)ticket;
	abort();
}

int
amdrdna_vk_gpu_wait(
	void *owner,
	const struct amdrdna_vk_ticket *ticket)
{
	(void)owner;
	(void)ticket;
	abort();
}

bool
amdrdna_vk_gpu_passed(
	void *owner,
	const struct amdrdna_vk_ticket *ticket)
{
	(void)owner;
	(void)ticket;
	abort();
}

void
amdrdna_vk_gpu_drawn(
	void *owner,
	uint32_t draws,
	uint32_t quads)
{
	(void)owner;
	(void)draws;
	(void)quads;
	abort();
}

/* Records a fill instead of writing its packet. */
void
__wrap_amdrdna_vk_pm4_fill(
	struct amdrdna_vk_pm4 *pm4,
	uint64_t destination,
	uint32_t value,
	uint32_t bytes)
{
	(void)pm4;

	/* Kept while there is room; the count goes on. */
	if (test_fill_count < TEST_FILLS_MAX) {
		test_fills[test_fill_count].offset = destination - TEST_IMAGE_VA;
		test_fills[test_fill_count].value = value;
		test_fills[test_fill_count].bytes = bytes;
	}
	test_fill_count++;
}

/* Runs the filled clears and the drawn ones. */
int
main(void)
{
	uint32_t index;

	/* Every quad's program is the empty one. */
	for (index = 0U; index < EXECUTE_QUAD_PROGRAMS; index++)
		test_execute.quad[index].compiled = &test_program;

	test_narrow();
	test_drawn();
	test_row_widths();

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every clear is as it should be. */
	printf("amdrdna clear ok\n");
	return 0;
}

/* Counts and prints a value that is not the expected one. */
static void
test_check(
	const char *name,
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	/* The value is the expected one. */
	if (actual == expected)
		return;

	/* Otherwise the check failed. */
	printf("FAIL %s: %s is 0x%llx, expected 0x%llx\n", name, what, (unsigned long long)actual, (unsigned long long)expected);
	test_failures++;
}

/* Runs a clear of every level and layer of an image into an empty buffer. */
static void
test_clear(
	const char *name,
	struct amdrdna_vk_image *image,
	const uint32_t *colour)
{
	static struct amdrdna_vk_object object;
	struct amdrdna_vk_record record;
	VkImageSubresourceRange range;
	int error;

	/* The record of vkCmdClearColorImage over the whole image. */
	object.payload = image;
	memset(&record, 0, sizeof(record));
	record.opcode = GPU_OP_CMD_CLEAR_COLOR_IMAGE;
	record.objects[0] = &object;
	record.object_count = 1U;
	memcpy(record.values, colour, 4U * sizeof(*colour));
	memset(&range, 0, sizeof(range));
	range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	range.levelCount = VK_REMAINING_MIP_LEVELS;
	range.layerCount = VK_REMAINING_ARRAY_LAYERS;
	record.regions = &range;
	record.region_count = 1U;

	/* An empty buffer and no table used. */
	test_execute.cpu = test_run;
	test_execute.va = TEST_RUN_VA;
	test_execute.tables = 0U;
	test_execute.quads = 0U;
	amdrdna_vk_pm4_start(&test_execute.pm4, test_words, EXECUTE_BUFFER_WORDS);
	memset(test_run, 0, sizeof(test_run));
	test_fill_count = 0U;

	/* The clear. */
	error = execute_clear_image(NULL, &test_execute, &test_state, &record);
	test_check(name, "error", (uint32_t)error, 0U);
}

/* Makes a linear colour image bound at the start of the test's memory: 3D when it has depth slices. */
static void
test_image(
	struct amdrdna_vk_image *image,
	uint32_t format,
	uint32_t texel_bytes,
	uint32_t width,
	uint32_t height,
	uint32_t levels,
	uint32_t slices)
{
	static struct amdrdna_vk_memory memory;
	static struct amdrdna_vk_object object;
	struct amdrdna_vk_image first;

	/* The memory the image is bound to. */
	memory.va = TEST_IMAGE_VA;
	memory.attached = true;
	object.payload = &memory;

	/* The image. */
	memset(image, 0, sizeof(*image));
	image->type = VK_IMAGE_TYPE_2D;
	image->format = format;
	image->texel_bytes = texel_bytes;
	image->width = width;
	image->height = height;
	image->levels = levels;
	image->slices = slices;
	image->samples = 1U;
	image->pitch = (width * texel_bytes + 255U) & ~255U;
	image->memory = &object;

	/* A slice's bytes: up to the end of level 0, which the chain ends with. */
	image->slice_bytes = (uint64_t)image->pitch * height;
	if (amdrdna_vk_image_level(image, 0U, &first) == 0)
		image->slice_bytes = first.offset + first.bytes;
}

/* Counts the tables of the run that hold a colour's four words. */
static uint32_t
test_colours_found(
	const uint32_t *colour)
{
	uint32_t found;
	uint32_t at;

	/* Every word-aligned place of the tables. */
	found = 0U;
	for (at = 0U; at + 16U <= test_execute.tables; at += 4U) {
		if (memcmp(test_run + EXECUTE_TABLES_AT + at, colour, 16U) == 0)
			found++;
	}

	/* Succeeded: the places. */
	return found;
}

/* Checks one recorded fill. */
static void
test_fill_is(
	const char *name,
	uint32_t index,
	uint64_t offset,
	uint32_t value,
	uint32_t bytes)
{
	/* A fill not written is a failure of its own. */
	if (index >= test_fill_count) {
		test_check(name, "a fill missing", index, test_fill_count);
		return;
	}

	test_check(name, "fill offset", test_fills[index].offset, offset);
	test_check(name, "fill value", test_fills[index].value, value);
	test_check(name, "fill bytes", test_fills[index].bytes, bytes);
}

/* R8 and R8G8: every level and slice filled with the colour's bytes, no quad. */
static void
test_narrow(void)
{
	/* 0.5, then 1.0 and 0.25; then -1.0 and a NaN; then 2.0 and -0.0. */
	static const uint32_t half[4] = { 0x3f000000U, 0U, 0U, 0U };
	static const uint32_t pair[4] = { 0x3f800000U, 0x3e800000U, 0U, 0U };
	static const uint32_t outside[4] = { 0xbf800000U, 0x7fc00000U, 0U, 0U };
	static const uint32_t over[4] = { 0x40000000U, 0x80000000U, 0U, 0U };
	struct amdrdna_vk_image image;

	/* 5x3, 2x1 and 1x1 of two layers, stored 5x3, 3x2 and 2x1: a slice is 256 + 512 + 768 bytes. */
	test_image(&image, VK_FORMAT_R8_UNORM, 1U, 5U, 3U, 3U, 2U);
	test_clear("R8", &image, half);
	test_check("R8", "fills", test_fill_count, 6U);
	test_check("R8", "quads", test_execute.quads, 0U);
	test_fill_is("R8", 0U, 768U, 0x80808080U, 768U);
	test_fill_is("R8", 1U, 1536U + 768U, 0x80808080U, 768U);
	test_fill_is("R8", 2U, 256U, 0x80808080U, 512U);
	test_fill_is("R8", 3U, 1536U + 256U, 0x80808080U, 512U);
	test_fill_is("R8", 4U, 0U, 0x80808080U, 256U);
	test_fill_is("R8", 5U, 1536U, 0x80808080U, 256U);

	/* A 3D image of 4x2x4 and 2x1x2: a slice of the chain is 256 + 512 bytes. */
	test_image(&image, VK_FORMAT_R8G8_UNORM, 2U, 4U, 2U, 2U, 4U);
	image.type = VK_IMAGE_TYPE_3D;
	test_clear("R8G8 3D", &image, pair);
	test_check("R8G8 3D", "fills", test_fill_count, 6U);
	test_fill_is("R8G8 3D", 0U, 256U, 0x40ff40ffU, 512U);
	test_fill_is("R8G8 3D", 3U, 3U * 768U + 256U, 0x40ff40ffU, 512U);
	test_fill_is("R8G8 3D", 4U, 0U, 0x40ff40ffU, 256U);
	test_fill_is("R8G8 3D", 5U, 768U, 0x40ff40ffU, 256U);

	/* Outside 0..1, a NaN and a negative zero; one texel wide. */
	test_image(&image, VK_FORMAT_R8G8_UNORM, 2U, 1U, 1U, 1U, 1U);
	test_clear("R8G8 outside", &image, outside);
	test_fill_is("R8G8 outside", 0U, 0U, 0U, 256U);
	test_clear("R8G8 over", &image, over);
	test_fill_is("R8G8 over", 0U, 0U, 0x00ff00ffU, 256U);
}

/* A level drawn into is as wide as its rows, when its picture is narrower than what is stored. */
static void
test_row_widths(void)
{
	struct amdrdna_vk_image image;
	struct amdrdna_vk_target target;
	int error;

	/* 129x129: level 1 is 64 wide but stored 65, on 512 bytes a row: 128 pixels. */
	test_image(&image, VK_FORMAT_R8G8B8A8_UNORM, 4U, 129U, 129U, 8U, 1U);
	error = execute_slice_target(&image, image.format, 1U, 0U, &target);
	test_check("129x129 level 1", "error", (uint32_t)error, 0U);
	test_check("129x129 level 1", "width", target.width, 128U);
	test_check("129x129 level 1", "height", target.height, 64U);
	error = execute_slice_target(&image, image.format, 0U, 0U, &target);
	test_check("129x129 level 0", "width", target.width, 129U);

	/* 256x256: the rows the widths give are the rows the levels have. */
	test_image(&image, VK_FORMAT_R8G8B8A8_UNORM, 4U, 256U, 256U, 9U, 1U);
	error = execute_slice_target(&image, image.format, 1U, 0U, &target);
	test_check("256x256 level 1", "width", target.width, 128U);
}

/* The drawn formats: a quad a level and slice, the colour's words unchanged in each quad's table, no fill. */
static void
test_drawn(void)
{
	/* Words a float would not keep: 2^24 + 1, all ones, the sign alone and a signalling NaN. */
	static const uint32_t integers[4] = { 0x01000001U, 0xffffffffU, 0x80000000U, 0x7f800001U };
	static const struct {
		const char *name;
		uint32_t format;
		uint32_t texel_bytes;
	} formats[] = {
		{ "R32_UINT", VK_FORMAT_R32_UINT, 4U },
		{ "R32G32B32A32_SINT", VK_FORMAT_R32G32B32A32_SINT, 16U },
		{ "R16G16B16A16_UINT", VK_FORMAT_R16G16B16A16_UINT, 8U },
		{ "R16_SFLOAT", VK_FORMAT_R16_SFLOAT, 2U },
		{ "R16G16_SFLOAT", VK_FORMAT_R16G16_SFLOAT, 4U }
	};
	struct amdrdna_vk_image image;
	uint32_t index;

	/* Three levels of two layers. */
	for (index = 0U; index < sizeof(formats) / sizeof(formats[0]); index++) {
		test_image(&image, formats[index].format, formats[index].texel_bytes, 5U, 3U, 3U, 2U);
		test_clear(formats[index].name, &image, integers);
		test_check(formats[index].name, "fills", test_fill_count, 0U);
		test_check(formats[index].name, "quads", test_execute.quads, 6U);
		test_check(formats[index].name, "colours", test_colours_found(integers), 6U);
	}

	/* A 3D image of depth 4 and two levels: four slices and two. */
	test_image(&image, VK_FORMAT_R16G16B16A16_SFLOAT, 8U, 4U, 4U, 2U, 4U);
	image.type = VK_IMAGE_TYPE_3D;
	test_clear("R16G16B16A16 3D", &image, integers);
	test_check("R16G16B16A16 3D", "quads", test_execute.quads, 6U);

	/* An image of four samples, one level of three layers. */
	test_image(&image, VK_FORMAT_R8G8B8A8_UNORM, 4U, 1U, 1U, 1U, 3U);
	image.samples = 4U;
	test_clear("R8G8B8A8 4 samples", &image, integers);
	test_check("R8G8B8A8 4 samples", "quads", test_execute.quads, 3U);
}
