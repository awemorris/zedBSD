/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The present path of the resident node.
 *
 * The node's resident display is the eDP panel (or the HDMI output the
 * boot chose), with one full-output plane and the panel's own mode; the
 * other connectors are outputs of their own (head.c), and a connected one
 * that the limit of outputs lit at once keeps dark is marked limited.  The
 * connectors' hot-plug moves the topology, which the display events
 * report.  A session claims an output and gets a lease; its
 * presentations name the lease, so a stale presentation after a release is
 * refused.  Two routes show a frame:
 *
 *   shared   the frame is a blob the rendering connection exported and the
 *            display connection imported: on the resident output the
 *            plane is flipped to the frame where it lies when it can scan
 *            it out (zero-copy, below), else the GPU copies it (scaled by
 *            a whole factor, centred) into the panel's back buffer, then
 *            the panel flips.  No CPU touches the pixels.
 *   copied   the frame is ordinary storage: the CPU copies it the same way.
 *
 * Every presentation is queued to the request worker and waited for.  The
 * first one makes the worker enter the display window: the panel is lit
 * (the resident run of modeset.c) and the worker keeps serving every
 * request from inside the window.  A release does not make it leave: the
 * output holds the last picture of the lease that ended, and the next
 * lease's first frame is drawn into the other buffer and flipped to, so a
 * login or a logout (the greeter's lease, then the session's, then the
 * greeter's again) never goes dark.  A hold that no lease
 * ends within I915_PRESENT_HOLD_MS, or the shutdown, makes the worker
 * leave the window, and the panel is stopped through its stop path.
 *
 * The console picture: a hold that runs out does not stop the panel when
 * the firmware's framebuffer can be shown again (the firmware's pages are
 * still below the driver's in the GGTT, the output is the firmware's, and
 * the framebuffer is the size the plane shows, in the plane's own format
 * and row steps).  The worker flips the plane to those pages and stays in
 * the window, which is the console picture: the display core's question
 * (the console operation, once no lease is left) ends the hold at once, and
 * the flip tells the core to ask again, so the text console draws on the
 * screen again after about two seconds, not ten.  The next lease's first
 * frame is a flip as after any hold; the window's end flips the plane to a
 * black panel buffer first, so the stop finds the plane on a buffer of the
 * driver's.
 *
 * FIFO: a presentation returns once its flip is armed, so the
 * presenting thread draws its next frame while the flip waits for its
 * vblank; the next presentation first waits for that flip to latch, then
 * draws into the buffer the panel stopped showing.  Every frame is shown
 * for at least one vblank and no copy ever meets the scanout, so nothing
 * tears.  A frame scanned out directly, and a copy that takes the plane
 * from one, is waited for before the presentation returns instead: the
 * session takes the frame shown before back as soon as it returns.  The
 * display wait operation waits for the latch of the newest flip.  A
 * kernel built with I915_PRESENT_NO_VSYNC set does not wait at all
 * instead, and scans nothing out directly: a frame that comes before the
 * armed flip has latched is drawn into the buffer that flip shows (the
 * newest frame wins, as in a mailbox), and the copy may meet the latch,
 * which tears.
 *
 * Zero-copy (the resident output's shared frames): the output's first
 * plane keeps the output's size, linear XRGB8888 and its watermarks, and
 * can read a frame where it lies when the frame is in either 32-bit byte
 * order (the plane's control names the order), at least the plane's
 * extent (a larger one is shown from its top-left, as when copied), with
 * a row of a whole number of 64-byte units no longer than 32 KiB,
 * starting on a page, with every byte the plane reads inside its storage
 * and below the highest address the display reaches
 * (drv_i915_present_direct_check()).  Such a frame's pages are bound into
 * the GGTT's display window, aligned to 256 KiB with 168 pages of scratch
 * on each side as a scanout buffer of the driver's, with a share
 * reference that keeps the backing alive while the plane may read it, and
 * the plane is flipped to it at the frame's pitch and order.  Any other
 * frame, and one that could not be bound, is copied as above.  Up to
 * I915_PRESENT_DIRECT_SLOTS frames stay bound (a swapchain's images are
 * presented again and again): the one used longest ago that the plane
 * does not show gives its place up, and a lease's end gives back every
 * frame but the one the output holds.  The window's end copies the frame
 * the plane shows into the first panel buffer and flips to it, so the
 * stop, and a lighting that keeps the picture, find the plane on a buffer
 * of the driver's; then every frame is given back.  The log says which
 * way the frames go whenever it changes (and for each lease's first
 * frame), with the reason a frame was copied, at most
 * I915_PRESENT_DIRECT_PATH_LINES times in a boot; every
 * I915_PRESENT_DIRECT_TIMING_FRAMES shared frames it sums up how many went
 * zero-copy, the copies' mean time and the presentations' mean wait for
 * the flips; and it says once when the plane's byte order first changes
 * from the driver's and back.  A zero-copy flip that does not latch gives
 * zero-copy flips up for the rest of the boot.  Every frame is drawn by
 * the GPU, whose writes of a colour target and of a copy do not stay in
 * the LLC (the MOCS of a target the display may scan out), and has
 * completed when it is presented (the display operation's contract).
 *
 * Beside the desktop, the overlay plane (overlay.c) may show a picture
 * under it or over it; under one, the desktop is on the second plane with
 * premultiplied alpha and the watermarks the overlay's plan gave it.  A
 * presentation keeps that arrangement: it flips the plane the desktop is
 * on, and every frame keeps its alpha (a copied one too; a buffer of an
 * ended lease is cleared to opaque black).  A commit of the planes goes
 * as a shared frame does: its desktop frame, when it names one, is scanned
 * out where it lies or copied, and shown with the picture in one update
 * (drv_i915_present_commit()).
 *
 * XXX: one desktop plane an output, one lease an output; a requested mode smaller
 * than the panel is shown scaled and centred, the display is never
 * re-timed.  A shared frame the CPU wrote through a cached mapping is
 * shown zero-copy as memory holds it, which the copy did not depend on.
 */

#include "internal.h"
#include "display.h"
#include "output.h"
#include "output-modes.h"
#include "present.h"
#include "present-direct.h"
#include "resident.h"
#include "scanout.h"
#include "control.h"
#include "display-power.h"
#include "head.h"
#include "hpd.h"
#include "survey.h"
#include "xd-dbuf.h"
#include <drivers/kapi/kcrt.h>

#include "../i915.h"
#include "../ggtt.h"
#include "../intel/display-regs-xd.h"
#include "../memory.h"
#include "../session.h"
#include "../worker.h"
#include "../vk/vk-blit.h"

#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <drivers/kapi/boot.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/text-display.h>

#include <uapi/errno.h>
#include <stddef.h>

/* The FNV-1a offset basis and prime the first-frame check hashes with. */
#define I915_PRESENT_FNV_BASIS		2166136261U
#define I915_PRESENT_FNV_PRIME		16777619U

/*
 * How long the output holds the last picture of an ended lease for the
 * next one before it is stopped.  It covers the hand-over of a login or a
 * logout (the greeter or the session exits, the next one starts and
 * presents), and bounds how long a picture of nobody stays on the screen.
 */
#define I915_PRESENT_HOLD_MS		10000U

/* How long the shutdown waits for the worker to stop a held output, in steps of 10 ms. */
#define I915_PRESENT_SHUTDOWN_STEPS	200U

/* How many of the first GPU-copied frames the check reads back. */
#define I915_PRESENT_CHECKED_FRAMES	2U

/*
 * Whether a presentation returns without waiting for its flip (the build
 * option I915_PRESENT_NO_VSYNC, default 0: FIFO, one flip per vblank and
 * a wait for each).
 */
#ifndef I915_PRESENT_NO_VSYNC
#define I915_PRESENT_NO_VSYNC		0
#endif

/*
 * Whether zero-copy flips are left out (the build option
 * I915_PRESENT_NO_ZERO_COPY, default 0: they are used), so every shared
 * frame is copied as before they existed.
 */
#ifndef I915_PRESENT_NO_ZERO_COPY
#define I915_PRESENT_NO_ZERO_COPY	0
#endif

/* The bytes of a pixel of the plane and of a frame. */
#define I915_PRESENT_DIRECT_PIXEL_BYTES	4U

/*
 * A GGTT page's address shift, and how many pages a 32-bit surface address
 * reaches (4 GiB of 4 KiB pages): the firmware's framebuffer is shown from
 * the surface address of its first page.
 */
#define I915_PRESENT_CONSOLE_PAGE_SHIFT		12U
#define I915_PRESENT_CONSOLE_SURFACE_PAGES	0x100000U

/* An opaque black pixel of a panel buffer (B, G, R 0 and A 255). */
#define I915_PRESENT_OPAQUE_BLACK	0xff000000U

/*
 * The longest one display wait waits (one second, the interface's cap),
 * the step of a wait shorter than a flip's own wait, and that wait's bound
 * (I915_XD_PICTURE_FLIP_EVENT_MS of xd-picture.c), all in microseconds.
 */
#define I915_PRESENT_WAIT_MAX_US	1000000U
#define I915_PRESENT_WAIT_STEP_US	1000U
#define I915_PRESENT_WAIT_FLIP_US	100000U

/*
 * How many lines the log gives to the changes between zero-copy and
 * copied frames in a boot, after which the changes are only counted in
 * the timing lines.
 */
#define I915_PRESENT_DIRECT_PATH_LINES	32U

/* How many shared frames one timing line of the log sums up. */
#define I915_PRESENT_DIRECT_TIMING_FRAMES	600U

/* Nanoseconds in a microsecond, for the timing lines. */
#define I915_PRESENT_DIRECT_NS_PER_US	1000U

/*
 * The GPU copy of one shared frame into a panel buffer.
 *
 * Built on the asking thread (the kernels and the session's objects are made
 * there) and read by the worker, which builds and runs the copy; it lives on
 * the asking thread's stack while the presentation is queued.
 */
struct i915_present_blit {
	/* The session's executor, whose state and batch objects the copy uses. */
	struct i915_render_session *vk;

	/* The frame as the GPU sees it. */
	struct i915_gfx_surface src;

	/* The frame as the CPU sees it (for the check of the first frames). */
	const uint32_t *cpu;
};

static int i915_present_release_locked(struct i915_device *device);
static int i915_present_blit_build(void *ctx, uint64_t dst_va, uint32_t width, uint32_t height, uint32_t pitch, uint64_t *batch_va);
static int i915_present_blit_prepare(void *session, void *object, const struct gpu_display_present *request, struct i915_present_blit *blit);
static int i915_present_shared(struct i915_device *device, void *session, void *object, struct gpu_display_present *request, int head, struct i915_present_direct_request *direct);
static int i915_present_head(struct i915_device *device, void *session, void *object, struct gpu_display_present *request);
static int i915_present_head_mode(struct i915_device *device, struct i915_display_head *head, const struct gpu_display_present *request, struct i915_display_output *previous, int *changed);
static int i915_present_same_mode(uint32_t width, uint32_t height, uint32_t refresh, const struct gpu_display_present *request);
static int i915_present_retime_locked(struct i915_device *device, const struct gpu_display_present *request);
static int i915_present_output_failed(struct i915_device *device);
static int i915_present_head_wait(struct i915_device *device, void *session, struct gpu_display_wait *request);
static int i915_present_window_retry(struct i915_display *display, int error, int *spared);
static int i915_present_unplug_take(struct i915_display *display);
static int i915_present_window_serve(void *ctx);
static void i915_present_check_frame(struct i915_display *display, const struct i915_worker_present *frame, struct i915_scanout *back, unsigned index);
static int i915_present_copy_blob(struct i915_display *display, const struct i915_worker_present *frame, struct i915_scanout *back);
static int i915_present_commit_frame(struct i915_display *display, const struct i915_worker_present *frame);
static struct i915_scanout *i915_present_target(struct i915_display *display, int *flip);
static int i915_present_flip(struct i915_display *display, int publish);
static void i915_present_hold_end(struct i915_display *display);
static void i915_present_console_facts(struct i915_display *display, struct i915_present_console_facts *facts);
static void i915_present_console_refuse(struct i915_display *display, const char *why);
static void i915_present_black(struct i915_scanout *buffer);
static void i915_present_clear_stale(struct i915_display *display, struct i915_scanout *back, uint32_t width, uint32_t height, uint32_t scale);
static int i915_present_latch(struct i915_device *device);
static void i915_present_adopt_after(struct i915_display *display, uint64_t sequence, int latched);
static int i915_present_wait_adopted(struct i915_device *device, uint64_t target, uint64_t timeout_ns);
static int i915_present_flip_stuck(struct i915_display *display);
static void i915_cursor_init(struct i915_display *display);
static int i915_cursor_check(struct i915_display *display, void *session, uint64_t lease, uint64_t generation);
static int i915_cursor_ensure_buffers(struct i915_device *device, struct i915_display_cursor *cursor);
static void i915_cursor_hw_write(struct i915_display *display, int show);
static void i915_cursor_pipe_up(struct i915_display *display);
static void i915_cursor_pipe_down(struct i915_display *display);
static void i915_cursor_release(struct i915_display *display);
static int i915_present_direct_bind(struct i915_display *display, struct i915_gem_object *source, unsigned first_page, unsigned pages, uint32_t stride, int rgbx, struct i915_present_direct_slot **bound);
static void i915_present_direct_take(struct i915_display *display, struct i915_present_direct_request *request, int idle, struct i915_present_direct_slot **taken);
static struct i915_present_direct_slot *i915_present_direct_victim(struct i915_display *display);
static void i915_present_direct_release(struct i915_display *display, struct i915_present_direct_slot *slot);
static void i915_present_direct_release_unshown(struct i915_display *display, int ending);
static struct i915_present_direct_slot *i915_present_direct_shown_slot(struct i915_display *display);
static int i915_present_direct_keep_picture(struct i915_display *display, const struct i915_present_direct_slot *slot);
static void i915_present_direct_log_order(struct i915_display *display, uint32_t plane_ctl);

/*
 * Shows a CPU frame on the panel.
 *
 * Queued to the worker and waited for: the worker lights the panel for the
 * first frame, then copies the frame into the back buffer and flips.
 */
int
drv_i915_present(
	struct i915_device *device,
	const void *pixels,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	int bgra)
{
	struct i915_worker_present item;
	int error;

	/* Describes the frame. */
	kern_memset(&item, 0, sizeof(item));
	item.pixels = pixels;
	item.width = width;
	item.height = height;
	item.stride = stride;
	item.bgra = bgra;

	/* Hands it to the worker and waits. */
	error = drv_i915_worker_sync_display(device, I915_WORKER_SYNC_PRESENT, &item);
	if (error != 0)
		return error;

	/* Succeeded: the frame is on the panel. */
	return 0;
}

/*
 * Gives the panel back: the worker leaves the display window and the panel
 * is stopped through the display's stop path.
 */
int
drv_i915_present_release(
	struct i915_device *device)
{
	struct i915_worker_present item;
	int error;

	/* A release carries no frame. */
	kern_memset(&item, 0, sizeof(item));

	/* Hands it to the worker and waits. */
	error = drv_i915_worker_sync_display(device, I915_WORKER_SYNC_RELEASE, &item);
	if (error != 0)
		return error;

	/* Succeeded: the panel is stopped, or holds the last picture for the next lease. */
	return 0;
}

/*
 * Ends a hold of the last picture before the machine goes down.
 *
 * Runs from the PCI shutdown.  Every later hold is refused, and a hold in
 * progress makes the worker leave the window: the output is stopped, as it
 * was before a hold existed, instead of showing a picture of nobody while
 * the machine halts.  Waits a bounded time for the stop.  A lease that is
 * still held keeps its output.
 */
void
drv_i915_present_shutdown(
	struct i915_device *device)
{
	struct i915_display *display;
	unsigned long irq;
	unsigned step;
	int holding;

	display = device->display;

	/* A device without a display holds nothing. */
	if (display == NULL)
		return;

	/*
	 * hold_ended refuses every later hold and ends the current one; the
	 * worker sees it in its next look at the queue.
	 */
	irq = spin_lock_irqsave(&device->irq_lock);

	display->window.hold_ended = 1;
	holding = display->window.holding;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Nothing is held: nothing to stop. */
	if (!holding)
		return;

	/* Wakes the worker to see the end of the hold. */
	drv_i915_worker_wake(device);

	/* Waits, in bounded steps, until the worker has stopped the output. */
	for (step = 0U; step < I915_PRESENT_SHUTDOWN_STEPS; step++) {
		/* Gives the worker 10 ms to leave the window and stop the output. */
		kern_usleep_range(10000U, 11000U);

		/* Reads whether it still holds the picture. */
		irq = spin_lock_irqsave(&device->irq_lock);

		holding = display->window.holding;

		spin_unlock_irqrestore(&device->irq_lock, irq);

		/* The worker has left the window and the output is stopped. */
		if (!holding)
			break;
	}

	/* Says whether the output was stopped before the machine goes down. */
	if (holding) {
		kern_logf("i915: resident display: XXX the held picture was not stopped within %u ms of the shutdown\n",
		    I915_PRESENT_SHUTDOWN_STEPS * 10U);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: the held picture was stopped for the shutdown\n");
	}
}

/*
 * Ends the hold of the last picture now, for a claim that moves the
 * output: the worker leaves the display window and stops the
 * output that showed it.  Unlike the shutdown, later holds are not
 * refused.  Waits a bounded time.  Returns 0 once nothing is held (also
 * when nothing was), or ETIMEDOUT.
 */
int
drv_i915_present_cut(
	struct i915_device *device)
{
	struct i915_display *display;
	unsigned long irq;
	unsigned step;
	int holding;

	/* A device without a display holds nothing. */
	display = device->display;
	if (display == NULL)
		return 0;

	/* hold_cut ends the hold in progress once; the worker sees it in its next look at the queue. */
	irq = spin_lock_irqsave(&device->irq_lock);

	holding = display->window.holding;
	if (holding)
		display->window.hold_cut = 1;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Nothing is held: nothing to stop. */
	if (!holding)
		return 0;

	/* Wakes the worker to see the end of the hold. */
	drv_i915_worker_wake(device);

	/* Waits, in bounded steps, until the worker has stopped the output. */
	for (step = 0U; step < I915_PRESENT_SHUTDOWN_STEPS; step++) {
		/* Gives the worker 10 ms to leave the window and stop the output. */
		kern_usleep_range(10000U, 11000U);

		/* Reads whether it still holds the picture. */
		irq = spin_lock_irqsave(&device->irq_lock);

		holding = display->window.holding;

		spin_unlock_irqrestore(&device->irq_lock, irq);

		/* The worker has left the window and the output is stopped. */
		if (!holding)
			break;
	}

	/* Not stopped in time. */
	if (holding)
		return ETIMEDOUT;

	/* Succeeded: nothing is held. */
	return 0;
}

/*
 * Shows a frame of the lease holder on the panel (the display present
 * operation).
 *
 * A shared blob is scanned out where it lies when the plane can, else
 * copied by the GPU; ordinary storage is copied by the CPU.  Returns
 * 0 with the completed sequence in the request, EINVAL for a session that
 * does not hold the lease, a frame larger than the panel or, on an external
 * resident output with a list of modes, of a mode not in the list, ESTALE
 * for another generation, ENXIO when the panel is unknown, or the
 * presentation's error.  A frame of another listed mode changes the mode.
 */
int
drv_i915_present_display_present(
	void *device,
	void *session,
	void *object,
	struct gpu_display_present *request)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	struct i915_resident_display *rd;
	struct i915_gem_object *storage;
	struct i915_present_direct_request shared;
	struct i915_present_direct_request *direct;
	const uint8_t *pixels;
	const char *route;
	const char *order;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	uint32_t display_id;
	uint64_t generation;
	uint64_t start;
	uint64_t waited;
	uint64_t wait_ns;
	unsigned long irq;
	int connected;
	int owns_head;
	int must_wait;
	int latched;
	int error;

	owner_device = device;
	display = owner_device->display;
	rd = &display->rd;
	storage = object;

	/* The second output's lease presents on the second output. */
	owns_head = drv_i915_head_owns(display, session, request->lease);
	if (owns_head) {
		error = i915_present_head(owner_device, session, object, request);
		if (error != 0)
			return error;

		/* Succeeded: the frame is on the second output. */
		return 0;
	}

	/* The whole presentation is timed, the wait for the lease included. */
	start = drv_i915_perf_now();

	/* Checks the lease and the frame under the lease mutex. */
	drv_i915_present_lease_init(display);
	mutex_lock(&rd->mutex);

	/* Only the lease holder presents. */
	if (rd->owner != session || rd->lease != request->lease) {
		mutex_unlock(&rd->mutex);
		return EINVAL;
	}
	((struct i915_session *)session)->priority = 1U;

	/* The resident output of this generation, still connected (a connector's identity). */
	(void)drv_i915_display_resident_identity(display, &display_id, &generation, &connected);
	if (request->generation != generation) {
		mutex_unlock(&rd->mutex);
		return ESTALE;
	}

	/* Its connector unplugged: the frame cannot be shown (the kind's own detection does not matter). */
	if (!connected) {
		mutex_unlock(&rd->mutex);
		return ENXIO;
	}

	/*
	 * An update that never latched keeps every image the output borrowed;
	 * the lease's later presentations are refused until it ends.
	 */
	if (i915_present_flip_stuck(display)) {
		mutex_unlock(&rd->mutex);
		return EBUSY;
	}

	/* A frame of another listed mode of an external display changes the output's mode. */
	error = i915_present_retime_locked(owner_device, request);
	if (error != 0) {
		mutex_unlock(&rd->mutex);
		return error;
	}

	/* The frame must fit the panel, or the output's mode just taken. */
	error = drv_i915_display_panel(display, &width, &height, &refresh);
	if (error == 0) {
		if (request->width > width || request->height > height)
			error = EINVAL;
	}

	if (error != 0) {
		mutex_unlock(&rd->mutex);
		return error;
	}

	/* FIFO: the flip the previous presentation armed latches before this frame takes the buffer it leaves. */
	waited = drv_i915_perf_now();
	error = i915_present_latch(owner_device);
	if (error != 0) {
		mutex_unlock(&rd->mutex);
		return error;
	}

	/* That flip's latch adopts the previous presentation's number (a stuck flip latched nothing). */
	if (!i915_present_flip_stuck(display))
		drv_i915_present_adopt_latched(rd);

	/* How long the wait took, for the shared frames' timing. */
	wait_ns = drv_i915_perf_now() - waited;

	/*
	 * The shared route: the plane scans the imported blob out where it
	 * lies when it can, else the GPU copies it into the panel's back
	 * buffer.
	 */
	direct = NULL;
	if ((request->flags & GPU_DISPLAY_PRESENT_BLOB) != 0U) {
		drv_i915_present_direct_describe(display, &shared, storage, request);
		direct = &shared;
		error = i915_present_shared(owner_device, session, object, request, 0, direct);
	} else {
		/* The copied route: the core checked the extent against the storage, which is ordinary managed RAM. */
		pixels = (const uint8_t *)kern_pmem_to_kernel(storage->run.paddr) + request->offset;
		error = drv_i915_present(owner_device, pixels, request->width, request->height, request->stride, request->format == GPU_PIXEL_BGRA8888);
	}

	/*
	 * The session takes the frame shown before back when this returns: a
	 * frame scanned out directly, or one a copy took the plane from, must
	 * be off the plane by then, so the flip latches first.  A zero-copy
	 * flip that does not latch gives zero-copy flips up.
	 */
	latched = 0;
	if (error == 0) {
		must_wait = drv_i915_present_direct_must_wait(display, direct);
		if (must_wait) {
			waited = drv_i915_perf_now();
			error = i915_present_latch(owner_device);
			wait_ns += drv_i915_perf_now() - waited;
			if (error == 0)
				latched = 1;
			if (error != 0 &&
			    direct != NULL &&
			    direct->shown)
				drv_i915_present_direct_disable(display, "a zero-copy flip did not latch");
		}
	}

	/* A completed shared frame counts in the timing lines. */
	if (error == 0 && direct != NULL)
		drv_i915_present_direct_time(display, direct, wait_ns);

	/*
	 * A completed presentation: the panel shows this node's frames, the
	 * output's count and the lease's advance, and the number is adopted
	 * now when its flip latched already, else at that flip's vblank.
	 */
	if (error == 0) {
		/* A new mode that shows a frame stays. */
		if (display->retimed) {
			irq = spin_lock_irqsave(&owner_device->irq_lock);

			display->retimed = 0;

			spin_unlock_irqrestore(&owner_device->irq_lock, irq);
		}

		rd->active = 1;
		rd->sequence++;
		rd->lease_frames++;
		rd->present_tick = clock_ticks();
		request->sequence = rd->sequence;
		i915_present_adopt_after(display, rd->sequence, latched);

		/* The lease's first frame names the route it took. */
		if (rd->lease_frames == 1U) {
			route = "copied, CPU copy";
			if (direct != NULL && direct->shown) {
				route = "shared, zero-copy";
			} else if (direct != NULL) {
				route = "shared, GPU copy";
			}

			order = "RGBA";
			if (request->format == GPU_PIXEL_BGRA8888)
				order = "BGRA";

			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: first frame %ux%u (stride %u; %s; %s) shown on the %ux%u panel\n",
			    request->width,
			    request->height,
			    request->stride,
			    route,
			    order,
			    width,
			    height);
		}
	}

	mutex_unlock(&rd->mutex);

	/* Reports a failed presentation. */
	if (error != 0)
		return error;

	/* Counts the presentation's time and logs the timing once a window is over. */
	drv_i915_perf_add(&owner_device->perf, I915_PERF_PRESENT, start);
	drv_i915_perf_report(&owner_device->perf, 0);

	/* Succeeded: the frame is on the panel. */
	return 0;
}

/*
 * Waits until a number of the lease is adopted (the display wait
 * operation).
 *
 * A number at or below the adopted one is answered at once, from what the
 * vblank and the presentations recorded, without a register read.  Else a
 * zero timeout_ns is EAGAIN, and any other waits at most timeout_ns (one
 * second at most) for the armed flip to latch.  Returns 0 with the highest
 * adopted number, the time of the newest presentation and the generation;
 * EINVAL for a session that does not hold the lease or a number not
 * presented yet, EAGAIN before the lease's first presentation or for a
 * zero timeout_ns, ETIMEDOUT when the time ran out, or EIO when the flip
 * did not latch.
 */
int
drv_i915_present_display_wait(
	void *device,
	void *session,
	struct gpu_display_wait *request)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	struct i915_resident_display *rd;
	uint32_t display_id;
	uint64_t generation;
	uint64_t adopted;
	int connected;
	int owns_head;
	int error;

	owner_device = device;
	display = owner_device->display;
	rd = &display->rd;

	/* The second output's lease waits on the second output. */
	owns_head = drv_i915_head_owns(display, session, request->lease);
	if (owns_head) {
		error = i915_present_head_wait(owner_device, session, request);
		if (error != 0)
			return error;

		/* Succeeded: the sequence has completed. */
		return 0;
	}

	/* Reads the lease under its mutex. */
	drv_i915_present_lease_init(owner_device->display);
	mutex_lock(&rd->mutex);

	/* Only the lease holder waits, and only for a number the output gave. */
	if (rd->owner != session || rd->lease != request->lease || request->sequence > rd->sequence) {
		mutex_unlock(&rd->mutex);
		return EINVAL;
	}

	/* Nothing has been presented or committed on the lease yet. */
	if (rd->lease_frames == 0U && rd->lease_commits == 0U) {
		mutex_unlock(&rd->mutex);
		return EAGAIN;
	}

	/* A number not adopted yet: not at all with a zero timeout, else at most the timeout. */
	adopted = drv_i915_present_adopt_read(rd);
	if (request->sequence > adopted) {
		if (request->timeout_ns == 0U) {
			mutex_unlock(&rd->mutex);
			return EAGAIN;
		}

		error = i915_present_wait_adopted(owner_device, request->sequence, request->timeout_ns);
		if (error != 0) {
			mutex_unlock(&rd->mutex);
			return error;
		}
		adopted = drv_i915_present_adopt_read(rd);
	}

	/* The adopted number, the tick of the newest presentation, and the generation. */
	request->completed_sequence = adopted;
	request->present_time_ns = kern_ticks_to_ns(rd->present_tick);
	(void)drv_i915_display_resident_identity(display, &display_id, &generation, &connected);
	request->generation = generation;

	mutex_unlock(&rd->mutex);

	/* Succeeded: the number is adopted. */
	return 0;
}

