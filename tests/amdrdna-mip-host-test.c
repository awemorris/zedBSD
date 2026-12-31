/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the amdrdna Vulkan executor's mipmaps: where each level of a
 * linear image lies and at what pitch, the levels an image descriptor reads,
 * and the levels of detail a created sampler keeps.
 *
 * The expected layouts are what Mesa 25.0.7's address library
 * (src/amd/addrlib, Addr2ComputeSurfaceInfo, ADDR_SW_LINEAR, a Navi10)
 * answers for these sizes, not the executor's code.  The expected descriptor
 * fields are SQ_IMG_RSRC_WORD3's BASE_LEVEL (15:12) and LAST_LEVEL (19:16)
 * and SQ_IMG_RSRC_WORD5's MAX_MIP (7:4) in src/amd/registers/gfx10-rsrc.json.
 *
 * Build and run:
 *   sh tests/amdrdna-mip-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>

#include "drivers/gpu/amdrdna/vk/vk-resource.c"
#include <kern/klog.h>

/* The GPU address of the test's image memory. */
#define TEST_IMAGE_VA		0x200000000ULL

/* The most levels of a test image. */
#define TEST_LEVELS_MAX		16U

/* One image and the layout the address library gives it: a slice's bytes, each level's offset and pitch from level 0. */
struct test_layout {
	const char *name;
	uint32_t format;
	uint32_t type;
	uint32_t width;
	uint32_t height;
	uint32_t levels;
	uint32_t slices;
	uint64_t slice_bytes;
	uint64_t offsets[TEST_LEVELS_MAX];
	uint32_t pitches[TEST_LEVELS_MAX];
};

static const struct test_layout test_layouts[] = {
	{ "256x256 RGBA8", VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, 256U, 256U, 9U, 1U, 360192U,
	  { 98048U, 32512U, 16128U, 7936U, 3840U, 1792U, 768U, 256U, 0U },
	  { 1024U, 512U, 256U, 256U, 256U, 256U, 256U, 256U, 256U } },
	{ "100x75 RGBA8", VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, 100U, 75U, 7U, 1U, 58112U,
	  { 19712U, 9984U, 5120U, 2560U, 1280U, 512U, 0U },
	  { 512U, 256U, 256U, 256U, 256U, 256U, 256U } },
	{ "129x129 RGBA8", VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, 129U, 129U, 8U, 1U, 150016U,
	  { 50944U, 17664U, 9216U, 4864U, 2560U, 1280U, 512U, 0U },
	  { 768U, 512U, 256U, 256U, 256U, 256U, 256U, 256U } },
	{ "1366x768 RGBA8", VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, 1366U, 768U, 11U, 1U, 5812224U,
	  { 1486848U, 405504U, 110592U, 36864U, 12288U, 6144U, 3072U, 1536U, 768U, 256U, 0U },
	  { 5632U, 2816U, 1536U, 768U, 512U, 256U, 256U, 256U, 256U, 256U, 256U } },
	{ "33x17 RGBA16F", VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_TYPE_2D, 33U, 17U, 6U, 1U, 13824U,
	  { 5120U, 2816U, 1536U, 768U, 256U, 0U },
	  { 512U, 256U, 256U, 256U, 256U, 256U } },
	{ "257x255 R8", VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, 257U, 255U, 9U, 1U, 195840U,
	  { 65280U, 32512U, 16128U, 7936U, 3840U, 1792U, 768U, 256U, 0U },
	  { 512U, 256U, 256U, 256U, 256U, 256U, 256U, 256U, 256U } },
	{ "17x9x4 RGBA32F", VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_TYPE_3D, 17U, 9U, 5U, 4U, 7424U,
	  { 2816U, 1536U, 768U, 256U, 0U },
	  { 512U, 256U, 256U, 256U, 256U } }
};

/* The checks that failed. */
static unsigned test_failures;

/* The sampler the create published. */
static struct amdrdna_vk_sampler *test_sampler_made;

/* The wire bytes of a command and how many are written. */
static uint8_t test_wire[256];
static size_t test_wire_bytes;

static void test_check(const char *name, const char *what, uint64_t actual, uint64_t expected);
static void test_image(struct amdrdna_vk_image *image, uint32_t format, uint32_t type, uint32_t width, uint32_t height, uint32_t levels, uint32_t slices);
static void test_layout(const struct test_layout *one);
static void test_level_sizes(void);
static void test_descriptors(void);
static void test_sampler_create(void);
static void test_word(uint32_t word);
static void test_long(uint64_t value);

/* The executor's log, allocations and object publishing, which the test stands in for. */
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

void *
kern_calloc(
	size_t count,
	size_t bytes)
{
	/* The host's allocator. */
	return calloc(count, bytes);
}

