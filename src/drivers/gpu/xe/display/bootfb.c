/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot framebuffer display of an xe node.
 *
 * The firmware lit the panel, and its plane keeps scanning out the
 * framebuffer the loader handed over.  On these integrated GPUs that
 * framebuffer lies in the stolen memory, which the CPU reaches through
 * BAR 2, and the start of the device kept the plane's GGTT range and the
 * stolen pages it names (ggtt.c).  This file gives the node one display on
 * that framebuffer, so the desktop can be shown before the driver drives
 * the display engine itself.
 *
 * The display answers as i915's boot framebuffer display does: one
 * output, connected, FIFO presentation of shared (BLOB) or copied frames,
 * one plane, BGRA or RGBA, one lease at a time, and one mode: the
 * firmware's extent at 60 Hz, with refresh boundaries from a virtual
 * clock.  A presentation is synchronous: the CPU reads the frame from the
 * session's memory, which is one physically contiguous run in the direct
 * map, and writes its rows into the framebuffer through a write-combining
 * view, swapping red and blue when the framebuffer's order is not the
 * frame's; a shared frame whose export recorded a Tile4 image is gathered
 * from its tiles.  Memory the GPU writes without snooping the CPU's caches has
 * its lines dropped first, so the CPU reads what the GPU wrote.  A frame
 * larger than the framebuffer is clipped to its top-left; a smaller one
 * leaves the rest as the claim cleared it.  The GPU takes no part, so a
 * failed GPU does not stop the picture.
 *
 * While a lease is held the kernel's text console does not draw (it would
 * draw over the frames).  When the lease ends, also when its holder exits
 * or crashes, the plane shows the firmware's framebuffer again, and the
 * console draws on it at once when no frame was presented.  After a frame
 * the console stays off the screen until no lease is left in the system and
 * the core asks the display (console_surface) whether the plane shows the
 * firmware's framebuffer; it does when no lease holds the display and the
 * live plane registers are the firmware's.
 *
 * Where the display is driven natively, the external ports the VBT names
 * are further displays (outputs.c), from display 2 on, each with a lease
 * of its own.  The operations here answer for the panel and hand a
 * request for an external display, or one naming an external display's
 * lease, to the outputs.  Every lease value of the device, the panel's
 * and the outputs', comes from one counter, so a value names one display.
 * The device's display event sequence is the outputs' (1 without them).
 */

#include "bootfb.h"
#include "native.h"
#include "backlight.h"
#include "outputs.h"
#include "overlay.h"
#include "../image-layout.h"
#include "../session.h"
#include <kern/kcrt.h>

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <drivers/gpu/gpu-scanout.h>
#include <drivers/gpu/display/timing.h>
#include <drivers/pci/pci.h>
#include <kern/clock.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/platform.h>
#include <kern/pmem.h>
#include <kern/sched.h>
#include <kern/text-display.h>

#include <uapi/errno.h>
#include <stddef.h>

/* The panel's display; the panel stays, and its generation moves on when the extent frames are shown at changes. */
#define XE_BOOTFB_DISPLAY_ID		1U

/* The largest frame the display accepts from a session (64 MiB, as i915's). */
#define XE_BOOTFB_MAX_FRAME_BYTES	(64ULL << 20)

/* The page the framebuffer's view is made in. */
#define XE_BOOTFB_PAGE_BYTES		4096U

/*
 * The alignments a shared frame's rows and start take: a linear surface
 * of the executor starts its rows on 128 bytes, and the CPU copy needs no
 * more than that.
 */
#define XE_BOOTFB_IMPORT_ALIGN		128U

/* How many frames one timing line of the log sums up. */
#define XE_BOOTFB_TIMING_FRAMES		600U

/* Millihertz in a hertz and nanoseconds in a second, for the virtual clock. */
#define XE_BOOTFB_NS_MILLIHZ		1000000000000ULL

/* How long a refresh wait sleeps between looks at the virtual clock. */
#define XE_BOOTFB_REFRESH_POLL_MS	1U

/*
 * The boot framebuffer display of one device.
 *
 * Made by the device's start before the node is published and kept until
 * the device stops.  The layout, the view and the extent never change once
 * made; the lease fields and the counters change only under the lease
 * mutex.
 */
struct xe_bootfb {
	/* The device the display belongs to. */
	struct xe_device *device;

	/* The framebuffer as the display uses it, and the loader's record of it, which the text console is given back. */
	struct xe_bootfb_layout layout;
	struct kern_boot_framebuffer boot;

	/* The CPU's write-combining view of the visible rows, the view's start and its page-rounded extent. */
	volatile uint8_t *fb_cpu;
	void *fb_view;
	size_t fb_view_bytes;

	/* The extent and refresh the display reports. */
	uint32_t width;
	uint32_t height;
	uint32_t refresh_millihz;

	/*
	 * The display's generation (from 1) and the extent last reported
	 * with it.  A change of the extent frames are shown at (the native
	 * display's flips failed) moves the generation on, so the sessions
	 * that queried before query again, and so does a change of the number
	 * of modes (a change of the refresh that did not take).  Changed under
	 * the lease mutex.
	 */
	uint64_t generation;
	uint32_t reported_width;
	uint32_t reported_height;
	unsigned reported_modes;

	/* Whether this lease's log of a present at a refresh the panel does not list was made; reset by each lease. */
	int refresh_noted;

	/* The panel's physical size in millimetres (its EDID's), or 0 where it is not known. */
	uint32_t panel_width_mm;
	uint32_t panel_height_mm;

	/* Serializes the claim, the presentation, the release, a session's close and the refresh clock. */
	struct mutex lock;

	/*
	 * The lease: its holder (NULL while free), its value, the value the
	 * next claim gives (from 1, never reused), the number of the
	 * display's newest presentation (0 before the first of the boot; a
	 * claim does not reset it), the number before the lease's first
	 * presentation (lease_start), and the tick the newest presentation
	 * completed at.  active is nonzero while the lease has a frame on the
	 * screen.
	 */
	void *owner;
	uint64_t lease;
	uint64_t next_lease;
	uint64_t sequence;
	uint64_t lease_start;
	uint64_t present_tick;
	int active;

	/*
	 * The copy of the lease (holder, value and generation) the cursor
	 * operations check under the native display's cursor lock, without
	 * the lease mutex.  Written with both the lease mutex and the cursor
	 * lock held: by a claim, by the end of a lease (which clears the
	 * holder and the value first of all) and by the change of the
	 * generation.
	 */
	void *cursor_owner;
	uint64_t cursor_lease;
	uint64_t cursor_generation;

	/* Frames shown in all, and the copy ticks summed since the last timing line. */
	uint64_t frames;
	uint64_t copy_ticks;
	uint32_t timed;

	/* The virtual clock's count of refresh boundaries, which never goes back. */
	uint64_t refresh_count;

	/*
	 * What a system sleep records of the writes to the framebuffer, which
	 * are lost while the device is in D3hot (changed under the lease
	 * mutex, and only while the panel sleeps): a claim's clear of the
	 * framebuffer, and the last frame a failed native display copies
	 * (copy_frame is a copy of the frame's record, copy_owner a holder of
	 * its pages, and copy_layout and the extent say how it is read).  The
	 * wake makes them, once each.  text_owed is nonzero when a lease ended
	 * while the panel slept and no claim has come since: the text console
	 * draws again after the wake.
	 */
	int clear_owed;
	int copy_owed;
	struct xe_user_object copy_frame;
	struct xe_user_object *copy_owner;
	struct xe_frame_layout copy_layout;
	uint32_t copy_width;
	uint32_t copy_height;
	int text_owed;

	/*
	 * Nonzero while the panel holds a user of the device's runtime power
	 * management: from the display's start until its power is wanted off,
	 * and again from the power on.  A device with a display user never
	 * sleeps in D3hot.  Changed under the lease mutex.
	 */
	int panel_user;

	/*
	 * Nonzero while the panel's light rests: no lease holds the panel and
	 * an external output is lit, so the panel would only glow behind a
	 * black picture.  The next claim of the panel, or the end of the
	 * external output's lease, turns the light on again and clears it, and
	 * so does a wake, which lights the panel itself.  Changed under the
	 * lease mutex.
	 */
	int light_rests;
};

static int xe_bootfb_query(void *opaque, void *private_session, struct gpu_display_info *request);
static int xe_bootfb_mode(void *opaque, void *private_session, struct gpu_display_mode *request);
static int xe_bootfb_claim(void *opaque, void *private_session, struct gpu_display_claim *request);
static int xe_bootfb_release(void *opaque, void *private_session, const struct gpu_display_release *request);
static int xe_bootfb_present(void *opaque, void *private_session, void *private_object, struct gpu_display_present *request);
static int xe_bootfb_wait(void *opaque, void *private_session, struct gpu_display_wait *request);
static int xe_bootfb_events(void *opaque, void *private_session, uint64_t *sequence);
static int xe_bootfb_power(void *opaque, void *private_session, const struct gpu_display_power *request);
static int xe_bootfb_refresh(void *opaque, void *private_session, struct gpu_display_refresh *request);
static int xe_bootfb_device_query(void *opaque, void *private_session, struct gpu_device_info *request);
static int xe_bootfb_constraints(void *opaque, void *private_session, struct gpu_scanout_constraints *request);
static int xe_bootfb_cursor_set(void *opaque, void *private_session, void *private_object, const struct gpu_display_cursor_image *request);
static int xe_bootfb_cursor_move(void *opaque, void *private_session, const struct gpu_display_cursor_move *request);
static int xe_bootfb_cursor_hide(void *opaque, void *private_session, const struct gpu_display_cursor_hide *request);
static int xe_bootfb_edid(void *opaque, void *private_session, struct gpu_display_edid *request);
static int xe_bootfb_commit(void *opaque, void *private_session, void *const *objects, const struct gpu_image_descriptor *const *images, struct gpu_display_commit *request);
static int xe_bootfb_overlay_info(void *opaque, void *private_session, struct gpu_display_overlay_info *request);
static int xe_bootfb_cursor_lease(struct xe_bootfb *bootfb, void *private_session, uint64_t lease, uint64_t generation);
static void xe_bootfb_cursor_copy(struct xe_bootfb *bootfb);
static void xe_bootfb_cursor_forget(struct xe_bootfb *bootfb);
static int xe_bootfb_console_surface(void *opaque, struct kern_boot_framebuffer *surface);

/*
 * The display operations of the boot framebuffer display and the
 * external outputs.
 *
 * The presentation, the wait, the cursor operations, the commit and the
 * overlay query run outside the open's admission (ungated): each checks
 * the lease itself, and the adoption wait answers for the numbers they
 * leave.  Only the panel has an overlay plane, shown under the desktop
 * (below) or over it, and only the external outputs keep an EDID.  The
 * cursor operations work on the panel while the native display offers
 * its cursor plane (the query says so) and answer EOPNOTSUPP otherwise.
 * The table never changes.
 */
static const struct drv_gpu_display_ops xe_bootfb_ops = {
	xe_bootfb_query,
	xe_bootfb_mode,
	xe_bootfb_claim,
	xe_bootfb_release,
	xe_bootfb_present,
	xe_bootfb_wait,
	xe_bootfb_events,
	xe_bootfb_power,
	xe_bootfb_refresh,
	xe_bootfb_cursor_set,
	xe_bootfb_cursor_move,
	xe_bootfb_cursor_hide,
	drv_xe_bootfb_adoption_wait,
	DRV_GPU_DISPLAY_UNGATED | DRV_GPU_DISPLAY_PLANE_BELOW,
	xe_bootfb_commit,
	xe_bootfb_overlay_info,
	NULL,
	xe_bootfb_edid,
	xe_bootfb_console_surface
};