/*
 * Reports the adoption of a presented number (the display adoption wait
 * operation of the ungated presentation).
 *
 * The i915's present waits for the flips it owes before it returns (the
 * previous frame's latch, and a zero-copy frame's own), as before the
 * presentation was ungated; so this answers at once: the number stays, and
 * *adopted (when asked) is the highest number adopted now.  The second
 * output's lease presents only once the head's previous flip latched and
 * reports its own number as adopted.  Returns 0, or EBUSY when the lease is
 * not this session's (it ended since the present).
 */
int
drv_i915_present_display_adoption_wait(
	void *device,
	void *session,
	uint64_t lease,
	uint64_t *sequence,
	uint64_t *adopted)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	struct i915_resident_display *rd;
	int owns_head;

	owner_device = device;
	display = owner_device->display;
	rd = &display->rd;

	/* The second output answers with the number it presented. */
	owns_head = drv_i915_head_owns(display, session, lease);
	if (owns_head) {
		if (adopted != NULL)
			*adopted = *sequence;
		return 0;
	}

	/* The resident output's lease, under its mutex. */
	drv_i915_present_lease_init(display);
	mutex_lock(&rd->mutex);

	/* A lease that ended since the present. */
	if (rd->owner != session || rd->lease != lease) {
		mutex_unlock(&rd->mutex);
		return EBUSY;
	}

	/* The highest number adopted now; the number itself stays. */
	if (adopted != NULL)
		*adopted = drv_i915_present_adopt_read(rd);

	mutex_unlock(&rd->mutex);

	/* Succeeded: answered without waiting. */
	return 0;
}

/*
 * Queues a commit of the resident output's planes to the worker and waits
 * for it (display/overlay.c, the lease mutex held): first the latch of the
 * update the previous record armed (FIFO, as a presentation), which
 * adopts its number; then the overlay picture, with the desktop's new
 * frame when the primary names an image (object, the plane's state
 * primary), in one update the worker writes inside the window (entering
 * it first when needed).  A desktop frame scanned out directly, or one a
 * copy took the plane from, latches before the call returns, as for a
 * presentation (*latched is then nonzero).  Returns 0, or the latch's,
 * the copy's preparation's or the worker's error (ENOSPC, EINVAL or
 * EBUSY from the update: nothing was written).
 */
int
drv_i915_present_commit(
	struct i915_device *device,
	void *session,
	void *object,
	const struct gpu_display_plane_state *primary,
	struct i915_overlay_request *overlay,
	int *latched)
{
	struct i915_display *display;
	struct i915_session *owner;
	struct gpu_display_present present;
	struct i915_present_direct_request shared;
	struct i915_present_blit blit;
	struct i915_worker_present item;
	int must_wait;
	int error;

	display = device->display;
	owner = session;
	*latched = 0;

	/* FIFO: the update the previous record armed latches before this one is written. */
	error = i915_present_latch(device);
	if (error != 0)
		return error;

	/* That latch adopts the previous record's number (a stuck update latched nothing). */
	if (!i915_present_flip_stuck(display))
		drv_i915_present_adopt_latched(&display->rd);

	/* The worker's item: the overlay picture. */
	kern_memset(&item, 0, sizeof(item));
	item.commit = overlay;

	/* The desktop's new frame, described as a presentation of a shared blob names one. */
	if (object != NULL) {
		kern_memset(&present, 0, sizeof(present));
		present.width = primary->width;
		present.height = primary->height;
		present.stride = primary->stride;
		present.format = primary->format;
		present.offset = primary->offset;
		present.flags = GPU_DISPLAY_PRESENT_BLOB;
		drv_i915_present_direct_describe(display, &shared, object, &present);

		/* The copy, should the plane not scan the frame where it lies. */
		error = i915_present_blit_prepare(session, object, &present, &blit);
		if (error != 0)
			return error;

		item.width = primary->width;
		item.height = primary->height;
		item.context = &owner->contexts[I915_ENGINE_RCS0];
		item.vm = owner->vm;
		item.build = i915_present_blit_build;
		item.build_ctx = &blit;
		item.direct = &shared;
	}

	/* The worker writes the update inside the window. */
	error = drv_i915_worker_sync_display(device, I915_WORKER_SYNC_PRESENT_BLOB, &item);
	if (error != 0)
		return error;

	/* Nothing else waits without a new desktop frame. */
	if (object == NULL)
		return 0;

	/* A desktop frame scanned out directly, or one a copy took the plane from, latches first. */
	must_wait = drv_i915_present_direct_must_wait(display, &shared);
	if (must_wait) {
		error = i915_present_latch(device);
		if (error != 0) {
			if (shared.shown)
				drv_i915_present_direct_disable(display, "a zero-copy flip did not latch");
			return error;
		}
		*latched = 1;
	}

	/* Succeeded: the update is armed, or latched. */
	return 0;
}

/*
 * Numbers a completed record of the resident output (a presentation's or
 * a commit's, the lease mutex held): the panel shows this node's frames,
 * the output's count moves on, and the number is adopted now when its
 * update latched already (latched), else at that update's vblank.
 * Returns the number.
 */
uint64_t
drv_i915_present_record(
	struct i915_display *display,
	int latched)
{
	struct i915_resident_display *rd;

	rd = &display->rd;

	/* The output's count, its time, and the adoption. */
	rd->active = 1;
	rd->sequence++;
	rd->present_tick = clock_ticks();
	i915_present_adopt_after(display, rd->sequence, latched);

	/* Succeeded: the record's number. */
	return rd->sequence;
}

/*
 * Waits, the lease mutex held, for the update the last record armed to
 * latch, and adopts its number (a stuck update latched nothing).  Returns
 * 0, or EIO when it did not latch.
 */
int
drv_i915_present_settle(
	struct i915_device *device)
{
	int error;

	/* The latch, as the next record would wait for it. */
	error = i915_present_latch(device);
	if (error != 0)
		return error;

	/* Succeeded: the number is adopted. */
	if (!i915_present_flip_stuck(device->display))
		drv_i915_present_adopt_latched(&device->display->rd);
	return 0;
}

/* Tells whether presentations wait for the vertical blank (a build without I915_PRESENT_NO_VSYNC). */
int
drv_i915_present_waits_vsync(void)
{
	/* The build option. */
	if (I915_PRESENT_NO_VSYNC)
		return 0;

	/* Succeeded: FIFO, one update a vertical blank. */
	return 1;
}

/* Tells whether an update of the resident output never latched (stuck): the lease's later records are refused. */
int
drv_i915_present_stuck(
	struct i915_display *display)
{
	int stuck;

	/* The resident screen's flip state. */
	stuck = i915_present_flip_stuck(display);

	/* Succeeded: whether it is stuck. */
	return stuck;
}

/*
 * Records a presented number in the adoption: adopted at once when its
 * flip latched already (or no flip was armed for it), else armed with the
 * surface that flip shows, for the vblank to adopt.
 */
void
drv_i915_present_adopt_note(
	struct i915_resident_display *rd,
	uint64_t sequence,
	int armed,
	uint32_t surf)
{
	unsigned long irq;

	/* The record, under the adoption's lock. */
	irq = spin_lock_irqsave(&rd->adopt_lock);

	rd->armed_sequence = sequence;
	rd->armed_surf = surf & I915_XD_PLANE_SURF_ADDRESS;
	rd->armed_by_frame = 0;
	if (!armed && sequence > rd->adopted)
		rd->adopted = sequence;

	spin_unlock_irqrestore(&rd->adopt_lock, irq);
}

/* Adopts the armed number: its flip was seen latched by a wait for it. */
void
drv_i915_present_adopt_latched(
	struct i915_resident_display *rd)
{
	unsigned long irq;

	/* The armed number, never going back. */
	irq = spin_lock_irqsave(&rd->adopt_lock);

	if (rd->armed_sequence > rd->adopted)
		rd->adopted = rd->armed_sequence;

	spin_unlock_irqrestore(&rd->adopt_lock, irq);
}

/*
 * Tells whether an armed number waits for its latch: the vblank reads the
 * plane's live surface only then.
 */
int
drv_i915_present_adopt_pending(
	struct i915_resident_display *rd)
{
	unsigned long irq;
	int pending;

	/* Armed past the adopted number. */
	irq = spin_lock_irqsave(&rd->adopt_lock);

	pending = (rd->armed_sequence > rd->adopted);

	spin_unlock_irqrestore(&rd->adopt_lock, irq);

	/* Reports it. */
	return pending;
}

/*
 * Adopts the armed number when the plane's live surface, read at a
 * vblank, is the one its flip armed.  Returns 1 when it adopted.
 */
int
drv_i915_present_adopt_live(
	struct i915_resident_display *rd,
	uint32_t live)
{
	unsigned long irq;
	int moved;

	/* The armed surface on the plane adopts the armed number. */
	irq = spin_lock_irqsave(&rd->adopt_lock);

	moved = 0;
	if (rd->armed_sequence > rd->adopted &&
	    !rd->armed_by_frame &&
	    (live & I915_XD_PLANE_SURF_ADDRESS) == rd->armed_surf) {
		rd->adopted = rd->armed_sequence;
		moved = 1;
	}

	spin_unlock_irqrestore(&rd->adopt_lock, irq);

	/* Reports whether it moved. */
	return moved;
}

/*
 * Records a number whose update kept the desktop's buffer (a commit that
 * changed only other planes or words), armed in a frame of the pipe: the
 * vblank adopts it once the frame counter has moved past that frame.
 */
void
drv_i915_present_adopt_note_frame(
	struct i915_resident_display *rd,
	uint64_t sequence,
	uint32_t frame)
{
	unsigned long irq;

	/* The record, under the adoption's lock. */
	irq = spin_lock_irqsave(&rd->adopt_lock);

	rd->armed_sequence = sequence;
	rd->armed_surf = 0U;
	rd->armed_by_frame = 1;
	rd->armed_frame = frame;

	spin_unlock_irqrestore(&rd->adopt_lock, irq);
}

/*
 * Adopts the armed number of an update judged by the frame counter when
 * the counter, read at a vblank, has moved past the frame it was armed
 * in.  Returns 1 when it adopted.
 */
int
drv_i915_present_adopt_frame(
	struct i915_resident_display *rd,
	uint32_t frame)
{
	unsigned long irq;
	int moved;

	/* A frame past the arming frame adopts the armed number. */
	irq = spin_lock_irqsave(&rd->adopt_lock);

	moved = 0;
	if (rd->armed_sequence > rd->adopted &&
	    rd->armed_by_frame &&
	    frame != rd->armed_frame) {
		rd->adopted = rd->armed_sequence;
		moved = 1;
	}

	spin_unlock_irqrestore(&rd->adopt_lock, irq);

	/* Reports whether it moved. */
	return moved;
}

/* Reports the highest number adopted with every lower one. */
uint64_t
drv_i915_present_adopt_read(
	struct i915_resident_display *rd)
{
	unsigned long irq;
	uint64_t adopted;

	/* Read under the adoption's lock (the vblank moves it). */
	irq = spin_lock_irqsave(&rd->adopt_lock);

	adopted = rd->adopted;

	spin_unlock_irqrestore(&rd->adopt_lock, irq);

	/* Reports it. */
	return adopted;
}

/*
 * Hears a vblank of a pipe (from the display interrupt): on the resident
 * output's pipe, with a presented number armed, the live surface of the
 * plane the desktop is on
 * says whether that flip latched.  An armed flip holds the vblank
 * interrupt's reference until it is retired, so the vblank that latches it
 * comes here.  Nothing is read without an armed number.
 */
void
drv_i915_present_vblank(
	struct i915_display *display,
	unsigned pipe)
{
	struct i915_resident_display *rd;
	struct i915_xd_picture *pic;
	uint32_t live;
	uint32_t frame;
	int pending;

	rd = &display->rd;

	/* No lease was ever taken, or no panel is up. */
	if (!rd->inited || !display->resident_up)
		return;

	/* Another pipe's vblank. */
	pic = &display->xd.pictures.screen[I915_XD_PICTURE_RESIDENT];
	if (pic->config.pipe != pipe)
		return;

	/* Nothing waits for a latch. */
	pending = drv_i915_present_adopt_pending(rd);
	if (!pending)
		return;

	/* An update that kept the desktop's buffer: the frame counter past its frame adopts it. */
	if (rd->armed_by_frame) {
		frame = drv_i915_xd_pipe_frame(&display->xd.io, pipe);
		(void)drv_i915_present_adopt_frame(rd, frame);
		return;
	}

	/* The plane's live surface adopts the armed number when it is the armed one. */
	live = drv_i915_xd_io_read(&display->xd.io, I915_XD_PLANE_N(I915_XD_PLANE_SURFLIVE(pipe), drv_i915_xd_plane_index(&pic->plane)));
	(void)drv_i915_present_adopt_live(rd, live);
}

/*
 * Ends the lease of its holder (the display release operation).
 *
 * If the panel shows this node's frames it is stopped first.  Returns 0,
 * EINVAL for a session that does not hold the lease, or the stop's error.
 */
int
drv_i915_present_display_release(
	void *device,
	void *session,
	const struct gpu_display_release *request)
{
	struct i915_device *owner_device;
	struct i915_resident_display *rd;
	int owns_head;
	int error;

	owner_device = device;
	rd = &owner_device->display->rd;

	/* The second output's lease ends the second output: it goes dark at once. */
	owns_head = drv_i915_head_owns(owner_device->display, session, request->lease);
	if (owns_head) {
		error = drv_i915_head_release(owner_device, session, request->lease);
		if (error != 0)
			return error;

		/* Succeeded: the lease is free. */
		return 0;
	}

	/* Ends the lease under its mutex. */
	drv_i915_present_lease_init(owner_device->display);
	mutex_lock(&rd->mutex);

	/* Only the lease holder releases it. */
	if (rd->owner != session || rd->lease != request->lease) {
		mutex_unlock(&rd->mutex);
		return EINVAL;
	}
	((struct i915_session *)session)->priority = 1U;

	error = i915_present_release_locked(owner_device);

	mutex_unlock(&rd->mutex);

	/* Reports a stop that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the lease is free. */
	return 0;
}

/*
 * Copies a cursor image into the next 64x64 ARGB8888 scanout buffer and
 * updates the hardware cursor if it is currently shown (GPU_DISPLAY_CURSOR_SET).
 */
int
drv_i915_present_cursor_set(
	void *device,
	void *session,
	void *object,
	const struct gpu_display_cursor_image *request)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	struct i915_display_cursor *cursor;
	struct i915_gem_object *storage;
	struct i915_scanout *back;
	const uint32_t *src;
	uint32_t *dst;
	uint64_t span;
	uint32_t row;
	uint32_t col;
	uint32_t pixel;
	int error;

	owner_device = device;
	display = owner_device->display;
	storage = object;
	if (display == NULL || storage == NULL)
		return EINVAL;

	/* Validates image dimensions, format and storage bounds before locking. */
	if (request->width == 0U || request->height == 0U ||
	    request->width > GPU_DISPLAY_CURSOR_MAX ||
	    request->height > GPU_DISPLAY_CURSOR_MAX)
		return EINVAL;
	if (request->format != GPU_PIXEL_BGRA8888 && request->format != GPU_PIXEL_RGBA8888)
		return EINVAL;
	if (request->stride < request->width * 4U || (request->stride & 3U) != 0U)
		return EINVAL;
	span = (uint64_t)request->stride * (request->height - 1U) + (uint64_t)request->width * 4U;
	if (request->offset > storage->bytes || span > storage->bytes - request->offset)
		return EINVAL;

	cursor = &display->cursor;
	i915_cursor_init(display);
	mutex_lock(&cursor->mutex);

	/* Verifies lease ownership, output generation and connection. */
	error = i915_cursor_check(display, session, request->lease, request->generation);
	if (error != 0) {
		mutex_unlock(&cursor->mutex);
		return error;
	}

	/*
	 * Copies rows into the inactive GGTT buffer if already pinned by the
	 * worker, or into the staging buffer before the first frame lights the pipe.
	 */
	back = NULL;
	dst = cursor->staging;
	if (cursor->buf_ready) {
		back = &cursor->buf[cursor->front ^ 1U];
		dst = back->cpu;
	}
	kern_memset(dst, 0, GPU_DISPLAY_CURSOR_MAX * GPU_DISPLAY_CURSOR_MAX * 4U);
	for (row = 0U; row < request->height; row++) {
		src = (const uint32_t *)((const uint8_t *)storage->address + request->offset + (uint64_t)row * request->stride);
		for (col = 0U; col < request->width; col++) {
			pixel = src[col];
			if (request->format == GPU_PIXEL_RGBA8888) {
				pixel = (pixel & 0xff00ff00U) |
					((pixel & 0x00ff0000U) >> 16) |
					((pixel & 0x000000ffU) << 16);
			}
			dst[row * GPU_DISPLAY_CURSOR_MAX + col] = pixel;
		}
	}

	/* Flushes CPU cache lines when writing directly to the pinned scanout buffer. */
	if (back != NULL) {
		drv_i915_scanout_publish(back);
		cursor->front ^= 1U;
		cursor->staging_valid = 0;
	} else {
		cursor->staging_valid = 1;
	}
	cursor->has_image = 1;

	/* Arms the new cursor buffer if the cursor is currently visible on a lit pipe. */
	if (cursor->pipe_up && cursor->shown && cursor->buf_ready)
		i915_cursor_hw_write(display, 1);

	mutex_unlock(&cursor->mutex);

	return 0;
}

