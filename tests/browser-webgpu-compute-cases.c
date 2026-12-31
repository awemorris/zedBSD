/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of WebGPU's compute pass (libbrowser/webgpu: beginComputePass,
 * setPipeline, setBindGroup, setImmediates, dispatchWorkgroups and its
 * indirect form, end, and the rules a dispatch checks of the groups set), run
 * on the backend that touches no GPU.  The expected answers are written by
 * hand from the rules of WebGPU.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/binder.h"
#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "webgpu/pipeline.h"
#include "webgpu/texture-object.h"
#include "webgpu/texture.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The token of the device of the checks. */
#define COMPUTE_TOKEN	31U

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	4000

/* The stages of a layout's entry that a compute pipeline and a render pipeline see. */
#define COMPUTE		WEBGPU_STAGE_COMPUTE
#define FRAGMENT	WEBGPU_STAGE_FRAGMENT

/* A shader that writes a storage buffer of at least 256 bytes. */
static const char large_source[] =
	"@group(0) @binding(0) var<storage, read_write> data: array<u32, 64>;\n"
	"@compute @workgroup_size(1) fn main() { data[0] = 1u; }\n";

/* A shader that writes a storage buffer of at least 16 bytes and reads nothing else. */
static const char one_source[] =
	"@group(0) @binding(0) var<storage, read_write> data: array<u32, 4>;\n"
	"@compute @workgroup_size(1) fn main() { data[0] = 1u; }\n";

/* A shader that uses nothing. */
static const char empty_source[] =
	"@compute @workgroup_size(1) fn main() { }\n";

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture on;

static struct webgpu_device *open_device(int compatibility);
static void close_device(struct webgpu_device *device);
static void release_object(struct webgpu_object *object);
static int errors_are(size_t count, const char *text);
static struct webgpu_buffer *make_buffer(struct webgpu_device *device, uint64_t size, uint32_t usage);
static struct webgpu_texture *make_texture(struct webgpu_device *device, uint32_t levels, uint32_t usage, enum webgpu_format format);
static struct webgpu_view *make_view(struct webgpu_texture *texture, uint32_t level);
static struct webgpu_group_layout *make_group_layout(struct webgpu_device *device, const struct webgpu_layout_entry *entries, uint32_t count);
static struct webgpu_pipeline_layout *make_layout(struct webgpu_device *device, struct webgpu_group_layout *const *groups, uint32_t count);
static struct webgpu_group *make_group(struct webgpu_device *device, struct webgpu_group_layout *layout, const struct webgpu_binding_value *values, uint32_t count);
static struct webgpu_compute_pipeline *make_compute(struct webgpu_device *device, struct webgpu_pipeline_layout *layout, const char *source);
static struct webgpu_layout_entry buffer_entry(uint32_t binding, uint32_t visibility, uint8_t kind, uint8_t dynamic);
static struct webgpu_binding_value buffer_value(uint32_t binding, struct webgpu_buffer *buffer, uint64_t offset, uint64_t size);
static struct webgpu_encoder *make_encoder(struct webgpu_device *device);
static struct webgpu_compute_pass *begin_pass(struct webgpu_encoder *encoder, int timestamps);
static void set_group(struct webgpu_compute_pass *pass, uint32_t index, struct webgpu_group *group, const uint32_t *offsets, uint32_t count);
static void expect_finish(const char *label, struct webgpu_encoder *encoder, struct webgpu_compute_pass *pass, const char *refusal);
static void check_states(void);
static void check_pipeline_and_immediates(void);
static void check_groups_set(void);
static void check_fit(void);
static void check_alias(void);
static void check_texture_alias(void);
static void check_compat_views(void);
static void check_dispatch(void);
static void check_recorded(void);
static void check_shortcut(void);
static void check_stream(void);
static void check_memory(void);
static void run_scenario(void);
static void stream_flush(void *context, struct webgpu_chunk *chunks, int failed);

/*
 * Runs the checks of the compute pass.
 */
void
test_compute_cases(
	void)
{
	/* Each rule in turn. */
	check_states();
	check_pipeline_and_immediates();
	check_groups_set();
	check_fit();
	check_alias();
	check_texture_alias();
	check_compat_views();
	check_dispatch();
	check_recorded();
	check_shortcut();
	check_stream();
	check_memory();
}

/* Prepares a session with one open device and no replies kept. */
static struct webgpu_device *
open_device(
	int compatibility)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;

	test_open(&on);

	/* The page's handle. */
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return NULL;

	/* A device with the defaults of its level. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.compatibility = compatibility;
	webgpu_device_open(&on.session, device, COMPUTE_TOKEN, 1, &descriptor);
	test_forget_replies(&on);
	return device;
}

/* Releases the device and ends the session. */
static void
close_device(
	struct webgpu_device *device)
{
	webgpu_object_release(&device->object);
	test_check("compute: nothing is left for the backend", on.null.alive == 0);
	test_close(&on);
}

/* Releases the page's hold of an object. */
static void
release_object(
	struct webgpu_object *object)
{
	if (object != NULL)
		webgpu_object_release(object);
}

/* Whether the replies are count validation errors holding text, forgetting them. */
static int
errors_are(
	size_t count,
	const char *text)
{
	const struct webgpu_reply *reply;
	size_t index;
	int is;

	is = 1;
	if (on.reply_count != count)
		is = 0;

	for (index = 0; is != 0 && index < count; index++) {
		reply = &on.replies[index];
		if (reply->kind != WEBGPU_REPLY_ERROR || reply->error != WEBGPU_ERROR_VALIDATION)
			is = 0;
		else if (text != NULL && (reply->text == NULL || strstr(reply->text, text) == NULL))
			is = 0;
	}

	if (is == 0 && on.reply_count != 0 && on.replies[0].text != NULL)
		printf("  got: %s\n", on.replies[0].text);

	test_forget_replies(&on);
	return is;
}

/* A buffer of a size and usage. */
static struct webgpu_buffer *
make_buffer(
	struct webgpu_device *device,
	uint64_t size,
	uint32_t usage)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_buffer *buffer;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	buffer = (struct webgpu_buffer *)webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (buffer != NULL)
		webgpu_buffer_create(device, buffer, &descriptor);

	return buffer;
}

