/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of textureLoad, textureStore and the questions about a texture:
 * loads of every kind of texture with coordinates, levels, layers and sample
 * numbers inside and outside, stores of every texel format with the writes
 * outside left out, the sizes and counts, an average written into a storage
 * texture, a discarded store and external textures.
 *
 * What is expected is worked out here from the WGSL specification.  A load
 * outside may give any texel inside; the translation holds each number to the
 * last one, a negative number being large as u32, and the cases expect that.
 * The translations are given the places wgsl_emit_bindings numbers, so each
 * case's rows are written out by hand in the order of its declarations.
 */

#include "browser-wgsl-emit-host-test.h"

#include <vulkan/vulkan.h>

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The most characters of a source and of a label. */
#define TEXEL_SOURCE		2048U
#define TEXEL_TEXT		128U

/* The reasons nvrtx's front end refuses a storage image with: in a compute shader, and in a fragment one. */
#define TEXEL_NVRTX_COMPUTE	"image or sampler access in a compute shader"
#define TEXEL_NVRTX_STORE	"instruction with execution semantics is not lowered"

/* The text the translation refuses a storage texture of a format it has not with. */
#define TEXEL_REFUSED		"this storage texture needs a feature that is not available"

/* The side of a picture. */
#define TEXEL_SIDE		16U

/* One texel format, what is stored and what bytes it becomes. */
struct texel_format {
	const char *name;		/* WGSL's */
	uint32_t format;		/* VkFormat */
	const char *value;		/* the vec4 stored */
	uint32_t words;			/* the words of one texel */
	uint32_t expected[4];
};

static const struct texel_format texel_formats[] = {
	{ "rgba8unorm", VK_FORMAT_R8G8B8A8_UNORM, "vec4f(0.2, 0.4, 0.6, 1.0)", 1U, { 0xff996633U } },
	{ "rgba8snorm", VK_FORMAT_R8G8B8A8_SNORM, "vec4f(1.0, -1.0, 0.0, 1.0)", 1U, { 0x7f00817fU } },
	{ "rgba8uint", VK_FORMAT_R8G8B8A8_UINT, "vec4u(1u, 2u, 3u, 250u)", 1U, { 0xfa030201U } },
	{ "rgba8sint", VK_FORMAT_R8G8B8A8_SINT, "vec4i(-1, 2, -128, 127)", 1U, { 0x7f8002ffU } },
	{ "rgba16uint", VK_FORMAT_R16G16B16A16_UINT, "vec4u(1u, 65535u, 3u, 4u)", 2U, { 0xffff0001U, 0x00040003U } },
	{ "rgba16sint", VK_FORMAT_R16G16B16A16_SINT, "vec4i(-2, 5, -32768, 32767)", 2U, { 0x0005fffeU, 0x7fff8000U } },
	{ "rgba16float", VK_FORMAT_R16G16B16A16_SFLOAT, "vec4f(1.0, -2.0, 0.5, 4.0)", 2U, { 0xc0003c00U, 0x44003800U } },
	{ "r32uint", VK_FORMAT_R32_UINT, "vec4u(0xdeadbeefu, 1u, 1u, 1u)", 1U, { 0xdeadbeefU } },
	{ "r32sint", VK_FORMAT_R32_SINT, "vec4i(-7, 1, 1, 1)", 1U, { 0xfffffff9U } },
	{ "r32float", VK_FORMAT_R32_SFLOAT, "vec4f(1.5, 9.0, 9.0, 9.0)", 1U, { 0x3fc00000U } },
	{ "rg32uint", VK_FORMAT_R32G32_UINT, "vec4u(11u, 22u, 1u, 1u)", 2U, { 11U, 22U } },
	{ "rg32sint", VK_FORMAT_R32G32_SINT, "vec4i(-3, 4, 1, 1)", 2U, { 0xfffffffdU, 4U } },
	{ "rg32float", VK_FORMAT_R32G32_SFLOAT, "vec4f(2.0, -0.5, 1.0, 1.0)", 2U, { 0x40000000U, 0xbf000000U } },
	{ "rgba32uint", VK_FORMAT_R32G32B32A32_UINT, "vec4u(1u, 2u, 3u, 4u)", 4U, { 1U, 2U, 3U, 4U } },
	{ "rgba32sint", VK_FORMAT_R32G32B32A32_SINT, "vec4i(-1, -2, 3, 4)", 4U, { 0xffffffffU, 0xfffffffeU, 3U, 4U } },
	{ "rgba32float", VK_FORMAT_R32G32B32A32_SFLOAT, "vec4f(1.0, 2.0, -4.0, 0.25)", 4U,
	  { 0x3f800000U, 0x40000000U, 0xc0800000U, 0x3e800000U } }
};

static int texel_compute(const char *name, const char *source, struct emit_resource *resources, uint32_t count, const uint32_t groups[3]);
static void texel_buffer(struct emit_resource *resource, uint32_t binding, void *data, size_t size);
static void texel_picture(struct emit_resource *resource, uint32_t kind, uint32_t binding, uint32_t format, void *data, size_t size, uint32_t width, uint32_t height, uint32_t layers);
static void texel_compare(const char *name, const uint32_t *given, const uint32_t *expected, uint32_t words);
static void texel_compare_floats(const char *name, const float *given, const float *expected, uint32_t words);
static void texel_loads(void);
static void texel_loads_others(void);
static void texel_stores(void);
static void texel_reads(void);
static void texel_writes_outside(void);
static void texel_questions(void);
static void texel_questions_others(void);
static void texel_average(void);
static void texel_discard(void);
static void texel_external(void);

