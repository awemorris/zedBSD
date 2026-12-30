/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The flip display of a display 9 node.
 *
 * Display 9 (Gen9 and Gen9.5) keeps the mode the firmware
 * set: nothing here enables a pipe, a port, a clock or a power well.  At
 * the binding of the boot framebuffer display (bootfb.c) the firmware's
 * display registers are read without writing any of them; when exactly one
 * pipe is lit and its first plane scans out a linear XRGB8888 surface with
 * no rotation, offset, asynchronous flip, PSR or DC state in the way, two
 * buffers of that plane's extent and the cursor plane's two 64x64 buffers
 * are made in the GGTT's display window.
 *
 * A presentation then waits until the flip before it has latched (the
 * plane's live surface is that flip's surface), and shows the frame one of
 * two ways:
 *
 *   zero-copy  the frame itself is scanned out: a shared allocation the
 *              plane can read as it is (either 32-bit byte order, which
 *              the flip sets in the plane's control, at least the plane's
 *              extent, a row of a whole number of 64-byte
 *              units no longer than 32 KiB, a page-aligned start) is bound
 *              into the display window, aligned and guarded as a buffer of
 *              the driver's, with a reference that keeps its backing alive,
 *              and the plane is pointed at it.  The presentation waits for
 *              that flip to latch before it returns, so the frame shown
 *              before is no longer read when the session draws into it
 *              again.  Up to I915_XD9_FLIP_DIRECT_SLOTS frames stay bound;
 *              the one used longest ago that the plane does not show gives
 *              its place up.
 *   copied     any other frame, or one that could not be bound: the GPU
 *              copies it into the buffer the plane does not show, and the
 *              plane is pointed at that buffer.
 *
 * Either way the write of the plane's surface register arms the plane's
 * double-buffered registers (the stride with it, when it changes), which
 * take effect at the start of the next vertical blank, so a frame is
 * never shown while it is being drawn and every frame is shown for at
 * least one refresh.  The plane's flip-done interrupt wakes the waiter;
 * the waiter also reads the live surface every millisecond, so a missing
 * interrupt makes the waits coarser but never wrong.  The log says which
 * way the frames go whenever it changes, with the reason a frame was
 * copied.
 *
 * The pipe's cursor plane shows the lease holder's cursor in 64x64 ARGB:
 * an image is copied into the cursor buffer the plane does not show (an
 * unchanged image is not copied again), and a move writes the position
 * and the base, which takes effect at the next vertical blank.  Before
 * its first image the cursor is given its part of the display buffer and
 * its watermarks by the node's plan (xd9-node.c, xd9-outputs.c), which
 * moves the panel plane's part and watermarks from the firmware's to the
 * plan's.
 *
 * The end of a lease points the plane back at the firmware's surface, so
 * the text console is on the screen again.  A flip that does not latch
 * within I915_XD9_FLIP_LATCH_MS, a fault of the plane reading one of the
 * driver's buffers, or buffers the presenting session's space cannot map
 * give the flips up for the rest of the boot: the firmware's surface is
 * written back, the node's step falls to copy (xd9-step.h), and
 * bootfb.c copies every frame into the firmware's framebuffer as it did
 * before.
 *
 * Every function but the interrupt hook and the resume's check (which
 * only reads registers, with the worker parked) runs under the display's
 * lease mutex (bootfb.c), or before any session exists (the start).  The
 * lease mutex also keeps the display window to one user at a time: the
 * node pins its buffers under it (xd9-node.c).
 *
 * XXX: one device; the plane's size and format are the firmware's, so
 * only a mode the firmware set is shown.  A frame is assumed drawn by the
 * GPU, whose writes on display 9 bypass the LLC: one the CPU wrote is
 * shown as memory holds it, as when it was copied.
 */

#include "internal.h"
#include "xd9-step.h"
#include "xd9-flip.h"
#include "xd9-outputs.h"
#include "xd-io.h"
#include "xd-aux.h"
#include "xd-clock.h"
#include "xd-ddi.h"
#include "xd-dp.h"
#include "xd-panel.h"
#include "xd-pipe.h"
#include "xd-platform.h"
#include "xd-power.h"
#include "xd-takeover.h"
#include "xd-vbt.h"
#include "scanout.h"
#include <drivers/kapi/kcrt.h>

#include "../i915.h"
#include "../ggtt.h"
#include "../memory.h"
#include "../mmio.h"
#include "../perf.h"
#include "../ppgtt.h"
#include "../session.h"
#include "../sync.h"
#include "../vk/vk-blit.h"
#include "../intel/display-dpcd-xd.h"
#include "../intel/display-regs-xd9.h"

#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>

#include <uapi/errno.h>
#include <stddef.h>

/* The longest sleep for the flip-done interrupt before the surface is read again, in milliseconds (a tick at least). */
#define I915_XD9_FLIP_POLL_MS 1U

/* How many frames one timing line of the log sums up. */
#define I915_XD9_FLIP_TIMING_FRAMES	600U

/* Nanoseconds in a microsecond, for the timing lines. */
#define I915_XD9_FLIP_NS_PER_US		1000U

/* The bytes of a GGTT page, and the multiple of pages the display window is claimed in. */
#define I915_XD9_FLIP_PAGE_BYTES	4096U
#define I915_XD9_FLIP_WINDOW_UNIT	32U

/* The bytes of a pixel of the plane, of a frame and of the cursor. */
#define I915_XD9_FLIP_PIXEL_BYTES	4U

/* The cursor's side in pixels (its 64x64 mode) and its bytes. */
#define I915_XD9_CURSOR_SIDE		64U
#define I915_XD9_CURSOR_BYTES		(I915_XD9_CURSOR_SIDE * I915_XD9_CURSOR_SIDE * I915_XD9_FLIP_PIXEL_BYTES)

/*
 * How many lines the log gives to the changes between zero-copy and
 * copied flips in a boot, after which the changes are only counted in
 * the timing lines.
 */
#define I915_XD9_FLIP_PATH_LINES	32U

/*
 * One presented frame bound for direct scanout.
 *
 * A slot holds a share reference on the object whose backing it binds, so
 * the backing outlives the session's own destroy while the plane may read
 * it; the release gives the reference back (drv_i915_gem_share_put()).
 * Zero (no source) means a free slot.
 */
struct i915_xd9_flip_direct {
	/* The object whose backing is bound, holding the slot's reference; NULL while the slot is free. */
	struct i915_gem_object *source;

	/* The first page of the backing bound and how many, and the first GGTT page they are bound at. */
	unsigned first_page;
	unsigned pages;
	unsigned ggtt_page;

	/* The surface address the plane is given. */
	uint32_t surf;

	/* The flip count of the slot's last use, which the eviction of the oldest compares. */
	uint64_t used;
};

/*
 * The cursor plane of the flipped panel's pipe.
 *
 * Its two buffers are made by the start and kept until the display stops.
 * The image the lease holder set goes into the buffer the cursor's base
 * does not name; the image is composed in image first, so one that did
 * not change is not copied again.
 */
struct i915_xd9_flip_cursor {
	/* Nonzero once both buffers are made and pinned; each buffer made. */
	int made;
	int buffer_made[2];
	struct i915_scanout buffer[2];

	/* The buffer the cursor's base names. */
	unsigned front;

	/* Nonzero once the cursor has its part of the display buffer and its watermarks (they stay for the boot). */
	int planned;

	/* Whether the lease has an image, whether it asked for it shown, and whether the hardware shows it. */
	int has_image;
	int shown;
	int on;

	/* Where the image's top-left corner is, in the pipe's pixels. */
	int32_t x;
	int32_t y;

	/* Nonzero once the lease's first shown cursor was logged. */
	int logged;

	/* Images set and images copied in the lease, for the release's line. */
	uint64_t sets;
	uint64_t copies;

	/* The image being set, composed in the plane's B, G, R, A order. */
	uint32_t image[I915_XD9_CURSOR_SIDE * I915_XD9_CURSOR_SIDE];
};

/*
 * The flip display of the node.
 *
 * Made by the start before any session exists and kept until the display
 * stops.  From then on its fields change only under the display's lease
 * mutex, except the interrupt count and the completion, which the
 * interrupt handler touches.
 */
struct i915_xd9_flip {
	/* Nonzero while the flips are used: the readout allowed them and both buffers are pinned. */
	int ready;

	/*
	 * What the firmware's display is, the plane's raw stride and control
	 * the firmware set, and the control the plane was last given (the
	 * firmware's with the byte order of the surface it shows).
	 */
	struct i915_xd9_fw_readout readout;
	uint32_t firmware_stride;
	uint32_t firmware_control;
	uint32_t firmware_size;
	uint32_t control;

	/*
	 * Whether the last end of a lease put the panel's active mode back to
	 * the native one (a failure leaves the scaler on a smaller mode), and
	 * whether a flip back to the firmware's surface that did not latch
	 * left the plane on a buffer of the driver's.  The latter stays for
	 * the boot: nothing shows that the plane has left the buffer.
	 */
	int mode_restored;
	int kept;

	/* Saved panel mode, eDP link parameters, PPS delays, and VBT fallback for modeset/recovery. */
	uint32_t native_width;
	uint32_t native_height;
	uint32_t active_width;
	uint32_t active_height;
	struct i915_display_mode native_mode;
	unsigned edp_lanes;
	uint32_t edp_rate_khz;
	uint32_t saved_ddi_buf_ctl;
	uint32_t saved_pwm_ctl;
	struct i915_xd_pps_delays pps_delays;
	int has_vbt;
	struct i915_xd_vbt_panel vbt;
	int panel_is_off;

	/* Nonzero once the boot logged the plane's byte order changed from the firmware's, and given back to it. */
	int order_changed_logged;
	int order_restored_logged;

	/* The device, whose mutex guards the share references of the frames bound. */
	struct i915_device *device;

	/* The device's registers, their windows for the waits and for the interrupt handler, and GT memory. */
	struct i915_mmio *mmio;
	struct i915_xd_io io;
	struct i915_xd_io irq_io;
	struct i915_gt_mem *gm;

	/* The two buffers; the plane shows the firmware's surface, the armed buffer, or the other one. */
	struct i915_scanout buffer[2];
	int made[2];

	/* The address space that maps both buffers, and where; NULL while none does. */
	struct i915_ppgtt *map_vm;
	uint64_t map_va[2];

	/* The buffer the next frame is drawn into, and the surface last written (0: none since the claim). */
	unsigned back;
	uint32_t armed;

	/* The tick the newest flip was seen latched at. */
	uint64_t latched_tick;

	/* Nonzero while the plane's flip-done interrupt is enabled; the handler acknowledges it only then. */
	volatile int irq_on;

	/* Completed by the flip-done interrupt; a waiter sleeps on it a millisecond at a time. */
	struct i915_completion done;

	/*
	 * The plane's faults the interrupt handler saw since the lease's first
	 * flip: a buffer of the driver's the display engine could not read.  A
	 * latch of one of the driver's buffers that finds one ends the flips.
	 * The handler adds to it; the claim and the first flip empty it.
	 */
	volatile uint32_t faults;

	/*
	 * Why the flips failed, for the stop's line, or NULL while they have
	 * not: set by the waits and the presentation when the flips themselves
	 * (not the frame or the GPU) went wrong, so the caller gives them up.
	 */
	const char *failure;

	/* Flip-done interrupts seen, flips armed, and the frames' copy and wait times since the last timing line. */
	volatile uint64_t irq_count;
	uint64_t flips;
	uint64_t gpu_ns;
	uint64_t wait_ns;
	uint32_t timed;

	/* Of the frames since the last timing line, those flipped zero-copy. */
	uint32_t timed_direct;

	/* The presented frames bound for direct scanout. */
	struct i915_xd9_flip_direct direct[I915_XD9_FLIP_DIRECT_SLOTS];

	/*
	 * Why the last frame was copied (NULL: it went zero-copy), whether
	 * that was logged in this lease (the claim forgets it, so each lease
	 * logs its first frame's way), and the path lines logged in the boot.
	 */
	const char *path_reason;
	int path_logged;
	unsigned path_lines;

	/* The pipe's cursor plane. */
	struct i915_xd9_flip_cursor cursor;
};

/*
 * The flip display of the one device.
 *
 * Zero means no flips: the start fills it when the readout allows them,
 * and the stop or the display's end empties it again.
 */
static struct i915_xd9_flip i915_xd9_flip_state;

