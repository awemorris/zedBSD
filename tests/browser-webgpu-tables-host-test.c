/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the WebGPU tables and arithmetic (libbrowser/webgpu/format.c,
 * limits.c and texture.c) linked alone: the formats and what they can do, the
 * limits, the rules of textures, views, level sizes and copies, and every
 * check with extreme numbers.
 *
 * The expected values are written from the rules of WebGPU, not taken from a
 * run of the code.  WEBGPU_FORMATS names a file of the formats' properties
 * and WEBGPU_IDL the interface file of WebGPU; each comparison is skipped
 * without its file.
 */

#include "webgpu/format.h"
#include "webgpu/limits.h"
#include "webgpu/texture.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The values that each argument takes in the checks of extreme numbers. */
#define EXTREMES_32	4
#define EXTREMES_64	6

/* A sum of up to 128 bits, to tell what an exact answer is. */
struct wide {
	uint64_t high;
	uint64_t low;
};

/* One limit as it is expected to be. */
struct expected_limit {
	const char *name;
	uint64_t core;
	uint64_t compatibility;
	int wide;
	int alignment;
};

/* The names of the formats in the order of enum webgpu_format, from R8UNORM. */
static const char *const format_names[] = {
	"r8unorm", "r8snorm", "r8uint", "r8sint",
	"rg8unorm", "rg8snorm", "rg8uint", "rg8sint",
	"rgba8unorm", "rgba8unorm-srgb", "rgba8snorm", "rgba8uint", "rgba8sint",
	"bgra8unorm", "bgra8unorm-srgb",
	"r16uint", "r16sint", "r16float",
	"rg16uint", "rg16sint", "rg16float",
	"rgba16uint", "rgba16sint", "rgba16float",
	"r32uint", "r32sint", "r32float",
	"rg32uint", "rg32sint", "rg32float",
	"rgba32uint", "rgba32sint", "rgba32float",
	"rgb10a2uint", "rgb10a2unorm", "rg11b10ufloat", "rgb9e5ufloat",
	"stencil8", "depth16unorm", "depth32float", "depth24plus",
	"depth24plus-stencil8", "depth32float-stencil8",
	"bc1-rgba-unorm", "bc1-rgba-unorm-srgb", "bc2-rgba-unorm", "bc2-rgba-unorm-srgb",
	"bc3-rgba-unorm", "bc3-rgba-unorm-srgb", "bc4-r-unorm", "bc4-r-snorm",
	"bc5-rg-unorm", "bc5-rg-snorm", "bc6h-rgb-ufloat", "bc6h-rgb-float",
	"bc7-rgba-unorm", "bc7-rgba-unorm-srgb"
};

/* The limits, with the defaults of a core and of a compatibility device. */
static const struct expected_limit expected_limits[] = {
	{"maxTextureDimension1D", 8192, 4096, 0, 0},
	{"maxTextureDimension2D", 8192, 4096, 0, 0},
	{"maxTextureDimension3D", 2048, 2048, 0, 0},
	{"maxTextureArrayLayers", 256, 256, 0, 0},
	{"maxBindGroups", 4, 4, 0, 0},
	{"maxBindGroupsPlusVertexBuffers", 24, 24, 0, 0},
	{"maxImmediateSize", 64, 64, 0, 0},
	{"maxBindingsPerBindGroup", 1000, 1000, 0, 0},
	{"maxDynamicUniformBuffersPerPipelineLayout", 8, 8, 0, 0},
	{"maxDynamicStorageBuffersPerPipelineLayout", 4, 4, 0, 0},
	{"maxSampledTexturesPerShaderStage", 16, 16, 0, 0},
	{"maxSamplersPerShaderStage", 16, 16, 0, 0},
	{"maxStorageBuffersPerShaderStage", 8, 8, 0, 0},
	{"maxStorageBuffersInVertexStage", 8, 0, 0, 0},
	{"maxStorageBuffersInFragmentStage", 8, 4, 0, 0},
	{"maxStorageTexturesPerShaderStage", 4, 4, 0, 0},
	{"maxStorageTexturesInVertexStage", 4, 0, 0, 0},
	{"maxStorageTexturesInFragmentStage", 4, 4, 0, 0},
	{"maxUniformBuffersPerShaderStage", 12, 12, 0, 0},
	{"maxUniformBufferBindingSize", 65536, 16384, 1, 0},
	{"maxStorageBufferBindingSize", 134217728, 134217728, 1, 0},
	{"minUniformBufferOffsetAlignment", 256, 256, 0, 1},
	{"minStorageBufferOffsetAlignment", 256, 256, 0, 1},
	{"maxVertexBuffers", 8, 8, 0, 0},
	{"maxBufferSize", 268435456, 268435456, 1, 0},
	{"maxVertexAttributes", 16, 16, 0, 0},
	{"maxVertexBufferArrayStride", 2048, 2048, 0, 0},
	{"maxInterStageShaderVariables", 16, 15, 0, 0},
	{"maxColorAttachments", 8, 4, 0, 0},
	{"maxColorAttachmentBytesPerSample", 32, 32, 0, 0},
	{"maxComputeWorkgroupStorageSize", 16384, 16384, 0, 0},
	{"maxComputeInvocationsPerWorkgroup", 256, 128, 0, 0},
	{"maxComputeWorkgroupSizeX", 256, 128, 0, 0},
	{"maxComputeWorkgroupSizeY", 256, 128, 0, 0},
	{"maxComputeWorkgroupSizeZ", 64, 64, 0, 0},
	{"maxComputeWorkgroupsPerDimension", 65535, 65535, 0, 0}
};

static const uint32_t extremes_32[EXTREMES_32] = {0U, 1U, 0x80000000U, UINT32_MAX};
static const uint64_t extremes_64[EXTREMES_64] = {0U, 1U, 0x80000000U, UINT32_MAX, 0x8000000000000000ULL, UINT64_MAX};

/* The checks that failed, in all and in the section being run. */
static int failures;
static int section_failures;

/* The text of the last refusal. */
static char text[256];

static void check(const char *label, int condition);
static void section_end(const char *name);
static void check_refused(const char *label, int error, const char *contains);
static void check_accepted(const char *label, int error);
static void check_table(void);
static void check_find(void);
static void check_feature_formats(void);
static void check_feature_properties(void);
static void check_compatibility(void);
static void check_view_formats(void);
static void check_limit_defaults(void);
static void check_limit_requests(void);
static uint32_t find_limit(const char *name);
static void request(const char *label, const struct webgpu_limits *adapter, const char *name, uint64_t value, struct webgpu_limits *limits, uint64_t after, const char *contains);
static struct webgpu_texture_shape shape_make(enum webgpu_dimension dimension, enum webgpu_format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t levels, uint32_t samples, uint32_t usage);
static void texture(const char *label, const struct webgpu_texture_shape *shape, uint32_t features, const char *contains);
static void check_texture_rules(void);
static void view_good(const char *label, const struct webgpu_texture_shape *shape, const struct webgpu_view_shape *view, uint32_t features, struct webgpu_view_shape *resolved);
static void view_bad(const char *label, const struct webgpu_texture_shape *shape, const struct webgpu_view_shape *view, uint32_t features, const char *contains);
static void check_view_rules(void);
static void check_level_sizes(void);
static void place(const char *label, const struct webgpu_texture_shape *shape, uint32_t level, uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height, uint32_t layers, const char *contains);
static void check_copy_place(void);
static int layout_run(uint64_t offset, uint32_t row_bytes, uint32_t rows, uint32_t width, uint32_t height, uint32_t layers, uint64_t available, int aligned, uint64_t *needed);
static void check_copy_layout(void);
static void check_messages(void);
static void check_layout_exhaustive(void);
static void check_layout_block(uint32_t block_width, uint32_t block_height, uint32_t block_bytes);
static uint64_t slow_needed(uint32_t row_bytes, uint32_t rows, uint32_t blocks_wide, uint32_t blocks_high, uint32_t layers, uint32_t block_bytes);
static void wide_add(struct wide *sum, uint64_t value);
static void wide_multiply(struct wide *product, uint64_t first, uint32_t second);
static void check_extreme_layout(void);
static void check_extreme_place(void);
static void check_extreme_texture(void);
static void check_extreme_view(void);
static void check_extreme_limits(void);
static void check_table_file(void);
static void check_table_row(char *line);
static int split_fields(char *line, char **fields, int most);
static void check_interface_file(void);
static char *read_file(const char *path);
static void check_interface_limits(const char *source);
static void check_interface_formats(const char *source);
static void check_interface_usages(const char *source);

