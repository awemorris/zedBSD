/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Owns scene-independent Venus sessions and serialized, dynamically sized replies.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <uapi/gpu.h>
#include <uapi/gpu-job.h>
#include "internal.h"

#define VULKAN_REPLY_TRAILER_BYTES 20U

/* The transport framing a transaction adds around its command at most: the reply stream, an external stream's reference and the trailer. */
#define VULKAN_TRANSACTION_FRAMING_BYTES 256U
#define VULKAN_TRANSPORT_TIMEOUT_NS UINT64_C(10000000000)
#define VULKAN_PROTOCOL_XML_VERSION VK_MAKE_VERSION(1, 3, 269)
#define VULKAN_VENDOR_CAPSET_BYTES 168U
#define VULKAN_VENDOR_CAPSET_MAGIC 0x5a424453U
#define VULKAN_VENDOR_CAPSET_OPAQUE 1U
#define VULKAN_VENDOR_CAPSET_STRICT_QUEUE 2U
#define VULKAN_VENDOR_CAPSET_QUIESCE 4U
#define VULKAN_VENDOR_CAPSET_HOST_SCANOUT 8U
#define VULKAN_NATIVE_CAPSET_BYTES 176U
#define VULKAN_NATIVE_CAPSET_MAGIC 0x5a4e4154U
#define VULKAN_NATIVE_CAPSET_VIDEO_DECODE_H264 1U
#define VULKAN_NATIVE_CAPSET_SYNC_COMMAND 2U
#define VULKAN_NATIVE_CAPSET_VIDEO_DECODE_H265 4U
#define VULKAN_NATIVE_CAPSET_CORE11_QUERIES 8U
#define VULKAN_NATIVE_CAPSET_CORE12_QUERIES 16U
#define VULKAN_NATIVE_CAPSET_VIDEO_ENCODE_H264 32U
#define VULKAN_NATIVE_CAPSET_NATIVE_COMPUTE 64U
#define VULKAN_NATIVE_CAPSET_VIDEO_DECODE_VP9 128U

/*
 * How many context mutexes the calling thread holds through
 * vulkan_context_lock(): a transaction begun while one is held could wait
 * for the recording thread while that thread waits for the mutex, so the
 * drain refuses to wait then.
 */
static __thread uint32_t vulkan_context_depth;

/* Retains mapped transport backing through growth, rollback and descriptor close. */
struct vulkan_transport_storage {
	struct vulkan_transport_storage *next;
	uint64_t handle;
	uint32_t resource;
	size_t bytes;
	void *mapping;
};

static VkResult vulkan_kernel_error(struct vulkan_context *context, int error);
static uint32_t vulkan_load_word(const uint8_t *bytes);
static VkResult vulkan_context_storage(struct vulkan_context *context, size_t requested, uint64_t *handle, uint32_t *resource, size_t *capacity, void **mapping);
static VkResult vulkan_context_transaction(struct vulkan_context *context, const struct vulkan_writer *writer, size_t reply_capacity, struct vulkan_reader *reader);
static VkResult vulkan_context_poll(struct vulkan_context *context);
static VkResult vulkan_storage_release(struct vulkan_context *context, struct vulkan_transport_storage *storage);
static VkResult vulkan_decoder_wait(struct vulkan_context *context, uint64_t sequence, int *refusal);
static VkBool32 vulkan_command_refused(const struct vulkan_writer *writer, int error, VkResult *result);
static VkResult vulkan_clock_read(uint64_t *nanoseconds);
static void vulkan_encode_reply_stream(struct vulkan_writer *writer, struct vulkan_context *context);
static void vulkan_encode_reply_trailer(struct vulkan_writer *writer, struct vulkan_context *context);
static void vulkan_encode_external_stream(struct vulkan_writer *writer, struct vulkan_context *context, size_t bytes);

/*
 * Opens one compatible renderer session without creating application objects.
 */
