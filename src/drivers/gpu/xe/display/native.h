/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The native display of an xe node (native.c): the firmware's panel
 * taken over and its plane flipped by the driver.
 *
 * The boot framebuffer display (bootfb.c) owns the node's display
 * operations.  When the display version is driven natively and what the
 * firmware left can be taken over, it hands its presentations, waits and
 * refresh boundaries to this file, which flips the firmware's plane to
 * frames of its own: no copy into the firmware's framebuffer, no tearing,
 * and real refresh boundaries.  When a flip fails the presentations go
 * back to the copies for the rest of the boot.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_NATIVE_H
#define DRIVERS_GPU_XE_DISPLAY_NATIVE_H

#include <stdint.h>

#include "../xe.h"

struct gpu_display_cursor_image;
struct gpu_display_present;
struct xe_bootfb_layout;
struct xe_de;
struct xe_device;
struct xe_frame_layout;
struct xe_user_object;
struct xe_wm_pipe;

/* What a firmware's plane must be for the driver to take it over (drv_xe_native_check()). */
#define XE_NATIVE_TAKEN			0
#define XE_NATIVE_NO_PIPE		1
#define XE_NATIVE_PIPE_OFF		2
#define XE_NATIVE_PLANE_OFF		3
#define XE_NATIVE_PLANE_FORMAT		4
#define XE_NATIVE_PLANE_TILED		5
#define XE_NATIVE_PLANE_ROTATED		6
#define XE_NATIVE_PLANE_ASYNC		7
#define XE_NATIVE_PLANE_OFFSET		8
#define XE_NATIVE_PLANE_SIZE		9
#define XE_NATIVE_FRAMEBUFFER		10
#define XE_NATIVE_SELF_REFRESH		11
#define XE_NATIVE_STRIDE		12

/*
 * What the firmware's pipe needs to show frames of the panel's own extent
 * (drv_xe_native_panel_plan()): nothing (its source is the panel's extent
 * already), or turning its pipe scalers off so a source of the panel's
 * extent reaches the panel unscaled; otherwise why the pipe keeps the
 * firmware's source.  The last three are the native display's own: the
 * plane's part of the display buffer cannot hold the panel's watermarks,
 * the buffers of the panel's extent could not be made, or the timings
 * leave no window to switch in (drv_xe_native_evade_plan()).
 */
#define XE_PANEL_SAME			0
#define XE_PANEL_SWITCH			1
#define XE_PANEL_PLANE_SCALER		2
#define XE_PANEL_DOWNSCALE		3
#define XE_PANEL_NO_SCALER		4
#define XE_PANEL_TOO_LARGE		5
#define XE_PANEL_FILTER			6
#define XE_PANEL_COMPRESSED		7
#define XE_PANEL_NO_ROOM		8
#define XE_PANEL_NO_MEMORY		9
#define XE_PANEL_NO_WINDOW		10

/* The scalers of a pipe on display 20. */
#define XE_NATIVE_SCALERS		2U

/*
 * The largest panel extent a plane shows, in pixels.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_sdr_plane_max_width(), icl_hdr_plane_max_width() for a packed
 * format: 5120; icl_plane_max_height(): 4320).
 */
#define XE_NATIVE_PANEL_MAX_WIDTH	5120U
#define XE_NATIVE_PANEL_MAX_HEIGHT	4320U

/* The largest frame of the panel's extent, in bytes: the largest frame the display reports. */
#define XE_NATIVE_PANEL_MAX_BYTES	(64U * 1024U * 1024U)

/*
 * How long before the delayed vertical blank the panel's switch does not
 * start its writes, in microseconds, and how many times the scanline is
 * read for a line outside that window before the switch gives up.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_crtc.h (VBLANK_EVASION_TIME_US).
 */
#define XE_NATIVE_EVADE_US		100U
#define XE_NATIVE_EVADE_READS		100000U

/*
 * The first plane's watermark words in the order the panel's switch
 * writes them: the levels 0 to 5, the transition, the SAGV level and the
 * SAGV level's transition.
 */
#define XE_NATIVE_WM_TRANS		6U
#define XE_NATIVE_WM_SAGV		7U
#define XE_NATIVE_WM_SAGV_TRANS		8U
#define XE_NATIVE_WM_WORDS		9U

