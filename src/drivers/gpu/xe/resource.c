/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A session's memory (see session.h): storage resources, blobs and their
 * mappings.
 *
 * Every object is one physically contiguous run of system memory below
 * the highest address the GPU's DMA reaches, zeroed, seen by the CPU
 * through the direct map and by the GPU through the session's page tables
 * with the cached coherent page attribute, so neither side flushes for
 * the other.  The exception is a blob of the Vulkan memory type the CPU
 * sees uncached: the GPU does not snoop the CPU's caches for it, the
 * program maps it uncached, and the kernel's own copies through the
 * direct map write back and drop their cached lines.  The bus address the
 * GPU is given is the run's physical address: the node is published only
 * on a bus that maps memory one to one (node.c).
 *
 * The run of a resource or a blob is allocated, which may wait for memory,
 * without the session's lock; only its mapping is made under it.
 *
 * A blob that names a Vulkan memory allocation is that allocation's
 * storage (vk/vk.h): the executor says the allocation's memory type
 * before the blob is made and learns the blob once it is.
 *
 * Destroy unmaps the object, has each GT that may hold the session's
 * translations of it drop them, and only then gives the memory back; a GT
 * that does not confirm that has the memory wait for its reset, since the
 * GPU could still reach it.
 *
 * Sharing is between the opens of this node only, as with i915: an export
 * is one more holder of the blob's pages, and an import is an alias, an
 * object of the importing session mapped at its own address with the
 * owner's page attribute, that holds the owner's pages and frees only
 * itself.  The pages go back when the last holder (the owner until its
 * destroy, an export until its release, an alias until its destroy) lets
 * go, and once every GT that did not drop a holder's translations of them
 * was reset.
 *
 * The first export of a blob with an image's description records it with
 * the owner's pages, and every later export of them must give the same
 * one: an alias and its owner hold one image, which a display presenting
 * either lays out as recorded.  Besides linear rows the node names Intel's
 * Tile4 for the RGB images it draws to, samples, shares and its displays
 * scan out (image-layout.h).
 */

#include "session.h"
#include "display/bootfb.h"
#include "display/native.h"
#include "display/outputs.h"
#include "display/overlay.h"
#include "vk/vk.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* The bytes of one CPU cache line. */
#define XE_CPU_LINE_BYTES	64U

/* How long the creation of a resource waits for memory, in milliseconds, before it fails. */
#define XE_RESOURCE_WAIT_MS	1000U

static int xe_resource_create(void *opaque, void *private_session, const struct gpu_resource_create *request, void **result);
static int xe_resource_make(struct xe_session *session, uint64_t bytes, unsigned write_combine, uint64_t handle, struct xe_user_object **result);
static int xe_object_make(struct xe_device *device, uint64_t bytes, unsigned write_combine, uint32_t wait_ms, struct xe_user_object **result);
static int xe_object_map(struct xe_session *session, struct xe_user_object *object, unsigned low);
static void xe_object_discard(struct xe_user_object *object);
static void xe_resource_destroy(void *opaque, void *private_session, void *private_object);
static int xe_resource_read(void *opaque, void *private_session, void *private_object, uint64_t offset, void *buffer, uint32_t bytes);
static int xe_resource_write(void *opaque, void *private_session, void *private_object, uint64_t offset, const void *buffer, uint32_t bytes);
static int xe_blob_create(void *opaque, void *private_session, const struct gpu_blob_create *request, void **result, uint32_t *resource_id);
static int xe_resource_map(void *opaque, void *private_session, void *private_object, struct drv_gpu_mapping *mapping);
static int xe_object_range(const struct xe_user_object *object, uint64_t offset, uint32_t bytes);
static void xe_object_unlink(struct xe_user_object *object);
static int xe_share_export(void *opaque, void *private_session, void *private_object, const struct gpu_image_descriptor *image, void **result);
static void xe_share_release(void *opaque, void *shared);
static int xe_share_import(void *opaque, void *private_session, void *shared, uint32_t flags, void **result, uint32_t *resource_id);
static void xe_object_hold(struct xe_user_object *owner);
static void xe_object_let_go(struct xe_user_object *owner);
static void xe_object_drop_translations(struct xe_user_object *object, struct xe_user_object *owner);
static void xe_object_give_back(void *holder);
static int xe_image_same(const struct gpu_image_descriptor *kept, const struct gpu_image_descriptor *image);
static int xe_image_layout(void *opaque, const struct gpu_image_descriptor *image, uint64_t *bytes);
static int xe_image_layouts(void *opaque, void *private_session, struct gpu_image_layouts *request);
static int xe_share_describe(void *opaque, void *private_session, void *private_object, struct gpu_image_descriptor *image);

