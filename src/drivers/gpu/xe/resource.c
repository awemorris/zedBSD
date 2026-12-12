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
 * the other.  The bus address the GPU is given is the run's physical
 * address: the node is published only on a bus that maps memory one to
 * one (node.c).
 *
 * Destroy unmaps the object, has the primary GT drop the session's
 * translations of it, and only then gives the memory back; when the GT
 * cannot confirm that, the memory is kept for good, since the GPU could
 * still reach it.
 */

#include "session.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

static int xe_resource_create(void *opaque, void *private_session, const struct gpu_resource_create *request, void **result);
static void xe_resource_destroy(void *opaque, void *private_session, void *private_object);
static int xe_resource_read(void *opaque, void *private_session, void *private_object, uint64_t offset, void *buffer, uint32_t bytes);
static int xe_resource_write(void *opaque, void *private_session, void *private_object, uint64_t offset, const void *buffer, uint32_t bytes);
static int xe_blob_create(void *opaque, void *private_session, const struct gpu_blob_create *request, void **result, uint32_t *resource_id);
static int xe_resource_map(void *opaque, void *private_session, void *private_object, struct drv_gpu_mapping *mapping);
static int xe_object_range(const struct xe_user_object *object, uint64_t offset, uint32_t bytes);
static void xe_object_unlink(struct xe_user_object *object);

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
}

/*
 * Makes an object of a session's memory, zeroed and mapped into its
 * address space.
 */
int
drv_xe_user_object_create(
	struct xe_session *session,
	uint64_t bytes,
	unsigned low,
	struct xe_user_object **result)
{
	struct xe_device *device;
	struct xe_user_object *object;
	uint64_t rounded;
	uint64_t limit;
	uint64_t *next;
	uint64_t end;
	int error;

	device = session->device;
	*result = NULL;

	/* Whole pages, no more than the largest object. */
	if (bytes == 0U || bytes > XE_MAX_RESOURCE_BYTES)
		return EINVAL;
	rounded = (bytes + XE_PAGE_BYTES - 1U) & ~((uint64_t)XE_PAGE_BYTES - 1U);

	/* The part of the address space the object goes in, which must have room. */
	next = &session->next_high;
	end = XE_SESSION_HIGH_END;
	if (low != 0U) {
		next = &session->next_low;
		end = XE_SESSION_LOW_END;
	}
	if (rounded > end - *next)
		return ENOSPC;

	object = kern_calloc(1U, sizeof(*object));
	if (object == NULL)
		return ENOMEM;

	/* A run the GPU's address bits reach; none left is the GPU's memory run out. */
	limit = ~(uint64_t)0;
	if (device->memory.dma_bits < 64U)
		limit = (((uint64_t)1) << device->memory.dma_bits) - 1U;

	error = kern_pmem_alloc_limited((size_t)rounded, XE_PAGE_BYTES, limit, 0U, &object->run);
	if (error != 0) {
		kern_free(object);
		return error == ENOMEM ? ENOSPC : error;
	}

	/* The CPU's view, from the direct map; zeroed, so no earlier owner's data shows. */
	object->address = kern_pmem_to_kernel(object->run.paddr);
	if (object->address == NULL) {
		(void)kern_pmem_free(&object->run);
		kern_free(object);
		return EFAULT;
	}

	kern_memset(object->address, 0, (size_t)rounded);
	object->session = session;
	object->bytes = rounded;
	object->pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_user_cached;

	/* The GPU's view, at the next address of its part. */
	error = drv_xe_ppgtt_map(&session->ppgtt, *next, (uint64_t)object->run.paddr, rounded, object->pat_index, 1U);
	if (error != 0) {
		(void)kern_pmem_free(&object->run);
		kern_free(object);
		return error;
	}

	object->gpu_address = *next;
	object->mapped = 1U;
	*next += rounded;

	/* Numbers the object and links it into the session's memory. */
	object->slot = session->next_slot;
	session->next_slot++;
	object->next = session->objects;
	session->objects = object;

	*result = object;

	/* Succeeded: the session owns zeroed memory the GPU can address. */
	return 0;
}