VkResult
vulkan_context_open(
	struct vulkan_context *context,
	const char *path)
{
	struct gpu_info information;
	struct gpu_capset capset;
	VkResult error;
	VkResult cleanup;
	uint32_t required;
	uint32_t timelines;
	uint32_t vendor_magic;
	uint32_t vendor_flags;
	uint32_t native_magic;
	uint32_t native_flags;
	int status;
	size_t path_bytes;

	/* Makes every acquisition failure safe for the common close path. */
	memset(context, 0, sizeof(*context));
	context->fd = -1;
	context->external_memory_type = VULKAN_EXTERNAL_MEMORY_BLOBFD;

	/* Retains the exact selected node for independent display-session opens. */
	if (path == NULL)
		return VK_ERROR_INCOMPATIBLE_DRIVER;

	path_bytes = strlen(path);
	if (path_bytes >= sizeof(context->device_path))
		return VK_ERROR_INCOMPATIBLE_DRIVER;

	memcpy(context->device_path, path, path_bytes + 1);

	/* Initializes the session lock before publishing any descriptor ownership. */
	status = pthread_mutex_init(&context->mutex, NULL);
	if (status != 0)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Records that even a later open failure must destroy this mutex. */
	context->mutex_ready = VK_TRUE;

	/* Opens one caller-selected GPU rather than assuming a global GPU identity. */
	context->fd = open(path, O_RDWR);
	if (context->fd < 0) {
		cleanup = vulkan_context_close(context);
		(void)cleanup;
		return VK_ERROR_INCOMPATIBLE_DRIVER;
	}

	/* Reads limits from the driver before allocating any shared resource. */
	memset(&information, 0, sizeof(information));
	information.version = GPU_ABI_VERSION;
	information.size = sizeof(information);
	status = ioctl(context->fd, GPU_GET_INFO, &information);
	if (status != 0) {
		error = vulkan_kernel_error(context, errno);
		cleanup = vulkan_context_close(context);
		(void)cleanup;
		return error;
	}

	/* Requires the ordinary operations needed for Vulkan shared-memory transport. */
	required = GPU_CAP_CAPSET | GPU_CAP_BLOB | GPU_CAP_TRANSFER | GPU_CAP_COMMAND | GPU_CAP_MAPPING;
	if ((information.capabilities & required) != required) {
		cleanup = vulkan_context_close(context);
		(void)cleanup;
		return VK_ERROR_INCOMPATIBLE_DRIVER;
	}

	/* Retains the actual backend limits without inventing a library object cap. */
	context->capabilities = information.capabilities;
	context->max_resource_bytes = information.max_resource_bytes;

	/*
	 * Requests the pinned Venus capability record with all output fields
	 * clear.  Only the record's values are used: the capset id 4, and the
	 * wire format version at byte 0, the protocol XML version at byte 4 and
	 * supports_multiple_timelines at byte 152, as virglrenderer 1.1.0's
	 * src/venus_hw.h lays out struct virgl_renderer_capset_venus.
	 */
	memset(&capset, 0, sizeof(capset));
	capset.version = GPU_ABI_VERSION;
	capset.size = sizeof(capset);
	capset.capset_id = 4;
	capset.capacity = GPU_CAPSET_MAX;
	status = ioctl(context->fd, GPU_GET_CAPSET, &capset);
	if (status != 0) {
		error = vulkan_kernel_error(context, errno);
		cleanup = vulkan_context_close(context);
		(void)cleanup;
		return error;
	}

	/* Requires the timeline field before decoding any negotiated offsets. */
	if (capset.bytes < 156 || capset.bytes > GPU_CAPSET_MAX) {
		cleanup = vulkan_context_close(context);
		(void)cleanup;
		return VK_ERROR_INCOMPATIBLE_DRIVER;
	}

	/* Keeps protocol revisions separate from the Vulkan API version exposed to callers. */
	context->wire_version = vulkan_load_word(capset.data);
	context->xml_version = vulkan_load_word(capset.data + 4);
	timelines = vulkan_load_word(capset.data + 152);

	/*
	 * The wire format must match exactly.  The protocol XML version only
	 * has to reach the command set this library encodes, as a renderer
	 * answers any command set no newer than its own; no upper bound.
	 */
	if (context->wire_version != 1 ||
	    context->xml_version < VULKAN_PROTOCOL_XML_VERSION ||
	    timelines == 0) {
		cleanup = vulkan_context_close(context);
		(void)cleanup;
		return VK_ERROR_INCOMPATIBLE_DRIVER;
	}

	/*
	 * A record without the vendor suffix is an unmodified Venus renderer.
	 * It completes accepted work by retiring the host fence, which proves
	 * nothing about success, and it has no quiescence; its display path is
	 * the ordinary copied one.
	 */
	vendor_magic = 0;
	vendor_flags = 0;
	if (capset.bytes == VULKAN_VENDOR_CAPSET_BYTES ||
	    capset.bytes == VULKAN_NATIVE_CAPSET_BYTES) {
		vendor_magic = vulkan_load_word(capset.data + 160);
		vendor_flags = vulkan_load_word(capset.data + 164);
	}
	if (vendor_magic != VULKAN_VENDOR_CAPSET_MAGIC) {
		context->stock_venus = VK_TRUE;
		context->copy_display = VK_TRUE;

		/* A host that asks the guest to allocate from its own heap gives no host memory to map. */
		if (capset.bytes >= 160 && vulkan_load_word(capset.data + 156) != 0) {
			cleanup = vulkan_context_close(context);
			(void)cleanup;
			return VK_ERROR_INCOMPATIBLE_DRIVER;
		}
	} else {
		/*
		 * A paired renderer other than the host-scanout one is shown by a
		 * copy, except the known Linux pair whose scanout memory the
		 * session shares; a protocol version is not a promise about the
		 * host's platform.
		 */
		context->copy_display = context->xml_version != VULKAN_PROTOCOL_XML_VERSION;
	}

	/*
	 * An exact vendor suffix identifies the paired renderer's raw OPAQUE support.
	 * Stock, unknown and future capset layouts retain the proven BLOB_FD subset.
	 * The native renderer's longer record keeps the same vendor suffix and
	 * appends its own word after it.
	 */
	if (capset.bytes == VULKAN_VENDOR_CAPSET_BYTES ||
	    capset.bytes == VULKAN_NATIVE_CAPSET_BYTES) {
		if (vendor_magic == VULKAN_VENDOR_CAPSET_MAGIC) {
			/* Only known exact paired contracts may select native OPAQUE allocation sharing. */
			if (vendor_flags == VULKAN_VENDOR_CAPSET_OPAQUE ||
			    vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE) ||
			    vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE | VULKAN_VENDOR_CAPSET_QUIESCE) ||
			    vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE | VULKAN_VENDOR_CAPSET_QUIESCE | VULKAN_VENDOR_CAPSET_HOST_SCANOUT)) {
				context->external_memory_type = VULKAN_EXTERNAL_MEMORY_OPAQUE;
			}

			/* Device creation additionally requires success-only completion of its exact native fence. */
			if (vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE) ||
			    vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE | VULKAN_VENDOR_CAPSET_QUIESCE) ||
			    vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE | VULKAN_VENDOR_CAPSET_QUIESCE | VULKAN_VENDOR_CAPSET_HOST_SCANOUT)) {
				context->strict_queue = VK_TRUE;
			}

			/* Only this exact profile can retire raw native work without failing unrelated sessions. */
			if (vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE | VULKAN_VENDOR_CAPSET_QUIESCE) ||
			    vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE | VULKAN_VENDOR_CAPSET_QUIESCE | VULKAN_VENDOR_CAPSET_HOST_SCANOUT))
				context->native_quiescence = VK_TRUE;

			/* The host-scanout flag alone selects the renderer's own scanout memory, as the kernel reads it. */
			if (vendor_flags == (VULKAN_VENDOR_CAPSET_OPAQUE | VULKAN_VENDOR_CAPSET_STRICT_QUEUE | VULKAN_VENDOR_CAPSET_QUIESCE | VULKAN_VENDOR_CAPSET_HOST_SCANOUT)) {
				context->copy_display = VK_FALSE;
				context->host_scanout = VK_TRUE;
			}
		}
	}

	/*
	 * Only the native renderer's record carries the native word.  Each video
	 * decode bit (H.264, H.265, VP9) is the renderer's promise that a video
	 * decode queue family of that codec exists and that it reads the
	 * codec's structures on the video wire, the command bit its promise
	 * that GPU_COMMAND runs at once (used only with the decoder's
	 * notifications), the core 1.1 bit its promise that it answers the
	 * Vulkan 1.1 feature and property queries (GPU_OP_GET_PHYSICAL_DEVICE_
	 * FEATURES2 and _PROPERTIES2 with the 1.1 structures chained), the core
	 * 1.2 bit its promise of the same with the 1.2 structures, of an
	 * instance created for Vulkan 1.2, of the 1.2 feature structure on a
	 * device creation and of vkCreateRenderPass2
	 * (GPU_OP_CREATE_RENDER_PASS2) for the render passes that resolve depth
	 * or stencil, the native-compute bit its promise that it takes kernels
	 * built for its instruction set (VK_ZEDBSD_native_compute); unknown
	 * bits are ignored so a later renderer stays usable.  A Venus host,
	 * which has no native word, is a Vulkan 1.1
	 * implementation and answers those queries itself, and the 1.2 ones
	 * when its device is Vulkan 1.2 (instance.c asks only then).
	 */
	context->core11_queries = VK_TRUE;
	context->core12_queries = VK_TRUE;
	context->native = VK_FALSE;
	if (capset.bytes == VULKAN_NATIVE_CAPSET_BYTES) {
		native_magic = vulkan_load_word(capset.data + 168);
		native_flags = vulkan_load_word(capset.data + 172);
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC)
			context->native = VK_TRUE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_VIDEO_DECODE_H264) != 0)
			context->video_h264 = VK_TRUE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_VIDEO_DECODE_H265) != 0)
			context->video_h265 = VK_TRUE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_VIDEO_DECODE_VP9) != 0)
			context->video_vp9 = VK_TRUE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_VIDEO_ENCODE_H264) != 0)
			context->video_encode_h264 = VK_TRUE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_NATIVE_COMPUTE) != 0)
			context->native_compute = VK_TRUE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_CORE11_QUERIES) == 0)
			context->core11_queries = VK_FALSE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_CORE12_QUERIES) == 0)
			context->core12_queries = VK_FALSE;
		if (native_magic == VULKAN_NATIVE_CAPSET_MAGIC &&
		    (native_flags & VULKAN_NATIVE_CAPSET_SYNC_COMMAND) != 0 &&
		    (context->capabilities & GPU_CAP_NOTIFICATION) != 0)
			context->sync_command = VK_TRUE;
	}

	/* Succeeded: the caller owns one compatible session with no fixed reply allocation. */
	return VK_SUCCESS;
}

