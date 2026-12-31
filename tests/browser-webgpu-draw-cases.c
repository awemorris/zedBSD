/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of WebGPU's drawing commands (libbrowser/webgpu: setPipeline,
 * the index and vertex buffers, setBindGroup, the four draws, the render
 * bundles), run on the backend that touches no GPU.  Each rule is recorded in
 * a render pass and in a bundle, which must give the same refusal or the same
 * steps.  The expected answers are written by hand from the rules of WebGPU.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/draw.h"
#include "webgpu/group.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "webgpu/render-pass.h"
#include "webgpu/texture.h"
#include "webgpu/vertex.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The token of the device of the checks. */
#define DRAW_TOKEN	41U

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	4000

/* The most steps compared between a pass and a bundle. */
#define STEPS_MOST	64U

/* The size of the large buffer of the checks. */
#define LARGE		1024U

/* The usages of the large buffer. */
#define EVERY		(WEBGPU_BUFFER_INDEX | WEBGPU_BUFFER_VERTEX | WEBGPU_BUFFER_INDIRECT | WEBGPU_BUFFER_COPY_DST)

/* The device and what the cases bind, made once for the table of cases. */
struct scene {
	struct webgpu_device *device;
	struct webgpu_texture *target;
	struct webgpu_texture *depth;
	struct webgpu_buffer *large;		/* index, vertex and indirect */
	struct webgpu_buffer *plain;		/* copy destination only */
	struct webgpu_buffer *storage;		/* storage, vertex and indirect */
	struct webgpu_buffer *counts;		/* indirect, 32 bytes */
	struct webgpu_buffer *few;		/* indirect, 12 bytes */
	struct webgpu_group_layout *writing;	/* one writable storage buffer for the fragment stage */
	struct webgpu_group_layout *moving;	/* one uniform buffer with a dynamic offset */
	struct webgpu_group *written;
	struct webgpu_group *moved;
	struct webgpu_render_pipeline *two;	/* slot 0 by vertex, slot 1 by instance, stride 16 */
	struct webgpu_render_pipeline *one;	/* slot 0 by vertex, stride 16 */
	struct webgpu_render_pipeline *each;	/* slot 0 by instance, stride 16 */
	struct webgpu_render_pipeline *still;	/* slot 0 by vertex, stride 0 */
	struct webgpu_render_pipeline *bare;	/* slot 0 with no attribute, stride 16 */
	struct webgpu_render_pipeline *strip;	/* a triangle strip of uint16 */
	struct webgpu_render_pipeline *grouped;	/* needs group 0 */
	struct webgpu_render_pipeline *bgra;	/* draws into bgra8unorm */
	struct webgpu_render_pipeline *sampled;	/* 4 samples */
	struct webgpu_render_pipeline *deep;	/* depth24plus-stencil8, writes the depth */
	struct webgpu_render_pipeline *stencil;	/* writes the stencil only */
};

/* A direct draw of one slot whose part has a size, and whether it is too small. */
struct fit_row {
	const char *label;
	struct webgpu_render_pipeline **pipeline;
	uint64_t size;
	uint32_t vertices, instances, first_vertex, first_instance;
	int over;
};

/* An indexed draw of 12 bytes of indices, and the refusal it gets. */
struct indexed_row {
	const char *label;
	struct webgpu_render_pipeline **pipeline;
	enum webgpu_index_format format;
	uint32_t count, first;
	const char *refusal;
};

/* An indirect draw of a buffer at an offset, and the refusal it gets. */
struct indirect_row {
	const char *label;
	struct webgpu_buffer **buffer;
	uint64_t offset;
	int indexed;
	const char *refusal;
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture on;

/* The rows of the tables that the cases read. */
static const struct fit_row *fitting;
static const struct indexed_row *indexing;
static const struct indirect_row *reading;

/* The scene of the table of cases. */
static struct scene scene;

/* The vertex shader of two inputs and of none, and the fragment shaders. */
/* The dynamic offset of the group of a uniform buffer, at its start. */
static const uint32_t zero_offset = 0;

static const char two_inputs[] = "@vertex fn main(@location(0) p: vec4f, @location(1) q: vec4f) -> @builtin(position) vec4f { return p + q; }";
static const char one_input[] = "@vertex fn main(@location(0) p: vec4f) -> @builtin(position) vec4f { return p; }";
static const char no_input[] = "@vertex fn main() -> @builtin(position) vec4f { return vec4f(); }";
static const char plain_fragment[] = "@fragment fn main() -> @location(0) vec4f { return vec4f(); }";
static const char group_fragment[] = "@group(0) @binding(0) var<storage, read_write> data: array<u32>; @fragment fn main() -> @location(0) vec4f { data[0] = 1u; return vec4f(); }";

static void open_scene(void);
static void close_scene(void);
static void release_object(struct webgpu_object *object);
static int errors_are(size_t count, const char *text);
static struct webgpu_buffer *make_buffer(struct webgpu_device *device, uint64_t size, uint32_t usage);
static struct webgpu_render_pipeline *make_pipeline(struct webgpu_pipeline_layout *layout, const char *vertex, const char *fragment, const struct webgpu_render_descriptor *descriptor);
static void plain_descriptor(struct webgpu_render_descriptor *descriptor, const struct webgpu_vertex_buffer *buffers, uint32_t count);
static struct webgpu_group_layout *make_group_layout(uint8_t kind, uint8_t dynamic);
static struct webgpu_group *make_group(struct webgpu_group_layout *layout, struct webgpu_buffer *buffer, uint64_t size);
static void make_pipelines(void);
static struct webgpu_encoder *make_encoder(void);
static struct webgpu_render_pass *begin_pass(struct webgpu_encoder *encoder, uint64_t max_draws, int depth, int read_only);
static struct webgpu_commands *finish_encoder(struct webgpu_encoder *encoder);
static struct webgpu_bundle_encoder *make_bundle_encoder(uint32_t depth, int read_only);
static struct webgpu_bundle *finish_bundle(struct webgpu_bundle_encoder *encoder);
static void run_case(const char *label, void (*record)(struct webgpu_drawer *), const char *refusal);
static void compare_lists(const char *label, const struct webgpu_commands *commands, const struct webgpu_bundle *bundle);
static void check_pipelines(void);
static void check_buffers(void);
static void check_draws(void);
static void check_formula(void);
static void check_indexed(void);
static void check_indirect(void);
static void check_steps(void);
static void check_pass_rules(void);
static void check_bundle_encoder(void);
static void check_bundle_finish(void);
static void check_execute(void);
static void check_submit(void);
static void check_stream(void);
static void check_memory(void);
static void run_scenario(void);
static void stream_flush(void *context, struct webgpu_chunk *chunks, int failed);
static void case_draw(struct webgpu_drawer *drawer);
static void case_no_pipeline(struct webgpu_drawer *drawer);
static void case_bgra(struct webgpu_drawer *drawer);
static void case_sampled(struct webgpu_drawer *drawer);
static void case_deep(struct webgpu_drawer *drawer);
static void case_broken_pipeline(struct webgpu_drawer *drawer);
static void case_index_usage(struct webgpu_drawer *drawer);
static void case_index_odd(struct webgpu_drawer *drawer);
static void case_index_half(struct webgpu_drawer *drawer);
static void case_index_end(struct webgpu_drawer *drawer);
static void case_index_over(struct webgpu_drawer *drawer);
static void case_index_past(struct webgpu_drawer *drawer);
static void case_slot_last(struct webgpu_drawer *drawer);
static void case_slot_past(struct webgpu_drawer *drawer);
static void case_vertex_odd(struct webgpu_drawer *drawer);
static void case_vertex_end(struct webgpu_drawer *drawer);
static void case_vertex_over(struct webgpu_drawer *drawer);
static void case_vertex_usage(struct webgpu_drawer *drawer);
static void case_vertex_null(struct webgpu_drawer *drawer);
static void case_null_offset(struct webgpu_drawer *drawer);
static void case_null_size(struct webgpu_drawer *drawer);
static void case_slot_missing(struct webgpu_drawer *drawer);
static void case_group_missing(struct webgpu_drawer *drawer);
static void case_shared_limit(struct webgpu_drawer *drawer);
static void case_shared_fits(struct webgpu_drawer *drawer);
static void case_fit(struct webgpu_drawer *drawer);
static void case_indexed(struct webgpu_drawer *drawer);
static void case_indexed_none(struct webgpu_drawer *drawer);
static void case_indexed_instances(struct webgpu_drawer *drawer);
static void case_indirect(struct webgpu_drawer *drawer);
static void case_indirect_usage(struct webgpu_drawer *drawer);
static void case_indirect_no_index(struct webgpu_drawer *drawer);
static void case_indirect_written(struct webgpu_drawer *drawer);
static void case_repeated(struct webgpu_drawer *drawer);
static void expect_draws(const char *label, uint64_t most, uint32_t count, const char *refusal);
static void expect_depth(const char *label, struct webgpu_render_pipeline *pipeline, int read_only, const char *refusal);
static void expect_layout(const char *label, const uint32_t *formats, uint32_t count, uint32_t depth, const char *refusal);
static struct webgpu_bundle *drawing_bundle(uint32_t count, uint32_t depth, int read_only);
static void expect_execute(const char *label, struct webgpu_bundle *const *bundles, uint32_t count, uint64_t most, int depth, int read_only, void (*then)(struct webgpu_drawer *), const char *refusal);
static void then_draw(struct webgpu_drawer *drawer);
static void then_again(struct webgpu_drawer *drawer);
static void then_read_storage(struct webgpu_drawer *drawer);

/*
 * Runs the checks of the drawing commands.
 */
void
test_draw_cases(
	void)
{
	/* The rules recorded in a pass and in a bundle. */
	open_scene();
	check_pipelines();
	check_buffers();
	check_draws();
	check_formula();
	check_indexed();
	check_indirect();
	check_steps();
	check_pass_rules();
	check_bundle_encoder();
	check_bundle_finish();
	check_execute();
	check_submit();
	close_scene();

	/* The stream and the failures of allocations. */
	check_stream();
	check_memory();
}

/* Prepares a device and what the cases bind. */
static void
open_scene(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_texture_descriptor texture;

	test_open(&on);
	memset(&scene, 0, sizeof(scene));
	scene.device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (scene.device == NULL)
		return;

	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&on.session, scene.device, DRAW_TOKEN, 1, &descriptor);
	test_forget_replies(&on);

