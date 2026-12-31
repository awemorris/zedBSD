/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's textures and samplers: every way of calling a
 * function that samples or gathers on every texture it takes, the values read
 * back from textures of every shape, levels and biases, depth and comparison,
 * gathers, textureSampleBaseClampToEdge, handles passed through functions and
 * the list of the bindings.
 *
 * What is expected is worked out here from the WGSL specification and
 * Vulkan's choice of texels for nearest filtering.  The translations are given
 * the places wgsl_emit_bindings numbers, so each case's rows are written out
 * by hand in the order of its declarations.
 */

#include "browser-wgsl-emit-host-test.h"

#include <vulkan/vulkan.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most characters of a source, of a label and of a listing. */
#define SAMPLE_SOURCE		2048U
#define SAMPLE_TEXT		512U

/* The text the translation refuses a call without its binding with, and one not translated yet. */
#define SAMPLE_UNBOUND		"a resource of the shader has no binding"
#define SAMPLE_LATER		"this part of the shading language is not translated yet"

/* The text nvrtx's front end refuses a texture in a compute shader with. */
#define SAMPLE_NVRTX_COMPUTE	"image or sampler access in a compute shader"

/* The side of a picture. */
#define SAMPLE_SIDE		16U

/* The shapes of textures the table tries: its type, its coordinates, offset and gradients. */
struct sample_shape {
	const char *type;
	const char *coords;
	const char *offset;	/* NULL: none taken */
	const char *gradient;	/* NULL: textureSampleGrad takes none */
	int arrayed;
	int depth;
	int cube_array;
};

/* One function of the table. */
struct sample_function {
	const char *name;
	const char *sampler;
	const char *extra;	/* NULL: none, "" : the shape's gradients */
	const char *depth_extra;	/* what a depth texture takes instead, or NULL */
	uint32_t colour;	/* the colour shapes it takes, a bit each */
	uint32_t depth;		/* the depth shapes it takes, a bit each */
	int component;		/* textureGather's, before a colour texture */
	int offset;		/* whether it takes an offset */
};

static const struct sample_shape sample_colour_shapes[] = {
	{ "texture_1d<f32>", "p.x / 16.0", NULL, NULL, 0, 0, 0 },
	{ "texture_2d<f32>", "p.xy / 16.0", "vec2i(1, -2)", "vec2f(0.25, 0.0), vec2f(0.0, 0.25)", 0, 0, 0 },
	{ "texture_2d_array<f32>", "p.xy / 16.0", "vec2i(-8, 7)", "vec2f(0.25, 0.0), vec2f(0.0, 0.25)", 1, 0, 0 },
	{ "texture_3d<f32>", "vec3f(p.xy / 16.0, 0.5)", "vec3i(1, 0, -1)", "vec3f(0.25), vec3f(0.5)", 0, 0, 0 },
	{ "texture_cube<f32>", "vec3f(p.xy - 4.0, 1.0)", NULL, "vec3f(0.25), vec3f(0.5)", 0, 0, 0 },
	{ "texture_cube_array<f32>", "vec3f(p.xy - 4.0, 1.0)", NULL, "vec3f(0.25), vec3f(0.5)", 1, 0, 1 },
	{ "texture_2d<i32>", "p.xy / 16.0", "vec2i(0, 0)", NULL, 0, 0, 0 },
	{ "texture_2d<u32>", "p.xy / 16.0", "vec2i(3, 3)", NULL, 0, 0, 0 }
};

static const struct sample_shape sample_depth_shapes[] = {
	{ "texture_depth_2d", "p.xy / 16.0", "vec2i(1, -2)", NULL, 0, 1, 0 },
	{ "texture_depth_2d_array", "p.xy / 16.0", "vec2i(-8, 7)", NULL, 1, 1, 0 },
	{ "texture_depth_cube", "vec3f(p.xy - 4.0, 1.0)", NULL, NULL, 0, 1, 0 },
	{ "texture_depth_cube_array", "vec3f(p.xy - 4.0, 1.0)", NULL, NULL, 1, 1, 1 }
};

/* Every function that takes a sampler, with the shapes of each it takes (builtin-texture.c's table). */
static const struct sample_function sample_functions[] = {
	{ "textureSample", "sampler", NULL, NULL, 0x3fU, 0xfU, 0, 1 },
	{ "textureSampleBias", "sampler", "0.5", NULL, 0x3eU, 0U, 0, 1 },
	{ "textureSampleLevel", "sampler", "1.0", "1", 0x3fU, 0xfU, 0, 1 },
	{ "textureSampleLevel", "sampler", "0.5", "1u", 0x3fU, 0xfU, 0, 1 },
	{ "textureSampleGrad", "sampler", "", NULL, 0x3eU, 0U, 0, 1 },
	{ "textureSampleCompare", "sampler_comparison", "0.5", "0.5", 0U, 0xfU, 0, 1 },
	{ "textureSampleCompareLevel", "sampler_comparison", "0.5", "0.5", 0U, 0xfU, 0, 1 },
	{ "textureGather", "sampler", NULL, NULL, 0xf6U & ~0x8U, 0xfU, 1, 1 },
	{ "textureGatherCompare", "sampler_comparison", "0.5", "0.5", 0U, 0xfU, 0, 1 },
	{ "textureSampleBaseClampToEdge", "sampler", NULL, NULL, 0x2U, 0U, 0, 0 }
};

