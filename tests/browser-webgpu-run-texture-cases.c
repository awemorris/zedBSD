/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of textures, their views and samplers on lavapipe, from the
 * client's commands to the GPU: what a compute shader stores into a storage
 * texture and reads back from it (loaded and sampled), a chain of levels made
 * one dispatch after another, one part read as a sampled and a storage texture
 * in one dispatch, the zeros of what was never written, texture and sampler
 * in different groups, views in another format with and without
 * VK_KHR_maintenance2, and storage formats without
 * StorageImageExtendedFormats.  The validation layer, synchronization checks
 * included, watches the layouts and barriers.
 */

#include "browser-webgpu-run-test.h"
#include "browser-webgpu-run-page.h"

#include "webgpu/run-internal.h"

#include "webgpu/group.h"
#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The most words one check reads back. */
#define WORDS_MOST	4096U

/* The levels of the chain and the side of its first. */
#define CHAIN_LEVELS	8U
#define CHAIN_SIDE	128U

/* A format written by a compute shader: its name, texel type, value and how a read packs it. */
struct texel_case {
	const char *name;
	enum webgpu_format format;
	const char *type;		/* of the texels a shader reads */
	const char *value;		/* of x, y and z */
	const char *packing;		/* of v */
	int filterable;
};

/* What a case of a storage texture stores, packed; the table is constant. */
static const struct texel_case texel_cases[] = {
	{"rgba8unorm", WEBGPU_FORMAT_RGBA8UNORM, "f32",
	 "vec4<f32>(f32(x * 10u) / 255.0, f32(y * 20u) / 255.0, f32(z * 30u + 1u) / 255.0, 1.0)",
	 "u32(v.r * 255.0 + 0.5) | (u32(v.g * 255.0 + 0.5) << 8u) | (u32(v.b * 255.0 + 0.5) << 16u) | (u32(v.a * 255.0 + 0.5) << 24u)", 1},
	{"r32uint", WEBGPU_FORMAT_R32UINT, "u32",
	 "vec4<u32>(x + y * 100u + z * 10000u + 5u, 0u, 0u, 1u)",
	 "v.r", 0},
	{"rgba16float", WEBGPU_FORMAT_RGBA16FLOAT, "f32",
	 "vec4<f32>(f32(x) + 0.5, f32(y), -1.0, f32(z))",
	 "u32((v.r + 10.0 * v.g + 100.0 * v.a + 1000.0 * (v.b + 2.0)) * 2.0)", 1}
};

static struct webgpu_texture *make_texture(enum webgpu_dimension dimension, enum webgpu_format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t levels, uint32_t samples, uint32_t usage, enum webgpu_format viewed);
static struct webgpu_view *make_view(struct webgpu_texture *texture, enum webgpu_format format, enum webgpu_view_dimension dimension, enum webgpu_aspect aspect, uint32_t usage, uint32_t base_level, uint32_t levels);
static struct webgpu_sampler *make_sampler(enum webgpu_address address);
static struct webgpu_group *resource_group(struct webgpu_compute_pipeline *pipeline, uint32_t index, struct webgpu_object **resources, uint32_t count);
static void destroy_texture(struct webgpu_texture *texture);
static struct webgpu_compute_pipeline *make_writer(const struct texel_case *texel, const char *dimension, uint32_t width, uint32_t height);
static struct webgpu_compute_pipeline *make_reader(const struct texel_case *texel, const char *dimension, uint32_t width, uint32_t height, uint32_t depth);
static void record(struct webgpu_compute_pass *pass, struct webgpu_compute_pipeline *pipeline, struct webgpu_group *group, uint32_t x, uint32_t y);
static int read_words(struct webgpu_encoder *encoder, struct webgpu_client_buffer *out, uint32_t *words, uint32_t count);
static uint32_t texel_expected(const struct texel_case *texel, uint32_t x, uint32_t y, uint32_t z);
static void test_stored(const struct texel_case *texel, enum webgpu_dimension dimension, const char *name, uint32_t depth);
static void test_cube(void);
static void test_chain(void);
static void test_both_reads(void);
static void test_zeros(void);
static void test_groups(void);
static void test_viewed(int narrow);
static void test_extended(int extended);

/* Runs the checks of textures from compute. */
void
run_texture_checks(void)
{
	uint32_t index;

	/* Each stored format in a plain 2d texture, and the first in arrays and 3d. */
	for (index = 0U; index < sizeof(texel_cases) / sizeof(texel_cases[0]); index++)
		test_stored(&texel_cases[index], WEBGPU_DIMENSION_2D, "2d", 1U);
	test_stored(&texel_cases[0], WEBGPU_DIMENSION_2D, "2d_array", 3U);
	test_stored(&texel_cases[0], WEBGPU_DIMENSION_3D, "3d", 3U);
	test_cube();
	test_chain();
	test_both_reads();
	test_zeros();
	test_groups();
	test_viewed(1);
	test_viewed(0);
	test_extended(1);
	test_extended(0);
	webgpu_run_collect(1);
}

/* createTexture, with one format it may also be viewed in unless it is NONE. */
static struct webgpu_texture *
make_texture(
	enum webgpu_dimension dimension,
	enum webgpu_format format,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	uint32_t levels,
	uint32_t samples,
	uint32_t usage,
	enum webgpu_format viewed)
{
	struct webgpu_command_texture command;
	struct webgpu_tail tail;
	uint32_t tails;

