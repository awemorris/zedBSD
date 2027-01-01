/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the xe driver makes the memory of a session while memory is short, on
 * the host.
 *
 * Runs resource.c over stand-ins of the page allocator, the page tables, the
 * locks and the executor.  A resource or a blob may wait for memory: it is
 * checked that the wait holds no lock, that a session stopped and a device
 * failed during it get nothing, that a refused or a cut wait is the GPU's
 * memory run out (ENOSPC), and that every failure gives the memory back and
 * leaves the address space as it was.  An object made under the session's
 * lock does not wait.
 *
 * Build and run through tests/xe-resource-wait-host-test.sh.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "session.h"
#include "vk/vk.h"

#include <uapi/errno.h>
#include <kern/klog.h>

/* The address the first run is at, and the distance between two. */
#define RUN_BASE	0x10000000U
#define RUN_STEP	0x100000U

/* The bytes each case asks for: two pages and a part of a third. */
#define ASKED_BYTES	9000U

/* What changes while a creation waits. */
enum during_wait {
	DURING_NOTHING,
	DURING_STOP,
	DURING_FAILURE
};

/* The checks made and the ones that failed. */
static unsigned checks;
static unsigned failures;

/* The one run handed out at a time: its memory, and how many were taken and given back. */
static void *run_memory;
static unsigned runs_taken;
static unsigned runs_returned;

/* The last request for a run: the time it may wait, and the locks held then. */
static uint32_t asked_wait;
static unsigned asked_locks;

/* What the next request does and answers. */
static enum during_wait during;
static int answer;

/* The locks held, the records alive, the maps made and the error of the next one. */
static unsigned locks_held;
static unsigned records;
static unsigned maps;
static int map_error;

/* The device, its session and the operations under test. */
static struct xe_device device;
static struct xe_node node;
static struct xe_graphics_ip graphics;
static struct xe_session session;
static struct drv_gpu_ops ops;

static void
expect(
	const char *what,
	uint64_t got,
	uint64_t want)
{
	checks++;
	if (got == want)
		return;
	failures++;
	printf("FAIL %s: got 0x%llx want 0x%llx\n", what, (unsigned long long)got, (unsigned long long)want);
}

void kern_logf(const char *format, ...) { (void)format; }
void kern_logf_debug(enum kern_log_class log_class, const char *format, ...) { (void)log_class; (void)format; }
void *kern_memset(void *destination, int value, size_t count) { return memset(destination, value, count); }
void *kern_memcpy(void *destination, const void *source, size_t count) { return memcpy(destination, source, count); }

void *
kern_calloc(
	size_t count,
	size_t size)
{
	records++;
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	records--;
	free(pointer);
}

void mutex_lock(struct mutex *lock) { (void)lock; locks_held++; }
void mutex_unlock(struct mutex *lock) { (void)lock; locks_held--; }

/* Hands out a run that is not zeroed, or answers the error the case asks for. */
int
kern_pmem_alloc_limited_wait(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	uint32_t wait_ms,
	struct kern_pmem *run)
{
	(void)alignment;
	(void)boundary;
	asked_wait = wait_ms;
	asked_locks = locks_held;
	expect("the highest address", max_address, (1ULL << 39) - 1U);

	/* What happens meanwhile. */
	if (during == DURING_STOP)
		session.stopping = 1U;
	if (during == DURING_FAILURE)
		device.recovery.failed = 1U;
	if (answer != 0)
		return answer;

	run_memory = malloc(size);
	memset(run_memory, 0xdb, size);
	run->paddr = RUN_BASE + (kern_physaddr_t)runs_taken * RUN_STEP;
	run->size = size;
	runs_taken++;
	return 0;
}

/* A try without a wait, for a tree that makes its objects so. */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	return kern_pmem_alloc_limited_wait(size, alignment, max_address, boundary, 0U, run);
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	(void)run;
	free(run_memory);
	run_memory = NULL;
	runs_returned++;
	return 0;
}

void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	(void)address;
	return run_memory;
}