/* The vertex shader of the draws: one triangle over the whole picture. */
#define SAMPLE_VERTEX \
	"@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {\n" \
	"	let p = array(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));\n" \
	"	return vec4f(p[i], 0.0, 1.0);\n" \
	"}\n"

static void sample_table(void);
static void sample_table_one(const struct sample_function *function, const struct sample_shape *shape, int offset, uint32_t *count);
static int sample_compute(const char *name, const char *source, struct emit_resource *resources, uint32_t count, int gathers);
static void sample_buffer(struct emit_resource *resource, uint32_t binding, void *data, size_t size);
static void sample_texture(struct emit_resource *resource, uint32_t binding, uint32_t format, void *data, size_t size, uint32_t width, uint32_t height, uint32_t layers);
static void sample_compare(const char *name, const float *given, const float *expected, uint32_t words);
static void sample_pixels(const char *name, const struct emit_picture *picture, const uint32_t *expected);
static void sample_draw(const char *name, const char *source, struct emit_resource *resources, uint32_t count, const uint32_t *expected);
static void sample_shapes(void);
static void sample_implicit(void);
static void sample_two_levels(float *texels);
static void sample_levels(void);
static void sample_bias(void);
static void sample_depth(void);
static void sample_depth_draws(void);
static void sample_gathers(void);
static void sample_clamp(void);
static void sample_handles(void);
static void sample_listing(void);
static void sample_listed(const char *name, const char *source, const char *expected);

/*
 * Runs the cases of the textures and the samplers.
 */
void
emit_sample_cases(void)
{
	/* The list of the bindings, then the translations given its places. */
	sample_listing();
	emit_list_bindings(1);

	/* Every way of calling every function, then what they read. */
	sample_table();
	sample_shapes();
	sample_implicit();
	sample_levels();
	sample_bias();
	sample_depth();
	sample_depth_draws();
	sample_gathers();
	sample_clamp();
	sample_handles();

	/* What the loads and the queries of textures still say. */
	emit_refused("sample-dimensions-later",
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@fragment fn fs() -> @location(0) vec4f { return vec4f(f32(textureDimensions(t).x)); }\n",
		ENOTSUP, SAMPLE_LATER);
	emit_list_bindings(0);

	/* A texture sampled with no binding for the pair is refused. */
	emit_refused("sample-unbound",
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"@fragment fn fs() -> @location(0) vec4f { return textureSample(t, s, vec2f(0.5)); }\n",
		ENOTSUP, SAMPLE_UNBOUND);
}

/*
 * Every function on every texture it takes, with and without an offset and
 * with layers of both integer kinds, translated and read by the drivers.
 */
static void
sample_table(void)
{
	const struct sample_function *function;
	const struct sample_shape *shape;
	uint32_t count;
	uint32_t index;
	uint32_t bit;

	/* Each function, each colour and depth shape it takes, without and with an offset. */
	count = 0U;
	for (index = 0U; index < sizeof(sample_functions) / sizeof(sample_functions[0]); index++) {
		function = &sample_functions[index];
		for (bit = 0U; bit < sizeof(sample_colour_shapes) / sizeof(sample_colour_shapes[0]); bit++) {
			if ((function->colour & (1U << bit)) == 0U)
				continue;
			shape = &sample_colour_shapes[bit];
			sample_table_one(function, shape, 0, &count);
			if (function->offset && shape->offset != NULL)
				sample_table_one(function, shape, 1, &count);
		}
		for (bit = 0U; bit < sizeof(sample_depth_shapes) / sizeof(sample_depth_shapes[0]); bit++) {
			if ((function->depth & (1U << bit)) == 0U)
				continue;
			shape = &sample_depth_shapes[bit];
			sample_table_one(function, shape, 0, &count);
			if (function->offset && shape->offset != NULL)
				sample_table_one(function, shape, 1, &count);
		}
	}
	printf("%u calls of the texture functions translated\n", count);
}

/* One call of one function on one shape in a fragment shader. */
static void
sample_table_one(
	const struct sample_function *function,
	const struct sample_shape *shape,
	int offset,
	uint32_t *count)
{
	char source[SAMPLE_SOURCE];
	char name[SAMPLE_TEXT];
	char tail[SAMPLE_TEXT];
	const char *layer;
	const char *extra;
	const char *comma;
	const char *moved;
	const char *at;
	const char *given;
	const char *component;
	int gathers;
	int gradients;
	int flat;
	int differs;

	/* What comes after the coordinates: the layer, the function's own and the offset. */
	layer = "";
	if (shape->arrayed) {
		layer = ", i32(p.x)";
		if (offset)
			layer = ", u32(p.y)";
	}
	extra = function->extra;
	if (shape->depth && function->depth_extra != NULL)
		extra = function->depth_extra;
	differs = 1;
	if (extra != NULL)
		differs = strcmp(extra, "");
	if (differs == 0)
		extra = shape->gradient;
	component = "";
	if (function->component && !shape->depth)
		component = "2, ";
	comma = "";
	given = "";
	if (extra != NULL) {
		comma = ", ";
		given = extra;
	}
	moved = "";
	if (offset)
		moved = ", ";
	at = "";
	if (offset)
		at = shape->offset;
	(void)snprintf(tail, sizeof(tail), "%s%s%s%s%s", layer, comma, given, moved, at);

	/* The source and its name. */
	(void)snprintf(source, sizeof(source),
		"@group(0) @binding(0) var t: %s;\n"
		"@group(0) @binding(1) var s: %s;\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"	return vec4f(%s(%st, s, %s%s));\n"
		"}\n",
		shape->type, function->sampler, function->name, component, shape->coords, tail);
	(void)snprintf(name, sizeof(name), "table-%u", *count);

	/*
	 * PowerVR's compiler refuses gathers and cube arrays, and gradients for
	 * anything but a flat two-dimensional image without an offset: the
	 * others need more words than it can give a lookup.
	 */
	gathers = strncmp(function->name, "textureGather", 13U) == 0;
	gradients = strcmp(function->name, "textureSampleGrad");
	flat = strncmp(shape->type, "texture_2d<", 11U);
	if (gathers || shape->cube_array || (gradients == 0 && (offset || flat != 0)))
		emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	(void)emit_only(name, source, NULL);
	(*count)++;
}

