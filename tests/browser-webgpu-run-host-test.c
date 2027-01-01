/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of WebGPU's Vulkan device (libbrowser/webgpu/run*.c) on lavapipe:
 * the level judged from fake limits and features (the values come from the
 * limits of the specification), the device that opens, its formats, its
 * memory, and (in browser-webgpu-run-submit-cases.c) its batches, staging
 * memory and retiring, and (in browser-webgpu-run-sets-cases.c) its descriptor
 * sets.  With --provoke it makes one mistake against Vulkan, so that the
 * script sees the validation layer watching.
 */

#include "browser-webgpu-run-test.h"

#include "webgpu/run-internal.h"

#include "gpu/session.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rounds of taking and giving, and the pieces held at once. */
#define ROUNDS		10000U
#define PIECES		64U

/* The sizes of the pieces of the limit's check, and of one and 256 MiB. */
#define MIB		((uint64_t)1024U * 1024U)

/* A limit of Vulkan, its value at the two levels of the specification. */
struct limit_row {
	const char *what;
	size_t place;
	int wide;			/* a VkDeviceSize */
	uint64_t core, compatibility;
};

/* A device feature, and the level left without it. */
struct feature_row {
	const char *what;
	size_t place;
	int compatible;			/* 1 when "compatibility" stays */
};

/* A texture format by its name in the specification, and the VkFormat that names the same layout. */
struct format_row {
	const char *name;
	VkFormat vulkan;
};

#define LIMIT(field, core, compatibility)	{#field, offsetof(VkPhysicalDeviceLimits, field), 0, core, compatibility}
#define LIMIT_AT(field, at, core, compatibility)	{#field "[" #at "]", offsetof(VkPhysicalDeviceLimits, field) + (at) * sizeof(uint32_t), 0, core, compatibility}
#define FEATURE(field, compatible)		{#field, offsetof(VkPhysicalDeviceFeatures, field), compatible}

/*
 * The least value of each Vulkan limit that reaches the level's limits of
 * WebGPU: a location holds four components and the position takes one, so 16
 * variables between stages need 68 components and 15 need 64.
 */
static const struct limit_row limit_rows[] = {
	LIMIT(maxImageDimension1D, 8192, 4096),
	LIMIT(maxImageDimension2D, 8192, 4096),
	LIMIT(maxImageDimensionCube, 8192, 4096),
	LIMIT(maxFramebufferWidth, 8192, 4096),
	LIMIT(maxFramebufferHeight, 8192, 4096),
	LIMIT_AT(maxViewportDimensions, 0, 8192, 4096),
	LIMIT_AT(maxViewportDimensions, 1, 8192, 4096),
	LIMIT(maxImageDimension3D, 2048, 2048),
	LIMIT(maxImageArrayLayers, 256, 256),
	LIMIT(maxBoundDescriptorSets, 4, 4),
	LIMIT(maxPushConstantsSize, 64, 64),
	LIMIT(maxDescriptorSetUniformBuffersDynamic, 8, 8),
	LIMIT(maxDescriptorSetStorageBuffersDynamic, 4, 4),
	LIMIT(maxPerStageDescriptorSamplers, 16, 16),
	LIMIT(maxPerStageDescriptorSampledImages, 16, 16),
	LIMIT(maxPerStageDescriptorStorageBuffers, 8, 8),
	LIMIT(maxPerStageDescriptorStorageImages, 4, 4),
	LIMIT(maxPerStageDescriptorUniformBuffers, 12, 12),
	LIMIT(maxUniformBufferRange, 65536, 16384),
	LIMIT(maxStorageBufferRange, 134217728, 134217728),
	LIMIT(maxVertexInputBindings, 8, 8),
	LIMIT(maxVertexInputAttributes, 16, 16),
	LIMIT(maxVertexInputBindingStride, 2048, 2048),
	LIMIT(maxVertexInputAttributeOffset, 2047, 2047),
	LIMIT(maxVertexOutputComponents, 68, 64),
	LIMIT(maxFragmentInputComponents, 68, 64),
	LIMIT(maxColorAttachments, 8, 4),
	LIMIT(maxFragmentOutputAttachments, 8, 4),
	LIMIT(maxComputeSharedMemorySize, 16384, 16384),
	LIMIT(maxComputeWorkGroupInvocations, 256, 128),
	LIMIT_AT(maxComputeWorkGroupSize, 0, 256, 128),
	LIMIT_AT(maxComputeWorkGroupSize, 1, 256, 128),
	LIMIT_AT(maxComputeWorkGroupSize, 2, 64, 64),
	LIMIT_AT(maxComputeWorkGroupCount, 0, 65535, 65535),
	LIMIT_AT(maxComputeWorkGroupCount, 1, 65535, 65535),
	LIMIT_AT(maxComputeWorkGroupCount, 2, 65535, 65535)
};

