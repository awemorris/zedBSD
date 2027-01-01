/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * GPU resources (see resource.h).
 *
 * Creation allocates a contiguous object, which may wait for memory, outside
 * the device mutex, and binds it into the session's address space under it; a
 * quarantined session or a faulted device adds nothing the hardware can see.
 * Destroy of a quarantined session's object leaves it on the device registry
 * until the checked reset.
 *
 * Sharing is between the opens of this node only: an export is a counted
 * reference on the object, and an import is an alias object that borrows the
 * backing, is bound into the importer's address space and frees only itself.
 */

#include "i915.h"
#include "image-layout.h"
#include "memory.h"
#include "ppgtt.h"
#include "resource.h"
#include "session.h"
#include "worker.h"
#include "vk/vk.h"
#include "display/overlay.h"
#include <drivers/kapi/kcrt.h>

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-share.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/pmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* The refused imports logged in full, after which one in I915_IMPORT_LOG_EVERY is. */
#define I915_IMPORT_LOG_FIRST	16U
#define I915_IMPORT_LOG_EVERY	256U

/* How long the creation of a resource waits for memory, in milliseconds, before it fails. */
#define I915_RESOURCE_WAIT_MS	1000U

/*
 * How many imports the node has refused since boot, which limits their
 * log.  It only grows, by an atomic add, so that refusals on several CPUs
 * each have their own number.
 */
static uint32_t i915_import_refusals;

static int i915_resource_create(void *opaque, void *private_session, const struct gpu_resource_create *request, void **result);
static int i915_resource_make(struct i915_device *device, struct i915_session *session, uint64_t bytes, uint64_t handle, struct i915_gem_object **result);
static void i915_resource_destroy(void *opaque, void *private_session, void *private_object);
static int i915_resource_read(void *opaque, void *private_session, void *private_object, uint64_t offset, void *buffer, uint32_t bytes);
static int i915_resource_write(void *opaque, void *private_session, void *private_object, uint64_t offset, const void *buffer, uint32_t bytes);
static int i915_blob_create(void *opaque, void *private_session, const struct gpu_blob_create *request, void **result, uint32_t *resource_id);
static int i915_resource_map(void *opaque, void *private_session, void *private_object, struct drv_gpu_mapping *mapping);
static int i915_share_export(void *opaque, void *private_session, void *private_object, const struct gpu_image_descriptor *image, void **result);
static void i915_share_release(void *opaque, void *shared);
static int i915_share_import(void *opaque, void *private_session, void *shared, uint32_t flags, void **result, uint32_t *resource_id);
static int i915_share_describe(void *opaque, void *private_session, void *private_object, struct gpu_image_descriptor *image);
static int i915_image_layout(void *opaque, const struct gpu_image_descriptor *image, uint64_t *bytes);
static int i915_image_layouts(void *opaque, void *private_session, struct gpu_image_layouts *request);
static void i915_import_refused(const char *stage, int error, uint64_t bytes, unsigned table_pages, uint64_t next_va);

/*
 * The sharing operations of the node.
 *
 * The objects have no scanout backing to lend in this stage, so that
 * optional operation is absent.
 */
static const struct drv_gpu_share_ops i915_share_ops = {
	i915_share_export,
	i915_share_release,
	i915_share_import,
	NULL,
	NULL
};

/*
 * The image layouts the node names (image-layout.h): NV12 in Y tiles, the
 * video decoder's, then linear rows; RGB in linear rows only, exactly as
 * the core answers a device without layouts.  An exported NV12 picture
 * that names no layout is described by the picture the Vulkan executor
 * bound to the allocation.
 */
static const struct drv_gpu_layout_ops i915_layout_ops = {
	i915_image_layout,
	i915_image_layouts,
	i915_share_describe
};

/*
 * Binds the resource, blob, mapping and sharing operations into the GPU node's operation table.
 */
void
drv_i915_resource_bind_ops(
	struct drv_gpu_ops *ops)
{
	/* Storage objects and their CPU copies. */
	ops->resource_create = i915_resource_create;
	ops->resource_destroy = i915_resource_destroy;
	ops->resource_read = i915_resource_read;
	ops->resource_write = i915_resource_write;

