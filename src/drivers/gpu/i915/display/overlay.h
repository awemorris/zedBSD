/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane of the resident output (overlay.c, which says how a
 * commit shows an NV12 picture under or over the desktop).
 *
 * A commit is checked and numbered by the committing thread under the
 * display lease mutex (drv_i915_overlay_display_commit()); the request
 * worker, inside the display window, binds the picture into the GGTT's
 * display window and writes the planes (drv_i915_overlay_frame()).  The
 * pictures stay bound in up to I915_OVERLAY_SLOTS slots, each with a
 * share reference on the object whose backing it binds; the one used
 * longest ago that the planes neither show nor may still read gives its
 * place up.
 */

#ifndef DRIVERS_GPU_I915_DISPLAY_OVERLAY_H
#define DRIVERS_GPU_I915_DISPLAY_OVERLAY_H

#include <stdint.h>

#include <uapi/gpu-display.h>

#include "xd-planes.h"

struct gpu_display_commit;
struct gpu_display_overlay_info;
struct gpu_image_descriptor;
struct i915_device;
struct i915_display;
struct i915_gem_object;

/* How many overlay pictures may stay bound in the display window at once. */
#define I915_OVERLAY_SLOTS		24U

/*
 * One overlay picture bound for the planes.
 *
 * A slot holds a share reference on the object whose backing it binds, so
 * the backing outlives the session's own destroy while the planes may
 * read it; its release gives the reference back.  A NULL source means a
 * free slot.
 */
struct i915_overlay_slot {
	/* The object whose backing is bound, holding the slot's reference; NULL while the slot is free. */
	struct i915_gem_object *source;

	/* The first page of the backing bound and how many, the alignment asked for, and the first GGTT page. */
	unsigned first_page;
	unsigned pages;
	unsigned align_pages;
	unsigned ggtt_page;

	/* The GGTT address of the first page bound: the picture's Y half. */
	uint32_t surf;

	/* The overlay's count of binds at the slot's last use, which the eviction of the oldest compares. */
	uint64_t used;
};

/*
 * The overlay picture a commit records, handed from the committing thread
 * to the worker.
 *
 * shown 0 hides the picture (and the other fields are unused).  The
 * picture (width by height luma pixels) lies in source (the backing of
 * the committed image) from offset, bytes long, at pitch, in Y tiles or
 * linear rows, its CbCr half
 * uv_offset bytes after its Y half; the source rectangle is shown at the
 * destination, below the desktop or over it, in a colour space
 * (I915_XD_PLANES_BT*) and range; clean asks for its cache lines to be
 * written back first (a commit naming it as a new image).  The worker
 * says what it did: the
 * plan's refusal (I915_XD_PLANES_*), and the arrangement it left.
 */
struct i915_overlay_request {
	int shown;
	int below;
	struct i915_gem_object *source;
	uint64_t offset;
	uint64_t bytes;
	uint32_t width;
	uint32_t height;
	int tiled;
	uint32_t pitch;
	uint32_t uv_offset;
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
	int clean;
	unsigned refused;
	unsigned arrangement;
};

/*
 * The overlay plane of the resident output.
 *
 * Part of the display (struct i915_display), zero at its start.  The
 * worker's fields change only on the request worker, inside the display
 * window (and at its ends); the committing thread's fields only under the
 * display lease mutex.  active is written by the worker and read by the
 * committing thread once the worker finished its item.
 */
struct i915_overlay {
	/*
	 * ==== The worker's ====
	 */

	/* The pictures bound for the planes, and the binds made (each slot's use is stamped with it). */
	struct i915_overlay_slot slot[I915_OVERLAY_SLOTS];
	uint64_t binds;

	/* The arrangement of the planes the last update left. */
	struct i915_xd_planes_state state;

	/*
	 * The slot surface the planes show, or are armed to show (0: none),
	 * and the one the newest update took them from, until the worker sees
	 * that update latched: neither slot is given up.
	 */
	uint32_t shown_surf;
	uint32_t leaving_surf;

	/*
	 * Nonzero while the planes are in an arrangement other than none (the
	 * picture shown, or the planes left so by an update that did not
	 * latch).
	 */
	int active;

	/* Updates written, slots evicted, binds that found no room, windows whose end dropped a picture. */
	unsigned updates;
	unsigned evictions;
	unsigned no_room;
	unsigned dropped;

	/* The lines the log gave to the arrangements and refusals in the boot. */
	unsigned log_lines;

	/* The update being made and its plan, kept off the worker's stack. */
	struct i915_xd_planes_update update;
	struct i915_xd_planes_plan plan;

	/*
	 * ==== The committing thread's ====
	 */

	/* The serial last recorded for each plane; a claim makes them 0 (a lease counts from 1). */
	uint64_t serial[1 + GPU_DISPLAY_OVERLAY_MAX];

	/*
	 * The overlay's recorded state: whether a picture is recorded shown,
	 * and the picture (its source is the backing a slot keeps bound while
	 * it is shown).
	 */
	int recorded;
	struct i915_overlay_request record;

	/*
	 * The worker's count of windows whose end dropped a picture, as the
	 * committing thread last saw it: when it moved, the recorded picture's
	 * slot went back, so the record is forgotten (a commit names its image
	 * again).
	 */
	unsigned dropped_seen;

	/* Why overlays were given up for the rest of the boot, or NULL. */
	const char *given_up;

	/*
	 * Nonzero while the newest update a commit armed was not yet seen
	 * latched: a latch that does not come gives the overlays up.
	 */
	int armed;

	/* Commits recorded and refused, for the log. */
	uint64_t commits;
	uint64_t refusals;
};

/*
 * ==== The display operations ====
 */

/* Changes the planes of the resident output (the display commit operation). */
int drv_i915_overlay_display_commit(void *device, void *session, void *const *objects, const struct gpu_image_descriptor *const *images, struct gpu_display_commit *request);

/* Reports the overlay plane's limits (the display overlay info operation). */
int drv_i915_overlay_display_info(void *device, void *session, struct gpu_display_overlay_info *request);

/*
 * ==== The lease (the display lease mutex held) ====
 */

/* Tells whether the resident output offers its overlay plane now. */
int drv_i915_overlay_available(struct i915_display *display);

/* Starts a new lease's overlay: no serial recorded, no picture recorded. */
void drv_i915_overlay_claim(struct i915_display *display);

/* Takes the picture off the planes at a lease's end, before the output holds its last picture. */
void drv_i915_overlay_lease_end(struct i915_device *device);

/* Notes that the flip a commit armed did not latch: the overlays are given up. */
void drv_i915_overlay_latch_failed(struct i915_display *display);

/*
 * ==== The request worker (inside the display window) ====
 */

/* Shows, moves or hides the overlay picture, with the desktop on a new buffer or the one shown. */
int drv_i915_overlay_frame(struct i915_display *display, struct i915_overlay_request *request, uint32_t surface, uint32_t pitch, int rgbx, uint32_t *plane_ctl);

/* Readies the overlay for a new lighting: the planes show the desktop alone. */
void drv_i915_overlay_window_begin(struct i915_display *display);

/* Takes the picture off the planes at the window's end and gives every picture back. */
void drv_i915_overlay_window_end(struct i915_display *display);

/* Gives back every picture the planes neither show nor may still read (a lease's end). */
void drv_i915_overlay_unshown(struct i915_display *display);

#endif /* DRIVERS_GPU_I915_DISPLAY_OVERLAY_H */