/* The features a level cannot do without: compatibility mode has no cube arrays, blending per target, depth bias clamp or sample shading. */
static const struct feature_row feature_rows[] = {
	FEATURE(textureCompressionBC, 0),
	FEATURE(fullDrawIndexUint32, 0),
	FEATURE(fragmentStoresAndAtomics, 0),
	FEATURE(imageCubeArray, 1),
	FEATURE(independentBlend, 1),
	FEATURE(depthBiasClamp, 1),
	FEATURE(sampleRateShading, 1)
};

/* Formats whose Vulkan layout the two names spell alike, and the two that have no choice. */
static const struct format_row format_rows[] = {
	{"r8unorm", VK_FORMAT_R8_UNORM},
	{"rg16float", VK_FORMAT_R16G16_SFLOAT},
	{"rgba8unorm", VK_FORMAT_R8G8B8A8_UNORM},
	{"rgba8unorm-srgb", VK_FORMAT_R8G8B8A8_SRGB},
	{"bgra8unorm", VK_FORMAT_B8G8R8A8_UNORM},
	{"rgba32float", VK_FORMAT_R32G32B32A32_SFLOAT},
	{"rgb10a2unorm", VK_FORMAT_A2B10G10R10_UNORM_PACK32},
	{"rg11b10ufloat", VK_FORMAT_B10G11R11_UFLOAT_PACK32},
	{"rgb9e5ufloat", VK_FORMAT_E5B9G9R9_UFLOAT_PACK32},
	{"depth16unorm", VK_FORMAT_D16_UNORM},
	{"depth24plus", VK_FORMAT_D32_SFLOAT},
	{"depth32float", VK_FORMAT_D32_SFLOAT},
	{"depth32float-stencil8", VK_FORMAT_D32_SFLOAT_S8_UINT},
	{"bc1-rgba-unorm", VK_FORMAT_BC1_RGBA_UNORM_BLOCK},
	{"bc6h-rgb-float", VK_FORMAT_BC6H_SFLOAT_BLOCK},
	{"bc7-rgba-unorm-srgb", VK_FORMAT_BC7_SRGB_BLOCK}
};

static unsigned failures;

static void core_facts(struct webgpu_run_facts *facts);
static void limit_set(VkPhysicalDeviceLimits *limits, const struct limit_row *row, uint64_t value);
static void expect_level(const struct webgpu_run_facts *facts, int error, int compatibility, const char *what);
static void test_judge(void);
static void test_force(void);
static void test_opened(struct webgpu_run *run);
static void test_formats(struct webgpu_run *run);
static void test_image(struct webgpu_run *run, enum webgpu_format format, VkSampleCountFlagBits samples);
static void test_memory(struct webgpu_run *run);
static void test_limit(struct webgpu_run *run);
static void test_limit_waiting(struct webgpu_run *run);
static void test_limit_page(void);
static void test_share(void);
static uint32_t random_next(uint32_t *state);
static int provoke(void);