	/* A color target and a depth target of 16 by 16. */
	memset(&texture, 0, sizeof(texture));
	texture.shape.dimension = WEBGPU_DIMENSION_2D;
	texture.shape.size.width = 16;
	texture.shape.size.height = 16;
	texture.shape.size.layers = 1;
	texture.shape.levels = 1;
	texture.shape.samples = 1;
	texture.shape.usage = WEBGPU_TEXTURE_RENDER_ATTACHMENT;
	texture.shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	scene.target = (struct webgpu_texture *)webgpu_object_make(WEBGPU_KIND_TEXTURE);
	webgpu_texture_create(scene.device, scene.target, &texture);
	texture.shape.format = WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8;
	scene.depth = (struct webgpu_texture *)webgpu_object_make(WEBGPU_KIND_TEXTURE);
	webgpu_texture_create(scene.device, scene.depth, &texture);

	/* The buffers and their groups. */
	scene.large = make_buffer(scene.device, LARGE, EVERY);
	scene.plain = make_buffer(scene.device, LARGE, WEBGPU_BUFFER_COPY_DST);
	scene.storage = make_buffer(scene.device, LARGE, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_VERTEX | WEBGPU_BUFFER_INDIRECT | WEBGPU_BUFFER_UNIFORM);
	scene.counts = make_buffer(scene.device, 32, WEBGPU_BUFFER_INDIRECT);
	scene.few = make_buffer(scene.device, 12, WEBGPU_BUFFER_INDIRECT);
	scene.writing = make_group_layout(WEBGPU_BINDING_STORAGE, 0);
	scene.moving = make_group_layout(WEBGPU_BINDING_UNIFORM, 1);
	scene.written = make_group(scene.writing, scene.storage, LARGE);
	scene.moved = make_group(scene.moving, scene.storage, 16);
	make_pipelines();
	test_check("draw: the scene was made", errors_are(0, NULL) != 0);
}