uint64_t
amdrdna_vk_create_tail(
	struct i915_wire_reader *reader)
{
	/* The allocator, the output's presence and the identity. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	return drv_i915_wire_read_u64(reader);
}

void
amdrdna_vk_create_reply(
	struct amdrdna_vk_session *session,
	struct i915_wire_writer *reply,
	enum i915_vk_object_kind kind,
	uint64_t identity,
	void *payload,
	int (*destroy)(struct amdrdna_vk_session *, void *),
	int error)
{
	(void)session;
	(void)reply;
	(void)kind;
	(void)identity;
	(void)destroy;
	(void)error;

	/* The create's payload, kept for the test. */
	test_sampler_made = payload;
}

int
amdrdna_vk_free_payload(
	struct amdrdna_vk_session *session,
	void *payload)
{
	(void)session;

	/* The payload alone. */
	free(payload);
	return 0;
}

/* Runs every layout, the levels' picture sizes, the descriptors and a sampler's create. */
int
main(void)
{
	size_t index;

	/* The layouts. */
	for (index = 0U; index < sizeof(test_layouts) / sizeof(test_layouts[0]); index++)
		test_layout(&test_layouts[index]);
	test_level_sizes();
	test_descriptors();
	test_sampler_create();

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every check holds. */
	printf("amdrdna mip ok\n");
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
	printf("FAIL %s: %s is %llu, expected %llu\n", name, what, (unsigned long long)actual, (unsigned long long)expected);
	test_failures++;
}

/* Makes a colour image bound at the start of the test's memory and lays it out. */
static void
test_image(
	struct amdrdna_vk_image *image,
	uint32_t format,
	uint32_t type,
	uint32_t width,
	uint32_t height,
	uint32_t levels,
	uint32_t slices)
{
	static struct amdrdna_vk_memory memory;
	static struct amdrdna_vk_object object;

	/* The memory the image is bound to. */
	memory.va = TEST_IMAGE_VA;
	memory.attached = true;
	object.payload = &memory;

	/* The image. */
	memset(image, 0, sizeof(*image));
	image->type = type;
	image->format = format;
	image->width = width;
	image->height = height;
	image->levels = levels;
	image->slices = slices;
	image->samples = 1U;
	resource_lay_out(image);
	image->memory = &object;
}

/* Checks a slice's bytes and each level's offset and pitch. */
static void
test_layout(
	const struct test_layout *one)
{
	struct amdrdna_vk_image image;
	struct amdrdna_vk_image part;
	char what[32];
	uint32_t level;
	int error;

	/* The image. */
	test_image(&image, one->format, one->type, one->width, one->height, one->levels, one->slices);
	test_check(one->name, "slice bytes", image.slice_bytes, one->slice_bytes);

	/* Each level. */
	for (level = 0U; level < one->levels; level++) {
		error = amdrdna_vk_image_level(&image, level, &part);
		test_check(one->name, "level error", (uint32_t)error, 0U);
		snprintf(what, sizeof(what), "level %u offset", level);
		test_check(one->name, what, part.offset, one->offsets[level]);
		snprintf(what, sizeof(what), "level %u pitch", level);
		test_check(one->name, what, part.pitch, one->pitches[level]);
	}
}

/* Checks that a level's picture keeps its sides rounded down. */
static void
test_level_sizes(void)
{
	struct amdrdna_vk_image image;
	struct amdrdna_vk_image part;

	/* 129x129: level 1 is 64x64, though stored 65 wide and tall. */
	test_image(&image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, 129U, 129U, 8U, 1U);
	(void)amdrdna_vk_image_level(&image, 1U, &part);
	test_check("129x129 level 1", "width", part.width, 64U);
	test_check("129x129 level 1", "height", part.height, 64U);
	test_check("129x129 level 1", "bytes", part.bytes, 512U * 65U);
}

