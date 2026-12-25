/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The native V3D node owns independently shareable RAM and verified GPU mappings. */
#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/sysctl.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>
#include <uapi/gpu-allocation.h>
#include <uapi/sysctl.h>

#include "drivers/gpu/videocore/bcm2711-private.h"
#include "drivers/gpu/videocore/buffer-pool.h"
#include "drivers/gpu/videocore/render-device.h"
#include "drivers/gpu/videocore/render-runtime.h"
#include "drivers/gpu/videocore/share.h"
#include "drivers/gpu/videocore/vk/vulkan-memory.h"
#include "drivers/gpu/videocore/vk/vulkan-native-job.h"

/* These initial capabilities exclude Vulkan until the executor and compiler are bound. */
#define RENDER_CAPABILITIES (GPU_CAP_RESOURCE | GPU_CAP_BLOB | GPU_CAP_TRANSFER | GPU_CAP_MAPPING | GPU_CAP_SHARE | GPU_CAP_ALLOCATION_SHARE)
#define RENDER_RESOURCE_COUNT 128U
#define RENDER_RESOURCE_BYTES (256ULL * 1024U * 1024U)

/* Nanoseconds in a second, for the fine counter's conversion. */
#define RENDER_NS_PER_SECOND 1000000000ULL

/* Hertz in a megahertz, for hw.gputelemetry's frequencies. */
#define RENDER_HZ_PER_MHZ 1000000U

/* The least time between two lines about a refused blob allocation. */
#define RENDER_REFUSAL_GAP_NS (5ULL * RENDER_NS_PER_SECOND)

/* How many of those lines a machine without a counter prints at all. */
#define RENDER_REFUSAL_UNTIMED 32U

/* A machine with less RAM than this keeps the smaller amounts of idle upload views and texture snapshots. */
#define RENDER_SMALL_RAM_BELOW (3072ULL * 1024U * 1024U)
#define RENDER_SMALL_CACHE_BYTES (32ULL * 1024U * 1024U)
#define RENDER_SMALL_SNAPSHOT_BYTES (64ULL * 1024U * 1024U)

/* The node, operation tables and native VA owner persist for the kernel lifetime. */
static struct bcm2711_render_device render_controller;

static int render_open(void *opaque, void **result);
static void render_close(void *opaque, void *private_session);
static int render_info(void *opaque, void *private_session, struct gpu_info *info);
static int render_create(void *opaque, void *private_session, const struct gpu_resource_create *request, void **result);
static int render_blob(void *opaque, void *private_session, const struct gpu_blob_create *request, void **result, uint32_t *identifier);
static int render_placed(void *opaque, void *private_session, const struct gpu_blob_create_placed *request, void **result, uint32_t *identifier);
static void render_destroy(void *opaque, void *private_session, void *private_resource);
static int render_read(void *opaque, void *private_session, void *private_resource, uint64_t offset, void *data, uint32_t bytes);
static int render_write(void *opaque, void *private_session, void *private_resource, uint64_t offset, const void *data, uint32_t bytes);
static int render_map(void *opaque, void *private_session, void *private_resource, struct drv_gpu_mapping *mapping);
static int render_export(void *opaque, void *private_session, void *private_resource, const struct gpu_image_descriptor *image, void **result);
static void render_release(void *opaque, void *shared);
static int render_import(void *opaque, void *private_session, void *shared, uint32_t flags, void **result, uint32_t *identifier);
static int render_backing(void *opaque, void *shared, struct drv_gpu_scanout_backing *backing);
static int render_allocation_backing(void *opaque, void *shared, struct drv_gpu_scanout_backing *backing);
static int render_device(void *opaque, void *private_session, struct gpu_device_info *info);
static int render_stop_begin(void *opaque, void *private_session, int error);
static int render_stop_poll(void *opaque, void *private_session);
static void render_fault(void *opaque, int error);
static int render_reset(void *opaque);
static int allocate_resource(struct bcm2711_render_device *controller, struct bcm2711_render_session *session, const struct gpu_blob_create *request, const struct gpu_placement *placement, bool blob, void **result, uint32_t *identifier);
static int import_buffer(struct bcm2711_render_device *controller, struct bcm2711_render_session *session, struct bcm2711_buffer *buffer, bool blob, bool mappable, bool shareable, void **result, uint32_t *identifier);
static void blob_refused(struct bcm2711_render_device *controller, const struct bcm2711_render_session *session, const struct gpu_blob_create *request, const char *stage, int error);
static bool render_ready(struct bcm2711_render_device *controller);
static bool session_ready(struct bcm2711_render_session *session);
static void limit_storage(struct bcm2711_render_device *controller);
static void bind_render(struct bcm2711_render_device *controller);
static int render_telemetry(void *context, struct gpu_telemetry_entry *entry);

/*
 * Publishes the native renderer once the engine's power, MMU and interrupts are up.
 */
int
bcm2711_render_register(
	struct bcm2711_v3d *engine)
{
	struct bcm2711_render_device *controller;
	bool ready;
	int error;

