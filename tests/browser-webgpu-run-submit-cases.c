/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the batches, the staging memory and the retiring of WebGPU's
 * Vulkan code (libbrowser/webgpu/run-submit.c, run-staging.c, run-retire.c) on
 * lavapipe.  The validation layer, which the script counts, is what sees an
 * object destroyed while a batch still uses it and what is left when the
 * device goes.
 */

#include "browser-webgpu-run-test.h"

#include "webgpu/run-internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MIB		((uint64_t)1024U * 1024U)

/* The rounds of the round trip, its largest size, and the readbacks kept unchecked at once. */
#define ROUNDS		1000U
#define LARGEST		(8U * 1024U * 1024U)
#define PENDING		8U

/* One round trip that is sent and not checked yet. */
struct pending {
	VkBuffer device_buffer;
	VkBuffer back_buffer;
	struct webgpu_memory device_memory;
	struct webgpu_memory back_memory;
	uint32_t size;
	uint32_t seed;
	uint64_t serial;
};

/*
 * Failures and watching put in place of the Vulkan calls (the script links
 * with --wrap): the submits to refuse or slow, the answer put in place of a
 * wait's, the fences waited for and the buffer whose destroy is watched, with
 * how many waits were done when it went.  The threads of a run share the first
 * four, which are read and written atomically.
 */
static unsigned submits_refused;
static unsigned submit_delay;
static int wait_answer;
static unsigned waits_done;
static VkBuffer watched_buffer;
static unsigned watched_destroyed;
static unsigned waits_at_destroy;

/* The calls the wrappers stand in front of, under the linker's names. */
VkResult __real_vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);
VkResult __real_vkWaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout);
void __real_vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *allocator);
VkResult __wrap_vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);
VkResult __wrap_vkWaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout);
void __wrap_vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *allocator);

/* A compute shader that does nothing: void main() with a local size of 1. */
static const uint32_t nothing_shader[] = {
	0x07230203U, 0x00010000U, 0U, 5U, 0U,
	0x00020011U, 1U,
	0x0003000eU, 0U, 1U,
	0x0005000fU, 5U, 1U, 0x6e69616dU, 0U,
	0x00060010U, 1U, 17U, 1U, 1U, 1U,
	0x00020013U, 2U,
	0x00030021U, 3U, 2U,
	0x00050036U, 2U, 1U, 0U, 3U,
	0x000200f8U, 4U,
	0x000100fdU,
	0x00010038U
};

static int open_run(struct webgpu_run *run);
static int buffer_make(struct webgpu_run *run, uint64_t size, VkBufferUsageFlags usage, enum webgpu_memory_kind kind, VkBuffer *buffer, struct webgpu_memory *memory);
static void transfer_barrier(VkCommandBuffer command);
static void pattern_fill(uint8_t *bytes, uint32_t size, uint32_t seed);
static void pending_check(struct webgpu_run *run, struct pending *pending, unsigned *wrong);
static void test_batches(struct webgpu_run *run);
static void test_roundtrip(struct webgpu_run *run);
static void test_staging_most(struct webgpu_run *run);
static void test_places(struct webgpu_run *run);
static void test_retire(struct webgpu_run *run);
static void test_retire_without_memory(struct webgpu_run *run);
static void test_close(void);
static void test_lost(void);
static void test_refused_submit(int without_memory);
static int in_flight_then_refused(struct webgpu_run *run, VkBuffer *buffer, struct webgpu_memory *memory);

/* Runs the checks of the batches, the staging memory and the retiring. */
void
run_submit_checks(void)
{
	struct webgpu_run run;
	int opened;

	/* The checks that share one run. */
	opened = open_run(&run);
	if (!opened)
		return;
	test_batches(&run);
	test_roundtrip(&run);
	test_places(&run);
	test_staging_most(&run);
	test_retire(&run);
	test_retire_without_memory(&run);
	webgpu_run_device_close(&run);
	run_check(run.memory_used == 0U && run.allocations == 0U, "closing gives all memory back");

	/* Closing with work in flight, and after a loss. */
	test_close();
	test_lost();
	test_refused_submit(0);
	test_refused_submit(1);
}

/* Sets the answer every wait gives after it. */
void
run_inject_wait(
	VkResult result)
{
	__atomic_store_n(&wait_answer, (int)result, __ATOMIC_SEQ_CST);
}