/* Checks the levels and the address of a combined image sampler's image descriptor. */
static void
test_descriptors(void)
{
	static struct amdrdna_vk_object image_object;
	static struct amdrdna_vk_object view_object;
	struct amdrdna_vk_descriptor_slot slot;
	struct amdrdna_vk_image image;
	struct amdrdna_vk_view view;
	uint32_t words[AMDRDNA_IMAGE_WORDS];
	uint32_t sampler_words[AMDRDNA_SAMPLER_WORDS];
	uint32_t component;
	int error;

	/* 256x256 of 9 levels, a view of levels 2 to 4. */
	test_image(&image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, 256U, 256U, 9U, 2U);
	image_object.payload = &image;
	memset(&view, 0, sizeof(view));
	view.image = &image_object;
	view.type = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_R8G8B8A8_UNORM;
	view.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	for (component = 0U; component < 4U; component++)
		view.swizzle[component] = VK_COMPONENT_SWIZZLE_R + component;
	view.base_level = 2U;
	view.level_count = 3U;
	view.layer_count = 1U;
	view_object.payload = &view;
	memset(&slot, 0, sizeof(slot));
	slot.view = &view_object;
	error = amdrdna_vk_texture_descriptors(&slot, words, sampler_words);
	test_check("levels 2..4", "error", (uint32_t)error, 0U);
	test_check("levels 2..4", "BASE_LEVEL", (words[3] >> 12) & 0xfU, 2U);
	test_check("levels 2..4", "LAST_LEVEL", (words[3] >> 16) & 0xfU, 4U);
	test_check("levels 2..4", "MAX_MIP", (words[5] >> 4) & 0xfU, 8U);
	test_check("levels 2..4", "width", (((words[2] & 0xfffU) << 2) | (words[1] >> 30)) + 1U, 256U);
	test_check("levels 2..4", "height", ((words[2] >> 14) & 0x3fffU) + 1U, 256U);
	test_check("levels 2..4", "address", words[0], (uint32_t)(TEST_IMAGE_VA >> 8));

	/* The second layer of a 2D array view: a slice of every level further on. */
	view.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	view.base_layer = 1U;
	error = amdrdna_vk_texture_descriptors(&slot, words, sampler_words);
	test_check("layer 1", "error", (uint32_t)error, 0U);
	test_check("layer 1", "address", words[0], (uint32_t)((TEST_IMAGE_VA + 360192U) >> 8));

	/* An image of one level reads level 0 alone. */
	test_image(&image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, 256U, 256U, 1U, 1U);
	view.type = VK_IMAGE_VIEW_TYPE_2D;
	view.base_level = 0U;
	view.level_count = 1U;
	view.base_layer = 0U;
	error = amdrdna_vk_texture_descriptors(&slot, words, sampler_words);
	test_check("one level", "error", (uint32_t)error, 0U);
	test_check("one level", "BASE_LEVEL and LAST_LEVEL", (words[3] >> 12) & 0xffU, 0U);
	test_check("one level", "MAX_MIP", (words[5] >> 4) & 0xfU, 0U);
}

/* Creates a sampler through vkCreateSampler's wire and checks the levels of detail it keeps. */
static void
test_sampler_create(void)
{
	static struct amdrdna_vk_session session;
	struct i915_wire_reader reader;
	struct i915_wire_writer reply;
	int error;

	/* [device][present][sType][chain][flags], filters, modes, bias, anisotropy, compare, lod range, border, unnormalized. */
	test_wire_bytes = 0U;
	test_long(1U);
	test_long(1U);
	test_word(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
	test_long(0U);
	test_word(0U);
	test_word(VK_FILTER_LINEAR);
	test_word(VK_FILTER_LINEAR);
	test_word(VK_SAMPLER_MIPMAP_MODE_LINEAR);
	test_word(VK_SAMPLER_ADDRESS_MODE_REPEAT);
	test_word(VK_SAMPLER_ADDRESS_MODE_REPEAT);
	test_word(VK_SAMPLER_ADDRESS_MODE_REPEAT);
	test_word(0xbfc00000U);		/* mipLodBias -1.5 */
	test_word(0U);
	test_word(0x3f800000U);		/* maxAnisotropy 1 */
	test_word(0U);
	test_word(0U);
	test_word(0x3fc00000U);		/* minLod 1.5 */
	test_word(0x447a0000U);		/* maxLod 1000 */
	test_word(0U);
	test_word(0U);
	test_long(0U);
	test_long(1U);
	test_long(7U);
	memset(&reader, 0, sizeof(reader));
	reader.base = test_wire;
	reader.size = test_wire_bytes;
	memset(&reply, 0, sizeof(reply));
	error = resource_create_sampler(&session, &reader, &reply);
	test_check("create", "error", (uint32_t)error, 0U);
	if (test_sampler_made == NULL) {
		test_check("create", "a sampler made", 0U, 1U);
		return;
	}

	test_check("create", "min_lod", test_sampler_made->min_lod, 0x3fc00000U);
	test_check("create", "max_lod", test_sampler_made->max_lod, 0x447a0000U);
	test_check("create", "lod_bias", test_sampler_made->lod_bias, 0xbfc00000U);

	/* The sampler is the test's to free. */
	free(test_sampler_made);
}

/* Appends a little-endian word to the wire. */
static void
test_word(
	uint32_t word)
{
	test_wire[test_wire_bytes++] = (uint8_t)word;
	test_wire[test_wire_bytes++] = (uint8_t)(word >> 8);
	test_wire[test_wire_bytes++] = (uint8_t)(word >> 16);
	test_wire[test_wire_bytes++] = (uint8_t)(word >> 24);
}

/* Appends a 64-bit value to the wire, the low word first. */
static void
test_long(
	uint64_t value)
{
	test_word((uint32_t)value);
	test_word((uint32_t)(value >> 32));
}