/*
 * The sharing operations of the node.  Its display copies every frame,
 * so it lends no scanout backing to another device.  An export without an
 * image shares the allocation as it is (GPU_CAP_ALLOCATION_SHARE is offered):
 * the pages are held and no description is recorded.
 */
static const struct drv_gpu_share_ops xe_share_ops = {
	xe_share_export,
	xe_share_release,
	xe_share_import,
	NULL,
	NULL
};

/*
 * The image layouts of the node besides linear rows: Tile4 for the RGB
 * images it shares and its display scans out, and for the decoder's NV12
 * pictures.  An exported NV12 picture that names no layout is described by
 * the picture the executor bound to the allocation.
 */
const struct drv_gpu_layout_ops drv_xe_layout_ops = {
	xe_image_layout,
	xe_image_layouts,
	xe_share_describe
};

/*
 * Binds the resource, blob and mapping operations into the node's table.
 */
void
drv_xe_resource_bind_ops(
	struct drv_gpu_ops *ops)
{
	/* Storage and its CPU copies. */
	ops->resource_create = xe_resource_create;
	ops->resource_destroy = xe_resource_destroy;
	ops->resource_read = xe_resource_read;
	ops->resource_write = xe_resource_write;

	/* Blobs and their CPU mappings. */
	ops->blob_create = xe_blob_create;
	ops->resource_map = xe_resource_map;

	/* Sharing between the opens of the node. */
	ops->share = &xe_share_ops;
}

/*
 * Makes an object of a session's memory, zeroed and mapped into its
 * address space.  The caller holds the session's lock, so nothing waits
 * for memory.
 */
int
drv_xe_user_object_create(
	struct xe_session *session,
	uint64_t bytes,
	unsigned low,
	unsigned write_combine,
	struct xe_user_object **result)
{
	struct xe_user_object *object;
	int error;

	*result = NULL;

	/* Makes the object with one try for its memory. */
	error = xe_object_make(session->device, bytes, write_combine, 0U, &object);
	if (error != 0)
		return error;

	/* Maps it into its part of the address space. */
	error = xe_object_map(session, object, low);
	if (error != 0) {
		xe_object_discard(object);
		return error;
	}

	*result = object;

	/* Succeeded: the session owns zeroed memory the GPU can address. */
	return 0;
}

/*
 * Makes a zeroed object that no session has yet: the GPU cannot reach it.
 * With a wait_ms that is not zero it waits up to so many milliseconds for
 * memory, and the caller holds no lock.  Returns 0, EINVAL, ENOMEM without
 * a record, ENOSPC without a run of pages the GPU reaches, or EFAULT.
 */
static int
xe_object_make(
	struct xe_device *device,
	uint64_t bytes,
	unsigned write_combine,
	uint32_t wait_ms,
	struct xe_user_object **result)
{
	struct xe_user_object *object;
	uint64_t rounded;
	uint64_t limit;
	int error;

	*result = NULL;

	/* Whole pages, no more than the largest object. */
	if (bytes == 0U || bytes > XE_MAX_RESOURCE_BYTES)
		return EINVAL;
	rounded = (bytes + XE_PAGE_BYTES - 1U) & ~((uint64_t)XE_PAGE_BYTES - 1U);

	object = kern_calloc(1U, sizeof(*object));
	if (object == NULL)
		return ENOMEM;

	/* The highest address the GPU's address bits reach. */
	limit = ~(uint64_t)0;
	if (device->memory.dma_bits < 64U)
		limit = (((uint64_t)1) << device->memory.dma_bits) - 1U;

	/*
	 * A run it reaches.  None left, and a wait that a signal cut, are the
	 * GPU's memory run out: a program takes any other error for a lost
	 * device.
	 */
	error = kern_pmem_alloc_limited_wait((size_t)rounded, XE_PAGE_BYTES, limit, 0U, wait_ms, &object->run);
	if (error == ENOMEM || error == EINTR)
		error = ENOSPC;
	if (error != 0) {
		kern_free(object);
		return error;
	}

	/* The CPU's view, from the direct map; zeroed, so no earlier owner's data shows. */
	object->address = kern_pmem_to_kernel(object->run.paddr);
	if (object->address == NULL) {
		xe_object_discard(object);
		return EFAULT;
	}