/* Sets how long each submit sleeps first. */
void
run_inject_submit_delay(
	unsigned microseconds)
{
	__atomic_store_n(&submit_delay, microseconds, __ATOMIC_SEQ_CST);
}

/* Sets how many of the next submits are refused. */
void
run_inject_submit_refusals(
	unsigned count)
{
	__atomic_store_n(&submits_refused, count, __ATOMIC_SEQ_CST);
}

/* vkQueueSubmit, refused for want of memory while submits_refused is left. */
VkResult
__wrap_vkQueueSubmit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	unsigned refused;
	unsigned delay;
	VkResult result;

	delay = __atomic_load_n(&submit_delay, __ATOMIC_SEQ_CST);
	if (delay != 0U)
		(void)usleep(delay);
	refused = __atomic_load_n(&submits_refused, __ATOMIC_SEQ_CST);
	if (refused > 0U) {
		__atomic_sub_fetch(&submits_refused, 1U, __ATOMIC_SEQ_CST);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	result = __real_vkQueueSubmit(queue, count, submits, fence);

	return result;
}

/* vkWaitForFences, counting the waits that ended with the work over. */
VkResult
__wrap_vkWaitForFences(
	VkDevice device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 all,
	uint64_t timeout)
{
	VkResult result;
	VkResult answer;

	/* The real wait runs first, so that the layer sees the work over. */
	result = __real_vkWaitForFences(device, count, fences, all, timeout);
	if (result == VK_SUCCESS)
		__atomic_add_fetch(&waits_done, 1U, __ATOMIC_SEQ_CST);

	answer = (VkResult)__atomic_load_n(&wait_answer, __ATOMIC_SEQ_CST);
	if (answer != VK_SUCCESS)
		return answer;

	return result;
}

/* vkDestroyBuffer, noting when the watched buffer goes. */
void
__wrap_vkDestroyBuffer(
	VkDevice device,
	VkBuffer buffer,
	const VkAllocationCallbacks *allocator)
{
	if (buffer != VK_NULL_HANDLE && buffer == watched_buffer) {
		watched_destroyed++;
		waits_at_destroy = __atomic_load_n(&waits_done, __ATOMIC_SEQ_CST);
	}

	__real_vkDestroyBuffer(device, buffer, allocator);
}

/* Opens a run on lavapipe. */
static int
open_run(
	struct webgpu_run *run)
{
	struct webgpu_run_options options;
	int error;

	memset(&options, 0, sizeof(options));
	options.origin = "https://example.com";
	memset(run, 0, sizeof(*run));
	error = webgpu_run_device_open(&options, run);
	run_check(error == 0, "a run for the batches");
	if (error != 0)
		return 0;

	return 1;
}

/* Makes a buffer with memory of a kind. */
static int
buffer_make(
	struct webgpu_run *run,
	uint64_t size,
	VkBufferUsageFlags usage,
	enum webgpu_memory_kind kind,
	VkBuffer *buffer,
	struct webgpu_memory *memory)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkResult result;
	int error;

	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = size;
	create.usage = usage;
	result = vkCreateBuffer(run->device, &create, NULL, buffer);
	run_check(result == VK_SUCCESS, "a buffer");
	if (result != VK_SUCCESS)
		return 0;
	vkGetBufferMemoryRequirements(run->device, *buffer, &requirements);
	error = webgpu_memory_take(run, &requirements, kind, memory);
	run_check(error == 0, "memory for a buffer");
	if (error != 0) {
		vkDestroyBuffer(run->device, *buffer, NULL);
		return 0;
	}
	result = vkBindBufferMemory(run->device, *buffer, memory->memory, memory->offset);
	run_check(result == VK_SUCCESS, "a buffer bound");

	return 1;
}

/* Lets the next copy read and write what the earlier ones wrote. */
static void
transfer_barrier(
	VkCommandBuffer command)
{
	VkMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
}

/* Writes bytes that follow from a seed. */
static void
pattern_fill(
	uint8_t *bytes,
	uint32_t size,
	uint32_t seed)
{
	uint32_t index;

	for (index = 0U; index < size; index++)
		bytes[index] = (uint8_t)((index * 31U + seed) ^ (index >> 11));
}

