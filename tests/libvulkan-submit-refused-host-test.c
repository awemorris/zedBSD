/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of libvulkan's submission of a command buffer whose End
 * waited for it and failed (userland/desktop/libvulkan/queue.c with
 * commands.c): the renderer turning the transaction down, or answering the
 * End with out of memory, fails vkQueueSubmit and leaves the command buffer
 * invalid; a second submission of the same command buffer fails with the
 * same result, sends no transaction, reserves no job, and leaves the fence
 * and the awaited semaphore as they were.  The renderer, the jobs and the
 * sync objects are stood in for and counted.
 *
 * Build and run:
 *   sh tests/libvulkan-submit-refused-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/desktop/libvulkan/commands.c"
#include "userland/desktop/libvulkan/sync-internal.h"

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* The device, its queue, the command buffer, the fence and the semaphore. */
static struct vulkan_context context;
static struct VkDevice_T device;
static struct VkQueue_T queue;
static struct vulkan_command_pool pool;
static struct VkCommandBuffer_T command;
static struct vulkan_sync fence;
static struct vulkan_sync semaphore;

/* What the renderer does with the next transaction: turns it down, or answers its End with a failure. */
static int answer_end;
static unsigned executes;
static unsigned reserves;
static unsigned check_count;

VkResult
vulkan_context_execute(
	struct vulkan_context *target,
	const struct vulkan_writer *writer,
	size_t reply_capacity,
	struct vulkan_reader *reader)
{
	uint32_t words[4];
	unsigned char *reply;

	(void)target;
	(void)reply_capacity;
	vulkan_reader_init(reader, NULL, 0);
	if (writer->error != VK_SUCCESS)
		return writer->error;
	executes++;