	kern_memset(object->address, 0, (size_t)rounded);
	object->device = device;
	object->bytes = rounded;
	object->holders = 1U;
	object->pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_user_cached;

	/* Memory the GPU does not snoop holds the zeros in memory, not in the CPU's caches. */
	if (write_combine != 0U) {
		object->write_combine = 1U;
		object->pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_user_uncached;
		drv_xe_cpu_flush(object->address, (size_t)rounded);
	}

	*result = object;

	/* Succeeded: the caller owns zeroed memory, not mapped for the GPU. */
	return 0;
}

/*
 * Maps an object xe_object_make() made into a session's address space,
 * below 4 GiB when low is nonzero, and enters it in the session's memory.
 * The caller holds the session's lock, and keeps the object on an error.
 */
static int
xe_object_map(
	struct xe_session *session,
	struct xe_user_object *object,
	unsigned low)
{
	uint64_t *next;
	uint64_t start;
	uint64_t end;
	int error;

	/* The part of the address space the object goes in, from its next 64 KiB boundary, which must have room. */
	next = &session->next_high;
	end = XE_SESSION_HIGH_END;
	if (low != 0U) {
		next = &session->next_low;
		end = XE_SESSION_LOW_END;
	}
	start = (*next + XE_SESSION_OBJECT_ALIGN - 1U) & ~(XE_SESSION_OBJECT_ALIGN - 1U);
	if (start > end || object->bytes > end - start)
		return ENOSPC;

	/* The GPU's view, at the next boundary of its part. */
	error = drv_xe_ppgtt_map(&session->ppgtt, start, (uint64_t)object->run.paddr, object->bytes, object->pat_index, 1U);
	if (error != 0)
		return error;

	object->gpu_address = start;
	object->mapped = 1U;
	*next = start + object->bytes;

	/* Numbers the object and links it into the session's memory. */
	object->session = session;
	object->slot = session->next_slot;
	session->next_slot++;
	object->next = session->objects;
	session->objects = object;

	/* The session pays for what it made; an alias does not come here. */
	drv_gpu_account_system(session->ppgtt.account, object->bytes, 1);

	/* Succeeded: the GPU can address the object. */
	return 0;
}

/*
 * Frees an object that no session's address space ever had: the GPU was
 * never given its address, so the memory goes back at once.
 */
static void
xe_object_discard(
	struct xe_user_object *object)
{
	(void)kern_pmem_free(&object->run);
	kern_free(object);
}

/*
 * Unmaps an object, drops the GPU's translations of it and lets go of its
 * pages.
 */
void
drv_xe_user_object_destroy(
	struct xe_user_object *object)
{
	struct xe_user_object *owner;

	/* The object whose pages these are: an alias's owner, or the object itself. */
	owner = object;
	if (object->alias_of != NULL)
		owner = object->alias_of;

	/* The object leaves the session's memory whatever becomes of its pages. */
	xe_object_unlink(object);

	/* The GPU stops seeing it; a GT that may still do is noted on the pages' owner. */
	if (object->mapped != 0U)
		xe_object_drop_translations(object, owner);

	/* An alias is freed now; it held the owner's pages, which it lets go of. */
	if (owner != object)
		kern_free(object);

	/* Lets go of the pages: the last holder gives them back. */
	xe_object_let_go(owner);
}

/* Allocates a storage resource in the session's memory. */
static int
xe_resource_create(
	void *opaque,
	void *private_session,
	const struct gpu_resource_create *request,
	void **result)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_user_object *object;
	int error;

	device = opaque;
	session = private_session;
	*result = NULL;

	/* Only plain storage exists. */
	if (request->usage != GPU_RESOURCE_USAGE_STORAGE)
		return EINVAL;

	/* A failed device or a stopping session adds nothing the GPU could see. */
	if (device->recovery.failed != 0U || session->stopping != 0U)
		return ENODEV;

	error = xe_resource_make(session, request->bytes, 0U, request->handle, &object);
	if (error != 0)
		return error;

	*result = object;

	/* Succeeded: the framework tracks the resource until its destroy. */
	return 0;
}

/*
 * Makes the object of a resource or a blob in the session's memory.
 *
 * The allocation may wait for memory, so it is made without the session's
 * lock.  The session itself stays, since the framework closes it only after
 * the request that made this call.  What may have changed is looked at
 * again under the lock, and the object, which nothing else knows yet, is
 * then freed.
 */
