/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The texture checks of vkcompute (-x), included by main.c after
 * graphics.inc.
 *
 * Each check samples or fetches from an image in a compute shader (the
 * shaders are in textures/), writes a word for every read into a storage
 * buffer, and compares every word with what C computes:
 *
 *   x-fetch          texelFetch of every texel of three levels
 *   x-lod            textureLod at texel centres with a nearest sampler,
 *                    and textureLodOffset, clamped at the edges
 *   x-linear         a linear sampler at the middle of four texels (within
 *                    1 in each channel)
 *   x-grad           textureGrad with gradients that choose level 1
 *   x-gather         textureGather of each component
 *   x-shadow         a depth compare of a depth image, sampled and gathered
 *   x-array          a three-layer array, sampled and fetched
 *   x-cube           a cube in six directions, at four places of each face
 *   x-volume         a volume, fetched and sampled at texel centres
 *   x-integer        an R32_UINT image through a usampler2D
 *   x-size           textureSize and textureQueryLevels
 *   x-sixteen        sixteen combined samplers, each of one layer of an
 *                    image, read past the edge with clamp or repeat
 *   x-store-read     a dispatch writes a storage image and the next one
 *                    fetches it, three times over
 *   x-compute-draw   a draw fetches an image, a dispatch rewrites it, and a
 *                    second draw fetches it again
 *   x-draw-read      a dispatch reads a colour target after its render pass,
 *                    then after a second pass of another colour
 *
 * The image's texels are tex_texel(): level m of a 16 x 16 image is 16 >> m
 * wide, and the texel at (x, y) of layer l is R = 16x + m, G = 16y + l,
 * B = (7x + 13y + 31m + 61l) & 255, A = 255 - B.  Each check records
 * everything it does in one command buffer and submits it once, so that the
 * device's end-of-submission flushes cannot hide a missing one.
 *
 * Each check prints one line, PASS or FAIL with the first wrong word, or
 * UNSUPPORTED when the driver refused its pipeline; then the run prints its
 * verdict.  With -n one expected word of each check is made wrong on
 * purpose, so every check must FAIL.
 *
 * The file is part of main.c's translation unit: it uses that file's device
 * and its comparison of words, and graphics.inc's buffers, images and draws.
 */

#include "texture-shaders.h"

/* The side of the sampled image, and its mip levels. */
#define TEX_SIDE		16U
#define TEX_LEVELS		3U

/* The combined samplers and layers of x-sixteen. */
#define TEX_SIXTEEN		16U

/* The rounds of x-store-read, each a dispatch that writes and one that reads. */
#define TEX_ROUNDS		3U

/* The pixels of one of the draw checks' 64 x 64 targets. */
#define TEX_TARGET_PIXELS	(GFX_SIDE * GFX_SIDE)

/* The colours x-draw-read draws with, one before each of its two reads. */
#define TEX_FIRST_COLOR		0x1234abcdU
#define TEX_SECOND_COLOR	0xfedc4321U

/* The stages whose push constants the checks set: the dispatches' round and push.frag's colour. */
#define TEX_PUSH_STAGES		(VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)

/* The images of a check's usage: copied into and sampled, written and sampled, or all three. */
#define TEX_SAMPLED		(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
#define TEX_STORED		(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT)
#define TEX_REWRITTEN		(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)

/* The shaders and their sizes, as a check names them. */
#define TEX_SHADER(name)	vkcompute_texture_##name, sizeof(vkcompute_texture_##name)

/* One image a check samples: its shape, and whether its texels are the pattern's (a width of 0: none). */
struct tex_image {
	VkImageViewType view_type;
	VkFormat format;
	uint32_t width;
	uint32_t height;
	uint32_t depth;
	uint32_t levels;
	uint32_t layers;
	VkImageUsageFlags usage;
};

/*
 * The objects of one check's run, destroyed by tex_destroy() however far the
 * run got.  gfx holds the render pass, pipeline and vertices of the checks
 * that draw, and the name of the call that failed.
 */
struct tex_objects {
	VkImage image;
	VkDeviceMemory image_memory;
	VkImageView views[TEX_SIXTEEN];
	VkSampler samplers[2];
	VkBuffer staging;
	VkDeviceMemory staging_memory;
	VkBuffer result;
	VkDeviceMemory result_memory;
	uint32_t *words;
	VkShaderModule modules[2];
	VkDescriptorSetLayout set_layouts[2];
	uint32_t set_count;
	VkPipelineLayout pipeline_layout;
	VkPipeline pipelines[2];
	VkDescriptorPool pool;
	VkDescriptorSet sets[2];
	VkCommandPool command_pool;
	VkCommandBuffer command;
	VkFence fence;
	VkImage targets[2];
	VkDeviceMemory target_memories[2];
	VkImageView target_views[2];
	VkFramebuffer framebuffers[2];
	struct gfx_objects gfx;

	/* Nonzero when the driver refused a pipeline, which is the driver's UNSUPPORTED. */
	int refused;
};

/*
 * One check: its shader (a second one for the checks of two dispatches or a
 * draw), its image, its sampler, the words it writes, and the reference.  A
 * NULL record copies the image in, dispatches once and reads the words back.
 */
struct tex_test {
	const char *name;
	const uint32_t *code;
	size_t code_size;
	const uint32_t *second_code;
	size_t second_size;
	struct tex_image image;
	VkFilter filter;
	VkSamplerAddressMode address;
	int compare;
	uint32_t textures;
	uint32_t groups[3];
	uint32_t words;
	VkResult (*record)(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects);
	void (*check)(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
};

static VkResult tex_record_store_read(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects);
static VkResult tex_record_compute_draw(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects);
static VkResult tex_record_draw_read(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects);
static void tex_check_fetch(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_lod(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_linear(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_grad(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_gather(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_shadow(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_array(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_cube(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_volume(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_integer(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_size(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_sixteen(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_store_read(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_compute_draw(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);
static void tex_check_draw_read(struct oracle_check *check, const struct tex_test *test, const uint32_t *words);

/* The texture checks, in the order they run.  The table is constant for the life of the program. */
static const struct tex_test tex_tests[] = {
	{
		"x-fetch", TEX_SHADER(fetch), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, TEX_LEVELS, 1U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 6U, 1U, 1U }, 336U, NULL, tex_check_fetch
	},
	{
		"x-lod", TEX_SHADER(lod), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, TEX_LEVELS, 1U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 11U, 1U, 1U }, 672U, NULL, tex_check_lod
	},
	{
		"x-linear", TEX_SHADER(linear), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, TEX_LEVELS, 1U, TEX_SAMPLED },
		VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 4U, 1U, 1U }, 225U, NULL, tex_check_linear
	},
	{
		"x-grad", TEX_SHADER(grad), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, TEX_LEVELS, 1U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 1U, 1U, 1U }, 64U, NULL, tex_check_grad
	},
	{
		"x-gather", TEX_SHADER(gather), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, TEX_LEVELS, 1U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 15U, 1U, 1U }, 900U, NULL, tex_check_gather
	},
	{
		"x-shadow", TEX_SHADER(shadow), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_D32_SFLOAT, TEX_SIDE, TEX_SIDE, 1U, 1U, 1U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1, 0U,
		{ 24U, 1U, 1U }, 1536U, NULL, tex_check_shadow
	},
	{
		"x-array", TEX_SHADER(array), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, TEX_LEVELS, 3U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 32U, 1U, 1U }, 2016U, NULL, tex_check_array
	},
	{
		"x-cube", TEX_SHADER(cube), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_CUBE, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, 1U, 6U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 1U, 1U, 1U }, 24U, NULL, tex_check_cube
	},
	{
		"x-volume", TEX_SHADER(volume), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, 8U, 8U, 4U, 1U, 1U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 8U, 1U, 1U }, 512U, NULL, tex_check_volume
	},
	{
		"x-integer", TEX_SHADER(integer), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R32_UINT, TEX_SIDE, TEX_SIDE, 1U, 1U, 1U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 4U, 1U, 1U }, 256U, NULL, tex_check_integer
	},
	{
		"x-size", TEX_SHADER(size), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, TEX_LEVELS, 3U, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 1U, 1U, 1U }, 7U, NULL, tex_check_size
	},
	{
		"x-sixteen", TEX_SHADER(sixteen), NULL, 0U,
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, 1U, TEX_SIXTEEN, TEX_SAMPLED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, TEX_SIXTEEN,
		{ 4U, 1U, 1U }, 256U, NULL, tex_check_sixteen
	},
	{
		"x-store-read", TEX_SHADER(store_write), TEX_SHADER(store_read),
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, 1U, 1U, TEX_STORED },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 2U, 2U, 1U }, TEX_ROUNDS * 256U, tex_record_store_read, tex_check_store_read
	},
	{
		"x-compute-draw", TEX_SHADER(draw_write), TEX_SHADER(copy_frag),
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, TEX_SIDE, TEX_SIDE, 1U, 1U, 1U, TEX_REWRITTEN },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 2U, 2U, 1U }, 2U * TEX_TARGET_PIXELS, tex_record_compute_draw, tex_check_compute_draw
	},
	{
		"x-draw-read", TEX_SHADER(draw_read), GFX_SHADER(push_frag),
		{ VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_UNDEFINED, 0U, 0U, 0U, 0U, 0U, 0U },
		VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, 0U,
		{ 64U, 1U, 1U }, 2U * TEX_TARGET_PIXELS, tex_record_draw_read, tex_check_draw_read
	}
};

