/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Optional native display operations, independent of a rendering command ABI.
 */

#ifndef DRIVERS_GPU_DISPLAY_H
#define DRIVERS_GPU_DISPLAY_H

#include <uapi/gpu-display.h>

#include <stdint.h>

struct gpu_image_descriptor;
struct kern_boot_framebuffer;

/*
 * Immutable display operations shared by every instance of one GPU backend.
 * The core passes validated kernel request copies and resolves presentation
 * storage before calling the backend. No callback runs under a core spinlock.
 * The backend owns lease arbitration, frame timing and scanout lifetimes.
 */
struct drv_gpu_display_ops {
	int (*query)(void *, void *, struct gpu_display_info *);
	int (*mode)(void *, void *, struct gpu_display_mode *);
	int (*claim)(void *, void *, struct gpu_display_claim *);
	int (*release)(void *, void *, const struct gpu_display_release *);
	int (*present)(void *, void *, void *, struct gpu_display_present *);
	int (*wait)(void *, void *, struct gpu_display_wait *);

	/*
	 * Optional IRQ-safe sequence snapshot, independent of the controller mutex.
	 * It neither sleeps, allocates, clears events nor issues hardware commands.
	 * The file retains the backend session even when unregister makes it offline.
	 * A driver-owned sequence starts at one and never wraps; overflow is terminal
	 * EOVERFLOW. The sequence belongs to the device, the same for every open.
	 * Event publication calls drv_gpu_display_changed() with the new sequence
	 * outside its short lock, through a registration handle that its teardown
	 * keeps alive until the publication can no longer run.
	 */
	int (*events)(void *, void *, uint64_t *);

	/*
	 * GPU_CAP_DISPLAY_CONTROL: both, or neither.  power gets a checked request
	 * (state ON, OFF or SUSPEND, reserved zero) from a writable open, inside the
	 * ordinary admission; refresh gets one from a readable open outside it, with
	 * timeout_ns bounded by the core, and may sleep that long.  When the driver
	 * has no refresh_arm, refresh is also called by the core's refresh watcher,
	 * a thread of the device, with a NULL session, to wait for the boundaries
	 * that end GPU_DISPLAY_FENCE refresh registrations.
	 */
	int (*power)(void *, void *, const struct gpu_display_power *);
	int (*refresh)(void *, void *, struct gpu_display_refresh *);

	/*
	 * Optional cursor plane (GPU_DISPLAY_HAS_CURSOR on an output): all three,
	 * or none.  Each gets a checked request from a writable open, inside the
	 * ordinary admission unless the backend declares DRV_GPU_DISPLAY_UNGATED
	 * or DRV_GPU_DISPLAY_CURSOR_UNGATED, and checks this open's lease before
	 * any side effect.
	 * cursor_set also gets the resolved storage object, whose bounds the core
	 * checked, and copies the image before it returns; none of them waits for
	 * the refresh boundary that shows the change.
	 */
	int (*cursor_set)(void *, void *, void *, const struct gpu_display_cursor_image *);
	int (*cursor_move)(void *, void *, const struct gpu_display_cursor_move *);
	int (*cursor_hide)(void *, void *, const struct gpu_display_cursor_hide *);

	/*
	 * Optional ungated presentation (DRV_GPU_DISPLAY_UNGATED in flags):
	 * adoption_wait and the flag come together.  Then present, wait, the
	 * three cursor operations, commit and overlay_info run outside the
	 * open's ordinary admission, at the same time as each other and as
	 * admitted operations on the same open.  A resource the core passes
	 * stays pinned (its destruction waits) only while the callback runs, so
	 * the backend takes its own reference to anything it keeps.  present
	 * records the frame without waiting for the refresh boundary and leaves
	 * the record's number in sequence; the core then calls adoption_wait
	 * with the lease and that number, holding neither a pin nor a lock, and
	 * it waits for the adoption and puts the number the caller sees in
	 * *sequence and, when adopted is not NULL, the highest adopted number in
	 * *adopted.  PRESENT_SYNC and COMMIT wait for their dependencies before
	 * any resource is looked up.
	 */
	int (*adoption_wait)(void *, void *, uint64_t, uint64_t *, uint64_t *);
	uint32_t flags;