/*
 * Shows or moves the hardware cursor to (x, y) on the leased output
 * (GPU_DISPLAY_CURSOR_MOVE).
 */
int
drv_i915_present_cursor_move(
	void *device,
	void *session,
	const struct gpu_display_cursor_move *request)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	struct i915_display_cursor *cursor;
	int error;

	owner_device = device;
	display = owner_device->display;
	if (display == NULL)
		return EINVAL;

	cursor = &display->cursor;
	i915_cursor_init(display);
	mutex_lock(&cursor->mutex);

	/* Verifies lease ownership, output generation and connection. */
	error = i915_cursor_check(display, session, request->lease, request->generation);
	if (error != 0) {
		mutex_unlock(&cursor->mutex);
		return error;
	}

	/* A cursor image must be set before it can be shown. */
	if (!cursor->has_image) {
		mutex_unlock(&cursor->mutex);
		return EINVAL;
	}

	/* Records the new position and arms the hardware cursor if the pipe is lit. */
	cursor->x = request->x;
	cursor->y = request->y;
	cursor->shown = 1;
	if (cursor->pipe_up && cursor->buf_ready)
		i915_cursor_hw_write(display, 1);

	mutex_unlock(&cursor->mutex);

	return 0;
}

/*
 * Hides the hardware cursor while keeping its image (GPU_DISPLAY_CURSOR_HIDE).
 */
int
drv_i915_present_cursor_hide(
	void *device,
	void *session,
	const struct gpu_display_cursor_hide *request)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	struct i915_display_cursor *cursor;
	int error;

	owner_device = device;
	display = owner_device->display;
	if (display == NULL)
		return EINVAL;

	cursor = &display->cursor;
	i915_cursor_init(display);
	mutex_lock(&cursor->mutex);

	/* Verifies lease ownership, output generation and connection. */
	error = i915_cursor_check(display, session, request->lease, request->generation);
	if (error != 0) {
		mutex_unlock(&cursor->mutex);
		return error;
	}

	/* Hides the hardware cursor if the pipe is lit. */
	cursor->shown = 0;
	if (cursor->pipe_up)
		i915_cursor_hw_write(display, 0);

	mutex_unlock(&cursor->mutex);

	return 0;
}

/*
 * Records the new lease owner for lock-free cursor validation against
 * primary vblank waits.
 */
void
drv_i915_present_cursor_claim(
	struct i915_display *display,
	void *session,
	uint64_t lease)
{
	struct i915_display_cursor *cursor;

	if (display == NULL)
		return;

	cursor = &display->cursor;
	i915_cursor_init(display);
	mutex_lock(&cursor->mutex);

	/* Resets cursor visibility for the new lease. */
	cursor->lease_owner = session;
	cursor->lease = lease;
	cursor->has_image = 0;
	cursor->shown = 0;

	mutex_unlock(&cursor->mutex);
}

/*
 * Unpins and frees the hardware cursor buffers when the display stops.
 */
void
drv_i915_present_cursor_fini(
	struct i915_display *display)
{
	struct i915_display_cursor *cursor;
	unsigned index;

	if (display == NULL)
		return;

	cursor = &display->cursor;
	if (!cursor->inited)
		return;

	mutex_lock(&cursor->mutex);

	/* Unpins and destroys each buffer, or abandons it if the pipe did not stop. */
	for (index = 0U; index < 2U; index++) {
		if (cursor->buf[index].state == I915_SCANOUT_NONE)
			continue;
		if (cursor->pipe_up) {
			drv_i915_scanout_abandon(&cursor->buf[index]);
			continue;
		}
		if (cursor->buf[index].state == I915_SCANOUT_PINNED)
			(void)drv_i915_scanout_unpin(&cursor->buf[index]);
		(void)drv_i915_scanout_destroy(&cursor->buf[index]);
	}
	cursor->buf_ready = 0;

	mutex_unlock(&cursor->mutex);
}

/*
 * Prepares the display lease once: its mutex, and the first lease number.
 */
void
drv_i915_present_lease_init(
	struct i915_display *display)
{
	struct i915_resident_display *rd;

	rd = &display->rd;

	/* The lease is prepared already. */
	if (rd->inited)
		return;

	/* The mutex, the adoption's lock, and lease numbers from 1. */
	(void)mutex_init(&rd->mutex, LOCK_RANK_DEVICE, "i915-resident-display");
	spin_init(&rd->adopt_lock, LOCK_RANK_DEVICE, "i915-resident-adopt");
	rd->next_lease = 1U;
	rd->inited = 1;
}

/*
 * Ends the lease a closing session still holds; the panel is stopped
 * first.
 */
void
drv_i915_present_lease_close(
	struct i915_device *device,
	void *session)
{
	struct i915_resident_display *rd;

	/* A device without a display has no lease. */
	if (device->display == NULL)
		return;

	/* The second output's lease ends first, as the compositor would end it. */
	drv_i915_head_lease_close(device, session);

	rd = &device->display->rd;

	/* A lease that was never prepared was never held. */
	if (!rd->inited)
		return;

	/* Ends the session's lease under the lease mutex. */
	mutex_lock(&rd->mutex);

	if (rd->owner == session) {
		((struct i915_session *)session)->priority = 0U;
		kern_logf("i915: resident display: the lease owner closed without releasing it\n");
		(void)i915_present_release_locked(device);
	}

	mutex_unlock(&rd->mutex);
}

/*
 * Reports whether a presentation should enter the display window: the node
 * has a panel, the firmware's output has not failed, and no moved output
 * failed in the current lease.
 */
int
drv_i915_present_window_ready(
	struct i915_device *device)
{
	struct i915_display *display;

	display = device->display;

	/* A node without a panel shows nothing. */
	if (display == NULL)
		return 0;
	if (display->rctx.lcd == NULL)
		return 0;

	/* The firmware's output that failed once is not tried again. */
	if (display->window.display_failed)
		return 0;

	/* A moved output or a new mode that failed fails the rest of its lease; the next lease tries again. */
	if (display->window.lease_failed)
		return 0;

	/* The window can be entered. */
	return 1;
}

/*
 * Reports whether the current lease's moved output or new mode failed:
 * its presentations fail until the next claim, as for an output that is
 * gone.
 */
int
drv_i915_present_lease_failed(
	struct i915_device *device)
{
	struct i915_display *display;
	unsigned long irq;
	int failed;

	/* A node without a display has no lease to fail. */
	display = device->display;
	if (display == NULL)
		return 0;

	/* The mark the fail-back sets under the lock the worker's readers share. */
	irq = spin_lock_irqsave(&device->irq_lock);

	failed = display->window.lease_failed;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Succeeded: whether the lease's output failed. */
	return failed;
}

/*
 * Runs the display window on the worker.
 *
 * Lights the panel (the resident run); the window serves every request,
 * across the holds between leases, until a hold is over or a stop is asked
 * for, and the display's stop path follows.  A moved output that did not
 * come up, or did not stop cleanly, gives the firmware's output back and
 * fails the rest of its lease; the next lease lights an
 * output again.  XXX: the firmware's output that did not come up, or did
 * not stop cleanly, is not tried again: presentation fails from here on
 * and the node keeps serving.
 */
void
drv_i915_present_window(
	struct i915_device *device)
{
	struct i915_display *display;
	unsigned long irq;
	int after_resume;
	int moved;
	int moved_after;
	int unplugged;
	int lost;
	int retry;
	int spared;
	int error;

	display = device->display;

	/*
	 * Lights the panel; the window serves until a hold is over or a stop.
	 * An external DP link that did not train is lowered and lit again
	 * (EAGAIN); every retry lowers the port's link, so the
	 * retries end.  A window left so that a second output's first frame
	 * finds the resident output lit for two pipes is lit again at once,
	 * and so is a run for two pipes that failed cleanly, for one pipe with
	 * the second output latched limited.  moved tells whether
	 * the run lights an output a claim moved to, not the firmware's.
	 */
	moved = drv_i915_display_output_moved(display);
	spared = 0;

	/*
	 * The kernel's text console stops painting before the driver takes
	 * the screen over: from the takeover on, its picture is not shown,
	 * and each line it paints is a whole-screen repaint of the boot
	 * framebuffer, which is mapped uncached, so a run that logs as it
	 * lights the panel would hold the worker, and every request behind
	 * it, for seconds.  The console leaves the screen with the first flip
	 * the node accepts; the display core brings it back once no lease is
	 * left, if a display driver then says the firmware's screen is shown
	 * (the resident display says so once the hold of the last picture
	 * ended in the console picture, drv_i915_present_console_surface()).
	 *
	 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/i915_driver.c
	 * (i915_driver_hw_probe: the firmware framebuffer's console is
	 * removed before the driver programs the display).
	 */
	kern_text_suspend();

	/* Runs the window: the resident output serves presentations until it is left. */
	error = drv_i915_resident_run(display, display->rctx.lcd, i915_present_window_serve, display);
	unplugged = i915_present_unplug_take(display);
	retry = 0;
	if (!unplugged)
		retry = i915_present_window_retry(display, error, &spared);
	while (retry) {
		error = drv_i915_resident_run(display, display->rctx.lcd, i915_present_window_serve, display);
		unplugged = i915_present_unplug_take(display);
		retry = 0;
		if (!unplugged)
			retry = i915_present_window_retry(display, error, &spared);
	}

	/*
	 * The first entry after a sleep whose HDMI display did not come up:
	 * the display was unplugged during the sleep, and the built-in panel is
	 * tried in its place once.  A panel
	 * that does not come up either ends as any failed run does.
	 */
	after_resume = display->window.after_resume;
	display->window.after_resume = 0;
	if (error != 0 && after_resume && !display->retimed && display->output.kind != I915_OUTPUT_KIND_PANEL) {
		kern_logf("i915: resident display: the %s display did not come back after the sleep (%d); trying the built-in panel\n", drv_i915_display_output_name(display), error);
		drv_i915_display_output_panel(display, &display->output);
		moved = drv_i915_display_output_moved(display);
		error = drv_i915_resident_run(display, display->rctx.lcd, i915_present_window_serve, display);
	}

	/* An unplug ends a change of mode: the output that went decides what comes back. */
	if (unplugged) {
		irq = spin_lock_irqsave(&device->irq_lock);

		display->retimed = 0;

		spin_unlock_irqrestore(&device->irq_lock, irq);
	}

	/*
	 * A new mode that did not come up is given up for the mode before it,
	 * and the rest of the lease fails; the display stays usable.  A moved
	 * output that failed, or whose display was unplugged,
	 * gives the firmware's output back, and the rest of its
	 * lease fails.  The firmware's own output whose display was unplugged
	 * is given up: the driver lights nothing in its place,
	 * the rest of the lease fails, and Keiland claims the next display.
	 */
	lost = 0;
	if (error != 0 && !unplugged && display->retimed) {
		drv_i915_display_output_retime_back(device);
		spared = 1;
	} else if ((error != 0 || unplugged) && moved) {
		drv_i915_display_output_fail_back(device);
	} else if (unplugged) {
		drv_i915_display_output_lost(device);
		lost = 1;
	}

	/* A moved output whose last hold ended without a lease gives the firmware's back, before the hold is over. */
	drv_i915_display_output_back(device);

	/*
	 * The output moved back, or the firmware's output was given up: the
	 * display sessions list the displays again now, an idle desktop too.
	 */
	moved_after = drv_i915_display_output_moved(display);
	if (moved && !moved_after) {
		drv_i915_hpd_topology_touch(display);
	} else if (lost) {
		drv_i915_hpd_topology_touch(display);
	}

	/*
	 * The output is stopped: no picture is held any more (a shutdown waiting
	 * for the stop sees it here), and the buffers of the next lighting start
	 * black.
	 */
	irq = spin_lock_irqsave(&device->irq_lock);

	display->window.holding = 0;
	display->window.hold_cut = 0;
	display->window.console_possible = 0;
	display->window.console_asked = 0;
	display->window.console_shown = 0;
	display->window.stale_buffers = 0U;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/*
	 * A failed run of the firmware's output makes every later presentation
	 * fail; the window is not entered for it again.  A run for two pipes
	 * that failed but gave everything back is spared: the second output
	 * is latched limited and the next lighting is for one pipe.  So is a
	 * run whose display was unplugged:
	 * the run failed because the sink went, and the output was given up.
	 */
	if (error != 0 && !moved && !spared && !lost && !display->window.display_failed) {
		display->window.display_failed = 1;
		kern_logf("i915: resident display: the firmware's output did not come up (or did not stop cleanly); presentation fails from now on\n");
	}

	/* The firmware's output that failed may still show the console: it paints again, unless a flip ended it. */
	if (error != 0 && !moved)
		kern_text_resume();
}

/*
 * Starts holding the last picture for the next lease, for a release that
 * reached the worker inside the window.
 *
 * The caller holds the device IRQ lock.  Returns 1 when the hold started,
 * or 0 when the shutdown has ended holding: the worker then leaves the
 * window and the output is stopped.
 */
int
drv_i915_present_hold_start(
	struct i915_device *device)
{
	struct i915_display *display;

	display = device->display;

	/* The shutdown stops the output instead. */
	if (display->window.hold_ended)
		return 0;

	/*
	 * The hold runs from now until the next lease's first frame, or until
	 * it runs out and the output is stopped.  Both buffers show the ended
	 * lease's pictures until a frame covers them.
	 */
	display->window.holding = 1;
	display->window.hold_since = clock_ticks();
	display->window.hold_until = display->window.hold_since + kern_ms_to_ticks(I915_PRESENT_HOLD_MS);
	display->window.stale_buffers = 3U;

	/* The console picture is decided when the hold is prepared (drv_i915_present_hold_prepare()); until then it is not possible and nobody asked. */
	display->window.console_possible = 0;
	display->window.console_asked = 0;
	display->window.console_shown = 0;

	/* Succeeded: the output holds the last picture. */
	return 1;
}

/*
 * Reports how a hold ends: I915_PRESENT_HOLD_KEEP while it goes on,
 * I915_PRESENT_HOLD_LEAVE when the worker is to leave the window and stop
 * the output (the shutdown, a cut or an unplug ended it, or it ran out
 * where the firmware's framebuffer cannot be shown), and
 * I915_PRESENT_HOLD_CONSOLE when the worker is to flip the plane to the
 * firmware's framebuffer and stay (it ran out, or the display core asked
 * whether the text console may draw again, and the framebuffer can be
 * shown).  Once the plane shows it, the hold does not run out: it ends at
 * the next lease's first frame.
 *
 * The caller holds the device IRQ lock, so nothing here sleeps, flips or
 * reads the boot handoff; the worker flips outside the lock.
 */
int
drv_i915_present_hold_over(
	struct i915_device *device)
{
	struct i915_display *display;
	uint64_t now;
	int ran_out;

	display = device->display;

	/* The output the window lights was unplugged: left at once, held or not. */
	if (display->window.unplugged)
		return I915_PRESENT_HOLD_LEAVE;

	/* Nothing is held. */
	if (!display->window.holding)
		return I915_PRESENT_HOLD_KEEP;

	/* The shutdown ends the hold at once, and so does a claim that moves the output. */
	if (display->window.hold_ended)
		return I915_PRESENT_HOLD_LEAVE;
	if (display->window.hold_cut)
		return I915_PRESENT_HOLD_LEAVE;

	/* The plane shows the firmware's framebuffer: it stays until a lease's first frame. */
	if (display->window.console_shown)
		return I915_PRESENT_HOLD_KEEP;

	/* The hold ran out, or the display core asked. */
	now = clock_ticks();
	ran_out = 0;
	if (now >= display->window.hold_until)
		ran_out = 1;
	if (!ran_out && !display->window.console_asked)
		return I915_PRESENT_HOLD_KEEP;

	/* The firmware's framebuffer can be shown: the plane goes to it. */
	if (display->window.console_possible)
		return I915_PRESENT_HOLD_CONSOLE;

	/* A hold that ran out where it cannot be shown stops the output; one the core asked about goes on. */
	if (ran_out)
		return I915_PRESENT_HOLD_LEAVE;

	/* Succeeded: the hold goes on. */
	return I915_PRESENT_HOLD_KEEP;
}

/*
 * Prepares a hold after its start: the ended lease's address space gives
 * up the panel buffers before its release completes and the address space
 * may go.  The caller does not hold the device IRQ lock.
 */
void
drv_i915_present_hold_prepare(
	struct i915_device *device)
{
	struct i915_present_console_facts facts;
	struct i915_display *display;
	unsigned long irq;
	const char *reason;

	display = device->display;

	/* The next lease maps the buffers into its own address space. */
	drv_i915_scanout_unmap_panel(display);

	/* Decides whether the hold can end in the firmware's framebuffer: the display core's question and the end of the hold read the answer. */
	i915_present_console_facts(display, &facts);
	reason = drv_i915_present_console_possible(&facts);

	irq = spin_lock_irqsave(&device->irq_lock);

	display->window.console_possible = 0;
	if (reason == NULL)
		display->window.console_possible = 1;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Says what the hold ends in. */
	if (reason == NULL) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: the firmware's framebuffer (%ux%u, pitch %u px = %u bytes, GGTT pages %u..%u, firmware PLANE_STRIDE %u units, PLANE_SURF 0x%08x) can be shown again: the hold ends in the console picture\n",
		    facts.boot_width,
		    facts.boot_height,
		    facts.boot_pitch_pixels,
		    facts.boot_pitch_bytes,
		    facts.fb_first_page,
		    facts.fb_first_page + facts.fb_pages,
		    facts.fw_plane_stride & I915_XD_PLANE_STRIDE_UNITS,
		    facts.fw_plane_surface);
	} else {
		kern_logf("i915: resident display: the firmware's framebuffer cannot be shown again (%s: boot %ux%u pitch %u px = %u bytes size %llu format %u base 0x%llx; plane %ux%u; GGTT pages %u..%u driver from %u; firmware PLANE_CTL 0x%08x PLANE_STRIDE 0x%08x PLANE_SIZE 0x%08x PLANE_SURF 0x%08x read %d): the hold ends by stopping the output\n",
		    reason,
		    facts.boot_width,
		    facts.boot_height,
		    facts.boot_pitch_pixels,
		    facts.boot_pitch_bytes,
		    (unsigned long long)facts.boot_size,
		    facts.boot_format,
		    (unsigned long long)facts.boot_base,
		    facts.width,
		    facts.height,
		    facts.fb_first_page,
		    facts.fb_first_page + facts.fb_pages,
		    facts.driver_first_page,
		    facts.fw_plane_ctl,
		    facts.fw_plane_stride,
		    facts.fw_plane_size,
		    facts.fw_plane_surface,
		    facts.fw_plane_read);
	}

	/* Says which buffer the output holds, and for how long at most. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: lease released; holding the last picture (buffer %c) for the next lease for up to %u ms\n",
	    (char)('A' + display->resident_front),
	    I915_PRESENT_HOLD_MS);
}

/*
 * Reports why the plane cannot show the firmware's framebuffer again, or
 * NULL when it can.
 *
 * The plane keeps the output's size, linear XRGB8888 and its watermarks, as
 * for a frame scanned out where it lies, and is given the pages the firmware
 * scanned out: they must be in the aperture (the GGTT maps them from the
 * firmware's own start), below every page the driver writes, and reachable by
 * a 32-bit surface address; the output must be the firmware's (a moved output
 * is another display); the framebuffer the platform handed over must be that
 * one, as large as the plane shows, in the byte order the plane reads by
 * default (B, G, R, X), with rows the plane can step (whole 64-byte units, no
 * longer than the plane's limit) and every byte the plane reads inside it.
 * The handoff's pitch is in pixels (pcat): rows are compared with the width
 * in pixels and stepped in bytes (pixels times 4).  When the takeover read
 * the output's plane enabled, it must also be the framebuffer the handoff
 * describes: linear, a row step of that many bytes, the framebuffer's first
 * page as its surface.  The reasons are short words for the log.
 */