int
main(void)
{
	/* The fourteen parts of the rules in turn. */
	check_table();
	section_end("1 format table");
	check_find();
	section_end("2 find a format by name");
	check_feature_formats();
	section_end("3 formats that need a feature");
	check_feature_properties();
	section_end("4 properties that features change");
	check_compatibility();
	section_end("5 compatibility devices");
	check_view_formats();
	section_end("6 view formats");
	check_limit_defaults();
	section_end("7 limit defaults");
	check_limit_requests();
	section_end("8 limit requests");
	check_texture_rules();
	section_end("9 texture creation");
	check_view_rules();
	section_end("10 view defaults and rules");
	check_level_sizes();
	section_end("11 level sizes");
	check_copy_place();
	section_end("12 the texture side of a copy");
	check_copy_layout();
	section_end("13 the buffer side of a copy");
	check_messages();
	section_end("14 refusals and their texts");

	/* The layout against a slow count, then extreme numbers everywhere. */
	check_layout_exhaustive();
	section_end("layout against a byte by byte count");
	check_extreme_layout();
	check_extreme_place();
	check_extreme_texture();
	check_extreme_view();
	check_extreme_limits();
	section_end("extreme numbers");

	/* The comparisons with the files, when they are given. */
	check_table_file();
	check_interface_file();

	if (failures != 0) {
		printf("browser-webgpu-tables-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-webgpu-tables-host-test: PASS\n");
	return 0;
}

/* Counts a failed check and names it. */
static void
check(
	const char *label,
	int condition)
{
	/* Names only the checks that fail, so the report stays short. */
	if (condition)
		return;

	failures++;
	section_failures++;

	/* Keeps a broken run from filling the screen. */
	if (section_failures <= 20)
		printf("FAIL %s\n", label);
}

/* Reports one part of the rules and begins the next. */
static void
section_end(
	const char *name)
{
	/* One line for each part, whether it held or not. */
	if (section_failures == 0)
		printf("ok   %s\n", name);
	else
		printf("FAIL %s (%d)\n", name, section_failures);

	section_failures = 0;
}

/* Checks a refusal: EINVAL, and a text that names what was wrong. */
static void
check_refused(
	const char *label,
	int error,
	const char *contains)
{
	const char *found;

	/* The refusal must be EINVAL. */
	if (error != EINVAL) {
		check(label, 0);
		return;
	}

	/* The text must say what is wrong. */
	found = strstr(text, contains);
	if (found == NULL) {
		printf("     %s: text \"%s\" lacks \"%s\"\n", label, text, contains);
		check(label, 0);
		return;
	}

	text[0] = '\0';
}

/* Checks an acceptance, and shows the text of an unexpected refusal. */
static void
check_accepted(
	const char *label,
	int error)
{
	/* A refusal here is a failure; its text tells why. */
	if (error != 0)
		printf("     %s: refused \"%s\"\n", label, text);

	check(label, error == 0);
	text[0] = '\0';
}

/* Checks the rows of the table that stand for each kind of format. */
static void
check_table(void)
{
	const struct webgpu_format_info *info;
	uint32_t index;
	int same;

	/* 57 formats and the value for none. */
	check("count of formats", WEBGPU_FORMAT_COUNT == 58);

	/* The values with no row. */
	info = webgpu_format_info(WEBGPU_FORMAT_NONE);
	check("no row for none", info == NULL);
	info = webgpu_format_info(WEBGPU_FORMAT_COUNT);
	check("no row for the count", info == NULL);
	info = webgpu_format_info((enum webgpu_format)1000);
	check("no row past the end", info == NULL);

	/* Each row in turn has a name, a block and an unencoded form. */
	for (index = 1; index < WEBGPU_FORMAT_COUNT; index++) {
		info = webgpu_format_info((enum webgpu_format)index);
		if (info == NULL) {
			check("row present", 0);
			continue;
		}

		same = 0;
		if (info->name != NULL)
			same = strcmp(info->name, format_names[index - 1]) == 0;
		check(format_names[index - 1], same);
		check("block size", info->block_width >= 1 && info->block_height >= 1);
		check("aspects", info->aspects != 0);
		check("unencoded in range", info->unencoded != WEBGPU_FORMAT_NONE && info->unencoded < WEBGPU_FORMAT_COUNT);
	}

	/* rgba8unorm: a color format that renders, blends, resolves and stores. */
	info = webgpu_format_info(WEBGPU_FORMAT_RGBA8UNORM);
	if (info != NULL) {
		check("rgba8unorm block", info->block_width == 1 && info->block_height == 1 && info->block_bytes == 4);
		check("rgba8unorm kind", info->aspects == WEBGPU_ASPECT_COLOR && info->components == 4 && info->sample == WEBGPU_SAMPLE_FLOAT);
		check("rgba8unorm cost", info->render_cost == 8 && info->render_alignment == 1);
		check("rgba8unorm can", info->abilities == (WEBGPU_CAN_RENDER | WEBGPU_CAN_BLEND | WEBGPU_CAN_MULTISAMPLE | WEBGPU_CAN_RESOLVE | WEBGPU_CAN_STORE));
		check("rgba8unorm feature", info->feature == 0);
	}

	/* r32float: unfilterable, stored both ways, multisampled without blend. */
	info = webgpu_format_info(WEBGPU_FORMAT_R32FLOAT);
	if (info != NULL) {
		check("r32float sample", info->sample == WEBGPU_SAMPLE_UNFILTERABLE_FLOAT);
		check("r32float can", info->abilities == (WEBGPU_CAN_RENDER | WEBGPU_CAN_MULTISAMPLE | WEBGPU_CAN_STORE | WEBGPU_CAN_STORE_BOTH));
		check("r32float cost", info->render_cost == 4 && info->render_alignment == 4 && info->block_bytes == 4);
	}

	/* The depth and stencil formats have no color bytes. */
	info = webgpu_format_info(WEBGPU_FORMAT_DEPTH16UNORM);
	if (info != NULL) {
		check("depth16unorm bytes", info->block_bytes == 0 && info->depth_bytes == 2 && info->aspects == WEBGPU_ASPECT_DEPTH);
		check("depth16unorm can", info->abilities == (WEBGPU_CAN_RENDER | WEBGPU_CAN_MULTISAMPLE | WEBGPU_CAN_COPY_DEPTH_OUT | WEBGPU_CAN_COPY_DEPTH_IN));
		check("depth16unorm sample", info->sample == WEBGPU_SAMPLE_NONE);
	}

	info = webgpu_format_info(WEBGPU_FORMAT_DEPTH32FLOAT);
	if (info != NULL) {
		check("depth32float bytes", info->depth_bytes == 4 && info->aspects == WEBGPU_ASPECT_DEPTH);
		check("depth32float can", info->abilities == (WEBGPU_CAN_RENDER | WEBGPU_CAN_MULTISAMPLE | WEBGPU_CAN_COPY_DEPTH_OUT));
	}

	info = webgpu_format_info(WEBGPU_FORMAT_STENCIL8);
	if (info != NULL)
		check("stencil8", info->aspects == WEBGPU_ASPECT_STENCIL && info->depth_bytes == 0);

	info = webgpu_format_info(WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
	if (info != NULL)
		check("depth24plus-stencil8", info->aspects == (WEBGPU_ASPECT_DEPTH | WEBGPU_ASPECT_STENCIL) && info->depth_bytes == 0);

	info = webgpu_format_info(WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8);
	if (info != NULL)
		check("depth32float-stencil8", info->depth_bytes == 4 && info->feature == WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8);

	/* A compressed format: blocks of 4 by 4, with its own feature. */
	info = webgpu_format_info(WEBGPU_FORMAT_BC1_RGBA_UNORM);
	if (info != NULL) {
		check("bc1 block", info->block_width == 4 && info->block_height == 4 && info->block_bytes == 8);
		check("bc1 feature", info->feature == WEBGPU_FEATURE_COMPRESSION_BC && info->abilities == 0);
	}

	info = webgpu_format_info(WEBGPU_FORMAT_BC7_RGBA_UNORM_SRGB);
	if (info != NULL)
		check("bc7 srgb unencoded", info->unencoded == WEBGPU_FORMAT_BC7_RGBA_UNORM && info->block_bytes == 16);
}

/* Checks that each name finds its format and that other names find none. */
static void
check_find(void)
{
	static const char *const others[] = {
		"r16unorm", "rgba16snorm", "etc2-rgb8unorm", "eac-r11unorm", "astc-4x4-unorm",
		"", "rgba8", "rgba8unorm ", "RGBA8UNORM", "rgba8unorm-srgbx", "none"
	};
	enum webgpu_format found;
	size_t length;
	uint32_t index;

	/* Every name of the table finds its row. */
	for (index = 0; index < sizeof(format_names) / sizeof(format_names[0]); index++) {
		length = strlen(format_names[index]);
		found = webgpu_format_find(format_names[index], length);
		check(format_names[index], found == (enum webgpu_format)(index + 1));
	}

	/* Names that are not in the table, among them those of features not held. */
	for (index = 0; index < sizeof(others) / sizeof(others[0]); index++) {
		length = strlen(others[index]);
		found = webgpu_format_find(others[index], length);
		check(others[index], found == WEBGPU_FORMAT_NONE);
	}

	/* Only the length given is read. */
	found = webgpu_format_find("rgba8unorm-srgb", 10);
	check("shorter length", found == WEBGPU_FORMAT_RGBA8UNORM);
	found = webgpu_format_find("r8unorm", 0);
	check("no length", found == WEBGPU_FORMAT_NONE);
	found = webgpu_format_find("r8unorm\0x", 9);
	check("a byte of zero inside", found == WEBGPU_FORMAT_NONE);
}

/* Checks which formats a set of features allows. */
static void
check_feature_formats(void)
{
	int allowed;

	/* A plain format is always allowed, none never is. */
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_RGBA8UNORM, 0);
	check("rgba8unorm allowed", allowed != 0);
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_NONE, ~0U);
	check("none not allowed", allowed == 0);
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_COUNT, ~0U);
	check("past the end not allowed", allowed == 0);

	/* The compressed formats need their feature. */
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_BC1_RGBA_UNORM, WEBGPU_FEATURE_CORE);
	check("bc1 without the feature", allowed == 0);
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_BC1_RGBA_UNORM, WEBGPU_FEATURE_COMPRESSION_BC);
	check("bc1 with the feature", allowed != 0);
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_BC7_RGBA_UNORM_SRGB, WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8);
	check("bc7 with another feature", allowed == 0);

	/* depth32float-stencil8 needs its own feature. */
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_FEATURE_CORE);
	check("d32s8 without", allowed == 0);
	allowed = webgpu_format_allowed(WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8);
	check("d32s8 with", allowed != 0);
}

/* Checks the properties that a feature adds. */
static void
check_feature_properties(void)
{
	static const enum webgpu_format float32[] = {WEBGPU_FORMAT_R32FLOAT, WEBGPU_FORMAT_RG32FLOAT, WEBGPU_FORMAT_RGBA32FLOAT};
	const uint32_t renders = WEBGPU_CAN_RENDER | WEBGPU_CAN_BLEND | WEBGPU_CAN_MULTISAMPLE | WEBGPU_CAN_RESOLVE;
	enum webgpu_sample_type sample;
	uint32_t abilities;
	uint32_t index;

	/* rg11b10ufloat renders only with its feature. */
	abilities = webgpu_format_abilities(WEBGPU_FORMAT_RG11B10UFLOAT, WEBGPU_FEATURE_CORE);
	check("rg11b10 without", (abilities & renders) == 0);
	abilities = webgpu_format_abilities(WEBGPU_FORMAT_RG11B10UFLOAT, WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_RG11B10_RENDERABLE);
	check("rg11b10 with", (abilities & renders) == renders);

	/* bgra8unorm stores only with its feature. */
	abilities = webgpu_format_abilities(WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_FEATURE_CORE);
	check("bgra8 storage without", (abilities & WEBGPU_CAN_STORE) == 0);
	abilities = webgpu_format_abilities(WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_BGRA8_STORAGE);
	check("bgra8 storage with", (abilities & WEBGPU_CAN_STORE) != 0);
	check("bgra8 storage is not read-write", (abilities & WEBGPU_CAN_STORE_BOTH) == 0);
	abilities = webgpu_format_abilities(WEBGPU_FORMAT_BGRA8UNORM_SRGB, WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_BGRA8_STORAGE);
	check("bgra8 srgb never stores", (abilities & WEBGPU_CAN_STORE) == 0);

	/* The 32 bit float formats become filterable and blendable. */
	for (index = 0; index < 3; index++) {
		sample = webgpu_format_sample(float32[index], WEBGPU_ASPECT_COLOR, WEBGPU_FEATURE_CORE);
		check("float32 unfilterable", sample == WEBGPU_SAMPLE_UNFILTERABLE_FLOAT);
		sample = webgpu_format_sample(float32[index], WEBGPU_ASPECT_COLOR, WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_FLOAT32_FILTERABLE);
		check("float32 filterable", sample == WEBGPU_SAMPLE_FLOAT);
		abilities = webgpu_format_abilities(float32[index], WEBGPU_FEATURE_CORE);
		check("float32 no blend", (abilities & WEBGPU_CAN_BLEND) == 0);
		abilities = webgpu_format_abilities(float32[index], WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_FLOAT32_BLENDABLE);
		check("float32 blend", (abilities & WEBGPU_CAN_BLEND) != 0);
	}

	/* The other formats are left alone. */
	sample = webgpu_format_sample(WEBGPU_FORMAT_R32UINT, WEBGPU_ASPECT_COLOR, WEBGPU_FEATURE_FLOAT32_FILTERABLE);
	check("r32uint stays uint", sample == WEBGPU_SAMPLE_UINT);

	/* The depth and stencil aspects have their own sample types. */
	sample = webgpu_format_sample(WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_DEPTH, WEBGPU_FEATURE_CORE);
	check("depth aspect", sample == WEBGPU_SAMPLE_DEPTH);
	sample = webgpu_format_sample(WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_STENCIL, WEBGPU_FEATURE_CORE);
	check("stencil aspect", sample == WEBGPU_SAMPLE_UINT);
	sample = webgpu_format_sample(WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_DEPTH | WEBGPU_ASPECT_STENCIL, WEBGPU_FEATURE_CORE);
	check("two aspects", sample == WEBGPU_SAMPLE_NONE);
	sample = webgpu_format_sample(WEBGPU_FORMAT_R8UNORM, WEBGPU_ASPECT_DEPTH, WEBGPU_FEATURE_CORE);
	check("depth of a color format", sample == WEBGPU_SAMPLE_NONE);
	sample = webgpu_format_sample(WEBGPU_FORMAT_STENCIL8, WEBGPU_ASPECT_COLOR, WEBGPU_FEATURE_CORE);
	check("color of stencil8", sample == WEBGPU_SAMPLE_NONE);
	sample = webgpu_format_sample(WEBGPU_FORMAT_NONE, WEBGPU_ASPECT_COLOR, WEBGPU_FEATURE_CORE);
	check("sample of none", sample == WEBGPU_SAMPLE_NONE);
	abilities = webgpu_format_abilities(WEBGPU_FORMAT_NONE, ~0U);
	check("abilities of none", abilities == 0);
}

