/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the parts of a render pipeline (libbrowser/webgpu: the vertex
 * formats and buffers against the vertex shader's inputs, the color targets
 * against the fragment shader's outputs, the depth and stencil state, the
 * shape of the attachments, and what a compatibility device refuses of a
 * shader's calls).  The expected answers are written by hand from the rules of
 * WebGPU and WGSL.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/module.h"
#include "webgpu/pipeline.h"
#include "webgpu/stage.h"
#include "webgpu/vertex.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The token of the device of the checks. */
#define VERTEX_TOKEN	23U

/* The most buffers and attributes of one attempt. */
#define BUFFERS_MOST	10U
#define ATTRIBUTES_MOST	20U

/* The room of a generated shader. */
#define SOURCE_ROOM	4096U

/* One stage that passed, and the module it points into. */
struct passed {
	struct webgpu_module *module;
	struct webgpu_stage stage;
};

/* The vertex buffers of one attempt. */
struct buffers {
	struct webgpu_vertex_buffer buffers[BUFFERS_MOST];
	struct webgpu_vertex_attribute attributes[ATTRIBUTES_MOST];
	uint32_t count;
	uint32_t used;
};

/* A row of the vertex format table by the interface. */
struct format_row {
	const char *name;
	uint32_t bytes, components;
	const char *type;	/* a WGSL type that reads it */
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture on;

/* The vertex formats in the order of GPUVertexFormat. */
static const struct format_row rows[] = {
	{"uint8", 1, 1, "u32"}, {"uint8x2", 2, 2, "vec2u"}, {"uint8x4", 4, 4, "vec4u"},
	{"sint8", 1, 1, "i32"}, {"sint8x2", 2, 2, "vec2i"}, {"sint8x4", 4, 4, "vec4i"},
	{"unorm8", 1, 1, "f32"}, {"unorm8x2", 2, 2, "vec2f"}, {"unorm8x4", 4, 4, "vec4f"},
	{"snorm8", 1, 1, "f32"}, {"snorm8x2", 2, 2, "vec2f"}, {"snorm8x4", 4, 4, "vec4f"},
	{"uint16", 2, 1, "u32"}, {"uint16x2", 4, 2, "vec2u"}, {"uint16x4", 8, 4, "vec4u"},
	{"sint16", 2, 1, "i32"}, {"sint16x2", 4, 2, "vec2i"}, {"sint16x4", 8, 4, "vec4i"},
	{"unorm16", 2, 1, "f32"}, {"unorm16x2", 4, 2, "vec2f"}, {"unorm16x4", 8, 4, "vec4f"},
	{"snorm16", 2, 1, "f32"}, {"snorm16x2", 4, 2, "vec2f"}, {"snorm16x4", 8, 4, "vec4f"},
	{"float16", 2, 1, "f32"}, {"float16x2", 4, 2, "vec2f"}, {"float16x4", 8, 4, "vec4f"},
	{"float32", 4, 1, "f32"}, {"float32x2", 8, 2, "vec2f"}, {"float32x3", 12, 3, "vec3f"}, {"float32x4", 16, 4, "vec4f"},
	{"uint32", 4, 1, "u32"}, {"uint32x2", 8, 2, "vec2u"}, {"uint32x3", 12, 3, "vec3u"}, {"uint32x4", 16, 4, "vec4u"},
	{"sint32", 4, 1, "i32"}, {"sint32x2", 8, 2, "vec2i"}, {"sint32x3", 12, 3, "vec3i"}, {"sint32x4", 16, 4, "vec4i"},
	{"unorm10-10-10-2", 4, 4, "vec4f"}, {"unorm8x4-bgra", 4, 4, "vec4f"}, {"snorm10-10-10-2", 4, 4, "vec4f"}
};

static struct webgpu_device *open_device(int compatibility);
static void close_device(struct webgpu_device *device);
static int pass_stage(struct webgpu_device *device, uint32_t stage, const char *source, struct passed *passed, char *text, size_t room);
static void drop_stage(struct passed *passed);
static void one_buffer(struct buffers *given, uint64_t stride, uint32_t format, uint64_t offset, uint32_t location);
static void add_attribute(struct buffers *given, uint32_t format, uint64_t offset, uint32_t location);
static void expect_vertex(const char *label, struct webgpu_device *device, const struct passed *passed, const struct buffers *given, int good);
static void check_formats(void);
static void check_buffers(void);
static void check_inputs(void);
static void check_compat_inputs(void);
static void plain_targets(struct webgpu_render_descriptor *descriptor, uint32_t format);
static void expect_targets(const char *label, struct webgpu_device *device, const struct passed *passed, const struct webgpu_render_descriptor *descriptor, int good);
static void check_targets(void);
static void check_output_types(void);
static void check_blending(void);
static void check_bytes(void);
static void check_compat_targets(void);
static void plain_depth(struct webgpu_render_descriptor *descriptor, uint32_t format);
static void expect_depth(const char *label, struct webgpu_device *device, const struct webgpu_render_descriptor *descriptor, int good);
static void check_depth(void);
static void check_layouts(void);
static void check_derivatives(void);

/*
 * Runs the checks of the parts of a render pipeline.
 */
void
test_vertex_cases(
	void)
{
	/* The vertex side. */
	check_formats();
	check_buffers();
	check_inputs();
	check_compat_inputs();

	/* What it draws into. */
	check_targets();
	check_output_types();
	check_blending();
	check_bytes();
	check_compat_targets();
	check_depth();
	check_layouts();

	/* What a compatibility device refuses of the calls. */
	check_derivatives();
}

/* Prepares a session with one open device and no replies kept. */
static struct webgpu_device *
open_device(
	int compatibility)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;

	test_open(&on);
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.compatibility = compatibility;
	webgpu_device_open(&on.session, device, VERTEX_TOKEN, 1, &descriptor);
	test_forget_replies(&on);
	return device;
}

/* Releases the device and ends the session. */
static void
close_device(
	struct webgpu_device *device)
{
	webgpu_object_release(&device->object);
	test_close(&on);
}

/* Reads a module and checks one of its stages against no layout: the status of the check. */
static int
pass_stage(
	struct webgpu_device *device,
	uint32_t stage,
	const char *source,
	struct passed *passed,
	char *text,
	size_t room)
{
	struct webgpu_stage_descriptor descriptor;
	char *copy;
	size_t length;

	memset(passed, 0, sizeof(*passed));
	length = strlen(source);
	copy = malloc(length + 1U);
	passed->module = (struct webgpu_module *)webgpu_object_make(WEBGPU_KIND_MODULE);
	if (copy == NULL || passed->module == NULL) {
		free(copy);
		return ENOMEM;
	}

	memcpy(copy, source, length + 1U);
	webgpu_module_create(device, passed->module, copy, length, "shader");
	webgpu_module_ready(passed->module);

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.module = passed->module;
	descriptor.text = "";
	return webgpu_stage_check(device, stage, &descriptor, NULL, &passed->stage, text, room);
}

/* Releases a stage and its module. */
static void
drop_stage(
	struct passed *passed)
{
	webgpu_stage_release(&passed->stage);
	if (passed->module != NULL)
		webgpu_object_release(&passed->module->object);
}

/* Vertex buffers of one buffer with one attribute. */
static void
one_buffer(
	struct buffers *given,
	uint64_t stride,
	uint32_t format,
	uint64_t offset,
	uint32_t location)
{
	memset(given, 0, sizeof(*given));
	given->count = 1;
	given->buffers[0].stride = stride;
	given->buffers[0].used = 1;
	add_attribute(given, format, offset, location);
}

/* Adds an attribute to the last buffer. */
static void
add_attribute(
	struct buffers *given,
	uint32_t format,
	uint64_t offset,
	uint32_t location)
{
	struct webgpu_vertex_buffer *buffer;

	buffer = &given->buffers[given->count - 1U];
	if (buffer->count == 0U)
		buffer->first = given->used;

	given->attributes[given->used].format = format;
	given->attributes[given->used].offset = offset;
	given->attributes[given->used].location = location;
	given->used++;
	buffer->count++;
}

/* Runs the check of the vertex buffers against a stage that passed. */
static void
expect_vertex(
	const char *label,
	struct webgpu_device *device,
	const struct passed *passed,
	const struct buffers *given,
	int good)
{
	char text[WEBGPU_ERROR_ROOM];
	int error;
	int wanted;

	text[0] = '\0';
	error = webgpu_vertex_check(device, given->buffers, given->count, given->attributes, &passed->stage, text, sizeof(text));
	wanted = EINVAL;
	if (good != 0)
		wanted = 0;

	test_check(label, error == wanted);
	if (error != wanted)
		fprintf(stderr, "vertex: %s: status %d: %s\n", label, error, text);
}

/* Every row of the table, and each format read by a shader of its type. */
static void
check_formats(
	void)
{
	const struct webgpu_vertex_format_info *info;
	struct webgpu_device *device;
	struct passed passed;
	struct buffers given;
	char source[SOURCE_ROOM];
	char text[WEBGPU_ERROR_ROOM];
	char label[128];
	uint32_t format;
	uint32_t kind;
	uint64_t stride;
	int error;
	int same;

	test_check("vertex: there are as many formats as the interface has",
	    sizeof(rows) / sizeof(rows[0]) == (size_t)WEBGPU_VERTEX_FORMAT_COUNT);
	test_check("vertex: no format past the last", webgpu_vertex_format_info(WEBGPU_VERTEX_FORMAT_COUNT) == NULL);

	device = open_device(0);
	for (format = 0; format < sizeof(rows) / sizeof(rows[0]); format++) {
		info = webgpu_vertex_format_info(format);
		kind = WEBGPU_VERTEX_KIND_FLOAT;
		if (rows[format].type[0] == 'u' || (rows[format].type[0] == 'v' && rows[format].type[4] == 'u'))
			kind = WEBGPU_VERTEX_KIND_UINT;
		else if (rows[format].type[0] == 'i' || (rows[format].type[0] == 'v' && rows[format].type[4] == 'i'))
			kind = WEBGPU_VERTEX_KIND_SINT;

		same = info != NULL && strcmp(info->name, rows[format].name) == 0 && info->bytes == rows[format].bytes &&
		    info->components == rows[format].components && (uint32_t)info->kind == kind;
		snprintf(label, sizeof(label), "vertex: the row of %s", rows[format].name);
		test_check(label, same);

		/* A buffer of the format alone, its stride the format's size rounded up to 4. */
		snprintf(source, sizeof(source), "@vertex fn main(@location(0) a: %s) -> @builtin(position) vec4f { _ = a; return vec4f(); }", rows[format].type);
		error = pass_stage(device, WEBGPU_STAGE_VERTEX, source, &passed, text, sizeof(text));
		test_check("vertex: the format's shader passes", error == 0);
		stride = (rows[format].bytes + 3U) / 4U * 4U;
		one_buffer(&given, stride, format, 0, 0);
		snprintf(label, sizeof(label), "vertex: %s is read by %s", rows[format].name, rows[format].type);
		if (error == 0)
			expect_vertex(label, device, &passed, &given, 1);

		/* A float format does not feed a u32 input, nor an integer one a f32 input. */
		drop_stage(&passed);
		snprintf(source, sizeof(source), "@vertex fn main(@location(0) a: %s) -> @builtin(position) vec4f { _ = a; return vec4f(); }",
		    kind == WEBGPU_VERTEX_KIND_FLOAT ? "u32" : "f32");
		error = pass_stage(device, WEBGPU_STAGE_VERTEX, source, &passed, text, sizeof(text));
		test_check("vertex: the other kind's shader passes", error == 0);
		snprintf(label, sizeof(label), "vertex: %s does not feed another kind", rows[format].name);
		if (error == 0)
			expect_vertex(label, device, &passed, &given, 0);

		drop_stage(&passed);
	}

	close_device(device);
}

/* The strides, the offsets and their alignment, the locations and the numbers. */
static void
check_buffers(
	void)
{
	struct webgpu_device *device;
	struct passed passed;
	struct buffers given;
	char text[WEBGPU_ERROR_ROOM];
	uint32_t index;
	int error;

	device = open_device(0);
	error = pass_stage(device, WEBGPU_STAGE_VERTEX, "@vertex fn main() -> @builtin(position) vec4f { return vec4f(); }", &passed, text, sizeof(text));
	test_check("vertex: the shader of no inputs passes", error == 0);

	/* The stride: at most 2048, a multiple of 4. */
	one_buffer(&given, 2048, WEBGPU_VERTEX_FLOAT32, 0, 0);
	expect_vertex("vertex: a stride of 2048", device, &passed, &given, 1);
	one_buffer(&given, 2052, WEBGPU_VERTEX_FLOAT32, 0, 0);
	expect_vertex("vertex: a stride past maxVertexBufferArrayStride", device, &passed, &given, 0);
	one_buffer(&given, 6, WEBGPU_VERTEX_FLOAT32, 0, 0);
	expect_vertex("vertex: a stride not a multiple of 4", device, &passed, &given, 0);

	/* The end of an attribute within the stride, or the limit for a stride of 0. */
	one_buffer(&given, 8, WEBGPU_VERTEX_FLOAT32X2, 0, 0);
	expect_vertex("vertex: an attribute up to the stride", device, &passed, &given, 1);
	one_buffer(&given, 8, WEBGPU_VERTEX_FLOAT32X2, 4, 0);
	expect_vertex("vertex: an attribute past the stride", device, &passed, &given, 0);
	one_buffer(&given, 0, WEBGPU_VERTEX_FLOAT32X2, 2040, 0);
	expect_vertex("vertex: a stride of 0 up to the limit", device, &passed, &given, 1);
	one_buffer(&given, 0, WEBGPU_VERTEX_FLOAT32X2, 2044, 0);
	expect_vertex("vertex: a stride of 0 past the limit", device, &passed, &given, 0);
	one_buffer(&given, 4, WEBGPU_VERTEX_FLOAT32X2, 0, 0);
	expect_vertex("vertex: an attribute larger than the stride", device, &passed, &given, 0);
	one_buffer(&given, 16, WEBGPU_VERTEX_FLOAT32, UINT64_MAX - 3U, 0);
	expect_vertex("vertex: an offset whose sum would wrap", device, &passed, &given, 0);

	/* The offset is aligned to the lesser of 4 and the format's size. */
	one_buffer(&given, 16, WEBGPU_VERTEX_UINT8, 1, 0);
	expect_vertex("vertex: a byte at an odd offset", device, &passed, &given, 1);
	one_buffer(&given, 16, WEBGPU_VERTEX_UINT8X2, 1, 0);
	expect_vertex("vertex: two bytes at an odd offset", device, &passed, &given, 0);
	one_buffer(&given, 16, WEBGPU_VERTEX_UINT8X2, 2, 0);
	expect_vertex("vertex: two bytes at an even offset", device, &passed, &given, 1);
	one_buffer(&given, 32, WEBGPU_VERTEX_FLOAT32X4, 4, 0);
	expect_vertex("vertex: 16 bytes at a multiple of 4", device, &passed, &given, 1);
	one_buffer(&given, 32, WEBGPU_VERTEX_FLOAT32X4, 2, 0);
	expect_vertex("vertex: 16 bytes at an offset of 2", device, &passed, &given, 0);
	one_buffer(&given, 16, 99U, 0, 0);
	expect_vertex("vertex: no such format", device, &passed, &given, 0);

	/* The locations: below maxVertexAttributes and each once. */
	one_buffer(&given, 16, WEBGPU_VERTEX_FLOAT32, 0, 15);
	expect_vertex("vertex: location 15", device, &passed, &given, 1);
	one_buffer(&given, 16, WEBGPU_VERTEX_FLOAT32, 0, 16);
	expect_vertex("vertex: location 16", device, &passed, &given, 0);
	one_buffer(&given, 16, WEBGPU_VERTEX_FLOAT32, 0, 3);
	add_attribute(&given, WEBGPU_VERTEX_FLOAT32, 4, 3);
	expect_vertex("vertex: a location twice in a buffer", device, &passed, &given, 0);
	given.attributes[1].location = 4;
	expect_vertex("vertex: two locations", device, &passed, &given, 1);
	given.count = 2;
	given.buffers[1].stride = 16;
	given.buffers[1].used = 1;
	add_attribute(&given, WEBGPU_VERTEX_FLOAT32, 0, 3);
	expect_vertex("vertex: a location twice across buffers", device, &passed, &given, 0);

	/* At most 16 attributes over all buffers; a null buffer holds none. */
	one_buffer(&given, 64, WEBGPU_VERTEX_FLOAT32, 0, 0);
	for (index = 1; index < 16U; index++)
		add_attribute(&given, WEBGPU_VERTEX_FLOAT32, 0, index);

	expect_vertex("vertex: 16 attributes", device, &passed, &given, 1);
	given.count = 2;
	given.buffers[1].stride = 4;
	given.buffers[1].used = 1;
	add_attribute(&given, WEBGPU_VERTEX_FLOAT32, 0, 0);
	expect_vertex("vertex: 17 attributes", device, &passed, &given, 0);
	given.buffers[1].used = 0;
	given.buffers[1].stride = 7;
	expect_vertex("vertex: a null buffer is not looked at", device, &passed, &given, 1);

	/* At most 8 buffers, nulls counted. */
	memset(&given, 0, sizeof(given));
	given.count = 8;
	expect_vertex("vertex: 8 buffers", device, &passed, &given, 1);
	given.count = 9;
	expect_vertex("vertex: 9 buffers", device, &passed, &given, 0);

	/* The count of the buffers used leaves out the nulls at the end. */
	memset(&given, 0, sizeof(given));
	test_check("vertex: no buffers", webgpu_vertex_buffer_count(given.buffers, 0) == 0);
	test_check("vertex: nulls alone", webgpu_vertex_buffer_count(given.buffers, 4) == 0);
	given.buffers[0].used = 1;
	given.buffers[2].used = 1;
	test_check("vertex: a null between", webgpu_vertex_buffer_count(given.buffers, 4) == 3);

	drop_stage(&passed);
	close_device(device);
}

/* Each input of the shader has an attribute; an attribute need not be read. */
static void
check_inputs(
	void)
{
	struct webgpu_device *device;
	struct passed passed;
	struct buffers given;
	char text[WEBGPU_ERROR_ROOM];
	int error;

	device = open_device(0);
	error = pass_stage(device, WEBGPU_STAGE_VERTEX,
	    "struct In { @location(1) a: vec4f, @location(5) b: i32, @builtin(vertex_index) i: u32 }\n"
	    "@vertex fn main(in: In) -> @builtin(position) vec4f { return in.a * f32(in.b + i32(in.i)); }",
	    &passed, text, sizeof(text));
	test_check("vertex: the shader of two inputs passes", error == 0);

	one_buffer(&given, 16, WEBGPU_VERTEX_FLOAT32X2, 0, 1);
	expect_vertex("vertex: an input without an attribute", device, &passed, &given, 0);
	add_attribute(&given, WEBGPU_VERTEX_SINT16X2, 8, 5);
	expect_vertex("vertex: fewer and more components than the shader reads", device, &passed, &given, 1);
	add_attribute(&given, WEBGPU_VERTEX_UINT32, 12, 7);
	expect_vertex("vertex: an attribute the shader does not read", device, &passed, &given, 1);
	given.attributes[1].format = WEBGPU_VERTEX_UINT16X2;
	expect_vertex("vertex: an unsigned format for an i32 input", device, &passed, &given, 0);

	drop_stage(&passed);
	close_device(device);
}

/* A compatibility device spends an attribute on vertex_index and on instance_index. */
static void
check_compat_inputs(
	void)
{
	struct webgpu_device *device;
	struct passed passed;
	struct buffers given;
	char text[WEBGPU_ERROR_ROOM];
	uint32_t index;
	int compatibility;
	int error;

	for (compatibility = 0; compatibility < 2; compatibility++) {
		device = open_device(compatibility);
		error = pass_stage(device, WEBGPU_STAGE_VERTEX,
		    "@vertex fn main(@builtin(vertex_index) i: u32, @builtin(instance_index) j: u32) -> @builtin(position) vec4f { return vec4f(f32(i + j)); }",
		    &passed, text, sizeof(text));
		test_check("vertex: the shader of the indices passes", error == 0);

		/* 14 attributes and the two built-in values are 16; 15 are one too many. */
		one_buffer(&given, 64, WEBGPU_VERTEX_FLOAT32, 0, 0);
		for (index = 1; index < 14U; index++)
			add_attribute(&given, WEBGPU_VERTEX_FLOAT32, 0, index);

		expect_vertex("vertex: 14 attributes and the indices", device, &passed, &given, 1);
		add_attribute(&given, WEBGPU_VERTEX_FLOAT32, 0, 14);
		expect_vertex("vertex: 15 attributes and the indices", device, &passed, &given, compatibility == 0);

		drop_stage(&passed);
		close_device(device);
	}
}

/* A pipeline of one target with everything written, no depth and one sample. */
static void
plain_targets(
	struct webgpu_render_descriptor *descriptor,
	uint32_t format)
{
	uint32_t index;

	memset(descriptor, 0, sizeof(*descriptor));
	descriptor->topology = WEBGPU_TOPOLOGY_TRIANGLE_LIST;
	descriptor->sample_count = 1;
	descriptor->fragment_given = 1;
	descriptor->target_count = 1;
	for (index = 0; index < WEBGPU_COLOR_TARGETS_MOST; index++) {
		descriptor->targets[index].write_mask = 0xf;
		descriptor->targets[index].color.source = WEBGPU_FACTOR_ONE;
		descriptor->targets[index].color.destination = WEBGPU_FACTOR_ZERO;
		descriptor->targets[index].alpha.source = WEBGPU_FACTOR_ONE;
		descriptor->targets[index].alpha.destination = WEBGPU_FACTOR_ZERO;
	}

	descriptor->targets[0].format = format;
}

/* Runs the check of the color targets against a fragment stage that passed. */
static void
expect_targets(
	const char *label,
	struct webgpu_device *device,
	const struct passed *passed,
	const struct webgpu_render_descriptor *descriptor,
	int good)
{
	char text[WEBGPU_ERROR_ROOM];
	int error;
	int wanted;

	text[0] = '\0';
	error = webgpu_target_check(device, descriptor, &passed->stage, text, sizeof(text));
	wanted = EINVAL;
	if (good != 0)
		wanted = 0;

	test_check(label, error == wanted);
	if (error != wanted)
		fprintf(stderr, "target: %s: status %d: %s\n", label, error, text);
}

/* The formats, the write masks, the outputs written and the number of the targets. */
static void
check_targets(
	void)
{
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct passed passed;
	char text[WEBGPU_ERROR_ROOM];
	uint32_t index;
	int error;

	device = open_device(0);
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, "@fragment fn main() -> @location(0) vec4f { return vec4f(); }", &passed, text, sizeof(text));
	test_check("target: the shader of one output passes", error == 0);

	plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	expect_targets("target: rgba8unorm", device, &passed, &descriptor, 1);
	plain_targets(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
	expect_targets("target: a depth format", device, &passed, &descriptor, 0);
	plain_targets(&descriptor, WEBGPU_FORMAT_R8SNORM);
	expect_targets("target: a format that is not drawn into", device, &passed, &descriptor, 0);
	plain_targets(&descriptor, WEBGPU_FORMAT_BC1_RGBA_UNORM);
	expect_targets("target: a compressed format", device, &passed, &descriptor, 0);
	plain_targets(&descriptor, WEBGPU_FORMAT_RG11B10UFLOAT);
	expect_targets("target: rg11b10ufloat without its feature", device, &passed, &descriptor, 0);
	plain_targets(&descriptor, 1000U);
	expect_targets("target: no such format", device, &passed, &descriptor, 0);

	plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	descriptor.targets[0].write_mask = 16;
	expect_targets("target: a writeMask of 16", device, &passed, &descriptor, 0);
	descriptor.targets[0].write_mask = 0;
	expect_targets("target: a writeMask of 0", device, &passed, &descriptor, 1);

	/* A target the shader has no output for is written only with a writeMask of 0. */
	plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	descriptor.target_count = 2;
	descriptor.targets[1].format = WEBGPU_FORMAT_RGBA8UNORM;
	expect_targets("target: a written target without an output", device, &passed, &descriptor, 0);
	descriptor.targets[1].write_mask = 0;
	expect_targets("target: a target without an output, not written", device, &passed, &descriptor, 1);
	descriptor.targets[1].format = WEBGPU_FORMAT_NONE;
	descriptor.targets[1].write_mask = 0xf;
	expect_targets("target: a null target", device, &passed, &descriptor, 1);

	/* A format that cannot be multisampled with 4 samples. */
	plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	descriptor.sample_count = 4;
	expect_targets("target: rgba8unorm with 4 samples", device, &passed, &descriptor, 1);
	descriptor.targets[0].format = WEBGPU_FORMAT_R32UINT;
	expect_targets("target: the output of another kind", device, &passed, &descriptor, 0);
	drop_stage(&passed);
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, "@fragment fn main() -> @location(0) u32 { return 0u; }", &passed, text, sizeof(text));
	test_check("target: the shader of a u32 passes", error == 0);
	expect_targets("target: r32uint with 4 samples", device, &passed, &descriptor, 0);
	descriptor.sample_count = 1;
	expect_targets("target: r32uint with 1 sample", device, &passed, &descriptor, 1);
	drop_stage(&passed);

	/* At most 8 targets, and an output only at a location a pass can have. */
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, "@fragment fn main() -> @location(7) vec4f { return vec4f(); }", &passed, text, sizeof(text));
	test_check("target: the shader of location 7 passes", error == 0);
	plain_targets(&descriptor, WEBGPU_FORMAT_NONE);
	descriptor.target_count = 8;
	descriptor.targets[7].format = WEBGPU_FORMAT_RGBA8UNORM;
	expect_targets("target: 8 targets", device, &passed, &descriptor, 1);
	descriptor.target_count = 9;
	expect_targets("target: 9 targets", device, &passed, &descriptor, 0);
	drop_stage(&passed);
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, "@fragment fn main() -> @location(8) vec4f { return vec4f(); }", &passed, text, sizeof(text));
	test_check("target: the shader of location 8 passes", error == 0);
	plain_targets(&descriptor, WEBGPU_FORMAT_NONE);
	expect_targets("target: an output past maxColorAttachments", device, &passed, &descriptor, 0);
	drop_stage(&passed);
	close_device(device);

	/* A compatibility device has 4. */
	device = open_device(1);
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, "@fragment fn main() -> @location(0) vec4f { return vec4f(); }", &passed, text, sizeof(text));
	test_check("target: the shader passes on the compatibility device", error == 0);
	plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	for (index = 1; index < 5U; index++)
		descriptor.targets[index].write_mask = 0;

	descriptor.target_count = 4;
	expect_targets("target: 4 targets on a compatibility device", device, &passed, &descriptor, 1);
	descriptor.target_count = 5;
	expect_targets("target: 5 targets on a compatibility device", device, &passed, &descriptor, 0);
	drop_stage(&passed);
	close_device(device);
}