/*
 * The display-only pairing operations: the node renders and displays, and
 * takes no foreign import (the core refuses it without import_image).  The
 * table never changes.
 */
static const struct drv_gpu_scanout_ops xe_bootfb_scanout_ops = {
	xe_bootfb_device_query,
	xe_bootfb_constraints,
	NULL
};

static int xe_bootfb_view(struct xe_bootfb *bootfb);
static void xe_bootfb_copy(struct xe_bootfb *bootfb, const struct xe_user_object *frame, const struct xe_frame_layout *layout, uint32_t copy_width, uint32_t copy_height);
static void xe_bootfb_clear(struct xe_bootfb *bootfb);
static int xe_bootfb_sleeping(const struct xe_device *device);
static void xe_bootfb_copy_owe(struct xe_bootfb *bootfb, struct xe_user_object *frame, const struct xe_frame_layout *layout, uint32_t copy_width, uint32_t copy_height);
static void xe_bootfb_copy_forget(struct xe_bootfb *bootfb);
static void xe_bootfb_time(struct xe_bootfb *bootfb, uint64_t ticks, uint32_t width, uint32_t height);
static void xe_bootfb_extent(const struct xe_device *device, const struct xe_bootfb *bootfb, uint32_t *width, uint32_t *height);
static void xe_bootfb_sync(struct xe_device *device, struct xe_bootfb *bootfb);
static unsigned xe_bootfb_refreshes(struct xe_device *device, uint32_t *refreshes);
static void xe_bootfb_read_size(struct xe_device *device, struct xe_bootfb *bootfb, unsigned pipe);
static uint64_t xe_bootfb_generation(struct xe_bootfb *bootfb);
static void xe_bootfb_end_lease(struct xe_bootfb *bootfb);
static int xe_bootfb_enter(struct xe_device *device, int needed, int *taken);
static void xe_bootfb_leave(struct xe_device *device, int taken);
static void xe_bootfb_user_follow(struct xe_bootfb *bootfb);
static uint64_t xe_bootfb_lease_value(struct xe_bootfb *bootfb);
static uint64_t xe_bootfb_clock_locked(struct xe_bootfb *bootfb);
static uint64_t xe_bootfb_adopted_locked(struct xe_device *device, struct xe_bootfb *bootfb);
static int xe_bootfb_locate(const struct xe_memory *memory, struct xe_bootfb_layout *layout);
static void xe_bootfb_light_follow(struct xe_bootfb *bootfb);

/*
 * Prepares the display on the firmware's framebuffer while the device is
 * brought up.
 *
 * The framebuffer the loader handed over must lie in the usable stolen
 * memory, and the start must have kept a lit plane's GGTT range: only then
 * is it this device's picture that the firmware's plane scans out.
 * Returns 0 with the display ready, ENOENT when the loader handed over no
 * framebuffer or the firmware lit no plane the start kept, ENXIO for a
 * framebuffer outside the stolen memory, EINVAL for one the display
 * cannot use, ENOMEM, or EIO when its view cannot be made.
 */
int
drv_xe_bootfb_init(
	struct xe_device *device)
{
	struct kern_boot_framebuffer boot_framebuffer;
	struct xe_bootfb_layout layout;
	struct xe_memory *memory;
	struct xe_panel_sink *sink;
	struct xe_bootfb *bootfb;
	uint32_t refreshes[XE_NATIVE_REFRESHES];
	uint64_t loader_physical;
	int overlay_error;
	int error;

	/* The stolen memory and the planes the start kept. */
	memory = &device->memory;

	/* A display made already is the answer. */
	if (device->bootfb != NULL)
		return 0;

	/* Without a lit plane the start kept, nothing of this device is on the screen. */
	if (memory->plane_count == 0U) {
		kern_logf("xe: bootfb: the firmware lit no plane the start kept; no display\n");
		return ENOENT;
	}

	/* Looks up the framebuffer the loader handed over, which the firmware's plane still scans out. */
	error = kern_boot_framebuffer("pcat.framebuffer", &boot_framebuffer);
	if (error != 0) {
		kern_logf("xe: bootfb: the loader handed over no framebuffer (%d); no display\n", error);
		return ENOENT;
	}

	/* Its geometry and format. */
	error = drv_xe_bootfb_layout(&boot_framebuffer, &layout);
	if (error != 0) {
		kern_logf("xe: bootfb: the framebuffer (%ux%u pitch %u format %u) cannot be used: %d; no display\n",
		    boot_framebuffer.width,
		    boot_framebuffer.height,
		    boot_framebuffer.pitch,
		    boot_framebuffer.format,
		    error);
		return error;
	}

	/*
	 * The framebuffer is this device's when it lies in the usable stolen
	 * memory, which the loader names by BAR 2's address or by the memory's
	 * own; the layout is then moved to the address the CPU reaches it at.
	 */
	loader_physical = layout.fb_physical;
	error = xe_bootfb_locate(memory, &layout);
	if (error != 0)
		return error;

	/* Allocates the display. */
	bootfb = kern_calloc(1U, sizeof(*bootfb));
	if (bootfb == NULL)
		return ENOMEM;

	/* The framebuffer, its extent at 60 Hz, and leases from 1. */
	bootfb->device = device;
	bootfb->layout = layout;
	bootfb->boot = boot_framebuffer;
	bootfb->width = layout.width;
	bootfb->height = layout.height;
	bootfb->refresh_millihz = XE_BOOTFB_REFRESH_MILLIHZ;
	bootfb->next_lease = 1U;
	(void)mutex_init(&bootfb->lock, LOCK_RANK_DEVICE, "xe bootfb");

	/* The CPU's write-combining view of the visible rows. */
	error = xe_bootfb_view(bootfb);
	if (error != 0) {
		kern_logf("xe: bootfb: the framebuffer at 0x%llx could not be mapped: %d; no display\n",
		    (unsigned long long)layout.fb_physical,
		    error);
		kern_free(bootfb);
		return error;
	}

	/*
	 * The device has the display from here on, and the firmware's panel is
	 * lit: the display holds a user of the runtime power management from
	 * now, before the manager is enabled (the get only raises the count).
	 */
	device->bootfb = bootfb;
	error = drv_xe_rpm_get(&device->rpm);
	if (error == 0)
		bootfb->panel_user = 1;

	/* The display power state every view of the display engine shares, made before any of them is. */
	if (device->display != NULL) {
		drv_xe_de_power_init(&device->de_power, &device->gts[XE_GT_PRIMARY].mmio, device->display->wake_lock);

		/* The display version's differences from display 20, which every view copies. */
		drv_xe_de_power_traits_set(&device->de_power, drv_xe_platform_display_traits(device->display, device->product));
	}

	/* Where the display version is driven natively, the firmware's plane is flipped instead, at the measured refresh. */
	error = drv_xe_native_init(device, &layout);
	if (error == 0)
		bootfb->refresh_millihz = drv_xe_native_refresh_millihz(device);

	/* The panel's overlay plane, where the display is driven natively; without it the panel has one plane. */
	if (error == 0) {
		overlay_error = drv_xe_overlay_init(device);
		if (overlay_error == ENOMEM)
			kern_logf("xe: bootfb: the overlay plane could not be made: %d\n", overlay_error);
	}

	/* The first generation, with the extent the display reports. */
	bootfb->generation = 1U;
	bootfb->cursor_generation = 1U;
	xe_bootfb_extent(device, bootfb, &bootfb->reported_width, &bootfb->reported_height);

	/* The panel's physical size from its EDID, where the display is driven natively. */
	if (error == 0 && memory->plane_count >= 1U)
		xe_bootfb_read_size(device, bootfb, memory->planes[0].pipe);

	/*
	 * The panel's sink and the refreshes it can run at.  The panel's AUX
	 * channel has no lock: its sink is read here, on this thread, before
	 * the backlight starts to use the channel, and nothing else reads it
	 * afterwards.
	 */
	if (error == 0 && memory->plane_count >= 1U) {
		sink = kern_malloc(sizeof(*sink));
		if (sink != NULL)
			(void)drv_xe_panel_sink(device, memory->planes[0].pipe, sink);
		drv_xe_native_refresh_init(device, sink);
		if (sink != NULL)
			kern_free(sink);
	}

	/* The number of modes the display reports with its first generation. */
	mutex_lock(&bootfb->lock);

	bootfb->reported_modes = xe_bootfb_refreshes(device, refreshes);
	if (bootfb->reported_modes == 0U)
		bootfb->reported_modes = 1U;

	mutex_unlock(&bootfb->lock);

	/*
	 * The panel's light, where the display is driven natively or would have
	 * been (a failed takeover keeps it): a backlight device and the
	 * display's power.  ENOENT says no lit pipe is known to be the panel's,
	 * so the first plane's pipe may show an external screen.
	 */
	if (drv_xe_native_wanted(device) && error != ENOENT && memory->plane_count >= 1U)
		(void)drv_xe_backlight_init(device, memory->planes[0].pipe);

	/* The external ports as further displays, where the display engine is driven natively. */
	if (error == 0)
		(void)drv_xe_outputs_init(device);

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: bootfb: %ux%u on the firmware's framebuffer at 0x%llx (loader's 0x%llx, stolen offset 0x%llx, stride %u, %s); presentations are copied by the CPU\n",
			layout.width,
			layout.height,
			(unsigned long long)layout.fb_physical,
			(unsigned long long)loader_physical,
			(unsigned long long)(layout.fb_physical - memory->stolen_bus_base),
			layout.fb_stride_bytes,
			(layout.rgbx != 0) ? "RGBX" : "BGRX");

	/* Succeeded: the node can show the desktop. */
	return 0;
}

/*
 * Finds the framebuffer the loader named in the stolen memory, and moves
 * the layout to the address the CPU reaches it at (BAR 2's view).
 *
 * The loader names it by BAR 2's address where the firmware reports the
 * device's aperture, and by the memory's own address where it reports the
 * memory the stolen range is made of.  Returns 0, or ENXIO when the
 * framebuffer is in neither or the first plane's pages disagree with where
 * the memory's own address puts it.
 */
static int
xe_bootfb_locate(
	const struct xe_memory *memory,
	struct xe_bootfb_layout *layout)
{
	uint64_t offset;

	/* The loader named the stolen memory through BAR 2: the layout is already the CPU's. */
	if (drv_xe_bootfb_inside(layout, memory->stolen_bus_base, memory->stolen_bytes))
		return 0;

	/* The loader named the memory itself: the same offset into the stolen memory, seen through BAR 2. */
	if (memory->stolen_physical_base != 0U &&
	    drv_xe_bootfb_inside(layout, memory->stolen_physical_base, memory->stolen_bytes)) {
		offset = layout->fb_physical - memory->stolen_physical_base;

		/* The plane that scans it out must name the same pages. */
		if (memory->plane_count != 0U &&
		    memory->planes[0].stolen_known != 0U &&
		    (memory->planes[0].stolen_offset & ~((uint64_t)XE_PAGE_BYTES - 1U)) != (offset & ~((uint64_t)XE_PAGE_BYTES - 1U))) {
			kern_logf("xe: bootfb: the framebuffer at 0x%llx is at offset 0x%llx of the stolen memory, but the firmware's plane names offset 0x%llx; no display\n",
			    (unsigned long long)layout->fb_physical,
			    (unsigned long long)offset,
			    (unsigned long long)memory->planes[0].stolen_offset);
			return ENXIO;
		}

		layout->fb_physical = memory->stolen_bus_base + offset;
		return 0;
	}

	/* Anywhere else is another device's picture. */
	kern_logf("xe: bootfb: the framebuffer at 0x%llx (%llu bytes) is not in the stolen memory at 0x%llx (in memory 0x%llx, %llu bytes); no display\n",
	    (unsigned long long)layout->fb_physical,
	    (unsigned long long)layout->fb_bytes,
	    (unsigned long long)memory->stolen_bus_base,
	    (unsigned long long)memory->stolen_physical_base,
	    (unsigned long long)memory->stolen_bytes);
	return ENXIO;
}