int
drv_xe_ppgtt_map(
	struct xe_ppgtt *ppgtt,
	uint64_t gpu_address,
	uint64_t bus_address,
	uint64_t bytes,
	unsigned pat_index,
	unsigned writable)
{
	(void)ppgtt;
	(void)gpu_address;
	(void)bus_address;
	(void)bytes;
	(void)pat_index;
	(void)writable;
	expect("the map is made under the session's lock", locks_held, 1U);
	if (map_error != 0)
		return map_error;
	maps++;
	return 0;
}

/* The rest of what resource.c calls, which these cases reach only to give an object back. */
void drv_xe_ppgtt_unmap(struct xe_ppgtt *ppgtt, uint64_t gpu_address, uint64_t bytes)
{ (void)ppgtt; (void)gpu_address; (void)bytes; }
int drv_xe_rpm_get(struct xe_rpm *rpm) { (void)rpm; return 0; }
void drv_xe_rpm_put(struct xe_rpm *rpm) { (void)rpm; }
int drv_xe_tlb_invalidate_range(struct xe_gt *gt, uint32_t address_space, uint64_t start, uint64_t length)
{ (void)gt; (void)address_space; (void)start; (void)length; return 0; }
uint32_t drv_xe_submission_proofs(struct xe_gt *gt) { (void)gt; return 0U; }
void drv_xe_kept_note(struct xe_device *owner, struct xe_kept *kept, unsigned gt_index, uint32_t proof)
{ (void)owner; (void)kept; (void)gt_index; (void)proof; }
void drv_xe_keep(struct xe_device *owner, struct xe_kept *kept, void *holder, void (*give_back)(void *holder))
{ (void)owner; (void)kept; (void)holder; (void)give_back; }
bool drv_xe_native_tile4_scanout(struct xe_device *owner) { (void)owner; return false; }
bool drv_xe_outputs_tile4_scanout(struct xe_device *owner) { (void)owner; return false; }
int drv_xe_overlay_available(struct xe_device *owner) { (void)owner; return 0; }
int drv_xe_bootfb_ready(const struct xe_device *owner) { (void)owner; return 0; }
void drv_xe_vk_blob_write_combine(struct xe_vk_device *vk, struct xe_session *gpu, uint64_t blob_id, unsigned *write_combine)
{ (void)vk; (void)gpu; (void)blob_id; (void)write_combine; }
int drv_xe_vk_blob_attach(struct xe_vk_device *vk, struct xe_session *gpu, uint64_t blob_id, struct xe_user_object *object)
{ (void)vk; (void)gpu; (void)blob_id; (void)object; return 0; }
void drv_xe_vk_blob_detach(struct xe_vk_device *vk, struct xe_user_object *object) { (void)vk; (void)object; }
int drv_xe_render_describe_nv12(struct xe_vk_device *vk, struct xe_user_object *object, struct gpu_image_descriptor *image)
{ (void)vk; (void)object; (void)image; return EINVAL; }

/* Starts a case with a session that works. */
static void
start(void)
{
	memset(&session, 0, sizeof(session));
	session.device = &device;
	session.identifier = 1U;
	session.next_low = XE_SESSION_LOW_FIRST;
	session.next_high = XE_SESSION_HIGH_FIRST;
	session.next_slot = 1U;
	device.recovery.failed = 0U;
	during = DURING_NOTHING;
	answer = 0;
	map_error = 0;
	asked_wait = 0U;
	asked_locks = 99U;
}

/* Asks for a resource, or for a blob, and reports the error. */
static int
create(
	int blob,
	void **object)
{
	struct gpu_resource_create resource;
	struct gpu_blob_create request;
	uint32_t identity;
	int error;

	*object = NULL;
	if (blob) {
		memset(&request, 0, sizeof(request));
		request.bytes = ASKED_BYTES;
		request.flags = GPU_BLOB_MAPPABLE;
		request.handle = 5U;
		error = ops.blob_create(&device, &session, &request, object, &identity);
		return error;
	}

	memset(&resource, 0, sizeof(resource));
	resource.bytes = ASKED_BYTES;
	resource.usage = GPU_RESOURCE_USAGE_STORAGE;
	resource.handle = 5U;
	error = ops.resource_create(&device, &session, &resource, object);
	return error;
}

