/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of WebGPU's compute pipelines and of the checks of a stage
 * (libbrowser/webgpu: createComputePipeline and its Async form, the workgroup
 * limits after the constants, the resources against a layout, the constants,
 * the default layout and getBindGroupLayout), and of the shapes of the
 * pipelines' descriptors (set-form.c), run on the backend that touches no GPU.  The expected answers are written by hand from the rules of WebGPU
 * and WGSL.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/client.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "webgpu/pipeline.h"
#include "webgpu/texture.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The token of the device of the checks. */
#define PIPELINE_TOKEN	21U

/* The most constants and bytes of their names one attempt gives. */
#define CONSTANTS_MOST	8U
#define NAMES_ROOM	256U

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	3000

/* A constant of an attempt; a NULL name ends the list. */
struct given {
	const char *name;
	double value;
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture on;

static struct webgpu_device *open_device(int compatibility);
static void close_device(struct webgpu_device *device);
static struct webgpu_module *make_module(struct webgpu_device *device, const char *source);
static struct webgpu_compute_pipeline *make_pipeline(struct webgpu_device *device, struct webgpu_pipeline_layout *layout, struct webgpu_module *module, const struct given *constants, uint64_t promise);
static void release_object(struct webgpu_object *object);
static const struct webgpu_reply *last_reply(void);
static void expect_pipeline(const char *label, struct webgpu_device *device, struct webgpu_pipeline_layout *layout, const char *source, const struct given *constants, const char *refusal);
static struct webgpu_group_layout *make_group(struct webgpu_device *device, const struct webgpu_layout_entry *entries, uint32_t count);
static struct webgpu_pipeline_layout *make_layout(struct webgpu_device *device, struct webgpu_group_layout *group);
static void expect_entry(const char *label, const char *declaration, const char *use, const struct webgpu_layout_entry *entry, int good);
static struct webgpu_layout_entry buffer_entry(uint8_t kind, uint64_t least);
static struct webgpu_layout_entry sampler_entry(uint8_t sampler);
static struct webgpu_layout_entry texture_entry(uint8_t sample, uint8_t dimension, uint8_t multisampled);
static struct webgpu_layout_entry storage_entry(uint8_t access, uint32_t format, uint8_t dimension);
static void check_limits(void);
static void check_workgroup_sizes(void);
static void check_buffers(void);
static void check_samplers_and_textures(void);
static void check_storage_textures(void);
static void check_filtering(void);
static void check_constants(void);
static void check_default_merge(void);
static void check_one_merge(const char *label, const struct webgpu_need *first, const struct webgpu_need *second, const struct webgpu_layout_entry *expected);
static void check_group_layouts(void);
static void check_async(void);
static void check_compatibility(void);
static void check_client(void);
static void check_memory(void);
static void check_forms(void);
static void check_form_pairs(struct webgpu_device *device);
static void check_form_sharing(struct webgpu_device *device);
static void check_form_dynamic(struct webgpu_device *device);
static void check_form_stages(struct webgpu_device *device);
static const struct webgpu_form_entry *form_entry(const struct webgpu_form *form, uint32_t index);
static int form_entry_is(const struct webgpu_form *form, uint32_t index, uint32_t set, uint32_t binding, uint32_t group, uint32_t place, uint32_t sampler_place);
static void client_flush(void *context, struct webgpu_chunk *chunks, int failed);

/*
 * Runs the checks of the compute pipelines.
 */
void
test_pipeline_cases(
	void)
{
	/* Each rule in turn. */
	check_limits();
	check_workgroup_sizes();
	check_buffers();
	check_samplers_and_textures();
	check_storage_textures();
	check_filtering();
	check_constants();
	check_default_merge();
	check_group_layouts();
	check_async();
	check_compatibility();
	check_client();
	check_memory();
	check_forms();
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
	webgpu_device_open(&on.session, device, PIPELINE_TOKEN, 1, &descriptor);
	test_forget_replies(&on);
	return device;
}

/* Releases the device and ends the session. */
static void
close_device(
	struct webgpu_device *device)
{
	webgpu_object_release(&device->object);
	test_check("pipeline: nothing is left for the backend", on.null.alive == 0);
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

/* createComputePipeline with constants; promise is 0 but for the Async call. */
static struct webgpu_compute_pipeline *
make_pipeline(
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	struct webgpu_module *module,
	const struct given *constants,
	uint64_t promise)
{
	struct webgpu_stage_descriptor stage;
	struct webgpu_constant list[CONSTANTS_MOST];
	char names[NAMES_ROOM];
	struct webgpu_compute_pipeline *pipeline;
	uint32_t count;
	size_t used;
	size_t length;

	/* The names of the constants go into one text. */
	count = 0;
	used = 0;
	while (constants != NULL && constants[count].name != NULL && count < CONSTANTS_MOST) {
		length = strlen(constants[count].name);
		memcpy(names + used, constants[count].name, length);
		list[count].name = (uint32_t)used;
		list[count].length = (uint32_t)length;
		list[count].value = constants[count].value;
		used += length;
		count++;
	}

	memset(&stage, 0, sizeof(stage));
	stage.module = module;
	stage.text = names;
	stage.constants = list;
	stage.constant_count = count;

	pipeline = (struct webgpu_compute_pipeline *)webgpu_object_make(WEBGPU_KIND_COMPUTE_PIPELINE);
	if (pipeline != NULL)
		webgpu_compute_pipeline_create(device, pipeline, layout, &stage, "pipeline", promise);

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

/*
 * Makes a pipeline of a source and checks that it is made (refusal NULL), or
 * refused with a validation error that holds refusal without the backend
 * having been asked.
 */
static void
expect_pipeline(
	const char *label,
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	const char *source,
	const struct given *constants,
	const char *refusal)
{
	struct webgpu_module *module;
	struct webgpu_compute_pipeline *pipeline;
	const struct webgpu_reply *reply;
	uint32_t makes;
	const char *found;

	module = make_module(device, source);
	test_check(label, module != NULL && module->object.invalid == 0);
	if (module == NULL)
		return;

	test_forget_replies(&on);
	makes = on.null.makes;
	pipeline = make_pipeline(device, layout, module, constants, 0);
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
	release_object(&module->object);
	test_forget_replies(&on);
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

/* A layout with one entry at binding 0 against a shader with one resource at binding 0. */
static void
expect_entry(
	const char *label,
	const char *declaration,
	const char *use,
	const struct webgpu_layout_entry *entry,
	int good)
{
	struct webgpu_device *device;
	struct webgpu_group_layout *group;
	struct webgpu_pipeline_layout *layout;
	char source[512];

	device = open_device(0);
	group = make_group(device, entry, 1);
	layout = make_layout(device, group);
	snprintf(source, sizeof(source), "@group(0) @binding(0) %s\n@compute @workgroup_size(1) fn main() { %s }\n", declaration, use);
	expect_pipeline(label, device, layout, source, NULL, good ? NULL : "binding 0 of group 0");
	release_object(&layout->object);
	release_object(&group->object);
	close_device(device);
}

/* A buffer entry visible to compute. */
static struct webgpu_layout_entry
buffer_entry(
	uint8_t kind,
	uint64_t least)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.kind = kind;
	entry.named = 1;
	entry.least = least;
	return entry;
}

/* A sampler entry visible to compute. */
static struct webgpu_layout_entry
sampler_entry(
	uint8_t sampler)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.kind = WEBGPU_BINDING_SAMPLER;
	entry.named = 1;
	entry.sampler = sampler;
	return entry;
}

/* A sampled texture entry visible to compute. */
static struct webgpu_layout_entry
texture_entry(
	uint8_t sample,
	uint8_t dimension,
	uint8_t multisampled)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.kind = WEBGPU_BINDING_TEXTURE;
	entry.named = 1;
	entry.sample = sample;
	entry.dimension = dimension;
	entry.multisampled = multisampled;
	return entry;
}

/* A storage texture entry visible to compute. */
static struct webgpu_layout_entry
storage_entry(
	uint8_t access,
	uint32_t format,
	uint8_t dimension)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.kind = WEBGPU_BINDING_STORAGE_TEXTURE;
	entry.named = 1;
	entry.access = access;
	entry.format = format;
	entry.dimension = dimension;
	return entry;
}

