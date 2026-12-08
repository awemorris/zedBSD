/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements native synchronization with completed WSI payloads and unlocked waits.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <uapi/gpu.h>
#include <uapi/gpu-job.h>
#include "sync-internal.h"

/* How often the submission timing says its sums, in nanoseconds, and the environment variable that turns it on. */
#define VULKAN_TIMING_REPORT_NS UINT64_C(5000000000)
#define VULKAN_TIMING_VARIABLE "VULKAN_ZEDBSD_SUBMIT_TIMING"

/* How long the fine clock measures the time counter's rate before using it, in nanoseconds. */
#define TIMING_CALIBRATE_NS UINT64_C(2000000000)

/*
 * The submission timing's state: whether it is on (0 not yet read, 1 off,
 * 2 on), each part's summed nanoseconds, count and largest, the opcode
 * of the longest context hold, and when the sums were last said.  Only a
 * diagnostic: the sums are added without a lock, and a race may lose an
 * addition, which the averages tolerate.
 */
static int timing_state;
static uint64_t timing_sums[VULKAN_TIMING_PARTS];
static uint64_t timing_counts[VULKAN_TIMING_PARTS];
static uint64_t timing_most[VULKAN_TIMING_PARTS];
static uint32_t timing_hold_opcode;
static uint64_t timing_reported;

/*
 * The fine clock's state (timing_fine): the first reading of the time
 * counter and of the monotonic clock, the counter's measured rate (Hz, 0
 * until measured) and its offset in nanoseconds (INT64_MIN until the first
 * fine reading).  Relaxed atomics.
 */
#if defined(__riscv)
static uint64_t timing_first_counter;
static uint64_t timing_first_monotonic;
static uint64_t timing_rate;
static int64_t timing_offset = INT64_MIN;
#endif

static VkResult sync_create(struct VkDevice_T *device, enum vulkan_object_kind kind, uint32_t opcode, uint32_t destroy_opcode, uint32_t structure, VkFlags flags, const VkAllocationCallbacks *allocator, struct vulkan_sync **result);
static void sync_destroy(struct VkDevice_T *device, struct vulkan_sync *sync, uint32_t opcode, const VkAllocationCallbacks *allocator);
static VkResult sync_event_operation(VkDevice device, VkEvent event, uint32_t opcode);
static VkResult sync_event_local(struct VkDevice_T *device, const VkAllocationCallbacks *allocator, struct vulkan_sync **result);
static struct vulkan_notification *sync_notification_find(struct vulkan_context *context, uint64_t sequence);
static VkResult sync_notifications_reap(struct vulkan_context *context, unsigned *retired);
static VkResult sync_notifications_reap_if(struct vulkan_context *context, unsigned *retired, int force);
static VkResult sync_notifications_retire(struct vulkan_context *context, unsigned *retired);
static VkResult sync_notification_wait(struct vulkan_context *context, uint64_t sequence, uint64_t timeout_ns);
static VkResult sync_notification_poll(struct vulkan_context *context, uint64_t timeout_ns, struct pollfd *descriptors, uint32_t count, uint32_t checked, VkBool32 completions);
static void sync_release_storage(struct vulkan_object *object);
static VkResult sync_fences_wait(struct VkDevice_T *device, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout_ns, struct vulkan_notification **pins, struct pollfd *descriptors, struct vulkan_wake *wake);
static VkResult sync_wait_capacity(uint32_t count, const VkFence *fences, size_t *capacity);
static uint32_t sync_wait_events(struct pollfd *descriptors, uint32_t descriptor_count, struct vulkan_sync *sync);
static void sync_notifications_unpin(struct vulkan_context *context, uint32_t count, struct vulkan_notification **pins);
static VkBool32 sync_context_lost(struct vulkan_context *context);
static uint64_t timing_fine(uint64_t monotonic);
static VkResult sync_fence_status(VkDevice device, VkFence fence, VkBool32 trust_marker);
static VkResult sync_fence_native_status(struct VkDevice_T *owner, struct vulkan_sync *sync, VkBool32 trust_marker);

/*
 * Creates a fence with the application's requested initial native state.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateFence(
	VkDevice device,
	const VkFenceCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkFence *pFence)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;
	uint64_t handle;
	VkResult status;

	/* Allocate one fence using this call's effective allocation policy. */
	owner = vulkan_device(device);
	status = sync_create(owner, VULKAN_OBJECT_FENCE, GPU_OP_CREATE_FENCE, GPU_OP_DESTROY_FENCE, VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, pCreateInfo->flags, pAllocator, &sync);
	if (status != VK_SUCCESS)
		return status;

	/* Completes exported reference ownership before exposing this fence. */
	status = vulkan_external_fence_create(owner, sync, pCreateInfo);
	if (status != VK_SUCCESS) {
		sync_destroy(owner, sync, GPU_OP_DESTROY_FENCE, pAllocator);
		return status;
	}

	/*
	 * An unsignaled new native fence needs no reset before its first
	 * submission (vulkan_external_fence_prepare_locked), which spares the
	 * WSI's per-present fences a renderer round trip.
	 */
	if ((pCreateInfo->flags & VK_FENCE_CREATE_SIGNALED_BIT) == 0U)
		sync->native_unsubmitted = VK_TRUE;

	/* Publish the standard ABI handle only after native creation succeeds. */
	handle = vulkan_nondispatchable_handle(&sync->object);
	*pFence = (VkFence)(uintptr_t)handle;

	/* Succeeded: the fence retains its requested signaled or unsignaled state. */
	return VK_SUCCESS;
}

/*
 * Destroys an externally synchronized fence and its saved allocation.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroyFence(
	VkDevice device,
	VkFence fence,
	const VkAllocationCallbacks *pAllocator)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;

	/* The destruction call may supply compatible callbacks with different userdata. */
	owner = vulkan_device(device);
	sync = vulkan_sync_object((uint64_t)(uintptr_t)fence);
	sync_destroy(owner, sync, GPU_OP_DESTROY_FENCE, pAllocator);

	/* Succeeded: null fences are ignored and ordinary fence ownership is consumed. */
	return;
}

/*
 * Resets native fences and completed WSI payloads in one device transaction.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetFences(
	VkDevice device,
	uint32_t fenceCount,
	const VkFence *pFences)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	uint32_t index;

	/* Encode every native fence even if its active payload came from acquisition. */
	owner = vulkan_device(device);

	/* Native marker retirement must precede resetting any submitted native fence. */
	for (index = 0; index < fenceCount; index++) {
		/* Public handles resolve to the process-local proof borrowed by the host marker. */
		sync = vulkan_sync_object((uint64_t)(uintptr_t)pFences[index]);
		vulkan_sync_quiesce(sync);
	}

	vulkan_writer_init_for_object(&writer, &owner->object);
	vulkan_command_begin(&writer, GPU_OP_RESET_FENCES);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u32(&writer, fenceCount);
	vulkan_write_u64(&writer, fenceCount);
	for (index = 0; index < fenceCount; index++) {
		sync = vulkan_sync_object((uint64_t)(uintptr_t)pFences[index]);
		vulkan_write_u64(&writer, sync->object.wire_id);
	}

	/* Commit software reset only after the host accepted the native reset. */
	pthread_mutex_lock(&owner->mutex);

	status = vulkan_command_execute(owner->object.context, &writer, 8, &reader, VK_TRUE);
	if (status == VK_SUCCESS) {
		/* A reset fence no longer carries acquisition completion to host waiters. */
		for (index = 0; index < fenceCount; index++) {
			sync = vulkan_sync_object((uint64_t)(uintptr_t)pFences[index]);
			status = vulkan_external_fence_reset_locked(owner, sync);
			if (status != VK_SUCCESS)
				break;

			/*
			 * The native fence of a shared payload is now unsignaled and
			 * unsubmitted, as a new one, so its next submission needs no
			 * second native reset (vulkan_external_fence_prepare_locked):
			 * only this library's submissions signal the native object,
			 * whatever an alias does to the shared payload.
			 */
			if (sync->external != NULL)
				sync->native_unsubmitted = VK_TRUE;

			/* A signaled display event is not replayed; a pending one keeps observing. */
			vulkan_display_event_reset_locked(owner, sync);

			sync->notification = 0;
			sync->software_signaled = VK_FALSE;
		}
	}

	/* Preserve device loss for future local completion observations. */
	vulkan_sync_device_error(owner, status);

	pthread_mutex_unlock(&owner->mutex);

	/* Release independent reply and encoding storage after the transaction. */
	vulkan_reader_finish(&reader);
	vulkan_writer_finish(&writer);

	/* The waits for these fences observe them again: a payload may have changed under them. */
	for (index = 0; index < fenceCount; index++)
		vulkan_wake_notify_fence(owner, pFences[index]);

	/* Reports a refused or failed reset. */
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: all requested fences now have unsignaled payloads. */
	return VK_SUCCESS;
}

/*
 * Observes a native or completed acquisition fence without a GPU wait.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetFenceStatus(
	VkDevice device,
	VkFence fence)
{
	VkResult status;

	/* The fence's state; a pending queue marker is asked of the renderer. */
	status = sync_fence_status(device, fence, VK_FALSE);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: this fence's actual active payload is complete. */
	return VK_SUCCESS;
}

/*
 * Waits for the requested fence condition without retaining submission locks.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkWaitForFences(
	VkDevice device,
	uint32_t fenceCount,
	const VkFence *pFences,
	VkBool32 waitAll,
	uint64_t timeout)
{
	struct VkDevice_T *owner;
	VkResult status;

	/* Use the same fence semantics for public callers and internal idle markers. */
	owner = vulkan_device(device);
	status = vulkan_fences_wait(owner, fenceCount, pFences, waitAll, timeout);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the caller's all-or-any fence condition is satisfied. */
	return VK_SUCCESS;
}