/* Checks what a device without the core feature cannot do. */
static void
check_compatibility(void)
{
	static const enum webgpu_format no_storage[] = {WEBGPU_FORMAT_RG32UINT, WEBGPU_FORMAT_RG32SINT, WEBGPU_FORMAT_RG32FLOAT};
	static const enum webgpu_format no_multisample[] = {
		WEBGPU_FORMAT_R8UINT, WEBGPU_FORMAT_R8SINT, WEBGPU_FORMAT_RG8UINT, WEBGPU_FORMAT_RG8SINT,
		WEBGPU_FORMAT_RGBA8UINT, WEBGPU_FORMAT_RGBA8SINT, WEBGPU_FORMAT_R16UINT, WEBGPU_FORMAT_R16SINT,
		WEBGPU_FORMAT_RG16UINT, WEBGPU_FORMAT_RG16SINT, WEBGPU_FORMAT_RGBA16UINT, WEBGPU_FORMAT_RGBA16SINT,
		WEBGPU_FORMAT_RGB10A2UINT, WEBGPU_FORMAT_RGBA16FLOAT, WEBGPU_FORMAT_R32FLOAT
	};
	uint32_t core;
	uint32_t compatibility;
	uint32_t index;

	/* rg32 storage is for core devices only. */
	for (index = 0; index < 3; index++) {
		core = webgpu_format_abilities(no_storage[index], WEBGPU_FEATURE_CORE);
		compatibility = webgpu_format_abilities(no_storage[index], 0);
		check("rg32 storage in core", (core & WEBGPU_CAN_STORE) != 0);
		check("rg32 storage in compatibility", (compatibility & (WEBGPU_CAN_STORE | WEBGPU_CAN_STORE_BOTH)) == 0);
		check("rg32 still renders", (compatibility & WEBGPU_CAN_RENDER) != 0);
	}

	/* The integer formats and two floats are multisampled in core only. */
	for (index = 0; index < sizeof(no_multisample) / sizeof(no_multisample[0]); index++) {
		core = webgpu_format_abilities(no_multisample[index], WEBGPU_FEATURE_CORE);
		compatibility = webgpu_format_abilities(no_multisample[index], 0);
		check("multisample in core", (core & WEBGPU_CAN_MULTISAMPLE) != 0);
		check("multisample in compatibility", (compatibility & WEBGPU_CAN_MULTISAMPLE) == 0);
		check("still renders", (compatibility & WEBGPU_CAN_RENDER) != 0);
	}

	/* The others keep what they can do. */
	compatibility = webgpu_format_abilities(WEBGPU_FORMAT_RGBA8UNORM, 0);
	check("rgba8unorm in compatibility", (compatibility & WEBGPU_CAN_MULTISAMPLE) != 0 && (compatibility & WEBGPU_CAN_STORE) != 0);
}

/* Checks that a view may only differ from its texture by -srgb. */
static void
check_view_formats(void)
{
	int views;

	/* A format views itself and its -srgb twin, both ways. */
	views = webgpu_format_views(WEBGPU_FORMAT_R32FLOAT, WEBGPU_FORMAT_R32FLOAT);
	check("itself", views != 0);
	views = webgpu_format_views(WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_FORMAT_RGBA8UNORM_SRGB);
	check("to srgb", views != 0);
	views = webgpu_format_views(WEBGPU_FORMAT_RGBA8UNORM_SRGB, WEBGPU_FORMAT_RGBA8UNORM);
	check("from srgb", views != 0);
	views = webgpu_format_views(WEBGPU_FORMAT_BC3_RGBA_UNORM_SRGB, WEBGPU_FORMAT_BC3_RGBA_UNORM);
	check("bc srgb", views != 0);

	/* Other formats differ, even of the same size. */
	views = webgpu_format_views(WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_FORMAT_BGRA8UNORM);
	check("rgba to bgra", views == 0);
	views = webgpu_format_views(WEBGPU_FORMAT_RGBA8UNORM_SRGB, WEBGPU_FORMAT_BGRA8UNORM_SRGB);
	check("srgb to another srgb", views == 0);
	views = webgpu_format_views(WEBGPU_FORMAT_R32UINT, WEBGPU_FORMAT_R32SINT);
	check("uint to sint", views == 0);
	views = webgpu_format_views(WEBGPU_FORMAT_NONE, WEBGPU_FORMAT_NONE);
	check("none", views == 0);
	views = webgpu_format_views(WEBGPU_FORMAT_R8UNORM, WEBGPU_FORMAT_COUNT);
	check("past the end", views == 0);
}

/* Checks the names, places and defaults of the 36 limits. */
static void
check_limit_defaults(void)
{
	const struct webgpu_limit_info *info;
	struct webgpu_limits core;
	struct webgpu_limits compatibility;
	struct webgpu_limits limits;
	struct webgpu_limits before;
	uint64_t value;
	uint32_t index;
	uint32_t count;
	int same;

	count = (uint32_t)(sizeof(expected_limits) / sizeof(expected_limits[0]));
	check("count of limits", count == WEBGPU_LIMIT_COUNT);

	/* The defaults of both kinds of device. */
	memset(&core, 0, sizeof(core));
	webgpu_limits_default(0, &core);
	memset(&compatibility, 0, sizeof(compatibility));
	webgpu_limits_default(1, &compatibility);

	/* Each limit in turn. */
	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++) {
		info = webgpu_limit_info(index);
		if (info == NULL) {
			check("limit present", 0);
			continue;
		}

		same = strcmp(info->name, expected_limits[index].name) == 0;
		check(expected_limits[index].name, same);
		check("limit kind", info->wide == expected_limits[index].wide && info->alignment == expected_limits[index].alignment);
		check("limit table defaults", info->core == expected_limits[index].core && info->compatibility == expected_limits[index].compatibility);
		value = webgpu_limit_get(&core, index);
		check("core default", value == expected_limits[index].core);
		value = webgpu_limit_get(&compatibility, index);
		check("compatibility default", value == expected_limits[index].compatibility);
	}

	/* The members are where the names say. */
	check("first member", core.max_texture_dimension_1d == 8192);
	check("wide member", core.max_buffer_size == 268435456U);
	check("alignment member", core.min_storage_buffer_offset_alignment == 256);
	check("last member", core.max_compute_workgroups_per_dimension == 65535);

	/* No limit past the end. */
	info = webgpu_limit_info(WEBGPU_LIMIT_COUNT);
	check("past the end", info == NULL);
	value = webgpu_limit_get(&core, WEBGPU_LIMIT_COUNT);
	check("get past the end", value == 0);
	limits = core;
	before = core;
	webgpu_limit_set(&limits, WEBGPU_LIMIT_COUNT, 7);
	same = memcmp(&limits, &before, sizeof(limits)) == 0;
	check("set past the end", same);

	/* Each limit keeps its own value, so no two share a place. */
	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++)
		webgpu_limit_set(&limits, index, 1000U + index);
	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++) {
		value = webgpu_limit_get(&limits, index);
		check("set then get", value == 1000U + index);
	}

	/* A narrow limit holds no more than 32 bits, a wide one all 64. */
	webgpu_limit_set(&limits, 0, 0x100000001ULL);
	value = webgpu_limit_get(&limits, 0);
	check("narrow limit", value == UINT32_MAX);
	index = find_limit("maxBufferSize");
	webgpu_limit_set(&limits, index, UINT64_MAX);
	value = webgpu_limit_get(&limits, index);
	check("wide limit", value == UINT64_MAX);
}

/* Finds the index of a limit of the expected table. */
static uint32_t
find_limit(
	const char *name)
{
	uint32_t index;
	int same;

	/* The expected table has the order of the indices. */
	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++) {
		same = strcmp(expected_limits[index].name, name) == 0;
		if (same)
			return index;
	}

	return WEBGPU_LIMIT_COUNT;
}

/* Asks for one limit and checks the value after it. */
static void
request(
	const char *label,
	const struct webgpu_limits *adapter,
	const char *name,
	uint64_t value,
	struct webgpu_limits *limits,
	uint64_t after,
	const char *contains)
{
	struct webgpu_limits before;
	uint64_t got;
	uint32_t index;
	size_t length;
	int error;
	int same;

	before = *limits;
	length = strlen(name);
	error = webgpu_limit_request(adapter, name, length, value, limits, text, sizeof(text));

	/* A refusal leaves the limits as they were. */
	if (contains != NULL) {
		check_refused(label, error, contains);
		same = memcmp(limits, &before, sizeof(*limits)) == 0;
		check(label, same);
		return;
	}

	check_accepted(label, error);
	index = find_limit(name);
	got = webgpu_limit_get(limits, index);
	check(label, got == after);
}

/* Checks how the limits a page asks for become those of its device. */
static void
check_limit_requests(void)
{
	struct webgpu_limits adapter;
	struct webgpu_limits limits;
	uint32_t index;

	/* An adapter better than the defaults in a few limits. */
	webgpu_limits_default(0, &adapter);
	index = find_limit("maxBindGroups");
	webgpu_limit_set(&adapter, index, 8);
	index = find_limit("maxBufferSize");
	webgpu_limit_set(&adapter, index, 0x100000000ULL);
	index = find_limit("minUniformBufferOffsetAlignment");
	webgpu_limit_set(&adapter, index, 64);

	webgpu_limits_default(0, &limits);

	/* Names that are no limit. */
	request("unknown limit", &adapter, "maxFoo", 1, &limits, 0, "maxFoo");
	request("prefix of a limit", &adapter, "maxBindGroup", 1, &limits, 0, "maxBindGroup");
	request("empty name", &adapter, "", 1, &limits, 0, "unknown limit");

	/* A maximum: over the adapter is refused, under the default keeps it. */
	request("over the adapter", &adapter, "maxBindGroups", 9, &limits, 0, "maxBindGroups (9)");
	request("under the default", &adapter, "maxBindGroups", 2, &limits, 4, NULL);
	request("between", &adapter, "maxBindGroups", 6, &limits, 6, NULL);
	request("the adapter's", &adapter, "maxBindGroups", 8, &limits, 8, NULL);
	request("wide maximum", &adapter, "maxBufferSize", 0x80000000ULL, &limits, 0x80000000ULL, NULL);
	request("wide over", &adapter, "maxBufferSize", 0x100000001ULL, &limits, 0, "maxBufferSize (4294967297)");

	/* An alignment: under the adapter or not a power of two is refused. */
	request("alignment under the adapter", &adapter, "minUniformBufferOffsetAlignment", 32, &limits, 0, "32");
	request("alignment of zero", &adapter, "minUniformBufferOffsetAlignment", 0, &limits, 0, "(0)");
	request("alignment not a power", &adapter, "minUniformBufferOffsetAlignment", 96, &limits, 0, "power of two");
	request("alignment over the default", &adapter, "minUniformBufferOffsetAlignment", 512, &limits, 256, NULL);
	request("alignment between", &adapter, "minUniformBufferOffsetAlignment", 128, &limits, 128, NULL);
	request("alignment of the adapter", &adapter, "minUniformBufferOffsetAlignment", 64, &limits, 64, NULL);

	/* A compatibility device's zero stays zero. */
	webgpu_limits_default(1, &limits);
	request("zero kept", &adapter, "maxStorageBuffersInVertexStage", 0, &limits, 0, NULL);
	request("raised from zero", &adapter, "maxStorageBuffersInVertexStage", 8, &limits, 8, NULL);
}

/* Fills the description of a texture with no view formats. */
static struct webgpu_texture_shape
shape_make(
	enum webgpu_dimension dimension,
	enum webgpu_format format,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	uint32_t levels,
	uint32_t samples,
	uint32_t usage)
{
	struct webgpu_texture_shape shape;

	memset(&shape, 0, sizeof(shape));
	shape.dimension = dimension;
	shape.format = format;
	shape.size.width = width;
	shape.size.height = height;
	shape.size.layers = layers;
	shape.levels = levels;
	shape.samples = samples;
	shape.usage = usage;

	/* The shape is returned whole. */
	return shape;
}

/* Checks a texture: accepted when contains is NULL, else refused with it. */
static void
texture(
	const char *label,
	const struct webgpu_texture_shape *shape,
	uint32_t features,
	const char *contains)
{
	struct webgpu_limits limits;
	int compatibility;
	int error;

	/* The limits of the kind of device the features make. */
	compatibility = 0;
	if ((features & WEBGPU_FEATURE_CORE) == 0)
		compatibility = 1;
	webgpu_limits_default(compatibility, &limits);

	error = webgpu_texture_check(shape, &limits, features, text, sizeof(text));
	if (contains == NULL)
		check_accepted(label, error);
	else
		check_refused(label, error, contains);
}