/* How many frames scanned out where they lie stay bound for one plane. */
#define XE_DIRECT_SLOTS			4U

/*
 * One frame a plane scans out where it lies: the pages' owner the slot
 * holds, the frame's place in it and whether it is in Tile4, the GGTT
 * address the plane is given (the frame's own range, or a Tile4 frame's
 * display page table), the table, and when it was last flipped to.
 */
struct xe_direct_slot {
	struct xe_user_object *owner;
	uint64_t offset;
	uint32_t stride;
	int tile4;
	uint64_t ggtt_address;
	struct xe_object dpt;
	uint64_t used;
};

/*
 * The frames one plane scans out where they lie (the panel's, or pipe
 * B's for an external output), and the clock of their uses.  Kept by
 * the plane's owner and used under its lock.
 */
struct xe_direct {
	struct xe_device *device;
	struct xe_direct_slot slots[XE_DIRECT_SLOTS];
	uint64_t use_clock;
};

/*
 * The registers of the firmware's pipe and plane, as read before the
 * driver writes any: what drv_xe_native_check() decides on.
 */
struct xe_native_firmware {
	unsigned pipe;
	uint32_t transcoder;
	uint32_t ddi;
	uint32_t source;
	uint32_t control;
	uint32_t stride;
	uint32_t position;
	uint32_t size;
	uint32_t surface;
	uint32_t offset;
	uint32_t psr1;
	uint32_t psr2;
	uint32_t dp2;
	uint32_t horizontal;
	uint32_t vertical;
	uint32_t vblank;
	uint32_t context_latency;
	uint32_t fbc_control;
	uint32_t scaler_control[XE_NATIVE_SCALERS];
	uint32_t scaler_position[XE_NATIVE_SCALERS];
	uint32_t scaler_size[XE_NATIVE_SCALERS];
	uint32_t scaler_vphase[XE_NATIVE_SCALERS];
	uint32_t scaler_hphase[XE_NATIVE_SCALERS];
};

/*
 * What drv_xe_native_panel_plan() decided: the decision (XE_PANEL_*),
 * the extent frames are shown at (the transcoder's active extent for
 * XE_PANEL_SWITCH, else the firmware's pipe source), the pipe source and
 * plane size words of that extent, and the scalers (bit 0 the first) the
 * switch turns off.
 */
struct xe_native_panel {
	int decision;
	uint32_t width;
	uint32_t height;
	uint32_t source;
	uint32_t plane_size;
	unsigned scalers;
};

/*
 * The scanlines the panel's switch does not start its writes on
 * (drv_xe_native_evade_plan()): min to max, inclusive, the lines just
 * before the delayed vertical blank, of a frame of vtotal lines.
 */
struct xe_native_evade {
	uint32_t vtotal;
	uint32_t min;
	uint32_t max;
};

/*
 * ==== The device (bootfb.c and device.c call these) ====
 */

/*
 * Takes the firmware's display over when the display version is driven
 * natively: reads what the firmware left, starts the display engine's
 * power and its DMC, measures the refresh, and makes the two buffers.
 * Returns 0 with the native display ready, or the reason the copies stay.
 */
int
drv_xe_native_init(
	struct xe_device *device,
	const struct xe_bootfb_layout *layout);

/* Reports nonzero while the native display flips the presentations. */
int
drv_xe_native_ready(
	const struct xe_device *device);

/*
 * Reports the display engine the native display took over (the external
 * outputs share it), or NULL without the native display.
 */
struct xe_de *
drv_xe_native_de(
	struct xe_device *device);

/*
 * Reports the extent the panel shows the lease holder's frames at: the
 * panel's own when the switch is planned (drv_xe_native_panel_plan()), else
 * the firmware's.  Without the native display, or after the flips failed,
 * both are 0 and the caller uses the firmware's framebuffer's extent.
 */
void
drv_xe_native_extent(
	const struct xe_device *device,
	uint32_t *width,
	uint32_t *height);

/* Reports the refresh the panel runs at, in millihertz. */
uint32_t
drv_xe_native_refresh_millihz(
	const struct xe_device *device);

