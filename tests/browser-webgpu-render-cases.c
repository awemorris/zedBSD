/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of WebGPU's render pipelines (libbrowser/webgpu:
 * createRenderPipeline and its Async form: the primitives and multisampling,
 * the attachments, what the fragment stage writes, the values passed between
 * the stages, the layout, writesDepth and writesStencil, the page's side), run
 * on the backend that touches no GPU.  The vertex buffers, the targets and the
 * depth state are checked part by part in browser-webgpu-vertex-cases.c.  The
 * expected answers are written by hand from the rules of WebGPU and WGSL.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/client.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "webgpu/pipeline.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The token of the device of the checks. */
#define RENDER_TOKEN	25U

/* The room of a generated shader. */
#define SOURCE_ROOM	4096U

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	3000

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture on;

/* The plain shaders: a position, and one color. */
static const char plain_vertex[] = "@vertex fn main() -> @builtin(position) vec4f { return vec4f(); }";
static const char plain_fragment[] = "@fragment fn main() -> @location(0) vec4f { return vec4f(); }";

static struct webgpu_device *open_device(int compatibility);
static void close_device(struct webgpu_device *device);
static struct webgpu_module *make_module(struct webgpu_device *device, const char *source);
static struct webgpu_group_layout *make_group(struct webgpu_device *device, const struct webgpu_layout_entry *entries, uint32_t count);
static struct webgpu_pipeline_layout *make_layout(struct webgpu_device *device, struct webgpu_group_layout *group);
static struct webgpu_render_pipeline *make_pipeline(struct webgpu_device *device, struct webgpu_pipeline_layout *layout, struct webgpu_module *vertex, struct webgpu_module *fragment, struct webgpu_render_descriptor *descriptor, uint64_t promise);
static void release_object(struct webgpu_object *object);
static const struct webgpu_reply *last_reply(void);
static void plain(struct webgpu_render_descriptor *descriptor);
static void plain_depth(struct webgpu_render_descriptor *descriptor, uint32_t format);
static void expect_render(const char *label, struct webgpu_device *device, struct webgpu_pipeline_layout *layout, const char *vertex, const char *fragment, struct webgpu_render_descriptor *descriptor, const char *refusal);
static void expect_between(const char *label, struct webgpu_device *device, const char *vertex, const char *fragment, uint32_t topology, const char *refusal);
static void outputs_of(char *source, size_t room, uint32_t count, uint32_t first_location);
static void inputs_of(char *source, size_t room, uint32_t count, const char *builtins);
static void check_attachments(void);
static void check_state(void);
static void check_coverage(void);
static void check_outputs(void);
static void check_between_counts(void);
static void check_between_matches(void);
static void check_compat_between(void);
static void check_layouts(void);
static void check_requirements(void);
static void check_writes(void);
static void check_kept(void);
static void check_form(void);
static void check_async(void);
static void check_client(void);
static void check_memory(void);
static void client_flush(void *context, struct webgpu_chunk *chunks, int failed);

/*
 * Runs the checks of the render pipelines.
 */
void
test_render_cases(
	void)
{
	/* Each rule in turn. */
	check_attachments();
	check_state();
	check_coverage();
	check_outputs();
	check_between_counts();
	check_between_matches();
	check_compat_between();
	check_layouts();
	check_requirements();
	check_writes();
	check_kept();
	check_form();
	check_async();
	check_client();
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
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.compatibility = compatibility;
	webgpu_device_open(&on.session, device, RENDER_TOKEN, 1, &descriptor);
	test_forget_replies(&on);
	return device;
}

/* Releases the device and ends the session. */
static void
close_device(
	struct webgpu_device *device)
{
	webgpu_object_release(&device->object);
	test_check("render: nothing is left for the backend", on.null.alive == 0);
	test_close(&on);
}

/* A module that has been read. */
static struct webgpu_module *
make_module(
	struct webgpu_device *device,
	const char *source)
{
	struct webgpu_module *module;
	char *copy;
	size_t length;

	length = strlen(source);
	copy = malloc(length + 1U);
	module = (struct webgpu_module *)webgpu_object_make(WEBGPU_KIND_MODULE);
	if (copy == NULL || module == NULL) {
		free(copy);
		return module;
	}

	memcpy(copy, source, length + 1U);
	webgpu_module_create(device, module, copy, length, "shader");
	webgpu_module_ready(module);
	return module;
}

/* A bind group layout of the page. */
static struct webgpu_group_layout *
make_group(
	struct webgpu_device *device,
	const struct webgpu_layout_entry *entries,
	uint32_t count)
{
	struct webgpu_group_layout_descriptor descriptor;
	struct webgpu_group_layout *group;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.entries = entries;
	descriptor.count = count;
	group = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	if (group != NULL)
		webgpu_group_layout_create(device, group, &descriptor);

	return group;
}

/* A pipeline layout of one group. */
static struct webgpu_pipeline_layout *
make_layout(
	struct webgpu_device *device,
	struct webgpu_group_layout *group)
{
	struct webgpu_pipeline_layout_descriptor descriptor;
	struct webgpu_pipeline_layout *layout;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.groups = &group;
	descriptor.count = 1;
	layout = (struct webgpu_pipeline_layout *)webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
	if (layout != NULL)
		webgpu_pipeline_layout_create(device, layout, &descriptor);

	return layout;
}

/* createRenderPipeline of the modules' only entry points; fragment NULL for none; promise 0 but for the Async call. */
static struct webgpu_render_pipeline *
make_pipeline(
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	struct webgpu_module *vertex,
	struct webgpu_module *fragment,
	struct webgpu_render_descriptor *descriptor,
	uint64_t promise)
{
	struct webgpu_stage_descriptor stages[2];
	struct webgpu_stage_descriptor *given;
	struct webgpu_render_pipeline *pipeline;

	memset(stages, 0, sizeof(stages));
	stages[0].module = vertex;
	stages[0].text = "";
	stages[1].module = fragment;
	stages[1].text = "";
	given = NULL;
	descriptor->fragment_given = 0;
	if (fragment != NULL) {
		given = &stages[1];
		descriptor->fragment_given = 1;
	}

	pipeline = (struct webgpu_render_pipeline *)webgpu_object_make(WEBGPU_KIND_RENDER_PIPELINE);
	if (pipeline != NULL)
		webgpu_render_pipeline_create(device, pipeline, layout, &stages[0], given, descriptor, "pipeline", promise);

	return pipeline;
}