	/* Blobs and their CPU mappings. */
	ops->blob_create = i915_blob_create;
	ops->resource_map = i915_resource_map;

	/* Sharing between the opens of the node, and the layouts of what is shared. */
	ops->share = &i915_share_ops;
	ops->layouts = &i915_layout_ops;
}

/* Allocates a storage object and binds it into the session's address space. */
static int
i915_resource_create(
	void *opaque,
	void *private_session,
	const struct gpu_resource_create *request,
	void **result)
{
	struct i915_device *device;
	struct i915_session *session;
	struct i915_gem_object *object;
	int error;

	/* A failed creation stays invisible to the core's resource table. */
	device = opaque;
	session = private_session;
	*result = NULL;

	/* Only plain storage exists; other usages have no meaning for this node yet. */
	if (request->usage != GPU_RESOURCE_USAGE_STORAGE)
		return EINVAL;

	/* Makes the object and binds it into the session's address space. */
	error = i915_resource_make(device, session, request->bytes, request->handle, &object);
	if (error != 0)
		return error;

	/* Notes it in the line the harness parses. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resource session=%u slot=%u bytes=%llu phys=0x%llx va=0x%llx handle=%llu\n",
	    session->identifier,
	    object->slot,
	    (unsigned long long)object->bytes,
	    (unsigned long long)object->run.paddr,
	    (unsigned long long)object->va,
	    (unsigned long long)object->handle);

	*result = object;

	/* Succeeded: the session owns zeroed storage the GPU can address. */
	return 0;
}

/*
 * Makes an object of a session: allocates it, binds it into the session's
 * address space and enters it in the session's list.
 *
 * The allocation may wait for memory, so it is made without the device
 * mutex: the other sessions, the worker and a reset go on meanwhile.  The
 * session itself stays, since the core closes it only after the request
 * that made this call.  What may have changed is looked at again under the
 * mutex, and the object, which nothing else knows yet, is then freed.
 */
static int
i915_resource_make(
	struct i915_device *device,
	struct i915_session *session,
	uint64_t bytes,
	uint64_t handle,
	struct i915_gem_object **result)
{
	struct i915_gem_object *object;
	unsigned refused;
	int error;

	/* A quarantined session or a faulted device may not add hardware-visible state, nor wait for it. */
	mutex_lock(&device->mutex);

	refused = session->quarantined | device->failed;

	mutex_unlock(&device->mutex);
	if (refused != 0U)
		return ENODEV;

	/* Allocates the zeroed contiguous object. */
	error = drv_i915_gem_make(bytes, I915_RESOURCE_WAIT_MS, &object);
	if (error != 0)
		return error;

	/* Enters and binds it under the device mutex, serialized with every other session operation. */
	mutex_lock(&device->mutex);

	/* The session or the device may have failed since. */
	if (session->quarantined != 0U || device->failed != 0U) {
		mutex_unlock(&device->mutex);
		drv_i915_gem_discard(object);
		return ENODEV;
	}

	/* Makes the object addressable by this session's contexts only. */
	drv_i915_gem_register(&device->gem, object);
	error = drv_i915_gem_bind_vm(session->vm, object);
	if (error != 0) {
		drv_i915_gem_destroy(&device->gem, object);
		mutex_unlock(&device->mutex);
		return error;
	}

	/* The public handle and the slot let the client name the object in its commands. */
	object->handle = handle;
	object->session_next = session->objects;
	session->objects = object;
	object->slot = session->next_slot;
	session->next_slot++;
	session->resources++;

	mutex_unlock(&device->mutex);

	*result = object;

	/* Succeeded: the session owns zeroed storage the GPU can address. */
	return 0;
}

