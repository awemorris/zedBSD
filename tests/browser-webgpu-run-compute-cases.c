/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of compute on lavapipe, from the client's commands to the GPU:
 * the shaders' answers against the CPU's, the order of dispatches and copies on
 * the same buffers, zeros where nothing was written, dynamic offsets, override
 * constants, a refused indirect dispatch, a destroyed buffer, and more
 * dispatches than one batch takes; and the stages and accesses of every change
 * of use (libbrowser/webgpu/run-barrier.c) against a table of them.
 */

#include "browser-webgpu-run-test.h"

#include "webgpu/run-internal.h"

#include "webgpu/buffer.h"
#include "webgpu/command.h"
#include "webgpu/object.h"
#include "webgpu/texture-object.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most buffers and other handles of one check. */
#define BUFFERS_MOST		64U
#define HANDLES_MOST		256U

/* The elements of the sum of a line, the side of the matrices and the steps of the prefix sum. */
#define LINE_COUNT		1000000U
#define SIDE			256U
#define PREFIX_STEPS		20U
#define PREFIX_COUNT		(1U << PREFIX_STEPS)

/* The dispatches of more than one batch takes. */
#define MANY_DISPATCHES		5000U

/* The words of the buffers whose zeros are checked. */
#define ZERO_WORDS		16384U

/* The run, its client and device, and the handles to let go at its end. */
static struct webgpu_run *run;
static struct webgpu_client *client;
static struct webgpu_device *device;
static struct webgpu_client_buffer buffers[BUFFERS_MOST];
static unsigned buffer_count;
static struct webgpu_object *handles[HANDLES_MOST];
static unsigned handle_count;