	memset(&command, 0, sizeof(command));
	command.device = page_device_made();
	command.texture = make_handle(WEBGPU_KIND_TEXTURE);
	command.descriptor.shape.size.width = width;
	command.descriptor.shape.size.height = height;
	command.descriptor.shape.size.layers = layers;
	command.descriptor.shape.levels = levels;
	command.descriptor.shape.samples = samples;
	command.descriptor.shape.usage = usage;
	command.descriptor.shape.dimension = dimension;
	command.descriptor.shape.format = format;

	/* The one view format, a tail. */
	tails = 0U;
	if (viewed != WEBGPU_FORMAT_NONE) {
		command.descriptor.shape.view_formats = &viewed;
		command.descriptor.shape.view_format_count = 1U;
		tail.bytes = &viewed;
		tail.size = sizeof(viewed);
		tail.place = (uint32_t)(offsetof(struct webgpu_command_texture, descriptor) +
					offsetof(struct webgpu_texture_descriptor, shape) +
					offsetof(struct webgpu_texture_shape, view_formats));
		tails = 1U;
	}
	webgpu_client_put(page_client(), WEBGPU_OP_TEXTURE, &command, sizeof(command), &tail, tails);

	return command.texture;
}

/* createView of some levels and every layer. */
static struct webgpu_view *
make_view(
	struct webgpu_texture *texture,
	enum webgpu_format format,
	enum webgpu_view_dimension dimension,
	enum webgpu_aspect aspect,
	uint32_t usage,
	uint32_t base_level,
	uint32_t levels)
{
	struct webgpu_command_view command;

	memset(&command, 0, sizeof(command));
	command.texture = texture;
	command.view = make_handle(WEBGPU_KIND_VIEW);
	command.descriptor.shape.format = format;
	command.descriptor.shape.dimension = dimension;
	command.descriptor.shape.aspect = aspect;
	command.descriptor.shape.usage = usage;
	command.descriptor.shape.base_level = base_level;
	command.descriptor.shape.levels = levels;
	command.descriptor.shape.layers = WEBGPU_WHOLE;
	webgpu_client_put(page_client(), WEBGPU_OP_VIEW, &command, sizeof(command), NULL, 0);

	return command.view;
}

/* createSampler: nearest, with one address mode across. */
static struct webgpu_sampler *
make_sampler(
	enum webgpu_address address)
{
	struct webgpu_command_sampler command;

	memset(&command, 0, sizeof(command));
	command.device = page_device_made();
	command.sampler = make_handle(WEBGPU_KIND_SAMPLER);
	command.descriptor.values.address_u = address;
	command.descriptor.values.lod_max_clamp = 32.0F;
	command.descriptor.values.max_anisotropy = 1U;
	webgpu_client_put(page_client(), WEBGPU_OP_SAMPLER, &command, sizeof(command), NULL, 0);

	return command.sampler;
}

/* createBindGroup of a pipeline's group, with resources at bindings 0, 1, ...; a buffer is given whole. */
static struct webgpu_group *
resource_group(
	struct webgpu_compute_pipeline *pipeline,
	uint32_t index,
	struct webgpu_object **resources,
	uint32_t count)
{
	struct webgpu_command_group command;
	struct webgpu_binding_value values[4];
	struct webgpu_tail tail;
	uint32_t binding;

	memset(values, 0, sizeof(values));
	for (binding = 0U; binding < count; binding++) {
		values[binding].binding = binding;
		values[binding].resource = resources[binding];
		values[binding].size = UINT64_MAX;
	}

	memset(&command, 0, sizeof(command));
	command.device = page_device_made();
	command.layout = pipeline_group(pipeline, index);
	command.group = make_handle(WEBGPU_KIND_GROUP);
	command.count = count;
	tail.bytes = values;
	tail.size = count * sizeof(values[0]);
	tail.place = (uint32_t)offsetof(struct webgpu_command_group, values);
	webgpu_client_put(page_client(), WEBGPU_OP_GROUP, &command, sizeof(command), &tail, 1);

	return command.group;
}

/* GPUTexture.destroy. */
static void
destroy_texture(
	struct webgpu_texture *texture)
{
	struct webgpu_command_texture_destroy command;

	memset(&command, 0, sizeof(command));
	command.texture = texture;
	webgpu_client_put(page_client(), WEBGPU_OP_TEXTURE_DESTROY, &command, sizeof(command), NULL, 0);
}

/* A pipeline that stores a case's value into every texel of its storage texture. */
static struct webgpu_compute_pipeline *
make_writer(
	const struct texel_case *texel,
	const char *dimension,
	uint32_t width,
	uint32_t height)
{
	char source[2048];
	const char *coordinates;
	int array;
	int solid;

	/* The coordinates of a store, by the texture's shape. */
	coordinates = "vec2<u32>(x, y)";
	array = strcmp(dimension, "2d_array");
	if (array == 0)
		coordinates = "vec2<u32>(x, y), z";
	solid = strcmp(dimension, "3d");
	if (solid == 0)
		coordinates = "vec3<u32>(x, y, z)";

	(void)snprintf(source, sizeof(source),
		       "@group(0) @binding(0) var t: texture_storage_%s<%s, write>;\n"
		       "@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		       "	let i = id.x; let x = i %% %uu; let y = (i / %uu) %% %uu; let z = i / %uu;\n"
		       "	textureStore(t, %s, %s);\n"
		       "}\n",
		       dimension, texel->name, width, width, height, width * height, coordinates, texel->value);

	return make_pipeline(source, NULL, "", NULL, 0);
}

/*
 * A pipeline that loads every texel and packs it into its buffer, and, for a
 * filterable format, samples each with a sampler into the words after.
 */
