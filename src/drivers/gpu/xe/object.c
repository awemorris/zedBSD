/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel's objects of an xe device: the memory the driver and the GuC
 * share, such as firmware images, the GuC's log, its command transport and
 * its configuration.
 *
 * An object is one physically contiguous run of system memory from the
 * PCI function's DMA owner, which the CPU sees cached.  Bound into the GGTT
 * with the cached coherent page attribute, the GPU snoops the CPU's caches,
 * so neither side flushes for the other.
 */

#include "xe.h"
#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>

/*
 * Allocates a zeroed kernel object of at least the given size.
 *
 * The size is rounded up to whole pages, the unit of a GGTT entry.
 */
int
drv_xe_object_create(
	struct xe_device *device,
	uint64_t bytes,
	struct xe_object *object)
{
	int error;

	/* Starts from an object without memory. */
	kern_memset(object, 0, sizeof(*object));

	/* An empty object, and one before the DMA owner is known, cannot be made. */
	if (bytes == 0U)
		return EINVAL;
	if (device->memory.dma == NULL)
		return ENODEV;

	/* Rounds the size up to whole pages. */
	bytes = (bytes + XE_PAGE_BYTES - 1U) & ~((uint64_t)XE_PAGE_BYTES - 1U);

	/* Allocates the run, page aligned. */
	error = drv_dma_alloc_coherent(device->memory.dma, (size_t)bytes, XE_PAGE_BYTES, &object->buffer);
	if (error != 0) {
		kern_logf("xe: no memory for a %llu-byte object: %d\n", (unsigned long long)bytes, error);
		return error;
	}

	object->allocated = 1U;
	object->bytes = bytes;

	/* A run the CPU cannot see, or that does not start on a page, cannot be an object. */
	if (object->buffer.address == NULL ||
	    (object->buffer.device_address % XE_PAGE_BYTES) != 0U) {
		drv_xe_object_destroy(device, object);
		return ENOMEM;
	}

	/* Zeroes the memory before the GPU can read it. */
	kern_memset(object->buffer.address, 0, (size_t)bytes);

	/* Succeeded: the caller owns a zeroed, unbound object. */
	return 0;
}

/*
 * Binds a kernel object into the GGTT with a page attribute index.
 */
int
drv_xe_object_bind(
	struct xe_device *device,
	struct xe_object *object,
	unsigned pat_index)
{
	int error;

	/* Any page will do. */
	error = drv_xe_object_bind_aligned(device, object, pat_index, XE_PAGE_BYTES);
	if (error != 0)
		return error;

	/* Succeeded: the GPU reaches the object at its GGTT address. */
	return 0;
}

/*
 * Binds a kernel object into the GGTT with a page attribute index at an
 * address that is a multiple of alignment.
 */
int
drv_xe_object_bind_aligned(
	struct xe_device *device,
	struct xe_object *object,
	unsigned pat_index,
	uint64_t alignment)
{
	int error;

	/* An object without memory, or already bound, is refused. */
	if (object->allocated == 0U)
		return EINVAL;
	if (object->bound != 0U)
		return EBUSY;

	/* Maps the object's run into the GGTT at the alignment. */
	error = drv_xe_ggtt_bind_aligned(device,
					 object->buffer.device_address,
					 object->bytes,
					 pat_index,
					 alignment,
					 &object->ggtt_address);
	if (error != 0)
		return error;

	object->bound = 1U;
	object->pat_index = pat_index;

	/* Succeeded: the GPU reaches the object at its GGTT address. */
	return 0;
}

/*
 * Unbinds a kernel object if it is bound and gives its memory back.
 */
void
drv_xe_object_destroy(
	struct xe_device *device,
	struct xe_object *object)
{
	int error;

	/* An object without memory holds nothing. */
	if (object->allocated == 0U)
		return;

	/* Takes the object out of the GGTT first, so the GPU cannot reach memory given back. */
	if (object->bound != 0U) {
		error = drv_xe_ggtt_unbind(device, object->ggtt_address);

		/* An object the GGTT still names is kept rather than reused under the GPU. */
		if (error != 0) {
			kern_logf("xe: an object at GGTT 0x%llx could not be unbound and is kept: %d\n",
			    (unsigned long long)object->ggtt_address,
			    error);
			return;
		}

		object->bound = 0U;
	}

	/* Gives the run back. */
	drv_dma_free_coherent(device->memory.dma, &object->buffer);
	object->allocated = 0U;
}