/* The workgroup's memory at and past its limit, by literals and by constants. */
static void
check_limits(
	void)
{
	static const char *literal =
		"var<workgroup> w: array<u32, %s>;\n@compute @workgroup_size(1) fn main() { w[0] = 1u; }\n";
	static const char *counted =
		"override n: u32 = 1;\nvar<workgroup> w: array<u32, n>;\n@compute @workgroup_size(1) fn main() { w[0] = 1u; }\n";
	static const char *two =
		"var<workgroup> a: array<u32, 2048>;\nvar<workgroup> b: array<u32, 2048>;\n@compute @workgroup_size(1) fn main() { a[0] = 1u; b[0] = 1u; }\n";
	static const char *three =
		"var<workgroup> a: array<u32, 2048>;\nvar<workgroup> b: array<u32, 2048>;\nvar<workgroup> c: u32;\n@compute @workgroup_size(1) fn main() { a[0] = 1u; b[0] = 1u; c = 1u; }\n";
	static const char *unused =
		"var<workgroup> big: array<u32, 100000>;\nvar<workgroup> c: u32;\n@compute @workgroup_size(1) fn main() { c = 1u; }\n";
	struct given constants[2];
	struct webgpu_device *device;
	char source[256];

	device = open_device(0);

	/* 4096 words are 16384 bytes, the limit. */
	snprintf(source, sizeof(source), literal, "4096");
	expect_pipeline("pipeline: 4096 words of workgroup memory", device, NULL, source, NULL, NULL);
	snprintf(source, sizeof(source), literal, "4097");
	expect_pipeline("pipeline: 4097 words of workgroup memory", device, NULL, source, NULL, "maxComputeWorkgroupStorageSize");

	/* The same with the count from a constant, and a count of 4 GiB less four bytes. */
	constants[1].name = NULL;
	constants[0].name = "n";
	constants[0].value = 4096;
	expect_pipeline("pipeline: a constant of 4096 words", device, NULL, counted, constants, NULL);
	constants[0].value = 4097;
	expect_pipeline("pipeline: a constant of 4097 words", device, NULL, counted, constants, "maxComputeWorkgroupStorageSize");
	constants[0].value = 1073741823;
	expect_pipeline("pipeline: a constant of 1073741823 words", device, NULL, counted, constants, "maxComputeWorkgroupStorageSize");

	/* The used variables add up; the unused do not count. */
	expect_pipeline("pipeline: two arrays at the limit", device, NULL, two, NULL, NULL);
	expect_pipeline("pipeline: two arrays and a word", device, NULL, three, NULL, "maxComputeWorkgroupStorageSize");
	expect_pipeline("pipeline: an unused variable", device, NULL, unused, NULL, NULL);

	close_device(device);
}

/* The sides and the invocations of a workgroup at and past their limits, by literals and by constants. */
static void
check_workgroup_sizes(
	void)
{
	static const struct {
		uint32_t x, y, z;
		const char *refusal;
	} sizes[] = {
		{256, 1, 1, NULL},
		{257, 1, 1, "maxComputeWorkgroupSizeX"},
		{1, 256, 1, NULL},
		{1, 257, 1, "maxComputeWorkgroupSizeY"},
		{1, 1, 64, NULL},
		{1, 1, 65, "maxComputeWorkgroupSizeZ"},
		{16, 16, 1, NULL},
		{2, 129, 1, "maxComputeInvocationsPerWorkgroup"},
		{2147483648U, 1, 1, "maxComputeWorkgroupSizeX"},
		{4294967295U, 1, 1, "maxComputeWorkgroupSizeX"},
		{65536, 65536, 65536, "maxComputeWorkgroupSizeX"},
		{2147483648U, 2147483648U, 4, "maxComputeWorkgroupSizeX"}
	};
	static const char *literal =
		"@compute @workgroup_size(%uu, %uu, %uu) fn main() {}\n";
	static const char *counted =
		"override x: u32 = 1;\noverride y: u32 = 1;\noverride z: u32 = 1;\n@compute @workgroup_size(x, y, z) fn main() {}\n";
	struct given constants[4];
	struct webgpu_device *device;
	char source[256];
	char label[128];
	size_t index;

	device = open_device(0);
	constants[0].name = "x";
	constants[1].name = "y";
	constants[2].name = "z";
	constants[3].name = NULL;

	/* Each size written in the source and given by constants. */
	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		snprintf(source, sizeof(source), literal, (unsigned)sizes[index].x, (unsigned)sizes[index].y, (unsigned)sizes[index].z);
		snprintf(label, sizeof(label), "pipeline: workgroup_size (%u, %u, %u)", (unsigned)sizes[index].x, (unsigned)sizes[index].y, (unsigned)sizes[index].z);
		expect_pipeline(label, device, NULL, source, NULL, sizes[index].refusal);

		constants[0].value = sizes[index].x;
		constants[1].value = sizes[index].y;
		constants[2].value = sizes[index].z;
		snprintf(label, sizeof(label), "pipeline: workgroup size of constants (%u, %u, %u)", (unsigned)sizes[index].x, (unsigned)sizes[index].y, (unsigned)sizes[index].z);
		expect_pipeline(label, device, NULL, counted, constants, sizes[index].refusal);
	}

	close_device(device);
}

/* The buffer rows of "validating shader binding": the address space, the access and minBindingSize. */
static void
check_buffers(
	void)
{
	struct webgpu_layout_entry entry;

	entry = buffer_entry(WEBGPU_BINDING_UNIFORM, 0);
	expect_entry("binding: a uniform buffer", "var<uniform> u: vec4<f32>;", "_ = u;", &entry, 1);
	expect_entry("binding: uniform for storage", "var<storage, read_write> s: vec4<f32>;", "_ = s;", &entry, 0);

	entry = buffer_entry(WEBGPU_BINDING_STORAGE, 0);
	expect_entry("binding: a storage buffer", "var<storage, read_write> s: array<u32>;", "s[0] = 1u;", &entry, 1);
	expect_entry("binding: storage for a uniform", "var<uniform> u: vec4<f32>;", "_ = u;", &entry, 0);
	expect_entry("binding: storage for read", "var<storage, read> s: array<u32>;", "_ = s[0];", &entry, 0);

	entry = buffer_entry(WEBGPU_BINDING_STORAGE_READ, 0);
	expect_entry("binding: a read-only storage buffer", "var<storage, read> s: array<u32>;", "_ = s[0];", &entry, 1);
	expect_entry("binding: read-only for read_write", "var<storage, read_write> s: array<u32>;", "_ = s[0];", &entry, 0);

	/* A runtime array needs one element; a vec4 sixteen bytes. */
	entry = buffer_entry(WEBGPU_BINDING_UNIFORM, 16);
	expect_entry("binding: the size the shader needs", "var<uniform> u: vec4<f32>;", "_ = u;", &entry, 1);
	entry.least = 12;
	expect_entry("binding: a smaller minBindingSize", "var<uniform> u: vec4<f32>;", "_ = u;", &entry, 0);
	entry.least = 64;
	expect_entry("binding: a larger minBindingSize", "var<uniform> u: vec4<f32>;", "_ = u;", &entry, 1);

	/* The stage must see the binding, and the layout must have it. */
	entry = buffer_entry(WEBGPU_BINDING_UNIFORM, 0);
	entry.visibility = WEBGPU_STAGE_FRAGMENT;
	expect_entry("binding: not visible to compute", "var<uniform> u: vec4<f32>;", "_ = u;", &entry, 0);
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.binding = 1;
	expect_entry("binding: the layout lacks the binding", "var<uniform> u: vec4<f32>;", "_ = u;", &entry, 0);
}