static int
xe_resource_make(
	struct xe_session *session,
	uint64_t bytes,
	unsigned write_combine,
	uint64_t handle,
	struct xe_user_object **result)
{
	struct xe_user_object *object;
	int error;

	*result = NULL;

	/* Allocates the zeroed memory. */
	error = xe_object_make(session->device, bytes, write_combine, XE_RESOURCE_WAIT_MS, &object);
	if (error != 0)
		return error;

	/* Maps it, unless the device failed or the session was stopped since. */
	mutex_lock(&session->lock);

	error = ENODEV;
	if (session->device->recovery.failed == 0U && session->stopping == 0U)
		error = xe_object_map(session, object, 0U);
	if (error == 0)
		object->handle = handle;

	mutex_unlock(&session->lock);

	/* An object that was not mapped goes back. */
	if (error != 0) {
		xe_object_discard(object);
		return error;
	}

	*result = object;

	/* Succeeded: the session owns zeroed memory the GPU can address. */
	return 0;
}

/* Gives a storage resource or a blob back. */
static void
xe_resource_destroy(
	void *opaque,
	void *private_session,
	void *private_object)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_user_object *object;
	int error;

	device = opaque;
	session = private_session;
	object = private_object;

	/* The framework destroys only what it created. */
	if (object == NULL)
		return;

	/*
	 * The GPU's translations of the object are dropped through the GuC,
	 * so the device is awake until the destroy is through.  A device that
	 * cannot wake destroys it all the same; pages whose translations no GT
	 * dropped wait for a reset.
	 */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0) {
		kern_logf("xe: session %u: a resource is destroyed on a device that could not be woken: %d\n",
		    session->identifier,
		    error);
	}

	/* An allocation whose storage the blob was has none from here on. */
	if (session->device->node->vk != NULL)
		drv_xe_vk_blob_detach(session->device->node->vk, object);

	mutex_lock(&session->lock);
	drv_xe_user_object_destroy(object);
	mutex_unlock(&session->lock);

	/* A user taken is given back. */
	if (error == 0)
		drv_xe_rpm_put(&device->rpm);
}

/* Copies bytes out of an object. */
static int
xe_resource_read(
	void *opaque,
	void *private_session,
	void *private_object,
	uint64_t offset,
	void *buffer,
	uint32_t bytes)
{
	struct xe_session *session;
	struct xe_user_object *object;
	int error;

	UNUSED_PARAMETER(opaque);

	session = private_session;
	object = private_object;

	/* The range must lie inside the object. */
	error = xe_object_range(object, offset, bytes);
	if (error != 0)
		return error;

	/*
	 * The memory is coherent with the GPU, so a plain copy sees what it
	 * wrote; memory it does not snoop is read past the CPU's caches.
	 */
	mutex_lock(&session->lock);

	if (object->write_combine != 0U)
		drv_xe_cpu_flush((const uint8_t *)object->address + offset, bytes);
	kern_memcpy(buffer, (const uint8_t *)object->address + offset, bytes);

	mutex_unlock(&session->lock);

	/* Succeeded. */
	return 0;
}

/* Copies bytes into an object. */
static int
xe_resource_write(
	void *opaque,
	void *private_session,
	void *private_object,
	uint64_t offset,
	const void *buffer,
	uint32_t bytes)
{
	struct xe_session *session;
	struct xe_user_object *object;
	int error;

	UNUSED_PARAMETER(opaque);

	session = private_session;
	object = private_object;

	/* The range must lie inside the object. */
	error = xe_object_range(object, offset, bytes);
	if (error != 0)
		return error;

	/*
	 * The GPU snoops the CPU's caches, so the next job sees the bytes;
	 * memory it does not snoop has them written back.
	 */
	mutex_lock(&session->lock);

	kern_memcpy((uint8_t *)object->address + offset, buffer, bytes);
	if (object->write_combine != 0U)
		drv_xe_cpu_flush((const uint8_t *)object->address + offset, bytes);

	mutex_unlock(&session->lock);

	/* Succeeded. */
	return 0;
}