/*
 * Translates the compute entry of a source, reads it with the drivers' front
 * ends and runs it once over the resources; 1 when it ran.
 */
static int
sample_compute(
	const char *name,
	const char *source,
	struct emit_resource *resources,
	uint32_t count,
	int gathers)
{
	struct wgsl_emitted emitted;
	uint32_t groups[3];
	int complaints;
	int translated;
	int status;
	int passed;
	int device;

	/* The module, read by the drivers. */
	translated = emit_words(name, source, NULL, 0U, &emitted);
	if (!translated)
		return 0;
	emit_driver_refuses_by("nvrtx", SAMPLE_NVRTX_COMPUTE);
	if (gathers)
		emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	passed = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
	device = emit_with_device();
	if (!passed || !device) {
		wgsl_emitted_release(&emitted);
		return 0;
	}

	/* The run, with no message of the validation layer. */
	groups[0] = 1U;
	groups[1] = 1U;
	groups[2] = 1U;
	complaints = emit_device_complaints();
	status = emit_device_compute(emitted.words, emitted.count, resources, count, groups);
	emit_check(name, status == 0 && emit_device_complaints() == complaints, "not run on the device");
	wgsl_emitted_release(&emitted);

	/* Succeeded or not: whether there is anything to compare. */
	return status == 0;
}