const char *
drv_i915_present_console_possible(
	const struct i915_present_console_facts *facts)
{
	uint64_t span;
	uint64_t last_page;

	/* The firmware left no framebuffer to show. */
	if (!facts->fb_present)
		return "no-firmware-framebuffer";

	/* Outside the aperture it has no GGTT pages the plane could be given. */
	if (!facts->fb_in_aperture)
		return "outside-aperture";

	/* Its pages must stay below the pages the driver writes, and inside a 32-bit surface address. */
	last_page = (uint64_t)facts->fb_first_page + facts->fb_pages;
	if (last_page > facts->driver_first_page)
		return "overlap";
	if (last_page > I915_PRESENT_CONSOLE_SURFACE_PAGES)
		return "surface";

	/* A moved output is another display than the one the firmware lit. */
	if (facts->output_moved)
		return "output-moved";

	/* The plane shows nothing of no size. */
	if (facts->width == 0U || facts->height == 0U)
		return "plane";

	/* The platform's framebuffer is the one the firmware's pages hold. */
	if (facts->boot_base == 0U)
		return "no-boot-framebuffer";
	if (facts->boot_base != facts->fb_base)
		return "boot-differs";

	/* The plane shows the visible size the boot framebuffer has. */
	if (facts->boot_width != facts->width || facts->boot_height != facts->height)
		return "extent";

	/* The plane reads B, G, R, X unless its control says otherwise. */
	if (facts->boot_format != KERN_BOOT_FRAMEBUFFER_BGRX8888)
		return "format";

	/*
	 * A row holds the width (the handoff's pitch is in pixels, as the platform gave it), the row in bytes
	 * fits 32 bits, the plane steps rows in whole 64-byte units, and no longer than its limit.
	 */
	if (facts->boot_pitch_pixels < facts->boot_width)
		return "stride-short";
	if (facts->boot_pitch_bytes == 0U)
		return "stride-max";
	if ((facts->boot_pitch_bytes % I915_PRESENT_DIRECT_STRIDE_UNIT) != 0U)
		return "stride-align";
	if (facts->boot_pitch_bytes > I915_PRESENT_DIRECT_MAX_STRIDE)
		return "stride-max";

	/* Every byte the plane reads is inside the framebuffer. */
	span = (uint64_t)facts->boot_pitch_bytes * (uint64_t)(facts->height - 1U) + (uint64_t)facts->width * I915_PRESENT_DIRECT_PIXEL_BYTES;
	if (span > facts->boot_size)
		return "bounds";

	/*
	 * The plane the firmware scanned out is the framebuffer the handoff describes: when the takeover read
	 * the output's plane enabled, it is linear, its row step is the handoff's row in bytes, and its surface
	 * is the framebuffer's first page.  A firmware that left another plane is not shown again.
	 */
	if (facts->fw_plane_read && (facts->fw_plane_ctl & I915_XD_PLANE_CTL_ENABLE) != 0U) {
		if ((facts->fw_plane_ctl & I915_XD_PLANE_CTL_TILING) != 0U)
			return "firmware-tiled";
		if ((uint64_t)(facts->fw_plane_stride & I915_XD_PLANE_STRIDE_UNITS) * I915_PRESENT_DIRECT_STRIDE_UNIT != (uint64_t)facts->boot_pitch_bytes)
			return "stride-differs";
		if ((uint64_t)(facts->fw_plane_surface & I915_XD_PLANE_SURF_ADDRESS) != ((uint64_t)facts->fb_first_page << I915_PRESENT_CONSOLE_PAGE_SHIFT))
			return "surface-differs";
	}

	/* Succeeded: the plane can scan the firmware's framebuffer out again. */
	return NULL;
}

/*
 * Gives the display core the answer of the four facts one display driver
 * collected, and, for a yes, the boot framebuffer (the screen the console
 * draws on).  A boot framebuffer that cannot be read after the facts said
 * yes is a screen that is not shown as it was.
 */
int
drv_i915_present_console_answer(
	const struct gpu_console_scan *scan,
	struct kern_boot_framebuffer *surface)
{
	int error;

	/* The order of the four facts. */
	error = drv_gpu_console_answer(scan);
	if (error != 0)
		return error;

	/* The screen the platform handed over. */
	error = drv_gpu_boot_framebuffer(surface);
	if (error != 0)
		return EBUSY;

	/* Succeeded: the screen is the device's and shown as it was. */
	return 0;
}

/*
 * Flips the plane to the firmware's framebuffer when a hold of the last
 * picture is to end that way (the request worker, inside the window, no
 * lock held; drv_i915_present_hold_over() said so).
 *
 * The framebuffer is looked at again, and the flip of the last lease latched
 * first; then the plane is flipped to the firmware's pages at its pitch with
 * the plane's own wait for the latch, and the live surface is read back
 * (the surface of the firmware's pages may be 0, which a failed read of the
 * register must never be taken for).  From then on the hold stays until the
 * next lease's first frame, and the display core is told to ask again.  A
 * framebuffer that cannot be shown, or a flip that does not latch, ends the
 * hold as a cut does: the worker leaves the window and the output is stopped,
 * as before the console picture existed.
 */
void
drv_i915_present_hold_console(
	struct i915_device *device)
{
	struct i915_present_console_facts facts;
	struct i915_xd_picture_flip result;
	struct i915_display *display;
	unsigned long irq;
	uint64_t held;
	uint32_t surface;
	uint32_t live;
	const char *reason;
	int holding;
	int armed;
	int error;

	display = device->display;

	/* A hold that a shutdown, a cut or a lease ended meanwhile has nothing to show. */
	irq = spin_lock_irqsave(&device->irq_lock);

	holding = display->window.holding;
	if (display->window.hold_ended || display->window.hold_cut || display->window.console_shown)
		holding = 0;
	held = clock_ticks() - display->window.hold_since;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	if (!holding)
		return;

	/* The framebuffer as it is now. */
	i915_present_console_facts(display, &facts);
	reason = drv_i915_present_console_possible(&facts);
	if (reason != NULL) {
		i915_present_console_refuse(display, reason);
		return;
	}

	/* The last lease's flip latches first: an armed flip refuses the next. */
	error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (error != 0) {
		i915_present_console_refuse(display, "flip-not-settled");
		return;
	}

	/* The plane to the firmware's pages, at the firmware's pitch, in the driver's byte order. */
	surface = facts.fb_first_page << I915_PRESENT_CONSOLE_PAGE_SHIFT;
	kern_memset(&result, 0, sizeof(result));
	armed = drv_i915_xd_picture_flip_frame(&display->xd.pictures, I915_XD_PICTURE_RESIDENT, surface, facts.boot_pitch_bytes, 0, &result);
	if (armed != I915_XD_PICTURE_OK) {
		kern_logf("i915: resident display: the plane could not be flipped to the firmware's framebuffer at 0x%08x: result=%d update_errors=%d live 0x%08x\n",
		    surface,
		    result.result,
		    result.update_errors,
		    result.live_before);
		i915_present_console_refuse(display, "flip-refused");
		return;
	}

	/* The flip latches at the next vertical blank. */
	error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (error != 0) {
		i915_present_console_refuse(display, "flip-not-latched");
		return;
	}

	/* The live surface is the firmware's pages, read from the register (a read that failed shows nothing). */
	live = 0U;
	error = drv_i915_xd_picture_live_surface(&display->xd.pictures, I915_XD_PICTURE_RESIDENT, &live);
	if (error != 0 || live != surface) {
		kern_logf("i915: resident display: the plane does not show the firmware's framebuffer at 0x%08x: read %d live 0x%08x\n", surface, error, live);
		i915_present_console_refuse(display, "not-live");
		return;
	}

	/* The plane left the frame it showed (a frame scanned out directly): the flip latched, so the frames go back. */
	drv_i915_present_direct_left(display, result.plane_ctl);
	drv_i915_present_direct_unshown(display);
	drv_i915_overlay_unshown(display);

	/* The hold stays until a lease's first frame. */
	irq = spin_lock_irqsave(&device->irq_lock);

	display->window.console_shown = 1;
	display->window.console_asked = 0;
	display->window.hold_until = UINT64_MAX;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: the plane shows the firmware's framebuffer (surface 0x%08x, pitch %u bytes) after holding the last picture for %llu ms; the text console may draw on it\n",
	    surface,
	    facts.boot_pitch_bytes,
	    (unsigned long long)kern_ticks_to_ms(held));

	/* The display core asks the drivers again: the answer is yes now. */
	drv_gpu_console_ready(device->gpu);
}

/*
 * Tells the display core whether the boot framebuffer is shown again as it
 * was, so the text console may draw on it (the display's console
 * operation; private data: the device).
 *
 * The framebuffer is the node's when it is in the aperture, which the
 * firmware's pages and the platform's record agree on.  It is shown again
 * when the plane's live surface is the firmware's pages after a hold ended
 * in the console picture.  While the output holds the last picture with no
 * lease, the question is the sign that the hold may end now: the answer is
 * EINPROGRESS (the return is under way), the worker is woken to flip the
 * plane, and the flip tells the core to ask again
 * (drv_gpu_console_ready()).  The same answer is given while the flip is
 * still to come, to a question asked again, with no second wake; a hold the
 * flip refused (cut) answers EBUSY.  A hold that cannot end that way, a
 * lease, or a display that failed answers EBUSY without asking for
 * anything.
 */
int
drv_i915_present_console_surface(
	void *private_data,
	struct kern_boot_framebuffer *surface)
{
	struct i915_present_console_facts facts;
	struct gpu_console_scan scan;
	struct i915_resident_display *rd;
	struct i915_display *display;
	struct i915_device *device;
	unsigned long irq;
	uint32_t live;
	int holding;
	int possible;
	int shown;
	int asked;
	int cut;
	int ask;
	int waiting;
	int error;

	device = private_data;
	display = device->display;

	/* A node without a display holds no screen. */
	if (display == NULL)
		return ENODEV;

	/* The framebuffer the platform handed over, and the pages the firmware scanned out. */
	i915_present_console_facts(display, &facts);
	kern_memset(&scan, 0, sizeof(scan));
	if (facts.fb_present && facts.fb_in_aperture && facts.boot_base != 0U && facts.boot_base == facts.fb_base)
		scan.on_device = 1U;

	/* Not this node's screen: nothing more to ask of the display. */
	if (!scan.on_device)
		return drv_i915_present_console_answer(&scan, surface);

	/* A lease is held: the lease mutex is the lock of its owner. */
	rd = &display->rd;
	drv_i915_present_lease_init(display);
	mutex_lock(&rd->mutex);

	if (rd->owner != NULL)
		scan.leased = 1U;

	/* The hold's state, from the lock the worker writes it under. */
	irq = spin_lock_irqsave(&device->irq_lock);

	holding = display->window.holding;
	possible = display->window.console_possible;
	shown = display->window.console_shown;
	asked = display->window.console_asked;
	cut = display->window.hold_cut;
	if (display->window.display_failed)
		scan.failed = 1U;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* The plane shows the firmware's pages now, read from the register and not from a record (a surface of 0 is a surface, a read that failed is not). */
	if (shown) {
		live = 0U;
		error = drv_i915_xd_picture_live_surface(&display->xd.pictures, I915_XD_PICTURE_RESIDENT, &live);
		if (error == 0 && live == (facts.fb_first_page << I915_PRESENT_CONSOLE_PAGE_SHIFT))
			scan.shows_boot = 1U;
	}

	/* The output holds the last picture with no lease: the question ends the hold, and the worker flips the plane. */
	ask = 0;
	waiting = 0;
	if (holding && !shown && possible && !scan.leased && !scan.failed) {
		irq = spin_lock_irqsave(&device->irq_lock);

		if (display->window.holding && !display->window.hold_ended && !display->window.hold_cut && !display->window.console_shown && !display->window.console_asked) {
			display->window.console_asked = 1;
			ask = 1;
		} else if (display->window.console_asked && !display->window.hold_cut && !display->window.console_shown) {
			/* Asked by another question meanwhile: the flip is still to come. */
			asked = 1;
			cut = 0;
		}

		spin_unlock_irqrestore(&device->irq_lock, irq);
	}

	/* The return is under way: this question ends the hold, or an earlier one did and the flip is still to come (a cut hold is not coming back). */
	if (!scan.leased && !scan.failed && !shown && (ask || (asked && !cut)))
		waiting = 1;

	mutex_unlock(&rd->mutex);

	/* Wakes the worker to end the hold; the plane flips and the core is told to ask again. */
	if (ask) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: the display core asks whether the text console may draw again: the hold of the last picture ends now\n");
		drv_i915_worker_wake(device);
	}

	/* Under way: the display core waits for the ready call. */
	if (waiting)
		return EINPROGRESS;

	/* Succeeded: the answer of the four facts. */
	return drv_i915_present_console_answer(&scan, surface);
}

/*
 * Asks for the resident output to be lit again because its external DP
 * link must be trained again: the worker leaves the window at the next frame
 * and the window's end lights the output again, its link trained afresh,
 * its buffers and picture kept.  Runs from the hotplug path.
 */
void
drv_i915_present_retrain_request(
	struct i915_display *display)
{
	struct i915_device *device;
	unsigned long irq;

	device = display->device;

	/* The request, taken by the worker under the same lock. */
	irq = spin_lock_irqsave(&device->irq_lock);

	display->window.retrain = 1;

	spin_unlock_irqrestore(&device->irq_lock, irq);
}

/*
 * Asks the window to be left at once because a connector's display was
 * unplugged while the resident output is lit on it: an output a claim
 * moved there, whose firmware's output then comes back, or the
 * firmware's own external display (a Type-C or HDMI display
 * the firmware lit), which is then given up.  The output is stopped and
 * the display sessions are told, without waiting for the lease's next
 * frame, a hold to run out or the Type-C link's reset.  The built-in
 * panel is never unplugged.  Runs from the hotplug path.
 */
void
drv_i915_present_unplugged(
	struct i915_display *display,
	unsigned connector)
{
	struct i915_device *device;
	unsigned long irq;
	int moved;
	int external;
	int asked;

	/* The device, whose IRQ lock guards the mark. */
	device = display->device;

	/* Only the connector of a lit output that is a moved one or an external display. */
	irq = spin_lock_irqsave(&device->irq_lock);

	asked = 0;
	moved = drv_i915_display_output_moved(display);
	external = 0;
	if (display->output.kind != I915_OUTPUT_KIND_PANEL && !display->output.none)
		external = 1;
	if ((moved || external) &&
	    display->resident_up &&
	    display->output.has_connector &&
	    display->output.connector == connector &&
	    !display->window.unplugged) {
		display->window.unplugged = 1;
		asked = 1;
	}

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Another connector, or nothing lit on it. */
	if (!asked)
		return;

	/* Says what follows: the firmware's output comes back, or nothing is lit until a claim. */
	if (moved) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: the %s display was unplugged; the window is left and the firmware's output comes back\n", drv_i915_display_output_name(display));
	} else {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: the %s display (the firmware's output) was unplugged; the window is left and nothing is lit until a display is claimed\n", drv_i915_display_output_name(display));
	}

	/* Wakes the worker to leave the window. */
	drv_i915_worker_wake(device);
}

/*
 * Takes a Type-C port whose DisplayPort Alternate Mode partner stayed away
 * for the link reset's delay: when the resident output is lit
 * on that port's external DP display, the display is taken as unplugged
 * (drv_i915_present_unplugged), in case its connector's disconnection was
 * not seen.  Runs from the hotplug path's link reset work.
 */
void
drv_i915_present_tc_partner_gone(
	struct i915_display *display,
	unsigned tc_port)
{
	struct i915_device *device;
	unsigned long irq;
	unsigned connector;
	int on_port;

	/* The device, whose IRQ lock guards the output the worker reads. */
	device = display->device;

	/* Whether the resident output is the port's external DP display, and its connector. */
	irq = spin_lock_irqsave(&device->irq_lock);

	on_port = 0;
	connector = 0U;
	if (display->output.kind == I915_OUTPUT_KIND_DP_EXT &&
	    !display->output.none &&
	    display->output.has_connector &&
	    display->output.tc_port == tc_port) {
		on_port = 1;
		connector = display->output.connector;
	}

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Another port, or no external DP display. */
	if (!on_port)
		return;

	/* The display is gone as an unplugged one is (lit or not is checked there). */
	drv_i915_present_unplugged(display, connector);
}

/*
 * Reports whether the window is to be left because its output was
 * unplugged.  Runs on the worker with the device IRQ lock held.
 */
int
drv_i915_present_unplug_pending(
	struct i915_device *device)
{
	/* The mark the hotplug path set. */
	if (device->display == NULL)
		return 0;
	return device->display->window.unplugged;
}

/*
 * Asks for the window to be left and the resident output lit again for
 * two pipes, when a frame of the second output finds the resident output
 * lit for one (the first output is lit again when the second is
 * added).  The resident buffers, and
 * their picture, are kept across the new lighting.  Runs on the worker
 * inside the window; the caller holds the device IRQ lock.  Returns 1 when
 * the window is to be left, 0 otherwise.
 */
int
drv_i915_present_relight_begin(
	struct i915_device *device)
{
	struct i915_display *display;
	int needs;

	display = device->display;

	/* A link that must be trained again: the output is lit again, its buffers kept. */
	if (display->window.retrain) {
		display->window.retrain = 0;
		display->window.relight = 1;
		display->window.keep_buffers = 1;
		kern_logf("i915: resident display: the window is left to train the link again\n");
		return 1;
	}

	/* Only a second output that the run left no room for. */
	needs = drv_i915_head_needs_relight(device);
	if (!needs)
		return 0;

	/*
	 * relight makes the window's end light the resident output again at
	 * once; keep_buffers keeps its buffers for it.
	 */
	display->window.relight = 1;
	display->window.keep_buffers = 1;

	/* Succeeded: the window is to be left. */
	return 1;
}

/*
 * Shows one CPU frame from inside the window.
 *
 * XXX: a CPU copy, nearest-neighbour scaled by the largest whole factor
 * that fits the panel, centred; the rest of the buffer stays black.
 * Returns 0, EIO when the panel is not up or the flip failed, or EINVAL
 * for a frame larger than the panel.
 */
int
drv_i915_present_frame(
	struct i915_device *device,
	const struct i915_worker_present *frame)
{
	struct i915_display *display;
	struct i915_scanout *back;
	const uint32_t *src;
	uint32_t *row;
	uint32_t scale;
	uint32_t x0;
	uint32_t y0;
	uint32_t x;
	uint32_t y;
	uint32_t pixel;
	int flip;
	int flip_error;

	display = device->display;

	/* The buffer the frame goes into, and whether the panel must flip to it. */
	back = i915_present_target(display, &flip);
	if (back == NULL)
		return EIO;

	/* The largest whole factor that fits both directions. */
	scale = back->width / frame->width;
	if (back->height / frame->height < scale)
		scale = back->height / frame->height;

	if (scale == 0U) {
		kern_logf("i915: resident display: XXX a %ux%u frame is larger than the %ux%u panel\n",
		    frame->width,
		    frame->height,
		    back->width,
		    back->height);
		return EINVAL;
	}

	/* The first frame of a lease after a hold ends the hold; a buffer of the ended lease is cleared if the frame leaves it showing. */
	i915_present_hold_end(display);
	i915_present_clear_stale(display, back, frame->width, frame->height, scale);

	/* Centres the scaled frame. */
	x0 = (back->width - frame->width * scale) / 2U;
	y0 = (back->height - frame->height * scale) / 2U;

	/* Copies every scaled row. */
	for (y = 0U; y < frame->height * scale; y++) {
		src = (const uint32_t *)(const void *)(frame->pixels + (uint64_t)(y / scale) * frame->stride);
		row = back->cpu + (uint64_t)(y0 + y) * (back->pitch / 4U) + x0;

		/* Copies every scaled pixel of the row. */
		for (x = 0U; x < frame->width * scale; x++) {
			pixel = src[x / scale];

			/*
			 * The scanout is B G R A in memory: RGBA swaps R and B, BGRA is
			 * the same order.  The alpha stays: the plane reads it as X
			 * alone, and blends with it over a picture below.
			 */
			if (!frame->bgra)
				pixel = ((pixel & 0xffU) << 16) | (pixel & 0xff00ff00U) | ((pixel >> 16) & 0xffU);

			row[x] = pixel;
		}
	}

	/* Shows the buffer: the CPU wrote it, so its cache lines are published first. */
	if (flip) {
		flip_error = i915_present_flip(display, 1);
		if (flip_error != 0)
			return EIO;
	} else {
		drv_i915_scanout_publish(back);
	}

	/* Succeeded: one more presentation completed. */
	display->window.presents++;
	return 0;
}

/*
 * Shows one shared frame from inside the window.
 *
 * A frame of the resident output the plane can scan out where it lies is
 * flipped to directly (drv_i915_present_direct_show()).  Any other is copied: both
 * panel buffers are mapped into the presenting session's address space
 * (once), the copy into the back buffer is built, run in the session's
 * context, and the panel flips.  The first copied frames are read back
 * for the log.  A commit of the planes (frame->commit) shows its frame, if
 * it names one, with the overlay picture in one update instead
 * (i915_present_commit_frame()).  Returns 0, EIO when the panel is not up
 * or the flip failed, or the mapping's, the builder's or the batch's
 * error.
 */
int
drv_i915_present_blob_frame(
	struct i915_device *device,
	const struct i915_worker_present *frame)
{
	struct i915_display *display;
	struct i915_scanout *back;
	int flip;
	int error;
	int flip_error;

	display = device->display;

	/* A commit of the planes is one update of the desktop and the overlay. */
	if (frame->commit != NULL) {
		error = i915_present_commit_frame(display, frame);
		if (error != 0)
			return error;

		/* Succeeded: the update is armed. */
		return 0;
	}

	/* The buffer the frame goes into, and whether the panel must flip to it. */
	back = i915_present_target(display, &flip);
	if (back == NULL)
		return EIO;

	/* The first frame of a lease after a hold ends the hold. */
	i915_present_hold_end(display);

	/* The plane scans the frame out where it lies when it can; a failed flip fails the presentation. */
	if (frame->direct != NULL) {
		error = drv_i915_present_direct_show(display, frame->direct, flip);
		if (error != 0)
			return error;

		/* Succeeded: one more presentation completed, without a copy. */
		if (frame->direct->shown) {
			drv_i915_present_direct_path(display, frame->direct);
			display->window.presents++;
			return 0;
		}
	}

	/* The GPU copies the frame into the back buffer. */
	error = i915_present_copy_blob(display, frame, back);
	if (error != 0)
		return error;

	/*
	 * Shows the buffer.  Only the GPU wrote it, through an uncached
	 * mapping, so no CPU cache line needs publishing.
	 */
	if (flip) {
		flip_error = i915_present_flip(display, 0);
		if (flip_error != 0)
			return EIO;
	}

	/* Succeeded: one more presentation completed, and the log says why the frame was copied when that changed. */
	if (frame->direct != NULL)
		drv_i915_present_direct_path(display, frame->direct);
	display->window.presents++;
	return 0;
}