/* A 2d texture of 8 by 8 texels with levels. */
static struct webgpu_texture *
make_texture(
	struct webgpu_device *device,
	uint32_t levels,
	uint32_t usage,
	enum webgpu_format format)
{
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_texture *texture;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
	descriptor.shape.format = format;
	descriptor.shape.size.width = 8;
	descriptor.shape.size.height = 8;
	descriptor.shape.size.layers = 1;
	descriptor.shape.levels = levels;
	descriptor.shape.samples = 1;
	descriptor.shape.usage = usage;
	texture = (struct webgpu_texture *)webgpu_object_make(WEBGPU_KIND_TEXTURE);
	if (texture != NULL)
		webgpu_texture_create(device, texture, &descriptor);

	return texture;
}

/* A 2d view of one level of a texture. */
static struct webgpu_view *
make_view(
	struct webgpu_texture *texture,
	uint32_t level)
{
	struct webgpu_view_descriptor descriptor;
	struct webgpu_view *view;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = WEBGPU_VIEW_2D;
	descriptor.shape.aspect = WEBGPU_ASPECT_ALL;
	descriptor.shape.base_level = level;
	descriptor.shape.levels = 1;
	descriptor.shape.layers = WEBGPU_WHOLE;
	view = (struct webgpu_view *)webgpu_object_make(WEBGPU_KIND_VIEW);
	if (view != NULL)
		webgpu_view_create(texture, view, &descriptor);

	return view;
}

/* A bind group layout of entries. */
static struct webgpu_group_layout *
make_group_layout(
	struct webgpu_device *device,
	const struct webgpu_layout_entry *entries,
	uint32_t count)
{
	struct webgpu_group_layout_descriptor descriptor;
	struct webgpu_group_layout *layout;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.entries = entries;
	descriptor.count = count;
	layout = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	if (layout != NULL)
		webgpu_group_layout_create(device, layout, &descriptor);

	return layout;
}

/* A pipeline layout of group layouts. */
static struct webgpu_pipeline_layout *
make_layout(
	struct webgpu_device *device,
	struct webgpu_group_layout *const *groups,
	uint32_t count)
{
	struct webgpu_pipeline_layout_descriptor descriptor;
	struct webgpu_pipeline_layout *layout;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.groups = groups;
	descriptor.count = count;
	layout = (struct webgpu_pipeline_layout *)webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
	if (layout != NULL)
		webgpu_pipeline_layout_create(device, layout, &descriptor);

	return layout;
}

/* A bind group of a layout. */
static struct webgpu_group *
make_group(
	struct webgpu_device *device,
	struct webgpu_group_layout *layout,
	const struct webgpu_binding_value *values,
	uint32_t count)
{
	struct webgpu_group *group;

	group = (struct webgpu_group *)webgpu_object_make(WEBGPU_KIND_GROUP);
	if (group != NULL && layout != NULL)
		webgpu_group_create(device, group, layout, values, count, "group");

	return group;
}

/* A compute pipeline of a source; NULL layout is "auto". */
static struct webgpu_compute_pipeline *
make_compute(
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	const char *source)
{
	struct webgpu_stage_descriptor stage;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_module *module;
	char *copy;
	size_t length;

	length = strlen(source);
	copy = malloc(length + 1U);
	module = (struct webgpu_module *)webgpu_object_make(WEBGPU_KIND_MODULE);
	pipeline = (struct webgpu_compute_pipeline *)webgpu_object_make(WEBGPU_KIND_COMPUTE_PIPELINE);
	if (copy == NULL || module == NULL || pipeline == NULL) {
		free(copy);
		release_object(module != NULL ? &module->object : NULL);
		free(pipeline);
		return NULL;
	}

	memcpy(copy, source, length + 1U);
	webgpu_module_create(device, module, copy, length, "shader");
	webgpu_module_ready(module);
	memset(&stage, 0, sizeof(stage));
	stage.module = module;
	stage.text = "";
	webgpu_compute_pipeline_create(device, pipeline, layout, &stage, "pipeline", 0);
	release_object(&module->object);
	return pipeline;
}

/* A layout entry of a buffer binding with no minimum size. */
static struct webgpu_layout_entry
buffer_entry(
	uint32_t binding,
	uint32_t visibility,
	uint8_t kind,
	uint8_t dynamic)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.binding = binding;
	entry.visibility = visibility;
	entry.kind = kind;
	entry.named = 1;
	entry.dynamic = dynamic;
	return entry;
}

/* A binding of a range of a buffer. */
static struct webgpu_binding_value
buffer_value(
	uint32_t binding,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size)
{
	struct webgpu_binding_value value;

	memset(&value, 0, sizeof(value));
	value.binding = binding;
	value.resource = buffer != NULL ? &buffer->object : NULL;
	value.offset = offset;
	value.size = size;
	return value;
}

/* A command encoder. */
static struct webgpu_encoder *
make_encoder(
	struct webgpu_device *device)
{
	struct webgpu_encoder *encoder;

	encoder = (struct webgpu_encoder *)webgpu_object_make(WEBGPU_KIND_ENCODER);
	if (encoder != NULL)
		webgpu_encoder_create(device, encoder, NULL);

	return encoder;
}

/* A compute pass of an encoder. */
static struct webgpu_compute_pass *
begin_pass(
	struct webgpu_encoder *encoder,
	int timestamps)
{
	struct webgpu_compute_pass *pass;

	pass = (struct webgpu_compute_pass *)webgpu_object_make(WEBGPU_KIND_COMPUTE_PASS);
	if (pass != NULL)
		webgpu_compute_pass_begin(encoder, pass, NULL, timestamps);

	return pass;
}

/* setBindGroup of a compute pass. */
static void
set_group(
	struct webgpu_compute_pass *pass,
	uint32_t index,
	struct webgpu_group *group,
	const uint32_t *offsets,
	uint32_t count)
{
	webgpu_binder_set(&pass->binder, &pass->recorder, &pass->encoder->steps, index, group, offsets, count);
}

/*
 * Ends the pass, if one is given, and finishes the encoder; finish must raise
 * one validation error holding refusal, or none when refusal is NULL.
 */
