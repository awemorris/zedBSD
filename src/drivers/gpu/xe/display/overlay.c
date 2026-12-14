/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane of the panel (see overlay.h).
 *
 * The overlay's state, the reading and checking of a picture, the choice
 * of the slot a picture is bound into, and the limits the panel reports
 * are made here.  XXX: the commit, the lease's end, the yield and the
 * native display's failure are not implemented yet; the overlay is not
 * offered to a client until they are.
 */

#include "overlay.h"

#include "de-regs.h"
#include "native.h"
#include "outputs.h"
#include "power-well.h"
#include "../image-layout.h"
#include "../session.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Whether the overlay plane is offered in this build.
 *
 * The plane is offered only in a build that defines XE_OVERLAY_ENABLE to 1
 * (CONFIG_CPPFLAGS=-DXE_OVERLAY_ENABLE=1), until it is checked on the
 * hardware; every other build never makes the overlay.
 */
#ifndef XE_OVERLAY_ENABLE
#define XE_OVERLAY_ENABLE		0
#endif

/* The panel is display 1 (bootfb.c), its one overlay plane is plane 1 (overlay.h). */
#define XE_OVERLAY_DISPLAY		1U
#define XE_OVERLAY_PLANE		1U

/* The alignment the plane's surface address needs, which the picture's offset keeps. */
#define XE_OVERLAY_SURFACE_ALIGN	4096U

static int xe_overlay_offered(struct xe_overlay *overlay);
static void xe_overlay_slot_free(struct xe_overlay *overlay, struct xe_overlay_slot *slot);
static void xe_overlay_slots_free(struct xe_overlay *overlay);

/*
 * Makes the panel's overlay once the native display is ready.
 */
int
drv_xe_overlay_init(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	struct xe_de *de;
	uint32_t compression;
	const char *compression_text;

	/* Leaves the overlay out of a build that does not offer it, so every other function finds none. */
	if (XE_OVERLAY_ENABLE == 0) {
		kern_logf("xe: overlay: off in this build (XE_OVERLAY_ENABLE)\n");
		return ENODEV;
	}

	/* The overlay needs the native display's engine. */
	de = drv_xe_native_de(device);
	if (de == NULL)
		return ENODEV;

	/* Allocates the overlay, which starts with no picture, no slot and no serial. */
	overlay = kern_calloc(1U, sizeof(*overlay));
	if (overlay == NULL)
		return ENOMEM;

	/* Initializes the lock that orders the overlay's changes. */
	overlay->device = device;
	(void)mutex_init(&overlay->lock, LOCK_RANK_DEVICE, "xe overlay");

	/* Publishes the overlay to the device. */
	device->overlay = overlay;

	/*
	 * Tells whether the frame buffer compressor runs now: it compresses the
	 * frames of the first plane, and the pictures the overlay shows next to
	 * it are composed while it does.
	 */
	compression = drv_xe_de_read(de, XE_DE_FBC_CONTROL);
	compression_text = "off";
	if ((compression & XE_DE_FBC_ENABLE) != 0U)
		compression_text = "on (pictures are composed while it is)";
	kern_logf("xe: overlay: the panel's overlay plane is ready (%u slots; frame buffer compression %s)\n",
		  XE_OVERLAY_SLOTS,
		  compression_text);

	/* Succeeded: the overlay is ready, nothing is written to the hardware. */
	return 0;
}

/*
 * Forgets the overlay when the device stops.
 */
void
drv_xe_overlay_fini(
	struct xe_device *device)
{
	struct xe_overlay *overlay;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* The lease ended before this, so no picture is on the planes. */
	if (overlay->record.shown != 0 || overlay->arrangement.count != 0U)
		kern_logf("xe: overlay: XXX stopped with a picture on the planes\n");

	/* Gives every slot back; nothing else holds the overlay, so no lock is taken. */
	xe_overlay_slots_free(overlay);

	/* Forgets the overlay. */
	device->overlay = NULL;
	kern_free(overlay);
}

/*
 * Keeps the GPU framework's handle of the node.
 */
void
drv_xe_overlay_publish(
	struct xe_device *device,
	struct drv_gpu_device *gpu)
{
	struct xe_overlay *overlay;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* Keeps the handle the lost pictures are told through. */
	mutex_lock(&overlay->lock);