/* Waits for a round trip, compares what came back and retires its buffers. */
static void
pending_check(
	struct webgpu_run *run,
	struct pending *pending,
	unsigned *wrong)
{
	VkMappedMemoryRange range;
	uint8_t *expected;
	int error;
	int differs;

	error = webgpu_run_batch_wait(run, pending->serial, 30000U);
	run_check(error == 0, "a round trip finishes");
	webgpu_run_finished(run, pending->serial);
	if ((pending->back_memory.flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0U) {
		memset(&range, 0, sizeof(range));
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = pending->back_memory.memory;
		range.offset = pending->back_memory.offset;
		range.size = pending->back_memory.size;
		(void)vkInvalidateMappedMemoryRanges(run->device, 1U, &range);
	}

	expected = malloc(pending->size);
	run_check(expected != NULL, "memory to compare with");
	if (expected != NULL) {
		pattern_fill(expected, pending->size, pending->seed);
		differs = memcmp(expected, pending->back_memory.mapped, pending->size);
		if (differs != 0)
			(*wrong)++;
		free(expected);
	}

	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)pending->device_buffer, &pending->device_memory);
	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)pending->back_buffer, &pending->back_memory);
	pending->size = 0U;
}

/* The numbers of the batches, the reuse of their slots and the most in flight. */
static void
test_batches(
	struct webgpu_run *run)
{
	VkCommandBuffer command;
	VkCommandBuffer again;
	unsigned index;
	uint64_t most;
	int error;

	/* Nothing recorded sends nothing. */
	error = webgpu_run_send(run);
	run_check(error == 0 && run->submitted == 0U && run->recording == 1U, "nothing is not sent");

	/* One batch: the same command buffer until it is sent. */
	error = webgpu_run_record(run, &command);
	run_check(error == 0 && command != VK_NULL_HANDLE, "a batch is recorded");
	error = webgpu_run_record(run, &again);
	run_check(error == 0 && again == command, "the same batch");
	error = webgpu_run_send(run);
	run_check(error == 0 && run->submitted == 1U && run->recording == 2U && !run->open, "it is sent");
	error = webgpu_run_batch_wait(run, 1U, 30000U);
	run_check(error == 0 && run->completed == 0U, "a wait does not take it as over");
	webgpu_run_finished(run, 1U);
	run_check(run->completed == 1U, "finished takes it as over");
	webgpu_run_finished(run, 100U);
	run_check(run->completed == 1U, "nothing past the sent is over");

	/* Forty batches with no wait: never more than eight in flight. */
	most = 0U;
	for (index = 0U; index < 40U; index++) {
		error = webgpu_run_record(run, &command);
		run_check(error == 0, "a batch in a row");
		error = webgpu_run_send(run);
		run_check(error == 0, "sent in a row");
		if (run->submitted - run->completed > most)
			most = run->submitted - run->completed;
	}
	run_check(most == WEBGPU_RUN_IN_FLIGHT, "eight in flight at most");

	/* A wait for the batch being recorded sends it first. */
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "a batch to wait for");
	error = webgpu_run_batch_wait(run, run->recording, 30000U);
	run_check(error == 0 && !run->open && run->submitted == 42U, "the wait sends it");
	webgpu_run_finished(run, run->submitted);
	run_check(run->completed == 42U, "all are over");
}

/* Staging to a buffer to a readback buffer, a thousand times at sizes from 1 byte to 8 MiB. */
static void
test_roundtrip(
	struct webgpu_run *run)
{
	static struct pending pendings[PENDING];
	struct webgpu_staging place;
	struct pending *pending;
	VkCommandBuffer command;
	VkBufferCopy copy;
	uint32_t state;
	uint32_t round;
	uint32_t size;
	unsigned wrong;
	int error;
	int made;