/*
 * Gives back the frames scanned out directly that the held picture does
 * not show, for a release that holds the last picture inside the window.
 */
void
drv_i915_present_hold_released(
	struct i915_device *device)
{
	/* A node without a display scanned nothing out. */
	if (device->display == NULL)
		return;

	/* Only the frame the output holds stays bound, and no overlay picture the planes do not show. */
	drv_i915_present_direct_unshown(device->display);
	drv_i915_overlay_unshown(device->display);
}

/*
 * Reports how many presentations completed.
 */
unsigned
drv_i915_present_count(
	struct i915_device *device)
{
	/* A node without a display presented nothing. */
	if (device->display == NULL)
		return 0U;

	/* Reports the count. */
	return device->display->window.presents;
}

/*
 * Flips the panel to the back buffer of the resident run.
 *
 * What the CPU or the GPU wrote is made visible first.  Returns 0 once the
 * new buffer is displayed and the old one free, EINVAL when the panel is
 * not up, or the flip's error (EIO when the flip did not complete).
 */
int
drv_i915_lcd_resident_flip(
	struct i915_display *display)
{
	int error;

	/* Publishes the back buffer and flips to it, waiting for the completion. */
	error = i915_present_flip(display, 1);
	if (error != 0)
		return error;

	/* Succeeded: the new buffer is displayed. */
	return 0;
}

/*
 * Reports why a presented frame cannot be scanned out directly by the
 * plane, or NULL when it can, with the first page of its storage the
 * plane reads, how many, and their byte order (*rgbx nonzero for an R, G,
 * B, A frame, which the plane reads as R, G, B, X).
 *
 * The plane reads plane_width pixels of plane_height rows from a surface
 * aligned in the GGTT, at a row pitch in 64-byte units up to
 * I915_PRESENT_DIRECT_MAX_STRIDE.  The frame must be a shared allocation
 * (ordinary storage is no longer the driver's once the presentation
 * returns), of a 32-bit byte order the plane reads, at least the plane's
 * extent, with rows the plane can step, starting on a page, and every
 * byte the plane reads inside its storage and below the highest address
 * the display reaches.  The reasons are short words for the log.
 */
const char *
drv_i915_present_direct_check(
	const struct i915_present_direct_frame *frame,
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

	/* A frame smaller than the plane would show what lies past it (a smaller mode is scaled by the copy). */
	if (frame->width < plane_width || frame->height < plane_height)
		return "extent";

	/* A row holds the frame's width. */
	if ((uint64_t)frame->stride < (uint64_t)frame->width * I915_PRESENT_DIRECT_PIXEL_BYTES)
		return "stride-short";

	/* The plane steps rows in whole 64-byte units. */
	if ((frame->stride % I915_PRESENT_DIRECT_STRIDE_UNIT) != 0U)
		return "stride-align";

	/* And no longer than the plane's limit. */
	if (frame->stride > I915_PRESENT_DIRECT_MAX_STRIDE)
		return "stride-max";

	/* The surface starts on a page the display window can align. */
	if ((frame->offset % I915_PRESENT_DIRECT_PAGE_BYTES) != 0U)
		return "offset";
	if ((frame->physical % I915_PRESENT_DIRECT_PAGE_BYTES) != 0U)
		return "address";

	/* The bytes the plane reads: every row but the last whole, and the last row's pixels. */
	span = (uint64_t)frame->stride * (uint64_t)(plane_height - 1U) + (uint64_t)plane_width * I915_PRESENT_DIRECT_PIXEL_BYTES;

	/* They lie inside the storage. */
	if (frame->offset > frame->bytes || span > frame->bytes - frame->offset)
		return "bounds";

	/* And below the highest address the display reaches. */
	last = frame->physical + frame->offset + span - 1U;
	if (last > frame->max_address)
		return "address";

	/* Succeeded: the pages of the storage the plane reads, and the byte order it reads them in. */
	*first_page = (unsigned)(frame->offset / I915_PRESENT_DIRECT_PAGE_BYTES);
	*pages = (unsigned)((span + I915_PRESENT_DIRECT_PAGE_BYTES - 1U) / I915_PRESENT_DIRECT_PAGE_BYTES);
	if (frame->format == GPU_PIXEL_RGBA8888)
		*rgbx = 1;
	return NULL;
}

/*
 * Describes a shared frame of the resident output for the worker: the
 * object whose backing it is (an imported frame borrows the backing of
 * the object it was exported from) and the frame as the plane would read
 * it.  A kernel without zero-copy flips, or without the waits for the
 * vertical blank, and a boot that gave them up, name the reason the frame
 * is copied.
 */
void
drv_i915_present_direct_describe(
	struct i915_display *display,
	struct i915_present_direct_request *request,
	struct i915_gem_object *storage,
	const struct gpu_display_present *present)
{
	struct i915_gem_object *source;

	/* The frame's storage. */
	source = storage;
	if (storage->alias_of != NULL)
		source = storage->alias_of;

	/* The frame as the plane would read it. */
	kern_memset(request, 0, sizeof(*request));
	request->source = source;
	request->frame.width = present->width;
	request->frame.height = present->height;
	request->frame.stride = present->stride;
	request->frame.format = present->format;
	request->frame.offset = present->offset;
	request->frame.bytes = source->bytes;
	request->frame.physical = (uint64_t)source->run.paddr;
	if ((present->flags & GPU_DISPLAY_PRESENT_BLOB) != 0U)
		request->frame.shared = 1;
	request->frame.max_address = I915_DMA_MAX_ADDRESS;

	/* Every frame is copied in a kernel or a boot without zero-copy flips. */
	if (I915_PRESENT_NO_ZERO_COPY) {
		request->reason = "off";
	} else if (I915_PRESENT_NO_VSYNC) {
		request->reason = "no-vsync";
	} else if (display->direct.disabled != NULL) {
		request->reason = "given-up";
	}
}

/*
 * Reports nonzero when a presentation's flip must latch before it
 * returns: it scanned the frame out directly, or a flip during it took
 * the plane from a frame scanned out directly (the session takes that
 * frame back when the presentation returns).  Notes the worker's count it
 * saw.
 */
int
drv_i915_present_direct_must_wait(
	struct i915_display *display,
	const struct i915_present_direct_request *request)
{
	struct i915_present_direct *direct;
	uint64_t left;

	/* The worker finished the presentation's item: its count is settled for this presentation. */
	direct = &display->direct;
	left = direct->left;

	/* A frame scanned out directly. */
	if (request != NULL && request->shown) {
		direct->left_seen = left;
		return 1;
	}

	/* A flip that left a frame scanned out directly. */
	if (left != direct->left_seen) {
		direct->left_seen = left;
		return 1;
	}

	/* Succeeded: the frame shown before is a buffer of the driver's. */
	return 0;
}

/* Gives zero-copy flips up for the rest of the boot, saying why once. */
void
drv_i915_present_direct_disable(
	struct i915_display *display,
	const char *why)
{
	/* Given up already. */
	if (display->direct.disabled != NULL)
		return;

	/* Succeeded: the frames are copied from the next presentation on. */
	display->direct.disabled = why;
	kern_logf("i915: resident display: zero-copy flips given up (%s); the frames are copied from now on\n", why);
}

/*
 * Sums a shared frame's copy and wait times and logs them: the first
 * frame alone, then every I915_PRESENT_DIRECT_TIMING_FRAMES frames how
 * many went zero-copy and how many were copied, the copies' mean time and
 * the presentations' mean wait for the flips (the flip before's latch, and
 * a zero-copy frame's own), in microseconds.
 */
void
drv_i915_present_direct_time(
	struct i915_display *display,
	const struct i915_present_direct_request *request,
	uint64_t wait_ns)
{
	struct i915_present_direct *direct;
	uint64_t copy_us;
	uint32_t copied;

	direct = &display->direct;

	/* The first frame tells how long one copy takes, or that none was made. */
	direct->timed_frames++;
	if (direct->timed_frames == 1U) {
		if (request->shown) {
			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: frame 1 %ux%u zero-copy latch_wait_us=%llu\n",
			    request->frame.width,
			    request->frame.height,
			    (unsigned long long)(wait_ns / I915_PRESENT_DIRECT_NS_PER_US));
		} else {
			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: frame 1 %ux%u copied (%s) gpu_copy_us=%llu latch_wait_us=%llu\n",
			    request->frame.width,
			    request->frame.height,
			    (request->reason != NULL) ? request->reason : "?",
			    (unsigned long long)(request->copy_ns / I915_PRESENT_DIRECT_NS_PER_US),
			    (unsigned long long)(wait_ns / I915_PRESENT_DIRECT_NS_PER_US));
		}
		return;
	}

	/* The later frames are summed. */
	direct->timed++;
	direct->wait_ns += wait_ns;
	if (request->shown) {
		direct->timed_direct++;
	} else {
		direct->copy_ns += request->copy_ns;
	}

	/* Not yet a whole period. */
	if (direct->timed < I915_PRESENT_DIRECT_TIMING_FRAMES)
		return;

	/* The copies' mean time, over the copied frames only. */
	copied = direct->timed - direct->timed_direct;
	copy_us = 0U;
	if (copied != 0U)
		copy_us = direct->copy_ns / copied / I915_PRESENT_DIRECT_NS_PER_US;

	/* The period's counts and means, and a new period. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: %llu shared frames, the last %u (%u zero-copy, %u copied) at gpu_copy_us=%llu latch_wait_us=%llu each\n",
	    (unsigned long long)direct->timed_frames,
	    direct->timed,
	    direct->timed_direct,
	    copied,
	    (unsigned long long)copy_us,
	    (unsigned long long)(direct->wait_ns / direct->timed / I915_PRESENT_DIRECT_NS_PER_US));
	direct->timed = 0U;
	direct->timed_direct = 0U;
	direct->copy_ns = 0U;
	direct->wait_ns = 0U;
}

/*
 * Readies the flips for a new lighting of the resident output: its plane
 * shows the panel's first buffer in the driver's byte order, and the
 * window's first shared frame says which way it goes.
 */
void
drv_i915_present_direct_begin(
	struct i915_display *display)
{
	struct i915_present_direct *direct;

	direct = &display->direct;

	/* No frame is on the plane; a frame a stopped plane kept stays bound until it is given up. */
	direct->shown_surf = 0U;
	direct->leaving_surf = 0U;
	direct->ctl_rgbx = 0;

	/* Succeeded: the window's first frame logs its way. */
	direct->path_logged = 0;
}

/*
 * Flips the plane to a shared frame where it lies when it can: checks the
 * frame against the plane's extent, binds its pages (or finds them bound)
 * and arms the flip at the frame's pitch and byte order; the presenting
 * thread waits for the latch.  idle is nonzero when no flip is armed (the
 * presenting thread waited for the one before), which a slot's release
 * needs.  Returns 0 with request->shown set, 0 with request->reason set
 * when the frame is to be copied instead, or EIO when the flip failed
 * once armed (the plane may show the frame: its slot is kept).
 */
int
drv_i915_present_direct_show(
	struct i915_display *display,
	struct i915_present_direct_request *request,
	int idle)
{
	struct i915_present_direct *direct;
	struct i915_present_direct_slot *slot;
	struct i915_xd_picture_flip result;
	int armed;

	direct = &display->direct;

	/* The frame's slot, or the reason it is copied. */
	i915_present_direct_take(display, request, idle, &slot);
	if (slot == NULL)
		return 0;

	/* The plane shows this frame already (a swapchain of one image): nothing to flip. */
	if (slot->surf == direct->shown_surf) {
		direct->flips++;
		slot->used = direct->flips;
		request->shown = 1;
		return 0;
	}

	/* Points the plane at the frame, with its pitch and order; it latches at the next vertical blank. */
	kern_memset(&result, 0, sizeof(result));
	armed = drv_i915_xd_picture_flip_frame(&display->xd.pictures, I915_XD_PICTURE_RESIDENT, slot->surf, slot->stride, slot->rgbx, &result);

	/* A refused flip wrote nothing: the frame is copied, and the copy's flip says what the plane does. */
	if (armed == I915_XD_PICTURE_NOT_READY) {
		request->reason = "plane-refused";
		return 0;
	}

	/*
	 * The flip was armed: the plane may show the frame from the next
	 * vertical blank, and reads the frame before until then.
	 */
	direct->leaving_surf = direct->shown_surf;
	direct->shown_surf = slot->surf;
	direct->flips++;
	slot->used = direct->flips;
	i915_present_direct_log_order(display, result.plane_ctl);

	/* An error during the update fails the presentation, as a copied frame's flip does. */
	if (armed != I915_XD_PICTURE_OK) {
		kern_logf("i915: resident display: zero-copy flip to 0x%08x failed: result=%d update_errors=%d live 0x%08x\n",
		    slot->surf,
		    result.result,
		    result.update_errors,
		    result.live_before);
		return EIO;
	}

	/* Succeeded: the flip to the frame itself is armed. */
	request->shown = 1;
	return 0;
}

/*
 * Records a flip of the plane to a buffer of the driver's, with the plane
 * control the flip wrote: a frame scanned out directly is left (counted,
 * so its presentation's session gets it back only after the latch), and
 * the byte order is the driver's again.
 */
void
drv_i915_present_direct_left(
	struct i915_display *display,
	uint32_t plane_ctl)
{
	struct i915_present_direct *direct;

	direct = &display->direct;

	/* The flip takes the plane from a frame scanned out directly, which it reads until the latch. */
	if (direct->shown_surf != 0U) {
		direct->left++;
		direct->leaving_surf = direct->shown_surf;
		direct->shown_surf = 0U;
	}

	/* Succeeded: the plane's byte order as the flip wrote it. */
	i915_present_direct_log_order(display, plane_ctl);
}

/*
 * Logs the way a shared frame was shown when it differs from the frame
 * before's, or is the first since the window began or a lease ended:
 * zero-copy, or copied with the reason.  The boot logs
 * I915_PRESENT_DIRECT_PATH_LINES such lines at most.
 */
void
drv_i915_present_direct_path(
	struct i915_display *display,
	const struct i915_present_direct_request *request)
{
	struct i915_present_direct *direct;
	const char *reason;

	direct = &display->direct;

	/* The way of this frame: NULL for zero-copy. */
	reason = NULL;
	if (!request->shown) {
		reason = request->reason;
		if (reason == NULL)
			reason = "?";
	}

	/* The same way as the frame before says nothing new. */
	if (direct->path_logged && reason == direct->path_reason)
		return;

	/* The way of this frame, logged while the boot's lines last. */
	direct->path_reason = reason;
	direct->path_logged = 1;
	if (direct->path_lines >= I915_PRESENT_DIRECT_PATH_LINES)
		return;
	direct->path_lines++;

	/* Zero-copy, or copied and why. */
	if (reason == NULL) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: frame %llu: zero-copy, the plane scans out the presented %ux%u frame (stride %u, %s)\n",
		    (unsigned long long)direct->frames,
		    request->frame.width,
		    request->frame.height,
		    request->frame.stride,
		    (request->frame.format == GPU_PIXEL_RGBA8888) ? "RGBA" : "BGRA");
	} else {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: frame %llu: copied by the GPU (%s): %ux%u frame, stride %u, format %u, offset %llu, physical 0x%llx\n",
		    (unsigned long long)direct->frames,
		    reason,
		    request->frame.width,
		    request->frame.height,
		    request->frame.stride,
		    request->frame.format,
		    (unsigned long long)request->frame.offset,
		    (unsigned long long)request->frame.physical);
	}

	/* The last line says the later changes go uncounted in the log. */
	if (direct->path_lines == I915_PRESENT_DIRECT_PATH_LINES)
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: further changes between zero-copy and copied frames are not logged; the timing lines count both\n");
}

/*
 * Gives back every frame the plane does not show, at the end of a lease:
 * the output holds the last picture (which may be a frame scanned out
 * directly, kept with its reference) for the next lease, whose first frame
 * says again which way it goes.
 */
void
drv_i915_present_direct_unshown(
	struct i915_display *display)
{
	int idle;

	/* A flip that latched no longer reads the frame it left. */
	idle = drv_i915_xd_picture_flip_poll(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (idle)
		display->direct.leaving_surf = 0U;

	/* The other frames go back to their sessions' objects. */
	i915_present_direct_release_unshown(display, 0);

	/* Succeeded: the next lease's first frame logs its way. */
	display->direct.path_logged = 0;
}

/*
 * Takes the plane off the frames scanned out directly at the end of the
 * display window, and gives them back.
 *
 * A flip still armed is settled first.  When the plane shows a frame, the
 * frame is copied into the panel's first buffer and the plane is flipped
 * to it, so the stop, and a lighting for two pipes that keeps the
 * picture, find the plane on a buffer of the driver's showing the last
 * picture.  A plane that cannot be taken off a frame keeps that frame
 * bound, with its reference, until a later window gives it back (logged);
 * a flip that does not settle keeps every frame.
 */
void
drv_i915_present_direct_end(
	struct i915_display *display)
{
	struct i915_present_direct_slot *slot;
	int error;

	/* A flip armed without waiting latches before the plane's surface is judged; one that does not leaves the plane reading either. */
	error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (error != 0) {
		kern_logf("i915: resident display: XXX a flip did not settle at the window's end; the presented frames stay bound\n");
		return;
	}

	/* No flip is armed: the frame the last flip left is no longer read. */
	display->direct.leaving_surf = 0U;

	/* The frame the plane shows, if any, goes into the first buffer, and the plane to it. */
	slot = i915_present_direct_shown_slot(display);
	if (slot != NULL) {
		error = i915_present_direct_keep_picture(display, slot);
		if (error != 0)
			kern_logf("i915: resident display: XXX the plane could not be taken off the presented frame at 0x%08x (%d)\n", slot->surf, error);
	}

	/* Succeeded: every frame the plane does not show goes back. */
	i915_present_direct_release_unshown(display, 1);
}

/*
 * Ends the current lease; if the panel shows this node's frames it is
 * stopped first.  The caller holds the lease mutex.
 */
static int
i915_present_release_locked(
	struct i915_device *device)
{
	struct i915_resident_display *rd;
	const char *stop;
	int error;

	rd = &device->display->rd;

	/* A light the lease switched off comes back first. */
	drv_i915_display_power_restore_locked(device);

	/* The lease's overlay picture leaves the planes before the output holds its last picture. */
	if (rd->active)
		drv_i915_overlay_lease_end(device);

	/* The panel shows this node's frames: the worker stops it. */
	error = 0;
	if (rd->active) {
		error = drv_i915_present_release(device);
		rd->active = 0;
	}

	/* Names how the lease ended. */
	stop = "FAILED";
	if (error == 0)
		stop = "done";

	/* Logs what the timing window holds so far. */
	drv_i915_perf_report(&device->perf, 1);

	/* Logs how the lease ended: a stop that failed is for everyone. */
	if (error != 0) {
		kern_logf("i915: resident display: lease %llu released after %llu frame(s) (stop %s)\n",
		    (unsigned long long)rd->lease,
		    (unsigned long long)rd->lease_frames,
		    stop);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: lease %llu released after %llu frame(s) (stop %s)\n",
		    (unsigned long long)rd->lease,
		    (unsigned long long)rd->lease_frames,
		    stop);
	}

	/* The panel is free. */
	if (rd->owner != NULL)
		((struct i915_session *)rd->owner)->priority = 0U;
	rd->owner = NULL;
	rd->lease = 0U;
	i915_cursor_release(device->display);

	/* Reports a stop that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the lease is ended. */
	return 0;
}

/*
 * Builds the GPU copy of a shared frame into a panel buffer: scaled by the
 * largest whole factor that fits, centred (the vk/vk-blit contract).
 */
static int
i915_present_blit_build(
	void *ctx,
	uint64_t dst_va,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	uint64_t *batch_va)
{
	struct i915_present_blit *blit;
	struct i915_gfx_surface dst;
	struct i915_gfx_rect src_rect;
	struct i915_gfx_rect dst_rect;
	uint32_t scale;
	int error;

	blit = ctx;

	/* The panel buffer: XRGB8888 is B G R X in memory. */
	dst.va = dst_va;
	dst.width = width;
	dst.height = height;
	dst.pitch = pitch;
	dst.format = VK_FORMAT_B8G8R8A8_UNORM;
	dst.tiled = 0U;

	/* The largest whole factor that fits both directions. */
	scale = width / blit->src.width;
	if (height / blit->src.height < scale)
		scale = height / blit->src.height;

	if (scale == 0U)
		return EINVAL;

	/* The whole frame, scaled and centred. */
	src_rect.x = 0;
	src_rect.y = 0;
	src_rect.w = blit->src.width;
	src_rect.h = blit->src.height;
	dst_rect.w = blit->src.width * scale;
	dst_rect.h = blit->src.height * scale;
	dst_rect.x = (int32_t)((width - dst_rect.w) / 2U);
	dst_rect.y = (int32_t)((height - dst_rect.h) / 2U);

	/* Records the rectangle into the session's batch. */
	error = drv_i915_gfx_rect_build(blit->vk, &dst, &dst_rect, &blit->src, &src_rect, NULL, 0, batch_va);
	if (error != 0)
		return error;

	/* Succeeded: the batch writes the frame into the buffer. */
	return 0;
}

/*
 * Describes the GPU copy of a shared frame (as the GPU and the CPU see
 * it) and makes its kernels and the session's objects, on the asking
 * thread.  Returns 0, EINVAL for a session without an executor or a blob
 * not in its space, or the preparation's error.
 */
static int
i915_present_blit_prepare(
	void *session,
	void *object,
	const struct gpu_display_present *request,
	struct i915_present_blit *blit)
{
	struct i915_session *owner;
	struct i915_gem_object *storage;
	int error;

	owner = session;
	storage = object;

	/* The frame as the GPU and the CPU see it. */
	kern_memset(blit, 0, sizeof(*blit));
	blit->vk = owner->vk;
	blit->src.va = 0U;
	if (storage->va != 0U)
		blit->src.va = storage->va + request->offset;