	/* No userspace owner may inherit an uncertain MMU. */
	controller = &render_controller;
	if (controller->registered || controller->space.native != NULL)
		return EBUSY;
	controller->space.native = engine;
	limit_storage(controller);
	ready = render_ready(controller);
	if (!ready) {
		controller->space.native = NULL;
		return ENODEV;
	}

	/* Initializes one lifetime owner before the common node can admit opens. */
	error = mutex_init(&controller->mutex, LOCK_RANK_DEVICE, "bcm2711-render-owner");
	if (error != 0) {
		controller->space.native = NULL;
		return error;
	}

	/* Binds storage, sharing, recovery and the Vulkan runtime's operations, then publishes the node. */
	bcm2711_render_worker_init(controller);
	bind_render(controller);
	error = drv_gpu_register(&controller->operations, controller, &controller->gpu);
	if (error != 0) {
		controller->space.native = NULL;
		return error;
	}

	/* Borrowed tables and the native translation owner persist after publication. */
	controller->registered = true;

	/* Lists the engine in hw.gputelemetry, which only reads what the node keeps; a full list leaves it out. */
	(void)kern_gpu_telemetry_register("v3d", render_telemetry, controller);

	/* Succeeded: userspace can allocate, map, share and submit the complete native Vulkan profile. */
	return 0;
}

/*
 * Finds one live protocol resource while its caller holds the controller mutex.
 */
struct bcm2711_render_resource *
bcm2711_render_find(
	struct bcm2711_render_session *session,
	uint32_t identifier)
{
	struct bcm2711_render_resource *resource;

	/* Only this retained session's immutable local identities can resolve an allocation. */
	for (resource = session->resources; resource != NULL; resource = resource->next) {
		if (resource->identifier == identifier)
			return resource;
	}

	/* Succeeded: an absent or retired identity resolves to no resource. */
	return NULL;
}

/*
 * Arms uncertain allocation teardown before notifying the common GPU error domain.
 * The caller releases the controller mutex before publishing the error.
 */
void
bcm2711_render_fail(
	struct bcm2711_render_device *controller,
	int error)
{
	/* A failure cannot be observed by closing sessions until native teardown retains backing. */
	render_fault(controller, error);
	drv_gpu_report_error(controller->gpu, error);

	/* Succeeded: the renderer refusal has been recorded for subsequent admission. */
	return;
}

/*
 * Reads the fine monotonic counter in nanoseconds; zero when there is none.
 */
uint64_t
bcm2711_v3d_busy_clock(
	void)
{
	uint64_t counter;
	uint64_t frequency;
	uint64_t seconds;
	uint64_t rest;
	bool available;

	/* Samples the counter and its rate; without either there is no time. */
	counter = 0;
	frequency = 0;
	available = kern_rtc_read_counter(&counter, &frequency);
	if (!available)
		return 0;
	if (frequency == 0U)
		return 0;

	/* Converts in two parts, so the product never overflows. */
	seconds = counter / frequency;
	rest = counter % frequency;

	/* Succeeded: the counter in nanoseconds. */
	return seconds * RENDER_NS_PER_SECOND + rest * RENDER_NS_PER_SECOND / frequency;
}

/*
 * Adds the time since started (from bcm2711_v3d_busy_clock) to the
 * engine's busy time, which hw.gputelemetry reports.
 *
 * A job is counted once it ended, so the sum only grows; a start of zero
 * (no counter) adds nothing.
 */
void
bcm2711_v3d_busy_add(
	struct bcm2711_v3d *engine,
	uint64_t started)
{
	uint64_t now;

	/* Nothing to measure without the counter. */
	if (started == 0U)
		return;

	/* The time the job ran, added for the readers that take no lock. */
	now = bcm2711_v3d_busy_clock();
	if (now <= started)
		return;
	(void)atomic_u64_fetch_add_relaxed(&engine->hardware.busy_ns, now - started);
}