static void
expect_finish(
	const char *label,
	struct webgpu_encoder *encoder,
	struct webgpu_compute_pass *pass,
	const char *refusal)
{
	struct webgpu_commands *commands;
	int good;

	if (pass != NULL)
		webgpu_compute_pass_end(pass);

	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	webgpu_encoder_finish(encoder, commands, NULL);
	good = refusal == NULL ? errors_are(0, NULL) : errors_are(1, refusal);
	test_check(label, good != 0);
	release_object(&commands->object);
	release_object(pass != NULL ? &pass->recorder.object : NULL);
	release_object(&encoder->recorder.object);
}

/* The states of an encoder and a pass. */
static void
check_states(
	void)
{
	struct webgpu_device *device;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	struct webgpu_compute_pass *second;
	struct webgpu_buffer *buffer;
	struct webgpu_commands *commands;

	device = open_device(0);
	buffer = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	test_check("compute: a pass locks its encoder", encoder->recorder.state == WEBGPU_RECORDER_LOCKED);
	expect_finish("compute: an empty pass", encoder, pass, NULL);

	/* A command of the encoder while the pass is open. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_encoder_clear_buffer(encoder, buffer, 0, 16, 1);
	expect_finish("compute: an encoder command inside a pass", encoder, pass, "while a pass is open");

	/* A second pass while one is open invalidates the encoder; the first still ends, the second then cannot. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	second = begin_pass(encoder, 0);
	webgpu_compute_pass_end(pass);
	webgpu_compute_pass_end(second);
	test_check("compute: a second pass cannot end after the first", errors_are(1, "the pass is not open") != 0);
	release_object(&second->recorder.object);
	webgpu_compute_pass_end(pass);
	test_check("compute: end twice", errors_are(1, "the pass is not open") != 0);
	expect_finish("compute: a second pass while one is open", encoder, NULL, "while a pass is open");
	release_object(&pass->recorder.object);

	/* A pass begun on an ended encoder. */
	encoder = make_encoder(device);
	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	webgpu_encoder_finish(encoder, commands, NULL);
	release_object(&commands->object);
	pass = begin_pass(encoder, 0);
	test_check("compute: beginComputePass after finish", errors_are(1, "after the end") != 0);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	test_check("compute: a command of an invalid pass raises nothing", errors_are(0, NULL) != 0);
	webgpu_compute_pass_end(pass);
	test_check("compute: end of a pass of an ended encoder", errors_are(1, "the pass is not open") != 0);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	/* finish while a pass is open refuses and ends the encoder. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	webgpu_encoder_finish(encoder, commands, NULL);
	test_check("compute: finish while a pass is open", errors_are(1, "a pass is still open") != 0);
	release_object(&commands->object);
	webgpu_compute_pass_end(pass);
	test_check("compute: end after the encoder ended", errors_are(1, "the pass is not open") != 0);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	test_check("compute: a command after end of a pass", errors_are(0, NULL) != 0);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	/* Commands after end raise; debug groups of a pass must balance. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_end(pass);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	test_check("compute: a dispatch after end", errors_are(1, "after the end") != 0);
	expect_finish("compute: the pass ended before finish", encoder, NULL, NULL);
	release_object(&pass->recorder.object);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_recorder_push_group(&pass->recorder);
	expect_finish("compute: a debug group left open", encoder, pass, "debug group of the compute pass is still open");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_recorder_push_group(&pass->recorder);
	webgpu_recorder_marker(&pass->recorder);
	webgpu_recorder_pop_group(&pass->recorder);
	expect_finish("compute: a balanced debug group", encoder, pass, NULL);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_recorder_pop_group(&pass->recorder);
	expect_finish("compute: a pop without a push", encoder, pass, "no debug group to close");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 1);
	expect_finish("compute: timestampWrites without the feature", encoder, pass, "timestamp-query");

	release_object(&buffer->object);
	close_device(device);
}

/* setPipeline, a dispatch without a pipeline and the range of setImmediates. */
static void
check_pipeline_and_immediates(
	void)
{
	static const struct {
		uint32_t offset;
		uint64_t size;
		const char *refusal;
	} ranges[] = {
		{ 0, 64, NULL },
		{ 60, 4, NULL },
		{ 64, 0, NULL },
		{ 2, 4, "not a multiple of 4" },
		{ 60, 8, "past maxImmediateSize" },
		{ 68, 0, "past maxImmediateSize" },
		{ 4, UINT64_MAX - 3U, "past maxImmediateSize" },
	};
	struct webgpu_device *device;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	struct webgpu_compute_pipeline *pipeline;
	size_t index;

	device = open_device(0);
	pipeline = make_compute(device, NULL, "@fragment fn main() { }\n");
	test_check("compute: a shader with no compute entry point", errors_are(1, "entry") != 0);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	expect_finish("compute: an invalid pipeline", encoder, pass, "the pipeline is invalid");
	release_object(&pipeline->object);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a dispatch without a pipeline", encoder, pass, "no pipeline is set");

	for (index = 0; index < sizeof(ranges) / sizeof(ranges[0]); index++) {
		encoder = make_encoder(device);
		pass = begin_pass(encoder, 0);
		webgpu_binder_immediates(&pass->recorder, ranges[index].offset, ranges[index].size);
		expect_finish("compute: the range of setImmediates", encoder, pass, ranges[index].refusal);
	}

	close_device(device);
}

/* The rules of setBindGroup. */
static void
check_groups_set(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_group_layout *fixed_layout;
	struct webgpu_group_layout *moving_layout;
	struct webgpu_group *fixed;
	struct webgpu_group *moving;
	struct webgpu_group *broken;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t offset;

	device = open_device(0);
	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE);

	/* One group with no dynamic binding, one with a dynamic one of 512 bytes. */
	entry = buffer_entry(0, COMPUTE, WEBGPU_BINDING_STORAGE, 0);
	fixed_layout = make_group_layout(device, &entry, 1);
	value = buffer_value(0, buffer, 0, 512);
	fixed = make_group(device, fixed_layout, &value, 1);
	entry = buffer_entry(0, COMPUTE, WEBGPU_BINDING_STORAGE, 1);
	moving_layout = make_group_layout(device, &entry, 1);
	moving = make_group(device, moving_layout, &value, 1);
	value = buffer_value(0, buffer, 3, 512);
	broken = make_group(device, fixed_layout, &value, 1);
	errors_are(1, NULL);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 3, fixed, NULL, 0);
	set_group(pass, 3, NULL, NULL, 0);
	expect_finish("compute: the last index, set and cleared", encoder, pass, NULL);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 4, fixed, NULL, 0);
	expect_finish("compute: an index at maxBindGroups", encoder, pass, "not below maxBindGroups");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, broken, NULL, 0);
	expect_finish("compute: an invalid group", encoder, pass, "bind group is invalid");

	offset = 0;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, moving, NULL, 0);
	expect_finish("compute: an offset missing", encoder, pass, "dynamic offsets are given");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, fixed, &offset, 1);
	expect_finish("compute: an offset too many", encoder, pass, "dynamic offsets are given");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, NULL, &offset, 1);
	expect_finish("compute: an offset for no group", encoder, pass, "dynamic offsets are given");

	/* The binding reaches 512 of 1024 bytes, so 512 is the last offset. */
	offset = 512;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, moving, &offset, 1);
	expect_finish("compute: the last offset inside the buffer", encoder, pass, NULL);

	offset = 768;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, moving, &offset, 1);
	expect_finish("compute: an offset past the end", encoder, pass, "past the end of its buffer");

	offset = 4;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, moving, &offset, 1);
	expect_finish("compute: an offset not aligned", encoder, pass, "not a multiple of 256");

	offset = 0xffffff00U;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	set_group(pass, 0, moving, &offset, 1);
	expect_finish("compute: a huge offset", encoder, pass, "past the end of its buffer");

	release_object(&broken->object);
	release_object(&moving->object);
	release_object(&fixed->object);
	release_object(&moving_layout->object);
	release_object(&fixed_layout->object);
	release_object(&buffer->object);
	close_device(device);
}