/* The sampler and sampled texture rows. */
static void
check_samplers_and_textures(
	void)
{
	struct webgpu_layout_entry entry;

	entry = sampler_entry(WEBGPU_SAMPLER_BINDING_FILTERING);
	expect_entry("binding: a sampler", "var s: sampler;", "_ = s;", &entry, 1);
	expect_entry("binding: a sampler for a comparison one", "var s: sampler_comparison;", "_ = s;", &entry, 0);
	entry = sampler_entry(WEBGPU_SAMPLER_BINDING_NON_FILTERING);
	expect_entry("binding: a non-filtering sampler", "var s: sampler;", "_ = s;", &entry, 1);
	entry = sampler_entry(WEBGPU_SAMPLER_BINDING_COMPARISON);
	expect_entry("binding: a comparison sampler", "var s: sampler_comparison;", "_ = s;", &entry, 1);
	expect_entry("binding: comparison for a plain one", "var s: sampler;", "_ = s;", &entry, 0);

	entry = texture_entry(WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	expect_entry("binding: a float texture", "var t: texture_2d<f32>;", "_ = textureDimensions(t);", &entry, 1);
	expect_entry("binding: float for sint", "var t: texture_2d<i32>;", "_ = textureDimensions(t);", &entry, 0);
	expect_entry("binding: float for depth", "var t: texture_depth_2d;", "_ = textureDimensions(t);", &entry, 0);
	expect_entry("binding: a kind other than the resource's", "var s: sampler;", "_ = s;", &entry, 0);
	entry.sample = WEBGPU_SAMPLE_UNFILTERABLE_FLOAT;
	expect_entry("binding: an unfilterable float texture", "var t: texture_2d<f32>;", "_ = textureDimensions(t);", &entry, 1);
	entry.sample = WEBGPU_SAMPLE_SINT;
	expect_entry("binding: a sint texture", "var t: texture_2d<i32>;", "_ = textureDimensions(t);", &entry, 1);
	expect_entry("binding: sint for f32", "var t: texture_2d<f32>;", "_ = textureDimensions(t);", &entry, 0);
	entry.sample = WEBGPU_SAMPLE_UINT;
	expect_entry("binding: a uint texture", "var t: texture_2d<u32>;", "_ = textureDimensions(t);", &entry, 1);

	entry = texture_entry(WEBGPU_SAMPLE_DEPTH, WEBGPU_VIEW_2D, 0);
	expect_entry("binding: a depth texture", "var t: texture_depth_2d;", "_ = textureDimensions(t);", &entry, 1);
	expect_entry("binding: depth for f32", "var t: texture_2d<f32>;", "_ = textureDimensions(t);", &entry, 1);
	expect_entry("binding: depth for i32", "var t: texture_2d<i32>;", "_ = textureDimensions(t);", &entry, 0);

	entry = texture_entry(WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_VIEW_2D, 1);
	expect_entry("binding: a multisampled texture", "var t: texture_multisampled_2d<f32>;", "_ = textureDimensions(t);", &entry, 1);
	expect_entry("binding: multisampled for single", "var t: texture_2d<f32>;", "_ = textureDimensions(t);", &entry, 0);
	entry = texture_entry(WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_VIEW_2D, 0);
	expect_entry("binding: single for multisampled", "var t: texture_multisampled_2d<f32>;", "_ = textureDimensions(t);", &entry, 0);

	entry = texture_entry(WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D_ARRAY, 0);
	expect_entry("binding: a 2d-array texture", "var t: texture_2d_array<f32>;", "_ = textureDimensions(t);", &entry, 1);
	expect_entry("binding: 2d-array for 2d", "var t: texture_2d<f32>;", "_ = textureDimensions(t);", &entry, 0);
	entry.dimension = WEBGPU_VIEW_CUBE;
	expect_entry("binding: a cube texture", "var t: texture_cube<f32>;", "_ = textureDimensions(t);", &entry, 1);
	entry.dimension = WEBGPU_VIEW_3D;
	expect_entry("binding: a 3d texture", "var t: texture_3d<f32>;", "_ = textureDimensions(t);", &entry, 1);
	entry.dimension = WEBGPU_VIEW_1D;
	expect_entry("binding: a 1d texture", "var t: texture_1d<f32>;", "_ = textureDimensions(t);", &entry, 1);

	memset(&entry, 0, sizeof(entry));
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.kind = WEBGPU_BINDING_EXTERNAL;
	entry.named = 1;
	expect_entry("binding: an external texture", "var t: texture_external;", "_ = textureDimensions(t);", &entry, 1);
	expect_entry("binding: external for a 2d one", "var t: texture_2d<f32>;", "_ = textureDimensions(t);", &entry, 0);
}

/* The storage texture rows. */
static void
check_storage_textures(
	void)
{
	struct webgpu_layout_entry entry;
	const char *use = "_ = textureDimensions(t);";

	entry = storage_entry(WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_R32FLOAT, WEBGPU_VIEW_2D);
	expect_entry("binding: write-only storage", "var t: texture_storage_2d<r32float, write>;", use, &entry, 1);
	expect_entry("binding: write-only for read_write", "var t: texture_storage_2d<r32float, read_write>;", use, &entry, 0);
	expect_entry("binding: another format", "var t: texture_storage_2d<r32uint, write>;", use, &entry, 0);
	expect_entry("binding: another dimension", "var t: texture_storage_3d<r32float, write>;", use, &entry, 0);
	entry.access = WEBGPU_ACCESS_READ_ONLY;
	expect_entry("binding: read-only storage", "var t: texture_storage_2d<r32float, read>;", use, &entry, 1);
	expect_entry("binding: read-only for write", "var t: texture_storage_2d<r32float, write>;", use, &entry, 0);
	entry.access = WEBGPU_ACCESS_READ_WRITE;
	expect_entry("binding: read-write storage", "var t: texture_storage_2d<r32float, read_write>;", use, &entry, 1);
	expect_entry("binding: read-write for write", "var t: texture_storage_2d<r32float, write>;", use, &entry, 1);
	expect_entry("binding: read-write for read", "var t: texture_storage_2d<r32float, read>;", use, &entry, 0);
}

/* A filtering sampler takes filterable float textures only. */
static void
check_filtering(
	void)
{
	static const char *source =
		"@group(0) @binding(0) var t: texture_2d<f32>;\n@group(0) @binding(1) var s: sampler;\n"
		"@compute @workgroup_size(1) fn main() { _ = textureSampleLevel(t, s, vec2f(0.0), 0.0); }\n";
	static const char *depth =
		"@group(0) @binding(0) var t: texture_depth_2d;\n@group(0) @binding(1) var s: sampler;\n"
		"@compute @workgroup_size(1) fn main() { _ = textureSampleLevel(t, s, vec2f(0.0), 0); }\n";
	struct webgpu_layout_entry entries[2];
	struct webgpu_device *device;
	struct webgpu_group_layout *group;
	struct webgpu_pipeline_layout *layout;
	uint32_t round;
	const char *refusal;

	/* Filterable with filtering, unfilterable with filtering and with non-filtering. */
	for (round = 0; round < 3U; round++) {
		device = open_device(0);
		entries[0] = texture_entry(WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
		entries[1] = sampler_entry(WEBGPU_SAMPLER_BINDING_FILTERING);
		entries[1].binding = 1;
		if (round != 0)
			entries[0].sample = WEBGPU_SAMPLE_UNFILTERABLE_FLOAT;
		if (round == 2)
			entries[1].sampler = WEBGPU_SAMPLER_BINDING_NON_FILTERING;

		refusal = NULL;
		if (round == 1)
			refusal = "filtering sampler";

		group = make_group(device, entries, 2);
		layout = make_layout(device, group);
		expect_pipeline("binding: a sampled pair", device, layout, source, NULL, refusal);
		release_object(&layout->object);
		release_object(&group->object);
		close_device(device);
	}

	/* The default layout of a depth texture with a plain sampler is filtering, which depth is not. */
	device = open_device(0);
	expect_pipeline("binding: auto of a depth texture with a filtering sampler", device, NULL, depth, NULL, "filtering sampler");
	expect_pipeline("binding: auto of a float texture with a sampler", device, NULL, source, NULL, NULL);
	close_device(device);
}

/* The constants of a stage: their names, their values and the ones required. */
static void
check_constants(
	void)
{
	static const char *source =
		"@id(7) override scale: f32 = 1.0;\noverride width: i32 = 1;\noverride flag: bool = false;\noverride count: u32 = 1;\n"
		"override needed: u32;\noverride spare: i32 = 0;\n"
		"var<private> p: f32;\n"
		"@compute @workgroup_size(needed) fn main() { p = scale + f32(width) + f32(flag) + f32(count); }\n";
	static const char *height =
		"override depth: u32;\noverride height: u32 = 2u * depth;\n@compute @workgroup_size(height) fn main() {}\n";
	static const struct {
		const char *name;
		double value;
		const char *refusal;
	} values[] = {
		{"7", 2.0, NULL},
		{"scale", 2.0, "no overridable constant"},
		{"07", 2.0, "no overridable constant"},
		{"nothing", 1.0, "no overridable constant"},
		{"width", -5.5, NULL},
		{"width", 2147483647.0, NULL},
		{"width", 2147483648.0, "does not fit"},
		{"width", -2147483649.0, "does not fit"},
		{"count", -0.5, NULL},
		{"count", -1.0, "does not fit"},
		{"count", 4294967296.0, "does not fit"},
		{"flag", NAN, NULL},
		{"flag", INFINITY, NULL},
		{"width", NAN, "does not fit"},
		{"7", INFINITY, "does not fit"},
		{"7", 3.0e38, NULL},
		{"7", 1.0e39, "does not fit"},
		{"spare", 1.0, NULL},
		{"spare", 3.0e9, "does not fit"}
	};
	struct given constants[3];
	struct webgpu_device *device;
	char label[64];
	size_t index;

	device = open_device(0);
	constants[1].name = "needed";
	constants[1].value = 4;
	constants[2].name = NULL;

	/* Each value beside the one the shader needs. */
	for (index = 0; index < sizeof(values) / sizeof(values[0]); index++) {
		constants[0].name = values[index].name;
		constants[0].value = values[index].value;
		snprintf(label, sizeof(label), "constant: %s case %u", values[index].name, (unsigned)index);
		expect_pipeline(label, device, NULL, source, constants, values[index].refusal);
	}

	/* One without a default must be given; one used by another override's value too. */
	expect_pipeline("constant: the required one is missing", device, NULL, source, NULL, "has no default");
	constants[0].name = "height";
	constants[0].value = 2;
	constants[1].name = NULL;
	expect_pipeline("constant: required by a default", device, NULL, height, constants, "has no default");
	constants[1].name = "depth";
	constants[1].value = 1;
	expect_pipeline("constant: all given", device, NULL, height, constants, NULL);

	close_device(device);
}

/* The default layout of two stages that use one binding. */
static void
check_default_merge(
	void)
{
	struct webgpu_need first;
	struct webgpu_need second;
	struct webgpu_layout_entry expected;

	/* The buffer takes the larger size and both stages see it. */
	memset(&first, 0, sizeof(first));
	first.kind = WEBGPU_BINDING_UNIFORM;
	first.least = 16;
	second = first;
	second.least = 32;
	expected = buffer_entry(WEBGPU_BINDING_UNIFORM, 32);
	expected.visibility = WEBGPU_STAGE_VERTEX | WEBGPU_STAGE_FRAGMENT;
	check_one_merge("default: a uniform buffer of two sizes", &first, &second, &expected);

	/* A float texture sampled by one stage is filterable. */
	memset(&first, 0, sizeof(first));
	first.kind = WEBGPU_BINDING_TEXTURE;
	first.scalar = WEBGPU_SAMPLE_FLOAT;
	first.dimension = WEBGPU_VIEW_2D;
	second = first;
	second.sampled = 1;
	expected = texture_entry(WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	expected.visibility = WEBGPU_STAGE_VERTEX | WEBGPU_STAGE_FRAGMENT;
	check_one_merge("default: unfilterable and filterable float", &first, &second, &expected);

	/* Write-only and read-write of a format that allows it. */
	memset(&first, 0, sizeof(first));
	first.kind = WEBGPU_BINDING_STORAGE_TEXTURE;
	first.format = WEBGPU_FORMAT_R32FLOAT;
	first.dimension = WEBGPU_VIEW_2D;
	first.access = WEBGPU_ACCESS_WRITE_ONLY;
	second = first;
	second.access = WEBGPU_ACCESS_READ_WRITE;
	expected = storage_entry(WEBGPU_ACCESS_READ_WRITE, WEBGPU_FORMAT_R32FLOAT, WEBGPU_VIEW_2D);
	expected.visibility = WEBGPU_STAGE_FRAGMENT;
	check_one_merge("default: a vertex stage cannot write", &first, &second, NULL);
	first.access = WEBGPU_ACCESS_READ_WRITE;
	second.access = WEBGPU_ACCESS_WRITE_ONLY;
	check_one_merge("default: a vertex stage cannot read and write", &first, &second, NULL);

	/* Read-only and write-only do not merge. */
	first.access = WEBGPU_ACCESS_READ_ONLY;
	check_one_merge("default: read and write do not merge", &first, &second, NULL);

	/* Nor do different kinds. */
	memset(&first, 0, sizeof(first));
	first.kind = WEBGPU_BINDING_UNIFORM;
	second = first;
	second.kind = WEBGPU_BINDING_STORAGE_READ;
	check_one_merge("default: a uniform and a storage buffer", &first, &second, NULL);

	/* A group past maxBindGroups. */
	first.group = 4;
	second = first;
	check_one_merge("default: group 4", &first, &second, NULL);
}

/*
 * Makes the default layout of a vertex stage with one need and a fragment
 * stage with another: the entry is expected, or a refusal when expected is
 * NULL.
 */
static void
check_one_merge(
	const char *label,
	const struct webgpu_need *first,
	const struct webgpu_need *second,
	const struct webgpu_layout_entry *expected)
{
	struct webgpu_stage stages[2];
	const uint32_t visibilities[2] = {WEBGPU_STAGE_VERTEX, WEBGPU_STAGE_FRAGMENT};
	struct webgpu_pipeline_layout *layout;
	const struct webgpu_layout_entry *entry;
	struct webgpu_device *device;
	char text[WEBGPU_ERROR_ROOM];
	int error;
	int same;

	device = open_device(0);
	memset(stages, 0, sizeof(stages));
	wb_vector_init(&stages[0].needs, sizeof(struct webgpu_need));
	wb_vector_init(&stages[1].needs, sizeof(struct webgpu_need));
	error = wb_vector_push(&stages[0].needs, first);
	if (error == 0)
		error = wb_vector_push(&stages[1].needs, second);

	test_check(label, error == 0);
	layout = NULL;
	error = webgpu_layout_default(device, 100, stages, visibilities, 2, &layout, text, sizeof(text));
	if (expected == NULL) {
		test_check(label, error == EINVAL && layout == NULL);
	} else {
		test_check(label, error == 0 && layout != NULL);
		if (layout != NULL) {
			entry = webgpu_layout_find(layout->groups[0], 0);
			test_check(label, entry != NULL);
			same = 1;
			if (entry != NULL)
				same = entry->visibility == expected->visibility && entry->kind == expected->kind && entry->least == expected->least && entry->sample == expected->sample && entry->access == expected->access && entry->format == expected->format;

			test_check(label, same);
			test_check(label, layout->groups[0]->exclusive == 100U);
			webgpu_object_release(&layout->object);
		}
	}

	wb_vector_release(&stages[0].needs);
	wb_vector_release(&stages[1].needs);
	close_device(device);
}

/* getBindGroupLayout, and that default layouts of different pipelines are not shared. */
static void
check_group_layouts(
	void)
{
	static const char *source =
		"@group(0) @binding(0) var<uniform> u: vec4<f32>;\n@compute @workgroup_size(1) fn main() { _ = u; }\n";
	struct webgpu_device *device;
	struct webgpu_module *module;
	struct webgpu_compute_pipeline *first;
	struct webgpu_compute_pipeline *second;
	struct webgpu_compute_pipeline *explicit_one;
	struct webgpu_group_layout *got;
	struct webgpu_group_layout *again;
	struct webgpu_group_layout *empty;
	struct webgpu_group_layout *mine;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_layout_entry entry;

	device = open_device(0);
	module = make_module(device, source);
	first = make_pipeline(device, NULL, module, NULL, 0);
	second = make_pipeline(device, NULL, module, NULL, 0);
	test_check("layout: two auto pipelines", first->object.invalid == 0 && second->object.invalid == 0);
	test_check("layout: the entry point's memory is not kept", first->stage.entry == NULL && first->stage.emitted.words == NULL);
	test_check("layout: the needs and the size are kept", first->stage.needs.count == 1 && first->stage.emitted.size[0] == 1U);

	/* A copy of the pipeline's layout, equal in shape to it, and not to the other pipeline's. */
	got = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&first->object, 0, got);
	again = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&second->object, 0, again);
	test_check("layout: the copy is valid", got->object.invalid == 0 && got->count == 1);
	test_check("layout: the copy has the pipeline's shape", got->shape_id == first->layout->groups[0]->shape_id && got->exclusive == first->object.id);
	test_check("layout: default layouts are not equivalent", got->shape_id != again->shape_id);
	release_object(&again->object);

	/* A layout of the page with the same entry is not the pipeline's. */
	entry = buffer_entry(WEBGPU_BINDING_UNIFORM, 16);
	mine = make_group(device, &entry, 1);
	test_check("layout: a default layout is not the page's", mine->shape_id != got->shape_id);
	release_object(&mine->object);

	/* The copy cannot make a pipeline layout. */
	test_forget_replies(&on);
	layout = make_layout(device, got);
	test_check("layout: a default layout is refused in a pipeline layout", layout->object.invalid != 0 && last_reply()->error == WEBGPU_ERROR_VALIDATION);
	release_object(&layout->object);
	release_object(&got->object);

	/* A group without a layout is an empty one of the pipeline's. */
	empty = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&first->object, 3, empty);
	test_check("layout: an empty layout for an unused group", empty->object.invalid == 0 && empty->count == 0 && empty->exclusive == first->object.id);
	release_object(&empty->object);

	/* The index is below maxBindGroups, and the pipeline valid. */
	test_forget_replies(&on);
	got = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&first->object, 4, got);
	test_check("layout: index 4 is refused", got->object.invalid != 0 && last_reply()->error == WEBGPU_ERROR_VALIDATION);
	release_object(&got->object);
	release_object(&second->object);

	/* An explicit layout is shared, so its copy is the page's kind. */
	mine = make_group(device, &entry, 1);
	layout = make_layout(device, mine);
	explicit_one = make_pipeline(device, layout, module, NULL, 0);
	test_check("layout: a pipeline of an explicit layout", explicit_one->object.invalid == 0 && explicit_one->layout == layout);
	got = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&explicit_one->object, 0, got);
	test_check("layout: its copy is equivalent to the page's", got->shape_id == mine->shape_id && got->exclusive == 0);
	release_object(&got->object);
	release_object(&explicit_one->object);
	release_object(&layout->object);
	release_object(&mine->object);

	/* An invalid pipeline has no layouts. */
	release_object(&first->object);
	release_object(&module->object);
	module = make_module(device, source);
	first = make_pipeline(device, NULL, module, NULL, 0);
	first->object.invalid = 1;
	test_forget_replies(&on);
	got = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_pipeline_group_layout(&first->object, 0, got);
	test_check("layout: of an invalid pipeline", got->object.invalid != 0 && last_reply()->error == WEBGPU_ERROR_VALIDATION);
	release_object(&got->object);
	release_object(&first->object);
	release_object(&module->object);

	close_device(device);
}