/* Opens one independent renderer namespace without granting native command access. */
static int
render_open(
	void *opaque,
	void **result)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_render_session *session;
	bool ready;
	int error;

	/* A faulted renderer must pass common checked recovery before admitting another open. */
	*result = NULL;
	controller = opaque;
	mutex_lock(&controller->mutex);

	ready = render_ready(controller);
	if (!ready || controller->sessions == UINT32_MAX) {
		mutex_unlock(&controller->mutex);
		return EIO;
	}

	/* First userspace open starts the one permanent worker after scheduler and timers are live. */
	error = bcm2711_render_worker_start(controller);
	if (error != 0) {
		mutex_unlock(&controller->mutex);
		return error;
	}

	/* The marker pool covers the minimum of a bounded number of open sessions. */
	error = bcm2711_render_worker_session_open(controller);
	if (error != 0) {
		mutex_unlock(&controller->mutex);
		return error;
	}

	/* One open retains its local identity counter and complete resource list. */
	session = kern_calloc(1, sizeof(*session));
	if (session == NULL) {
		bcm2711_render_worker_session_close(controller);
		mutex_unlock(&controller->mutex);
		return ENOMEM;
	}

	/* The reserve for a command frame is taken now, while the open can still be refused. */
	session->spare = kern_malloc(sizeof(*session->spare) + BCM2711_RENDER_SPARE_BYTES);
	if (session->spare == NULL) {
		kern_free(session);
		bcm2711_render_worker_session_close(controller);
		mutex_unlock(&controller->mutex);
		return ENOMEM;
	}

	/* Every accepted open owns its complete typed namespace before any common client sees it. */
	session->device = controller;
	error = bcm2711_vulkan_session_open(session, &session->vulkan);
	if (error != 0) {
		kern_free(session->spare);
		kern_free(session);
		bcm2711_render_worker_session_close(controller);
		mutex_unlock(&controller->mutex);
		return error;
	}

	/* Each open gets a mark of its own that no later open reuses. */
	controller->owners++;
	session->owner = controller->owners;

	/* Sessions count only complete opens, and zero permits checked global recovery. */
	controller->sessions++;
	*result = session;

	mutex_unlock(&controller->mutex);

	/* Succeeded: common final close owns this independent renderer session. */
	return 0;
}

/* Consumes a session descriptor after common pins and every resource have retired. */
static void
render_close(
	void *opaque,
	void *private_session)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_render_session *session;
	int error;

	/* Drain all callbacks before withdrawing protocol identities or retaining an internally closed descriptor. */
	controller = opaque;
	session = private_session;
	bcm2711_render_worker_drain(session);
	mutex_lock(&controller->mutex);

	if (session->device != controller ||
	    session->resources != NULL ||
	    session->count != 0 ||
	    session->pending != 0 ||
	    session->spare_busy ||
	    controller->sessions == 0)
		__builtin_trap();
	controller->sessions--;
	bcm2711_render_worker_session_close(controller);

	/* The drain disposed every frame, so the reserve is idle whether or not the descriptor is retained. */
	kern_free(session->spare);
	session->spare = NULL;

	/* Pending Vulkan owners withdraw public identities but retain this exact renderer through uncertain DMA retirement. */
	error = bcm2711_vulkan_session_close(&session->vulkan);
	if (session->vulkan != NULL) {
		session->closed_next = controller->closed;
		controller->closed = session;
	} else {
		/* No typed graph, prepared job or protocol arena still borrows this renderer descriptor. */
		kern_free(session);
	}

	/* Translation or pending-owner refusal closes admission until explicit global recovery consumes every retained prefix. */
	if (error != 0)
		bcm2711_render_worker_fault(controller, error);

	mutex_unlock(&controller->mutex);

	/* The other sessions' reservations may use the closed session's minimum. */
	drv_gpu_capacity_changed(controller->gpu);

	/* Common observers see failure only after the closing namespace and all persistent native/session owners are rooted. */
	if (error != 0)
		bcm2711_render_fail(controller, error);

	/* Succeeded: the closed namespace has no ordinary published owner left. */
	return;
}

/* Reports the complete native storage and Vulkan operations implemented by this node. */
static int
render_info(
	void *opaque,
	void *private_session,
	struct gpu_info *info)
{
	struct bcm2711_render_device *controller;

	/* The immutable operation table supplies the authoritative negotiated capability mask. */
	(void)private_session;
	controller = opaque;
	info->capabilities = controller->operations.capabilities;
	info->max_resources = RENDER_RESOURCE_COUNT;
	info->max_resource_bytes = RENDER_RESOURCE_BYTES;
	kern_snprintf(info->driver_name, sizeof(info->driver_name), "bcm2711-v3d42");

	/* Succeeded: the same published table supplies storage, Vulkan and supervised-job discovery. */
	return 0;
}

/* Creates ordinary native storage without blob or export semantics. */
static int
render_create(
	void *opaque,
	void *private_session,
	const struct gpu_resource_create *request,
	void **result)
{
	struct gpu_blob_create allocation;
	uint32_t identifier;
	int error;

	/* Only ordinary storage with no extra wire flags has a defined allocation contract. */
	*result = NULL;
	if (request->usage != GPU_RESOURCE_USAGE_STORAGE || request->flags != 0)
		return ENOTSUP;
	kern_memset(&allocation, 0, sizeof(allocation));
	allocation.bytes = request->bytes;
	allocation.flags = GPU_BLOB_MAPPABLE;
	error = allocate_resource(opaque, private_session, &allocation, NULL, false, result, &identifier);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns ordinary CPU storage and a checked native VA view. */
	return 0;
}

/* Creates a checked native blob with selected mapping and sharing authority. */
static int
render_blob(
	void *opaque,
	void *private_session,
	const struct gpu_blob_create *request,
	void **result,
	uint32_t *identifier)
{
	int error;

	/* Allocation and VA publication preserve independent storage ownership on every failure. */
	error = allocate_resource(opaque, private_session, request, NULL, true, result, identifier);
	if (error != 0)
		return error;

	/* Succeeded: one complete native blob owns its allocation and protocol identity. */
	return 0;
}