/* Releases the scene and ends the session; the backend keeps nothing. */
static void
close_scene(
	void)
{
	release_object(&scene.two->object);
	release_object(&scene.one->object);
	release_object(&scene.each->object);
	release_object(&scene.still->object);
	release_object(&scene.bare->object);
	release_object(&scene.strip->object);
	release_object(&scene.grouped->object);
	release_object(&scene.bgra->object);
	release_object(&scene.sampled->object);
	release_object(&scene.deep->object);
	release_object(&scene.stencil->object);
	release_object(&scene.written->object);
	release_object(&scene.moved->object);
	release_object(&scene.writing->object);
	release_object(&scene.moving->object);
	release_object(&scene.large->object);
	release_object(&scene.plain->object);
	release_object(&scene.storage->object);
	release_object(&scene.counts->object);
	release_object(&scene.few->object);
	release_object(&scene.target->object);
	release_object(&scene.depth->object);
	release_object(&scene.device->object);
	test_check("draw: nothing is left for the backend", on.null.alive == 0);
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

/* A buffer of a size and usages. */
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

/* A render pipeline of two shader sources; NULL layout is "auto". */
static struct webgpu_render_pipeline *
make_pipeline(
	struct webgpu_pipeline_layout *layout,
	const char *vertex,
	const char *fragment,
	const struct webgpu_render_descriptor *descriptor)
{
	struct webgpu_stage_descriptor stages[2];
	struct webgpu_render_descriptor given;
	struct webgpu_render_pipeline *pipeline;
	struct webgpu_module *modules[2];
	const char *sources[2];
	uint32_t index;
	char *copy;
	size_t length;

	memset(stages, 0, sizeof(stages));
	sources[0] = vertex;
	sources[1] = fragment;
	for (index = 0; index < 2U; index++) {
		modules[index] = (struct webgpu_module *)webgpu_object_make(WEBGPU_KIND_MODULE);
		length = strlen(sources[index]);
		copy = malloc(length + 1U);
		if (modules[index] == NULL || copy == NULL) {
			free(copy);
			free(modules[index]);
			if (index == 1U)
				release_object(&modules[0]->object);
			return NULL;
		}

		memcpy(copy, sources[index], length + 1U);
		webgpu_module_create(scene.device, modules[index], copy, length, "shader");
		webgpu_module_ready(modules[index]);
		stages[index].module = modules[index];
		stages[index].text = "";
	}

	given = *descriptor;
	given.fragment_given = 1;
	pipeline = (struct webgpu_render_pipeline *)webgpu_object_make(WEBGPU_KIND_RENDER_PIPELINE);
	if (pipeline != NULL)
		webgpu_render_pipeline_create(scene.device, pipeline, layout, &stages[0], &stages[1], &given, "pipeline", 0);

	release_object(&modules[0]->object);
	release_object(&modules[1]->object);
	return pipeline;
}

/* A triangle list into rgba8unorm with one vertex buffer for each given one, each of one float32x4 attribute. */
static void
plain_descriptor(
	struct webgpu_render_descriptor *descriptor,
	const struct webgpu_vertex_buffer *buffers,
	uint32_t count)
{
	static const struct webgpu_vertex_attribute attributes[2] = {
		{ 0, WEBGPU_VERTEX_FLOAT32X4, 0 },
		{ 0, WEBGPU_VERTEX_FLOAT32X4, 1 }
	};
	uint32_t index;

	memset(descriptor, 0, sizeof(*descriptor));
	descriptor->topology = WEBGPU_TOPOLOGY_TRIANGLE_LIST;
	descriptor->sample_count = 1;
	descriptor->sample_mask = 0xffffffffU;
	descriptor->target_count = 1;
	for (index = 0; index < WEBGPU_COLOR_TARGETS_MOST; index++) {
		descriptor->targets[index].write_mask = 0xf;
		descriptor->targets[index].color.source = WEBGPU_FACTOR_ONE;
		descriptor->targets[index].color.destination = WEBGPU_FACTOR_ZERO;
		descriptor->targets[index].alpha.source = WEBGPU_FACTOR_ONE;
		descriptor->targets[index].alpha.destination = WEBGPU_FACTOR_ZERO;
	}

	descriptor->targets[0].format = WEBGPU_FORMAT_RGBA8UNORM;
	descriptor->buffers = buffers;
	descriptor->buffer_count = count;
	descriptor->attributes = attributes;
	descriptor->attribute_count = 2;
}

/* A layout of one buffer binding for the fragment stage. */
static struct webgpu_group_layout *
make_group_layout(
	uint8_t kind,
	uint8_t dynamic)
{
	struct webgpu_group_layout_descriptor descriptor;
	struct webgpu_group_layout *layout;
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.visibility = WEBGPU_STAGE_FRAGMENT;
	entry.kind = kind;
	entry.named = 1;
	entry.dynamic = dynamic;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.entries = &entry;
	descriptor.count = 1;
	layout = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	if (layout != NULL)
		webgpu_group_layout_create(scene.device, layout, &descriptor);

	return layout;
}

/* A group of a part of a buffer at binding 0. */
static struct webgpu_group *
make_group(
	struct webgpu_group_layout *layout,
	struct webgpu_buffer *buffer,
	uint64_t size)
{
	struct webgpu_binding_value value;
	struct webgpu_group *group;

	memset(&value, 0, sizeof(value));
	value.resource = &buffer->object;
	value.size = size;
	group = (struct webgpu_group *)webgpu_object_make(WEBGPU_KIND_GROUP);
	if (group != NULL)
		webgpu_group_create(scene.device, group, layout, &value, 1, "group");

	return group;
}

/* The pipelines of the cases; each differs from the plain one in one thing. */
static void
make_pipelines(
	void)
{
	static const struct webgpu_vertex_buffer by_vertex_and_instance[2] = { { 16, 0, 0, 1, 1 }, { 16, 1, 1, 1, 1 } };
	static const struct webgpu_vertex_buffer by_vertex[1] = { { 16, 0, 0, 1, 1 } };
	static const struct webgpu_vertex_buffer by_instance[1] = { { 16, 1, 0, 1, 1 } };
	static const struct webgpu_vertex_buffer unmoving[1] = { { 0, 0, 0, 1, 1 } };
	static const struct webgpu_vertex_buffer unread[1] = { { 16, 0, 0, 0, 1 } };
	struct webgpu_pipeline_layout_descriptor given;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_render_descriptor descriptor;

	plain_descriptor(&descriptor, by_vertex_and_instance, 2);
	scene.two = make_pipeline(NULL, two_inputs, plain_fragment, &descriptor);
	plain_descriptor(&descriptor, by_vertex, 1);
	scene.one = make_pipeline(NULL, one_input, plain_fragment, &descriptor);
	plain_descriptor(&descriptor, by_instance, 1);
	scene.each = make_pipeline(NULL, one_input, plain_fragment, &descriptor);
	plain_descriptor(&descriptor, unmoving, 1);
	scene.still = make_pipeline(NULL, one_input, plain_fragment, &descriptor);
	plain_descriptor(&descriptor, unread, 1);
	scene.bare = make_pipeline(NULL, no_input, plain_fragment, &descriptor);
	plain_descriptor(&descriptor, by_vertex, 1);
	descriptor.topology = WEBGPU_TOPOLOGY_TRIANGLE_STRIP;
	descriptor.strip_index = WEBGPU_INDEX_UINT16;
	scene.strip = make_pipeline(NULL, one_input, plain_fragment, &descriptor);
	plain_descriptor(&descriptor, NULL, 0);
	memset(&given, 0, sizeof(given));
	given.groups = &scene.writing;
	given.count = 1;
	layout = (struct webgpu_pipeline_layout *)webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
	webgpu_pipeline_layout_create(scene.device, layout, &given);
	scene.grouped = make_pipeline(layout, no_input, group_fragment, &descriptor);
	release_object(&layout->object);
	plain_descriptor(&descriptor, NULL, 0);
	descriptor.targets[0].format = WEBGPU_FORMAT_BGRA8UNORM;
	scene.bgra = make_pipeline(NULL, no_input, plain_fragment, &descriptor);
	plain_descriptor(&descriptor, NULL, 0);
	descriptor.sample_count = 4;
	scene.sampled = make_pipeline(NULL, no_input, plain_fragment, &descriptor);

	/* A depth state that writes the depth, and one that writes the stencil only. */
	plain_descriptor(&descriptor, NULL, 0);
	descriptor.depth.format = WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8;
	descriptor.depth.write_given = 1;
	descriptor.depth.write = 1;
	descriptor.depth.compare = WEBGPU_COMPARE_LESS;
	descriptor.depth.front.compare = WEBGPU_COMPARE_ALWAYS;
	descriptor.depth.back.compare = WEBGPU_COMPARE_ALWAYS;
	descriptor.depth.read_mask = 0xffffffffU;
	descriptor.depth.write_mask = 0xffffffffU;
	scene.deep = make_pipeline(NULL, no_input, plain_fragment, &descriptor);
	descriptor.depth.write = 0;
	descriptor.depth.front.pass = WEBGPU_STENCIL_REPLACE;
	scene.stencil = make_pipeline(NULL, no_input, plain_fragment, &descriptor);
}

/* A command encoder. */
static struct webgpu_encoder *
make_encoder(
	void)
{
	struct webgpu_encoder *encoder;

	encoder = (struct webgpu_encoder *)webgpu_object_make(WEBGPU_KIND_ENCODER);
	if (encoder != NULL)
		webgpu_encoder_create(scene.device, encoder, NULL);

	return encoder;
}

/* A pass into the color target, with the depth target when depth is set, each aspect read-only when read_only is. */
static struct webgpu_render_pass *
begin_pass(
	struct webgpu_encoder *encoder,
	uint64_t max_draws,
	int depth,
	int read_only)
{
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_render_pass *pass;

	memset(&color, 0, sizeof(color));
	color.view = &scene.target->object;
	color.load = WEBGPU_LOAD_LOAD;
	color.store = WEBGPU_STORE_STORE;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.colors = &color;
	descriptor.color_count = 1;
	descriptor.max_draws = max_draws;
	if (depth != 0) {
		descriptor.depth.view = &scene.depth->object;
		descriptor.depth.depth_read_only = (uint8_t)read_only;
		descriptor.depth.stencil_read_only = (uint8_t)read_only;
		if (read_only == 0) {
			descriptor.depth.depth_load = WEBGPU_LOAD_LOAD;
			descriptor.depth.depth_store = WEBGPU_STORE_STORE;
			descriptor.depth.stencil_load = WEBGPU_LOAD_LOAD;
			descriptor.depth.stencil_store = WEBGPU_STORE_STORE;
		}
	}

	pass = (struct webgpu_render_pass *)webgpu_object_make(WEBGPU_KIND_RENDER_PASS);
	if (pass != NULL)
		webgpu_render_pass_begin(encoder, pass, &descriptor, NULL);

	return pass;
}

/* Finishes an encoder into a new command buffer. */
static struct webgpu_commands *
finish_encoder(
	struct webgpu_encoder *encoder)
{
	struct webgpu_commands *commands;

	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	if (commands != NULL)
		webgpu_encoder_finish(encoder, commands, NULL);

	return commands;
}

/* A bundle encoder of the color target's format and a depth format. */
static struct webgpu_bundle_encoder *
make_bundle_encoder(
	uint32_t depth,
	int read_only)
{
	static const uint32_t formats[1] = { WEBGPU_FORMAT_RGBA8UNORM };
	struct webgpu_bundle_descriptor descriptor;
	struct webgpu_bundle_encoder *encoder;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.formats = formats;
	descriptor.format_count = 1;
	descriptor.depth = depth;
	descriptor.samples = 1;
	descriptor.depth_read_only = (uint8_t)read_only;
	descriptor.stencil_read_only = (uint8_t)read_only;
	encoder = (struct webgpu_bundle_encoder *)webgpu_object_make(WEBGPU_KIND_BUNDLE_ENCODER);
	if (encoder != NULL)
		webgpu_bundle_encoder_create(scene.device, encoder, &descriptor, NULL);

	return encoder;
}

/* Finishes a bundle encoder into a new bundle. */
static struct webgpu_bundle *
finish_bundle(
	struct webgpu_bundle_encoder *encoder)
{
	struct webgpu_bundle *bundle;

	bundle = (struct webgpu_bundle *)webgpu_object_make(WEBGPU_KIND_BUNDLE);
	if (bundle != NULL)
		webgpu_bundle_finish(encoder, bundle, NULL);

	return bundle;
}

/* Records a case in a pass and in a bundle, which must both be refused with refusal or both make the same steps. */
static void
run_case(
	const char *label,
	void (*record)(struct webgpu_drawer *),
	const char *refusal)
{
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_bundle_encoder *bundles;
	struct webgpu_bundle *bundle;
	size_t count;
	char text[256];
	int is;

	count = 1;
	if (refusal == NULL)
		count = 0;

	/* In a pass. */
	encoder = make_encoder();
	pass = begin_pass(encoder, 1000, 0, 0);
	record(&pass->drawer);
	webgpu_render_pass_end(pass);
	commands = finish_encoder(encoder);
	is = errors_are(count, refusal);
	snprintf(text, sizeof(text), "draw: %s, in a pass", label);
	test_check(text, is != 0 && (commands->object.invalid != 0) == (refusal != NULL));

	/* In a bundle. */
	bundles = make_bundle_encoder(WEBGPU_FORMAT_NONE, 0);
	record(&bundles->drawer);
	bundle = finish_bundle(bundles);
	is = errors_are(count, refusal);
	snprintf(text, sizeof(text), "draw: %s, in a bundle", label);
	test_check(text, is != 0 && (bundle->object.invalid != 0) == (refusal != NULL));

	/* The same steps. */
	if (refusal == NULL)
		compare_lists(label, commands, bundle);

	release_object(&bundle->object);
	release_object(&bundles->recorder.object);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
}

/* The steps of a bundle are those of the pass between its beginning and its end. */
static void
compare_lists(
	const char *label,
	const struct webgpu_commands *commands,
	const struct webgpu_bundle *bundle)
{
	const struct webgpu_step *left;
	const struct webgpu_step *right;
	char text[256];
	size_t index;
	int same;

	same = commands->steps.steps.count == bundle->steps.steps.count + 2U;
	for (index = 0; same != 0 && index < bundle->steps.steps.count; index++) {
		left = wb_vector_at(&commands->steps.steps, index + 1U);
		right = wb_vector_at(&bundle->steps.steps, index);
		same = memcmp(left, right, sizeof(*left)) == 0;
	}

	snprintf(text, sizeof(text), "draw: %s, the bundle's steps are the pass's", label);
	test_check(text, same);
}

/* setPipeline cases. */
static void
case_draw(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.two);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw_set_vertex_buffer(drawer, 1, scene.large, 64, 1, 64);
	webgpu_draw(drawer, 4, 1, 0, 0);
}