/*
 * Binds the display and scanout operations into a node's table when the
 * device has the display.
 *
 * A device without it is left as it was: the node renders only.
 */
void
drv_xe_bootfb_bind_ops(
	struct xe_device *device,
	struct drv_gpu_ops *ops)
{
	/* A device without the display adds nothing. */
	if (device->bootfb == NULL)
		return;

	/* The display, the pairing answers and their capabilities. */
	ops->display = &xe_bootfb_ops;
	ops->scanout = &xe_bootfb_scanout_ops;
	ops->capabilities |= GPU_CAP_DISPLAY | GPU_CAP_DISPLAY_EVENTS | GPU_CAP_DISPLAY_CONTROL;
}

/*
 * Reports nonzero when the device has the display.
 */
int
drv_xe_bootfb_ready(
	const struct xe_device *device)
{
	/* Without the display, no. */
	if (device->bootfb == NULL)
		return 0;

	/* Succeeded: the display is there. */
	return 1;
}

/*
 * Ends the lease a closing session still holds.
 *
 * The plane shows the firmware's framebuffer again; the console draws on
 * it at once when no frame was presented, and otherwise when the core
 * returns it.
 */
void
drv_xe_bootfb_session_close(
	struct xe_device *device,
	void *session)
{
	struct xe_bootfb *bootfb;

	/* A device without the display has no lease. */
	bootfb = device->bootfb;
	if (bootfb == NULL)
		return;

	/* Ends the session's lease, if it holds it. */
	mutex_lock(&bootfb->lock);

	if (bootfb->owner == session) {
		kern_logf("xe: bootfb: the lease owner closed without releasing it\n");
		xe_bootfb_end_lease(bootfb);
	}

	mutex_unlock(&bootfb->lock);

	/* Ends the session's leases of the external outputs, after which a resting light returns. */
	drv_xe_outputs_session_close(device, session);

	mutex_lock(&bootfb->lock);

	xe_bootfb_light_follow(bootfb);

	mutex_unlock(&bootfb->lock);
}

/*
 * Answers the core's wait for the adoption of an ungated presentation or
 * commit, without waiting (the display adoption_wait operation).
 *
 * The specification is in bootfb.h.
 */
int
drv_xe_bootfb_adoption_wait(
	void *opaque,
	void *private_session,
	uint64_t lease,
	uint64_t *sequence,
	uint64_t *adopted)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	uint64_t newest;
	int external;

	device = opaque;
	bootfb = device->bootfb;

	/* An external output answers with the number asked about; its lock is not taken. */
	external = drv_xe_outputs_holds(device, private_session, lease);
	if (external) {
		if (adopted != NULL)
			*adopted = *sequence;
		return 0;
	}

	/* A device without the display has no lease. */
	if (bootfb == NULL)
		return EBUSY;

	/* Only the panel's lease holder asks, under the lease mutex. */
	mutex_lock(&bootfb->lock);

	if (bootfb->owner == NULL || bootfb->owner != private_session || bootfb->lease != lease) {
		mutex_unlock(&bootfb->lock);
		return EBUSY;
	}

	/* The newest presentation or commit is adopted when its flip is seen latched; a look at the live surface, without a wait. */
	newest = xe_bootfb_adopted_locked(device, bootfb);

	/* The number asked about stays as it is. */
	if (adopted != NULL)
		*adopted = newest;

	mutex_unlock(&bootfb->lock);

	/* Succeeded: the number is answered. */
	return 0;
}

/*
 * Removes the framebuffer's view and forgets the display.
 *
 * The node is gone, so no session can use the display any more.  Every
 * session closed first (the node's removal waits for them), so no lease is
 * left and the overlay holds no picture here.
 */
void
drv_xe_bootfb_fini(
	struct xe_device *device)
{
	struct xe_bootfb *bootfb;
	int error;

	/* A device without the display has nothing to give back. */
	bootfb = device->bootfb;
	if (bootfb == NULL)
		return;

	/* The external outputs dark, the light withdrawn and on, the overlay forgotten, then the firmware's plane back on the framebuffer. */
	drv_xe_outputs_fini(device);
	drv_xe_backlight_fini(device);
	drv_xe_overlay_fini(device);
	drv_xe_native_fini(device);

	/* The panel's user of the device is given back with the display. */
	if (bootfb->panel_user != 0) {
		bootfb->panel_user = 0;
		drv_xe_rpm_put(&device->rpm);
	}

	/* A frame the sleep recorded to copy is let go. */
	xe_bootfb_copy_forget(bootfb);

	/* Removes the view. */
	if (bootfb->fb_view != NULL) {
		error = kern_device_unmap(bootfb->fb_view, bootfb->fb_view_bytes);
		if (error != 0)
			kern_logf("xe: bootfb: XXX the framebuffer's view could not be removed: %d\n", error);
	}

	/* Forgets the display. */
	device->bootfb = NULL;
	kern_free(bootfb);
}

/*
 * Checks the boot handoff's framebuffer and lays out the display's use of
 * it.
 *
 * Returns 0 with the layout, or EINVAL for an empty or oversized extent, a
 * pitch shorter than a row, a format other than the two 32-bit ones, or a
 * size that does not hold every visible row.
 */
int
drv_xe_bootfb_layout(
	const struct kern_boot_framebuffer *fb,
	struct xe_bootfb_layout *layout)
{
	uint64_t fb_bytes;

	/* A refused framebuffer leaves an empty layout. */
	kern_memset(layout, 0, sizeof(*layout));

	/* An empty framebuffer has nothing to show on. */
	if (fb->width == 0U || fb->height == 0U)
		return EINVAL;

	/* A side beyond the display's limit is not taken. */
	if (fb->width > XE_BOOTFB_MAX_SIDE || fb->height > XE_BOOTFB_MAX_SIDE)
		return EINVAL;

	/* The pitch counts pixels and covers at least a row. */
	if (fb->pitch < fb->width)
		return EINVAL;

	/* Only the two 32-bit orders the loader reports are drawn. */
	if (fb->format != KERN_BOOT_FRAMEBUFFER_RGBX8888 && fb->format != KERN_BOOT_FRAMEBUFFER_BGRX8888)
		return EINVAL;

	/* The visible rows lie inside what the loader says the framebuffer spans. */
	fb_bytes = (uint64_t)fb->pitch * 4U * (uint64_t)fb->height;
	if (fb_bytes > fb->size)
		return EINVAL;

	/* The framebuffer as the display uses it. */
	layout->width = fb->width;
	layout->height = fb->height;
	layout->fb_stride_bytes = fb->pitch * 4U;
	layout->rgbx = 0;
	if (fb->format == KERN_BOOT_FRAMEBUFFER_RGBX8888)
		layout->rgbx = 1;
	layout->fb_physical = fb->physical_base;
	layout->fb_bytes = fb_bytes;

	/* Succeeded: the framebuffer can be shown on. */
	return 0;
}

/*
 * Reports nonzero when the visible rows lie wholly inside a range of bus
 * addresses.
 */
int
drv_xe_bootfb_inside(
	const struct xe_bootfb_layout *layout,
	uint64_t first,
	uint64_t bytes)
{
	uint64_t offset;

	/* Rows that start before the range are not in it. */
	if (layout->fb_physical < first)
		return 0;

	/* Rows that start at or past the range's end are not in it. */
	offset = layout->fb_physical - first;
	if (offset >= bytes)
		return 0;

	/* Rows that run past the range's end are not wholly in it. */
	if (layout->fb_bytes > bytes - offset)
		return 0;

	/* Succeeded: every visible row is in the range. */
	return 1;
}

/*
 * Clips a presented frame to the framebuffer and reports the extent that
 * is copied (the top-left part of the frame both have).
 *
 * Returns 0, or EINVAL for an empty frame.
 */
int
drv_xe_bootfb_clip(
	const struct xe_bootfb_layout *layout,
	uint32_t width,
	uint32_t height,
	uint32_t *copy_width,
	uint32_t *copy_height)
{
	/* An empty frame has nothing to show. */
	if (width == 0U || height == 0U)
		return EINVAL;

	/* The columns both have. */
	*copy_width = width;
	if (*copy_width > layout->width)
		*copy_width = layout->width;

	/* The rows both have. */
	*copy_height = height;
	if (*copy_height > layout->height)
		*copy_height = layout->height;

	/* Succeeded: the extent is known. */
	return 0;
}

/*
 * Reports nonzero when a frame of the presented format (GPU_PIXEL_*) needs
 * its red and blue swapped on the framebuffer.
 *
 * A BGRA frame is B, G, R, A in memory and an RGBA one R, G, B, A; the
 * framebuffer's X byte is the frame's alpha, which the plane ignores.
 */
int
drv_xe_bootfb_swap(
	const struct xe_bootfb_layout *layout,
	uint32_t format)
{
	/* An RGBA frame goes as it is onto an RGBX framebuffer, and needs swapping onto a BGRX one. */
	if (format == GPU_PIXEL_RGBA8888) {
		if (layout->rgbx != 0)
			return 0;

		return 1;
	}

	/* A BGRA frame needs swapping onto an RGBX framebuffer. */
	if (layout->rgbx != 0)
		return 1;

	/* Succeeded: a BGRA frame goes as it is onto a BGRX framebuffer. */
	return 0;
}

/*
 * Copies one row of pixels to the framebuffer, swapping red and blue when
 * asked.
 *
 * The row is written in order, one 32-bit store a pixel, which a
 * write-combining view gathers into whole lines.
 */
void
drv_xe_bootfb_copy_row(
	volatile uint32_t *destination,
	const uint32_t *source,
	uint32_t columns,
	int swap)
{
	uint32_t pixel;
	uint32_t column;

	/* The same bytes when the orders agree; else the first and third bytes exchanged, the second and fourth kept. */
	if (!swap) {
		for (column = 0U; column < columns; column++)
			destination[column] = source[column];
	} else {
		for (column = 0U; column < columns; column++) {
			pixel = source[column];
			destination[column] = (pixel & 0xff00ff00U) | ((pixel & 0x00ff0000U) >> 16) | ((pixel & 0x000000ffU) << 16);
		}
	}
}

/*
 * Describes one of the node's displays (the display query operation):
 * ordinal 0 is the panel on the firmware's framebuffer, connected, FIFO
 * presentation of shared (BLOB) or copied frames, one plane, BGRA or
 * RGBA, the firmware's extent, and refresh boundaries from the pipe or
 * the virtual clock; the ordinals after it are the external outputs.
 */