/* Creates a blob whose actual physical run satisfies every accepted condition. */
static int
render_placed(
	void *opaque,
	void *private_session,
	const struct gpu_blob_create_placed *request,
	void **result,
	uint32_t *identifier)
{
	int error;

	/* Requested placement reaches the allocator before any native VA becomes visible. */
	error = allocate_resource(opaque, private_session, &request->blob, &request->placement, true, result, identifier);
	if (error != 0)
		return error;

	/* Succeeded: the native blob meets actual placement and translation requirements. */
	return 0;
}

/* Retires the descriptor while failed translation retirement retains its independent view. */
static void
render_destroy(
	void *opaque,
	void *private_session,
	void *private_resource)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_render_session *session;
	struct bcm2711_render_resource *resource;
	struct bcm2711_render_resource **position;
	int pruned;
	int error;

	/* Common resource pins exclude concurrent access to this exact descriptor. */
	controller = opaque;
	session = private_session;
	resource = private_resource;
	mutex_lock(&controller->mutex);

	if (resource->owner != session || session->count == 0)
		__builtin_trap();

	/* Withdraws this resource identity before allowing its physical mapping to retire. */
	position = &session->resources;
	while (*position != NULL && *position != resource)
		position = &(*position)->next;

	/* A descriptor outside this session cannot consume another resource's reference. */
	if (*position == NULL)
		__builtin_trap();
	*position = resource->next;
	session->count--;
	error = bcm2711_v3d_memory_release(&controller->space, resource->view);

	/* The copies made of a run nothing else holds now go with it. */
	pruned = bcm2711_native_snapshot_prune(&controller->space);
	if (error == 0)
		error = pruned;

	mutex_unlock(&controller->mutex);

	/* Failure retains the independent view while ordinary descriptor teardown finishes. */
	kern_free(resource);
	if (error != 0)
		bcm2711_render_fail(controller, error);

	/* Succeeded: the removed render identity has relinquished its resource metadata. */
	return;
}

/* Reads one complete CPU span while the controller excludes native execution. */
static int
render_read(
	void *opaque,
	void *private_session,
	void *private_resource,
	uint64_t offset,
	void *data,
	uint32_t bytes)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_render_resource *resource;
	struct bcm2711_buffer *buffer;

	/* Immutable allocation bounds cover every copied byte. */
	controller = opaque;
	resource = private_resource;
	if (resource->owner != private_session)
		return EINVAL;
	buffer = resource->view->buffer;
	if (offset > buffer->bytes || bytes > buffer->bytes - offset)
		return EINVAL;
	mutex_lock(&controller->mutex);

	kern_memcpy(data, (const uint8_t *)buffer->address + offset, bytes);

	mutex_unlock(&controller->mutex);

	/* Succeeded: no temporary CPU destination remains borrowed by the renderer. */
	return 0;
}

/* Writes one complete CPU span before a later native job publishes its cache range. */
static int
render_write(
	void *opaque,
	void *private_session,
	void *private_resource,
	uint64_t offset,
	const void *data,
	uint32_t bytes)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_render_resource *resource;
	struct bcm2711_buffer *buffer;

	/* Shared CPU mutation remains bounded to this retained resource's actual bytes. */
	controller = opaque;
	resource = private_resource;
	if (resource->owner != private_session)
		return EINVAL;
	buffer = resource->view->buffer;
	if (offset > buffer->bytes || bytes > buffer->bytes - offset)
		return EINVAL;
	mutex_lock(&controller->mutex);

	kern_memcpy((uint8_t *)buffer->address + offset, data, bytes);
	bcm2711_v3d_memory_written(buffer, offset, NULL);

	mutex_unlock(&controller->mutex);

	/* Succeeded: the native worker will clean input ranges at submission. */
	return 0;
}

/* Returns a stable CPU view retained by common VM pins, without exposing GPU page entries. */
static int
render_map(
	void *opaque,
	void *private_session,
	void *private_resource,
	struct drv_gpu_mapping *mapping)
{
	struct bcm2711_render_resource *resource;
	struct bcm2711_buffer *buffer;

	/* Mapping authority belongs to this exact open and its immutable blob flags. */
	(void)opaque;
	resource = private_resource;
	if (resource->owner != private_session || !resource->mappable)
		return ENOTSUP;
	buffer = resource->view->buffer;

	/* A CPU mapping lets a process change the run without a generation step, so no snapshot trusts it again. */
	buffer->host_mapped = true;
	mapping->physical = buffer->memory.paddr;
	mapping->address = buffer->address;
	mapping->bytes = buffer->bytes;
	mapping->attributes = 0;

	/* Every user mapping preserves the allocation's immutable CPU cache policy. */
	if (buffer->uncached)
		mapping->attributes = DRV_GPU_MAPPING_UNCACHED_RAM;

	/* Succeeded: the common core pins RAM with the same cache policy through every VM mapping. */
	return 0;
}