/* createComputePipelineAsync answers its promise and leaves the scopes alone; the backend's failures. */
static void
check_async(
	void)
{
	static const char *good = "@compute @workgroup_size(1) fn main() {}\n";
	static const char *large = "@compute @workgroup_size(257) fn main() {}\n";
	struct webgpu_device *device;
	struct webgpu_module *module;
	struct webgpu_module *bad;
	struct webgpu_compute_pipeline *pipeline;
	const struct webgpu_reply *reply;

	device = open_device(0);
	module = make_module(device, good);
	bad = make_module(device, large);

	/* Success. */
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, module, NULL, 5);
	reply = last_reply();
	test_check("async: made", on.reply_count == 1 && reply->kind == WEBGPU_REPLY_PIPELINE && reply->error == WEBGPU_ERROR_NONE && reply->token == 5U && pipeline->object.invalid == 0);
	release_object(&pipeline->object);

	/* A validation error goes into the reply, not the scope. */
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, bad, NULL, 6);
	reply = last_reply();
	test_check("async: refused", on.reply_count == 1 && reply->kind == WEBGPU_REPLY_PIPELINE && reply->error == WEBGPU_ERROR_VALIDATION && reply->token == 6U && reply->text != NULL);
	release_object(&pipeline->object);
	test_forget_replies(&on);
	webgpu_errors_pop(device, 7);
	reply = last_reply();
	test_check("async: the scope saw nothing", reply->kind == WEBGPU_REPLY_SCOPE && reply->error == WEBGPU_ERROR_NONE);

	/* What the backend cannot do, or has no memory for, is internal. */
	null_fail(&on.null, NULL_MAKE, 1, ENOTSUP);
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, module, NULL, 8);
	test_check("async: an internal error", last_reply()->error == WEBGPU_ERROR_INTERNAL && pipeline->object.invalid != 0);
	release_object(&pipeline->object);
	null_fail(&on.null, NULL_MAKE, 1, ENOMEM);
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, module, NULL, 0);
	test_check("sync: no memory in the backend is internal", last_reply()->kind == WEBGPU_REPLY_ERROR && last_reply()->error == WEBGPU_ERROR_INTERNAL && pipeline->object.invalid != 0);
	release_object(&pipeline->object);

	/* A lost device rejects nothing. */
	webgpu_device_lose(device, 1, "destroyed");
	test_forget_replies(&on);
	pipeline = make_pipeline(device, NULL, module, NULL, 9);
	reply = last_reply();
	test_check("async: after the loss", reply->kind == WEBGPU_REPLY_PIPELINE && reply->error == WEBGPU_ERROR_NONE && reply->token == 9U && pipeline->object.invalid != 0);
	release_object(&pipeline->object);

	release_object(&module->object);
	release_object(&bad->object);
	close_device(device);
}