/* Allocates a mappable blob in the session's memory. */
static int
xe_blob_create(
	void *opaque,
	void *private_session,
	const struct gpu_blob_create *request,
	void **result,
	uint32_t *resource_id)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_user_object *object;
	struct xe_vk_device *vk;
	unsigned write_combine;
	int error;

	device = opaque;
	session = private_session;
	vk = device->node->vk;
	*result = NULL;
	*resource_id = 0U;

	/*
	 * Mappable or shareable memory; the processor reaches every blob, so
	 * any of them maps.  A cross-device blob is accepted with the others:
	 * the node takes no import from another device, and the framework
	 * refuses one into it.
	 */
	if (request->flags == 0U)
		return EOPNOTSUPP;
	if ((request->flags & ~(GPU_BLOB_MAPPABLE | GPU_BLOB_SHAREABLE | GPU_BLOB_CROSS_DEVICE)) != 0U)
		return EOPNOTSUPP;

	/* A failed device or a stopping session adds nothing the GPU could see. */
	if (device->recovery.failed != 0U || session->stopping != 0U)
		return ENODEV;

	/* A blob for a Vulkan allocation is mapped as the allocation's memory type says. */
	write_combine = 0U;
	if (request->blob_id != 0U && vk != NULL)
		drv_xe_vk_blob_write_combine(vk, session, request->blob_id, &write_combine);

	error = xe_resource_make(session, request->bytes, write_combine, request->handle, &object);
	if (error != 0)
		return error;

	/*
	 * A blob that names a Vulkan memory allocation becomes its storage.
	 * A blob_id no allocation of the session has leaves the blob standing
	 * alone, which libvulkan does not do; it is logged.
	 */
	if (request->blob_id != 0U && vk != NULL) {
		error = drv_xe_vk_blob_attach(vk, session, request->blob_id, object);
		if (error != 0) {
			kern_logf("xe: session %u: blob %llu is not the storage of any allocation (error %d)\n",
			    session->identifier,
			    (unsigned long long)request->blob_id,
			    error);
		}
	}

	*result = object;
	*resource_id = object->slot;

	/* Succeeded: the framework tracks the blob until its destroy. */
	return 0;
}

/* Describes a blob's pages for the program's mapping. */
static int
xe_resource_map(
	void *opaque,
	void *private_session,
	void *private_object,
	struct drv_gpu_mapping *mapping)
{
	struct xe_user_object *object;

	UNUSED_PARAMETER(opaque);
	UNUSED_PARAMETER(private_session);

	object = private_object;

	/*
	 * Managed RAM the program sees cached, as the kernel does, or
	 * uncached when the GPU does not snoop it.
	 */
	kern_memset(mapping, 0, sizeof(*mapping));
	mapping->physical = (uint64_t)object->run.paddr;
	mapping->address = object->address;
	mapping->bytes = object->bytes;
	mapping->attributes = 0U;
	if (object->write_combine != 0U)
		mapping->attributes = DRV_GPU_MAPPING_UNCACHED_RAM;

	/* Succeeded. */
	return 0;
}

/*
 * Exports a blob to the other opens of the node: one more holder of its
 * pages, which outlive the blob's destroy until the export is released.
 * An alias exports its owner's pages.  An image's description (the core
 * checked it) is recorded with the pages the first time and must be the
 * same every later time; EINVAL otherwise.
 */
static int
xe_share_export(
	void *opaque,
	void *private_session,
	void *private_object,
	const struct gpu_image_descriptor *image,
	void **result)
{
	struct xe_device *device;
	struct xe_user_object *object;
	struct xe_user_object *owner;
	int same;

	UNUSED_PARAMETER(private_session);

	device = opaque;

	/* The pages' owner: the object, or the owner of the alias it is. */
	object = private_object;
	owner = object;
	if (object->alias_of != NULL)
		owner = object->alias_of;

	/* The image the pages hold: recorded the first time, the same every later time, under the node's lock. */
	if (image != NULL) {
		mutex_lock(&device->node->lock);

		same = 1;
		if (owner->described != 0U)
			same = xe_image_same(&owner->image, image);
		if (!same) {
			mutex_unlock(&device->node->lock);
			return EINVAL;
		}
		if (owner->described == 0U) {
			owner->image = *image;
			__atomic_store_n(&owner->described, 1U, __ATOMIC_RELEASE);
		}

		mutex_unlock(&device->node->lock);
	}

	/* The export holds the owner's pages until its release. */
	xe_object_hold(owner);

	*result = owner;

	/* Succeeded: the framework holds the export until it releases it. */
	return 0;
}

/* Releases one export of a blob's pages. */
static void
xe_share_release(
	void *opaque,
	void *shared)
{
	UNUSED_PARAMETER(opaque);

	/* Lets go of the pages: the last holder gives them back. */
	xe_object_let_go(shared);
}

/*
 * Imports an export into a session as an alias: an object of the session
 * mapped at its own address with the owner's page attribute, holding the
 * owner's pages.  A scanout import (GPU_IMPORT_SCANOUT) is the same alias
 * on a node with a display, which copies any frame it is given; a node
 * without one refuses it with ENOTSUP, and the program copies instead.
 */