/* Exports independent native storage without retaining its session or VA view. */
static int
render_export(
	void *opaque,
	void *private_session,
	void *private_resource,
	const struct gpu_image_descriptor *image,
	void **result)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_render_resource *resource;
	struct bcm2711_shared *shared;
	bool matches;
	int error;

	/* Only a shareable blob can create an independently owned allocation capability. */
	*result = NULL;
	controller = opaque;
	resource = private_resource;
	if (resource->owner != private_session ||
	    !resource->blob ||
	    !resource->shareable)
		return ENOTSUP;

	/* A described memory type must name the run's CPU mapping, or an importer would be handed a wrong one. */
	if (image != NULL) {
		matches = bcm2711_vulkan_memory_type_matches(resource->view->buffer, image->memory_type);
		if (!matches)
			return EINVAL;
	}
	mutex_lock(&controller->mutex);

	error = bcm2711_shared_create(resource->view->buffer, image, &shared);

	mutex_unlock(&controller->mutex);

	/* A rejected image export retains no new capability ownership. */
	if (error != 0)
		return error;
	*result = shared;

	/* Succeeded: source-session teardown cannot invalidate the exported native allocation. */
	return 0;
}

/* Consumes one exported capability after independent imports have taken their own holds. */
static void
render_release(
	void *opaque,
	void *shared)
{
	/* The common capability keeps its page vector alive until this exact release. */
	(void)opaque;
	bcm2711_shared_release(shared);

	/* Succeeded: the shared render capability has relinquished its backing reference. */
	return;
}

/* Imports native storage into a new session-specific VA and local resource identity, outside the executor's window. */
static int
render_import(
	void *opaque,
	void *private_session,
	void *shared,
	uint32_t flags,
	void **result,
	uint32_t *identifier)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_buffer *buffer;
	bool ready;
	int error;

	(void)flags;

	/* The retained common capability guarantees the borrowed allocation survives this call. */
	controller = opaque;
	buffer = bcm2711_shared_buffer(shared);
	bcm2711_render_map_lock(controller);

	error = import_buffer(controller, private_session, buffer, true, true, true, result, identifier);
	ready = render_ready(controller);

	bcm2711_render_map_unlock(controller);

	/* Failed translation publication keeps uncertain RAM in the native view owner. */
	if (error != 0) {
		if (!ready)
			bcm2711_render_fail(controller, error);
		return error;
	}

	/* Succeeded: this open owns its independent native view and resource identity. */
	return 0;
}

/* Supplies verified actual physical pages for a retained native image capability. */
static int
render_backing(
	void *opaque,
	void *shared,
	struct drv_gpu_scanout_backing *backing)
{
	int error;

	/* Allocation-only exports cannot become foreign scanout without an authoritative layout. */
	(void)opaque;
	error = bcm2711_shared_backing(shared, backing);
	if (error != 0)
		return error;

	/* Succeeded: the display can validate the real placement and acquire its own native hold. */
	return 0;
}

/* Supplies the physical pages of a retained allocation-only capability to another driver. */
static int
render_allocation_backing(
	void *opaque,
	void *shared,
	struct drv_gpu_scanout_backing *backing)
{
	int error;

	(void)opaque;

	/* Describes the pages of an allocation-only export; an image export has the scanout view instead. */
	error = bcm2711_shared_allocation_backing(shared, backing);
	if (error != 0)
		return error;

	/* Succeeded: the caller borrows the pages while it holds the capability. */
	return 0;
}

/* Identifies the independent renderer without inventing a core-owned companion ID. */
static int
render_device(
	void *opaque,
	void *private_session,
	struct gpu_device_info *info)
{
	/* Companion zero expresses no preference; the display's foreign constraints select sharing. */
	(void)opaque;
	(void)private_session;
	info->roles = GPU_DEVICE_RENDER;
	info->companion_id = 0;
	info->flags = 0;

	/* Succeeded: the common core stamps the exact identity of this independent render node. */
	return 0;
}

/* Closes this namespace's publication and cancels queued payloads without waiting. */
static int
render_stop_begin(
	void *opaque,
	void *private_session,
	int error)
{
	/* The worker joins accepted callbacks separately from uncertain native DMA storage. */
	(void)opaque;
	bcm2711_render_worker_stop(private_session, error);

	/* Succeeded: the stop handshake is armed without blocking on active native work. */
	return 0;
}

/* Observes native retirement and complete callback delivery without waiting. */
static int
render_stop_poll(
	void *opaque,
	void *private_session)
{
	int error;

	/* Pending callbacks return EAGAIN; native uncertainty returns EIO for checked global recovery. */
	(void)opaque;
	error = bcm2711_render_worker_stopped(private_session);
	if (error != 0)
		return error;

	/* Succeeded: posted callbacks and native access retired; unpublished reservations remain withdrawable. */
	return 0;
}