/* A creation that succeeds: it may wait, without a lock, and its memory is zeroed. */
static void
check_made(
	int blob)
{
	struct xe_user_object *object;
	const uint8_t *bytes;
	void *created;
	size_t index;
	unsigned dirty;
	int error;

	start();
	error = create(blob, &created);
	expect("the creation succeeds", (uint64_t)error, 0U);
	if (error != 0)
		return;
	object = created;
	expect("it may wait for memory", asked_wait != 0U, 1U);
	expect("it holds no lock then", asked_locks, 0U);
	expect("the session has the object", session.objects == object, 1U);
	expect("its handle", object->handle, 5U);
	expect("its session", object->session == &session, 1U);
	expect("its address", object->gpu_address, XE_SESSION_HIGH_FIRST);
	expect("its bytes", object->bytes, 12288U);

	dirty = 0U;
	bytes = object->address;
	for (index = 0U; index < object->bytes; index++)
		dirty += bytes[index] != 0U;
	expect("its memory is zeroed", dirty, 0U);

	ops.resource_destroy(&device, &session, created);
	expect("the session is empty again", session.objects == NULL, 1U);
}

/* A creation that fails leaves nothing. */
static void
check_failed(
	int blob,
	enum during_wait what,
	int wait_answer,
	int refuse_map,
	int want)
{
	void *created;
	unsigned maps_before;
	int error;

	start();
	during = what;
	answer = wait_answer;
	map_error = refuse_map;
	maps_before = maps;
	error = create(blob, &created);
	expect("the creation's error", (uint64_t)error, (uint64_t)want);
	expect("no object is reported", created == NULL, 1U);
	expect("the session has no object", session.objects == NULL, 1U);
	expect("nothing is mapped", maps, maps_before);
	expect("the next address stays", session.next_high, XE_SESSION_HIGH_FIRST);
	expect("the next number stays", session.next_slot, 1U);
	expect("no lock is left", locks_held, 0U);
	expect("every run is given back", runs_returned, runs_taken);
	expect("every record is given back", records, 0U);
}

/* An object made under the session's lock takes what is there, and is refused without a wait. */
static void
check_locked(void)
{
	struct xe_user_object *object;
	int error;

	start();
	mutex_lock(&session.lock);
	error = drv_xe_user_object_create(&session, ASKED_BYTES, 1U, 0U, &object);
	mutex_unlock(&session.lock);
	expect("the object is made", (uint64_t)error, 0U);
	expect("it does not wait", asked_wait, 0U);
	if (error == 0) {
		expect("it is below 4 GiB", object->gpu_address, XE_SESSION_LOW_FIRST);
		ops.resource_destroy(&device, &session, object);
	}

	start();
	answer = ENOMEM;
	mutex_lock(&session.lock);
	error = drv_xe_user_object_create(&session, ASKED_BYTES, 1U, 0U, &object);
	mutex_unlock(&session.lock);
	expect("without memory it is refused", (uint64_t)error, ENOSPC);
	expect("no object is reported", object == NULL, 1U);
}

/* Runs the cases for a resource and for a blob. */
int
main(void)
{
	int blob;

	graphics.pat_user_cached = 1U;
	device.gts[XE_GT_PRIMARY].graphics = &graphics;
	device.memory.dma_bits = 39U;
	device.node = &node;
	drv_xe_resource_bind_ops(&ops);

	for (blob = 0; blob < 2; blob++) {
		check_made(blob);
		check_failed(blob, DURING_STOP, 0, 0, ENODEV);
		check_failed(blob, DURING_FAILURE, 0, 0, ENODEV);
		check_failed(blob, DURING_NOTHING, ENOMEM, 0, ENOSPC);
		check_failed(blob, DURING_NOTHING, EINTR, 0, ENOSPC);
		check_failed(blob, DURING_NOTHING, EIO, 0, EIO);
		check_failed(blob, DURING_NOTHING, 0, ENOMEM, ENOMEM);
	}
	check_locked();

	expect("every run is given back in the end", runs_returned, runs_taken);
	expect("every record is given back in the end", records, 0U);
	printf("%u checks, %u failures\n", checks, failures);
	return failures != 0U;
}