	blit->src.width = request->width;
	blit->src.height = request->height;
	blit->src.pitch = request->stride;
	blit->cpu = (const uint32_t *)(const void *)((const uint8_t *)kern_pmem_to_kernel(storage->run.paddr) + request->offset);
	blit->src.format = VK_FORMAT_R8G8B8A8_UNORM;
	if (request->format == GPU_PIXEL_BGRA8888)
		blit->src.format = VK_FORMAT_B8G8R8A8_UNORM;

	/* A session without an executor, or a blob not in its space, cannot be copied. */
	if (blit->vk == NULL || blit->src.va == 0U)
		return EINVAL;

	/* Makes the copy's kernels and objects. */
	error = drv_i915_gfx_rect_prepare(blit->vk);
	if (error != 0)
		return error;

	/* Succeeded: the copy can be built. */
	return 0;
}

/*
 * Presents an imported blob through the GPU copy, on the resident output
 * or on the second output (head); a resident frame described for direct
 * scanout (direct, else NULL) may be flipped to where it lies instead.
 *
 * The copy's kernels and the session's objects are made here, on the
 * asking thread, not on the worker.
 */
static int
i915_present_shared(
	struct i915_device *device,
	void *session,
	void *object,
	struct gpu_display_present *request,
	int head,
	struct i915_present_direct_request *direct)
{
	struct i915_session *owner;
	struct i915_present_blit blit;
	struct i915_worker_present item;
	int error;

	owner = session;

	/* The copy's description, kernels and objects. */
	error = i915_present_blit_prepare(session, object, request, &blit);
	if (error != 0)
		return error;

	/*
	 * The worker maps the panel into the session's space and runs the copy
	 * in its render context, and arms the flip.  The flip latches while the
	 * presenting thread goes on; the next presentation waits for it.
	 */
	kern_memset(&item, 0, sizeof(item));
	item.width = request->width;
	item.height = request->height;
	item.context = &owner->contexts[I915_ENGINE_RCS0];
	item.vm = owner->vm;
	item.build = i915_present_blit_build;
	item.build_ctx = &blit;
	item.head = head;
	item.direct = direct;
	error = drv_i915_worker_sync_display(device, I915_WORKER_SYNC_PRESENT_BLOB, &item);
	if (error != 0)
		return error;

	/* Succeeded: the frame's flip is armed. */
	return 0;
}

/*
 * The display window's body: the worker serves everything from inside it
 * until a release; the GPU's mappings of the panel buffers go before the
 * buffers do.
 */
static int
i915_present_window_serve(
	void *ctx)
{
	struct i915_display *display;

	display = ctx;

	/* The worker is inside the window while it serves; the pipe's refresh boundaries can be read from now on. */
	drv_i915_display_refresh_up(display, 1);
	i915_cursor_pipe_up(display);

	/* The lit plane shows the first panel buffer, in the driver's byte order, and no picture beside it. */
	drv_i915_present_direct_begin(display);
	drv_i915_overlay_window_begin(display);

	/* Surveys the registers of the first picture, once in a start. */
	drv_i915_survey_window_open(display);

	/* A second output kept over the last window's end comes back with its picture. */
	drv_i915_head_resume(display);

	/* Serves everything until the window is to be left. */
	drv_i915_worker_serve_window(display->device);

	/* A hold that ended in the firmware's framebuffer gives the plane back to a buffer of the driver's, which the rest of the end expects. */
	drv_i915_present_console_leave(display);

	/*
	 * The overlay picture goes first and the desktop is alone on the first
	 * plane, opaque, as the stop expects; then the plane leaves the frames
	 * scanned out directly, keeping the last picture, and they go back.
	 */
	drv_i915_overlay_window_end(display);
	drv_i915_present_direct_end(display);

	/* Ends a survey the window left half done, while the pipe still runs. */
	drv_i915_survey_window_close(display);

	/* A lit second output stops before the resident output does, its picture kept for the next window; its lease stays. */
	drv_i915_head_stop(display, 1);

	/* The mappings go first; the window is left. */
	drv_i915_scanout_unmap_panel(display);
	i915_cursor_pipe_down(display);
	drv_i915_display_refresh_up(display, 0);

	/* The window was served. */
	return 0;
}

/*
 * Copies a shared frame into a panel buffer with the GPU: both panel
 * buffers mapped into the presenting session's space (once), a buffer of
 * the ended lease cleared if the frame leaves it showing, the copy built
 * and run in the session's context (timed), the first copied frames read
 * back for the log.  Returns 0, or the mapping's, the builder's or the
 * batch's error.
 */
static int
i915_present_copy_blob(
	struct i915_display *display,
	const struct i915_worker_present *frame,
	struct i915_scanout *back)
{
	struct i915_device *device;
	struct i915_scanout *first;
	uint64_t batch_va;
	uint64_t start;
	uint32_t scale;
	unsigned index;
	int error;

	device = display->device;

	/* Makes both buffers addressable in the session's space. */
	error = drv_i915_scanout_map_panel(display, frame->vm);
	if (error != 0)
		return error;

	/* The largest whole factor that fits both directions, as the copy scales. */
	scale = 0U;
	if (frame->width != 0U && frame->height != 0U) {
		scale = back->width / frame->width;
		if (back->height / frame->height < scale)
			scale = back->height / frame->height;
	}

	/* A buffer of the ended lease is cleared if the frame leaves it showing. */
	i915_present_clear_stale(display, back, frame->width, frame->height, scale);

	/* Which of the two the back buffer is. */
	first = drv_i915_lcd_resident_buffer(display, 0U);
	index = 1U;
	if (back == first)
		index = 0U;

	/* Builds the copy and runs it in the session's context, timing both. */
	start = drv_i915_perf_now();
	batch_va = 0U;
	error = frame->build(frame->build_ctx, display->window.map_va[index], back->width, back->height, back->pitch, &batch_va);
	if (error == 0)
		error = drv_i915_worker_run_batch(device, frame->context, batch_va);
	drv_i915_perf_add(&device->perf, I915_PERF_PRESENT_COPY, start);
	if (frame->direct != NULL)
		frame->direct->copy_ns = drv_i915_perf_now() - start;

	/* The first frames, as the CPU reads them after the GPU (source and panel buffer). */
	if (error == 0 && display->window.presents < I915_PRESENT_CHECKED_FRAMES)
		i915_present_check_frame(display, frame, back, index);

	/* Reports a copy that failed. */
	if (error != 0) {
		kern_logf("i915: resident display: the GPU copy into the panel buffer failed: %d\n", error);
		return error;
	}

	/* Succeeded: the frame is in the buffer. */
	return 0;
}

/*
 * Shows a commit of the planes from inside the window: the desktop's new
 * frame, when the commit names one, where it lies when the plane can scan
 * it (its slot), else copied into the back buffer; then the overlay
 * picture and the desktop in one update of the planes
 * (drv_i915_overlay_frame()).  The presenting thread waited for the
 * flip before, so none is armed.  A refused update changes nothing on the
 * screen (a slot bound or a copy made stays for the next).  Returns 0, or
 * the copy's or the update's error.
 */
static int
i915_present_commit_frame(
	struct i915_display *display,
	const struct i915_worker_present *frame)
{
	struct i915_present_direct *direct;
	struct i915_present_direct_slot *slot;
	struct i915_scanout *back;
	uint32_t surface;
	uint32_t pitch;
	uint32_t plane_ctl;
	int rgbx;
	int copied;
	int idle;
	int flip;
	int error;

	direct = &display->direct;
	slot = NULL;
	back = NULL;
	surface = 0U;
	pitch = 0U;
	rgbx = 0;
	copied = 0;

	/* Only a lit panel takes an update. */
	if (!display->resident_up)
		return EIO;

	/* The desktop's new frame: where it lies, or copied into the buffer the panel does not show. */
	if (frame->direct != NULL) {
		i915_present_hold_end(display);
		idle = drv_i915_xd_picture_flip_poll(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
		i915_present_direct_take(display, frame->direct, idle, &slot);
		if (slot != NULL) {
			surface = slot->surf;
			pitch = slot->stride;
			rgbx = slot->rgbx;
		} else {
			back = i915_present_target(display, &flip);
			if (back == NULL || !flip)
				return EIO;
			error = i915_present_copy_blob(display, frame, back);
			if (error != 0)
				return error;
			surface = (uint32_t)back->surf;
			copied = 1;
		}
	}

	/* The overlay picture and the desktop in one update; a refusal leaves the screen as it was. */
	plane_ctl = 0U;
	error = drv_i915_overlay_frame(display, frame->commit, surface, pitch, rgbx, &plane_ctl);
	if (error != 0)
		return error;

	/* The desktop's buffer changed hands as a flip's does. */
	if (slot != NULL) {
		if (slot->surf != direct->shown_surf) {
			direct->leaving_surf = direct->shown_surf;
			direct->shown_surf = slot->surf;
			i915_present_direct_log_order(display, plane_ctl);
		}
		direct->flips++;
		slot->used = direct->flips;
		frame->direct->shown = 1;
	} else if (copied) {
		display->resident_front ^= 1U;
		display->lk.flips_done++;
		drv_i915_present_direct_left(display, plane_ctl);
	}

	/* Succeeded: one more presentation of the desktop, when the commit named a frame. */
	if (frame->direct != NULL) {
		drv_i915_present_direct_path(display, frame->direct);
		display->window.presents++;
	}
	return 0;
}

/* Logs the source and the panel buffer of a GPU-copied frame as the CPU reads them. */
static void
i915_present_check_frame(
	struct i915_display *display,
	const struct i915_worker_present *frame,
	struct i915_scanout *back,
	unsigned index)
{
	const struct i915_present_blit *blit;
	const uint32_t *src;
	uint32_t source_width;
	uint32_t source_height;
	uint32_t source_pitch;
	uint32_t x;
	uint32_t y;
	uint32_t value;
	uint32_t nonblack_source;
	uint32_t nonblack_panel;
	uint32_t hash_source;
	uint32_t hash_panel;
	uint32_t first_source;

	/* The present path built this copy, so its context is the blit. */
	blit = frame->build_ctx;
	src = blit->cpu;
	source_width = blit->src.width;
	source_height = blit->src.height;
	source_pitch = blit->src.pitch;

	/* Counts and hashes the source's pixels after the GPU. */
	nonblack_source = 0U;
	hash_source = I915_PRESENT_FNV_BASIS;
	first_source = 0U;
	if (src != NULL) {
		drv_i915_gt_clflush(src, (size_t)source_pitch * source_height);
		for (y = 0U; y < source_height; y++) {
			for (x = 0U; x < source_width; x++) {
				value = src[y * (source_pitch / 4U) + x];
				if ((value & 0xffffffU) != 0U)
					nonblack_source++;
				hash_source = (hash_source ^ value) * I915_PRESENT_FNV_PRIME;
			}
		}

		first_source = src[0];
	}

	/* Counts and hashes the panel buffer's pixels. */
	drv_i915_gt_clflush(back->cpu, back->size);
	nonblack_panel = 0U;
	hash_panel = I915_PRESENT_FNV_BASIS;
	for (y = 0U; y < back->height; y++) {
		for (x = 0U; x < back->width; x++) {
			value = back->cpu[y * (back->pitch / 4U) + x];
			if ((value & 0xffffffU) != 0U)
				nonblack_panel++;
			hash_panel = (hash_panel ^ value) * I915_PRESENT_FNV_PRIME;
		}
	}

	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: check frame %u: source %ux%u pitch %u non-black %u fnv %08x (px(0,0)=%08x) | panel buffer %c non-black %u of %u fnv %08x (px(center)=%08x)\n",
	    display->window.presents + 1U,
	    source_width,
	    source_height,
	    source_pitch,
	    nonblack_source,
	    hash_source,
	    first_source,
	    (char)('A' + index),
	    nonblack_panel,
	    back->width * back->height,
	    hash_panel,
	    back->cpu[(back->height / 2U) * (back->pitch / 4U) + back->width / 2U]);
}

/*
 * Chooses the resident buffer a frame is drawn into, and whether the panel
 * must then flip to it; NULL when the panel is not up.
 *
 * Normally it is the buffer the panel does not show.  Without the wait for
 * the vblank, a flip may still be armed: the frame then replaces the one
 * that flip shows, in the buffer it latches, and no new flip is needed.
 */
static struct i915_scanout *
i915_present_target(
	struct i915_display *display,
	int *flip)
{
	struct i915_scanout *back;
	int idle;

	/* The panel shows its buffers only while it is up. */
	back = drv_i915_lcd_resident_back(display);
	if (back == NULL)
		return NULL;

	/* An armed flip that has not latched keeps the frame in the buffer it shows next. */
	*flip = 1;
	idle = drv_i915_xd_picture_flip_poll(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (!idle) {
		*flip = 0;
		return &display->resident_buf[display->resident_front];
	}

	/* Nothing armed: the buffer the panel does not show. */
	return back;
}

/*
 * Flips the panel to the back buffer of the resident run, publishing the
 * CPU's writes first when `publish` is set.
 *
 * The flip waits for its completion, or only arms it in a kernel built
 * with I915_PRESENT_NO_VSYNC set; either way the back buffer is the front
 * one afterwards.  Returns 0, EINVAL when the panel is not up, or EIO when
 * the flip failed or did not complete.
 */
static int
i915_present_flip(
	struct i915_display *display,
	int publish)
{
	struct i915_lcd_kernel *k;
	struct i915_scanout *to;
	struct i915_xd_picture_flip result;
	uint64_t start;
	int expected;
	int error;

	k = &display->lk;

	/* Only a panel that is up has a back buffer. */
	if (!display->resident_up)
		return EINVAL;

	/* Takes the second survey of the start when its time has come. */
	drv_i915_survey_flip(display);

	/* The back buffer, with what the CPU wrote made visible. */
	to = &display->resident_buf[display->resident_front ^ 1U];
	if (publish) {
		start = drv_i915_perf_now();
		drv_i915_scanout_publish(to);
		drv_i915_perf_add(&display->device->perf, I915_PERF_PRESENT_PUBLISH, start);
	}

	/*
	 * Arms the flip; it latches at the next vblank.  The worker never waits
	 * for it: a presentation that waits (FIFO) does so on the presenting
	 * thread once the worker has handed the item back, so the worker can run
	 * the next frame's rendering meanwhile.
	 */
	kern_memset(&result, 0, sizeof(result));
	start = drv_i915_perf_now();
	expected = I915_XD_PICTURE_FLIP_ARMED;
	error = drv_i915_xd_picture_flip_nowait(&display->xd.pictures, I915_XD_PICTURE_RESIDENT, (uint32_t)to->surf, &result);
	drv_i915_perf_add(&display->device->perf, I915_PERF_PRESENT_FLIP, start);

	/* Says why the flip failed. */
	if (error != 0 || result.result != expected) {
		kern_logf("i915: resident display: flip to 0x%08x failed: rc=%d result=%d event_rc=%d live 0x%08x\n",
		    (uint32_t)to->surf,
		    error,
		    result.result,
		    result.event_rc,
		    result.live_after);
		return EIO;
	}

	/* The back buffer is the front one now, and the plane leaves any frame scanned out directly. */
	display->resident_front ^= 1U;
	k->flips_done++;
	drv_i915_present_direct_left(display, result.plane_ctl);

	/* The first flips are logged. */
	if (k->flips_done <= 3U) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: flip %u: surf 0x%08x -> 0x%08x | frame %u -> %u\n",
		    k->flips_done,
		    result.old_surf,
		    result.new_surf,
		    result.frame_before,
		    result.frame_after);
	}

	/* Succeeded: the new buffer is displayed, or armed to be at the next vblank. */
	return 0;
}

/* Ends a hold of the last picture at the next lease's first frame, which is a flip and not a modeset. */
static void
i915_present_hold_end(
	struct i915_display *display)
{
	struct i915_device *device;
	unsigned long irq;
	uint64_t held;
	int holding;

	device = display->device;

	/* The hold is over from here: a shutdown no longer waits for a stop. */
	irq = spin_lock_irqsave(&device->irq_lock);

	holding = display->window.holding;
	held = clock_ticks() - display->window.hold_since;
	display->window.holding = 0;

	/* A plane that shows the firmware's framebuffer leaves it with this frame's flip; the next hold decides again. */
	display->window.console_asked = 0;
	display->window.console_shown = 0;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Nothing was held: this is not a lease's first frame after a hold. */
	if (!holding)
		return;

	/* Says how long the output held the ended lease's picture. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: the next lease's first frame after holding the last picture for %llu ms (no modeset)\n",
	    (unsigned long long)kern_ticks_to_ms(held));
}

/*
 * Fills the facts the console picture depends on from the display and the
 * platform: the firmware's framebuffer as the display check recorded it,
 * whether the output is the firmware's, the size the plane shows (the
 * resident buffers'), and the framebuffer the platform handed over (the
 * base stays 0 when none was).  No lock is needed: the record and the
 * buffers do not change while a hold is on, and the platform's record is a
 * copy.
 */
static void
i915_present_console_facts(
	struct i915_display *display,
	struct i915_present_console_facts *facts)
{
	const struct i915_xd_firmware *firmware;
	struct kern_boot_framebuffer boot;
	int mode_moved;
	int error;

	firmware = &display->xd.firmware;

	/* Nothing known yet. */
	kern_memset(facts, 0, sizeof(*facts));

	/* The framebuffer the display check recorded, and the pages the driver writes. */
	facts->fb_present = firmware->fb_present;
	facts->fb_in_aperture = firmware->fb_in_aperture;
	facts->fb_base = firmware->fb_base;
	facts->fb_first_page = firmware->fb_first_page;
	facts->fb_pages = firmware->fb_pages;
	facts->driver_first_page = firmware->driver_first_page;

	/* Whether the output is the firmware's, in the firmware's mode, and the size the plane shows. */
	facts->output_moved = drv_i915_display_output_moved(display);
	mode_moved = drv_i915_display_output_mode_moved(display);
	if (mode_moved)
		facts->output_moved = 1;
	facts->width = display->resident_buf[0].width;
	facts->height = display->resident_buf[0].height;

	/*
	 * The primary plane of the firmware's output pipe as the takeover read it.
	 * The record is read whatever the pipe's state is now: a hold is prepared
	 * after the takeover, whose stop marked the pipe dark (and cleared the lit
	 * count) but kept the words it had read.  Only a firmware that drove no
	 * output has no record to check against.
	 */
	if (firmware->output != I915_XD_FW_OUTPUT_NONE && firmware->output_pipe < I915_XD_FW_PIPES) {
		facts->fw_plane_read = 1;
		facts->fw_plane_ctl = firmware->pipe[firmware->output_pipe].plane_ctl;
		facts->fw_plane_stride = firmware->pipe[firmware->output_pipe].plane_stride;
		facts->fw_plane_size = firmware->pipe[firmware->output_pipe].plane_size;
		facts->fw_plane_surface = firmware->pipe[firmware->output_pipe].plane_surface;
	}

	/* The framebuffer the platform handed over. */
	error = drv_gpu_boot_framebuffer(&boot);
	if (error != 0)
		return;
	facts->boot_base = boot.physical_base;
	facts->boot_size = boot.size;
	facts->boot_width = boot.width;
	facts->boot_height = boot.height;
	facts->boot_pitch_pixels = boot.pitch;
	if (boot.pitch <= UINT32_MAX / I915_PRESENT_DIRECT_PIXEL_BYTES)
		facts->boot_pitch_bytes = boot.pitch * I915_PRESENT_DIRECT_PIXEL_BYTES;
	facts->boot_format = boot.format;
}

/*
 * Ends the hold the way a cut does, because the plane could not be given the
 * firmware's framebuffer: the worker leaves the window and the output is
 * stopped.  Says why.
 */
static void
i915_present_console_refuse(
	struct i915_display *display,
	const char *why)
{
	struct i915_device *device;
	unsigned long irq;

	device = display->device;

	/* The cut, taken by the worker's next look at the hold. */
	irq = spin_lock_irqsave(&device->irq_lock);

	display->window.hold_cut = 1;
	display->window.console_asked = 0;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	kern_logf("i915: resident display: the hold could not end in the firmware's framebuffer (%s): the output is stopped\n", why);
}

/*
 * Takes the plane off the firmware's framebuffer at the window's end: the
 * stop expects the plane on a buffer of the driver's (buffer A, which the
 * run began and ends with), so buffer A is made opaque black and the plane
 * is flipped to it, waiting for the latch.  Nothing is done while the plane
 * shows a buffer of the driver's.  A flip that cannot be made is logged and
 * the stop goes on: it turns the plane off itself.
 */
void
drv_i915_present_console_leave(
	struct i915_display *display)
{
	struct i915_device *device;
	struct i915_scanout *first;
	unsigned long irq;
	int shown;
	int error;

	device = display->device;

	/* Whether the plane shows the firmware's framebuffer; from here the operation answers that it does not. */
	irq = spin_lock_irqsave(&device->irq_lock);

	shown = display->window.console_shown;
	display->window.console_shown = 0;
	display->window.console_asked = 0;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	if (!shown)
		return;

	/* A flip armed latches first. */
	error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (error != 0) {
		kern_logf("i915: resident display: XXX a flip did not settle at the window's end; the plane stays on the firmware's framebuffer for the stop\n");
		return;
	}

	/* Buffer A, black: its old picture is the ended lease's, which nobody asked to see again. */
	first = &display->resident_buf[0];
	i915_present_black(first);
	display->window.stale_buffers &= ~1U;