/* Releases a storage object; a quarantined session's object is retained. */
static void
i915_resource_destroy(
	void *opaque,
	void *private_session,
	void *private_object)
{
	struct i915_device *device;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct i915_gem_object **position;

	device = opaque;
	session = private_session;
	object = private_object;

	/* The core only destroys an object it created, so a null object is a bug, not a case. */
	if (object == NULL)
		return;

	/*
	 * Waits until the session's submitted batches have completed, so that
	 * they run to their end with the object's contents.  Outside the device
	 * mutex, which other sessions need; the core admits no new submission
	 * of this open meanwhile.
	 */
	drv_i915_worker_batches_wait(device, session);

	/* Unbinds and frees under the device mutex, serialized with the session's submissions. */
	mutex_lock(&device->mutex);

	/* Tells an allocation whose storage this object was that it has none from now on. */
	if (device->vk != NULL)
		drv_i915_render_blob_detach(device->vk, object);

	/* Finds the object's link in the session's list. */
	position = &session->objects;
	while (*position != NULL && *position != object)
		position = &(*position)->session_next;

	/* The object leaves the session's list whatever happens to its backing. */
	if (*position == object)
		*position = object->session_next;

	/* The GPU may still name a quarantined session's object; the checked reset frees it. */
	if (session->quarantined != 0U) {
		object->quarantined = 1U;
	} else {
		drv_i915_gem_unbind_vm(object);
	}

	/* Frees the object, or leaves a retained one on the registry. */
	session->resources--;
	drv_i915_gem_destroy(&device->gem, object);

	mutex_unlock(&device->mutex);
}

/* Copies bytes out of a storage object. */
static int
i915_resource_read(
	void *opaque,
	void *private_session,
	void *private_object,
	uint64_t offset,
	void *buffer,
	uint32_t bytes)
{
	struct i915_device *device;
	struct i915_gem_object *object;
	int error;

	UNUSED_PARAMETER(private_session);

	/* The core resolved the object; the session is implied by its handle. */
	device = opaque;
	object = private_object;

	/* Copies under the device mutex so no concurrent destroy can free the backing. */
	mutex_lock(&device->mutex);

	error = drv_i915_gem_read(object, offset, buffer, bytes);

	mutex_unlock(&device->mutex);

	/* Reports a range outside the object. */
	if (error != 0)
		return error;

	/* Succeeded: the kernel buffer holds the object's bytes. */
	return 0;
}

/* Copies bytes into a storage object. */
static int
i915_resource_write(
	void *opaque,
	void *private_session,
	void *private_object,
	uint64_t offset,
	const void *buffer,
	uint32_t bytes)
{
	struct i915_device *device;
	struct i915_gem_object *object;
	int error;

	UNUSED_PARAMETER(private_session);

	/* The core already copied the caller's bytes into a bounded kernel buffer. */
	device = opaque;
	object = private_object;

	/* Copies under the device mutex, serialized with submissions that may read the object. */
	mutex_lock(&device->mutex);

	error = drv_i915_gem_write(object, offset, buffer, bytes);

	mutex_unlock(&device->mutex);

	/* Reports a range outside the object. */
	if (error != 0)
		return error;

	/* Succeeded: the object holds the new bytes for the GPU's next access. */
	return 0;
}

/* Allocates host storage for a memory blob and binds it into the session's address space. */
static int
i915_blob_create(
	void *opaque,
	void *private_session,
	const struct gpu_blob_create *request,
	void **result,
	uint32_t *resource_id)
{
	struct i915_device *device;
	struct i915_session *session;
	struct i915_gem_object *object;
	int error;

	/* A failed creation stays invisible to the core's resource table. */
	device = opaque;
	session = private_session;
	*result = NULL;
	*resource_id = 0U;

	/* Only mappable host storage is backed. */
	if (request->flags == 0U)
		return EOPNOTSUPP;

	/*
	 * Shareable and cross-device blobs are accepted as well; with no scanout
	 * import the core refuses any foreign import of them.
	 */
	if ((request->flags & ~(GPU_BLOB_MAPPABLE | GPU_BLOB_SHAREABLE | GPU_BLOB_CROSS_DEVICE)) != 0U)
		return EOPNOTSUPP;

	/* Makes the object and binds it into the session's address space. */
	error = i915_resource_make(device, session, request->bytes, request->handle, &object);
	if (error != 0)
		return error;

	/*
	 * Makes a blob that names a device memory allocation that allocation's
	 * storage.  XXX: a blob_id no allocation has is only logged; the blob
	 * stands alone and its creation still succeeds.
	 */
	if (request->blob_id != 0U && device->vk != NULL) {
		error = drv_i915_render_blob_attach(device->vk, session, request->blob_id, object);
		if (error != 0) {
			kern_logf("i915: vk: XXX blob_id %llu is not the storage of any allocation (error %d); the blob stands alone\n",
			    (unsigned long long)request->blob_id,
			    error);
		}
	}

	/* The core tracks the blob as a resource that commands and mappings reference. */
	*result = object;
	*resource_id = object->slot;

	/* Succeeded: the session owns zeroed storage the GPU can address. */
	return 0;
}