/* What a device of the compatibility features alone refuses. */
static void
check_compatibility(
	void)
{
	static const char *plain_depth =
		"@group(0) @binding(0) var t: texture_depth_2d;\n@group(0) @binding(1) var s: sampler;\n"
		"@compute @workgroup_size(1) fn main() { _ = textureSampleLevel(t, s, vec2f(0.0), 0); }\n";
	static const char *loads =
		"@group(0) @binding(0) var t: texture_depth_2d;\n"
		"fn read(d: texture_depth_2d) -> f32 { return textureLoad(d, vec2i(0), 0); }\n"
		"@compute @workgroup_size(1) fn main() { _ = read(t); }\n";
	struct webgpu_layout_entry entries[2];
	struct webgpu_device *device;
	struct webgpu_group_layout *group;
	struct webgpu_pipeline_layout *layout;
	char pairs[4096];
	size_t used;
	int texture;
	int sampler;
	int compatibility;

	/* Six samplers with each of three textures are eighteen pairs, over sixteen. */
	used = 0;
	for (texture = 0; texture < 3; texture++)
		used += (size_t)snprintf(pairs + used, sizeof(pairs) - used, "@group(0) @binding(%d) var t%d: texture_2d<f32>;\n", texture, texture);

	for (sampler = 0; sampler < 6; sampler++)
		used += (size_t)snprintf(pairs + used, sizeof(pairs) - used, "@group(0) @binding(%d) var s%d: sampler;\n", 3 + sampler, sampler);

	used += (size_t)snprintf(pairs + used, sizeof(pairs) - used, "@compute @workgroup_size(1) fn main() {\n");
	for (texture = 0; texture < 3; texture++) {
		for (sampler = 0; sampler < 6; sampler++)
			used += (size_t)snprintf(pairs + used, sizeof(pairs) - used, "_ = textureSampleLevel(t%d, s%d, vec2f(0.0), 0.0);\n", texture, sampler);
	}

	snprintf(pairs + used, sizeof(pairs) - used, "}\n");

	for (compatibility = 0; compatibility < 2; compatibility++) {
		device = open_device(compatibility);
		entries[0] = texture_entry(WEBGPU_SAMPLE_DEPTH, WEBGPU_VIEW_2D, 0);
		entries[1] = sampler_entry(WEBGPU_SAMPLER_BINDING_NON_FILTERING);
		entries[1].binding = 1;
		group = make_group(device, entries, 2);
		layout = make_layout(device, group);
		expect_pipeline("compatibility: depth with a plain sampler", device, layout, plain_depth, NULL, compatibility ? "does not compare" : NULL);
		release_object(&layout->object);
		release_object(&group->object);

		expect_pipeline("compatibility: textureLoad of depth", device, NULL, loads, NULL, compatibility ? "textureLoad" : NULL);
		expect_pipeline("compatibility: eighteen pairs", device, NULL, pairs, NULL, compatibility ? "pairs" : NULL);
		close_device(device);
	}
}