/* A group for each layout of the pipeline, group-equivalent, with buffers large enough. */
static void
check_fit(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_group_layout *group_layout;
	struct webgpu_group_layout *equivalent;
	struct webgpu_group_layout *other;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *exact;
	struct webgpu_group *short_group;
	struct webgpu_group *same;
	struct webgpu_group *different;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t offset;

	device = open_device(0);
	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE);
	entry = buffer_entry(0, COMPUTE, WEBGPU_BINDING_STORAGE, 1);
	group_layout = make_group_layout(device, &entry, 1);
	equivalent = make_group_layout(device, &entry, 1);
	entry.visibility = COMPUTE | FRAGMENT;
	other = make_group_layout(device, &entry, 1);
	layout = make_layout(device, &group_layout, 1);
	pipeline = make_compute(device, layout, large_source);

	/* The shader needs 256 bytes, and the layout sets no minimum. */
	value = buffer_value(0, buffer, 0, 256);
	exact = make_group(device, group_layout, &value, 1);
	value = buffer_value(0, buffer, 0, 252);
	short_group = make_group(device, group_layout, &value, 1);
	value = buffer_value(0, buffer, 0, 256);
	same = make_group(device, equivalent, &value, 1);
	different = make_group(device, other, &value, 1);
	test_check("compute: the groups of the fit checks", errors_are(0, NULL) != 0);

	offset = 256;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	set_group(pass, 0, exact, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a binding of exactly the size the shader needs", encoder, pass, NULL);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	set_group(pass, 0, short_group, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a binding 4 bytes short, moved by an offset", encoder, pass, "smaller than the shader needs");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	set_group(pass, 0, same, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a group of an equivalent layout", encoder, pass, NULL);

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	set_group(pass, 0, different, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a group of another layout", encoder, pass, "does not fit");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a group not set", encoder, pass, "is not set");

	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	set_group(pass, 0, exact, &offset, 1);
	set_group(pass, 0, NULL, NULL, 0);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a group cleared", encoder, pass, "is not set");

	release_object(&different->object);
	release_object(&same->object);
	release_object(&short_group->object);
	release_object(&exact->object);
	release_object(&pipeline->object);
	release_object(&layout->object);
	release_object(&other->object);
	release_object(&equivalent->object);
	release_object(&group_layout->object);
	release_object(&buffer->object);
	close_device(device);
}