static int i915_xd9_flip_make_buffers(struct i915_xd9_flip *flip);
static void i915_xd9_flip_free_buffers(struct i915_xd9_flip *flip);
static int i915_xd9_flip_map(struct i915_device *device, struct i915_ppgtt *vm);
static void i915_xd9_flip_unmap(struct i915_device *device);
static void i915_xd9_flip_clear(struct i915_xd9_flip *flip, struct i915_ppgtt *vm, unsigned index);
static int i915_xd9_flip_latch(struct i915_xd9_flip *flip, uint32_t surf);
static void i915_xd9_flip_arm(struct i915_xd9_flip *flip, uint32_t surf, uint32_t stride, int rgbx);
static void i915_xd9_flip_log_order(struct i915_xd9_flip *flip);
static int i915_xd9_flip_restore(struct i915_xd9_flip *flip);
static int i915_xd9_flip_native_mode(struct i915_device *device, struct i915_xd9_flip *flip);
static void i915_xd9_flip_irq_enable(struct i915_xd9_flip *flip);
static void i915_xd9_flip_irq_disable(struct i915_xd9_flip *flip);
static void i915_xd9_flip_time(struct i915_xd9_flip *flip, int direct, uint64_t gpu_ns, uint64_t wait_ns, uint32_t width, uint32_t height);
static int i915_xd9_flip_direct_present(struct i915_xd9_flip *flip, struct i915_gem_object *storage, const struct gpu_display_present *request, unsigned first_page, unsigned pages, int rgbx, const char **reason);
static int i915_xd9_flip_direct_bind(struct i915_xd9_flip *flip, struct i915_gem_object *storage, unsigned first_page, unsigned pages, struct i915_xd9_flip_direct **bound);
static struct i915_xd9_flip_direct *i915_xd9_flip_direct_victim(struct i915_xd9_flip *flip);
static void i915_xd9_flip_direct_release(struct i915_xd9_flip *flip, struct i915_xd9_flip_direct *slot);
static void i915_xd9_flip_direct_release_unshown(struct i915_xd9_flip *flip, int ending);
static int i915_xd9_flip_is_direct(const struct i915_xd9_flip *flip, uint32_t surf);
static void i915_xd9_flip_path(struct i915_xd9_flip *flip, const char *reason, const struct gpu_display_present *request);
static int i915_xd9_flip_copy_present(struct i915_device *device, struct i915_xd9_flip *flip, struct i915_session *owner, struct i915_gem_object *storage, const struct gpu_display_present *request);
static int i915_xd9_flip_cursor_make(struct i915_xd9_flip *flip);
static void i915_xd9_flip_cursor_free(struct i915_xd9_flip *flip);
static void i915_xd9_flip_cursor_write(struct i915_xd9_flip *flip);

/*
 * Reports the display window pages two buffers of the given size need.
 *
 * Each buffer takes its pages, a guard on each side and up to an
 * alignment's worth of skipped pages; the sum is rounded up to the
 * window's unit.
 */
unsigned
drv_i915_xd9_flip_window_pages(
	uint32_t buffer_bytes)
{
	unsigned buffer_pages;
	unsigned pages;

	/* One buffer's pages, guards and alignment slack. */
	buffer_pages = (unsigned)((buffer_bytes + I915_XD9_FLIP_PAGE_BYTES - 1U) / I915_XD9_FLIP_PAGE_BYTES);
	pages = buffer_pages + 2U * I915_XD9_FLIP_GUARD_PAGES + I915_XD9_FLIP_ALIGN_PAGES;

	/* Two buffers, in whole units of the window's bitmap. */
	pages = 2U * pages;
	pages = (pages + I915_XD9_FLIP_WINDOW_UNIT - 1U) / I915_XD9_FLIP_WINDOW_UNIT * I915_XD9_FLIP_WINDOW_UNIT;

	/* Succeeded: the window holds both buffers wherever their alignment falls. */
	return pages;
}

/*
 * Reports the display window pages the panel needs: its two buffers of
 * the given size, I915_XD9_FLIP_DIRECT_SLOTS presented frames of the same
 * size bound for direct scanout, and the cursor's two buffers.
 *
 * A presented frame larger than the panel's buffers may not find room;
 * it is then copied.
 */
unsigned
drv_i915_xd9_flip_panel_window_pages(
	uint32_t buffer_bytes)
{
	unsigned pair;
	unsigned pages;

	/* The panel's two buffers. */
	pair = drv_i915_xd9_flip_window_pages(buffer_bytes);
	pages = pair;

	/* The direct frames, two to a pair. */
	pages += pair * (I915_XD9_FLIP_DIRECT_SLOTS / 2U);

	/* Succeeded: and the cursor's two buffers. */
	pages += drv_i915_xd9_flip_window_pages(I915_XD9_CURSOR_BYTES);
	return pages;
}

/*
 * Reports why a presented frame cannot be scanned out directly by the
 * plane, or NULL when it can, with the first page of its storage the
 * plane reads and how many.
 *
 * The plane keeps the firmware's size and format: it reads plane_width
 * pixels of plane_height rows from a surface aligned to 256 KiB, at a row
 * pitch in 64-byte units up to 32 KiB, in the byte order its control
 * names (the flip sets it to the frame's).  The frame must be a shared
 * allocation (ordinary storage is no longer the driver's once the
 * presentation returns), of a 32-bit byte order the plane reads, at least
 * the plane's extent (a larger one is shown from its top-left, as when
 * copied), with rows the plane can step, starting on a page, and every
 * byte the plane reads inside its storage and below the highest address
 * the display reaches.  *rgbx is nonzero for an R, G, B, A frame.  The
 * reasons are short words for the log.
 */
const char *
drv_i915_xd9_flip_direct_check(
	const struct i915_xd9_flip_frame *frame,
	uint32_t plane_width,
	uint32_t plane_height,
	unsigned *first_page,
	unsigned *pages,
	int *rgbx)
{
	uint64_t span;
	uint64_t last;

	*first_page = 0U;
	*pages = 0U;
	*rgbx = 0;

	/* A plane without an extent reads nothing a frame could give. */
	if (plane_width == 0U || plane_height == 0U)
		return "extent";

	/* Ordinary storage is copied: the session takes it back when the presentation returns. */
	if (!frame->shared)
		return "not-shared";

	/* A byte order the plane reads: B, G, R, A as B, G, R, X, or R, G, B, A as R, G, B, X. */
	if (frame->format != GPU_PIXEL_BGRA8888 && frame->format != GPU_PIXEL_RGBA8888)
		return "format";

	/* A frame smaller than the plane would show what lies past it. */
	if (frame->width < plane_width || frame->height < plane_height)
		return "extent";

	/* A row holds the frame's width. */
	if ((uint64_t)frame->stride < (uint64_t)frame->width * I915_XD9_FLIP_PIXEL_BYTES)
		return "stride-short";

	/* The plane steps rows in whole 64-byte units. */
	if ((frame->stride % I915_XD9_FLIP_STRIDE_UNIT) != 0U)
		return "stride-align";

	/* The plane steps 32 KiB at most. */
	if (frame->stride > I915_XD9_FLIP_MAX_STRIDE)
		return "stride-max";

	/* The surface starts on a page the display window can align. */
	if ((frame->offset % I915_XD9_FLIP_PAGE_BYTES) != 0U)
		return "offset";
	if ((frame->physical % I915_XD9_FLIP_PAGE_BYTES) != 0U)
		return "address";

	/* The bytes the plane reads: every row but the last whole, and the last row's pixels. */
	span = (uint64_t)frame->stride * (uint64_t)(plane_height - 1U) + (uint64_t)plane_width * I915_XD9_FLIP_PIXEL_BYTES;

	/* They lie inside the storage. */
	if (frame->offset > frame->bytes || span > frame->bytes - frame->offset)
		return "bounds";

	/* And below the highest address the display reaches. */
	last = frame->physical + frame->offset + span - 1U;
	if (last > frame->max_address)
		return "address";

	/* Succeeded: the pages of the storage the plane reads, and the byte order it reads them in. */
	*first_page = (unsigned)(frame->offset / I915_XD9_FLIP_PAGE_BYTES);
	*pages = (unsigned)((span + I915_XD9_FLIP_PAGE_BYTES - 1U) / I915_XD9_FLIP_PAGE_BYTES);
	if (frame->format == GPU_PIXEL_RGBA8888)
		*rgbx = 1;
	return NULL;
}

/*
 * Reports the plane's control for a surface of a byte order: the
 * firmware's control with the R, G, B, X order bit set when rgbx is
 * nonzero and clear otherwise (the rest of the control, the format
 * included, stays the firmware's).
 */
uint32_t
drv_i915_xd9_flip_plane_control(
	uint32_t firmware_control,
	int rgbx)
{
	uint32_t control;

	/* The firmware's control without the order bit. */
	control = firmware_control & ~I915_XD9_PLANE_CTL_RGBX;

	/* Succeeded: with the bit of the order asked for. */
	if (rgbx)
		control |= I915_XD9_PLANE_CTL_RGBX;
	return control;
}

/*
 * Reports the plane's control for the panel lit again: the firmware's
 * control with the byte order of the surface, so that the plane stays what
 * the firmware set it up as (the console's check compares it).
 */
uint32_t
drv_i915_xd9_flip_relight_control(
	uint32_t firmware_control,
	int rgbx)
{
	/* Succeeded: the control a flip to the same order writes. */
	return drv_i915_xd9_flip_plane_control(firmware_control, rgbx);
}

/*
 * Encodes a cursor position, the image's top-left corner in the pipe's
 * pixels, as the cursor's position register holds it: each coordinate's
 * magnitude, with its sign bit when it is negative.
 */
uint32_t
drv_i915_xd9_cursor_position(
	int32_t x,
	int32_t y)
{
	uint32_t position;
	uint32_t magnitude;

	/* The horizontal coordinate in the lower half. */
	position = 0U;
	if (x < 0) {
		magnitude = (uint32_t)(-(int64_t)x);
		position |= I915_XD9_CURPOS_X_SIGN | (magnitude & I915_XD9_CURPOS_MAGNITUDE);
	} else {
		position |= (uint32_t)x & I915_XD9_CURPOS_MAGNITUDE;
	}

	/* The vertical one in the upper half. */
	if (y < 0) {
		magnitude = (uint32_t)(-(int64_t)y);
		position |= I915_XD9_CURPOS_Y_SIGN | ((magnitude & I915_XD9_CURPOS_MAGNITUDE) << I915_XD9_CURPOS_Y_SHIFT);
	} else {
		position |= ((uint32_t)y & I915_XD9_CURPOS_MAGNITUDE) << I915_XD9_CURPOS_Y_SHIFT;
	}

	/* Succeeded: the register's word. */
	return position;
}

/*
 * Reports nonzero when a 64x64 cursor with its top-left corner at (x, y)
 * shows at least one pixel on a pipe of the given extent; a cursor wholly
 * outside is turned off rather than placed there.
 */
int
drv_i915_xd9_cursor_visible(
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height)
{
	/* Wholly left of or above the pipe. */
	if ((int64_t)x + (int64_t)I915_XD9_CURSOR_SIDE <= 0)
		return 0;
	if ((int64_t)y + (int64_t)I915_XD9_CURSOR_SIDE <= 0)
		return 0;

	/* Wholly right of or below it. */
	if ((int64_t)x >= (int64_t)width)
		return 0;
	if ((int64_t)y >= (int64_t)height)
		return 0;

	/* Succeeded: a part of it is on the pipe. */
	return 1;
}

/*
 * Shows a pipe's cursor plane in its 64x64 ARGB mode, trickle feed off,
 * with its image's top-left corner at (x, y) from the buffer at base, or
 * turns it off (show zero).  The control, the position and the frame buffer
 * compression (off) are written first, then the base, whose write arms
 * them all for the next vertical blank.
 *
 * Procedure referenced: Linux v6.8.12
 * drivers/gpu/drm/i915/display/intel_cursor.c (i9xx_cursor_update_arm,
 * the order of the writes; i9xx_cursor_ctl, the control).
 */
void
drv_i915_xd9_cursor_program(
	struct i915_xd_io *io,
	unsigned pipe,
	int show,
	int32_t x,
	int32_t y,
	uint32_t base)
{
	uint32_t position;

	/* The cursor off: no mode, no position, no base. */
	if (!show) {
		drv_i915_xd_io_write(io, I915_XD9_CUR_FBC_CTL(pipe), 0U);
		drv_i915_xd_io_write(io, I915_XD9_CURCNTR(pipe), 0U);
		drv_i915_xd_io_write(io, I915_XD9_CURPOS(pipe), 0U);
		drv_i915_xd_io_write(io, I915_XD9_CURBASE(pipe), 0U);
		drv_i915_xd_io_posting_read(io, I915_XD9_CURBASE(pipe));
		return;
	}

	/* The mode and the place. */
	position = drv_i915_xd9_cursor_position(x, y);
	drv_i915_xd_io_write(io, I915_XD9_CUR_FBC_CTL(pipe), 0U);
	drv_i915_xd_io_write(io, I915_XD9_CURCNTR(pipe), I915_XD9_CURCNTR_64_ARGB | I915_XD9_CURCNTR_TRICKLE_OFF);
	drv_i915_xd_io_write(io, I915_XD9_CURPOS(pipe), position);

	/* Succeeded: the base, which arms the others. */
	drv_i915_xd_io_write(io, I915_XD9_CURBASE(pipe), base);
	drv_i915_xd_io_posting_read(io, I915_XD9_CURBASE(pipe));
}

/*
 * Reads the firmware's display and makes the two buffers.
 *
 * fb_physical is the loader's framebuffer, compared with the plane's
 * surface for the log only.  Returns 0 when the flips are used, ENOTSUP
 * when a failure gave the flips up, EINVAL when the
 * firmware's display cannot be flipped, or the window's or the buffers'
 * error.  A failure is logged as the flip step's
 * (drv_i915_xd9_step_fail()) and leaves the copy display; a window too
 * small for the external displays gives up only the mode set.
 */
