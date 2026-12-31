/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the descriptors of WebGPU's Vulkan code
 * (libbrowser/webgpu/run-sets.c) on lavapipe: a dispatch through sets of every
 * buffer type, dynamic or not, finding a set made before, one bind group at two
 * set numbers, the set of a bind group used longest ago going, pools used again, and shapes beyond the GPU refused before
 * anything is made.  The objects are the device layer's on a run's backend; the
 * validation layer checks each set against the shader's SPIR-V.
 */

#include "browser-webgpu-run-test.h"

#include "webgpu/run-internal.h"

#include "webgpu/buffer.h"
#include "webgpu/device.h"
#include "webgpu/group.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "webgpu/pipeline.h"
#include "webgpu/session.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The shapes one bind group is used with, one more than it remembers. */
#define SHAPES		9U

/* The combinations made and released, and how often the batches are waited for. */
#define COMBINATIONS	1000U
#define WAIT_EVERY	16U

/* The calls the wrappers stand in front of, under the linker's names. */
VkResult __real_vkAllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *sets);
VkResult __real_vkCreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo *info, const VkAllocationCallbacks *allocator, VkDescriptorPool *pool);
VkResult __real_vkCreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *allocator, VkDescriptorSetLayout *layout);
VkResult __real_vkCreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info, const VkAllocationCallbacks *allocator, VkPipelineLayout *layout);
VkResult __wrap_vkAllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *sets);
VkResult __wrap_vkCreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo *info, const VkAllocationCallbacks *allocator, VkDescriptorPool *pool);
VkResult __wrap_vkCreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *allocator, VkDescriptorSetLayout *layout);
VkResult __wrap_vkCreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info, const VkAllocationCallbacks *allocator, VkPipelineLayout *layout);

/* The calls counted so far. */
static unsigned sets_allocated;
static unsigned pools_made;
static unsigned layouts_made;

/* The run, the session on it and its device. */
static struct webgpu_run run;
static struct webgpu_session session;
static struct webgpu_device *device;

static int set_up(void);
static void tear_down(void);
static int drop_reply(void *context, const struct webgpu_reply *reply);
static void test_dispatch(void);
static void test_twice(void);
static void test_evict(void);
static void test_reuse(void);
static void test_refused(void);
static void test_close_alive(void);
static void test_extended_format(void);
static struct webgpu_buffer *make_buffer(uint64_t size, uint32_t usage);
static struct webgpu_group_layout *make_group_layout(const struct webgpu_layout_entry *entries, uint32_t count);
static struct webgpu_group *make_group(struct webgpu_group_layout *layout, struct webgpu_buffer **buffers, uint32_t count, uint64_t size);
static struct webgpu_pipeline_layout *make_pipeline_layout(struct webgpu_group_layout **groups, uint32_t count);
static struct webgpu_compute_pipeline *make_pipeline(struct webgpu_pipeline_layout *layout, const char *source);
static struct webgpu_layout_entry buffer_entry(uint32_t binding, uint8_t kind, uint8_t dynamic);
static void settle(void);
static int dispatch(VkPipeline pipeline, const struct webgpu_form *form, struct webgpu_group **groups, const uint32_t *const *offsets, struct webgpu_buffer *result, struct webgpu_buffer *second, struct webgpu_buffer *back);
static void everything_barrier(VkCommandBuffer command);

/* Runs the checks of the descriptors. */
void
run_sets_checks(void)
{
	int ready;

	ready = set_up();
	if (!ready)
		return;
	test_dispatch();
	test_twice();
	test_evict();
	test_reuse();
	test_refused();
	test_extended_format();
	test_close_alive();
}

/* vkAllocateDescriptorSets, counted. */
VkResult
__wrap_vkAllocateDescriptorSets(
	VkDevice device_handle,
	const VkDescriptorSetAllocateInfo *info,
	VkDescriptorSet *sets)
{
	VkResult result;

	sets_allocated++;
	result = __real_vkAllocateDescriptorSets(device_handle, info, sets);

	return result;
}

/* vkCreateDescriptorPool, counted. */
VkResult
__wrap_vkCreateDescriptorPool(
	VkDevice device_handle,
	const VkDescriptorPoolCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkDescriptorPool *pool)
{
	VkResult result;

	pools_made++;
	result = __real_vkCreateDescriptorPool(device_handle, info, allocator, pool);

	return result;
}