/* A draw before setPipeline. */
static void
case_no_pipeline(
	struct webgpu_drawer *drawer)
{
	webgpu_draw(drawer, 3, 1, 0, 0);
}

/* A pipeline of another color format. */
static void
case_bgra(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.bgra);
}

/* A pipeline of 4 samples. */
static void
case_sampled(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.sampled);
}

/* A pipeline with a depth format. */
static void
case_deep(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.deep);
}

/* A pipeline that is invalid. */
static void
case_broken_pipeline(
	struct webgpu_drawer *drawer)
{
	scene.one->object.invalid = 1;
	webgpu_draw_set_pipeline(drawer, scene.one);
	scene.one->object.invalid = 0;
}

/* setPipeline: usable, and into what the pass has. */
static void
check_pipelines(
	void)
{
	run_case("a draw with two buffers", case_draw, NULL);
	run_case("a draw with no pipeline", case_no_pipeline, "no pipeline is set");
	run_case("a pipeline of another color format", case_bgra, "setPipeline: the pipeline's targets");
	run_case("a pipeline of 4 samples", case_sampled, "setPipeline: the pipeline's targets");
	run_case("a pipeline with a depth format", case_deep, "setPipeline: the pipeline's targets");
	run_case("an invalid pipeline", case_broken_pipeline, "setPipeline: the pipeline is invalid");
}

/* The vertex and index buffer cases. */
static void
case_index_usage(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_index_buffer(drawer, scene.plain, WEBGPU_INDEX_UINT16, 0, 0, 0);
}

/* A uint16 offset that is odd. */
static void
case_index_odd(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT16, 1, 0, 0);
}

/* A uint32 offset that is not a multiple of 4. */
static void
case_index_half(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT32, 2, 0, 0);
}

/* Index parts that end at the end of the buffer. */
static void
case_index_end(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT16, 2, 1, LARGE - 2U);
	webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT32, LARGE, 0, 0);
}

/* An index part 2 bytes past the end. */
static void
case_index_over(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT16, 2, 1, LARGE);
}

/* An index offset past the end. */
static void
case_index_past(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT16, LARGE + 2U, 0, 0);
}

/* The last slot. */
static void
case_slot_last(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 7, scene.large, 0, 0, 0);
}

/* The slot past the last one. */
static void
case_slot_past(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 8, scene.large, 0, 0, 0);
}

/* A vertex offset that is not a multiple of 4. */
static void
case_vertex_odd(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 2, 0, 0);
}

/* Vertex parts that end at the end of the buffer. */
static void
case_vertex_end(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 4, 1, LARGE - 4U);
	webgpu_draw_set_vertex_buffer(drawer, 1, scene.large, LARGE, 0, 0);
}

/* A vertex part 1 byte past the end. */
static void
case_vertex_over(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 4, 1, LARGE - 3U);
}

/* A vertex buffer without the usage. */
static void
case_vertex_usage(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.plain, 0, 0, 0);
}

/* Slots cleared, one of them never set. */
static void
case_vertex_null(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw_set_vertex_buffer(drawer, 0, NULL, 0, 0, 0);
	webgpu_draw_set_vertex_buffer(drawer, 1, NULL, 0, 1, 0);
}

/* A NULL buffer at an offset. */
static void
case_null_offset(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, NULL, 4, 0, 0);
}

/* A NULL buffer of a size. */
static void
case_null_size(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, NULL, 0, 1, 4);
}

/* setIndexBuffer and setVertexBuffer: usage, alignment and range. */
static void
check_buffers(
	void)
{
	run_case("an index buffer without INDEX", case_index_usage, "no INDEX usage");
	run_case("an index offset of 1 for uint16", case_index_odd, "setIndexBuffer: the offset");
	run_case("an index offset of 2 for uint32", case_index_half, "setIndexBuffer: the offset");
	run_case("index parts that end at the buffer's end", case_index_end, NULL);
	run_case("an index part past the end", case_index_over, "setIndexBuffer: the range");
	run_case("an index offset past the end", case_index_past, "setIndexBuffer: the range");
	run_case("slot 7", case_slot_last, NULL);
	run_case("slot 8", case_slot_past, "maxVertexBuffers");
	run_case("a vertex offset of 2", case_vertex_odd, "multiple of 4");
	run_case("vertex parts that end at the buffer's end", case_vertex_end, NULL);
	run_case("a vertex part 1 byte past the end", case_vertex_over, "setVertexBuffer: the range");
	run_case("a vertex buffer without VERTEX", case_vertex_usage, "no VERTEX usage");
	run_case("clearing slots", case_vertex_null, NULL);
	run_case("a NULL buffer at offset 4", case_null_offset, "setVertexBuffer: the range");
	run_case("a NULL buffer of size 4", case_null_size, "setVertexBuffer: the range");
}

/* What a draw needs. */
static void
case_slot_missing(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.two);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw(drawer, 1, 1, 0, 0);
}

/* A draw with the group it needs not set. */
static void
case_group_missing(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.grouped);
	webgpu_draw(drawer, 3, 1, 0, 0);
}

/* Two groups and eight slots, one more than the limit. */
static void
case_shared_limit(
	struct webgpu_drawer *drawer)
{
	scene.device->limits.max_bind_groups_plus_vertex_buffers = 9;
	webgpu_draw_set_pipeline(drawer, scene.one);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw_set_vertex_buffer(drawer, 7, scene.large, 0, 0, 0);
	webgpu_draw_set_bind_group(drawer, 1, scene.moved, &zero_offset, 1);
	webgpu_draw(drawer, 1, 1, 0, 0);
	scene.device->limits.max_bind_groups_plus_vertex_buffers = 24;
}

/* Two groups and eight slots, the limit. */
static void
case_shared_fits(
	struct webgpu_drawer *drawer)
{
	scene.device->limits.max_bind_groups_plus_vertex_buffers = 10;
	webgpu_draw_set_pipeline(drawer, scene.one);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw_set_vertex_buffer(drawer, 7, scene.large, 0, 0, 0);
	webgpu_draw_set_bind_group(drawer, 1, scene.moved, &zero_offset, 1);
	webgpu_draw(drawer, 1, 1, 0, 0);
	scene.device->limits.max_bind_groups_plus_vertex_buffers = 24;
}