static int
xe_bootfb_query(
	void *opaque,
	void *private_session,
	struct gpu_display_info *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	struct drv_pci_address address;
	uint64_t generation;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	int active;
	int native;
	int cursor;
	int light;
	int off;
	int overlay;

	UNUSED_PARAMETER(private_session);

	device = opaque;
	bootfb = device->bootfb;

	/* A change of the extent frames are shown at is told first. */
	xe_bootfb_sync(device, bootfb);

	/* The panel and the external outputs. */
	request->count = 1U + drv_xe_outputs_count(device);

	/* Only the count was asked for. */
	if (request->index == GPU_DISPLAY_COUNT_ONLY)
		return 0;

	/* An ordinal after the panel's is an external output's. */
	if (request->index != 0U)
		return drv_xe_outputs_query(device, request->index - 1U, request);

	/* Samples whether a lease has frames on the screen, the generation and the refresh the panel runs at (a change moves it). */
	mutex_lock(&bootfb->lock);

	active = bootfb->active;
	generation = bootfb->generation;
	native = drv_xe_native_ready(device);
	refresh = bootfb->refresh_millihz;
	if (native)
		refresh = drv_xe_native_refresh_millihz(device);

	mutex_unlock(&bootfb->lock);

	/* Whether the panel offers its overlay plane; asked outside the lease mutex, because the overlay's lock is taken after it. */
	overlay = drv_xe_overlay_available(device);

	/* The display and its state: active while a lease has frames on it. */
	request->display_id = XE_BOOTFB_DISPLAY_ID;
	request->generation = generation;
	request->flags = GPU_DISPLAY_CONNECTED | GPU_DISPLAY_FIFO | GPU_DISPLAY_BLOB | GPU_DISPLAY_REFRESH_COUNTER;
	if (!native)
		request->flags |= GPU_DISPLAY_VIRTUAL_CLOCK;
	cursor = drv_xe_native_cursor_ready(device);
	if (cursor)
		request->flags |= GPU_DISPLAY_HAS_CURSOR;
	light = drv_xe_backlight_ready(device);
	if (light)
		request->flags |= GPU_DISPLAY_POWER_CONTROL;
	off = drv_xe_backlight_off(device);
	if (off)
		request->flags |= GPU_DISPLAY_POWERED_OFF;
	if (active)
		request->flags |= GPU_DISPLAY_ACTIVE;

	/* One plane, the two packed formats, and the largest frame taken; with the overlay, the picture's plane and NV12 too. */
	request->plane_count = 1U;
	request->formats = GPU_DISPLAY_FORMAT_BGRA8888 | GPU_DISPLAY_FORMAT_RGBA8888;
	if (overlay) {
		request->flags |= GPU_DISPLAY_HAS_OVERLAYS;
		request->plane_count = 2U;
		request->formats |= GPU_DISPLAY_FORMAT_NV12;
	}
	request->max_frame_bytes = XE_BOOTFB_MAX_FRAME_BYTES;

	/* The extent frames are shown at (the panel's own, or the firmware's) is current, preferred and the largest. */
	xe_bootfb_extent(device, bootfb, &width, &height);
	request->current_width = width;
	request->current_height = height;
	request->preferred_width = width;
	request->preferred_height = height;
	request->max_width = width;
	request->max_height = height;
	request->refresh_millihz = refresh;

	/* The panel's physical size from its EDID; 0 where it is not known. */
	request->physical_width_mm = bootfb->panel_width_mm;
	request->physical_height_mm = bootfb->panel_height_mm;

	/*
	 * The output's key: the built-in panel on the first port, the eDP
	 * port the firmware lights on these processors.
	 */
	drv_pci_device_address(device->pci, &address);
	kern_snprintf(request->name,
		      sizeof(request->name),
		      "zedbsd-port-v1:pci:%04x:%02x:%02x.%x:edp:A",
		      (unsigned)address.segment,
		      (unsigned)address.bus,
		      (unsigned)address.device,
		      (unsigned)address.function);

	/* Succeeded: the display is described. */
	return 0;
}

/*
 * Enumerates or checks a mode of the node's display (the display mode
 * operation): the extent frames are shown at is listed, once for each
 * refresh the panel offers (one without a list of them), and it or any
 * smaller extent passes at one of those refreshes (a smaller frame is
 * shown unscaled in the top-left).
 */
static int
xe_bootfb_mode(
	void *opaque,
	void *private_session,
	struct gpu_display_mode *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	uint32_t refreshes[XE_NATIVE_REFRESHES];
	uint32_t refresh;
	uint32_t width;
	uint32_t height;
	unsigned count;
	unsigned index;
	int refused;

	UNUSED_PARAMETER(private_session);

	device = opaque;
	bootfb = device->bootfb;

	/* Another display is an external output's. */
	if (request->display_id != XE_BOOTFB_DISPLAY_ID)
		return drv_xe_outputs_mode(device, request);

	/* A change of the extent frames are shown at is told first. */
	xe_bootfb_sync(device, bootfb);

	/* Only the panel's current generation is served. */
	if (request->generation != xe_bootfb_generation(bootfb))
		return ESTALE;

	/* The extent frames are shown at: the largest mode. */
	xe_bootfb_extent(device, bootfb, &width, &height);

	/* The refreshes the panel offers now, copied under the lease mutex (a change that did not take shortens the list). */
	mutex_lock(&bootfb->lock);

	count = xe_bootfb_refreshes(device, refreshes);

	mutex_unlock(&bootfb->lock);

	/* Enumeration: that extent at each of the refreshes, or at the display's alone. */
	if (request->operation == GPU_DISPLAY_MODE_ENUMERATE) {
		request->count = (count >= 1U) ? count : 1U;

		/* Only the count was asked for, or a mode past the last. */
		if (request->index == GPU_DISPLAY_COUNT_ONLY)
			return 0;
		if (request->index >= request->count)
			return EINVAL;

		/* That extent at the refresh of the mode. */
		request->width = width;
		request->height = height;
		request->refresh_millihz = (count >= 1U) ? refreshes[request->index] : bootfb->refresh_millihz;
		return 0;
	}

	/* The refresh a request of 0 asks for, and the refresh the panel offers that is the rate asked for. */
	refresh = bootfb->refresh_millihz;
	if (count >= 1U)
		refresh = refreshes[0];
	refused = 0;
	if (request->refresh_millihz != 0U) {
		refused = 1;
		if (count >= 1U) {
			for (index = 0U; index < count; index++) {
				if (gpu_display_timing_same_rate(refreshes[index], request->refresh_millihz)) {
					refresh = refreshes[index];
					refused = 0;
					break;
				}
			}
		} else if (request->refresh_millihz == bootfb->refresh_millihz) {
			refused = 0;
		}
	}

	/* Validation: an extent that fits, at a refresh the panel offers (0 asks for the first). */
	if (request->width == 0U || request->height == 0U) {
		/* An empty extent shows nothing. */
		refused = 1;
	} else if (request->width > width || request->height > height) {
		/* The display has no room for a larger one. */
		refused = 1;
	}

	/* A refused mode is logged with what the display takes. */
	if (refused) {
		kern_logf("xe: bootfb: mode %ux%u@%u mHz refused: up to %ux%u at %u mHz only\n",
		    request->width,
		    request->height,
		    request->refresh_millihz,
		    width,
		    height,
		    (count >= 1U) ? refreshes[0] : bootfb->refresh_millihz);
		return EINVAL;
	}

	/* The refresh the panel offers is the mode's. */
	request->refresh_millihz = refresh;

	/* Succeeded: the mode is shown unscaled. */
	return 0;
}

/*
 * Gives the display's lease to a session (the display claim operation).
 *
 * One lease at a time.  The text console stops drawing and the
 * framebuffer is cleared for the lease's frames.  Returns 0 with the
 * lease, ENOENT or ESTALE for another display, EINVAL for a plane other
 * than 0, or EBUSY while a session holds it.
 */
static int
xe_bootfb_claim(
	void *opaque,
	void *private_session,
	struct gpu_display_claim *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	uint32_t external_ids;
	int taken;
	int native;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* A display that is neither the panel nor an external output is none. */
	external_ids = drv_xe_outputs_count(device);
	if (request->display_id != XE_BOOTFB_DISPLAY_ID) {
		if (request->display_id < XE_OUTPUTS_FIRST_ID || request->display_id - XE_OUTPUTS_FIRST_ID >= external_ids)
			return ENOENT;

		/* An external output's, leased with a value of the device's counter. */
		return drv_xe_outputs_claim(device, private_session, request, xe_bootfb_lease_value(bootfb));
	}

	/* Only plane 0 of the panel's current generation exists. */
	if (request->generation != xe_bootfb_generation(bootfb))
		return ESTALE;
	if (request->plane_index != 0U)
		return EINVAL;

	/* The clear of the framebuffer writes BAR 2, which a device in D3hot does not take: the device is awake first. */
	error = xe_bootfb_enter(device, 1, &taken);
	if (error != 0)
		return error;

	/* Takes the lease under its mutex, unless a session holds it. */
	mutex_lock(&bootfb->lock);

	if (bootfb->owner != NULL) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return EBUSY;
	}

	/* The session holds a new lease with no presentation yet. */
	bootfb->owner = private_session;
	bootfb->lease = bootfb->next_lease;
	bootfb->next_lease++;
	bootfb->lease_start = bootfb->sequence;
	bootfb->present_tick = 0U;
	bootfb->refresh_noted = 0;
	request->lease = bootfb->lease;

	/* The cursor operations see the new lease from here. */
	xe_bootfb_cursor_copy(bootfb);

	/* A light that rested while only an external output was used comes back for the lease's frames. */
	xe_bootfb_light_follow(bootfb);

	/*
	 * The text console stops drawing over the frames, which start on a
	 * cleared framebuffer (and cleared buffers when flipped).  A sleeping
	 * panel's clear is made at the wake: the framebuffer is not written
	 * while the device is in D3hot, and a frame recorded before is not the
	 * lease's.
	 */
	kern_text_suspend();
	xe_bootfb_copy_forget(bootfb);
	bootfb->text_owed = 0;
	bootfb->clear_owed = 0;
	if (xe_bootfb_sleeping(device))
		bootfb->clear_owed = 1;
	else
		xe_bootfb_clear(bootfb);
	native = drv_xe_native_ready(device);
	if (native)
		drv_xe_native_lease_start(device);

	/*
	 * The overlay starts the lease with no picture recorded and its serials
	 * counted from 1.  This is not in the branch above: the lease's serial
	 * counts from its first state even when the native display failed.
	 */
	drv_xe_overlay_claim(device);

	mutex_unlock(&bootfb->lock);

	xe_bootfb_leave(device, taken);

	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: bootfb: lease %llu claimed; the text console is suspended\n", (unsigned long long)request->lease);

	/* Succeeded: the session holds the display. */
	return 0;
}

/*
 * Ends the lease of its holder (the display release operation).
 *
 * Returns 0, or EINVAL for a session that does not hold the lease.
 */
static int
xe_bootfb_release(
	void *opaque,
	void *private_session,
	const struct gpu_display_release *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int external;
	int taken;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* An external output's lease is the outputs'. */
	external = drv_xe_outputs_holds(device, private_session, request->lease);
	if (external) {
		error = drv_xe_outputs_release(device, private_session, request);
		if (error != 0)
			return error;

		/* A resting light returns, so the text console the panel shows next can be seen. */
		mutex_lock(&bootfb->lock);

		xe_bootfb_light_follow(bootfb);

		mutex_unlock(&bootfb->lock);

		return 0;
	}

	/* The end of the lease turns a dark panel on, which a device in D3hot cannot do: the device is awake first. */
	error = xe_bootfb_enter(device, 1, &taken);
	if (error != 0)
		return error;

	/* Ends the lease under its mutex, only for its holder. */
	mutex_lock(&bootfb->lock);

	if (bootfb->owner != private_session || bootfb->lease != request->lease) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return EINVAL;
	}

	xe_bootfb_end_lease(bootfb);

	mutex_unlock(&bootfb->lock);

	xe_bootfb_leave(device, taken);

	/* Succeeded: the lease is free. */
	return 0;
}

/*
 * Shows a frame of the lease holder (the display present operation).
 *
 * The CPU copies the frame's top-left part the framebuffer has room for;
 * the frame is on the screen when this returns, so the frame is adopted at
 * once.  Returns 0 with the presented sequence in the request, EINVAL for
 * a session that does not hold the lease or an empty frame, or ESTALE for
 * another generation.
 */