static struct webgpu_compute_pipeline *
make_reader(
	const struct texel_case *texel,
	const char *dimension,
	uint32_t width,
	uint32_t height,
	uint32_t depth)
{
	char source[4096];
	char sampled[1024];
	const char *coordinates;
	const char *places;
	const char *sampler;
	int array;
	int solid;

	/* The coordinates of a load and of a sample, by the texture's shape. */
	coordinates = "vec2<u32>(x, y), 0";
	places = "(vec2<f32>(f32(x), f32(y)) + 0.5) / vec2<f32>(W, H)";
	array = strcmp(dimension, "2d_array");
	if (array == 0) {
		coordinates = "vec2<u32>(x, y), z, 0";
		places = "(vec2<f32>(f32(x), f32(y)) + 0.5) / vec2<f32>(W, H), z";
	}
	solid = strcmp(dimension, "3d");
	if (solid == 0) {
		coordinates = "vec3<u32>(x, y, z), 0";
		places = "(vec3<f32>(f32(x), f32(y), f32(z)) + 0.5) / vec3<f32>(W, H, D)";
	}

	/* The sampled half, for a format that can be filtered. */
	sampled[0] = '\0';
	sampler = "";
	if (texel->filterable != 0) {
		sampler = "@group(0) @binding(2) var s: sampler;\n";
		(void)snprintf(sampled, sizeof(sampled),
			       "	let w = textureSampleLevel(src, s, %s, 0.0);\n"
			       "	out[i + %uu] = pack(w);\n",
			       places, width * height * depth);
	}

	(void)snprintf(source, sizeof(source),
		       "const W = %u.0; const H = %u.0; const D = %u.0;\n"
		       "@group(0) @binding(0) var src: texture_%s<%s>;\n"
		       "@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		       "%s"
		       "fn pack(v: vec4<%s>) -> u32 { return %s; }\n"
		       "@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		       "	let i = id.x; let x = i %% %uu; let y = (i / %uu) %% %uu; let z = i / %uu;\n"
		       "	out[i] = pack(textureLoad(src, %s));\n"
		       "%s"
		       "}\n",
		       width, height, depth, dimension, texel->type,
		       sampler,
		       texel->type, texel->packing, width, width, height, width * height, coordinates, sampled);

	return make_pipeline(source, NULL, "", NULL, 0);
}

/* One dispatch of a pipeline with its group 0. */
static void
record(
	struct webgpu_compute_pass *pass,
	struct webgpu_compute_pipeline *pipeline,
	struct webgpu_group *group,
	uint32_t x,
	uint32_t y)
{
	set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	dispatch(pass, x, y);
}