/* Runs the checks and prints the count of those that failed. */
int
main(
	int argc,
	char **argv)
{
	struct webgpu_run_options options;
	struct webgpu_run run;
	int provoked;
	int differs;
	int error;

	/* One mistake on purpose, for the script to see the layer. */
	differs = 1;
	if (argc > 1)
		differs = strcmp(argv[1], "--provoke");
	if (differs == 0) {
		provoked = provoke();
		return provoked;
	}

	/* The engine's locks. */
	error = browser_threads_set(browser_threads_posix());
	run_check(error == 0, "the threads are given");

	/* The level from facts, without a GPU. */
	test_judge();
	test_force();

	/* The batches, the staging memory and the retiring. */
	run_submit_checks();
	run_thread_checks();
	run_sets_checks();
	run_compute_checks();
	run_texture_checks();
	run_copy_checks();
	run_render_checks();

	/* The GPU. */
	memset(&options, 0, sizeof(options));
	options.origin = "https://example.com";
	memset(&run, 0, sizeof(run));
	error = webgpu_run_device_open(&options, &run);
	run_check(error == 0, "lavapipe opens");
	if (error == 0) {
		test_opened(&run);
		test_formats(&run);
		test_memory(&run);
		test_limit(&run);
		test_limit_waiting(&run);
		webgpu_run_device_close(&run);
		run_check(run.device == VK_NULL_HANDLE && run.instance == VK_NULL_HANDLE, "a closed run holds nothing");
		run_check(run.allocations == 0U, "closing frees every allocation");
		webgpu_run_device_close(&run);
	}

	/* A page's buffers destroyed and made again, under the limit set above. */
	test_limit_page();

	/* The GPU of the pages' shared images. */
	test_share();

	printf("failures: %u\n", failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all held. */
	return 0;
}

/* Counts a failed check and says which. */
void
run_check(
	int right,
	const char *what)
{
	if (!right) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Facts of a GPU that reaches every limit and feature of a core device and no more. */
static void
core_facts(
	struct webgpu_run_facts *facts)
{
	VkSampleCountFlags four;
	VkBool32 *feature;
	size_t index;

	memset(facts, 0, sizeof(*facts));
	for (index = 0U; index < sizeof(limit_rows) / sizeof(limit_rows[0]); index++)
		limit_set(&facts->limits, &limit_rows[index], limit_rows[index].core);
	facts->limits.minUniformBufferOffsetAlignment = 256U;
	facts->limits.minStorageBufferOffsetAlignment = 256U;
	four = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
	facts->limits.framebufferColorSampleCounts = four;
	facts->limits.framebufferDepthSampleCounts = four;
	facts->limits.framebufferStencilSampleCounts = four;
	facts->limits.sampledImageColorSampleCounts = four;
	facts->limits.sampledImageDepthSampleCounts = four;
	facts->limits.sampledImageStencilSampleCounts = four;
	for (index = 0U; index < sizeof(feature_rows) / sizeof(feature_rows[0]); index++) {
		feature = (VkBool32 *)((unsigned char *)&facts->features + feature_rows[index].place);
		*feature = VK_TRUE;
	}
	facts->heap = 256U * MIB;
}

/* Writes a row's limit. */
static void
limit_set(
	VkPhysicalDeviceLimits *limits,
	const struct limit_row *row,
	uint64_t value)
{
	uint32_t narrow;
	unsigned char *place;

	place = (unsigned char *)limits + row->place;
	if (row->wide) {
		memcpy(place, &value, sizeof(value));
		return;
	}

	narrow = (uint32_t)value;
	memcpy(place, &narrow, sizeof(narrow));
}

/* Checks what is judged from facts. */
static void
expect_level(
	const struct webgpu_run_facts *facts,
	int error,
	int compatibility,
	const char *what)
{
	struct webgpu_run_offer offer;
	int judged;

	judged = webgpu_run_judge(facts, 0, &offer);
	if (judged != error) {
		printf("FAIL %s: judged %d, expected %d\n", what, judged, error);
		failures++;
		return;
	}
	if (error == 0 && offer.compatibility != compatibility) {
		printf("FAIL %s: compatibility %d, expected %d\n", what, offer.compatibility, compatibility);
		failures++;
	}
}

/* Each limit, feature, sample count and format one below what a level needs. */
static void
test_judge(void)
{
	struct webgpu_run_facts facts;
	struct webgpu_run_offer offer;
	VkSampleCountFlags *counts[6];
	VkBool32 *feature;
	const struct limit_row *row;
	const struct feature_row *wanted;
	char what[128];
	size_t index;

	/* The exact core minimum is core. */
	core_facts(&facts);
	expect_level(&facts, 0, 0, "the core minimum");

	/* Each limit one below core, then one below compatibility. */
	for (index = 0U; index < sizeof(limit_rows) / sizeof(limit_rows[0]); index++) {
		row = &limit_rows[index];
		core_facts(&facts);
		limit_set(&facts.limits, row, row->core - 1U);
		(void)snprintf(what, sizeof(what), "%s below core", row->what);
		if (row->compatibility < row->core)
			expect_level(&facts, 0, 1, what);
		else
			expect_level(&facts, ENOTSUP, 0, what);
		core_facts(&facts);
		limit_set(&facts.limits, row, row->compatibility - 1U);
		(void)snprintf(what, sizeof(what), "%s below compatibility", row->what);
		expect_level(&facts, ENOTSUP, 0, what);
	}

	/* An alignment larger than 256 bytes. */
	core_facts(&facts);
	facts.limits.minUniformBufferOffsetAlignment = 512U;
	expect_level(&facts, ENOTSUP, 0, "a uniform alignment of 512");
	core_facts(&facts);
	facts.limits.minStorageBufferOffsetAlignment = 512U;
	expect_level(&facts, ENOTSUP, 0, "a storage alignment of 512");

	/* A heap smaller than the largest buffer. */
	core_facts(&facts);
	facts.heap = 256U * MIB - 1U;
	expect_level(&facts, ENOTSUP, 0, "a small heap");

	/* Each needed feature off. */
	for (index = 0U; index < sizeof(feature_rows) / sizeof(feature_rows[0]); index++) {
		wanted = &feature_rows[index];
		core_facts(&facts);
		feature = (VkBool32 *)((unsigned char *)&facts.features + wanted->place);
		*feature = VK_FALSE;
		if (wanted->compatible)
			expect_level(&facts, 0, 1, wanted->what);
		else
			expect_level(&facts, ENOTSUP, 0, wanted->what);
	}

	/* Each sample count without four. */
	for (index = 0U; index < 6U; index++) {
		core_facts(&facts);
		counts[0] = &facts.limits.framebufferColorSampleCounts;
		counts[1] = &facts.limits.framebufferDepthSampleCounts;
		counts[2] = &facts.limits.framebufferStencilSampleCounts;
		counts[3] = &facts.limits.sampledImageColorSampleCounts;
		counts[4] = &facts.limits.sampledImageDepthSampleCounts;
		counts[5] = &facts.limits.sampledImageStencilSampleCounts;
		*counts[index] = VK_SAMPLE_COUNT_1_BIT;
		(void)snprintf(what, sizeof(what), "sample count %u without four", (unsigned)index);
		expect_level(&facts, ENOTSUP, 0, what);
	}

	/* A format a level lacks. */
	core_facts(&facts);
	facts.lacking = WEBGPU_RUN_LACKS_CORE_FORMATS;
	expect_level(&facts, 0, 1, "a core format lacking");
	facts.lacking = WEBGPU_RUN_LACKS_CORE_FORMATS | WEBGPU_RUN_LACKS_COMPAT_FORMATS;
	expect_level(&facts, ENOTSUP, 0, "a format of both lacking");

	/* The offer is the defaults even of a larger GPU, with the features its formats give. */
	core_facts(&facts);
	facts.limits.maxImageDimension2D = 32768U;
	facts.limits.maxStorageBufferRange = 0xffffffffU;
	facts.optional = WEBGPU_FEATURE_FLOAT32_FILTERABLE;
	(void)webgpu_run_judge(&facts, 0, &offer);
	run_check(offer.limits.max_texture_dimension_2d == 8192U, "a larger 2D limit is not offered");
	run_check(offer.limits.max_storage_buffer_binding_size == 134217728U, "a larger binding size is not offered");
	run_check(offer.limits.max_inter_stage_shader_variables == 16U, "a core device offers 16 variables");
	run_check(offer.features == (WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC | WEBGPU_FEATURE_FLOAT32_FILTERABLE), "the features of a core offer");

	/* A compatibility offer: its defaults and no core feature. */
	core_facts(&facts);
	facts.features.sampleRateShading = VK_FALSE;
	(void)webgpu_run_judge(&facts, 0, &offer);
	run_check(offer.limits.max_texture_dimension_2d == 4096U, "a compatibility 2D limit");
	run_check(offer.limits.max_inter_stage_shader_variables == 15U, "a compatibility device offers 15 variables");
	run_check(offer.features == WEBGPU_FEATURE_COMPRESSION_BC, "the features of a compatibility offer");
}

/* A GPU below both levels, forced: its own numbers where it falls short. */
static void
test_force(void)
{
	struct webgpu_run_facts facts;
	struct webgpu_run_offer offer;
	int error;

	core_facts(&facts);
	facts.limits.maxPerStageDescriptorStorageBuffers = 4U;
	facts.limits.minStorageBufferOffsetAlignment = 512U;
	facts.features.textureCompressionBC = VK_FALSE;
	error = webgpu_run_judge(&facts, 0, &offer);
	run_check(error == ENOTSUP, "a short GPU has no adapter");
	error = webgpu_run_judge(&facts, 1, &offer);
	run_check(error == 0 && offer.compatibility == 0, "forced, it is a core device");
	run_check(offer.limits.max_storage_buffers_per_shader_stage == 4U, "forced, its 4 storage buffers are offered");
	run_check(offer.limits.max_storage_buffers_in_fragment_stage == 4U, "and in the fragment stage");
	run_check(offer.limits.min_storage_buffer_offset_alignment == 512U, "forced, its alignment is offered");
	run_check(offer.limits.max_texture_dimension_2d == 8192U, "the reached limits stay the defaults");
	run_check(offer.features == WEBGPU_FEATURE_CORE, "forced without BC, no BC feature");

	/* Without cube arrays a forced device is a compatibility one. */
	facts.features.imageCubeArray = VK_FALSE;
	error = webgpu_run_judge(&facts, 1, &offer);
	run_check(error == 0 && offer.compatibility == 1 && offer.features == 0U, "forced without cube arrays is compatibility");
	run_check(offer.limits.max_texture_dimension_2d == 4096U, "forced compatibility takes its defaults");
}

/* What lavapipe offers. */
static void
test_opened(
	struct webgpu_run *run)
{
	VkPhysicalDeviceProperties properties;

	vkGetPhysicalDeviceProperties(run->physical, &properties);
	run_check(properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU, "the run is on lavapipe");
	run_check(run->device != VK_NULL_HANDLE && run->queue != VK_NULL_HANDLE, "a device and a queue");
	run_check(run->compatibility == 0, "lavapipe is a core device");
	run_check((run->features & WEBGPU_FEATURE_CORE) != 0U, "the core feature");
	run_check((run->features & WEBGPU_FEATURE_COMPRESSION_BC) != 0U, "BC compression");
	run_check((run->features & WEBGPU_FEATURE_BGRA8_STORAGE) == 0U, "no bgra8unorm storage");
	run_check(run->offered.max_texture_dimension_2d == 8192U, "maxTextureDimension2D");
	run_check(run->offered.max_storage_buffers_per_shader_stage == 8U, "maxStorageBuffersPerShaderStage");
	run_check(run->offered.max_inter_stage_shader_variables == 16U, "maxInterStageShaderVariables");
	run_check(run->offered.max_buffer_size == 268435456U, "maxBufferSize");
	run_check(run->offered.min_uniform_buffer_offset_alignment == 256U, "minUniformBufferOffsetAlignment");
	printf("adapter: vendor \"%s\", architecture \"%s\", features 0x%x, device %s\n", run->vendor, run->architecture, run->features, properties.deviceName);
}

/* The chosen VkFormats, and an image of each with everything it may do. */
static void
test_formats(
	struct webgpu_run *run)
{
	const struct webgpu_format_info *info;
	enum webgpu_format format;
	VkFormat vulkan;
	uint32_t abilities;
	uint32_t index;
	size_t row;
	int allowed;
	char what[128];

	/* The hand-written pairs. */
	for (row = 0U; row < sizeof(format_rows) / sizeof(format_rows[0]); row++) {
		format = webgpu_format_find(format_rows[row].name, strlen(format_rows[row].name));
		vulkan = webgpu_run_format(run, format);
		(void)snprintf(what, sizeof(what), "the VkFormat of %s", format_rows[row].name);
		run_check(vulkan == format_rows[row].vulkan, what);
	}

	/* The two that may carry more bits. */
	vulkan = webgpu_run_format(run, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
	run_check(vulkan == VK_FORMAT_D32_SFLOAT_S8_UINT || vulkan == VK_FORMAT_D24_UNORM_S8_UINT, "depth24plus-stencil8");
	vulkan = webgpu_run_format(run, WEBGPU_FORMAT_STENCIL8);
	run_check(vulkan == VK_FORMAT_S8_UINT || vulkan == VK_FORMAT_D24_UNORM_S8_UINT || vulkan == VK_FORMAT_D32_SFLOAT_S8_UINT, "stencil8");
	run_check(webgpu_run_format(run, WEBGPU_FORMAT_NONE) == VK_FORMAT_UNDEFINED, "no format, no VkFormat");
	run_check(webgpu_run_format(run, WEBGPU_FORMAT_COUNT) == VK_FORMAT_UNDEFINED, "past the formats");

	/* Every format a core device allows, made with all it may be used for. */
	for (index = 1U; index < WEBGPU_FORMAT_COUNT; index++) {
		format = (enum webgpu_format)index;
		allowed = webgpu_format_allowed(format, run->features);
		if (!allowed)
			continue;
		info = webgpu_format_info(format);
		(void)snprintf(what, sizeof(what), "%s has a VkFormat", info->name);
		run_check(webgpu_run_format(run, format) != VK_FORMAT_UNDEFINED, what);
		test_image(run, format, VK_SAMPLE_COUNT_1_BIT);
		abilities = webgpu_format_abilities(format, run->features);
		if ((abilities & WEBGPU_CAN_MULTISAMPLE) != 0U)
			test_image(run, format, VK_SAMPLE_COUNT_4_BIT);
	}
}

/* Makes an image of one format, binds its memory and destroys it; the validation layer watches. */
static void
test_image(
	struct webgpu_run *run,
	enum webgpu_format format,
	VkSampleCountFlagBits samples)
{
	const struct webgpu_format_info *info;
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	struct webgpu_memory memory;
	VkImage image;
	uint32_t abilities;
	VkResult result;
	int error;

	info = webgpu_format_info(format);
	abilities = webgpu_format_abilities(format, run->features);
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = webgpu_run_format(run, format);
	create.extent.width = 4U;
	create.extent.height = 4U;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = samples;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if ((abilities & WEBGPU_CAN_RENDER) != 0U) {
		if ((info->aspects & WEBGPU_ASPECT_COLOR) != 0U)
			create.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		else
			create.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	}
	if ((abilities & WEBGPU_CAN_STORE) != 0U && samples == VK_SAMPLE_COUNT_1_BIT)
		create.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
	result = vkCreateImage(run->device, &create, NULL, &image);
	run_check(result == VK_SUCCESS, info->name);
	if (result != VK_SUCCESS)
		return;
	vkGetImageMemoryRequirements(run->device, image, &requirements);
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_IMAGE, &memory);
	run_check(error == 0, "memory for an image");
	if (error == 0) {
		result = vkBindImageMemory(run->device, image, memory.memory, memory.offset);
		run_check(result == VK_SUCCESS, "an image bound");
	}
	vkDestroyImage(run->device, image, NULL);
	webgpu_memory_give(run, &memory);
}

/* Ten thousand takes and gives of pieces of random sizes: none overlap, all are aligned, and all come back. */
static void
test_memory(
	struct webgpu_run *run)
{
	static struct webgpu_memory held[PIECES];
	static uint8_t marks[PIECES];
	static enum webgpu_memory_kind kinds[PIECES];
	VkMemoryRequirements requirements;
	enum webgpu_memory_kind kind;
	struct webgpu_memory *piece;
	struct webgpu_memory *other;
	uint32_t state;
	uint32_t round;
	uint32_t slot;
	uint32_t index;
	uint32_t draw;
	uint32_t types;
	VkDeviceSize atom;
	size_t byte;
	int overlaps;
	int mixed;
	int wrong;
	int error;

	state = 1U;
	types = 0U;
	for (index = 0U; index < run->memory.memoryTypeCount; index++)
		types |= 1U << index;
	atom = run->limits.nonCoherentAtomSize;
	overlaps = 0;
	mixed = 0;
	wrong = 0;

	for (round = 0U; round < ROUNDS; round++) {
		slot = random_next(&state) % PIECES;
		piece = &held[slot];

		/* A slot in use is checked for its bytes and given back. */
		if (piece->block != NULL) {
			if (piece->mapped != NULL) {
				for (byte = 0U; byte < piece->size; byte++) {
					if (piece->mapped[byte] != marks[slot]) {
						wrong++;
						break;
					}
				}
			}
			webgpu_memory_give(run, piece);
			continue;
		}

		/* A free one takes a piece: mostly small, at times past the block's largest. */
		draw = random_next(&state);
		requirements.size = 1U + (draw % 65536U);
		if (draw % 97U == 0U)
			requirements.size = 1U + (random_next(&state) % (uint32_t)(3U * MIB));
		requirements.alignment = (VkDeviceSize)1U << (random_next(&state) % 13U);
		requirements.memoryTypeBits = types;
		kind = (enum webgpu_memory_kind)(random_next(&state) % 4U);
		error = webgpu_memory_take(run, &requirements, kind, piece);
		run_check(error == 0, "a piece is taken");
		if (error != 0)
			break;
		run_check(piece->offset % requirements.alignment == 0U && piece->offset % atom == 0U, "a piece is aligned");
		run_check(piece->size >= requirements.size, "a piece is large enough");
		run_check((piece->mapped != NULL) == (kind == WEBGPU_MEMORY_UPLOAD || kind == WEBGPU_MEMORY_READBACK), "the CPU's pieces are mapped");
		for (index = 0U; index < PIECES; index++) {
			other = &held[index];
			if (index == slot || other->block == NULL || other->memory != piece->memory)
				continue;
			if (kinds[index] != kind)
				mixed++;
			if (piece->offset < other->offset + other->size && other->offset < piece->offset + piece->size)
				overlaps++;
		}
		kinds[slot] = kind;
		marks[slot] = (uint8_t)(1U + (round % 251U));
		if (piece->mapped != NULL)
			memset(piece->mapped, marks[slot], (size_t)piece->size);
	}

	run_check(overlaps == 0, "no two pieces overlap");
	run_check(mixed == 0, "a VkDeviceMemory holds one kind");
	run_check(wrong == 0, "no piece is written over");

	/* All back: nothing is in use, and only the empty blocks kept (one of each kind) live. */
	for (index = 0U; index < PIECES; index++)
		webgpu_memory_give(run, &held[index]);
	run_check(run->memory_used == 0U, "nothing is in use");
	run_check(run->allocations <= 4U, "one empty block a kind is kept");
	webgpu_memory_close(run);
	run_check(run->allocations == 0U, "nothing is allocated");
}

/* The process's memory limit and the device's count of allocations refuse with ENOMEM, and what comes back is taken again. */
static void
test_limit(
	struct webgpu_run *run)
{
	static struct webgpu_memory held[200];
	VkMemoryRequirements requirements;
	struct webgpu_memory piece;
	uint32_t types;
	uint32_t index;
	uint32_t taken;
	uint32_t count;
	int error;

	/* The least limit there is, 256 MiB, with nothing else counted. */
	gpu_memory_limit(1U);
	error = gpu_memory_charge(256U * MIB);
	run_check(error == 0, "the limit's whole is free after closing");
	if (error == 0)
		gpu_memory_credit(256U * MIB);

	types = 0U;
	for (index = 0U; index < run->memory.memoryTypeCount; index++)
		types |= 1U << index;
	requirements.size = 2U * MIB;
	requirements.alignment = 256U;
	requirements.memoryTypeBits = types;

	/* 128 pieces of 2 MiB fill it. */
	for (taken = 0U; taken < 200U; taken++) {
		error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &held[taken]);
		if (error != 0)
			break;
	}
	run_check(taken == 128U, "128 pieces of 2 MiB fill 256 MiB");
	run_check(error == ENOMEM, "past the limit is ENOMEM");
	run_check(held[taken].block == NULL, "a refused piece holds nothing");

	/* A small piece finds no room either, for it needs a block. */
	requirements.size = 1024U;
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &piece);
	run_check(error == ENOMEM, "a new block past the limit is ENOMEM");

	/* One back, one more. */
	requirements.size = 2U * MIB;
	webgpu_memory_give(run, &held[5]);
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &held[5]);
	run_check(error == 0, "a piece given back is taken again");
	for (index = 0U; index < taken; index++)
		webgpu_memory_give(run, &held[index]);
	run_check(run->memory_used == 0U && run->allocations == 0U, "the large pieces free their memory");

	/* The device's count of allocations. */
	count = run->limits.maxMemoryAllocationCount;
	run->limits.maxMemoryAllocationCount = 1U;
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &held[0]);
	run_check(error == 0, "one allocation");
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &held[1]);
	run_check(error == ENOMEM, "past the count of allocations is ENOMEM");
	webgpu_memory_give(run, &held[0]);
	run->limits.maxMemoryAllocationCount = count;
}