	state = 7U;
	wrong = 0U;
	for (round = 0U; round < ROUNDS; round++) {
		/* Most sizes are small; the first and second are the two ends. */
		state = state * 1103515245U + 12345U;
		size = 1U + (state >> 8) % (1U << (1U + (state % 23U)));
		if (size > LARGEST)
			size = LARGEST;
		if (round == 0U)
			size = 1U;
		if (round == 1U)
			size = LARGEST;

		pending = &pendings[round % PENDING];
		if (pending->size != 0U)
			pending_check(run, pending, &wrong);
		made = buffer_make(run, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &pending->device_buffer, &pending->device_memory);
		if (!made)
			return;
		made = buffer_make(run, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_READBACK, &pending->back_buffer, &pending->back_memory);
		if (!made)
			return;

		error = webgpu_run_staging(run, size, 4U, &place);
		run_check(error == 0, "a staging place");
		if (error != 0)
			return;
		pattern_fill(place.mapped, size, round);
		error = webgpu_run_record(run, &command);
		run_check(error == 0, "a batch for the round");
		copy.srcOffset = place.offset;
		copy.dstOffset = 0U;
		copy.size = size;
		vkCmdCopyBuffer(command, place.buffer, pending->device_buffer, 1U, &copy);
		transfer_barrier(command);
		copy.srcOffset = 0U;
		vkCmdCopyBuffer(command, pending->device_buffer, pending->back_buffer, 1U, &copy);
		pending->size = size;
		pending->seed = round;
		pending->serial = run->recording;
		error = webgpu_run_send(run);
		run_check(error == 0, "a round is sent");
	}
	for (round = 0U; round < PENDING; round++) {
		if (pendings[round].size != 0U)
			pending_check(run, &pendings[round], &wrong);
	}
	run_check(wrong == 0U, "every round trip comes back as written");
}

/* Places of one batch: aligned, apart from each other and in the batch that holds them. */
static void
test_places(
	struct webgpu_run *run)
{
	static struct webgpu_staging places[64];
	static VkDeviceSize sizes[64];
	VkDeviceSize alignment;
	uint32_t index;
	uint32_t other;
	unsigned overlapping;
	int error;

	overlapping = 0U;
	for (index = 0U; index < 64U; index++) {
		alignment = (VkDeviceSize)1U << (index % 9U);
		sizes[index] = 1U + index * 5000U;
		error = webgpu_run_staging(run, sizes[index], alignment, &places[index]);
		run_check(error == 0 && places[index].offset % alignment == 0U && places[index].mapped != NULL, "a place is aligned and mapped");
		if (error != 0)
			return;
		memset(places[index].mapped, (int)index, (size_t)sizes[index]);
		for (other = 0U; other < index; other++) {
			if (places[other].buffer != places[index].buffer)
				continue;
			if (places[index].offset < places[other].offset + sizes[other] && places[other].offset < places[index].offset + sizes[index])
				overlapping++;
		}
	}
	run_check(overlapping == 0U, "no two places of a batch overlap");
	run_check(run->open, "the places open their batch");
	error = webgpu_run_batch_wait(run, run->recording, 30000U);
	run_check(error == 0, "the batch of the places ends");
	webgpu_run_finished(run, run->submitted);
	run_check(webgpu_run_staging_held(run) == 0U, "nothing is held after it");
}

/* 200 MiB written one after another, and a place larger than the most: the held memory stays within the most and one place. */
static void
test_staging_most(
	struct webgpu_run *run)
{
	struct webgpu_staging place;
	struct webgpu_memory memory;
	VkBuffer buffer;
	VkCommandBuffer command;
	VkBufferCopy copy;
	VkDeviceSize size;
	uint64_t held;
	uint64_t peak;
	uint64_t written;
	uint64_t before;
	uint32_t index;
	int error;
	int made;

	made = buffer_make(run, 4U * MIB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &buffer, &memory);
	if (!made)
		return;
	before = run->completed;
	peak = 0U;
	written = 0U;
	for (index = 0U; written < 200U * MIB; index++) {
		/* The shared buffers' places first, then places of their own. */
		size = MIB;
		if (written >= 100U * MIB)
			size = 4U * MIB;
		error = webgpu_run_staging(run, size, 4U, &place);
		run_check(error == 0, "a place in a long write");
		if (error != 0)
			break;
		memset(place.mapped, (int)index, (size_t)size);
		error = webgpu_run_record(run, &command);
		run_check(error == 0, "a batch in a long write");
		copy.srcOffset = place.offset;
		copy.dstOffset = 0U;
		copy.size = size;
		transfer_barrier(command);
		vkCmdCopyBuffer(command, place.buffer, buffer, 1U, &copy);
		written += size;
		held = webgpu_run_staging_held(run);
		if (held > peak)
			peak = held;
		run_check(held <= WEBGPU_RUN_STAGING_MOST + size, "the held memory stays within the most and one place");
	}
	run_check(run->completed > before, "the most makes the run wait");
	printf("staging: peak held %llu MiB\n", (unsigned long long)(peak / MIB));