int
drv_i915_xd9_flip_start(
	struct i915_device *device,
	uint64_t fb_physical)
{
	struct i915_xd9_flip *flip;
	struct i915_xd9_fw_registers registers;
	struct i915_gt *gt;
	const char *fb_match;
	unsigned pages;
	unsigned output_pages;
	int level;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;
	gt = &device->gt;
	kern_memset(flip, 0, sizeof(*flip));

	/* Only a display 9 node's firmware display is read. */
	if (gt->graphics_ver != 9U)
		return ENOTSUP;

	/* A failure before may have given the flips up (bootfb.c logs the step taken). */
	level = drv_i915_xd9_step();
	if (level < I915_XD9_STEP_FLIP)
		return ENOTSUP;

	/* Reads what the firmware left, without writing a register. */
	drv_i915_xd_io_init(&flip->io, &gt->mmio, NULL);
	kern_memset(&registers, 0, sizeof(registers));
	drv_i915_xd9_fw_read(&flip->io, &registers);

	/* Decides whether the plane can be flipped. */
	error = drv_i915_xd9_fw_decode(&registers, &flip->readout);

	/* Says whether the loader's framebuffer is the plane's surface (it is not in a virtual machine). */
	fb_match = "other";
	if (fb_physical >= gt->gmadr_base && fb_physical - gt->gmadr_base == (uint64_t)flip->readout.surf)
		fb_match = "same";

	/* What was read, in the log. */
	drv_i915_xd9_fw_log(&registers, &flip->readout, fb_match);

	/* Reports a display the flips cannot stand in for. */
	if (error != 0) {
		drv_i915_xd9_step_fail(I915_XD9_STEP_FLIP, flip->readout.reason, 0);
		kern_memset(flip, 0, sizeof(*flip));
		return error;
	}

	/* The device, its registers and GT memory the flips use. */
	flip->device = device;
	flip->mmio = &gt->mmio;
	drv_i915_xd_io_init(&flip->irq_io, &gt->mmio, NULL);
	flip->gm = &gt->mem;
	flip->firmware_stride = registers.plane_stride[flip->readout.pipe];
	flip->firmware_control = registers.plane_ctl[flip->readout.pipe];
	flip->firmware_size = registers.plane_size[flip->readout.pipe];
	flip->control = flip->firmware_control;
	flip->mode_restored = 1;

	/* The display window's pages for the panel's two buffers, the frames scanned out directly and the cursor's buffers. */
	pages = drv_i915_xd9_flip_panel_window_pages(flip->readout.stride_bytes * flip->readout.height);

	/*
	 * With the mode set, the window also holds two buffers of the largest
	 * mode for each external output.  A window that large that cannot be
	 * claimed gives the mode set up, and the panel's alone is claimed.
	 */
	error = ENOSPC;
	if (level >= I915_XD9_STEP_MODESET) {
		output_pages = I915_XD9_OUTPUTS * drv_i915_xd9_flip_window_pages(I915_XD9_OUTPUT_MAX_WIDTH * I915_XD9_OUTPUT_MAX_HEIGHT * 4U);
		error = drv_i915_gt_display_window_init(flip->gm, pages + output_pages);
		if (error != 0 && error != EBUSY)
			drv_i915_xd9_step_fail(I915_XD9_STEP_MODESET, "the display window for the external displays could not be claimed", error);
	}

	/* The panel's window, unless the larger one was claimed; one claimed before is used as it is. */
	if (error != 0 && error != EBUSY)
		error = drv_i915_gt_display_window_init(flip->gm, pages);
	if (error != 0 && error != EBUSY) {
		drv_i915_xd9_step_fail(I915_XD9_STEP_FLIP, "the display window could not be claimed", error);
		kern_memset(flip, 0, sizeof(*flip));
		return error;
	}

	/* Makes and pins the two buffers. */
	error = i915_xd9_flip_make_buffers(flip);
	if (error != 0) {
		drv_i915_xd9_step_fail(I915_XD9_STEP_FLIP, "the buffers could not be made", error);
		i915_xd9_flip_free_buffers(flip);
		kern_memset(flip, 0, sizeof(*flip));
		return error;
	}

	/* The cursor plane's buffers; without them the cursor is drawn into the frames. */
	error = i915_xd9_flip_cursor_make(flip);
	if (error != 0) {
		kern_logf("i915: xd9-flip: the cursor plane's buffers could not be made: %d; the cursor plane is not offered\n", error);
		i915_xd9_flip_cursor_free(flip);
	}

	/* The waiter's completion, which the flip-done interrupt signals. */
	drv_i915_completion_init(&flip->done, "i915 xd9 flip");

	/* Saves firmware eDP timings, link parameters, and SPT PPS delays for panel recovery/modeset. */
	{
		uint32_t off;
		uint32_t htotal_reg;
		uint32_t hsync_reg;
		uint32_t vtotal_reg;
		uint32_t vsync_reg;
		uint32_t ddi_func;
		uint32_t dpll_ctrl1;
		uint32_t rate_code;

		flip->native_width = flip->readout.width;
		flip->native_height = flip->readout.height;
		flip->active_width = flip->native_width;
		flip->active_height = flip->native_height;

		off = I915_XD9_TRANS_OFFSET(I915_XD9_TRANS_EDP);
		htotal_reg = drv_i915_xd_io_read(&flip->io, 0x60000U + off);
		hsync_reg = drv_i915_xd_io_read(&flip->io, 0x60008U + off);
		vtotal_reg = drv_i915_xd_io_read(&flip->io, 0x6000cU + off);
		vsync_reg = drv_i915_xd_io_read(&flip->io, 0x60014U + off);
		ddi_func = drv_i915_xd_io_read(&flip->io, I915_XD9_TRANS_DDI_FUNC_CTL_EDP);
		dpll_ctrl1 = drv_i915_xd_io_read(&flip->io, I915_XD9_DPLL_CTRL1);
		flip->saved_ddi_buf_ctl = drv_i915_xd_io_read(&flip->io, I915_XD9_DDI_BUF_CTL(0U));

		kern_memset(&flip->native_mode, 0, sizeof(flip->native_mode));
		flip->native_mode.hdisplay = (htotal_reg & 0xffffU) + 1U;
		flip->native_mode.htotal = ((htotal_reg >> 16) & 0xffffU) + 1U;
		flip->native_mode.hsync_start = (hsync_reg & 0xffffU) + 1U;
		flip->native_mode.hsync_end = ((hsync_reg >> 16) & 0xffffU) + 1U;
		flip->native_mode.vdisplay = (vtotal_reg & 0xffffU) + 1U;
		flip->native_mode.vtotal = ((vtotal_reg >> 16) & 0xffffU) + 1U;
		flip->native_mode.vsync_start = (vsync_reg & 0xffffU) + 1U;
		flip->native_mode.vsync_end = ((vsync_reg >> 16) & 0xffffU) + 1U;
		flip->native_mode.clock_khz = flip->readout.pixel_khz;
		flip->native_mode.hsync_positive = (ddi_func & I915_XD9_DDI_FUNC_PHSYNC) != 0U;
		flip->native_mode.vsync_positive = (ddi_func & I915_XD9_DDI_FUNC_PVSYNC) != 0U;

		flip->edp_lanes = ((ddi_func >> I915_XD9_DDI_FUNC_WIDTH_SHIFT) & 0x7U) + 1U;
		if (flip->edp_lanes == 0U || flip->edp_lanes > 4U)
			flip->edp_lanes = 2U;

		rate_code = (dpll_ctrl1 >> I915_XD9_DPLL_CTRL1_RATE_SHIFT) & I915_XD9_DPLL_CTRL1_RATE_MASK;
		flip->edp_rate_khz = drv_i915_xd9_dpll_rate_port_khz(rate_code);
		if (flip->edp_rate_khz == 0U)
			flip->edp_rate_khz = 270000U;

		drv_i915_xd_pps_read_delays_spt(&flip->io, 0U, &flip->pps_delays);
		if (!drv_i915_xd_pps_delays_set(&flip->pps_delays))
			drv_i915_xd_pps_spec(&flip->pps_delays);
	}

	/* The flips are used from the first presentation of a lease on. */
	flip->ready = 1;

	/* Says where the flips go. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: flip on pipe %c, buffers at 0x%08x and 0x%08x (GGTT), up to %u presented frames scanned out zero-copy, cursor plane %s, the firmware's surface 0x%08x is restored on release\n",
	    'A' + (int)flip->readout.pipe,
	    (uint32_t)flip->buffer[0].surf,
	    (uint32_t)flip->buffer[1].surf,
	    I915_XD9_FLIP_DIRECT_SLOTS,
	    (flip->cursor.made != 0) ? "ready" : "absent",
	    flip->readout.surf);

	/* Succeeded: the node's desktop is shown by flips. */
	return 0;
}

/*
 * Reports the extent and the refresh the flips show: the firmware's
 * plane's.
 */
void
drv_i915_xd9_flip_extent(
	uint32_t *width,
	uint32_t *height,
	uint32_t *refresh_millihz)
{
	struct i915_xd9_flip *flip;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* The plane's extent and the timing's refresh. */
	*width = flip->active_width;
	*height = flip->active_height;
	*refresh_millihz = flip->readout.refresh_millihz;
}

/*
 * Reads the flipped panel pipe's PIPE_FRMCOUNT register.
 * Returns 0 on success, or ENOENT when flips are inactive.
 */
int
drv_i915_xd9_flip_frame_count(
	uint32_t *frame)
{
	struct i915_xd9_flip *flip;

	flip = &i915_xd9_flip_state;
	if (!flip->ready)
		return ENOENT;

	*frame = drv_i915_xd_io_read(&flip->io, I915_XD9_PIPE_FRMCOUNT(flip->readout.pipe));
	return 0;
}

/*
 * Describes the flipped panel for the external outputs (xd9-outputs.c):
 * its pipe, DDI and DPLL, its pipe's width, and its line total and
 * pixel clock, which its watermarks are computed from.  Returns 0, or
 * ENOENT when the flips are not used or the pixel clock was not measured.
 *
 * The width is the native one whatever the active mode: the eDP
 * transcoder keeps the native timing and the pipe scaler's enlargement
 * adds no pixel rate, so the display buffer and the watermarks computed
 * for the native width also suffice for a smaller plane, and a change of
 * mode needs no new plan.
 */
int
drv_i915_xd9_flip_panel(
	struct i915_xd9_panel *panel)
{
	struct i915_xd9_flip *flip;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Only a flipped panel whose timing was read. */
	if (!flip->ready || !flip->readout.refresh_measured || flip->readout.pixel_khz == 0U)
		return ENOENT;

	/* Succeeded: the panel as its registers say. */
	kern_memset(panel, 0, sizeof(*panel));
	panel->pipe = flip->readout.pipe;
	panel->ddi = flip->readout.port;
	panel->dpll = flip->readout.dpll;
	panel->hdisplay = flip->native_width;
	panel->htotal = flip->readout.htotal;
	panel->pixel_khz = flip->readout.pixel_khz;
	return 0;
}

/*
 * Readies the buffers and the flip interrupt for a new lease.
 *
 * Both buffers are cleared to black, so a frame smaller than the plane
 * leaves black around it, and the plane keeps showing the firmware's
 * surface until the lease's first presentation.
 */
void
drv_i915_xd9_flip_claim(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	unsigned index;

	UNUSED_PARAMETER(device);

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Without the flips there is nothing to ready. */
	if (!flip->ready)
		return;

	/* Clears both buffers and makes the black visible to the display engine. */
	for (index = 0U; index < 2U; index++) {
		kern_memset(flip->buffer[index].cpu, 0, flip->buffer[index].size);
		drv_i915_scanout_publish(&flip->buffer[index]);
	}

	/* The first frame goes into buffer 0, with no flip armed before it; its way is logged. */
	flip->back = 0U;
	flip->armed = 0U;
	flip->path_logged = 0;

	/* Lets the plane's flip-done interrupt wake the waits. */
	i915_xd9_flip_irq_enable(flip);
}

/*
 * Shows a frame: scans it out directly when the plane can (zero-copy),
 * else draws it into the buffer the plane does not show; then flips to
 * it.
 *
 * The flip armed by the previous presentation must latch first, so
 * nothing the plane shows is drawn into or replaced.  A zero-copy flip is
 * waited for before this returns, so the frame shown before it may be
 * drawn into again; a copied one latches at the next vertical blank, and
 * the next presentation, or a wait, waits for it.  A frame that cannot be
 * scanned out, or could not be bound, is copied; the log says when the
 * way changes.  Returns 0, EINVAL for an empty frame, or for a copied one
 * of a session without an executor or not in its address space, the
 * copy's error, or the error of the flips themselves: ETIMEDOUT when a
 * flip did not latch, EIO when the plane faulted, or the mapping's error.
 * After one of the last kind drv_i915_xd9_flip_failed() reports nonzero
 * and the caller gives the flips up and copies the frame instead.
 */