/* Releases the page's hold of an object. */
static void
release_object(
	struct webgpu_object *object)
{
	if (object != NULL)
		webgpu_object_release(object);
}

/* The newest reply, or an empty one. */
static const struct webgpu_reply *
last_reply(
	void)
{
	static const struct webgpu_reply none;

	if (on.reply_count == 0)
		return &none;

	return &on.replies[on.reply_count - 1U];
}

/* Triangles into one rgba8unorm target, no depth, one sample. */
static void
plain(
	struct webgpu_render_descriptor *descriptor)
{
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
}

/* A plain descriptor with a depth attachment written with "less", faces at their defaults. */
static void
plain_depth(
	struct webgpu_render_descriptor *descriptor,
	uint32_t format)
{
	plain(descriptor);
	descriptor->depth.format = format;
	descriptor->depth.write_given = 1;
	descriptor->depth.write = 1;
	descriptor->depth.compare = WEBGPU_COMPARE_LESS;
	descriptor->depth.front.compare = WEBGPU_COMPARE_ALWAYS;
	descriptor->depth.back.compare = WEBGPU_COMPARE_ALWAYS;
	descriptor->depth.write_mask = 0xffffffffU;
}

/* One pipeline that is made (refusal NULL) or refused with a validation error saying refusal. */
static void
expect_render(
	const char *label,
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	const char *vertex,
	const char *fragment,
	struct webgpu_render_descriptor *descriptor,
	const char *refusal)
{
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;
	const struct webgpu_reply *reply;
	uint32_t makes;
	const char *found;

	first = make_module(device, vertex);
	second = NULL;
	if (fragment != NULL)
		second = make_module(device, fragment);

	test_check(label, first != NULL && first->object.invalid == 0 && (second == NULL || second->object.invalid == 0));
	test_forget_replies(&on);
	makes = on.null.makes;
	pipeline = make_pipeline(device, layout, first, second, descriptor, 0);
	if (pipeline == NULL)
		return;

	reply = last_reply();
	if (refusal == NULL) {
		test_check(label, pipeline->object.invalid == 0 && on.reply_count == 0 && on.null.makes == makes + 1U);
		if (pipeline->object.invalid != 0 && reply->text != NULL)
			printf("  %s: %s\n", label, reply->text);
	} else {
		found = NULL;
		if (reply->text != NULL)
			found = strstr(reply->text, refusal);

		test_check(label, pipeline->object.invalid != 0 && reply->kind == WEBGPU_REPLY_ERROR && reply->error == WEBGPU_ERROR_VALIDATION && on.null.makes == makes);
		test_check(label, found != NULL);
		if (found == NULL && reply->text != NULL)
			printf("  %s: %s\n", label, reply->text);
	}

	release_object(&pipeline->object);
	release_object(&first->object);
	release_object(second != NULL ? &second->object : NULL);
	test_forget_replies(&on);
}

/* The stages' values passed with a topology. */
static void
expect_between(
	const char *label,
	struct webgpu_device *device,
	const char *vertex,
	const char *fragment,
	uint32_t topology,
	const char *refusal)
{
	struct webgpu_render_descriptor descriptor;

	plain(&descriptor);
	descriptor.topology = (enum webgpu_topology)topology;
	expect_render(label, device, NULL, vertex, fragment, &descriptor, refusal);
}

/* A vertex shader of count f32 outputs from first_location on. */
static void
outputs_of(
	char *source,
	size_t room,
	uint32_t count,
	uint32_t first_location)
{
	size_t used;
	uint32_t index;

	used = (size_t)snprintf(source, room, "struct V { @builtin(position) p: vec4f,\n");
	for (index = 0; index < count; index++)
		used += (size_t)snprintf(source + used, room - used, "@location(%u) a%u: f32,\n", (unsigned int)(first_location + index), (unsigned int)index);

	snprintf(source + used, room - used, "}\n@vertex fn main() -> V { var v: V; return v; }\n");
}

/* A fragment shader of count f32 inputs from location 0 on, after builtins (parameters, each ending with a comma). */
static void
inputs_of(
	char *source,
	size_t room,
	uint32_t count,
	const char *builtins)
{
	size_t used;
	uint32_t index;

	used = (size_t)snprintf(source, room, "@fragment fn main(%s\n", builtins);
	for (index = 0; index < count; index++)
		used += (size_t)snprintf(source + used, room - used, "@location(%u) a%u: f32,\n", (unsigned int)index, (unsigned int)index);

	snprintf(source + used, room - used, ") -> @location(0) vec4f { return vec4f(); }\n");
}

/* The shape of a pipeline's descriptors: a buffer both stages use is one descriptor of both. */
static void
check_form(
	void)
{
	static const char vertex[] =
	    "@group(0) @binding(0) var<uniform> u: vec4f;\n"
	    "@vertex fn main() -> @builtin(position) vec4f { return u; }";
	static const char fragment[] =
	    "@group(0) @binding(0) var<uniform> u: vec4f;\n"
	    "@fragment fn main() -> @location(0) vec4f { return u; }";
	struct webgpu_device *device;
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;
	struct webgpu_render_descriptor descriptor;
	const struct webgpu_form_entry *entry;

	/* The layout is the default one of the two stages. */
	device = open_device(0);
	first = make_module(device, vertex);
	second = make_module(device, fragment);
	test_forget_replies(&on);
	plain(&descriptor);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 0);
	test_check("form: a render pipeline has a shape", pipeline->object.invalid == 0 && pipeline->form != NULL);
	if (pipeline->form != NULL) {
		test_check("form: one descriptor for the buffer of both stages", pipeline->form->entries.count == 1U);
		if (pipeline->form->entries.count == 1U) {
			entry = wb_vector_at(&pipeline->form->entries, 0);
			test_check("form: both stages use it", entry->stages == (WEBGPU_STAGE_VERTEX | WEBGPU_STAGE_FRAGMENT));
		}
	}

	release_object(&pipeline->object);
	release_object(&first->object);
	release_object(&second->object);
	test_check("form: the shape goes with its pipeline", device->forms.count == 0U);
	close_device(device);
}