/* The run opens on the GPU of the shared images. */
static void
test_share(void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	struct webgpu_run_options options;
	struct webgpu_run run;
	struct gpu_share *share;
	VkPhysicalDevice physical[8];
	VkInstance instance;
	uint32_t count;
	VkResult result;
	int offered;
	int error;

	offered = gpu_share_instance_offered();
	if (!offered) {
		printf("shared images: not run (no instance extensions)\n");
		return;
	}
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	result = vkCreateInstance(&create, NULL, &instance);
	run_check(result == VK_SUCCESS, "an instance for the share");
	if (result != VK_SUCCESS)
		return;
	count = 8U;
	result = vkEnumeratePhysicalDevices(instance, &count, physical);
	run_check((result == VK_SUCCESS || result == VK_INCOMPLETE) && count > 0U, "a GPU for the share");
	error = gpu_share_open(instance, physical[0], &share);
	if (error == ENOTSUP) {
		printf("shared images: not run (the GPU does not share)\n");
		vkDestroyInstance(instance, NULL);
		return;
	}
	run_check(error == 0, "the maker of shared images");
	if (error == 0) {
		memset(&options, 0, sizeof(options));
		options.share = share;
		memset(&run, 0, sizeof(run));
		error = webgpu_run_device_open(&options, &run);
		run_check(error == 0, "a run on the GPU of the shared images");
		if (error == 0) {
			printf("shared images: the run is on their GPU\n");
			webgpu_run_device_close(&run);
		}
		gpu_share_close(share);
	}
	vkDestroyInstance(instance, NULL);
}