/* Writable buffer bindings that overlap, by stage. */
static void
check_alias(
	void)
{
	static const struct {
		const char *label;
		uint8_t first_kind, second_kind;
		uint32_t second_visibility;
		uint8_t dynamic;
		uint64_t first_size;
		uint64_t second_offset;
		uint32_t offsets[2];
		const char *refusal;
	} cases[] = {
		{ "compute: adjacent writable ranges", WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE, COMPUTE, 0, 256, 256, { 0, 0 }, NULL },
		{ "compute: writable ranges 4 bytes over", WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE, COMPUTE, 0, 260, 256, { 0, 0 }, "cover the same part" },
		{ "compute: read-only ranges that overlap", WEBGPU_BINDING_STORAGE_READ, WEBGPU_BINDING_STORAGE_READ, COMPUTE, 0, 512, 0, { 0, 0 }, NULL },
		{ "compute: uniform and storage of one buffer", WEBGPU_BINDING_UNIFORM, WEBGPU_BINDING_STORAGE, COMPUTE, 0, 256, 256, { 0, 0 }, "cannot be used both" },
		{ "compute: dynamic offsets that overlap", WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE, COMPUTE, 1, 256, 0, { 256, 256 }, "cover the same part" },
		{ "compute: dynamic offsets that keep apart", WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE, COMPUTE, 1, 256, 0, { 0, 256 }, NULL },
		{ "compute: writable ranges of two stages", WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE, FRAGMENT, 0, 512, 0, { 0, 0 }, NULL },
		{ "compute: writable ranges of one other stage", WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE, COMPUTE | FRAGMENT, 0, 512, 0, { 0, 0 }, "cover the same part" },
	};
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_layout_entry entries[2];
	struct webgpu_binding_value values[2];
	struct webgpu_group_layout *group_layout;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	const char *source;
	uint8_t usage_kind;
	size_t index;

	device = open_device(0);
	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_UNIFORM);

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		/* A layout of the two bindings, and an "explicit" shader that uses the first. */
		entries[0] = buffer_entry(0, COMPUTE, cases[index].first_kind, cases[index].dynamic);
		entries[1] = buffer_entry(1, cases[index].second_visibility, cases[index].second_kind, cases[index].dynamic);
		group_layout = make_group_layout(device, entries, 2);
		layout = make_layout(device, &group_layout, 1);
		usage_kind = cases[index].first_kind;
		source = one_source;
		if (usage_kind == WEBGPU_BINDING_STORAGE_READ)
			source = "@group(0) @binding(0) var<storage, read> data: array<u32, 4>;\n@compute @workgroup_size(1) fn main() { _ = data[0]; }\n";
		if (usage_kind == WEBGPU_BINDING_UNIFORM)
			source = "@group(0) @binding(0) var<uniform> data: vec4u;\n@compute @workgroup_size(1) fn main() { _ = data; }\n";

		pipeline = make_compute(device, layout, source);
		values[0] = buffer_value(0, buffer, 0, cases[index].first_size);
		values[1] = buffer_value(1, buffer, cases[index].second_offset, 256);
		group = make_group(device, group_layout, values, 2);
		test_check("compute: the parts of an alias check", errors_are(0, NULL) != 0);

		encoder = make_encoder(device);
		pass = begin_pass(encoder, 0);
		webgpu_compute_pass_set_pipeline(pass, pipeline);
		set_group(pass, 0, group, cases[index].offsets, cases[index].dynamic != 0 ? 2U : 0U);
		webgpu_compute_pass_dispatch(pass, 1, 1, 1);
		expect_finish(cases[index].label, encoder, pass, cases[index].refusal);

		release_object(&group->object);
		release_object(&pipeline->object);
		release_object(&layout->object);
		release_object(&group_layout->object);
	}

	release_object(&buffer->object);
	close_device(device);
}

/* Writable storage textures that see the same subresource. */
static void
check_texture_alias(
	void)
{
	static const struct {
		const char *label;
		uint8_t first_access;
		uint32_t second_level;
		const char *refusal;
	} cases[] = {
		{ "compute: two writable levels", WEBGPU_ACCESS_WRITE_ONLY, 1, NULL },
		{ "compute: one writable level twice", WEBGPU_ACCESS_WRITE_ONLY, 0, "cover the same subresource" },
		{ "compute: a read and a written level", WEBGPU_ACCESS_READ_ONLY, 1, NULL },
		{ "compute: one level read and written", WEBGPU_ACCESS_READ_ONLY, 0, "cannot be used both" },
	};
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *first;
	struct webgpu_view *second;
	struct webgpu_layout_entry entries[2];
	struct webgpu_binding_value values[2];
	struct webgpu_group_layout *group_layout;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	size_t index;
	uint32_t place;

	device = open_device(0);
	texture = make_texture(device, 2, WEBGPU_TEXTURE_STORAGE_BINDING, WEBGPU_FORMAT_R32UINT);

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		/* Two storage bindings of the compute stage; the shader uses neither. */
		for (place = 0; place < 2U; place++) {
			memset(&entries[place], 0, sizeof(entries[place]));
			entries[place].binding = place;
			entries[place].visibility = COMPUTE;
			entries[place].kind = WEBGPU_BINDING_STORAGE_TEXTURE;
			entries[place].named = 1;
			entries[place].dimension = WEBGPU_VIEW_2D;
			entries[place].access = WEBGPU_ACCESS_WRITE_ONLY;
			entries[place].format = WEBGPU_FORMAT_R32UINT;
		}

		entries[0].access = cases[index].first_access;
		group_layout = make_group_layout(device, entries, 2);
		layout = make_layout(device, &group_layout, 1);
		pipeline = make_compute(device, layout, empty_source);
		first = make_view(texture, 0);
		second = make_view(texture, cases[index].second_level);
		memset(values, 0, sizeof(values));
		values[0].binding = 0;
		values[0].resource = &first->object;
		values[1].binding = 1;
		values[1].resource = &second->object;
		group = make_group(device, group_layout, values, 2);
		test_check("compute: the parts of a texture alias check", errors_are(0, NULL) != 0);

		encoder = make_encoder(device);
		pass = begin_pass(encoder, 0);
		webgpu_compute_pass_set_pipeline(pass, pipeline);
		set_group(pass, 0, group, NULL, 0);
		webgpu_compute_pass_dispatch(pass, 1, 1, 1);
		expect_finish(cases[index].label, encoder, pass, cases[index].refusal);

		release_object(&group->object);
		release_object(&second->object);
		release_object(&first->object);
		release_object(&pipeline->object);
		release_object(&layout->object);
		release_object(&group_layout->object);
	}

	release_object(&texture->object);
	close_device(device);
}

/* Without the core features a texture is seen one way by all the views bound. */
static void
check_compat_views(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *views[2];
	struct webgpu_layout_entry entries[2];
	struct webgpu_binding_value values[2];
	struct webgpu_group_layout *group_layout;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t place;
	uint32_t level;
	int compatibility;

	/* The same two views on a compatibility device and on a core one, and one level twice. */
	for (compatibility = 1; compatibility >= 0; compatibility--) {
		for (level = 0; level < 2U; level++) {
			device = open_device(compatibility);
			texture = make_texture(device, 2, WEBGPU_TEXTURE_TEXTURE_BINDING, WEBGPU_FORMAT_RGBA8UNORM);
			for (place = 0; place < 2U; place++) {
				memset(&entries[place], 0, sizeof(entries[place]));
				entries[place].binding = place;
				entries[place].visibility = COMPUTE;
				entries[place].kind = WEBGPU_BINDING_TEXTURE;
				entries[place].named = 1;
				entries[place].dimension = WEBGPU_VIEW_2D;
				entries[place].sample = WEBGPU_SAMPLE_FLOAT;
			}

			group_layout = make_group_layout(device, entries, 2);
			layout = make_layout(device, &group_layout, 1);
			pipeline = make_compute(device, layout, empty_source);
			views[0] = make_view(texture, 0);
			views[1] = make_view(texture, level);
			memset(values, 0, sizeof(values));
			values[0].resource = &views[0]->object;
			values[1].binding = 1;
			values[1].resource = &views[1]->object;
			group = make_group(device, group_layout, values, 2);
			test_check("compute: the parts of a compatibility check", errors_are(0, NULL) != 0);

			encoder = make_encoder(device);
			pass = begin_pass(encoder, 0);
			webgpu_compute_pass_set_pipeline(pass, pipeline);
			set_group(pass, 0, group, NULL, 0);
			webgpu_compute_pass_dispatch(pass, 1, 1, 1);
			expect_finish("compute: two views of one texture", encoder, pass, compatibility != 0 && level != 0 ? "views of one texture" : NULL);

			release_object(&group->object);
			release_object(&views[1]->object);
			release_object(&views[0]->object);
			release_object(&pipeline->object);
			release_object(&layout->object);
			release_object(&group_layout->object);
			release_object(&texture->object);
			close_device(device);
		}
	}
}