/* The number of texture checks. */
#define TEX_TEST_COUNT	(sizeof(tex_tests) / sizeof(tex_tests[0]))

static int tex_main(int argc, char **argv);
static enum oracle_outcome tex_run_test(struct vkcompute *run, const struct tex_test *test, int corrupt, int *lost);
static VkResult tex_create_resources(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects);
static VkResult tex_create_image(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects);
static VkResult tex_create_sampler(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects, VkSamplerAddressMode address, VkSampler *sampler);
static VkResult tex_create_layout(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects);
static void tex_write_sampled(struct vkcompute *run, struct tex_objects *objects, VkImageView view, VkImageLayout layout);
static VkResult tex_compute_pipeline(struct vkcompute *run, struct tex_objects *objects, uint32_t index, const uint32_t *code, size_t code_size);
static VkResult tex_begin(struct vkcompute *run, struct tex_objects *objects);
static VkResult tex_submit(struct vkcompute *run, struct tex_objects *objects);
static void tex_barrier(struct tex_objects *objects, const struct tex_test *test, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags source_stage, VkAccessFlags source_access, VkPipelineStageFlags destination_stage, VkAccessFlags destination_access);
static void tex_memory_barrier(struct tex_objects *objects, VkPipelineStageFlags source_stage, VkAccessFlags source_access, VkPipelineStageFlags destination_stage, VkAccessFlags destination_access);
static void tex_record_upload(const struct tex_test *test, struct tex_objects *objects, VkImageLayout layout, VkPipelineStageFlags stage);
static void tex_bind_compute(struct tex_objects *objects, uint32_t index);
static VkResult tex_record_default(const struct tex_test *test, struct tex_objects *objects);
static VkResult tex_prepare_draw(struct vkcompute *run, const struct tex_test *test, struct tex_objects *objects, uint32_t count, VkImageUsageFlags usage, VkImageLayout final);
static void tex_record_draw(struct tex_objects *objects, uint32_t target, uint32_t round, uint32_t color);
static void tex_destroy(struct vkcompute *run, struct tex_objects *objects);
static VkImageLayout tex_sampled_layout(const struct tex_test *test);
static VkImageAspectFlags tex_aspect(VkFormat format);
static uint32_t tex_texel(uint32_t x, uint32_t y, uint32_t level, uint32_t layer);
static uint32_t tex_integer(uint32_t x, uint32_t y);
static uint32_t tex_expected_level_texel(uint32_t index, int32_t offset_x, int32_t offset_y);

/*
 * Runs the texture checks: every one, or the ones named after -x; -n is the
 * negative control.  Returns 0 when every check run passed.
 */