static int page_begin(const char *origin);
static void page_finish(void);
static void *make_handle(enum webgpu_kind kind);
static struct webgpu_client_buffer *make_buffer(uint64_t size, uint32_t usage);
static void write_buffer(struct webgpu_client_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
static struct webgpu_compute_pipeline *make_pipeline(const char *source, struct webgpu_pipeline_layout *layout, const char *names, const struct webgpu_constant *constants, uint32_t count);
static struct webgpu_group_layout *pipeline_group(struct webgpu_compute_pipeline *pipeline, uint32_t index);
static struct webgpu_group_layout *make_group_layout(const struct webgpu_layout_entry *entries, uint32_t count);
static struct webgpu_pipeline_layout *make_pipeline_layout(struct webgpu_group_layout **groups, uint32_t count);
static struct webgpu_group *make_group(struct webgpu_group_layout *layout, struct webgpu_client_buffer **bound, const uint32_t *bindings, uint32_t count);
static struct webgpu_group *make_group_part(struct webgpu_group_layout *layout, struct webgpu_client_buffer **bound, const uint32_t *bindings, const uint64_t *offsets, const uint64_t *sizes, uint32_t count);
static struct webgpu_encoder *make_encoder(void);
static struct webgpu_compute_pass *begin_pass(struct webgpu_encoder *encoder);
static void set_pipeline(struct webgpu_compute_pass *pass, struct webgpu_compute_pipeline *pipeline);
static void set_group(struct webgpu_compute_pass *pass, uint32_t index, struct webgpu_group *group, const uint32_t *offsets, uint32_t count);
static void dispatch(struct webgpu_compute_pass *pass, uint32_t x, uint32_t y);
static void dispatch_indirect(struct webgpu_compute_pass *pass, struct webgpu_client_buffer *counts);
static void end_pass(struct webgpu_compute_pass *pass);
static void copy_buffer(struct webgpu_encoder *encoder, struct webgpu_client_buffer *source, uint64_t source_offset, struct webgpu_client_buffer *target, uint64_t target_offset, uint64_t size);
static void clear_buffer(struct webgpu_encoder *encoder, struct webgpu_client_buffer *target, uint64_t offset, uint64_t size);
static void submit(struct webgpu_encoder *encoder);
static unsigned done(enum webgpu_error *kind);
static void expect_done(const char *what);
static int read_buffer(struct webgpu_client_buffer *buffer, void *bytes);
static struct webgpu_compute_pipeline *increment_pipeline(void);
static int close_enough(float got, float wanted);
static void test_line(void);
static void test_matrix(void);
static void test_prefix(void);
static void test_order(void);
static void test_zeros(void);
static void test_offsets(void);
static void test_overrides(void);
static void test_indirect(void);
static void test_destroyed(void);
static void test_many(void);
static void test_table(void);
static void table_expect(const struct webgpu_object *resource, uint16_t use, int depth, VkPipelineStageFlags *stages, VkAccessFlags *access);
static void table_check(const struct webgpu_object *resource, const uint16_t *uses, uint32_t count, VkPipelineStageFlags read_stages, VkAccessFlags read_access, int depth, const char *what);

/* Runs the checks of compute and of the barrier table. */
void
run_compute_checks(void)
{
	test_table();
	test_line();
	test_matrix();
	test_prefix();
	test_order();
	test_zeros();
	test_offsets();
	test_overrides();
	test_indirect();
	test_destroyed();
	test_many();
	webgpu_run_collect(1);
}

/* Opens a run, its adapter and device. */
static int
page_begin(
	const char *origin)
{
	run = page_open(origin);
	if (run == NULL)
		return 0;
	client = webgpu_run_client(run);
	buffer_count = 0;
	handle_count = 0;
	page_adapter(run);
	device = page_device(run, 7U);

	return 1;
}

/* Lets every handle and the device go, and ends the run. */
static void
page_finish(void)
{
	unsigned index;

	for (index = 0; index < buffer_count; index++)
		webgpu_client_buffer_release(client, &buffers[index]);
	for (index = 0; index < handle_count; index++)
		page_release(run, handles[index]);
	page_release(run, (struct webgpu_object *)device);
	page_end(run);
}

/* A new handle of a kind, let go at the page's end. */
static void *
make_handle(
	enum webgpu_kind kind)
{
	struct webgpu_object *object;

	object = webgpu_object_make(kind);
	if (object == NULL || handle_count == HANDLES_MOST)
		abort();
	handles[handle_count] = object;
	handle_count++;

	return object;
}

/* createBuffer. */
static struct webgpu_client_buffer *
make_buffer(
	uint64_t size,
	uint32_t usage)
{
	struct webgpu_client_buffer *buffer;

	if (buffer_count == BUFFERS_MOST)
		abort();
	buffer = &buffers[buffer_count];
	buffer_count++;
	page_buffer(run, buffer, device, 7U, size, usage);

	return buffer;
}

/* writeBuffer of some bytes. */
static void
write_buffer(
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	const void *bytes,
	uint64_t size)
{
	page_write_copy(run, buffer, device, offset, bytes, size);
}

/* createShaderModule and createComputePipeline, with the override constants named in names. */
static struct webgpu_compute_pipeline *
make_pipeline(
	const char *source,
	struct webgpu_pipeline_layout *layout,
	const char *names,
	const struct webgpu_constant *constants,
	uint32_t count)
{
	struct webgpu_stage_descriptor stage;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_module *module;
	char *copy;
	size_t length;
	int error;

	length = strlen(source);
	copy = malloc(length + 1U);
	if (copy == NULL)
		abort();
	memcpy(copy, source, length + 1U);
	module = make_handle(WEBGPU_KIND_MODULE);
	error = webgpu_client_module_create(client, module, device, copy, length, "shader");
	run_check(error == 0, "a module is asked for");

	memset(&stage, 0, sizeof(stage));
	stage.module = module;
	stage.text = names;
	stage.constants = constants;
	stage.constant_count = count;
	pipeline = make_handle(WEBGPU_KIND_COMPUTE_PIPELINE);
	error = webgpu_client_compute_pipeline_create(client, pipeline, device, layout, &stage, "pipeline", NULL);
	run_check(error == 0, "a pipeline is asked for");

	return pipeline;
}

/* getBindGroupLayout. */
static struct webgpu_group_layout *
pipeline_group(
	struct webgpu_compute_pipeline *pipeline,
	uint32_t index)
{
	struct webgpu_group_layout *layout;
	int error;

	layout = make_handle(WEBGPU_KIND_GROUP_LAYOUT);
	error = webgpu_client_pipeline_group_layout(client, (struct webgpu_object *)pipeline, index, layout);
	run_check(error == 0, "a layout of a pipeline is asked for");

	return layout;
}

/* createBindGroupLayout. */
static struct webgpu_group_layout *
make_group_layout(
	const struct webgpu_layout_entry *entries,
	uint32_t count)
{
	struct webgpu_command_group_layout command;
	struct webgpu_tail tail;

	memset(&command, 0, sizeof(command));
	command.device = device;
	command.layout = make_handle(WEBGPU_KIND_GROUP_LAYOUT);
	command.descriptor.count = count;
	tail.bytes = entries;
	tail.size = count * sizeof(*entries);
	tail.place = (uint32_t)offsetof(struct webgpu_command_group_layout, descriptor.entries);
	webgpu_client_put(client, WEBGPU_OP_GROUP_LAYOUT, &command, sizeof(command), &tail, 1);

	return command.layout;
}

/* createPipelineLayout. */
static struct webgpu_pipeline_layout *
make_pipeline_layout(
	struct webgpu_group_layout **groups,
	uint32_t count)
{
	struct webgpu_command_pipeline_layout command;
	struct webgpu_tail tail;

	memset(&command, 0, sizeof(command));
	command.device = device;
	command.layout = make_handle(WEBGPU_KIND_PIPELINE_LAYOUT);
	command.descriptor.count = count;
	tail.bytes = groups;
	tail.size = count * sizeof(*groups);
	tail.place = (uint32_t)offsetof(struct webgpu_command_pipeline_layout, descriptor.groups);
	webgpu_client_put(client, WEBGPU_OP_PIPELINE_LAYOUT, &command, sizeof(command), &tail, 1);

	return command.layout;
}

/* createBindGroup of whole buffers at their bindings. */
static struct webgpu_group *
make_group(
	struct webgpu_group_layout *layout,
	struct webgpu_client_buffer **bound,
	const uint32_t *bindings,
	uint32_t count)
{
	uint64_t offsets[8];
	uint64_t sizes[8];
	uint32_t index;

	for (index = 0; index < count; index++) {
		offsets[index] = 0;
		sizes[index] = UINT64_MAX;
	}

	return make_group_part(layout, bound, bindings, offsets, sizes, count);
}

/* createBindGroup of parts of buffers. */
static struct webgpu_group *
make_group_part(
	struct webgpu_group_layout *layout,
	struct webgpu_client_buffer **bound,
	const uint32_t *bindings,
	const uint64_t *offsets,
	const uint64_t *sizes,
	uint32_t count)
{
	struct webgpu_command_group command;
	struct webgpu_binding_value values[8];
	struct webgpu_tail tail;
	uint32_t index;

	memset(values, 0, sizeof(values));
	for (index = 0; index < count; index++) {
		values[index].binding = bindings[index];
		values[index].resource = (struct webgpu_object *)bound[index]->handle;
		values[index].offset = offsets[index];
		values[index].size = sizes[index];
	}

	memset(&command, 0, sizeof(command));
	command.device = device;
	command.group = make_handle(WEBGPU_KIND_GROUP);
	command.layout = layout;
	command.count = count;
	tail.bytes = values;
	tail.size = count * sizeof(values[0]);
	tail.place = (uint32_t)offsetof(struct webgpu_command_group, values);
	webgpu_client_put(client, WEBGPU_OP_GROUP, &command, sizeof(command), &tail, 1);

	return command.group;
}

/* createCommandEncoder. */
static struct webgpu_encoder *
make_encoder(void)
{
	struct webgpu_command_encoder command;

	memset(&command, 0, sizeof(command));
	command.device = device;
	command.encoder = make_handle(WEBGPU_KIND_ENCODER);
	webgpu_client_put(client, WEBGPU_OP_ENCODER, &command, sizeof(command), NULL, 0);

	return command.encoder;
}

/* beginComputePass. */
static struct webgpu_compute_pass *
begin_pass(
	struct webgpu_encoder *encoder)
{
	struct webgpu_command_compute_pass command;

	memset(&command, 0, sizeof(command));
	command.encoder = encoder;
	command.pass = make_handle(WEBGPU_KIND_COMPUTE_PASS);
	webgpu_client_put(client, WEBGPU_OP_COMPUTE_PASS, &command, sizeof(command), NULL, 0);

	return command.pass;
}

/* setPipeline. */
static void
set_pipeline(
	struct webgpu_compute_pass *pass,
	struct webgpu_compute_pipeline *pipeline)
{
	struct webgpu_command_compute_pipeline_set command;

	memset(&command, 0, sizeof(command));
	command.pass = pass;
	command.pipeline = pipeline;
	webgpu_client_put(client, WEBGPU_OP_COMPUTE_SET_PIPELINE, &command, sizeof(command), NULL, 0);
}

/* setBindGroup with its dynamic offsets. */
static void
set_group(
	struct webgpu_compute_pass *pass,
	uint32_t index,
	struct webgpu_group *group,
	const uint32_t *offsets,
	uint32_t count)
{
	struct webgpu_command_compute_group command;
	struct webgpu_tail tail;

	memset(&command, 0, sizeof(command));
	command.pass = pass;
	command.group = group;
	command.index = index;
	command.count = count;
	tail.bytes = offsets;
	tail.size = count * sizeof(*offsets);
	tail.place = (uint32_t)offsetof(struct webgpu_command_compute_group, offsets);
	webgpu_client_put(client, WEBGPU_OP_COMPUTE_SET_GROUP, &command, sizeof(command), &tail, 1);
}

/* dispatchWorkgroups of x by y by 1. */
static void
dispatch(
	struct webgpu_compute_pass *pass,
	uint32_t x,
	uint32_t y)
{
	struct webgpu_command_dispatch command;

	memset(&command, 0, sizeof(command));
	command.pass = pass;
	command.count[0] = x;
	command.count[1] = y;
	command.count[2] = 1;
	webgpu_client_put(client, WEBGPU_OP_DISPATCH, &command, sizeof(command), NULL, 0);
}

/* dispatchWorkgroupsIndirect. */
static void
dispatch_indirect(
	struct webgpu_compute_pass *pass,
	struct webgpu_client_buffer *counts)
{
	struct webgpu_command_dispatch_indirect command;

	memset(&command, 0, sizeof(command));
	command.pass = pass;
	command.buffer = counts->handle;
	webgpu_client_put(client, WEBGPU_OP_DISPATCH_INDIRECT, &command, sizeof(command), NULL, 0);
}

/* end of a compute pass. */
static void
end_pass(
	struct webgpu_compute_pass *pass)
{
	struct webgpu_command_compute_end command;

	memset(&command, 0, sizeof(command));
	command.pass = pass;
	webgpu_client_put(client, WEBGPU_OP_COMPUTE_END, &command, sizeof(command), NULL, 0);
}

/* copyBufferToBuffer. */
static void
copy_buffer(
	struct webgpu_encoder *encoder,
	struct webgpu_client_buffer *source,
	uint64_t source_offset,
	struct webgpu_client_buffer *target,
	uint64_t target_offset,
	uint64_t size)
{
	struct webgpu_command_copy_buffer command;

	memset(&command, 0, sizeof(command));
	command.encoder = encoder;
	command.source = source->handle;
	command.source_offset = source_offset;
	command.target = target->handle;
	command.target_offset = target_offset;
	command.size = size;
	command.has_size = 1;
	webgpu_client_put(client, WEBGPU_OP_COPY_BUFFER, &command, sizeof(command), NULL, 0);
}

/* clearBuffer. */
static void
clear_buffer(
	struct webgpu_encoder *encoder,
	struct webgpu_client_buffer *target,
	uint64_t offset,
	uint64_t size)
{
	struct webgpu_command_clear_buffer command;

	memset(&command, 0, sizeof(command));
	command.encoder = encoder;
	command.target = target->handle;
	command.offset = offset;
	command.size = size;
	command.has_size = 1;
	webgpu_client_put(client, WEBGPU_OP_CLEAR_BUFFER, &command, sizeof(command), NULL, 0);
}

/* finish and submit. */
static void
submit(
	struct webgpu_encoder *encoder)
{
	struct webgpu_command_finish finish;
	struct webgpu_command_submit command;
	struct webgpu_commands *commands[1];
	struct webgpu_tail tail;

	commands[0] = make_handle(WEBGPU_KIND_COMMANDS);
	memset(&finish, 0, sizeof(finish));
	finish.encoder = encoder;
	finish.commands = commands[0];
	webgpu_client_put(client, WEBGPU_OP_ENCODER_FINISH, &finish, sizeof(finish), NULL, 0);

	memset(&command, 0, sizeof(command));
	command.device = device;
	command.count = 1;
	tail.bytes = commands;
	tail.size = sizeof(commands);
	tail.place = (uint32_t)offsetof(struct webgpu_command_submit, commands);
	webgpu_client_put(client, WEBGPU_OP_SUBMIT, &command, sizeof(command), &tail, 1);
}

/* onSubmittedWorkDone, counting the errors the device raised before it, the last one's kind in *kind. */
static unsigned
done(
	enum webgpu_error *kind)
{
	struct webgpu_event event;
	uint64_t promise;
	unsigned errors;
	int given;
	int over;

	promise = page_done(run, device);
	webgpu_client_flush(client);
	errors = 0;
	over = 0;
	*kind = WEBGPU_ERROR_NONE;
	while (!over) {
		given = page_next(run, &event);
		if (given == 0) {
			run_check(0, "the work is done");
			return errors;
		}

		if (event.kind == WEBGPU_REPLY_ERROR) {
			printf("error: %s\n", event.text != NULL ? event.text : "");
			*kind = event.error;
			errors++;
		}
		run_check(event.kind != WEBGPU_REPLY_LOST, "the run is not lost");
		if (event.kind == WEBGPU_REPLY_DONE && event.token == promise)
			over = 1;
		free(event.text);
		free(event.data);
	}

	return errors;
}

/* The work so far is done with no error. */
static void
expect_done(
	const char *what)
{
	enum webgpu_error kind;
	unsigned errors;

	errors = done(&kind);
	run_check(errors == 0, what);
}

/* Maps a MAP_READ buffer and copies its bytes out; 0 when it cannot. */
static int
read_buffer(
	struct webgpu_client_buffer *buffer,
	void *bytes)
{
	const uint8_t *mapped;

	mapped = page_map(run, buffer);
	if (mapped == NULL)
		return 0;
	memcpy(bytes, mapped, (size_t)buffer->size);
	page_unmap(run, buffer);

	return 1;
}

/* Tells whether a product is within one part in ten thousand of the CPU's. */
static int
close_enough(
	float got,
	float wanted)
{
	float off;
	float scale;

	off = fabsf(got - wanted);
	scale = fmaxf(1.0F, fabsf(wanted));
	if (off > 1e-4F * scale)
		return 0;

	return 1;
}

/* A pipeline that adds one to the first word of its buffer. */
static struct webgpu_compute_pipeline *
increment_pipeline(void)
{
	return make_pipeline("@group(0) @binding(0) var<storage, read_write> v: array<u32>;\n@compute @workgroup_size(1) fn main() { v[0] = v[0] + 1u; }\n", NULL, "", NULL, 0);
}

/* y = a x + b of a million numbers. */
static void
test_line(void)
{
	static const char *source =
		"struct Line { a: f32, b: f32 };\n"
		"@group(0) @binding(0) var<uniform> line: Line;\n"
		"@group(0) @binding(1) var<storage, read> x: array<f32>;\n"
		"@group(0) @binding(2) var<storage, read_write> y: array<f32>;\n"
		"@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	if (id.x < arrayLength(&x)) { y[id.x] = line.a * x[id.x] + line.b; }\n"
		"}\n";
	static const uint32_t bindings[3] = {0, 1, 2};
	struct webgpu_client_buffer *bound[3];
	struct webgpu_client_buffer *back;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	float line[2] = {2.5F, 3.0F};
	float *values;
	float *results;
	uint32_t index;
	uint32_t wrong;
	int read;
	int ready;

	ready = page_begin("https://line.example");
	if (!ready)
		return;
	values = malloc(LINE_COUNT * sizeof(*values));
	results = malloc(LINE_COUNT * sizeof(*results));
	if (values == NULL || results == NULL)
		abort();
	for (index = 0; index < LINE_COUNT; index++)
		values[index] = (float)(index % 1000U);

	bound[0] = make_buffer(sizeof(line), WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_DST);
	bound[1] = make_buffer(LINE_COUNT * sizeof(float), WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST);
	bound[2] = make_buffer(LINE_COUNT * sizeof(float), WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(LINE_COUNT * sizeof(float), WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	write_buffer(bound[0], 0, line, sizeof(line));
	write_buffer(bound[1], 0, values, LINE_COUNT * sizeof(float));
	pipeline = make_pipeline(source, NULL, "", NULL, 0);
	group = make_group(pipeline_group(pipeline, 0), bound, bindings, 3);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	dispatch(pass, (LINE_COUNT + 63U) / 64U, 1);
	end_pass(pass);
	copy_buffer(encoder, bound[2], 0, back, 0, LINE_COUNT * sizeof(float));
	submit(encoder);
	expect_done("the line runs with no error");

	read = read_buffer(back, results);
	wrong = 0;
	for (index = 0; read && index < LINE_COUNT; index++)
		wrong += results[index] != line[0] * values[index] + line[1];
	run_check(read && wrong == 0, "a million of y = a x + b are the CPU's");
	free(values);
	free(results);
	page_finish();
}

/* The product of two 256 by 256 matrices of f32. */
static void
test_matrix(void)
{
	static const char *source =
		"@group(0) @binding(0) var<storage, read> a: array<f32>;\n"
		"@group(0) @binding(1) var<storage, read> b: array<f32>;\n"
		"@group(0) @binding(2) var<storage, read_write> c: array<f32>;\n"
		"@compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	var sum = 0.0;\n"
		"	for (var k = 0u; k < 256u; k++) { sum += a[id.x * 256u + k] * b[k * 256u + id.y]; }\n"
		"	c[id.x * 256u + id.y] = sum;\n"
		"}\n";
	static const uint32_t bindings[3] = {0, 1, 2};
	struct webgpu_client_buffer *bound[3];
	struct webgpu_client_buffer *back;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	float *left;
	float *right;
	float *product;
	float sum;
	uint32_t row;
	uint32_t column;
	uint32_t k;
	uint32_t wrong;
	uint64_t bytes;
	int close;
	int read;
	int ready;

	ready = page_begin("https://matrix.example");
	if (!ready)
		return;
	bytes = (uint64_t)SIDE * SIDE * sizeof(float);
	left = malloc((size_t)bytes);
	right = malloc((size_t)bytes);
	product = malloc((size_t)bytes);
	if (left == NULL || right == NULL || product == NULL)
		abort();
	for (row = 0; row < SIDE; row++) {
		for (column = 0; column < SIDE; column++) {
			left[row * SIDE + column] = (float)((row + column) % 7U) * 0.125F + 0.25F;
			right[row * SIDE + column] = (float)((row * column) % 5U) - 2.0F;
		}
	}

	bound[0] = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST);
	bound[1] = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST);
	bound[2] = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(bytes, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	write_buffer(bound[0], 0, left, bytes);
	write_buffer(bound[1], 0, right, bytes);
	pipeline = make_pipeline(source, NULL, "", NULL, 0);
	group = make_group(pipeline_group(pipeline, 0), bound, bindings, 3);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	dispatch(pass, SIDE / 8U, SIDE / 8U);
	end_pass(pass);
	copy_buffer(encoder, bound[2], 0, back, 0, bytes);
	submit(encoder);
	expect_done("the matrix product runs with no error");

	read = read_buffer(back, product);
	wrong = 0;
	for (row = 0; read && row < SIDE; row++) {
		for (column = 0; column < SIDE; column++) {
			sum = 0.0F;
			for (k = 0; k < SIDE; k++)
				sum += left[row * SIDE + k] * right[k * SIDE + column];
			close = close_enough(product[row * SIDE + column], sum);
			if (!close)
				wrong++;
		}
	}
	run_check(read && wrong == 0, "the product of two matrices is the CPU's");
	free(left);
	free(right);
	free(product);
	page_finish();
}

/* A prefix sum of a million numbers in twenty dispatches between the same two buffers. */
static void
test_prefix(void)
{
	static const char *source =
		"struct Step { offset: u32 };\n"
		"@group(0) @binding(0) var<uniform> doubling: Step;\n"
		"@group(0) @binding(1) var<storage, read> source: array<u32>;\n"
		"@group(0) @binding(2) var<storage, read_write> target_words: array<u32>;\n"
		"@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	let i = id.x;\n"
		"	var v = source[i];\n"
		"	if (i >= doubling.offset) { v += source[i - doubling.offset]; }\n"
		"	target_words[i] = v;\n"
		"}\n";
	static const uint32_t bindings[3] = {0, 1, 2};
	struct webgpu_client_buffer *ping[2];
	struct webgpu_client_buffer *steps;
	struct webgpu_client_buffer *back;
	struct webgpu_client_buffer *bound[3];
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group_layout *layout;
	struct webgpu_group *groups[PREFIX_STEPS];
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint64_t offsets[3];
	uint64_t sizes[3];
	uint64_t bytes;
	uint32_t *values;
	uint32_t *results;
	uint32_t offset;
	uint32_t total;
	uint32_t index;
	uint32_t wrong;
	int read;
	int ready;

	ready = page_begin("https://prefix.example");
	if (!ready)
		return;
	bytes = (uint64_t)PREFIX_COUNT * sizeof(uint32_t);
	values = malloc((size_t)bytes);
	results = malloc((size_t)bytes);
	if (values == NULL || results == NULL)
		abort();
	for (index = 0; index < PREFIX_COUNT; index++)
		values[index] = index % 13U + 1U;

	ping[0] = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_COPY_SRC);
	ping[1] = make_buffer(bytes, WEBGPU_BUFFER_STORAGE);
	steps = make_buffer(PREFIX_STEPS * 256U, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_DST);
	back = make_buffer(bytes, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	write_buffer(ping[0], 0, values, bytes);
	for (index = 0; index < PREFIX_STEPS; index++) {
		offset = 1U << index;
		write_buffer(steps, index * 256U, &offset, sizeof(offset));
	}

	pipeline = make_pipeline(source, NULL, "", NULL, 0);
	layout = pipeline_group(pipeline, 0);
	for (index = 0; index < PREFIX_STEPS; index++) {
		bound[0] = steps;
		bound[1] = ping[index % 2U];
		bound[2] = ping[(index + 1U) % 2U];
		offsets[0] = index * 256U;
		offsets[1] = 0;
		offsets[2] = 0;
		sizes[0] = 4U;
		sizes[1] = UINT64_MAX;
		sizes[2] = UINT64_MAX;
		groups[index] = make_group_part(layout, bound, bindings, offsets, sizes, 3);
	}

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	for (index = 0; index < PREFIX_STEPS; index++) {
		set_group(pass, 0, groups[index], NULL, 0);
		dispatch(pass, PREFIX_COUNT / 64U, 1);
	}
	end_pass(pass);
	copy_buffer(encoder, ping[0], 0, back, 0, bytes);
	submit(encoder);
	expect_done("the prefix sum runs with no error");

	read = read_buffer(back, results);
	total = 0;
	wrong = 0;
	for (index = 0; read && index < PREFIX_COUNT; index++) {
		total += values[index];
		wrong += results[index] != total;
	}
	run_check(read && wrong == 0, "twenty dispatches of a prefix sum are the CPU's");
	free(values);
	free(results);
	page_finish();
}

/*
 * Writes read by the next dispatch as a uniform and as storage, by copies, and
 * a writeBuffer copied before a shader reads it; and ten dispatches adding to
 * one word.
 */
static void
test_order(void)
{
	static const char *writer =
		"@group(0) @binding(0) var<storage, read_write> p: array<vec4<u32>, 4>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	p[id.x] = vec4<u32>(id.x + 1u, id.x + 2u, id.x + 3u, id.x + 4u);\n"
		"}\n";
	static const char *as_uniform =
		"@group(0) @binding(0) var<uniform> u: array<vec4<u32>, 4>;\n"
		"@group(0) @binding(1) var<storage, read_write> q: array<vec4<u32>, 4>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) { q[id.x] = u[id.x] * 2u; }\n";
	static const char *as_storage =
		"@group(0) @binding(0) var<storage, read> s: array<vec4<u32>, 4>;\n"
		"@group(0) @binding(1) var<storage, read_write> r: array<vec4<u32>, 4>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) { r[id.x] = s[id.x] * 3u; }\n";
	static const uint32_t bindings[2] = {0, 1};
	struct webgpu_client_buffer *p;
	struct webgpu_client_buffer *q;
	struct webgpu_client_buffer *r;
	struct webgpu_client_buffer *w;
	struct webgpu_client_buffer *s;
	struct webgpu_client_buffer *t;
	struct webgpu_client_buffer *v;
	struct webgpu_client_buffer *back;
	struct webgpu_client_buffer *bound[2];
	struct webgpu_compute_pipeline *write_pipeline;
	struct webgpu_compute_pipeline *uniform_pipeline;
	struct webgpu_compute_pipeline *storage_pipeline;
	struct webgpu_compute_pipeline *increment;
	struct webgpu_group *write_group;
	struct webgpu_group *uniform_group;
	struct webgpu_group *storage_group;
	struct webgpu_group *copy_group;
	struct webgpu_group *increment_group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t written[16];
	uint32_t results[65];
	uint32_t index;
	uint32_t wrong;
	int read;
	int ready;

	ready = page_begin("https://order.example");
	if (!ready)
		return;
	p = make_buffer(64, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_SRC);
	q = make_buffer(64, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	r = make_buffer(64, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	w = make_buffer(64, WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST);
	s = make_buffer(64, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST);
	t = make_buffer(64, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	v = make_buffer(4, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(260, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	for (index = 0; index < 16U; index++)
		written[index] = 100U + index;
	write_buffer(w, 0, written, sizeof(written));

	write_pipeline = make_pipeline(writer, NULL, "", NULL, 0);
	uniform_pipeline = make_pipeline(as_uniform, NULL, "", NULL, 0);
	storage_pipeline = make_pipeline(as_storage, NULL, "", NULL, 0);
	increment = increment_pipeline();
	write_group = make_group(pipeline_group(write_pipeline, 0), &p, bindings, 1);
	bound[0] = p;
	bound[1] = q;
	uniform_group = make_group(pipeline_group(uniform_pipeline, 0), bound, bindings, 2);
	bound[1] = r;
	storage_group = make_group(pipeline_group(storage_pipeline, 0), bound, bindings, 2);
	bound[0] = s;
	bound[1] = t;
	copy_group = make_group(pipeline_group(storage_pipeline, 0), bound, bindings, 2);
	increment_group = make_group(pipeline_group(increment, 0), &v, bindings, 1);

	encoder = make_encoder();
	copy_buffer(encoder, w, 0, s, 0, 64);
	pass = begin_pass(encoder);
	set_pipeline(pass, write_pipeline);
	set_group(pass, 0, write_group, NULL, 0);
	dispatch(pass, 4, 1);
	set_pipeline(pass, uniform_pipeline);
	set_group(pass, 0, uniform_group, NULL, 0);
	dispatch(pass, 4, 1);
	set_pipeline(pass, storage_pipeline);
	set_group(pass, 0, storage_group, NULL, 0);
	dispatch(pass, 4, 1);
	set_group(pass, 0, copy_group, NULL, 0);
	dispatch(pass, 4, 1);
	set_pipeline(pass, increment);
	set_group(pass, 0, increment_group, NULL, 0);
	for (index = 0; index < 10U; index++)
		dispatch(pass, 1, 1);
	end_pass(pass);
	copy_buffer(encoder, p, 0, back, 0, 64);
	copy_buffer(encoder, q, 0, back, 64, 64);
	copy_buffer(encoder, r, 0, back, 128, 64);
	copy_buffer(encoder, t, 0, back, 192, 64);
	copy_buffer(encoder, v, 0, back, 256, 4);
	submit(encoder);
	expect_done("the chain runs with no error");

	read = read_buffer(back, results);
	wrong = 0;
	for (index = 0; read && index < 16U; index++) {
		wrong += results[index] != index / 4U + index % 4U + 1U;
		wrong += results[16U + index] != 2U * (index / 4U + index % 4U + 1U);
		wrong += results[32U + index] != 3U * (index / 4U + index % 4U + 1U);
		wrong += results[48U + index] != 3U * (100U + index);
	}
	run_check(read && wrong == 0, "each dispatch reads what the one before wrote");
	run_check(read && results[64] == 10U, "ten dispatches add to one word");
	page_finish();
}

/*
 * Memory that was written and let go comes back as zeros: a buffer never
 * written, one written in part by writeBuffer, by a shader, a clear or a copy.
 */
static void
test_zeros(void)
{
	static const char *source =
		"@group(0) @binding(0) var<storage, read> s: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> o: array<u32>;\n"
		"@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3<u32>) { o[id.x] = s[id.x]; }\n";
	static const char *one =
		"@group(0) @binding(0) var<storage, read_write> w: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { w[1] = 5u; }\n";
	static const uint32_t bindings[2] = {0, 1};
	struct webgpu_client_buffer *dirty;
	struct webgpu_client_buffer *never;
	struct webgpu_client_buffer *part;
	struct webgpu_client_buffer *shader_part;
	struct webgpu_client_buffer *clear_part;
	struct webgpu_client_buffer *copy_part;
	struct webgpu_client_buffer *outs[2];
	struct webgpu_client_buffer *back;
	struct webgpu_client_buffer *bound[2];
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_compute_pipeline *part_pipeline;
	struct webgpu_group *never_group;
	struct webgpu_group *part_group;
	struct webgpu_group *shader_group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t *pattern;
	uint32_t *results;
	uint32_t words[8];
	uint64_t bytes;
	uint32_t index;
	uint32_t wrong;
	uint32_t wanted;
	int read;
	int ready;

	ready = page_begin("https://zeros.example");
	if (!ready)
		return;
	bytes = (uint64_t)ZERO_WORDS * sizeof(uint32_t);
	pattern = malloc((size_t)bytes);
	results = malloc((size_t)bytes * 6U);
	if (pattern == NULL || results == NULL)
		abort();
	memset(pattern, 0xab, (size_t)bytes);
	for (index = 0; index < 8U; index++)
		words[index] = 40U + index;

	/* Dirty memory of the size, let go once its write is done. */
	for (index = 0; index < 8U; index++) {
		dirty = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST);
		write_buffer(dirty, 0, pattern, bytes);
		webgpu_client_buffer_destroy(client, dirty, NULL);
	}
	expect_done("the dirty buffers are written");

	never = make_buffer(bytes, WEBGPU_BUFFER_STORAGE);
	part = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_COPY_SRC);
	shader_part = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	clear_part = make_buffer(bytes, WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_COPY_SRC);
	copy_part = make_buffer(bytes, WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_COPY_SRC);
	outs[0] = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	outs[1] = make_buffer(bytes, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(bytes * 6U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	write_buffer(part, 64, words, sizeof(words));

	pipeline = make_pipeline(source, NULL, "", NULL, 0);
	part_pipeline = make_pipeline(one, NULL, "", NULL, 0);
	bound[0] = never;
	bound[1] = outs[0];
	never_group = make_group(pipeline_group(pipeline, 0), bound, bindings, 2);
	bound[0] = part;
	bound[1] = outs[1];
	part_group = make_group(pipeline_group(pipeline, 0), bound, bindings, 2);
	shader_group = make_group(pipeline_group(part_pipeline, 0), &shader_part, bindings, 1);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	set_group(pass, 0, never_group, NULL, 0);
	dispatch(pass, ZERO_WORDS / 64U, 1);
	set_group(pass, 0, part_group, NULL, 0);
	dispatch(pass, ZERO_WORDS / 64U, 1);
	set_pipeline(pass, part_pipeline);
	set_group(pass, 0, shader_group, NULL, 0);
	dispatch(pass, 1, 1);
	end_pass(pass);
	clear_buffer(encoder, clear_part, 8, 8);
	copy_buffer(encoder, part, 64, copy_part, 32, sizeof(words));
	copy_buffer(encoder, outs[0], 0, back, 0, bytes);
	copy_buffer(encoder, outs[1], 0, back, bytes, bytes);
	copy_buffer(encoder, shader_part, 0, back, bytes * 2U, bytes);
	copy_buffer(encoder, clear_part, 0, back, bytes * 3U, bytes);
	copy_buffer(encoder, copy_part, 0, back, bytes * 4U, bytes);
	submit(encoder);
	expect_done("the zeros run with no error");

	read = read_buffer(back, results);
	wrong = 0;
	for (index = 0; read && index < ZERO_WORDS; index++) {
		wrong += results[index] != 0;
		wanted = 0;
		if (index >= 16U && index < 24U)
			wanted = words[index - 16U];
		wrong += results[ZERO_WORDS + index] != wanted;
		wanted = 0;
		if (index == 1U)
			wanted = 5U;
		wrong += results[ZERO_WORDS * 2U + index] != wanted;
		wrong += results[ZERO_WORDS * 3U + index] != 0;
		wanted = 0;
		if (index >= 8U && index < 16U)
			wanted = words[index - 8U];
		wrong += results[ZERO_WORDS * 4U + index] != wanted;
	}
	run_check(read && wrong == 0, "what was never written reads as zeros");
	free(pattern);
	free(results);
	page_finish();
}

/*
 * Three dynamic offsets in two groups, with a layout given in another order
 * than its bindings, changed between two dispatches of the same groups.
 */
static void
test_offsets(void)
{
	static const char *source =
		"@group(0) @binding(2) var<uniform> c: vec4<u32>;\n"
		"@group(0) @binding(0) var<uniform> a: vec4<u32>;\n"
		"@group(1) @binding(0) var<storage, read_write> o: array<u32, 4>;\n"
		"@compute @workgroup_size(1) fn main() { o[0] = a.x + c.x * 100u; }\n";
	static const uint32_t bindings[2] = {0, 2};
	struct webgpu_client_buffer *uniforms[2];
	struct webgpu_client_buffer *out;
	struct webgpu_client_buffer *back;
	struct webgpu_layout_entry entries[2];
	struct webgpu_group_layout *layouts[2];
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *groups[2];
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint64_t offsets[2] = {0, 0};
	uint64_t sizes[2] = {16, 16};
	uint32_t dynamic[2];
	uint32_t written[128];
	uint32_t results[128];
	uint32_t value;
	uint32_t index;
	uint32_t wrong;
	int read;
	int ready;

	ready = page_begin("https://offsets.example");
	if (!ready)
		return;
	uniforms[0] = make_buffer(1024, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_DST);
	uniforms[1] = make_buffer(1024, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_DST);
	out = make_buffer(512, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(512, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	for (index = 0; index < 3U; index++) {
		value = index + 1U;
		write_buffer(uniforms[0], index * 256U, &value, sizeof(value));
		value = (index + 1U) * 10U;
		write_buffer(uniforms[1], index * 256U, &value, sizeof(value));
	}

	memset(entries, 0, sizeof(entries));
	entries[0].binding = 2;
	entries[1].binding = 0;
	for (index = 0; index < 2U; index++) {
		entries[index].visibility = WEBGPU_STAGE_COMPUTE;
		entries[index].kind = WEBGPU_BINDING_UNIFORM;
		entries[index].named = 1;
		entries[index].dynamic = 1;
	}
	layouts[0] = make_group_layout(entries, 2);
	entries[0].binding = 0;
	entries[0].kind = WEBGPU_BINDING_STORAGE;
	layouts[1] = make_group_layout(entries, 1);
	pipeline = make_pipeline(source, make_pipeline_layout(layouts, 2), "", NULL, 0);
	groups[0] = make_group_part(layouts[0], uniforms, bindings, offsets, sizes, 2);
	groups[1] = make_group_part(layouts[1], &out, bindings, offsets, sizes, 1);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	dynamic[0] = 256;
	dynamic[1] = 512;
	set_group(pass, 0, groups[0], dynamic, 2);
	dynamic[0] = 0;
	set_group(pass, 1, groups[1], dynamic, 1);
	dispatch(pass, 1, 1);
	dynamic[0] = 512;
	dynamic[1] = 0;
	set_group(pass, 0, groups[0], dynamic, 2);
	dynamic[0] = 256;
	set_group(pass, 1, groups[1], dynamic, 1);
	dispatch(pass, 1, 1);
	end_pass(pass);
	copy_buffer(encoder, out, 0, back, 0, 512);
	submit(encoder);
	expect_done("the offsets run with no error");

	/* The first offset of a group is its binding 0's: a is 2 and c 30, then a 3 and c 10. */
	for (index = 0; index < 128U; index++)
		written[index] = 0;
	written[0] = 2U + 30U * 100U;
	written[64] = 3U + 10U * 100U;
	read = read_buffer(back, results);
	wrong = 0;
	for (index = 0; read && index < 128U; index++)
		wrong += results[index] != written[index];
	run_check(read && wrong == 0, "each dynamic offset moves its own binding");
	page_finish();
}

/* Two pipelines of one module whose constants set the elements and the size of the workgroup. */
static void
test_overrides(void)
{
	static const char *source =
		"override N: u32;\n"
		"override W: u32;\n"
		"@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		"@compute @workgroup_size(W) fn main(@builtin(global_invocation_id) id: vec3<u32>) { if (id.x < N) { o[id.x] = id.x + N; } }\n";
	static const uint32_t bindings[1] = {0};
	static const struct webgpu_constant first[2] = {{0, 1, 100.0}, {1, 1, 4.0}};
	static const struct webgpu_constant second[2] = {{0, 1, 37.0}, {1, 1, 8.0}};
	struct webgpu_client_buffer *outs[2];
	struct webgpu_client_buffer *back;
	struct webgpu_compute_pipeline *pipelines[2];
	struct webgpu_group *groups[2];
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t results[512];
	uint32_t counts[2] = {100, 37};
	uint32_t index;
	uint32_t at;
	uint32_t wrong;
	uint32_t wanted;
	int read;
	int ready;

	ready = page_begin("https://overrides.example");
	if (!ready)
		return;
	outs[0] = make_buffer(1024, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	outs[1] = make_buffer(1024, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(2048, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	pipelines[0] = make_pipeline(source, NULL, "NW", first, 2);
	pipelines[1] = make_pipeline(source, NULL, "NW", second, 2);
	groups[0] = make_group(pipeline_group(pipelines[0], 0), &outs[0], bindings, 1);
	groups[1] = make_group(pipeline_group(pipelines[1], 0), &outs[1], bindings, 1);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipelines[0]);
	set_group(pass, 0, groups[0], NULL, 0);
	dispatch(pass, 100U / 4U, 1);
	set_pipeline(pass, pipelines[1]);
	set_group(pass, 0, groups[1], NULL, 0);
	dispatch(pass, (37U + 7U) / 8U, 1);
	end_pass(pass);
	copy_buffer(encoder, outs[0], 0, back, 0, 1024);
	copy_buffer(encoder, outs[1], 0, back, 1024, 1024);
	submit(encoder);
	expect_done("the constants run with no error");

	read = read_buffer(back, results);
	wrong = 0;
	for (at = 0; read && at < 2U; at++) {
		for (index = 0; index < 256U; index++) {
			wanted = 0;
			if (index < counts[at])
				wanted = index + counts[at];
			wrong += results[at * 256U + index] != wanted;
		}
	}
	run_check(read && wrong == 0, "each pipeline has its own constants");
	page_finish();
}

/*
 * An indirect dispatch is refused with one internal error: what was recorded
 * before it runs, what comes after it does not, and the next submit runs.
 */
static void
test_indirect(void)
{
	static const uint32_t bindings[1] = {0};
	static const uint32_t counts[3] = {1, 1, 1};
	struct webgpu_client_buffer *v;
	struct webgpu_client_buffer *grid;
	struct webgpu_client_buffer *back;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	enum webgpu_error kind;
	uint32_t result;
	unsigned errors;
	int read;
	int ready;

	ready = page_begin("https://indirect.example");
	if (!ready)
		return;
	v = make_buffer(4, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	grid = make_buffer(12, WEBGPU_BUFFER_INDIRECT | WEBGPU_BUFFER_COPY_DST);
	back = make_buffer(4, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	write_buffer(grid, 0, counts, sizeof(counts));
	pipeline = increment_pipeline();
	group = make_group(pipeline_group(pipeline, 0), &v, bindings, 1);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	dispatch(pass, 1, 1);
	dispatch_indirect(pass, grid);
	dispatch(pass, 1, 1);
	end_pass(pass);
	submit(encoder);
	errors = done(&kind);
	run_check(errors == 1 && kind == WEBGPU_ERROR_INTERNAL, "an indirect dispatch is one internal error");

	encoder = make_encoder();
	copy_buffer(encoder, v, 0, back, 0, 4);
	submit(encoder);
	expect_done("the run goes on");
	read = read_buffer(back, &result);
	run_check(read && result == 1U, "what was recorded before the refusal ran, and no more");

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	dispatch(pass, 1, 1);
	end_pass(pass);
	copy_buffer(encoder, v, 0, back, 0, 4);
	submit(encoder);
	expect_done("the next submit runs");
	read = read_buffer(back, &result);
	run_check(read && result == 2U, "the next dispatch adds again");
	page_finish();
}

/*
 * A bind group whose buffer was destroyed: a submit that uses it is refused, with
 * the set it had made and with a shape it had none for.
 */
static void
test_destroyed(void)
{
	static const uint32_t bindings[1] = {0};
	static const char *doubling =
		"@group(0) @binding(0) var<storage, read_write> v: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { v[0] = v[0] * 2u; }\n";
	struct webgpu_client_buffer *v;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_compute_pipeline *other;
	struct webgpu_group *group;
	struct webgpu_group *other_group;
	struct webgpu_compute_pipeline *pipelines[2];
	struct webgpu_group *groups[2];
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	enum webgpu_error kind;
	unsigned errors;
	uint32_t index;
	int ready;

	ready = page_begin("https://destroyed.example");
	if (!ready)
		return;
	v = make_buffer(16, WEBGPU_BUFFER_STORAGE);
	pipeline = increment_pipeline();
	other = make_pipeline(doubling, NULL, "", NULL, 0);
	group = make_group(pipeline_group(pipeline, 0), &v, bindings, 1);
	other_group = make_group(pipeline_group(other, 0), &v, bindings, 1);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	dispatch(pass, 1, 1);
	end_pass(pass);
	submit(encoder);
	expect_done("the dispatch before the destroy runs");

	webgpu_client_buffer_destroy(client, v, NULL);
	pipelines[0] = pipeline;
	pipelines[1] = other;
	groups[0] = group;
	groups[1] = other_group;
	for (index = 0; index < 2U; index++) {
		encoder = make_encoder();
		pass = begin_pass(encoder);
		set_pipeline(pass, pipelines[index]);
		set_group(pass, 0, groups[index], NULL, 0);
		dispatch(pass, 1, 1);
		end_pass(pass);
		submit(encoder);
		errors = done(&kind);
		run_check(errors == 1 && kind == WEBGPU_ERROR_VALIDATION, "a submit of a destroyed buffer is refused");
	}
	page_finish();
}

/* Five thousand dispatches of one word, more than a batch takes. */
static void
test_many(void)
{
	static const uint32_t bindings[1] = {0};
	struct webgpu_client_buffer *v;
	struct webgpu_client_buffer *back;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	uint32_t result;
	uint32_t index;
	int read;
	int ready;

	ready = page_begin("https://many.example");
	if (!ready)
		return;
	v = make_buffer(4, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(4, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	pipeline = increment_pipeline();
	group = make_group(pipeline_group(pipeline, 0), &v, bindings, 1);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, pipeline);
	set_group(pass, 0, group, NULL, 0);
	for (index = 0; index < MANY_DISPATCHES; index++)
		dispatch(pass, 1, 1);
	end_pass(pass);
	copy_buffer(encoder, v, 0, back, 0, 4);
	submit(encoder);
	expect_done("many dispatches run with no error");
	read = read_buffer(back, &result);
	run_check(read && result == MANY_DISPATCHES, "each of five thousand dispatches counted");
	page_finish();
}

/* Every change from one use to another of a buffer, a color texture and a depth texture. */
static void
test_table(void)
{
	static const uint16_t buffer_uses[] = {
		WEBGPU_USE_NONE, WEBGPU_USE_COPY_SRC, WEBGPU_USE_INDEX, WEBGPU_USE_VERTEX, WEBGPU_USE_INDIRECT,
		WEBGPU_USE_UNIFORM, WEBGPU_USE_STORAGE_READ, WEBGPU_USE_COPY_DST, WEBGPU_USE_STORAGE,
		WEBGPU_USE_STORAGE_WRITE, WEBGPU_USE_STORAGE_BOTH
	};
	static const uint16_t texture_uses[] = {
		WEBGPU_USE_NONE, WEBGPU_USE_COPY_SRC, WEBGPU_USE_SAMPLED, WEBGPU_USE_STORAGE_READ, WEBGPU_USE_COPY_DST,
		WEBGPU_USE_STORAGE, WEBGPU_USE_STORAGE_WRITE, WEBGPU_USE_STORAGE_BOTH, WEBGPU_USE_ATTACHMENT
	};
	static const uint16_t depth_uses[] = {
		WEBGPU_USE_NONE, WEBGPU_USE_COPY_SRC, WEBGPU_USE_SAMPLED, WEBGPU_USE_DEPTH_READ, WEBGPU_USE_COPY_DST,
		WEBGPU_USE_ATTACHMENT
	};
	const VkPipelineStageFlags shader = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	struct webgpu_buffer buffer;
	struct webgpu_texture color;
	struct webgpu_texture depth;

	/* A buffer of every usage can be read in every way. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.object.kind = WEBGPU_KIND_BUFFER;
	buffer.usage = WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_INDEX | WEBGPU_BUFFER_VERTEX |
		WEBGPU_BUFFER_INDIRECT | WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_STORAGE;
	table_check(&buffer.object, buffer_uses, sizeof(buffer_uses) / sizeof(buffer_uses[0]),
		VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | shader,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
		VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
		0, "the barriers of a buffer");

	/* One that is only copied from can be read only by a copy. */
	buffer.usage = WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST;
	table_check(&buffer.object, buffer_uses, 2U, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0, "the barriers of a buffer only copied");

	memset(&color, 0, sizeof(color));
	color.object.kind = WEBGPU_KIND_TEXTURE;
	color.shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	table_check(&color.object, texture_uses, sizeof(texture_uses) / sizeof(texture_uses[0]),
		VK_PIPELINE_STAGE_TRANSFER_BIT | shader, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
		0, "the barriers of a color texture");

	memset(&depth, 0, sizeof(depth));
	depth.object.kind = WEBGPU_KIND_TEXTURE;
	depth.shape.format = WEBGPU_FORMAT_DEPTH24PLUS;
	table_check(&depth.object, depth_uses, sizeof(depth_uses) / sizeof(depth_uses[0]),
		VK_PIPELINE_STAGE_TRANSFER_BIT | shader | tests,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
		1, "the barriers of a depth texture");
}

/* The stages and accesses of one use, as the table has them. */
static void
table_expect(
	const struct webgpu_object *resource,
	uint16_t use,
	int depth,
	VkPipelineStageFlags *stages,
	VkAccessFlags *access)
{
	const VkPipelineStageFlags shader = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;

	(void)resource;
	*stages = 0;
	*access = 0;
	switch (use) {
	case WEBGPU_USE_COPY_SRC:
		*stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
		*access = VK_ACCESS_TRANSFER_READ_BIT;
		break;
	case WEBGPU_USE_COPY_DST:
		*stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
		*access = VK_ACCESS_TRANSFER_WRITE_BIT;
		break;
	case WEBGPU_USE_STORAGE:
	case WEBGPU_USE_STORAGE_WRITE:
	case WEBGPU_USE_STORAGE_BOTH:
		*stages = shader;
		*access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		break;
	case WEBGPU_USE_ATTACHMENT:
		if (depth) {
			*stages = tests;
			*access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		} else {
			*stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
			*access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		}
		break;
	default:
		break;
	}
}

/*
 * Compares every change between the uses, from none too: a read waits and is
 * waited for as every read of the resource, a write as its own use, and a read
 * before leaves nothing to make visible.
 */
static void
table_check(
	const struct webgpu_object *resource,
	const uint16_t *uses,
	uint32_t count,
	VkPipelineStageFlags read_stages,
	VkAccessFlags read_access,
	int depth,
	const char *what)
{
	struct webgpu_run_masks masks;
	struct webgpu_run_masks wanted;
	uint32_t before;
	uint32_t after;
	unsigned wrong;

	wrong = 0;
	for (before = 0; before < count; before++) {
		for (after = 1; after < count; after++) {
			memset(&wanted, 0, sizeof(wanted));
			if (uses[before] == WEBGPU_USE_NONE) {
				wanted.source = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
			} else if ((uses[before] & WEBGPU_USE_WRITES) == 0) {
				wanted.source = read_stages;
			} else {
				table_expect(resource, uses[before], depth, &wanted.source, &wanted.source_access);
			}
			if ((uses[after] & WEBGPU_USE_WRITES) == 0) {
				wanted.destination = read_stages;
				wanted.destination_access = read_access;
			} else {
				table_expect(resource, uses[after], depth, &wanted.destination, &wanted.destination_access);
			}

			webgpu_run_barrier_masks(resource, uses[before], uses[after], &masks);
			if (masks.source != wanted.source || masks.destination != wanted.destination ||
			    masks.source_access != wanted.source_access || masks.destination_access != wanted.destination_access) {
				printf("barrier %x -> %x\n", (unsigned)uses[before], (unsigned)uses[after]);
				wrong++;
			}
		}
	}
	run_check(wrong == 0, what);
}