/* vkCreateDescriptorSetLayout, counted. */
VkResult
__wrap_vkCreateDescriptorSetLayout(
	VkDevice device_handle,
	const VkDescriptorSetLayoutCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkDescriptorSetLayout *layout)
{
	VkResult result;

	layouts_made++;
	result = __real_vkCreateDescriptorSetLayout(device_handle, info, allocator, layout);

	return result;
}

/* vkCreatePipelineLayout, counted. */
VkResult
__wrap_vkCreatePipelineLayout(
	VkDevice device_handle,
	const VkPipelineLayoutCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkPipelineLayout *layout)
{
	VkResult result;

	layouts_made++;
	result = __real_vkCreatePipelineLayout(device_handle, info, allocator, layout);

	return result;
}

/* Opens a run and a device of the device layer on it. */
static int
set_up(void)
{
	struct webgpu_run_options options;
	struct webgpu_device_descriptor descriptor;
	int error;

	memset(&options, 0, sizeof(options));
	memset(&run, 0, sizeof(run));
	error = webgpu_run_device_open(&options, &run);
	run_check(error == 0, "a run for the descriptors opens");
	if (error != 0)
		return 0;

	webgpu_session_init(&session, &webgpu_run_backend, &run, drop_reply, NULL);
	session.features = run.features;
	session.limits = run.offered;
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&session, device, 1U, 2U, &descriptor);

	return 1;
}

/* Releases the session and closes the run, as the run does at its end. */
static void
tear_down(void)
{
	webgpu_object_release(&device->object);
	webgpu_session_release(&session);
}

/* The replies own their text and data. */
static int
drop_reply(
	void *context,
	const struct webgpu_reply *reply)
{
	UNUSED_PARAMETER(context);
	free(reply->text);
	free(reply->data);

	return 0;
}

/*
 * A dispatch that reads a uniform, a read-only and a read-write buffer and
 * their dynamic kinds, in the four sets of the shader; the same combination is
 * found again without an allocation.
 */