/* The type and the components of an output against the format. */
static void
check_output_types(
	void)
{
	static const struct {
		const char *type;
		uint32_t format;
		int good;
	} cases[] = {
		{"f32", WEBGPU_FORMAT_R8UNORM, 1},
		{"f32", WEBGPU_FORMAT_RG8UNORM, 0},
		{"vec2f", WEBGPU_FORMAT_RG8UNORM, 1},
		{"vec3f", WEBGPU_FORMAT_RG8UNORM, 1},
		{"vec3f", WEBGPU_FORMAT_RGBA8UNORM, 0},
		{"vec4f", WEBGPU_FORMAT_BGRA8UNORM_SRGB, 1},
		{"f32", WEBGPU_FORMAT_R32FLOAT, 1},
		{"vec4u", WEBGPU_FORMAT_RGBA8UINT, 1},
		{"vec4f", WEBGPU_FORMAT_RGBA8UINT, 0},
		{"vec4i", WEBGPU_FORMAT_RGBA8UINT, 0},
		{"vec4i", WEBGPU_FORMAT_RGBA8SINT, 1},
		{"vec4u", WEBGPU_FORMAT_RGBA8SINT, 0},
		{"vec4u", WEBGPU_FORMAT_RGBA8UNORM, 0},
		{"vec4u", WEBGPU_FORMAT_RGB10A2UINT, 1}
	};
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct passed passed;
	char source[SOURCE_ROOM];
	char text[WEBGPU_ERROR_ROOM];
	char label[128];
	size_t index;
	int error;

	device = open_device(0);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(source, sizeof(source), "@fragment fn main() -> @location(0) %s { return %s(); }", cases[index].type, cases[index].type);
		error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, source, &passed, text, sizeof(text));
		test_check("target: the shader of the type passes", error == 0);
		plain_targets(&descriptor, cases[index].format);
		snprintf(label, sizeof(label), "target: %s into the format %u", cases[index].type, (unsigned int)cases[index].format);
		expect_targets(label, device, &passed, &descriptor, cases[index].good);
		drop_stage(&passed);
	}

	close_device(device);
}

