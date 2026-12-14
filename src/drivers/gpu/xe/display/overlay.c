/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane of the panel (see overlay.h).
 *
 * XXX: not implemented yet; the device never has the overlay
 * (device->overlay stays NULL), every operation does nothing or refuses,
 * and nothing calls them.
 */

#include "overlay.h"

#include <uapi/errno.h>
#include <stddef.h>

/*
 * Makes the panel's overlay once the native display is ready.
 */
int
drv_xe_overlay_init(
	struct xe_device *device)
{
	(void)device;

	/* Not implemented: the device has no overlay. */
	return ENODEV;
}

/*
 * Forgets the overlay when the device stops.
 */
void
drv_xe_overlay_fini(
	struct xe_device *device)
{
	(void)device;
}

/*
 * Keeps the GPU framework's handle of the node.
 */
void
drv_xe_overlay_publish(
	struct xe_device *device,
	struct drv_gpu_device *gpu)
{
	(void)device;
	(void)gpu;
}

/*
 * Reports nonzero when the panel offers its overlay plane now.
 */
int
drv_xe_overlay_available(
	struct xe_device *device)
{
	(void)device;

	/* Not implemented: never offered. */
	return 0;
}

/*
 * Starts a new lease's overlay.
 */
void
drv_xe_overlay_claim(
	struct xe_device *device)
{
	(void)device;
}

/*
 * Changes the planes of the panel (the display commit operation).
 */
int
drv_xe_overlay_display_commit(
	struct xe_device *device,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request,
	int *recorded)
{
	(void)device;
	(void)objects;
	(void)images;
	(void)request;
	(void)recorded;

	/* Not implemented: the overlay is not offered. */
	return EOPNOTSUPP;
}

/*
 * Takes the picture off the planes at a lease's end.
 */
void
drv_xe_overlay_lease_end(
	struct xe_device *device)
{
	(void)device;
}

/*
 * Reports the overlay plane's limits.
 */
int
drv_xe_overlay_display_info(
	struct xe_device *device,
	struct gpu_display_overlay_info *request)
{
	(void)device;
	(void)request;

	/* Not implemented: the overlay is not offered. */
	return EOPNOTSUPP;
}

/*
 * Takes the picture off by itself before an external output is lit.
 */
void
drv_xe_overlay_yield(
	struct xe_device *device)
{
	(void)device;
}

/*
 * Takes the overlay's planes off when the native display fails.
 */
void
drv_xe_overlay_native_failed(
	struct xe_device *device)
{
	(void)device;
}

/*
 * Reads the overlay picture a commit names and checks it.
 */
int
drv_xe_overlay_picture_read(
	const struct gpu_display_plane_state *state,
	const struct gpu_image_descriptor *image,
	uint64_t object_bytes,
	uint32_t pipe_width,
	uint32_t pipe_height,
	struct xe_overlay_picture *picture)
{
	(void)state;
	(void)image;
	(void)object_bytes;
	(void)pipe_width;
	(void)pipe_height;
	(void)picture;

	/* Not implemented: no picture. */
	return ENOSYS;
}

/*
 * Picks the slot a new picture is bound into.
 */
unsigned
drv_xe_overlay_slot_pick(
	const struct xe_overlay_slot *slots,
	uint64_t shown,
	uint64_t leaving)
{
	(void)slots;
	(void)shown;
	(void)leaving;

	/* Not implemented: no slot. */
	return XE_OVERLAY_SLOTS;
}