	/* One place larger than the most: everything else is waited for first. */
	error = webgpu_run_staging(run, 80U * MIB, 1U, &place);
	run_check(error == 0, "a place larger than the most");
	if (error == 0) {
		held = webgpu_run_staging_held(run);
		run_check(held == 80U * MIB, "it is held alone");
		memset(place.mapped, 1, (size_t)(80U * MIB));
	}
	error = webgpu_run_batch_wait(run, run->recording, 30000U);
	run_check(error == 0, "the long write ends");
	webgpu_run_finished(run, run->submitted);
	run_check(webgpu_run_staging_held(run) == 0U, "nothing is held after the long write");
	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &memory);
}

/* One object of every kind, used by the batch being recorded, retired before it is sent. */
static void
test_retire(
	struct webgpu_run *run)
{
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo set_create;
	VkPipelineLayoutCreateInfo layout_create;
	VkShaderModuleCreateInfo module_create;
	VkComputePipelineCreateInfo pipeline_create;
	VkDescriptorPoolCreateInfo pool_create;
	VkDescriptorPoolSize pool_size;
	VkDescriptorSetAllocateInfo set_allocate;
	VkImageCreateInfo image_create;
	VkImageViewCreateInfo view_create;
	VkSamplerCreateInfo sampler_create;
	VkQueryPoolCreateInfo query_create;
	VkWriteDescriptorSet write;
	VkDescriptorImageInfo image_info;
	VkImageMemoryBarrier barrier;
	VkMemoryRequirements requirements;
	VkClearColorValue clear;
	VkImageSubresourceRange range;
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout pipeline_layout;
	VkShaderModule module;
	VkPipeline pipeline;
	VkDescriptorPool pool;
	VkDescriptorSet set;
	VkImage image;
	VkImageView view;
	VkSampler sampler;
	VkQueryPool query;
	VkBuffer buffer;
	VkBuffer lone;
	struct webgpu_memory image_memory;
	struct webgpu_memory buffer_memory;
	struct webgpu_memory lone_memory;
	VkCommandBuffer command;
	uint64_t used;
	VkResult result;
	int error;
	int made;

	/* The set layout, pipeline layout and pipeline. */
	memset(&binding, 0, sizeof(binding));
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1U;
	binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	memset(&set_create, 0, sizeof(set_create));
	set_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_create.bindingCount = 1U;
	set_create.pBindings = &binding;
	result = vkCreateDescriptorSetLayout(run->device, &set_create, NULL, &set_layout);
	run_check(result == VK_SUCCESS, "a set layout");
	memset(&layout_create, 0, sizeof(layout_create));
	layout_create.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_create.setLayoutCount = 1U;
	layout_create.pSetLayouts = &set_layout;
	result = vkCreatePipelineLayout(run->device, &layout_create, NULL, &pipeline_layout);
	run_check(result == VK_SUCCESS, "a pipeline layout");
	memset(&module_create, 0, sizeof(module_create));
	module_create.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module_create.codeSize = sizeof(nothing_shader);
	module_create.pCode = nothing_shader;
	result = vkCreateShaderModule(run->device, &module_create, NULL, &module);
	run_check(result == VK_SUCCESS, "a module");
	memset(&pipeline_create, 0, sizeof(pipeline_create));
	pipeline_create.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline_create.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline_create.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline_create.stage.module = module;
	pipeline_create.stage.pName = "main";
	pipeline_create.layout = pipeline_layout;
	result = vkCreateComputePipelines(run->device, VK_NULL_HANDLE, 1U, &pipeline_create, NULL, &pipeline);
	run_check(result == VK_SUCCESS, "a pipeline");
	vkDestroyShaderModule(run->device, module, NULL);

