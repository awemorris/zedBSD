/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The zero-copy flips of the resident output (present.c, which says
 * when a frame goes zero-copy and when it is copied).
 *
 * A shared frame the resident output's plane can scan out where it lies
 * (its byte order, its extent, its row pitch, a page-aligned start, every
 * byte the plane reads inside its storage) is bound into the GGTT's
 * display window, aligned and guarded as a scanout buffer, with a share
 * reference that keeps its backing alive, and the plane is flipped to it
 * with the frame's pitch and byte order.  Any other frame, and one that
 * could not be bound, is copied by the GPU into the panel's back buffer.
 * Up to I915_PRESENT_DIRECT_SLOTS frames stay bound; the one used longest
 * ago that the plane does not show gives its place up.
 *
 * The presenting thread describes the frame
 * (drv_i915_present_direct_describe()); the request worker, inside the
 * display window, binds it and flips (drv_i915_present_direct_show()); the
 * presenting thread then waits for that flip to latch before the
 * presentation returns, since the session takes the frame shown before
 * back as soon as it does.
 */

#ifndef DRIVERS_GPU_I915_DISPLAY_PRESENT_DIRECT_H
#define DRIVERS_GPU_I915_DISPLAY_PRESENT_DIRECT_H

#include <stdint.h>

struct gpu_display_present;
struct i915_display;
struct i915_gem_object;

/* How many presented frames may be bound for direct scanout at once. */
#define I915_PRESENT_DIRECT_SLOTS		4U

/* The bytes of a GGTT page. */
#define I915_PRESENT_DIRECT_PAGE_BYTES		4096U

/*
 * The surface alignment of a linear surface (256 KiB, in pages), the
 * scratch pages kept on each side of a scanout binding, and the unit of a
 * linear surface's stride, in bytes.
 *
 * Values referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_fb.c
 * (intel_linear_alignment, intel_fb_stride_alignment) and
 * drivers/gpu/drm/i915/gem/i915_gem_domain.c (VTD_GUARD, which
 * i915_gem_object_pin_to_display_plane applies).
 */
#define I915_PRESENT_DIRECT_ALIGN_PAGES		64U
#define I915_PRESENT_DIRECT_GUARD_PAGES		168U
#define I915_PRESENT_DIRECT_STRIDE_UNIT		64U

/*
 * The longest row a frame scanned out directly may have, in bytes: the
 * linear limit of display 11 and 12 (display 13 takes 128 KiB), which no
 * frame of a panel's width comes near.
 *
 * Value referenced: Linux v6.8.12
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (skl_plane_max_stride).
 */
#define I915_PRESENT_DIRECT_MAX_STRIDE		32768U

/*
 * One presented frame as the direct scanout check sees it: its extent,
 * row bytes and format (GPU_PIXEL_*), its byte offset in its storage, the
 * storage's bytes and the physical address of its first byte, whether it
 * was presented as a shared allocation (GPU_DISPLAY_PRESENT_BLOB), and the
 * highest physical address the display reaches.  A presented frame is
 * always linear: the presentation carries no tiling.
 */
struct i915_present_direct_frame {
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint64_t offset;
	uint64_t bytes;
	uint64_t physical;
	int shared;
	uint64_t max_address;
};

/*
 * One shared frame handed from the presenting thread to the request
 * worker, and what the worker did with it.
 *
 * It lives on the presenting thread's stack while the presentation is
 * queued.  source is the object whose backing the frame is (the exported
 * object behind an imported alias); reason, when the presenting thread
 * sets it, says why the frame is copied without a look (zero-copy flips
 * turned off); the worker sets it when the frame does not go zero-copy.
 */
struct i915_present_direct_request {
	/* The frame's storage and the frame. */
	struct i915_gem_object *source;
	struct i915_present_direct_frame frame;

	/* Why the frame was copied, or NULL while it may go, or went, zero-copy. */
	const char *reason;

	/* Nonzero when the plane was flipped to the frame itself (or shows it already). */
	int shown;

	/* The GPU copy's time when the frame was copied, in nanoseconds. */
	uint64_t copy_ns;
};

/*
 * One presented frame bound for direct scanout.
 *
 * A slot holds a share reference on the object whose backing it binds, so
 * the backing outlives the session's own destroy while the plane may read
 * it; the release gives the reference back.  A NULL source means a free
 * slot.
 */
struct i915_present_direct_slot {
	/* The object whose backing is bound, holding the slot's reference; NULL while the slot is free. */
	struct i915_gem_object *source;

	/* The first page of the backing bound and how many, and the first GGTT page they are bound at. */
	unsigned first_page;
	unsigned pages;
	unsigned ggtt_page;

	/* The frame's row pitch in bytes and byte order (nonzero: R, G, B, X), which the plane is given with it. */
	uint32_t stride;
	int rgbx;

	/* The surface address the plane is given. */
	uint32_t surf;