/* Copies a result buffer out after the encoder's work, submits it, and reads it. */
static int
read_words(
	struct webgpu_encoder *encoder,
	struct webgpu_client_buffer *out,
	uint32_t *words,
	uint32_t count)
{
	struct webgpu_client_buffer *back;
	int read;

	back = make_buffer((uint64_t)count * 4U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	copy_buffer(encoder, out, 0, back, 0, (uint64_t)count * 4U);
	submit(encoder);
	expect_done("the work of a texture check runs");
	read = read_buffer(back, words);
	run_check(read, "the result is read");

	return read;
}

/* The packed word a case's texel at x, y and z reads as. */
static uint32_t
texel_expected(
	const struct texel_case *texel,
	uint32_t x,
	uint32_t y,
	uint32_t z)
{
	/* Each packing of the table, on the CPU. */
	if (texel->format == WEBGPU_FORMAT_RGBA8UNORM)
		return (x * 10U) | ((y * 20U) << 8) | ((z * 30U + 1U) << 16) | (255U << 24);
	if (texel->format == WEBGPU_FORMAT_R32UINT)
		return x + y * 100U + z * 10000U + 5U;

	/* rgba16float: twice x + 0.5 + 10 y + 100 z + 1000 (-1 + 2). */
	return 2U * x + 1U + 20U * y + 200U * z + 2000U;
}

/*
 * A storage texture of 4 by 4 written by one submit, then loaded and sampled
 * by the next, which finds what was written (not zeros again).
 */
static void
test_stored(
	const struct texel_case *texel,
	enum webgpu_dimension dimension,
	const char *name,
	uint32_t depth)
{
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *writer;
	struct webgpu_compute_pipeline *reader;
	struct webgpu_object *resources[3];
	struct webgpu_group *stored;
	struct webgpu_group *loaded;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t words[WORDS_MOST];
	uint32_t texels;
	uint32_t index;
	uint32_t wrong;
	uint32_t expected;
	uint32_t count;
	int ready;
	int read;

	ready = page_begin("https://stored.example");
	if (!ready)
		return;
	texels = 16U * depth;
	count = texels * 2U;
	texture = make_texture(dimension, texel->format, 4U, 4U, depth, 1U, 1U,
			       WEBGPU_TEXTURE_STORAGE_BINDING | WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	view = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	out = make_buffer((uint64_t)count * 4U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	writer = make_writer(texel, name, 4U, 4U);
	reader = make_reader(texel, name, 4U, 4U, depth);
	resources[0] = &view->object;
	stored = resource_group(writer, 0U, resources, 1U);
	resources[1] = (struct webgpu_object *)out->handle;
	if (texel->filterable != 0) {
		resources[2] = &make_sampler(WEBGPU_ADDRESS_CLAMP_TO_EDGE)->object;
		loaded = resource_group(reader, 0U, resources, 3U);
	} else {
		loaded = resource_group(reader, 0U, resources, 2U);
	}

	/* One submit writes. */
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, writer, stored, texels, 1U);
	end_pass(pass);
	submit(encoder);
	expect_done("a storage texture is written");

	/* The next reads. */
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, reader, loaded, texels, 1U);
	end_pass(pass);
	read = read_words(encoder, out, words, count);

	/* Every texel as the CPU makes it, loaded and sampled alike. */
	wrong = 0U;
	for (index = 0U; read && index < texels; index++) {
		expected = texel_expected(texel, index % 4U, (index / 4U) % 4U, index / 16U);
		if (words[index] != expected)
			wrong++;
		if (texel->filterable != 0 && words[texels + index] != expected)
			wrong++;
	}
	run_check(read && wrong == 0U, "every texel is read as it was stored");
	page_finish();
}

/* Each face of a cube holds its number; sampling each axis reads that face. */
static void
test_cube(void)
{
	static const char *writing =
		"@group(0) @binding(0) var t: texture_storage_2d_array<rgba8unorm, write>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	let z = id.x / 16u;\n"
		"	textureStore(t, vec2<u32>(id.x % 4u, (id.x / 4u) % 4u), z, vec4<f32>(f32(z * 40u + 7u) / 255.0, 0.0, 0.0, 1.0));\n"
		"}\n";
	static const char *sampling =
		"@group(0) @binding(0) var c: texture_cube<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@group(0) @binding(2) var s: sampler;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	var axes = array<vec3<f32>, 6>(vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(-1.0, 0.0, 0.0), vec3<f32>(0.0, 1.0, 0.0),\n"
		"		vec3<f32>(0.0, -1.0, 0.0), vec3<f32>(0.0, 0.0, 1.0), vec3<f32>(0.0, 0.0, -1.0));\n"
		"	out[id.x] = u32(textureSampleLevel(c, s, axes[id.x], 0.0).r * 255.0 + 0.5);\n"
		"}\n";
	struct webgpu_texture *texture;
	struct webgpu_view *layers;
	struct webgpu_view *cube;
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *writer;
	struct webgpu_compute_pipeline *reader;
	struct webgpu_object *resources[3];
	struct webgpu_group *stored;
	struct webgpu_group *sampled;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t words[6];
	uint32_t index;
	uint32_t wrong;
	int ready;
	int read;

	ready = page_begin("https://cube.example");
	if (!ready)
		return;
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 6U, 1U, 1U,
			       WEBGPU_TEXTURE_STORAGE_BINDING | WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	layers = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_2D_ARRAY, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	cube = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_CUBE, WEBGPU_ASPECT_ALL, WEBGPU_TEXTURE_TEXTURE_BINDING, 0U, WEBGPU_WHOLE);
	out = make_buffer(24U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	writer = make_pipeline(writing, NULL, "", NULL, 0);
	reader = make_pipeline(sampling, NULL, "", NULL, 0);
	resources[0] = &layers->object;
	stored = resource_group(writer, 0U, resources, 1U);
	resources[0] = &cube->object;
	resources[1] = (struct webgpu_object *)out->handle;
	resources[2] = &make_sampler(WEBGPU_ADDRESS_CLAMP_TO_EDGE)->object;
	sampled = resource_group(reader, 0U, resources, 3U);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, writer, stored, 96U, 1U);
	record(pass, reader, sampled, 6U, 1U);
	end_pass(pass);
	read = read_words(encoder, out, words, 6U);

	wrong = 0U;
	for (index = 0U; read && index < 6U; index++) {
		if (words[index] != index * 40U + 7U)
			wrong++;
	}
	run_check(read && wrong == 0U, "each axis of a cube samples its face");
	page_finish();
}

/*
 * Eight levels, each made from the one before by a dispatch that reads that
 * level and writes the next, all in one pass: level L holds at (x, y) the
 * first level's value at (x << L, y << L), plus L.
 */
static void
test_chain(void)
{
	static const char *first =
		"@group(0) @binding(0) var t: texture_storage_2d<r32uint, write>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	textureStore(t, id.xy, vec4<u32>(id.x + id.y * 128u, 0u, 0u, 1u));\n"
		"}\n";
	static const char *next =
		"@group(0) @binding(0) var src: texture_2d<u32>;\n"
		"@group(0) @binding(1) var dst: texture_storage_2d<r32uint, write>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	textureStore(dst, id.xy, textureLoad(src, id.xy * 2u, 0) + vec4<u32>(1u, 0u, 0u, 0u));\n"
		"}\n";
	static const char *picking =
		"@group(0) @binding(0) var t: texture_2d<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	out[0] = textureLoad(t, vec2<u32>(0u, 0u), 7).r;\n"
		"	out[1] = textureLoad(t, vec2<u32>(1u, 1u), 6).r;\n"
		"	out[2] = textureLoad(t, vec2<u32>(5u, 3u), 1).r;\n"
		"	out[3] = textureLoad(t, vec2<u32>(3u, 2u), 4).r;\n"
		"}\n";
	struct webgpu_texture *texture;
	struct webgpu_view *levels[CHAIN_LEVELS];
	struct webgpu_view *whole;
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *writer;
	struct webgpu_compute_pipeline *reducer;
	struct webgpu_compute_pipeline *picker;
	struct webgpu_object *resources[2];
	struct webgpu_group *stored;
	struct webgpu_group *reduced[CHAIN_LEVELS];
	struct webgpu_group *picked;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t words[4];
	uint32_t level;
	int ready;
	int read;

	ready = page_begin("https://chain.example");
	if (!ready)
		return;
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_R32UINT, CHAIN_SIDE, CHAIN_SIDE, 1U, CHAIN_LEVELS, 1U,
			       WEBGPU_TEXTURE_STORAGE_BINDING | WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	for (level = 0U; level < CHAIN_LEVELS; level++)
		levels[level] = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, level, 1U);
	whole = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, WEBGPU_TEXTURE_TEXTURE_BINDING, 0U, WEBGPU_WHOLE);
	out = make_buffer(16U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	writer = make_pipeline(first, NULL, "", NULL, 0);
	reducer = make_pipeline(next, NULL, "", NULL, 0);
	picker = make_pipeline(picking, NULL, "", NULL, 0);
	resources[0] = &levels[0]->object;
	stored = resource_group(writer, 0U, resources, 1U);
	for (level = 1U; level < CHAIN_LEVELS; level++) {
		resources[0] = &levels[level - 1U]->object;
		resources[1] = &levels[level]->object;
		reduced[level] = resource_group(reducer, 0U, resources, 2U);
	}
	resources[0] = &whole->object;
	resources[1] = (struct webgpu_object *)out->handle;
	picked = resource_group(picker, 0U, resources, 2U);

	/* The first level, each next one, then a few texels of them all. */
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, writer, stored, CHAIN_SIDE, CHAIN_SIDE);
	for (level = 1U; level < CHAIN_LEVELS; level++)
		record(pass, reducer, reduced[level], CHAIN_SIDE >> level, CHAIN_SIDE >> level);
	record(pass, picker, picked, 1U, 1U);
	end_pass(pass);
	read = read_words(encoder, out, words, 4U);

	run_check(read && words[0] == 7U, "the last level of the chain");
	run_check(read && words[1] == 64U + 64U * 128U + 6U, "the level before it");
	run_check(read && words[2] == 10U + 6U * 128U + 1U, "the second level");
	run_check(read && words[3] == 48U + 32U * 128U + 4U, "the fifth level");
	page_finish();
}