/* Exposes a blob's system-RAM backing as a CPU mapping for the client. */
static int
i915_resource_map(
	void *opaque,
	void *private_session,
	void *private_object,
	struct drv_gpu_mapping *mapping)
{
	struct i915_device *device;
	struct i915_gem_object *backing;
	void *address;

	UNUSED_PARAMETER(private_session);

	/* The mapping is of the blob's own pages, independent of the session. */
	device = opaque;
	backing = private_object;

	/* Describes the backing under the device mutex. */
	mutex_lock(&device->mutex);

	/* Finds the backing's kernel alias; managed RAM is direct-mapped. */
	address = kern_pmem_to_kernel(backing->run.paddr);
	if (address == NULL) {
		mutex_unlock(&device->mutex);
		return EFAULT;
	}

	/* Hands the client the exact page-aligned extent of the blob. */
	kern_memset(mapping, 0, sizeof(*mapping));
	mapping->physical = (uint64_t)backing->run.paddr;
	mapping->address = address;
	mapping->bytes = backing->bytes;
	mapping->attributes = 0U;

	mutex_unlock(&device->mutex);

	/* Succeeded: the core can map and pin this blob's storage. */
	return 0;
}

/*
 * Exports an object to the other opens of this node.
 *
 * XXX: same device only; there is no cross-device buffer sharing and no image
 * metadata beyond what the core keeps.
 */
static int
i915_share_export(
	void *opaque,
	void *private_session,
	void *private_object,
	const struct gpu_image_descriptor *image,
	void **result)
{
	struct i915_device *device;
	struct i915_gem_object *source;

	UNUSED_PARAMETER(private_session);
	UNUSED_PARAMETER(image);

	device = opaque;
	source = private_object;

	/*
	 * The export is one reference on the object: its backing outlives its
	 * own destroy until the last export and alias are gone.
	 */
	mutex_lock(&device->mutex);

	source->share_refs++;

	mutex_unlock(&device->mutex);

	*result = source;

	/* Succeeded: the core holds the export until it releases it. */
	return 0;
}

/*
 * Describes an exported NV12 picture by the picture the Vulkan executor
 * bound to the object's allocation: its layout (Y tiles for an optimal
 * picture, linear rows for a linear one), pitch, offset and CbCr offset.
 * ENOENT without such a picture, EINVAL when it is not the one described.
 */
static int
i915_share_describe(
	void *opaque,
	void *private_session,
	void *private_object,
	struct gpu_image_descriptor *image)
{
	struct i915_device *device;
	int error;

	UNUSED_PARAMETER(private_session);

	/* The executor knows the pictures bound to the object's allocation. */
	device = opaque;
	error = drv_i915_render_describe_nv12(device->vk, private_object, image);
	if (error != 0)
		return error;

	/* Succeeded: the description names the picture. */
	return 0;
}

/* Reports the bytes an NV12 picture in Y tiles takes; the node shares no other layout of its own. */
static int
i915_image_layout(
	void *opaque,
	const struct gpu_image_descriptor *image,
	uint64_t *bytes)
{
	int error;

	UNUSED_PARAMETER(opaque);

	/* The Y rows and the CbCr rows in whole tile rows. */
	error = i915_image_layout_bytes(image, bytes);
	if (error != 0)
		return error;

	/* Succeeded: the picture's bytes from its offset. */
	return 0;
}

/*
 * Answers GPU_IMAGE_LAYOUTS: NV12 in Y tiles then linear rows, shown when
 * the display offers its NV12 overlay; RGB as the core answers.
 */
static int
i915_image_layouts(
	void *opaque,
	void *private_session,
	struct gpu_image_layouts *request)
{
	struct i915_device *device;
	int scanout_nv12;

	UNUSED_PARAMETER(private_session);