	/* The flip goes to buffer A: the one the plane is on is taken to be buffer B. */
	display->resident_front = 1U;
	error = drv_i915_lcd_resident_flip(display);
	if (error == 0)
		error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (error != 0)
		kern_logf("i915: resident display: XXX the plane could not be taken off the firmware's framebuffer (%d); the stop turns it off\n", error);
}

/*
 * Clears a resident buffer that still shows an ended lease's picture when
 * the scaled frame about to be drawn into it does not cover it, so the
 * border around the frame is black as on a fresh lighting.  A frame that
 * covers the buffer replaces the picture by itself.
 */
static void
i915_present_clear_stale(
	struct i915_display *display,
	struct i915_scanout *back,
	uint32_t width,
	uint32_t height,
	uint32_t scale)
{
	unsigned bit;
	int covered;

	/* Which buffer this is. */
	bit = 2U;
	if (back == &display->resident_buf[0])
		bit = 1U;

	/* A buffer drawn by this lease already needs nothing. */
	if ((display->window.stale_buffers & bit) == 0U)
		return;

	/* The buffer is this lease's from here: the frame below replaces or clears the old picture. */
	display->window.stale_buffers &= ~bit;

	/* A frame that fills the buffer leaves nothing of the old picture. */
	covered = 0;
	if (scale != 0U &&
	    width * scale == back->width &&
	    height * scale == back->height)
		covered = 1;

	if (covered)
		return;

	/*
	 * Opaque black under the frame, visible to the display and to the
	 * GPU's copy: a desktop blended over a picture below shows black there,
	 * not the picture.
	 */
	i915_present_black(back);
	drv_i915_scanout_publish(back);
}

/*
 * Fills a panel buffer with opaque black, in the CPU's view (the caller
 * publishes it for the display).
 */
static void
i915_present_black(
	struct i915_scanout *buffer)
{
	uint32_t *row;
	uint32_t x;
	uint32_t y;

	/* Every row of the buffer. */
	for (y = 0U; y < buffer->height; y++) {
		row = buffer->cpu + (uint64_t)y * (buffer->pitch / 4U);

		/* Every pixel of the row. */
		for (x = 0U; x < buffer->width; x++)
			row[x] = I915_PRESENT_OPAQUE_BLACK;
	}
}

/*
 * Records a completed presentation's number in the adoption: adopted now
 * when its flip latched already (`latched`), when no flip is armed (the
 * frame replaced one an armed flip shows, or the vsync is off), else armed
 * with the surface the flip shows.  The caller holds the lease mutex.
 */
static void
i915_present_adopt_after(
	struct i915_display *display,
	uint64_t sequence,
	int latched)
{
	struct i915_xd_picture *pic;
	uint32_t surf;
	int armed;

	/* The flip the worker left armed, if any. */
	pic = &display->xd.pictures.screen[I915_XD_PICTURE_RESIDENT];
	armed = 0;
	surf = 0U;
	if (!I915_PRESENT_NO_VSYNC && !latched && display->resident_up && pic->flip.armed) {
		armed = 1;
		surf = pic->flip.pending;
	}

	/* An update armed without a new buffer is adopted by the frame counter. */
	if (armed && pic->flip.by_frame) {
		drv_i915_present_adopt_note_frame(&display->rd, sequence, pic->flip.frame);
		return;
	}

	/* The record. */
	drv_i915_present_adopt_note(&display->rd, sequence, armed, surf);
}

/* Tells whether the resident output's flip never latched (stuck): its waits return without a latch. */
static int
i915_present_flip_stuck(
	struct i915_display *display)
{
	/* The resident screen's flip state. */
	return display->xd.pictures.screen[I915_XD_PICTURE_RESIDENT].flip.stuck;
}

/*
 * Waits, the lease mutex held, until a number is adopted, at most
 * timeout_ns and one second: with time for a flip's own wait, the armed
 * flip's latch (which adopts the armed number); with less, steps of a
 * millisecond for the vblank to adopt it.  Returns 0, ETIMEDOUT, or EIO
 * when the flip did not latch.
 */
static int
i915_present_wait_adopted(
	struct i915_device *device,
	uint64_t target,
	uint64_t timeout_ns)
{
	struct i915_resident_display *rd;
	uint64_t left_us;
	uint64_t adopted;
	int error;

	rd = &device->display->rd;

	/* The time the call may wait, at most a second. */
	left_us = timeout_ns / 1000U;
	if (left_us > I915_PRESENT_WAIT_MAX_US)
		left_us = I915_PRESENT_WAIT_MAX_US;

	/* Until the number is adopted or the time is spent. */
	for (;;) {
		adopted = drv_i915_present_adopt_read(rd);
		if (adopted >= target)
			return 0;
		if (left_us == 0U)
			return ETIMEDOUT;

		/* Time for the flip's own wait: its latch adopts the armed number. */
		if (left_us >= I915_PRESENT_WAIT_FLIP_US) {
			error = i915_present_latch(device);
			if (error != 0)
				return error;
			if (i915_present_flip_stuck(device->display))
				return EIO;
			drv_i915_present_adopt_latched(rd);
			left_us -= I915_PRESENT_WAIT_FLIP_US;
			continue;
		}

		/* Less: a step, for the vblank to adopt it. */
		kern_usleep_range(I915_PRESENT_WAIT_STEP_US, I915_PRESENT_WAIT_STEP_US + I915_PRESENT_WAIT_STEP_US / 4U);
		if (left_us > I915_PRESENT_WAIT_STEP_US) {
			left_us -= I915_PRESENT_WAIT_STEP_US;
		} else {
			left_us = 0U;
		}
	}
}

/*
 * Waits for the flip the last presentation armed to latch, so the buffer it
 * leaves is free and the frame it shows has completed (FIFO).
 * A kernel built with I915_PRESENT_NO_VSYNC set never waits.  The caller
 * holds the lease mutex.  Returns 0, or EIO when the flip did not latch.
 */
static int
i915_present_latch(
	struct i915_device *device)
{
	uint64_t start;
	int error;

	/* No wait without the vsync, or before the panel is up. */
	if (I915_PRESENT_NO_VSYNC)
		return 0;
	if (!device->display->resident_up)
		return 0;

	/*
	 * The vblank the armed flip latches at (none armed returns at once),
	 * timed, on the resident output's screen.
	 */
	start = drv_i915_perf_now();
	error = drv_i915_xd_picture_flip_wait(&device->display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	drv_i915_perf_add(&device->perf, I915_PERF_PRESENT_FLIP, start);

	/* Reports a flip that did not latch; one a commit armed gives the overlays up. */
	if (error != 0) {
		drv_i915_overlay_latch_failed(device->display);
		return error;
	}

	/* Succeeded: no flip is pending any more. */
	device->display->overlay.armed = 0;
	return 0;
}

/*
 * Shows a frame of the second output's lease on it: the
 * lease, the connector's generation and connection, the frame's size,
 * then the latch of the head's armed flip and the frame queued to the
 * worker, which lights the head first when it is not lit.  A failure of
 * the head is told as the output's loss (ENXIO), never as the device's.
 * Returns 0 with the sequence, EINVAL, ESTALE, ENXIO, or the copy's
 * preparation's error.
 */
static int
i915_present_head(
	struct i915_device *device,
	void *session,
	void *object,
	struct gpu_display_present *request)
{
	struct i915_display *display;
	struct i915_display_head *head;
	struct i915_gem_object *storage;
	struct i915_worker_present item;
	struct i915_display_output previous;
	struct i915_hpd_output found;
	const uint8_t *pixels;
	void *resident_owner;
	unsigned long irq;
	int changed;
	int error;

	display = device->display;
	head = &display->head;
	storage = object;

	/*
	 * Without the resident output's lease the second output is not shown
	 * (its frame would light the resident output black, with no lease to
	 * end its window).
	 */
	drv_i915_present_lease_init(display);
	mutex_lock(&display->rd.mutex);

	resident_owner = display->rd.owner;

	mutex_unlock(&display->rd.mutex);

	/* Refused without it. */
	if (resident_owner == NULL)
		return ENXIO;

	/* The lease, under the head's mutex. */
	mutex_lock(&head->mutex);

	if (head->owner != session || head->lease != request->lease) {
		mutex_unlock(&head->mutex);
		return EINVAL;
	}

	/* The connector of this generation, still connected. */
	error = drv_i915_display_output_connector(display, head->connector, &found);
	if (error != 0) {
		mutex_unlock(&head->mutex);
		return ENXIO;
	}

	/* Another generation: the compositor opens the display again. */
	if (request->generation != found.generation) {
		mutex_unlock(&head->mutex);
		return ESTALE;
	}

	/* Unplugged: the output is lost. */
	if (!found.connected) {
		mutex_unlock(&head->mutex);
		return ENXIO;
	}

	/* A frame of another listed mode changes the head's mode first. */
	error = i915_present_head_mode(device, head, request, &previous, &changed);
	if (error != 0) {
		mutex_unlock(&head->mutex);
		return error;
	}

	/* The frame must fit the head's mode. */
	if (request->width > (uint32_t)head->output.mode.hdisplay ||
	    request->height > (uint32_t)head->output.mode.vdisplay) {
		mutex_unlock(&head->mutex);
		return EINVAL;
	}

	/* FIFO: the head's armed flip latches before this frame takes the buffer it leaves. */
	if (!I915_PRESENT_NO_VSYNC && head->up) {
		error = drv_i915_xd_picture_flip_wait(&display->xd.pictures, I915_XD_PICTURE_HEAD);
		if (error != 0) {
			mutex_unlock(&head->mutex);
			return ENXIO;
		}
	}

	/* The shared route copies the blob by the GPU; the copied route by the CPU. */
	if ((request->flags & GPU_DISPLAY_PRESENT_BLOB) != 0U) {
		error = i915_present_shared(device, session, object, request, 1, NULL);
	} else {
		pixels = (const uint8_t *)kern_pmem_to_kernel(storage->run.paddr) + request->offset;
		kern_memset(&item, 0, sizeof(item));
		item.pixels = pixels;
		item.width = request->width;
		item.height = request->height;
		item.stride = request->stride;
		item.bgra = request->format == GPU_PIXEL_BGRA8888;
		item.head = 1;
		error = drv_i915_worker_sync_display(device, I915_WORKER_SYNC_PRESENT, &item);
	}

	/* A head that could not be lit, copied or flipped is the output's loss, not the device's. */
	if (error == EIO || error == ETIMEDOUT)
		error = ENXIO;

	/* A head that did not light in the new mode goes back to the one it had. */
	if (error != 0 && changed && !head->up) {
		irq = spin_lock_irqsave(&device->irq_lock);

		head->output = previous;

		spin_unlock_irqrestore(&device->irq_lock, irq);
	}

	/* A completed presentation: the sequence advances; the first frame is named. */
	if (error == 0) {
		head->sequence++;
		head->present_tick = clock_ticks();
		request->sequence = head->sequence;
		if (head->sequence == 1U)
			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: display head: first frame %ux%u shown (connector %u)\n", request->width, request->height, head->connector);
	}

	mutex_unlock(&head->mutex);

	/* Reports a failed presentation. */
	if (error != 0)
		return error;

	/* Succeeded: the frame is on the second output. */
	return 0;
}

/*
 * Gives the head the mode a present asks for.  The head keeps its mode when
 * the frame has its size and rate (or names no rate), or when its connector
 * has no list of modes.  Otherwise the listed mode of the size and rate is
 * planned, a lit or kept head is stopped, and the head's output takes the
 * new mode: previous is the output left and changed nonzero.  The caller
 * holds the head's mutex.  0, EINVAL for a mode that is not listed, ENOMEM,
 * or ENXIO when the head could not be stopped.
 */
static int
i915_present_head_mode(
	struct i915_device *device,
	struct i915_display_head *head,
	const struct gpu_display_present *request,
	struct i915_display_output *previous,
	int *changed)
{
	struct i915_display *display;
	struct i915_display_output next;
	struct i915_worker_present item;
	struct gpu_mode_list *list;
	unsigned long irq;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	uint32_t index;
	int same;
	int error;

	display = device->display;
	*changed = 0;

	/* The present mode's size and rate keep the head as it is. */
	error = drv_i915_head_mode(display, head->connector, &width, &height, &refresh);
	if (error == 0) {
		same = i915_present_same_mode(width, height, refresh, request);
		if (same)
			return 0;
	}

	/* A connector without a list keeps its one mode (a few kilobytes, not on the stack). */
	list = kern_calloc(1U, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	error = drv_i915_output_modes(display, head->connector, list);
	if (error != 0) {
		kern_free(list);
		return 0;
	}

	/* The listed mode, its link and PLL planned before anything is stopped. */
	error = gpu_modes_find(list, request->width, request->height, request->refresh_millihz, &index);
	if (error == 0)
		error = drv_i915_output_retimed(display, &head->output, &list->modes[index], &next);
	kern_free(list);
	if (error != 0)
		return EINVAL;

	/*
	 * A lit or kept head goes dark and gives its buffers back (the resident
	 * output stays lit).  The worker is asked even when nothing is lit: it
	 * relights a kept head at a window's start, which must not be under way
	 * when the output changes.
	 */
	kern_memset(&item, 0, sizeof(item));
	item.head = 1;
	error = drv_i915_worker_sync_display(device, I915_WORKER_SYNC_RELEASE, &item);
	if (error != 0 || head->broken || head->up || head->dormant)
		return ENXIO;

	/* The head's output in the new mode, which the next frame lights. */
	*previous = head->output;
	irq = spin_lock_irqsave(&device->irq_lock);

	head->output = next;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: display head: connector %u is re-timed to %ux%u, %d kHz\n",
	    head->connector,
	    (unsigned)next.mode.hdisplay,
	    (unsigned)next.mode.vdisplay,
	    next.mode.clock_khz);

	/* Succeeded: the head is in the new mode. */
	*changed = 1;
	return 0;
}

/* Tells whether a present's frame is of an output's mode: its size, and its rate or none named. */
static int
i915_present_same_mode(
	uint32_t width,
	uint32_t height,
	uint32_t refresh,
	const struct gpu_display_present *request)
{
	int same;

	/* The size. */
	if (request->width != width || request->height != height)
		return 0;

	/* The rate, when the present names one. */
	if (request->refresh_millihz == 0U)
		return 1;
	same = gpu_display_timing_same_rate(refresh, request->refresh_millihz);

	/* Succeeded: whether the rates are one. */
	return same;
}

/*
 * Gives an external resident output the mode a present asks for.  The
 * output keeps its mode when the frame has its size and rate (or names no
 * rate), or when it has no list of modes.  Otherwise the listed mode of the
 * size and rate is planned, the output is stopped (a hold of the last
 * picture included) and takes the new mode, which the frame lights; the
 * window gives the mode before back when it does not come up.  The caller
 * holds the lease mutex.  0, EINVAL for a mode that is not listed, ENOMEM,
 * EBUSY when the output did not stop, ENXIO for a lease whose output failed,
 * EIO once the display failed, or the release's error.
 */
static int
i915_present_retime_locked(
	struct i915_device *device,
	const struct gpu_display_present *request)
{
	struct i915_display *display;
	struct i915_resident_display *rd;
	const struct i915_display_output *output;
	struct i915_display_output next;
	struct gpu_mode_list *list;
	unsigned long irq;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	uint32_t index;
	int holding;
	int same;
	int error;

	display = device->display;
	rd = &display->rd;
	output = &display->output;

	/* Only an external display on a connector of the hotplug path has other modes. */
	if (output->none || !output->has_connector)
		return 0;
	if (output->kind != I915_OUTPUT_KIND_HDMI && output->kind != I915_OUTPUT_KIND_DP_EXT)
		return 0;

	/* The present mode's size and rate keep the output as it is. */
	error = drv_i915_display_panel(display, &width, &height, &refresh);
	if (error == 0) {
		same = i915_present_same_mode(width, height, refresh, request);
		if (same)
			return 0;
	}

	/* An output without a list keeps its one mode (a few kilobytes, not on the stack). */
	list = kern_calloc(1U, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	error = drv_i915_output_modes(display, output->connector, list);
	if (error != 0) {
		kern_free(list);
		return 0;
	}

	/* The listed mode, its link and PLL planned before anything is stopped. */
	error = gpu_modes_find(list, request->width, request->height, request->refresh_millihz, &index);
	if (error == 0)
		error = drv_i915_output_retimed(display, output, &list->modes[index], &next);
	kern_free(list);
	if (error != 0)
		return EINVAL;

	/* A lease whose output failed keeps the mode: the next claim lights it. */
	error = i915_present_output_failed(device);
	if (error != 0)
		return error;

	/* The lease's overlay picture leaves the planes before the output holds its last picture. */
	if (rd->active)
		drv_i915_overlay_lease_end(device);

	/*
	 * The lit output takes the hold of a release, unless one is on already,
	 * and the cut below ends it.  The order stays: the release returns once
	 * the worker holds, so the cut sees the hold.
	 */
	irq = spin_lock_irqsave(&device->irq_lock);

	holding = display->window.holding;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	error = 0;
	if (!holding)
		error = drv_i915_present_release(device);
	rd->active = 0;
	if (error != 0)
		return error;

	/* The output stops; the lease mutex keeps the window's end from taking the output back. */
	error = drv_i915_present_cut(device);
	if (error != 0)
		return EBUSY;

	/* The stop, or an unplug it took, may have failed the output. */
	error = i915_present_output_failed(device);
	if (error != 0)
		return error;

	/* The output in the new mode; the one before it stays to come back until a frame shows. */
	irq = spin_lock_irqsave(&device->irq_lock);

	if (!display->retimed)
		display->retime_from = display->output;
	display->retimed = 1;
	display->output = next;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: connector %u is re-timed to %ux%u, %d kHz\n",
	    next.connector,
	    (unsigned)next.mode.hdisplay,
	    (unsigned)next.mode.vdisplay,
	    next.mode.clock_khz);

	/* Succeeded: the next frame lights the new mode. */
	return 0;
}

/* Tells whether the resident output can be lit for the lease: 0, ENXIO or EIO. */
static int
i915_present_output_failed(
	struct i915_device *device)
{
	struct i915_display *display;
	unsigned long irq;
	int lease_failed;
	int display_failed;

	display = device->display;

	/* The worker's marks, under the lock it writes them with. */
	irq = spin_lock_irqsave(&device->irq_lock);

	lease_failed = display->window.lease_failed;
	display_failed = display->window.display_failed;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* A moved output or a new mode of this lease failed. */
	if (lease_failed)
		return ENXIO;

	/* The firmware's output did not come up. */
	if (display_failed)
		return EIO;

	/* Succeeded: the output may be lit. */
	return 0;
}

/*
 * Reports the completed sequence of the second output's lease (the display
 * wait operation on it): the head's newest flip latches first.
 * Returns 0, EINVAL, EAGAIN before the first presentation, or ENXIO when
 * the flip did not latch.
 */
static int
i915_present_head_wait(
	struct i915_device *device,
	void *session,
	struct gpu_display_wait *request)
{
	struct i915_display *display;
	struct i915_display_head *head;
	struct i915_hpd_output found;
	int error;

	display = device->display;
	head = &display->head;

	/* The lease, under the head's mutex: only a sequence it presented. */
	mutex_lock(&head->mutex);

	if (head->owner != session ||
	    head->lease != request->lease ||
	    request->sequence > head->sequence) {
		mutex_unlock(&head->mutex);
		return EINVAL;
	}

	/* Nothing has been presented yet. */
	if (head->sequence == 0U) {
		mutex_unlock(&head->mutex);
		return EAGAIN;
	}

	/* The newest flip latches; a head that stopped meanwhile has nothing armed. */
	if (!I915_PRESENT_NO_VSYNC && head->up) {
		error = drv_i915_xd_picture_flip_wait(&display->xd.pictures, I915_XD_PICTURE_HEAD);
		if (error != 0) {
			mutex_unlock(&head->mutex);
			return ENXIO;
		}
	}

	/* The newest sequence, the tick it completed at, and the connector's generation. */
	request->completed_sequence = head->sequence;
	request->present_time_ns = kern_ticks_to_ns(head->present_tick);
	request->generation = head->generation;
	error = drv_i915_display_output_connector(display, head->connector, &found);
	if (error == 0)
		request->generation = found.generation;

	mutex_unlock(&head->mutex);