	/* The direct flip count of the slot's last use, which the eviction of the oldest compares. */
	uint64_t used;
};

/*
 * The zero-copy flips of the resident output.
 *
 * Part of the display (struct i915_display), zero at its start.  The
 * worker's fields change only on the request worker, inside the display
 * window (and at its end); the presenting thread's fields change only
 * under the display lease mutex, after the worker finished the
 * presentation's item.
 */
struct i915_present_direct {
	/*
	 * ==== The worker's ====
	 */

	/* The presented frames bound for direct scanout. */
	struct i915_present_direct_slot slot[I915_PRESENT_DIRECT_SLOTS];

	/* Direct flips armed; each slot's use is stamped with it. */
	uint64_t flips;

	/*
	 * The surface of the newest direct flip while the plane shows it, or
	 * is armed to show it; 0 while it shows a buffer of the driver's.
	 * The slot with that surface is never given up.
	 */
	uint32_t shown_surf;

	/*
	 * The surface of the frame scanned out directly that the newest flip
	 * took the plane from, until the worker sees that flip latched (no
	 * flip armed), or 0: the plane may still read it, so its slot is not
	 * given up either.
	 */
	uint32_t leaving_surf;

	/*
	 * How many times a flip of a buffer of the driver's took the plane
	 * from a frame scanned out directly: the session may take that frame
	 * back once the flip has latched, so the presenting thread waits for
	 * it when the count moved during its presentation.
	 */
	uint64_t left;

	/* Nonzero while the plane's control names the R, G, B, X order. */
	int ctl_rgbx;

	/* Nonzero once the boot logged the order changed from B, G, R, X, and back. */
	int order_changed_logged;
	int order_restored_logged;

	/*
	 * Shared frames of the resident output seen, why the last one was
	 * copied (NULL: it went zero-copy), whether that was logged since the
	 * window began or the last lease ended (so each lease logs its first
	 * frame's way), and the lines of the way logged in the boot.
	 */
	uint64_t frames;
	const char *path_reason;
	int path_logged;
	unsigned path_lines;

	/*
	 * ==== The presenting thread's ====
	 */

	/* Why zero-copy flips were given up for the rest of the boot, or NULL. */
	const char *disabled;

	/* The worker's count of flips that left a direct frame, as last seen. */
	uint64_t left_seen;

	/* Shared frames timed, and since the last timing line: how many, how many zero-copy, the copies' and the waits' time. */
	uint64_t timed_frames;
	uint32_t timed;
	uint32_t timed_direct;
	uint64_t copy_ns;
	uint64_t wait_ns;
};

/*
 * ==== The arithmetic (host-tested) ====
 */

/* Reports why a frame cannot be scanned out directly by the plane, or NULL with the pages of its storage the plane reads and their byte order. */
const char *drv_i915_present_direct_check(const struct i915_present_direct_frame *frame, uint32_t plane_width, uint32_t plane_height, unsigned *first_page, unsigned *pages, int *rgbx);

/*
 * ==== The presenting thread (the display lease mutex held) ====
 */

/* Describes a shared frame for the worker, with the reason it is copied without a look. */
void drv_i915_present_direct_describe(struct i915_display *display, struct i915_present_direct_request *request, struct i915_gem_object *storage, const struct gpu_display_present *present);

/* Reports nonzero when the presentation's flip must latch before it returns. */
int drv_i915_present_direct_must_wait(struct i915_display *display, const struct i915_present_direct_request *request);

/* Gives zero-copy flips up for the rest of the boot. */
void drv_i915_present_direct_disable(struct i915_display *display, const char *why);

/* Sums a shared frame's copy and wait times and logs them now and then. */
void drv_i915_present_direct_time(struct i915_display *display, const struct i915_present_direct_request *request, uint64_t wait_ns);

/*
 * ==== The request worker (inside the display window) ====
 */

/* Readies the flips for a new lighting: the plane shows a buffer of the driver's in its own order. */
void drv_i915_present_direct_begin(struct i915_display *display);

/* Flips the plane to a frame where it lies when it can (idle: no flip is armed). */
int drv_i915_present_direct_show(struct i915_display *display, struct i915_present_direct_request *request, int idle);

/* Records a flip of a buffer of the driver's, with the plane control it wrote. */
void drv_i915_present_direct_left(struct i915_display *display, uint32_t plane_ctl);

/* Logs the way a shared frame was shown when it changed. */
void drv_i915_present_direct_path(struct i915_display *display, const struct i915_present_direct_request *request);

/* Gives back every frame the plane does not show, at the end of a lease. */
void drv_i915_present_direct_unshown(struct i915_display *display);

/* Takes the plane off the frames at the end of the window and gives them back. */
void drv_i915_present_direct_end(struct i915_display *display);

#endif /* DRIVERS_GPU_I915_DISPLAY_PRESENT_DIRECT_H */
