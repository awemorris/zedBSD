/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What waits to be destroyed: a Vulkan object, or a piece of memory, that a
 * batch may still use is queued with the number of the batch being recorded and
 * destroyed once that batch is over.
 *
 * When there is no memory to queue it, the run sends that batch, waits for what
 * was sent and destroys it at once, so nothing is left behind.  A lost run
 * sends nothing more, but the batches sent before may still run: what is
 * retired waits for them, and goes at once when none are.
 */

#include "webgpu/run-internal.h"

#include <errno.h>
#include <string.h>

/* One object or piece of memory waiting for a batch to be over. */
struct run_retired {
	uint64_t serial;		/* the batch */
	enum webgpu_retired kind;
	uint64_t handle;
	uint64_t pool;			/* the pool a descriptor set goes back to */
	struct webgpu_memory memory;	/* given back after the object; zeroed for none */
};

static void run_queue(struct webgpu_run *run, struct run_retired *item);
static void run_destroy(struct webgpu_run *run, struct run_retired *item);

/*
 * Destroys an object of a kind, and gives back its memory (which is taken over
 * and zeroed; NULL for none), once the batch being recorded is over.  A send may
 * happen, so the command buffer is asked for again after this.
 */
void
webgpu_run_retire(
	struct webgpu_run *run,
	enum webgpu_retired kind,
	uint64_t handle,
	struct webgpu_memory *memory)
{
	struct run_retired item;

	/* The object, its memory and the batch it waits for. */
	memset(&item, 0, sizeof(item));
	item.serial = run->recording;
	item.kind = kind;
	item.handle = handle;
	if (memory != NULL) {
		item.memory = *memory;
		memset(memory, 0, sizeof(*memory));
	}

	/* It waits its turn. */
	run_queue(run, &item);
}

/*
 * Frees a descriptor set of a pool once the batch being recorded is over (as
 * webgpu_run_retire does).  The pool lives until then.
 */
void
webgpu_run_retire_set(
	struct webgpu_run *run,
	VkDescriptorPool pool,
	VkDescriptorSet set)
{
	struct run_retired item;

	/* The set, its pool and the batch it waits for. */
	memset(&item, 0, sizeof(item));
	item.serial = run->recording;
	item.kind = WEBGPU_RETIRED_SET;
	item.handle = (uint64_t)set;
	item.pool = (uint64_t)pool;

	/* It waits its turn. */
	run_queue(run, &item);
}

/* Destroys what waited for a batch that is over. */
void
webgpu_run_retire_reclaim(
	struct webgpu_run *run)
{
	struct run_retired *items;
	uint64_t through;
	size_t over;
	size_t index;

	/* A lost run sends nothing more: once what was sent is over, what waited for the dropped batch may go too. */
	through = run->completed;
	if (run->lost && run->completed == run->submitted)
		through = run->recording;

	/* The items are in the order of their batches: those of the batches over are first. */
	items = run->retired.items;
	for (over = 0U; over < run->retired.count; over++) {
		if (items[over].serial > through)
			break;
	}

	/* Destroys them and moves the rest down. */
	for (index = 0U; index < over; index++)
		run_destroy(run, &items[index]);
	if (over > 0U) {
		memmove(items, &items[over], (run->retired.count - over) * sizeof(items[0]));
		run->retired.count -= over;
	}
}

/* Tells whether anything that waits gives memory back when its batch is over. */
int
webgpu_run_retire_holds_memory(
	const struct webgpu_run *run)
{
	const struct run_retired *items;
	size_t index;

	/* Each item that waits, until one with a piece of memory. */
	items = run->retired.items;
	for (index = 0U; index < run->retired.count; index++) {
		if (items[index].memory.block != NULL)
			return 1;
	}

	/* None holds memory. */
	return 0;
}

/* Destroys everything that waits; the batches are over, or their wait ran out of time. */
void
webgpu_run_retire_close(
	struct webgpu_run *run)
{
	struct run_retired *items;
	size_t index;

	/* Each item in turn. */
	items = run->retired.items;
	for (index = 0U; index < run->retired.count; index++)
		run_destroy(run, &items[index]);

	/* The queue's storage goes too. */
	wb_vector_release(&run->retired);
}

/* Queues an item, or, without memory for it, waits for its batch and destroys it now. */
static void
run_queue(
	struct webgpu_run *run,
	struct run_retired *item)
{
	int error;

	/* A lost run with nothing in flight keeps nothing waiting. */
	if (run->lost && run->submitted == run->completed) {
		run_destroy(run, item);
		return;
	}

	/* The queue is set up at its first use. */
	if (run->retired.item_size == 0U)
		wb_vector_init(&run->retired, sizeof(struct run_retired));
	error = wb_vector_push(&run->retired, item);
	if (error == 0)
		return;

	/* No room: the batch being recorded, which may use it, is sent; a send that fails loses the run. */
	if (!run->lost)
		(void)webgpu_run_send(run);

	/* It goes once all that was sent is over. */
	error = webgpu_run_drain(run, WEBGPU_RUN_WAIT_MOST);
	if (error != 0)
		webgpu_run_lose(run);
	run_destroy(run, item);
}

/* Destroys an item's object and gives its memory back. */
static void
run_destroy(
	struct webgpu_run *run,
	struct run_retired *item)
{
	VkDescriptorSet set;

	/* By the kind of the object. */
	switch (item->kind) {
	case WEBGPU_RETIRED_BUFFER:
		vkDestroyBuffer(run->device, (VkBuffer)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_IMAGE:
		vkDestroyImage(run->device, (VkImage)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_VIEW:
		vkDestroyImageView(run->device, (VkImageView)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_SAMPLER:
		vkDestroySampler(run->device, (VkSampler)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_PIPELINE:
		vkDestroyPipeline(run->device, (VkPipeline)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_PIPELINE_LAYOUT:
		vkDestroyPipelineLayout(run->device, (VkPipelineLayout)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_SET_LAYOUT:
		vkDestroyDescriptorSetLayout(run->device, (VkDescriptorSetLayout)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_SET:
		set = (VkDescriptorSet)item->handle;
		(void)vkFreeDescriptorSets(run->device, (VkDescriptorPool)item->pool, 1U, &set);
		webgpu_run_set_freed(run, set);
		break;
	case WEBGPU_RETIRED_QUERY_POOL:
		vkDestroyQueryPool(run->device, (VkQueryPool)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_RENDER_PASS:
		vkDestroyRenderPass(run->device, (VkRenderPass)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_FRAMEBUFFER:
		vkDestroyFramebuffer(run->device, (VkFramebuffer)item->handle, NULL);
		break;
	case WEBGPU_RETIRED_MEMORY:
		break;
	}

	/* The memory after the object that was bound to it. */
	webgpu_memory_give(run, &item->memory);
}