/*
 * Runs the cases of the loads, the stores and the questions about textures.
 */
void
emit_texel_cases(void)
{
	/* Each given the places of the list of the bindings. */
	emit_list_bindings(1);
	texel_loads();
	texel_loads_others();
	texel_stores();
	texel_reads();
	texel_writes_outside();
	texel_questions();
	texel_questions_others();
	texel_average();
	texel_discard();
	texel_external();

	/* A phony of a texture or a sampler writes nothing. */
	(void)emit_only("texel-phony",
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"@group(0) @binding(2) var w: texture_storage_2d<r32float, write>;\n"
		"fn f(u: texture_2d<f32>, q: sampler) { _ = u; _ = q; }\n"
		"@fragment fn fs() -> @location(0) vec4f { _ = t; _ = s; _ = w; f(t, s); return vec4f(); }\n",
		NULL);

	/* A format that needs a feature this browser has not. */
	emit_refused("texel-bgra",
		"@group(0) @binding(0) var t: texture_storage_2d<bgra8unorm, write>;\n"
		"@compute @workgroup_size(1) fn main() { textureStore(t, vec2i(0), vec4f()); }\n",
		ENOTSUP, TEXEL_REFUSED);
	emit_list_bindings(0);
}

/*
 * Translates the compute entry of a source, reads it with the drivers' front
 * ends, which may refuse a storage image or a texture in it, and runs it over
 * the resources; 1 when it ran.
 */
static int
texel_compute(
	const char *name,
	const char *source,
	struct emit_resource *resources,
	uint32_t count,
	const uint32_t groups[3])
{
	struct wgsl_emitted emitted;
	int complaints;
	int translated;
	int status;
	int passed;
	int device;

	/* The module, read by the drivers. */
	translated = emit_words(name, source, NULL, 0U, &emitted);
	if (!translated)
		return 0;
	emit_driver_refuses_by("nvrtx", TEXEL_NVRTX_COMPUTE);
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	passed = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
	device = emit_with_device();
	if (!passed || !device) {
		wgsl_emitted_release(&emitted);
		return 0;
	}

	/* The run, with no message of the validation layer. */
	complaints = emit_device_complaints();
	status = emit_device_compute(emitted.words, emitted.count, resources, count, groups);
	emit_check(name, status == 0 && emit_device_complaints() == complaints, "not run on the device");
	wgsl_emitted_release(&emitted);

	/* Succeeded or not: whether there is anything to compare. */
	return status == 0;
}

/* The output's storage buffer. */
static void
texel_buffer(
	struct emit_resource *resource,
	uint32_t binding,
	void *data,
	size_t size)
{
	/* Written back after the run. */
	memset(resource, 0, sizeof(*resource));
	resource->kind = EMIT_STORAGE;
	resource->binding = binding;
	resource->data = data;
	resource->size = size;
}

/* A texture or a storage texture of one level and one sample. */
static void
texel_picture(
	struct emit_resource *resource,
	uint32_t kind,
	uint32_t binding,
	uint32_t format,
	void *data,
	size_t size,
	uint32_t width,
	uint32_t height,
	uint32_t layers)
{
	/* A 2D picture, an array when it has layers; the shape is changed after. */
	memset(resource, 0, sizeof(*resource));
	resource->kind = kind;
	resource->binding = binding;
	resource->format = format;
	resource->data = data;
	resource->size = size;
	resource->width = width;
	resource->height = height;
	resource->layers = layers;
	resource->levels = 1U;
	resource->samples = 1U;
}