	overlay->gpu = gpu;

	mutex_unlock(&overlay->lock);
}

/*
 * Reports nonzero when the panel offers its overlay plane now.
 */
int
drv_xe_overlay_available(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	int offered;

	/* Without the overlay nothing is offered. */
	overlay = device->overlay;
	if (overlay == NULL)
		return 0;

	/* Asks whether the plane is offered now. */
	mutex_lock(&overlay->lock);

	offered = xe_overlay_offered(overlay);

	mutex_unlock(&overlay->lock);

	/* Succeeded: whether the plane is offered. */
	return offered;
}

/*
 * Starts a new lease's overlay.
 */
void
drv_xe_overlay_claim(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	unsigned index;
	int give_back;
	int firmware;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* Starts the lease's overlay from nothing. */
	mutex_lock(&overlay->lock);

	/* Every plane's serials count from the new lease's first state. */
	for (index = 0U;
	     index < 1U + GPU_DISPLAY_OVERLAY_MAX;
	     index++)
		overlay->serial[index] = 0U;

	/* The last lease's end took its picture off; a record that is left is a fault in that end. */
	if (overlay->arrangement.count != 0U || overlay->record.shown != 0)
		kern_logf("xe: overlay: XXX a new lease found the last one's picture state; it is forgotten\n");

	/* Forgets the last lease's picture and arrangement. */
	kern_memset(&overlay->record, 0, sizeof(overlay->record));
	kern_memset(&overlay->arrangement, 0, sizeof(overlay->arrangement));

	/*
	 * Gives the slots back, except after the native display failed while the
	 * planes may still read them: they are given back only once the plane
	 * shows the firmware's framebuffer again.
	 */
	give_back = 1;
	if (overlay->given_up != NULL) {
		firmware = drv_xe_native_shows_firmware(device);
		if (firmware == 0)
			give_back = 0;
	}
	if (give_back)
		xe_overlay_slots_free(overlay);

	mutex_unlock(&overlay->lock);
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
	struct xe_overlay *overlay;
	uint32_t width;
	uint32_t height;
	int offered;
	int error;

	/* Without the overlay the plane is not offered. */
	overlay = device->overlay;
	if (overlay == NULL)
		return EOPNOTSUPP;

	/* Answers under the lock, so the answer and the offer agree. */
	mutex_lock(&overlay->lock);

	offered = xe_overlay_offered(overlay);
	error = 0;
	if (!offered) {
		/* The plane is not offered now. */
		error = EOPNOTSUPP;
	} else if (request->display_id != XE_OVERLAY_DISPLAY || request->plane != XE_OVERLAY_PLANE) {
		/* The panel's one overlay plane is the only one named. */
		error = ENOENT;
	} else {
		/* The source limits of the plane, the panel's extent, and what the scaler and the stacking allow. */
		drv_xe_native_extent(device, &width, &height);
		request->max_src_width = XE_PLANES_NV12_MAX_WIDTH;
		request->max_src_height = XE_PLANES_MAX_HEIGHT;
		request->max_dst_width = width;
		request->max_dst_height = height;
		request->flags = GPU_DISPLAY_OVERLAY_SCALE_UP |
				 GPU_DISPLAY_OVERLAY_SCALE_DOWN_X |
				 GPU_DISPLAY_OVERLAY_SCALE_DOWN_Y |
				 GPU_DISPLAY_OVERLAY_BELOW;
		request->formats = GPU_DISPLAY_FORMAT_NV12;
	}

	mutex_unlock(&overlay->lock);

	/* Reports the limits, or why there are none. */
	if (error != 0)
		return error;

	/* Succeeded: the request holds the limits. */
	return 0;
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
	uint64_t bytes;
	uint64_t uv_offset;
	uint64_t luma_bytes;
	uint64_t chroma_bytes;
	uint32_t colorspace;
	int tile4;
	int error;

	/* Starts from no picture, so a refusal leaves nothing behind. */
	kern_memset(picture, 0, sizeof(*picture));

	/* A commit's picture has the descriptor its import carried. */
	if (image == NULL)
		return EINVAL;

	/* Only NV12. */
	if (image->format != GPU_PIXEL_NV12)
		return EINVAL;

	/* A layout parameter of the bits the node knows, and a colour space it names. */
	if ((image->layout_parameter & ~GPU_IMAGE_NV12_KNOWN_MASK) != 0U)
		return EINVAL;
	colorspace = (image->layout_parameter & GPU_IMAGE_NV12_COLORSPACE_MASK) >> GPU_IMAGE_NV12_COLORSPACE_SHIFT;
	if (colorspace > GPU_IMAGE_NV12_BT2020)
		return EINVAL;

	/* The picture's extent is the state's, and the layout does not read outside the descriptor's. */
	if (state->width == 0U || state->height == 0U)
		return EINVAL;
	if (state->width > image->width || state->height > image->height)
		return EINVAL;

	/* The plane's stride and offset are the descriptor's, and its surface lies on a page. */
	if (state->stride != image->stride || state->offset != image->offset)
		return EINVAL;
	if ((image->offset % XE_OVERLAY_SURFACE_ALIGN) != 0U)
		return EINVAL;

	/* Reads where the Y rows and the CbCr rows lie as the descriptor's tiling says. */
	if (image->tiling == GPU_IMAGE_INTEL_TILE_4) {
		/* Tile4: the bytes the tiles take, from the CbCr offset the parameter gives. */
		error = xe_image_nv12_tile4_bytes(image, &bytes);
		if (error != 0)
			return EINVAL;
		tile4 = 1;
		uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	} else if (image->tiling == GPU_IMAGE_LINEAR) {
		/* Linear: rows of a pitch the plane takes, the CbCr half where the parameter puts it. */
		tile4 = 0;
		if (image->stride == 0U ||
		    (image->stride % 64U) != 0U ||
		    image->stride < state->width)
			return EINVAL;

		/* The Y rows are the descriptor's height; a CbCr offset of 0 packs the CbCr half right after them. */
		luma_bytes = (uint64_t)image->stride * image->height;
		uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
		if (uv_offset == 0U)
			uv_offset = luma_bytes;

		/* The picture ends where its CbCr rows end, or where its Y rows do if they end later. */
		chroma_bytes = (uint64_t)image->stride * (((uint64_t)image->height + 1U) / 2U);
		bytes = uv_offset + chroma_bytes;
		if (bytes < luma_bytes)
			bytes = luma_bytes;
	} else {
		/* Another tiling is not one the plane scans. */
		return EINVAL;
	}

	/* The picture lies inside its object; the sum cannot wrap. */
	if (image->offset > UINT64_MAX - bytes)
		return EINVAL;
	if (image->offset + bytes > object_bytes)
		return EINVAL;

	/* The source starts and ends on whole chroma samples. */
	if ((state->src_x % 2U) != 0U ||
	    (state->src_y % 2U) != 0U ||
	    (state->src_width % 2U) != 0U ||
	    (state->src_height % 2U) != 0U)
		return EINVAL;

	/* The source is a size the plane and its scaler take. */
	if (state->src_width < XE_PLANES_NV12_MIN_WIDTH ||
	    state->src_width > XE_PLANES_NV12_MAX_WIDTH ||
	    state->src_height < XE_PLANES_NV12_MIN_HEIGHT ||
	    state->src_height > XE_PLANES_MAX_HEIGHT)
		return EINVAL;

	/* The source lies inside the picture. */
	if ((uint64_t)state->src_x + state->src_width > state->width)
		return EINVAL;
	if ((uint64_t)state->src_y + state->src_height > state->height)
		return EINVAL;

	/* The destination is not empty and lies inside the pipe. */
	if (state->dst_width == 0U || state->dst_height == 0U)
		return EINVAL;
	if ((uint64_t)state->dst_x + state->dst_width > pipe_width)
		return EINVAL;
	if ((uint64_t)state->dst_y + state->dst_height > pipe_height)
		return EINVAL;

	/* A picture that is read is a picture to show; the commit decides whether it is hidden. */
	picture->shown = 1;
	if ((state->flags & GPU_DISPLAY_PLANE_BELOW) != 0U)
		picture->below = 1;

	/* How the picture lies: the plane's pitch, the CbCr half's place, the extent. */
	picture->tile4 = tile4;
	picture->pitch = image->stride;
	picture->uv_offset = uv_offset;
	picture->width = state->width;
	picture->height = state->height;

	/* Where the picture is taken from and where it is shown. */
	picture->src_x = state->src_x;
	picture->src_y = state->src_y;
	picture->src_width = state->src_width;
	picture->src_height = state->src_height;
	picture->dst_x = state->dst_x;
	picture->dst_y = state->dst_y;
	picture->dst_width = state->dst_width;
	picture->dst_height = state->dst_height;

	/*
	 * A colour space of 0 (BT.601) is shown as BT.709, as the i915 display
	 * does, so the picture's colours agree with those a compositor makes
	 * when it composes the same picture on the GPU.
	 */
	picture->colorspace = GPU_IMAGE_NV12_BT709;
	if (colorspace == GPU_IMAGE_NV12_BT2020)
		picture->colorspace = GPU_IMAGE_NV12_BT2020;
	if ((image->layout_parameter & GPU_IMAGE_NV12_FULL_RANGE) != 0U)
		picture->full_range = 1;

	/* Succeeded: the picture to show; its slot is not chosen yet. */
	return 0;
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
	unsigned index;
	unsigned best;

	/* Takes the free slot with the lowest index. */
	for (index = 0U;
	     index < XE_OVERLAY_SLOTS;
	     index++) {
		if (slots[index].owner == NULL)
			return index;
	}

	/* Otherwise takes the slot used least long ago that the planes neither show nor may still read. */
	best = XE_OVERLAY_SLOTS;
	for (index = 0U;
	     index < XE_OVERLAY_SLOTS;
	     index++) {
		/* An address of 0 names no surface. */
		if (slots[index].ggtt_address != 0U &&
		    (slots[index].ggtt_address == shown ||
		     slots[index].ggtt_address == leaving))
			continue;

		/* A slot used earlier than the best one so far wins; a tie keeps the lower index. */
		if (best == XE_OVERLAY_SLOTS || slots[index].used < slots[best].used)
			best = index;
	}

	/* Succeeded: the slot to give up, or XE_OVERLAY_SLOTS when every slot is shown or leaving. */
	return best;
}