/* Arms resource destruction and queue cancellation before common global loss publication. */
static void
render_fault(
	void *opaque,
	int error)
{
	/* This operation never waits for the controller mutex held by an executing native worker. */
	bcm2711_render_worker_fault(opaque, error);

	/* Succeeded: new renderer admission observes the recorded fault. */
	return;
}

/* Reclaims uncertain translations only after common owners and checked native reset retire. */
static int
render_reset(
	void *opaque)
{
	struct bcm2711_render_device *controller;
	int error;

	/* The common framework serializes fresh recovery after every old external owner closes. */
	controller = opaque;
	mutex_lock(&controller->mutex);

	if (controller->sessions != 0) {
		mutex_unlock(&controller->mutex);
		return EBUSY;
	}

	/* Native reset verifies provider, all identifiers, MMU/cache and serviced IRQ admission. */
	error = bcm2711_v3d_hardware_reset(controller->space.native);
	if (error != 0) {
		mutex_unlock(&controller->mutex);
		return error;
	}

	/* Checked DMA stop retires whole prepared/native graphs and internally closed sessions before translation recovery. */
	error = bcm2711_vulkan_native_jobs_recover(controller);
	if (error != 0) {
		mutex_unlock(&controller->mutex);
		return error;
	}

	/* Cached idle uploads give up their translations so recovery sees only quarantined views. */
	error = bcm2711_native_storage_drain(&controller->space);
	if (error != 0) {
		mutex_unlock(&controller->mutex);
		return error;
	}

	/* Native translation flush must retire every quarantined VA before physical reuse. */
	error = bcm2711_v3d_memory_recover(&controller->space);
	if (error == 0) {
		/* Callback and queue ownership must also retire before native publication reopens. */
		error = bcm2711_render_worker_recovered(controller);
	}

	mutex_unlock(&controller->mutex);

	/* Failed recovery retains every remaining native allocation reservation. */
	if (error != 0)
		return error;

	/* Succeeded: a new namespace can allocate and publish native translations again. */
	return 0;
}

/* Allocates source storage and publishes its native view under one controller transaction, outside the executor's window. */
static int
allocate_resource(
	struct bcm2711_render_device *controller,
	struct bcm2711_render_session *session,
	const struct gpu_blob_create *request,
	const struct gpu_placement *placement,
	bool blob,
	void **result,
	uint32_t *identifier)
{
	struct bcm2711_buffer *buffer;
	bool mappable;
	bool shareable;
	bool ready;
	bool drained;
	int error;

	/* A complete allocation never exceeds the public resource extent or count. */
	*result = NULL;
	*identifier = 0;
	if (request->bytes > RENDER_RESOURCE_BYTES)
		return ENOTSUP;
	bcm2711_render_map_lock(controller);

	ready = session_ready(session);
	if (!ready) {
		bcm2711_render_map_unlock(controller);
		return EIO;
	}

	/* Acquires one source reference before creating the session's independent native view. */
	for (drained = false;; drained = true) {
		if (request->blob_id != 0)
			error = bcm2711_vulkan_memory_blob(session->vulkan, request, placement, &buffer);
		else
			error = bcm2711_blob_allocate(request, placement, &buffer);
		if (error != ENOMEM || drained || controller->space.snapshot_bytes + controller->space.cache_bytes == 0)
			break;

		/* Without a run for it, the idle snapshots and views give theirs back, and it is asked for once more. */
		error = bcm2711_native_storage_drain(&controller->space);
		if (error != 0)
			break;
	}
	if (error != 0) {
		/* A lazy Vulkan backing map can fail after native translation publication became uncertain. */
		ready = render_ready(controller);

		/* Says which step ran out of memory or room, while the counts are still those of the failure. */
		blob_refused(controller, session, request, "allocation", error);
		bcm2711_render_map_unlock(controller);
		if (!ready)
			bcm2711_render_fail(controller, error);
		return error;
	}

	/* The request chooses CPU mapping and export authority independently. */
	mappable = false;
	shareable = false;
	if ((request->flags & GPU_BLOB_MAPPABLE) != 0)
		mappable = true;
	if ((request->flags & GPU_BLOB_SHAREABLE) != 0)
		shareable = true;
	error = import_buffer(controller, session, buffer, blob, mappable, shareable, result, identifier);
	bcm2711_buffer_release(buffer);
	ready = render_ready(controller);

	/* A refused descriptor or view says so in the same line. */
	if (error != 0)
		blob_refused(controller, session, request, "import", error);

	bcm2711_render_map_unlock(controller);

	/* Translation uncertainty is quarantined before other sessions observe common device loss. */
	if (error != 0) {
		if (!ready)
			bcm2711_render_fail(controller, error);
		return error;
	}

	/* Succeeded: the common resource owns its complete local descriptor and native VA view. */
	return 0;
}