/*
 * Creates one unsignaled native binary semaphore with no acquisition
 * payload, or a timeline semaphore (Vulkan 1.2), which the library keeps.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSemaphore(
	VkDevice device,
	const VkSemaphoreCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkSemaphore *pSemaphore)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;
	uint64_t handle;
	VkResult status;

	/* Create the native payload before allowing queue or WSI use. */
	owner = vulkan_device(device);
	status = sync_create(owner, VULKAN_OBJECT_SEMAPHORE, GPU_OP_CREATE_SEMAPHORE, GPU_OP_DESTROY_SEMAPHORE, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, pCreateInfo->flags, pAllocator, &sync);
	if (status != VK_SUCCESS)
		return status;

	/* A timeline semaphore is the library's; the renderer's binary one is never used then. */
	status = vulkan_timeline_create(owner, sync, pCreateInfo);
	if (status != VK_SUCCESS) {
		sync_destroy(owner, sync, GPU_OP_DESTROY_SEMAPHORE, pAllocator);
		return status;
	}

	/* Expose the standard non-dispatchable handle rather than its wire identity. */
	handle = vulkan_nondispatchable_handle(&sync->object);
	*pSemaphore = (VkSemaphore)(uintptr_t)handle;

	/* Succeeded: the ordinary binary semaphore is initially unsignaled. */
	return VK_SUCCESS;
}

/*
 * Destroys a binary semaphore after all submitted uses have completed.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroySemaphore(
	VkDevice device,
	VkSemaphore semaphore,
	const VkAllocationCallbacks *pAllocator)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;

	/* Honor compatible destruction callbacks while consuming this semaphore. */
	owner = vulkan_device(device);
	sync = vulkan_sync_object((uint64_t)(uintptr_t)semaphore);
	vulkan_timeline_destroy(sync);
	sync_destroy(owner, sync, GPU_OP_DESTROY_SEMAPHORE, pAllocator);

	/* Succeeded: the semaphore's local and native ownership is consumed. */
	return;
}

/*
 * Creates an initially reset event shared by ordinary host and GPU operations.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateEvent(
	VkDevice device,
	const VkEventCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkEvent *pEvent)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;
	uint64_t handle;
	VkResult status;

	/* A native driver's event is the library's (core12.c). */
	owner = vulkan_device(device);
	if (owner->object.context->native) {
		status = sync_event_local(owner, pAllocator, &sync);
		if (status != VK_SUCCESS)
			return status;
		handle = vulkan_nondispatchable_handle(&sync->object);
		*pEvent = (VkEvent)(uintptr_t)handle;

		/* Succeeded: the library's event begins reset. */
		return VK_SUCCESS;
	}

	/* Keep event state native so command buffers observe later host changes. */
	status = sync_create(owner, VULKAN_OBJECT_EVENT, GPU_OP_CREATE_EVENT, GPU_OP_DESTROY_EVENT, VK_STRUCTURE_TYPE_EVENT_CREATE_INFO, pCreateInfo->flags, pAllocator, &sync);
	if (status != VK_SUCCESS)
		return status;

	/* Publish only a successfully created event to the application. */
	handle = vulkan_nondispatchable_handle(&sync->object);
	*pEvent = (VkEvent)(uintptr_t)handle;

	/* Succeeded: the native event begins in its reset state. */
	return VK_SUCCESS;
}

/*
 * Destroys an event after the application has synchronized its outstanding uses.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroyEvent(
	VkDevice device,
	VkEvent event,
	const VkAllocationCallbacks *pAllocator)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;

	/* Honor the effective destruction allocator, including null-handle cleanup. */
	owner = vulkan_device(device);
	sync = vulkan_sync_object((uint64_t)(uintptr_t)event);

	/* A native driver's event is the library's alone. */
	if (sync != NULL && sync->library_event != NULL) {
		vulkan_event_destroy(sync);
		vulkan_object_free_with_allocator(&sync->object, pAllocator);
		return;
	}
	sync_destroy(owner, sync, GPU_OP_DESTROY_EVENT, pAllocator);

	/* Succeeded: the application no longer owns this event. */
	return;
}

/*
 * Reads the actual host-visible event state without consuming it.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetEventStatus(
	VkDevice device,
	VkEvent event)
{
	struct vulkan_sync *sync;
	VkResult status;

	/* A native driver's event is the library's. */
	sync = vulkan_sync_object((uint64_t)(uintptr_t)event);
	if (sync != NULL && sync->library_event != NULL)
		return vulkan_event_status(sync);

	/* Preserve EVENT_SET and EVENT_RESET as the event's meaningful answers. */
	status = sync_event_operation(device, event, GPU_OP_GET_EVENT_STATUS);
	if (status < 0)
		return status;

	/* Succeeded: report the native event state rather than a cached guess. */
	return status;
}

/*
 * Sets a native event so already submitted GPU waits can make progress.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkSetEvent(
	VkDevice device,
	VkEvent event)
{
	struct vulkan_sync *sync;
	VkResult status;

	/* A native driver's event is the library's; batches held back for it go now. */
	sync = vulkan_sync_object((uint64_t)(uintptr_t)event);
	if (sync != NULL && sync->library_event != NULL)
		return vulkan_event_host(sync, VK_TRUE);

	/* Execute this short host operation independently of GPU fence waiters. */
	status = sync_event_operation(device, event, GPU_OP_SET_EVENT);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the native event is signaled for subsequent dependency checks. */
	return VK_SUCCESS;
}

/*
 * Resets a native event after the application has synchronized prior use.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetEvent(
	VkDevice device,
	VkEvent event)
{
	struct vulkan_sync *sync;
	VkResult status;

	/* A native driver's event is the library's. */
	sync = vulkan_sync_object((uint64_t)(uintptr_t)event);
	if (sync != NULL && sync->library_event != NULL)
		return vulkan_event_host(sync, VK_FALSE);

	/* Keep host reset visible to the same event used by command buffers. */
	status = sync_event_operation(device, event, GPU_OP_RESET_EVENT);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the native event is reset. */
	return VK_SUCCESS;
}

/*
 * Signals acquisition completion without placing work behind a blocked queue.
 */
VkResult
vulkan_wsi_acquire_signal(
	struct VkDevice_T *device,
	VkSemaphore semaphore,
	VkFence fence)
{
	struct vulkan_sync *acquire_semaphore;
	struct vulkan_sync *acquire_fence;
	VkResult status;

	/* Resolve optional ordinary synchronization objects before taking ownership. */
	acquire_semaphore = vulkan_sync_object((uint64_t)(uintptr_t)semaphore);
	acquire_fence = vulkan_sync_object((uint64_t)(uintptr_t)fence);
	vulkan_sync_quiesce(acquire_fence);
	pthread_mutex_lock(&device->mutex);

	status = vulkan_sync_device_status_locked(device);
	if (status == VK_SUCCESS)
		status = vulkan_external_fence_acquire_locked(device, acquire_fence);

	if (status == VK_SUCCESS) {
		/* Queue wait encoding consumes this already completed payload exactly once. */
		if (acquire_semaphore != NULL)
			acquire_semaphore->software_signaled = VK_TRUE;

		/* Fence observation retains completion until an explicit fence reset. */
		if (acquire_fence != NULL)
			acquire_fence->software_signaled = VK_TRUE;
	}

	pthread_mutex_unlock(&device->mutex);

	/* A lost device cannot acquire a newly successful local completion. */
	if (status != VK_SUCCESS)
		return status;

	/* The waits for the fence see it signaled. */
	vulkan_wake_notify_fence(device, fence);

	/* Succeeded: native display release is represented by ordinary sync payloads. */
	return VK_SUCCESS;
}

/*
 * Samples capacity before reclamation and one nonblocking admission attempt.
 */