/*
 * Tells whether a session's accepted work is completed by the kernel's job
 * transport: the paired renderer's strict queue with quiescence, or an
 * unmodified Venus renderer's fence retire.
 */
VkBool32
vulkan_context_jobs_usable(
	const struct vulkan_context *context)
{
	VkBool32 profile;

	profile = (context->strict_queue != VK_FALSE &&
		   context->native_quiescence != VK_FALSE) ||
		  context->stock_venus != VK_FALSE;
	if (profile == VK_FALSE)
		return VK_FALSE;
	if ((context->capabilities & (GPU_CAP_JOB | GPU_CAP_JOB_CAPACITY)) != (GPU_CAP_JOB | GPU_CAP_JOB_CAPACITY))
		return VK_FALSE;
	return VK_TRUE;
}

/*
 * Consumes the session descriptor and releases complete or partial context state.
 */
VkResult
vulkan_context_close(
	struct vulkan_context *context)
{
	VkResult error;
	VkResult destroyed;
	int status;

	/* The session itself goes first. */
	error = vulkan_context_shut(context);

	/* Destroys only a mutex successfully initialized by this context. */
	destroyed = VK_SUCCESS;
	if (context->mutex_ready) {
		context->mutex_ready = VK_FALSE;
		status = pthread_mutex_destroy(&context->mutex);
		if (status != 0)
			destroyed = VK_ERROR_DEVICE_LOST;
	}

	/* Reports release failure after consuming the descriptor exactly once. */
	if (error != VK_SUCCESS)
		return error;
	if (destroyed != VK_SUCCESS)
		return destroyed;

	/* Succeeded: the context owns neither a descriptor nor a synchronization primitive. */
	return VK_SUCCESS;
}

/*
 * Ends the kernel session of a context and its views, keeping the context's
 * lock: a lost session nothing needs any more goes at once (the kernel
 * resets a failed GPU only when no open has it), while objects that still
 * name the context find it lost (error is set) and touch no descriptor.
 */
VkResult
vulkan_context_shut(
	struct vulkan_context *context)
{
	struct vulkan_transport_storage *storage;
	struct vulkan_notification *notification;
	int descriptor;
	int status;
	VkResult error;

	/* What was handed off to the recording thread is sent while the session still exists. */
	vulkan_sender_drain(context);

	/* A context that ends with its session stays lost for whatever still names it. */
	if (context->mutex_ready) {
		status = pthread_mutex_lock(&context->mutex);
		if (status != 0)
			abort();
	}
	if (__atomic_load_n(&context->error, __ATOMIC_ACQUIRE) == VK_SUCCESS)
		__atomic_store_n(&context->error, VK_ERROR_DEVICE_LOST, __ATOMIC_RELEASE);

	/* Retains the first release failure while still returning all local ownership. */
	error = VK_SUCCESS;

	/* Device views retain backing independently of the session descriptor. */
	while (context->storage != NULL) {
		storage = context->storage;
		context->storage = storage->next;

		/* Retire every view before descriptor teardown reclaims transport resources. */
		if (storage->mapping != NULL) {
			status = munmap(storage->mapping, storage->bytes);
			if (status != 0)
				error = VK_ERROR_DEVICE_LOST;
		}

		free(storage);
	}

	/* Pending kernel notifications are reclaimed by the following session close. */
	while (context->notifications != NULL) {
		notification = context->notifications;
		context->notifications = notification->next;
		free(notification);
	}

	/* Mappings are no longer published once their ownership ledger is consumed. */
	context->reply_mapping = NULL;
	context->stream_mapping = NULL;
	if (context->fd >= 0) {
		/* Consumes descriptor ownership before the OS may reuse its number. */
		descriptor = context->fd;
		context->fd = -1;
		context->reply_handle = 0;
		context->stream_handle = 0;
		context->reply_resource = 0;
		context->stream_resource = 0;
		context->reply_capacity = 0;
		context->stream_capacity = 0;

		/* Lets session teardown reclaim resources, including uncertain timeout ownership. */
		status = close(descriptor);
		if (status != 0)
			error = VK_ERROR_DEVICE_LOST;
	}

	if (context->mutex_ready) {
		status = pthread_mutex_unlock(&context->mutex);
		if (status != 0)
			abort();
	}

	/* Reports release failure after consuming the descriptor exactly once. */
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the context has no descriptor or view left. */
	return VK_SUCCESS;
}

/*
 * Counts a logical device made on the session.
 */
void
vulkan_context_device_add(
	struct vulkan_context *context)
{
	/* One more device names the session. */
	__atomic_add_fetch(&context->devices, 1U, __ATOMIC_ACQ_REL);
}

/*
 * Counts a logical device of the session gone, and shuts a session a new
 * one replaced once its last device went: the kernel resets a failed GPU
 * only when no open has it.
 */
void
vulkan_context_device_remove(
	struct vulkan_context *context)
{
	uint32_t left;
	VkBool32 replaced;
	VkResult shut;

	/* The devices still naming the session. */
	left = __atomic_sub_fetch(&context->devices, 1U, __ATOMIC_ACQ_REL);
	replaced = __atomic_load_n(&context->replaced, __ATOMIC_ACQUIRE);
	if (left != 0U || replaced == VK_FALSE)
		return;

	/* The replaced session's last device went: its descriptor goes; the instance frees the rest. */
	shut = vulkan_context_shut(context);
	(void)shut;
}

/*
 * Allocates shared storage and returns its distinct kernel and protocol identities.
 */
VkResult
vulkan_resource_blob(
	struct vulkan_context *context,
	uint64_t bytes,
	uint64_t blob_id,
	uint64_t *handle,
	uint32_t *resource_id)
{
	VkResult error;

	/* Existing transport and coherent allocations retain their mapped contract. */
	error = vulkan_resource_blob_flags(
		context,
		bytes,
		blob_id,
		GPU_BLOB_MAPPABLE,
		handle,
		resource_id);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the caller owns the same mapped blob contract as existing transport allocations. */
	return VK_SUCCESS;
}

/*
 * Creates an export with the explicitly selected mapping and sharing roles.
 */