int
drv_i915_xd9_flip_present(
	struct i915_device *device,
	void *session,
	void *object,
	const struct gpu_display_present *request)
{
	struct i915_xd9_flip *flip;
	struct i915_session *owner;
	struct i915_gem_object *storage;
	struct i915_gem_object *source;
	struct i915_xd9_flip_frame frame;
	const char *reason;
	unsigned first_page;
	unsigned pages;
	int after_direct;
	int rgbx;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;
	owner = session;
	storage = object;

	/* Without the flips, or without a frame, nothing can be flipped. */
	if (!flip->ready)
		return EINVAL;
	if (request->width == 0U || request->height == 0U)
		return EINVAL;

	/* The frame's storage: an imported frame borrows the backing of the object it was exported from. */
	source = storage;
	if (storage->alias_of != NULL)
		source = storage->alias_of;

	/* The frame as the plane would read it. */
	kern_memset(&frame, 0, sizeof(frame));
	frame.width = request->width;
	frame.height = request->height;
	frame.stride = request->stride;
	frame.format = request->format;
	frame.offset = request->offset;
	frame.bytes = source->bytes;
	frame.physical = (uint64_t)source->run.paddr;
	frame.shared = 0;
	if ((request->flags & GPU_DISPLAY_PRESENT_BLOB) != 0U)
		frame.shared = 1;
	frame.max_address = I915_DMA_MAX_ADDRESS;

	/* Scans it out directly when the plane can. */
	reason = drv_i915_xd9_flip_direct_check(&frame, flip->active_width, flip->active_height, &first_page, &pages, &rgbx);
	if (reason == NULL) {
		error = i915_xd9_flip_direct_present(flip, source, request, first_page, pages, rgbx, &reason);
		if (error == 0) {
			i915_xd9_flip_path(flip, NULL, request);
			return 0;
		}

		/* A failure of the flips themselves is the caller's; one of the binding leaves the frame to the copy. */
		if (flip->failure != NULL)
			return error;
	}

	/* Copies it, saying why when the way changes. */
	i915_xd9_flip_path(flip, reason, request);
	after_direct = i915_xd9_flip_is_direct(flip, flip->armed);
	error = i915_xd9_flip_copy_present(device, flip, owner, storage, request);
	if (error != 0)
		return error;

	/*
	 * A copy that replaces a frame scanned out directly is waited for, as
	 * a zero-copy flip is: that frame goes back to its session when this
	 * returns, and must no longer be read.
	 */
	if (after_direct) {
		error = i915_xd9_flip_latch(flip, flip->armed);
		if (error != 0)
			return error;
	}

	/* Succeeded: the frame's flip is armed. */
	return 0;
}

/*
 * Waits until the newest flip has latched and reports the tick it was
 * seen latched at.
 *
 * Returns 0 (also when no flip is armed: the last latch is reported),
 * ETIMEDOUT when the flip did not latch, or EIO when the plane faulted;
 * either is the flips' own failure (drv_i915_xd9_flip_failed()).
 */
int
drv_i915_xd9_flip_wait(
	uint64_t *latched_tick)
{
	struct i915_xd9_flip *flip;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Waits for the armed flip, if any. */
	if (flip->ready && flip->armed != 0U) {
		error = i915_xd9_flip_latch(flip, flip->armed);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tick the newest flip latched at. */
	*latched_tick = flip->latched_tick;
	return 0;
}

/*
 * Reports nonzero when the error a presentation or a wait just returned
 * was the flips' own (a flip that did not latch, a plane fault, buffers
 * that could not be mapped), which the caller answers by giving the flips
 * up; zero for an error of the frame or of the GPU's copy.
 */
int
drv_i915_xd9_flip_failed(void)
{
	/* A reason was recorded by the presentation or the wait that failed. */
	if (i915_xd9_flip_state.failure != NULL)
		return 1;

	/* Succeeded: the flips themselves did not fail. */
	return 0;
}

/*
 * Stores the VBT panel description for panel power sequencing and fallback modes.
 */
void
drv_i915_xd9_panel_set_vbt(
	const struct i915_xd_vbt_panel *vbt)
{
	struct i915_xd9_flip *flip;

	flip = &i915_xd9_flip_state;
	if (vbt == NULL)
		return;
	flip->vbt = *vbt;
	flip->has_vbt = 1;

	/* Prefer VBT mode if firmware left transcoder EDP timings invalid. */
	if ((flip->native_mode.hdisplay == 0U || flip->native_mode.htotal < flip->native_mode.hdisplay ||
	     flip->native_mode.vdisplay == 0U || flip->native_mode.vtotal < flip->native_mode.vdisplay) &&
	    vbt->has_mode) {
		flip->native_mode = vbt->mode;
		if (vbt->edp_lanes != 0U && vbt->edp_lanes <= 4U)
			flip->edp_lanes = vbt->edp_lanes;
		if (vbt->edp_rate_khz != 0U)
			flip->edp_rate_khz = vbt->edp_rate_khz;
	}
}

/*
 * Turns the built-in panel off cleanly: backlight -> plane -> scaler ->
 * transcoder EDP -> transcoder clock -> DDI buffer -> DDI IO -> DDI clock -> PPS.
 * DPLL0 is never stopped.
 */
int
drv_i915_xd9_panel_off(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	struct i915_xd_choice choice;
	int error;

	flip = &i915_xd9_flip_state;
	if (!flip->ready)
		return ENODEV;
	if (flip->panel_is_off)
		return 0;

	(void)drv_i915_xd9_pwm_pause(&flip->io, &flip->saved_pwm_ctl);
	drv_i915_xd_pps_backlight(&flip->io, 0U, 0);
	drv_i915_xd9_plane_off(&flip->io, flip->readout.pipe);
	drv_i915_xd9_scaler_off(&flip->io, flip->readout.pipe);
	drv_i915_xd9_pipe_stop(&flip->io, I915_XD9_TRANS_EDP);
	drv_i915_xd9_ddi_buffer_off(&flip->io, 0U);
	if (device != NULL) {
		error = drv_i915_xd_platform_choose_display9(device->product, 0U, 0, 0U, &choice);
		if (error == 0)
			(void)drv_i915_xd9_power_ddi_io(&flip->io, choice.platform, 0U, 0);
	}
	drv_i915_xd9_ddi_clock(&flip->io, 0U, 0U, 0);
	(void)drv_i915_xd_pps_power_off(&flip->io, 0U);
	flip->panel_is_off = 1;
	return 0;
}

/*
 * Turns the built-in panel on using DPLL0 (without modifying DPLL0, LCPLL1_CTL,
 * or CDCLK_CTL).  If active dimensions differ from native, enables the pipe
 * scaler on the panel's pipe.
 */
int
drv_i915_xd9_panel_on(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	struct i915_xd_choice choice;
	struct i915_xd9_dp_port port;
	struct i915_xd_dp_m_n m_n;
	struct i915_xd_msa msa;
	uint32_t src_w;
	uint32_t src_h;
	uint32_t surf;
	uint32_t stride_units;
	uint32_t control;
	int rgbx;
	int error;

	flip = &i915_xd9_flip_state;
	if (!flip->ready || device == NULL)
		return ENODEV;

	error = drv_i915_xd_platform_choose_display9(device->product, 0U, 0, 0U, &choice);
	if (error != 0)
		return error;

	src_w = (flip->active_width != 0U) ? flip->active_width : flip->native_width;
	src_h = (flip->active_height != 0U) ? flip->active_height : flip->native_height;

	if (!drv_i915_xd_pps_delays_set(&flip->pps_delays))
		drv_i915_xd_pps_spec(&flip->pps_delays);

	error = drv_i915_xd_pps_power_on_spt(&flip->io, 0U, &flip->pps_delays, 0);
	if (error != 0)
		return error;

	kern_memset(&port, 0, sizeof(port));
	port.io = &flip->io;
	port.ddi = 0U;
	error = drv_i915_xd_aux_init(&port.aux, 0U);
	if (error != 0) {
		(void)drv_i915_xd_pps_power_off(&flip->io, 0U);
		return error;
	}
	port.table = drv_i915_xd9_ddi_buf_table(choice.platform, I915_XD9_OUTPUT_EDP, 0U, &port.rows);
	if (port.table == NULL || port.rows == 0U) {
		(void)drv_i915_xd_pps_power_off(&flip->io, 0U);
		return ENOTSUP;
	}
	port.buf_word = (flip->saved_ddi_buf_ctl & I915_XD9_DDI_BUF_REVERSAL) |
	                ((flip->edp_lanes - 1U) << I915_XD9_DDI_BUF_WIDTH_SHIFT);

	drv_i915_xd9_ddi_clock(&flip->io, 0U, 0U, 1);
	error = drv_i915_xd9_power_ddi_io(&flip->io, choice.platform, 0U, 1);
	if (error == 0) {
		drv_i915_xd9_ddi_buffers(&flip->io, 0U, port.table, port.rows);
		drv_i915_xd9_ddi_levels(&flip->io, 0U, port.table, port.rows, 0U, &port.buf_word);
		(void)drv_i915_xd9_dp_sink_power(&port, I915_XD_DPCD_POWER_D0);
		error = drv_i915_xd9_dp_train(&port, flip->edp_rate_khz, flip->edp_lanes);
	}
	if (error != 0) {
		drv_i915_xd9_ddi_buffer_off(&flip->io, 0U);
		(void)drv_i915_xd9_power_ddi_io(&flip->io, choice.platform, 0U, 0);
		drv_i915_xd9_ddi_clock(&flip->io, 0U, 0U, 0);
		(void)drv_i915_xd_pps_power_off(&flip->io, 0U);
		return error;
	}

	kern_memset(&msa, 0, sizeof(msa));
	msa.bpp = 24U;
	drv_i915_xd9_pipe_msa(&flip->io, I915_XD9_TRANS_EDP, &msa);

	drv_i915_xd_dp_m_n(24U * 16U, flip->edp_lanes, flip->native_mode.clock_khz, flip->edp_rate_khz, 1000000U, &m_n);
	drv_i915_xd9_edp_configure(&flip->io, flip->readout.pipe, &flip->native_mode, &m_n);
	if (src_w != flip->native_width || src_h != flip->native_height) {
		drv_i915_xd_pipe_source(&flip->io, flip->readout.pipe, src_w, src_h);
		drv_i915_xd9_scaler_on(&flip->io, flip->readout.pipe, src_w, src_h, flip->native_width, flip->native_height);
	} else {
		drv_i915_xd9_scaler_off(&flip->io, flip->readout.pipe);
	}
	drv_i915_xd9_edp_func(&flip->io, flip->readout.pipe, flip->edp_lanes, &flip->native_mode);
	error = drv_i915_xd9_pipe_start(&flip->io, I915_XD9_TRANS_EDP);
	if (error != 0) {
		drv_i915_xd9_scaler_off(&flip->io, flip->readout.pipe);
		drv_i915_xd9_ddi_buffer_off(&flip->io, 0U);
		(void)drv_i915_xd9_power_ddi_io(&flip->io, choice.platform, 0U, 0);
		drv_i915_xd9_ddi_clock(&flip->io, 0U, 0U, 0);
		(void)drv_i915_xd_pps_power_off(&flip->io, 0U);
		return error;
	}

	if (flip->armed != 0U) {
		surf = flip->armed;
		stride_units = flip->buffer[0].pitch / I915_XD9_PLANE_STRIDE_UNIT;
	} else {
		surf = flip->readout.surf;
		stride_units = flip->firmware_stride;
	}
	rgbx = (flip->control & I915_XD9_PLANE_CTL_RGBX) != 0U;

	/* The firmware's plane control is kept, not a fixed one: the console's check compares the live control with it. */
	control = drv_i915_xd9_flip_relight_control(flip->firmware_control, rgbx);
	drv_i915_xd9_plane_show(&flip->io, flip->readout.pipe, surf, stride_units, src_w, src_h, control);
	flip->control = control;

	drv_i915_xd_pps_backlight(&flip->io, 0U, 1);
	if (flip->saved_pwm_ctl != 0U)
		drv_i915_xd9_pwm_resume(&flip->io, flip->saved_pwm_ctl);

	flip->panel_is_off = 0;
	return 0;
}

/*
 * Changes the built-in panel's active source dimensions (native or pipe-scaled).
 * Falls back to native mode if re-lighting at the requested size fails.
 */
int
drv_i915_xd9_panel_set_mode(
	struct i915_device *device,
	uint32_t width,
	uint32_t height)
{
	struct i915_xd9_flip *flip;
	int error;

	flip = &i915_xd9_flip_state;
	if (!flip->ready)
		return ENODEV;
	if (width == 0U || height == 0U || width > flip->native_width || height > flip->native_height)
		return EINVAL;
	if ((width * 4U) % I915_XD9_PLANE_STRIDE_UNIT != 0U)
		return EINVAL;
	if (width == flip->active_width && height == flip->active_height && !flip->panel_is_off)
		return 0;

	if (!flip->panel_is_off) {
		if (flip->armed != 0U)
			(void)i915_xd9_flip_latch(flip, flip->armed);

		drv_i915_xd_pipe_source(&flip->io, flip->readout.pipe, width, height);
		if (width != flip->native_width || height != flip->native_height)
			drv_i915_xd9_scaler_on(&flip->io, flip->readout.pipe, width, height, flip->native_width, flip->native_height);
		else
			drv_i915_xd9_scaler_off(&flip->io, flip->readout.pipe);

		drv_i915_xd_io_write(&flip->io, I915_XD9_PLANE_SIZE(flip->readout.pipe),
		    ((height - 1U) << I915_XD9_PLANE_SIZE_HEIGHT_SHIFT) | (width - 1U));

		flip->active_width = width;
		flip->active_height = height;
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-panel: active mode %ux%u (native %ux%u, plane_sz=0x%08x)\n",
		    width, height, flip->native_width, flip->native_height,
		    drv_i915_xd_io_read(&flip->io, I915_XD9_PLANE_SIZE(flip->readout.pipe)));
		return 0;
	}

	flip->active_width = width;
	flip->active_height = height;
	error = drv_i915_xd9_panel_on(device);
	if (error != 0) {
		kern_logf("i915: xd9-panel: mode %ux%u failed (%d), restoring native %ux%u\n",
		    width, height, error, flip->native_width, flip->native_height);
		flip->active_width = flip->native_width;
		flip->active_height = flip->native_height;
		(void)drv_i915_xd9_panel_on(device);
		return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-panel: active mode %ux%u (native %ux%u)\n",
	    width, height, flip->native_width, flip->native_height);
	return 0;
}

/*
 * Checks after a sleep in D0 that the flipped panel's power well,
 * transcoder and plane still run; if off, attempts to re-light it.
 */