	/*
	 * Optional overlay planes (GPU_DISPLAY_HAS_OVERLAYS on an output): both
	 * or neither, and commit needs DRV_GPU_DISPLAY_UNGATED.  commit gets a
	 * checked request from a writable open (defined flags, distinct planes,
	 * the primary named for COMMIT_WAIT, every named image inside its
	 * storage) with objects[i] the pinned storage of planes[i] when it names
	 * an IMAGE (NULL otherwise) and images[i] the descriptor its import
	 * carried (the tiling, stride, offset and layout parameter the exporting
	 * device gave; NULL for a plane without an image or storage without a
	 * descriptor), valid while the callback runs; a plane of a layout other
	 * than linear rows names its descriptor's stride and offset, and the
	 * backend bounds it by the layout.  It records without waiting, fills
	 * each plane's result, sequence and adopted, and the core waits through
	 * adoption_wait for COMMIT_WAIT.  overlay_info gets a checked request
	 * from a readable open.
	 */
	int (*commit)(void *, void *, void *const *, const struct gpu_image_descriptor *const *, struct gpu_display_commit *);
	int (*overlay_info)(void *, void *, struct gpu_display_overlay_info *);

	/*
	 * Optional push of refresh boundaries, with GPU_CAP_DISPLAY_CONTROL.  The
	 * core calls refresh_arm(private, display_id, 1) in a thread, without its
	 * locks, after a refresh registration of the output is armed, and
	 * refresh_arm(private, display_id, 0) after a cancel leaves the output
	 * none; calls for one device do not overlap.  While armed, the driver calls
	 * drv_gpu_display_refreshed() at each boundary of the output, with the
	 * count refresh reports; when that returns zero the driver may stop until
	 * the next arm.  A nonzero return from an arm refuses the registration.
	 * Without refresh_arm the core waits for the boundaries with refresh.
	 */
	int (*refresh_arm)(void *, uint32_t, unsigned);

	/*
	 * Optional: the output's EDID (GPU_DISPLAY_EDID).  It gets a checked
	 * request from a readable open, inside the ordinary admission, with data
	 * zeroed; it copies at most GPU_DISPLAY_EDID_MAX bytes of the EDID it
	 * keeps for the output's generation into data and sets length (whole
	 * blocks) and total.  It neither reads the sink nor sleeps on hardware.
	 * Without it the core answers EOPNOTSUPP.
	 */
	int (*edid)(void *, void *, struct gpu_display_edid *);

	/*
	 * Optional: whether the screen the platform handed over at boot is this
	 * device's and shown as it was (the text console draws on it again if
	 * exactly one device says so).  The core calls it in thread context
	 * with its console mutex held, when no display lease is held in the
	 * system and the text console is off the display; the device is kept
	 * from being removed, and none of the core's other locks is held.
	 * The core asks a device the GPU has failed on (drv_gpu_report_error())
	 * as well, since its display often runs apart from the GPU: the driver
	 * answers from the display's own state and does not wait for the GPU,
	 * and EBUSY when the failure stopped the display too.  A device being
	 * withdrawn or reset is not asked and counts as busy; the core asks
	 * again when a reset succeeds.
	 * Returns 0 with the screen the device scans out now in surface (the
	 * processor address it decodes, the boot's pixel format and pitch, the
	 * visible size; the core compares all of these with the boot screen,
	 * the byte size aside), when the screen is the device's, is scanned out
	 * again exactly as it was at boot, and no other user holds the memory;
	 * ENODEV when the boot framebuffer is not this device's, or when the
	 * driver draws the console itself (kern_text_snapshot() onto its own
	 * scanout while no lease is held) or never shows the boot framebuffer
	 * again; EBUSY when it is the device's but is not shown again or the
	 * memory was used for something else; EINPROGRESS when the driver has
	 * begun to show the boot framebuffer again (or is doing so), so the
	 * answer is not yet 0: it calls drv_gpu_console_ready() when it is
	 * done, and the core asks again then and does not log this answer.
	 * A driver that reuses the memory (a ghci scan-out, say) answers EBUSY
	 * or ENODEV, never 0, and a driver with no operation at all stops every
	 * other device from bringing the console back, so each display driver
	 * adds one.  A driver whose lease-free present (GPU_PRESENT without a
	 * lease) moves the console off the display does not answer 0 unless
	 * that present is counted as a lease (ENODEV and EBUSY are fine).
	 * When a latch, a held picture or a return under way makes the answer 0
	 * later, the driver tells the core with drv_gpu_console_ready().  drv_gpu_console_answer()
	 * orders the usual four facts into the answer, and
	 * drv_gpu_boot_framebuffer() fills surface.
	 */
	int (*console_surface)(void *, struct kern_boot_framebuffer *);
};