/* One dispatch reads the same part as a sampled and as a read-only storage texture. */
static void
test_both_reads(void)
{
	static const char *reading =
		"@group(0) @binding(0) var a: texture_2d<f32>;\n"
		"@group(0) @binding(1) var b: texture_storage_2d<rgba8unorm, read>;\n"
		"@group(0) @binding(2) var<storage, read_write> out: array<u32>;\n"
		"fn pack(v: vec4<f32>) -> u32 { return u32(v.r * 255.0 + 0.5) | (u32(v.g * 255.0 + 0.5) << 8u) | (u32(v.b * 255.0 + 0.5) << 16u) | (u32(v.a * 255.0 + 0.5) << 24u); }\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	let p = vec2<u32>(id.x % 4u, id.x / 4u);\n"
		"	out[id.x] = pack(textureLoad(a, p, 0));\n"
		"	out[16u + id.x] = pack(textureLoad(b, p));\n"
		"}\n";
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *writer;
	struct webgpu_compute_pipeline *reader;
	struct webgpu_object *resources[3];
	struct webgpu_group *stored;
	struct webgpu_group *both;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t words[32];
	uint32_t index;
	uint32_t wrong;
	uint32_t expected;
	int ready;
	int read;

	ready = page_begin("https://both.example");
	if (!ready)
		return;
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 1U, 1U, 1U,
			       WEBGPU_TEXTURE_STORAGE_BINDING | WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	view = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	out = make_buffer(128U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	writer = make_writer(&texel_cases[0], "2d", 4U, 4U);
	reader = make_pipeline(reading, NULL, "", NULL, 0);
	resources[0] = &view->object;
	stored = resource_group(writer, 0U, resources, 1U);
	resources[1] = &view->object;
	resources[2] = (struct webgpu_object *)out->handle;
	both = resource_group(reader, 0U, resources, 3U);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, writer, stored, 16U, 1U);
	record(pass, reader, both, 16U, 1U);
	end_pass(pass);
	read = read_words(encoder, out, words, 32U);

	wrong = 0U;
	for (index = 0U; read && index < 16U; index++) {
		expected = texel_expected(&texel_cases[0], index % 4U, index / 4U, 0U);
		if (words[index] != expected || words[16U + index] != expected)
			wrong++;
	}
	run_check(read && wrong == 0U, "sampled and storage reads of one part see the same");
	page_finish();
}

/*
 * What was never written reads as zeros, after the memory has held other bytes:
 * each level and layer of an array, BC1 blocks (which are opaque black as
 * zero bytes), depth and stencil of both kinds, a 3d texture and four samples.
 */