/* Checks each rule of the creation of a texture. */
static void
check_texture_rules(void)
{
	const uint32_t core = WEBGPU_FEATURE_CORE;
	const uint32_t bc = WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC;
	const uint32_t tb = WEBGPU_TEXTURE_TEXTURE_BINDING;
	const uint32_t ra = WEBGPU_TEXTURE_RENDER_ATTACHMENT;
	const uint32_t sb = WEBGPU_TEXTURE_STORAGE_BINDING;
	struct webgpu_texture_shape shape;
	enum webgpu_format others[2];

	/* Rule 1: the format, the usage and the counts. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 64, 64, 1, 1, 1, tb);
	texture("a plain texture", &shape, core, NULL);
	shape.format = WEBGPU_FORMAT_NONE;
	texture("no format", &shape, core, "format");
	shape.format = WEBGPU_FORMAT_BC1_RGBA_UNORM;
	texture("bc without the feature", &shape, core, "bc1-rgba-unorm");
	texture("bc with the feature", &shape, bc, NULL);
	shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	shape.usage = 0;
	texture("no usage", &shape, core, "usage");
	shape.usage = 0x40;
	texture("unknown usage", &shape, core, "usage");
	shape.usage = 0x1f | 0x100;
	texture("unknown usage among known", &shape, core, "usage");
	shape.usage = tb;
	shape.size.width = 0;
	texture("no width", &shape, core, "size");
	shape.size.width = 64;
	shape.size.height = 0;
	texture("no height", &shape, core, "size");
	shape.size.height = 64;
	shape.size.layers = 0;
	texture("no layers", &shape, core, "size");
	shape.size.layers = 1;
	shape.levels = 0;
	texture("no levels", &shape, core, "mipLevelCount");
	shape.levels = 1;
	shape.samples = 0;
	texture("no samples", &shape, core, "sampleCount");
	shape.samples = 2;
	texture("two samples", &shape, core, "sampleCount (2)");
	shape.samples = 1;
	shape.dimension = (enum webgpu_dimension)7;
	texture("unknown dimension", &shape, core, "dimension");

	/* Rule 2: one dimension. */
	shape = shape_make(WEBGPU_DIMENSION_1D, WEBGPU_FORMAT_RGBA8UNORM, 8192, 1, 1, 1, 1, tb);
	texture("1d at the limit", &shape, core, NULL);
	texture("1d at the compatibility limit", &shape, 0, "8192");
	shape.size.width = 8193;
	texture("1d too wide", &shape, core, "8193");
	shape.size.width = 64;
	shape.size.height = 2;
	texture("1d tall", &shape, core, "height");
	shape.size.height = 1;
	shape.size.layers = 2;
	texture("1d layers", &shape, core, "layers");
	shape.size.layers = 1;
	shape.samples = 4;
	texture("1d multisampled", &shape, core, "sampleCount");
	shape.samples = 1;
	shape.levels = 2;
	texture("1d levels", &shape, core, "mipLevelCount");
	shape.levels = 1;
	shape.format = WEBGPU_FORMAT_BC1_RGBA_UNORM;
	texture("1d compressed", &shape, bc, "bc1-rgba-unorm");
	shape.format = WEBGPU_FORMAT_DEPTH16UNORM;
	texture("1d depth", &shape, core, "depth16unorm");
	shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	shape.usage = ra;
	texture("1d render attachment", &shape, core, "RENDER_ATTACHMENT");

	/* Rule 3: two dimensions. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8192, 8192, 256, 1, 1, tb);
	texture("2d at the limits", &shape, core, NULL);
	shape.size.width = 8193;
	texture("2d too wide", &shape, core, "8193");
	shape.size.width = 8192;
	shape.size.height = 8193;
	texture("2d too tall", &shape, core, "8193");
	shape.size.height = 8192;
	shape.size.layers = 257;
	texture("2d too many layers", &shape, core, "257");
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4097, 1, 1, 1, 1, tb);
	texture("2d over the compatibility limit", &shape, 0, "4097");

	/* Rule 4: three dimensions. */
	shape = shape_make(WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 2048, 2048, 2048, 1, 1, tb);
	texture("3d at the limit", &shape, core, NULL);
	shape.size.layers = 2049;
	texture("3d too deep", &shape, core, "2049");
	shape.size.layers = 16;
	shape.size.width = 2049;
	texture("3d too wide", &shape, core, "2049");
	shape.size.width = 16;
	shape.samples = 4;
	texture("3d multisampled", &shape, core, "sampleCount");
	shape.samples = 1;
	shape.format = WEBGPU_FORMAT_BC1_RGBA_UNORM;
	shape.size.height = 16;
	texture("3d compressed", &shape, bc, "bc1-rgba-unorm");
	shape.format = WEBGPU_FORMAT_STENCIL8;
	texture("3d stencil", &shape, core, "stencil8");

	/* Rule 5: blocks and the number of levels. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC7_RGBA_UNORM, 64, 64, 1, 1, 1, tb);
	texture("bc whole blocks", &shape, bc, NULL);
	shape.size.width = 65;
	texture("bc partial width", &shape, bc, "width (65)");
	shape.size.width = 64;
	shape.size.height = 62;
	texture("bc partial height", &shape, bc, "height (62)");
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 4, 1, 5, 1, tb);
	texture("all the levels", &shape, core, NULL);
	shape.levels = 6;
	texture("a level too many", &shape, core, "mipLevelCount (6)");
	shape = shape_make(WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 32, 6, 1, tb);
	texture("3d levels by depth", &shape, core, NULL);
	shape.levels = 7;
	texture("3d a level too many", &shape, core, "mipLevelCount (7)");

	/* Rule 6: four samples. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 4, ra);
	texture("multisampled", &shape, core, NULL);
	shape.levels = 2;
	texture("multisampled levels", &shape, core, "mipLevelCount");
	shape.levels = 1;
	shape.size.layers = 2;
	texture("multisampled layers", &shape, core, "layers");
	shape.size.layers = 1;
	shape.usage = tb;
	texture("multisampled without render", &shape, core, "RENDER_ATTACHMENT");
	shape.usage = ra | sb;
	texture("multisampled storage", &shape, core, "STORAGE_BINDING");
	shape.usage = ra;
	shape.format = WEBGPU_FORMAT_R32UINT;
	texture("format not multisampled", &shape, core, "multisample");
	shape.format = WEBGPU_FORMAT_RGBA8UINT;
	texture("uint multisampled in core", &shape, core, NULL);
	texture("uint not multisampled in compatibility", &shape, 0, "multisample");

	/* Rule 7: what the usage asks of the format. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8SNORM, 16, 16, 1, 1, 1, ra);
	texture("not renderable", &shape, core, "RENDER_ATTACHMENT");
	shape.format = WEBGPU_FORMAT_RG11B10UFLOAT;
	texture("rg11b10 without the feature", &shape, core, "rg11b10ufloat");
	texture("rg11b10 with the feature", &shape, core | WEBGPU_FEATURE_RG11B10_RENDERABLE, NULL);
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_R8UNORM, 16, 16, 1, 1, 1, sb);
	texture("not storable", &shape, core, "STORAGE_BINDING");
	shape.format = WEBGPU_FORMAT_BGRA8UNORM;
	texture("bgra8 storage without the feature", &shape, core, "STORAGE_BINDING");
	texture("bgra8 storage with the feature", &shape, core | WEBGPU_FEATURE_BGRA8_STORAGE, NULL);
	shape.format = WEBGPU_FORMAT_RG32FLOAT;
	texture("rg32 storage in core", &shape, core, NULL);
	texture("rg32 storage in compatibility", &shape, 0, "STORAGE_BINDING");

	/* Rule 8: the view formats. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 1, tb);
	others[0] = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	others[1] = WEBGPU_FORMAT_RGBA8UNORM;
	shape.view_formats = others;
	shape.view_format_count = 2;
	texture("view formats", &shape, core, NULL);
	others[1] = WEBGPU_FORMAT_BGRA8UNORM;
	texture("a view format that differs", &shape, core, "bgra8unorm");
	others[1] = WEBGPU_FORMAT_NONE;
	texture("a view format of none", &shape, core, "viewFormats");
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 16, 16, 1, 1, 1, tb);
	others[0] = WEBGPU_FORMAT_BC1_RGBA_UNORM_SRGB;
	shape.view_formats = others;
	shape.view_format_count = 1;
	texture("bc view formats", &shape, bc, NULL);

	/* A compatibility device views a texture in its own format only. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 1, tb);
	others[0] = WEBGPU_FORMAT_RGBA8UNORM;
	shape.view_formats = others;
	shape.view_format_count = 1;
	texture("own view format in compatibility", &shape, 0, NULL);
	others[0] = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	texture("srgb view format in compatibility", &shape, 0, "viewFormats");

	/* Rule 9: a transient attachment is only drawn into, one 2d level and layer. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 1, ra | WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT);
	texture("transient attachment", &shape, core, NULL);
	shape.samples = 4;
	texture("transient multisampled", &shape, core, NULL);
	shape.samples = 1;
	shape.usage = WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT;
	texture("transient alone", &shape, core, "TRANSIENT_ATTACHMENT");
	shape.usage = ra | WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT | tb;
	texture("transient with another usage", &shape, core, "TRANSIENT_ATTACHMENT");
	shape.usage = ra | WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT;
	others[0] = WEBGPU_FORMAT_RGBA8UNORM;
	shape.view_formats = others;
	shape.view_format_count = 1;
	texture("transient with view formats", &shape, core, "viewFormats");
	shape.view_format_count = 0;
	shape.levels = 2;
	texture("transient levels", &shape, core, "mipLevelCount");
	shape.levels = 1;
	shape.size.layers = 2;
	texture("transient layers", &shape, core, "layers");
	shape.size.layers = 1;
	shape.dimension = WEBGPU_DIMENSION_3D;
	texture("transient 3d", &shape, core, "2d");
}

/* Resolves a view that must be accepted. */
static void
view_good(
	const char *label,
	const struct webgpu_texture_shape *shape,
	const struct webgpu_view_shape *view,
	uint32_t features,
	struct webgpu_view_shape *resolved)
{
	int error;

	*resolved = *view;
	error = webgpu_view_resolve(shape, resolved, features, text, sizeof(text));
	check_accepted(label, error);
}

/* Resolves a view that must be refused and left as it was. */
static void
view_bad(
	const char *label,
	const struct webgpu_texture_shape *shape,
	const struct webgpu_view_shape *view,
	uint32_t features,
	const char *contains)
{
	struct webgpu_view_shape resolved;
	int error;
	int same;

	resolved = *view;
	error = webgpu_view_resolve(shape, &resolved, features, text, sizeof(text));
	check_refused(label, error, contains);
	same = memcmp(&resolved, view, sizeof(resolved)) == 0;
	check(label, same);
}

/* Checks the defaults of a view and each of its rules. */
static void
check_view_rules(void)
{
	const uint32_t core = WEBGPU_FEATURE_CORE;
	const uint32_t tb = WEBGPU_TEXTURE_TEXTURE_BINDING;
	const uint32_t ra = WEBGPU_TEXTURE_RENDER_ATTACHMENT;
	const uint32_t sb = WEBGPU_TEXTURE_STORAGE_BINDING;
	struct webgpu_texture_shape shape;
	struct webgpu_view_shape view;
	struct webgpu_view_shape out;
	enum webgpu_format others[1];

	/* A view that leaves everything out. */
	memset(&view, 0, sizeof(view));
	view.levels = WEBGPU_WHOLE;
	view.layers = WEBGPU_WHOLE;

	/* The defaults of a plain 2d texture. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 64, 64, 1, 7, 1, tb | ra);
	view_good("default view", &shape, &view, core, &out);
	check("default format", out.format == WEBGPU_FORMAT_RGBA8UNORM);
	check("default dimension", out.dimension == WEBGPU_VIEW_2D);
	check("default usage", out.usage == (tb | ra));
	check("default levels and layers", out.levels == 7 && out.layers == 1 && out.base_level == 0 && out.base_layer == 0);
	view.base_level = 3;
	view_good("levels after a base", &shape, &view, core, &out);
	check("the rest of the levels", out.levels == 4);
	view.base_level = 0;

	/* Layers make the default an array. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 64, 64, 12, 1, 1, tb);
	view.base_layer = 2;
	view_good("default array", &shape, &view, core, &out);
	check("array dimension", out.dimension == WEBGPU_VIEW_2D_ARRAY && out.layers == 10);
	view.base_layer = 0;
	view.dimension = WEBGPU_VIEW_2D;
	view_good("one layer of an array", &shape, &view, core, &out);
	check("2d takes one layer", out.layers == 1);
	view.dimension = WEBGPU_VIEW_CUBE;
	view_good("cube", &shape, &view, core, &out);
	check("cube takes six", out.layers == 6);
	view.dimension = WEBGPU_VIEW_CUBE_ARRAY;
	view.base_layer = 6;
	view_good("cube array", &shape, &view, core, &out);
	check("cube array takes the rest", out.layers == 6);
	view.base_layer = 0;
	view.dimension = WEBGPU_VIEW_DEFAULT;

	/* The defaults of 1d and 3d textures. */
	shape = shape_make(WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 8, 1, 1, tb);
	view_good("3d default", &shape, &view, core, &out);
	check("3d", out.dimension == WEBGPU_VIEW_3D && out.layers == 1);
	shape = shape_make(WEBGPU_DIMENSION_1D, WEBGPU_FORMAT_RGBA8UNORM, 8, 1, 1, 1, 1, tb);
	view_good("1d default", &shape, &view, core, &out);
	check("1d", out.dimension == WEBGPU_VIEW_1D && out.layers == 1);

	/* The format of one aspect of a depth and stencil format. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 8, 8, 1, 1, 1, tb | ra);
	view_good("both aspects", &shape, &view, core, &out);
	check("both aspects format", out.format == WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
	view.aspect = WEBGPU_ASPECT_DEPTH_ONLY;
	view_good("depth only", &shape, &view, core, &out);
	check("depth only format", out.format == WEBGPU_FORMAT_DEPTH24PLUS);
	view.format = WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8;
	view_bad("depth only of the whole format", &shape, &view, core, "format");
	view.format = WEBGPU_FORMAT_NONE;
	view.aspect = WEBGPU_ASPECT_STENCIL_ONLY;
	view_good("stencil only", &shape, &view, core, &out);
	check("stencil only format", out.format == WEBGPU_FORMAT_STENCIL8);
	shape.format = WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8;
	view.aspect = WEBGPU_ASPECT_DEPTH_ONLY;
	view_good("depth of d32s8", &shape, &view, core | WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8, &out);
	check("depth32float", out.format == WEBGPU_FORMAT_DEPTH32FLOAT);
	shape.format = WEBGPU_FORMAT_DEPTH16UNORM;
	view_good("depth of depth16unorm", &shape, &view, core, &out);
	check("depth16unorm", out.format == WEBGPU_FORMAT_DEPTH16UNORM);
	view.aspect = WEBGPU_ASPECT_STENCIL_ONLY;
	view_bad("stencil of a depth format", &shape, &view, core, "aspect");
	shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	view.aspect = WEBGPU_ASPECT_DEPTH_ONLY;
	view_bad("depth of a color format", &shape, &view, core, "aspect");
	view.aspect = (enum webgpu_aspect)9;
	view_bad("unknown aspect", &shape, &view, core, "aspect");
	view.aspect = WEBGPU_ASPECT_ALL;

	/* The format must be the texture's or one of its view formats. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 64, 64, 1, 7, 1, tb | sb);
	view.format = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	view_bad("srgb not listed", &shape, &view, core, "rgba8unorm-srgb");
	others[0] = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	shape.view_formats = others;
	shape.view_format_count = 1;
	view_bad("srgb cannot be stored", &shape, &view, core, "STORAGE_BINDING");
	view.usage = tb;
	view_good("srgb sampled only", &shape, &view, core, &out);
	check("srgb format kept", out.format == WEBGPU_FORMAT_RGBA8UNORM_SRGB && out.usage == tb);
	view.format = WEBGPU_FORMAT_BGRA8UNORM;
	view_bad("another format", &shape, &view, core, "bgra8unorm");
	view.format = WEBGPU_FORMAT_NONE;

	/* The usage must be a part of the texture's. */
	view.usage = tb | ra;
	view_bad("usage the texture lacks", &shape, &view, core, "usage");
	view.usage = 0;
	shape.usage = tb | ra;
	view.usage = ra;
	view_good("part of the usage", &shape, &view, core, &out);
	view.usage = 0;

	/* The levels and layers must be inside the texture. */
	view.base_level = 7;
	view_bad("base level outside", &shape, &view, core, "mipLevel");
	view.base_level = 0;
	view.levels = 0;
	view_bad("no levels", &shape, &view, core, "mipLevelCount");
	view.base_level = 6;
	view.levels = 2;
	view_bad("levels past the end", &shape, &view, core, "mipLevel");
	view.base_level = 0;
	view.levels = WEBGPU_WHOLE;
	view.base_layer = 1;
	view_bad("base layer outside", &shape, &view, core, "arrayLayer");
	view.base_layer = 0;
	view.layers = 0;
	view_bad("no layers", &shape, &view, core, "arrayLayer");
	view.layers = 2;
	view_bad("layers past the end", &shape, &view, core, "arrayLayer");
	view.layers = WEBGPU_WHOLE;

	/* The dimension must suit the texture. */
	view.dimension = WEBGPU_VIEW_1D;
	view_bad("1d of 2d", &shape, &view, core, "dimension");
	view.dimension = WEBGPU_VIEW_3D;
	view_bad("3d of 2d", &shape, &view, core, "dimension");
	view.dimension = (enum webgpu_view_dimension)17;
	view_bad("unknown dimension", &shape, &view, core, "dimension");
	shape = shape_make(WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 8, 1, 1, tb);
	view.dimension = WEBGPU_VIEW_2D;
	view_bad("2d of 3d", &shape, &view, core, "dimension");
	shape = shape_make(WEBGPU_DIMENSION_1D, WEBGPU_FORMAT_RGBA8UNORM, 8, 1, 1, 1, 1, tb);
	view.dimension = WEBGPU_VIEW_2D_ARRAY;
	view_bad("2d array of 1d", &shape, &view, core, "dimension");

	/* Array sizes of 2d views. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 24, 1, 1, tb);
	view.dimension = WEBGPU_VIEW_2D;
	view.layers = 2;
	view_bad("2d of two layers", &shape, &view, core, "arrayLayer");
	view.dimension = WEBGPU_VIEW_CUBE;
	view.layers = 5;
	view_bad("cube of five", &shape, &view, core, "cube");
	view.layers = 7;
	view_bad("cube of seven", &shape, &view, core, "cube");
	view.dimension = WEBGPU_VIEW_CUBE_ARRAY;
	view.layers = 12;
	view_good("two cubes", &shape, &view, core, &out);
	view.layers = 11;
	view_bad("cube array of eleven", &shape, &view, core, "cube");
	view.layers = 12;
	view_bad("cube array in compatibility", &shape, &view, 0, "cube-array");
	view.layers = WEBGPU_WHOLE;
	shape.size.height = 8;
	view_bad("cube array not square", &shape, &view, core, "width");
	view.dimension = WEBGPU_VIEW_CUBE;
	view_bad("cube not square", &shape, &view, core, "width");

	/* A transient attachment is viewed with all of its usage. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 1, ra | WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT);
	view.dimension = WEBGPU_VIEW_DEFAULT;
	view.layers = WEBGPU_WHOLE;
	view.usage = 0;
	view_good("transient view", &shape, &view, core, &out);
	check("transient view usage", out.usage == (ra | WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT));
	view.usage = ra;
	view_bad("transient view of part of the usage", &shape, &view, core, "TRANSIENT_ATTACHMENT");

	/* A multisampled texture is viewed in 2d only. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 4, ra);
	view.dimension = WEBGPU_VIEW_DEFAULT;
	view_good("multisampled view", &shape, &view, core, &out);
	view.dimension = WEBGPU_VIEW_2D_ARRAY;
	view_bad("multisampled array view", &shape, &view, core, "multisample");
}

/* Checks the logical and physical sizes of the levels. */
static void
check_level_sizes(void)
{
	struct webgpu_texture_shape shape;
	struct webgpu_extent size;
	uint32_t most;

	/* A compressed 2d array: blocks round up, layers stay. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 64, 32, 3, 7, 1, WEBGPU_TEXTURE_TEXTURE_BINDING);
	webgpu_level_size(&shape, 0, 0, &size);
	check("level 0", size.width == 64 && size.height == 32 && size.layers == 3);
	webgpu_level_size(&shape, 4, 0, &size);
	check("level 4 logical", size.width == 4 && size.height == 2 && size.layers == 3);
	webgpu_level_size(&shape, 4, 1, &size);
	check("level 4 physical", size.width == 4 && size.height == 4 && size.layers == 3);
	webgpu_level_size(&shape, 6, 0, &size);
	check("level 6 logical", size.width == 1 && size.height == 1);
	webgpu_level_size(&shape, 6, 1, &size);
	check("level 6 physical", size.width == 4 && size.height == 4);

	/* A 1d texture keeps its height of one. */
	shape = shape_make(WEBGPU_DIMENSION_1D, WEBGPU_FORMAT_R8UNORM, 100, 1, 1, 1, 1, WEBGPU_TEXTURE_TEXTURE_BINDING);
	webgpu_level_size(&shape, 3, 0, &size);
	check("1d level 3", size.width == 12 && size.height == 1 && size.layers == 1);

	/* A 3d texture divides its depth. */
	shape = shape_make(WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_R8UNORM, 8, 4, 16, 5, 1, WEBGPU_TEXTURE_TEXTURE_BINDING);
	webgpu_level_size(&shape, 2, 0, &size);
	check("3d level 2", size.width == 2 && size.height == 1 && size.layers == 4);
	webgpu_level_size(&shape, 4, 1, &size);
	check("3d level 4", size.width == 1 && size.height == 1 && size.layers == 1);

	/* Sizes round down, and a level too far is one by one. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_R8UNORM, 5, 3, 2, 3, 1, WEBGPU_TEXTURE_TEXTURE_BINDING);
	webgpu_level_size(&shape, 1, 1, &size);
	check("odd sizes", size.width == 2 && size.height == 1 && size.layers == 2);
	webgpu_level_size(&shape, 40, 0, &size);
	check("a level past 32", size.width == 1 && size.height == 1 && size.layers == 2);

	/* The number of levels a size allows. */
	size.width = 4096;
	size.height = 1;
	size.layers = 1;
	most = webgpu_level_most(WEBGPU_DIMENSION_1D, &size);
	check("1d has one level", most == 1);
	size.width = 1;
	most = webgpu_level_most(WEBGPU_DIMENSION_2D, &size);
	check("one texel", most == 1);
	size.width = 8192;
	most = webgpu_level_most(WEBGPU_DIMENSION_2D, &size);
	check("8192 has 14", most == 14);
	size.width = 5;
	size.height = 3;
	most = webgpu_level_most(WEBGPU_DIMENSION_2D, &size);
	check("5 by 3 has 3", most == 3);
	size.width = 4;
	size.height = 4;
	size.layers = 64;
	most = webgpu_level_most(WEBGPU_DIMENSION_2D, &size);
	check("2d ignores layers", most == 3);
	size.layers = 32;
	most = webgpu_level_most(WEBGPU_DIMENSION_3D, &size);
	check("3d counts depth", most == 6);
}

/* Checks a region of a texture for a copy. */
static void
place(
	const char *label,
	const struct webgpu_texture_shape *shape,
	uint32_t level,
	uint32_t x,
	uint32_t y,
	uint32_t z,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	const char *contains)
{
	struct webgpu_extent origin;
	struct webgpu_extent size;
	int error;

	origin.width = x;
	origin.height = y;
	origin.layers = z;
	size.width = width;
	size.height = height;
	size.layers = layers;

	error = webgpu_copy_place_check(shape, level, &origin, &size, text, sizeof(text));
	if (contains == NULL)
		check_accepted(label, error);
	else
		check_refused(label, error, contains);
}

/* Checks the texture side of a copy. */
static void
check_copy_place(void)
{
	const uint32_t usage = WEBGPU_TEXTURE_COPY_DST;
	struct webgpu_texture_shape shape;

	/* A compressed 2d array. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 64, 64, 3, 7, 1, usage);
	place("whole level", &shape, 0, 0, 0, 0, 64, 64, 3, NULL);
	place("inner blocks", &shape, 0, 4, 4, 0, 60, 60, 1, NULL);
	place("origin in a block", &shape, 0, 2, 0, 0, 4, 4, 1, "multiple");
	place("size in a block", &shape, 0, 0, 0, 0, 4, 6, 1, "multiple");
	place("past the width", &shape, 0, 64, 0, 0, 4, 4, 1, "outside");
	place("past the height", &shape, 0, 0, 60, 0, 4, 8, 1, "outside");
	place("past the layers", &shape, 0, 0, 0, 2, 4, 4, 2, "outside");
	place("no such level", &shape, 7, 0, 0, 0, 4, 4, 1, "mipLevel (7)");
	place("the physical size of a small level", &shape, 5, 0, 0, 0, 4, 4, 1, NULL);
	place("past the physical size", &shape, 5, 0, 0, 0, 8, 4, 1, "outside");
	place("nothing", &shape, 0, 0, 0, 0, 0, 0, 0, NULL);
	place("nothing at the end", &shape, 0, 64, 64, 3, 0, 0, 0, NULL);

	/* A depth array: whole in width and height, any layers. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH16UNORM, 16, 16, 4, 2, 1, usage);
	place("depth whole", &shape, 0, 0, 0, 0, 16, 16, 4, NULL);
	place("depth one layer", &shape, 0, 0, 0, 2, 16, 16, 1, NULL);
	place("depth middle layers", &shape, 0, 0, 0, 1, 16, 16, 3, NULL);
	place("depth part of the width", &shape, 0, 0, 0, 0, 8, 16, 4, "whole");
	place("depth part of the height", &shape, 0, 0, 0, 0, 16, 8, 4, "whole");
	place("depth shifted", &shape, 0, 1, 0, 0, 15, 16, 4, "whole");
	place("depth of level 1", &shape, 1, 0, 0, 0, 8, 8, 4, NULL);
	place("depth layers past the end", &shape, 0, 0, 0, 3, 16, 16, 2, "outside");

	/* A multisampled texture is copied whole. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 4, usage);
	place("multisampled whole", &shape, 0, 0, 0, 0, 8, 8, 1, NULL);
	place("multisampled part", &shape, 0, 0, 0, 0, 4, 4, 1, "whole");

	/* A color texture takes any part. */
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 1, usage);
	place("color part", &shape, 0, 3, 5, 0, 7, 9, 1, NULL);
}

/* Runs the layout check of a copy of texels of 4 bytes in blocks of one. */
static int
layout_run(
	uint64_t offset,
	uint32_t row_bytes,
	uint32_t rows,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	uint64_t available,
	int aligned,
	uint64_t *needed)
{
	struct webgpu_layout layout;
	struct webgpu_extent size;
	int error;

	layout.offset = offset;
	layout.row_bytes = row_bytes;
	layout.rows = rows;
	size.width = width;
	size.height = height;
	size.layers = layers;

	error = webgpu_copy_layout_check(&layout, 1, 1, 4, &size, available, aligned, needed, text, sizeof(text));

	/* The answer of the check. */
	return error;
}

/* Checks the buffer side of a copy with examples. */
static void
check_copy_layout(void)
{
	const uint32_t none = WEBGPU_WHOLE;
	struct webgpu_layout layout;
	struct webgpu_extent size;
	uint64_t needed;
	int error;

	/* rgba8unorm, 65 by 3 by 1, rows of 512 bytes: 512 * 2 + 260. */
	needed = 0;
	error = layout_run(0, 512, none, 65, 3, 1, 1284, 1, &needed);
	check_accepted("the example", error);
	check("the example needs 1284", needed == 1284);
	error = layout_run(0, 512, none, 65, 3, 1, 1283, 1, &needed);
	check_refused("one byte short", error, "1284");
	error = layout_run(0, 260, none, 65, 3, 1, 1284, 1, &needed);
	check_refused("unaligned rows", error, "bytesPerRow (260) is not a multiple of 256");
	error = layout_run(0, 260, none, 65, 3, 1, 1284, 0, &needed);
	check_accepted("writeTexture rows", error);
	check("writeTexture needs 780", needed == 780);

	/* The offset. */
	error = layout_run(2, 512, none, 65, 3, 1, 4096, 1, &needed);
	check_refused("unaligned offset", error, "offset (2)");
	error = layout_run(2, 512, none, 65, 3, 1, 4096, 0, &needed);
	check_accepted("writeTexture offset", error);
	error = layout_run(8, 512, none, 65, 3, 1, 1292, 1, &needed);
	check_accepted("offset fits", error);
	error = layout_run(8, 512, none, 65, 3, 1, 1291, 1, &needed);
	check_refused("offset does not fit", error, "offset");

	/* Rows too short, too few, or left out. */
	error = layout_run(0, 256, none, 65, 3, 1, 4096, 1, &needed);
	check_refused("rows too short", error, "bytesPerRow (256)");
	error = layout_run(0, 512, 2, 65, 3, 1, 4096, 1, &needed);
	check_refused("too few rows", error, "rowsPerImage (2)");
	error = layout_run(0, none, none, 65, 3, 1, 4096, 1, &needed);
	check_refused("rows need bytesPerRow", error, "bytesPerRow");
	error = layout_run(0, 512, none, 65, 3, 2, 8192, 1, &needed);
	check_refused("images need rowsPerImage", error, "rowsPerImage");
	error = layout_run(0, none, 3, 65, 3, 2, 8192, 1, &needed);
	check_refused("images need bytesPerRow", error, "bytesPerRow");
	needed = 0;
	error = layout_run(0, none, none, 65, 1, 1, 260, 1, &needed);
	check_accepted("one row without strides", error);
	check("one row needs 260", needed == 260);

	/* Several images, and empty ones. */
	error = layout_run(0, 512, 4, 65, 3, 2, 512 * 4 + 512 * 2 + 260, 1, &needed);
	check_accepted("two images", error);
	check("two images need 3332", needed == 3332);
	error = layout_run(0, 512, 4, 65, 0, 2, 2048, 1, &needed);
	check_accepted("empty rows of two images", error);
	check("the first image is still counted", needed == 2048);
	error = layout_run(0, none, none, 65, 0, 2, 4096, 1, &needed);
	check_refused("empty rows still need strides", error, "bytesPerRow");
	error = layout_run(16, 512, none, 65, 3, 0, 16, 1, &needed);
	check_accepted("no layers", error);
	check("no layers need nothing", needed == 0);
	error = layout_run(20, 512, none, 65, 3, 0, 16, 1, &needed);
	check_refused("offset past the end", error, "offset");
	error = layout_run(0, 0, none, 0, 1, 1, 0, 1, &needed);
	check_accepted("no width", error);
	check("no width needs nothing", needed == 0);

	/* Compressed blocks of 4 by 4 and 8 bytes: 2 blocks wide, 3 rows. */
	layout.offset = 0;
	layout.row_bytes = 256;
	layout.rows = none;
	size.width = 8;
	size.height = 12;
	size.layers = 1;
	error = webgpu_copy_layout_check(&layout, 4, 4, 8, &size, 528, 1, &needed, text, sizeof(text));
	check_accepted("blocks", error);
	check("blocks need 528", needed == 528);
	size.width = 9;
	error = webgpu_copy_layout_check(&layout, 4, 4, 8, &size, 4096, 1, &needed, text, sizeof(text));
	check_refused("size not of blocks", error, "width (9)");
	size.width = 8;
	size.height = 10;
	error = webgpu_copy_layout_check(&layout, 4, 4, 8, &size, 4096, 1, &needed, text, sizeof(text));
	check_refused("height not of blocks", error, "height (10)");

	/* A format that cannot be copied. */
	size.height = 8;
	error = webgpu_copy_layout_check(&layout, 4, 4, 0, &size, 4096, 1, &needed, text, sizeof(text));
	check_refused("no bytes of a block", error, "copied");
}

/* Checks refusals that do not fit in their room, and the values in texts. */
static void
check_messages(void)
{
	struct webgpu_texture_shape shape;
	struct webgpu_limits limits;
	char small[8];
	int error;

	webgpu_limits_default(0, &limits);
	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 9000, 8, 1, 1, 1, WEBGPU_TEXTURE_TEXTURE_BINDING);

	/* A small buffer for the text is cut, not overrun. */
	memset(small, 'x', sizeof(small));
	error = webgpu_texture_check(&shape, &limits, WEBGPU_FEATURE_CORE, small, 4);
	check("small room", error == EINVAL && small[3] == '\0' && small[4] == 'x');
	memset(small, 'x', sizeof(small));
	error = webgpu_texture_check(&shape, &limits, WEBGPU_FEATURE_CORE, small, 0);
	check("no room", error == EINVAL && small[0] == 'x');

	/* The value and the limit are both in the text. */
	error = webgpu_texture_check(&shape, &limits, WEBGPU_FEATURE_CORE, text, sizeof(text));
	check_refused("too wide", error, "9000");
	error = webgpu_texture_check(&shape, &limits, WEBGPU_FEATURE_CORE, text, sizeof(text));
	check_refused("the limit is named", error, "8192");

	/* A name from a page is cut to a few bytes in the text. */
	error = webgpu_limit_request(&limits, "maxAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", 100, 1, &limits, text, sizeof(text));
	check("long name", error == EINVAL && strlen(text) < 128);
}