void
drv_i915_xd9_flip_resume(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	uint32_t power;
	uint32_t transconf;
	uint32_t control;
	int runs;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Only a panel the flips took over was read before the sleep. */
	if (!flip->ready)
		return;

	/* The power well, the transcoder and the plane the panel needs. */
	runs = drv_i915_xd9_fw_runs(&flip->io, &flip->readout, &power, &transconf, &control);
	if (!runs) {
		kern_logf("i915: xd9-flip: pipe %c is off after sleep (PWR_WELL_CTL2=0x%08x TRANSCONF=0x%08x PLANE_CTL=0x%08x); re-lighting\n",
		    'A' + (int)flip->readout.pipe,
		    power,
		    transconf,
		    control);
		flip->panel_is_off = 1;
		error = drv_i915_xd9_panel_on(device);
		if (error != 0)
			kern_logf("i915: xd9-flip: panel recovery failed (%d)\n", error);
		else
			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: pipe %c recovered after sleep\n", 'A' + (int)flip->readout.pipe);
		return;
	}

	/* Succeeded: the panel runs as before the sleep. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: pipe %c runs after the sleep\n", 'A' + (int)flip->readout.pipe);
}

/*
 * Decides whether the end of a lease lights the panel: the flips run
 * (ready) and the panel is dark (panel_off).  A dark panel shows no
 * firmware surface, so the lease's end would leave the screen off.
 */
int
drv_i915_xd9_flip_lease_end_lights(
	int ready,
	int panel_off)
{
	/* Without the flips the panel was never taken over. */
	if (!ready)
		return 0;

	/* A panel that runs needs nothing. */
	if (!panel_off)
		return 0;

	/* Succeeded in deciding: a dark panel is lit. */
	return 1;
}

/*
 * Lights the panel at the end of a lease when it is dark (a sleep that
 * did not bring it back, a mode that did not light it), so the firmware's
 * surface goes back to a screen that is on.  Returns 0 when nothing was
 * needed or the panel is lit, or the error of the lighting, which is
 * logged: the plane's check keeps answering that the firmware's picture is
 * not shown while the panel stays dark.  The caller holds the lease mutex.
 */
int
drv_i915_xd9_flip_light_panel(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* A panel that runs, or flips that never ran, is left alone. */
	if (!drv_i915_xd9_flip_lease_end_lights(flip->ready, flip->panel_is_off))
		return 0;

	/* The panel is lit at its active mode; the release puts the native mode back. */
	error = drv_i915_xd9_panel_on(device);
	if (error != 0) {
		kern_logf("i915: xd9-flip: the panel could not be lit at the end of the lease (%d)\n", error);
		return error;
	}

	/* Succeeded: the panel is lit again. */
	kern_logf("i915: xd9-flip: the panel was dark at the end of the lease; lit again\n");
	return 0;
}

/*
 * Gives the plane back the firmware's surface at the end of a lease.
 *
 * The buffers stay pinned for the next lease; their mapping in the
 * session's space goes.  Returns 0, or ETIMEDOUT when the surface did not
 * come back: that is logged and the flips are given up.
 */
int
drv_i915_xd9_flip_release(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Without the flips the plane never left the firmware's surface. */
	if (!flip->ready)
		return 0;

	/* Restores native scaler/plane size before flipping back the firmware's surface; a mode that stays is told to the console's check. */
	(void)i915_xd9_flip_native_mode(device, flip);
	error = i915_xd9_flip_restore(flip);

	/* The waits need the interrupt no longer, and the session's space no longer names the buffers. */
	i915_xd9_flip_irq_disable(flip);
	i915_xd9_flip_unmap(device);

	/* The frames bound for direct scanout go back to their sessions, but one the plane still shows. */
	i915_xd9_flip_direct_release_unshown(flip, 1);

	/* A plane that kept a buffer of ours ends the flips; the buffers are kept. */
	if (error != 0) {
		kern_logf("i915: xd9-flip: the firmware's surface 0x%08x did not come back at the end of the lease\n", flip->readout.surf);
		drv_i915_xd9_step_fail(I915_XD9_STEP_FLIP, "the firmware's surface did not come back", error);
		flip->kept = 1;
		flip->ready = 0;
		return error;
	}

	/* Says how many flips the lease made. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: %llu flip(s), %llu flip-done interrupt(s); the firmware's surface is back\n",
	    (unsigned long long)flip->flips,
	    (unsigned long long)flip->irq_count);

	/* Succeeded: the firmware's surface is on the screen. */
	return 0;
}

/*
 * Decides whether the plane shows the firmware's picture again, from the
 * registers read now and the ones the firmware left.
 *
 * Nonzero only when no flip back failed to latch (kept), the last lease's
 * end put the panel's mode back, the panel is on, and the live surface and
 * the stride, control and size registers are the firmware's.  The surface
 * is compared by its address.
 */
int
drv_i915_xd9_flip_plane_is_firmware(
	int kept,
	int mode_restored,
	int panel_off,
	const struct i915_xd9_flip_plane *live,
	const struct i915_xd9_flip_plane *firmware)
{
	/* A flip back that did not latch: the plane may still read a buffer of the driver's. */
	if (kept)
		return 0;

	/* The scaler may still be on a smaller mode than the firmware's. */
	if (!mode_restored)
		return 0;

	/* A panel that is off shows nothing of it. */
	if (panel_off)
		return 0;

	/* The surface, then the registers that shape it. */
	if ((live->surface & I915_XD9_PLANE_SURF_ADDRESS) != (firmware->surface & I915_XD9_PLANE_SURF_ADDRESS))
		return 0;
	if (live->stride != firmware->stride)
		return 0;
	if (live->control != firmware->control)
		return 0;
	if (live->size != firmware->size)
		return 0;

	/* Succeeded: the firmware's picture is on the plane. */
	return 1;
}

/*
 * Reports nonzero when the panel's plane shows the firmware's picture, as
 * it does when the flips never ran.  The caller holds the lease mutex with
 * no lease held.
 *
 * The answer comes from the registers as they are now: the surface the
 * plane scans out live, and its stride, control and size.  What the driver
 * last armed does not tell, since a flip back that did not latch is armed
 * all the same.
 */
int
drv_i915_xd9_flip_shows_firmware(void)
{
	struct i915_xd9_flip *flip;
	struct i915_xd9_flip_plane live;
	struct i915_xd9_flip_plane firmware;
	unsigned pipe;
	int shows;

	flip = &i915_xd9_flip_state;

	/* Flips that never started left the plane as the firmware set it. */
	if (flip->mmio == NULL)
		return 1;

	/* The plane as it is now. */
	pipe = flip->readout.pipe;
	live.surface = drv_i915_xd9_plane_surf_live(&flip->io, pipe);
	live.stride = drv_i915_xd_io_read(&flip->io, I915_XD9_PLANE_STRIDE(pipe));
	live.control = drv_i915_xd_io_read(&flip->io, I915_XD9_PLANE_CTL(pipe));
	live.size = drv_i915_xd_io_read(&flip->io, I915_XD9_PLANE_SIZE(pipe));

	/* The plane as the firmware left it. */
	firmware.surface = flip->readout.surf;
	firmware.stride = flip->firmware_stride;
	firmware.control = flip->firmware_control;
	firmware.size = flip->firmware_size;

	shows = drv_i915_xd9_flip_plane_is_firmware(flip->kept, flip->mode_restored, flip->panel_is_off, &live, &firmware);
	if (shows == 0) {
		kern_logf("i915: xd9-flip: the plane is not the firmware's yet (surface 0x%08x stride 0x%x control 0x%08x size 0x%08x; the firmware's 0x%08x 0x%x 0x%08x 0x%08x; kept %d, mode restored %d, panel off %d)\n",
		    (unsigned)live.surface,
		    (unsigned)live.stride,
		    (unsigned)live.control,
		    (unsigned)live.size,
		    (unsigned)firmware.surface,
		    (unsigned)firmware.stride,
		    (unsigned)firmware.control,
		    (unsigned)firmware.size,
		    flip->kept,
		    flip->mode_restored,
		    flip->panel_is_off);
	}

	/* Succeeded: the answer. */
	return shows;
}

/*
 * Gives the flips up for the rest of the boot after they failed (a flip
 * that did not latch, a plane fault, buffers that could not be mapped).
 *
 * The firmware's surface is written back, the interrupt is disabled and
 * the mapping goes; the buffers are kept, since the plane may still read
 * one of them.  The node's step falls to copy with the failure's line.
 * The caller holds the lease mutex.
 */
void
drv_i915_xd9_flip_stop(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	const char *reason;
	uint32_t armed;
	uint32_t live;
	uint32_t faults;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Without the flips there is nothing to give up. */
	if (!flip->ready)
		return;

	/* Why the flips end, and what the plane showed, before the restore changes them. */
	reason = flip->failure;
	if (reason == NULL)
		reason = "a flip failed";
	armed = flip->armed;
	faults = flip->faults;
	live = drv_i915_xd9_plane_surf_live(&flip->io, flip->readout.pipe);

	/* The native mode first, as a lease's end does: a mode that stays would keep the console from coming back. */
	(void)i915_xd9_flip_native_mode(device, flip);

	/* Writes the firmware's surface back and gives it the same time to latch; one that does not latch leaves the plane on a buffer. */
	error = i915_xd9_flip_restore(flip);
	if (error != 0)
		flip->kept = 1;

	/* No more waits, no more mapping in the session's space, and no frame bound but one the plane still shows. */
	i915_xd9_flip_irq_disable(flip);
	i915_xd9_flip_unmap(device);
	i915_xd9_flip_direct_release_unshown(flip, 1);
	flip->ready = 0;

	/* What the plane showed, for the photograph of a failure. */
	kern_logf("i915: xd9-flip: flip to 0x%08x: live 0x%08x, faults 0x%x; the firmware's surface is %s\n",
	    armed,
	    live,
	    faults,
	    (error == 0) ? "back" : "NOT back");

	/* Says why the flips end: the copies into the firmware's framebuffer from now on. */
	drv_i915_xd9_step_fail(I915_XD9_STEP_FLIP, reason, 0);
}

/*
 * Frees the buffers once the plane is shown not to read them.
 *
 * A buffer the plane still shows, or may show, is abandoned instead: its
 * pages and GGTT entries are kept for ever.
 */
void
drv_i915_xd9_flip_fini(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	uint32_t live;
	unsigned index;

	UNUSED_PARAMETER(device);

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Nothing was made. */
	if (flip->mmio == NULL)
		return;

	/* The interrupt goes first. */
	i915_xd9_flip_irq_disable(flip);

	/* The cursor off and its buffers freed. */
	i915_xd9_flip_cursor_free(flip);

	/* The frames bound for direct scanout go back, but one the plane shows, which is kept for ever. */
	i915_xd9_flip_direct_release_unshown(flip, 1);

	/* Keeps a buffer the plane shows; frees the others. */
	live = drv_i915_xd9_plane_surf_live(&flip->io, flip->readout.pipe);
	for (index = 0U; index < 2U; index++) {
		if (flip->made[index] && flip->buffer[index].surf == (uint64_t)live) {
			kern_logf("i915: xd9-flip: XXX buffer %u is still on the plane at stop; it is kept\n", index);
			drv_i915_scanout_abandon(&flip->buffer[index]);
			flip->made[index] = 0;
		}
	}

	/* The buffers the plane does not show go. */
	i915_xd9_flip_free_buffers(flip);

	/* Forgets the flips. */
	kern_memset(flip, 0, sizeof(*flip));
}

/*
 * Acknowledges the flip's pipe interrupt and wakes the waiter.
 *
 * Runs in the interrupt handler with the master interrupt control off.
 * Only the flip pipe's sources are read; the handler does nothing while
 * the interrupt is not enabled.
 */
void
drv_i915_xd9_flip_irq(
	uint32_t master_ctl)
{
	struct i915_xd9_flip *flip;
	uint32_t iir;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* Only an enabled flip interrupt is served. */
	if (!flip->irq_on)
		return;

	/* What the flip pipe reports, acknowledged. */
	iir = drv_i915_xd9_flip_irq_ack(&flip->irq_io, flip->readout.pipe, master_ctl);
	if (iir == 0U)
		return;

	/* A fault is kept for the waiter, which gives the flips up when it sees one. */
	if ((iir & I915_XD9_DE_PIPE_FAULT) != 0U) {
		flip->faults |= iir & I915_XD9_DE_PIPE_FAULT;
		drv_i915_complete(&flip->done);
	}

	/* A flip latched: the waiter reads the live surface now. */
	if ((iir & I915_XD9_DE_PIPE_FLIP_DONE) != 0U) {
		flip->irq_count++;
		drv_i915_complete(&flip->done);
	}
}

/*
 * Reports nonzero when the flipped panel's cursor plane has its buffers,
 * so the display can offer it.  Any context: the buffers are made before
 * any session exists and kept until the display stops.
 */
int
drv_i915_xd9_flip_cursor_ready(void)
{
	/* The buffers of the one device's cursor. */
	if (!i915_xd9_flip_state.cursor.made)
		return 0;

	/* Succeeded: the cursor plane can be shown. */
	return 1;
}

/*
 * Reports nonzero once the cursor plane has its part of the display
 * buffer and its watermarks (the node's plan, drv_i915_xd9_node_panel_cursor()).
 */
int
drv_i915_xd9_flip_cursor_planned(void)
{
	/* Recorded by the first image's set. */
	if (!i915_xd9_flip_state.cursor.planned)
		return 0;

	/* Succeeded: the plan keeps the cursor for the boot. */
	return 1;
}

/* Records that the cursor plane has its part of the display buffer and its watermarks. */
void
drv_i915_xd9_flip_cursor_set_planned(void)
{
	/* Succeeded: they stay for the boot. */
	i915_xd9_flip_state.cursor.planned = 1;
}

/*
 * Takes a new cursor image of the lease holder: at most 64x64 pixels of
 * B, G, R, A or R, G, B, A with premultiplied alpha, put into the top-left
 * of a 64x64 image of the plane's B, G, R, A order, transparent around
 * it.  An image the cursor shows already is not copied again; another is
 * copied into the buffer the cursor's base does not name, and a shown
 * cursor is pointed at it, which takes effect at the next vertical blank.
 * The core checked that the rows lie inside the storage.  Returns 0, or
 * EINVAL for an image of another size or format or without a CPU view.
 */
int
drv_i915_xd9_flip_cursor_set(
	const struct i915_gem_object *storage,
	const struct gpu_display_cursor_image *request)
{
	struct i915_xd9_flip_cursor *cursor;
	struct i915_scanout *back;
	const uint8_t *rows;
	const uint32_t *source;
	uint64_t span;
	uint32_t row;
	uint32_t column;
	uint32_t pixel;
	int same;

	/* The cursor of the one device. */
	cursor = &i915_xd9_flip_state.cursor;

	/* Only an image the cursor plane holds, of a format it shows. */
	if (!cursor->made)
		return EINVAL;
	if (request->width == 0U || request->height == 0U)
		return EINVAL;
	if (request->width > I915_XD9_CURSOR_SIDE || request->height > I915_XD9_CURSOR_SIDE)
		return EINVAL;
	if (request->format != GPU_PIXEL_BGRA8888 && request->format != GPU_PIXEL_RGBA8888)
		return EINVAL;
	if (request->stride < request->width * I915_XD9_FLIP_PIXEL_BYTES || (request->stride % I915_XD9_FLIP_PIXEL_BYTES) != 0U)
		return EINVAL;
	if (storage->address == NULL)
		return EINVAL;

	/* The rows the image spans, inside the storage. */
	span = (uint64_t)request->stride * (uint64_t)(request->height - 1U) + (uint64_t)request->width * I915_XD9_FLIP_PIXEL_BYTES;
	if (request->offset > storage->bytes || span > storage->bytes - request->offset)
		return EINVAL;

	/*
	 * Drops any line of the rows the CPU's caches still hold from an image
	 * read before: the GPU wrote the new one to memory past them.
	 */
	rows = (const uint8_t *)storage->address + request->offset;
	drv_i915_gt_clflush(rows, (size_t)span);

	/* Composes the image in the plane's order, transparent around it. */
	kern_memset(cursor->image, 0, sizeof(cursor->image));
	for (row = 0U; row < request->height; row++) {
		source = (const uint32_t *)(const void *)(rows + (uint64_t)row * request->stride);
		for (column = 0U; column < request->width; column++) {
			pixel = source[column];
			if (request->format == GPU_PIXEL_RGBA8888)
				pixel = (pixel & 0xff00ff00U) | ((pixel & 0x00ff0000U) >> 16) | ((pixel & 0x000000ffU) << 16);
			cursor->image[row * I915_XD9_CURSOR_SIDE + column] = pixel;
		}
	}

	/* An image the cursor shows already stays as it is. */
	cursor->sets++;
	same = 0;
	if (cursor->has_image) {
		if (kern_memcmp(cursor->buffer[cursor->front].cpu, cursor->image, I915_XD9_CURSOR_BYTES) == 0)
			same = 1;
	}
	if (same)
		return 0;

	/* Copies it into the buffer the base does not name, flushed for the display. */
	back = &cursor->buffer[cursor->front ^ 1U];
	kern_memcpy(back->cpu, cursor->image, I915_XD9_CURSOR_BYTES);
	drv_i915_scanout_publish(back);
	cursor->front ^= 1U;
	cursor->has_image = 1;
	cursor->copies++;

	/* Succeeded: a shown cursor shows it from the next vertical blank. */
	if (cursor->shown)
		i915_xd9_flip_cursor_write(&i915_xd9_flip_state);
	return 0;
}

/*
 * Shows the cursor image with its top-left corner at (x, y) in the pipe's
 * pixels, from the next vertical blank; a cursor wholly outside the pipe
 * is turned off until it comes back.  Returns 0, or EINVAL before the
 * lease set an image.
 */
int
drv_i915_xd9_flip_cursor_move(
	int32_t x,
	int32_t y)
{
	struct i915_xd9_flip_cursor *cursor;

	/* The cursor of the one device. */
	cursor = &i915_xd9_flip_state.cursor;

	/* A cursor without an image cannot be shown. */
	if (!cursor->made || !cursor->has_image)
		return EINVAL;

	/* The place, shown. */
	cursor->x = x;
	cursor->y = y;
	cursor->shown = 1;
	i915_xd9_flip_cursor_write(&i915_xd9_flip_state);

	/* Succeeded: the cursor moves at the next vertical blank. */
	return 0;
}

/* Hides the cursor from the next vertical blank, keeping its image. */
void
drv_i915_xd9_flip_cursor_hide(void)
{
	struct i915_xd9_flip_cursor *cursor;

	/* The cursor of the one device. */
	cursor = &i915_xd9_flip_state.cursor;

	/* Succeeded: hidden, its image kept. */
	cursor->shown = 0;
	i915_xd9_flip_cursor_write(&i915_xd9_flip_state);
}

/*
 * Hides the cursor and forgets its image, for a new lease or at the end of
 * one; the line of a lease that showed the cursor says how many images it
 * set and copied.
 */
void
drv_i915_xd9_flip_cursor_reset(void)
{
	struct i915_xd9_flip_cursor *cursor;

	/* The cursor of the one device. */
	cursor = &i915_xd9_flip_state.cursor;

	/* Nothing to reset without the cursor plane. */
	if (!cursor->made)
		return;

	/* The lease's images, when it showed the cursor. */
	if (cursor->logged) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: cursor plane: %llu image(s) set, %llu copied in the lease\n",
		    (unsigned long long)cursor->sets,
		    (unsigned long long)cursor->copies);
	}

	/* Succeeded: hidden, without an image, and a new lease's first show logged again. */
	cursor->shown = 0;
	i915_xd9_flip_cursor_write(&i915_xd9_flip_state);
	cursor->has_image = 0;
	cursor->logged = 0;
	cursor->sets = 0U;
	cursor->copies = 0U;
}