	/* Whether the display shows NV12 on its overlay now. */
	device = opaque;
	scanout_nv12 = 0;
	if (device->display != NULL)
		scanout_nv12 = drv_i915_overlay_available(device->display);

	/* Succeeded: the node's layouts, fastest first. */
	i915_image_layouts_answer(device->gpu_ops.capabilities, scanout_nv12, request);
	return 0;
}

/* Releases one export of an object. */
static void
i915_share_release(
	void *opaque,
	void *shared)
{
	struct i915_device *device;

	device = opaque;

	/* Drops the export's reference; the last one frees a destroyed object's backing. */
	mutex_lock(&device->mutex);

	drv_i915_gem_share_put(&device->gem, shared);

	mutex_unlock(&device->mutex);
}

/* Imports an exported object into a session as an alias that borrows its backing. */
static int
i915_share_import(
	void *opaque,
	void *private_session,
	void *shared,
	uint32_t flags,
	void **result,
	uint32_t *resource_id)
{
	struct i915_device *device;
	struct i915_session *session;
	struct i915_gem_object *source;
	struct i915_gem_object *alias;
	uint64_t next_va;
	unsigned table_pages;
	int error;

	(void)flags;

	/* A failed import stays invisible to the core's resource table. */
	device = opaque;
	session = private_session;
	source = shared;
	*result = NULL;
	*resource_id = 0U;

	/* Allocates the alias object. */
	alias = kern_calloc(1U, sizeof(*alias));
	if (alias == NULL) {
		i915_import_refused("alias", ENOMEM, source->bytes, 0U, 0U);
		return ENOMEM;
	}

	/* Binds and records the alias under the device mutex. */
	mutex_lock(&device->mutex);

	/* The alias borrows the exported object's backing. */
	alias->run = source->run;
	alias->address = source->address;
	alias->bytes = source->bytes;
	alias->pages = source->pages;

	/*
	 * The alias is one more reference that keeps the exported backing alive,
	 * taken before it is mapped so that a failed map gives it back by the
	 * alias's destroy (which keeps both when the pages cannot be given back).
	 */
	alias->alias_of = source;
	source->share_refs++;

	/* Makes the backing addressable in the importer's address space. */
	error = drv_i915_gem_bind_vm(session->vm, alias);
	if (error != 0) {
		table_pages = session->vm->page_count;
		next_va = session->vm->next_va;
		drv_i915_gem_destroy(&device->gem, alias);
		mutex_unlock(&device->mutex);
		i915_import_refused("bind", error, source->bytes, table_pages, next_va);
		return error;
	}

	/* Adds the alias to the session's objects under a new slot. */
	alias->session_next = session->objects;
	session->objects = alias;
	alias->slot = session->next_slot;
	session->next_slot++;
	session->resources++;

	mutex_unlock(&device->mutex);

	*result = alias;
	*resource_id = alias->slot;

	/* Succeeded: the session addresses the shared backing through the alias. */
	return 0;
}

/*
 * Logs why the node refused an import: the step, the errno, the shared
 * object's size, and the importer's page tables (how many pages they took)
 * and the next address its bump allocator hands out.  The first
 * I915_IMPORT_LOG_FIRST refusals are logged, then one in
 * I915_IMPORT_LOG_EVERY, each with its number, so that a client that retries
 * cannot fill the log.
 */
static void
i915_import_refused(
	const char *stage,
	int error,
	uint64_t bytes,
	unsigned table_pages,
	uint64_t next_va)
{
	uint32_t number;

	/* This refusal's number since boot, the first being 1. */
	number = __atomic_add_fetch(&i915_import_refusals, 1U, __ATOMIC_RELAXED);

	/* A refusal past the first ones is logged only at the interval. */
	if (number > I915_IMPORT_LOG_FIRST && (number % I915_IMPORT_LOG_EVERY) != 0U)
		return;

	/* The refusal, with the importer's address space as it was. */
	kern_logf("i915: import refused at %s: error %d, %llu bytes, %u table pages, next va 0x%llx (refusal %u)\n",
		  stage,
		  error,
		  (unsigned long long)bytes,
		  table_pages,
		  (unsigned long long)next_va,
		  (unsigned)number);

	/* Succeeded: the refusal is in the kernel's log. */
	return;
}