/* The output's storage buffer. */
static void
sample_buffer(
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

/* A texture of one level with a nearest, clamping sampler. */
static void
sample_texture(
	struct emit_resource *resource,
	uint32_t binding,
	uint32_t format,
	void *data,
	size_t size,
	uint32_t width,
	uint32_t height,
	uint32_t layers)
{
	/* A 2D picture, an array when it has layers. */
	memset(resource, 0, sizeof(*resource));
	resource->kind = EMIT_TEXTURE;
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

/* Compares the f32 values a run left, saying the first that differs. */
static void
sample_compare(
	const char *name,
	const float *given,
	const float *expected,
	uint32_t words)
{
	char detail[SAMPLE_TEXT];
	uint32_t index;

	/* Nearest filtering and comparisons give exact values. */
	for (index = 0U; index < words; index++) {
		if (given[index] == expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %g, not %g", index, (double)given[index], (double)expected[index]);
		emit_check(name, 0, detail);
		return;
	}
}

/* Compares every pixel of a picture, saying the first that differs. */
static void
sample_pixels(
	const char *name,
	const struct emit_picture *picture,
	const uint32_t *expected)
{
	char detail[SAMPLE_TEXT];
	uint32_t index;

	/* Each pixel. */
	for (index = 0U; index < SAMPLE_SIDE * SAMPLE_SIDE; index++) {
		if (picture->pixels[index] == expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "pixel %u,%u is %08x, not %08x",
			index % SAMPLE_SIDE, index / SAMPLE_SIDE, picture->pixels[index], expected[index]);
		emit_check(name, 0, detail);
		return;
	}
}

/* Draws the triangle with a fragment shader over the resources and compares the pixels. */
static void
sample_draw(
	const char *name,
	const char *source,
	struct emit_resource *resources,
	uint32_t count,
	const uint32_t *expected)
{
	static struct emit_picture picture;
	int drawn;

	/* One triangle of three vertices. */
	memset(&picture, 0, sizeof(picture));
	picture.resources = resources;
	picture.resource_count = count;
	picture.vertices = 3U;
	drawn = emit_draw(name, source, &picture);
	if (drawn)
		sample_pixels(name, &picture, expected);
}

/*
 * Textures of every shape, each texel of its own value, read back at the
 * middle of each: the first row is at t 0, the layer and the slice as said,
 * the faces of a cube as Vulkan picks them, layers outside held inside and an
 * offset moving the texel.
 */
static void
sample_shapes(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var t2: texture_2d<f32>;\n"
		"@group(0) @binding(2) var ta: texture_2d_array<f32>;\n"
		"@group(0) @binding(3) var t3: texture_3d<f32>;\n"
		"@group(0) @binding(4) var tc: texture_cube<f32>;\n"
		"@group(0) @binding(5) var t1: texture_1d<f32>;\n"
		"@group(0) @binding(6) var s: sampler;\n"
		"fn face(f: i32, a: f32, b: f32) -> vec3f {\n"
		"	switch f {\n"
		"	case 0: { return vec3f(1.0, -b, -a); }\n"
		"	case 1: { return vec3f(-1.0, -b, a); }\n"
		"	case 2: { return vec3f(a, 1.0, b); }\n"
		"	case 3: { return vec3f(a, -1.0, -b); }\n"
		"	case 4: { return vec3f(a, -b, 1.0); }\n"
		"	default: { return vec3f(-a, -b, -1.0); }\n"
		"	}\n"
		"}\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	var n = 0u;\n"
		"	for (var y = 0; y < 4; y++) { for (var x = 0; x < 4; x++) {\n"
		"		o[n] = textureSampleLevel(t2, s, (vec2f(f32(x), f32(y)) + 0.5) / 4.0, 0.0).x; n++;\n"
		"	} }\n"
		"	for (var l = 0; l < 3; l++) { for (var y = 0; y < 2; y++) { for (var x = 0; x < 2; x++) {\n"
		"		let c = (vec2f(f32(x), f32(y)) + 0.5) / 2.0;\n"
		"		o[n] = textureSampleLevel(ta, s, c, l, 0.0).x; n++;\n"
		"		o[n] = textureSampleLevel(t3, s, vec3f(c, (f32(l) + 0.5) / 3.0), 0.0).x; n++;\n"
		"	} } }\n"
		"	for (var f = 0; f < 6; f++) { for (var j = 0; j < 2; j++) { for (var i = 0; i < 2; i++) {\n"
		"		let d = face(f, f32(i) - 0.5, f32(j) - 0.5);\n"
		"		o[n] = textureSampleLevel(tc, s, d, 0.0).x; n++;\n"
		"	} } }\n"
		"	for (var x = 0; x < 4; x++) { o[n] = textureSampleLevel(t1, s, (f32(x) + 0.5) / 4.0, 0.0).x; n++; }\n"
		"	o[n] = textureSampleLevel(ta, s, vec2f(0.25), -5, 0.0).x; n++;\n"
		"	o[n] = textureSampleLevel(ta, s, vec2f(0.25), 9u, 0.0).x; n++;\n"
		"	o[n] = textureSampleLevel(t2, s, vec2f(0.125), 0.0, vec2i(1, 2)).x; n++;\n"
		"}\n";
	static float output[71];
	static float expected[71];
	static float flat[16];
	static float layered[12];
	static float volume[12];
	static float cube[24];
	static float line[4];
	struct emit_resource resources[6];
	uint32_t index;
	uint32_t n;
	uint32_t l;
	uint32_t i;
	int ran;

	/* Each texel's value says its picture and place. */
	for (index = 0U; index < 16U; index++)
		flat[index] = 1.0f + (float)index;
	for (index = 0U; index < 12U; index++) {
		layered[index] = 100.0f + (float)index;
		volume[index] = 200.0f + (float)index;
	}
	for (index = 0U; index < 24U; index++)
		cube[index] = 300.0f + (float)index;
	for (index = 0U; index < 4U; index++)
		line[index] = 400.0f + (float)index;

	/* What the loops of the shader read, in their order. */
	n = 0U;
	for (index = 0U; index < 16U; index++)
		expected[n++] = 1.0f + (float)index;
	for (l = 0U; l < 3U; l++) {
		for (i = 0U; i < 4U; i++) {
			expected[n++] = 100.0f + (float)(l * 4U + i);
			expected[n++] = 200.0f + (float)(l * 4U + i);
		}
	}
	for (index = 0U; index < 24U; index++)
		expected[n++] = 300.0f + (float)index;
	for (index = 0U; index < 4U; index++)
		expected[n++] = 400.0f + (float)index;
	expected[n++] = 100.0f;
	expected[n++] = 108.0f;
	expected[n++] = 10.0f;

	/* The buffer and the five textures, each with the sampler. */
	sample_buffer(&resources[0], 0U, output, sizeof(output));
	sample_texture(&resources[1], 1U, VK_FORMAT_R32_SFLOAT, flat, sizeof(flat), 4U, 4U, 1U);
	sample_texture(&resources[2], 2U, VK_FORMAT_R32_SFLOAT, layered, sizeof(layered), 2U, 2U, 3U);
	sample_texture(&resources[3], 3U, VK_FORMAT_R32_SFLOAT, volume, sizeof(volume), 2U, 2U, 3U);
	resources[3].shape = EMIT_SHAPE_3D;
	sample_texture(&resources[4], 4U, VK_FORMAT_R32_SFLOAT, cube, sizeof(cube), 2U, 2U, 6U);
	resources[4].shape = EMIT_SHAPE_CUBE;
	sample_texture(&resources[5], 5U, VK_FORMAT_R32_SFLOAT, line, sizeof(line), 4U, 1U, 1U);
	resources[5].shape = EMIT_SHAPE_1D;
	ran = sample_compute("sample-shapes", source, resources, 6U, 0);
	if (ran)
		sample_compare("sample-shapes", output, expected, n);
}

/*
 * textureSample in a fragment shader with the implicit level, with an offset:
 * the picture's first row shows the texture's first row.
 */
static void
sample_implicit(void)
{
	static const char plain[] =
		SAMPLE_VERTEX
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"	return textureSample(t, s, p.xy / 16.0);\n"
		"}\n";
	static const char moved[] =
		SAMPLE_VERTEX
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"	return textureSample(t, s, p.xy / 16.0, vec2i(1, 0));\n"
		"}\n";
	static uint32_t texels[16];
	static uint32_t expected[256];
	struct emit_resource resource;
	uint32_t column;
	uint32_t row;
	uint32_t x;

	/* Each texel's colour says its place. */
	for (row = 0U; row < 4U; row++) {
		for (column = 0U; column < 4U; column++)
			texels[row * 4U + column] = 0xff070000U | (row * 60U) << 8 | column * 60U;
	}
	sample_texture(&resource, 0U, VK_FORMAT_R8G8B8A8_UNORM, texels, sizeof(texels), 4U, 4U, 1U);

	/* Four pixels of each texel. */
	for (row = 0U; row < 16U; row++) {
		for (column = 0U; column < 16U; column++)
			expected[row * 16U + column] = texels[(row / 4U) * 4U + column / 4U];
	}
	sample_draw("sample-implicit", plain, &resource, 1U, expected);

	/* One texel to the right, held at the edge. */
	for (row = 0U; row < 16U; row++) {
		for (column = 0U; column < 16U; column++) {
			x = column / 4U + 1U;
			if (x > 3U)
				x = 3U;
			expected[row * 16U + column] = texels[(row / 4U) * 4U + x];
		}
	}
	sample_draw("sample-offset", moved, &resource, 1U, expected);
}

/* A 4x4 level of 10 and after it a 2x2 level of 20. */
static void
sample_two_levels(
	float *texels)
{
	uint32_t index;

	/* The sixteen of level 0, then the four of level 1. */
	for (index = 0U; index < 16U; index++)
		texels[index] = 10.0f;
	for (index = 16U; index < 20U; index++)
		texels[index] = 20.0f;
}

/* Two levels, read by textureSampleLevel and textureSampleGrad. */
static void
sample_levels(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var t: texture_2d<f32>;\n"
		"@group(0) @binding(2) var s: sampler;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	let c = vec2f(0.5);\n"
		"	o[0] = textureSampleLevel(t, s, c, 0.0).x;\n"
		"	o[1] = textureSampleLevel(t, s, c, 1.0).x;\n"
		"	o[2] = textureSampleLevel(t, s, c, 7.0).x;\n"
		"	o[3] = textureSampleLevel(t, s, c, -3.0).x;\n"
		"	o[4] = textureSampleGrad(t, s, c, vec2f(0.01, 0.0), vec2f(0.0, 0.01)).x;\n"
		"	o[5] = textureSampleGrad(t, s, c, vec2f(0.5, 0.0), vec2f(0.0, 0.5)).x;\n"
		"}\n";
	static const float expected[6] = { 10.0f, 20.0f, 20.0f, 10.0f, 10.0f, 20.0f };
	static float output[6];
	static float texels[20];
	struct emit_resource resources[2];
	int ran;

	/* Level 0 is all 10 and level 1 all 20. */
	sample_two_levels(texels);
	sample_buffer(&resources[0], 0U, output, sizeof(output));
	sample_texture(&resources[1], 1U, VK_FORMAT_R32_SFLOAT, texels, sizeof(texels), 4U, 4U, 1U);
	resources[1].levels = 2U;
	ran = sample_compute("sample-levels", source, resources, 2U, 0);
	if (ran)
		sample_compare("sample-levels", output, expected, 6U);
}

/*
 * textureSampleBias over the whole picture, where the implicit level is -2
 * (a quarter of a texel a pixel): each quarter of the columns its own bias,
 * the ones outside -16 and 15.99 held there.
 */
static void
sample_bias(void)
{
	static const char source[] =
		SAMPLE_VERTEX
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"	let bias = array(0.0, 3.0, 100.0, -100.0);\n"
		"	let v = textureSampleBias(t, s, p.xy / 16.0, bias[u32(p.x) / 4u]);\n"
		"	return vec4f(v.x / 255.0, 0.0, 0.0, 1.0);\n"
		"}\n";
	static const uint32_t levels[4] = { 10U, 20U, 20U, 10U };
	static float texels[20];
	static uint32_t expected[256];
	struct emit_resource resource;
	uint32_t index;

	/* Level 0 is all 10 and level 1 all 20. */
	sample_two_levels(texels);
	sample_texture(&resource, 0U, VK_FORMAT_R32_SFLOAT, texels, sizeof(texels), 4U, 4U, 1U);
	resource.levels = 2U;
	for (index = 0U; index < 256U; index++)
		expected[index] = 0xff000000U | levels[(index % 16U) / 4U];
	sample_draw("sample-bias", source, &resource, 1U, expected);
}

/*
 * A depth texture read by level, compared by comparison samplers of three
 * functions, gathered and gathered comparing, and compared with an offset.
 * The texels are 0.1 0.4 on the first row and 0.6 0.9 on the second.
 */
static void
sample_depth(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var d: texture_depth_2d;\n"
		"@group(0) @binding(2) var s: sampler;\n"
		"@group(0) @binding(3) var less: sampler_comparison;\n"
		"@group(0) @binding(4) var greater: sampler_comparison;\n"
		"@group(0) @binding(5) var lessEqual: sampler_comparison;\n"
		"fn put(n: u32, v: vec4f) { o[n] = v.x; o[n + 1u] = v.y; o[n + 2u] = v.z; o[n + 3u] = v.w; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	var n = 0u;\n"
		"	for (var y = 0; y < 2; y++) { for (var x = 0; x < 2; x++) {\n"
		"		let c = (vec2f(f32(x), f32(y)) + 0.5) / 2.0;\n"
		"		o[n] = textureSampleLevel(d, s, c, 0);\n"
		"		o[n + 1u] = textureSampleLevel(d, s, c, 0u);\n"
		"		o[n + 2u] = textureSampleCompareLevel(d, less, c, 0.5);\n"
		"		o[n + 3u] = textureSampleCompareLevel(d, greater, c, 0.5);\n"
		"		o[n + 4u] = textureSampleCompareLevel(d, lessEqual, c, 0.4);\n"
		"		n += 5u;\n"
		"	} }\n"
		"	put(20u, textureGather(d, s, vec2f(0.5)));\n"
		"	put(24u, textureGatherCompare(d, less, vec2f(0.5), 0.5));\n"
		"	o[28] = textureSampleCompareLevel(d, less, vec2f(0.25), 0.3);\n"
		"	o[29] = textureSampleCompareLevel(d, less, vec2f(0.25), 0.3, vec2i(1, 0));\n"
		"}\n";
	static float texels[4] = { 0.1f, 0.4f, 0.6f, 0.9f };
	static const float expected[30] = {
		0.1f, 0.1f, 0.0f, 1.0f, 0.0f,
		0.4f, 0.4f, 0.0f, 1.0f, 1.0f,
		0.6f, 0.6f, 1.0f, 0.0f, 1.0f,
		0.9f, 0.9f, 1.0f, 0.0f, 1.0f,
		0.6f, 0.9f, 0.4f, 0.1f,
		1.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 1.0f
	};
	static float output[30];
	struct emit_resource resources[5];
	uint32_t index;
	int ran;

	/* The depth with each of its four samplers, in the order of the samplers. */
	sample_buffer(&resources[0], 0U, output, sizeof(output));
	for (index = 1U; index < 5U; index++)
		sample_texture(&resources[index], index, VK_FORMAT_D32_SFLOAT, texels, sizeof(texels), 2U, 2U, 1U);
	resources[2].compare = (uint32_t)VK_COMPARE_OP_LESS + 1U;
	resources[3].compare = (uint32_t)VK_COMPARE_OP_GREATER + 1U;
	resources[4].compare = (uint32_t)VK_COMPARE_OP_LESS_OR_EQUAL + 1U;
	ran = sample_compute("sample-depth", source, resources, 5U, 1);
	if (ran)
		sample_compare("sample-depth", output, expected, 30U);
}

/* textureSample and textureSampleCompare of a depth texture in a fragment shader. */
static void
sample_depth_draws(void)
{
	static const char plain[] =
		SAMPLE_VERTEX
		"@group(0) @binding(0) var d: texture_depth_2d;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"	return vec4f(textureSample(d, s, p.xy / 16.0), 0.0, 0.0, 1.0);\n"
		"}\n";
	static const char compared[] =
		SAMPLE_VERTEX
		"@group(0) @binding(0) var d: texture_depth_2d;\n"
		"@group(0) @binding(1) var s: sampler_comparison;\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"	return vec4f(textureSampleCompare(d, s, p.xy / 16.0, 0.3), 0.0, 0.0, 1.0);\n"
		"}\n";
	static float texels[4] = { 0.0f, 0.2f, 0.4f, 1.0f };
	static const uint32_t bytes[4] = { 0U, 51U, 102U, 255U };
	static uint32_t expected[256];
	struct emit_resource resource;
	uint32_t index;
	uint32_t texel;

	/* Each quarter shows its texel as red. */
	sample_texture(&resource, 0U, VK_FORMAT_D32_SFLOAT, texels, sizeof(texels), 2U, 2U, 1U);
	for (index = 0U; index < 256U; index++) {
		texel = (index / 16U / 8U) * 2U + (index % 16U) / 8U;
		expected[index] = 0xff000000U | bytes[texel];
	}
	sample_draw("sample-depth-draw", plain, &resource, 1U, expected);

	/* Where 0.3 is less than the texel, 1: the texels 0.4 and 1. */
	resource.compare = (uint32_t)VK_COMPARE_OP_LESS + 1U;
	for (index = 0U; index < 256U; index++) {
		texel = (index / 16U / 8U) * 2U + (index % 16U) / 8U;
		expected[index] = 0xff000000U;
		if (texel >= 2U)
			expected[index] = 0xff0000ffU;
	}
	sample_draw("sample-compare-draw", compared, &resource, 1U, expected);
}

/*
 * textureGather of each component, of i32 and u32 textures and of a layer of
 * an array: the four texels of the middle in the order (0,1), (1,1), (1,0),
 * (0,0), a component a one-channel texture has not giving 0, or 1 for the
 * fourth.
 */
static void
sample_gathers(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var t: texture_2d<f32>;\n"
		"@group(0) @binding(2) var u: texture_2d<u32>;\n"
		"@group(0) @binding(3) var i: texture_2d<i32>;\n"
		"@group(0) @binding(4) var a: texture_2d_array<f32>;\n"
		"@group(0) @binding(5) var s: sampler;\n"
		"fn put(n: u32, v: vec4f) { o[n] = v.x; o[n + 1u] = v.y; o[n + 2u] = v.z; o[n + 3u] = v.w; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	let c = vec2f(0.5);\n"
		"	put(0u, textureGather(0, t, s, c));\n"
		"	put(4u, textureGather(1u, t, s, c));\n"
		"	put(8u, textureGather(2, t, s, c));\n"
		"	put(12u, textureGather(3, t, s, c));\n"
		"	put(16u, vec4f(textureGather(0, u, s, c)));\n"
		"	put(20u, vec4f(textureGather(3, u, s, c)));\n"
		"	put(24u, vec4f(textureGather(0, i, s, c)));\n"
		"	put(28u, textureGather(0, a, s, c, 1));\n"
		"	put(32u, textureGather(0, t, s, vec2f(0.25), vec2i(1, 0)));\n"
		"}\n";
	static float texels[16];
	static uint32_t unsigned_texels[4] = { 100U, 101U, 102U, 103U };
	static uint32_t signed_texels[4] = { (uint32_t)-4, (uint32_t)-3, (uint32_t)-2, (uint32_t)-1 };
	static float layered[8] = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f };
	static const uint32_t order[4] = { 2U, 3U, 1U, 0U };
	static float output[36];
	static float expected[36];
	struct emit_resource resources[5];
	uint32_t component;
	uint32_t texel;
	uint32_t index;
	int ran;

	/* Texel n's component c is n * 10 + c. */
	for (texel = 0U; texel < 4U; texel++) {
		for (component = 0U; component < 4U; component++)
			texels[texel * 4U + component] = (float)(texel * 10U + component);
	}

	/* Each gather gives the texels in the order (0,1), (1,1), (1,0), (0,0). */
	for (index = 0U; index < 4U; index++) {
		for (component = 0U; component < 4U; component++)
			expected[component * 4U + index] = (float)(order[index] * 10U + component);
		expected[16U + index] = (float)(100U + order[index]);
		expected[20U + index] = 1.0f;
		expected[24U + index] = (float)((int)order[index] - 4);
		expected[28U + index] = (float)(5U + order[index]);
		expected[32U + index] = 30.0f;
		if (index >= 2U)
			expected[32U + index] = 10.0f;
	}

	/* The textures, each with the sampler. */
	sample_buffer(&resources[0], 0U, output, sizeof(output));
	sample_texture(&resources[1], 1U, VK_FORMAT_R32G32B32A32_SFLOAT, texels, sizeof(texels), 2U, 2U, 1U);
	sample_texture(&resources[2], 2U, VK_FORMAT_R32_UINT, unsigned_texels, sizeof(unsigned_texels), 2U, 2U, 1U);
	sample_texture(&resources[3], 3U, VK_FORMAT_R32_SINT, signed_texels, sizeof(signed_texels), 2U, 2U, 1U);
	sample_texture(&resources[4], 4U, VK_FORMAT_R32_SFLOAT, layered, sizeof(layered), 2U, 2U, 2U);
	ran = sample_compute("sample-gathers", source, resources, 5U, 1);
	if (ran)
		sample_compare("sample-gathers", output, expected, 36U);
}

/*
 * textureSampleBaseClampToEdge with a repeating sampler: the coordinates are
 * held half a texel inside the edges, where textureSampleLevel wraps them.
 */
static void
sample_clamp(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var t: texture_2d<f32>;\n"
		"@group(0) @binding(2) var s: sampler;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	o[0] = textureSampleBaseClampToEdge(t, s, vec2f(-0.3, 0.125)).x;\n"
		"	o[1] = textureSampleBaseClampToEdge(t, s, vec2f(1.2, 2.0)).x;\n"
		"	o[2] = textureSampleBaseClampToEdge(t, s, vec2f(0.375, 0.625)).x;\n"
		"	o[3] = textureSampleLevel(t, s, vec2f(-0.3, 0.125), 0.0).x;\n"
		"}\n";
	static const float expected[4] = { 1.0f, 16.0f, 10.0f, 3.0f };
	static float output[4];
	static float texels[16];
	struct emit_resource resources[2];
	uint32_t index;
	int ran;

	/* Texel (x, y) is 1 + y * 4 + x. */
	for (index = 0U; index < 16U; index++)
		texels[index] = 1.0f + (float)index;
	sample_buffer(&resources[0], 0U, output, sizeof(output));
	sample_texture(&resources[1], 1U, VK_FORMAT_R32_SFLOAT, texels, sizeof(texels), 4U, 4U, 1U);
	resources[1].repeat = 1U;
	ran = sample_compute("sample-clamp", source, resources, 2U, 0);
	if (ran)
		sample_compare("sample-clamp", output, expected, 4U);
}

/*
 * Textures and samplers passed to functions, the pairs crossed: two textures
 * with two samplers, one depth texture compared by two comparison samplers
 * two calls deep, and read by a plain one.
 */
static void
sample_handles(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage, read_write> o: array<f32>;\n"
		"@group(0) @binding(1) var t1: texture_2d<f32>;\n"
		"@group(0) @binding(2) var t2: texture_2d<f32>;\n"
		"@group(0) @binding(3) var d: texture_depth_2d;\n"
		"@group(0) @binding(4) var s1: sampler;\n"
		"@group(0) @binding(5) var s2: sampler;\n"
		"@group(0) @binding(6) var s: sampler;\n"
		"@group(0) @binding(7) var less: sampler_comparison;\n"
		"@group(0) @binding(8) var greater: sampler_comparison;\n"
		"fn f(t: texture_2d<f32>, q: sampler) -> f32 { return textureSampleLevel(t, q, vec2f(0.5), 0.0).x; }\n"
		"fn g(t: texture_depth_2d, q: sampler_comparison) -> f32 { return textureSampleCompareLevel(t, q, vec2f(0.5), 0.5); }\n"
		"fn h(q: sampler_comparison, t: texture_depth_2d) -> f32 { return g(t, q); }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	o[0] = f(t1, s2);\n"
		"	o[1] = f(t2, s1);\n"
		"	o[2] = h(less, d);\n"
		"	o[3] = h(greater, d);\n"
		"	o[4] = textureSampleLevel(d, s, vec2f(0.5), 0);\n"
		"}\n";
	static float one = 1.0f;
	static float two = 2.0f;
	static float depth = 0.75f;
	static const float expected[5] = { 1.0f, 2.0f, 1.0f, 0.0f, 0.75f };
	static float output[5];
	struct emit_resource resources[6];
	int ran;

	/* The rows: (t1, s2), (t2, s1), then the depth with s, less and greater. */
	sample_buffer(&resources[0], 0U, output, sizeof(output));
	sample_texture(&resources[1], 1U, VK_FORMAT_R32_SFLOAT, &one, sizeof(one), 1U, 1U, 1U);
	sample_texture(&resources[2], 2U, VK_FORMAT_R32_SFLOAT, &two, sizeof(two), 1U, 1U, 1U);
	sample_texture(&resources[3], 3U, VK_FORMAT_D32_SFLOAT, &depth, sizeof(depth), 1U, 1U, 1U);
	sample_texture(&resources[4], 4U, VK_FORMAT_D32_SFLOAT, &depth, sizeof(depth), 1U, 1U, 1U);
	sample_texture(&resources[5], 5U, VK_FORMAT_D32_SFLOAT, &depth, sizeof(depth), 1U, 1U, 1U);
	resources[4].compare = (uint32_t)VK_COMPARE_OP_LESS + 1U;
	resources[5].compare = (uint32_t)VK_COMPARE_OP_GREATER + 1U;
	ran = sample_compute("sample-handles", source, resources, 6U, 0);
	if (ran)
		sample_compare("sample-handles", output, expected, 5U);
}

/* The rows of wgsl_emit_bindings, written out by hand. */
static void
sample_listing(void)
{
	/* Buffers, pairs, a texture read without a sampler, a storage texture and a sampler nothing uses. */
	sample_listed("listing-all",
		"@group(1) @binding(3) var unused: sampler;\n"
		"@group(0) @binding(0) var a: texture_2d<f32>;\n"
		"@group(0) @binding(1) var<uniform> u: vec4f;\n"
		"@group(0) @binding(2) var s1: sampler;\n"
		"@group(0) @binding(3) var lone: texture_2d<f32>;\n"
		"@group(0) @binding(4) var st: texture_storage_2d<rgba8unorm, write>;\n"
		"@group(0) @binding(5) var s2: sampler;\n"
		"@group(0) @binding(6) var b: texture_2d<f32>;\n"
		"@group(0) @binding(7) var<storage, read_write> o: array<vec4f>;\n"
		"var<private> kept: f32;\n"
		"fn read(t: texture_2d<f32>, q: sampler) -> vec4f { return textureSampleLevel(t, q, vec2f(0.0), 0.0); }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	_ = unused;\n"
		"	o[0] = read(a, s2) + read(a, s1) + read(b, s1) + textureLoad(lone, vec2i(0), 0) + u;\n"
		"	textureStore(st, vec2i(0), o[0]);\n"
		"	kept = o[0].x;\n"
		"}\n",
		"a:s1@0.0 a:s2@0.1 u:-@0.2 lone:-@0.3 st:-@0.4 b:s1@0.5 o:-@0.6 ");

	/* A shader of no resource. */
	sample_listed("listing-none", "@compute @workgroup_size(1) fn main() {}\n", "");
}

/* Lists the bindings of the first entry point of a source as "texture:sampler@set.binding " and compares them. */
static void
sample_listed(
	const char *name,
	const char *source,
	const char *expected)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_binding *row;
	const struct wgsl_entry *entry;
	struct wgsl_error error;
	struct wb_vector rows;
	char listing[SAMPLE_TEXT];
	const char *variable;
	const char *sampler;
	size_t variable_length;
	size_t sampler_length;
	size_t used;
	size_t index;
	uint32_t token;
	int status;
	int differs;

	/* The source, read, checked and validated. */
	module = NULL;
	checked = NULL;
	validated = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_read(source, strlen(source), &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	if (status == 0)
		status = wgsl_module_validate(checked, &validated, &error);
	wb_vector_init(&rows, sizeof(struct wgsl_binding));
	if (status == 0) {
		entry = (const struct wgsl_entry *)validated->entries.items;
		status = wgsl_emit_bindings(validated, entry, &rows);
	}
	emit_check(name, status == 0, error.text);

	/* Each row by its variables' names. */
	listing[0] = '\0';
	used = 0U;
	for (index = 0U; status == 0 && index < rows.count; index++) {
		row = wb_vector_at(&rows, index);
		token = module->nodes[row->variable].token;
		variable = wgsl_module_text(module, token, &variable_length);
		sampler = "-";
		sampler_length = 1U;
		if (row->sampler != 0U) {
			token = module->nodes[row->sampler].token;
			sampler = wgsl_module_text(module, token, &sampler_length);
		}
		used += (size_t)snprintf(listing + used, sizeof(listing) - used, "%.*s:%.*s@%u.%u ",
			(int)variable_length, variable, (int)sampler_length, sampler, row->set, row->binding);
	}
	differs = strcmp(listing, expected);
	if (status == 0)
		emit_check(name, differs == 0, listing);

	/* The rows and the module let go. */
	wb_vector_release(&rows);
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}