/* The blendable formats, min and max, the second source and the factors that read the alpha. */
static void
check_blending(
	void)
{
	static const enum webgpu_blend_factor reading[] = {
		WEBGPU_FACTOR_SRC_ALPHA, WEBGPU_FACTOR_ONE_MINUS_SRC_ALPHA, WEBGPU_FACTOR_SRC_ALPHA_SATURATED
	};
	static const enum webgpu_blend_factor second[] = {
		WEBGPU_FACTOR_SRC1, WEBGPU_FACTOR_ONE_MINUS_SRC1, WEBGPU_FACTOR_SRC1_ALPHA, WEBGPU_FACTOR_ONE_MINUS_SRC1_ALPHA
	};
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct passed two;
	struct passed four;
	char text[WEBGPU_ERROR_ROOM];
	size_t index;
	int error;

	device = open_device(0);
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, "@fragment fn main() -> @location(0) vec2f { return vec2f(); }", &two, text, sizeof(text));
	test_check("blend: the shader of a vec2f passes", error == 0);
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, "@fragment fn main() -> @location(0) vec4f { return vec4f(); }", &four, text, sizeof(text));
	test_check("blend: the shader of a vec4f passes", error == 0);

	plain_targets(&descriptor, WEBGPU_FORMAT_R32FLOAT);
	descriptor.targets[0].blend_given = 1;
	expect_targets("blend: r32float does not blend without its feature", device, &four, &descriptor, 0);
	plain_targets(&descriptor, WEBGPU_FORMAT_RG8UINT);
	descriptor.targets[0].blend_given = 1;
	expect_targets("blend: an integer format", device, &four, &descriptor, 0);

	plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	descriptor.targets[0].blend_given = 1;
	descriptor.targets[0].color.operation = WEBGPU_BLEND_MIN;
	expect_targets("blend: min with a factor of zero", device, &four, &descriptor, 0);
	descriptor.targets[0].color.destination = WEBGPU_FACTOR_ONE;
	expect_targets("blend: min with both factors one", device, &four, &descriptor, 1);
	descriptor.targets[0].alpha.operation = WEBGPU_BLEND_MAX;
	descriptor.targets[0].alpha.source = WEBGPU_FACTOR_DST_ALPHA;
	descriptor.targets[0].alpha.destination = WEBGPU_FACTOR_ONE;
	expect_targets("blend: max of the alpha with another factor", device, &four, &descriptor, 0);

	for (index = 0; index < sizeof(second) / sizeof(second[0]); index++) {
		plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
		descriptor.targets[0].blend_given = 1;
		descriptor.targets[0].alpha.destination = second[index];
		expect_targets("blend: a factor of the second source", device, &four, &descriptor, 0);
	}

	/* A color factor that reads the source's alpha needs a vec4; an alpha factor does not. */
	for (index = 0; index < sizeof(reading) / sizeof(reading[0]); index++) {
		plain_targets(&descriptor, WEBGPU_FORMAT_RG8UNORM);
		descriptor.targets[0].blend_given = 1;
		descriptor.targets[0].color.source = reading[index];
		expect_targets("blend: a source factor reads an alpha a vec2f has not", device, &two, &descriptor, 0);
		expect_targets("blend: a source factor reads the alpha of a vec4f", device, &four, &descriptor, 1);
		descriptor.targets[0].color.source = WEBGPU_FACTOR_ONE;
		descriptor.targets[0].color.destination = reading[index];
		expect_targets("blend: a destination factor reads an alpha a vec2f has not", device, &two, &descriptor, 0);
		descriptor.targets[0].color.destination = WEBGPU_FACTOR_ZERO;
		descriptor.targets[0].alpha.source = reading[index];
		expect_targets("blend: an alpha factor reads nothing of the color", device, &two, &descriptor, 1);
	}

	drop_stage(&two);
	drop_stage(&four);
	close_device(device);
}