/*
 * Scans a frame out directly: waits until the flip armed before has
 * latched, binds the frame's pages for the plane (or finds them bound),
 * points the plane at them in the frame's byte order (rgbx) and waits
 * until it shows them.  Returns 0, the
 * binding's error with *reason set (the flips themselves did not fail:
 * the caller copies the frame), or the latch's error (ETIMEDOUT or EIO,
 * the flips' own failure, recorded).
 */
static int
i915_xd9_flip_direct_present(
	struct i915_xd9_flip *flip,
	struct i915_gem_object *storage,
	const struct gpu_display_present *request,
	unsigned first_page,
	unsigned pages,
	int rgbx,
	const char **reason)
{
	struct i915_xd9_flip_direct *slot;
	uint64_t started;
	uint64_t latched;
	int error;

	/* Waits until the plane shows the flip armed before, so no slot the binding may give up is shown. */
	started = drv_i915_perf_now();
	if (flip->armed != 0U) {
		error = i915_xd9_flip_latch(flip, flip->armed);
		if (error != 0)
			return error;
	}

	/* The frame's pages in the display window. */
	error = i915_xd9_flip_direct_bind(flip, storage, first_page, pages, &slot);
	if (error != 0) {
		*reason = "ggtt";
		return error;
	}

	/*
	 * The lease's first flip leaves the firmware's surface: a fault seen
	 * while the plane read that surface is not one of the frames', so the
	 * faults are counted from here on.
	 */
	if (flip->armed == 0U)
		flip->faults = 0U;

	/* Points the plane at the frame, with the frame's row pitch; it latches at the next vertical blank. */
	i915_xd9_flip_arm(flip, slot->surf, request->stride / I915_XD9_FLIP_STRIDE_UNIT, rgbx);
	flip->armed = slot->surf;
	flip->flips++;
	slot->used = flip->flips;

	/* Waits until the plane shows it: the frame shown before is then no longer read. */
	error = i915_xd9_flip_latch(flip, slot->surf);
	if (error != 0)
		return error;

	/* How long the two waits took, in the log now and then (nothing was copied). */
	latched = drv_i915_perf_now();
	i915_xd9_flip_time(flip, 1, 0U, latched - started, request->width, request->height);

	/* Succeeded: the plane shows the frame itself. */
	return 0;
}

/*
 * Finds the slot that binds a frame's pages, or binds them into a free
 * slot or the one the plane used longest ago and does not show (its
 * binding given back first), taking a share reference on the frame's
 * object.  A window without room gives every slot the plane does not show
 * back and is tried once more.  Returns 0 with the slot, ENOSPC when no
 * slot or no room is left, or the binding's error.
 */
static int
i915_xd9_flip_direct_bind(
	struct i915_xd9_flip *flip,
	struct i915_gem_object *storage,
	unsigned first_page,
	unsigned pages,
	struct i915_xd9_flip_direct **bound)
{
	struct i915_xd9_flip_direct *slot;
	uint64_t physical;
	uint64_t surf;
	unsigned ggtt_page;
	unsigned index;
	int error;

	*bound = NULL;

	/* The same pages of the same object are bound already. */
	for (index = 0U; index < I915_XD9_FLIP_DIRECT_SLOTS; index++) {
		slot = &flip->direct[index];
		if (slot->source == storage &&
		    slot->first_page == first_page &&
		    slot->pages == pages) {
			*bound = slot;
			return 0;
		}
	}

	/* A slot for the frame: a free one, or the oldest the plane does not show, given back. */
	slot = i915_xd9_flip_direct_victim(flip);
	if (slot == NULL)
		return ENOSPC;
	if (slot->source != NULL)
		i915_xd9_flip_direct_release(flip, slot);

	/* The frame's pages, aligned and guarded in the display window. */
	physical = (uint64_t)storage->run.paddr + (uint64_t)first_page * I915_XD9_FLIP_PAGE_BYTES;
	error = drv_i915_gt_display_bind_run(flip->gm, physical, pages, I915_XD9_FLIP_ALIGN_PAGES, I915_XD9_FLIP_GUARD_PAGES, &ggtt_page);

	/* A window without room is emptied of every frame the plane does not show, and tried once more. */
	if (error == ENOSPC) {
		i915_xd9_flip_direct_release_unshown(flip, 0);
		error = drv_i915_gt_display_bind_run(flip->gm, physical, pages, I915_XD9_FLIP_ALIGN_PAGES, I915_XD9_FLIP_GUARD_PAGES, &ggtt_page);
	}

	/* Reports pages the window cannot hold. */
	if (error != 0)
		return error;

	/* The plane's surface register holds a 32-bit GGTT address. */
	surf = (uint64_t)ggtt_page * I915_XD9_FLIP_PAGE_BYTES;
	if ((surf >> 32) != 0U) {
		drv_i915_gt_display_unbind_run(flip->gm, ggtt_page, pages, I915_XD9_FLIP_GUARD_PAGES);
		return ERANGE;
	}

	/* The slot's reference keeps the backing alive while the plane may read it. */
	mutex_lock(&flip->device->mutex);

	storage->share_refs++;

	mutex_unlock(&flip->device->mutex);

	/* Succeeded: the slot binds the frame. */
	slot->source = storage;
	slot->first_page = first_page;
	slot->pages = pages;
	slot->ggtt_page = ggtt_page;
	slot->surf = (uint32_t)surf;
	slot->used = flip->flips;
	*bound = slot;
	return 0;
}

/*
 * Chooses the slot a new frame is bound into: a free one, else the one
 * used longest ago whose surface is neither armed nor live.  Returns NULL
 * when every slot is shown.
 */
static struct i915_xd9_flip_direct *
i915_xd9_flip_direct_victim(
	struct i915_xd9_flip *flip)
{
	struct i915_xd9_flip_direct *slot;
	struct i915_xd9_flip_direct *oldest;
	uint32_t live;
	unsigned index;

	/* A free slot. */
	for (index = 0U; index < I915_XD9_FLIP_DIRECT_SLOTS; index++) {
		slot = &flip->direct[index];
		if (slot->source == NULL)
			return slot;
	}

	/* The surface the plane shows now. */
	live = drv_i915_xd9_plane_surf_live(&flip->io, flip->readout.pipe);

	/* The oldest slot the plane neither shows nor is armed to show. */
	oldest = NULL;
	for (index = 0U; index < I915_XD9_FLIP_DIRECT_SLOTS; index++) {
		slot = &flip->direct[index];
		if (slot->surf == live || slot->surf == flip->armed)
			continue;
		if (oldest == NULL || slot->used < oldest->used)
			oldest = slot;
	}

	/* Succeeded: the slot, or NULL. */
	return oldest;
}

/* Gives a slot's binding and its share reference back; the slot is free after it. */
static void
i915_xd9_flip_direct_release(
	struct i915_xd9_flip *flip,
	struct i915_xd9_flip_direct *slot)
{
	/* A free slot holds nothing. */
	if (slot->source == NULL)
		return;

	/* The pages back to scratch, and the window's room back. */
	drv_i915_gt_display_unbind_run(flip->gm, slot->ggtt_page, slot->pages, I915_XD9_FLIP_GUARD_PAGES);

	/* The reference back; the last one frees a backing its session destroyed. */
	mutex_lock(&flip->device->mutex);

