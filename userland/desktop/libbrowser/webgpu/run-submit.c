/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The batches of commands of a run.  A batch is recorded into one command
 * buffer and sent with a fence; its number is the one the work in it is over
 * with.  At most WEBGPU_RUN_IN_FLIGHT batches are sent and not over.
 *
 * A submit the device refuses, a lost device or a wait that runs out of time
 * makes the run lost: nothing more is recorded or sent, and the calls that
 * record, send or wait answer EIO.  The batches sent before may still run (a
 * submit can fail for want of memory), so what they use is kept until they are
 * over.  A failed allocation is ENOMEM and leaves the batch as it was.
 */

#include "webgpu/run-internal.h"

#include <errno.h>
#include <string.h>

/* The nanoseconds of a millisecond. */
#define RUN_MILLISECOND		((uint64_t)1000000U)

static int run_batch_begin(struct webgpu_run *run, struct webgpu_batch *batch);
static int run_batch_make(struct webgpu_run *run, struct webgpu_batch *batch);
static void run_batch_destroy(struct webgpu_run *run, struct webgpu_batch *batch);

/*
 * Gives the command buffer of the batch being recorded, beginning one when none
 * is.  Returns 0, ENOMEM (the batch can be asked for again) or EIO.
 */
int
webgpu_run_record(
	struct webgpu_run *run,
	VkCommandBuffer *command)
{
	struct webgpu_batch *batch;
	int error;

	/* A lost run records nothing. */
	*command = VK_NULL_HANDLE;
	if (run->lost)
		return EIO;

	/* Begins the batch of the next number in its slot. */
	batch = &run->batches[run->recording % WEBGPU_RUN_SLOTS];
	if (!run->open) {
		error = run_batch_begin(run, batch);
		if (error != 0)
			return error;
		batch->serial = run->recording;
		run->open = 1U;
	}

	/* Succeeded: the caller records into the batch. */
	*command = batch->command;
	return 0;
}

/*
 * Ends the batch being recorded and sends it, after waiting for the oldest one
 * when as many are in flight as may be; with none recorded it does nothing.
 * Returns 0 or EIO.
 */
int
webgpu_run_send(
	struct webgpu_run *run)
{
	struct webgpu_batch *batch;
	VkMemoryBarrier barrier;
	VkSubmitInfo submit;
	VkResult result;
	uint64_t oldest;
	int error;

	/* A lost run sends nothing. */
	if (run->lost)
		return EIO;

	/* With no batch recorded there is nothing to send. */
	if (!run->open)
		return 0;

	/* Makes room among the batches in flight. */
	if (run->submitted - run->completed >= WEBGPU_RUN_IN_FLIGHT) {
		oldest = run->completed + 1U;
		error = webgpu_run_batch_wait(run, oldest, WEBGPU_RUN_WAIT_MOST);
		if (error != 0) {
			webgpu_run_lose(run);
			return EIO;
		}
		webgpu_run_finished(run, oldest);
	}

	/* What the host wrote into the staging memory reaches the device. */
	batch = &run->batches[run->recording % WEBGPU_RUN_SLOTS];
	error = webgpu_run_staging_flush(run);
	if (error != 0) {
		webgpu_run_lose(run);
		return EIO;
	}

	/* Every write of the batch is visible to the host's reads once it is over. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	vkCmdPipelineBarrier(batch->command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);

	/* A batch that cannot be ended is lost, and the work after it must not run without it. */
	result = vkEndCommandBuffer(batch->command);
	if (result != VK_SUCCESS) {
		(void)webgpu_run_result(run, result);
		webgpu_run_lose(run);
		return EIO;
	}

	/* Sends it with its fence. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &batch->command;
	result = vkQueueSubmit(run->queue, 1U, &submit, batch->fence);
	if (result != VK_SUCCESS) {
		(void)webgpu_run_result(run, result);
		webgpu_run_lose(run);
		return EIO;
	}

	/* The next batch has the next number. */
	run->submitted = run->recording;
	run->recording++;
	run->open = 0U;

	/* Succeeded: the batch is in flight. */
	return 0;
}