/*
 * Holds and lets go the first plane of the panel's pipe: its watermarks,
 * its size and its surface are written by one holder at a time (the
 * panel's switch and its way back, and the display buffer's split for a
 * second pipe).  May sleep.  Without the native display both do nothing.
 */
void
drv_xe_native_plane_hold(
	struct xe_device *device);
void
drv_xe_native_plane_release(
	struct xe_device *device);

/*
 * Starts a lease: both buffers are cleared, and when the switch is
 * planned the pipe goes to the panel's extent (scalers off) showing the
 * black front buffer.  A switch whose flip does not latch fails the
 * flips (the firmware's pipe and plane are put back).
 */
void
drv_xe_native_lease_start(
	struct xe_device *device);

/*
 * Shows a frame, laid out in its object as layout says (linear rows or
 * Tile4), by flipping the plane (the caller holds the display's lease
 * lock).  Returns 0 once the flip is armed (and, for a frame scanned out
 * where it lies, latched), or EIO when the flips failed and the caller
 * copies instead.
 */
int
drv_xe_native_present(
	struct xe_device *device,
	struct xe_user_object *frame,
	const struct gpu_display_present *request,
	const struct xe_frame_layout *layout);

/*
 * Waits until the newest flip has latched, for at most timeout_ns.
 * Returns 0 with the tick it was seen latched at, ETIMEDOUT, or EIO when
 * the flips failed.
 */
int
drv_xe_native_wait(
	struct xe_device *device,
	uint64_t timeout_ns,
	uint64_t *latched_tick);

/*
 * Ends a lease: the pipe goes back to the firmware's source and scalers
 * and the plane to the firmware's framebuffer, so its picture is on the
 * screen again, and every frame scanned out where it lay is given back.
 */
void
drv_xe_native_lease_end(
	struct xe_device *device);

/*
 * Reports nonzero when the panel's plane shows the firmware's framebuffer:
 * without the native display (the plane was never moved), or when the
 * plane's live surface, control and stride, the pipe's source and the
 * scalers' controls are the ones the firmware left.
 * The live registers are read, not the surface last armed, which a failed
 * flip back also sets to the firmware's.  The caller holds the display's
 * lease mutex.
 */
int
drv_xe_native_shows_firmware(
	struct xe_device *device);

/*
 * Reports the panel's refresh boundaries: the frame count, waiting for one
 * above cursor (nonzero) for at most timeout_ns.  Returns 0, ETIMEDOUT,
 * or EIO when the flips failed.
 */
int
drv_xe_native_refresh(
	struct xe_device *device,
	uint64_t cursor,
	uint64_t timeout_ns,
	uint64_t *sequence);

/* Reports nonzero while the native display offers its cursor plane. */
int
drv_xe_native_cursor_ready(
	const struct xe_device *device);

/*
 * Sets the cursor's image from an object of the lease holder's session
 * (the core bounded the request's rows by it).  Returns 0, EOPNOTSUPP
 * without the cursor plane, or EBUSY for a moment (cursor.h).
 */
int
drv_xe_native_cursor_set(
	struct xe_device *device,
	const struct xe_user_object *object,
	const struct gpu_display_cursor_image *request);

/* Shows the cursor at (x, y).  Returns 0, EOPNOTSUPP without the cursor plane, or EINVAL without an image. */
int
drv_xe_native_cursor_move(
	struct xe_device *device,
	int32_t x,
	int32_t y);

/* Hides the cursor.  Returns 0, or EOPNOTSUPP without the cursor plane. */
int
drv_xe_native_cursor_hide(
	struct xe_device *device);

/*
 * Finds or makes the binding of a shared frame a plane of the given
 * extent reads where it lies (linear, or Tile4 through a display page
 * table), keeping the one the plane shows (armed_surface).  Returns 0
 * with the surface's GGTT address, or the reason the frame is copied
 * instead, with a phrase for the log in *refusal.
 */
int
drv_xe_direct_frame(
	struct xe_direct *direct,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	uint32_t plane_width,
	uint32_t plane_height,
	uint32_t armed_surface,
	uint32_t *surface,
	const char **refusal);

/* Frees every direct frame of a plane that reads none of them any more. */
void
drv_xe_direct_free(
	struct xe_direct *direct);