/* A draw needs a pipeline, its groups, its slots and room in the shared limit. */
static void
check_draws(
	void)
{
	run_case("a slot with no buffer", case_slot_missing, "no vertex buffer is set in slot 1");
	run_case("a group not set", case_group_missing, "bind group 0 is not set");
	run_case("groups and slots past the shared limit", case_shared_limit, "maxBindGroupsPlusVertexBuffers");
	run_case("groups and slots at the shared limit", case_shared_fits, NULL);
}

/* A direct draw of one slot's part of a size, from the row of the table that is run. */
static void
case_fit(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, *fitting->pipeline);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 1, fitting->size);
	webgpu_draw(drawer, fitting->vertices, fitting->instances, fitting->first_vertex, fitting->first_instance);
}

/* The formula of a direct draw at its borders. */
static void
check_formula(
	void)
{
	static const struct fit_row rows[] = {
		{ "4 vertices in 64 bytes", &scene.one, 64, 4, 1, 0, 0, 0 },
		{ "4 vertices in 63 bytes", &scene.one, 63, 4, 1, 0, 0, 1 },
		{ "3 vertices from 1", &scene.one, 64, 3, 1, 1, 0, 0 },
		{ "3 vertices from 2", &scene.one, 64, 3, 1, 2, 0, 1 },
		{ "no vertex in an empty part", &scene.one, 0, 0, 1, 0, 0, 0 },
		{ "no vertex from 5", &scene.one, 64, 0, 1, 5, 0, 1 },
		{ "no instance, whose vertices are still checked", &scene.one, 16, 4, 0, 0, 0, 1 },
		{ "2^32 - 1 vertices from 2^32 - 1", &scene.one, LARGE, UINT32_MAX, 1, UINT32_MAX, 0, 1 },
		{ "4 instances in 64 bytes", &scene.each, 64, 100, 4, 0, 0, 0 },
		{ "4 instances from 1", &scene.each, 64, 100, 4, 0, 1, 1 },
		{ "2^32 - 1 instances from 2^32 - 1", &scene.each, LARGE, 1, UINT32_MAX, 0, UINT32_MAX, 1 },
		{ "a stride of 0", &scene.still, 16, UINT32_MAX, 1, UINT32_MAX, 0, 0 },
		{ "a stride of 0 in 15 bytes", &scene.still, 15, 1, 1, 0, 0, 1 },
		{ "no attribute, 4 strides of 16 in 48 bytes", &scene.bare, 48, 4, 1, 0, 0, 0 },
		{ "no attribute, 5 strides of 16 in 48 bytes", &scene.bare, 48, 5, 1, 0, 0, 1 },
		{ "no attribute in an empty part", &scene.bare, 0, 1, 1, 0, 0, 0 }
	};
	size_t index;

	/* Each row, refused when it says so. */
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		fitting = &rows[index];
		run_case(fitting->label, case_fit, fitting->over != 0 ? "too small for the draw" : NULL);
	}
}

/* An indexed draw of one slot with an index part of 12 bytes, from the row of the table that is run. */
static void
case_indexed(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, *indexing->pipeline);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 1, 0);
	webgpu_draw_set_index_buffer(drawer, scene.large, indexing->format, 0, 1, 12);
	webgpu_draw_indexed(drawer, indexing->count, 1, indexing->first, -1, 0);
}

/* drawIndexed before setIndexBuffer. */
static void
case_indexed_none(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.one);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw_indexed(drawer, 0, 1, 0, 0, 0);
}

/* An indexed draw whose instance slot is too small. */
static void
case_indexed_instances(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.each);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 1, 64);
	webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT16, 0, 0, 0);
	webgpu_draw_indexed(drawer, 3, 5, 0, 0, 0);
}

/* drawIndexed: the indices, the strip format, and the instance slots only. */
static void
check_indexed(
	void)
{
	static const struct indexed_row rows[] = {
		{ "6 uint16 indices in 12 bytes, with an empty vertex part", &scene.one, WEBGPU_INDEX_UINT16, 6, 0, NULL },
		{ "7 uint16 indices in 12 bytes", &scene.one, WEBGPU_INDEX_UINT16, 7, 0, "past the index buffer's part" },
		{ "5 indices from 1", &scene.one, WEBGPU_INDEX_UINT16, 5, 1, NULL },
		{ "5 indices from 2", &scene.one, WEBGPU_INDEX_UINT16, 5, 2, "past the index buffer's part" },
		{ "3 uint32 indices in 12 bytes", &scene.one, WEBGPU_INDEX_UINT32, 3, 0, NULL },
		{ "4 uint32 indices in 12 bytes", &scene.one, WEBGPU_INDEX_UINT32, 4, 0, "past the index buffer's part" },
		{ "2^32 - 1 indices from 2^32 - 1", &scene.one, WEBGPU_INDEX_UINT32, UINT32_MAX, UINT32_MAX, "past the index buffer's part" },
		{ "a strip with its format", &scene.strip, WEBGPU_INDEX_UINT16, 3, 0, NULL },
		{ "a strip with another format", &scene.strip, WEBGPU_INDEX_UINT32, 3, 0, "stripIndexFormat" }
	};
	size_t index;

	/* Each row of the table. */
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		indexing = &rows[index];
		run_case(indexing->label, case_indexed, indexing->refusal);
	}

	/* Without an index buffer, and the instance slots. */
	run_case("drawIndexed with no index buffer", case_indexed_none, "no index buffer is set");
	run_case("5 instances in 64 bytes, indexed", case_indexed_instances, "too small for the draw");
}

/* An indirect draw, indexed or not, of one slot, from the row of the table that is run. */
static void
case_indirect(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.one);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	if (reading->indexed != 0) {
		webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT16, 0, 0, 0);
		webgpu_draw_indexed_indirect(drawer, *reading->buffer, reading->offset);
	} else {
		webgpu_draw_indirect(drawer, *reading->buffer, reading->offset);
	}
}

/* An indirect buffer without the usage. */
static void
case_indirect_usage(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.one);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw_indirect(drawer, scene.plain, 0);
}

/* drawIndexedIndirect before setIndexBuffer. */
static void
case_indirect_no_index(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.one);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw_indexed_indirect(drawer, scene.large, 0);
}

/* Counts read from a buffer that a group set writes. */
static void
case_indirect_written(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_bind_group(drawer, 0, scene.written, NULL, 0);
	webgpu_draw_set_pipeline(drawer, scene.grouped);
	webgpu_draw_indirect(drawer, scene.storage, 0);
}

/* The indirect draws: usage, room, alignment, and the buffer in the scope. */
static void
check_indirect(
	void)
{
	static const struct indirect_row rows[] = {
		{ "an indirect draw at the end", &scene.counts, 16, 0, NULL },
		{ "an indirect draw past the end", &scene.counts, 20, 0, "end past the buffer" },
		{ "an indirect offset of 2", &scene.counts, 2, 0, "multiple of 4" },
		{ "an indirect buffer of 12 bytes", &scene.few, 0, 0, "end past the buffer" },
		{ "an indexed indirect draw at the end", &scene.counts, 12, 1, NULL },
		{ "an indexed indirect draw past the end", &scene.counts, 16, 1, "end past the buffer" }
	};
	size_t index;

	/* Each row of the table. */
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		reading = &rows[index];
		run_case(reading->label, case_indirect, reading->refusal);
	}

	/* The usage, the index buffer and the scope. */
	run_case("an indirect buffer without INDIRECT", case_indirect_usage, "no INDIRECT usage");
	run_case("an indexed indirect draw with no index buffer", case_indirect_no_index, "no index buffer is set");
	run_case("counts from a buffer a group writes", case_indirect_written, "used in two ways");
}

/* State set again, and draws of nothing. */
static void
case_repeated(
	struct webgpu_drawer *drawer)
{
	const uint32_t first[1] = { 0 };
	const uint32_t second[1] = { 256 };
	uint32_t turn;

	for (turn = 0; turn < 2U; turn++) {
		webgpu_draw_set_pipeline(drawer, scene.one);
		webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
		webgpu_draw_set_index_buffer(drawer, scene.large, WEBGPU_INDEX_UINT16, 0, 0, 0);
		webgpu_draw_set_bind_group(drawer, 0, scene.moved, first, 1);
		webgpu_draw_set_bind_group(drawer, 1, NULL, NULL, 0);
	}