/* Compares the words a run left, saying the first that differs. */
static void
texel_compare(
	const char *name,
	const uint32_t *given,
	const uint32_t *expected,
	uint32_t words)
{
	char detail[TEXEL_TEXT];
	uint32_t index;

	/* Word for word. */
	for (index = 0U; index < words; index++) {
		if (given[index] == expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %08x, not %08x", index, given[index], expected[index]);
		emit_check(name, 0, detail);
		return;
	}
}

/* Compares the f32 values a run left, saying the first that differs. */
static void
texel_compare_floats(
	const char *name,
	const float *given,
	const float *expected,
	uint32_t words)
{
	char detail[TEXEL_TEXT];
	uint32_t index;

	/* A load is exact. */
	for (index = 0U; index < words; index++) {
		if (given[index] == expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %g, not %g", index, (double)given[index], (double)expected[index]);
		emit_check(name, 0, detail);
		return;
	}
}

/*
 * Loads of sampled textures of one to three dimensions and of an array, with
 * levels, layers and coordinates inside and outside.
 */
static void
texel_loads(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var t2: texture_2d<f32>;\n"
		"@group(0) @binding(2) var t1: texture_1d<f32>;\n"
		"@group(0) @binding(3) var ta: texture_2d_array<f32>;\n"
		"@group(0) @binding(4) var t3: texture_3d<f32>;\n"
		"fn load(t: texture_2d<f32>, c: vec2i, level: i32) -> f32 { return textureLoad(t, c, level).x; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	o[0] = load(t2, vec2i(0, 0), 0);\n"
		"	o[1] = load(t2, vec2i(3, 3), 0);\n"
		"	o[2] = load(t2, vec2i(1, 2), 0);\n"
		"	o[3] = load(t2, vec2i(-1, 0), 0);\n"
		"	o[4] = load(t2, vec2i(10, 10), 0);\n"
		"	o[5] = textureLoad(t2, vec2u(0u, 0u), 1u).x;\n"
		"	o[6] = load(t2, vec2i(1, 1), 1);\n"
		"	o[7] = load(t2, vec2i(3, 3), 1);\n"
		"	o[8] = load(t2, vec2i(0, 0), 99);\n"
		"	o[9] = load(t2, vec2i(0, 0), -1);\n"
		"	o[10] = textureLoad(t1, 1, 0).x;\n"
		"	o[11] = textureLoad(t1, -1, 0).x;\n"
		"	o[12] = textureLoad(t1, 9u, 0u).x;\n"
		"	o[13] = textureLoad(ta, vec2i(0, 0), 1, 0).x;\n"
		"	o[14] = textureLoad(ta, vec2u(1u, 1u), 2, 0).x;\n"
		"	o[15] = textureLoad(ta, vec2i(0, 0), -1, 0).x;\n"
		"	o[16] = textureLoad(ta, vec2i(0, 0), 7u, 0).x;\n"
		"	o[17] = textureLoad(ta, vec2i(5, 0), 0, 0).x;\n"
		"	o[18] = textureLoad(t3, vec3i(1, 1, 1), 0).x;\n"
		"	o[19] = textureLoad(t3, vec3i(0, 0, 9), 0).x;\n"
		"	o[20] = textureLoad(t3, vec3i(-3, 0, 0), 0).x;\n"
		"	o[21] = textureLoad(t3, vec3u(1u, 0u, 2u), 0).y;\n"
		"	o[22] = textureLoad(t3, vec3u(1u, 0u, 2u), 0).w;\n"
		"}\n";
	static const float expected[23] = {
		1.0f, 16.0f, 10.0f, 4.0f, 16.0f, 101.0f, 104.0f, 104.0f, 101.0f, 101.0f,
		2.0f, 4.0f, 4.0f,
		104.0f, 111.0f, 108.0f, 108.0f, 101.0f,
		207.0f, 208.0f, 201.0f,
		0.0f, 1.0f
	};
	static float output[23];
	static float flat[20];
	static float line[4];
	static float layered[12];
	static float volume[12];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[5];
	uint32_t index;
	int ran;

	/* Level 0 counts from 1 and level 1 from 101; the others from their own. */
	for (index = 0U; index < 16U; index++)
		flat[index] = 1.0f + (float)index;
	for (index = 0U; index < 4U; index++) {
		flat[16U + index] = 101.0f + (float)index;
		line[index] = 1.0f + (float)index;
	}
	for (index = 0U; index < 12U; index++) {
		layered[index] = 100.0f + (float)index;
		volume[index] = 200.0f + (float)index;
	}

	/* The buffer and the four textures. */
	texel_buffer(&resources[0], 0U, output, sizeof(output));
	texel_picture(&resources[1], EMIT_TEXTURE, 1U, VK_FORMAT_R32_SFLOAT, flat, sizeof(flat), 4U, 4U, 1U);
	resources[1].levels = 2U;
	texel_picture(&resources[2], EMIT_TEXTURE, 2U, VK_FORMAT_R32_SFLOAT, line, sizeof(line), 4U, 1U, 1U);
	resources[2].shape = EMIT_SHAPE_1D;
	texel_picture(&resources[3], EMIT_TEXTURE, 3U, VK_FORMAT_R32_SFLOAT, layered, sizeof(layered), 2U, 2U, 3U);
	texel_picture(&resources[4], EMIT_TEXTURE, 4U, VK_FORMAT_R32_SFLOAT, volume, sizeof(volume), 2U, 2U, 3U);
	resources[4].shape = EMIT_SHAPE_3D;
	ran = texel_compute("texel-loads", source, resources, 5U, groups);
	if (ran)
		texel_compare_floats("texel-loads", output, expected, 23U);
}

/*
 * Loads of integer textures, of depth textures, of an array of depth and of
 * multisampled textures, whose every sample holds the same value.
 */
static void
texel_loads_others(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var i: texture_2d<i32>;\n"
		"@group(0) @binding(2) var u: texture_2d<u32>;\n"
		"@group(0) @binding(3) var d: texture_depth_2d;\n"
		"@group(0) @binding(4) var da: texture_depth_2d_array;\n"
		"@group(0) @binding(5) var m: texture_multisampled_2d<f32>;\n"
		"@group(0) @binding(6) var dm: texture_depth_multisampled_2d;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	o[0] = f32(textureLoad(i, vec2i(1, 1), 0).x);\n"
		"	o[1] = f32(textureLoad(i, vec2i(0, 0), 0).w);\n"
		"	o[2] = f32(textureLoad(u, vec2i(0, 1), 0).x);\n"
		"	o[3] = textureLoad(d, vec2i(0, 0), 0);\n"
		"	o[4] = textureLoad(d, vec2i(1, 1), 0);\n"
		"	o[5] = textureLoad(d, vec2i(-1, 0), 0);\n"
		"	o[6] = textureLoad(da, vec2i(1, 0), 1, 0);\n"
		"	o[7] = textureLoad(da, vec2i(0, 1), 9, 0);\n"
		"	o[8] = textureLoad(m, vec2i(0, 0), 0).x;\n"
		"	o[9] = textureLoad(m, vec2i(1, 1), 3u).x;\n"
		"	o[10] = textureLoad(m, vec2i(-1, 9), 99).x;\n"
		"	o[11] = textureLoad(dm, vec2i(1, 0), 2);\n"
		"	o[12] = textureLoad(dm, vec2i(5, 0), -1);\n"
		"}\n";
	static const float expected[13] = {
		-1.0f, 1.0f, 12.0f,
		0.1f, 0.9f, 0.4f,
		0.6f, 0.7f,
		7.0f, 7.0f, 7.0f, 0.25f, 0.25f
	};
	static int32_t signed_texels[4] = { -4, -3, -2, -1 };
	static uint32_t unsigned_texels[4] = { 10U, 11U, 12U, 13U };
	static float depth[4] = { 0.1f, 0.4f, 0.6f, 0.9f };
	static float layers[8] = { 0.0f, 0.1f, 0.2f, 0.3f, 0.5f, 0.6f, 0.7f, 0.8f };
	static float samples[4] = { 7.0f, 7.0f, 7.0f, 7.0f };
	static float depth_samples[4] = { 0.25f, 0.25f, 0.25f, 0.25f };
	static float output[13];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[7];
	int ran;

	/* The buffer and the six textures. */
	texel_buffer(&resources[0], 0U, output, sizeof(output));
	texel_picture(&resources[1], EMIT_TEXTURE, 1U, VK_FORMAT_R32_SINT, signed_texels, sizeof(signed_texels), 2U, 2U, 1U);
	texel_picture(&resources[2], EMIT_TEXTURE, 2U, VK_FORMAT_R32_UINT, unsigned_texels, sizeof(unsigned_texels), 2U, 2U, 1U);
	texel_picture(&resources[3], EMIT_TEXTURE, 3U, VK_FORMAT_D32_SFLOAT, depth, sizeof(depth), 2U, 2U, 1U);
	texel_picture(&resources[4], EMIT_TEXTURE, 4U, VK_FORMAT_D32_SFLOAT, layers, sizeof(layers), 2U, 2U, 2U);
	texel_picture(&resources[5], EMIT_TEXTURE, 5U, VK_FORMAT_R32_SFLOAT, samples, sizeof(samples), 2U, 2U, 1U);
	resources[5].samples = 4U;
	texel_picture(&resources[6], EMIT_TEXTURE, 6U, VK_FORMAT_D32_SFLOAT, depth_samples, sizeof(depth_samples), 2U, 2U, 1U);
	resources[6].samples = 4U;
	ran = texel_compute("texel-loads-others", source, resources, 7U, groups);
	if (ran)
		texel_compare_floats("texel-loads-others", output, expected, 13U);
}

/*
 * A store of every texel format into the second texel of a 2 by 1 picture,
 * and stores outside, which leave the first as it was.
 */
static void
texel_stores(void)
{
	const struct texel_format *format;
	static uint32_t texels[8];
	static uint32_t expected[8];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resource;
	char source[TEXEL_SOURCE];
	char name[TEXEL_TEXT];
	uint32_t index;
	uint32_t word;
	int ran;

	/* One module for each format. */
	for (index = 0U; index < sizeof(texel_formats) / sizeof(texel_formats[0]); index++) {
		format = &texel_formats[index];
		(void)snprintf(source, sizeof(source),
			"@group(0) @binding(0) var t: texture_storage_2d<%s, write>;\n"
			"@compute @workgroup_size(1) fn main() {\n"
			"	textureStore(t, vec2i(1, 0), %s);\n"
			"	textureStore(t, vec2i(2, 0), %s);\n"
			"	textureStore(t, vec2i(-1, 0), %s);\n"
			"	textureStore(t, vec2u(0u, 1u), %s);\n"
			"}\n",
			format->name, format->value, format->value, format->value, format->value);
		(void)snprintf(name, sizeof(name), "texel-store-%s", format->name);

		/* The first texel zero, the second what was stored. */
		memset(texels, 0, sizeof(texels));
		memset(expected, 0, sizeof(expected));
		for (word = 0U; word < format->words; word++)
			expected[format->words + word] = format->expected[word];
		texel_picture(&resource, EMIT_STORAGE_TEXTURE, 0U, format->format, texels, (size_t)format->words * 8U, 2U, 1U, 1U);
		ran = texel_compute(name, source, &resource, 1U, groups);
		if (ran)
			texel_compare(name, texels, expected, format->words * 2U);
	}
}

/*
 * Reads of storage textures: the r32 formats read and written back doubled,
 * and read-only ones of every dimension, inside and outside.
 */
static void
texel_reads(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var f: texture_storage_2d<r32float, read_write>;\n"
		"@group(0) @binding(2) var u: texture_storage_2d<r32uint, read_write>;\n"
		"@group(0) @binding(3) var i: texture_storage_2d<r32sint, read_write>;\n"
		"@group(0) @binding(4) var four: texture_storage_2d<rgba32float, read>;\n"
		"@group(0) @binding(5) var line: texture_storage_1d<r32float, read>;\n"
		"@group(0) @binding(6) var layered: texture_storage_2d_array<r32float, read>;\n"
		"@group(0) @binding(7) var volume: texture_storage_3d<r32float, read>;\n"
		"fn put(n: u32, v: vec4f) { o[n] = v.x; o[n + 1u] = v.y; o[n + 2u] = v.z; o[n + 3u] = v.w; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	let a = textureLoad(f, vec2i(0, 0));\n"
		"	put(0u, a);\n"
		"	textureStore(f, vec2i(0, 0), a * 2.0);\n"
		"	let b = textureLoad(u, vec2i(0, 0));\n"
		"	put(4u, vec4f(b));\n"
		"	textureStore(u, vec2i(0, 0), b * 2u);\n"
		"	let c = textureLoad(i, vec2i(0, 0));\n"
		"	put(8u, vec4f(c));\n"
		"	textureStore(i, vec2i(0, 0), c * 2);\n"
		"	put(12u, textureLoad(four, vec2i(1, 1)));\n"
		"	put(16u, textureLoad(four, vec2i(-1, 0)));\n"
		"	o[20] = textureLoad(line, 2).x;\n"
		"	o[21] = textureLoad(line, 100).x;\n"
		"	o[22] = textureLoad(layered, vec2i(1, 0), 1).x;\n"
		"	o[23] = textureLoad(layered, vec2i(0, 1), 9).x;\n"
		"	o[24] = textureLoad(volume, vec3i(0, 1, 1)).x;\n"
		"	o[25] = textureLoad(volume, vec3i(9, 0, -1)).x;\n"
		"}\n";
	static const float expected[26] = {
		1.5f, 0.0f, 0.0f, 1.0f,
		21.0f, 0.0f, 0.0f, 1.0f,
		-5.0f, 0.0f, 0.0f, 1.0f,
		12.0f, 13.0f, 14.0f, 15.0f,
		4.0f, 5.0f, 6.0f, 7.0f,
		32.0f, 33.0f,
		45.0f, 46.0f,
		56.0f, 55.0f
	};
	static float single = 1.5f;
	static uint32_t unsigned_single = 21U;
	static int32_t signed_single = -5;
	static float colours[16];
	static float line[4];
	static float layered[8];
	static float volume[8];
	static float output[26];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[8];
	uint32_t index;
	int ran;

	/* Texel n of the colours is 4n to 4n + 3; the others count from their own. */
	for (index = 0U; index < 16U; index++)
		colours[index] = (float)index;
	for (index = 0U; index < 4U; index++)
		line[index] = 30.0f + (float)index;
	for (index = 0U; index < 8U; index++) {
		layered[index] = 40.0f + (float)index;
		volume[index] = 50.0f + (float)index;
	}
	single = 1.5f;
	unsigned_single = 21U;
	signed_single = -5;

	/* The buffer and the seven storage textures. */
	texel_buffer(&resources[0], 0U, output, sizeof(output));
	texel_picture(&resources[1], EMIT_STORAGE_TEXTURE, 1U, VK_FORMAT_R32_SFLOAT, &single, sizeof(single), 1U, 1U, 1U);
	texel_picture(&resources[2], EMIT_STORAGE_TEXTURE, 2U, VK_FORMAT_R32_UINT, &unsigned_single, sizeof(unsigned_single), 1U, 1U, 1U);
	texel_picture(&resources[3], EMIT_STORAGE_TEXTURE, 3U, VK_FORMAT_R32_SINT, &signed_single, sizeof(signed_single), 1U, 1U, 1U);
	texel_picture(&resources[4], EMIT_STORAGE_TEXTURE, 4U, VK_FORMAT_R32G32B32A32_SFLOAT, colours, sizeof(colours), 2U, 2U, 1U);
	texel_picture(&resources[5], EMIT_STORAGE_TEXTURE, 5U, VK_FORMAT_R32_SFLOAT, line, sizeof(line), 4U, 1U, 1U);
	resources[5].shape = EMIT_SHAPE_1D;
	texel_picture(&resources[6], EMIT_STORAGE_TEXTURE, 6U, VK_FORMAT_R32_SFLOAT, layered, sizeof(layered), 2U, 2U, 2U);
	texel_picture(&resources[7], EMIT_STORAGE_TEXTURE, 7U, VK_FORMAT_R32_SFLOAT, volume, sizeof(volume), 2U, 2U, 2U);
	resources[7].shape = EMIT_SHAPE_3D;
	ran = texel_compute("texel-reads", source, resources, 8U, groups);
	if (!ran)
		return;
	texel_compare_floats("texel-reads", output, expected, 26U);
	emit_check("texel-reads-written", single == 3.0f && unsigned_single == 42U && signed_single == -10, "not doubled");
}

/* Stores outside of textures of every dimension change nothing; one inside each is made. */
static void
texel_writes_outside(void)
{
	static const char source[] =
		"@group(0) @binding(0) var line: texture_storage_1d<r32uint, write>;\n"
		"@group(0) @binding(1) var layered: texture_storage_2d_array<r32uint, write>;\n"
		"@group(0) @binding(2) var volume: texture_storage_3d<r32uint, write>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	textureStore(line, 1, vec4u(1u));\n"
		"	textureStore(line, 4, vec4u(9u));\n"
		"	textureStore(line, -1, vec4u(9u));\n"
		"	textureStore(layered, vec2i(1, 1), 1, vec4u(2u));\n"
		"	textureStore(layered, vec2i(0, 0), 2, vec4u(9u));\n"
		"	textureStore(layered, vec2i(0, 0), -1, vec4u(9u));\n"
		"	textureStore(layered, vec2i(2, 0), 0, vec4u(9u));\n"
		"	textureStore(volume, vec3i(1, 0, 1), vec4u(3u));\n"
		"	textureStore(volume, vec3i(0, 0, 2), vec4u(9u));\n"
		"	textureStore(volume, vec3i(0, -1, 0), vec4u(9u));\n"
		"	textureStore(volume, vec3u(2u, 0u, 0u), vec4u(9u));\n"
		"}\n";
	static uint32_t line[4];
	static uint32_t layered[8];
	static uint32_t volume[8];
	static const uint32_t line_expected[4] = { 0U, 1U, 0U, 0U };
	static const uint32_t layered_expected[8] = { 0U, 0U, 0U, 0U, 0U, 0U, 0U, 2U };
	static const uint32_t volume_expected[8] = { 0U, 0U, 0U, 0U, 0U, 3U, 0U, 0U };
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[3];
	int ran;

	/* All zero before the run. */
	memset(line, 0, sizeof(line));
	memset(layered, 0, sizeof(layered));
	memset(volume, 0, sizeof(volume));
	texel_picture(&resources[0], EMIT_STORAGE_TEXTURE, 0U, VK_FORMAT_R32_UINT, line, sizeof(line), 4U, 1U, 1U);
	resources[0].shape = EMIT_SHAPE_1D;
	texel_picture(&resources[1], EMIT_STORAGE_TEXTURE, 1U, VK_FORMAT_R32_UINT, layered, sizeof(layered), 2U, 2U, 2U);
	texel_picture(&resources[2], EMIT_STORAGE_TEXTURE, 2U, VK_FORMAT_R32_UINT, volume, sizeof(volume), 2U, 2U, 2U);
	resources[2].shape = EMIT_SHAPE_3D;
	ran = texel_compute("texel-outside", source, resources, 3U, groups);
	if (!ran)
		return;
	texel_compare("texel-outside-1d", line, line_expected, 4U);
	texel_compare("texel-outside-array", layered, layered_expected, 8U);
	texel_compare("texel-outside-3d", volume, volume_expected, 8U);
}

/*
 * The sizes at levels, the layers, levels and samples of sampled and
 * multisampled textures.
 */
static void
texel_questions(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		"@group(0) @binding(1) var t1: texture_1d<f32>;\n"
		"@group(0) @binding(2) var t2: texture_2d<f32>;\n"
		"@group(0) @binding(3) var ta: texture_2d_array<i32>;\n"
		"@group(0) @binding(4) var t3: texture_3d<f32>;\n"
		"@group(0) @binding(5) var tc: texture_cube<f32>;\n"
		"@group(0) @binding(6) var tca: texture_cube_array<f32>;\n"
		"@group(0) @binding(7) var m: texture_multisampled_2d<u32>;\n"
		"var<private> n: u32;\n"
		"fn put(v: u32) { o[n] = v; n++; }\n"
		"fn pair(v: vec2u) { put(v.x); put(v.y); }\n"
		"fn triple(v: vec3u) { put(v.x); put(v.y); put(v.z); }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	put(textureDimensions(t1)); put(textureDimensions(t1, 1)); put(textureDimensions(t1, 9)); put(textureNumLevels(t1));\n"
		"	pair(textureDimensions(t2)); pair(textureDimensions(t2, 1u)); pair(textureDimensions(t2, 5)); pair(textureDimensions(t2, -1));\n"
		"	put(textureNumLevels(t2));\n"
		"	pair(textureDimensions(ta)); put(textureNumLayers(ta)); put(textureNumLevels(ta));\n"
		"	triple(textureDimensions(t3)); triple(textureDimensions(t3, 1)); put(textureNumLevels(t3));\n"
		"	pair(textureDimensions(tc)); put(textureNumLevels(tc));\n"
		"	pair(textureDimensions(tca)); put(textureNumLayers(tca));\n"
		"	pair(textureDimensions(m)); put(textureNumSamples(m));\n"
		"}\n";
	static const uint32_t expected[37] = {
		4U, 2U, 2U, 2U,
		4U, 4U, 2U, 2U, 2U, 2U, 2U, 2U,
		2U,
		4U, 2U, 3U, 1U,
		4U, 2U, 2U, 2U, 1U, 1U, 2U,
		2U, 2U, 1U,
		2U, 2U, 2U,
		2U, 3U, 4U,
		0U, 0U, 0U, 0U
	};
	static float line[6];
	static float flat[20];
	static int32_t layered[24];
	static float volume[18];
	static float cube[24];
	static float cubes[48];
	static uint32_t samples[4];
	static uint32_t output[37];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[8];
	int ran;

	/* Sizes chosen apart from one another. */
	memset(output, 0, sizeof(output));
	texel_buffer(&resources[0], 0U, output, sizeof(output));
	texel_picture(&resources[1], EMIT_TEXTURE, 1U, VK_FORMAT_R32_SFLOAT, line, sizeof(line), 4U, 1U, 1U);
	resources[1].shape = EMIT_SHAPE_1D;
	resources[1].levels = 2U;
	texel_picture(&resources[2], EMIT_TEXTURE, 2U, VK_FORMAT_R32_SFLOAT, flat, sizeof(flat), 4U, 4U, 1U);
	resources[2].levels = 2U;
	texel_picture(&resources[3], EMIT_TEXTURE, 3U, VK_FORMAT_R32_SINT, layered, sizeof(layered), 4U, 2U, 3U);
	texel_picture(&resources[4], EMIT_TEXTURE, 4U, VK_FORMAT_R32_SFLOAT, volume, sizeof(volume), 4U, 2U, 2U);
	resources[4].shape = EMIT_SHAPE_3D;
	resources[4].levels = 2U;
	texel_picture(&resources[5], EMIT_TEXTURE, 5U, VK_FORMAT_R32_SFLOAT, cube, sizeof(cube), 2U, 2U, 6U);
	resources[5].shape = EMIT_SHAPE_CUBE;
	texel_picture(&resources[6], EMIT_TEXTURE, 6U, VK_FORMAT_R32_SFLOAT, cubes, sizeof(cubes), 2U, 2U, 12U);
	resources[6].shape = EMIT_SHAPE_CUBE_ARRAY;
	texel_picture(&resources[7], EMIT_TEXTURE, 7U, VK_FORMAT_R32_UINT, samples, sizeof(samples), 2U, 3U, 1U);
	resources[7].samples = 4U;
	ran = texel_compute("texel-questions", source, resources, 8U, groups);
	if (ran)
		texel_compare("texel-questions", output, expected, 33U);
}

/* The sizes, layers, levels and samples of depth, storage textures and arrays of them. */
static void
texel_questions_others(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		"@group(0) @binding(1) var d: texture_depth_2d;\n"
		"@group(0) @binding(2) var da: texture_depth_2d_array;\n"
		"@group(0) @binding(3) var dc: texture_depth_cube;\n"
		"@group(0) @binding(4) var dca: texture_depth_cube_array;\n"
		"@group(0) @binding(5) var dm: texture_depth_multisampled_2d;\n"
		"@group(0) @binding(6) var s1: texture_storage_1d<r32float, write>;\n"
		"@group(0) @binding(7) var s2: texture_storage_2d<rgba8unorm, write>;\n"
		"@group(0) @binding(8) var sa: texture_storage_2d_array<rg32float, write>;\n"
		"@group(0) @binding(9) var s3: texture_storage_3d<r32uint, read>;\n"
		"var<private> n: u32;\n"
		"fn put(v: u32) { o[n] = v; n++; }\n"
		"fn pair(v: vec2u) { put(v.x); put(v.y); }\n"
		"fn triple(v: vec3u) { put(v.x); put(v.y); put(v.z); }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	pair(textureDimensions(d, 1)); put(textureNumLevels(d));\n"
		"	pair(textureDimensions(da)); put(textureNumLayers(da));\n"
		"	pair(textureDimensions(dc)); put(textureNumLevels(dc));\n"
		"	pair(textureDimensions(dca, 0)); put(textureNumLayers(dca));\n"
		"	pair(textureDimensions(dm)); put(textureNumSamples(dm));\n"
		"	put(textureDimensions(s1));\n"
		"	pair(textureDimensions(s2));\n"
		"	pair(textureDimensions(sa)); put(textureNumLayers(sa));\n"
		"	triple(textureDimensions(s3));\n"
		"}\n";
	static const uint32_t expected[24] = {
		2U, 1U, 2U,
		2U, 3U, 2U,
		2U, 2U, 1U,
		2U, 2U, 3U,
		2U, 2U, 4U,
		5U,
		3U, 2U,
		2U, 2U, 4U,
		3U, 2U, 2U
	};
	static float depth[10];
	static float array[12];
	static float cube[24];
	static float cubes[72];
	static float samples[4];
	static float line[5];
	static uint32_t colours[6];
	static float layered[32];
	static uint32_t volume[12];
	static uint32_t output[24];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[10];
	int ran;

	/* Sizes chosen apart from one another. */
	texel_buffer(&resources[0], 0U, output, sizeof(output));
	texel_picture(&resources[1], EMIT_TEXTURE, 1U, VK_FORMAT_D32_SFLOAT, depth, sizeof(depth), 4U, 2U, 1U);
	resources[1].levels = 2U;
	texel_picture(&resources[2], EMIT_TEXTURE, 2U, VK_FORMAT_D32_SFLOAT, array, sizeof(array), 2U, 3U, 2U);
	texel_picture(&resources[3], EMIT_TEXTURE, 3U, VK_FORMAT_D32_SFLOAT, cube, sizeof(cube), 2U, 2U, 6U);
	resources[3].shape = EMIT_SHAPE_CUBE;
	texel_picture(&resources[4], EMIT_TEXTURE, 4U, VK_FORMAT_D32_SFLOAT, cubes, sizeof(cubes), 2U, 2U, 18U);
	resources[4].shape = EMIT_SHAPE_CUBE_ARRAY;
	texel_picture(&resources[5], EMIT_TEXTURE, 5U, VK_FORMAT_D32_SFLOAT, samples, sizeof(samples), 2U, 2U, 1U);
	resources[5].samples = 4U;
	texel_picture(&resources[6], EMIT_STORAGE_TEXTURE, 6U, VK_FORMAT_R32_SFLOAT, line, sizeof(line), 5U, 1U, 1U);
	resources[6].shape = EMIT_SHAPE_1D;
	texel_picture(&resources[7], EMIT_STORAGE_TEXTURE, 7U, VK_FORMAT_R8G8B8A8_UNORM, colours, sizeof(colours), 3U, 2U, 1U);
	texel_picture(&resources[8], EMIT_STORAGE_TEXTURE, 8U, VK_FORMAT_R32G32_SFLOAT, layered, sizeof(layered), 2U, 2U, 4U);
	texel_picture(&resources[9], EMIT_STORAGE_TEXTURE, 9U, VK_FORMAT_R32_UINT, volume, sizeof(volume), 3U, 2U, 2U);
	resources[9].shape = EMIT_SHAPE_3D;
	ran = texel_compute("texel-questions-others", source, resources, 10U, groups);
	if (ran)
		texel_compare("texel-questions-others", output, expected, 24U);
}

/*
 * Each texel of a 4 by 4 texture averaged with those around it into a storage
 * texture; a texel outside is the last one of its row or column.
 */
static void
texel_average(void)
{
	static const char source[] =
		"@group(0) @binding(0) var src: texture_2d<f32>;\n"
		"@group(0) @binding(1) var dst: texture_storage_2d<r32float, write>;\n"
		"@compute @workgroup_size(4, 4) fn main(@builtin(global_invocation_id) g: vec3u) {\n"
		"	var sum = 0.0;\n"
		"	for (var y = -1; y <= 1; y++) {\n"
		"		for (var x = -1; x <= 1; x++) {\n"
		"			sum += textureLoad(src, vec2i(g.xy) + vec2i(x, y), 0).x;\n"
		"		}\n"
		"	}\n"
		"	textureStore(dst, g.xy, vec4f(sum / 9.0));\n"
		"}\n";
	static float texels[16];
	static float averages[16];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[2];
	uint32_t column;
	uint32_t row;
	uint32_t x;
	uint32_t y;
	float sum;
	float difference;
	int near_all;
	int i;
	int j;
	int ran;

	/* Texel n is n * n, so that the average is no texel's own value. */
	for (row = 0U; row < 16U; row++)
		texels[row] = (float)(row * row);
	texel_picture(&resources[0], EMIT_TEXTURE, 0U, VK_FORMAT_R32_SFLOAT, texels, sizeof(texels), 4U, 4U, 1U);
	texel_picture(&resources[1], EMIT_STORAGE_TEXTURE, 1U, VK_FORMAT_R32_SFLOAT, averages, sizeof(averages), 4U, 4U, 1U);
	ran = texel_compute("texel-average", source, resources, 2U, groups);
	if (!ran)
		return;

	/* A number outside, negative as u32 large or too large, is held to 3. */
	near_all = 1;
	for (row = 0U; row < 4U; row++) {
		for (column = 0U; column < 4U; column++) {
			sum = 0.0f;
			for (j = -1; j <= 1; j++) {
				for (i = -1; i <= 1; i++) {
					x = (uint32_t)((int)column + i);
					y = (uint32_t)((int)row + j);
					if (x > 3U)
						x = 3U;
					if (y > 3U)
						y = 3U;
					sum += texels[y * 4U + x];
				}
			}
			difference = fabsf(averages[row * 4U + column] - sum / 9.0f);
			if (difference > 0.001f)
				near_all = 0;
		}
	}
	emit_check("texel-average", near_all, "not the average");
}

/* A fragment's store is left out once it has discarded, and outside the texture. */
static void
texel_discard(void)
{
	static const char source[] =
		"@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {\n"
		"	let p = array(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));\n"
		"	return vec4f(p[i], 0.0, 1.0);\n"
		"}\n"
		"@group(0) @binding(0) var t: texture_storage_2d<r32uint, write>;\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"	if p.x > 8.0 { discard; }\n"
		"	textureStore(t, vec2u(p.xy), vec4u(1u));\n"
		"	return vec4f(1.0);\n"
		"}\n";
	static uint32_t texels[12 * 16];
	static uint32_t expected[12 * 16];
	static struct emit_picture picture;
	struct emit_resource resource;
	uint32_t column;
	uint32_t row;
	int drawn;

	/* A picture 12 wide: columns 0 to 7 written, 8 to 11 discarded, the rows past 16 none. */
	memset(texels, 0, sizeof(texels));
	for (row = 0U; row < 16U; row++) {
		for (column = 0U; column < 12U; column++) {
			expected[row * 12U + column] = 0U;
			if (column < 8U)
				expected[row * 12U + column] = 1U;
		}
	}
	texel_picture(&resource, EMIT_STORAGE_TEXTURE, 0U, VK_FORMAT_R32_UINT, texels, sizeof(texels), 12U, 16U, 1U);
	memset(&picture, 0, sizeof(picture));
	picture.resources = &resource;
	picture.resource_count = 1U;
	picture.vertices = 3U;
	emit_driver_refuses_by("nvrtx", TEXEL_NVRTX_STORE);
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	drawn = emit_draw("texel-discard", source, &picture);
	if (drawn)
		texel_compare("texel-discard", texels, expected, 12U * 16U);
}

/* External textures: loads, the size and a sample held at the edges. */
static void
texel_external(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var e: texture_external;\n"
		"@group(0) @binding(2) var s: sampler;\n"
		"fn put(n: u32, v: vec4f) { o[n] = v.x; o[n + 1u] = v.y; o[n + 2u] = v.z; o[n + 3u] = v.w; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	put(0u, textureLoad(e, vec2i(1, 1)));\n"
		"	put(4u, textureLoad(e, vec2i(-1, 0)));\n"
		"	o[8] = f32(textureDimensions(e).x);\n"
		"	o[9] = f32(textureDimensions(e).y);\n"
		"	put(10u, textureSampleBaseClampToEdge(e, s, vec2f(-2.0, 0.75)));\n"
		"}\n";
	static float texels[16];
	static float output[14];
	static float expected[14];
	static const uint32_t groups[3] = { 1U, 1U, 1U };
	struct emit_resource resources[2];
	uint32_t index;
	int ran;

	/* Texel n is 4n to 4n + 3. */
	for (index = 0U; index < 16U; index++)
		texels[index] = (float)index;
	for (index = 0U; index < 4U; index++) {
		expected[index] = 12.0f + (float)index;
		expected[4U + index] = 4.0f + (float)index;
		expected[10U + index] = 8.0f + (float)index;
	}
	expected[8] = 2.0f;
	expected[9] = 2.0f;

	/* The rows: the external texture with its sampler. */
	texel_buffer(&resources[0], 0U, output, sizeof(output));
	texel_picture(&resources[1], EMIT_TEXTURE, 1U, VK_FORMAT_R32G32B32A32_SFLOAT, texels, sizeof(texels), 2U, 2U, 1U);
	ran = texel_compute("texel-external", source, resources, 2U, groups);
	if (ran)
		texel_compare_floats("texel-external", output, expected, 14U);
}