/* Something to draw into: a target that is not null or a depth-stencil. */
static void
check_attachments(
	void)
{
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;

	device = open_device(0);

	plain(&descriptor);
	expect_render("attachments: a color target", device, NULL, plain_vertex, plain_fragment, &descriptor, NULL);
	plain(&descriptor);
	expect_render("attachments: no fragment and no depth", device, NULL, plain_vertex, NULL, &descriptor, "neither");
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH32FLOAT);
	expect_render("attachments: depth alone", device, NULL, plain_vertex, NULL, &descriptor, NULL);
	plain(&descriptor);
	descriptor.targets[0].format = WEBGPU_FORMAT_NONE;
	expect_render("attachments: a null target alone", device, NULL, plain_vertex, plain_fragment, &descriptor, "neither");
	plain(&descriptor);
	descriptor.target_count = 0;
	expect_render("attachments: no targets", device, NULL, plain_vertex, plain_fragment, &descriptor, "neither");
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
	descriptor.targets[0].format = WEBGPU_FORMAT_NONE;
	expect_render("attachments: a null target with depth", device, NULL, plain_vertex, plain_fragment, &descriptor, NULL);
	plain_depth(&descriptor, WEBGPU_FORMAT_RGBA8UNORM);
	expect_render("attachments: a color depthStencil", device, NULL, plain_vertex, plain_fragment, &descriptor, "holds no depth");

	/* The invalid stages of the descriptors. */
	plain(&descriptor);
	expect_render("attachments: a fragment shader as the vertex stage", device, NULL, plain_fragment, plain_fragment, &descriptor, "entry");

	close_device(device);
}

/* The strip index format, unclippedDepth and the multisample count. */
static void
check_state(
	void)
{
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;

	device = open_device(0);

	plain(&descriptor);
	descriptor.strip_index = WEBGPU_INDEX_UINT16;
	expect_render("state: an index format of a list", device, NULL, plain_vertex, plain_fragment, &descriptor, "stripIndexFormat");
	descriptor.topology = WEBGPU_TOPOLOGY_POINT_LIST;
	expect_render("state: an index format of points", device, NULL, plain_vertex, plain_fragment, &descriptor, "stripIndexFormat");
	descriptor.topology = WEBGPU_TOPOLOGY_LINE_STRIP;
	expect_render("state: an index format of a line strip", device, NULL, plain_vertex, plain_fragment, &descriptor, NULL);
	descriptor.topology = WEBGPU_TOPOLOGY_TRIANGLE_STRIP;
	descriptor.strip_index = WEBGPU_INDEX_UINT32;
	expect_render("state: an index format of a triangle strip", device, NULL, plain_vertex, plain_fragment, &descriptor, NULL);

	plain(&descriptor);
	descriptor.unclipped_depth = 1;
	expect_render("state: unclippedDepth", device, NULL, plain_vertex, plain_fragment, &descriptor, "unclippedDepth");

	plain(&descriptor);
	descriptor.sample_count = 2;
	expect_render("state: 2 samples", device, NULL, plain_vertex, plain_fragment, &descriptor, "neither 1 nor 4");
	descriptor.sample_count = 4;
	descriptor.sample_mask = 0;
	expect_render("state: 4 samples and no sample", device, NULL, plain_vertex, plain_fragment, &descriptor, NULL);
	descriptor.sample_count = 1;
	descriptor.alpha_to_coverage = 1;
	expect_render("state: alpha to coverage with 1 sample", device, NULL, plain_vertex, plain_fragment, &descriptor, "above 1");

	close_device(device);
}

/* alphaToCoverage: a first target that blends and has an alpha. */
static void
check_coverage(
	void)
{
	static const char unsigned_fragment[] = "@fragment fn main() -> @location(0) vec4u { return vec4u(); }";
	static const char second_fragment[] = "@fragment fn main() -> @location(1) vec4f { return vec4f(); }";
	static const struct {
		uint32_t format;
		const char *refusal;
	} cases[] = {
		{WEBGPU_FORMAT_RGBA8UNORM, NULL},
		{WEBGPU_FORMAT_BGRA8UNORM_SRGB, NULL},
		{WEBGPU_FORMAT_RGB10A2UNORM, NULL},
		{WEBGPU_FORMAT_RGBA16FLOAT, NULL},
		{WEBGPU_FORMAT_RG8UNORM, "has not"},
		{WEBGPU_FORMAT_R8UNORM, "has not"}
	};
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	char label[128];
	size_t index;

	device = open_device(0);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		plain(&descriptor);
		descriptor.targets[0].format = cases[index].format;
		descriptor.sample_count = 4;
		descriptor.alpha_to_coverage = 1;
		snprintf(label, sizeof(label), "coverage: the format %u", (unsigned int)cases[index].format);
		expect_render(label, device, NULL, plain_vertex, plain_fragment, &descriptor, cases[index].refusal);
	}

	plain(&descriptor);
	descriptor.targets[0].format = WEBGPU_FORMAT_RGBA8UINT;
	descriptor.sample_count = 4;
	descriptor.alpha_to_coverage = 1;
	expect_render("coverage: a format that does not blend", device, NULL, plain_vertex, unsigned_fragment, &descriptor, "has not");

	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
	descriptor.sample_count = 4;
	descriptor.alpha_to_coverage = 1;
	expect_render("coverage: no fragment stage", device, NULL, plain_vertex, NULL, &descriptor, "first color target");

	plain(&descriptor);
	descriptor.targets[0].format = WEBGPU_FORMAT_NONE;
	descriptor.targets[1].format = WEBGPU_FORMAT_RGBA8UNORM;
	descriptor.target_count = 2;
	descriptor.sample_count = 4;
	descriptor.alpha_to_coverage = 1;
	expect_render("coverage: a null first target", device, NULL, plain_vertex, second_fragment, &descriptor, "first color target");

	close_device(device);
}