/* The page's side: createShaderModule, createComputePipelineAsync and getBindGroupLayout through the queue. */
static void
check_client(
	void)
{
	static const char *source =
		"override n: u32;\n@group(0) @binding(0) var<storage, read_write> s: array<u32>;\n"
		"@compute @workgroup_size(n) fn go() { s[0] = 1u; }\n";
	struct webgpu_client client;
	struct webgpu_device *device;
	struct webgpu_module *module;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group_layout *group;
	struct webgpu_stage_descriptor stage;
	struct webgpu_constant constant;
	const char text[] = "gon";
	char *copy;
	uint64_t promise;
	int error;

	device = open_device(0);
	webgpu_client_init(&client, client_flush, NULL);
	module = (struct webgpu_module *)webgpu_object_make(WEBGPU_KIND_MODULE);
	pipeline = (struct webgpu_compute_pipeline *)webgpu_object_make(WEBGPU_KIND_COMPUTE_PIPELINE);
	group = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	copy = malloc(strlen(source) + 1U);
	strcpy(copy, source);
	error = webgpu_client_module_create(&client, module, device, copy, strlen(source), NULL);
	test_check("client: a module", error == 0);

	/* The names of the entry point and of the constant are in one text. */
	memset(&stage, 0, sizeof(stage));
	stage.module = module;
	stage.text = text;
	stage.entry = 0;
	stage.entry_length = 2;
	stage.entry_given = 1;
	constant.name = 2;
	constant.length = 1;
	constant.value = 3;
	stage.constants = &constant;
	stage.constant_count = 1;
	promise = 0;
	error = webgpu_client_compute_pipeline_create(&client, pipeline, device, NULL, &stage, "p", &promise);
	test_check("client: createComputePipelineAsync", error == 0 && promise != 0);
	error = webgpu_client_pipeline_group_layout(&client, &pipeline->object, 0, group);
	test_check("client: getBindGroupLayout", error == 0);
	webgpu_client_flush(&client);
	test_check("client: the pipeline is made", pipeline->object.invalid == 0 && pipeline->stage.emitted.size[0] == 3U);
	test_check("client: the layout is filled", group->object.invalid == 0 && group->count == 1);

	webgpu_client_release_object(&client, &module->object);
	webgpu_client_release_object(&client, &pipeline->object);
	webgpu_client_release_object(&client, &group->object);
	webgpu_client_flush(&client);
	webgpu_client_finish(&client);
	close_device(device);
}

/* Fails each allocation of making an auto pipeline and its layouts in turn: nothing leaks and the errors are internal. */
static void
check_memory(
	void)
{
	static const char *source =
		"override n: u32 = 2;\n@group(0) @binding(0) var<uniform> u: vec4<f32>;\n@group(1) @binding(0) var<storage, read_write> s: array<u32>;\n"
		"var<workgroup> w: array<u32, n>;\n@compute @workgroup_size(n) fn main() { _ = u; w[0] = 1u; s[0] = w[0]; }\n";
	struct webgpu_device *device;
	struct webgpu_module *module;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_group_layout *group;
	struct webgpu_stage_descriptor stage;
	struct webgpu_constant constant;
	long countdown;
	int pending;

	/* The constant n of the source is 4. */
	memset(&stage, 0, sizeof(stage));
	constant.name = 0;
	constant.length = 1;
	constant.value = 4;
	stage.text = "n";
	stage.constants = &constant;
	stage.constant_count = 1;

	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		device = open_device(0);
		module = make_module(device, source);
		test_forget_replies(&on);

		/* The handles are made before the failure is armed, as a page's thread does. */
		pipeline = (struct webgpu_compute_pipeline *)webgpu_object_make(WEBGPU_KIND_COMPUTE_PIPELINE);
		group = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
		stage.module = module;
		test_allocation_fail(countdown);
		webgpu_compute_pipeline_create(device, pipeline, NULL, &stage, "pipeline", 0);
		webgpu_pipeline_group_layout(&pipeline->object, 1, group);

		pending = test_allocation_pending();
		test_allocation_fail(0);
		release_object(&group->object);
		release_object(&pipeline->object);
		release_object(&module->object);
		close_device(device);
		if (pending != 0)
			break;
	}

	test_check("pipeline: the sweep of allocations ran to its end", countdown < SWEEP_MOST);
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