	/* The image, its view and a sampler. */
	memset(&image_create, 0, sizeof(image_create));
	image_create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image_create.imageType = VK_IMAGE_TYPE_2D;
	image_create.format = VK_FORMAT_R8G8B8A8_UNORM;
	image_create.extent.width = 4U;
	image_create.extent.height = 4U;
	image_create.extent.depth = 1U;
	image_create.mipLevels = 1U;
	image_create.arrayLayers = 1U;
	image_create.samples = VK_SAMPLE_COUNT_1_BIT;
	image_create.tiling = VK_IMAGE_TILING_OPTIMAL;
	image_create.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	result = vkCreateImage(run->device, &image_create, NULL, &image);
	run_check(result == VK_SUCCESS, "an image");
	vkGetImageMemoryRequirements(run->device, image, &requirements);
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_IMAGE, &image_memory);
	run_check(error == 0, "memory for the image");
	result = vkBindImageMemory(run->device, image, image_memory.memory, image_memory.offset);
	run_check(result == VK_SUCCESS, "the image bound");
	memset(&range, 0, sizeof(range));
	range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	range.levelCount = 1U;
	range.layerCount = 1U;
	memset(&view_create, 0, sizeof(view_create));
	view_create.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_create.image = image;
	view_create.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_create.format = VK_FORMAT_R8G8B8A8_UNORM;
	view_create.subresourceRange = range;
	result = vkCreateImageView(run->device, &view_create, NULL, &view);
	run_check(result == VK_SUCCESS, "a view");
	memset(&sampler_create, 0, sizeof(sampler_create));
	sampler_create.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	result = vkCreateSampler(run->device, &sampler_create, NULL, &sampler);
	run_check(result == VK_SUCCESS, "a sampler");

	/* The descriptor set of the view and the sampler. */
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = 1U;
	memset(&pool_create, 0, sizeof(pool_create));
	pool_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_create.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool_create.maxSets = 1U;
	pool_create.poolSizeCount = 1U;
	pool_create.pPoolSizes = &pool_size;
	result = vkCreateDescriptorPool(run->device, &pool_create, NULL, &pool);
	run_check(result == VK_SUCCESS, "a descriptor pool");
	memset(&set_allocate, 0, sizeof(set_allocate));
	set_allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	set_allocate.descriptorPool = pool;
	set_allocate.descriptorSetCount = 1U;
	set_allocate.pSetLayouts = &set_layout;
	result = vkAllocateDescriptorSets(run->device, &set_allocate, &set);
	run_check(result == VK_SUCCESS, "a descriptor set");
	image_info.sampler = sampler;
	image_info.imageView = view;
	image_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = set;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(run->device, 1U, &write, 0U, NULL);

	/* The query pool and the two buffers; the second one's memory is retired on its own. */
	memset(&query_create, 0, sizeof(query_create));
	query_create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	query_create.queryType = VK_QUERY_TYPE_OCCLUSION;
	query_create.queryCount = 4U;
	result = vkCreateQueryPool(run->device, &query_create, NULL, &query);
	run_check(result == VK_SUCCESS, "a query pool");
	made = buffer_make(run, 2U * MIB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &buffer, &buffer_memory);
	if (!made)
		return;
	made = buffer_make(run, 1024U, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &lone, &lone_memory);
	if (!made)
		return;

	/* The batch uses them all. */
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "a batch using every kind");
	vkCmdFillBuffer(command, buffer, 0U, VK_WHOLE_SIZE, 1U);
	vkCmdFillBuffer(command, lone, 0U, VK_WHOLE_SIZE, 2U);
	vkCmdResetQueryPool(command, query, 0U, 4U);
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange = range;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	memset(&clear, 0, sizeof(clear));
	vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1U, &range);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0U, 1U, &set, 0U, NULL);
	vkCmdDispatch(command, 1U, 1U, 1U);

	/* All retired while the batch still records; nothing may go before it is over. */
	used = run->memory_used;
	webgpu_run_retire_set(run, pool, set);
	webgpu_run_retire(run, WEBGPU_RETIRED_SET_LAYOUT, (uint64_t)set_layout, NULL);
	webgpu_run_retire(run, WEBGPU_RETIRED_PIPELINE, (uint64_t)pipeline, NULL);
	webgpu_run_retire(run, WEBGPU_RETIRED_PIPELINE_LAYOUT, (uint64_t)pipeline_layout, NULL);
	webgpu_run_retire(run, WEBGPU_RETIRED_VIEW, (uint64_t)view, NULL);
	webgpu_run_retire(run, WEBGPU_RETIRED_SAMPLER, (uint64_t)sampler, NULL);
	webgpu_run_retire(run, WEBGPU_RETIRED_IMAGE, (uint64_t)image, &image_memory);
	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &buffer_memory);
	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)lone, NULL);
	webgpu_run_retire(run, WEBGPU_RETIRED_MEMORY, 0U, &lone_memory);
	webgpu_run_retire(run, WEBGPU_RETIRED_QUERY_POOL, (uint64_t)query, NULL);
	run_check(lone_memory.block == NULL && image_memory.block == NULL, "the retiring takes the memory over");
	run_check(run->memory_used == used, "the memory stays while the batch records");
	error = webgpu_run_send(run);
	run_check(error == 0, "the batch using them is sent");
	run_check(run->memory_used == used, "the memory stays while the batch is in flight");
	error = webgpu_run_batch_wait(run, run->submitted, 30000U);
	run_check(error == 0, "it ends");
	webgpu_run_finished(run, run->submitted);
	run_check(run->retired.count == 0U, "all that waited for it is destroyed");
	run_check(run->memory_used < used, "their memory is given back");
	vkDestroyDescriptorPool(run->device, pool, NULL);

	/* Retired after a send with nothing recorded since: it waits for the next batch. */
	made = buffer_make(run, 1024U, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &lone, &lone_memory);
	if (!made)
		return;
	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)lone, &lone_memory);
	webgpu_run_finished(run, run->submitted);
	run_check(run->retired.count == 1U, "it waits for the next batch");
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "the next batch");
	error = webgpu_run_batch_wait(run, run->recording, 30000U);
	run_check(error == 0, "the next batch ends");
	webgpu_run_finished(run, run->submitted);
	run_check(run->retired.count == 0U, "then it is destroyed");
}