static int
xe_share_import(
	void *opaque,
	void *private_session,
	void *shared,
	uint32_t flags,
	void **result,
	uint32_t *resource_id)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_user_object *owner;
	struct xe_user_object *alias;
	uint64_t start;
	int display;
	int error;

	/* A failed import stays invisible to the framework's resource table. */
	device = opaque;
	session = private_session;
	owner = shared;
	*result = NULL;
	*resource_id = 0U;

	/* Without a display of the node's own nothing scans the import out. */
	display = drv_xe_bootfb_ready(device);
	if ((flags & GPU_IMPORT_SCANOUT) != 0U && !display)
		return ENOTSUP;

	/* A failed device or a stopping session adds nothing the GPU could see. */
	if (device->recovery.failed != 0U || session->stopping != 0U)
		return ENODEV;

	alias = kern_calloc(1U, sizeof(*alias));
	if (alias == NULL)
		return ENOMEM;

	/* The alias's pages and their attributes are the owner's, which no one changes after its creation. */
	alias->session = session;
	alias->device = device;
	alias->run = owner->run;
	alias->address = owner->address;
	alias->bytes = owner->bytes;
	alias->pat_index = owner->pat_index;
	alias->write_combine = owner->write_combine;
	alias->alias_of = owner;

	/* Maps the pages at the next 64 KiB boundary of the session's program part, under its lock. */
	mutex_lock(&session->lock);

	start = (session->next_high + XE_SESSION_OBJECT_ALIGN - 1U) & ~(XE_SESSION_OBJECT_ALIGN - 1U);
	error = ENOSPC;
	if (start <= XE_SESSION_HIGH_END && alias->bytes <= XE_SESSION_HIGH_END - start)
		error = drv_xe_ppgtt_map(&session->ppgtt, start, (uint64_t)alias->run.paddr, alias->bytes, alias->pat_index, 1U);
	if (error != 0) {
		mutex_unlock(&session->lock);
		kern_logf("xe: session %u: import of %llu bytes refused (error %d)\n",
		    session->identifier,
		    (unsigned long long)alias->bytes,
		    error);
		kern_free(alias);
		return error;
	}

	alias->gpu_address = start;
	alias->mapped = 1U;
	session->next_high = start + alias->bytes;

	/* The alias holds the owner's pages until its destroy. */
	xe_object_hold(owner);

	/* Numbers the alias and links it into the session's memory. */
	alias->slot = session->next_slot;
	session->next_slot++;
	alias->next = session->objects;
	session->objects = alias;

	mutex_unlock(&session->lock);

	*result = alias;
	*resource_id = alias->slot;

	/* Succeeded: the session reaches the shared pages through the alias. */
	return 0;
}

/*
 * Adds a holder of the pages an object stores: the object's own, or its
 * owner's when it is an alias.  Reports the owner.
 */
struct xe_user_object *
drv_xe_user_object_hold(
	struct xe_user_object *object)
{
	struct xe_user_object *owner;

	/* The pages' owner: the object, or the owner of the alias it is. */
	owner = object;
	if (object->alias_of != NULL)
		owner = object->alias_of;

	/* One more holder of the owner's pages. */
	xe_object_hold(owner);

	/* Succeeded: the pages stay until the let-go. */
	return owner;
}

/*
 * Lets one holder of an owner's pages go; the last gives them back.
 */
void
drv_xe_user_object_let_go(
	struct xe_user_object *owner)
{
	/* One holder fewer. */
	xe_object_let_go(owner);
}

/*
 * Adds a holder of an owner's pages.  The caller is a holder already (the
 * owner before its destroy, or an export the framework keeps), so the
 * count is above zero.
 */
static void
xe_object_hold(
	struct xe_user_object *owner)
{
	/* One more holder; the count never rises from zero. */
	(void)__atomic_add_fetch(&owner->holders, 1U, __ATOMIC_RELAXED);
}

/*
 * Lets one holder of an owner's pages go.  The last gives the pages back,
 * or, when a GT may still reach them, leaves them to that GT's reset.
 */
static void
xe_object_let_go(
	struct xe_user_object *owner)
{
	uint32_t remaining;

	/* One holder fewer; the stores of every holder before its let-go are seen by the last. */
	remaining = __atomic_sub_fetch(&owner->holders, 1U, __ATOMIC_ACQ_REL);
	if (remaining != 0U)
		return;