/* The bytes of a sample: each format at its alignment, at most 32. */
static void
check_bytes(
	void)
{
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct passed passed;
	char text[WEBGPU_ERROR_ROOM];
	int error;

	device = open_device(0);
	error = pass_stage(device, WEBGPU_STAGE_FRAGMENT,
	    "struct Out { @location(0) a: vec4f, @location(1) b: vec4f, @location(2) c: vec4f, @location(3) d: vec4f, @location(4) e: vec4f }\n"
	    "@fragment fn main() -> Out { var out: Out; return out; }",
	    &passed, text, sizeof(text));
	test_check("bytes: the shader of five outputs passes", error == 0);

	/* r8unorm 1; rgba32float at 4: 20; rgba8unorm 8: 28; r32float at 28: 32. */
	plain_targets(&descriptor, WEBGPU_FORMAT_R8UNORM);
	descriptor.targets[1].format = WEBGPU_FORMAT_RGBA32FLOAT;
	descriptor.targets[2].format = WEBGPU_FORMAT_RGBA8UNORM;
	descriptor.targets[3].format = WEBGPU_FORMAT_R32FLOAT;
	descriptor.target_count = 4;
	expect_targets("bytes: 32 bytes a sample", device, &passed, &descriptor, 1);

	/* With another r8unorm at 28 the r32float goes to 32: 36, though the costs add to 30. */
	descriptor.targets[3].format = WEBGPU_FORMAT_R8UNORM;
	descriptor.targets[4].format = WEBGPU_FORMAT_R32FLOAT;
	descriptor.target_count = 5;
	expect_targets("bytes: the alignment counts", device, &passed, &descriptor, 0);
	descriptor.targets[4].format = WEBGPU_FORMAT_NONE;
	expect_targets("bytes: a null target takes nothing", device, &passed, &descriptor, 1);

	drop_stage(&passed);
	close_device(device);
}