/* Creates one resource descriptor whose native view owns an independent allocation reference. */
static int
import_buffer(
	struct bcm2711_render_device *controller,
	struct bcm2711_render_session *session,
	struct bcm2711_buffer *buffer,
	bool blob,
	bool mappable,
	bool shareable,
	void **result,
	uint32_t *identifier)
{
	struct bcm2711_render_resource *resource;
	bool ready;
	int error;

	/* A closing, faulted or exhausted namespace cannot acquire another identity. */
	*result = NULL;
	*identifier = 0;
	ready = session_ready(session);
	if (!ready)
		return EIO;
	if (session->count >= RENDER_RESOURCE_COUNT || session->next_identifier == UINT32_MAX)
		return ENOSPC;
	resource = kern_calloc(1, sizeof(*resource));
	if (resource == NULL)
		return ENOMEM;

	/* A failed hardware flush retains its view independently of this unpublished descriptor. */
	error = bcm2711_v3d_memory_map(&controller->space, buffer, &resource->view);
	if (error != 0) {
		kern_free(resource);
		return error;
	}

	/* Publishes one complete resource after both translation caches have acknowledged it. */
	resource->owner = session;
	resource->blob = blob;
	resource->mappable = mappable;
	resource->shareable = shareable;
	session->next_identifier++;
	resource->identifier = session->next_identifier;
	resource->next = session->resources;
	session->resources = resource;
	session->count++;
	*identifier = resource->identifier;
	*result = resource;

	/* Succeeded: this retained session owns exactly one mapped resource descriptor. */
	return 0;
}

/*
 * Logs a blob allocation that ran out of memory (ENOMEM) or room (ENOSPC), at
 * most once in RENDER_REFUSAL_GAP_NS; the line says what the buffer pool held,
 * and the next one carries how many were left out.  Other errors come from the
 * caller's arguments and stay quiet.  The caller holds the controller mutex.
 */
static void
blob_refused(
	struct bcm2711_render_device *controller,
	const struct bcm2711_render_session *session,
	const struct gpu_blob_create *request,
	const char *stage,
	int error)
{
	uint64_t now;
	uint64_t kib;
	uint64_t held;
	struct bcm2711_buffer_pool_state pool;
	bool due;

	/* Only a shortage is worth a line. */
	if (error != ENOMEM && error != ENOSPC)
		return;

	/* The first line is always due; later ones wait for the time, or for the count without a counter. */
	now = bcm2711_v3d_busy_clock();
	due = false;
	if (now != 0U) {
		if (controller->blob_refused_lines == 0 || now - controller->blob_refused_ns >= RENDER_REFUSAL_GAP_NS)
			due = true;
	} else if (controller->blob_refused_lines < RENDER_REFUSAL_UNTIMED) {
		due = true;
	}

	/* A refusal that is not due only adds to the count the next line carries. */
	if (!due) {
		controller->blob_refused_hidden++;
		return;
	}

	/* The size rounded to pages, as the allocator's own line gives it. */
	kib = (request->bytes + 4095U) / 4096U * 4U;
	held = atomic_u64_load_acquire(&controller->vulkan_memory_bytes);
	bcm2711_buffer_pool_state(&pool);
	kern_logf(
		"v3d: blob refused at %s (%d): kib=%llu flags=%x resources=%u/%u memory_kib=%llu pool_kib=%llu used_kib=%llu peak_kib=%llu longest_kib=%llu (%u more not shown)\n",
		stage,
		error,
		(unsigned long long)kib,
		request->flags,
		session->count,
		RENDER_RESOURCE_COUNT,
		(unsigned long long)(held / 1024U),
		(unsigned long long)(pool.bytes / 1024U),
		(unsigned long long)(pool.used / 1024U),
		(unsigned long long)(pool.peak / 1024U),
		(unsigned long long)(pool.longest / 1024U),
		controller->blob_refused_hidden);

	/* This line has told of the ones left out. */
	controller->blob_refused_lines++;
	controller->blob_refused_ns = now;
	controller->blob_refused_hidden = 0;

	/* Succeeded: the refusal is in the log. */
	return;
}

/* Samples native admission under the IRQ owner's persistent fault guard. */
static bool
render_ready(
	struct bcm2711_render_device *controller)
{
	unsigned long enabled;
	bool ready;

	/* An asynchronous MMU/cache/job failure closes every namespace before new mappings publish. */
	enabled = spin_lock_irqsave(&controller->space.native->hardware.guard);

	ready = false;
	if (controller->space.native->hardware.ready &&
	    !controller->space.native->hardware.faulted)
		ready = true;

	spin_unlock_irqrestore(&controller->space.native->hardware.guard, enabled);

	/* Succeeded: the caller sees the current native allocation admission state. */
	return ready;
}

/* Sets how many bytes of idle upload views and texture snapshots this machine's RAM lets the renderer keep. */
static void
limit_storage(
	struct bcm2711_render_device *controller)
{
	struct kern_memstat memory;

	/* Reads how much RAM the machine has. */
	kern_memstat(&memory);

	/* Little RAM is better left to the rest of the system. */
	if ((uint64_t)memory.physical_total < RENDER_SMALL_RAM_BELOW) {
		controller->space.cache_limit = RENDER_SMALL_CACHE_BYTES;
		controller->space.snapshot_limit = RENDER_SMALL_SNAPSHOT_BYTES;
		return;
	}

