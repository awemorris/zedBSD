/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane of the panel (overlay.c): an NV12 picture, a decoded
 * video frame, shown by the display engine under the desktop or over it
 * instead of being composed into the desktop's frame.
 *
 * Only the panel (display 1, pipe A, the native display's) has it; an
 * external output has none.  It is offered while the native display flips
 * the panel's frames, the overlays were not given up, and no external
 * output is lit (the second pipe takes half of the display buffer, and its
 * split keeps pipe A's first plane alone).
 *
 * A commit (GPU_DISPLAY_COMMIT) of the lease holder names the primary
 * (plane 0, the desktop's frame, optional) and overlay 1 (the picture).
 * The panel's display operation (bootfb.c) checks the lease and the
 * generation under the lease mutex and calls drv_xe_overlay_display_commit()
 * with the mutex held; the commit's number comes from the panel's one count
 * that presentations share (bootfb.c).  The commit then, in this order:
 *
 *  1. checks each named state (overlay 1 only; NV12 in Tile4 or linear
 *     rows as the image's descriptor says, inside its object; the source
 *     inside the picture; the destination inside the pipe; BELOW only for
 *     the overlay) and drops a state whose serial is not above the plane's
 *     last recorded one (GPU_DISPLAY_PLANE_DROPPED);
 *  2. binds a newly named picture into a slot (a share reference on its
 *     object, its Y and CbCr halves in the GGTT: a Tile4 picture through a
 *     display page table, a linear one directly);
 *  3. plans the planes (planes.h): NONE, UNDER or OVER, the display
 *     buffer's split, the watermarks, the scaler; ENOSPC when they do not
 *     fit, with nothing written;
 *  4. readies the primary's new frame when the primary names an image
 *     (native.h drv_xe_native_desktop_surface(): scanned out where it lies
 *     or copied into the buffer the plane does not show);
 *  5. has the native display write the update in one window before the
 *     vertical blank (native.h drv_xe_native_plane_update()), every plane's
 *     surface last, so every plane changes at the same vertical blank;
 *  6. with GPU_DISPLAY_COMMIT_WAIT, waits for that update to latch, so the
 *     adoption the core then asks for is answered at once.
 *
 * Like a presentation, a commit waits under the lease mutex for the flip or
 * update before it to latch (the native display's ungated form is the
 * minimal one: a present or a commit returns once its own update is armed,
 * a frame scanned out where it lies once it latched).  The desktop's frames
 * that later presentations flip go to whichever plane the arrangement put
 * the desktop on (plane 2 under the picture, plane 1 otherwise).
 *
 * The picture is taken off by itself (and the display sessions are told,
 * drv_gpu_display_overlay_lost()) when the native display fails, when an
 * external output is lit, and when the overlays are given up; at a
 * lease's end it is taken off before the plane goes back to the firmware's
 * framebuffer, and every picture is given back.  A commit that hides the
 * picture does not tell.
 *
 * Locking: struct xe_overlay's lock is taken after the panel's lease mutex
 * and after the external outputs' mutex, and before the native display's
 * plane lock; nothing under it takes the lease mutex or the outputs' mutex.
 * The native display's cursor lock may be taken under it (a failure of the
 * flips during a commit or a removal hides the cursor), never the other way
 * round.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_OVERLAY_H
#define DRIVERS_GPU_XE_DISPLAY_OVERLAY_H

#include <stdint.h>

#include <kern/lock.h>
#include <uapi/gpu-display.h>

#include "../xe.h"
#include "planes.h"

struct drv_gpu_device;
struct gpu_display_commit;
struct gpu_display_overlay_info;
struct gpu_display_plane_state;
struct gpu_image_descriptor;
struct xe_device;
struct xe_user_object;

/*
 * How many pictures may stay bound at once: a decoder's pool of pictures
 * cycles through the overlay, so each stays bound while the pool is
 * reused (as many as i915's display binds).
 */
#define XE_OVERLAY_SLOTS		24U

/* The overlay planes a commit may name: overlay 1 alone. */
#define XE_OVERLAY_PLANES		1U

/*
 * One picture bound for the planes.
 *
 * owner holds a share reference (drv_xe_user_object_hold()) on the
 * object whose pages are bound, so the pages outlive the session's own
 * destroy while the planes may read them; NULL is a free slot.  offset
 * and bytes are the picture's range in owner (its Y rows, then its CbCr
 * rows at uv_offset from offset), tile4 how it lies, ggtt_address the
 * address the Y plane's surface names (a Tile4 picture's display page
 * table, which starts with the picture's first page; a linear picture's
 * own first page), dpt the table (Tile4 only), used the overlay's bind
 * count at the slot's last use (the eviction takes the smallest).
 *
 * Kept in struct xe_overlay; changed under its lock.
 */
struct xe_overlay_slot {
	struct xe_user_object *owner;
	uint64_t offset;
	uint64_t bytes;
	int tile4;
	uint64_t ggtt_address;
	struct xe_object dpt;
	uint64_t used;
};

/*
 * The overlay's state as a commit records it: whether the picture is
 * shown (zero: every other field unused), whether it is under the desktop,
 * its slot, how it lies, its pitch in bytes, the CbCr half's offset from
 * the Y half in bytes, the picture's extent in luma pixels, the source and
 * destination rectangles (luma pixels; the destination in pipe pixels),
 * its colour space (GPU_IMAGE_NV12_BT601, _BT709 or _BT2020) and whether it
 * is full range.
 *
 * A value: copied, never shared.
 */
struct xe_overlay_picture {
	int shown;
	int below;
	unsigned slot;
	int tile4;
	uint32_t pitch;
	uint64_t uv_offset;
	uint32_t width;
	uint32_t height;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t dst_width;
	uint32_t dst_height;
	unsigned colorspace;
	int full_range;
};

/*
 * The overlay plane of one device's panel.
 *
 * Made by drv_xe_overlay_init() (device->overlay) and kept until
 * drv_xe_overlay_fini().  Every field but device and the GPU framework's
 * handle changes under lock; gpu changes under lock too, and is read
 * under it to tell the sessions.
 */
struct xe_overlay {
	struct xe_device *device;

	/* Orders the overlay's changes (the head of the file says where it sits among the display's locks). */
	struct mutex lock;

	/* The GPU framework's handle of the node, NULL before publication and after withdrawal. */
	struct drv_gpu_device *gpu;

	/* The pictures bound, and the binds made (each slot's use is stamped with it). */
	struct xe_overlay_slot slot[XE_OVERLAY_SLOTS];
	uint64_t binds;

	/* The serial last recorded for each plane (0 the primary); a claim makes them 0, a lease counts from 1. */
	uint64_t serial[1U + GPU_DISPLAY_OVERLAY_MAX];

	/* The picture recorded, and the arrangement the last update written left. */
	struct xe_overlay_picture record;
	struct xe_plane_arrangement arrangement;

	/* Why the overlays were given up for the rest of the boot, or NULL. */
	const char *given_up;

	/*
	 * Nonzero once a commit was recorded while the panel was held for a
	 * sleep or a power off (its result APPLIED, nothing written, no image
	 * bound); drv_xe_overlay_wake() tells the sessions the picture is
	 * lost and sets it 0.
	 */
	unsigned commit_held;

	/* Commits recorded and refused, updates written, slots evicted, for the log. */
	uint64_t commits;
	uint64_t refusals;
	uint64_t updates;
	uint64_t evictions;
};

/*
 * ==== The device (bootfb.c and node.c call these) ====
 */

/*
 * Makes the panel's overlay once the native display is ready (after
 * drv_xe_native_init() succeeded): no picture, no slot, no serial; nothing
 * is written to the hardware.  Sets device->overlay.
 *
 * Returns 0, ENODEV without the native display (device->overlay stays
 * NULL and every other function here then does nothing or answers
 * EOPNOTSUPP), or ENOMEM.  May sleep.
 */
int
drv_xe_overlay_init(
	struct xe_device *device);

/*
 * Forgets the overlay when the device stops: the picture is off the planes
 * already (the lease ended), every slot is given back and device->overlay
 * is NULL.  Without the overlay nothing is done.  May sleep.
 */
void
drv_xe_overlay_fini(
	struct xe_device *device);

/*
 * Keeps the GPU framework's handle of the node the overlay tells lost
 * pictures through (node.c, as for the external outputs): gpu at
 * publication, NULL before the withdrawal.  Without the overlay nothing is
 * done.
 */
void
drv_xe_overlay_publish(
	struct xe_device *device,
	struct drv_gpu_device *gpu);

/*
 * Reports nonzero when the panel offers its overlay plane now: the overlay
 * exists, the native display flips, the overlays were not given up and no
 * external output is lit.  The panel's query reports
 * GPU_DISPLAY_HAS_OVERLAYS, two planes and NV12 when it does.  Any thread
 * context; takes the overlay's lock.
 */
int
drv_xe_overlay_available(
	struct xe_device *device);

/*
 * ==== The lease (bootfb.c; the panel's lease mutex held) ====
 */

/* Starts a new lease's overlay: no serial recorded, no picture recorded. */
void
drv_xe_overlay_claim(
	struct xe_device *device);

/*
 * Changes the planes of the panel (the display commit operation), after
 * the caller checked the lease and the generation; see the head of the
 * file for the steps.
 *
 * Input: objects[i] the pinned storage of request->planes[i] when it
 * names an IMAGE (else NULL), images[i] the descriptor its import carried
 * (NULL for a plane without an image or storage without a descriptor),
 * both valid only during the call; request as the core checked it
 * (defined flags, distinct planes, the primary named for COMMIT_WAIT,
 * every named image inside its storage).
 *
 * Output: each named plane's result (GPU_DISPLAY_PLANE_APPLIED or
 * _DROPPED), and *recorded nonzero when at least one state was recorded
 * (the caller then gives the commit the panel's next number, else the last
 * one).  On an error nothing is recorded and nothing written.
 *
 * While the panel is held for a sleep or a power off
 * (drv_xe_display_held(device, XE_HOLD_PANEL)) the commit succeeds without
 * touching the hardware: the named planes' results are APPLIED, the
 * commit's number is adopted, no image is bound, and commit_held is set;
 * the wake or the power on tells the sessions the overlay picture is lost
 * (GPU_DISPLAY_EVENT_OVERLAY_LOST), and they commit it again.
 *
 * Returns 0, or:
 *   EOPNOTSUPP  the overlay is not offered now (drv_xe_overlay_available());
 *   EINVAL      a plane other than 0 and 1; an overlay image that is not
 *               NV12, has no descriptor, or lies outside its object as its
 *               layout reads it; an overlay source outside the picture or
 *               not even, a destination outside the pipe; SHOWN without
 *               IMAGE on a plane that has no image; a primary image whose
 *               layout the panel does not take;
 *   ENOSPC      the planes do not fit (drv_xe_planes_plan()), or no slot
 *               can be freed for a new picture;
 *   EIO         the update could not be written (the native display
 *               failed; the picture is taken off by itself).
 */
int
drv_xe_overlay_display_commit(
	struct xe_device *device,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request,
	int *recorded);

/*
 * Takes the picture off the planes at a lease's end, before the native
 * display points the plane back at the firmware's framebuffer: the update
 * of the arrangement NONE (the desktop alone on plane 1) is written and
 * waited for, then every slot is given back.  The sessions are not told
 * (the lease is over).  Without a picture shown only the slots are given
 * back.
 */
void
drv_xe_overlay_lease_end(
	struct xe_device *device);

/*
 * ==== Any thread (the overlay's lock taken inside) ====
 */

/*
 * Reports the overlay plane's limits (the display overlay info operation;
 * no lease needed): plane 1 of display 1 only (else ENOENT), the current
 * generation (else ESTALE, which the caller checks), the source and
 * destination limits of planes.h (XE_PLANES_NV12_*, the pipe's extent),
 * scaling up and down within the scaler's limits, and BELOW.  Returns 0,
 * EOPNOTSUPP while the overlay is not offered, or ENOENT.
 */
int
drv_xe_overlay_display_info(
	struct xe_device *device,
	struct gpu_display_overlay_info *request);

/*
 * Takes the picture off by itself before an external output is lit (the
 * outputs call it, their mutex held, before the display buffer is split
 * for the second pipe): the arrangement NONE is written and waited for, the
 * slots the planes no longer read are given back, and the sessions are
 * told.  Without a picture shown nothing is written.
 */
void
drv_xe_overlay_yield(
	struct xe_device *device);

/*
 * Tells the sessions the overlay picture is lost (the event of
 * GPU_DISPLAY_EVENT_OVERLAY_LOST) when a commit was recorded while the panel was
 * held (commit_held), and sets commit_held 0; else does nothing.  Called by
 * the panel's wake and power on, the lease mutex held.  Without the
 * overlay nothing is done.  Takes the overlay's lock.
 */
void
drv_xe_overlay_wake(
	struct xe_device *device);

/*
 * Takes the overlay's planes off when the native display fails (native.c
 * calls it from its failure, the lease mutex held or not): every plane but
 * the first is turned off directly (no window), the overlays are given up
 * for the boot, and the sessions are told.  The slots are given back once
 * the planes cannot read them (the failure's flip back latched).
 */
void
drv_xe_overlay_native_failed(
	struct xe_device *device);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Reads the overlay picture a commit names from its plane state and its
 * image's descriptor, and checks it.
 *
 * Input: state (the plane's state: flags, width and height of the image,
 * src and dst), image (the descriptor; NULL is EINVAL), object_bytes (the
 * bytes of the storage the image lies in), pipe_width and pipe_height.
 * Output: *picture (zeroed first; slot unset), with tile4 from the
 * descriptor's tiling (GPU_IMAGE_INTEL_TILE_4, or 0 for linear rows), the
 * pitch its stride, the CbCr offset its layout parameter's
 * (GPU_IMAGE_NV12_UV_OFFSET_*), its colour space and range from the layout
 * parameter, the rectangles from state, below from
 * GPU_DISPLAY_PLANE_BELOW.
 *
 * Returns 0, or EINVAL for: a format other than GPU_PIXEL_NV12; a tiling
 * other than linear and Tile4; a Tile4 picture xe_image_nv12_tile4_bytes()
 * refuses, or a linear one whose pitch is not a multiple of 64 or below
 * its width, or whose CbCr half (uv_offset + pitch * ceil(height / 2))
 * does not lie in the object from the descriptor's offset; a source not
 * inside the picture, odd, or outside XE_PLANES_NV12_*; an empty
 * destination or one not wholly inside the pipe; unknown layout
 * parameter bits (outside GPU_IMAGE_NV12_KNOWN_MASK) or a colour space
 * above GPU_IMAGE_NV12_BT2020.  Every sum is checked in 64 bits.
 */
int
drv_xe_overlay_picture_read(
	const struct gpu_display_plane_state *state,
	const struct gpu_image_descriptor *image,
	uint64_t object_bytes,
	uint32_t pipe_width,
	uint32_t pipe_height,
	struct xe_overlay_picture *picture);

/*
 * Picks the slot a new picture is bound into: the free slot with the
 * lowest index, else the one with the smallest used stamp whose
 * ggtt_address is neither shown nor leaving (the surfaces the planes show
 * or may still read; 0 names none).  Returns the slot's index, or
 * XE_OVERLAY_SLOTS when every slot is shown or leaving.
 */
unsigned
drv_xe_overlay_slot_pick(
	const struct xe_overlay_slot *slots,
	uint64_t shown,
	uint64_t leaving);

#endif /* DRIVERS_GPU_XE_DISPLAY_OVERLAY_H */