/* The counts of a dispatch and the rules of the indirect form. */
static void
check_dispatch(
	void)
{
	static const struct {
		uint32_t x, y, z;
		size_t steps;
		const char *refusal;
	} counts[] = {
		{ 65535, 65535, 65535, 1, NULL },
		{ 65536, 1, 1, 0, "maxComputeWorkgroupsPerDimension" },
		{ 1, 65536, 1, 0, "maxComputeWorkgroupsPerDimension" },
		{ 1, 1, 65536, 0, "maxComputeWorkgroupsPerDimension" },
		{ 0, 1, 1, 0, NULL },
		{ 1, 0, 1, 0, NULL },
		{ 1, 1, 0, 0, NULL },
	};
	static const struct {
		uint64_t size;
		uint32_t usage;
		uint64_t offset;
		const char *refusal;
	} indirects[] = {
		{ 24, WEBGPU_BUFFER_INDIRECT, 12, NULL },
		{ 24, WEBGPU_BUFFER_INDIRECT, 16, "past the buffer" },
		{ 8, WEBGPU_BUFFER_INDIRECT, 0, "past the buffer" },
		{ 24, WEBGPU_BUFFER_INDIRECT, 2, "not a multiple of 4" },
		{ 24, WEBGPU_BUFFER_STORAGE, 0, "no INDIRECT usage" },
		{ 24, WEBGPU_BUFFER_INDIRECT, UINT64_MAX - 3U, "past the buffer" },
	};
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_group_layout *group_layout;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	size_t index;

	device = open_device(0);
	pipeline = make_compute(device, NULL, empty_source);

	for (index = 0; index < sizeof(counts) / sizeof(counts[0]); index++) {
		encoder = make_encoder(device);
		pass = begin_pass(encoder, 0);
		webgpu_compute_pass_set_pipeline(pass, pipeline);
		webgpu_compute_pass_dispatch(pass, counts[index].x, counts[index].y, counts[index].z);
		test_check("compute: a dispatch records a step or not", encoder->steps.steps.count == counts[index].steps);
		expect_finish("compute: the counts of a dispatch", encoder, pass, counts[index].refusal);
	}

	for (index = 0; index < sizeof(indirects) / sizeof(indirects[0]); index++) {
		buffer = make_buffer(device, indirects[index].size, indirects[index].usage);
		encoder = make_encoder(device);
		pass = begin_pass(encoder, 0);
		webgpu_compute_pass_set_pipeline(pass, pipeline);
		webgpu_compute_pass_dispatch_indirect(pass, buffer, indirects[index].offset);
		expect_finish("compute: an indirect dispatch", encoder, pass, indirects[index].refusal);
		release_object(&buffer->object);
	}

	release_object(&pipeline->object);

	/* A buffer that the shader writes cannot give the counts too, also after it passed without. */
	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_INDIRECT);
	entry = buffer_entry(0, COMPUTE, WEBGPU_BINDING_STORAGE, 0);
	group_layout = make_group_layout(device, &entry, 1);
	layout = make_layout(device, &group_layout, 1);
	pipeline = make_compute(device, layout, one_source);
	value = buffer_value(0, buffer, 0, 256);
	group = make_group(device, group_layout, &value, 1);
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	webgpu_compute_pass_dispatch_indirect(pass, buffer, 0);
	expect_finish("compute: a written buffer as the indirect one", encoder, pass, "cannot be used both");

	release_object(&group->object);
	release_object(&pipeline->object);
	release_object(&layout->object);
	release_object(&group_layout->object);
	release_object(&buffer->object);
	close_device(device);
}