	/* Another offset is recorded again, and the draws of nothing are not. */
	webgpu_draw_set_bind_group(drawer, 0, scene.moved, second, 1);
	webgpu_draw(drawer, 0, 1, 0, 0);
	webgpu_draw(drawer, 3, 0, 0, 0);
	webgpu_draw_indexed(drawer, 0, 1, 0, 0, 0);
	webgpu_draw_indexed(drawer, 3, 0, 0, 0, 0);
}

/* A state command that changes nothing records no step, nor does a draw of nothing. */
static void
check_steps(
	void)
{
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	const struct webgpu_step *step;
	const uint32_t *offset;

	run_case("state set again", case_repeated, NULL);

	/* The pipeline, the vertex buffer, the index buffer, the group, and the group at its new offset. */
	encoder = make_bundle_encoder(WEBGPU_FORMAT_NONE, 0);
	case_repeated(&encoder->drawer);
	bundle = finish_bundle(encoder);
	test_check("draw: five steps of the state set again", bundle->steps.steps.count == 5U);
	step = wb_vector_at(&bundle->steps.steps, 4);
	offset = NULL;
	if (step->kind == WEBGPU_STEP_SET_GROUP && step->u.group.count == 1U)
		offset = wb_vector_at(&bundle->steps.words, step->u.group.offsets);
	test_check("draw: the new offset is the step's", offset != NULL && *offset == 256U);
	test_check("draw: draws of nothing count", bundle->draws == 4U);
	test_check("draw: no error", errors_are(0, NULL) != 0);
	release_object(&bundle->object);
	release_object(&encoder->recorder.object);
}

/* A pass of count draws with a limit, ended and finished. */
static void
expect_draws(
	const char *label,
	uint64_t most,
	uint32_t count,
	const char *refusal)
{
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	uint32_t index;
	int is;

	encoder = make_encoder();
	pass = begin_pass(encoder, most, 0, 0);
	webgpu_draw_set_pipeline(&pass->drawer, scene.one);
	webgpu_draw_set_vertex_buffer(&pass->drawer, 0, scene.large, 0, 0, 0);
	for (index = 0; index < count; index++)
		webgpu_draw(&pass->drawer, index, 1, 0, 0);

	webgpu_render_pass_end(pass);
	commands = finish_encoder(encoder);
	is = errors_are(refusal == NULL ? 0 : 1, refusal);
	test_check(label, is != 0);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
}

/* A pipeline set in a pass with a depth target. */
static void
expect_depth(
	const char *label,
	struct webgpu_render_pipeline *pipeline,
	int read_only,
	const char *refusal)
{
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	int is;

	encoder = make_encoder();
	pass = begin_pass(encoder, 1000, 1, read_only);
	webgpu_draw_set_pipeline(&pass->drawer, pipeline);
	webgpu_draw(&pass->drawer, 3, 1, 0, 0);
	webgpu_render_pass_end(pass);
	commands = finish_encoder(encoder);
	is = errors_are(refusal == NULL ? 0 : 1, refusal);
	test_check(label, is != 0);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
}

/* The rules of a pass alone: maxDrawCount and the read-only aspects. */
static void
check_pass_rules(
	void)
{
	expect_draws("draw: 2 draws of at most 2", 2, 2, NULL);
	expect_draws("draw: 3 draws of at most 2", 2, 3, "maxDrawCount");
	expect_depth("draw: a depth write", scene.deep, 0, NULL);
	expect_depth("draw: a depth write of a read-only depth", scene.deep, 1, "writes the depth");
	expect_depth("draw: a stencil write of a read-only stencil", scene.stencil, 1, "writes the stencil");
}

/* createRenderBundleEncoder of a layout, finished at once. */
static void
expect_layout(
	const char *label,
	const uint32_t *formats,
	uint32_t count,
	uint32_t depth,
	const char *refusal)
{
	struct webgpu_bundle_descriptor descriptor;
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	int is;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.formats = formats;
	descriptor.format_count = count;
	descriptor.depth = depth;
	descriptor.samples = 1;
	encoder = (struct webgpu_bundle_encoder *)webgpu_object_make(WEBGPU_KIND_BUNDLE_ENCODER);
	webgpu_bundle_encoder_create(scene.device, encoder, &descriptor, "bundle");
	if (refusal == NULL) {
		is = errors_are(0, NULL);
		test_check(label, is != 0 && encoder->recorder.object.invalid == 0);
	} else {
		is = errors_are(1, refusal);
		test_check(label, is != 0 && encoder->recorder.object.invalid != 0);
	}

	/* A refused encoder's finish is refused too. */
	bundle = finish_bundle(encoder);
	is = errors_are(refusal == NULL ? 0 : 1, NULL);
	test_check(label, is != 0 && (bundle->object.invalid != 0) == (refusal != NULL));
	release_object(&bundle->object);
	release_object(&encoder->recorder.object);
}

/* The rules of createRenderBundleEncoder. */
static void
check_bundle_encoder(
	void)
{
	static const uint32_t nine[9] = { WEBGPU_FORMAT_R8UNORM };
	static const uint32_t depth_as_color[1] = { WEBGPU_FORMAT_DEPTH24PLUS };
	static const uint32_t unrenderable[1] = { WEBGPU_FORMAT_RG11B10UFLOAT };
	static const uint32_t wide[3] = { WEBGPU_FORMAT_RGBA32FLOAT, WEBGPU_FORMAT_RGBA32FLOAT, WEBGPU_FORMAT_RGBA32FLOAT };
	static const uint32_t gap[3] = { WEBGPU_FORMAT_NONE, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_FORMAT_NONE };
	static const uint32_t nulls[2] = { WEBGPU_FORMAT_NONE, WEBGPU_FORMAT_NONE };
	struct webgpu_bundle_descriptor descriptor;
	struct webgpu_bundle_encoder *encoder;

	expect_layout("draw: nine color formats", nine, 9, WEBGPU_FORMAT_NONE, "maxColorAttachments");
	expect_layout("draw: a depth format as color", depth_as_color, 1, WEBGPU_FORMAT_NONE, "cannot be drawn into");
	expect_layout("draw: a format that is not renderable", unrenderable, 1, WEBGPU_FORMAT_NONE, "cannot be drawn into");
	expect_layout("draw: 48 bytes a sample", wide, 3, WEBGPU_FORMAT_NONE, "maxColorAttachmentBytesPerSample");
	expect_layout("draw: a color format as depthStencilFormat", gap, 2, WEBGPU_FORMAT_RGBA8UNORM, "not a depth or stencil format");
	expect_layout("draw: no format at all", NULL, 0, WEBGPU_FORMAT_NONE, "no attachment");
	expect_layout("draw: null formats only", nulls, 2, WEBGPU_FORMAT_NONE, "no attachment");
	expect_layout("draw: a depth format only", NULL, 0, WEBGPU_FORMAT_DEPTH32FLOAT, NULL);

	/* The nulls at the end are not part of the layout. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.formats = gap;
	descriptor.format_count = 3;
	descriptor.samples = 1;
	encoder = (struct webgpu_bundle_encoder *)webgpu_object_make(WEBGPU_KIND_BUNDLE_ENCODER);
	webgpu_bundle_encoder_create(scene.device, encoder, &descriptor, NULL);
	test_check("draw: the last null is dropped", encoder->targets.count == 2U && encoder->targets.formats[0] == WEBGPU_FORMAT_NONE && errors_are(0, NULL) != 0);
	release_object(&encoder->recorder.object);
}

/* finish of a bundle encoder: the debug groups, a second finish and commands after it. */
static void
check_bundle_finish(
	void)
{
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	struct webgpu_bundle *second;
	int is;

	encoder = make_bundle_encoder(WEBGPU_FORMAT_NONE, 0);
	webgpu_recorder_push_group(&encoder->recorder);
	bundle = finish_bundle(encoder);
	is = errors_are(1, "debug group");
	test_check("draw: finish with an open debug group", is != 0 && bundle->object.invalid != 0);

	second = finish_bundle(encoder);
	is = errors_are(1, "ended already");
	test_check("draw: finish twice", is != 0 && second->object.invalid != 0);

	webgpu_draw(&encoder->drawer, 3, 1, 0, 0);
	is = errors_are(1, "after the end");
	test_check("draw: a draw after finish", is != 0);
	release_object(&second->object);
	release_object(&bundle->object);
	release_object(&encoder->recorder.object);
}

/* A bundle that sets the pipeline of one slot and draws count times. */
static struct webgpu_bundle *
drawing_bundle(
	uint32_t count,
	uint32_t depth,
	int read_only)
{
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	uint32_t index;

	encoder = make_bundle_encoder(depth, read_only);
	if (depth == WEBGPU_FORMAT_NONE) {
		webgpu_draw_set_pipeline(&encoder->drawer, scene.one);
		webgpu_draw_set_vertex_buffer(&encoder->drawer, 0, scene.large, 0, 0, 0);
		for (index = 0; index < count; index++)
			webgpu_draw(&encoder->drawer, 3, 1, 0, 0);
	}

	bundle = finish_bundle(encoder);
	release_object(&encoder->recorder.object);
	return bundle;
}

/* A pass that executes bundles, draws when then is set, and ends. */
static void
expect_execute(
	const char *label,
	struct webgpu_bundle *const *bundles,
	uint32_t count,
	uint64_t most,
	int depth,
	int read_only,
	void (*then)(struct webgpu_drawer *),
	const char *refusal)
{
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	int is;

	encoder = make_encoder();
	pass = begin_pass(encoder, most, depth, read_only);
	if (depth == 0) {
		webgpu_draw_set_pipeline(&pass->drawer, scene.one);
		webgpu_draw_set_vertex_buffer(&pass->drawer, 0, scene.large, 0, 0, 0);
	}

	webgpu_render_pass_execute_bundles(pass, bundles, count);
	if (then != NULL)
		then(&pass->drawer);

	webgpu_render_pass_end(pass);
	commands = finish_encoder(encoder);
	is = errors_are(refusal == NULL ? 0 : 1, refusal);
	test_check(label, is != 0);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
}

/* A draw with nothing set after executeBundles. */
static void
then_draw(
	struct webgpu_drawer *drawer)
{
	webgpu_draw(drawer, 3, 1, 0, 0);
}

/* The state set again and a draw. */
static void
then_again(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_pipeline(drawer, scene.one);
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.large, 0, 0, 0);
	webgpu_draw(drawer, 3, 1, 0, 0);
}