	/* Succeeded: the sequence has completed. */
	return 0;
}

/*
 * Tells whether the resident run is to be tried again at once: an external
 * DP link that did not train (EAGAIN), a window left after a
 * clean run so that the resident output is lit again for two pipes,
 * or a run for two pipes that failed before the display was
 * handed anything, which is tried for one pipe with the second output
 * latched limited.  A run for two pipes that failed after it was lit but
 * gave everything back is not tried again (no lease may be waiting);
 * spared says that the display is not to be failed for it.  Runs on
 * the worker.
 */
static int
i915_present_window_retry(
	struct i915_display *display,
	int error,
	int *spared)
{
	unsigned i;
	int retained;
	int buffers_free;

	/* A lower DP link is tried. */
	if (error == EAGAIN)
		return 1;

	/* The window was left after a clean run to light the resident output again for two pipes. */
	if (display->window.relight) {
		display->window.relight = 0;
		if (error == 0) {
			kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: lit again for two pipes, for the second output's first frame\n");
			return 1;
		}
	}

	/* A run for one pipe, or one that came up, is not tried again. */
	if (error == 0 || display->window.run_pipes == 0U)
		return 0;

	/* A run that holds something the display may read is not tried again, nor spared. */
	retained = drv_i915_resident_retained(display);
	if (!retained)
		retained = drv_i915_xd_picture_retained(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (retained)
		return 0;

	/* Its buffers must be given back, or kept pinned for the next lighting. */
	buffers_free = 1;
	for (i = 0U; i < 2U; i++) {
		if (display->resident_buf[i].state != I915_SCANOUT_NONE &&
		    display->resident_buf[i].state != I915_SCANOUT_PINNED)
			buffers_free = 0;
	}

	/* Buffers the display may still read: not tried again, nor spared. */
	if (!buffers_free)
		return 0;

	/* The second output is the limit from here; the display is not failed for it. */
	drv_i915_head_limit(display, "the resident output could not be lit beside it");
	display->window.run_pipes = 0U;
	*spared = 1;

	/* A run that was lit ended its window for its own reasons: the next presentation lights it again. */
	if (display->resident_run_rep.display_acquired)
		return 0;

	/* Succeeded: the run never reached the display, and is tried again at once for one pipe. */
	return 1;
}

/* Takes the mark of an unplugged output after a run: 1 when it was set, and it is cleared. */
static int
i915_present_unplug_take(
	struct i915_display *display)
{
	struct i915_device *device;
	unsigned long irq;
	int unplugged;

	/* The device, whose IRQ lock guards the mark. */
	device = display->device;

	/* The mark, read and cleared under the lock the hotplug path sets it under. */
	irq = spin_lock_irqsave(&device->irq_lock);

	unplugged = display->window.unplugged;
	display->window.unplugged = 0;

	spin_unlock_irqrestore(&device->irq_lock, irq);

	/* Succeeded: whether the run's output was unplugged. */
	return unplugged;
}

/* Initializes the cursor plane's mutex once. */
static void
i915_cursor_init(
	struct i915_display *display)
{
	struct i915_display_cursor *cursor;

	cursor = &display->cursor;
	if (cursor->inited)
		return;

	(void)mutex_init(&cursor->mutex, LOCK_RANK_DEVICE, "i915-cursor");
	cursor->inited = 1;
}

/* Verifies that the session owns the active lease and the output is connected at the given generation. */
static int
i915_cursor_check(
	struct i915_display *display,
	void *session,
	uint64_t lease,
	uint64_t generation)
{
	struct i915_display_cursor *cursor;
	uint32_t display_id;
	uint64_t current_gen;
	int connected;

	cursor = &display->cursor;
	if (cursor->lease_owner != session || cursor->lease != lease)
		return EBUSY;

	(void)drv_i915_display_resident_identity(display, &display_id, &current_gen, &connected);
	if (generation != current_gen)
		return ESTALE;
	if (!connected)
		return ENXIO;

	return 0;
}

/* Allocates and pins the two 64x64 ARGB8888 cursor buffers in the GGTT display window. */
static int
i915_cursor_ensure_buffers(
	struct i915_device *device,
	struct i915_display_cursor *cursor)
{
	unsigned index;
	int error;

	if (cursor->buf_ready)
		return 0;

	/* Creates and pins both cursor buffers; unwinds on failure. */
	for (index = 0U; index < 2U; index++) {
		error = drv_i915_scanout_create(&device->gt.mem,
						GPU_DISPLAY_CURSOR_MAX,
						GPU_DISPLAY_CURSOR_MAX,
						I915_FOURCC_XRGB8888,
						I915_MOD_LINEAR,
						&cursor->buf[index]);
		if (error != 0)
			goto fail;

		error = drv_i915_scanout_pin(&cursor->buf[index], "cursor");
		if (error != 0)
			goto fail;
	}

	cursor->buf_ready = 1;
	return 0;

fail:
	for (index = 0U; index < 2U; index++) {
		if (cursor->buf[index].state == I915_SCANOUT_PINNED)
			(void)drv_i915_scanout_unpin(&cursor->buf[index]);
		if (cursor->buf[index].state != I915_SCANOUT_NONE)
			(void)drv_i915_scanout_destroy(&cursor->buf[index]);
	}
	return ENOMEM;
}

/* Programs CUR_WM, CUR_BUF_CFG, CUR_CTL, CUR_POS and CUR_BASE (arming write) for the lit pipe. */
static void
i915_cursor_hw_write(
	struct i915_display *display,
	int show)
{
	struct i915_display_cursor *cursor;
	struct i915_xd_io *io;
	unsigned pipe;
	uint32_t pos;
	uint32_t x_mag;
	uint32_t y_mag;
	int dc_ok;

	cursor = &display->cursor;
	if (!cursor->pipe_up)
		return;

	pipe = cursor->pipe;
	io = &display->xd.io;

	/* Hides the cursor when its 64x64 box lies completely outside the active mode. */
	if (show) {
		if (cursor->x + (int32_t)GPU_DISPLAY_CURSOR_MAX <= 0 ||
		    cursor->y + (int32_t)GPU_DISPLAY_CURSOR_MAX <= 0 ||
		    cursor->x >= (int32_t)cursor->pipe_width ||
		    cursor->y >= (int32_t)cursor->pipe_height)
			show = 0;
	}

	/*
	 * Keeps the display out of DC states until the vblank latches
	 * CUR_BASE.  A display that cannot be kept out is not written: the
	 * cursor's state stays in the driver, and the next update writes it.
	 */
	dc_ok = (drv_i915_display_power_get(&display->power, I915_XD_POWERS_DC_OFF) == 0);
	if (!dc_ok)
		return;

	if (show) {
		/* Writes cursor watermarks and DDB allocation once per pipe-up. */
		if (!cursor->wm_written && display->xd.choice.platform != NULL) {
			drv_i915_xd_wm_write_cursor(io,
						    display->xd.choice.platform,
						    pipe,
						    cursor->wm_levels,
						    &cursor->wm,
						    0,
						    &cursor->ddb);
			cursor->wm_written = 1;
		}

		/* Encodes cursor position in sign-magnitude form. */
		pos = 0U;
		if (cursor->x < 0) {
			x_mag = (uint32_t)(-cursor->x);
			pos |= I915_XD_CUR_POS_X_SIGN | (x_mag & I915_XD_CUR_POS_COORD_MASK);
		} else {
			pos |= (uint32_t)cursor->x & I915_XD_CUR_POS_COORD_MASK;
		}
		if (cursor->y < 0) {
			y_mag = (uint32_t)(-cursor->y);
			pos |= I915_XD_CUR_POS_Y_SIGN | ((y_mag & I915_XD_CUR_POS_COORD_MASK) << I915_XD_CUR_POS_Y_SHIFT);
		} else {
			pos |= ((uint32_t)cursor->y & I915_XD_CUR_POS_COORD_MASK) << I915_XD_CUR_POS_Y_SHIFT;
		}

		/* Writes control and position, then CUR_BASE to arm the double-buffered update. */
		drv_i915_xd_io_write(io, I915_XD_CUR_FBC_CTL(pipe), 0U);
		drv_i915_xd_io_write(io, I915_XD_CUR_CTL(pipe), I915_XD_CUR_CTL_MODE_64_ARGB);
		drv_i915_xd_io_write(io, I915_XD_CUR_POS(pipe), pos);
		drv_i915_xd_io_write(io, I915_XD_CUR_BASE(pipe), (uint32_t)cursor->buf[cursor->front].surf);
		(void)drv_i915_xd_io_posting_read(io, I915_XD_CUR_BASE(pipe));
	} else {
		/* Disables the cursor plane; CUR_BASE=0 arms the disable. */
		drv_i915_xd_io_write(io, I915_XD_CUR_CTL(pipe), 0U);
		drv_i915_xd_io_write(io, I915_XD_CUR_BASE(pipe), 0U);
		(void)drv_i915_xd_io_posting_read(io, I915_XD_CUR_BASE(pipe));
	}

	/* The DC states may come back once the update latched. */
	drv_i915_display_power_put_later(&display->power, I915_XD_POWERS_DC_OFF, I915_DISPLAY_POWER_LATER_MS);
}

/* Records the lit pipe's cursor DDB and watermarks and arms a pending cursor. */
static void
i915_cursor_pipe_up(
	struct i915_display *display)
{
	struct i915_display_cursor *cursor;
	struct i915_xd_picture *pic;
	struct i915_xd_wm_pipe wm_pipe;
	struct i915_xd_wm_surface wm_surf;
	unsigned index;

	cursor = &display->cursor;
	pic = &display->xd.pictures.screen[I915_XD_PICTURE_RESIDENT];

	i915_cursor_init(display);
	mutex_lock(&cursor->mutex);

	cursor->pipe_up = 1;
	cursor->pipe = pic->config.pipe;
	cursor->pipe_width = pic->config.fb_width;
	cursor->pipe_height = pic->config.fb_height;
	cursor->ddb = pic->plan.cursor_ddb;
	cursor->wm_levels = pic->plan.wm_levels;
	cursor->wm_written = 0;

	/* Computes watermarks for a 64x64 linear 4-bpp cursor fitted to cursor_ddb. */
	if (display->xd.choice.platform != NULL) {
		kern_memset(&wm_pipe, 0, sizeof(wm_pipe));
		wm_pipe.levels = pic->config.wm_levels;
		for (index = 0U; index < 8U; index++)
			wm_pipe.latency_us[index] = pic->config.wm_latency[index];
		wm_pipe.ipc = pic->config.wm_ipc;
		wm_pipe.sagv_block_us = pic->config.sagv_block_us;
		wm_pipe.pixel_rate_khz = pic->plan.pixel_khz;
		wm_pipe.htotal = (uint32_t)pic->plan.mode.htotal;

		kern_memset(&wm_surf, 0, sizeof(wm_surf));
		wm_surf.width = GPU_DISPLAY_CURSOR_MAX;
		wm_surf.cpp = 4U;
		wm_surf.layout = I915_XD_WM_LINEAR;
		wm_surf.pixel_rate_khz = pic->plan.pixel_khz;

		drv_i915_xd_wm_plane(display->xd.choice.platform, &wm_pipe, &wm_surf, &cursor->wm);
		drv_i915_xd_wm_cursor_fit(&cursor->wm, cursor->wm_levels, &cursor->ddb);
	}

	/* Allocates and pins the two 64x64 cursor buffers on the worker thread. */
	if (i915_cursor_ensure_buffers(display->device, cursor) == 0 && cursor->staging_valid) {
		kern_memcpy(cursor->buf[cursor->front].cpu, cursor->staging, cursor->buf[cursor->front].size);
		drv_i915_scanout_publish(&cursor->buf[cursor->front]);
		cursor->staging_valid = 0;
	}

	/* Shows the cursor immediately if it was already set before the first frame. */
	if (cursor->shown && cursor->has_image && cursor->buf_ready)
		i915_cursor_hw_write(display, 1);

	mutex_unlock(&cursor->mutex);
}

/* Hides the hardware cursor before the pipe stops. */
static void
i915_cursor_pipe_down(
	struct i915_display *display)
{
	struct i915_display_cursor *cursor;

	cursor = &display->cursor;
	if (!cursor->inited)
		return;

	mutex_lock(&cursor->mutex);

	if (cursor->pipe_up) {
		i915_cursor_hw_write(display, 0);
		cursor->pipe_up = 0;
		cursor->wm_written = 0;
	}

	mutex_unlock(&cursor->mutex);
}

/* Clears cursor lease ownership and hides the hardware cursor on release or close. */
static void
i915_cursor_release(
	struct i915_display *display)
{
	struct i915_display_cursor *cursor;

	if (display == NULL)
		return;

	cursor = &display->cursor;
	if (!cursor->inited)
		return;

	mutex_lock(&cursor->mutex);

	cursor->lease_owner = NULL;
	cursor->lease = 0U;
	cursor->has_image = 0;
	cursor->shown = 0;
	if (cursor->pipe_up)
		i915_cursor_hw_write(display, 0);

	mutex_unlock(&cursor->mutex);
}

/*
 * Finds the slot that binds a frame's pages at a pitch and byte order, or
 * binds them into a free slot or the one the plane used longest ago and
 * does not show (its binding given back first), taking a share reference
 * on the frame's object.  A window without room gives every slot the
 * plane does not show back and is tried once more.  Returns 0 with the
 * slot, ENOSPC when no slot or no room is left, or the binding's error.
 */
static int
i915_present_direct_bind(
	struct i915_display *display,
	struct i915_gem_object *source,
	unsigned first_page,
	unsigned pages,
	uint32_t stride,
	int rgbx,
	struct i915_present_direct_slot **bound)
{
	struct i915_present_direct_slot *slot;
	struct i915_device *device;
	struct i915_gt_mem *gm;
	uint64_t physical;
	uint64_t surf;
	unsigned ggtt_page;
	unsigned index;
	int error;

	*bound = NULL;
	device = display->device;
	gm = &device->gt.mem;

	/* The same pages of the same object, read the same way, are bound already. */
	for (index = 0U; index < I915_PRESENT_DIRECT_SLOTS; index++) {
		slot = &display->direct.slot[index];
		if (slot->source == source &&
		    slot->first_page == first_page &&
		    slot->pages == pages &&
		    slot->stride == stride &&
		    slot->rgbx == rgbx) {
			*bound = slot;
			return 0;
		}
	}

	/* A slot for the frame: a free one, or the oldest the plane does not show, given back. */
	slot = i915_present_direct_victim(display);
	if (slot == NULL)
		return ENOSPC;
	if (slot->source != NULL)
		i915_present_direct_release(display, slot);

	/* The frame's pages, aligned and guarded in the display window. */
	physical = (uint64_t)source->run.paddr + (uint64_t)first_page * I915_PRESENT_DIRECT_PAGE_BYTES;
	error = drv_i915_gt_display_bind_run(gm, physical, pages, I915_PRESENT_DIRECT_ALIGN_PAGES, I915_PRESENT_DIRECT_GUARD_PAGES, &ggtt_page);

	/* A window without room is emptied of every frame the plane does not show, and tried once more. */
	if (error == ENOSPC) {
		i915_present_direct_release_unshown(display, 0);
		error = drv_i915_gt_display_bind_run(gm, physical, pages, I915_PRESENT_DIRECT_ALIGN_PAGES, I915_PRESENT_DIRECT_GUARD_PAGES, &ggtt_page);
	}

	/* Reports pages the window cannot hold. */
	if (error != 0)
		return error;

	/* The plane's surface register holds a 32-bit GGTT address. */
	surf = (uint64_t)ggtt_page * I915_PRESENT_DIRECT_PAGE_BYTES;
	if ((surf >> 32) != 0U) {
		drv_i915_gt_display_unbind_run(gm, ggtt_page, pages, I915_PRESENT_DIRECT_GUARD_PAGES);
		return ERANGE;
	}

	/* The slot's reference keeps the backing alive while the plane may read it. */
	mutex_lock(&device->mutex);

	source->share_refs++;

	mutex_unlock(&device->mutex);

	/* Succeeded: the slot binds the frame. */
	slot->source = source;
	slot->first_page = first_page;
	slot->pages = pages;
	slot->ggtt_page = ggtt_page;
	slot->stride = stride;
	slot->rgbx = rgbx;
	slot->surf = (uint32_t)surf;
	slot->used = display->direct.flips;
	*bound = slot;
	return 0;
}

/*
 * Finds or binds the slot of a shared frame the plane can scan out where
 * it lies (counted among the frames seen), or says why the frame is
 * copied: the presenting thread's reason, a flip still armed (idle zero),
 * the direct scanout check, or no room in the display window.  With no
 * flip armed, the frame the last flip left is no longer read.  *taken is
 * the slot, or NULL with request->reason set.
 */
static void
i915_present_direct_take(
	struct i915_display *display,
	struct i915_present_direct_request *request,
	int idle,
	struct i915_present_direct_slot **taken)
{
	struct i915_present_direct *direct;
	struct i915_present_direct_slot *slot;
	struct i915_scanout *first;
	const char *reason;
	unsigned first_page;
	unsigned pages;
	int rgbx;
	int error;

	*taken = NULL;
	direct = &display->direct;
	direct->frames++;

	/* The presenting thread found a reason already. */
	if (request->reason != NULL)
		return;

	/* A flip still armed may latch a slot's surface any time: nothing is bound or given back. */
	if (!idle) {
		request->reason = "flip-pending";
		return;
	}

	/* No flip is armed: the frame the last flip left is no longer read. */
	direct->leaving_surf = 0U;

	/* The plane's extent is the panel buffers' (the output's mode). */
	first = &display->resident_buf[0];
	reason = drv_i915_present_direct_check(&request->frame, first->width, first->height, &first_page, &pages, &rgbx);
	if (reason != NULL) {
		request->reason = reason;
		return;
	}

	/* The frame's pages in the display window. */
	error = i915_present_direct_bind(display, request->source, first_page, pages, request->frame.stride, rgbx, &slot);
	if (error != 0) {
		request->reason = "ggtt";
		return;
	}

	/* Succeeded: the frame's slot. */
	*taken = slot;
}

/*
 * Chooses the slot a new frame is bound into: a free one, else the one
 * used longest ago that the plane neither shows nor may still read (the
 * frame an unlatched flip left).  Returns NULL when no slot is free to
 * give up.
 */
static struct i915_present_direct_slot *
i915_present_direct_victim(
	struct i915_display *display)
{
	struct i915_present_direct_slot *slot;
	struct i915_present_direct_slot *oldest;
	unsigned index;

	/* A free slot. */
	for (index = 0U; index < I915_PRESENT_DIRECT_SLOTS; index++) {
		slot = &display->direct.slot[index];
		if (slot->source == NULL)
			return slot;
	}

	/* The oldest slot the plane neither shows nor may still read. */
	oldest = NULL;
	for (index = 0U; index < I915_PRESENT_DIRECT_SLOTS; index++) {
		slot = &display->direct.slot[index];
		if (slot->surf == display->direct.shown_surf || slot->surf == display->direct.leaving_surf)
			continue;
		if (oldest == NULL || slot->used < oldest->used)
			oldest = slot;
	}

	/* Succeeded: the slot, or NULL. */
	return oldest;
}

/* Gives a slot's binding and its share reference back; the slot is free after it. */
static void
i915_present_direct_release(
	struct i915_display *display,
	struct i915_present_direct_slot *slot)
{
	struct i915_device *device;

	/* A free slot holds nothing. */
	if (slot->source == NULL)
		return;

	/* The pages back to scratch, and the window's room back. */
	device = display->device;
	drv_i915_gt_display_unbind_run(&device->gt.mem, slot->ggtt_page, slot->pages, I915_PRESENT_DIRECT_GUARD_PAGES);

	/* The reference back; the last one frees a backing its session destroyed. */
	mutex_lock(&device->mutex);

	drv_i915_gem_share_put(&device->gem, slot->source);

	mutex_unlock(&device->mutex);

	/* Succeeded: the slot is free. */
	kern_memset(slot, 0, sizeof(*slot));
}

/*
 * Gives back every slot the plane neither shows nor may still read.  Those
 * keep their binding and their reference; at the window's end (ending
 * nonzero) that is logged, since the plane should show a buffer of the
 * driver's by then.
 */
static void
i915_present_direct_release_unshown(
	struct i915_display *display,
	int ending)
{
	struct i915_present_direct_slot *slot;
	unsigned index;

	/* Each bound slot not shown. */
	for (index = 0U; index < I915_PRESENT_DIRECT_SLOTS; index++) {
		slot = &display->direct.slot[index];
		if (slot->source == NULL)
			continue;
		if (slot->surf == display->direct.shown_surf || slot->surf == display->direct.leaving_surf) {
			if (ending)
				kern_logf("i915: resident display: XXX the presented frame at 0x%08x is still on the plane; it stays bound\n", slot->surf);
			continue;
		}
		i915_present_direct_release(display, slot);
	}
}

/* Returns the slot whose frame the plane shows, or NULL when it shows a buffer of the driver's. */
static struct i915_present_direct_slot *
i915_present_direct_shown_slot(
	struct i915_display *display)
{
	unsigned index;

	/* A buffer of the driver's is shown. */
	if (display->direct.shown_surf == 0U)
		return NULL;

	/* The bound slot of the shown surface. */
	for (index = 0U; index < I915_PRESENT_DIRECT_SLOTS; index++) {
		if (display->direct.slot[index].source != NULL && display->direct.slot[index].surf == display->direct.shown_surf)
			return &display->direct.slot[index];
	}

	/* Succeeded: no bound slot has the surface. */
	return NULL;
}

/*
 * Copies the frame a slot binds into the panel's first buffer, in the
 * buffer's B, G, R, X order, and flips the plane to it, waiting for the
 * latch.  The CPU reads the frame after dropping any line of it its
 * caches hold (the GPU wrote it to memory).  Returns 0, or EIO when the
 * plane did not take the buffer.
 */
static int
i915_present_direct_keep_picture(
	struct i915_display *display,
	const struct i915_present_direct_slot *slot)
{
	struct i915_scanout *first;
	const uint8_t *frame;
	const uint32_t *src;
	uint32_t *row;
	uint32_t pixel;
	uint32_t x;
	uint32_t y;
	int error;

	/* The frame where the CPU reads it, and the buffer it goes into. */
	first = &display->resident_buf[0];
	frame = (const uint8_t *)slot->source->address + (uint64_t)slot->first_page * I915_PRESENT_DIRECT_PAGE_BYTES;
	drv_i915_gt_clflush(frame, (size_t)slot->pages * I915_PRESENT_DIRECT_PAGE_BYTES);

	/* Copies every row the plane shows, swapping R and B of an R, G, B, X frame. */
	for (y = 0U; y < first->height; y++) {
		src = (const uint32_t *)(const void *)(frame + (uint64_t)y * slot->stride);
		row = first->cpu + (uint64_t)y * (first->pitch / 4U);

		/* Copies every pixel of the row. */
		for (x = 0U; x < first->width; x++) {
			pixel = src[x];
			if (slot->rgbx)
				pixel = ((pixel & 0xffU) << 16) | (pixel & 0xff00U) | ((pixel >> 16) & 0xffU);
			row[x] = pixel & 0x00ffffffU;
		}
	}

	/* The flip goes to the first buffer: both are free while the plane shows the frame. */
	display->resident_front = 1U;
	display->window.stale_buffers &= ~1U;

	/* Publishes the buffer and flips to it. */
	error = drv_i915_lcd_resident_flip(display);
	if (error != 0)
		return error;

	/* Waits until the plane shows it. */
	error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (error != 0)
		return error;

	/* Succeeded: the plane shows the last picture from a buffer of the driver's. */
	return 0;
}

/*
 * Logs, once each in the boot, the plane's byte order changed from the
 * driver's B, G, R, X (for a frame scanned out in the other order) and
 * given back to it, from the control word a flip wrote.
 */
static void
i915_present_direct_log_order(
	struct i915_display *display,
	uint32_t plane_ctl)
{
	struct i915_present_direct *direct;
	int rgbx;

	direct = &display->direct;

	/* A flip that wrote no control word changed nothing. */
	if (plane_ctl == 0U)
		return;

	/* The order the control word names, unchanged says nothing new. */
	rgbx = 0;
	if ((plane_ctl & I915_XD_PLANE_CTL_ORDER_RGBX) != 0U)
		rgbx = 1;
	if (rgbx == direct->ctl_rgbx)
		return;
	direct->ctl_rgbx = rgbx;

	/* Given back to the driver's order. */
	if (!rgbx) {
		if (direct->order_restored_logged)
			return;
		direct->order_restored_logged = 1;
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: PLANE_CTL 0x%08x: the plane's byte order is B, G, R, X again (logged once)\n", plane_ctl);
		return;
	}

	/* Succeeded: changed from it. */
	if (direct->order_changed_logged)
		return;
	direct->order_changed_logged = 1;
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: PLANE_CTL 0x%08x: the plane reads the presented frame as R, G, B, X (logged once)\n", plane_ctl);
}