/* frag_depth and sample_mask of the fragment stage, and what a compatibility device refuses of its built-in values. */
static void
check_outputs(
	void)
{
	static const char depth_fragment[] =
	    "struct O { @location(0) c: vec4f, @builtin(frag_depth) d: f32 }\n@fragment fn main() -> O { var o: O; return o; }";
	static const char mask_fragment[] =
	    "struct O { @location(0) c: vec4f, @builtin(sample_mask) m: u32 }\n@fragment fn main() -> O { var o: O; return o; }";
	static const char mask_input[] =
	    "@fragment fn main(@builtin(sample_mask) m: u32) -> @location(0) vec4f { return vec4f(f32(m)); }";
	static const char index_input[] =
	    "@fragment fn main(@builtin(sample_index) i: u32) -> @location(0) vec4f { return vec4f(f32(i)); }";
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	int compatibility;

	device = open_device(0);
	plain(&descriptor);
	expect_render("outputs: frag_depth without depth", device, NULL, plain_vertex, depth_fragment, &descriptor, "frag_depth");
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
	expect_render("outputs: frag_depth with depth", device, NULL, plain_vertex, depth_fragment, &descriptor, NULL);
	plain_depth(&descriptor, WEBGPU_FORMAT_STENCIL8);
	descriptor.depth.write_given = 0;
	descriptor.depth.compare = WEBGPU_COMPARE_NONE;
	expect_render("outputs: frag_depth with stencil8", device, NULL, plain_vertex, depth_fragment, &descriptor, "frag_depth");

	plain(&descriptor);
	descriptor.sample_count = 4;
	descriptor.alpha_to_coverage = 1;
	expect_render("outputs: sample_mask with alpha to coverage", device, NULL, plain_vertex, mask_fragment, &descriptor, "sample_mask");
	close_device(device);

	for (compatibility = 0; compatibility < 2; compatibility++) {
		device = open_device(compatibility);
		plain(&descriptor);
		expect_render("outputs: a sample_mask output", device, NULL, plain_vertex, mask_fragment, &descriptor, compatibility ? "sample_mask" : NULL);
		plain(&descriptor);
		expect_render("outputs: a sample_mask input", device, NULL, plain_vertex, mask_input, &descriptor, compatibility ? "not allowed" : NULL);
		plain(&descriptor);
		expect_render("outputs: a sample_index input", device, NULL, plain_vertex, index_input, &descriptor, compatibility ? "not allowed" : NULL);
		close_device(device);
	}
}

/* The numbers and the locations of the values passed, and the built-in inputs that take one each. */
static void
check_between_counts(
	void)
{
	struct webgpu_device *device;
	char vertex[SOURCE_ROOM];
	char fragment[SOURCE_ROOM];

	device = open_device(0);

	/* At most 16, one less for points; a location below 16. */
	outputs_of(vertex, sizeof(vertex), 16, 0);
	expect_between("between: 16 outputs", device, vertex, plain_fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, NULL);
	expect_between("between: 16 outputs of points", device, vertex, plain_fragment, WEBGPU_TOPOLOGY_POINT_LIST, "more values");
	outputs_of(vertex, sizeof(vertex), 15, 0);
	expect_between("between: 15 outputs of points", device, vertex, plain_fragment, WEBGPU_TOPOLOGY_POINT_LIST, NULL);
	outputs_of(vertex, sizeof(vertex), 1, 16);
	expect_between("between: location 16", device, vertex, plain_fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, "not below");
	outputs_of(vertex, sizeof(vertex), 1, 15);
	expect_between("between: location 15 of points", device, vertex, plain_fragment, WEBGPU_TOPOLOGY_POINT_LIST, NULL);

	/* front_facing, sample_index and sample_mask each take one of the fragment's inputs. */
	outputs_of(vertex, sizeof(vertex), 16, 0);
	inputs_of(fragment, sizeof(fragment), 16, "");
	expect_between("between: 16 inputs", device, vertex, fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, NULL);
	inputs_of(fragment, sizeof(fragment), 16, "@builtin(front_facing) f: bool,");
	expect_between("between: 16 inputs and front_facing", device, vertex, fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, "takes more");
	inputs_of(fragment, sizeof(fragment), 15, "@builtin(front_facing) f: bool,");
	expect_between("between: 15 inputs and front_facing", device, vertex, fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, NULL);
	inputs_of(fragment, sizeof(fragment), 14, "@builtin(sample_index) i: u32, @builtin(sample_mask) m: u32,");
	expect_between("between: 14 inputs and two built-in values", device, vertex, fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, NULL);
	inputs_of(fragment, sizeof(fragment), 15, "@builtin(sample_index) i: u32, @builtin(sample_mask) m: u32,");
	expect_between("between: 15 inputs and two built-in values", device, vertex, fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, "takes more");

	/* The position is not one of them. */
	inputs_of(fragment, sizeof(fragment), 16, "@builtin(position) p: vec4f,");
	expect_between("between: the position takes none", device, vertex, fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, NULL);

	close_device(device);
}