/* The storage buffer read as vertices. */
static void
then_read_storage(
	struct webgpu_drawer *drawer)
{
	webgpu_draw_set_vertex_buffer(drawer, 0, scene.storage, 0, 0, 0);
}

/* executeBundles: the layout, the read-only aspects, the draws, the scope and the state cleared. */
static void
check_execute(
	void)
{
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *two_draws;
	struct webgpu_bundle *writing;
	struct webgpu_bundle *broken;
	struct webgpu_bundle *depth_read;
	struct webgpu_bundle *depth_write;
	struct webgpu_bundle *twice[2];
	struct webgpu_encoder *plain;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	const struct webgpu_step *step;

	two_draws = drawing_bundle(2, WEBGPU_FORMAT_NONE, 0);
	depth_read = drawing_bundle(0, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 1);
	depth_write = drawing_bundle(0, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 0);
	encoder = make_bundle_encoder(WEBGPU_FORMAT_NONE, 0);
	webgpu_draw_set_bind_group(&encoder->drawer, 0, scene.written, NULL, 0);
	writing = finish_bundle(encoder);
	release_object(&encoder->recorder.object);
	broken = (struct webgpu_bundle *)webgpu_object_make(WEBGPU_KIND_BUNDLE);
	encoder = make_bundle_encoder(WEBGPU_FORMAT_NONE, 0);
	webgpu_recorder_push_group(&encoder->recorder);
	webgpu_bundle_finish(encoder, broken, NULL);
	release_object(&encoder->recorder.object);
	test_check("draw: the broken bundle", errors_are(1, "debug group") != 0);

	expect_execute("draw: an invalid bundle", &broken, 1, 100, 0, 0, NULL, "a bundle is invalid");
	expect_execute("draw: a bundle of another depth format", &depth_read, 1, 100, 0, 0, NULL, "formats and sample count");
	expect_execute("draw: a read-only bundle in a read-only pass", &depth_read, 1, 100, 1, 1, NULL, NULL);
	expect_execute("draw: a writing bundle in a read-only pass", &depth_write, 1, 100, 1, 1, NULL, "read-only and a bundle's is not");
	expect_execute("draw: a read-only bundle in a writing pass", &depth_read, 1, 100, 1, 0, NULL, NULL);
	expect_execute("draw: a bundle's draws count", &two_draws, 1, 2, 0, 0, NULL, NULL);
	twice[0] = two_draws;
	twice[1] = two_draws;
	expect_execute("draw: the draws of two executions count", twice, 2, 3, 0, 0, NULL, "maxDrawCount");
	expect_execute("draw: a draw after executeBundles", &two_draws, 1, 100, 0, 0, then_draw, "no pipeline is set");
	expect_execute("draw: a draw after no bundle", NULL, 0, 100, 0, 0, then_draw, "no pipeline is set");
	expect_execute("draw: state set again after executeBundles", &two_draws, 1, 3, 0, 0, then_again, NULL);
	twice[0] = writing;
	twice[1] = writing;
	expect_execute("draw: a writable storage buffer executed twice", twice, 2, 100, 0, 0, NULL, NULL);
	expect_execute("draw: a bundle's write and the pass's read", &writing, 1, 100, 0, 0, then_read_storage, "used in two ways");

	/* The step names the bundle. */
	plain = make_encoder();
	pass = begin_pass(plain, 100, 0, 0);
	webgpu_render_pass_execute_bundles(pass, &two_draws, 1);
	webgpu_render_pass_end(pass);
	commands = finish_encoder(plain);
	step = NULL;
	if (commands->steps.steps.count == 3U)
		step = wb_vector_at(&commands->steps.steps, 1);
	test_check("draw: the step of executeBundles", step != NULL && step->kind == WEBGPU_STEP_EXECUTE_BUNDLE && step->u.bundle == two_draws && errors_are(0, NULL) != 0);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&plain->recorder.object);
	release_object(&two_draws->object);
	release_object(&writing->object);
	release_object(&broken->object);
	release_object(&depth_read->object);
	release_object(&depth_write->object);
}

/* A submit of a pass that executes a bundle whose handles the page has dropped. */
static void
check_submit(
	void)
{
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	struct webgpu_buffer *buffer;
	struct webgpu_encoder *plain;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_commands *list[1];
	uint32_t turn;
	int is;

	for (turn = 0; turn < 2U; turn++) {
		buffer = make_buffer(scene.device, 64, WEBGPU_BUFFER_VERTEX);
		encoder = make_bundle_encoder(WEBGPU_FORMAT_NONE, 0);
		webgpu_draw_set_pipeline(&encoder->drawer, scene.one);
		webgpu_draw_set_vertex_buffer(&encoder->drawer, 0, buffer, 0, 0, 0);
		webgpu_draw(&encoder->drawer, 3, 1, 0, 0);
		bundle = finish_bundle(encoder);
		release_object(&encoder->recorder.object);

		plain = make_encoder();
		pass = begin_pass(plain, 100, 0, 0);
		webgpu_render_pass_execute_bundles(pass, &bundle, 1);
		webgpu_render_pass_end(pass);
		commands = finish_encoder(plain);
		release_object(&pass->recorder.object);
		release_object(&plain->recorder.object);
		release_object(&bundle->object);

		/* The second time the buffer is destroyed, which the bundle's list shows to submit. */
		if (turn != 0)
			webgpu_buffer_destroy(buffer);
		release_object(&buffer->object);
		list[0] = commands;
		webgpu_queue_submit(scene.device, list, 1);
		if (turn == 0) {
			is = errors_are(0, NULL);
			test_check("draw: a submit of a bundle the page dropped", is != 0);
		} else {
			is = errors_are(1, "destroyed");
			test_check("draw: a submit of a bundle with a destroyed buffer", is != 0);
		}

		release_object(&commands->object);
	}
}