/*
 * Waits until the work of the batches up to a number is over, sending the one
 * being recorded first when the number is its own.  Returns 0, ETIMEDOUT or
 * EIO; the batches are not yet taken as over (webgpu_run_finished).
 */
int
webgpu_run_batch_wait(
	struct webgpu_run *run,
	uint64_t serial,
	uint32_t milliseconds)
{
	struct webgpu_batch *batch;
	VkResult result;
	uint64_t timeout;
	int error;

	/* A lost run waits for nothing. */
	if (run->lost)
		return EIO;

	/* A batch not sent yet is sent, so that there is something to wait for. */
	if (serial > run->submitted) {
		error = webgpu_run_send(run);
		if (error != 0)
			return error;
	}

	/* Only what was sent can be waited for. */
	if (serial > run->submitted)
		serial = run->submitted;

	/* What is over already needs no wait. */
	if (serial <= run->completed)
		return 0;

	/* A fence signals after every earlier batch of the queue is over too. */
	batch = &run->batches[serial % WEBGPU_RUN_SLOTS];
	timeout = (uint64_t)milliseconds * RUN_MILLISECOND;
	result = vkWaitForFences(run->device, 1U, &batch->fence, VK_TRUE, timeout);
	if (result == VK_TIMEOUT) {
		/* Work not over within the longest wait is the GPU's fault. */
		if (milliseconds >= WEBGPU_RUN_WAIT_MOST)
			run->gpu_fault = 1U;
		return ETIMEDOUT;
	}
	if (result != VK_SUCCESS) {
		(void)webgpu_run_result(run, result);
		webgpu_run_lose(run);
		return EIO;
	}

	/* Succeeded: the work up to the number is over. */
	return 0;
}

/*
 * Takes the batches up to a number as over: their staging memory and what
 * waited for them to be destroyed come back.  The command pools and fences are
 * reset when their slots are used again.  A lost run takes them too.
 */
void
webgpu_run_finished(
	struct webgpu_run *run,
	uint64_t serial)
{
	/* Only what was sent can be over. */
	if (serial > run->submitted)
		serial = run->submitted;

	/* A number taken as over before changes nothing. */
	if (serial <= run->completed)
		return;

	/* The batches up to the number are over. */
	run->completed = serial;
	webgpu_run_staging_reclaim(run);
	webgpu_run_retire_reclaim(run);
}

/*
 * Waits until nothing sent uses the device any more, also on a lost run, and
 * takes the batches as over.  A lost device answers at once and uses nothing.
 * Returns 0, or ETIMEDOUT when the work is not known to be over.
 */
int
webgpu_run_drain(
	struct webgpu_run *run,
	uint32_t milliseconds)
{
	struct webgpu_batch *batch;
	VkResult result;
	uint64_t timeout;

	/* Nothing is in flight. */
	if (run->submitted <= run->completed)
		return 0;

	/* The fence of the last batch sent signals after every earlier one is over too. */
	batch = &run->batches[run->submitted % WEBGPU_RUN_SLOTS];
	timeout = (uint64_t)milliseconds * RUN_MILLISECOND;
	result = vkWaitForFences(run->device, 1U, &batch->fence, VK_TRUE, timeout);
	if (result == VK_ERROR_DEVICE_LOST)
		(void)webgpu_run_result(run, result);

	/* Work not over within the longest wait is the GPU's fault. */
	if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
		if (milliseconds >= WEBGPU_RUN_WAIT_MOST)
			run->gpu_fault = 1U;
		return ETIMEDOUT;
	}

	/* Succeeded: all that was sent is over. */
	webgpu_run_finished(run, run->submitted);
	return 0;
}

/*
 * The errno value of a Vulkan call's answer (webgpu_run_error); a lost device
 * makes the run lost.
 */
int
webgpu_run_result(
	struct webgpu_run *run,
	VkResult result)
{
	int error;

	/* What the answer means. */
	error = webgpu_run_error(result);
	if (error == EIO) {
		run->gpu_fault = 1U;
		webgpu_run_lose(run);
	}

	/* The errno value. */
	return error;
}