static int
xe_bootfb_present(
	void *opaque,
	void *private_session,
	void *private_object,
	struct gpu_display_present *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	struct xe_user_object *frame;
	struct xe_frame_layout layout;
	uint32_t copy_width;
	uint32_t copy_height;
	uint64_t started;
	uint64_t shown;
	int external;
	int taken;
	int native;
	int error;

	device = opaque;
	bootfb = device->bootfb;
	frame = private_object;

	/* An external output's lease is the outputs'. */
	external = drv_xe_outputs_holds(device, private_session, request->lease);
	if (external) {
		/* Lighting the output needs the device awake (the output keeps it awake while it is lit). */
		error = xe_bootfb_enter(device, 1, &taken);
		if (error != 0)
			return error;

		/*
		 * Lighting an external output takes the overlay's picture off the
		 * panel's planes, and moves a Tile4 frame the panel scans out to a
		 * copy before the display buffer's split shrinks the panel's part
		 * (drv_xe_native_split_words()); both write and wait on the native
		 * display, and so need the lease mutex.  A mode change's off and
		 * light are not split by a commit of the panel either.
		 */

		/* Presents on the external output under the lease mutex, which comes before the outputs' mutex. */
		mutex_lock(&bootfb->lock);

		error = drv_xe_outputs_present(device, private_session, frame, request);

		/* A panel without a lease rests its light while the external output is lit. */
		xe_bootfb_light_follow(bootfb);

		mutex_unlock(&bootfb->lock);

		/* Reports the outputs' answer. */
		xe_bootfb_leave(device, taken);
		return error;
	}

	/* A change of the extent frames are shown at is told first. */
	xe_bootfb_sync(device, bootfb);

	/* Where the frame lies: linear rows as presented, or the Tile4 image its export recorded. */
	error = drv_xe_frame_layout(frame, request, &layout);
	if (error != 0)
		return error;

	/*
	 * A frame presented while the panel is held is only recorded, in
	 * memory, so it wakes nothing; a panel that is lit has its user, and
	 * the copy onto the framebuffer of a failed native display writes
	 * BAR 2, so it needs the device awake.
	 */
	native = drv_xe_native_ready(device);
	error = xe_bootfb_enter(device, !(native && drv_xe_display_held(device, XE_HOLD_PANEL)), &taken);
	if (error != 0)
		return error;

	/* Checks the lease and the frame, and shows it, under the lease mutex. */
	mutex_lock(&bootfb->lock);

	/* Only the lease holder presents. */
	if (bootfb->owner != private_session || bootfb->lease != request->lease) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return EINVAL;
	}

	/* Only the current generation of the display is served. */
	if (request->generation != bootfb->generation) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return ESTALE;
	}

	/* The part of the frame the framebuffer has room for. */
	error = drv_xe_bootfb_clip(&bootfb->layout, request->width, request->height, &copy_width, &copy_height);
	if (error != 0) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return error;
	}

	/* The panel changes to the refresh the present asks for, when it is another that it lists; before the frame is shown. */
	native = drv_xe_native_ready(device);
	if (native && request->refresh_millihz != 0U && !gpu_display_timing_same_rate(request->refresh_millihz, drv_xe_native_refresh_millihz(device))) {
		error = drv_xe_native_refresh_set(device, request->refresh_millihz);

		/* A refresh not listed is shown at the one the panel runs, said once in a lease. */
		if (error == EINVAL) {
			if (bootfb->refresh_noted == 0) {
				bootfb->refresh_noted = 1;
				kern_logf("xe: bootfb: a present at %u mHz is shown at the panel's %u mHz\n",
				    (unsigned)request->refresh_millihz,
				    (unsigned)drv_xe_native_refresh_millihz(device));
			}
		} else if (error != 0) {
			/* A change that did not take, or a native display that failed: the modes changed, and the session queries again. */
			mutex_unlock(&bootfb->lock);
			xe_bootfb_leave(device, taken);
			xe_bootfb_sync(device, bootfb);
			return ESTALE;
		}
	}

	/* The plane is flipped to the frame when the display is native; else, or when the flips failed, the CPU copies the rows on to the framebuffer. */
	started = clock_ticks();
	error = EIO;
	native = drv_xe_native_ready(device);
	if (native)
		error = drv_xe_native_present(device, frame, request, &layout);
	if (error != 0) {
		/* A sleeping panel's copy is made at the wake, from the last frame. */
		if (xe_bootfb_sleeping(device))
			xe_bootfb_copy_owe(bootfb, frame, &layout, copy_width, copy_height);
		else
			xe_bootfb_copy(bootfb, frame, &layout, copy_width, copy_height);
	}
	shown = clock_ticks();

	/*
	 * The frame is on the screen: the lease shows its frames, the sequence
	 * advances, and the tick is the frame's completion.
	 */
	bootfb->active = 1;
	bootfb->sequence++;
	bootfb->present_tick = shown;
	request->sequence = bootfb->sequence;
	bootfb->frames++;

	/* How long the copy took, in the log now and then. */
	xe_bootfb_time(bootfb, shown - started, copy_width, copy_height);

	mutex_unlock(&bootfb->lock);

	xe_bootfb_leave(device, taken);

	/* Succeeded: the frame is on the screen. */
	return 0;
}

/*
 * Records a change of the panel's planes of the lease holder (the display
 * commit operation).
 *
 * The overlay plane's commit (overlay.h) runs under the lease mutex, after
 * the lease and the generation are checked; a commit that recorded a state
 * takes the panel's next number from the count the presentations share, and
 * one that recorded none reports the last.  Returns 0 with the number and
 * the highest adopted number in the request, EOPNOTSUPP for an external
 * output's lease (it has no overlay), EBUSY for a session that does not
 * hold the panel's lease, ESTALE for another generation, or the overlay's
 * answer (EOPNOTSUPP while it is not offered, or its refusal).
 */
static int
xe_bootfb_commit(
	void *opaque,
	void *private_session,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int recorded;
	int external;
	int taken;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* An external output's lease has no overlay. */
	external = drv_xe_outputs_holds(device, private_session, request->lease);
	if (external)
		return EOPNOTSUPP;

	/* A change of the extent frames are shown at is told first. */
	xe_bootfb_sync(device, bootfb);

	/* A held panel only records the state, which wakes nothing; a lit one writes its planes and has its user. */
	error = xe_bootfb_enter(device, !drv_xe_display_held(device, XE_HOLD_PANEL), &taken);
	if (error != 0)
		return error;

	/* Checks the lease and the generation under the lease mutex, and records the change. */
	mutex_lock(&bootfb->lock);

	/* Only the lease holder commits; the uapi answers EBUSY for a lease that is not this open's, where a present answers EINVAL. */
	if (bootfb->owner != private_session || bootfb->lease != request->lease) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return EBUSY;
	}

	/* Only the current generation of the display is served. */
	if (request->generation != bootfb->generation) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return ESTALE;
	}

	/* The overlay checks the states, plans the planes and writes the update; on an error nothing was recorded and the number stays. */
	recorded = 0;
	error = drv_xe_overlay_display_commit(device, objects, images, request, &recorded);
	if (error != 0) {
		mutex_unlock(&bootfb->lock);
		xe_bootfb_leave(device, taken);
		return error;
	}

	/*
	 * A recorded state is a presentation of the display: the number
	 * advances and the lease shows a frame.  The frames shown in all count
	 * the copies and flips of presentations, which a commit is not.
	 */
	if (recorded) {
		bootfb->sequence++;
		bootfb->active = 1;
		bootfb->present_tick = clock_ticks();
	}

	/* The number the commit got (the last one when nothing was recorded), and what is adopted of the display's numbers now. */
	request->sequence = bootfb->sequence;
	request->adopted = xe_bootfb_adopted_locked(device, bootfb);

	mutex_unlock(&bootfb->lock);

	xe_bootfb_leave(device, taken);

	/* Succeeded: the change is recorded. */
	return 0;
}

/*
 * Reports the overlay plane's limits of the panel (the display overlay info
 * operation).
 *
 * Returns 0 with the limits, ENOENT for a display other than the panel (an
 * external output has no overlay), ESTALE for another generation, or what
 * the overlay answers (EOPNOTSUPP while it is not offered).
 */
static int
xe_bootfb_overlay_info(
	void *opaque,
	void *private_session,
	struct gpu_display_overlay_info *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	uint64_t generation;
	int error;

	UNUSED_PARAMETER(private_session);

	device = opaque;
	bootfb = device->bootfb;

	/* Only the panel has an overlay. */
	if (request->display_id != XE_BOOTFB_DISPLAY_ID)
		return ENOENT;

	/* Samples the generation under the lease mutex. */
	mutex_lock(&bootfb->lock);

	generation = bootfb->generation;

	mutex_unlock(&bootfb->lock);

	/* Only the current generation of the display is answered. */
	if (request->generation != generation)
		return ESTALE;

	/*
	 * Asks the overlay without the lease mutex, because its lock is taken
	 * after it.  A change of the display between the check and the answer
	 * shows in the next commit, which refuses.
	 */
	error = drv_xe_overlay_display_info(device, request);

	/* Reports the overlay's refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the limits are in the request. */
	return 0;
}

/*
 * Reports the newest presentation of the lease holder as on the screen
 * (the display wait operation).
 *
 * A presentation completed when it returned, so this never waits.
 * Returns 0 with the completed sequence, EINVAL for a session that does
 * not hold the lease or a sequence not presented yet, or EAGAIN before the
 * first presentation.
 */
static int
xe_bootfb_wait(
	void *opaque,
	void *private_session,
	struct gpu_display_wait *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	uint64_t latched;
	int external;
	int native;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* An external output's lease is the outputs'. */
	external = drv_xe_outputs_holds(device, private_session, request->lease);
	if (external)
		return drv_xe_outputs_wait(device, private_session, request);

	/* Reads the lease under its mutex. */
	mutex_lock(&bootfb->lock);

	/* Only the lease holder waits, and only for a sequence it presented. */
	if (bootfb->owner != private_session || bootfb->lease != request->lease || request->sequence > bootfb->sequence) {
		mutex_unlock(&bootfb->lock);
		return EINVAL;
	}

	/* Nothing has been presented in this lease yet. */
	if (bootfb->sequence == bootfb->lease_start) {
		mutex_unlock(&bootfb->lock);
		return EAGAIN;
	}

	/* A flipped frame is adopted once its flip latched: none yet is EAGAIN without a wait, ETIMEDOUT after one. */
	native = drv_xe_native_ready(device);
	if (native) {
		error = drv_xe_native_wait(device, request->timeout_ns, &latched);
		if (error == ETIMEDOUT) {
			mutex_unlock(&bootfb->lock);
			if (request->timeout_ns == 0U)
				return EAGAIN;
			return ETIMEDOUT;
		}
		if (error == 0)
			bootfb->present_tick = latched;
	}

	/* The newest sequence, the tick it completed at, and the generation. */
	request->completed_sequence = bootfb->sequence;
	request->present_time_ns = kern_ticks_to_ns(bootfb->present_tick);
	request->generation = bootfb->generation;

	mutex_unlock(&bootfb->lock);

	/* Succeeded: the sequence has completed. */
	return 0;
}

/*
 * Reports the device's display topology sequence (the display events
 * operation): the external outputs' hotplug moves it; the panel stays.
 * Any context.
 */
static int
xe_bootfb_events(
	void *opaque,
	void *private_session,
	uint64_t *sequence)
{
	UNUSED_PARAMETER(private_session);

	/* The outputs' sequence, 1 without them. */
	*sequence = drv_xe_outputs_sequence(opaque);

	/* Succeeded: the sequence is sampled. */
	return 0;
}

/*
 * Turns the panel off or on for the lease holder (the display power
 * operation): off and suspend turn the panel off from cold
 * (GPU_DISPLAY_POWERED_OFF), keeping what it showed; on lights it again;
 * the end of the lease turns it on.  Where the display is not driven
 * natively only the light is turned.  Returns 0, ENOENT or ESTALE for
 * another display, EBUSY for a session without the lease, EOPNOTSUPP
 * without the light, or EIO.
 */