	/* An ample machine keeps the full amounts. */
	controller->space.cache_limit = BCM2711_NATIVE_CACHE_BYTES;
	controller->space.snapshot_limit = BCM2711_NATIVE_SNAPSHOT_BYTES;
}

/* Binds complete allocation, mapping, sharing and checked recovery operations before publication. */
static void
bind_render(
	struct bcm2711_render_device *controller)
{
	/* Native ownership and checked recovery are assembled before complete Vulkan transport publication. */
	controller->operations.version = DRV_GPU_INTERFACE_VERSION;
	controller->operations.size = sizeof(controller->operations);
	controller->operations.capabilities = RENDER_CAPABILITIES;
	controller->operations.open = render_open;
	controller->operations.close = render_close;
	controller->operations.get_info = render_info;
	controller->operations.resource_create = render_create;
	controller->operations.resource_destroy = render_destroy;
	controller->operations.blob_create = render_blob;
	controller->operations.blob_create_placed = render_placed;
	controller->operations.resource_read = render_read;
	controller->operations.resource_write = render_write;
	controller->operations.resource_map = render_map;
	controller->operations.share = &controller->share_operations;
	controller->operations.scanout = &controller->scanout_operations;
	controller->operations.recovery = &controller->recovery_operations;

	/* Native allocation capabilities retain physical storage outside the exporting open. */
	controller->share_operations.export_resource = render_export;
	controller->share_operations.release = render_release;
	controller->share_operations.import_resource = render_import;
	controller->share_operations.get_scanout_backing = render_backing;
	controller->share_operations.get_allocation_backing = render_allocation_backing;
	controller->scanout_operations.query_device = render_device;

	/* Checked global reset follows all external owner retirement, never ordinary destruction. */
	controller->recovery_operations.stop_begin = render_stop_begin;
	controller->recovery_operations.stop_poll = render_stop_poll;
	controller->recovery_operations.fault = render_fault;
	controller->recovery_operations.reset = render_reset;

	/* The private typed runtime adds all command, capset and job callbacks as one complete contract. */
	bcm2711_render_runtime_bind(&controller->operations);

	/* Succeeded: the renderer publishes only its implemented operation groups. */
	return;
}

/* Samples this namespace's stop admission under the same guard as native fault publication. */
static bool
session_ready(
	struct bcm2711_render_session *session)
{
	struct bcm2711_v3d_hardware *hardware;
	unsigned long enabled;
	bool ready;

	/* A concurrent common stop closes publication even while another ioctl holds the mutex. */
	hardware = &session->device->space.native->hardware;
	enabled = spin_lock_irqsave(&hardware->guard);

	ready = false;
	if (hardware->ready &&
	    !hardware->faulted &&
	    !session->stopping)
		ready = true;

	spin_unlock_irqrestore(&hardware->guard, enabled);

	/* Succeeded: the caller sees both global native admission and this namespace's stop. */
	return ready;
}

/*
 * Reads the engine's telemetry for hw.gputelemetry: the time its jobs ran,
 * the clock the power start asked for, and the Vulkan memory the sessions
 * hold of the heap the device offers.
 *
 * It takes no lock: the busy time is added atomically, the clock is set
 * once before the node is published, and the memory in use is one aligned
 * word the controller mutex's holders write, so a read sees a whole value,
 * the last or the one before.
 */
static int
render_telemetry(
	void *context,
	struct gpu_telemetry_entry *entry)
{
	struct bcm2711_render_device *controller;
	struct bcm2711_v3d *engine;
	uint32_t asked_mhz;

	/* The node and its engine. */
	controller = context;
	engine = controller->space.native;
	if (engine == NULL)
		return ENODEV;

	/* The time the jobs ran, at the counter's time now. */
	entry->time_ns = bcm2711_v3d_busy_clock();
	entry->busy_ns = atomic_u64_load_acquire(&engine->hardware.busy_ns);
	entry->valid |= GPU_TELEMETRY_BUSY;

	/* The clock asked for, which is also the whole range: the driver asks for the highest rate only. */
	asked_mhz = engine->clock_asked_hz / RENDER_HZ_PER_MHZ;
	if (asked_mhz != 0U) {
		entry->req_mhz = asked_mhz;
		entry->min_mhz = asked_mhz;
		entry->max_mhz = asked_mhz;
		entry->valid |= GPU_TELEMETRY_REQ_MHZ;
		entry->valid |= GPU_TELEMETRY_RANGE_MHZ;
	}

	/* The Vulkan allocations the sessions hold, of the heap the device offers. */
	entry->objects_bytes = atomic_u64_load_acquire(&controller->vulkan_memory_bytes);
	entry->objects_limit = BCM2711_VULKAN_MEMORY_BUDGET;
	entry->valid |= GPU_TELEMETRY_OBJECTS;

	/* Succeeded: the entry holds what the node keeps. */
	return 0;
}