/* Each fragment input is given by the vertex stage with its type and interpolation. */
static void
check_between_matches(
	void)
{
	static const char one[] =
	    "struct V { @builtin(position) p: vec4f, @location(1) a: vec4f, @location(2) @interpolate(flat) b: u32,\n"
	    "@location(3) @interpolate(linear) c: f32, @location(4) @interpolate(perspective, centroid) d: f32 }\n"
	    "@vertex fn main() -> V { var v: V; return v; }";
	static const struct {
		const char *input;
		const char *refusal;
	} cases[] = {
		{"@location(1) a: vec4f", NULL},
		{"@location(0) a: vec4f", "does not write"},
		{"@location(5) a: vec4f", "does not write"},
		{"@location(1) a: vec3f", "types"},
		{"@location(1) @interpolate(flat) a: u32", "types"},
		{"@location(2) @interpolate(flat) b: u32", NULL},
		{"@location(2) @interpolate(flat) b: i32", "types"},
		{"@location(2) @interpolate(flat, either) b: u32", "interpolation"},
		{"@location(3) @interpolate(linear) c: f32", NULL},
		{"@location(3) c: f32", "interpolation"},
		{"@location(4) @interpolate(perspective, centroid) d: f32", NULL},
		{"@location(4) d: f32", "interpolation"}
	};
	struct webgpu_device *device;
	char fragment[SOURCE_ROOM];
	char label[128];
	size_t index;

	device = open_device(0);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(fragment, sizeof(fragment), "@fragment fn main(%s) -> @location(0) vec4f { return vec4f(); }", cases[index].input);
		snprintf(label, sizeof(label), "between: the input %s", cases[index].input);
		expect_between(label, device, one, fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, cases[index].refusal);
	}

	close_device(device);
}

/* A compatibility device: at most 15, and no linear, per-sample or first-vertex interpolation. */
static void
check_compat_between(
	void)
{
	static const struct {
		const char *output;
		int allowed;
	} cases[] = {
		{"@location(0) a: f32", 1},
		{"@location(0) @interpolate(perspective, centroid) a: f32", 1},
		{"@location(0) @interpolate(flat, either) a: u32", 1},
		{"@location(0) @interpolate(flat) a: u32", 0},
		{"@location(0) @interpolate(linear) a: f32", 0},
		{"@location(0) @interpolate(perspective, sample) a: f32", 0}
	};
	struct webgpu_device *device;
	char vertex[SOURCE_ROOM];
	char label[128];
	size_t index;
	int compatibility;

	for (compatibility = 0; compatibility < 2; compatibility++) {
		device = open_device(compatibility);
		for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
			snprintf(vertex, sizeof(vertex), "struct V { @builtin(position) p: vec4f, %s }\n@vertex fn main() -> V { var v: V; return v; }", cases[index].output);
			snprintf(label, sizeof(label), "compatibility: the output %s", cases[index].output);
			expect_between(label, device, vertex, plain_fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST,
			    compatibility && !cases[index].allowed ? "interpolation" : NULL);
		}

		close_device(device);
	}

	device = open_device(1);
	outputs_of(vertex, sizeof(vertex), 15, 0);
	expect_between("compatibility: 15 outputs", device, vertex, plain_fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, NULL);
	outputs_of(vertex, sizeof(vertex), 1, 15);
	expect_between("compatibility: location 15", device, vertex, plain_fragment, WEBGPU_TOPOLOGY_TRIANGLE_LIST, "not below");
	close_device(device);
}

/* The layout of both stages, "auto" or the page's, and the groups with the vertex buffers. */
static void
check_layouts(
	void)
{
	static const char vertex[] =
	    "@group(0) @binding(0) var<uniform> u: vec4f;\n@vertex fn main(@location(0) a: vec4f) -> @builtin(position) vec4f { return u + a; }";
	static const char fragment[] =
	    "@group(0) @binding(0) var<uniform> u: vec4f;\n@fragment fn main() -> @location(0) vec4f { return u; }";
	static const char plain_input[] = "@vertex fn main(@location(0) a: vec4f) -> @builtin(position) vec4f { return a; }";
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct webgpu_vertex_buffer buffers[3];
	struct webgpu_vertex_attribute attributes[2];
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;
	struct webgpu_group_layout *group;
	struct webgpu_group_layout *made;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_layout_entry entry;
	uint32_t visibility;

	device = open_device(0);
	memset(buffers, 0, sizeof(buffers));
	memset(attributes, 0, sizeof(attributes));
	buffers[0].stride = 16;
	buffers[0].used = 1;
	buffers[0].count = 1;
	buffers[2].stride = 16;
	buffers[2].used = 1;
	buffers[2].first = 1;
	buffers[2].count = 1;
	attributes[0].format = WEBGPU_VERTEX_FLOAT32X4;
	attributes[1].format = WEBGPU_VERTEX_FLOAT32X4;
	attributes[1].location = 1;

	/* "auto": the two stages' resource is one entry that both see. */
	plain(&descriptor);
	descriptor.buffers = buffers;
	descriptor.buffer_count = 3;
	descriptor.attributes = attributes;
	descriptor.attribute_count = 2;
	first = make_module(device, vertex);
	second = make_module(device, fragment);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 0);
	test_check("layout: an auto pipeline", pipeline->object.invalid == 0 && pipeline->automatic == 1 && pipeline->layout->count == 1);
	made = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&pipeline->object, 0, made);
	visibility = WEBGPU_STAGE_VERTEX | WEBGPU_STAGE_FRAGMENT;
	test_check("layout: getBindGroupLayout of a render pipeline",
	    made->object.invalid == 0 && made->count == 1 && made->entries[0].visibility == visibility && made->exclusive == pipeline->object.id);
	release_object(&made->object);
	release_object(&pipeline->object);

	/* One group and the last vertex buffer at place 2 make 4. */
	device->limits.max_bind_groups_plus_vertex_buffers = 4;
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 0);
	test_check("layout: groups and buffers at the limit", pipeline->object.invalid == 0);
	release_object(&pipeline->object);
	device->limits.max_bind_groups_plus_vertex_buffers = 3;
	expect_render("layout: groups and buffers past the limit", device, NULL, vertex, fragment, &descriptor, "maxBindGroupsPlusVertexBuffers");
	expect_render("layout: buffers alone at the limit", device, NULL, plain_input, plain_fragment, &descriptor, NULL);
	device->limits.max_bind_groups_plus_vertex_buffers = 24;

	/* The page's layout is checked for each stage: visible to the vertex stage only refuses the fragment. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = WEBGPU_BINDING_UNIFORM;
	entry.named = 1;
	entry.visibility = WEBGPU_STAGE_VERTEX;
	group = make_group(device, &entry, 1);
	layout = make_layout(device, group);
	test_check("layout: the page's layouts", group->object.invalid == 0 && layout->object.invalid == 0);
	test_forget_replies(&on);
	expect_render("layout: the fragment does not see the binding", device, layout, vertex, fragment, &descriptor, "not visible");
	expect_render("layout: the vertex stage alone sees it", device, layout, vertex, plain_fragment, &descriptor, NULL);

	release_object(&layout->object);
	release_object(&group->object);
	release_object(&first->object);
	release_object(&second->object);
	close_device(device);
}

/* What a draw checks of bindings whose layout sets no minimum: each once, with the larger size of the stages. */
static void
check_requirements(
	void)
{
	static const char vertex[] =
	    "@group(0) @binding(0) var<uniform> u: vec4f;\n@group(0) @binding(1) var<uniform> w: vec4f;\n"
	    "@vertex fn main() -> @builtin(position) vec4f { return u + w; }";
	static const char fragment[] =
	    "@group(0) @binding(0) var<uniform> u: array<vec4f, 4>;\n@fragment fn main() -> @location(0) vec4f { return u[3]; }";
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;
	struct webgpu_group_layout *group;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_layout_entry entries[2];

	device = open_device(0);
	memset(entries, 0, sizeof(entries));
	entries[0].kind = WEBGPU_BINDING_UNIFORM;
	entries[0].named = 1;
	entries[0].visibility = WEBGPU_STAGE_VERTEX | WEBGPU_STAGE_FRAGMENT;
	entries[1] = entries[0];
	entries[1].binding = 1;
	entries[1].least = 16;
	group = make_group(device, entries, 2);
	layout = make_layout(device, group);
	test_check("requirements: the layouts", group->object.invalid == 0 && layout->object.invalid == 0);

	plain(&descriptor);
	first = make_module(device, vertex);
	second = make_module(device, fragment);
	pipeline = make_pipeline(device, layout, first, second, &descriptor, 0);
	test_check("requirements: one binding without a minimum", pipeline->object.invalid == 0 && pipeline->requirement_count == 1);
	test_check("requirements: the larger size of the two stages",
	    pipeline->requirement_count == 1 && pipeline->requirements[0].group == 0 && pipeline->requirements[0].place == 0 && pipeline->requirements[0].least == 64);

	release_object(&pipeline->object);
	release_object(&layout->object);
	release_object(&group->object);
	release_object(&first->object);
	release_object(&second->object);
	close_device(device);
}