static int
xe_bootfb_power(
	void *opaque,
	void *private_session,
	const struct gpu_display_power *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int taken;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* Another display is an external output's. */
	if (request->display_id != XE_BOOTFB_DISPLAY_ID)
		return drv_xe_outputs_power(device, private_session, request);

	/* Only the panel's current generation exists. */
	if (request->generation != xe_bootfb_generation(bootfb))
		return ESTALE;

	/* A power on lights a dark panel, which a device in D3hot cannot do: the device is awake first.  A power off touches nothing of a dark panel. */
	error = xe_bootfb_enter(device, request->state == GPU_DISPLAY_POWER_ON, &taken);
	if (error != 0)
		return error;

	/* The lease, then the light, under the lease mutex. */
	mutex_lock(&bootfb->lock);

	error = 0;
	if (bootfb->owner == NULL || bootfb->owner != private_session)
		error = EBUSY;

	/* The panel's own power; the light alone where the display is not driven natively. */
	if (error == 0) {
		error = drv_xe_native_power(device, request->state);
		if (error == ENODEV)
			error = drv_xe_backlight_power(device, request->state == GPU_DISPLAY_POWER_ON);

		/* The panel's user follows the power that is wanted now. */
		xe_bootfb_user_follow(bootfb);
	}

	mutex_unlock(&bootfb->lock);

	xe_bootfb_leave(device, taken);

	/* Reports a refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the light is as asked. */
	return 0;
}

/*
 * Reports the display's refresh boundaries (the display refresh
 * operation), counted by a virtual clock at the display's refresh.
 *
 * A zero cursor is answered at once; any other waits for a count above it,
 * at most the timeout the core bounded.  Returns 0, ENOENT for another
 * display, or ETIMEDOUT.
 */
static int
xe_bootfb_refresh(
	void *opaque,
	void *private_session,
	struct gpu_display_refresh *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	uint64_t deadline;
	uint64_t now;
	uint64_t count;
	int native;
	int error;

	UNUSED_PARAMETER(private_session);

	device = opaque;
	bootfb = device->bootfb;

	/* Another display is an external output's. */
	if (request->display_id != XE_BOOTFB_DISPLAY_ID)
		return drv_xe_outputs_refresh(device, request);

	/* The panel's own frame counter while the display is native; the virtual clock after the flips failed. */
	native = drv_xe_native_ready(device);
	if (native) {
		error = drv_xe_native_refresh(device, request->cursor, request->timeout_ns, &count);
		if (error == ETIMEDOUT)
			return ETIMEDOUT;
		if (error == 0) {
			/* The virtual clock never counts below what the panel counted. */
			mutex_lock(&bootfb->lock);

			if (count > bootfb->refresh_count)
				bootfb->refresh_count = count;

			mutex_unlock(&bootfb->lock);

			request->sequence = count;
			request->time_ns = kern_ticks_to_ns(clock_ticks());
			request->flags = 0U;
			return 0;
		}
	}

	/* Looks at the virtual clock until it passes the cursor or the time runs out. */
	deadline = clock_ticks() + kern_ns_to_ticks(request->timeout_ns);
	for (;;) {
		/* The clock's count now. */
		mutex_lock(&bootfb->lock);

		count = xe_bootfb_clock_locked(bootfb);

		mutex_unlock(&bootfb->lock);

		/* A count above the cursor (or any count for a zero cursor) is the answer. */
		if (request->cursor == 0U || count > request->cursor) {
			request->sequence = count;
			request->time_ns = kern_ticks_to_ns(clock_ticks());
			request->flags = GPU_DISPLAY_VIRTUAL_CLOCK;
			return 0;
		}

		/* The time ran out before the next boundary. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a little before looking again. */
		sched_sleep(now + kern_ms_to_ticks(XE_BOOTFB_REFRESH_POLL_MS));
	}
}

/*
 * Copies a display's EDID (the display EDID operation): the panel keeps
 * none (EOPNOTSUPP); an external output's is the one its generation's
 * probe read.
 */
static int
xe_bootfb_edid(
	void *opaque,
	void *private_session,
	struct gpu_display_edid *request)
{
	UNUSED_PARAMETER(private_session);

	/* The panel's EDID is not read. */
	if (request->display_id == XE_BOOTFB_DISPLAY_ID)
		return EOPNOTSUPP;

	/* Succeeded or not, the external output's answer. */
	return drv_xe_outputs_edid(opaque, request);
}

/*
 * Checks a cursor request's lease and generation against the copy kept
 * under the cursor lock, which the caller holds: EBUSY when the lease is
 * not this session's, ESTALE for another generation.
 */
static int
xe_bootfb_cursor_lease(
	struct xe_bootfb *bootfb,
	void *private_session,
	uint64_t lease,
	uint64_t generation)
{
	/* Only the lease holder moves the cursor. */
	if (bootfb->cursor_owner == NULL || bootfb->cursor_owner != private_session || bootfb->cursor_lease != lease)
		return EBUSY;

	/* Only the current generation of the display is served. */
	if (generation != bootfb->cursor_generation)
		return ESTALE;

	/* Succeeded: the session holds the lease. */
	return 0;
}

/*
 * Makes the copy of the lease the cursor operations check equal to the
 * lease.  The caller holds the lease mutex.
 */
static void
xe_bootfb_cursor_copy(
	struct xe_bootfb *bootfb)
{
	/* Both locks are held while the copy is written, the lease mutex first. */
	drv_xe_native_cursor_lock(bootfb->device);

	bootfb->cursor_owner = bootfb->owner;
	bootfb->cursor_lease = bootfb->lease;
	bootfb->cursor_generation = bootfb->generation;

	drv_xe_native_cursor_unlock(bootfb->device);
}

/*
 * Makes the cursor operations refuse the lease from now on, which the
 * end of a lease does before it touches the plane.  The caller holds the
 * lease mutex.
 */
static void
xe_bootfb_cursor_forget(
	struct xe_bootfb *bootfb)
{
	/* Both locks are held while the copy is written, the lease mutex first. */
	drv_xe_native_cursor_lock(bootfb->device);

	bootfb->cursor_owner = NULL;
	bootfb->cursor_lease = 0U;

	drv_xe_native_cursor_unlock(bootfb->device);
}

/*
 * Sets the cursor's image (the display cursor set operation) from the
 * session's storage the core resolved and bounded.  Returns 0, the
 * lease's error, EOPNOTSUPP without the cursor plane, or EBUSY for a
 * moment.
 */
static int
xe_bootfb_cursor_set(
	void *opaque,
	void *private_session,
	void *private_object,
	const struct gpu_display_cursor_image *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int external;
	int taken;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* An external output has no cursor plane. */
	external = drv_xe_outputs_holds(device, private_session, request->lease);
	if (external)
		return EOPNOTSUPP;

	/* A held cursor only records the image, which wakes nothing; a shown one writes its plane and has the panel's user. */
	error = xe_bootfb_enter(device, !drv_xe_display_held(device, XE_HOLD_CURSOR), &taken);
	if (error != 0)
		return error;

	/* The lease, then the image, under the cursor lock; the lease mutex is not taken, so a flip in progress is not waited for. */
	drv_xe_native_cursor_lock(device);

	error = xe_bootfb_cursor_lease(bootfb, private_session, request->lease, request->generation);
	if (error == 0)
		error = drv_xe_native_cursor_set(device, private_object, request);

	drv_xe_native_cursor_unlock(device);

	xe_bootfb_leave(device, taken);

	/* Reports a refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the cursor has the image. */
	return 0;
}

/*
 * Shows the cursor at a place (the display cursor move operation).
 * Returns 0, the lease's error, EOPNOTSUPP without the cursor plane, or
 * EINVAL without an image.
 */
static int
xe_bootfb_cursor_move(
	void *opaque,
	void *private_session,
	const struct gpu_display_cursor_move *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int external;
	int taken;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* An external output has no cursor plane. */
	external = drv_xe_outputs_holds(device, private_session, request->lease);
	if (external)
		return EOPNOTSUPP;

	/* A held cursor only records the place, which wakes nothing; a shown one writes its plane and has the panel's user. */
	error = xe_bootfb_enter(device, !drv_xe_display_held(device, XE_HOLD_CURSOR), &taken);
	if (error != 0)
		return error;

	/* The lease, then the place, under the cursor lock; the lease mutex is not taken, so a flip in progress is not waited for. */
	drv_xe_native_cursor_lock(device);

	error = xe_bootfb_cursor_lease(bootfb, private_session, request->lease, request->generation);
	if (error == 0)
		error = drv_xe_native_cursor_move(device, request->x, request->y);

	drv_xe_native_cursor_unlock(device);

	xe_bootfb_leave(device, taken);

	/* Reports a refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the cursor moves at the next vertical blank. */
	return 0;
}

/*
 * Hides the cursor (the display cursor hide operation).  Returns 0, the
 * lease's error, or EOPNOTSUPP without the cursor plane.
 */
static int
xe_bootfb_cursor_hide(
	void *opaque,
	void *private_session,
	const struct gpu_display_cursor_hide *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int external;
	int error;

	device = opaque;
	bootfb = device->bootfb;

	/* An external output has no cursor plane. */
	external = drv_xe_outputs_holds(device, private_session, request->lease);
	if (external)
		return EOPNOTSUPP;

	/* The lease, then the hide, under the cursor lock; the lease mutex is not taken, so a flip in progress is not waited for. */
	drv_xe_native_cursor_lock(device);

	error = xe_bootfb_cursor_lease(bootfb, private_session, request->lease, request->generation);
	if (error == 0)
		error = drv_xe_native_cursor_hide(device);

	drv_xe_native_cursor_unlock(device);

	/* Reports a refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the cursor is hidden from the next vertical blank. */
	return 0;
}

/* Answers the pairing query: the node renders and displays, with no companion. */
static int
xe_bootfb_device_query(
	void *opaque,
	void *private_session,
	struct gpu_device_info *request)
{
	UNUSED_PARAMETER(opaque);
	UNUSED_PARAMETER(private_session);

	/* The node is both the render device and the display. */
	request->roles = GPU_DEVICE_RENDER | GPU_DEVICE_DISPLAY;
	request->companion_id = 0U;

	/* Succeeded: the roles are filled in. */
	return 0;
}

/*
 * Answers the scanout constraints of the display: shared or copied
 * frames, BGRA or RGBA, rows on 128 bytes, starts on 128 bytes (a page
 * when the plane is flipped), any placement.
 * Returns 0, or ENOENT or ESTALE for another display.
 */
static int
xe_bootfb_constraints(
	void *opaque,
	void *private_session,
	struct gpu_scanout_constraints *request)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int native;

	UNUSED_PARAMETER(private_session);

	device = opaque;
	bootfb = device->bootfb;

	/* Another display is an external output's. */
	if (request->display_id != XE_BOOTFB_DISPLAY_ID)
		return drv_xe_outputs_constraints(device, request);

	/* Only the panel's current generation exists. */
	if (request->generation != xe_bootfb_generation(bootfb))
		return ESTALE;

	/* A shared blob and a copied frame are both taken, by the CPU or the flipped plane. */
	request->flags = GPU_SCANOUT_SHARED | GPU_SCANOUT_COPY;
	request->formats = GPU_DISPLAY_FORMAT_BGRA8888 | GPU_DISPLAY_FORMAT_RGBA8888;

	/*
	 * A linear surface of the executor, anywhere in the session's memory;
	 * a flipped plane reads a frame where it lies when it starts on a page.
	 */
	request->stride_alignment = XE_BOOTFB_IMPORT_ALIGN;
	request->offset_alignment = XE_BOOTFB_IMPORT_ALIGN;
	native = drv_xe_native_ready(device);
	if (native)
		request->offset_alignment = XE_BOOTFB_PAGE_BYTES;
	request->placement = 0U;
	request->max_dma_address = 0U;

	/* Succeeded: the constraints are filled in. */
	return 0;
}