/* The shapes of the pipelines' descriptors. */
static void
check_forms(
	void)
{
	struct webgpu_device *device;

	device = open_device(0);
	check_form_pairs(device);
	check_form_sharing(device);
	check_form_dynamic(device);
	check_form_stages(device);
	test_check("form: none left on the device", device->forms.count == 0U);
	close_device(device);
}

/*
 * A texture and a sampler of two groups go in the higher set; a texture used
 * with two samplers makes two descriptors, in the order of the samplers'
 * bindings.
 */
static void
check_form_pairs(
	struct webgpu_device *device)
{
	static const char *across =
		"@group(0) @binding(2) var t: texture_2d<f32>;\n"
		"@group(1) @binding(0) var s: sampler;\n"
		"@group(0) @binding(5) var<storage, read_write> o: array<vec4<f32>, 1>;\n"
		"@compute @workgroup_size(1) fn main() { o[0] = textureSampleLevel(t, s, vec2<f32>(0.0), 0.0); }\n";
	static const char *twice =
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(3) var late: sampler;\n"
		"@group(0) @binding(1) var early: sampler;\n"
		"@group(0) @binding(2) var<storage, read_write> o: array<vec4<f32>, 1>;\n"
		"@compute @workgroup_size(1) fn main() { o[0] = textureSampleLevel(t, late, vec2<f32>(0.0), 0.0) + textureSampleLevel(t, early, vec2<f32>(0.0), 0.0); }\n";
	struct webgpu_module *module;
	struct webgpu_compute_pipeline *pipeline;
	const struct webgpu_form *form;
	const struct wgsl_binding *rows;
	size_t index;
	int numbered;
	int right;

	/* Across groups: the buffer in set 0, the pair in set 1, which looks into group 0. */
	module = make_module(device, across);
	pipeline = make_pipeline(device, NULL, module, NULL, 0);
	form = pipeline->form;
	test_check("form: across groups is made", pipeline->object.invalid == 0 && form != NULL && form->entries.count == 2U);
	if (form != NULL && form->entries.count == 2U) {
		right = form_entry_is(form, 0U, 0U, 0U, 0U, 1U, UINT32_MAX);
		test_check("form: the buffer is in its group's set", right);
		right = form_entry_is(form, 1U, 1U, 0U, 0U, 0U, 0U);
		test_check("form: the pair is in the higher set", right && form_entry(form, 1U)->sampler_group == 1U);
		test_check("form: the sets begin", form->first[0] == 0U && form->first[1] == 1U && form->first[2] == 2U && form->first[4] == 2U);
		test_check("form: set 1 looks into group 0", form->sees[0] == 0U && form->sees[1] == 1U);
		test_check("form: compute uses them", form_entry(form, 0U)->stages == WEBGPU_STAGE_COMPUTE && form_entry(form, 1U)->stages == WEBGPU_STAGE_COMPUTE);
	}

	/* The translation was told the numbers: the pair's row in set 1, the buffer's in set 0. */
	rows = pipeline->stage.bindings.items;
	numbered = pipeline->stage.bindings.count == 2U;
	for (index = 0; index < pipeline->stage.bindings.count; index++) {
		if (rows[index].sampler != 0U && (rows[index].set != 1U || rows[index].binding != 0U))
			numbered = 0;
		if (rows[index].sampler == 0U && (rows[index].set != 0U || rows[index].binding != 0U))
			numbered = 0;
	}
	test_check("form: the rows of the stage are numbered", numbered);
	release_object(&pipeline->object);
	release_object(&module->object);

	/* Two samplers: two pairs before the buffer of binding 2. */
	module = make_module(device, twice);
	pipeline = make_pipeline(device, NULL, module, NULL, 0);
	form = pipeline->form;
	test_check("form: two pairs", pipeline->object.invalid == 0 && form != NULL && form->entries.count == 3U);
	if (form != NULL && form->entries.count == 3U) {
		right = form_entry_is(form, 0U, 0U, 0U, 0U, 0U, 1U);
		test_check("form: the earlier sampler's pair first", right);
		right = form_entry_is(form, 1U, 0U, 1U, 0U, 0U, 3U);
		test_check("form: the later sampler's pair second", right);
		right = form_entry_is(form, 2U, 0U, 2U, 0U, 2U, UINT32_MAX);
		test_check("form: the buffer after them", right);
	}
	release_object(&pipeline->object);
	release_object(&module->object);
	test_forget_replies(&on);
}

/*
 * Bindings and groups with gaps are numbered from 0 in each set; the same
 * shape is one on the device, and a read-only buffer is not the same as a
 * uniform one.
 */
static void
check_form_sharing(
	struct webgpu_device *device)
{
	static const char *first_source =
		"@group(2) @binding(3) var<storage, read_write> b: array<u32, 1>;\n"
		"@group(0) @binding(7) var<uniform> a: vec4<f32>;\n"
		"@group(2) @binding(1) var<storage, read> c: array<u32, 1>;\n"
		"@compute @workgroup_size(1) fn main() { b[0] = c[0] + u32(a.x); }\n";
	static const char *renamed_source =
		"@group(2) @binding(1) var<storage, read> source_words: array<u32, 1>;\n"
		"@group(2) @binding(3) var<storage, read_write> target_words: array<u32, 1>;\n"
		"@group(0) @binding(7) var<uniform> scale: vec4<f32>;\n"
		"@compute @workgroup_size(1) fn main() { target_words[0] = source_words[0] * u32(scale.y); }\n";
	static const char *other_source =
		"@group(2) @binding(3) var<storage, read_write> b: array<u32, 1>;\n"
		"@group(0) @binding(7) var<storage, read> a: array<vec4<f32>, 1>;\n"
		"@group(2) @binding(1) var<storage, read> c: array<u32, 1>;\n"
		"@compute @workgroup_size(1) fn main() { b[0] = c[0] + u32(a[0].x); }\n";
	struct webgpu_module *modules[3];
	struct webgpu_compute_pipeline *pipelines[3];
	const struct webgpu_form *form;
	uint32_t index;
	int right;

	modules[0] = make_module(device, first_source);
	modules[1] = make_module(device, renamed_source);
	modules[2] = make_module(device, other_source);
	for (index = 0; index < 3U; index++)
		pipelines[index] = make_pipeline(device, NULL, modules[index], NULL, 0);

	form = pipelines[0]->form;
	test_check("form: gaps are made", pipelines[0]->object.invalid == 0 && form != NULL && form->entries.count == 3U);
	if (form != NULL && form->entries.count == 3U) {
		right = form_entry_is(form, 0U, 0U, 0U, 0U, 0U, UINT32_MAX);
		test_check("form: set 0 from 0", right);
		right = form_entry_is(form, 1U, 2U, 0U, 2U, 0U, UINT32_MAX);
		test_check("form: set 2 from 0 by binding", right);
		right = form_entry_is(form, 2U, 2U, 1U, 2U, 1U, UINT32_MAX);
		test_check("form: set 2 second", right);
		test_check("form: set 1 is empty", form->first[1] == 1U && form->first[2] == 1U && form->first[3] == 3U && form->first[4] == 3U);
	}

	test_check("form: the same shape is one", pipelines[1]->form == form && form != NULL && form->uses == 2U);
	test_check("form: another type is another shape", pipelines[2]->form != form && pipelines[2]->form != NULL);
	test_check("form: two shapes on the device", device->forms.count == 2U);
	release_object(&pipelines[1]->object);
	test_check("form: a shape stays while one uses it", form != NULL && form->uses == 1U && device->forms.count == 2U);
	release_object(&pipelines[0]->object);
	release_object(&pipelines[2]->object);
	for (index = 0; index < 3U; index++)
		release_object(&modules[index]->object);
	test_forget_replies(&on);
}