/* The same commands through the stream. */
static void
check_stream(
	void)
{
	static const uint32_t formats[1] = { WEBGPU_FORMAT_RGBA8UNORM };
	static const uint32_t offsets[1] = { 256 };
	struct webgpu_client client;
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	struct webgpu_bundle *bundles[1];
	struct webgpu_encoder *plain;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_command_bundle_encoder make;
	struct webgpu_command_render_pipeline_set pipeline;
	struct webgpu_command_vertex_buffer vertex;
	struct webgpu_command_index_buffer index;
	struct webgpu_command_render_group group;
	struct webgpu_command_render_immediates immediates;
	struct webgpu_command_draw draw;
	struct webgpu_command_draw_indirect indirect_draw;
	struct webgpu_command_bundle_finish finished;
	struct webgpu_command_execute_bundles execute;
	struct webgpu_command_render_name name;
	struct webgpu_tail tail;

	open_scene();
	encoder = (struct webgpu_bundle_encoder *)webgpu_object_make(WEBGPU_KIND_BUNDLE_ENCODER);
	bundle = (struct webgpu_bundle *)webgpu_object_make(WEBGPU_KIND_BUNDLE);
	webgpu_client_init(&client, stream_flush, &on);

	memset(&make, 0, sizeof(make));
	make.device = scene.device;
	make.encoder = encoder;
	make.descriptor.format_count = 1;
	make.descriptor.samples = 1;
	tail.bytes = formats;
	tail.size = sizeof(formats);
	tail.place = (uint32_t)(offsetof(struct webgpu_command_bundle_encoder, descriptor) + offsetof(struct webgpu_bundle_descriptor, formats));
	webgpu_client_put(&client, WEBGPU_OP_BUNDLE_ENCODER, &make, sizeof(make), &tail, 1);
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.recorder = &encoder->recorder;
	pipeline.pipeline = scene.one;
	webgpu_client_put(&client, WEBGPU_OP_SET_RENDER_PIPELINE, &pipeline, sizeof(pipeline), NULL, 0);
	memset(&vertex, 0, sizeof(vertex));
	vertex.recorder = &encoder->recorder;
	vertex.buffer = scene.large;
	webgpu_client_put(&client, WEBGPU_OP_SET_VERTEX_BUFFER, &vertex, sizeof(vertex), NULL, 0);
	memset(&index, 0, sizeof(index));
	index.recorder = &encoder->recorder;
	index.buffer = scene.large;
	index.format = WEBGPU_INDEX_UINT32;
	webgpu_client_put(&client, WEBGPU_OP_SET_INDEX_BUFFER, &index, sizeof(index), NULL, 0);
	memset(&group, 0, sizeof(group));
	group.recorder = &encoder->recorder;
	group.group = scene.moved;
	group.count = 1;
	tail.bytes = offsets;
	tail.size = sizeof(offsets);
	tail.place = (uint32_t)offsetof(struct webgpu_command_render_group, offsets);
	webgpu_client_put(&client, WEBGPU_OP_SET_RENDER_GROUP, &group, sizeof(group), &tail, 1);
	memset(&immediates, 0, sizeof(immediates));
	immediates.recorder = &encoder->recorder;
	immediates.size = 4;
	webgpu_client_put(&client, WEBGPU_OP_SET_RENDER_IMMEDIATES, &immediates, sizeof(immediates), NULL, 0);
	memset(&draw, 0, sizeof(draw));
	draw.recorder = &encoder->recorder;
	draw.count = 3;
	draw.instances = 1;
	webgpu_client_put(&client, WEBGPU_OP_DRAW, &draw, sizeof(draw), NULL, 0);
	webgpu_client_put(&client, WEBGPU_OP_DRAW_INDEXED, &draw, sizeof(draw), NULL, 0);
	memset(&indirect_draw, 0, sizeof(indirect_draw));
	indirect_draw.recorder = &encoder->recorder;
	indirect_draw.buffer = scene.large;
	webgpu_client_put(&client, WEBGPU_OP_DRAW_INDIRECT, &indirect_draw, sizeof(indirect_draw), NULL, 0);
	webgpu_client_put(&client, WEBGPU_OP_DRAW_INDEXED_INDIRECT, &indirect_draw, sizeof(indirect_draw), NULL, 0);
	memset(&finished, 0, sizeof(finished));
	finished.encoder = encoder;
	finished.bundle = bundle;
	webgpu_client_put(&client, WEBGPU_OP_BUNDLE_FINISH, &finished, sizeof(finished), NULL, 0);
	webgpu_client_flush(&client);

	/* The pipeline, the two buffers, the group, and the four draws. */
	test_check("draw: the stream recorded the bundle", errors_are(0, NULL) != 0 && bundle->object.invalid == 0 && bundle->steps.steps.count == 8U && bundle->draws == 4U);

	plain = make_encoder();
	pass = begin_pass(plain, 100, 0, 0);
	bundles[0] = bundle;
	memset(&execute, 0, sizeof(execute));
	execute.pass = pass;
	execute.count = 1;
	tail.bytes = bundles;
	tail.size = sizeof(bundles);
	tail.place = (uint32_t)offsetof(struct webgpu_command_execute_bundles, bundles);
	webgpu_client_put(&client, WEBGPU_OP_EXECUTE_BUNDLES, &execute, sizeof(execute), &tail, 1);
	bundles[0] = NULL;
	memset(&name, 0, sizeof(name));
	name.pass = pass;
	webgpu_client_put(&client, WEBGPU_OP_RENDER_END, &name, sizeof(name), NULL, 0);
	webgpu_client_flush(&client);
	commands = finish_encoder(plain);
	test_check("draw: the stream executed the bundle", errors_are(0, NULL) != 0 && commands->steps.steps.count == 3U && commands->object.invalid == 0);

	webgpu_client_finish(&client);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&plain->recorder.object);
	release_object(&bundle->object);
	release_object(&encoder->recorder.object);
	close_scene();
}

/* Fails each allocation in turn through a bundle and a pass; nothing may leak or crash. */
static void
check_memory(
	void)
{
	long countdown;
	int pending;

	open_scene();
	pending = 0;
	for (countdown = 1; countdown < SWEEP_MOST && pending == 0; countdown++) {
		test_allocation_fail(countdown);
		run_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_forget_replies(&on);
	}

	test_check("draw: every allocation of a bundle and a pass failed once", pending != 0);
	close_scene();
}

/* A bundle of every command, executed in a pass, submitted. */
static void
run_scenario(
	void)
{
	static const uint32_t offsets[1] = { 256 };
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	struct webgpu_encoder *plain;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_commands *list[1];

	encoder = make_bundle_encoder(WEBGPU_FORMAT_NONE, 0);
	bundle = NULL;
	if (encoder != NULL) {
		webgpu_draw_set_pipeline(&encoder->drawer, scene.one);
		webgpu_draw_set_vertex_buffer(&encoder->drawer, 0, scene.large, 0, 0, 0);
		webgpu_draw_set_index_buffer(&encoder->drawer, scene.large, WEBGPU_INDEX_UINT16, 0, 0, 0);
		webgpu_draw_set_bind_group(&encoder->drawer, 0, scene.moved, offsets, 1);
		webgpu_draw(&encoder->drawer, 3, 1, 0, 0);
		webgpu_draw_indexed(&encoder->drawer, 3, 1, 0, 0, 0);
		webgpu_draw_indirect(&encoder->drawer, scene.large, 0);
		bundle = finish_bundle(encoder);
	}

	plain = make_encoder();
	pass = NULL;
	commands = NULL;
	if (plain != NULL && bundle != NULL) {
		pass = begin_pass(plain, 100, 0, 0);
		if (pass != NULL) {
			webgpu_render_pass_execute_bundles(pass, &bundle, 1);
			webgpu_draw_set_pipeline(&pass->drawer, scene.one);
			webgpu_draw_set_vertex_buffer(&pass->drawer, 0, scene.large, 0, 0, 0);
			webgpu_draw_set_bind_group(&pass->drawer, 0, scene.written, NULL, 0);
			webgpu_draw(&pass->drawer, 3, 1, 0, 0);
			webgpu_render_pass_end(pass);
		}

		commands = finish_encoder(plain);
		if (commands != NULL) {
			list[0] = commands;
			webgpu_queue_submit(scene.device, list, 1);
		}
	}

	release_object(commands != NULL ? &commands->object : NULL);
	release_object(pass != NULL ? &pass->recorder.object : NULL);
	release_object(plain != NULL ? &plain->recorder.object : NULL);
	release_object(bundle != NULL ? &bundle->object : NULL);
	release_object(encoder != NULL ? &encoder->recorder.object : NULL);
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
