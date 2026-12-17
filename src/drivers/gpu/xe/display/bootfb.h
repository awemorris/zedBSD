/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot framebuffer display of an xe node (bootfb.c).
 *
 * The firmware lit the panel and its plane keeps scanning out the
 * framebuffer the loader handed over, which lies in the GPU's stolen
 * memory.  Until the driver drives the display engine itself, the node
 * offers one display on that framebuffer: every presented frame is copied
 * by the CPU from the frame's memory into the framebuffer, at the
 * resolution the firmware chose.  A device whose framebuffer cannot be
 * used this way has no display.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_BOOTFB_H
#define DRIVERS_GPU_XE_DISPLAY_BOOTFB_H

#include <stdint.h>

struct drv_gpu_ops;
struct kern_boot_framebuffer;
struct xe_device;

/* The refresh the display reports: the firmware's mode is not read, and laptop panels run at 60 Hz. */
#define XE_BOOTFB_REFRESH_MILLIHZ	60000U

/* The largest framebuffer side the display takes. */
#define XE_BOOTFB_MAX_SIDE		8192U

/*
 * What the firmware's framebuffer is, as the display uses it.
 *
 * Filled from the boot handoff by drv_xe_bootfb_layout(); every field is
 * in bytes unless it says pixels.
 */
struct xe_bootfb_layout {
	/* The visible extent in pixels, and the bytes from one row to the next. */
	uint32_t width;
	uint32_t height;
	uint32_t fb_stride_bytes;

	/* Nonzero when a pixel is R, G, B, X in memory; zero for B, G, R, X. */
	int rgbx;

	/* The physical start and the bytes the visible rows span. */
	uint64_t fb_physical;
	uint64_t fb_bytes;
};

/*
 * ==== The device (device.c, node.c and session.c call these) ====
 */

/*
 * Prepares the display on the firmware's framebuffer while the device is
 * brought up: the framebuffer the loader handed over, lying in the usable
 * stolen memory, scanned out by a plane whose GGTT range the start kept.
 * Returns 0 with the display ready, or the reason the device has none.
 */
int
drv_xe_bootfb_init(
	struct xe_device *device);

/* Binds the display and scanout operations into a node's table when the device has the display. */
void
drv_xe_bootfb_bind_ops(
	struct xe_device *device,
	struct drv_gpu_ops *ops);

/* Reports nonzero when the device has the display. */
int
drv_xe_bootfb_ready(
	const struct xe_device *device);

/* Ends the lease a closing session still holds. */
void
drv_xe_bootfb_session_close(
	struct xe_device *device,
	void *session);

/*
 * Rests the panel's display for a system sleep: under the lease mutex the
 * panel's hold (XE_HOLD_PANEL in display_quiesced) is set, then the
 * native display sleeps (drv_xe_native_sleep()).  While held, a claim's
 * clear of the framebuffer and the copy of a failed native display are
 * recorded and the console's surface is EBUSY.  Without the display
 * nothing is done.  May sleep.
 */
void
drv_xe_bootfb_sleep(
	struct xe_device *device);

/*
 * Wakes the panel's display after a system sleep, under the lease mutex:
 * the native display's wake (drv_xe_native_wake()), then the recorded
 * claim's clear and a failed native display's copy of the last frame (one
 * each), then the panel's hold cleared; then, when a lease ended while
 * held and no session holds the display now, the text console is resumed
 * again (kern_text_resume()).  Returns the native display's wake's error,
 * or 0; without the display 0.  May sleep.
 */
int
drv_xe_bootfb_wake(
	struct xe_device *device);

/* Removes the framebuffer's view and forgets the display; nothing may use it any more. */
void
drv_xe_bootfb_fini(
	struct xe_device *device);

/*
 * ==== Ungated presentation (the display operations' table holds this) ====
 *
 * The presentations of each display -- the panel's and each external
 * output's -- are numbered by one count of the display, from 1, that never
 * goes back: a claim does not reset it, so a number names one presentation
 * or commit of the display for the whole boot.  A presentation (and a
 * commit, which the panel numbers from the same count) leaves its number in
 * the request.  The panel's present still waits, under the lease mutex,
 * for the flip before it to latch (and a frame scanned out where it lies
 * for its own), as it did under the open's admission; so the adoption wait
 * answers at once.  The cursor operations check the panel's lease under
 * the native display's cursor lock (native.h), never the lease mutex, and
 * the lease mutex is taken before the cursor lock when both are held.
 */

/*
 * Answers the core's wait for the adoption of an ungated presentation or
 * commit (the display adoption_wait operation, with its arguments: the
 * device, the session, the lease and the number the present or commit
 * left), without waiting.
 *
 * Input: lease, the lease the presentation was made under; *sequence, its
 * number (kept as it is); adopted, NULL (a presentation) or where the
 * highest adopted number goes.
 *
 * Output: *adopted, when not NULL: the highest number of the display that
 * is adopted with every lower one.  For the panel, the number of the
 * newest presentation or commit whose flip or update has been seen latched
 * (a look at the live surface without waiting: drv_xe_native_wait() with
 * no time), else the number before it, which the presentation waited for;
 * for the copies onto the firmware's framebuffer, the newest number.  For
 * an external output, the number asked about (its presentation returned
 * once its flip was armed, as i915's second output answers).
 *
 * Returns 0, or EBUSY when the session does not hold that lease of the
 * panel or of an external output now (the lease ended since the
 * presentation).  Takes the lease mutex for the panel; may sleep for it.
 */
int
drv_xe_bootfb_adoption_wait(
	void *opaque,
	void *private_session,
	uint64_t lease,
	uint64_t *sequence,
	uint64_t *adopted);

/*
 * ==== The arithmetic (host-tested) ====
 */

/* Checks the boot handoff's framebuffer and lays out the display's use of it. */
int
drv_xe_bootfb_layout(
	const struct kern_boot_framebuffer *fb,
	struct xe_bootfb_layout *layout);

/* Reports nonzero when the visible rows lie wholly inside a range of bus addresses. */
int
drv_xe_bootfb_inside(
	const struct xe_bootfb_layout *layout,
	uint64_t first,
	uint64_t bytes);

/* Clips a presented frame to the framebuffer; reports the extent that is copied. */
int
drv_xe_bootfb_clip(
	const struct xe_bootfb_layout *layout,
	uint32_t width,
	uint32_t height,
	uint32_t *copy_width,
	uint32_t *copy_height);

/* Reports nonzero when a frame of the presented format needs its red and blue swapped on the framebuffer. */
int
drv_xe_bootfb_swap(
	const struct xe_bootfb_layout *layout,
	uint32_t format);

/* Copies one row of pixels to the framebuffer, swapping red and blue when asked. */
void
drv_xe_bootfb_copy_row(
	volatile uint32_t *destination,
	const uint32_t *source,
	uint32_t columns,
	int swap);

#endif /* DRIVERS_GPU_XE_DISPLAY_BOOTFB_H */