	/* A GT a holder noted keeps the pages until it was reset. */
	if (owner->kept.gts != 0U) {
		drv_xe_keep(owner->device, &owner->kept, owner, xe_object_give_back);
		return;
	}

	xe_object_give_back(owner);
}

/*
 * Lays out a frame a display presents from an object (see session.h).
 */
int
drv_xe_frame_layout(
	const struct xe_user_object *frame,
	const struct gpu_display_present *request,
	struct xe_frame_layout *layout)
{
	const struct xe_user_object *owner;
	const struct gpu_image_descriptor *image;
	uint32_t described;

	/* The pages' owner holds the image recorded at their export. */
	owner = frame;
	if (frame->alias_of != NULL)
		owner = frame->alias_of;
	described = __atomic_load_n(&owner->described, __ATOMIC_ACQUIRE);

	/* Linear rows as the presentation says, unless the record names Tile4. */
	layout->offset = request->offset;
	layout->stride = request->stride;
	layout->width = request->width;
	layout->height = request->height;
	layout->format = request->format;
	layout->tile4 = 0;
	if (described == 0U || owner->image.tiling != GPU_IMAGE_INTEL_TILE_4)
		return 0;

	/* A Tile4 image is presented where it was recorded, in its format, within its extent. */
	image = &owner->image;
	if (request->offset != image->offset ||
	    request->stride != image->stride ||
	    request->format != image->format ||
	    request->width > image->width ||
	    request->height > image->height)
		return EINVAL;

	/* Succeeded: the frame is the recorded image's top-left part, in Tile4. */
	layout->tile4 = 1;
	return 0;
}

/*
 * Tells whether a description names the image recorded: every field a
 * reader lays the image out by.
 */
static int
xe_image_same(
	const struct gpu_image_descriptor *kept,
	const struct gpu_image_descriptor *image)
{
	/* The extent and the format. */
	if (kept->width != image->width || kept->height != image->height || kept->format != image->format)
		return 0;

	/* Where the rows lie. */
	if (kept->stride != image->stride || kept->offset != image->offset)
		return 0;

	/* The layout and its variant. */
	if (kept->tiling != image->tiling || kept->layout_parameter != image->layout_parameter)
		return 0;

	/* Succeeded: the same image. */
	return 1;
}

/*
 * Checks a description of an image in a layout other than linear rows
 * and reports the bytes it takes from its offset: Tile4 for 32-bit RGB and
 * for the decoder's NV12 pictures (image-layout.h); EOPNOTSUPP for
 * anything else.  Touches no hardware and takes no lock.
 */
static int
xe_image_layout(
	void *opaque,
	const struct gpu_image_descriptor *image,
	uint64_t *bytes)
{
	int error;

	UNUSED_PARAMETER(opaque);

	/* The bytes of Tile4's whole rows of tiles: an NV12 picture's two halves, or an RGB image's rows. */
	if (image->format == GPU_PIXEL_NV12)
		error = xe_image_nv12_tile4_bytes(image, bytes);
	else
		error = xe_image_tile4_bytes(image, bytes);
	if (error != 0)
		return error;

	/* Succeeded: the image's bytes. */
	return 0;
}

/*
 * Answers the layouts of an image: Tile4 first for drawing, sampling,
 * sharing and the display's scanout while both displays' watermarks hold
 * for Tile4 (a frame the display cannot scan out is copied to linear rows,
 * slowly), then linear rows; NV12 in Tile4 then linear rows, sampled and
 * shared, and shown by the panel while it offers its overlay plane.
 */
static int
xe_image_layouts(
	void *opaque,
	void *private_session,
	struct gpu_image_layouts *request)
{
	struct xe_device *device;
	int tile4;
	int overlay;

	UNUSED_PARAMETER(private_session);

	device = opaque;

	/* Whether both displays (the panel and an external output) scan Tile4 frames out where they lie: the watermarks hold for either layout. */
	tile4 = drv_xe_native_tile4_scanout(device) && drv_xe_outputs_tile4_scanout(device);

	/* Whether the panel offers its overlay plane, asked only for NV12 because it takes the overlay's lock. */
	overlay = 0;
	if (request->format == GPU_PIXEL_NV12)
		overlay = drv_xe_overlay_available(device);

	/* Succeeded: the node's layouts, fastest first. */
	xe_image_layouts_answer(device->node->ops.capabilities, tile4, overlay, request);
	return 0;
}