/* A compatibility device blends every target alike. */
static void
check_compat_targets(
	void)
{
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct passed passed;
	char text[WEBGPU_ERROR_ROOM];
	int compatibility;
	int error;

	for (compatibility = 0; compatibility < 2; compatibility++) {
		device = open_device(compatibility);
		error = pass_stage(device, WEBGPU_STAGE_FRAGMENT,
		    "struct Out { @location(0) a: vec4f, @location(1) b: vec4f, @location(2) c: vec4f }\n"
		    "@fragment fn main() -> Out { var out: Out; return out; }",
		    &passed, text, sizeof(text));
		test_check("alike: the shader passes", error == 0);

		plain_targets(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
		descriptor.target_count = 3;
		descriptor.targets[2].format = WEBGPU_FORMAT_BGRA8UNORM;
		descriptor.targets[0].blend_given = 1;
		descriptor.targets[2].blend_given = 1;
		expect_targets("alike: the same blending with a null between", device, &passed, &descriptor, 1);
		descriptor.targets[2].write_mask = 7;
		expect_targets("alike: another writeMask", device, &passed, &descriptor, compatibility == 0);
		descriptor.targets[2].write_mask = 0xf;
		descriptor.targets[2].color.destination = WEBGPU_FACTOR_ONE;
		expect_targets("alike: another color blending", device, &passed, &descriptor, compatibility == 0);
		descriptor.targets[2].color.destination = WEBGPU_FACTOR_ZERO;
		descriptor.targets[2].alpha.operation = WEBGPU_BLEND_SUBTRACT;
		expect_targets("alike: another alpha blending", device, &passed, &descriptor, compatibility == 0);
		descriptor.targets[2].alpha.operation = WEBGPU_BLEND_ADD;
		descriptor.targets[2].blend_given = 0;
		expect_targets("alike: one without blending", device, &passed, &descriptor, compatibility == 0);

		drop_stage(&passed);
		close_device(device);
	}
}

/* A depth state that writes depth with "less", faces at their defaults. */
static void
plain_depth(
	struct webgpu_render_descriptor *descriptor,
	uint32_t format)
{
	plain_targets(descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	descriptor->depth.format = format;
	descriptor->depth.write_given = 1;
	descriptor->depth.write = 1;
	descriptor->depth.compare = WEBGPU_COMPARE_LESS;
	descriptor->depth.front.compare = WEBGPU_COMPARE_ALWAYS;
	descriptor->depth.back.compare = WEBGPU_COMPARE_ALWAYS;
	descriptor->depth.read_mask = 0xffffffffU;
	descriptor->depth.write_mask = 0xffffffffU;
}

/* Runs the check of the depth and stencil state. */
static void
expect_depth(
	const char *label,
	struct webgpu_device *device,
	const struct webgpu_render_descriptor *descriptor,
	int good)
{
	char text[WEBGPU_ERROR_ROOM];
	int error;
	int wanted;

	text[0] = '\0';
	error = webgpu_depth_check(device, descriptor, text, sizeof(text));
	wanted = EINVAL;
	if (good != 0)
		wanted = 0;

	test_check(label, error == wanted);
	if (error != wanted)
		fprintf(stderr, "depth: %s: status %d: %s\n", label, error, text);
}

/* The format, the aspects, the members that must be given and the bias. */
static void
check_depth(
	void)
{
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	uint32_t topology;

	device = open_device(0);

	plain_depth(&descriptor, WEBGPU_FORMAT_NONE);
	descriptor.depth.compare = WEBGPU_COMPARE_NONE;
	expect_depth("depth: none", device, &descriptor, 1);
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
	expect_depth("depth: depth24plus written with less", device, &descriptor, 1);
	plain_depth(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	expect_depth("depth: a color format", device, &descriptor, 0);
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8);
	expect_depth("depth: depth32float-stencil8 without its feature", device, &descriptor, 0);

	/* A stencil format without depth. */
	plain_depth(&descriptor, WEBGPU_FORMAT_STENCIL8);
	expect_depth("depth: writing depth of stencil8", device, &descriptor, 0);
	descriptor.depth.write_given = 0;
	expect_depth("depth: comparing depth of stencil8", device, &descriptor, 0);
	descriptor.depth.compare = WEBGPU_COMPARE_ALWAYS;
	expect_depth("depth: stencil8 with always", device, &descriptor, 1);
	descriptor.depth.compare = WEBGPU_COMPARE_NONE;
	descriptor.depth.back.depth_fail = WEBGPU_STENCIL_ZERO;
	expect_depth("depth: stencil8 with a depth failure and no depthCompare", device, &descriptor, 1);

	/* Faces that are not the default ones need a stencil aspect. */
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH16UNORM);
	descriptor.depth.front.pass = WEBGPU_STENCIL_REPLACE;
	expect_depth("depth: a front face without a stencil", device, &descriptor, 0);
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH16UNORM);
	descriptor.depth.back.compare = WEBGPU_COMPARE_NEVER;
	expect_depth("depth: a back face without a stencil", device, &descriptor, 0);
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
	descriptor.depth.front.fail = WEBGPU_STENCIL_INVERT;
	expect_depth("depth: a face with a stencil", device, &descriptor, 1);

	/* What a format with depth must be told. */
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH32FLOAT);
	descriptor.depth.write_given = 0;
	expect_depth("depth: no depthWriteEnabled", device, &descriptor, 0);
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH32FLOAT);
	descriptor.depth.write = 0;
	descriptor.depth.compare = WEBGPU_COMPARE_NONE;
	expect_depth("depth: not written and no depthCompare", device, &descriptor, 1);
	descriptor.depth.write = 1;
	expect_depth("depth: written and no depthCompare", device, &descriptor, 0);
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
	descriptor.depth.write = 0;
	descriptor.depth.compare = WEBGPU_COMPARE_NONE;
	descriptor.depth.front.depth_fail = WEBGPU_STENCIL_INCREMENT_WRAP;
	expect_depth("depth: a front depth failure and no depthCompare", device, &descriptor, 0);
	descriptor.depth.front.depth_fail = WEBGPU_STENCIL_KEEP;
	descriptor.depth.back.depth_fail = WEBGPU_STENCIL_DECREMENT_CLAMP;
	expect_depth("depth: a back depth failure and no depthCompare", device, &descriptor, 0);

	/* A bias with points and lines. */
	for (topology = 0; topology <= WEBGPU_TOPOLOGY_TRIANGLE_STRIP; topology++) {
		plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
		descriptor.topology = (enum webgpu_topology)topology;
		descriptor.depth.bias = -2;
		expect_depth("depth: a bias", device, &descriptor, topology >= WEBGPU_TOPOLOGY_TRIANGLE_LIST);
		descriptor.depth.bias = 0;
		descriptor.depth.bias_slope = 1.0f;
		expect_depth("depth: a slope bias", device, &descriptor, topology >= WEBGPU_TOPOLOGY_TRIANGLE_LIST);
		descriptor.depth.bias_slope = 0.0f;
		descriptor.depth.bias_clamp = -0.0f;
		expect_depth("depth: a clamp of minus zero", device, &descriptor, 1);
		descriptor.depth.bias_clamp = 0.5f;
		expect_depth("depth: a clamp", device, &descriptor, topology >= WEBGPU_TOPOLOGY_TRIANGLE_LIST);
	}

	close_device(device);

	/* A compatibility device has no clamp. */
	device = open_device(1);
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
	descriptor.depth.bias = 1;
	expect_depth("depth: a bias on a compatibility device", device, &descriptor, 1);
	descriptor.depth.bias_clamp = 0.5f;
	expect_depth("depth: a clamp on a compatibility device", device, &descriptor, 0);
	close_device(device);
}