static void
test_zeros(void)
{
	static const char *layered =
		"@group(0) @binding(0) var t: texture_2d_array<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	let i = id.x;\n"
		"	var v = vec4<f32>(1.0);\n"
		"	if (i < 48u) {\n"
		"		v = textureLoad(t, vec2<u32>(i % 4u, (i / 4u) % 4u), i / 16u, 0);\n"
		"	} else {\n"
		"		v = textureLoad(t, vec2<u32>(i % 2u, (i / 2u) % 2u), (i - 48u) / 4u, 1);\n"
		"	}\n"
		"	out[i] = bitcast<u32>(v.r + v.g + v.b + v.a);\n"
		"}\n";
	static const char *blocks =
		"@group(0) @binding(0) var t: texture_2d_array<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	for (var l = 0u; l < 2u; l++) {\n"
		"		let a = textureLoad(t, vec2<u32>(0u, 0u), l, 0);\n"
		"		let b = textureLoad(t, vec2<u32>(7u, 7u), l, 0);\n"
		"		out[l * 2u] = bitcast<u32>(a.r + a.g + a.b) + u32(a.a) + u32(b.a) * 10u;\n"
		"		out[l * 2u + 1u] = bitcast<u32>(b.r + b.g + b.b);\n"
		"	}\n"
		"}\n";
	static const char *depth =
		"@group(0) @binding(0) var t: texture_depth_2d;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	out[id.x] = bitcast<u32>(textureLoad(t, vec2<u32>(id.x % 4u, id.x / 4u), 0));\n"
		"}\n";
	static const char *stencil =
		"@group(0) @binding(0) var t: texture_2d<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	out[id.x] = textureLoad(t, vec2<u32>(id.x % 4u, id.x / 4u), 0).r;\n"
		"}\n";
	static const char *solid =
		"@group(0) @binding(0) var t: texture_3d<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	let v = textureLoad(t, vec3<u32>(id.x % 4u, (id.x / 4u) % 4u, id.x / 16u), 0);\n"
		"	out[id.x] = bitcast<u32>(v.r + v.g + v.b + v.a);\n"
		"}\n";
	static const char *samples =
		"@group(0) @binding(0) var t: texture_multisampled_2d<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	let v = textureLoad(t, vec2<u32>(id.x % 4u, id.x / 4u), 2);\n"
		"	out[id.x] = bitcast<u32>(v.r + v.g + v.b + v.a);\n"
		"}\n";
	static const char *dirtying =
		"@group(0) @binding(0) var t: texture_storage_2d_array<rgba8unorm, write>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	textureStore(t, vec2<u32>(id.x % 64u, id.x / 64u), id.y, vec4<f32>(1.0));\n"
		"}\n";
	struct webgpu_texture *dirty;
	struct webgpu_texture *textures[7];
	struct webgpu_view *views[7];
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *pipelines[7];
	struct webgpu_compute_pipeline *dirtier;
	struct webgpu_object *resources[2];
	struct webgpu_group *groups[7];
	struct webgpu_group *stored;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	static const uint32_t invocations[7] = {60U, 1U, 16U, 16U, 16U, 48U, 16U};
	static const uint32_t counts[7] = {60U, 4U, 16U, 16U, 16U, 48U, 16U};
	uint32_t words[64];
	uint32_t index;
	uint32_t word;
	uint32_t wrong;
	uint32_t expected;
	int ready;
	int read;

	ready = page_begin_with("https://zeros.example", WEBGPU_FEATURE_COMPRESSION_BC);
	if (!ready)
		return;

	/* Memory that holds ones, given back before the textures are made. */
	dirty = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 64U, 64U, 8U, 1U, 1U, WEBGPU_TEXTURE_STORAGE_BINDING, WEBGPU_FORMAT_NONE);
	resources[0] = &make_view(dirty, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE)->object;
	dirtier = make_pipeline(dirtying, NULL, "", NULL, 0);
	stored = resource_group(dirtier, 0U, resources, 1U);
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, dirtier, stored, 4096U, 8U);
	end_pass(pass);
	submit(encoder);
	destroy_texture(dirty);
	expect_done("the memory is dirtied");

	/* Its memory is given back once a later batch is over. */
	out = make_buffer(256U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST);
	write_buffer(out, 0, counts, sizeof(counts));
	encoder = make_encoder();
	submit(encoder);
	expect_done("the dirtied memory is given back");

	/* The textures never written, and their readers, take that memory. */
	textures[0] = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 3U, 2U, 1U, WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	textures[1] = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 8U, 8U, 2U, 1U, 1U, WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	textures[2] = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH32FLOAT, 4U, 4U, 1U, 1U, 1U, WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	textures[3] = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 4U, 4U, 1U, 1U, 1U, WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	textures[4] = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_STENCIL8, 4U, 4U, 1U, 1U, 1U, WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	textures[5] = make_texture(WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 3U, 1U, 1U, WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
	textures[6] = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 1U, 1U, 4U,
				   WEBGPU_TEXTURE_TEXTURE_BINDING | WEBGPU_TEXTURE_RENDER_ATTACHMENT, WEBGPU_FORMAT_NONE);
	views[0] = make_view(textures[0], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	views[1] = make_view(textures[1], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	views[2] = make_view(textures[2], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	views[3] = make_view(textures[3], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_DEPTH_ONLY, 0U, 0U, WEBGPU_WHOLE);
	views[4] = make_view(textures[4], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	views[5] = make_view(textures[5], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	views[6] = make_view(textures[6], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	pipelines[0] = make_pipeline(layered, NULL, "", NULL, 0);
	pipelines[1] = make_pipeline(blocks, NULL, "", NULL, 0);
	pipelines[2] = make_pipeline(depth, NULL, "", NULL, 0);
	pipelines[3] = pipelines[2];
	pipelines[4] = make_pipeline(stencil, NULL, "", NULL, 0);
	pipelines[5] = make_pipeline(solid, NULL, "", NULL, 0);
	pipelines[6] = make_pipeline(samples, NULL, "", NULL, 0);
	resources[1] = (struct webgpu_object *)out->handle;
	for (index = 0U; index < 7U; index++) {
		resources[0] = &views[index]->object;
		groups[index] = resource_group(pipelines[index], 0U, resources, 2U);
	}

	/* Each in turn: the BC1 words are black with alpha one in every layer. */
	for (index = 0U; index < 7U; index++) {
		encoder = make_encoder();
		pass = begin_pass(encoder);
		record(pass, pipelines[index], groups[index], invocations[index], 1U);
		end_pass(pass);
		read = read_words(encoder, out, words, counts[index]);
		wrong = 0U;
		for (word = 0U; read && word < counts[index]; word++) {
			expected = 0U;
			if (index == 1U && word % 2U == 0U)
				expected = 11U;
			if (words[word] != expected)
				wrong++;
		}
		run_check(read && wrong == 0U, "what was never written reads as zeros");
	}

	/* The stencil of the texture whose depth was read already. */
	resources[0] = &make_view(textures[3], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_STENCIL_ONLY, 0U, 0U, WEBGPU_WHOLE)->object;
	stored = resource_group(pipelines[4], 0U, resources, 2U);
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, pipelines[4], stored, 16U, 1U);
	end_pass(pass);
	read = read_words(encoder, out, words, 16U);
	wrong = 0U;
	for (word = 0U; read && word < 16U; word++) {
		if (words[word] != 0U)
			wrong++;
	}
	run_check(read && wrong == 0U, "the stencil beside a read depth is zero");
	page_finish();
}

/*
 * A texture of group 0 sampled with a sampler of group 1: changing only one of
 * the two groups binds the right set.
 */
static void
test_groups(void)
{
	static const char *filling =
		"@group(0) @binding(0) var t: texture_storage_2d<rgba8unorm, write>;\n"
		"@group(0) @binding(1) var<uniform> base: vec4<f32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	textureStore(t, id.xy, vec4<f32>((base.x + f32(id.x)) / 255.0, 0.0, 0.0, 1.0));\n"
		"}\n";
	static const char *sampling =
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(1) @binding(0) var s: sampler;\n"
		"@group(2) @binding(0) var<storage, read_write> out: array<u32>;\n"
		"@group(2) @binding(1) var<uniform> at: vec4<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	out[at.x] = u32(textureSampleLevel(t, s, vec2<f32>(1.25, 0.5), 0.0).r * 255.0 + 0.5);\n"
		"}\n";
	static const float bases[2] = {10.0F, 200.0F};
	struct webgpu_texture *textures[2];
	struct webgpu_view *views[2];
	struct webgpu_sampler *samplers[2];
	struct webgpu_client_buffer *uniforms[2];
	struct webgpu_client_buffer *places[4];
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *filler;
	struct webgpu_compute_pipeline *reader;
	struct webgpu_object *resources[2];
	struct webgpu_group *filled[2];
	struct webgpu_group *texture_groups[2];
	struct webgpu_group *sampler_groups[2];
	struct webgpu_group *outputs[4];
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t words[4];
	uint32_t at[4];
	uint32_t index;
	int ready;
	int read;

	ready = page_begin("https://groups.example");
	if (!ready)
		return;
	filler = make_pipeline(filling, NULL, "", NULL, 0);
	reader = make_pipeline(sampling, NULL, "", NULL, 0);
	out = make_buffer(16U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	for (index = 0U; index < 2U; index++) {
		textures[index] = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 2U, 1U, 1U, 1U, 1U,
					       WEBGPU_TEXTURE_STORAGE_BINDING | WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_NONE);
		views[index] = make_view(textures[index], WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
		uniforms[index] = make_buffer(16U, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_DST);
		write_buffer(uniforms[index], 0, &bases[index], sizeof(bases[index]));
		resources[0] = &views[index]->object;
		resources[1] = (struct webgpu_object *)uniforms[index]->handle;
		filled[index] = resource_group(filler, 0U, resources, 2U);
		texture_groups[index] = resource_group(reader, 0U, resources, 1U);
	}
	samplers[0] = make_sampler(WEBGPU_ADDRESS_CLAMP_TO_EDGE);
	samplers[1] = make_sampler(WEBGPU_ADDRESS_REPEAT);
	for (index = 0U; index < 2U; index++) {
		resources[0] = &samplers[index]->object;
		sampler_groups[index] = resource_group(reader, 1U, resources, 1U);
	}
	for (index = 0U; index < 4U; index++) {
		at[index] = index;
		places[index] = make_buffer(16U, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_DST);
		write_buffer(places[index], 0, &at[index], sizeof(at[index]));
		resources[0] = (struct webgpu_object *)out->handle;
		resources[1] = (struct webgpu_object *)places[index]->handle;
		outputs[index] = resource_group(reader, 2U, resources, 2U);
	}

	/* Both textures filled, then the four pairs, one group changed at a time. */
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, filler, filled[0], 2U, 1U);
	record(pass, filler, filled[1], 2U, 1U);
	set_pipeline(pass, reader);
	set_group(pass, 0, texture_groups[0], NULL, 0);
	set_group(pass, 1, sampler_groups[0], NULL, 0);
	set_group(pass, 2, outputs[0], NULL, 0);
	dispatch(pass, 1, 1);
	set_group(pass, 1, sampler_groups[1], NULL, 0);
	set_group(pass, 2, outputs[1], NULL, 0);
	dispatch(pass, 1, 1);
	set_group(pass, 0, texture_groups[1], NULL, 0);
	set_group(pass, 2, outputs[2], NULL, 0);
	dispatch(pass, 1, 1);
	set_group(pass, 1, sampler_groups[0], NULL, 0);
	set_group(pass, 2, outputs[3], NULL, 0);
	dispatch(pass, 1, 1);
	end_pass(pass);
	read = read_words(encoder, out, words, 4U);

	/* At 1.25 clamp reads the second texel and repeat the first. */
	run_check(read && words[0] == 11U, "the first texture with the clamping sampler");
	run_check(read && words[1] == 10U, "the sampler changed to the repeating one");
	run_check(read && words[2] == 200U, "the texture changed to the second");
	run_check(read && words[3] == 201U, "the sampler changed back");
	page_finish();
}

/*
 * An sRGB view of a texture that is also storage asks for less of its usage:
 * a stored 128 reads as sRGB decodes it.  Without VK_KHR_maintenance2 such a
 * view is an internal error, and the plain views still work.
 */
static void
test_viewed(
	int narrow)
{
	static const char *writing =
		"@group(0) @binding(0) var t: texture_storage_2d<rgba8unorm, write>;\n"
		"@compute @workgroup_size(1) fn main() { textureStore(t, vec2<u32>(0u, 0u), vec4<f32>(128.0 / 255.0)); }\n";
	static const char *loading =
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	let v = textureLoad(t, vec2<u32>(0u, 0u), 0);\n"
		"	out[0] = u32(v.r * 1000.0 + 0.5);\n"
		"	out[1] = u32(v.a * 1000.0 + 0.5);\n"
		"}\n";
	struct webgpu_texture *texture;
	struct webgpu_view *stored_view;
	struct webgpu_view *view;
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *writer;
	struct webgpu_compute_pipeline *reader;
	struct webgpu_object *resources[2];
	struct webgpu_group *stored;
	struct webgpu_group *loaded;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	enum webgpu_error kind;
	unsigned errors;
	uint32_t words[2];
	int ready;
	int read;

	ready = page_begin("https://viewed.example");
	if (!ready)
		return;

	/* The device was made and its thread waits; what the extension allows is taken away for it. */
	if (narrow == 0)
		page_run()->narrow_views = 0U;
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 1U, 1U, 1U, 1U, 1U,
			       WEBGPU_TEXTURE_STORAGE_BINDING | WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_RGBA8UNORM_SRGB);
	stored_view = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	out = make_buffer(8U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	writer = make_pipeline(writing, NULL, "", NULL, 0);
	reader = make_pipeline(loading, NULL, "", NULL, 0);
	resources[0] = &stored_view->object;
	stored = resource_group(writer, 0U, resources, 1U);
	expect_done("a texture with an sRGB view format and its plain view");

	view = make_view(texture, WEBGPU_FORMAT_RGBA8UNORM_SRGB, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, WEBGPU_TEXTURE_TEXTURE_BINDING, 0U, WEBGPU_WHOLE);
	if (narrow == 0) {
		errors = done(&kind);
		run_check(errors == 1U && kind == WEBGPU_ERROR_INTERNAL, "an sRGB view without maintenance2 is an internal error");
		view = stored_view;
	} else {
		expect_done("an sRGB view asks for less usage");
	}

	resources[0] = &view->object;
	resources[1] = (struct webgpu_object *)out->handle;
	loaded = resource_group(reader, 0U, resources, 2U);
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, writer, stored, 1U, 1U);
	record(pass, reader, loaded, 1U, 1U);
	end_pass(pass);
	read = read_words(encoder, out, words, 2U);


	/* 128/255 decodes to 0.21586, within a GPU's error; alpha is not encoded. */
	if (narrow != 0)
		run_check(read && words[0] >= 215U && words[0] <= 217U && words[1] == 502U, "the sRGB view decodes the colour");
	else
		run_check(read && words[0] == 502U && words[1] == 502U, "the plain view still reads");
	page_finish();
}

/*
 * A storage texture of rg32float needs StorageImageExtendedFormats: with it the
 * shader stores and loads, without it the pipeline is an internal error and
 * nothing is given to Vulkan.
 */
static void
test_extended(
	int extended)
{
	static const char *copying =
		"@group(0) @binding(0) var t: texture_storage_2d<rg32float, read>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	let v = textureLoad(t, vec2<u32>(1u, 1u));\n"
		"	out[0] = u32(v.r + v.g * 100.0 + v.a * 1000.0);\n"
		"}\n";
	static const char *writing =
		"@group(0) @binding(0) var t: texture_storage_2d<rg32float, write>;\n"
		"@compute @workgroup_size(1) fn main() { textureStore(t, vec2<u32>(1u, 1u), vec4<f32>(3.0, 4.0, 5.0, 6.0)); }\n";
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *writer;
	struct webgpu_compute_pipeline *reader;
	struct webgpu_object *resources[2];
	struct webgpu_group *stored;
	struct webgpu_group *loaded;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	enum webgpu_error kind;
	unsigned errors;
	uint32_t word;
	int ready;
	int read;

	ready = page_begin("https://extended.example");
	if (!ready)
		return;
	if (extended == 0)
		page_run()->extended_formats = 0U;
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RG32FLOAT, 4U, 4U, 1U, 1U, 1U, WEBGPU_TEXTURE_STORAGE_BINDING, WEBGPU_FORMAT_NONE);
	view = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	writer = make_pipeline(writing, NULL, "", NULL, 0);
	if (extended == 0) {
		errors = done(&kind);
		run_check(errors == 1U && kind == WEBGPU_ERROR_INTERNAL, "a storage format the GPU lacks is an internal error");
		page_finish();
		return;
	}

	reader = make_pipeline(copying, NULL, "", NULL, 0);
	out = make_buffer(4U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	resources[0] = &view->object;
	stored = resource_group(writer, 0U, resources, 1U);
	resources[1] = (struct webgpu_object *)out->handle;
	loaded = resource_group(reader, 0U, resources, 2U);
	encoder = make_encoder();
	pass = begin_pass(encoder);
	record(pass, writer, stored, 1U, 1U);
	record(pass, reader, loaded, 1U, 1U);
	end_pass(pass);
	read = read_words(encoder, out, &word, 1U);

	/* Red 3 and green 4 kept, alpha one. */
	run_check(read && word == 3U + 400U + 1000U, "a rg32float storage texture stores and loads");
	page_finish();
}