/* Compares the layout check with a count of the bytes, over small numbers. */
static void
check_layout_exhaustive(void)
{
	/* Blocks of one texel, and compressed ones. */
	check_layout_block(1, 1, 4);
	check_layout_block(4, 4, 8);
}

/* Runs every small size and stride for one kind of block. */
static void
check_layout_block(
	uint32_t block_width,
	uint32_t block_height,
	uint32_t block_bytes)
{
	struct webgpu_layout layout;
	struct webgpu_extent size;
	uint64_t needed;
	uint64_t slow;
	uint32_t wide;
	uint32_t high;
	uint32_t deep;
	uint32_t row_choice;
	uint32_t rows_choice;
	uint32_t last;
	int valid;
	int error;
	int same;

	for (wide = 0; wide < 4; wide++) {
		for (high = 0; high < 4; high++) {
			for (deep = 0; deep < 4; deep++) {
				for (row_choice = 0; row_choice < 3; row_choice++) {
					for (rows_choice = 0; rows_choice < 3; rows_choice++) {
						last = wide * block_bytes;

						/* Left out, exact, or with room to spare. */
						layout.offset = 16;
						layout.row_bytes = WEBGPU_WHOLE;
						if (row_choice == 1)
							layout.row_bytes = last;
						if (row_choice == 2)
							layout.row_bytes = last + 3;
						layout.rows = WEBGPU_WHOLE;
						if (rows_choice == 1)
							layout.rows = high;
						if (rows_choice == 2)
							layout.rows = high + 2;

						size.width = wide * block_width;
						size.height = high * block_height;
						size.layers = deep;

						/* Several rows or images need their strides. */
						valid = 1;
						if (layout.row_bytes == WEBGPU_WHOLE && (high > 1 || deep > 1))
							valid = 0;
						if (layout.rows == WEBGPU_WHOLE && deep > 1)
							valid = 0;

						slow = slow_needed(layout.row_bytes, layout.rows, wide, high, deep, block_bytes);
						needed = 12345;
						error = webgpu_copy_layout_check(&layout, block_width, block_height, block_bytes, &size, 16 + slow, 0, &needed, text, sizeof(text));
						if (!valid) {
							check("layout refused", error == EINVAL);
							continue;
						}

						same = error == 0 && needed == slow;
						if (!same)
							printf("     %u %u %u row %u rows %u: %llu not %llu (%s)\n", wide, high, deep,
							       layout.row_bytes, layout.rows, (unsigned long long)needed, (unsigned long long)slow, text);
						check("layout needs what the bytes take", same);

						/* A buffer one byte short is refused. */
						if (16 + slow > 0) {
							error = webgpu_copy_layout_check(&layout, block_width, block_height, block_bytes, &size, 16 + slow - 1, 0, &needed, text, sizeof(text));
							check("layout one byte short", error == EINVAL);
						}
					}
				}
			}
		}
	}

	text[0] = '\0';
}