/* Without memory for the queue, the batch is sent and waited for, and the object destroyed at once. */
static void
test_retire_without_memory(
	struct webgpu_run *run)
{
	VkBuffer buffer;
	struct webgpu_memory memory;
	VkCommandBuffer command;
	uint64_t used;
	uint64_t sent;
	size_t item_size;
	size_t capacity;
	void *items;
	int error;
	int made;

	made = buffer_make(run, 2U * MIB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &buffer, &memory);
	if (!made)
		return;
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "a batch using the buffer");
	vkCmdFillBuffer(command, buffer, 0U, VK_WHOLE_SIZE, 1U);
	used = run->memory_used;
	sent = run->submitted;

	/* A queue whose growth always fails: an empty one with items too large to hold. */
	items = run->retired.items;
	capacity = run->retired.capacity;
	item_size = run->retired.item_size;
	run->retired.items = NULL;
	run->retired.capacity = 0U;
	run->retired.item_size = (size_t)-1 / 2U;
	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &memory);
	run->retired.items = items;
	run->retired.capacity = capacity;
	run->retired.item_size = item_size;

	run_check(run->submitted == sent + 1U && run->completed == run->submitted, "the batch is sent and waited for");
	run_check(run->memory_used < used && run->retired.count == 0U, "the buffer is gone at once");
}

/* Closing with batches in flight, one being recorded, places held and things waiting. */
static void
test_close(void)
{
	struct webgpu_run run;
	struct webgpu_staging place;
	struct webgpu_memory memory;
	VkBuffer buffer;
	VkCommandBuffer command;
	VkBufferCopy copy;
	unsigned index;
	int error;
	int opened;
	int made;

	opened = open_run(&run);
	if (!opened)
		return;
	made = buffer_make(&run, MIB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &buffer, &memory);
	if (!made)
		return;
	for (index = 0U; index < 3U; index++) {
		error = webgpu_run_staging(&run, MIB, 4U, &place);
		run_check(error == 0, "a place to close with");
		error = webgpu_run_record(&run, &command);
		run_check(error == 0, "a batch to close with");
		copy.srcOffset = place.offset;
		copy.dstOffset = 0U;
		copy.size = MIB;
		transfer_barrier(command);
		vkCmdCopyBuffer(command, place.buffer, buffer, 1U, &copy);
		if (index < 2U) {
			error = webgpu_run_send(&run);
			run_check(error == 0, "sent before closing");
		}
	}
	webgpu_run_retire(&run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &memory);
	webgpu_run_device_close(&run);
	run_check(run.memory_used == 0U && run.allocations == 0U && run.chunks == NULL && run.retired.count == 0U, "closing frees all");
}