/* writesDepth and writesStencil by depthWriteEnabled, stencilWriteMask, cullMode and the operations. */
static void
check_writes(
	void)
{
	static const struct {
		const char *label;
		uint8_t write;
		uint32_t mask;
		enum webgpu_cull_mode cull;
		enum webgpu_stencil_operation front, back;
		uint8_t depth, stencil;
	} cases[] = {
		{"writes: depth", 1, 0xff, WEBGPU_CULL_NONE, WEBGPU_STENCIL_KEEP, WEBGPU_STENCIL_KEEP, 1, 0},
		{"writes: no depth", 0, 0xff, WEBGPU_CULL_NONE, WEBGPU_STENCIL_KEEP, WEBGPU_STENCIL_KEEP, 0, 0},
		{"writes: the front", 0, 0xff, WEBGPU_CULL_NONE, WEBGPU_STENCIL_REPLACE, WEBGPU_STENCIL_KEEP, 0, 1},
		{"writes: the back", 0, 0xff, WEBGPU_CULL_NONE, WEBGPU_STENCIL_KEEP, WEBGPU_STENCIL_INVERT, 0, 1},
		{"writes: no mask", 0, 0, WEBGPU_CULL_NONE, WEBGPU_STENCIL_REPLACE, WEBGPU_STENCIL_INVERT, 0, 0},
		{"writes: a culled front", 0, 1, WEBGPU_CULL_FRONT, WEBGPU_STENCIL_REPLACE, WEBGPU_STENCIL_KEEP, 0, 0},
		{"writes: a culled front with the back", 0, 1, WEBGPU_CULL_FRONT, WEBGPU_STENCIL_KEEP, WEBGPU_STENCIL_ZERO, 0, 1},
		{"writes: a culled back", 0, 1, WEBGPU_CULL_BACK, WEBGPU_STENCIL_KEEP, WEBGPU_STENCIL_ZERO, 0, 0},
		{"writes: a culled back with the front", 0, 1, WEBGPU_CULL_BACK, WEBGPU_STENCIL_ZERO, WEBGPU_STENCIL_KEEP, 0, 1}
	};
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;
	size_t index;
	uint32_t where;

	device = open_device(0);
	first = make_module(device, plain_vertex);
	second = make_module(device, plain_fragment);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		/* The operation is tried as passOp, depthFailOp and failOp. */
		for (where = 0; where < 3U; where++) {
			plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
			descriptor.depth.write = cases[index].write;
			descriptor.depth.write_mask = cases[index].mask;
			descriptor.cull_mode = cases[index].cull;
			if (where == 0) {
				descriptor.depth.front.pass = cases[index].front;
				descriptor.depth.back.pass = cases[index].back;
			} else if (where == 1) {
				descriptor.depth.front.depth_fail = cases[index].front;
				descriptor.depth.back.depth_fail = cases[index].back;
			} else {
				descriptor.depth.front.fail = cases[index].front;
				descriptor.depth.back.fail = cases[index].back;
			}

			pipeline = make_pipeline(device, NULL, first, second, &descriptor, 0);
			test_check(cases[index].label, pipeline->object.invalid == 0 &&
			    pipeline->writes_depth == cases[index].depth && pipeline->writes_stencil == cases[index].stencil);
			release_object(&pipeline->object);
		}
	}

	release_object(&first->object);
	release_object(&second->object);
	close_device(device);
}