/* The shape of the attachments and its comparison. */
static void
check_layouts(
	void)
{
	struct webgpu_render_descriptor descriptor;
	struct webgpu_target_layout first;
	struct webgpu_target_layout second;

	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
	descriptor.target_count = 5;
	descriptor.targets[2].format = WEBGPU_FORMAT_BGRA8UNORM;
	webgpu_target_layout_make(&descriptor, &first);
	test_check("shape: the nulls at the end are left out",
	    first.count == 3 && first.formats[0] == WEBGPU_FORMAT_RGBA8UNORM && first.formats[1] == WEBGPU_FORMAT_NONE &&
	    first.formats[2] == WEBGPU_FORMAT_BGRA8UNORM && first.depth == WEBGPU_FORMAT_DEPTH24PLUS && first.samples == 1);

	descriptor.fragment_given = 0;
	webgpu_target_layout_make(&descriptor, &second);
	test_check("shape: no fragment stage, no colors", second.count == 0 && second.depth == WEBGPU_FORMAT_DEPTH24PLUS);

	/* A list with nulls at the end is the same as one without. */
	second = first;
	second.count = 5;
	test_check("shape: nulls at the end do not tell two apart", webgpu_target_layout_equal(&first, &second) == 1);
	second = first;
	second.formats[1] = WEBGPU_FORMAT_RGBA8UNORM;
	test_check("shape: a null in the middle does", webgpu_target_layout_equal(&first, &second) == 0);
	second = first;
	second.formats[0] = WEBGPU_FORMAT_NONE;
	second.formats[1] = WEBGPU_FORMAT_RGBA8UNORM;
	test_check("shape: the place of a format counts", webgpu_target_layout_equal(&first, &second) == 0);
	second = first;
	second.depth = WEBGPU_FORMAT_NONE;
	test_check("shape: the depth format counts", webgpu_target_layout_equal(&first, &second) == 0);
	second = first;
	second.samples = 4;
	test_check("shape: the samples count", webgpu_target_layout_equal(&first, &second) == 0);
}