/*
 * Takes the run as lost: the batch being recorded is dropped, and nothing more
 * is recorded or sent.
 */
void
webgpu_run_lose(
	struct webgpu_run *run)
{
	/* Stays lost until it is closed. */
	run->lost = 1U;
	run->open = 0U;
}

/*
 * Waits for every batch sent, on a lost run too (WEBGPU_RUN_WAIT_MOST at most,
 * after which the run is lost and what they use is destroyed anyway), and
 * destroys what the batches, the staging memory and the retiring hold.  A batch
 * not sent is dropped.
 */
void
webgpu_run_submit_close(
	struct webgpu_run *run)
{
	uint32_t index;
	int error;

	/* The work sent finishes first. */
	error = webgpu_run_drain(run, WEBGPU_RUN_WAIT_MOST);
	if (error != 0)
		webgpu_run_lose(run);

	/* What the batches used goes, then the batches. */
	run->open = 0U;
	webgpu_run_retire_close(run);
	webgpu_run_staging_close(run);
	for (index = 0U; index < WEBGPU_RUN_SLOTS; index++)
		run_batch_destroy(run, &run->batches[index]);

	/* Nothing is in flight any more. */
	run->completed = run->submitted;
}

/* Begins the command buffer of a slot, making the slot at its first use. */
static int
run_batch_begin(
	struct webgpu_run *run,
	struct webgpu_batch *batch)
{
	VkCommandBufferBeginInfo begin;
	VkResult result;
	int error;

	/* A new slot, or the slot of a batch that is over: its pool and fence are cleared. */
	if (batch->pool == VK_NULL_HANDLE) {
		error = run_batch_make(run, batch);
		if (error != 0)
			return error;
	} else {
		/* The thread that waits for the GPU may still be at the fence of the batch the slot held. */
		if (run->before_reset != NULL)
			run->before_reset(run, batch->serial);
		result = vkResetCommandPool(run->device, batch->pool, 0U);
		if (result != VK_SUCCESS)
			return webgpu_run_result(run, result);
		result = vkResetFences(run->device, 1U, &batch->fence);
		if (result != VK_SUCCESS)
			return webgpu_run_result(run, result);
	}

	/* The batch is sent once. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(batch->command, &begin);
	if (result != VK_SUCCESS)
		return webgpu_run_result(run, result);

	/* Succeeded: the command buffer records. */
	return 0;
}

/* Makes a slot's command pool, command buffer and fence; on a failure the slot stays empty. */
static int
run_batch_make(
	struct webgpu_run *run,
	struct webgpu_batch *batch)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	VkResult result;

	/* The pool of one short-lived command buffer. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	pool.queueFamilyIndex = run->family;
	result = vkCreateCommandPool(run->device, &pool, NULL, &batch->pool);
	if (result != VK_SUCCESS) {
		batch->pool = VK_NULL_HANDLE;
		return webgpu_run_result(run, result);
	}

	/* The command buffer. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = batch->pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(run->device, &allocate, &batch->command);
	if (result != VK_SUCCESS) {
		run_batch_destroy(run, batch);
		return webgpu_run_result(run, result);
	}

	/* The fence its submit signals. */
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(run->device, &fence, NULL, &batch->fence);
	if (result != VK_SUCCESS) {
		batch->fence = VK_NULL_HANDLE;
		run_batch_destroy(run, batch);
		return webgpu_run_result(run, result);
	}

	/* Succeeded: the slot is made. */
	return 0;
}

/* Destroys a slot's fence and pool (and with it the command buffer); an empty slot is left. */
static void
run_batch_destroy(
	struct webgpu_run *run,
	struct webgpu_batch *batch)
{
	/* The fence, when the slot has one. */
	if (batch->fence != VK_NULL_HANDLE)
		vkDestroyFence(run->device, batch->fence, NULL);

	/* The pool, which frees its command buffer too. */
	if (batch->pool != VK_NULL_HANDLE)
		vkDestroyCommandPool(run->device, batch->pool, NULL);

	/* The slot is empty again. */
	memset(batch, 0, sizeof(*batch));
}