/* What the pipeline keeps: its copy of the descriptor and the shape of its attachments, not the shaders' words. */
static void
check_kept(
	void)
{
	static const char vertex[] = "@vertex fn main(@location(3) a: vec4f) -> @builtin(position) vec4f { return a; }";
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct webgpu_vertex_buffer buffer;
	struct webgpu_vertex_attribute attribute;
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;

	device = open_device(0);
	memset(&buffer, 0, sizeof(buffer));
	buffer.stride = 32;
	buffer.used = 1;
	buffer.count = 1;
	memset(&attribute, 0, sizeof(attribute));
	attribute.format = WEBGPU_VERTEX_UNORM8X4;
	attribute.offset = 8;
	attribute.location = 3;
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH32FLOAT);
	descriptor.buffers = &buffer;
	descriptor.buffer_count = 1;
	descriptor.attributes = &attribute;
	descriptor.attribute_count = 1;
	descriptor.sample_count = 4;
	descriptor.target_count = 3;
	descriptor.topology = WEBGPU_TOPOLOGY_POINT_LIST;

	first = make_module(device, vertex);
	second = make_module(device, plain_fragment);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 0);
	test_check("kept: made", pipeline->object.invalid == 0 && pipeline->descriptor != NULL);
	memset(&buffer, 0, sizeof(buffer));
	memset(&attribute, 0, sizeof(attribute));
	test_check("kept: the buffers and attributes are copies",
	    pipeline->descriptor != NULL && pipeline->descriptor->buffers[0].stride == 32 && pipeline->descriptor->attributes[0].offset == 8 &&
	    pipeline->descriptor->attributes[0].location == 3 && pipeline->descriptor->topology == WEBGPU_TOPOLOGY_POINT_LIST);
	test_check("kept: the shape of the attachments",
	    pipeline->targets.count == 1 && pipeline->targets.formats[0] == WEBGPU_FORMAT_RGBA8UNORM &&
	    pipeline->targets.depth == WEBGPU_FORMAT_DEPTH32FLOAT && pipeline->targets.samples == 4);
	test_check("kept: the words and the modules are not",
	    pipeline->stages[0].emitted.words == NULL && pipeline->stages[1].emitted.words == NULL &&
	    pipeline->stages[0].validated == NULL && pipeline->stages[1].entry == NULL);

	release_object(&pipeline->object);
	release_object(&first->object);
	release_object(&second->object);
	close_device(device);
}

/* createRenderPipelineAsync answers its promise; a lost device rejects nothing. */
static void
check_async(
	void)
{
	struct webgpu_device *device;
	struct webgpu_render_descriptor descriptor;
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;
	const struct webgpu_reply *reply;
	struct webgpu_group_layout *group;

	device = open_device(0);
	first = make_module(device, plain_vertex);
	second = make_module(device, plain_fragment);
	plain(&descriptor);

	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 5);
	reply = last_reply();
	test_check("async: made", on.reply_count == 1 && reply->kind == WEBGPU_REPLY_PIPELINE && reply->error == WEBGPU_ERROR_NONE && reply->token == 5U && pipeline->object.invalid == 0);
	release_object(&pipeline->object);

	descriptor.sample_count = 3;
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 6);
	reply = last_reply();
	test_check("async: refused", on.reply_count == 1 && reply->kind == WEBGPU_REPLY_PIPELINE && reply->error == WEBGPU_ERROR_VALIDATION && reply->token == 6U && reply->text != NULL);

	/* getBindGroupLayout of an invalid pipeline is an invalid layout and an error. */
	test_forget_replies(&on);
	group = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&pipeline->object, 0, group);
	test_check("async: no layout of an invalid pipeline", group->object.invalid != 0 && last_reply()->kind == WEBGPU_REPLY_ERROR);
	release_object(&group->object);
	release_object(&pipeline->object);
	plain(&descriptor);

	null_fail(&on.null, NULL_MAKE, 1, ENOTSUP);
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 7);
	test_check("async: what the backend cannot do is internal", last_reply()->error == WEBGPU_ERROR_INTERNAL && pipeline->object.invalid != 0);
	release_object(&pipeline->object);

	webgpu_device_lose(device, 1, "destroyed");
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, first, second, &descriptor, 9);
	reply = last_reply();
	test_check("async: after the loss", reply->kind == WEBGPU_REPLY_PIPELINE && reply->error == WEBGPU_ERROR_NONE && reply->token == 9U && pipeline->object.invalid != 0);
	release_object(&pipeline->object);

	release_object(&first->object);
	release_object(&second->object);
	close_device(device);
}