/*
 * Unmaps an object, drops the GPU's translations of it and gives its
 * memory back.
 */
void
drv_xe_user_object_destroy(
	struct xe_user_object *object)
{
	struct xe_session *session;
	struct xe_gt *gt;
	int error;

	session = object->session;
	gt = &session->device->gts[XE_GT_PRIMARY];

	/* The object leaves the session's memory whatever becomes of its pages. */
	xe_object_unlink(object);

	/* The GPU stops seeing it: empty entries, then its cached translations dropped. */
	if (object->mapped != 0U) {
		drv_xe_ppgtt_unmap(&session->ppgtt, object->gpu_address, object->bytes);
		object->mapped = 0U;

		error = drv_xe_tlb_invalidate_range(gt, session->address_space, object->gpu_address, object->bytes);
		if (error != 0 && error != ENODEV)
			object->retained = 1U;
	}

	/*
	 * A GT that could not confirm the invalidation may still hold a
	 * translation of the pages, so they are never given back.  (A GT
	 * whose submission is off holds none: it was reset.)
	 */
	if (object->retained != 0U) {
		kern_logf("xe: session %u: %llu bytes at 0x%llx kept: the GPU's translations of them were not dropped\n",
		    session->identifier,
		    (unsigned long long)object->bytes,
		    (unsigned long long)object->gpu_address);
		kern_free(object);
		return;
	}

	(void)kern_pmem_free(&object->run);
	kern_free(object);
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

	mutex_lock(&session->lock);

	error = drv_xe_user_object_create(session, request->bytes, 0U, &object);
	if (error == 0)
		object->handle = request->handle;

	mutex_unlock(&session->lock);

	if (error != 0)
		return error;

	*result = object;

	/* Succeeded: the framework tracks the resource until its destroy. */
	return 0;
}

/* Gives a storage resource or a blob back. */
static void
xe_resource_destroy(
	void *opaque,
	void *private_session,
	void *private_object)
{
	struct xe_session *session;
	struct xe_user_object *object;

	UNUSED_PARAMETER(opaque);

	session = private_session;
	object = private_object;

	/* The framework destroys only what it created. */
	if (object == NULL)
		return;

	mutex_lock(&session->lock);
	drv_xe_user_object_destroy(object);
	mutex_unlock(&session->lock);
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

	/* The memory is coherent with the GPU, so a plain copy sees what it wrote. */
	mutex_lock(&session->lock);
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

	/* The GPU snoops the CPU's caches, so the next job sees the bytes. */
	mutex_lock(&session->lock);
	kern_memcpy((uint8_t *)object->address + offset, buffer, bytes);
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
	int error;

	device = opaque;
	session = private_session;
	*result = NULL;
	*resource_id = 0U;

	/* Only mappable memory of this node; sharing comes with the share operations. */
	if ((request->flags & GPU_BLOB_MAPPABLE) == 0U)
		return EOPNOTSUPP;
	if ((request->flags & ~GPU_BLOB_MAPPABLE) != 0U)
		return EOPNOTSUPP;

	/* A failed device or a stopping session adds nothing the GPU could see. */
	if (device->recovery.failed != 0U || session->stopping != 0U)
		return ENODEV;

	mutex_lock(&session->lock);

	error = drv_xe_user_object_create(session, request->bytes, 0U, &object);
	if (error == 0)
		object->handle = request->handle;

	mutex_unlock(&session->lock);

	if (error != 0)
		return error;

	/*
	 * A blob that names a Vulkan memory allocation becomes its storage
	 * once the executor is there; until then the blob stands alone.
	 */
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

	/* Managed RAM the program sees cached, as the kernel does. */
	kern_memset(mapping, 0, sizeof(*mapping));
	mapping->physical = (uint64_t)object->run.paddr;
	mapping->address = object->address;
	mapping->bytes = object->bytes;
	mapping->attributes = 0U;

	/* Succeeded. */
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

	for (link = &object->session->objects; *link != NULL; link = &(*link)->next) {
		if (*link == object) {
			*link = object->next;
			break;
		}
	}
}