/*
 * Under the limit of 256 MiB: memory that was destroyed but still waits for a
 * batch is waited for before a piece is refused, with the batch being recorded,
 * with none, for a place of staging memory and held by a staging buffer alone.
 */
static void
test_limit_waiting(
	struct webgpu_run *run)
{
	VkMemoryRequirements requirements;
	struct webgpu_memory piece;
	struct webgpu_memory other;
	struct webgpu_staging place;
	VkCommandBuffer command;
	uint64_t sent;
	uint32_t index;
	int error;

	requirements.size = 200U * MIB;
	requirements.alignment = 256U;
	requirements.memoryTypeBits = 0U;
	for (index = 0U; index < run->memory.memoryTypeCount; index++)
		requirements.memoryTypeBits |= 1U << index;

	/* Retired while the batch records. */
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &piece);
	run_check(error == 0, "200 MiB are taken");
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "a batch records");
	webgpu_run_retire(run, WEBGPU_RETIRED_MEMORY, 0U, &piece);
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &piece);
	run_check(error == 0, "what waits for the batch being recorded comes back");

	/* Retired when no batch records: it waits for the next one. */
	error = webgpu_run_send(run);
	run_check(error == 0, "the batch is sent");
	webgpu_run_retire(run, WEBGPU_RETIRED_MEMORY, 0U, &piece);
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &piece);
	run_check(error == 0, "what waits for the next batch comes back");

	/* A large place of staging memory, which opens a batch of its own to hold it. */
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "a batch records again");
	webgpu_run_retire(run, WEBGPU_RETIRED_MEMORY, 0U, &piece);
	error = webgpu_run_staging(run, 100U * MIB, 16U, &place);
	run_check(error == 0 && place.mapped != NULL, "a place finds what was destroyed");
	run_check(run->open != 0U, "the batch that holds the place records");

	/* Only the staging buffer of that place holds the memory now. */
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &piece);
	run_check(error == 0, "what a staging buffer holds comes back");

	/* With nothing that waits, a refusal sends nothing. */
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "a batch records once more");
	sent = run->submitted;
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_GPU, &other);
	run_check(error == ENOMEM, "200 MiB beside 200 MiB in use are refused");
	run_check(run->submitted == sent && run->open != 0U, "nothing is sent for a refusal that cannot be helped");

	/* All back. */
	webgpu_memory_give(run, &piece);
	error = webgpu_run_send(run);
	run_check(error == 0, "the last batch is sent");
	error = webgpu_run_drain(run, 30000U);
	run_check(error == 0, "it ends");
}