/* The page's side: the modules, createRenderPipelineAsync and createRenderPipeline through the queue. */
static void
check_client(
	void)
{
	static const char source[] =
	    "override z: f32;\n"
	    "@vertex fn vs(@location(0) a: vec4f) -> @builtin(position) vec4f { return a * z; }\n"
	    "@fragment fn fs() -> @location(0) vec4f { return vec4f(z); }\n";
	struct webgpu_client client;
	struct webgpu_device *device;
	struct webgpu_module *module;
	struct webgpu_render_pipeline *pipeline;
	struct webgpu_render_pipeline *depth_only;
	struct webgpu_stage_descriptor stages[2];
	struct webgpu_constant constant;
	struct webgpu_render_descriptor descriptor;
	struct webgpu_vertex_buffer buffers[2];
	struct webgpu_vertex_attribute attribute;
	const char vertex_text[] = "vsz";
	const char fragment_text[] = "fsz";
	char *copy;
	uint64_t promise;
	int error;

	device = open_device(0);
	webgpu_client_init(&client, client_flush, NULL);
	module = (struct webgpu_module *)webgpu_object_make(WEBGPU_KIND_MODULE);
	pipeline = (struct webgpu_render_pipeline *)webgpu_object_make(WEBGPU_KIND_RENDER_PIPELINE);
	depth_only = (struct webgpu_render_pipeline *)webgpu_object_make(WEBGPU_KIND_RENDER_PIPELINE);
	copy = malloc(sizeof(source));
	memcpy(copy, source, sizeof(source));
	error = webgpu_client_module_create(&client, module, device, copy, sizeof(source) - 1U, NULL);
	test_check("client: a module", error == 0);

	/* Each stage's entry name and constant name are in its text. */
	memset(stages, 0, sizeof(stages));
	constant.name = 2;
	constant.length = 1;
	constant.value = 2;
	stages[0].module = module;
	stages[0].text = vertex_text;
	stages[0].entry_length = 2;
	stages[0].entry_given = 1;
	stages[0].constants = &constant;
	stages[0].constant_count = 1;
	stages[1] = stages[0];
	stages[1].text = fragment_text;

	memset(buffers, 0, sizeof(buffers));
	buffers[1].stride = 16;
	buffers[1].used = 1;
	buffers[1].count = 1;
	memset(&attribute, 0, sizeof(attribute));
	attribute.format = WEBGPU_VERTEX_FLOAT32X4;
	plain(&descriptor);
	descriptor.buffers = buffers;
	descriptor.buffer_count = 2;
	descriptor.attributes = &attribute;
	descriptor.attribute_count = 1;
	promise = 0;
	error = webgpu_client_render_pipeline_create(&client, pipeline, device, NULL, &stages[0], &stages[1], &descriptor, "r", &promise);
	test_check("client: createRenderPipelineAsync", error == 0 && promise != 0);

	/* Without a fragment stage, to the depth alone; the page's flag does not count. */
	plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH16UNORM);
	descriptor.fragment_given = 1;
	descriptor.buffers = buffers;
	descriptor.buffer_count = 2;
	descriptor.attributes = &attribute;
	descriptor.attribute_count = 1;
	error = webgpu_client_render_pipeline_create(&client, depth_only, device, NULL, &stages[0], NULL, &descriptor, NULL, NULL);
	test_check("client: createRenderPipeline without a fragment stage", error == 0);

	/* The page's memory may go once the commands are queued. */
	memset(buffers, 0, sizeof(buffers));
	memset(&attribute, 0, sizeof(attribute));
	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_client_flush(&client);
	test_check("client: the pipeline is made", pipeline->object.invalid == 0 && pipeline->descriptor != NULL && pipeline->descriptor->buffers[1].stride == 16);
	test_check("client: without a fragment stage",
	    depth_only->object.invalid == 0 && depth_only->descriptor != NULL && depth_only->descriptor->fragment_given == 0 && depth_only->targets.count == 0);

	webgpu_client_release_object(&client, &module->object);
	webgpu_client_release_object(&client, &pipeline->object);
	webgpu_client_release_object(&client, &depth_only->object);
	webgpu_client_flush(&client);
	webgpu_client_finish(&client);
	close_device(device);
}

/* Fails each allocation of making an auto pipeline of two stages in turn: nothing leaks and the errors are internal. */
static void
check_memory(
	void)
{
	static const char vertex[] =
	    "@group(0) @binding(0) var<uniform> u: vec4f;\n"
	    "struct V { @builtin(position) p: vec4f, @location(0) c: vec4f }\n"
	    "@vertex fn main(@location(0) a: vec4f) -> V { return V(a + u, u); }";
	static const char fragment[] =
	    "@group(1) @binding(0) var<storage, read> s: array<vec4f>;\n"
	    "struct O { @location(0) c: vec4f, @builtin(frag_depth) d: f32 }\n"
	    "@fragment fn main(@location(0) c: vec4f, @builtin(front_facing) f: bool) -> O { return O(c + s[0], 0.5); }";
	struct webgpu_device *device;
	struct webgpu_module *first;
	struct webgpu_module *second;
	struct webgpu_render_pipeline *pipeline;
	struct webgpu_render_descriptor descriptor;
	struct webgpu_vertex_buffer buffer;
	struct webgpu_vertex_attribute attribute;
	struct webgpu_stage_descriptor stages[2];
	long countdown;
	int pending;

	memset(&buffer, 0, sizeof(buffer));
	buffer.stride = 16;
	buffer.used = 1;
	buffer.count = 1;
	memset(&attribute, 0, sizeof(attribute));
	attribute.format = WEBGPU_VERTEX_FLOAT32X4;

	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		device = open_device(0);
		first = make_module(device, vertex);
		second = make_module(device, fragment);
		test_forget_replies(&on);

		memset(stages, 0, sizeof(stages));
		stages[0].module = first;
		stages[0].text = "";
		stages[1].module = second;
		stages[1].text = "";
		plain_depth(&descriptor, WEBGPU_FORMAT_DEPTH24PLUS);
		descriptor.fragment_given = 1;
		descriptor.buffers = &buffer;
		descriptor.buffer_count = 1;
		descriptor.attributes = &attribute;
		descriptor.attribute_count = 1;

		/* The handle is made before the failure is armed, as a page's thread does. */
		pipeline = (struct webgpu_render_pipeline *)webgpu_object_make(WEBGPU_KIND_RENDER_PIPELINE);
		test_allocation_fail(countdown);
		webgpu_render_pipeline_create(device, pipeline, NULL, &stages[0], &stages[1], &descriptor, "pipeline", 0);

		pending = test_allocation_pending();
		test_allocation_fail(0);
		if (pending != 0)
			test_check("render: without a failure the pipeline is made", pipeline->object.invalid == 0);

		release_object(&pipeline->object);
		release_object(&first->object);
		release_object(&second->object);
		close_device(device);
		if (pending != 0)
			break;
	}

	test_check("render: the sweep of allocations ran to its end", countdown < SWEEP_MOST);
}

/* Runs the chunks the client hands on at once. */
static void
client_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	struct webgpu_chunk *next;

	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(failed);

	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_dispatch(&on.session, chunks);
	}
}