/*
 * Reports nonzero when the plane is offered now; the caller holds the lock.
 *
 * Whether an external output is lit is read from the outputs without their
 * mutex, which this lock is taken after: the outputs write it before they
 * ask the overlay to yield, so a commit after the yield sees it.
 */
static int
xe_overlay_offered(
	struct xe_overlay *overlay)
{
	struct xe_device *device;
	struct xe_output *lit;
	int ready;

	device = overlay->device;

	/* The overlays were given up for the boot. */
	if (overlay->given_up != NULL)
		return 0;

	/* The plane is offered while the native display flips the panel's frames. */
	ready = drv_xe_native_ready(device);
	if (!ready)
		return 0;

	/* A lit external output takes half of the display buffer, so the plane is not offered. */
	if (device->outputs != NULL) {
		lit = __atomic_load_n(&device->outputs->lit, __ATOMIC_ACQUIRE);
		if (lit != NULL)
			return 0;
	}

	/* Succeeded: the plane is offered. */
	return 1;
}

/*
 * Unbinds a slot's picture (and its display page table) and lets its pages go.
 */
static void
xe_overlay_slot_free(
	struct xe_overlay *overlay,
	struct xe_overlay_slot *slot)
{
	int error;

	/* A free slot holds nothing. */
	if (slot->owner == NULL)
		return;

	/* The binding goes; a binding that does not go keeps the pages for good. */
	if (slot->tile4) {
		drv_xe_object_destroy(overlay->device, &slot->dpt);
		error = 0;
		if (slot->dpt.allocated != 0U)
			error = EBUSY;
	} else {
		error = drv_xe_ggtt_unbind(overlay->device, slot->ggtt_address);
	}
	if (error != 0) {
		kern_logf("xe: overlay: XXX a picture's binding could not be removed: %d; its pages are kept\n", error);
	} else {
		drv_xe_user_object_let_go(slot->owner);
	}

	/* The slot is free; a table that could not be removed is kept for good. */
	kern_memset(slot, 0, sizeof(*slot));
}

/*
 * Gives back every slot's picture.
 */
static void
xe_overlay_slots_free(
	struct xe_overlay *overlay)
{
	unsigned index;

	/* Each slot in use. */
	for (index = 0U;
	     index < XE_OVERLAY_SLOTS;
	     index++)
		xe_overlay_slot_free(overlay, &overlay->slot[index]);
}