	/* The executor turns down a submission one of whose recordings it has no memory for. */
	if (!answer_end) {
		reader->refused = VK_TRUE;
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	/* Or it answers the Begin, then the End with out of memory, then the submission; the reader takes the reply. */
	reply = malloc(sizeof(words) + 2U * sizeof(words[0]));
	CHECK(reply != NULL);
	words[0] = GPU_OP_BEGIN_COMMAND_BUFFER;
	words[1] = (uint32_t)VK_SUCCESS;
	words[2] = GPU_OP_END_COMMAND_BUFFER;
	words[3] = (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY;
	memcpy(reply, words, sizeof(words));
	words[0] = GPU_OP_QUEUE_SUBMIT;
	words[1] = (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY;
	memcpy(reply + sizeof(words), words, 2U * sizeof(words[0]));
	vulkan_reader_init(reader, reply, sizeof(words) + 2U * sizeof(words[0]));
	return VK_SUCCESS;
}

struct vulkan_sync *
vulkan_sync_object(
	uint64_t handle)
{
	return (struct vulkan_sync *)(uintptr_t)handle;
}

VkResult
vulkan_sync_device_status_locked(
	struct VkDevice_T *owner)
{
	return owner->error;
}

VkResult
vulkan_sync_job_reserve(
	struct VkQueue_T *owner,
	struct vulkan_sync *completion,
	struct vulkan_notification **reservation,
	uint64_t *sequence,
	VkBool32 *prepared)
{
	(void)owner;
	(void)completion;
	(void)reservation;
	(void)sequence;
	(void)prepared;
	reserves++;
	return VK_SUCCESS;
}

VkResult
vulkan_sync_job_finish(
	struct VkQueue_T *owner,
	struct vulkan_sync *completion,
	struct vulkan_notification *reservation,
	VkResult native_status,
	VkBool32 accepted,
	VkBool32 refused)
{
	(void)owner;
	(void)completion;
	(void)reservation;
	(void)accepted;
	(void)refused;
	return native_status;
}

/* The pieces of the library a submission of this kind does not depend on. */
void vulkan_sync_quiesce(struct vulkan_sync *sync) { (void)sync; }
void vulkan_sync_device_error(struct VkDevice_T *owner, VkResult error) { (void)owner; (void)error; }
void vulkan_content_commit(struct VkDevice_T *owner, uint32_t count, const VkSubmitInfo *submits) { (void)owner; (void)count; (void)submits; }
void vulkan_content_clear(struct VkCommandBuffer_T *target) { (void)target; }
uint64_t vulkan_timing_start(void) { return 0U; }
void vulkan_timing_add(enum vulkan_timing_part part, uint64_t start, uint32_t opcode) { (void)part; (void)start; (void)opcode; }
void vulkan_timing_report(void) { }

/* The paths a submission of this kind never takes: reaching one is a failure. */
#define UNREACHED(name) do { fprintf(stderr, "FAIL reached %s\n", name); exit(1); } while (0)

VkResult vulkan_external_fence_prepare_locked(struct VkDevice_T *owner, struct vulkan_sync *sync, int *fd, uint64_t *generation, VkBool32 prepare) { (void)owner; (void)sync; (void)fd; (void)generation; (void)prepare; UNREACHED("external fence"); }
void vulkan_framebuffer_release(struct VkDevice_T *owner, VkFramebuffer framebuffer) { (void)owner; (void)framebuffer; UNREACHED("framebuffer release"); }
VkBool32 vulkan_handoff_allowed(void) { UNREACHED("handoff"); }
VkResult vulkan_handoff_ring_create(struct vulkan_handoff_ring **ring, const struct vulkan_allocator *allocator) { (void)ring; (void)allocator; UNREACHED("handoff"); }
struct vulkan_handoff *vulkan_handoff_take(struct vulkan_handoff_ring *ring) { (void)ring; UNREACHED("handoff"); }
void vulkan_handoff_publish(struct vulkan_handoff_ring *ring, struct vulkan_handoff *slot, struct vulkan_context *target) { (void)ring; (void)slot; (void)target; UNREACHED("handoff"); }
VkResult vulkan_lost_impl_vkCreateFence(VkDevice handle, const VkFenceCreateInfo *info, const VkAllocationCallbacks *allocator, VkFence *result) { (void)handle; (void)info; (void)allocator; (void)result; UNREACHED("private fence"); }
VkResult vulkan_lost_impl_vkResetFences(VkDevice handle, uint32_t count, const VkFence *fences) { (void)handle; (void)count; (void)fences; UNREACHED("fence reset"); }
VkBool32 vulkan_sender_started(void) { return VK_FALSE; }
void vulkan_sender_lock(void) { UNREACHED("recording thread"); }
void vulkan_sender_unlock(void) { UNREACHED("recording thread"); }
void vulkan_sender_wait_locked(void) { UNREACHED("recording thread"); }
VkResult vulkan_sync_capacity_wait(struct VkQueue_T *owner, uint64_t sequence) { (void)owner; (void)sequence; UNREACHED("capacity wait"); }
VkResult vulkan_sync_job_retired(struct vulkan_sync *sync) { (void)sync; UNREACHED("job retired"); }
VkResult vulkan_sync_ledger_reap(struct vulkan_context *target) { (void)target; UNREACHED("ledger reap"); }

/* Records the command buffer anew: Begin and an End that waits for the submission. */
static void
record(void)
{
	VkCommandBufferBeginInfo begin;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	CHECK(vkBeginCommandBuffer((VkCommandBuffer)&command, &begin) == VK_SUCCESS);
	CHECK(vkEndCommandBuffer((VkCommandBuffer)&command) == VK_SUCCESS);
	CHECK(command.end_pending == VK_TRUE);
}

/* Submits the recording twice; the first is turned down, the second is not sent. */
static void
submit_twice(void)
{
	VkSubmitInfo submit;
	VkSemaphore waited;
	VkPipelineStageFlags stage;
	VkCommandBuffer handle;
	VkResult status;
	unsigned sent;
	unsigned held;

	record();
	waited = (VkSemaphore)(uintptr_t)&semaphore;
	stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	handle = (VkCommandBuffer)&command;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1U;
	submit.pWaitSemaphores = &waited;
	submit.pWaitDstStageMask = &stage;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &handle;
	semaphore.software_signaled = VK_TRUE;
	fence.software_signaled = VK_TRUE;

	/* The renderer has no memory for the End: the submission fails and nothing is consumed. */
	sent = executes;
	status = vulkan_queue_submit(&queue, 1U, &submit, (VkFence)(uintptr_t)&fence);
	CHECK(status == VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK(executes == sent + 1U);
	CHECK(command.state == VULKAN_COMMAND_INVALID);
	CHECK(command.error == VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK(command.end_pending == VK_FALSE);
	CHECK(semaphore.software_signaled == VK_TRUE);
	CHECK(fence.software_signaled == VK_TRUE);

	/* The same command buffer again: the same result, no transaction and no job. */
	sent = executes;
	held = reserves;
	status = vulkan_queue_submit(&queue, 1U, &submit, (VkFence)(uintptr_t)&fence);
	CHECK(status == VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK(executes == sent);
	CHECK(reserves == held);
	CHECK(semaphore.software_signaled == VK_TRUE);
	CHECK(fence.software_signaled == VK_TRUE);
}

int
main(void)
{
	/* One device with one queue and one primary command buffer. */
	context.capabilities = 0U;
	device.object.context = &context;
	CHECK(pthread_mutex_init(&device.mutex, NULL) == 0);
	CHECK(pthread_mutex_init(&queue.mutex, NULL) == 0);
	queue.object.context = &context;
	queue.object.wire_id = 2U;
	queue.device = &device;
	pool.device = &device;
	command.object.context = &context;
	command.object.wire_id = 3U;
	command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	command.pool = &pool;
	semaphore.object.wire_id = 4U;
	fence.object.wire_id = 5U;

	answer_end = 0;
	submit_twice();
	answer_end = 1;
	submit_twice();
	printf("libvulkan-submit-refused-host-test: PASS (%u checks)\n", check_count);
	return 0;
}