	drv_i915_gem_share_put(&flip->device->gem, slot->source);

	mutex_unlock(&flip->device->mutex);

	/* Succeeded: the slot is free. */
	kern_memset(slot, 0, sizeof(*slot));
}

/*
 * Gives back every slot whose surface the plane neither shows nor is
 * armed to show.  A slot the plane still shows keeps its binding and its
 * reference (for ever, when the display stops); at the end of a lease or
 * of the flips (ending nonzero) that is logged, since the plane should
 * show the firmware's surface by then.
 */
static void
i915_xd9_flip_direct_release_unshown(
	struct i915_xd9_flip *flip,
	int ending)
{
	struct i915_xd9_flip_direct *slot;
	uint32_t live;
	unsigned index;

	/* Nothing to release without the device's registers. */
	if (flip->mmio == NULL)
		return;

	/* The surface the plane shows now. */
	live = drv_i915_xd9_plane_surf_live(&flip->io, flip->readout.pipe);

	/* Each bound slot not shown. */
	for (index = 0U; index < I915_XD9_FLIP_DIRECT_SLOTS; index++) {
		slot = &flip->direct[index];
		if (slot->source == NULL)
			continue;
		if (slot->surf == live || slot->surf == flip->armed) {
			if (ending)
				kern_logf("i915: xd9-flip: XXX the presented frame at 0x%08x is still on the plane; it stays bound\n", slot->surf);
			continue;
		}
		i915_xd9_flip_direct_release(flip, slot);
	}
}

/* Reports nonzero when a surface is a presented frame bound for direct scanout. */
static int
i915_xd9_flip_is_direct(
	const struct i915_xd9_flip *flip,
	uint32_t surf)
{
	unsigned index;

	/* No surface is armed. */
	if (surf == 0U)
		return 0;

	/* A bound slot's surface. */
	for (index = 0U; index < I915_XD9_FLIP_DIRECT_SLOTS; index++) {
		if (flip->direct[index].source != NULL && flip->direct[index].surf == surf)
			return 1;
	}

	/* Succeeded: a buffer of the driver's or the firmware's surface. */
	return 0;
}

/*
 * Logs the way a frame was shown when it differs from the frame before's,
 * or is the lease's first: zero-copy (reason NULL), or copied with the
 * reason.  The boot logs I915_XD9_FLIP_PATH_LINES such lines at most.
 */
static void
i915_xd9_flip_path(
	struct i915_xd9_flip *flip,
	const char *reason,
	const struct gpu_display_present *request)
{
	/* The same way as the frame before says nothing new. */
	if (flip->path_logged && reason == flip->path_reason)
		return;

	/* The way of this frame, logged while the boot's lines last. */
	flip->path_reason = reason;
	flip->path_logged = 1;
	if (flip->path_lines >= I915_XD9_FLIP_PATH_LINES)
		return;
	flip->path_lines++;

	/* Zero-copy, or copied and why. */
	if (reason == NULL) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: flip %llu: zero-copy, the plane scans out the presented %ux%u frame (stride %u)\n",
		    (unsigned long long)flip->flips,
		    request->width,
		    request->height,
		    request->stride);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: flip %llu: copied by the GPU (%s): %ux%u frame, stride %u, format %u, offset %llu, flags 0x%x\n",
		    (unsigned long long)flip->flips + 1U,
		    reason,
		    request->width,
		    request->height,
		    request->stride,
		    request->format,
		    (unsigned long long)request->offset,
		    request->flags);
	}

	/* The last line says the later changes go uncounted in the log. */
	if (flip->path_lines == I915_XD9_FLIP_PATH_LINES)
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: further changes between zero-copy and copied flips are not logged; the timing lines count both\n");
}

/*
 * Draws a frame into the buffer the plane does not show and flips to it:
 * waits until the flip armed before has latched, has the GPU copy the
 * frame's top-left part the plane has room for, and arms the flip, which
 * latches at the next vertical blank.  Returns 0, EINVAL for a session
 * without an executor or a frame not in its address space, the copy's
 * error, or the flips' own (the mapping's or the latch's, recorded).
 */
static int
i915_xd9_flip_copy_present(
	struct i915_device *device,
	struct i915_xd9_flip *flip,
	struct i915_session *owner,
	struct i915_gem_object *storage,
	const struct gpu_display_present *request)
{
	struct i915_scanout *back;
	struct i915_gfx_surface src;
	struct i915_gfx_surface dst;
	struct i915_gfx_rect rect;
	uint64_t started;
	uint64_t waited;
	uint64_t copied;
	int error;

	/* Without an executor or a frame in the session's space, nothing can be copied. */
	if (owner->vk == NULL)
		return EINVAL;
	if (storage->va == 0U)
		return EINVAL;

	/* Makes both buffers addressable in the session's space; buffers no space can name end the flips. */
	error = i915_xd9_flip_map(device, owner->vm);
	if (error != 0) {
		flip->failure = "the buffers could not be mapped for the GPU";
		return error;
	}

	/* Waits until the plane shows the flip armed before, so the other buffer is free. */
	started = drv_i915_perf_now();
	if (flip->armed != 0U) {
		error = i915_xd9_flip_latch(flip, flip->armed);
		if (error != 0)
			return error;
	}

	/* When the wait ended. */
	waited = drv_i915_perf_now();

	/* The frame as the GPU sees it, in the order it was presented. */
	src.va = storage->va + request->offset;
	src.width = request->width;
	src.height = request->height;
	src.pitch = request->stride;
	src.format = VK_FORMAT_R8G8B8A8_UNORM;
	if (request->format == GPU_PIXEL_BGRA8888)
		src.format = VK_FORMAT_B8G8R8A8_UNORM;
	src.tiled = 0U;

	/* The buffer the plane does not show, in the plane's byte order. */
	back = &flip->buffer[flip->back];
	dst.va = flip->map_va[flip->back];
	dst.width = back->width;
	dst.height = back->height;
	dst.pitch = back->pitch;
	dst.format = VK_FORMAT_B8G8R8A8_UNORM;
	if (flip->readout.rgbx)
		dst.format = VK_FORMAT_R8G8B8A8_UNORM;
	dst.tiled = 0U;

	/* The frame's top-left part the plane has room for, unscaled. */
	rect.x = 0;
	rect.y = 0;
	rect.w = request->width;
	if (rect.w > back->width)
		rect.w = back->width;
	rect.h = request->height;
	if (rect.h > back->height)
		rect.h = back->height;

	/* Copies it and waits until the copy has reached memory. */
	error = drv_i915_gfx_rect(owner->vk, &dst, &rect, &src, &rect, NULL, 0);
	if (error != 0)
		return error;

	/* When the copy ended. */
	copied = drv_i915_perf_now();

	/*
	 * The lease's first flip leaves the firmware's surface: a fault seen
	 * while the plane read that surface is not one of the driver's
	 * buffers', so the faults are counted from here on.
	 */
	if (flip->armed == 0U)
		flip->faults = 0U;

	/* Points the plane at the buffer (its pin keeps the address within 32 bits); it latches at the next vertical blank. */
	i915_xd9_flip_arm(flip, (uint32_t)back->surf, back->stride_units, flip->readout.rgbx);
	flip->armed = (uint32_t)back->surf;
	flip->back ^= 1U;
	flip->flips++;

	/* How long the wait and the copy took, in the log now and then. */
	i915_xd9_flip_time(flip, 0, copied - waited, waited - started, rect.w, rect.h);

	/* Succeeded: the frame's flip is armed. */
	return 0;
}

/* Makes and pins the cursor plane's two 64x64 buffers, transparent; the caller frees what was made on failure. */
static int
i915_xd9_flip_cursor_make(
	struct i915_xd9_flip *flip)
{
	struct i915_xd9_flip_cursor *cursor;
	unsigned index;
	int error;

	/* The cursor of the flips. */
	cursor = &flip->cursor;

	/* Each buffer: its backing, its GGTT range, transparent. */
	for (index = 0U; index < 2U; index++) {
		error = drv_i915_scanout_create(flip->gm, I915_XD9_CURSOR_SIDE, I915_XD9_CURSOR_SIDE, I915_FOURCC_XRGB8888, I915_MOD_LINEAR, &cursor->buffer[index]);
		if (error != 0)
			return error;

		/* Made: freed on a failure. */
		cursor->buffer_made[index] = 1;

		/* Its GGTT range. */
		error = drv_i915_scanout_pin(&cursor->buffer[index], "xd9 cursor");
		if (error != 0)
			return error;

		/* Transparent, as the display engine reads it. */
		kern_memset(cursor->buffer[index].cpu, 0, cursor->buffer[index].size);
		drv_i915_scanout_publish(&cursor->buffer[index]);
	}

	/* Succeeded: the cursor plane can be offered. */
	cursor->made = 1;
	cursor->front = 0U;
	return 0;
}

/*
 * Turns the cursor plane off and frees its buffers once a vertical blank
 * has taken the plane off them.  A buffer that cannot be given back is
 * kept.
 */
static void
i915_xd9_flip_cursor_free(
	struct i915_xd9_flip *flip)
{
	struct i915_xd9_flip_cursor *cursor;
	unsigned index;
	int error;

	/* The cursor of the flips. */
	cursor = &flip->cursor;

	/* A shown cursor goes off, and the vertical blank that takes it is waited for. */
	if (cursor->on) {
		drv_i915_xd9_cursor_program(&flip->io, flip->readout.pipe, 0, 0, 0, 0U);
		cursor->on = 0;
		(void)drv_i915_xd9_pipe_wait_vblank(&flip->io, flip->readout.pipe);
	}

	/* Each buffer made: the GGTT range, then the backing. */
	cursor->made = 0;
	for (index = 0U; index < 2U; index++) {
		if (!cursor->buffer_made[index])
			continue;

		/* A buffer that was never pinned has no range to give back. */
		if (cursor->buffer[index].state >= I915_SCANOUT_PINNED) {
			error = drv_i915_scanout_unpin(&cursor->buffer[index]);
			if (error != 0) {
				kern_logf("i915: xd9-flip: XXX cursor buffer %u could not be unpinned: %d; it is kept\n", index, error);
				continue;
			}
		}

		/* The backing. */
		error = drv_i915_scanout_destroy(&cursor->buffer[index]);
		if (error != 0)
			kern_logf("i915: xd9-flip: XXX cursor buffer %u could not be destroyed: %d\n", index, error);

		/* Succeeded: the buffer is gone. */
		cursor->buffer_made[index] = 0;
	}
}

/*
 * Writes the cursor plane's state: shown at its place from the buffer its
 * base names while the lease asks for it shown and a part of it is on the
 * pipe, else off.  The lease's first shown cursor is logged.
 */
static void
i915_xd9_flip_cursor_write(
	struct i915_xd9_flip *flip)
{
	struct i915_xd9_flip_cursor *cursor;
	uint32_t base;
	int visible;
	int show;

	/* The cursor of the flips. */
	cursor = &flip->cursor;
	if (!cursor->made)
		return;

	/* Shown when asked for, with an image, and on the pipe. */
	show = 0;
	if (cursor->shown && cursor->has_image) {
		visible = drv_i915_xd9_cursor_visible(cursor->x, cursor->y, flip->active_width, flip->active_height);
		if (visible)
			show = 1;
	}

	/* An off cursor stays off without a write. */
	if (!show && !cursor->on)
		return;

	/* The registers, the base's write arming them. */
	base = (uint32_t)cursor->buffer[cursor->front].surf;
	drv_i915_xd9_cursor_program(&flip->io, flip->readout.pipe, show, cursor->x, cursor->y, base);
	cursor->on = show;

	/* Succeeded: the lease's first shown cursor in the log. */
	if (show && !cursor->logged) {
		cursor->logged = 1;
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: cursor plane in use on pipe %c (64x64 ARGB at 0x%08x, first at %d,%d)\n",
		    'A' + (int)flip->readout.pipe,
		    base,
		    (int)cursor->x,
		    (int)cursor->y);
	}
}

/* Makes and pins the two buffers of the plane's extent; the caller frees what was made on failure. */
static int
i915_xd9_flip_make_buffers(
	struct i915_xd9_flip *flip)
{
	unsigned index;
	int error;

	/* Each buffer: its backing and its GGTT range. */
	for (index = 0U; index < 2U; index++) {
		error = drv_i915_scanout_create(flip->gm, flip->readout.width, flip->readout.height, I915_FOURCC_XRGB8888, I915_MOD_LINEAR, &flip->buffer[index]);
		if (error != 0)
			return error;

		/* Made: freed on a failure. */
		flip->made[index] = 1;

		/* Its GGTT range. */
		error = drv_i915_scanout_pin(&flip->buffer[index], "xd9 flip");
		if (error != 0)
			return error;
	}

	/* Succeeded: both buffers have a surface address. */
	return 0;
}

/* Unpins and destroys the buffers made, leaving the abandoned ones alone. */
static void
i915_xd9_flip_free_buffers(
	struct i915_xd9_flip *flip)
{
	unsigned index;
	int error;

	/* Each buffer made: the GGTT range, then the backing. */
	for (index = 0U; index < 2U; index++) {
		if (!flip->made[index])
			continue;

		/* A buffer that was never pinned has no range to give back. */
		if (flip->buffer[index].state >= I915_SCANOUT_PINNED) {
			error = drv_i915_scanout_unpin(&flip->buffer[index]);
			if (error != 0) {
				kern_logf("i915: xd9-flip: XXX buffer %u could not be unpinned: %d; it is kept\n", index, error);
				continue;
			}
		}

		/* The backing. */
		error = drv_i915_scanout_destroy(&flip->buffer[index]);
		if (error != 0)
			kern_logf("i915: xd9-flip: XXX buffer %u could not be destroyed: %d\n", index, error);

		/* Succeeded: the buffer is gone. */
		flip->made[index] = 0;
	}
}