/* dpdxFine, dpdyFine and fwidthFine on a compatibility device, called by the entry point or a function it calls. */
static void
check_derivatives(
	void)
{
	static const char *const fine[] = {
		"@fragment fn main(@location(0) a: f32) -> @location(0) vec4f { return vec4f(dpdxFine(a)); }",
		"@fragment fn main(@location(0) a: f32) -> @location(0) vec4f { return vec4f(dpdyFine(a)); }",
		("fn width(a: f32) -> f32 { return fwidthFine(a); }\n"
		"@fragment fn main(@location(0) a: f32) -> @location(0) vec4f { return vec4f(width(a)); }")
	};
	static const char coarse[] =
	    "fn width(a: f32) -> f32 { return fwidthFine(a); }\n"
	    "@fragment fn main(@location(0) a: f32) -> @location(0) vec4f { return vec4f(dpdx(a) + dpdyCoarse(a) + fwidth(a)); }";
	struct webgpu_device *device;
	struct passed passed;
	char text[WEBGPU_ERROR_ROOM];
	size_t index;
	int compatibility;
	int error;

	for (compatibility = 0; compatibility < 2; compatibility++) {
		device = open_device(compatibility);
		for (index = 0; index < sizeof(fine) / sizeof(fine[0]); index++) {
			error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, fine[index], &passed, text, sizeof(text));
			test_check("derivative: the fine ones are for a device with the core features",
			    error == (compatibility != 0 ? EINVAL : 0));
			drop_stage(&passed);
		}

		/* A function the entry point does not call does not count. */
		error = pass_stage(device, WEBGPU_STAGE_FRAGMENT, coarse, &passed, text, sizeof(text));
		test_check("derivative: the others and a function not called", error == 0);
		drop_stage(&passed);
		close_device(device);
	}
}