/*
 * Places the start of each image and row, and each byte, and takes the end of
 * the furthest one.
 */
static uint64_t
slow_needed(
	uint32_t row_bytes,
	uint32_t rows,
	uint32_t blocks_wide,
	uint32_t blocks_high,
	uint32_t layers,
	uint32_t block_bytes)
{
	uint64_t end;
	uint64_t image;
	uint64_t row;
	uint32_t z;
	uint32_t y;
	uint32_t x;

	end = 0;
	for (z = 0; z < layers; z++) {
		/* The strides left out matter only where there is one image or row. */
		image = 0;
		if (z > 0)
			image = (uint64_t)z * rows * row_bytes;
		if (image > end)
			end = image;

		for (y = 0; y < blocks_high; y++) {
			row = image;
			if (y > 0)
				row += (uint64_t)y * row_bytes;
			if (row > end)
				end = row;

			for (x = 0; x < blocks_wide * block_bytes; x++) {
				if (row + x + 1 > end)
					end = row + x + 1;
			}
		}
	}

	return end;
}

/* Adds a number to a sum of 128 bits. */
static void
wide_add(
	struct wide *sum,
	uint64_t value)
{
	uint64_t low;

	low = sum->low + value;
	if (low < sum->low)
		sum->high++;
	sum->low = low;
}