/*
 * Maps both buffers uncached into a presenting session's address space.
 *
 * One address space holds them at a time, from the first presentation of
 * a lease to its end: the same one again is a no-op, another is refused
 * with EBUSY.  Returns 0, or the address space's error.
 */
static int
i915_xd9_flip_map(
	struct i915_device *device,
	struct i915_ppgtt *vm)
{
	struct i915_xd9_flip *flip;
	struct i915_gt_object *object;
	uint64_t va;
	uint64_t dma;
	unsigned index;
	unsigned page;
	int error;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* The buffers are already in this address space. */
	if (flip->map_vm == vm)
		return 0;

	/* One presenting address space at a time. */
	if (flip->map_vm != NULL)
		return EBUSY;

	/* Maps each buffer under the device mutex, which guards the address spaces. */
	mutex_lock(&device->mutex);

	error = 0;
	for (index = 0U; index < 2U && error == 0; index++) {
		object = flip->buffer[index].obj;

		/* Reserves a range as large as the buffer; ranges are never reused. */
		error = drv_i915_ppgtt_va_alloc(vm, (uint64_t)object->pages * I915_XD9_FLIP_PAGE_BYTES, &va);
		if (error != 0)
			break;

		/* Maps every page uncached, in order, so the GPU's writes reach the memory the plane reads. */
		for (page = 0U; error == 0 && page < object->pages; page++) {
			error = drv_i915_gt_object_page_dma(object, page, &dma);
			if (error != 0) {
				error = EIO;
				break;
			}

			/* The page, uncached, in order. */
			error = drv_i915_ppgtt_insert_uncached(vm, va + (uint64_t)page * I915_XD9_FLIP_PAGE_BYTES, dma, 1U);
		}

		/* The buffer's range. */
		flip->map_va[index] = va;
	}

	/* A buffer that could not be mapped is pointed back at scratch with the ones before it. */
	if (error != 0) {
		while (index > 0U) {
			index--;
			if (flip->map_va[index] != 0U)
				i915_xd9_flip_clear(flip, vm, index);
			flip->map_va[index] = 0U;
		}

		mutex_unlock(&device->mutex);
		return error;
	}

	/* The address space holds the buffers from here on. */
	flip->map_vm = vm;

	mutex_unlock(&device->mutex);

	/* Succeeded: the GPU can draw into both buffers. */
	return 0;
}

/*
 * Unmaps both buffers from the address space that holds them.
 *
 * XXX: the session address space never reuses a range, so the ranges are
 * only cleared, not given back.
 */
static void
i915_xd9_flip_unmap(
	struct i915_device *device)
{
	struct i915_xd9_flip *flip;
	unsigned index;

	/* The flips of the one device. */
	flip = &i915_xd9_flip_state;

	/* No address space holds the buffers. */
	if (flip->map_vm == NULL)
		return;

	/* Points both ranges back at scratch under the device mutex. */
	mutex_lock(&device->mutex);

	for (index = 0U; index < 2U; index++) {
		i915_xd9_flip_clear(flip, flip->map_vm, index);
		flip->map_va[index] = 0U;
	}

	mutex_unlock(&device->mutex);

	/* No address space holds the buffers from here on. */
	flip->map_vm = NULL;
}

/*
 * Points one buffer's range back at scratch.  A buffer the engine may still
 * write is kept for good: its pages and binding are never given back.
 */
static void
i915_xd9_flip_clear(
	struct i915_xd9_flip *flip,
	struct i915_ppgtt *vm,
	unsigned index)
{
	struct i915_gt_object *object;
	int error;

	object = flip->buffer[index].obj;
	error = drv_i915_ppgtt_clear(vm, flip->map_va[index], object->pages);
	if (error != 0)
		object->keep = 1;
}

/*
 * Waits until the plane's live surface is the given one.
 *
 * Sleeps a millisecond at a time; the flip-done interrupt ends a sleep early.
 * Returns 0 with the latch's tick recorded, ETIMEDOUT after
 * I915_XD9_FLIP_LATCH_MS, or EIO when one of the driver's buffers latched
 * but the plane faulted reading it (the screen would show nothing of it);
 * either failure is recorded for the stop's line.
 */
static int
i915_xd9_flip_latch(
	struct i915_xd9_flip *flip,
	uint32_t surf)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t live;
	uint32_t faults;

	/* Reads the live surface until it is the one asked for, or the time is up. */
	deadline = clock_ticks() + kern_ms_to_ticks(I915_XD9_FLIP_LATCH_MS) + 1U;
	for (;;) {
		live = drv_i915_xd9_plane_surf_live(&flip->io, flip->readout.pipe);
		if (live == surf)
			break;

		/* The time is up: the flip did not latch. */
		now = clock_ticks();
		if (now >= deadline) {
			flip->failure = "a flip did not latch within 100 ms";
			return ETIMEDOUT;
		}

		/* Sleeps until the flip-done interrupt, or a millisecond at most. */
		(void)drv_i915_wait_for_completion(&flip->done, now + kern_ms_to_ticks(I915_XD9_FLIP_POLL_MS));
	}

	/* The faults the handler saw, and one it has not served yet. */
	faults = drv_i915_xd9_plane_fault(&flip->io, flip->readout.pipe);
	faults |= flip->faults;

	/* A buffer of the driver's the plane could not read shows nothing; the firmware's surface is the way back. */
	if (faults != 0U && surf != flip->readout.surf) {
		flip->faults = faults;
		flip->failure = "the plane faulted reading the driver's buffer";
		return EIO;
	}

	/* Succeeded: the plane shows the surface from this tick on. */
	flip->latched_tick = clock_ticks();
	return 0;
}

/*
 * Points the plane at a surface of a byte order (rgbx nonzero: R, G, B,
 * X): the control first when the order differs from the one the plane
 * has, then the stride when it differs, then the surface, whose write
 * arms them all for the next vertical blank.
 */
static void
i915_xd9_flip_arm(
	struct i915_xd9_flip *flip,
	uint32_t surf,
	uint32_t stride,
	int rgbx)
{
	uint32_t control;

	/* A stale completion would only end the next sleep early; it starts empty for this flip. */
	drv_i915_reinit_completion(&flip->done);

	/* The firmware's control with the surface's byte order, when it changes. */
	control = drv_i915_xd9_flip_plane_control(flip->firmware_control, rgbx);
	if (control != flip->control) {
		drv_i915_xd_io_write(&flip->io, I915_XD9_PLANE_CTL(flip->readout.pipe), control);
		flip->control = control;
		i915_xd9_flip_log_order(flip);
	}

	/* Succeeded: the stride when it changes, and the surface that arms them. */
	drv_i915_xd9_plane_flip(&flip->io, flip->readout.pipe, surf, stride);
}

/*
 * Logs, once each in the boot, the plane's byte order changed from the
 * firmware's (for a frame scanned out in the other order) and given back
 * to it.
 */
static void
i915_xd9_flip_log_order(
	struct i915_xd9_flip *flip)
{
	/* Given back to the firmware's control. */
	if (flip->control == flip->firmware_control) {
		if (flip->order_restored_logged)
			return;
		flip->order_restored_logged = 1;
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: PLANE_CTL 0x%08x: the plane's byte order is the firmware's again (logged once)\n", flip->control);
		return;
	}

	/* Succeeded: changed from it. */
	if (flip->order_changed_logged)
		return;
	flip->order_changed_logged = 1;
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: PLANE_CTL 0x%08x (firmware 0x%08x): the plane reads the frame as %s (logged once)\n",
	    flip->control,
	    flip->firmware_control,
	    ((flip->control & I915_XD9_PLANE_CTL_RGBX) != 0U) ? "R, G, B, X" : "B, G, R, X");
}

/*
 * Puts the panel's native mode back when the active one differs from it.
 *
 * The mode that stays is told to the console's check (mode_restored is
 * zero then).  Returns 0, or the error of the mode change.
 */
static int
i915_xd9_flip_native_mode(
	struct i915_device *device,
	struct i915_xd9_flip *flip)
{
	int error;

	/* The native mode is on, unless it is set below. */
	flip->mode_restored = 1;
	if (flip->active_width == flip->native_width && flip->active_height == flip->native_height)
		return 0;

	/* A mode that could not be set stays. */
	error = drv_i915_xd9_panel_set_mode(device, flip->native_width, flip->native_height);
	if (error != 0) {
		flip->mode_restored = 0;
		return error;
	}

	/* Succeeded: the native mode. */
	return 0;
}

/*
 * Points the plane back at the firmware's surface and stride, and waits
 * for the latch.
 *
 * Returns 0, or ETIMEDOUT when the plane did not take the firmware's
 * surface back.
 */
static int
i915_xd9_flip_restore(
	struct i915_xd9_flip *flip)
{
	int error;

	/* Nothing of the driver's was ever armed since the claim. */
	if (flip->armed == 0U)
		return 0;

	/* The firmware's surface and stride, armed together. */
	i915_xd9_flip_arm(flip, flip->readout.surf, flip->firmware_stride, flip->readout.rgbx);

	/* Waits until the plane shows it. */
	error = i915_xd9_flip_latch(flip, flip->readout.surf);
	if (error != 0)
		return error;

	/* No buffer of the driver's is armed or shown. */
	flip->armed = 0U;
	flip->back = 0U;

	/* Succeeded: the firmware's surface is on the screen. */
	return 0;
}

/*
 * Enables the plane's flip-done and fault interrupts on the flip pipe:
 * clears what is pending, enables the sources and unmasks them.  The other
 * display sources stay as the device start left them (masked and
 * disabled).
 */
static void
i915_xd9_flip_irq_enable(
	struct i915_xd9_flip *flip)
{
	/* Already enabled for this lease. */
	if (flip->irq_on)
		return;

	/* A stale flip done or fault cleared, and no fault seen yet in this lease. */
	drv_i915_xd9_flip_irq_clear(&flip->io, flip->readout.pipe);
	flip->faults = 0U;

	/* The handler acknowledges the sources from here on. */
	flip->irq_on = 1;

	/* Succeeded: the sources enabled and unmasked. */
	drv_i915_xd9_flip_irq_unmask(&flip->io, flip->readout.pipe);
}

/* Masks and disables the plane's flip-done and fault interrupts and clears what is pending. */
static void
i915_xd9_flip_irq_disable(
	struct i915_xd9_flip *flip)
{
	/* Not enabled. */
	if (!flip->irq_on)
		return;

	/* The sources masked and disabled, and what is pending cleared. */
	drv_i915_xd9_flip_irq_mask(&flip->io, flip->readout.pipe);
	drv_i915_xd9_flip_irq_clear(&flip->io, flip->readout.pipe);

	/* Succeeded: the handler leaves the source alone from here on. */
	flip->irq_on = 0;
}

/*
 * Sums the copy and wait times and logs them: the first frame alone, then
 * every I915_XD9_FLIP_TIMING_FRAMES frames how many went zero-copy and
 * how many were copied, the copies' mean time and the frames' mean wait,
 * in microseconds.  A zero-copy frame (direct) copied nothing; its wait
 * is the previous flip's latch and its own.
 */
static void
i915_xd9_flip_time(
	struct i915_xd9_flip *flip,
	int direct,
	uint64_t gpu_ns,
	uint64_t wait_ns,
	uint32_t width,
	uint32_t height)
{
	uint64_t gpu_us;
	uint32_t copied;

	/* The first frame tells how long one copy takes, or that none was made. */
	if (flip->flips == 1U) {
		if (direct) {
			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: frame 1 %ux%u zero-copy latch_wait_us=%llu flip-done irqs %llu\n",
			    width,
			    height,
			    (unsigned long long)(wait_ns / I915_XD9_FLIP_NS_PER_US),
			    (unsigned long long)flip->irq_count);
		} else {
			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: frame 1 %ux%u gpu_copy_us=%llu flip-done irqs %llu\n",
			    width,
			    height,
			    (unsigned long long)(gpu_ns / I915_XD9_FLIP_NS_PER_US),
			    (unsigned long long)flip->irq_count);
		}
		return;
	}

	/* The later frames are summed. */
	flip->gpu_ns += gpu_ns;
	flip->wait_ns += wait_ns;
	flip->timed++;
	if (direct)
		flip->timed_direct++;

	/* Not yet a whole period. */
	if (flip->timed < I915_XD9_FLIP_TIMING_FRAMES)
		return;

	/* The copies' mean time, over the copied frames only. */
	copied = flip->timed - flip->timed_direct;
	gpu_us = 0U;
	if (copied != 0U)
		gpu_us = flip->gpu_ns / copied / I915_XD9_FLIP_NS_PER_US;

	/* The period's counts and means, and a new period. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-flip: %llu flips, the last %u (%u zero-copy, %u copied) at gpu_copy_us=%llu latch_wait_us=%llu each, flip-done irqs %llu\n",
	    (unsigned long long)flip->flips,
	    flip->timed,
	    flip->timed_direct,
	    copied,
	    (unsigned long long)gpu_us,
	    (unsigned long long)(flip->wait_ns / flip->timed / I915_XD9_FLIP_NS_PER_US),
	    (unsigned long long)flip->irq_count);
	flip->gpu_ns = 0U;
	flip->wait_ns = 0U;
	flip->timed = 0U;
	flip->timed_direct = 0U;
}