/*
 * Describes an exported NV12 picture by the picture the executor bound to
 * the object's allocation: its layout (Tile4 for an optimal picture,
 * linear rows for a linear one), pitch, offset and CbCr offset.  ENOENT
 * without such a picture or an executor, EINVAL when it is not the one
 * described.
 */
static int
xe_share_describe(
	void *opaque,
	void *private_session,
	void *private_object,
	struct gpu_image_descriptor *image)
{
	struct xe_device *device;
	int error;

	UNUSED_PARAMETER(private_session);

	/* The executor knows the pictures bound to the object's allocation. */
	device = opaque;
	if (device->node->vk == NULL)
		return ENOENT;
	error = drv_xe_render_describe_nv12(device->node->vk, private_object, image);
	if (error != 0)
		return error;

	/* Succeeded: the description names the picture. */
	return 0;
}

/* Checks that a byte range lies inside an object: 0 or EINVAL. */
static int
xe_object_range(
	const struct xe_user_object *object,
	uint64_t offset,
	uint32_t bytes)
{
	if (offset > object->bytes)
		return EINVAL;
	if ((uint64_t)bytes > object->bytes - offset)
		return EINVAL;

	return 0;
}

/* Takes an object off its session's list; the caller holds the session's lock. */
static void
xe_object_unlink(
	struct xe_user_object *object)
{
	struct xe_user_object **link;

	/* The session no longer pays for an object it made. */
	if (object->alias_of == NULL)
		drv_gpu_account_system(object->session->ppgtt.account, object->bytes, 0);

	for (link = &object->session->objects; *link != NULL; link = &(*link)->next) {
		if (*link == object) {
			*link = object->next;
			break;
		}
	}
}

/*
 * Writes back and drops the CPU's cached lines of a range of memory.
 */
void
drv_xe_cpu_flush(
	const volatile void *address,
	size_t bytes)
{
	const volatile uint8_t *line;
	const volatile uint8_t *end;

	/* An empty range has no line. */
	if (bytes == 0U)
		return;

	/* The first 64-byte line the range touches, and the range's end. */
	line = (const volatile uint8_t *)((uintptr_t)address & ~(uintptr_t)(XE_CPU_LINE_BYTES - 1U));
	end = (const volatile uint8_t *)address + bytes;

	/* Orders the earlier stores before the flushes. */
	__asm__ volatile("mfence" : : : "memory");

	/* Writes back and drops every line of the range. */
	while (line < end) {
		__asm__ volatile("clflush (%0)" : : "r"(line) : "memory");
		line += XE_CPU_LINE_BYTES;
	}

	/* Orders the flushes before what follows. */
	__asm__ volatile("mfence" : : : "memory");
}

/* Unmaps an object and has every GT that may hold its translations drop them; notes the owner for each that did not. */
static void
xe_object_drop_translations(
	struct xe_user_object *object,
	struct xe_user_object *owner)
{
	struct xe_session *session;
	struct xe_gt *gt;
	uint32_t proof;
	unsigned gts;
	unsigned index;
	unsigned kept;
	int error;

	session = object->session;

	/* Empty entries first: what a GT is asked to drop is not walked again. */
	drv_xe_ppgtt_unmap(&session->ppgtt, object->gpu_address, object->bytes);
	object->mapped = 0U;

	/* The media GT may hold translations of the address space once the session had a video context. */
	gts = XE_GT_PRIMARY + 1U;
	if (session->media_translations != 0U)
		gts = XE_GT_MEDIA + 1U;

	kept = 0U;
	for (index = 0U; index < gts; index++) {
		gt = &session->device->gts[index];

		/* The count of resets is read after the entries are emptied, so a later reset proves them gone. */
		proof = drv_xe_submission_proofs(gt);
		error = drv_xe_tlb_invalidate_range(gt, session->address_space, object->gpu_address, object->bytes);
		if (error != 0) {
			drv_xe_kept_note(session->device, &owner->kept, index, proof);
			kept = 1U;
		}
	}

	if (kept != 0U) {
		kern_logf("xe: session %u: %llu bytes at 0x%llx kept until the GT is reset: its translations were not dropped\n",
		    session->identifier,
		    (unsigned long long)object->bytes,
		    (unsigned long long)object->gpu_address);
	}
}

/* Gives an owner's pages back, which no GT reaches any more, and frees it. */
static void
xe_object_give_back(
	void *holder)
{
	struct xe_user_object *owner;

	owner = holder;

	(void)kern_pmem_free(&owner->run);
	kern_free(owner);
}