VkResult
vulkan_sync_capacity_query(
	struct VkQueue_T *queue,
	uint64_t *sequence)
{
	struct vulkan_context *context;
	struct gpu_job_capacity request;
	VkResult status;
	int error;

	/* Local failure must not be hidden by an otherwise healthy kernel snapshot. */
	context = queue->device->object.context;
	status = __atomic_load_n(&queue->device->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS)
		return status;

	/* Context loss may be published by an unrelated API family. */
	status = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS)
		return status;

	/* The domain is validated by the backend even when capacity is shared globally. */
	memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.flags = GPU_JOB_CAPACITY_QUERY;
	request.domain = queue->timeline_index;
	error = ioctl(context->fd, GPU_JOB_CAPACITY, &request);
	if (error != 0) {
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* A zero identity cannot protect the observation-to-sleep boundary. */
	if (request.sequence == 0) {
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Succeeded: subsequent reap and reserve occur after this exact observation. */
	*sequence = request.sequence;
	return VK_SUCCESS;
}

/*
 * Waits for admission changes without retaining queue, device or context locks.
 */
VkResult
vulkan_sync_capacity_wait(
	struct VkQueue_T *queue,
	uint64_t sequence)
{
	struct vulkan_context *context;
	struct gpu_job_capacity request;
	VkResult status;
	int error;
	int saved_error;

	/* Finite intervals also observe library-local loss when the kernel remains healthy. */
	context = queue->device->object.context;
	status = __atomic_load_n(&queue->device->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS)
		return status;

	/* A producer cannot retry work against a previously lost renderer namespace. */
	status = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS)
		return status;

	/* Kernel notification wakes immediately; the interval is only a local-error backstop. */
	memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.domain = queue->timeline_index;
	request.observed_sequence = sequence;
	request.timeout_ns = UINT64_C(250000000);
	error = ioctl(context->fd, GPU_JOB_CAPACITY, &request);
	saved_error = errno;
	if (error != 0) {
		/* Signals and the finite local-error interval leave the native request unaccepted. */
		if (saved_error == EINTR)
			return VK_SUCCESS;

		/* A local observation interval expiring does not consume admission or imply allocation failure. */
		if (saved_error == ETIMEDOUT)
			return VK_SUCCESS;

		/* A raced capacity observation asks for another snapshot and ordinary reservation attempt. */
		if (saved_error == EAGAIN)
			return VK_SUCCESS;

		/* Other failures invalidate the negotiated capacity contract. */
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Succeeded: the caller must reacquire its locks, revalidate and attempt admission again. */
	return VK_SUCCESS;
}

/*
 * Reserves all completion ownership before the native queue can accept work.
 */
VkResult
vulkan_sync_job_reserve(
	struct VkQueue_T *queue,
	struct vulkan_sync *sync,
	struct vulkan_notification **reserved,
	uint64_t *capacity_sequence,
	VkBool32 *prepared)
{
	struct vulkan_context *context;
	struct vulkan_notification *notification;
	struct gpu_job_reserve request;
	VkResult status;
	VkBool32 prepare_native;
	uint64_t generation;
	uint64_t observed_sequence;
	unsigned retired;
	int descriptor;
	int error;
	int saved_error;
	unsigned attempt;
	uint64_t mark;

	/* A failed reservation cannot leave a caller with partially published job storage. */
	*reserved = NULL;
	context = queue->device->object.context;
	if ((context->capabilities & GPU_CAP_JOB) == 0)
		return VK_ERROR_DEVICE_LOST;

	/* The shared payload and its native proof are prepared before binding a supervised job. */
	prepare_native = VK_FALSE;
	if (*prepared == VK_FALSE)
		prepare_native = VK_TRUE;

	/* Shared generation validation runs on every attempt while native reset runs only once. */
	mark = vulkan_timing_start();
	status = vulkan_external_fence_prepare_locked(queue->device, sync, &descriptor, &generation, prepare_native);
	vulkan_timing_add(VULKAN_TIMING_PREPARE, mark, 0);
	if (status != VK_SUCCESS)
		return status;
	mark = vulkan_timing_start();

	/* Later capacity retries revalidate the shared generation without repeating native preparation. */
	*prepared = VK_TRUE;

	/* Local bookkeeping must exist before any native submission or kernel reservation. */
	notification = calloc(1, sizeof(*notification));
	if (notification == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* A local or context failure must not be hidden by an otherwise healthy kernel reservation. */
	status = __atomic_load_n(&queue->device->error, __ATOMIC_ACQUIRE);
	if (status == VK_SUCCESS)
		status = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS) {
		free(notification);
		return status;
	}

	/*
	 * Reserves at once; only a full queue takes the capacity snapshot,
	 * then tries once more, so that capacity freed between the refusal
	 * and the snapshot is taken by the second try and capacity freed after
	 * the snapshot wakes the caller's wait.
	 */
	observed_sequence = 0;
	for (attempt = 0U; attempt < 2U; attempt++) {
		/* The snapshot a refused first try waits from. */
		if (attempt != 0U) {
			status = vulkan_sync_capacity_query(queue, &observed_sequence);
			if (status != VK_SUCCESS) {
				free(notification);
				return status;
			}
		}

		/* Reclaims only previously terminal jobs before reserving another bounded kernel slot. */
		vulkan_context_lock(context);

		status = sync_notifications_reap_if(context, &retired, 0);
		if (status != VK_SUCCESS) {
			vulkan_context_unlock(context);
			free(notification);
			return status;
		}

		/* One reservation pins both the exact generation and all later marker publication resources. */
		memset(&request, 0, sizeof(request));
		request.version = GPU_ABI_VERSION;
		request.size = sizeof(request);
		request.fd = descriptor;
		request.generation = generation;
		request.timeline = queue->timeline_index;
		error = ioctl(context->fd, GPU_JOB_RESERVE, &request);
		saved_error = errno;
		if (error == 0)
			break;
		vulkan_context_unlock(context);

		/* A full queue tries again after the snapshot; another failure ends the reservation. */
		if (saved_error == EAGAIN)
			continue;
		free(notification);

		/* Actual allocation failure remains distinct from temporarily occupied job slots. */
		if (saved_error == ENOMEM)
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;

		/* A negotiated backend that cannot reserve its promised contract is unusable. */
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Backpressure on both tries asks the caller to release producer locks before waiting for capacity. */
	if (error != 0) {
		free(notification);
		*capacity_sequence = observed_sequence;
		return VK_NOT_READY;
	}

	/* A successful reservation must have an observable, nonzero lifetime identity. */
	if (request.sequence == 0) {
		vulkan_context_unlock(context);
		free(notification);
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* The transaction pin prevents another observer from reclaiming a reserved job before commit. */
	notification->sequence = request.sequence;
	notification->waiters = 1;
	notification->next = context->notifications;
	context->notifications = notification;
	sync->notification = request.sequence;
	*reserved = notification;

	vulkan_context_unlock(context);

	/* The reservation's time, of a successful one. */
	vulkan_timing_add(VULKAN_TIMING_RESERVE, mark, 0);

	/* Succeeded: producer supervision remains active even if userspace now stops. */
	return VK_SUCCESS;
}

/*
 * Commits accepted work or cancels only a definite native refusal: out of
 * memory, or refused (the executor turned the transaction down before any
 * of its work reached the GPU) with any result.
 */
VkResult
vulkan_sync_job_finish(
	struct VkQueue_T *queue,
	struct vulkan_sync *sync,
	struct vulkan_notification *reserved,
	VkResult native_status,
	VkBool32 accepted,
	VkBool32 refused)
{
	struct vulkan_context *context;
	struct vulkan_notification **link;
	struct gpu_job_action action;
	unsigned long operation;
	VkBool32 canceled;
	int error;

	/* Encoding and reservation errors leave no kernel transaction to finish. */
	if (reserved == NULL)
		return native_status;

	/* Native success publishes only the marker resources already held by the kernel. */
	context = queue->device->object.context;
	memset(&action, 0, sizeof(action));
	action.version = GPU_ABI_VERSION;
	action.size = sizeof(action);
	action.sequence = reserved->sequence;
	operation = GPU_JOB_COMMIT;
	canceled = VK_FALSE;
	if (native_status != VK_SUCCESS || accepted == VK_FALSE) {
		/* Native device loss or uncertain acceptance must retain quarantine and terminal ERROR. */
		operation = GPU_JOB_CANCEL;
		if (accepted != VK_FALSE ||
		    (refused == VK_FALSE && native_status != VK_ERROR_OUT_OF_HOST_MEMORY &&
		     native_status != VK_ERROR_OUT_OF_DEVICE_MEMORY)) {
			action.flags = GPU_JOB_CANCEL_FAULT;
			native_status = VK_ERROR_DEVICE_LOST;
		} else {
			/* A definite rejection permits reservation rollback without signaling the payload. */
			canceled = VK_TRUE;
		}
	}

	/* The transaction retains its ledger entry until the exact kernel decision is known. */
	vulkan_context_lock(context);

	error = ioctl(context->fd, operation, &action);
	if (error != 0) {
		/* Failure after native acceptance is terminal, never an ordinary retryable reservation. */
		reserved->waiters--;
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		vulkan_context_unlock(context);
		return VK_ERROR_DEVICE_LOST;
	}

	/* A canceled unsubmitted job owns no kernel record and leaves the original payload pending. */
	if (canceled != VK_FALSE) {
		link = &context->notifications;

		/* Removes only the transaction-owned entry whose kernel reservation was canceled. */
		while (*link != NULL && *link != reserved)
			link = &(*link)->next;

		/* The transaction pin guarantees that no other observer could have removed this entry. */
		if (*link == reserved)
			*link = reserved->next;

		sync->notification = 0;
		free(reserved);
	} else {
		/* Committed or faulted jobs remain owned until terminal WAIT consumption or context close. */
		reserved->waiters--;
	}

	vulkan_context_unlock(context);

	/* Preserves the original native failure after completing its ownership transition. */
	if (native_status != VK_SUCCESS)
		return native_status;

	/* Succeeded: the kernel owns every accepted job's completion independently of userspace. */
	return VK_SUCCESS;
}

/*
 * Polls native and acquisition fences with the caller's exact timeout policy.
 */
VkResult
vulkan_fences_wait(
	struct VkDevice_T *device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 all,
	uint64_t timeout_ns)
{
	struct vulkan_notification **pins;
	struct pollfd *descriptors;
	struct vulkan_wake wake;
	size_t descriptor_count;
	VkResult status;
	VkBool32 lost;

	/* Any-wait pins keep another observer from consuming its level-triggered wake. */
	pins = NULL;
	descriptors = NULL;
	if (!all && count != 0) {
		pins = calloc(count, sizeof(*pins));
		if (pins == NULL)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/*
	 * The descriptors a sleeping pass polls: the context, one external
	 * payload per fence, the wake and every display-event registration.
	 */
	if (count != 0) {
		status = sync_wait_capacity(count, fences, &descriptor_count);
		if (status != VK_SUCCESS) {
			free(pins);
			return status;
		}

		descriptors = calloc(descriptor_count, sizeof(*descriptors));
		if (descriptors == NULL) {
			free(pins);
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		}
	}

	/*
	 * The wake is registered only by a pass that finds a fence nothing
	 * else signals to this wait: an unsubmitted one, or a display-event one.
	 */
	memset(&wake, 0, sizeof(wake));
	wake.read_fd = -1;
	wake.write_fd = -1;

	/* One cleanup boundary retires every pin and the wake after success, timeout or device loss. */
	status = sync_fences_wait(device, count, fences, all, timeout_ns, pins, descriptors, &wake);
	sync_notifications_unpin(device->object.context, count, pins);
	vulkan_wake_destroy(&wake);
	free(pins);
	free(descriptors);

	/*
	 * A terminal shared payload reports the producer's loss to this waiter, but
	 * only this device's own context loss invalidates its later observations.
	 * An imported fence whose foreign producer died leaves this device usable.
	 */
	if (status == VK_ERROR_DEVICE_LOST) {
		lost = sync_context_lost(device->object.context);
		if (lost != VK_FALSE) {
			pthread_mutex_lock(&device->mutex);

			vulkan_sync_device_error(device, status);

			pthread_mutex_unlock(&device->mutex);
		}
	}

	/* Reports a timeout, a lost device or a failed allocation. */
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the requested payload condition was observed without losing a wake. */
	return VK_SUCCESS;
}

/* Reports whether the kernel already publishes loss for this device's own context. */
static VkBool32
sync_context_lost(
	struct vulkan_context *context)
{
	struct pollfd descriptor;
	int ready;

	/* POLLERR is the kernel's sticky local or device loss for exactly this open. */
	descriptor.fd = context->fd;
	descriptor.events = 0;
	descriptor.revents = 0;
	ready = poll(&descriptor, 1, 0);
	if (ready < 0)
		return VK_TRUE;

	/* A descriptor the kernel can no longer serve is treated as lost. */
	if ((descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
		return VK_TRUE;

	/* Succeeded: this context is healthy; the observed loss belongs to a foreign producer. */
	return VK_FALSE;
}

/*
 * Converts an ordinary non-dispatchable sync handle into its retained object.
 */
struct vulkan_sync *
vulkan_sync_object(
	uint64_t handle)
{
	struct vulkan_object *object;

	/* Keep all standard handle representation changes in the common helper. */
	object = vulkan_nondispatchable_object(handle);

	/* Succeeded: the common object is the first member of every sync allocation. */
	return (struct vulkan_sync *)object;
}

/*
 * Observes context loss before accepting a locally completed synchronization payload.
 */
VkResult
vulkan_sync_device_status_locked(
	struct VkDevice_T *device)
{
	VkResult status;

	/* Device-local loss and transport loss both invalidate subsequent completion. */
	status = __atomic_load_n(&device->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS)
		return status;

	/* Other API families publish context failure without taking this device mutex. */
	status = __atomic_load_n(&device->object.context->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: no earlier device or shared transport failure is hidden. */
	return VK_SUCCESS;
}

/*
 * Executes one native status or event operation while its caller owns the device.
 */
VkResult
vulkan_sync_status_locked(
	struct VkDevice_T *device,
	struct vulkan_sync *sync,
	uint32_t opcode)
{
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;

	/* Encode only renderer identities, never application pointers or handles. */
	vulkan_writer_init_for_object(&writer, &sync->object);
	vulkan_command_begin(&writer, opcode);
	vulkan_write_u64(&writer, device->object.wire_id);
	vulkan_write_u64(&writer, sync->object.wire_id);
	status = vulkan_command_execute(device->object.context, &writer, 8, &reader, VK_TRUE);
	vulkan_sync_device_error(device, status);

	/* Both independent buffers expire after this short transaction. */
	vulkan_reader_finish(&reader);
	vulkan_writer_finish(&writer);
	if (status < 0)
		return status;

	/* Succeeded: preserve the native status, including an unsignaled payload. */
	return status;
}

/*
 * Records device loss before a later local payload can report success.
 */
void
vulkan_sync_device_error(
	struct VkDevice_T *device,
	VkResult status)
{
	/* Host allocation pressure does not by itself invalidate the Vulkan device. */
	if (status == VK_ERROR_DEVICE_LOST) {
		vulkan_device_error(device, status);
		vulkan_context_error(device->object.context, status);
	}

	/* Succeeded: device-loss state remains sticky for all sync observers. */
	return;
}

/*
 * Samples a monotonic nanosecond clock without retaining Vulkan locks.
 */
VkResult
vulkan_sync_clock(
	uint64_t *nanoseconds)
{
	struct timespec sample;
	int error;

	/* A failed timing source cannot safely implement a Vulkan timeout. */
	error = clock_gettime(CLOCK_MONOTONIC, &sample);
	if (error != 0)
		return VK_ERROR_DEVICE_LOST;

	/* Guard the nanosecond conversion before multiplying an arbitrary epoch. */
	if ((uint64_t)sample.tv_sec > UINT64_MAX / UINT64_C(1000000000))
		return VK_ERROR_DEVICE_LOST;

	/* Bound the final fractional second independently of the multiplication. */
	*nanoseconds = (uint64_t)sample.tv_sec * UINT64_C(1000000000);
	if ((uint64_t)sample.tv_nsec > UINT64_MAX - *nanoseconds)
		return VK_ERROR_DEVICE_LOST;

	/* Succeeded: expose one monotonic sample with nanosecond timeout units. */
	*nanoseconds += (uint64_t)sample.tv_nsec;
	return VK_SUCCESS;
}

/*
 * Sleeps between two nonblocking observations while leaving all Vulkan locks free.
 *
 * Only a wait for query results uses it: the renderer tells nobody when a
 * query becomes available, so the wait asks again after the pause.
 */
VkResult
vulkan_sync_pause(
	uint64_t nanoseconds)
{
	struct timespec delay;
	int error;

	/* Let an interrupt shorten this pause because the caller rechecks its deadline. */
	delay.tv_sec = (time_t)(nanoseconds / UINT64_C(1000000000));
	delay.tv_nsec = (long)(nanoseconds % UINT64_C(1000000000));
	error = nanosleep(&delay, NULL);
	if (error != 0) {
		/* An ordinary signal is an opportunity to observe completion again. */
		if (errno != EINTR)
			return VK_ERROR_DEVICE_LOST;
	}

	/* Succeeded: the caller can perform another short completion observation. */
	return VK_SUCCESS;
}

/*
 * Observes the exact supervised job without issuing another native status command.
 */
VkResult
vulkan_sync_job_status(
	struct vulkan_sync *sync,
	uint64_t timeout_ns)
{
	struct vulkan_context *context;
	struct vulkan_notification *notification;
	struct gpu_command_wait wait;
	VkResult status;
	uint64_t sequence;
	unsigned retired;
	int error;
	int saved_error;

	/* Unsubmitted and synchronously acquired fences have no native marker borrowing their identity. */
	sequence = sync->notification;
	if (sequence == 0)
		return VK_SUCCESS;

	/* Device loss remains terminal even after its failing record has already been consumed. */
	context = sync->object.context;
	status = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);
	if (status != VK_SUCCESS)
		return status;

	/* A consumed ledger entry is terminal; pending entries cannot be reclaimed by a reaper. */
	vulkan_context_lock(context);

	/* Another reaper may publish loss between the initial sample and this lock acquisition. */
	status = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);

	/* The protected ledger snapshot cannot precede the terminal error just sampled. */
	notification = sync_notification_find(context, sequence);

	/*
	 * Only a record the ledger still holds is worth a reap (a grown ledger
	 * is reaped, which may consume this one): a consumed one stays consumed,
	 * and its native fence is free without a system call.
	 */
	if (status == VK_SUCCESS && notification != NULL) {
		status = sync_notifications_reap_if(context, &retired, 0);
		notification = sync_notification_find(context, sequence);
	}

	vulkan_context_unlock(context);

	/* Reaping preserves device failure even when it consumes the failing record. */
	if (status != VK_SUCCESS)
		return status;

	/* A previously consumed terminal marker no longer accesses its native fence. */
	if (notification == NULL)
		return VK_SUCCESS;

	/* Exact nonconsuming WAIT permits independent CPU and exported-payload observers. */
	memset(&wait, 0, sizeof(wait));
	wait.version = GPU_ABI_VERSION;
	wait.size = sizeof(wait);
	wait.sequence = sequence;
	wait.timeout_ns = timeout_ns;
	error = ioctl(context->fd, GPU_COMMAND_WAIT, &wait);
	saved_error = errno;
	if (error != 0) {
		/* Another reaper may consume this now-terminal record after the local snapshot. */
		if (saved_error == ENOENT) {
			/* A reaper publishes terminal failure under the same lock as its consuming WAIT. */
			vulkan_context_lock(context);

			status = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);

			vulkan_context_unlock(context);

			/* Consuming a failed marker cannot turn its final native use into success. */
			if (status != VK_SUCCESS)
				return status;

			/* Succeeded: another observer already consumed this terminal marker. */
			return VK_SUCCESS;
		}

		/* A deadline or interruption leaves the accepted job and its generation intact. */
		if (saved_error == EAGAIN || saved_error == ETIMEDOUT || saved_error == EINTR)
			return VK_NOT_READY;

		/* A failed completion channel cannot prove that the native object is reusable. */
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Driver failure is terminal and cannot be promoted to successful native completion. */
	if (wait.status != 0) {
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Succeeded: the strict host marker has ended every access to this native fence. */
	return VK_SUCCESS;
}

/*
 * Reclaims every ended job on the ledger, however short it is: one system
 * call for each record without a waiter, which each ended record needs
 * once anyway.
 */
VkResult
vulkan_sync_ledger_reap(
	struct vulkan_context *context)
{
	VkResult status;
	unsigned retired;

	/* The reap consumes kernel records only while the context owns every ledger pointer. */
	vulkan_context_lock(context);

	status = sync_notifications_reap_if(context, &retired, 1);

	vulkan_context_unlock(context);

	/* A consumed failed record has published the device loss. */
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the ledger holds only records not yet known to have ended. */
	return VK_SUCCESS;
}

/*
 * Tells from the local ledger alone whether a supervised job has ended: one
 * whose record a reap consumed is over (and its native fence free), one whose
 * record the ledger still holds is taken as pending, whatever the GPU did
 * since, until a later reap; no native status command is issued.
 */
VkResult
vulkan_sync_job_retired(
	struct vulkan_sync *sync)
{
	struct vulkan_context *context;
	struct vulkan_notification *notification;
	VkResult status;
	uint64_t sequence;

	/* Unsubmitted and synchronously acquired fences have no native marker borrowing their identity. */
	sequence = sync->notification;
	if (sequence == 0)
		return VK_SUCCESS;

	/* A reaper publishes a failed record's loss under the same lock as its removal from the ledger. */
	context = sync->object.context;
	vulkan_context_lock(context);

	status = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);
	notification = sync_notification_find(context, sequence);

	vulkan_context_unlock(context);

	/* Device loss stays terminal even when the failing record is already consumed. */
	if (status != VK_SUCCESS)
		return status;

	/* A record still on the ledger may yet be in use by the GPU. */
	if (notification != NULL)
		return VK_NOT_READY;

	/* Succeeded: a reap consumed the job's terminal record, so no native access remains. */
	return VK_SUCCESS;
}

/*
 * Makes a monotonic reading (nanoseconds, advancing once a scheduler tick)
 * fine with the time counter, where user mode may read it (riscv64's
 * rdtime): the counter's rate is measured against the monotonic clock over
 * the first TIMING_CALIBRATE_NS, and its offset is the largest by which a
 * reading of the monotonic clock was ahead of the counter (negative when
 * the counter started before the monotonic clock), which the tick makes
 * at most one tick short.  Until the rate is known, and elsewhere,
 * the reading is returned as it is.  Only a diagnostic: the shared state
 * is kept with relaxed atomics, and a race only refines it later.
 */
static uint64_t
timing_fine(
	uint64_t monotonic)
{
#if defined(__riscv)
	uint64_t counter;
	uint64_t first_counter;
	uint64_t first_monotonic;
	uint64_t rate;
	uint64_t scaled;
	int64_t offset;
	int64_t ahead;

	/* The counter now. */
	__asm__ volatile("rdtime %0" : "=r"(counter));

	/* The first reading starts the rate's measurement. */
	first_monotonic = __atomic_load_n(&timing_first_monotonic, __ATOMIC_RELAXED);
	if (first_monotonic == 0) {
		__atomic_store_n(&timing_first_counter, counter, __ATOMIC_RELAXED);
		__atomic_store_n(&timing_first_monotonic, monotonic, __ATOMIC_RELAXED);
		return monotonic;
	}

	/* The rate, measured once the span is long enough for the tick to matter little (the span's counts times 10^9 fit for any rate below 9 GHz). */
	rate = __atomic_load_n(&timing_rate, __ATOMIC_RELAXED);
	if (rate == 0) {
		first_counter = __atomic_load_n(&timing_first_counter, __ATOMIC_RELAXED);
		if (monotonic - first_monotonic < TIMING_CALIBRATE_NS || counter <= first_counter)
			return monotonic;
		rate = (counter - first_counter) * UINT64_C(1000000000) / (monotonic - first_monotonic);
		if (rate == 0)
			return monotonic;
		__atomic_store_n(&timing_rate, rate, __ATOMIC_RELAXED);
	}

	/* The counter in nanoseconds, and the largest amount the monotonic clock was ahead of it. */
	scaled = (counter / rate) * UINT64_C(1000000000) + (counter % rate) * UINT64_C(1000000000) / rate;
	offset = __atomic_load_n(&timing_offset, __ATOMIC_RELAXED);
	ahead = (int64_t)monotonic - (int64_t)scaled;
	if (ahead > offset) {
		__atomic_store_n(&timing_offset, ahead, __ATOMIC_RELAXED);
		offset = ahead;
	}

	/* Succeeded: the counter's time on the monotonic clock's scale. */
	return (uint64_t)((int64_t)scaled + offset);
#else
	/* No counter user mode may read: the reading as it is. */
	return monotonic;
#endif
}

/*
 * Reads the clock for the start of a timed part, when the submission
 * timing is on.
 */
uint64_t
vulkan_timing_start(
	void)
{
	struct timespec sample;
	const char *variable;
	int state;

	/* Whether the timing is on, read from the environment once. */
	state = __atomic_load_n(&timing_state, __ATOMIC_ACQUIRE);
	if (state == 0) {
		variable = getenv(VULKAN_TIMING_VARIABLE);
		state = 1;
		if (variable != NULL && variable[0] != '\0' && strcmp(variable, "0") != 0)
			state = 2;
		__atomic_store_n(&timing_state, state, __ATOMIC_RELEASE);
	}

	/* Off: nothing is timed. */
	if (state != 2)
		return 0;

	/* A clock that fails times nothing. */
	if (clock_gettime(CLOCK_MONOTONIC, &sample) != 0)
		return 0;

	/* Succeeded: the time now, finer than the tick where the counter is readable, never 0. */
	return timing_fine((uint64_t)sample.tv_sec * UINT64_C(1000000000) + (uint64_t)sample.tv_nsec) + 1U;
}

/*
 * Adds the time since start to a part's sum, count and largest.
 */
void
vulkan_timing_add(
	enum vulkan_timing_part part,
	uint64_t start,
	uint32_t opcode)
{
	uint64_t now;
	uint64_t spent;

	/* A part started while the timing was off. */
	if (start == 0)
		return;

	/* Its time. */
	now = vulkan_timing_start();
	if (now < start)
		return;
	spent = now - start;

	/* The sums, and the largest with its transaction (the recording thread adds to them too). */
	(void)__atomic_add_fetch(&timing_sums[part], spent, __ATOMIC_RELAXED);
	(void)__atomic_add_fetch(&timing_counts[part], 1U, __ATOMIC_RELAXED);
	if (spent > __atomic_load_n(&timing_most[part], __ATOMIC_RELAXED)) {
		__atomic_store_n(&timing_most[part], spent, __ATOMIC_RELAXED);
		if (part == VULKAN_TIMING_CONTEXT_HOLD)
			__atomic_store_n(&timing_hold_opcode, opcode, __ATOMIC_RELAXED);
	}
}

/*
 * Says the submission timing's sums to stderr every
 * VULKAN_TIMING_REPORT_NS: each part's count, average and largest in
 * microseconds, then clears them.
 */
void
vulkan_timing_report(
	void)
{
	static const char *const names[VULKAN_TIMING_PARTS] = {
		"submit", "quiesce", "queue_lock", "device_lock", "prepare", "reserve", "execute", "finish",
		"capacity", "context_wait", "context_hold", "present_prepare", "present_record", "present_submit", "present",
		"private_fence", "reap", "command_ran", "command_deferred", "handoff", "handoff_room", "sender_sleep",
		"sender_wake", "drain",
	};
	uint64_t now;
	uint64_t count;
	uint64_t sum;
	uint64_t most;
	unsigned part;

	/* Off, or not yet time. */
	now = vulkan_timing_start();
	if (now == 0)
		return;
	if (timing_reported == 0)
		timing_reported = now;
	if (now - timing_reported < VULKAN_TIMING_REPORT_NS)
		return;
	timing_reported = now;

	/* One line: each part that ran. */
	fprintf(stderr, "VULKAN TIMING");
	for (part = 0; part < VULKAN_TIMING_PARTS; part++) {
		/* Taken and cleared at once, as the recording thread may add to them meanwhile. */
		count = __atomic_exchange_n(&timing_counts[part], 0U, __ATOMIC_RELAXED);
		sum = __atomic_exchange_n(&timing_sums[part], 0U, __ATOMIC_RELAXED);
		most = __atomic_exchange_n(&timing_most[part], 0U, __ATOMIC_RELAXED);
		if (count == 0)
			continue;
		fprintf(stderr, " %s=%llu/%llu/%llu", names[part],
			(unsigned long long)count,
			(unsigned long long)(sum / count / 1000U),
			(unsigned long long)(most / 1000U));
	}
	fprintf(stderr, " hold_opcode=%u (count/average us/largest us)\n", (unsigned)__atomic_exchange_n(&timing_hold_opcode, 0U, __ATOMIC_RELAXED));
}

/*
 * Retires native marker use before reset, import or fence destruction.
 */
void
vulkan_sync_quiesce(
	struct vulkan_sync *sync)
{
	struct VkDevice_T *device;
	VkResult status;

	/* Null synchronization handles own no native marker lifetime. */
	if (sync == NULL)
		return;

	/* Waits for this process's accepted job without retaining queue, device or context locks. */
	for (;;) {
		/* An interrupted observation retains the same native lifetime until terminal completion. */
		status = vulkan_sync_job_status(sync, UINT64_MAX);
		if (status != VK_NOT_READY)
			break;
	}

	/* A failed producer remains lost after its old native identity is retired locally. */
	if (status != VK_SUCCESS) {
		device = (struct VkDevice_T *)sync->object.parent;
		vulkan_device_error(device, VK_ERROR_DEVICE_LOST);
	}

	/* Succeeded: no healthy pending marker may still borrow this native fence. */
	return;
}

/*
 * Observes a fence for vkGetFenceStatus and the waits.  A native fence whose
 * queue marker already ended is complete without a renderer round trip (the
 * marker follows all the work submitted with the fence); with trust_marker a
 * marker still pending also reports it unsignaled without one, for a wait
 * that sleeps on the marker next.
 */
static VkResult
sync_fence_status(
	VkDevice device,
	VkFence fence,
	VkBool32 trust_marker)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;
	VkResult status;
	VkBool32 fired;

	/* Resolve the ordinary fence object before its brief payload transaction. */
	owner = vulkan_device(device);
	sync = vulkan_sync_object((uint64_t)(uintptr_t)fence);
	pthread_mutex_lock(&owner->mutex);

	status = vulkan_sync_device_status_locked(owner);
	if (status == VK_SUCCESS) {
		/* Observes a pending display event of the fence's permanent payload; a spent one has none. */
		fired = VK_FALSE;
		if (sync->external == NULL &&
		    !sync->software_signaled &&
		    (sync->event == VULKAN_SYNC_EVENT_HOTPLUG ||
		     sync->event == VULKAN_SYNC_EVENT_REFRESH ||
		     sync->event == VULKAN_SYNC_EVENT_OVERLAY_LOST))
			fired = vulkan_display_event_signaled(sync);

		/* An observed display event stays signaled until the fence is reset. */
		if (fired)
			sync->software_signaled = VK_TRUE;

		/* Software completion is valid only after WSI released the actual image. */
		if (sync->external != NULL) {
			status = vulkan_external_fence_status_locked(owner, sync);
		} else if (sync->software_signaled) {
			status = VK_SUCCESS;
		} else if (sync->event != VULKAN_SYNC_EVENT_NONE && sync->notification == 0) {
			/* No queue had this event fence since its last reset: the native payload is unsignaled. */
			status = VK_NOT_READY;
		} else {
			status = sync_fence_native_status(owner, sync, trust_marker);
		}
	}

	/* Shared producer failure follows the same sticky device-loss rule as native failure. */
	vulkan_sync_device_error(owner, status);

	pthread_mutex_unlock(&owner->mutex);

	/* Preserve native NOT_READY and device-loss results without coercion. */
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: this fence's actual active payload is complete. */
	return VK_SUCCESS;
}

/*
 * Observes a native fence while its caller owns the device mutex: by its
 * queue marker when the fence has one that ended (complete), or that is
 * pending when trust_marker (unsignaled), else by the renderer.
 */
static VkResult
sync_fence_native_status(
	struct VkDevice_T *owner,
	struct vulkan_sync *sync,
	VkBool32 trust_marker)
{
	VkResult status;

	/* A fence with a queue marker: the marker's state, without waiting. */
	if (sync->notification != 0) {
		status = vulkan_sync_job_status(sync, 0);
		if (status < 0)
			return status;

		/* The marker ended after the fence's work: the fence is signaled. */
		if (status == VK_SUCCESS)
			return VK_SUCCESS;

		/* A wait that sleeps on the marker next takes the pending marker as unsignaled. */
		if (trust_marker)
			return VK_NOT_READY;
	}

	/* The renderer's answer, for a fence without a marker or one still pending. */
	status = vulkan_sync_status_locked(owner, sync, GPU_OP_GET_FENCE_STATUS);
	if (status < 0)
		return status;

	/* Succeeded: the native status, signaled or not. */
	return status;
}

/*
 * Observes native payloads while retaining any-wait notification ownership.
 *
 * Each pass observes every fence and then sleeps on what can change the
 * pending ones: a queue marker, an external payload, a display-event
 * fence's kernel registrations, or the wake that a submission, reset,
 * import or acquisition of a pending unsubmitted fence arms (and that the
 * device's and the context's errors arm too).  The wake is registered
 * before the observation the pass sleeps after, and drained before each
 * observation, so a change between the two leaves its token and is not
 * lost.  No pass sleeps for a fixed time: each sleep ends on one of those.
 */
static VkResult
sync_fences_wait(
	struct VkDevice_T *device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 all,
	uint64_t timeout_ns,
	struct vulkan_notification **pins,
	struct pollfd *descriptors,
	struct vulkan_wake *wake)
{
	uint64_t started;
	uint64_t now;
	uint64_t delay;
	uint64_t elapsed;
	uint32_t index;
	uint32_t completed;
	uint32_t descriptor_count;
	uint32_t checked_count;
	VkBool32 external_pending;
	VkBool32 event_pending;
	VkBool32 woken;
	uint64_t sequence;
	uint64_t first_sequence;
	VkBool32 missing;
	VkBool32 first_pending;
	VkBool32 first_woken;
	VkBool32 wake_needed;
	VkBool32 completions;
	struct vulkan_sync *sync;
	struct vulkan_sync *first_external;
	struct vulkan_sync *first_event;
	struct vulkan_notification *notification;
	struct vulkan_context *context;
	VkResult status;
	VkBool32 trust_marker;

	/* Keep candidate records under the same context ledger as every consumer. */
	context = device->object.context;

	/* A wait that sleeps takes a pending queue marker as unsignaled; a zero timeout asks the renderer. */
	trust_marker = VK_FALSE;
	if (timeout_ns != 0)
		trust_marker = VK_TRUE;

	/* Measure one deadline before the first observation, including transaction time. */
	status = vulkan_sync_clock(&started);
	if (status != VK_SUCCESS)
		return status;

	/* Give other host threads an opportunity to submit and signal between polls. */
	for (;;) {
		/* A fresh candidate snapshot covers each new observation and its following poll. */
		sync_notifications_unpin(context, count, pins);

		/* Clears the tokens this observation answers; a change after it arms the wake again. */
		if (wake->read_fd >= 0)
			vulkan_wake_drain(wake);

		/* Each individual observation releases its device and transport locks. */
		completed = 0;
		first_sequence = 0;
		first_external = NULL;
		first_event = NULL;
		first_woken = VK_FALSE;
		first_pending = VK_TRUE;
		missing = VK_FALSE;
		wake_needed = VK_FALSE;
		completions = VK_FALSE;
		descriptor_count = 1;
		for (index = 0; index < count; index++) {
			/* Pin before observing status, closing the observe-to-poll consumption race. */
			if (pins != NULL) {
				pthread_mutex_lock(&device->mutex);

				sync = vulkan_sync_object((uint64_t)(uintptr_t)fences[index]);
				sequence = sync->notification;
				vulkan_context_lock(context);

				/* A previously consumed marker requires only the native observation below. */
				for (notification = context->notifications; notification != NULL; notification = notification->next) {
					if (notification->sequence == sequence) {
						notification->waiters++;
						pins[index] = notification;
						break;
					}
				}

				vulkan_context_unlock(context);

				pthread_mutex_unlock(&device->mutex);
			}

			status = sync_fence_status((VkDevice)device, fences[index], trust_marker);
			if (status < 0)
				return status;

			/* Count only completed native or acquisition payloads. */
			if (status == VK_SUCCESS) {
				completed++;

				/* Any-fence waiting ends at the first successful observation. */
				if (!all)
					break;
			} else {
				/* Snapshot what can signal the fence under the same mutex as fence reset and submit. */
				pthread_mutex_lock(&device->mutex);

				sync = vulkan_sync_object((uint64_t)(uintptr_t)fences[index]);
				sequence = sync->notification;
				external_pending = VK_FALSE;
				event_pending = VK_FALSE;
				if (sync->external != NULL) {
					/* The shared payload's descriptor signals it. */
					external_pending = VK_TRUE;
					if (!all) {
						descriptors[descriptor_count].fd = vulkan_external_fence_descriptor(sync);
						descriptors[descriptor_count].events = POLLIN;
						descriptors[descriptor_count].revents = 0;
						descriptor_count++;
					}
				} else if (sync->event == VULKAN_SYNC_EVENT_HOTPLUG ||
					   sync->event == VULKAN_SYNC_EVENT_REFRESH ||
					   sync->event == VULKAN_SYNC_EVENT_OVERLAY_LOST) {
					/* The kernel registrations signal it. */
					event_pending = VK_TRUE;
				}

				pthread_mutex_unlock(&device->mutex);

				/*
				 * The wake is what reaches the wait for a fence no queue
				 * holds, and for a display-event fence (which also sleeps
				 * on its registrations): a later submission, reset, import
				 * or acquisition arms it, and so does a device error.
				 */
				woken = VK_FALSE;
				if (event_pending) {
					woken = VK_TRUE;
				} else if (sequence == 0 && !external_pending) {
					woken = VK_TRUE;
				}

				/* All waits may block on one required fence; any waits need every candidate. */
				if (first_pending) {
					first_sequence = sequence;
					if (external_pending)
						first_external = sync;

					/* A display-event fence is the one the wait registers. */
					if (event_pending)
						first_event = sync;

					/* The first fence's own wake decides whether to sleep at all. */
					first_woken = woken;
					first_pending = VK_FALSE;
				}

				/* An any-wait sleeps on every pending fence's source. */
				if (!all) {
					/* A queue marker or a shared payload ends on the context's completions. */
					if (sequence != 0 || external_pending)
						completions = VK_TRUE;

					/* The wake is needed by the fences only it reaches. */
					if (woken)
						wake_needed = VK_TRUE;

					/*
					 * A queue marker the pin did not find was submitted
					 * between the pin and the observation (a consumed
					 * record would have been observed complete): the next
					 * pass pins its record before it sleeps.
					 */
					if (pins[index] == NULL &&
					    sequence != 0 &&
					    !external_pending)
						missing = VK_TRUE;
				}
			}
		}

		/* All-fence and any-fence conditions have separate debugger decisions. */
		if (all) {
			/* Every requested fence has been observed complete. */
			if (completed == count)
				break;
		} else {
			/* At least one observed completion satisfies an any-fence wait. */
			if (completed != 0)
				break;
		}

		/* A zero timeout performs exactly one observation pass. */
		if (timeout_ns == 0)
			return VK_TIMEOUT;

		/* An all-wait sleeps on its first pending fence, whose source decides whether it needs the wake. */
		if (all &&
		    first_external == NULL &&
		    first_sequence == 0 &&
		    first_woken)
			wake_needed = VK_TRUE;

		/*
		 * A wait that sleeps on the wake registers it, and then observes
		 * again before it sleeps: a change before the registration was
		 * not announced to it.
		 */
		if (wake_needed && wake->read_fd < 0) {
			status = vulkan_wake_create_fences(wake, device, count, fences);
			if (status != VK_SUCCESS)
				return status;

			continue;
		}

		/* Bound ordinary waits without imposing a finite limit on UINT64_MAX. */
		delay = UINT64_MAX;
		if (timeout_ns != UINT64_MAX) {
			/* Count wire processing against the original finite deadline. */
			status = vulkan_sync_clock(&now);
			if (status != VK_SUCCESS)
				return status;

			/* Unsigned subtraction also expires a clock that moves backward. */
			elapsed = now - started;
			if (elapsed >= timeout_ns)
				return VK_TIMEOUT;

			/* Never deliberately sleep beyond the remaining caller deadline. */
			delay = timeout_ns - elapsed;
		}

		/* Exact queue markers wake normal waits without recurring status transactions. */
		if (all && first_external != NULL) {
			status = vulkan_external_fence_wait(device, first_external, delay);
		} else if (all && first_sequence != 0) {
			status = sync_notification_wait(device->object.context, first_sequence, delay);
		} else if (all && first_woken) {
			/* The first pending fence's wake and registrations, and the context's loss. */
			descriptors[descriptor_count].fd = wake->read_fd;
			descriptors[descriptor_count].events = POLLIN;
			descriptors[descriptor_count].revents = 0;
			descriptor_count++;
			if (first_event != NULL)
				descriptor_count = sync_wait_events(descriptors, descriptor_count, first_event);

			/* Sleeps until the required fence or a wake. */
			status = sync_notification_poll(device->object.context, delay, descriptors, descriptor_count, 1U, VK_FALSE);
		} else if (!all && !missing) {
			/*
			 * The context and the shared payloads come first: an error on
			 * them is a loss.  The wake and the registrations follow; their
			 * readiness only asks for another observation.
			 */
			checked_count = descriptor_count;
			if (wake->read_fd >= 0) {
				descriptors[descriptor_count].fd = wake->read_fd;
				descriptors[descriptor_count].events = POLLIN;
				descriptors[descriptor_count].revents = 0;
				descriptor_count++;
			}

			/* Every pending display-event fence's registrations; an any-wait reaching here observed all fences pending. */
			for (index = 0; index < count; index++) {
				pthread_mutex_lock(&device->mutex);

				sync = vulkan_sync_object((uint64_t)(uintptr_t)fences[index]);
				event_pending = VK_FALSE;
				if (sync->external == NULL &&
				    (sync->event == VULKAN_SYNC_EVENT_HOTPLUG ||
				     sync->event == VULKAN_SYNC_EVENT_REFRESH ||
				     sync->event == VULKAN_SYNC_EVENT_OVERLAY_LOST))
					event_pending = VK_TRUE;

				pthread_mutex_unlock(&device->mutex);

				/* The registrations never change while the fence lives. */
				if (event_pending)
					descriptor_count = sync_wait_events(descriptors, descriptor_count, sync);
			}

			/* Sleeps until a candidate fence or a wake. */
			status = sync_notification_poll(device->object.context, delay, descriptors, descriptor_count, checked_count, completions);
		} else {
			/* A marker the pin missed is pinned by the next pass at once: it does not sleep. */
			status = VK_SUCCESS;
		}

		/* A transport wake never bypasses the next actual VkFenceStatus/error observation. */
		if (status < 0)
			return status;
	}

	/* Succeeded: the requested fence condition was observed complete. */
	return VK_SUCCESS;
}

/*
 * Sizes the descriptors a sleeping pass of a fence wait may poll: the
 * context, one shared payload for each fence, the wake, and every
 * registration of the display-event fences.
 */
static VkResult
sync_wait_capacity(
	uint32_t count,
	const VkFence *fences,
	size_t *capacity)
{
	struct vulkan_sync *sync;
	size_t total;
	uint32_t index;

	/* The context, the wake, and at most one shared payload for each fence. */
	total = (size_t)count + 2U;

	/* Each fence's display-event registrations, which stay fixed while the fence lives. */
	for (index = 0; index < count; index++) {
		sync = vulkan_sync_object((uint64_t)(uintptr_t)fences[index]);
		if (sync->event_fence_count > SIZE_MAX / sizeof(struct pollfd) - total)
			return VK_ERROR_OUT_OF_HOST_MEMORY;

		/* Counts this fence's registrations. */
		total += sync->event_fence_count;
	}

	/* Succeeded: no pass places more descriptors than this. */
	*capacity = total;
	return VK_SUCCESS;
}

/* Appends a display-event fence's registrations to a wait's descriptors; returns the new count. */
static uint32_t
sync_wait_events(
	struct pollfd *descriptors,
	uint32_t descriptor_count,
	struct vulkan_sync *sync)
{
	uint32_t index;

	/*
	 * The kernel makes each descriptor readable at its event (a topology
	 * change or a refresh boundary), and an overlay-lost open POLLPRI-ready
	 * when the node tells of a lost overlay.
	 */
	for (index = 0; index < sync->event_fence_count; index++) {
		descriptors[descriptor_count].fd = sync->event_fences[index].fd;
		descriptors[descriptor_count].events = POLLIN;
		if (sync->event_fences[index].overlay)
			descriptors[descriptor_count].events = POLLPRI;
		descriptors[descriptor_count].revents = 0;
		descriptor_count++;
	}

	/* Succeeded: the registrations follow the descriptors already placed. */
	return descriptor_count;
}

/* Finds a sequence's record on the ledger; the caller owns the context mutex. */
static struct vulkan_notification *
sync_notification_find(
	struct vulkan_context *context,
	uint64_t sequence)
{
	struct vulkan_notification *notification;

	/* Walks from the newest record; NULL when a reap consumed the sequence's record. */
	notification = context->notifications;
	while (notification != NULL && notification->sequence != sequence)
		notification = notification->next;

	/* Succeeded: the record, or NULL for an ended and consumed job. */
	return notification;
}

/*
 * How many pending records the ledger may hold before a reap asks the
 * kernel about them.  Every question is a system call, and the kernel keeps
 * GPU_SUBMIT_MAX (64) records per open, so asking on every operation only
 * costs time; the ledger is asked when it has grown, or when forced.
 */
#define VULKAN_REAP_THRESHOLD	8U

/*
 * Reaps the ledger's ended records before a job is submitted in one call,
 * as a reservation does (the caller holds the context's mutex); a lost
 * device is latched on the context.
 */
void
vulkan_sync_reap_locked(
	struct vulkan_context *context)
{
	unsigned retired;

	/* The result is the context's error, which the submission reads next. */
	(void)sync_notifications_reap_if(context, &retired, 0);
}

/*
 * Records a job the kernel took in one call (the caller holds the context's
 * mutex): a committed or faulted job's record goes on the ledger, with no
 * waiter (a fault also loses the context, as a fault cancel does); a
 * canceled job left no record, and its entry is freed.
 */
void
vulkan_sync_job_submitted_locked(
	struct vulkan_context *context,
	struct vulkan_queue_job *job)
{
	struct vulkan_notification *notification;

	/* A canceled job's payload stays as it was, unbound. */
	notification = job->notification;
	if (job->outcome == GPU_JOB_SUBMIT_CANCELED) {
		free(notification);
		job->notification = NULL;
		return;
	}

	/* The kernel's record, observed and consumed later by a wait or a reap. */
	notification->sequence = job->sequence;
	notification->waiters = 0;
	notification->next = context->notifications;
	context->notifications = notification;
	job->sync->notification = job->sequence;
	job->notification = NULL;

	/* Uncertain native work loses the context. */
	if (job->outcome != GPU_JOB_SUBMIT_COMMITTED)
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
}

/* Reaps when the ledger has grown past the threshold, or always when forced. */
static VkResult
sync_notifications_reap_if(
	struct vulkan_context *context,
	unsigned *retired,
	int force)
{
	struct vulkan_notification *notification;
	unsigned pending;
	VkResult status;
	uint64_t mark;

	/* Counts the ledger; a short one is left for a later reap. */
	pending = 0;
	for (notification = context->notifications; notification != NULL; notification = notification->next)
		pending++;
	*retired = 0;
	if (!force && pending < VULKAN_REAP_THRESHOLD)
		return VK_SUCCESS;

	/* Asks the kernel about every record without a waiter. */
	mark = vulkan_timing_start();
	status = sync_notifications_reap(context, retired);
	vulkan_timing_add(VULKAN_TIMING_REAP, mark, 0);

	/* Succeeded, or the device is lost. */
	return status;
}

/*
 * Consumes the ledger's ended records without a waiter by GPU_JOB_RETIRE,
 * up to GPU_JOB_RETIRE_MAX a call, until every unpinned record was asked
 * once: a retired one leaves the ledger (its error loses the context), a
 * pending one stays, a missing one loses the context (as a failed
 * consuming wait does).  The caller holds the context's mutex.
 */
static VkResult
sync_notifications_retire(
	struct vulkan_context *context,
	unsigned *retired)
{
	struct gpu_job_retire_entry entries[GPU_JOB_RETIRE_MAX];
	struct gpu_job_retire request;
	struct vulkan_notification **link;
	struct vulkan_notification *notification;
	struct vulkan_notification *resume;
	uint32_t count;
	uint32_t index;
	int error;

	/* Batches from the ledger's head; resume is the first record the next batch looks at. */
	resume = context->notifications;
	while (resume != NULL) {
		count = 0;
		memset(entries, 0, sizeof(entries));
		for (notification = resume; notification != NULL && count < GPU_JOB_RETIRE_MAX; notification = notification->next) {
			if (notification->waiters == 0)
				entries[count++].sequence = notification->sequence;
		}
		resume = notification;
		if (count == 0)
			break;

		/* One call for the batch. */
		memset(&request, 0, sizeof(request));
		request.version = GPU_ABI_VERSION;
		request.size = sizeof(request);
		request.count = count;
		request.address = (uint64_t)(uintptr_t)entries;
		error = ioctl(context->fd, GPU_JOB_RETIRE, &request);
		if (error != 0) {
			if (errno == EINTR)
				return VK_SUCCESS;
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}

		/* Each answer: retired records leave the ledger, pending ones stay. */
		for (index = 0; index < count; index++) {
			if (entries[index].state == GPU_JOB_RETIRE_PENDING)
				continue;
			if (entries[index].state != GPU_JOB_RETIRE_RETIRED || entries[index].status != 0U) {
				vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
				return VK_ERROR_DEVICE_LOST;
			}
			for (link = &context->notifications; *link != NULL; link = &(*link)->next) {
				if ((*link)->sequence == entries[index].sequence && (*link)->waiters == 0) {
					notification = *link;
					*link = notification->next;
					if (resume == notification)
						resume = notification->next;
					free(notification);
					(*retired)++;
					break;
				}
			}
		}
	}

	/* Succeeded: only still-pending or pinned records remain on the ledger. */
	return VK_SUCCESS;
}

/* Reclaims strict records and publishes terminal failure before releasing the ledger lock. */
static VkResult
sync_notifications_reap(
	struct vulkan_context *context,
	unsigned *retired)
{
	struct vulkan_notification **link;
	struct vulkan_notification *notification;
	struct gpu_command_wait wait;
	int error;

	/* The context mutex keeps each pending sequence on exactly one local ledger. */
	*retired = 0;

	/* A kernel that retires records in batches takes the ledger's unpinned ones 64 at a time. */
	if ((context->capabilities & GPU_CAP_JOB_RETIRE) != 0U)
		return sync_notifications_retire(context, retired);

	link = &context->notifications;
	while (*link != NULL) {
		notification = *link;
		if (notification->waiters != 0) {
			link = &notification->next;
			continue;
		}

		memset(&wait, 0, sizeof(wait));
		wait.version = GPU_ABI_VERSION;
		wait.size = sizeof(wait);
		wait.sequence = notification->sequence;
		wait.flags = GPU_WAIT_CONSUME;
		error = ioctl(context->fd, GPU_COMMAND_WAIT, &wait);
		if (error != 0) {
			/* Pending or interrupted observations preserve their exact kernel record. */
			if (errno == EAGAIN || errno == EINTR) {
				link = &notification->next;
				continue;
			}

			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}

		/* Missing local sequences represent terminal completion ordered with context error publication. */
		*link = notification->next;
		free(notification);
		(*retired)++;
		if (wait.status != 0) {
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}
	}

	/* Succeeded: only still-pending completion records remain on the local ledger. */
	return VK_SUCCESS;
}

/* Releases pins only after their native observation and blocking poll have finished. */
static void
sync_notifications_unpin(
	struct vulkan_context *context,
	uint32_t count,
	struct vulkan_notification **pins)
{
	uint32_t index;

	/* All-fence waits use exact sequence WAIT and need no level-triggered record pins. */
	if (pins == NULL)
		return;

	/* The ledger cannot retire an entry while a waiter owns its pointer. */
	vulkan_context_lock(context);

	/* Retire every candidate before a later pass selects fresh active payloads. */
	for (index = 0; index < count; index++) {
		if (pins[index] != NULL) {
			pins[index]->waiters--;
			pins[index] = NULL;
		}
	}

	vulkan_context_unlock(context);

	/* Succeeded: ordinary marker reclamation can consume these entries again. */
	return;
}

/* Waits for one exact marker without retaining submission or context locks. */
static VkResult
sync_notification_wait(
	struct vulkan_context *context,
	uint64_t sequence,
	uint64_t timeout_ns)
{
	struct vulkan_notification *notification;
	struct gpu_command_wait wait;
	VkResult status;
	unsigned retired;
	int error;
	int saved_error;

	/* Another observer may have consumed this marker while retaining the native fence. */
	vulkan_context_lock(context);

	status = sync_notifications_reap_if(context, &retired, 0);
	notification = context->notifications;
	while (notification != NULL) {
		if (notification->sequence == sequence)
			break;

		notification = notification->next;
	}

	vulkan_context_unlock(context);

	if (status != VK_SUCCESS)
		return status;

	/* A consumed marker is only a reason to perform another native fence observation. */
	if (notification == NULL)
		return VK_SUCCESS;

	/* WAIT does not consume so concurrent waiters may independently observe completion. */
	memset(&wait, 0, sizeof(wait));
	wait.version = GPU_ABI_VERSION;
	wait.size = sizeof(wait);
	wait.sequence = sequence;
	wait.timeout_ns = timeout_ns;
	error = ioctl(context->fd, GPU_COMMAND_WAIT, &wait);
	saved_error = errno;
	if (error != 0) {
		/* A different observer can consume completion between the snapshot and WAIT. */
		if (saved_error == ENOENT || saved_error == EINTR)
			return VK_SUCCESS;

		/* Caller timeout never cancels GPU work or destroys a pending record. */
		if (saved_error == ETIMEDOUT || saved_error == EAGAIN)
			return VK_TIMEOUT;

		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* A transport fault invalidates the context, independently of renderer fence payloads. */
	if (wait.status != 0) {
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Succeeded: the caller must still query the actual native fence result. */
	return VK_SUCCESS;
}

/*
 * Waits for any unread completion while allowing all producers to make progress.
 *
 * The context's descriptor is the first one: with completions it wakes the
 * wait at a completed record of this open, without them only at the
 * context's loss.  An error on one of the first checked descriptors is a
 * loss; the descriptors after them (the wake, the display-event registrations)
 * only ask for another observation, whatever they report.
 */
static VkResult
sync_notification_poll(
	struct vulkan_context *context,
	uint64_t timeout_ns,
	struct pollfd *descriptors,
	uint32_t count,
	uint32_t checked,
	VkBool32 completions)
{
	uint32_t index;
	VkResult status;
	uint64_t milliseconds;
	unsigned retired;
	int timeout;
	int error;

	/*
	 * A wait for completions first consumes every ended record nobody
	 * waits on: the context stays readable while one is left, so a short
	 * ledger (below the reap threshold) would make the poll return at once,
	 * again and again, until the awaited job ends.
	 */
	if (completions) {
		vulkan_context_lock(context);

		status = sync_notifications_reap_if(context, &retired, 1);

		vulkan_context_unlock(context);

		/* Reports a context the reap found lost. */
		if (status != VK_SUCCESS)
			return status;

		/* A completion just consumed may already satisfy one of the caller's native fences. */
		if (retired != 0)
			return VK_SUCCESS;
	}

	/* Poll uses milliseconds, rounded up without overflowing the finite nanosecond input. */
	timeout = -1;
	if (timeout_ns != UINT64_MAX) {
		milliseconds = timeout_ns / UINT64_C(1000000);
		if (timeout_ns % UINT64_C(1000000) != 0)
			milliseconds++;

		timeout = 2147483647;
		if (milliseconds < 2147483647U)
			timeout = (int)milliseconds;
	}

	/*
	 * No library mutex is retained while the kernel waits.  Without
	 * completions the context still reports its loss: poll reports an
	 * error whatever events it was asked for.
	 */
	memset(&descriptors[0], 0, sizeof(descriptors[0]));
	descriptors[0].fd = context->fd;
	descriptors[0].events = 0;
	if (completions)
		descriptors[0].events = POLLIN;
	error = poll(descriptors, count, timeout);
	if (error < 0) {
		if (errno == EINTR)
			return VK_SUCCESS;

		return VK_ERROR_DEVICE_LOST;
	}

	/* A timeout is not a GPU fault and leaves every pending sequence available. */
	if (error == 0)
		return VK_TIMEOUT;

	/* An error on any requested dependency invalidates the corresponding fence wait. */
	for (index = 0; index < checked; index++) {
		if (descriptors[index].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}
	}

	/* Succeeded: native status observation decides which requested fence completed. */
	return VK_SUCCESS;
}

/* Leaves pending kernel ownership on the context ledger during implicit destruction. */
static void
sync_release_storage(
	struct vulkan_object *object)
{
	struct vulkan_sync *sync;
	struct vulkan_context *context;
	VkResult status;
	unsigned retired;

	/* Optional markers hold no application object pointers after this identity is freed. */
	sync = (struct vulkan_sync *)object;
	vulkan_external_fence_finish(sync);

	/* A display-event fence's kernel registrations go with it. */
	vulkan_display_event_finish(sync);
	if (sync->notification == 0)
		return;

	context = object->context;
	sync->notification = 0;
	vulkan_context_lock(context);

	status = sync_notifications_reap_if(context, &retired, 1);
	(void)status;

	vulkan_context_unlock(context);

	/* Succeeded: context close can reclaim even a still-pending detached marker. */
	return;
}

/* Create one flags-only native sync object before publishing its local identity. */
static VkResult
sync_create(
	struct VkDevice_T *device,
	enum vulkan_object_kind kind,
	uint32_t opcode,
	uint32_t destroy_opcode,
	uint32_t structure,
	VkFlags flags,
	const VkAllocationCallbacks *allocator,
	struct vulkan_sync **result)
{
	struct vulkan_object *object;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	uint64_t present;
	uint64_t returned;
	VkResult status;

	/* Retain one callback-owned local object through every creation rollback. */
	status = vulkan_object_alloc(sizeof(struct vulkan_sync), sizeof(uint64_t), kind, &device->object, device->object.context, allocator, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, &object);
	if (status != VK_SUCCESS)
		return status;

	/* Implicit device destruction also retires optional notification bookkeeping. */
	object->release_storage = sync_release_storage;

	/* Reserve a never-reused renderer identity before encoding its output pointer. */
	status = vulkan_object_reserve_id(object);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* The three core flags-only create structures share this explicit wire shape. */
	vulkan_writer_init_for_object(&writer, object);
	vulkan_command_begin(&writer, opcode);
	vulkan_write_u64(&writer, device->object.wire_id);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u32(&writer, structure);
	vulkan_write_u64(&writer, 0);
	vulkan_write_u32(&writer, flags);
	vulkan_write_u64(&writer, 0);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u64(&writer, object->wire_id);
	status = vulkan_command_execute(device->object.context, &writer, 24, &reader, VK_TRUE);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(device->object.context, &reader, status);
		vulkan_writer_finish(&writer);
		vulkan_object_free(object);
		return status;
	}

	/* A successful host creation must echo the reserved output identity. */
	present = vulkan_read_u64(&reader);
	returned = vulkan_read_u64(&reader);
	status = reader.error;
	if (status == VK_SUCCESS) {
		/* A missing required pointer is a protocol failure, not a null object. */
		if (present != 1)
			status = VK_ERROR_DEVICE_LOST;

		/* A foreign identity must never be exposed as this local object. */
		if (returned != object->wire_id)
			status = VK_ERROR_DEVICE_LOST;
	}

	/* Protocol loss is shared so no software completion can mask malformed creation. */
	if (status == VK_ERROR_DEVICE_LOST)
		vulkan_context_error(device->object.context, status);

	/* Native ownership already exists; use its normal destruction for rollback. */
	vulkan_reader_finish(&reader);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		sync_destroy(device, (struct vulkan_sync *)object, destroy_opcode, NULL);
		return status;
	}

	/* Link the complete object only after both host state and reply are valid. */
	status = vulkan_object_publish(object);
	if (status != VK_SUCCESS) {
		sync_destroy(device, (struct vulkan_sync *)object, destroy_opcode, NULL);
		return status;
	}

	/* Succeeded: the caller receives one fully owned ordinary sync object. */
	*result = (struct vulkan_sync *)object;
	return VK_SUCCESS;
}

/* Release a flags-only native synchronization object and its saved allocator. */
static void
sync_destroy(
	struct VkDevice_T *device,
	struct vulkan_sync *sync,
	uint32_t opcode,
	const VkAllocationCallbacks *allocator)
{
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;

	/* Vulkan destruction accepts the null handle during partial initialization. */
	if (sync == NULL)
		return;

	/* Retires the strict host marker before native destruction can invalidate its borrowed fence. */
	vulkan_sync_quiesce(sync);

	/* Keep native destruction and software payload retirement in one transaction. */
	vulkan_writer_init_for_object(&writer, &sync->object);
	if (allocator != NULL) {
		writer.allocator.callbacks = *allocator;
		writer.allocator.has_callbacks = VK_TRUE;
	}

	/* Encode the native destruction after selecting this call's command allocator. */
	vulkan_command_begin(&writer, opcode);
	vulkan_write_u64(&writer, device->object.wire_id);
	vulkan_write_u64(&writer, sync->object.wire_id);
	vulkan_write_u64(&writer, 0);
	pthread_mutex_lock(&device->mutex);

	status = vulkan_command_execute(device->object.context, &writer, 4, &reader, VK_FALSE);
	vulkan_sync_device_error(device, status);

	pthread_mutex_unlock(&device->mutex);

	/* Void destruction consumes local ownership even after device loss. */
	vulkan_reader_finish(&reader);
	vulkan_writer_finish(&writer);
	vulkan_object_free_with_allocator(&sync->object, allocator);

	/* Succeeded: no local sync allocation remains owned by the application. */
	return;
}

/* Apply a native host event operation without holding locks while a GPU waits. */
static VkResult
sync_event_operation(
	VkDevice device,
	VkEvent event,
	uint32_t opcode)
{
	struct VkDevice_T *owner;
	struct vulkan_sync *sync;
	VkResult status;

	/* Resolve the event's ordinary ownership record before the short transaction. */
	owner = vulkan_device(device);
	sync = vulkan_sync_object((uint64_t)(uintptr_t)event);
	pthread_mutex_lock(&owner->mutex);

	status = vulkan_sync_device_status_locked(owner);
	if (status == VK_SUCCESS)
		status = vulkan_sync_status_locked(owner, sync, opcode);

	pthread_mutex_unlock(&owner->mutex);

	/* Preserve native event answers, including SET and RESET statuses. */
	if (status < 0)
		return status;

	/* Succeeded: the event operation completed or reported its actual state. */
	return status;
}

/*
 * Creates a native driver's event, which is the library's alone: a local
 * object with no renderer's identity.
 */
static VkResult
sync_event_local(
	struct VkDevice_T *device,
	const VkAllocationCallbacks *allocator,
	struct vulkan_sync **result)
{
	struct vulkan_object *object;
	struct vulkan_sync *sync;
	VkResult status;

	/* The local object. */
	status = vulkan_object_alloc(sizeof(struct vulkan_sync), sizeof(uint64_t), VULKAN_OBJECT_EVENT, &device->object, device->object.context, allocator, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, &object);
	if (status != VK_SUCCESS)
		return status;
	sync = (struct vulkan_sync *)object;

	/* Its state, reset. */
	status = vulkan_event_create(sync);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* Published once complete. */
	status = vulkan_object_publish(object);
	if (status != VK_SUCCESS) {
		vulkan_event_destroy(sync);
		vulkan_object_free(object);
		return status;
	}

	/* Succeeded: the event exists. */
	*result = sync;
	return VK_SUCCESS;
}