/* Makes the product of a 64 bit number and a 32 bit one, in 128 bits. */
static void
wide_multiply(
	struct wide *product,
	uint64_t first,
	uint32_t second)
{
	uint64_t low_part;
	uint64_t high_part;

	/* The two halves of the first number, each times the second. */
	low_part = (first & 0xffffffffU) * second;
	high_part = (first >> 32) * second;

	product->low = low_part;
	product->high = high_part >> 32;
	wide_add(product, high_part << 32);
}

/* Runs the layout check over extreme numbers against an exact sum. */
static void
check_extreme_layout(void)
{
	static const uint32_t blocks[2][2] = {{1, 1}, {4, 4}};
	struct webgpu_layout layout;
	struct webgpu_extent size;
	struct wide total;
	struct wide with_offset;
	uint64_t needed;
	uint64_t available;
	uint64_t last;
	uint32_t index;
	uint32_t pick[6];
	uint32_t wide_blocks;
	uint32_t high_blocks;
	uint32_t block_width;
	uint32_t block_height;
	uint32_t block_bytes;
	uint32_t value;
	uint32_t count;
	int aligned;
	int valid;
	int fits;
	int error;

	/* 6 offsets, 6 buffers, 4 values of each of 6 other numbers, both kinds of alignment and of block. */
	count = 6U * 6U * 4096U * 2U * 2U;
	for (index = 0; index < count; index++) {
		value = index;
		layout.offset = extremes_64[value % 6U];
		value /= 6U;
		available = extremes_64[value % 6U];
		value /= 6U;
		pick[0] = value % 4U;
		value /= 4U;
		pick[1] = value % 4U;
		value /= 4U;
		pick[2] = value % 4U;
		value /= 4U;
		pick[3] = value % 4U;
		value /= 4U;
		pick[4] = value % 4U;
		value /= 4U;
		pick[5] = value % 4U;
		value /= 4U;
		aligned = (int)(value % 2U);
		value /= 2U;
		block_width = blocks[value % 2U][0];
		block_height = blocks[value % 2U][1];
		layout.row_bytes = extremes_32[pick[0]];
		layout.rows = extremes_32[pick[1]];
		size.width = extremes_32[pick[2]];
		size.height = extremes_32[pick[3]];
		size.layers = extremes_32[pick[4]];
		block_bytes = extremes_32[pick[5]];

		error = webgpu_copy_layout_check(&layout, block_width, block_height, block_bytes, &size, available, aligned, &needed, text, sizeof(text));

		/* The rules of the layout, one at a time. */
		valid = 1;
		if (block_bytes == 0)
			valid = 0;
		if (size.width % block_width != 0 || size.height % block_height != 0)
			valid = 0;
		wide_blocks = size.width / block_width;
		high_blocks = size.height / block_height;
		if (valid && aligned) {
			if (layout.offset % block_bytes != 0)
				valid = 0;
			if (layout.row_bytes != WEBGPU_WHOLE && layout.row_bytes % 256U != 0)
				valid = 0;
		}
		last = (uint64_t)wide_blocks * block_bytes;
		if (layout.row_bytes != WEBGPU_WHOLE && layout.row_bytes < last)
			valid = 0;
		if (layout.rows != WEBGPU_WHOLE && layout.rows < high_blocks)
			valid = 0;
		if (layout.row_bytes == WEBGPU_WHOLE && (high_blocks > 1 || size.layers > 1))
			valid = 0;
		if (layout.rows == WEBGPU_WHOLE && size.layers > 1)
			valid = 0;

		if (!valid) {
			check("extreme layout refused", error == EINVAL);
			continue;
		}

		/* The exact number of bytes in 128 bits. */
		total.high = 0;
		total.low = 0;
		if (size.layers > 1)
			wide_multiply(&total, (uint64_t)layout.row_bytes * layout.rows, size.layers - 1U);
		if (size.layers > 0 && high_blocks > 0) {
			if (high_blocks > 1)
				wide_add(&total, (uint64_t)layout.row_bytes * (high_blocks - 1U));
			wide_add(&total, last);
		}
		fits = 0;
		if (total.high == 0) {
			with_offset = total;
			wide_add(&with_offset, layout.offset);
			if (with_offset.high == 0 && with_offset.low <= available)
				fits = 1;
		}

		if (fits)
			check("extreme layout accepted", error == 0 && needed == total.low);
		else
			check("extreme layout too large", error == EINVAL);
	}

	text[0] = '\0';
}

/* Runs the check of a copy region over extreme numbers. */
static void
check_extreme_place(void)
{
	struct webgpu_texture_shape shape;
	struct webgpu_extent origin;
	struct webgpu_extent size;
	uint32_t index;
	uint32_t value;
	uint32_t level;
	int inside;
	int error;

	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 1, 1, 1, WEBGPU_TEXTURE_COPY_DST);

	/* 4 values of the level and of the six numbers of the region. */
	for (index = 0; index < 16384U; index++) {
		value = index;
		level = extremes_32[value % 4U];
		value /= 4U;
		origin.width = extremes_32[value % 4U];
		value /= 4U;
		origin.height = extremes_32[value % 4U];
		value /= 4U;
		origin.layers = extremes_32[value % 4U];
		value /= 4U;
		size.width = extremes_32[value % 4U];
		value /= 4U;
		size.height = extremes_32[value % 4U];
		value /= 4U;
		size.layers = extremes_32[value % 4U];

		error = webgpu_copy_place_check(&shape, level, &origin, &size, text, sizeof(text));

		inside = 0;
		if (level == 0 &&
		    (uint64_t)origin.width + size.width <= 16U &&
		    (uint64_t)origin.height + size.height <= 16U &&
		    (uint64_t)origin.layers + size.layers <= 1U)
			inside = 1;
		if (inside)
			check("extreme place accepted", error == 0);
		else
			check("extreme place refused", error == EINVAL);
	}

	text[0] = '\0';
}

/* Runs the creation check over extreme numbers. */
static void
check_extreme_texture(void)
{
	struct webgpu_texture_shape shape;
	struct webgpu_limits limits;
	struct webgpu_extent size;
	struct webgpu_extent physical;
	uint32_t index;
	uint32_t value;
	uint32_t most;
	uint32_t level;
	int dimension;
	int error;

	webgpu_limits_default(0, &limits);

	/* Each dimension with 4 values of each number. */
	for (index = 0; index < 3U * 16384U; index++) {
		value = index;
		dimension = (int)(value % 3U);
		value /= 3U;
		shape = shape_make((enum webgpu_dimension)dimension, WEBGPU_FORMAT_R8UNORM, 1, 1, 1, 1, 1, 1);
		shape.size.width = extremes_32[value % 4U];
		value /= 4U;
		shape.size.height = extremes_32[value % 4U];
		value /= 4U;
		shape.size.layers = extremes_32[value % 4U];
		value /= 4U;
		shape.levels = extremes_32[value % 4U];
		value /= 4U;
		shape.samples = extremes_32[value % 4U];
		value /= 4U;
		shape.usage = extremes_32[value % 4U];
		value /= 4U;

		error = webgpu_texture_check(&shape, &limits, WEBGPU_FEATURE_CORE, text, sizeof(text));
		check("extreme texture answered", error == 0 || error == EINVAL);

		/* A size past every limit is never accepted. */
		if (shape.size.width >= 0x80000000U)
			check("extreme width refused", error == EINVAL);

		/* The level sizes and the level count take any numbers. */
		size = shape.size;
		most = webgpu_level_most((enum webgpu_dimension)dimension, &size);
		check("level count in range", most <= 32U);
		for (level = 0; level < 4; level++) {
			webgpu_level_size(&shape, extremes_32[level], 1, &physical);
			webgpu_level_size(&shape, extremes_32[level], 0, &physical);
		}
	}

	text[0] = '\0';
}

/* Runs the view rules over extreme ranges. */
static void
check_extreme_view(void)
{
	struct webgpu_texture_shape shape;
	struct webgpu_view_shape view;
	uint32_t index;
	uint32_t value;
	uint32_t levels;
	uint32_t layers;
	uint32_t base_level;
	uint32_t base_layer;
	int inside;
	int error;

	shape = shape_make(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_R8UNORM, 8, 8, 6, 4, 1, WEBGPU_TEXTURE_TEXTURE_BINDING);

	/* 4 values of each of the four numbers of the range. */
	for (index = 0; index < 256U; index++) {
		value = index;
		memset(&view, 0, sizeof(view));
		view.dimension = WEBGPU_VIEW_2D_ARRAY;
		view.base_level = extremes_32[value % 4U];
		value /= 4U;
		view.levels = extremes_32[value % 4U];
		value /= 4U;
		view.base_layer = extremes_32[value % 4U];
		value /= 4U;
		view.layers = extremes_32[value % 4U];

		/* The defaults take the rest of the texture. */
		base_level = view.base_level;
		base_layer = view.base_layer;
		levels = view.levels;
		if (levels == WEBGPU_WHOLE) {
			levels = 0;
			if (base_level < 4U)
				levels = 4U - base_level;
		}
		layers = view.layers;
		if (layers == WEBGPU_WHOLE) {
			layers = 0;
			if (base_layer < 6U)
				layers = 6U - base_layer;
		}

		inside = 0;
		if (levels >= 1U && layers >= 1U &&
		    (uint64_t)base_level + levels <= 4U &&
		    (uint64_t)base_layer + layers <= 6U)
			inside = 1;

		error = webgpu_view_resolve(&shape, &view, WEBGPU_FEATURE_CORE, text, sizeof(text));
		if (inside)
			check("extreme view accepted", error == 0);
		else
			check("extreme view refused", error == EINVAL);
	}

	text[0] = '\0';
}