/* What a dispatch records, and what keeps it alive and what a submit refuses. */
static void
check_recorded(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *counts;
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_group_layout *group_layouts[2];
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_commands *handles[1];
	const struct webgpu_step *step;
	const uint32_t *word;
	uint32_t offset;
	int round;

	device = open_device(0);

	/* Two rounds: the second destroys the buffer of the group before the submit. */
	for (round = 0; round < 2; round++) {
		buffer = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE);
		counts = make_buffer(device, 16, WEBGPU_BUFFER_INDIRECT);
		entry = buffer_entry(0, COMPUTE, WEBGPU_BINDING_STORAGE, 1);
		group_layouts[0] = NULL;
		group_layouts[1] = make_group_layout(device, &entry, 1);
		layout = make_layout(device, group_layouts, 2);
		pipeline = make_compute(device, layout, "@group(1) @binding(0) var<storage, read_write> data: array<u32, 4>;\n@compute @workgroup_size(1) fn main() { data[0] = 1u; }\n");
		value = buffer_value(0, buffer, 0, 256);
		group = make_group(device, group_layouts[1], &value, 1);

		encoder = make_encoder(device);
		pass = begin_pass(encoder, 0);
		webgpu_compute_pass_set_pipeline(pass, pipeline);
		offset = 256;
		set_group(pass, 0, group, &offset, 1);
		set_group(pass, 1, group, &offset, 1);
		webgpu_compute_pass_dispatch(pass, 2, 3, 4);
		offset = 512;
		set_group(pass, 1, group, &offset, 1);
		webgpu_compute_pass_dispatch_indirect(pass, counts, 4);
		webgpu_compute_pass_end(pass);
		release_object(&pass->recorder.object);

		/* The page gives up its handles; the list keeps what the commands name. */
		release_object(&group->object);
		release_object(&pipeline->object);
		release_object(&layout->object);
		release_object(&group_layouts[1]->object);

		test_check("compute: two steps", encoder->steps.steps.count == 2);
		step = wb_vector_at(&encoder->steps.steps, 0);
		word = wb_vector_at(&encoder->steps.words, step->u.dispatch.offsets[1]);
		test_check("compute: the first dispatch", step->kind == WEBGPU_STEP_DISPATCH && step->u.dispatch.count[0] == 2 && step->u.dispatch.count[1] == 3 && step->u.dispatch.count[2] == 4 && step->u.dispatch.indirect == NULL);
		test_check("compute: the group the layout does not use is left out", step->u.dispatch.groups[0] == NULL && step->u.dispatch.groups[1] != NULL && *word == 256);
		step = wb_vector_at(&encoder->steps.steps, 1);
		word = wb_vector_at(&encoder->steps.words, step->u.dispatch.offsets[1]);
		test_check("compute: the indirect dispatch keeps its own offsets", step->u.dispatch.indirect == counts && step->u.dispatch.offset == 4 && *word == 512);

		commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
		webgpu_encoder_finish(encoder, commands, NULL);
		test_check("compute: the pass finishes", errors_are(0, NULL) != 0);
		if (round != 0)
			webgpu_buffer_destroy(buffer);

		handles[0] = commands;
		webgpu_queue_submit(device, handles, 1);
		if (round == 0)
			test_check("compute: the submit runs", errors_are(0, NULL) != 0 && on.null.serial == 1);
		else
			test_check("compute: a destroyed buffer of a group refuses the submit", errors_are(1, "destroyed") != 0 && on.null.serial == 1);

		null_complete(&on.null, on.null.serial);
		release_object(&commands->object);
		release_object(&encoder->recorder.object);
		release_object(&buffer->object);
		release_object(&counts->object);
	}

	/* The encoder's handle goes while the pass is open. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	release_object(&encoder->recorder.object);
	pipeline = make_compute(device, NULL, empty_source);
	webgpu_compute_pass_set_pipeline(pass, pipeline);
	release_object(&pipeline->object);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	webgpu_compute_pass_end(pass);
	test_check("compute: a pass of an encoder the page let go of", errors_are(0, NULL) != 0);
	release_object(&pass->recorder.object);

	close_device(device);
}

/* A dispatch looks at the groups again when a group, the pipeline or an offset changes. */
static void
check_shortcut(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_group_layout *group_layout;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *small;
	struct webgpu_compute_pipeline *large;
	struct webgpu_group *exact;
	struct webgpu_group *short_group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t offset;

	device = open_device(0);
	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE);
	entry = buffer_entry(0, COMPUTE, WEBGPU_BINDING_STORAGE, 1);
	group_layout = make_group_layout(device, &entry, 1);
	layout = make_layout(device, &group_layout, 1);
	small = make_compute(device, layout, one_source);
	large = make_compute(device, layout, large_source);
	value = buffer_value(0, buffer, 0, 256);
	exact = make_group(device, group_layout, &value, 1);
	value = buffer_value(0, buffer, 0, 128);
	short_group = make_group(device, group_layout, &value, 1);
	test_check("compute: the parts of the shortcut", errors_are(0, NULL) != 0);

	/* Only the group changes. */
	offset = 0;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, large);
	set_group(pass, 0, exact, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	set_group(pass, 0, short_group, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a new group is checked", encoder, pass, "smaller than the shader needs");

	/* Only the pipeline changes. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, small);
	set_group(pass, 0, short_group, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	webgpu_compute_pass_set_pipeline(pass, large);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a new pipeline is checked", encoder, pass, "smaller than the shader needs");

	/* Only the offset changes, to one past the end. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, 0);
	webgpu_compute_pass_set_pipeline(pass, large);
	set_group(pass, 0, exact, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	offset = 1024;
	set_group(pass, 0, exact, &offset, 1);
	webgpu_compute_pass_dispatch(pass, 1, 1, 1);
	expect_finish("compute: a new offset is checked", encoder, pass, "past the end of its buffer");

	release_object(&short_group->object);
	release_object(&exact->object);
	release_object(&large->object);
	release_object(&small->object);
	release_object(&layout->object);
	release_object(&group_layout->object);
	release_object(&buffer->object);
	close_device(device);
}

/* The same commands through the command stream. */
static void
check_stream(
	void)
{
	struct webgpu_client client;
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *counts;
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_group_layout *group_layout;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_command_compute_pass begin;
	struct webgpu_command_compute_pipeline_set set;
	struct webgpu_command_compute_group bind;
	struct webgpu_command_compute_immediates immediates;
	struct webgpu_command_dispatch run;
	struct webgpu_command_dispatch_indirect indirect;
	struct webgpu_command_compute_end end;
	struct webgpu_command_finish finish;
	struct webgpu_tail tail;
	uint32_t offsets[1];
	const struct webgpu_step *step;
	const uint32_t *word;

	device = open_device(0);
	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE);
	counts = make_buffer(device, 16, WEBGPU_BUFFER_INDIRECT);
	entry = buffer_entry(0, COMPUTE, WEBGPU_BINDING_STORAGE, 1);
	group_layout = make_group_layout(device, &entry, 1);
	layout = make_layout(device, &group_layout, 1);
	pipeline = make_compute(device, layout, one_source);
	value = buffer_value(0, buffer, 0, 256);
	group = make_group(device, group_layout, &value, 1);
	encoder = make_encoder(device);
	pass = (struct webgpu_compute_pass *)webgpu_object_make(WEBGPU_KIND_COMPUTE_PASS);
	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	webgpu_client_init(&client, stream_flush, &on);

	memset(&begin, 0, sizeof(begin));
	begin.encoder = encoder;
	begin.pass = pass;
	webgpu_client_put(&client, WEBGPU_OP_COMPUTE_PASS, &begin, sizeof(begin), NULL, 0);
	memset(&set, 0, sizeof(set));
	set.pass = pass;
	set.pipeline = pipeline;
	webgpu_client_put(&client, WEBGPU_OP_COMPUTE_SET_PIPELINE, &set, sizeof(set), NULL, 0);
	offsets[0] = 256;
	memset(&bind, 0, sizeof(bind));
	bind.pass = pass;
	bind.group = group;
	bind.count = 1;
	tail.bytes = offsets;
	tail.size = sizeof(offsets);
	tail.place = (uint32_t)offsetof(struct webgpu_command_compute_group, offsets);
	webgpu_client_put(&client, WEBGPU_OP_COMPUTE_SET_GROUP, &bind, sizeof(bind), &tail, 1);
	offsets[0] = 0;
	memset(&immediates, 0, sizeof(immediates));
	immediates.pass = pass;
	immediates.size = 8;
	webgpu_client_put(&client, WEBGPU_OP_COMPUTE_SET_IMMEDIATES, &immediates, sizeof(immediates), NULL, 0);
	memset(&run, 0, sizeof(run));
	run.pass = pass;
	run.count[0] = 7;
	run.count[1] = 1;
	run.count[2] = 1;
	webgpu_client_put(&client, WEBGPU_OP_DISPATCH, &run, sizeof(run), NULL, 0);
	memset(&indirect, 0, sizeof(indirect));
	indirect.pass = pass;
	indirect.buffer = counts;
	webgpu_client_put(&client, WEBGPU_OP_DISPATCH_INDIRECT, &indirect, sizeof(indirect), NULL, 0);
	memset(&end, 0, sizeof(end));
	end.pass = pass;
	webgpu_client_put(&client, WEBGPU_OP_COMPUTE_END, &end, sizeof(end), NULL, 0);
	memset(&finish, 0, sizeof(finish));
	finish.encoder = encoder;
	finish.commands = commands;
	webgpu_client_put(&client, WEBGPU_OP_ENCODER_FINISH, &finish, sizeof(finish), NULL, 0);
	webgpu_client_flush(&client);

	test_check("compute: the stream ran the pass", errors_are(0, NULL) != 0 && commands->steps.steps.count == 2 && commands->object.invalid == 0);
	if (commands->steps.steps.count == 2) {
		step = wb_vector_at(&commands->steps.steps, 0);
		word = wb_vector_at(&commands->steps.words, step->u.dispatch.offsets[0]);
		test_check("compute: the offsets of the tail", step->u.dispatch.count[0] == 7 && *word == 256);
	}

	webgpu_client_finish(&client);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
	release_object(&group->object);
	release_object(&pipeline->object);
	release_object(&layout->object);
	release_object(&group_layout->object);
	release_object(&counts->object);
	release_object(&buffer->object);
	close_device(device);
}

/* Fails each allocation in turn through a whole pass; nothing may leak or crash. */
static void
check_memory(
	void)
{
	long countdown;
	int pending;

	pending = 0;
	for (countdown = 1; countdown < SWEEP_MOST && pending == 0; countdown++) {
		test_allocation_fail(countdown);
		run_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
	}

	test_check("compute: every allocation of a pass failed once", pending != 0);
}

/* A pass with many writable bindings, two dispatches and a submit. */
static void
run_scenario(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_layout_entry entries[20];
	struct webgpu_binding_value values[20];
	struct webgpu_group_layout *group_layout;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_commands *handles[1];
	uint32_t offsets[20];
	uint32_t index;

	device = open_device(0);
	if (device == NULL) {
		test_close(&on);
		return;
	}

	/* Twenty writable bindings, more than a check keeps without memory, apart from one another. */
	buffer = make_buffer(device, 8192, WEBGPU_BUFFER_STORAGE);
	for (index = 0; index < 20U; index++) {
		entries[index] = buffer_entry(index, COMPUTE, WEBGPU_BINDING_STORAGE, 1);
		values[index] = buffer_value(index, buffer, (uint64_t)index * 256U, 256);
		offsets[index] = 0;
	}

	device->limits.max_storage_buffers_per_shader_stage = 20;
	device->limits.max_dynamic_storage_buffers_per_pipeline_layout = 20;
	group_layout = make_group_layout(device, entries, 20);
	layout = group_layout != NULL ? make_layout(device, &group_layout, 1) : NULL;
	pipeline = layout != NULL ? make_compute(device, layout, one_source) : NULL;
	group = buffer != NULL ? make_group(device, group_layout, values, 20) : NULL;
	encoder = make_encoder(device);
	pass = encoder != NULL ? begin_pass(encoder, 0) : NULL;
	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);

	if (pass != NULL && pipeline != NULL && group != NULL && commands != NULL) {
		webgpu_compute_pass_set_pipeline(pass, pipeline);
		set_group(pass, 0, group, offsets, 20);
		webgpu_compute_pass_dispatch(pass, 1, 1, 1);
		webgpu_compute_pass_dispatch(pass, 1, 1, 1);
		webgpu_compute_pass_end(pass);
		webgpu_encoder_finish(encoder, commands, NULL);
		handles[0] = commands;
		webgpu_queue_submit(device, handles, 1);
		null_complete(&on.null, on.null.serial);
	}

	release_object(commands != NULL ? &commands->object : NULL);
	release_object(pass != NULL ? &pass->recorder.object : NULL);
	release_object(encoder != NULL ? &encoder->recorder.object : NULL);
	release_object(group != NULL ? &group->object : NULL);
	release_object(pipeline != NULL ? &pipeline->object : NULL);
	release_object(layout != NULL ? &layout->object : NULL);
	release_object(group_layout != NULL ? &group_layout->object : NULL);
	release_object(buffer != NULL ? &buffer->object : NULL);
	test_forget_replies(&on);
	webgpu_object_release(&device->object);
	test_close(&on);
}

/* Runs the chunks of the stream on the session of the checks. */
static void
stream_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	struct test_fixture *run;
	struct webgpu_chunk *next;

	run = context;
	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_dispatch(&run->session, chunks);
	}

	if (failed != 0)
		webgpu_session_lose(&run->session, "the client failed");
}