VkResult
vulkan_resource_blob_flags(
	struct vulkan_context *context,
	uint64_t bytes,
	uint64_t blob_id,
	uint32_t flags,
	uint64_t *handle,
	uint32_t *resource_id)
{
	struct gpu_blob_create request;
	VkResult error;
	int status;

	/* Applies the queried backend limit before a partial allocation can occur. */
	if (bytes == 0 || bytes > context->max_resource_bytes)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Creates either shared transport storage or an exported Vulkan allocation. */
	memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.bytes = bytes;
	request.blob_id = blob_id;
	request.flags = flags;
	status = ioctl(context->fd, GPU_BLOB_CREATE, &request);
	if (status != 0) {
		error = vulkan_kernel_error(context, errno);
		return error;
	}

	/* Refuses missing identities without exposing a bogus handle to another subsystem. */
	if (request.handle == 0 || request.resource_id == 0) {
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Transfers both identity domains only after the complete allocation succeeded. */
	*handle = request.handle;
	*resource_id = request.resource_id;

	/* Succeeded: the caller owns this session resource until destroy or context close. */
	return VK_SUCCESS;
}

/*
 * Releases one kernel-owned resource after its renderer use has completed.
 */
VkResult
vulkan_resource_destroy(
	struct vulkan_context *context,
	uint64_t handle)
{
	struct gpu_resource_destroy request;
	VkResult error;
	int status;

	/* Accepts absent resources during partial-creation rollback. */
	if (handle == 0)
		return VK_SUCCESS;

	/* Returns only the exact resource owned by this context's session. */
	memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.handle = handle;
	status = ioctl(context->fd, GPU_RESOURCE_DESTROY, &request);
	if (status != 0) {
		error = vulkan_kernel_error(context, errno);
		return error;
	}

	/* Succeeded: neither this context nor the renderer retains the resource handle. */
	return VK_SUCCESS;
}

/*
 * Copies arbitrary resource spans through bounded kernel transfer requests.
 */
VkResult
vulkan_resource_copy(
	struct vulkan_context *context,
	uint64_t handle,
	uint64_t offset,
	void *bytes,
	size_t count,
	VkBool32 write)
{
	struct gpu_transfer request;
	uint8_t *position;
	size_t remaining;
	uint32_t amount;
	unsigned long operation;
	VkResult error;
	int status;

	/* Refuses wrapped resource intervals before issuing any partial copy. */
	if (count > UINT64_MAX - offset)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Requires caller storage only when the requested copy is nonempty. */
	if (count != 0 && bytes == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Selects one direction for every bounded chunk of this copy. */
	position = bytes;
	remaining = count;
	operation = GPU_RESOURCE_READ;
	if (write)
		operation = GPU_RESOURCE_WRITE;

	/* Advances through the validated interval without truncating its total size. */
	while (remaining != 0) {
		/* Limits each individual ioctl to the existing transport-copy ABI. */
		amount = GPU_COPY_MAX;
		if (remaining < amount)
			amount = (uint32_t)remaining;

		/* Describes exactly one initialized request with no reserved input data. */
		memset(&request, 0, sizeof(request));
		request.version = GPU_ABI_VERSION;
		request.size = sizeof(request);
		request.handle = handle;
		request.offset = offset;
		request.address = (uintptr_t)position;
		request.bytes = amount;
		status = ioctl(context->fd, operation, &request);
		if (status != 0) {
			error = vulkan_kernel_error(context, errno);
			return error;
		}

		/* Advances ownership only over bytes accepted by the kernel. */
		position += amount;
		offset += amount;
		remaining -= amount;
	}

	/* Succeeded: the complete requested span has been copied in the selected direction. */
	return VK_SUCCESS;
}

/*
 * Executes one command while keeping its reply independent of other threads.
 */
VkResult
vulkan_context_execute(
	struct vulkan_context *context,
	const struct vulkan_writer *writer,
	size_t reply_capacity,
	struct vulkan_reader *reader)
{
	VkResult error;
	int status;
	int unlocked;
	uint64_t waited;
	uint64_t held;

	/* Makes failed preflight safe for the caller's unconditional reader cleanup. */
	vulkan_reader_init(reader, NULL, 0);
	if (writer->error != VK_SUCCESS)
		return writer->error;

	/* Refuses incomplete command headers and unaligned protocol streams. */
	if (writer->bytes < 8 || (writer->bytes & 3) != 0)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* No submission handed off to the recording thread before this call may come after it. */
	vulkan_sender_drain(context);

	/* Serializes reply-resource reuse, not GPU fence or presentation completion. */
	waited = vulkan_timing_start();
	status = pthread_mutex_lock(&context->mutex);
	if (status != 0)
		return VK_ERROR_DEVICE_LOST;
	vulkan_timing_add(VULKAN_TIMING_CONTEXT_WAIT, waited, writer->opcode);

	/* Does not submit new work after any caller has observed a lost context. */
	held = vulkan_timing_start();
	error = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);
	if (error == VK_SUCCESS)
		error = vulkan_context_transaction(context, writer, reply_capacity, reader);

	vulkan_timing_add(VULKAN_TIMING_CONTEXT_HOLD, held, writer->opcode);
	unlocked = pthread_mutex_unlock(&context->mutex);

	/* Preserves the transaction failure before reporting an internal unlock failure. */
	if (error != VK_SUCCESS)
		return error;

	/* A failed release cannot safely support another transport transaction. */
	if (unlocked != 0)
		return VK_ERROR_DEVICE_LOST;

	/* Succeeded: the caller owns its reply after the context lock has been released. */
	return VK_SUCCESS;
}

/*
 * Serializes a raw resource operation with other transactions in the same session.
 */
void
vulkan_context_lock(
	struct vulkan_context *context)
{
	int status;

	/* A live context always owns an initialized private mutex before publication. */
	status = pthread_mutex_lock(&context->mutex);
	if (status != 0)
		abort();

	/* Counted, so a transaction begun while it is held is caught. */
	vulkan_context_depth++;

	/* Succeeded: the caller exclusively owns this session's resource transaction. */
	return;
}

/*
 * Releases a raw transaction without silently accepting an invalid mutex lifetime.
 */
void
vulkan_context_unlock(
	struct vulkan_context *context)
{
	int status;

	/* No longer counted as held by this thread. */
	vulkan_context_depth--;

	/* An unlock failure would invalidate every later assumption about session ownership. */
	status = pthread_mutex_unlock(&context->mutex);
	if (status != 0)
		abort();

	/* Succeeded: the next independent transaction may use this GPU session. */
	return;
}

/*
 * Reports how many context mutexes the calling thread holds through vulkan_context_lock().
 */
uint32_t
vulkan_context_held(
	void)
{
	/* The calling thread's own count. */
	return vulkan_context_depth;
}

/* Maps kernel allocation pressure separately from a lost renderer session. */
static VkResult
vulkan_kernel_error(
	struct vulkan_context *context,
	int error)
{
	/* Keeps transient resource pressure retryable through ordinary Vulkan results. */
	if (error == ENOMEM)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/*
	 * A full GPU window (the kernel's ENOSPC: Venus's host-visible aperture,
	 * or a session's resource limit) is pressure too, not a lost session:
	 * the allocation fails and the session goes on (BUG-124, BUG-144: an
	 * application whose window or memory found no room was ended as if
	 * the device had been lost).
	 */
	if (error == ENOSPC)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Says which kernel error lost the session; nothing else names it to the user. */
	fprintf(stderr, "VULKAN kernel error errno=%d device lost\n", error);

	/* Marks uncertain transport ownership as lost for every device sharing this context. */
	vulkan_context_error(context, VK_ERROR_DEVICE_LOST);

	/* Succeeded: reports the terminal session failure consistently to all callers. */
	return VK_ERROR_DEVICE_LOST;
}

/*
 * Reports whether a creating command's refusal is ordinary, and the result
 * it returns.
 *
 * The rule is the one an executor that writes a create's VkResult in its
 * reply follows, so that a create fails alike on either kind of executor:
 * a GPU memory pool or heap that ran out (ENOSPC) is
 * VK_ERROR_OUT_OF_DEVICE_MEMORY, a kernel allocation (ENOMEM, ENOBUFS)
 * VK_ERROR_OUT_OF_HOST_MEMORY, a feature the device lacks (ENOTSUP, or
 * E2BIG for more than it holds) VK_ERROR_FEATURE_NOT_PRESENT, and a shape
 * it does not take (EINVAL, ERANGE) VK_ERROR_INITIALIZATION_FAILED.
 * Pipelines are refused so by the project's decision; the other creates
 * follow the same rule, although their lists in the specification name
 * only the two memory results.  A descriptor update has no result: its
 * caller only logs the refusal.
 */
static VkBool32
vulkan_command_refused(
	const struct vulkan_writer *writer,
	int error,
	VkResult *result)
{
	/* Any other command's refusal leaves the session's state uncertain. */
	if (writer->refusable == VK_FALSE)
		return VK_FALSE;

	/* The device's memory, then the kernel's. */
	if (error == ENOSPC) {
		*result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
		return VK_TRUE;
	}
	if (error == ENOMEM || error == ENOBUFS) {
		*result = VK_ERROR_OUT_OF_HOST_MEMORY;
		return VK_TRUE;
	}

	/* A feature the executor lacks, or more than it holds. */
	if (error == ENOTSUP || error == E2BIG) {
		*result = VK_ERROR_FEATURE_NOT_PRESENT;
		return VK_TRUE;
	}

	/* A shape the executor does not take. */
	if (error == EINVAL || error == ERANGE) {
		*result = VK_ERROR_INITIALIZATION_FAILED;
		return VK_TRUE;
	}

	/* Failed: any other errno (a closing session, a fault, a timeout) still loses the session. */
	return VK_FALSE;
}

/* Decodes one unaligned little-endian word from an already bounded record. */
static uint32_t
vulkan_load_word(
	const uint8_t *bytes)
{
	uint32_t word;

	/* Reconstructs wire byte order independently of CPU alignment requirements. */
	word = bytes[0];
	word |= (uint32_t)bytes[1] << 8;
	word |= (uint32_t)bytes[2] << 16;
	word |= (uint32_t)bytes[3] << 24;

	/* Succeeded: returns the scalar represented by these four bytes. */
	return word;
}

/* Grows mapped storage without discarding a usable allocation on preflight failure. */
static VkResult
vulkan_context_storage(
	struct vulkan_context *context,
	size_t requested,
	uint64_t *handle,
	uint32_t *resource,
	size_t *capacity,
	void **mapping)
{
	struct vulkan_transport_storage *storage;
	struct vulkan_transport_storage *old;
	struct gpu_resource_map request;
	size_t bytes;
	VkResult error;
	VkResult cleanup;
	int status;
	int saved_error;

	/* Reuse the mapped identity only while its complete view remains valid. */
	if (requested <= *capacity && *mapping != NULL)
		return VK_SUCCESS;

	/* Page rounding must not turn an enormous response into a small allocation. */
	if (requested > SIZE_MAX - 4095)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	bytes = (requested + 4095) & ~(size_t)4095;

	/* Acquire local cleanup storage before any kernel resource can exist. */
	storage = calloc(1, sizeof(*storage));
	if (storage == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/*
	 * Only this process and the renderer's decoder touch the transport's
	 * streams and replies, so a device that can back them in cached host
	 * memory does (the framework drops the flag for one that cannot).
	 */
	storage->bytes = bytes;
	error = vulkan_resource_blob_flags(context, bytes, 0, GPU_BLOB_MAPPABLE | GPU_BLOB_HOST, &storage->handle, &storage->resource);
	if (error != VK_SUCCESS) {
		free(storage);
		return error;
	}

	/* The context retains even resources whose later mapping or rollback fails. */
	storage->next = context->storage;
	context->storage = storage;
	memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.handle = storage->handle;
	status = ioctl(context->fd, GPU_RESOURCE_MAP, &request);
	if (status != 0) {
		saved_error = errno;
		cleanup = vulkan_storage_release(context, storage);
		if (cleanup != VK_SUCCESS)
			return cleanup;

		error = vulkan_kernel_error(context, saved_error);
		return error;
	}

	/* Only opaque page-aligned offsets for this exact backing are accepted. */
	if (request.offset == 0 ||
	    request.offset > INT64_MAX ||
	    (request.offset & 4095U) != 0 ||
	    request.bytes != bytes) {
		cleanup = vulkan_storage_release(context, storage);
		(void)cleanup;
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* The existing GPU mapping contract supplies a coherent device-memory view. */
	storage->mapping = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, context->fd, (off_t)request.offset);
	if (storage->mapping == MAP_FAILED) {
		saved_error = errno;
		storage->mapping = NULL;
		cleanup = vulkan_storage_release(context, storage);
		if (cleanup != VK_SUCCESS)
			return cleanup;

		error = vulkan_kernel_error(context, saved_error);
		return error;
	}

	/* Retire an earlier view only after its complete replacement is mapped. */
	old = context->storage;
	while (old != NULL) {
		if (old->handle == *handle)
			break;

		old = old->next;
	}

	if (old != NULL) {
		error = vulkan_storage_release(context, old);
		if (error != VK_SUCCESS) {
			cleanup = vulkan_storage_release(context, storage);
			(void)cleanup;
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}
	}

	/* Publish the complete new identity and view under the context mutex. */
	*handle = storage->handle;
	*resource = storage->resource;
	*capacity = storage->bytes;
	*mapping = storage->mapping;

	/* Succeeded: later transactions reuse this mapped transport resource. */
	return VK_SUCCESS;
}

/* Retires a mapped resource while keeping failed cleanup visible to context close. */
static VkResult
vulkan_storage_release(
	struct vulkan_context *context,
	struct vulkan_transport_storage *storage)
{
	struct vulkan_transport_storage **link;
	VkResult error;
	int status;

	/* A mapped view must release its backing pin before resource destruction. */
	if (storage->mapping != NULL) {
		status = munmap(storage->mapping, storage->bytes);
		if (status != 0) {
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}

		storage->mapping = NULL;
	}

	/* Failed kernel destruction leaves the resource on the context cleanup ledger. */
	error = vulkan_resource_destroy(context, storage->handle);
	if (error != VK_SUCCESS)
		return error;

	/* Remove the exact owned ledger entry after both view and resource are gone. */
	for (link = &context->storage; *link != NULL; link = &(*link)->next) {
		if (*link == storage) {
			*link = storage->next;
			free(storage);
			break;
		}
	}

	/* Succeeded: no mapped or resource ownership survives this record. */
	return VK_SUCCESS;
}

/* Performs a complete reply transaction while the caller owns the context mutex. */
static VkResult
vulkan_context_transaction(
	struct vulkan_context *context,
	const struct vulkan_writer *writer,
	size_t reply_capacity,
	struct vulkan_reader *reader)
{
	struct vulkan_writer command;
	struct gpu_command request;
	struct gpu_command_submit submission;
	struct gpu_job_submit job;
	uint64_t sequence;
	uint64_t mark;
	uint8_t *response;
	size_t storage_bytes;
	VkResult error;
	VkResult refused;
	VkBool32 ran;
	VkBool32 ordinary;
	int status;
	int refusal;

	/* Requires room for the reply opcode separately from the completion trailer. */
	if (reply_capacity < 4)
		reply_capacity = 4;

	/* Refuses an unrepresentable response before allocating or submitting work. */
	if (reply_capacity > SIZE_MAX - VULKAN_REPLY_TRAILER_BYTES)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Allocates caller-owned reply bytes before a command can have side effects. */
	if (writer->allocator.has_callbacks) {
		response = writer->allocator.callbacks.pfnAllocation(writer->allocator.callbacks.pUserData, reply_capacity, 16, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
	} else {
		response = malloc(reply_capacity);
	}

	if (response == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Transfers local response ownership to the reader for every subsequent outcome. */
	memset(response, 0, reply_capacity);
	vulkan_reader_init(reader, response, reply_capacity);
	reader->allocator = writer->allocator;
	storage_bytes = reply_capacity + VULKAN_REPLY_TRAILER_BYTES;
	error = vulkan_context_storage(context, storage_bytes, &context->reply_handle, &context->reply_resource, &context->reply_capacity, &context->reply_mapping);
	if (error != VK_SUCCESS)
		return error;

	/* Clear the caller span and completion store through the coherent owned view. */
	memset(context->reply_mapping, 0, reply_capacity);
	memset((uint8_t *)context->reply_mapping + context->reply_capacity - VULKAN_REPLY_TRAILER_BYTES, 0, VULKAN_REPLY_TRAILER_BYTES);
	__atomic_thread_fence(__ATOMIC_RELEASE);

	/* Encodes small transport framing around the caller's independent command. */
	vulkan_writer_init(&command);
	command.allocator = writer->allocator;
	if (writer->bytes <= GPU_COMMAND_MAX - 128)
		vulkan_writer_reserve(&command, writer->bytes + VULKAN_TRANSACTION_FRAMING_BYTES);
	vulkan_encode_reply_stream(&command, context);

	/* Sends large commands through shared storage rather than truncating an ioctl. */
	if (writer->bytes > GPU_COMMAND_MAX - 128) {
		error = vulkan_context_storage(context, writer->bytes, &context->stream_handle, &context->stream_resource, &context->stream_capacity, &context->stream_mapping);
		if (error != VK_SUCCESS) {
			vulkan_writer_finish(&command);
			return error;
		}

		/* Publish every source byte before the renderer can decode the external stream. */
		memcpy(context->stream_mapping, writer->data, writer->bytes);
		__atomic_thread_fence(__ATOMIC_RELEASE);

		/* References one immutable stream with no nested execution or dependencies. */
		vulkan_encode_external_stream(&command, context, writer->bytes);
	} else {
		/* Includes ordinary command bytes directly when the entire framing fits. */
		vulkan_write_bytes(&command, writer->data, writer->bytes);
	}

	/* Places a decoder-completion trailer after every caller-visible reply. */
	vulkan_encode_reply_trailer(&command, context);
	if (command.error != VK_SUCCESS) {
		error = command.error;
		vulkan_writer_finish(&command);
		return error;
	}

	/* Verifies the complete control message still fits the existing kernel ABI. */
	if (command.bytes > GPU_COMMAND_MAX) {
		vulkan_writer_finish(&command);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/*
	 * A renderer that runs a command at once takes it on this thread: the
	 * replies are written when the call returns.  EAGAIN (earlier work of
	 * the session still queued) sends it the queued way instead.
	 */
	sequence = 0;
	ran = VK_FALSE;
	status = 0;
	refusal = 0;

	/*
	 * A queue submission sent as one job: reserved, run and committed or
	 * canceled by the kernel in one call.  A call that failed before any
	 * native work, or that the renderer deferred, sends nothing: the
	 * caller goes the three-call way instead (VK_NOT_READY).
	 */
	if (writer->job != NULL) {
		memset(&job, 0, sizeof(job));
		job.version = GPU_ABI_VERSION;
		job.size = sizeof(job);
		job.fd = writer->job->fd;
		job.generation = writer->job->generation;
		job.timeline = writer->job->timeline;
		job.address = (uintptr_t)command.data;
		job.bytes = (uint32_t)command.bytes;
		mark = vulkan_timing_start();
		vulkan_sync_reap_locked(context);
		error = __atomic_load_n(&context->error, __ATOMIC_ACQUIRE);
		if (error != VK_SUCCESS) {
			vulkan_writer_finish(&command);
			return error;
		}
		status = ioctl(context->fd, GPU_JOB_SUBMIT, &job);
		writer->job->outcome = 0U;
		if (status == 0)
			writer->job->outcome = job.outcome;
		if (status != 0 || job.outcome == GPU_JOB_SUBMIT_DEFERRED) {
			vulkan_writer_finish(&command);
			return VK_NOT_READY;
		}
		writer->job->sequence = job.sequence;
		writer->job->error = job.error;
		vulkan_sync_job_submitted_locked(context, writer->job);
		vulkan_timing_add(VULKAN_TIMING_COMMAND_RAN, mark, 0);

		/*
		 * A stream the renderer failed wrote no reply: its error stands
		 * for one.  A refusable one it turned down before any of its
		 * work reached the GPU (the job canceled) fails alone, as below.
		 */
		if (job.error != 0) {
			if (job.outcome == GPU_JOB_SUBMIT_CANCELED) {
				ordinary = vulkan_command_refused(writer, job.error, &refused);
				if (ordinary) {
					fprintf(stderr, "VULKAN command %u refused errno=%d\n", writer->opcode, job.error);
					reader->refused = VK_TRUE;
					vulkan_writer_finish(&command);
					return refused;
				}
			}

			/* Any other failed stream is the kernel's error. */
			vulkan_writer_finish(&command);
			return vulkan_kernel_error(context, job.error);
		}
		ran = VK_TRUE;
	}
	if (context->sync_command != VK_FALSE && writer->job == NULL) {
		memset(&request, 0, sizeof(request));
		request.version = GPU_ABI_VERSION;
		request.size = sizeof(request);
		request.address = (uintptr_t)command.data;
		request.bytes = (uint32_t)command.bytes;
		mark = vulkan_timing_start();
		status = ioctl(context->fd, GPU_COMMAND, &request);
		if (status == 0) {
			ran = VK_TRUE;
			vulkan_timing_add(VULKAN_TIMING_COMMAND_RAN, mark, 0);
		}
		if (status != 0 && errno == EAGAIN) {
			status = 0;
			vulkan_timing_add(VULKAN_TIMING_COMMAND_DEFERRED, mark, 0);
		}

		/* A command the renderer ran and turned down: its errno says why. */
		if (status != 0)
			refusal = errno;
	}

	/*
	 * Otherwise request decoder-timeline notification when the kernel
	 * advertises it (a command that ran, or failed, on this thread is
	 * done).
	 */
	if (ran == VK_FALSE && status == 0 && (context->capabilities & GPU_CAP_NOTIFICATION)) {
		memset(&submission, 0, sizeof(submission));
		submission.version = GPU_ABI_VERSION;
		submission.size = sizeof(submission);
		submission.address = (uintptr_t)command.data;
		submission.bytes = (uint32_t)command.bytes;
		submission.flags = GPU_COMMAND_CONTEXT_FENCE;
		submission.timeline = 0;
		status = ioctl(context->fd, GPU_COMMAND_SUBMIT, &submission);
		sequence = submission.sequence;
	} else if (ran == VK_FALSE && status == 0) {
		/* An older backend retains decoder-trailer observation without notifications. */
		memset(&request, 0, sizeof(request));
		request.version = GPU_ABI_VERSION;
		request.size = sizeof(request);
		request.address = (uintptr_t)command.data;
		request.bytes = (uint32_t)command.bytes;
		status = ioctl(context->fd, GPU_COMMAND, &request);
	}

	/*
	 * A creating command (or a submission carrying ended recordings, or a
	 * descriptor update) the renderer turned down for a shape it does not
	 * take, or for memory, fails alone: the refused command left nothing
	 * behind but the sets an update names, and the next transaction starts
	 * its own reply stream.
	 */
	if (status != 0 && refusal != 0) {
		ordinary = vulkan_command_refused(writer, refusal, &refused);
		if (ordinary) {
			fprintf(stderr, "VULKAN command %u refused errno=%d\n", writer->opcode, refusal);
			reader->refused = VK_TRUE;
			vulkan_writer_finish(&command);
			return refused;
		}
	}

	/* Submission acceptance alone never proves either reply or GPU completion. */
	if (status != 0) {
		error = vulkan_kernel_error(context, errno);
		vulkan_writer_finish(&command);
		return error;
	}

	/* Releases local command bytes after the kernel copied the complete stream. */
	vulkan_writer_finish(&command);

	/* A decoder notification wakes the waiter before the reply trailer is validated. */
	error = VK_SUCCESS;
	if (ran == VK_FALSE && (context->capabilities & GPU_CAP_NOTIFICATION))
		error = vulkan_decoder_wait(context, sequence, &refusal);

	/* A creating command the decoder turned down fails alone, as above. */
	if (error != VK_SUCCESS && refusal != 0) {
		ordinary = vulkan_command_refused(writer, refusal, &refused);
		if (ordinary) {
			fprintf(stderr, "VULKAN command %u refused errno=%d\n", writer->opcode, refusal);
			reader->refused = VK_TRUE;
			return refused;
		}
	}

	/* Notification is supplementary evidence; only a valid trailer authorizes reply use. */
	if (error == VK_SUCCESS)
		error = vulkan_context_poll(context);
	if (error != VK_SUCCESS) {
		fprintf(stderr, "VULKAN reply failed result=%d sequence=%llu device lost\n", (int)error, (unsigned long long)sequence);
		vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		return VK_ERROR_DEVICE_LOST;
	}

	/* Keep reader storage independent of a later transaction reusing the shared view. */
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	memcpy(response, context->reply_mapping, reply_capacity);

	/* Succeeded: reader storage contains the complete response from this command. */
	return VK_SUCCESS;
}

/* Waits for decoder progress with a transport deadline independent of GPU waits. */
static VkResult
vulkan_context_poll(
	struct vulkan_context *context)
{
	uint8_t trailer[VULKAN_REPLY_TRAILER_BYTES];
	volatile uint32_t *mapped;
	uint32_t sample;
	unsigned index;
	struct timespec pause;
	uint64_t started;
	uint64_t now;
	uint64_t observed;
	unsigned stagnant_polls;
	uint32_t version;
	uint32_t opcode;
	uint32_t result;
	uint32_t present_low;
	uint32_t present_high;
	VkResult error;
	int status;

	/* Starts a finite decoder deadline without changing a Vulkan fence timeout. */
	error = vulkan_clock_read(&started);
	if (error != VK_SUCCESS)
		return error;

	/* Polls complete trailer records while yielding between incomplete snapshots. */
	observed = started;
	stagnant_polls = 0;
	while (1) {
		/* Read fresh aligned device words without atomic read-modify-write operations. */
		mapped = (volatile uint32_t *)((uint8_t *)context->reply_mapping + context->reply_capacity - sizeof(trailer));
		sample = mapped[4];
		memcpy(trailer + 16, &sample, sizeof(sample));
		__atomic_thread_fence(__ATOMIC_ACQUIRE);

		/* The final store publishes the earlier trailer fields in decoder order. */
		for (index = 0; index < 4U; index++) {
			sample = mapped[index];
			memcpy(trailer + index * 4U, &sample, sizeof(sample));
		}

		/* A compatible final store indicates the renderer reached its trailer command. */
		version = vulkan_load_word(trailer + 16);
		if (version >= VK_MAKE_VERSION(1, 1, 0)) {
			/* Validates every trailer field before trusting its completion store. */
			opcode = vulkan_load_word(trailer);
			result = vulkan_load_word(trailer + 4);
			present_low = vulkan_load_word(trailer + 8);
			present_high = vulkan_load_word(trailer + 12);
			if (opcode == GPU_OP_ENUMERATE_INSTANCE_VERSION &&
			    result == 0 && present_low == 1 && present_high == 0)
				break;
		}

		/* A completed decoder fence must have published the complete trailer already. */
		if (context->capabilities & GPU_CAP_NOTIFICATION)
			return VK_ERROR_DEVICE_LOST;

		/* Refuses a stopped or backwards monotonic deadline source. */
		error = vulkan_clock_read(&now);
		if (error != VK_SUCCESS)
			return error;

		/* Quarantines the session when decoder completion exceeds its real deadline. */
		if (now < started || now - started >= VULKAN_TRANSPORT_TIMEOUT_NS) {
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}

		/* Bounds only consecutive polls during which the monotonic clock made no progress. */
		if (now == observed) {
			stagnant_polls++;
		} else {
			observed = now;
			stagnant_polls = 0;
		}

		/* Refuses to keep polling forever when the deadline clock is broken. */
		if (stagnant_polls >= 10000) {
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}

		/* Yields host execution without holding a GPU completion or object-state lock. */
		pause.tv_sec = 0;
		pause.tv_nsec = 1000000;
		status = nanosleep(&pause, NULL);
		if (status != 0 && errno != EINTR) {
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			return VK_ERROR_DEVICE_LOST;
		}
	}

	/* Succeeded: the complete trailer proves this command stream was decoded. */
	return VK_SUCCESS;
}

/* Waits for one decoder notification with a finite interruption-aware deadline. */
static VkResult
vulkan_decoder_wait(
	struct vulkan_context *context,
	uint64_t sequence,
	int *refusal)
{
	struct gpu_command_wait wait;
	uint64_t started;
	uint64_t now;
	uint64_t elapsed;
	VkResult error;
	int status;

	/* Zero can never name an accepted kernel completion record. */
	if (sequence == 0)
		return VK_ERROR_DEVICE_LOST;

	/* Interruptions count against the same decoder watchdog rather than restarting it. */
	error = vulkan_clock_read(&started);
	if (error != VK_SUCCESS)
		return error;

	elapsed = 0;
	while (elapsed < VULKAN_TRANSPORT_TIMEOUT_NS) {
		memset(&wait, 0, sizeof(wait));
		wait.version = GPU_ABI_VERSION;
		wait.size = sizeof(wait);
		wait.sequence = sequence;
		wait.timeout_ns = VULKAN_TRANSPORT_TIMEOUT_NS - elapsed;
		wait.flags = GPU_WAIT_CONSUME;
		status = ioctl(context->fd, GPU_COMMAND_WAIT, &wait);
		if (status == 0) {
			/* Transport success and renderer Vulkan results occupy different domains. */
			if (wait.status != 0) {
				fprintf(
					stderr,
					"VULKAN decoder failed status=%u sequence=%llu\n",
					wait.status,
					(unsigned long long)sequence);
				*refusal = (int)wait.status;
				return VK_ERROR_DEVICE_LOST;
			}

			return VK_SUCCESS;
		}

		/* Only an interruption may resume waiting for this same unconsumed record. */
		if (errno != EINTR) {
			fprintf(
				stderr,
				"VULKAN decoder wait failed errno=%d sequence=%llu timeout_ns=%llu\n",
				errno,
				(unsigned long long)sequence,
				(unsigned long long)wait.timeout_ns);
			return VK_ERROR_DEVICE_LOST;
		}

		error = vulkan_clock_read(&now);
		if (error != VK_SUCCESS)
			return error;

		if (now < started)
			return VK_ERROR_DEVICE_LOST;

		elapsed = now - started;
	}

	/* Failed: the transport watchdog never turns into an indefinite GPU wait. */
	return VK_ERROR_DEVICE_LOST;
}

/* Reads a monotonic timestamp without leaking native time representation into wire data. */
static VkResult
vulkan_clock_read(
	uint64_t *nanoseconds)
{
	struct timespec stamp;
	int status;

	/* Rejects an unavailable monotonic clock instead of inventing progress. */
	status = clock_gettime(CLOCK_MONOTONIC, &stamp);
	if (status != 0)
		return VK_ERROR_DEVICE_LOST;

	/* Refuses timestamps that cannot be represented by the deadline counter. */
	if (stamp.tv_sec < 0 || (uint64_t)stamp.tv_sec > UINT64_MAX / UINT64_C(1000000000))
		return VK_ERROR_DEVICE_LOST;

	/* Converts only a normalized native timestamp. */
	if (stamp.tv_nsec < 0 || stamp.tv_nsec >= 1000000000)
		return VK_ERROR_DEVICE_LOST;

	/* Refuses overflow when combining the whole seconds and fractional remainder. */
	if ((uint64_t)stamp.tv_sec > (UINT64_MAX - (uint64_t)stamp.tv_nsec) / UINT64_C(1000000000))
		return VK_ERROR_DEVICE_LOST;

	/* Publishes the timestamp after both native fields were validated. */
	*nanoseconds = (uint64_t)stamp.tv_sec * UINT64_C(1000000000) + (uint64_t)stamp.tv_nsec;

	/* Succeeded: the caller may compare real decoder-deadline progress. */
	return VK_SUCCESS;
}

/* Selects an owned reply resource without requesting a reply to the transport command. */
static void
vulkan_encode_reply_stream(
	struct vulkan_writer *writer,
	struct vulkan_context *context)
{
	/* Identifies the shared reply region in the renderer's resource namespace. */
	vulkan_write_u32(writer, GPU_OP_SET_REPLY_STREAM);
	vulkan_write_u32(writer, 0);
	vulkan_write_u64(writer, 1);
	vulkan_write_u32(writer, context->reply_resource);
	vulkan_write_u64(writer, 0);
	vulkan_write_u64(writer, context->reply_capacity);

	/* Succeeded: following command replies target this context-owned resource. */
	return;
}

/* Appends a fixed-position completion response after the requested Vulkan command. */
static void
vulkan_encode_reply_trailer(
	struct vulkan_writer *writer,
	struct vulkan_context *context)
{
	/* Moves the response cursor beyond every caller-visible output byte. */
	vulkan_write_u32(writer, GPU_OP_SEEK_REPLY_STREAM);
	vulkan_write_u32(writer, 0);
	vulkan_write_u64(writer, context->reply_capacity - VULKAN_REPLY_TRAILER_BYTES);

	/* Requests an ordinary version response whose final store proves decoder progress. */
	vulkan_write_u32(writer, GPU_OP_ENUMERATE_INSTANCE_VERSION);
	vulkan_write_u32(writer, 1);
	vulkan_write_u64(writer, 1);

	/* Succeeded: the final version word can be polled independently of the reply body. */
	return;
}

/* References a complete large command stream using the pinned shared-stream protocol. */
static void
vulkan_encode_external_stream(
	struct vulkan_writer *writer,
	struct vulkan_context *context,
	size_t bytes)
{
	/* Executes exactly one owned shared command stream without a wrapper reply. */
	vulkan_write_u32(writer, GPU_OP_EXECUTE_STREAMS);
	vulkan_write_u32(writer, 0);
	vulkan_write_u32(writer, 1);
	vulkan_write_u64(writer, 1);
	vulkan_write_u32(writer, context->stream_resource);
	vulkan_write_u64(writer, 0);
	vulkan_write_u64(writer, bytes);

	/* Keeps the selected reply cursor and declares no external stream dependencies. */
	vulkan_write_u64(writer, 0);
	vulkan_write_u32(writer, 0);
	vulkan_write_u64(writer, 0);
	vulkan_write_u32(writer, 0);

	/* Succeeded: the wrapper carries only bounded shared-stream metadata. */
	return;
}