static void
test_dispatch(void)
{
	static const char *source =
		"@group(0) @binding(0) var<uniform> u: vec4<u32>;\n"
		"@group(0) @binding(1) var<uniform> ud: vec4<u32>;\n"
		"@group(1) @binding(0) var<storage, read> r: array<u32, 4>;\n"
		"@group(1) @binding(1) var<storage, read> rd: array<u32, 4>;\n"
		"@group(2) @binding(0) var<storage, read_write> w: array<u32, 4>;\n"
		"@group(3) @binding(0) var<storage, read_write> wd: array<u32, 4>;\n"
		"@compute @workgroup_size(1) fn main() { w[0] = u.x + ud.x * 10u + r[0] * 100u + rd[0] * 1000u; wd[0] = w[0] + 1u; }\n";
	static const uint32_t dynamic[1] = {256U};
	struct webgpu_layout_entry entries[2];
	struct webgpu_group_layout *group_layouts[4];
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_buffer *uniforms;
	struct webgpu_buffer *read_only;
	struct webgpu_buffer *writes[2];
	struct webgpu_buffer *back;
	struct webgpu_buffer *pair[2];
	struct webgpu_group *groups[4];
	const uint32_t *offsets[4];
	VkPipeline made;
	VkDescriptorSet first;
	VkDescriptorSet again;
	uint32_t value;
	uint32_t index;
	unsigned before;
	int error;

	/* Set 0: two uniforms; set 1: two read-only; sets 2 and 3: one written each. */
	entries[0] = buffer_entry(0U, WEBGPU_BINDING_UNIFORM, 0U);
	entries[1] = buffer_entry(1U, WEBGPU_BINDING_UNIFORM, 1U);
	group_layouts[0] = make_group_layout(entries, 2U);
	entries[0] = buffer_entry(0U, WEBGPU_BINDING_STORAGE_READ, 0U);
	entries[1] = buffer_entry(1U, WEBGPU_BINDING_STORAGE_READ, 1U);
	group_layouts[1] = make_group_layout(entries, 2U);
	entries[0] = buffer_entry(0U, WEBGPU_BINDING_STORAGE, 0U);
	group_layouts[2] = make_group_layout(entries, 1U);
	entries[0] = buffer_entry(0U, WEBGPU_BINDING_STORAGE, 1U);
	group_layouts[3] = make_group_layout(entries, 1U);
	layout = make_pipeline_layout(group_layouts, 4U);
	pipeline = make_pipeline(layout, source);
	run_check(pipeline->form != NULL && pipeline->form->entries.count == 6U, "the shape of the four sets");
	if (pipeline->form == NULL)
		return;

	/* The buffers and the groups over their first 16 bytes. */
	uniforms = make_buffer(512U, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_COPY_DST);
	read_only = make_buffer(512U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST);
	writes[0] = make_buffer(16U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	writes[1] = make_buffer(512U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(32U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	pair[0] = uniforms;
	pair[1] = uniforms;
	groups[0] = make_group(group_layouts[0], pair, 2U, 16U);
	pair[0] = read_only;
	pair[1] = read_only;
	groups[1] = make_group(group_layouts[1], pair, 2U, 16U);
	groups[2] = make_group(group_layouts[2], &writes[0], 1U, 16U);
	groups[3] = make_group(group_layouts[3], &writes[1], 1U, 16U);

	/* The uniform at 0 and 256, the read-only words at 0 and 256. */
	value = 1U;
	error = webgpu_run_backend.write(&run, uniforms, 0U, &value, 4U);
	run_check(error == 0, "a uniform write");
	value = 2U;
	(void)webgpu_run_backend.write(&run, uniforms, 256U, &value, 4U);
	value = 3U;
	(void)webgpu_run_backend.write(&run, read_only, 0U, &value, 4U);
	value = 4U;
	(void)webgpu_run_backend.write(&run, read_only, 256U, &value, 4U);

	/* The pipeline the run made of it. */
	run_check(pipeline->object.invalid == 0, "the pipeline");
	if (pipeline->object.invalid != 0)
		return;
	made = webgpu_run_pipeline_of(&pipeline->object);

	/* The dispatch, with the offsets the dynamic bindings were given. */
	offsets[0] = dynamic;
	offsets[1] = dynamic;
	offsets[2] = NULL;
	offsets[3] = dynamic;
	error = dispatch(made, pipeline->form, groups, offsets, writes[0], writes[1], back);
	run_check(error == 0, "the dispatch through the sets");
	error = webgpu_run_backend.read(&run, back, 0U, 4U, &value);
	run_check(error == 0 && value == 4321U, "the shader read each buffer where its set says");
	error = webgpu_run_backend.read(&run, back, 16U, 4U, &value);
	run_check(error == 0 && value == 4322U, "the dynamic written buffer got the word at its offset");

	/* The same combination again is the same set, with nothing allocated. */
	before = sets_allocated;
	for (index = 0U; index < 4U; index++) {
		(void)webgpu_run_set(&run, pipeline->form, index, groups, &first);
		(void)webgpu_run_set(&run, pipeline->form, index, groups, &again);
		run_check(first != VK_NULL_HANDLE && first == again, "a set is found again");
	}
	run_check(sets_allocated == before, "finding a set allocates none");

	/* The groups' sets go to the retire queue; the shape goes with the pipeline. */
	for (index = 0U; index < 4U; index++) {
		webgpu_object_release(&groups[index]->object);
		webgpu_object_release(&group_layouts[index]->object);
	}
	webgpu_object_release(&pipeline->object);
	webgpu_object_release(&layout->object);
	webgpu_object_release(&uniforms->object);
	webgpu_object_release(&read_only->object);
	webgpu_object_release(&writes[0]->object);
	webgpu_object_release(&writes[1]->object);
	webgpu_object_release(&back->object);
	settle();
}

/*
 * One bind group at sets 0 and 1 of one shape has a set for each number, and
 * the shader reads it through both.
 */
static void
test_twice(void)
{
	static const char *source =
		"@group(0) @binding(0) var<storage, read> a: array<u32, 4>;\n"
		"@group(1) @binding(0) var<storage, read> b: array<u32, 4>;\n"
		"@group(2) @binding(0) var<storage, read_write> w: array<u32, 4>;\n"
		"@group(3) @binding(0) var<storage, read_write> wd: array<u32, 4>;\n"
		"@compute @workgroup_size(1) fn main() { w[0] = a[0] + b[0] * 10u; wd[0] = w[0] + 1u; }\n";
	static const uint32_t dynamic[1] = {256U};
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *group_layouts[4];
	struct webgpu_pipeline_layout *layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_buffer *read_only;
	struct webgpu_buffer *writes[2];
	struct webgpu_buffer *back;
	struct webgpu_group *groups[4];
	const uint32_t *offsets[4];
	VkDescriptorSet sets[2];
	VkDescriptorSet again;
	uint32_t value;
	uint32_t index;
	int error;

	/* Sets 0 and 1 of one layout, sets 2 and 3 written. */
	entry = buffer_entry(0U, WEBGPU_BINDING_STORAGE_READ, 0U);
	group_layouts[0] = make_group_layout(&entry, 1U);
	group_layouts[1] = group_layouts[0];
	entry = buffer_entry(0U, WEBGPU_BINDING_STORAGE, 0U);
	group_layouts[2] = make_group_layout(&entry, 1U);
	entry = buffer_entry(0U, WEBGPU_BINDING_STORAGE, 1U);
	group_layouts[3] = make_group_layout(&entry, 1U);
	layout = make_pipeline_layout(group_layouts, 4U);
	pipeline = make_pipeline(layout, source);
	run_check(pipeline->form != NULL && pipeline->object.invalid == 0, "a shape with one layout twice");
	if (pipeline->form == NULL || pipeline->object.invalid != 0)
		return;

	/* The buffers, and one bind group for both of the first two sets. */
	read_only = make_buffer(16U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST);
	writes[0] = make_buffer(16U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	writes[1] = make_buffer(512U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	back = make_buffer(32U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	groups[0] = make_group(group_layouts[0], &read_only, 1U, 16U);
	groups[1] = groups[0];
	groups[2] = make_group(group_layouts[2], &writes[0], 1U, 16U);
	groups[3] = make_group(group_layouts[3], &writes[1], 1U, 16U);
	value = 6U;
	error = webgpu_run_backend.write(&run, read_only, 0U, &value, 4U);
	run_check(error == 0, "a write of the buffer read twice");

	/* The shader reads the word through both set numbers. */
	offsets[0] = NULL;
	offsets[1] = NULL;
	offsets[2] = NULL;
	offsets[3] = dynamic;
	error = dispatch(webgpu_run_pipeline_of(&pipeline->object), pipeline->form, groups, offsets, writes[0], writes[1], back);
	run_check(error == 0, "the dispatch with one group twice");
	error = webgpu_run_backend.read(&run, back, 0U, 4U, &value);
	run_check(error == 0 && value == 66U, "both set numbers read the group's buffer");

	/* Each number has its own set, found again by the number. */
	for (index = 0U; index < 2U; index++)
		(void)webgpu_run_set(&run, pipeline->form, index, groups, &sets[index]);
	run_check(sets[0] != VK_NULL_HANDLE && sets[1] != VK_NULL_HANDLE && sets[0] != sets[1], "a set for each number");
	(void)webgpu_run_set(&run, pipeline->form, 1U, groups, &again);
	run_check(again == sets[1], "the set of the second number is found again");

	/* The groups' sets go to the retire queue; the shape goes with the pipeline. */
	webgpu_object_release(&groups[0]->object);
	webgpu_object_release(&groups[2]->object);
	webgpu_object_release(&groups[3]->object);
	webgpu_object_release(&group_layouts[0]->object);
	webgpu_object_release(&group_layouts[2]->object);
	webgpu_object_release(&group_layouts[3]->object);
	webgpu_object_release(&pipeline->object);
	webgpu_object_release(&layout->object);
	webgpu_object_release(&read_only->object);
	webgpu_object_release(&writes[0]->object);
	webgpu_object_release(&writes[1]->object);
	webgpu_object_release(&back->object);
	settle();
}

/*
 * A bind group used with nine shapes remembers eight: the one used longest ago
 * goes, the others are found again.
 */
static void
test_evict(void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *group_layout;
	struct webgpu_compute_pipeline *pipelines[SHAPES];
	struct webgpu_buffer *buffer;
	struct webgpu_group *groups[4];
	VkDescriptorSet set;
	char source[1024];
	char more[256];
	uint32_t index;
	uint32_t extra;
	unsigned before;
	size_t used;
	int error;

	/* One storage buffer of group 0, which every shape binds. */
	entry = buffer_entry(0U, WEBGPU_BINDING_STORAGE, 0U);
	group_layout = make_group_layout(&entry, 1U);
	buffer = make_buffer(16U, WEBGPU_BUFFER_STORAGE);
	memset(groups, 0, sizeof(groups));
	groups[0] = make_group(group_layout, &buffer, 1U, 16U);

	/* Nine shapes: shape k has k + 1 uniforms of group 1 besides. */
	for (index = 0U; index < SHAPES; index++) {
		used = 0U;
		for (extra = 0U; extra <= index; extra++) {
			(void)snprintf(source + used, sizeof(source) - used, "@group(1) @binding(%u) var<uniform> u%u: vec4<u32>;\n", (unsigned)extra, (unsigned)extra);
			used = strlen(source);
		}
		(void)snprintf(source + used, sizeof(source) - used, "@group(0) @binding(0) var<storage, read_write> o: array<u32, 4>;\n@compute @workgroup_size(1) fn main() { var t = 0u;");
		used = strlen(source);
		for (extra = 0U; extra <= index; extra++) {
			(void)snprintf(more, sizeof(more), " t += u%u.x;", (unsigned)extra);
			(void)snprintf(source + used, sizeof(source) - used, "%s", more);
			used = strlen(source);
		}
		(void)snprintf(source + used, sizeof(source) - used, " o[0] = t; }\n");
		pipelines[index] = make_pipeline(NULL, source);
		run_check(pipelines[index]->form != NULL, "a shape of nine");
		if (pipelines[index]->form == NULL)
			return;
	}

	/* Each shape makes its own set of the group. */
	before = sets_allocated;
	for (index = 0U; index < SHAPES; index++) {
		error = webgpu_run_set(&run, pipelines[index]->form, 0U, groups, &set);
		run_check(error == 0 && set != VK_NULL_HANDLE, "a set of the group for a shape");
	}
	run_check(sets_allocated == before + SHAPES, "nine shapes, nine sets");

	/*
	 * The last is remembered; the first went and is made again, which drops
	 * the second.  A set found again is the one used last, so the fourth goes
	 * before the third.
	 */
	before = sets_allocated;
	(void)webgpu_run_set(&run, pipelines[SHAPES - 1U]->form, 0U, groups, &set);
	run_check(sets_allocated == before, "the newest set is remembered");
	(void)webgpu_run_set(&run, pipelines[0]->form, 0U, groups, &set);
	run_check(sets_allocated == before + 1U, "the oldest set had gone");
	(void)webgpu_run_set(&run, pipelines[2]->form, 0U, groups, &set);
	run_check(sets_allocated == before + 1U, "the third set stays");
	(void)webgpu_run_set(&run, pipelines[1]->form, 0U, groups, &set);
	run_check(sets_allocated == before + 2U, "the second went when the first came back");
	(void)webgpu_run_set(&run, pipelines[2]->form, 0U, groups, &set);
	run_check(sets_allocated == before + 2U, "the third set, used since, stays");
	(void)webgpu_run_set(&run, pipelines[3]->form, 0U, groups, &set);
	run_check(sets_allocated == before + 3U, "the fourth, used longest ago, went");

	webgpu_object_release(&groups[0]->object);
	for (index = 0U; index < SHAPES; index++)
		webgpu_object_release(&pipelines[index]->object);
	webgpu_object_release(&group_layout->object);
	webgpu_object_release(&buffer->object);
	settle();
}

/* A thousand bind groups, each with a set, then released: their sets' room is used again. */
static void
test_reuse(void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *group_layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_buffer *buffer;
	struct webgpu_group *groups[4];
	VkDescriptorSet set;
	uint32_t index;
	unsigned before;
	int wrong;
	int error;

	entry = buffer_entry(0U, WEBGPU_BINDING_STORAGE, 0U);
	group_layout = make_group_layout(&entry, 1U);
	buffer = make_buffer(16U, WEBGPU_BUFFER_STORAGE);
	pipeline = make_pipeline(NULL, "@group(0) @binding(0) var<storage, read_write> o: array<u32, 4>;\n@compute @workgroup_size(1) fn main() { o[1] = 7u; }\n");
	run_check(pipeline->form != NULL, "a shape for one group");
	if (pipeline->form == NULL)
		return;
	memset(groups, 0, sizeof(groups));

	before = pools_made;
	wrong = 0;
	for (index = 0U; index < COMBINATIONS; index++) {
		groups[0] = make_group(group_layout, &buffer, 1U, 16U);
		error = webgpu_run_set(&run, pipeline->form, 0U, groups, &set);
		if (error != 0 || set == VK_NULL_HANDLE)
			wrong++;
		webgpu_object_release(&groups[0]->object);
		if (index % WAIT_EVERY == 0U)
			settle();
	}
	run_check(wrong == 0, "a thousand sets");
	run_check(pools_made <= before + 1U, "the pools are used again");

	webgpu_object_release(&pipeline->object);
	webgpu_object_release(&group_layout->object);
	webgpu_object_release(&buffer->object);
	settle();
}

/*
 * A shape beyond the GPU's limits is refused with a sentence before anything is
 * made; a set with a texture is refused until textures run on the GPU.
 */
static void
test_refused(void)
{
	static const char *buffers =
		"@group(0) @binding(0) var<storage, read_write> a: array<u32, 4>;\n"
		"@group(0) @binding(1) var<storage, read_write> b: array<u32, 4>;\n"
		"@compute @workgroup_size(1) fn main() { a[0] = b[0]; }\n";
	static const char *pair =
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"@group(0) @binding(2) var<storage, read_write> o: array<vec4<f32>, 1>;\n"
		"@compute @workgroup_size(1) fn main() { o[0] = textureSampleLevel(t, s, vec2<f32>(0.0), 0.0); }\n";
	struct webgpu_compute_pipeline *first;
	struct webgpu_compute_pipeline *second;
	VkPhysicalDeviceLimits kept;
	const char *why;
	unsigned before;
	int found;
	int error;

	/* Pipelines a GPU of these limits cannot bind are refused at their making. */
	kept = run.limits;
	run.limits.maxPerStageDescriptorStorageBuffers = 1U;
	run.limits.maxDescriptorSetSamplers = 0U;
	first = make_pipeline(NULL, buffers);
	second = make_pipeline(NULL, pair);
	run_check(first->form != NULL && second->form != NULL, "two shapes to refuse");
	if (first->form == NULL || second->form == NULL)
		return;
	run_check(first->object.invalid != 0 && second->object.invalid != 0, "their pipelines are refused");

	/* One storage buffer a stage is one too few. */
	run.limits = kept;
	run.limits.maxPerStageDescriptorStorageBuffers = 1U;
	before = layouts_made;
	why = "";
	error = webgpu_run_form_native(&run, first->form, &why);
	found = strstr(why, "storage buffers") != NULL;
	run_check(error == ENOTSUP && found, "too many storage buffers in a stage");

	/* So is one resource in all. */
	run.limits = kept;
	run.limits.maxPerStageResources = 1U;
	why = "";
	error = webgpu_run_form_native(&run, first->form, &why);
	found = strstr(why, "resources") != NULL;
	run_check(error == ENOTSUP && found, "too many resources in a stage");

	/* And no sampler for a texture and a sampler. */
	run.limits = kept;
	run.limits.maxDescriptorSetSamplers = 0U;
	why = "";
	error = webgpu_run_form_native(&run, second->form, &why);
	found = strstr(why, "combinations of a texture and a sampler") != NULL;
	run_check(error == ENOTSUP && found, "too many pairs of a texture and a sampler");
	run_check(layouts_made == before && first->form->native == NULL, "nothing is made for a refused shape");
	run.limits = kept;

	/* A set with a texture is refused for now. */
	error = webgpu_run_form_native(&run, second->form, &why);
	run_check(error == 0, "the layouts of a shape with a texture are made");

	webgpu_object_release(&first->object);
	webgpu_object_release(&second->object);
	settle();
}

/*
 * On a GPU without the extended storage formats, a shape of a two-channel
 * format is refused also when a shape like it of a core format was made
 * first.
 */
static void
test_extended_format(void)
{
	static const char *const core =
		"@group(0) @binding(0) var t: texture_storage_2d<r32float, write>;\n"
		"@compute @workgroup_size(1) fn main() { textureStore(t, vec2u(), vec4f()); }\n";
	static const char *const extended =
		"@group(0) @binding(0) var t: texture_storage_2d<rg32float, write>;\n"
		"@compute @workgroup_size(1) fn main() { textureStore(t, vec2u(), vec4f()); }\n";
	struct webgpu_compute_pipeline *first;
	struct webgpu_compute_pipeline *second;
	struct webgpu_compute_pipeline *third;
	uint8_t kept;

	kept = run.extended_formats;
	run.extended_formats = 0U;
	first = make_pipeline(NULL, core);
	run_check(first->object.invalid == 0, "a storage texture of a core format");
	second = make_pipeline(NULL, extended);
	run_check(second->object.invalid != 0, "a format the GPU cannot store is refused after a core one of its shape");
	run.extended_formats = 1U;
	third = make_pipeline(NULL, extended);
	run_check(third->object.invalid == 0, "the same shader on a GPU that stores the format");
	run.extended_formats = kept;

	webgpu_object_release(&first->object);
	webgpu_object_release(&second->object);
	webgpu_object_release(&third->object);
	settle();
}

/* A group and a shape still alive when the run closes are left with nothing of it. */
static void
test_close_alive(void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *group_layout;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_buffer *buffer;
	struct webgpu_group *groups[4];
	VkDescriptorSet set;
	int error;

	entry = buffer_entry(0U, WEBGPU_BINDING_STORAGE, 0U);
	group_layout = make_group_layout(&entry, 1U);
	buffer = make_buffer(16U, WEBGPU_BUFFER_STORAGE);
	pipeline = make_pipeline(NULL, "@group(0) @binding(0) var<storage, read_write> o: array<u32, 4>;\n@compute @workgroup_size(1) fn main() { o[2] = 1u; }\n");
	run_check(pipeline->form != NULL, "a shape for one group");
	if (pipeline->form == NULL)
		return;
	memset(groups, 0, sizeof(groups));
	groups[0] = make_group(group_layout, &buffer, 1U, 16U);
	error = webgpu_run_set(&run, pipeline->form, 0U, groups, &set);
	run_check(error == 0 && set != VK_NULL_HANDLE, "a set that is alive at the close");

	webgpu_run_buffers_close(&run);
	webgpu_run_device_close(&run);
	run_check(run.sets == NULL && pipeline->form->native == NULL && groups[0]->object.native == NULL, "the close leaves nothing of the run");
	run_check(run.pipelines == NULL && pipeline->object.native == NULL, "the close destroys the pipelines left");

	webgpu_object_release(&groups[0]->object);
	webgpu_object_release(&pipeline->object);
	webgpu_object_release(&group_layout->object);
	webgpu_object_release(&buffer->object);
	tear_down();
}

/* A buffer of the device layer on the run. */
static struct webgpu_buffer *
make_buffer(
	uint64_t size,
	uint32_t usage)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_buffer *buffer;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	buffer = (struct webgpu_buffer *)webgpu_object_make(WEBGPU_KIND_BUFFER);
	webgpu_buffer_create(device, buffer, &descriptor);
	run_check(buffer->object.invalid == 0, "a buffer for the sets");

	return buffer;
}

/* A bind group layout of these entries. */
static struct webgpu_group_layout *
make_group_layout(
	const struct webgpu_layout_entry *entries,
	uint32_t count)
{
	struct webgpu_group_layout_descriptor descriptor;
	struct webgpu_group_layout *layout;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.entries = entries;
	descriptor.count = count;
	layout = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_group_layout_create(device, layout, &descriptor);
	run_check(layout->object.invalid == 0, "a group layout for the sets");

	return layout;
}

/* A bind group of buffers at bindings 0, 1, ... over their first bytes. */
static struct webgpu_group *
make_group(
	struct webgpu_group_layout *layout,
	struct webgpu_buffer **buffers,
	uint32_t count,
	uint64_t size)
{
	struct webgpu_binding_value values[4];
	struct webgpu_group *group;
	uint32_t index;

	memset(values, 0, sizeof(values));
	for (index = 0U; index < count; index++) {
		values[index].binding = index;
		values[index].resource = &buffers[index]->object;
		values[index].size = size;
	}
	group = (struct webgpu_group *)webgpu_object_make(WEBGPU_KIND_GROUP);
	webgpu_group_create(device, group, layout, values, count, "group");
	run_check(group->object.invalid == 0, "a bind group for the sets");

	return group;
}

/* A pipeline layout of these groups. */
static struct webgpu_pipeline_layout *
make_pipeline_layout(
	struct webgpu_group_layout **groups,
	uint32_t count)
{
	struct webgpu_pipeline_layout_descriptor descriptor;
	struct webgpu_pipeline_layout *layout;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.groups = groups;
	descriptor.count = count;
	layout = (struct webgpu_pipeline_layout *)webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
	webgpu_pipeline_layout_create(device, layout, &descriptor);
	run_check(layout->object.invalid == 0, "a pipeline layout for the sets");

	return layout;
}

/*
 * A compute pipeline of the device layer, made on the run.
 */
static struct webgpu_compute_pipeline *
make_pipeline(
	struct webgpu_pipeline_layout *layout,
	const char *source)
{
	struct webgpu_stage_descriptor stage;
	struct webgpu_module *module;
	struct webgpu_compute_pipeline *pipeline;
	char *copy;
	size_t length;

	length = strlen(source);
	copy = malloc(length + 1U);
	memcpy(copy, source, length + 1U);
	module = (struct webgpu_module *)webgpu_object_make(WEBGPU_KIND_MODULE);
	webgpu_module_create(device, module, copy, length, "shader");
	webgpu_module_ready(module);

	memset(&stage, 0, sizeof(stage));
	stage.module = module;
	stage.text = "";
	pipeline = (struct webgpu_compute_pipeline *)webgpu_object_make(WEBGPU_KIND_COMPUTE_PIPELINE);
	webgpu_compute_pipeline_create(device, pipeline, layout, &stage, "pipeline", 0U);
	webgpu_object_release(&module->object);

	return pipeline;
}

/* One buffer entry of a group layout, seen by the compute stage. */
static struct webgpu_layout_entry
buffer_entry(
	uint32_t binding,
	uint8_t kind,
	uint8_t dynamic)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.binding = binding;
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.kind = kind;
	entry.named = 1;
	entry.dynamic = dynamic;
	entry.least = 16U;

	return entry;
}

/* Sends what is recorded and takes it as over, so that what waits for it goes. */
static void
settle(void)
{
	VkCommandBuffer command;
	int error;

	error = webgpu_run_record(&run, &command);
	if (error == 0)
		error = webgpu_run_send(&run);
	if (error == 0)
		error = webgpu_run_drain(&run, WEBGPU_RUN_WAIT_MOST);
	run_check(error == 0, "a batch is waited for");
	webgpu_run_finished(&run, run.submitted);
}

/* Binds the sets of the groups, dispatches once, and copies both written buffers back. */
static int
dispatch(
	VkPipeline pipeline,
	const struct webgpu_form *form,
	struct webgpu_group **groups,
	const uint32_t *const *offsets,
	struct webgpu_buffer *result,
	struct webgpu_buffer *second,
	struct webgpu_buffer *back)
{
	VkDescriptorSet sets[4];
	VkCommandBuffer command;
	VkBufferCopy copy;
	uint32_t given[8];
	uint32_t count;
	uint32_t index;
	int error;

	error = webgpu_run_record(&run, &command);
	if (error != 0)
		return error;

	/* What was written before is read. */
	everything_barrier(command);
	vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	for (index = 0U; index < 4U; index++) {
		error = webgpu_run_set(&run, (struct webgpu_form *)form, index, groups, &sets[index]);
		if (error != 0)
			return error;
		count = webgpu_run_offsets(form, index, offsets[index], given);
		vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, webgpu_run_form_layout(form), index, 1U, &sets[index], count, given);
	}
	vkCmdDispatch(command, 1U, 1U, 1U);
	everything_barrier(command);

	/* The first words of both written buffers, the second at its dynamic offset. */
	memset(&copy, 0, sizeof(copy));
	copy.size = 4U;
	vkCmdCopyBuffer(command, webgpu_run_buffer_of(&result->object), webgpu_run_buffer_of(&back->object), 1U, &copy);
	copy.srcOffset = 256U;
	copy.dstOffset = 16U;
	vkCmdCopyBuffer(command, webgpu_run_buffer_of(&second->object), webgpu_run_buffer_of(&back->object), 1U, &copy);
	everything_barrier(command);

	error = webgpu_run_send(&run);
	if (error != 0)
		return error;
	error = webgpu_run_drain(&run, WEBGPU_RUN_WAIT_MOST);
	if (error != 0)
		return error;
	webgpu_run_finished(&run, run.submitted);

	/* Succeeded: the buffer read back holds what the shader wrote. */
	return 0;
}

/* Every write before is seen by everything after. */
static void
everything_barrier(
	VkCommandBuffer command)
{
	VkMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
}