/* After a loss every call answers EIO, retiring waits for what was sent and closing frees all. */
static void
test_lost(void)
{
	struct webgpu_run run;
	struct webgpu_staging place;
	struct webgpu_memory memory;
	VkBuffer buffer;
	VkCommandBuffer command;
	int error;
	int opened;
	int made;

	opened = open_run(&run);
	if (!opened)
		return;
	made = buffer_make(&run, MIB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &buffer, &memory);
	if (!made)
		return;
	error = webgpu_run_staging(&run, MIB, 4U, &place);
	run_check(error == 0, "a place before the loss");
	error = webgpu_run_record(&run, &command);
	run_check(error == 0, "a batch before the loss");
	vkCmdFillBuffer(command, buffer, 0U, VK_WHOLE_SIZE, 1U);
	error = webgpu_run_send(&run);
	run_check(error == 0, "sent before the loss");

	webgpu_run_lose(&run);
	error = webgpu_run_record(&run, &command);
	run_check(error == EIO && command == VK_NULL_HANDLE, "a lost run records nothing");
	error = webgpu_run_send(&run);
	run_check(error == EIO, "a lost run sends nothing");
	error = webgpu_run_batch_wait(&run, run.submitted, 1000U);
	run_check(error == EIO, "a lost run waits for nothing");
	error = webgpu_run_staging(&run, 16U, 1U, &place);
	run_check(error == EIO && place.buffer == VK_NULL_HANDLE, "a lost run stages nothing");
	webgpu_run_retire(&run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &memory);
	run_check(run.retired.count == 1U, "what is in flight keeps a retired buffer");

	/* The batch sent turns out to be over: what waited goes, and later retiring goes at once. */
	(void)vkDeviceWaitIdle(run.device);
	webgpu_run_finished(&run, run.submitted);
	run_check(run.retired.count == 0U, "finished takes a lost run's batches");
	made = buffer_make(&run, 1024U, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, &buffer, &memory);
	if (!made)
		return;
	webgpu_run_retire(&run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &memory);
	run_check(run.retired.count == 0U, "a lost run with nothing in flight destroys at once");
	webgpu_run_device_close(&run);
	run_check(run.memory_used == 0U && run.allocations == 0U, "a lost run closes and frees all");
}

/* A batch in flight that uses a buffer, then a second batch whose submit is refused, which loses the run. */
static int
in_flight_then_refused(
	struct webgpu_run *run,
	VkBuffer *buffer,
	struct webgpu_memory *memory)
{
	VkCommandBuffer command;
	int error;
	int made;

	made = buffer_make(run, 4U * MIB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, WEBGPU_MEMORY_GPU, buffer, memory);
	if (!made)
		return 0;
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "the batch to leave in flight");
	vkCmdFillBuffer(command, *buffer, 0U, VK_WHOLE_SIZE, 1U);
	error = webgpu_run_send(run);
	run_check(error == 0, "it is sent");
	error = webgpu_run_record(run, &command);
	run_check(error == 0, "the batch to refuse");
	vkCmdFillBuffer(command, *buffer, 0U, VK_WHOLE_SIZE, 2U);
	submits_refused = 1U;
	error = webgpu_run_send(run);
	run_check(error == EIO && run->lost && run->submitted == 1U && run->completed == 0U, "a refused submit loses the run");

	return 1;
}

/*
 * A submit refused while a batch is in flight: the buffer retired then is not
 * destroyed before the fence is waited for, with or without memory to queue it.
 */
static void
test_refused_submit(
	int without_memory)
{
	struct webgpu_run run;
	struct webgpu_memory memory;
	VkBuffer buffer;
	unsigned waits;
	int opened;
	int made;

	opened = open_run(&run);
	if (!opened)
		return;
	made = in_flight_then_refused(&run, &buffer, &memory);
	if (!made)
		return;

	watched_buffer = buffer;
	watched_destroyed = 0U;
	waits = waits_done;
	if (without_memory) {
		run.retired.item_size = (size_t)-1 / 2U;
		webgpu_run_retire(&run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &memory);
		run.retired.item_size = 0U;
		run_check(watched_destroyed == 1U && waits_at_destroy > waits, "without memory the fence is waited for before the destroy");
	} else {
		webgpu_run_retire(&run, WEBGPU_RETIRED_BUFFER, (uint64_t)buffer, &memory);
		run_check(watched_destroyed == 0U && run.retired.count == 1U, "a lost run keeps what is in flight");
	}

	webgpu_run_device_close(&run);
	run_check(watched_destroyed == 1U && waits_at_destroy > waits, "closing a lost run waits for the fence before the destroy");
	run_check(run.memory_used == 0U && run.allocations == 0U, "and frees all");
	watched_buffer = VK_NULL_HANDLE;
}