static int
tex_main(
	int argc,
	char **argv)
{
	struct vkcompute run;
	VkQueueFamilyProperties families[8];
	const struct tex_test *test;
	enum oracle_outcome outcome;
	uint32_t count;
	uint32_t index;
	uint32_t selected;
	uint32_t passed;
	VkResult status;
	int corrupt;
	int named;
	int chosen;
	int lost;
	int different;
	int arg;

	/* Reads the options after -x: -n, and the names of the checks to run. */
	corrupt = 0;
	named = 0;
	for (arg = 2; arg < argc; arg++) {
		different = strcmp(argv[arg], "-n");
		if (different == 0) {
			corrupt = 1;
			continue;
		}
		named = 1;
	}

	/* Opens the instance and the device; with none, no check can run. */
	memset(&run, 0, sizeof(run));
	status = vkcompute_open_device(&run);
	if (status != VK_SUCCESS) {
		printf("vkcompute: no Vulkan device (%s %d)\n", run.failed_call, (int)status);
		vkcompute_destroy(&run);
		return 1;
	}

	/* The queue the device was opened with must draw, which two checks need. */
	count = sizeof(families) / sizeof(families[0]);
	vkGetPhysicalDeviceQueueFamilyProperties(run.physical, &count, families);
	if (run.family >= count || (families[run.family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
		printf("vkcompute: %s: textures FAIL, the compute queue family %u does not draw\n", run.name, run.family);
		vkcompute_destroy(&run);
		return 1;
	}

	/* Says that every failure to come is meant, under the negative control. */
	if (corrupt != 0)
		printf("vkcompute: %s: negative control: every texture check must FAIL\n", run.name);

	/* Runs each selected check once, in the table's order. */
	lost = 0;
	selected = 0U;
	passed = 0U;
	for (index = 0U; index < TEX_TEST_COUNT; index++) {
		test = &tex_tests[index];

		/* Skips a check the names leave out. */
		chosen = 1;
		if (named != 0) {
			chosen = 0;
			for (arg = 2; arg < argc; arg++) {
				different = strcmp(argv[arg], test->name);
				if (different == 0)
					chosen = 1;
			}
		}
		if (chosen == 0)
			continue;
		selected++;

		/* Counts what a lost or hung device leaves without running. */
		if (lost != 0) {
			printf("vkcompute: %s: FAIL, not run (the device stopped answering)\n", test->name);
			continue;
		}

		/* Runs the check, which prints its own line. */
		outcome = tex_run_test(&run, test, corrupt, &lost);
		if (outcome == ORACLE_PASS)
			passed++;
	}

	/* Prints the verdict: PASS needs every selected check to pass, and at least one to be selected. */
	if (selected != 0U && passed == selected) {
		printf("vkcompute: %s: textures PASS, %u/%u\n", run.name, passed, selected);
	} else {
		printf("vkcompute: %s: textures FAIL, %u/%u\n", run.name, passed, selected);
	}

	/* Leaves a hung device to the process exit: waiting for it to go idle could block for ever. */
	if (lost == 0)
		vkcompute_destroy(&run);

	/* Reports anything but every check passing as a failure. */
	if (selected == 0U || passed != selected)
		return 1;

	/* Succeeded: every selected texture check passed. */
	return 0;
}

/* Runs one texture check and prints its line; sets *lost when the device stopped answering. */
static enum oracle_outcome
tex_run_test(
	struct vkcompute *run,
	const struct tex_test *test,
	int corrupt,
	int *lost)
{
	struct tex_objects objects;
	struct oracle_check check;
	uint32_t index;
	VkResult status;

	/* Starts with no objects, so the teardown can run from any point. */
	memset(&objects, 0, sizeof(objects));

	/* Makes the buffers, the image and the samplers, then the layouts and the descriptor sets. */
	status = tex_create_resources(run, test, &objects);
	if (status == VK_SUCCESS)
		status = tex_create_layout(run, test, &objects);
	if (status != VK_SUCCESS) {
		printf("vkcompute: %s: FAIL, %s %d\n", test->name, objects.gfx.failed_call, (int)status);
		tex_destroy(run, &objects);
		return ORACLE_FAIL;
	}

	/* Makes the check's compute pipeline; a refused one is the driver's UNSUPPORTED. */
	status = tex_compute_pipeline(run, &objects, 0U, test->code, test->code_size);
	if (status != VK_SUCCESS) {
		printf("vkcompute: %s: UNSUPPORTED, %s %d\n", test->name, objects.gfx.failed_call, (int)status);
		tex_destroy(run, &objects);
		return ORACLE_UNSUPPORTED;
	}

	/* Records everything the check does into one command buffer. */
	status = tex_begin(run, &objects);
	if (status == VK_SUCCESS) {
		if (test->record != NULL) {
			status = test->record(run, test, &objects);
		} else {
			status = tex_record_default(test, &objects);
		}
	}
	if (status != VK_SUCCESS && objects.refused != 0) {
		printf("vkcompute: %s: UNSUPPORTED, %s %d\n", test->name, objects.gfx.failed_call, (int)status);
		tex_destroy(run, &objects);
		return ORACLE_UNSUPPORTED;
	}

	/* Submits it once and waits; VK_TIMEOUT means the device hung. */
	if (status == VK_SUCCESS)
		status = tex_submit(run, &objects);
	if (status != VK_SUCCESS) {
		printf("vkcompute: %s: FAIL, %s %d\n", test->name, objects.gfx.failed_call, (int)status);
		if (status == VK_TIMEOUT || status == VK_ERROR_DEVICE_LOST) {
			*lost = 1;
			return ORACLE_FAIL;
		}
		tex_destroy(run, &objects);
		return ORACLE_FAIL;
	}

	/* Compares the words with the reference, and finds writes past the end of the buffer. */
	memset(&check, 0, sizeof(check));
	check.corrupt = corrupt;
	test->check(&check, test, objects.words);
	for (index = test->words; index < test->words + ORACLE_MARGIN_WORDS; index++)
		oracle_expect(&check, 0U, index, objects.words[index], ORACLE_SENTINEL);
	tex_destroy(run, &objects);

	/* Prints the first wrong word of a failed check. */
	if (check.bad != 0U || check.compared == 0U) {
		printf("vkcompute: %s: FAIL, %u/%u words (buffer %u word %u: 0x%08x, expected 0x%08x)\n",
		       test->name,
		       check.compared - check.bad,
		       check.compared,
		       check.first_buffer,
		       check.first_index,
		       check.first_got,
		       check.first_expected);
		return ORACLE_FAIL;
	}

	/* Succeeded: every word holds what the reference computes. */
	printf("vkcompute: %s: PASS, %u/%u words\n", test->name, check.compared, check.compared);
	return ORACLE_PASS;
}

/* Makes the result buffer filled with the sentinel, the image the check samples, and its samplers. */
static VkResult
tex_create_resources(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects)
{
	uint32_t word;
	VkResult status;
	void *mapped;

	/* Makes the storage buffer the shaders write and the copies fill, with a margin after the check's words. */
	status = gfx_host_buffer(run, &objects->gfx, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
				 (VkDeviceSize)(test->words + ORACLE_MARGIN_WORDS) * 4U,
				 &objects->result, &objects->result_memory, &mapped);
	if (status != VK_SUCCESS)
		return status;
	objects->words = mapped;
	for (word = 0U; word < test->words + ORACLE_MARGIN_WORDS; word++)
		objects->words[word] = ORACLE_SENTINEL;

	/* Makes the image and its views, for a check that has one. */
	if (test->image.width != 0U) {
		status = tex_create_image(run, test, objects);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Makes the check's sampler, and a repeating one beside it for x-sixteen. */
	status = tex_create_sampler(run, test, objects, test->address, &objects->samplers[0]);
	if (status != VK_SUCCESS)
		return status;
	if (test->textures != 0U) {
		status = tex_create_sampler(run, test, objects, VK_SAMPLER_ADDRESS_MODE_REPEAT, &objects->samplers[1]);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Succeeded: the resources are made. */
	return VK_SUCCESS;
}

/*
 * Makes the image in device memory, its views (one for all of it, or one per
 * layer for x-sixteen) and the host buffer holding the pattern of its texels
 * that a copy puts into it.
 */
static VkResult
tex_create_image(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects)
{
	const struct tex_image *image;
	VkImageCreateInfo image_info;
	VkImageViewCreateInfo view_info;
	uint32_t *texels;
	uint32_t level;
	uint32_t layer;
	uint32_t slice;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t depth;
	uint32_t total;
	uint32_t offset;
	uint32_t views;
	uint32_t view;
	VkResult status;
	void *mapped;

	/* Creates the image, a cube-compatible one for a cube. */
	image = &test->image;
	memset(&image_info, 0, sizeof(image_info));
	image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image_info.imageType = VK_IMAGE_TYPE_2D;
	if (image->view_type == VK_IMAGE_VIEW_TYPE_3D)
		image_info.imageType = VK_IMAGE_TYPE_3D;
	if (image->view_type == VK_IMAGE_VIEW_TYPE_CUBE)
		image_info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	image_info.format = image->format;
	image_info.extent.width = image->width;
	image_info.extent.height = image->height;
	image_info.extent.depth = image->depth;
	image_info.mipLevels = image->levels;
	image_info.arrayLayers = image->layers;
	image_info.samples = VK_SAMPLE_COUNT_1_BIT;
	image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
	image_info.usage = image->usage;
	image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	status = gfx_device_image(run, &objects->gfx, &image_info, &objects->image, &objects->image_memory);
	if (status != VK_SUCCESS)
		return status;

	/* Makes a view of each layer for x-sixteen, else one view of the whole image. */
	views = 1U;
	if (test->textures != 0U)
		views = test->textures;
	for (view = 0U; view < views; view++) {
		memset(&view_info, 0, sizeof(view_info));
		view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view_info.image = objects->image;
		view_info.viewType = image->view_type;
		view_info.format = image->format;
		view_info.subresourceRange.aspectMask = tex_aspect(image->format);
		view_info.subresourceRange.levelCount = image->levels;
		view_info.subresourceRange.baseArrayLayer = view;
		view_info.subresourceRange.layerCount = image->layers;
		if (test->textures != 0U)
			view_info.subresourceRange.layerCount = 1U;
		objects->gfx.failed_call = "vkCreateImageView";
		status = vkCreateImageView(run->device, &view_info, NULL, &objects->views[view]);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Only an image a copy fills, and no depth image (which is cleared), needs texels of its own. */
	if ((image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0U || image->format == VK_FORMAT_D32_SFLOAT)
		return VK_SUCCESS;

	/* Counts the texels of every level and layer. */
	total = 0U;
	for (level = 0U; level < image->levels; level++) {
		width = image->width >> level;
		height = image->height >> level;
		depth = image->depth >> level;
		if (depth == 0U)
			depth = 1U;
		total += width * height * depth * image->layers;
	}

	/* Makes the host buffer the texels are copied from, level after level and layer after layer. */
	status = gfx_host_buffer(run, &objects->gfx, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, (VkDeviceSize)total * 4U,
				 &objects->staging, &objects->staging_memory, &mapped);
	if (status != VK_SUCCESS)
		return status;
	texels = mapped;
	offset = 0U;
	for (level = 0U; level < image->levels; level++) {
		width = image->width >> level;
		height = image->height >> level;
		depth = image->depth >> level;
		if (depth == 0U)
			depth = 1U;

		/* A volume's slices take the place of layers in the pattern. */
		for (layer = 0U; layer < image->layers; layer++) {
			for (slice = 0U; slice < depth; slice++) {
				for (y = 0U; y < height; y++) {
					for (x = 0U; x < width; x++) {
						if (image->format == VK_FORMAT_R32_UINT) {
							texels[offset] = tex_integer(x, y);
						} else {
							texels[offset] = tex_texel(x, y, level, layer + slice);
						}
						offset++;
					}
				}
			}
		}
	}

	/* Succeeded: the image, its views and its texels. */
	return VK_SUCCESS;
}

/* Makes a sampler of the check's filter and compare, with one address mode on every axis and every level open. */
static VkResult
tex_create_sampler(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects,
	VkSamplerAddressMode address,
	VkSampler *sampler)
{
	VkSamplerCreateInfo sampler_info;
	VkResult status;

	/* Creates the sampler; a compare sampler compares LESS. */
	memset(&sampler_info, 0, sizeof(sampler_info));
	sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler_info.magFilter = test->filter;
	sampler_info.minFilter = test->filter;
	sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler_info.addressModeU = address;
	sampler_info.addressModeV = address;
	sampler_info.addressModeW = address;
	sampler_info.maxLod = VK_LOD_CLAMP_NONE;
	if (test->compare != 0) {
		sampler_info.compareEnable = VK_TRUE;
		sampler_info.compareOp = VK_COMPARE_OP_LESS;
	}
	objects->gfx.failed_call = "vkCreateSampler";
	status = vkCreateSampler(run->device, &sampler_info, NULL, sampler);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the sampler is made. */
	return VK_SUCCESS;
}

/*
 * Makes the layouts (set 0: the result buffer, the sampled image and the
 * storage image; set 1: x-sixteen's samplers), the pool and the sets, and
 * points them at the resources.
 */
static VkResult
tex_create_layout(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects)
{
	VkDescriptorSetLayoutBinding bindings[TEX_SIXTEEN];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkPushConstantRange push_range;
	VkPipelineLayoutCreateInfo layout_info;
	VkDescriptorPoolSize pool_sizes[3];
	VkDescriptorPoolCreateInfo pool_info;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorBufferInfo buffer_info;
	VkDescriptorImageInfo storage_info;
	VkDescriptorImageInfo infos[TEX_SIXTEEN];
	VkWriteDescriptorSet writes[TEX_SIXTEEN];
	uint32_t index;
	VkResult status;

	/* Lays out set 0, seen by the dispatches and by the draws. */
	memset(bindings, 0, sizeof(bindings));
	for (index = 0U; index < 3U; index++) {
		bindings[index].binding = index;
		bindings[index].descriptorCount = 1U;
		bindings[index].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 3U;
	set_info.pBindings = bindings;
	objects->gfx.failed_call = "vkCreateDescriptorSetLayout";
	status = vkCreateDescriptorSetLayout(run->device, &set_info, NULL, &objects->set_layouts[0]);
	if (status != VK_SUCCESS)
		return status;
	objects->set_count = 1U;

	/* Lays out set 1 for x-sixteen, a combined sampler a binding. */
	if (test->textures != 0U) {
		memset(bindings, 0, sizeof(bindings));
		for (index = 0U; index < test->textures; index++) {
			bindings[index].binding = index;
			bindings[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			bindings[index].descriptorCount = 1U;
			bindings[index].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		}
		set_info.bindingCount = test->textures;
		status = vkCreateDescriptorSetLayout(run->device, &set_info, NULL, &objects->set_layouts[1]);
		if (status != VK_SUCCESS)
			return status;
		objects->set_count = 2U;
	}

	/* Makes the pipeline layout with the sets and two push constant words. */
	memset(&push_range, 0, sizeof(push_range));
	push_range.stageFlags = TEX_PUSH_STAGES;
	push_range.size = 8U;
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_info.setLayoutCount = objects->set_count;
	layout_info.pSetLayouts = objects->set_layouts;
	layout_info.pushConstantRangeCount = 1U;
	layout_info.pPushConstantRanges = &push_range;
	objects->gfx.failed_call = "vkCreatePipelineLayout";
	status = vkCreatePipelineLayout(run->device, &layout_info, NULL, &objects->pipeline_layout);
	if (status != VK_SUCCESS)
		return status;

	/* Makes the pool and allocates the sets. */
	pool_sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	pool_sizes[0].descriptorCount = 1U;
	pool_sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_sizes[1].descriptorCount = 1U + TEX_SIXTEEN;
	pool_sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	pool_sizes[2].descriptorCount = 1U;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = 2U;
	pool_info.poolSizeCount = 3U;
	pool_info.pPoolSizes = pool_sizes;
	objects->gfx.failed_call = "vkCreateDescriptorPool";
	status = vkCreateDescriptorPool(run->device, &pool_info, NULL, &objects->pool);
	if (status != VK_SUCCESS)
		return status;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = objects->pool;
	allocate.descriptorSetCount = objects->set_count;
	allocate.pSetLayouts = objects->set_layouts;
	objects->gfx.failed_call = "vkAllocateDescriptorSets";
	status = vkAllocateDescriptorSets(run->device, &allocate, objects->sets);
	if (status != VK_SUCCESS)
		return status;

	/* Points binding 0 at the result buffer. */
	memset(&buffer_info, 0, sizeof(buffer_info));
	buffer_info.buffer = objects->result;
	buffer_info.range = VK_WHOLE_SIZE;
	memset(writes, 0, sizeof(writes));
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].dstSet = objects->sets[0];
	writes[0].descriptorCount = 1U;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[0].pBufferInfo = &buffer_info;
	vkUpdateDescriptorSets(run->device, 1U, writes, 0U, NULL);

	/* Points binding 1 at the image, and binding 2 at it too when a shader stores into it. */
	if (test->image.width != 0U && test->textures == 0U)
		tex_write_sampled(run, objects, objects->views[0], tex_sampled_layout(test));
	if ((test->image.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U) {
		memset(&storage_info, 0, sizeof(storage_info));
		storage_info.imageView = objects->views[0];
		storage_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		writes[0].dstBinding = 2U;
		writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[0].pBufferInfo = NULL;
		writes[0].pImageInfo = &storage_info;
		vkUpdateDescriptorSets(run->device, 1U, writes, 0U, NULL);
	}

	/* Points each binding of set 1 at its layer's view, with a clamping sampler on the even ones and a repeating one on the odd ones. */
	if (test->textures != 0U) {
		memset(writes, 0, sizeof(writes));
		memset(infos, 0, sizeof(infos));
		for (index = 0U; index < test->textures; index++) {
			infos[index].sampler = objects->samplers[index % 2U];
			infos[index].imageView = objects->views[index];
			infos[index].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[index].dstSet = objects->sets[1];
			writes[index].dstBinding = index;
			writes[index].descriptorCount = 1U;
			writes[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			writes[index].pImageInfo = &infos[index];
		}
		vkUpdateDescriptorSets(run->device, test->textures, writes, 0U, NULL);
	}

	/* Succeeded: the layouts and the sets. */
	return VK_SUCCESS;
}

/* Points binding 1 of set 0 at a view, in the layout it is read in, with the check's sampler. */
static void
tex_write_sampled(
	struct vkcompute *run,
	struct tex_objects *objects,
	VkImageView view,
	VkImageLayout layout)
{
	VkDescriptorImageInfo info;
	VkWriteDescriptorSet write;

	/* Writes the combined sampler. */
	memset(&info, 0, sizeof(info));
	info.sampler = objects->samplers[0];
	info.imageView = view;
	info.imageLayout = layout;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = objects->sets[0];
	write.dstBinding = 1U;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &info;
	vkUpdateDescriptorSets(run->device, 1U, &write, 0U, NULL);
}

/* Makes compute pipeline `index` from a shader, with the check's pipeline layout. */
static VkResult
tex_compute_pipeline(
	struct vkcompute *run,
	struct tex_objects *objects,
	uint32_t index,
	const uint32_t *code,
	size_t code_size)
{
	VkShaderModuleCreateInfo module_info;
	VkComputePipelineCreateInfo pipeline_info;
	VkResult status;

	/* Creates the module from the embedded SPIR-V. */
	memset(&module_info, 0, sizeof(module_info));
	module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module_info.codeSize = code_size;
	module_info.pCode = code;
	objects->gfx.failed_call = "vkCreateShaderModule";
	status = vkCreateShaderModule(run->device, &module_info, NULL, &objects->modules[index]);
	if (status != VK_SUCCESS)
		return status;

	/* Creates the compute pipeline from the module's main. */
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline_info.stage.module = objects->modules[index];
	pipeline_info.stage.pName = "main";
	pipeline_info.layout = objects->pipeline_layout;
	objects->gfx.failed_call = "vkCreateComputePipelines";
	status = vkCreateComputePipelines(run->device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &objects->pipelines[index]);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the pipeline is ready to bind. */
	return VK_SUCCESS;
}

/* Creates the command pool and the command buffer and begins it. */
static VkResult
tex_begin(
	struct vkcompute *run,
	struct tex_objects *objects)
{
	VkCommandPoolCreateInfo pool_info;
	VkCommandBufferAllocateInfo allocate;
	VkCommandBufferBeginInfo begin;
	VkResult status;

	/* Creates the pool and one primary command buffer. */
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_info.queueFamilyIndex = run->family;
	objects->gfx.failed_call = "vkCreateCommandPool";
	status = vkCreateCommandPool(run->device, &pool_info, NULL, &objects->command_pool);
	if (status != VK_SUCCESS)
		return status;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = objects->command_pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1;
	objects->gfx.failed_call = "vkAllocateCommandBuffers";
	status = vkAllocateCommandBuffers(run->device, &allocate, &objects->command);
	if (status != VK_SUCCESS)
		return status;

	/* Begins it. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	objects->gfx.failed_call = "vkBeginCommandBuffer";
	status = vkBeginCommandBuffer(objects->command, &begin);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the command buffer records. */
	return VK_SUCCESS;
}

/* Makes the writes visible to the host, ends the command buffer, submits it with a fence and waits for the fence. */
static VkResult
tex_submit(
	struct vkcompute *run,
	struct tex_objects *objects)
{
	VkFenceCreateInfo fence_info;
	VkSubmitInfo submit;
	VkResult status;

	/* Orders the CPU's reads after every write of the dispatches and the copies. */
	tex_memory_barrier(objects,
			   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
			   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
			   VK_PIPELINE_STAGE_HOST_BIT,
			   VK_ACCESS_HOST_READ_BIT);
	objects->gfx.failed_call = "vkEndCommandBuffer";
	status = vkEndCommandBuffer(objects->command);
	if (status != VK_SUCCESS)
		return status;

	/* Creates the fence the submit signals. */
	memset(&fence_info, 0, sizeof(fence_info));
	fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	objects->gfx.failed_call = "vkCreateFence";
	status = vkCreateFence(run->device, &fence_info, NULL, &objects->fence);
	if (status != VK_SUCCESS)
		return status;

	/* Submits the command buffer. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &objects->command;
	objects->gfx.failed_call = "vkQueueSubmit";
	status = vkQueueSubmit(run->queue, 1, &submit, objects->fence);
	if (status != VK_SUCCESS)
		return status;

	/* Waits for it; VK_TIMEOUT is reported like any failure. */
	objects->gfx.failed_call = "vkWaitForFences";
	status = vkWaitForFences(run->device, 1, &objects->fence, VK_TRUE, VKCOMPUTE_WAIT_NS);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: everything has finished. */
	return VK_SUCCESS;
}

/* Records a layout change of every level and layer of the check's image, between two stages' accesses. */
static void
tex_barrier(
	struct tex_objects *objects,
	const struct tex_test *test,
	VkImageLayout from,
	VkImageLayout to,
	VkPipelineStageFlags source_stage,
	VkAccessFlags source_access,
	VkPipelineStageFlags destination_stage,
	VkAccessFlags destination_access)
{
	VkImageMemoryBarrier barrier;

	/* Describes the change. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = source_access;
	barrier.dstAccessMask = destination_access;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = objects->image;
	barrier.subresourceRange.aspectMask = tex_aspect(test->image.format);
	barrier.subresourceRange.levelCount = test->image.levels;
	barrier.subresourceRange.layerCount = test->image.layers;
	vkCmdPipelineBarrier(objects->command, source_stage, destination_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
}

/* Records a memory barrier between two stages' accesses. */
static void
tex_memory_barrier(
	struct tex_objects *objects,
	VkPipelineStageFlags source_stage,
	VkAccessFlags source_access,
	VkPipelineStageFlags destination_stage,
	VkAccessFlags destination_access)
{
	VkMemoryBarrier barrier;

	/* Describes the barrier. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = source_access;
	barrier.dstAccessMask = destination_access;
	vkCmdPipelineBarrier(objects->command, source_stage, destination_stage, 0, 1, &barrier, 0, NULL, 0, NULL);
}

/*
 * Records the image being filled (copied from the host buffer level by
 * level, or a depth image cleared to 0.5) and left in layout for the reads
 * of a stage.
 */
static void
tex_record_upload(
	const struct tex_test *test,
	struct tex_objects *objects,
	VkImageLayout layout,
	VkPipelineStageFlags stage)
{
	const struct tex_image *image;
	VkBufferImageCopy copy;
	VkClearDepthStencilValue clear;
	VkImageSubresourceRange range;
	uint32_t level;
	uint32_t width;
	uint32_t height;
	uint32_t depth;
	VkDeviceSize offset;

	/* Takes the image to the layout the copy or the clear writes it in. */
	image = &test->image;
	tex_barrier(objects, test, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

	/* Clears a depth image to 0.5. */
	if (image->format == VK_FORMAT_D32_SFLOAT) {
		clear.depth = 0.5f;
		clear.stencil = 0U;
		memset(&range, 0, sizeof(range));
		range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		range.levelCount = image->levels;
		range.layerCount = image->layers;
		vkCmdClearDepthStencilImage(objects->command, objects->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1U, &range);
	} else {
		offset = 0U;
		for (level = 0U; level < image->levels; level++) {
			width = image->width >> level;
			height = image->height >> level;
			depth = image->depth >> level;
			if (depth == 0U)
				depth = 1U;
			memset(&copy, 0, sizeof(copy));
			copy.bufferOffset = offset;
			copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			copy.imageSubresource.mipLevel = level;
			copy.imageSubresource.layerCount = image->layers;
			copy.imageExtent.width = width;
			copy.imageExtent.height = height;
			copy.imageExtent.depth = depth;
			vkCmdCopyBufferToImage(objects->command, objects->staging, objects->image,
					       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
			offset += (VkDeviceSize)width * height * depth * image->layers * 4U;
		}
	}

	/* Takes it to the layout the shaders read it in. */
	tex_barrier(objects, test, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, layout,
		    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, stage, VK_ACCESS_SHADER_READ_BIT);
}

/* Records compute pipeline `index` and the sets bound for the dispatches that follow. */
static void
tex_bind_compute(
	struct tex_objects *objects,
	uint32_t index)
{
	/* Binds the pipeline, then the sets. */
	vkCmdBindPipeline(objects->command, VK_PIPELINE_BIND_POINT_COMPUTE, objects->pipelines[index]);
	vkCmdBindDescriptorSets(objects->command, VK_PIPELINE_BIND_POINT_COMPUTE, objects->pipeline_layout,
				0, objects->set_count, objects->sets, 0, NULL);
}

/* Records the plain check: the image filled, one dispatch that reads it. */
static VkResult
tex_record_default(
	const struct tex_test *test,
	struct tex_objects *objects)
{
	/* Fills the image, then dispatches. */
	tex_record_upload(test, objects, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
	tex_bind_compute(objects, 0U);
	vkCmdDispatch(objects->command, test->groups[0], test->groups[1], test->groups[2]);

	/* Succeeded: the check is recorded. */
	return VK_SUCCESS;
}

/*
 * Records x-store-read: three times over, a dispatch stores a pattern of the
 * round into the image and the next one fetches the image into the buffer.
 */
static VkResult
tex_record_store_read(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects)
{
	uint32_t push[2];
	uint32_t round;
	VkResult status;

	/* Makes the reading dispatch's pipeline beside the writing one. */
	status = tex_compute_pipeline(run, objects, 1U, test->second_code, test->second_size);
	if (status != VK_SUCCESS) {
		objects->refused = 1;
		return status;
	}

	/* Takes the image to the layout both dispatches use. */
	tex_barrier(objects, test, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
		    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

	/* Writes and reads in turn, each round's reads waited for by the next round's writes. */
	for (round = 0U; round < TEX_ROUNDS; round++) {
		if (round != 0U) {
			tex_memory_barrier(objects, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
					   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
		}
		push[0] = round;
		push[1] = 0U;
		vkCmdPushConstants(objects->command, objects->pipeline_layout, TEX_PUSH_STAGES, 0, 8U, push);
		tex_bind_compute(objects, 0U);
		vkCmdDispatch(objects->command, test->groups[0], test->groups[1], test->groups[2]);
		tex_memory_barrier(objects, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
		tex_bind_compute(objects, 1U);
		vkCmdDispatch(objects->command, 4U, 1U, 1U);
	}

	/* Succeeded: the check is recorded. */
	return VK_SUCCESS;
}

/*
 * Records x-compute-draw: a draw fetches the image into one target, a
 * dispatch stores another pattern into the image, and a second draw fetches
 * it into a second target; both targets are copied into the buffer.
 */
static VkResult
tex_record_compute_draw(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects)
{
	VkBufferImageCopy copy;
	uint32_t target;
	VkResult status;

	/* Makes the two targets and the pipeline that fetches the image in a fragment shader. */
	status = tex_prepare_draw(run, test, objects, 2U,
				  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
				  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	if (status != VK_SUCCESS)
		return status;

	/* Draws from the image as first filled, which leaves its texels in the sampler's caches. */
	tex_record_upload(test, objects, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	tex_record_draw(objects, 0U, 0U, 0U);

	/* Rewrites the image with a dispatch. */
	tex_barrier(objects, test, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
		    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
	tex_bind_compute(objects, 0U);
	vkCmdDispatch(objects->command, test->groups[0], test->groups[1], test->groups[2]);

	/* Draws from the rewritten image. */
	tex_barrier(objects, test, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
		    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
	tex_record_draw(objects, 1U, 0U, 0U);

	/* Copies each target into its half of the buffer. */
	for (target = 0U; target < 2U; target++) {
		memset(&copy, 0, sizeof(copy));
		copy.bufferOffset = (VkDeviceSize)target * TEX_TARGET_PIXELS * 4U;
		copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		copy.imageSubresource.layerCount = 1U;
		copy.imageExtent.width = GFX_SIDE;
		copy.imageExtent.height = GFX_SIDE;
		copy.imageExtent.depth = 1U;
		vkCmdCopyImageToBuffer(objects->command, objects->targets[target], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				       objects->result, 1U, &copy);
	}

	/* Succeeded: the check is recorded. */
	return VK_SUCCESS;
}

/*
 * Records x-draw-read: a pass draws one colour into the target and a
 * dispatch reads the target into the buffer; then the same with a second
 * colour into the second half.
 */
static VkResult
tex_record_draw_read(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects)
{
	static const uint32_t colors[2] = { TEX_FIRST_COLOR, TEX_SECOND_COLOR };
	uint32_t round;
	VkResult status;

	/* Makes the target, sampled after each pass, and the pipeline that fills it with the pushed colour. */
	status = tex_prepare_draw(run, test, objects, 1U,
				  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
				  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	if (status != VK_SUCCESS)
		return status;
	tex_write_sampled(run, objects, objects->target_views[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

	/* Draws, reads, draws again and reads again; the pass waits for the reads before it writes. */
	for (round = 0U; round < 2U; round++) {
		tex_record_draw(objects, 0U, round, colors[round]);
		tex_bind_compute(objects, 0U);
		vkCmdDispatch(objects->command, test->groups[0], test->groups[1], test->groups[2]);
	}

	/* Succeeded: the check is recorded. */
	return VK_SUCCESS;
}

/*
 * Makes what the drawing checks need: the render pass (cleared to 0, left in
 * `final`, ordered after the reads before it and before the reads after it),
 * `count` 64 x 64 targets and their framebuffers, a covering triangle and
 * the pipeline of position.vert and the check's second shader.
 */
static VkResult
tex_prepare_draw(
	struct vkcompute *run,
	const struct tex_test *test,
	struct tex_objects *objects,
	uint32_t count,
	VkImageUsageFlags usage,
	VkImageLayout final)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo pass_info;
	VkFramebufferCreateInfo framebuffer_info;
	struct gfx_test draw_test;
	uint32_t index;
	VkResult status;

	/* Makes the pass of one colour target. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = VK_FORMAT_R32_UINT;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = final;
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(dependencies, 0, sizeof(dependencies));
	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
	memset(&pass_info, 0, sizeof(pass_info));
	pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass_info.attachmentCount = 1U;
	pass_info.pAttachments = &attachment;
	pass_info.subpassCount = 1U;
	pass_info.pSubpasses = &subpass;
	pass_info.dependencyCount = 2U;
	pass_info.pDependencies = dependencies;
	objects->gfx.failed_call = "vkCreateRenderPass";
	status = vkCreateRenderPass(run->device, &pass_info, NULL, &objects->gfx.render_pass);
	if (status != VK_SUCCESS)
		return status;

	/* Makes each target and its framebuffer. */
	for (index = 0U; index < count; index++) {
		status = gfx_image(run, &objects->gfx, VK_FORMAT_R32_UINT, usage, VK_IMAGE_ASPECT_COLOR_BIT,
				   &objects->targets[index], &objects->target_memories[index], &objects->target_views[index]);
		if (status != VK_SUCCESS)
			return status;
		memset(&framebuffer_info, 0, sizeof(framebuffer_info));
		framebuffer_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		framebuffer_info.renderPass = objects->gfx.render_pass;
		framebuffer_info.attachmentCount = 1U;
		framebuffer_info.pAttachments = &objects->target_views[index];
		framebuffer_info.width = GFX_SIDE;
		framebuffer_info.height = GFX_SIDE;
		framebuffer_info.layers = 1U;
		objects->gfx.failed_call = "vkCreateFramebuffer";
		status = vkCreateFramebuffer(run->device, &framebuffer_info, NULL, &objects->framebuffers[index]);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Describes a draw of one covering triangle, which the graphics checks' helpers make. */
	memset(&draw_test, 0, sizeof(draw_test));
	draw_test.draw_count = 1U;
	draw_test.draws[0].vertex = vkcompute_graphics_position_vert;
	draw_test.draws[0].vertex_size = sizeof(vkcompute_graphics_position_vert);
	draw_test.draws[0].fragment = test->second_code;
	draw_test.draws[0].fragment_size = test->second_size;
	draw_test.draws[0].vertices = 3U;
	status = gfx_create_vertices(run, &draw_test, &objects->gfx);
	if (status != VK_SUCCESS)
		return status;

	/* Makes the pipeline; a refused one is the driver's UNSUPPORTED. */
	objects->gfx.pipeline_layout = objects->pipeline_layout;
	status = gfx_create_pipeline(run, &draw_test, &draw_test.draws[0], &objects->gfx, 0U);
	if (status != VK_SUCCESS) {
		objects->refused = 1;
		return status;
	}

	/* Succeeded: the draws can be recorded. */
	return VK_SUCCESS;
}

/* Records one pass into target `target`: the covering triangle with the push constants of a round and a colour. */
static void
tex_record_draw(
	struct tex_objects *objects,
	uint32_t target,
	uint32_t round,
	uint32_t color)
{
	VkRenderPassBeginInfo pass_begin;
	VkClearValue clear;
	VkDeviceSize vertex_offset;
	uint32_t push[2];

	/* Begins the pass over the target, cleared to 0. */
	memset(&clear, 0, sizeof(clear));
	memset(&pass_begin, 0, sizeof(pass_begin));
	pass_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass_begin.renderPass = objects->gfx.render_pass;
	pass_begin.framebuffer = objects->framebuffers[target];
	pass_begin.renderArea.extent.width = GFX_SIDE;
	pass_begin.renderArea.extent.height = GFX_SIDE;
	pass_begin.clearValueCount = 1U;
	pass_begin.pClearValues = &clear;
	vkCmdBeginRenderPass(objects->command, &pass_begin, VK_SUBPASS_CONTENTS_INLINE);

	/* Draws the triangle with set 0 and the push constants. */
	vkCmdBindPipeline(objects->command, VK_PIPELINE_BIND_POINT_GRAPHICS, objects->gfx.pipelines[0]);
	vkCmdBindDescriptorSets(objects->command, VK_PIPELINE_BIND_POINT_GRAPHICS, objects->pipeline_layout,
				0, 1, &objects->sets[0], 0, NULL);
	push[0] = round;
	push[1] = color;
	vkCmdPushConstants(objects->command, objects->pipeline_layout, TEX_PUSH_STAGES, 0, 8U, push);
	vertex_offset = 0;
	vkCmdBindVertexBuffers(objects->command, 0, 1, &objects->gfx.vertices, &vertex_offset);
	vkCmdDraw(objects->command, 3U, 1U, 0U, 0U);
	vkCmdEndRenderPass(objects->command);
}

/* Destroys whatever a check's run made, the users of an object before the object. */
static void
tex_destroy(
	struct vkcompute *run,
	struct tex_objects *objects)
{
	uint32_t index;

	/* Waits for the device first; nothing is in use after it. */
	vkDeviceWaitIdle(run->device);

	/* Destroys the commands, the framebuffers and targets, and the sets' pool. */
	vkDestroyFence(run->device, objects->fence, NULL);
	vkDestroyCommandPool(run->device, objects->command_pool, NULL);
	for (index = 0U; index < 2U; index++) {
		vkDestroyFramebuffer(run->device, objects->framebuffers[index], NULL);
		vkDestroyImageView(run->device, objects->target_views[index], NULL);
		vkDestroyImage(run->device, objects->targets[index], NULL);
		vkFreeMemory(run->device, objects->target_memories[index], NULL);
	}
	vkDestroyDescriptorPool(run->device, objects->pool, NULL);

	/* Destroys the pipelines, their modules and layouts. */
	for (index = 0U; index < 2U; index++) {
		vkDestroyPipeline(run->device, objects->pipelines[index], NULL);
		vkDestroyShaderModule(run->device, objects->modules[index], NULL);
		vkDestroyDescriptorSetLayout(run->device, objects->set_layouts[index], NULL);
	}

	/* Lets the graphics checks' teardown take the pass, the draw's pipeline and the vertices; the layout is this file's. */
	objects->gfx.pipeline_layout = VK_NULL_HANDLE;
	gfx_destroy(run, &objects->gfx);
	vkDestroyPipelineLayout(run->device, objects->pipeline_layout, NULL);

	/* Destroys the samplers, the views, the image and the buffers. */
	for (index = 0U; index < 2U; index++)
		vkDestroySampler(run->device, objects->samplers[index], NULL);
	for (index = 0U; index < TEX_SIXTEEN; index++)
		vkDestroyImageView(run->device, objects->views[index], NULL);
	vkDestroyImage(run->device, objects->image, NULL);
	vkFreeMemory(run->device, objects->image_memory, NULL);
	vkDestroyBuffer(run->device, objects->staging, NULL);
	vkFreeMemory(run->device, objects->staging_memory, NULL);
	vkDestroyBuffer(run->device, objects->result, NULL);
	vkFreeMemory(run->device, objects->result_memory, NULL);
}

/* The layout the check's image is sampled in: GENERAL for one only shaders write. */
static VkImageLayout
tex_sampled_layout(
	const struct tex_test *test)
{
	/* An image no copy fills, but a shader stores into, stays GENERAL. */
	if ((test->image.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U &&
	    (test->image.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0U)
		return VK_IMAGE_LAYOUT_GENERAL;

	/* Every other image is read as a sampled one. */
	return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* The aspect of an image of a format. */
static VkImageAspectFlags
tex_aspect(
	VkFormat format)
{
	/* The one depth format the checks use. */
	if (format == VK_FORMAT_D32_SFLOAT)
		return VK_IMAGE_ASPECT_DEPTH_BIT;

	/* Every other format is a colour one. */
	return VK_IMAGE_ASPECT_COLOR_BIT;
}

/* The texel at (x, y) of a level and a layer, as an R8G8B8A8 word (R in the low byte). */
static uint32_t
tex_texel(
	uint32_t x,
	uint32_t y,
	uint32_t level,
	uint32_t layer)
{
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	uint32_t alpha;

	/* Computes the four channels. */
	red = 16U * x + level;
	green = 16U * y + layer;
	blue = (7U * x + 13U * y + 31U * level + 61U * layer) & 255U;
	alpha = 255U - blue;

	/* The word. */
	return red | (green << 8) | (blue << 16) | (alpha << 24);
}

/* The word of texel (x, y) of the R32_UINT image: hashed, with the top bit set on the odd columns. */
static uint32_t
tex_integer(
	uint32_t x,
	uint32_t y)
{
	uint32_t word;

	/* Hashes the place and sets the top bit on every other column. */
	word = oracle_input(3U, y * TEX_SIDE + x);
	if ((x & 1U) != 0U)
		word |= 0x80000000U;

	/* The word. */
	return word;
}

/*
 * The texel of word `index` of the fetch order (every texel of level 0, then
 * of level 1, then of level 2, row by row), moved by an offset and clamped
 * to the level's edges.
 */
static uint32_t
tex_expected_level_texel(
	uint32_t index,
	int32_t offset_x,
	int32_t offset_y)
{
	uint32_t level;
	uint32_t width;
	uint32_t first;
	uint32_t word;
	int32_t x;
	int32_t y;

	/* Finds the level that holds the word. */
	level = 0U;
	first = 0U;
	width = TEX_SIDE;
	while (index >= first + width * width) {
		first += width * width;
		level++;
		width = TEX_SIDE >> level;
	}

	/* Moves the texel and clamps it to the level. */
	x = (int32_t)((index - first) % width) + offset_x;
	y = (int32_t)((index - first) / width) + offset_y;
	if (x < 0)
		x = 0;
	if (x > (int32_t)width - 1)
		x = (int32_t)width - 1;
	if (y < 0)
		y = 0;
	if (y > (int32_t)width - 1)
		y = (int32_t)width - 1;

	/* The texel. */
	word = tex_texel((uint32_t)x, (uint32_t)y, level, 0U);
	return word;
}

/* x-fetch: every texel of the three levels. */
static void
tex_check_fetch(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;

	/* Compares each fetched word with its texel. */
	for (index = 0U; index < test->words; index++)
		oracle_expect(check, 0U, index, words[index], tex_expected_level_texel(index, 0, 0));
}

/* x-lod: the texels of x-fetch, then the same moved by (1, -2) and clamped. */
static void
tex_check_lod(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t half;
	uint32_t index;

	/* Compares the plain reads, then the offset ones. */
	half = test->words / 2U;
	for (index = 0U; index < half; index++) {
		oracle_expect(check, 0U, index, words[index], tex_expected_level_texel(index, 0, 0));
		oracle_expect(check, 0U, half + index, words[half + index], tex_expected_level_texel(index, 1, -2));
	}
}

/* x-linear: each channel within 1 of the mean of the four texels around the point. */
static void
tex_check_linear(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;
	uint32_t x;
	uint32_t y;
	uint32_t channel;
	uint32_t corner;
	uint32_t texel;
	uint32_t sum;
	uint32_t got;
	uint32_t mean;
	int32_t distance;
	int close;

	/* Sums each channel of the four texels and judges the word read. */
	for (index = 0U; index < test->words; index++) {
		x = index % 15U;
		y = index / 15U;
		mean = 0U;
		close = 1;
		for (channel = 0U; channel < 4U; channel++) {
			sum = 0U;
			for (corner = 0U; corner < 4U; corner++) {
				texel = tex_texel(x + corner % 2U, y + corner / 2U, 0U, 0U);
				sum += (texel >> (8U * channel)) & 255U;
			}
			mean |= ((sum + 2U) / 4U) << (8U * channel);
			got = (words[index] >> (8U * channel)) & 255U;
			distance = (int32_t)(4U * got) - (int32_t)sum;
			if (distance < -4 || distance > 4)
				close = 0;
		}

		/* A word close enough is its own expectation, else the rounded mean is. */
		if (close != 0) {
			oracle_expect(check, 0U, index, words[index], words[index]);
		} else {
			oracle_expect(check, 0U, index, words[index], mean);
		}
	}
}

/* x-grad: the texels of level 1. */
static void
tex_check_grad(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;

	/* Compares each word with level 1's texel at its place. */
	for (index = 0U; index < test->words; index++)
		oracle_expect(check, 0U, index, words[index], tex_texel(index % 8U, index / 8U, 1U, 0U));
}

/* x-gather: of each component, the four texels in the order (0,1), (1,1), (1,0), (0,0). */
static void
tex_check_gather(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	static const uint32_t corners[4][2] = { { 0U, 1U }, { 1U, 1U }, { 1U, 0U }, { 0U, 0U } };
	uint32_t index;
	uint32_t place;
	uint32_t component;
	uint32_t corner;
	uint32_t texel;
	uint32_t expected;

	/* Packs the gathered texels of each component of each place. */
	for (index = 0U; index < test->words; index++) {
		place = index / 4U;
		component = index % 4U;
		expected = 0U;
		for (corner = 0U; corner < 4U; corner++) {
			texel = tex_texel(place % 15U + corners[corner][0], place / 15U + corners[corner][1], 0U, 0U);
			expected |= ((texel >> (8U * component)) & 255U) << (8U * corner);
		}
		oracle_expect(check, 0U, index, words[index], expected);
	}
}

/* x-shadow: the reference is less than the depth, 0.5, for 0.25 only. */
static void
tex_check_shadow(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;
	uint32_t kind;
	uint32_t expected;

	/* Each place reads three references sampled, then the same three gathered. */
	for (index = 0U; index < test->words; index++) {
		kind = index % 6U;
		expected = 0U;
		if (kind == 0U)
			expected = 255U;
		if (kind == 3U)
			expected = 0xffffffffU;
		oracle_expect(check, 0U, index, words[index], expected);
	}
}

/* x-array: every texel of the three levels of the three layers, sampled and then fetched. */
static void
tex_check_array(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;
	uint32_t kind;
	uint32_t layer;
	uint32_t level;
	uint32_t width;
	uint32_t x;
	uint32_t y;

	/* Walks the words in the order the shader writes them. */
	index = 0U;
	for (kind = 0U; kind < 2U; kind++) {
		for (layer = 0U; layer < test->image.layers; layer++) {
			for (level = 0U; level < TEX_LEVELS; level++) {
				width = TEX_SIDE >> level;
				for (y = 0U; y < width; y++) {
					for (x = 0U; x < width; x++) {
						oracle_expect(check, 0U, index, words[index], tex_texel(x, y, level, layer));
						index++;
					}
				}
			}
		}
	}
}

/*
 * x-cube: each direction's face and place, by the table of Vulkan's cube map
 * face selection (the major axis picks the face; sc and tc are the other two
 * components with these signs).
 */
static void
tex_check_cube(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	static const struct {
		int sc_axis;
		int sc_sign;
		int tc_axis;
		int tc_sign;
	} faces[6] = {
		{ 2, -1, 1, -1 },
		{ 2, 1, 1, -1 },
		{ 0, 1, 2, 1 },
		{ 0, 1, 2, -1 },
		{ 0, 1, 1, -1 },
		{ 0, -1, 1, -1 }
	};
	static const int places[4][2] = { { -13, -5 }, { 3, -13 }, { 11, 3 }, { -5, 11 } };
	int direction[3];
	uint32_t index;
	uint32_t face;
	int axis;
	int other;
	int place;
	int major;
	int sc;
	int tc;

	/* The directions have a major component of 16 sixteenths and the place's two on the other axes, in order. */
	for (index = 0U; index < test->words; index++) {
		axis = (int)(index / 4U / 2U);
		other = 0;
		for (place = 0; place < 3; place++) {
			if (place == axis) {
				direction[place] = 16;
				if ((index / 4U) % 2U != 0U)
					direction[place] = -16;
			} else {
				direction[place] = places[index % 4U][other];
				other++;
			}
		}

		/* The face is the major axis's, the negative ones following the positive. */
		major = direction[axis];
		face = 2U * (uint32_t)axis;
		if (major < 0)
			face++;

		/* The texel of (sc, tc) over |major|: s = (sc / 16 + 1) / 2, on 16 texels. */
		sc = faces[face].sc_sign * direction[faces[face].sc_axis];
		tc = faces[face].tc_sign * direction[faces[face].tc_axis];
		oracle_expect(check, 0U, index, words[index], tex_texel((uint32_t)(sc + 16) / 2U, (uint32_t)(tc + 16) / 2U, 0U, face));
	}
}

/* x-volume: every texel of the volume, fetched and then sampled. */
static void
tex_check_volume(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t half;
	uint32_t index;
	uint32_t expected;

	/* The slice is the pattern's layer. */
	half = test->words / 2U;
	for (index = 0U; index < half; index++) {
		expected = tex_texel(index % 8U, (index / 8U) % 8U, 0U, index / 64U);
		oracle_expect(check, 0U, index, words[index], expected);
		oracle_expect(check, 0U, half + index, words[half + index], expected);
	}
}

/* x-integer: each texel's word, exactly. */
static void
tex_check_integer(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;

	/* Compares each fetched word with the one copied in. */
	for (index = 0U; index < test->words; index++)
		oracle_expect(check, 0U, index, words[index], tex_integer(index % TEX_SIDE, index / TEX_SIDE));
}

/* x-size: the sizes of levels 0 and 1 (width, height, layers) and the number of levels. */
static void
tex_check_size(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	static const uint32_t expected[7] = { 16U, 16U, 3U, 8U, 8U, 3U, 3U };
	uint32_t index;

	/* Compares each size. */
	for (index = 0U; index < test->words; index++)
		oracle_expect(check, 0U, index, words[index], expected[index]);
}

/* x-sixteen: view n reads layer n, at x = 15 where its sampler clamps (even n) and x = 1 where it repeats. */
static void
tex_check_sixteen(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;
	uint32_t view;
	uint32_t x;

	/* Each view writes a column of sixteen rows. */
	for (index = 0U; index < test->words; index++) {
		view = index / 16U;
		x = 15U;
		if (view % 2U != 0U)
			x = 1U;
		oracle_expect(check, 0U, index, words[index], tex_texel(x, index % 16U, 0U, view));
	}
}

/* x-store-read: each round's pattern, red, green and blue growing with the round, alpha 255 less blue. */
static void
tex_check_store_read(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;
	uint32_t round;
	uint32_t x;
	uint32_t y;
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	uint32_t expected;

	/* Computes each round's texel, apart from the shader's own formula. */
	for (index = 0U; index < test->words; index++) {
		round = index / 256U;
		x = index % TEX_SIDE;
		y = (index / TEX_SIDE) % TEX_SIDE;
		red = (x * 16U + round * 3U) % 256U;
		green = (y * 16U + round * 5U) % 256U;
		blue = (x * 7U + y * 13U + round * 91U) % 256U;
		expected = red + green * 0x100U + blue * 0x10000U + (255U - blue) * 0x1000000U;
		oracle_expect(check, 0U, index, words[index], expected);
	}
}

/* x-compute-draw: the first target shows the texels copied in, the second the ones the dispatch stored. */
static void
tex_check_compute_draw(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;
	uint32_t x;
	uint32_t y;
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	uint32_t expected;

	UNUSED_PARAMETER(test);

	/* Each pixel of the 64 x 64 targets shows the texel a quarter of its place. */
	for (index = 0U; index < TEX_TARGET_PIXELS; index++) {
		x = (index % GFX_SIDE) / 4U;
		y = (index / GFX_SIDE) / 4U;
		oracle_expect(check, 0U, index, words[index], tex_texel(x, y, 0U, 0U));

		/* The dispatch's pattern, apart from the shader's own formula. */
		red = 255U - x * 16U;
		green = (x * 3U + y * 5U + 200U) % 256U;
		blue = (y * 16U + 9U) % 256U;
		expected = red + green * 0x100U + blue * 0x10000U + 128U * 0x1000000U;
		oracle_expect(check, 0U, TEX_TARGET_PIXELS + index, words[TEX_TARGET_PIXELS + index], expected);
	}
}

/* x-draw-read: the first half holds the first colour everywhere, the second half the second. */
static void
tex_check_draw_read(
	struct oracle_check *check,
	const struct tex_test *test,
	const uint32_t *words)
{
	uint32_t index;

	UNUSED_PARAMETER(test);

	/* Compares both reads of the target. */
	for (index = 0U; index < TEX_TARGET_PIXELS; index++) {
		oracle_expect(check, 0U, index, words[index], TEX_FIRST_COLOR);
		oracle_expect(check, 0U, TEX_TARGET_PIXELS + index, words[TEX_TARGET_PIXELS + index], TEX_SECOND_COLOR);
	}
}