/* A page that makes a buffer of 200 MiB, writes it and destroys it, again and again in one task, is never out of memory. */
static void
test_limit_page(
	void)
{
	struct webgpu_command_errors_push push;
	struct webgpu_command_promise ask;
	struct webgpu_client_buffer buffers[3];
	struct webgpu_client_buffer kept;
	struct webgpu_client_buffer after;
	struct webgpu_client *client;
	struct webgpu_device *device;
	struct webgpu_device *next;
	struct webgpu_run *run;
	struct webgpu_event event;
	uint8_t word[4];
	uint32_t index;
	int given;

	run = page_open("https://remade.example");
	if (run == NULL)
		return;
	page_adapter(run);
	device = page_device(run, 1U);
	client = webgpu_run_client(run);

	memset(&push, 0, sizeof(push));
	push.device = device;
	push.filter = WEBGPU_ERROR_MEMORY;
	webgpu_client_put(client, WEBGPU_OP_ERRORS_PUSH, &push, sizeof(push), NULL, 0);
	memset(word, 1, sizeof(word));
	for (index = 0U; index < 3U; index++) {
		page_buffer(run, &buffers[index], device, 1U, 200U * MIB, WEBGPU_BUFFER_COPY_DST);
		page_write_copy(run, &buffers[index], device, 0U, word, sizeof(word));
		webgpu_client_buffer_destroy(client, &buffers[index], NULL);
	}
	memset(&ask, 0, sizeof(ask));
	ask.device = device;
	ask.promise = webgpu_client_promise(client, WEBGPU_REPLY_SCOPE);
	webgpu_client_put(client, WEBGPU_OP_ERRORS_POP, &ask, sizeof(ask), NULL, 0);
	webgpu_client_flush(client);

	for (;;) {
		given = page_next(run, &event);
		if (given == 0) {
			run_check(0, "the error scope answers");
			break;
		}
		free(event.text);
		free(event.data);
		if (event.kind == WEBGPU_REPLY_SCOPE && event.token == ask.promise) {
			run_check(event.error == WEBGPU_ERROR_NONE, "no buffer made after a destroy is out of memory");
			break;
		}
	}

	/* A device destroyed with a buffer the page still holds gives its memory to the next one. */
	page_buffer(run, &kept, device, 1U, 200U * MIB, WEBGPU_BUFFER_COPY_DST);
	page_write_copy(run, &kept, device, 0U, word, sizeof(word));
	webgpu_client_device_destroy(client, device, 1U, NULL);
	webgpu_client_flush(client);
	page_adapter(run);
	next = page_device(run, 2U);
	push.device = next;
	webgpu_client_put(client, WEBGPU_OP_ERRORS_PUSH, &push, sizeof(push), NULL, 0);
	page_buffer(run, &after, next, 2U, 200U * MIB, WEBGPU_BUFFER_COPY_DST);
	ask.device = next;
	ask.promise = webgpu_client_promise(client, WEBGPU_REPLY_SCOPE);
	webgpu_client_put(client, WEBGPU_OP_ERRORS_POP, &ask, sizeof(ask), NULL, 0);
	webgpu_client_flush(client);
	for (;;) {
		given = page_next(run, &event);
		if (given == 0) {
			run_check(0, "the second error scope answers");
			break;
		}
		free(event.text);
		free(event.data);
		if (event.kind == WEBGPU_REPLY_SCOPE && event.token == ask.promise) {
			run_check(event.error == WEBGPU_ERROR_NONE, "a destroyed device's buffers leave room for the next device");
			break;
		}
	}

	for (index = 0U; index < 3U; index++)
		page_release(run, (struct webgpu_object *)buffers[index].handle);
	page_release(run, (struct webgpu_object *)kept.handle);
	page_release(run, (struct webgpu_object *)after.handle);
	page_release(run, (struct webgpu_object *)next);
	page_release(run, (struct webgpu_object *)device);
	page_end(run);
}

/* A fixed sequence of numbers (xorshift). */
static uint32_t
random_next(
	uint32_t *state)
{
	uint32_t value;

	value = *state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*state = value;

	return value;
}

/* A buffer of no bytes, which Vulkan forbids: the layer has to complain. */
static int
provoke(void)
{
	struct webgpu_run_options options;
	struct webgpu_run run;
	VkBufferCreateInfo create;
	VkBuffer buffer;
	VkResult result;
	int error;

	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 1;
	memset(&options, 0, sizeof(options));
	memset(&run, 0, sizeof(run));
	error = webgpu_run_device_open(&options, &run);
	if (error != 0)
		return 1;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	result = vkCreateBuffer(run.device, &create, NULL, &buffer);
	if (result == VK_SUCCESS)
		vkDestroyBuffer(run.device, buffer, NULL);
	webgpu_run_device_close(&run);

	/* The layer's message is what the script looks for. */
	return 0;
}