/* Gives the display back to the firmware's framebuffer and frees everything; nothing may use it any more. */
void
drv_xe_native_fini(
	struct xe_device *device);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Decides whether the firmware's pipe and plane can be taken over for a
 * framebuffer of the given extent at the given GGTT address.  Returns
 * XE_NATIVE_TAKEN or the reason.
 */
int
drv_xe_native_check(
	const struct xe_native_firmware *firmware,
	uint32_t width,
	uint32_t height,
	uint64_t ggtt_address);

/*
 * Decides how the firmware's pipe shows frames of the panel's own extent
 * (the transcoder's active extent): see XE_PANEL_* and struct
 * xe_native_panel.  Returns the decision, which is also in *panel.
 */
int
drv_xe_native_panel_plan(
	const struct xe_native_firmware *firmware,
	struct xe_native_panel *panel);

/*
 * Computes the first plane's watermark words (XE_NATIVE_WM_WORDS, in the
 * order of XE_NATIVE_WM_*) for a linear 32-bit surface of the given width
 * on the pipe, each turned off when the plane's part of plane_blocks
 * blocks cannot hold it.  Returns 0, or ENOSPC when the part cannot hold
 * level 0, or the SAGV level while the pipe has a SAGV block time (the
 * words are written either way).
 */
int
drv_xe_native_panel_wm(
	const struct xe_wm_pipe *pipe,
	uint32_t width,
	uint32_t plane_blocks,
	uint32_t *words);

/*
 * Works out the scanlines the panel's switch does not start on from the
 * firmware's transcoder (its vertical total, its active height and its set
 * context latency) and the pixel rate in kHz.  Returns 0, or EINVAL for
 * timings it cannot place the window in (a pixel rate or a total of 0, or
 * the delayed vertical blank past the total).
 */
int
drv_xe_native_evade_plan(
	const struct xe_native_firmware *firmware,
	uint32_t pixel_rate_khz,
	struct xe_native_evade *evade);

/*
 * Reports nonzero when the scanline register's value is a line the
 * switch may start its writes on (outside the evade window).
 */
int
drv_xe_native_evade_clear(
	const struct xe_native_evade *evade,
	uint32_t scanline);

/* Reports the plane's stride field for a stride in bytes, linear or in Tile4 (0 for one the plane cannot take). */
uint32_t
drv_xe_native_stride_field(
	uint32_t stride_bytes,
	int tile4);

/*
 * Reports nonzero when a frame can be scanned out where it lies: linear,
 * at least the plane's extent, its rows a whole number of 64-byte units
 * the plane can take, starting on a page, every row inside its object.
 */
int
drv_xe_native_direct_fits(
	uint32_t plane_width,
	uint32_t plane_height,
	uint64_t object_bytes,
	uint64_t offset,
	uint32_t stride,
	uint32_t width,
	uint32_t height);

/*
 * Reports nonzero when a Tile4 frame can be scanned out where it lies
 * through a display page table: at least the plane's extent, its rows of
 * tiles whole tiles across that the plane takes, starting on a tile,
 * every row of tiles inside its object.
 */
int
drv_xe_native_tile4_fits(
	uint32_t plane_width,
	uint32_t plane_height,
	uint64_t object_bytes,
	uint64_t offset,
	uint32_t stride,
	uint32_t width,
	uint32_t height);

/* Reports the bytes of the display page table that maps the pages of an image of the given bytes, whole pages. */
uint64_t
drv_xe_native_dpt_bytes(
	uint64_t image_bytes);

/*
 * Fills a display page table: one GGTT-format entry per page of the
 * image's bytes, from the bus address of its first page, with a page
 * attribute index.  Returns 0, or the encoding's EINVAL.
 */
int
drv_xe_native_dpt_fill(
	uint64_t *table,
	uint64_t bus_address,
	uint64_t image_bytes,
	unsigned pat_index);

/* Works out the refresh in millihertz from frames counted over a time in microseconds (0 when nothing was counted). */
uint32_t
drv_xe_native_refresh_from(
	uint32_t frames,
	uint64_t elapsed_us);

/* Extends the 32-bit frame counter to 64 bits after the last extended value. */
uint64_t
drv_xe_native_count_extend(
	uint64_t last,
	uint32_t counter);

#endif /* DRIVERS_GPU_XE_DISPLAY_NATIVE_H */