/* drv_gpu_display_ops.flags: presentation and the cursor bypass the open's admission. */
#define DRV_GPU_DISPLAY_UNGATED	1U

/*
 * drv_gpu_display_ops.flags: the backend shows a primary turned by 180
 * degrees (GPU_DISPLAY_PRESENT_ROTATE_180, GPU_DISPLAY_PLANE_ROTATE_180) on
 * the outputs whose query reports GPU_DISPLAY_ROTATE_180, and refuses the
 * turn with EOPNOTSUPP on any other.  Without it the core refuses the turn
 * before the backend sees the request.
 */
#define DRV_GPU_DISPLAY_ROTATE_180	2U

/*
 * drv_gpu_display_ops.flags: the backend stacks a shown overlay below the
 * primary (GPU_DISPLAY_PLANE_BELOW), blending the primary over it with its
 * premultiplied alpha.  Without it the core refuses BELOW with EOPNOTSUPP
 * before the backend sees the commit, and GPU_DISPLAY_OVERLAY_INFO does not
 * report GPU_DISPLAY_OVERLAY_BELOW, so no backend ignores the flag.
 */
#define DRV_GPU_DISPLAY_PLANE_BELOW	4U

/*
 * drv_gpu_display_ops.flags: the three cursor operations alone run outside
 * the open's ordinary admission, at the same time as each other and as
 * admitted operations on the same open (a gated present that waits for its
 * refresh among them), as under DRV_GPU_DISPLAY_UNGATED.  The backend
 * serializes them itself and checks the lease under its own lock.  A
 * cursor that shares its open with the primary's presentation then does
 * not wait for each frame's flip.  Presentation stays gated, so no
 * adoption_wait is needed.
 */
#define DRV_GPU_DISPLAY_CURSOR_UNGATED	8U

/*
 * The facts one display driver collects, under its own lock, to answer the
 * console_surface display operation.
 *
 * One is built on the stack for one answer and read by
 * drv_gpu_console_answer() only.
 */
struct gpu_console_scan {
	/* Nonzero when the boot framebuffer is this device's. */
	unsigned on_device;

	/* Nonzero when a display lease of this device is held. */
	unsigned leased;

	/* Nonzero when the display is broken, stopped, or its output is lost. */
	unsigned failed;

	/*
	 * Nonzero when the output scans out the boot framebuffer at the boot
	 * address, mode, stride and format, with no cursor or overlay left.
	 */
	unsigned shows_boot;
};

/*
 * Orders a driver's four facts into the answer of the console_surface
 * display operation: ENODEV when the boot framebuffer is not the device's,
 * EBUSY when a lease is held, the display failed, or the boot framebuffer is
 * not shown as it was, and 0 otherwise.  The caller fills surface with
 * drv_gpu_boot_framebuffer() when it answers 0.
 */
int drv_gpu_console_answer(const struct gpu_console_scan *scan);

/*
 * Tells whether the boot framebuffer lies wholly inside [base, base + bytes).
 *
 * Returns 1 when [physical_base, physical_base + size) is inside; 0 when it
 * is not, when the framebuffer's size or bytes is zero, or when either range
 * wraps.
 */
int drv_gpu_console_within(const struct kern_boot_framebuffer *screen, uint64_t base, uint64_t bytes);

#endif