/* Asks for every limit with extreme values. */
static void
check_extreme_limits(void)
{
	struct webgpu_limits adapter;
	struct webgpu_limits limits;
	uint64_t value;
	uint64_t have;
	uint32_t index;
	uint32_t pick;
	size_t length;
	int error;
	int good;

	webgpu_limits_default(0, &adapter);

	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++) {
		have = expected_limits[index].core;
		for (pick = 0; pick < EXTREMES_64; pick++) {
			value = extremes_64[pick];
			webgpu_limits_default(0, &limits);
			length = strlen(expected_limits[index].name);
			error = webgpu_limit_request(&adapter, expected_limits[index].name, length, value, &limits, text, sizeof(text));

			/* A maximum is at most the adapter's; an alignment at least it and a power of two. */
			good = 0;
			if (!expected_limits[index].alignment) {
				if (value <= have)
					good = 1;
			} else if (value >= have && (value & (value - 1U)) == 0) {
				good = 1;
			}
			if (good)
				check("extreme limit accepted", error == 0);
			else
				check("extreme limit refused", error == EINVAL);

			webgpu_limit_set(&limits, index, value);
		}
	}

	text[0] = '\0';
}

/* Compares the C table with the rows of the file of properties. */
static void
check_table_file(void)
{
	const char *path;
	char *source;
	char *line;
	char *next;
	int rows;

	path = getenv("WEBGPU_FORMATS");
	if (path == NULL || path[0] == '\0') {
		printf("SKIP the table against a file (set WEBGPU_FORMATS)\n");
		return;
	}

	source = read_file(path);
	if (source == NULL) {
		check("the file of properties is readable", 0);
		section_end("table against the file");
		return;
	}

	/* Each line that is not a comment is one format. */
	rows = 0;
	for (line = source; line != NULL; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next = '\0';
			next++;
		}

		if (line[0] == '#' || line[0] == '\0')
			continue;

		check_table_row(line);
		rows++;
	}

	check("57 rows in the file", rows == 57);
	free(source);
	printf("     compared %d rows\n", rows);
	section_end("table against the file");
}

/* Splits a line at each bar into its fields. */
static int
split_fields(
	char *line,
	char **fields,
	int most)
{
	char *bar;
	int count;

	count = 0;
	while (count < most) {
		fields[count] = line;
		count++;
		bar = strchr(line, '|');
		if (bar == NULL)
			break;

		*bar = '\0';
		line = bar + 1;
	}

	return count;
}

/*
 * Compares one line of the file with its row.  The fields are: group, name,
 * block, bytes of a block, sample type, components, storage, read-write
 * storage, render, blend, resolve, render cost, render alignment, multisample,
 * depth bytes, depth out, depth in, stencil, unencoded name, feature.
 */
static void
check_table_row(
	char *line)
{
	static const uint32_t ability_fields[] = {6, 7, 8, 9, 13, 10, 15, 16};
	static const uint32_t ability_bits[] = {
		WEBGPU_CAN_STORE, WEBGPU_CAN_STORE_BOTH, WEBGPU_CAN_RENDER, WEBGPU_CAN_BLEND,
		WEBGPU_CAN_MULTISAMPLE, WEBGPU_CAN_RESOLVE, WEBGPU_CAN_COPY_DEPTH_OUT, WEBGPU_CAN_COPY_DEPTH_IN
	};
	const struct webgpu_format_info *info;
	enum webgpu_format format;
	enum webgpu_format unencoded;
	enum webgpu_sample_type sample;
	char *fields[24];
	char label[96];
	unsigned long width;
	unsigned long height;
	uint32_t abilities;
	uint32_t aspects;
	uint32_t feature;
	uint32_t index;
	size_t length;
	char *end;
	int count;
	int same;

	count = split_fields(line, fields, 24);
	if (count != 20) {
		check("20 fields", 0);
		return;
	}

	snprintf(label, sizeof(label), "file row %s", fields[1]);
	length = strlen(fields[1]);
	format = webgpu_format_find(fields[1], length);
	info = webgpu_format_info(format);
	if (info == NULL) {
		check(label, 0);
		return;
	}

	/* The name and the block. */
	same = strcmp(info->name, fields[1]) == 0;
	width = strtoul(fields[2], &end, 10);
	height = 0;
	if (*end == 'x')
		height = strtoul(end + 1, NULL, 10);
	if (info->block_width != width || info->block_height != height)
		same = 0;
	if (info->block_bytes != strtoul(fields[3], NULL, 10))
		same = 0;
	check(label, same);

	/* The sample type. */
	sample = WEBGPU_SAMPLE_NONE;
	if (strcmp(fields[4], "float") == 0)
		sample = WEBGPU_SAMPLE_FLOAT;
	if (strcmp(fields[4], "unfilterable-float") == 0)
		sample = WEBGPU_SAMPLE_UNFILTERABLE_FLOAT;
	if (strcmp(fields[4], "uint") == 0)
		sample = WEBGPU_SAMPLE_UINT;
	if (strcmp(fields[4], "sint") == 0)
		sample = WEBGPU_SAMPLE_SINT;
	check(label, info->sample == sample);

	/* The numbers; an empty field is zero. */
	check(label, info->components == strtoul(fields[5], NULL, 10));
	check(label, info->render_cost == strtoul(fields[11], NULL, 10));
	check(label, info->render_alignment == strtoul(fields[12], NULL, 10));
	check(label, info->depth_bytes == strtoul(fields[14], NULL, 10));

	/* What it can do. */
	abilities = 0;
	for (index = 0; index < sizeof(ability_fields) / sizeof(ability_fields[0]); index++) {
		if (strcmp(fields[ability_fields[index]], "1") == 0)
			abilities |= ability_bits[index];
	}
	check(label, info->abilities == abilities);

	/* The aspects: the stencil field and the group and name. */
	aspects = WEBGPU_ASPECT_COLOR;
	if (strcmp(fields[0], "s") == 0 || strcmp(fields[0], "u") == 0) {
		aspects = 0;
		same = strncmp(fields[1], "depth", 5) == 0;
		if (same)
			aspects |= WEBGPU_ASPECT_DEPTH;
		if (strcmp(fields[17], "1") == 0)
			aspects |= WEBGPU_ASPECT_STENCIL;
	}
	check(label, info->aspects == aspects);

	/* The form without -srgb; empty for the name itself. */
	unencoded = format;
	if (fields[18][0] != '\0') {
		length = strlen(fields[18]);
		unencoded = webgpu_format_find(fields[18], length);
	}
	check(label, info->unencoded == unencoded);

	/* The feature it needs. */
	feature = 0;
	if (strcmp(fields[19], "texture-compression-bc") == 0)
		feature = WEBGPU_FEATURE_COMPRESSION_BC;
	if (strcmp(fields[19], "depth32float-stencil8") == 0)
		feature = WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8;
	check(label, info->feature == feature);
}

/* Reads a whole file as a string; NULL when it cannot be read. */
static char *
read_file(
	const char *path)
{
	FILE *file;
	char *source;
	size_t size;

	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;

	source = malloc(1024 * 1024);
	if (source == NULL) {
		fclose(file);
		return NULL;
	}

	size = fread(source, 1, 1024 * 1024 - 1, file);
	source[size] = '\0';
	fclose(file);

	return source;
}

/* Compares the limits, format names and usages with the interface file. */
static void
check_interface_file(void)
{
	const char *path;
	char *source;

	path = getenv("WEBGPU_IDL");
	if (path == NULL || path[0] == '\0') {
		printf("SKIP the interface file (set WEBGPU_IDL)\n");
		return;
	}

	source = read_file(path);
	if (source == NULL) {
		check("the interface file is readable", 0);
		section_end("interface file");
		return;
	}

	check_interface_limits(source);
	check_interface_formats(source);
	check_interface_usages(source);
	free(source);
	section_end("interface file");
}

/* Compares the names, order and widths of GPUSupportedLimits. */
static void
check_interface_limits(
	const char *source)
{
	const struct webgpu_limit_info *info;
	const char *cursor;
	const char *end;
	const char *name;
	const char *stop;
	size_t length;
	uint32_t index;
	int wide;
	int same;

	cursor = strstr(source, "interface GPUSupportedLimits {");
	if (cursor == NULL) {
		check("GPUSupportedLimits present", 0);
		return;
	}
	end = strstr(cursor, "};");

	/* One attribute for each limit, in the order of the indices. */
	for (index = 0; ; index++) {
		cursor = strstr(cursor, "readonly attribute unsigned long ");
		if (cursor == NULL || cursor > end)
			break;

		cursor += strlen("readonly attribute unsigned long ");
		wide = 0;
		same = strncmp(cursor, "long ", 5) == 0;
		if (same) {
			wide = 1;
			cursor += 5;
		}
		name = cursor;
		stop = strchr(name, ';');
		length = (size_t)(stop - name);

		info = webgpu_limit_info(index);
		if (info == NULL) {
			check("more limits than in the table", 0);
			break;
		}
		same = strlen(info->name) == length && strncmp(info->name, name, length) == 0;
		check(info->name, same);
		check("limit width", info->wide == wide);
		cursor = stop;
	}

	check("36 limits in the interface", index == 36U);
}

/* Compares the names of GPUTextureFormat with those of the table. */
static void
check_interface_formats(
	const char *source)
{
	static const char *const left_out[] = {"r16unorm", "r16snorm", "rg16unorm", "rg16snorm", "rgba16unorm", "rgba16snorm"};
	enum webgpu_format format;
	const char *comment;
	const char *cursor;
	const char *end;
	const char *name;
	const char *stop;
	size_t length;
	uint32_t index;
	int found;
	int outside;
	int same;

	cursor = strstr(source, "enum GPUTextureFormat {");
	if (cursor == NULL) {
		check("GPUTextureFormat present", 0);
		return;
	}
	end = strstr(cursor, "};");

	/* Each quoted name is found, or is one of those left out on purpose. */
	found = 0;
	for (;;) {
		name = strchr(cursor, '"');
		if (name == NULL || name > end)
			break;

		/* The quotes of a comment name no format. */
		comment = strstr(cursor, "//");
		if (comment != NULL && comment < name) {
			cursor = strchr(comment, '\n');
			continue;
		}

		name++;
		stop = strchr(name, '"');
		length = (size_t)(stop - name);
		cursor = stop + 1;

		format = webgpu_format_find(name, length);
		if (format != WEBGPU_FORMAT_NONE) {
			found++;
			continue;
		}

		outside = 0;
		same = strncmp(name, "etc2-", 5) == 0 || strncmp(name, "eac-", 4) == 0 || strncmp(name, "astc-", 5) == 0;
		if (same)
			outside = 1;
		for (index = 0; index < sizeof(left_out) / sizeof(left_out[0]); index++) {
			same = strlen(left_out[index]) == length && strncmp(left_out[index], name, length) == 0;
			if (same)
				outside = 1;
		}
		if (!outside)
			printf("     missing format %.*s\n", (int)length, name);
		check("a format of the interface is in the table", outside);
	}

	check("57 names of the interface are in the table", found == 57);
}

/* Compares the values of GPUTextureUsage. */
static void
check_interface_usages(
	const char *source)
{
	static const char *const names[] = {
		"COPY_SRC", "COPY_DST", "TEXTURE_BINDING", "STORAGE_BINDING", "RENDER_ATTACHMENT", "TRANSIENT_ATTACHMENT"
	};
	static const uint32_t values[] = {
		WEBGPU_TEXTURE_COPY_SRC, WEBGPU_TEXTURE_COPY_DST, WEBGPU_TEXTURE_TEXTURE_BINDING,
		WEBGPU_TEXTURE_STORAGE_BINDING, WEBGPU_TEXTURE_RENDER_ATTACHMENT, WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT
	};
	char wanted[96];
	const char *cursor;
	const char *found;
	const char *equals;
	uint32_t all;
	uint32_t index;
	unsigned long value;

	cursor = strstr(source, "namespace GPUTextureUsage {");
	if (cursor == NULL) {
		check("GPUTextureUsage present", 0);
		return;
	}

	all = 0;
	for (index = 0; index < 6; index++) {
		snprintf(wanted, sizeof(wanted), "GPUFlagsConstant %s ", names[index]);
		found = strstr(cursor, wanted);
		if (found == NULL) {
			check(names[index], 0);
			continue;
		}
		equals = strchr(found, '=');
		value = strtoul(equals + 1, NULL, 0);
		check(names[index], value == values[index]);
		all |= values[index];
	}

	check("the known usages", all == WEBGPU_TEXTURE_USAGES);
}