/* Makes the CPU's write-combining view of the visible rows, in whole pages. */
static int
xe_bootfb_view(
	struct xe_bootfb *bootfb)
{
	uint64_t physical;
	uint64_t page_offset;
	void *view;
	int error;

	physical = bootfb->layout.fb_physical;

	/* The view covers the pages the visible rows touch. */
	page_offset = physical & (uint64_t)(XE_BOOTFB_PAGE_BYTES - 1U);
	bootfb->fb_view_bytes = (size_t)((page_offset + bootfb->layout.fb_bytes + XE_BOOTFB_PAGE_BYTES - 1U) & ~(uint64_t)(XE_BOOTFB_PAGE_BYTES - 1U));
	view = NULL;
	error = kern_device_map(physical - page_offset, bootfb->fb_view_bytes, KERN_DEVICE_WRITECOMBINE, &view);
	if (error != 0 || view == NULL) {
		bootfb->fb_view_bytes = 0U;
		return EIO;
	}

	/* The visible rows start at the framebuffer's offset in the first page. */
	bootfb->fb_view = view;
	bootfb->fb_cpu = (volatile uint8_t *)view + page_offset;

	/* Succeeded: the CPU can write the framebuffer. */
	return 0;
}

/*
 * Copies the frame's rows on to the framebuffer, in its order: a linear
 * frame's rows whole, a Tile4 frame's rows in runs of four pixels
 * gathered from its tiles.
 *
 * The frame is in the session's memory, which the CPU reads through the
 * direct map; when the GPU wrote it without snooping the CPU's caches, the
 * rows' lines are dropped first, so no line read before the GPU wrote
 * hides what it wrote.  The caller holds the lease mutex and has clipped
 * the extent; the core checked that a linear frame lies in the object, and
 * the export that recorded a Tile4 image that the image does.
 */
static void
xe_bootfb_copy(
	struct xe_bootfb *bootfb,
	const struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	uint32_t copy_width,
	uint32_t copy_height)
{
	const uint8_t *start;
	const uint32_t *source;
	volatile uint32_t *destination;
	uint64_t span;
	uint32_t columns;
	uint32_t row;
	uint32_t x;
	int swap;

	/* The frame's first byte in the direct map, and the bytes the copy reads: its rows, or its rows of tiles. */
	start = (const uint8_t *)frame->address + layout->offset;
	span = (uint64_t)layout->stride * copy_height;
	if (layout->tile4)
		span = (uint64_t)layout->stride * xe_image_align(copy_height, XE_TILE4_ROWS);

	/* Drops the CPU's lines of the rows the GPU wrote without snooping. */
	if (frame->write_combine != 0U)
		drv_xe_cpu_flush(start, (size_t)span);

	/* Whether the framebuffer's order is the frame's. */
	swap = drv_xe_bootfb_swap(&bootfb->layout, layout->format);

	/* Every row, top to bottom. */
	for (row = 0U; row < copy_height; row++) {
		destination = (volatile uint32_t *)(volatile void *)(bootfb->fb_cpu + (size_t)row * bootfb->layout.fb_stride_bytes);

		/* A linear row goes whole. */
		if (!layout->tile4) {
			source = (const uint32_t *)(const void *)(start + (size_t)row * layout->stride);
			drv_xe_bootfb_copy_row(destination, source, copy_width, swap);
			continue;
		}

		/* A Tile4 row goes in runs of four pixels, each from its place in the tiles. */
		for (x = 0U; x < copy_width; x += XE_TILE4_RUN_BYTES / XE_IMAGE_PIXEL_BYTES) {
			columns = copy_width - x;
			if (columns > XE_TILE4_RUN_BYTES / XE_IMAGE_PIXEL_BYTES)
				columns = XE_TILE4_RUN_BYTES / XE_IMAGE_PIXEL_BYTES;
			source = (const uint32_t *)(const void *)(start + xe_tile4_offset(layout->stride, x * XE_IMAGE_PIXEL_BYTES, row));
			drv_xe_bootfb_copy_row(destination + x, source, columns, swap);
		}
	}
}

/* Clears every visible row of the framebuffer to black, for a new lease. */
static void
xe_bootfb_clear(
	struct xe_bootfb *bootfb)
{
	volatile uint32_t *destination;
	uint32_t row;
	uint32_t column;

	/* Every pixel of every row. */
	for (row = 0U; row < bootfb->layout.height; row++) {
		destination = (volatile uint32_t *)(volatile void *)(bootfb->fb_cpu + (size_t)row * bootfb->layout.fb_stride_bytes);
		for (column = 0U; column < bootfb->layout.width; column++)
			destination[column] = 0U;
	}
}

/*
 * Reports the extent frames are shown at: the native display's (the
 * panel's own, or the firmware's) while it flips, else the framebuffer's.
 */
static void
xe_bootfb_extent(
	const struct xe_device *device,
	const struct xe_bootfb *bootfb,
	uint32_t *width,
	uint32_t *height)
{
	/* The native display's, which is 0 by 0 without it or after its flips failed. */
	drv_xe_native_extent(device, width, height);
	if (*width != 0U && *height != 0U)
		return;

	/* Succeeded: the framebuffer's. */
	*width = bootfb->width;
	*height = bootfb->height;
}

/*
 * Reads the panel's physical size from its EDID and logs it; where it is
 * not known the size stays 0 and the reason is logged.
 */
static void
xe_bootfb_read_size(
	struct xe_device *device,
	struct xe_bootfb *bootfb,
	unsigned pipe)
{
	uint32_t width_mm;
	uint32_t height_mm;
	int error;

	/* The EDID over the panel's AUX channel. */
	error = drv_xe_panel_size_mm(device, pipe, &width_mm, &height_mm);
	if (error != 0) {
		kern_logf("xe: bootfb: the panel's size is unknown (%d)\n", error);
		return;
	}

	/* Succeeded: the size is reported with the display. */
	bootfb->panel_width_mm = width_mm;
	bootfb->panel_height_mm = height_mm;
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: bootfb: the panel is %ux%u mm (the EDID)\n", (unsigned)width_mm, (unsigned)height_mm);
}

/*
 * Moves the display's generation on when the extent frames are shown at
 * or the number of modes is not the one reported with the current
 * generation (the native display's flips failed, or a change of the
 * refresh did not take), and tells the outputs, so the sessions that
 * queried before see the display changed.  Called without the lease
 * mutex.
 */
static void
xe_bootfb_sync(
	struct xe_device *device,
	struct xe_bootfb *bootfb)
{
	uint32_t refreshes[XE_NATIVE_REFRESHES];
	uint32_t width;
	uint32_t height;
	unsigned modes;
	int changed;

	/* The extent frames are shown at now. */
	xe_bootfb_extent(device, bootfb, &width, &height);

	/* Compares it, and the number of modes, with the reported ones, and takes them as the reported ones, under the lease mutex. */
	changed = 0;

	mutex_lock(&bootfb->lock);

	modes = xe_bootfb_refreshes(device, refreshes);
	if (modes == 0U)
		modes = 1U;
	if (width != bootfb->reported_width)
		changed = 1;
	if (height != bootfb->reported_height)
		changed = 1;
	if (modes != bootfb->reported_modes)
		changed = 1;
	if (changed) {
		bootfb->reported_width = width;
		bootfb->reported_height = height;
		bootfb->reported_modes = modes;
		bootfb->generation++;

		/* The cursor operations serve the new generation from here. */
		xe_bootfb_cursor_copy(bootfb);
	}

	mutex_unlock(&bootfb->lock);

	/* The outputs hear of it without the lease mutex held. */
	if (changed)
		drv_xe_outputs_panel_changed(device);
}

/*
 * Copies the refreshes the panel offers, the first the default, into
 * refreshes (XE_NATIVE_REFRESHES at most) and returns how many: 0 without
 * the native display, or after its flips failed, or without a list of
 * them.  The caller holds the lease mutex.
 */
static unsigned
xe_bootfb_refreshes(
	struct xe_device *device,
	uint32_t *refreshes)
{
	unsigned count;
	unsigned index;

	/* Only the native display, while it flips, has a list. */
	if (!drv_xe_native_ready(device))
		return 0U;

	/* The list, copied. */
	count = drv_xe_native_refresh_count(device);
	if (count > XE_NATIVE_REFRESHES)
		count = XE_NATIVE_REFRESHES;
	for (index = 0U; index < count; index++)
		refreshes[index] = drv_xe_native_refresh_at(device, index);

	/* Succeeded: the number copied. */
	return count;
}

/*
 * Reports the display's current generation, read under the lease mutex.
 */
static uint64_t
xe_bootfb_generation(
	struct xe_bootfb *bootfb)
{
	uint64_t generation;

	mutex_lock(&bootfb->lock);

	generation = bootfb->generation;

	mutex_unlock(&bootfb->lock);

	/* Succeeded: the generation. */
	return generation;
}

/*
 * Sums the copy times and logs them: the first frame alone, then every
 * XE_BOOTFB_TIMING_FRAMES frames the mean of those frames, in
 * microseconds.  The caller holds the lease mutex.
 */
static void
xe_bootfb_time(
	struct xe_bootfb *bootfb,
	uint64_t ticks,
	uint32_t width,
	uint32_t height)
{
	/* The first frame tells how long one full copy takes. */
	if (bootfb->frames == 1U) {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: bootfb: frame 1 %ux%u copy_us=%llu\n",
				width,
				height,
				(unsigned long long)kern_ticks_to_us(ticks));
		return;
	}

	/* The later frames are summed. */
	bootfb->copy_ticks += ticks;
	bootfb->timed++;

	/* Not yet a whole period. */
	if (bootfb->timed < XE_BOOTFB_TIMING_FRAMES)
		return;

	/* The period's mean, and a new period. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: bootfb: %llu frames shown, the last %u at copy_us=%llu each\n",
			(unsigned long long)bootfb->frames,
			bootfb->timed,
			(unsigned long long)(kern_ticks_to_us(bootfb->copy_ticks) / bootfb->timed));
	bootfb->copy_ticks = 0U;
	bootfb->timed = 0U;
}

/*
 * Reports the highest number of the panel that is adopted with every lower
 * one: the newest presentation or commit when its flip or update is seen
 * latched, else the number before it, which the presentation waited for
 * (none is before the lease's first); the newest number when the frames
 * are copied onto the firmware's framebuffer.  A look at the live surface,
 * without a wait.  The caller holds the lease mutex.
 */
static uint64_t
xe_bootfb_adopted_locked(
	struct xe_device *device,
	struct xe_bootfb *bootfb)
{
	uint64_t newest;
	uint64_t latched;
	int native;
	int error;

	/* The newest presentation or commit is adopted when its flip is seen latched. */
	newest = bootfb->sequence;
	native = drv_xe_native_ready(device);
	if (native) {
		error = drv_xe_native_wait(device, 0U, &latched);
		if (error == 0) {
			bootfb->present_tick = latched;
		} else if (error == ETIMEDOUT) {
			/* Not latched yet: the number before it is the one the presentation waited for, and none is before the lease's first. */
			if (newest > bootfb->lease_start)
				newest = newest - 1U;
		}
	}

	/* Succeeded: the highest adopted number. */
	return newest;
}

/*
 * Ends the current lease.  The framebuffer keeps the lease's last frame
 * until the console draws.  The console draws at once only when no frame
 * was presented, since one that stopped drawing at a flip comes back by the
 * core's return.  The caller holds the lease mutex.
 */
static void
xe_bootfb_end_lease(
	struct xe_bootfb *bootfb)
{
	/* No cursor operation reaches the native display for this lease from here on, before the plane is put back. */
	xe_bootfb_cursor_forget(bootfb);