/*
 * The dynamic offsets of a set come in the order of its bindings, without those
 * of buffers the shader does not use.
 */
static void
check_form_dynamic(
	struct webgpu_device *device)
{
	static const char *source =
		"@group(0) @binding(4) var<uniform> d: vec4<f32>;\n"
		"@group(0) @binding(2) var<uniform> plain: vec4<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> s: array<vec4<f32>, 1>;\n"
		"@compute @workgroup_size(1) fn main() { s[0] = d + plain; }\n";
	static const uint32_t given[3] = {100U, 200U, 300U};
	struct webgpu_layout_entry entries[4];
	struct webgpu_group_layout *group;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_module *module;
	struct webgpu_compute_pipeline *pipeline;
	const struct webgpu_form *form;
	uint32_t offsets[4];
	uint32_t count;

	/* Binding 0 is dynamic and unused; the group's offsets are those of bindings 0, 1 and 4. */
	entries[0] = buffer_entry(WEBGPU_BINDING_UNIFORM, 16);
	entries[0].dynamic = 1;
	entries[1] = buffer_entry(WEBGPU_BINDING_STORAGE, 16);
	entries[1].binding = 1;
	entries[1].dynamic = 1;
	entries[2] = buffer_entry(WEBGPU_BINDING_UNIFORM, 16);
	entries[2].binding = 2;
	entries[3] = buffer_entry(WEBGPU_BINDING_UNIFORM, 16);
	entries[3].binding = 4;
	entries[3].dynamic = 1;
	group = make_group(device, entries, 4);
	layout = make_layout(device, group);
	module = make_module(device, source);
	pipeline = make_pipeline(device, layout, module, NULL, 0);
	form = pipeline->form;
	test_check("form: dynamic buffers", pipeline->object.invalid == 0 && form != NULL && form->entries.count == 3U);
	if (form != NULL && form->entries.count == 3U) {
		test_check("form: the offsets' places", form_entry(form, 0U)->offset_from == 1U && form_entry(form, 2U)->offset_from == 2U);
		test_check("form: the dynamic ones", form_entry(form, 0U)->dynamic == 1U && form_entry(form, 1U)->dynamic == 0U && form_entry(form, 2U)->dynamic == 1U);
		count = webgpu_run_offsets(form, 0U, given, offsets);
		test_check("form: the offsets used, in the order of the bindings", count == 2U && offsets[0] == 200U && offsets[1] == 300U);
	}

	release_object(&pipeline->object);
	release_object(&module->object);
	release_object(&layout->object);
	release_object(&group->object);
	test_forget_replies(&on);
}

/* Two stages of one pipeline: what both use is one descriptor of both. */
static void
check_form_stages(
	struct webgpu_device *device)
{
	static const char *source =
		"@group(0) @binding(0) var<uniform> u: vec4<f32>;\n"
		"@group(1) @binding(0) var t: texture_2d<f32>;\n"
		"@group(1) @binding(1) var s: sampler;\n"
		"@vertex fn vs() -> @builtin(position) vec4<f32> { return u; }\n"
		"@fragment fn fs() -> @location(0) vec4<f32> { return textureSample(t, s, u.xy); }\n";
	struct webgpu_layout_entry entries[2];
	struct webgpu_group_layout *groups[2];
	struct webgpu_pipeline_layout_descriptor descriptor;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_module *module;
	struct webgpu_stage_descriptor stage_descriptor;
	struct webgpu_stage stages[2];
	struct webgpu_form *form;
	const struct wgsl_binding *rows;
	char text[WEBGPU_ERROR_ROOM];
	size_t index;
	int numbered;
	int first;
	int second;
	int error;

	/* The layout of the two groups. */
	entries[0] = buffer_entry(WEBGPU_BINDING_UNIFORM, 16);
	entries[0].visibility = WEBGPU_STAGE_VERTEX | WEBGPU_STAGE_FRAGMENT;
	groups[0] = make_group(device, entries, 1);
	entries[0] = texture_entry(WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	entries[0].visibility = WEBGPU_STAGE_FRAGMENT;
	entries[1] = sampler_entry(WEBGPU_SAMPLER_BINDING_FILTERING);
	entries[1].binding = 1;
	entries[1].visibility = WEBGPU_STAGE_FRAGMENT;
	groups[1] = make_group(device, entries, 2);
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.groups = groups;
	descriptor.count = 2;
	layout = (struct webgpu_pipeline_layout *)webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
	webgpu_pipeline_layout_create(device, layout, &descriptor);

	/* A vertex and a fragment stage of the one module. */
	module = make_module(device, source);
	memset(stages, 0, sizeof(stages));
	memset(&stage_descriptor, 0, sizeof(stage_descriptor));
	stage_descriptor.module = module;
	stage_descriptor.text = "";
	first = webgpu_stage_check(device, WEBGPU_STAGE_VERTEX, &stage_descriptor, layout, &stages[0], text, sizeof(text));
	second = webgpu_stage_check(device, WEBGPU_STAGE_FRAGMENT, &stage_descriptor, layout, &stages[1], text, sizeof(text));
	test_check("form: both stages pass", first == 0 && second == 0);

	form = NULL;
	error = EINVAL;
	if (first == 0 && second == 0)
		error = webgpu_form_make(device, layout, stages, 2U, &form);
	test_check("form: of two stages", error == 0 && form != NULL && form->entries.count == 2U);
	if (form != NULL && form->entries.count == 2U) {
		test_check("form: what both use has both stages", form_entry(form, 0U)->stages == (WEBGPU_STAGE_VERTEX | WEBGPU_STAGE_FRAGMENT));
		test_check("form: the fragment's pair alone", form_entry(form, 1U)->set == 1U && form_entry(form, 1U)->stages == WEBGPU_STAGE_FRAGMENT);

		/* The uniform is set 0 in the rows of both stages, the pair set 1. */
		numbered = 1;
		for (index = 0; index < stages[0].bindings.count; index++) {
			rows = stages[0].bindings.items;
			if (rows[index].set != 0U || rows[index].binding != 0U)
				numbered = 0;
		}
		for (index = 0; index < stages[1].bindings.count; index++) {
			rows = stages[1].bindings.items;
			if (rows[index].set != (rows[index].sampler != 0U ? 1U : 0U) || rows[index].binding != 0U)
				numbered = 0;
		}
		test_check("form: both stages' rows are numbered", numbered && stages[0].bindings.count == 1U && stages[1].bindings.count == 2U);
		webgpu_form_drop(device, form);
	}

	webgpu_stage_release(&stages[0]);
	webgpu_stage_release(&stages[1]);
	release_object(&module->object);
	release_object(&layout->object);
	release_object(&groups[0]->object);
	release_object(&groups[1]->object);
	test_forget_replies(&on);
}

/* One entry of a shape. */
static const struct webgpu_form_entry *
form_entry(
	const struct webgpu_form *form,
	uint32_t index)
{
	return wb_vector_at(&form->entries, index);
}

/* Whether an entry has these numbers and these places in the layouts. */
static int
form_entry_is(
	const struct webgpu_form *form,
	uint32_t index,
	uint32_t set,
	uint32_t binding,
	uint32_t group,
	uint32_t place,
	uint32_t sampler_place)
{
	const struct webgpu_form_entry *entry;

	entry = form_entry(form, index);
	return entry->set == set && entry->binding == binding && entry->group == group && entry->place == place && entry->sampler_place == sampler_place;
}