	/* The overlay's picture comes off the planes before the plane goes back to the firmware's framebuffer. */
	drv_xe_overlay_lease_end(bootfb->device);

	/* The display shows no frame of a lease any more; a flipped plane goes back to the framebuffer, the light comes on. */
	bootfb->active = 0;
	drv_xe_native_lease_end(bootfb->device);

	/* A panel the lease turned off is turned on as a power on does; one that is lit has its light turned on. */
	if (drv_xe_native_lit(bootfb->device))
		(void)drv_xe_backlight_power(bootfb->device, 1);
	else
		(void)drv_xe_native_power(bootfb->device, GPU_DISPLAY_POWER_ON);
	xe_bootfb_user_follow(bootfb);

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: bootfb: lease %llu released after %llu frame(s) (%llu shown in all); the plane shows the firmware's framebuffer\n",
			(unsigned long long)bootfb->lease,
			(unsigned long long)(bootfb->sequence - bootfb->lease_start),
			(unsigned long long)bootfb->frames);

	/* The display is free. */
	bootfb->owner = NULL;
	bootfb->lease = 0U;

	/* The light rests when the desktop goes on on an external output alone. */
	xe_bootfb_light_follow(bootfb);

	/* What the console draws while the panel sleeps is lost with D3hot: it draws again after the wake, unless a lease comes first. */
	if (xe_bootfb_sleeping(bootfb->device))
		bootfb->text_owed = 1;

	/* The console draws its retained screen again, when a lease that showed no frame stopped it. */
	kern_text_resume();
}

/*
 * Answers whether the plane shows the firmware's framebuffer again (the
 * display console_surface operation).
 *
 * The core asks with no lease left in the system and the text console off
 * the screen.  The answer is the boot framebuffer's record when no session
 * holds the lease and the live plane registers are the firmware's (a flip
 * back that did not latch leaves them different, whatever the driver armed);
 * EBUSY otherwise.
 */
static int
xe_bootfb_console_surface(
	void *opaque,
	struct kern_boot_framebuffer *surface)
{
	struct xe_device *device;
	struct xe_bootfb *bootfb;
	int shows;

	device = opaque;
	bootfb = device->bootfb;

	/* A device without the display is not asked; it shows nothing of the boot framebuffer. */
	if (bootfb == NULL)
		return ENODEV;

	/* The lease and the registers are read together, under the lease mutex. */
	mutex_lock(&bootfb->lock);

	shows = 0;
	if (bootfb->owner == NULL && !drv_xe_display_held(device, XE_HOLD_PANEL))
		shows = drv_xe_native_shows_firmware(device);
	if (shows != 0)
		*surface = bootfb->boot;

	mutex_unlock(&bootfb->lock);

	/* Succeeded when the firmware's framebuffer is on the screen again. */
	if (shows == 0)
		return EBUSY;
	return 0;
}

/*
 * Takes the next lease value of the device, which the panel's claims and
 * the external outputs' share, so a value names one display.  The values
 * start at 1 and are never reused.
 */
static uint64_t
xe_bootfb_lease_value(
	struct xe_bootfb *bootfb)
{
	uint64_t lease;

	/* The next value, under the lease mutex. */
	mutex_lock(&bootfb->lock);

	lease = bootfb->next_lease;
	bootfb->next_lease++;

	mutex_unlock(&bootfb->lock);

	/* Succeeded: a value no lease had. */
	return lease;
}

/*
 * Reports the virtual clock's count of refresh boundaries: the boundaries
 * of the display's refresh since the clock started, never less than the
 * count reported before.  The caller holds the lease mutex.
 */
static uint64_t
xe_bootfb_clock_locked(
	struct xe_bootfb *bootfb)
{
	uint64_t ns;
	uint64_t count;

	/* The boundaries the refresh made since the clock started. */
	ns = kern_ticks_to_ns(clock_ticks());
	count = ns / XE_BOOTFB_NS_MILLIHZ * bootfb->refresh_millihz + ns % XE_BOOTFB_NS_MILLIHZ * bootfb->refresh_millihz / XE_BOOTFB_NS_MILLIHZ;

	/* The count never goes back. */
	if (count < bootfb->refresh_count)
		count = bootfb->refresh_count;
	bootfb->refresh_count = count;

	/* Succeeded: the count is current. */
	return count;
}

/*
 * ==== The device's users (rpm.h) ====
 */

/*
 * Takes the user an entry needs before it touches what a device in D3hot
 * does not answer, outside every lock.  needed is zero for an entry that
 * only records (a held display) or that finds the panel lit (a lit panel
 * has its user); *taken says whether a user was taken, for
 * xe_bootfb_leave().  Returns 0, or EIO when the device cannot wake.
 */
static int
xe_bootfb_enter(
	struct xe_device *device,
	int needed,
	int *taken)
{
	int error;

	*taken = 0;
	if (!needed)
		return 0;

	/* Wakes the device, if it sleeps. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return EIO;

	/* Succeeded: the device stays awake until the leave. */
	*taken = 1;
	return 0;
}

/* Gives back the user an entry took. */
static void
xe_bootfb_leave(
	struct xe_device *device,
	int taken)
{
	if (taken)
		drv_xe_rpm_put(&device->rpm);
}

/*
 * Makes the panel's user follow the power that is wanted: a power wanted
 * on has one (taken here, under the user of the entry that called, so it
 * does not wait), a power wanted off gives it back, which lets an idle
 * device sleep.  The caller holds the lease mutex and an entry's user.
 */
static void
xe_bootfb_user_follow(
	struct xe_bootfb *bootfb)
{
	struct xe_device *device;
	int wanted;

	device = bootfb->device;
	wanted = drv_xe_native_power_wanted(device);

	/* Gives the user back when the power is wanted off. */
	if (!wanted && bootfb->panel_user != 0) {
		bootfb->panel_user = 0;
		drv_xe_rpm_put(&device->rpm);
		return;
	}

	/* Takes the user when the power is wanted on. */
	if (wanted && bootfb->panel_user == 0) {
		if (drv_xe_rpm_get(&device->rpm) == 0)
			bootfb->panel_user = 1;
		else
			kern_logf("xe: bootfb: the panel's user of the device could not be taken\n");
	}
}

/*
 * Turns the panel's light off while no lease holds the panel and an
 * external output is lit, and on again otherwise.  The panel's pipe goes
 * on, so the way back is the light alone.  A machine without a lit
 * external output never turns its light off here.  The caller holds the
 * lease mutex; the lit output is stored atomically by its lighting and its
 * turning dark, and read without the outputs' mutex.
 */
static void
xe_bootfb_light_follow(
	struct xe_bootfb *bootfb)
{
	struct xe_device *device;
	int rests;
	int held;
	int error;

	device = bootfb->device;

	/* Without another picture the panel shows the text console, which needs the light. */
	rests = 0;
	if (bootfb->owner == NULL && device->outputs != NULL) {
		if (__atomic_load_n(&device->outputs->lit, __ATOMIC_ACQUIRE) != NULL)
			rests = 1;
	}

	/* The light is as it should be, or was tried: one that does not turn off is not asked again at every frame. */
	if (rests == bootfb->light_rests)
		return;

	/* A light that a sleep or a power off holds dark does not rest: what ends the hold turns it on. */
	held = drv_xe_display_held(device, XE_HOLD_LIGHT);
	if (rests && held)
		return;

	/* The light as the display's power request turns it; one that does not come on again still rests, so the next claim or end of a lease tries again. */
	error = drv_xe_backlight_power(device, !rests);
	if (error == EIO) {
		kern_logf("xe: bootfb: the panel's light did not turn %s\n", rests ? "off" : "on again");
		if (!rests)
			return;
	}

	/* Succeeded: whether the light rests. */
	bootfb->light_rests = rests;
}

/*
 * ==== The sleep (bootfb.h) ====
 */

/* Reports nonzero while the panel sleeps: the sleep's own hold, not a power off's. */
static int
xe_bootfb_sleeping(
	const struct xe_device *device)
{
	unsigned held;

	/* The bit is set and cleared under the lease mutex, and read atomically. */
	held = __atomic_load_n(&device->display_quiesced, __ATOMIC_SEQ_CST);

	/* Succeeded: whether the panel's bit is set. */
	if ((held & XE_HOLD_PANEL) != 0U)
		return 1;
	return 0;
}

/*
 * Records a frame the CPU would copy to the framebuffer, to be copied at
 * the wake.  The frame's pages are held until then; an earlier record is
 * let go.  The caller holds the lease mutex.
 */
static void
xe_bootfb_copy_owe(
	struct xe_bootfb *bootfb,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	uint32_t copy_width,
	uint32_t copy_height)
{
	/* The frame before is not shown any more. */
	xe_bootfb_copy_forget(bootfb);

	/* The frame's record (its object may go) and its pages. */
	bootfb->copy_frame = *frame;
	bootfb->copy_owner = drv_xe_user_object_hold(frame);
	bootfb->copy_layout = *layout;
	bootfb->copy_width = copy_width;
	bootfb->copy_height = copy_height;
	bootfb->copy_owed = 1;
}

/* Forgets the recorded frame and lets its pages go. */
static void
xe_bootfb_copy_forget(
	struct xe_bootfb *bootfb)
{
	/* Nothing recorded, nothing held. */
	if (bootfb->copy_owed == 0)
		return;

	bootfb->copy_owed = 0;
	drv_xe_user_object_let_go(bootfb->copy_owner);
	bootfb->copy_owner = NULL;
}

/* Rests the panel's display for a system sleep. */
void
drv_xe_bootfb_sleep(
	struct xe_device *device)
{
	struct xe_bootfb *bootfb;

	/* Without the display there is nothing to rest. */
	bootfb = device->bootfb;
	if (bootfb == NULL)
		return;

	/* The panel's hold is set under the lease mutex, then the native display rests. */
	mutex_lock(&bootfb->lock);

	(void)__atomic_fetch_or(&device->display_quiesced, XE_HOLD_PANEL, __ATOMIC_SEQ_CST);
	drv_xe_native_sleep(device);

	mutex_unlock(&bootfb->lock);
}

/* Wakes the panel's display after a system sleep. */
int
drv_xe_bootfb_wake(
	struct xe_device *device)
{
	struct xe_bootfb *bootfb;
	int error;

	/* Without the display there is nothing to wake. */
	bootfb = device->bootfb;
	if (bootfb == NULL)
		return 0;

	mutex_lock(&bootfb->lock);

	/* The native display first: the panel is lit again before the framebuffer is written. */
	error = drv_xe_native_wake(device);

	/* The wake turns the light of a lit panel on, so it rests no more; the external output's next frame lets it rest again. */
	bootfb->light_rests = 0;

	/* The clear a claim owed, and the last frame a failed native display copies, once each. */
	if (bootfb->clear_owed != 0) {
		bootfb->clear_owed = 0;
		xe_bootfb_clear(bootfb);
	}
	if (bootfb->copy_owed != 0) {
		xe_bootfb_copy(bootfb, &bootfb->copy_frame, &bootfb->copy_layout, bootfb->copy_width, bootfb->copy_height);
		xe_bootfb_copy_forget(bootfb);
	}

	/* The hold goes after what was recorded is written. */
	(void)__atomic_fetch_and(&device->display_quiesced, ~(unsigned)XE_HOLD_PANEL, __ATOMIC_SEQ_CST);

	/* A lease that ended while the panel slept left the console's drawing to be done again, unless a lease holds the display now. */
	if (bootfb->text_owed != 0) {
		bootfb->text_owed = 0;
		if (bootfb->owner == NULL)
			kern_text_resume();
	}

	mutex_unlock(&bootfb->lock);

	/* Succeeded: the native display's answer. */
	return error;
}
