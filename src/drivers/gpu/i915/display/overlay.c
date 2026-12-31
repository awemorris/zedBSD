/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane of the resident output: the display commit and the
 * overlay plane's limits.
 *
 * On display 13 the resident output offers one overlay plane beside its
 * primary: an NV12 picture, linear (rows of 64-byte units) or in Intel's Y
 * tiles, shown 1:1 or scaled by a pipe scaler, under the desktop or over
 * it.  The universal planes stack by their number, so a picture under the
 * desktop takes plane 1 (its CbCr half, which the chroma upsampler
 * widens) and plane 4 (its Y half), and the desktop moves to plane 2 with
 * premultiplied alpha; a picture over the desktop takes plane 2 and plane
 * 4 above the desktop on plane 1, opaque.  With no picture the desktop is
 * alone on plane 1, opaque, as before overlays existed (xd-planes.h).
 * The overlay is offered unless the build sets I915_DISPLAY_NO_OVERLAYS,
 * the presentations do not wait for the vertical blank
 * (I915_PRESENT_NO_VSYNC), or the boot gave the overlays up.
 *
 * A commit is checked and numbered under the display lease mutex, as a
 * presentation is: only the lease holder commits (EBUSY otherwise), the
 * second output's lease has no overlay (EOPNOTSUPP); every named plane is
 * checked before anything is recorded (EINVAL for a picture the planes
 * cannot show: a format other than NV12, a layout other than linear rows
 * and Y tiles, a stride or offset other than its descriptor's, an odd or
 * too narrow source, a scale out of the scaler's limits, a rectangle
 * outside the output; a hidden picture is always taken); a state whose
 * serial is not above the plane's last one is DROPPED (a claim counts
 * again from 1).  The previous update latches first (FIFO); then the
 * worker plans the planes with the desktop (the display buffer, the
 * watermarks, the running CD clock and the memory bandwidth for three
 * planes: ENOSPC when they do not carry them, nothing written), binds the
 * picture into the GGTT's display window, and writes the planes in one
 * update that lands in one frame (xd-picture.c).  The commit returns once
 * the update is armed: its number is the output's next one, adopted at the
 * vertical blank that latches it, so the adopted number it reports is
 * usually below its own.
 *
 * The pictures stay bound, up to I915_OVERLAY_SLOTS of them: the one used
 * longest ago that the planes neither show nor may still read gives its
 * place up, and a window without room is emptied of those and tried once
 * more (ENOSPC).  Each bound picture holds a share reference on its
 * backing.  A presentation of the desktop alone keeps the picture: the
 * desktop stays on its plane, with its alpha and its planned watermarks.
 * A lease's end hides the picture and the update latches before the
 * output holds the last desktop picture; the window's end does the same
 * before the output is stopped or lit again (its stop expects the desktop
 * alone on plane 1), gives every picture back, and tells the display
 * sessions that the driver took the picture off (the display events'
 * GPU_DISPLAY_EVENT_OVERLAY_LOST).  An update that never latches keeps
 * every image, refuses the lease's later commits and presentations
 * (EBUSY), and gives the overlays up for the boot (later commits naming
 * the overlay: ENOSPC).
 *
 * XXX: a picture's colour space comes from its descriptor, but nothing
 * writes it there yet, and 0 (BT.601) is what every picture says; until
 * the producer names it, 0 is shown as BT.709 limited range, which is
 * what the compositor's own NV12 composition uses, so a picture keeps its
 * colours when it moves between the overlay and the composition.
 */

#include "internal.h"
#include "display.h"
#include "head.h"
#include "overlay.h"
#include "present.h"
#include "present-direct.h"
#include "xd-bandwidth.h"
#include "xd-picture.h"
#include "xd-planes.h"

#include "../i915.h"
#include "../ggtt.h"
#include "../intel/display-regs-xd.h"
#include "../memory.h"

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>

#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Whether the overlay plane is left out (the build option
 * I915_DISPLAY_NO_OVERLAYS, default 0: it is offered on display 13), so
 * the compositor composes every picture itself.
 */
#ifndef I915_DISPLAY_NO_OVERLAYS
#define I915_DISPLAY_NO_OVERLAYS	0
#endif

/* The one overlay plane of the resident output, and the planes it takes on the pipe with the desktop. */
#define I915_OVERLAY_PLANE		1U
#define I915_OVERLAY_ACTIVE_PLANES	3U

/*
 * The largest NV12 source of an HDR plane, the narrowest NV12 source,
 * the smallest source and destination of a scaled plane (a 4:2:0 source
 * 16 by 16), and the downscale a scaler stays below each way (3).
 *
 * Values referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_hdr_plane_max_width, icl_plane_max_height, icl_plane_min_width),
 * display/skl_scaler.c (skl_update_scaler: SKL_MIN_YUV_420_SRC_W/H,
 * SKL_MIN_DST_W/H; intel_atomic_setup_scaler: the 3.0 bound).
 */
#define I915_OVERLAY_MAX_SRC_WIDTH	4096U
#define I915_OVERLAY_MAX_SRC_HEIGHT	4320U
#define I915_OVERLAY_MIN_SRC_WIDTH	20U
#define I915_OVERLAY_MIN_SRC_HEIGHT	2U
#define I915_OVERLAY_MIN_SCALED_SRC	16U
#define I915_OVERLAY_MIN_SCALED_DST	8U
#define I915_OVERLAY_DOWNSCALE		3U

/*
 * The units of a picture's layout: a linear row's stride unit, a Y tile's
 * width in bytes and its height in rows (the CbCr half starts on a row of
 * tiles), and the page a surface starts on.
 *
 * Values referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_fb.c
 * (intel_tile_width_bytes, intel_tile_height for I915_FORMAT_MOD_Y_TILED).
 */
#define I915_OVERLAY_LINEAR_UNIT	64U
#define I915_OVERLAY_TILE_WIDTH		128U
#define I915_OVERLAY_TILE_ROWS		32U
#define I915_OVERLAY_PAGE_BYTES		4096U

/*
 * The alignment of a picture's Y half in the display window, in pages: a
 * linear surface on 256 KiB, a Y-tiled one on 1 MiB.
 *
 * Values referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_fb.c
 * (intel_linear_alignment, intel_surf_alignment for I915_FORMAT_MOD_Y_TILED).
 */
#define I915_OVERLAY_ALIGN_LINEAR_PAGES	64U
#define I915_OVERLAY_ALIGN_TILED_PAGES	256U

/* How many lines the log gives to the overlay's arrangements and refusals in a boot. */
#define I915_OVERLAY_LOG_LINES		64U

static int i915_overlay_commit_locked(struct i915_device *device, void *session, void *const *objects, const struct gpu_image_descriptor *const *images, struct gpu_display_commit *request);
static int i915_overlay_check_primary(const struct gpu_display_plane_state *state, void *object, uint32_t width, uint32_t height);
static int i915_overlay_check_picture(struct i915_display *display, const struct gpu_display_plane_state *state, void *object, const struct gpu_image_descriptor *image, uint32_t width, uint32_t height, struct i915_overlay_request *picture);
static int i915_overlay_check_image(void *object, const struct gpu_display_plane_state *state, const struct gpu_image_descriptor *image, struct i915_overlay_request *picture);
static int i915_overlay_check_shape(const struct i915_overlay_request *picture, uint32_t width, uint32_t height);
static void i915_overlay_give_up(struct i915_display *display, const char *why);
static void i915_overlay_lost(struct i915_display *display);
static void i915_overlay_qgv(struct i915_display *display, struct i915_xd_planes_input *input);
static void i915_overlay_planes_request(const struct i915_overlay_request *request, uint32_t surf, struct i915_xd_planes_request *planes);
static int i915_overlay_refusal_errno(unsigned refused);
static int i915_overlay_bind(struct i915_display *display, const struct i915_overlay_request *request, struct i915_overlay_slot **bound);
static struct i915_overlay_slot *i915_overlay_victim(struct i915_display *display);
static void i915_overlay_release(struct i915_display *display, struct i915_overlay_slot *slot);
static void i915_overlay_release_unshown(struct i915_display *display);
static void i915_overlay_release_all(struct i915_display *display);
static void i915_overlay_planes_off(struct i915_display *display);
static void i915_overlay_log(struct i915_display *display, const struct i915_overlay_request *request, const struct i915_xd_planes_plan *plan, const char *what);

/*
 * Changes some planes of the resident output (the display commit
 * operation): the primary (plane 0, the desktop) and the overlay
 * (plane 1).  See the head of the file.  Returns 0 with each plane's
 * result, the record's number and the adopted number; EOPNOTSUPP for the
 * second output's lease, EBUSY for a lease not this session's or after an
 * update that never latched, ESTALE for an old generation, ENXIO for a
 * disconnected output, EINVAL for a plane the output cannot show, ENOSPC
 * when the planes do not fit the running display or the window (nothing
 * changed), or the update's error.
 */
int
drv_i915_overlay_display_commit(
	void *device,
	void *session,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	struct i915_resident_display *rd;
	int owns_head;
	int error;

	owner_device = device;
	display = owner_device->display;
	rd = &display->rd;

	/* The second output has its primary alone. */
	owns_head = drv_i915_head_owns(display, session, request->lease);
	if (owns_head)
		return EOPNOTSUPP;

	/* The commit, under the lease mutex as a presentation is. */
	drv_i915_present_lease_init(display);
	mutex_lock(&rd->mutex);

	error = i915_overlay_commit_locked(owner_device, session, objects, images, request);
	if (error != 0)
		display->overlay.refusals++;

	mutex_unlock(&rd->mutex);

	/* Reports a refused commit; nothing was recorded. */
	if (error != 0)
		return error;

	/* Succeeded: the named planes are recorded under the number. */
	return 0;
}

/*
 * Reports the overlay plane's limits on the resident output's mode (the
 * display overlay info operation): plane 1, an NV12 source of up to 4096
 * by 4320 luma pixels, shown anywhere inside the output, scaled up or
 * down.  How far down depends on the display's clock and bandwidth, which
 * a commit checks (ENOSPC).  Returns 0, ENOENT for a display that is not
 * the resident output (the second output has no overlay), ESTALE for an
 * old generation, or EINVAL for another plane or an output without the
 * overlay.
 */
int
drv_i915_overlay_display_info(
	void *device,
	void *session,
	struct gpu_display_overlay_info *request)
{
	struct i915_device *owner_device;
	struct i915_display *display;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	int resident;
	int connected;
	int available;
	int error;

	UNUSED_PARAMETER(session);

	owner_device = device;
	display = owner_device->display;

	/* The resident output of this generation; another display has no overlay. */
	error = drv_i915_display_which(display, request->display_id, request->generation, &resident, &connected);
	if (error != 0)
		return error;
	if (!resident)
		return ENOENT;

	/* Its one overlay plane, while it is offered. */
	if (request->plane != I915_OVERLAY_PLANE)
		return EINVAL;
	available = drv_i915_overlay_available(display);
	if (!available)
		return EINVAL;

	/* The output's size bounds where the picture is shown. */
	error = drv_i915_display_panel(display, &width, &height, &refresh);
	if (error != 0)
		return error;

	/* Succeeded: the limits. */
	request->max_src_width = I915_OVERLAY_MAX_SRC_WIDTH;
	request->max_src_height = I915_OVERLAY_MAX_SRC_HEIGHT;
	request->max_dst_width = width;
	request->max_dst_height = height;
	request->flags = GPU_DISPLAY_OVERLAY_SCALE_UP | GPU_DISPLAY_OVERLAY_SCALE_DOWN_X | GPU_DISPLAY_OVERLAY_SCALE_DOWN_Y;
	request->formats = GPU_DISPLAY_FORMAT_NV12;
	return 0;
}

/*
 * Tells whether the resident output offers its overlay plane now: on
 * display 13, in a build that keeps it and waits for the vertical blank,
 * until the boot gives it up.
 */
int
drv_i915_overlay_available(
	struct i915_display *display)
{
	const struct i915_xd_platform *platform;
	int waits;

	/* The build. */
	if (I915_DISPLAY_NO_OVERLAYS)
		return 0;
	waits = drv_i915_present_waits_vsync();
	if (!waits)
		return 0;

	/* Display 13 (Alder Lake-P): the planes, the scalers and the upsampler this code programs. */
	platform = display->xd.choice.platform;
	if (platform == NULL || platform->display_ver != 13U)
		return 0;

	/* Not after the boot gave it up. */
	if (display->overlay.given_up != NULL)
		return 0;

	/* Succeeded: the overlay is offered. */
	return 1;
}

/*
 * Starts a new lease's overlay, under the lease mutex: its serials count
 * from 1 again (the compositor's library numbers each lease's states from
 * 1), and no picture is recorded (the lease before hid its own).
 */
void
drv_i915_overlay_claim(
	struct i915_display *display)
{
	struct i915_overlay *overlay;
	unsigned plane;

	overlay = &display->overlay;

	/* No serial recorded for any plane. */
	for (plane = 0U; plane < 1U + GPU_DISPLAY_OVERLAY_MAX; plane++)
		overlay->serial[plane] = 0U;

	/* Succeeded: no picture recorded, and no window's end the lease has to forget. */
	overlay->recorded = 0;
	kern_memset(&overlay->record, 0, sizeof(overlay->record));
	overlay->dropped_seen = overlay->dropped;
}

/*
 * Takes the lease's overlay picture off the planes at its end, under the
 * lease mutex, before the output holds the last desktop picture for the
 * next lease: an update hides it (the desktop alone on plane 1, opaque)
 * and latches; the release's item then gives back every picture the
 * planes no longer read.  After an update that never latched nothing can
 * be written: the pictures go back at the release, and the window's end
 * turns the planes off.
 */
void
drv_i915_overlay_lease_end(
	struct i915_device *device)
{
	struct i915_display *display;
	struct i915_overlay *overlay;
	struct i915_overlay_request hide;
	int latched;
	int stuck;
	int error;

	display = device->display;
	overlay = &display->overlay;

	/* The lease records no picture from here. */
	overlay->recorded = 0;
	kern_memset(&overlay->record, 0, sizeof(overlay->record));

	/* Nothing on the planes (a window's end took it off already): nothing to hide. */
	if (!overlay->active)
		return;

	/* An update that never latched: nothing more is written. */
	stuck = drv_i915_present_stuck(display);
	if (stuck) {
		kern_logf("i915: resident display: XXX the lease ends with an update that never latched; the overlay planes are turned off at the window's end\n");
		return;
	}

	/* The picture hidden in one update, which latches before the hold. */
	kern_memset(&hide, 0, sizeof(hide));
	error = drv_i915_present_commit(device, NULL, NULL, NULL, &hide, &latched);
	if (error == 0)
		error = drv_i915_present_settle(device);
	if (error != 0)
		kern_logf("i915: resident display: XXX the overlay picture could not be hidden at the lease's end (%d)\n", error);
}

/*
 * Notes that an update armed by a commit did not latch (the presenting
 * thread's wait gave up): the overlays are given up for the boot.
 */
void
drv_i915_overlay_latch_failed(
	struct i915_display *display)
{
	/* Only an update a commit armed. */
	if (!display->overlay.armed)
		return;

	/* Succeeded: no overlay from now on. */
	display->overlay.armed = 0;
	i915_overlay_give_up(display, "an update of the planes did not latch");
}

/*
 * Shows, moves or hides the overlay picture, on the request worker inside
 * the display window, with the desktop on a new buffer (surface, at pitch
 * with byte order rgbx; pitch 0 for a panel buffer's) or on the one shown
 * (surface 0).  The planes are planned first, with the picture not yet
 * bound (a refusal binds and writes nothing: request->refused names it),
 * then the picture is bound and the update written.  Returns 0 with the
 * desktop's plane control in *plane_ctl, EINVAL or ENOSPC for a refused
 * plan, ENOSPC when the window has no room, EBUSY after an update that
 * never latched, or EIO when the screen is not lit or the update reported
 * an error.
 */
int
drv_i915_overlay_frame(
	struct i915_display *display,
	struct i915_overlay_request *request,
	uint32_t surface,
	uint32_t pitch,
	int rgbx,
	uint32_t *plane_ctl)
{
	struct i915_overlay *overlay;
	struct i915_xd_pictures *pictures;
	struct i915_xd_planes_input input;
	struct i915_xd_planes_request planes;
	struct i915_xd_planes_state next;
	struct i915_xd_picture_flip flip;
	struct i915_xd_ddb screen_ddb;
	struct i915_overlay_slot *slot;
	const struct i915_xd_planes_request *shown;
	uint32_t width;
	uint32_t height;
	unsigned refused;
	unsigned previous;
	unsigned pipe;
	int idle;
	int armed;
	int error;

	overlay = &display->overlay;
	pictures = &display->xd.pictures;
	slot = NULL;
	shown = NULL;
	request->refused = I915_XD_PLANES_OK;
	*plane_ctl = 0U;

	/* An update that latched no longer reads the picture it left. */
	idle = drv_i915_xd_picture_flip_poll(pictures, I915_XD_PICTURE_RESIDENT);
	if (idle)
		overlay->leaving_surf = 0U;

	/* The pipe's part of the plan, with the bandwidth of three active planes. */
	armed = drv_i915_xd_picture_planes_input(pictures, I915_XD_PICTURE_RESIDENT, &input, &screen_ddb, &width, &height);
	if (armed != I915_XD_PICTURE_OK)
		return EIO;
	i915_overlay_qgv(display, &input);
	pipe = pictures->screen[I915_XD_PICTURE_RESIDENT].config.pipe;

	/* The picture as the planes take it, not bound yet. */
	if (request->shown) {
		i915_overlay_planes_request(request, 0U, &planes);
		shown = &planes;
	}

	/* The plan and the words first: a refusal leaves everything as it is. */
	refused = drv_i915_xd_planes_build(&input, &screen_ddb, pipe, width, height, &overlay->state, shown, &overlay->update, &next, &overlay->plan);
	if (refused != I915_XD_PLANES_OK) {
		request->refused = refused;
		i915_overlay_log(display, request, &overlay->plan, drv_i915_xd_planes_refusal_name(refused));
		error = i915_overlay_refusal_errno(refused);
		return error;
	}

	/*
	 * A new image's cache lines go to memory first (the display reads
	 * memory, and the interface cleans what a commit names); then the
	 * picture in the display window, and its words again with its address.
	 */
	if (request->shown) {
		if (request->clean)
			drv_i915_gt_clflush((const uint8_t *)request->source->address + request->offset, (size_t)request->bytes);
		error = i915_overlay_bind(display, request, &slot);
		if (error != 0) {
			i915_overlay_log(display, request, &overlay->plan, "no room in the display window");
			return error;
		}

		i915_overlay_planes_request(request, slot->surf, &planes);
		refused = drv_i915_xd_planes_build(&input, &screen_ddb, pipe, width, height, &overlay->state, shown, &overlay->update, &next, &overlay->plan);
		if (refused != I915_XD_PLANES_OK) {
			request->refused = refused;
			error = i915_overlay_refusal_errno(refused);
			return error;
		}
	}

	/* The update, in one frame; a refusal wrote nothing. */
	armed = drv_i915_xd_picture_planes_update(pictures, I915_XD_PICTURE_RESIDENT, &overlay->update, surface, pitch, rgbx, &flip);
	if (armed == I915_XD_PICTURE_NOT_READY) {
		error = EIO;
		if (pictures->screen[I915_XD_PICTURE_RESIDENT].flip.stuck)
			error = EBUSY;
		return error;
	}

	/* The planes have the update's arrangement and picture from here (the old picture until the latch). */
	previous = overlay->state.arrangement;
	overlay->state = next;
	overlay->active = 0;
	if (next.arrangement != I915_XD_PLANES_NONE)
		overlay->active = 1;
	overlay->leaving_surf = overlay->shown_surf;
	overlay->shown_surf = 0U;
	if (slot != NULL)
		overlay->shown_surf = slot->surf;
	if (overlay->leaving_surf == overlay->shown_surf)
		overlay->leaving_surf = 0U;
	overlay->updates++;
	request->arrangement = next.arrangement;
	*plane_ctl = flip.plane_ctl;

	/* An error during the update fails it, though it is armed. */
	if (armed != I915_XD_PICTURE_OK)
		return EIO;

	/* The arrangement, when it changed, in the log. */
	if (next.arrangement != previous)
		i915_overlay_log(display, request, &overlay->plan, "armed");

	/* Succeeded: the update latches at the next vertical blank. */
	return 0;
}

/*
 * Readies the overlay for a new lighting of the resident output (the
 * request worker, at the window's start): the lit pipe shows the desktop
 * alone on plane 1, so no picture is read and every slot a window before
 * kept goes back.
 */
void
drv_i915_overlay_window_begin(
	struct i915_display *display)
{
	struct i915_overlay *overlay;

	overlay = &display->overlay;

	/* The arrangement of a lit pipe: the desktop alone on plane 1. */
	kern_memset(&overlay->state, 0, sizeof(overlay->state));
	overlay->state.desktop_plane = 1U;
	overlay->active = 0;
	overlay->shown_surf = 0U;
	overlay->leaving_surf = 0U;

	/* Succeeded: nothing reads a picture of an earlier window. */
	i915_overlay_release_all(display);
}

/*
 * Takes the picture off the planes at the window's end (the request
 * worker, before the plane leaves the frames scanned out directly and the
 * output is stopped or lit again): the desktop goes back alone on plane 1,
 * opaque, in one update that is waited for; when that cannot be written
 * or does not latch, the picture's planes and the scaler are turned off
 * directly.  Every picture goes back, and the display sessions are told
 * the driver took the picture off.
 */
void
drv_i915_overlay_window_end(
	struct i915_display *display)
{
	struct i915_overlay *overlay;
	struct i915_overlay_request hide;
	uint32_t plane_ctl;
	int error;

	overlay = &display->overlay;

	/* No picture on the planes: only the slots go back. */
	if (!overlay->active) {
		i915_overlay_release_all(display);
		return;
	}

	/* An update still armed latches first; the hiding update is then waited for. */
	error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (error == 0) {
		kern_memset(&hide, 0, sizeof(hide));
		error = drv_i915_overlay_frame(display, &hide, 0U, 0U, 0, &plane_ctl);
	}
	if (error == 0)
		error = drv_i915_xd_picture_flip_settle(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);

	/* The planes off directly when the update could not show the desktop alone. */
	if (error != 0) {
		kern_logf("i915: resident display: XXX the overlay picture could not be hidden at the window's end (%d); its planes are turned off directly\n", error);
		i915_overlay_planes_off(display);
	}

	/* Every picture back, and the sessions told the picture went. */
	overlay->dropped++;
	overlay->active = 0;
	overlay->shown_surf = 0U;
	overlay->leaving_surf = 0U;
	i915_overlay_release_all(display);
	i915_overlay_lost(display);
}

/*
 * Gives back every picture the planes neither show nor may still read,
 * for a lease's end inside the window (the release's item, after the
 * picture was hidden and that update latched).  After an update that never
 * latched every picture goes back, since the lease's end lets the images
 * go; the bindings point at scratch, so the planes read nothing of them.
 */
void
drv_i915_overlay_unshown(
	struct i915_display *display)
{
	int idle;
	int stuck;

	/* An update that latched no longer reads the picture it left. */
	idle = drv_i915_xd_picture_flip_poll(&display->xd.pictures, I915_XD_PICTURE_RESIDENT);
	if (idle)
		display->overlay.leaving_surf = 0U;

	/* After an update that never latched, every picture goes. */
	stuck = drv_i915_present_stuck(display);
	if (stuck) {
		i915_overlay_release_all(display);
		return;
	}

	/* Succeeded: only a picture the planes show stays bound. */
	i915_overlay_release_unshown(display);
}

/*
 * Checks and records a commit, the lease mutex held (see
 * drv_i915_overlay_display_commit()).
 */
static int
i915_overlay_commit_locked(
	struct i915_device *device,
	void *session,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request)
{
	struct i915_display *display;
	struct i915_resident_display *rd;
	struct i915_overlay *overlay;
	struct i915_overlay_request picture;
	struct i915_overlay_request work;
	const struct gpu_display_plane_state *state;
	const struct gpu_display_plane_state *primary;
	void *primary_object;
	uint32_t display_id;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	uint64_t generation;
	uint64_t sequence;
	uint32_t index;
	unsigned applied;
	int picture_named;
	int connected;
	int latched;
	int stuck;
	int error;

	display = device->display;
	rd = &display->rd;
	overlay = &display->overlay;

	/* Only the lease holder commits. */
	if (rd->owner != session || rd->lease != request->lease)
		return EBUSY;

	/* The resident output of this generation, still connected, and its size. */
	(void)drv_i915_display_resident_identity(display, &display_id, &generation, &connected);
	if (request->generation != generation)
		return ESTALE;
	if (!connected)
		return ENXIO;
	error = drv_i915_display_panel(display, &width, &height, &refresh);
	if (error != 0)
		return error;

	/* An update that never latched keeps the images; the lease's later records are refused. */
	stuck = drv_i915_present_stuck(display);
	if (stuck)
		return EBUSY;

	/* A window's end took the recorded picture off and gave its slot back: the record is forgotten. */
	if (overlay->dropped != overlay->dropped_seen) {
		overlay->dropped_seen = overlay->dropped;
		overlay->recorded = 0;
		kern_memset(&overlay->record, 0, sizeof(overlay->record));
	}

	/* Every named plane is checked before anything is recorded. */
	kern_memset(&picture, 0, sizeof(picture));
	picture_named = 0;
	for (index = 0U; index < request->count; index++) {
		state = &request->planes[index];
		if (state->plane == GPU_DISPLAY_PLANE_PRIMARY) {
			error = i915_overlay_check_primary(state, objects[index], width, height);
		} else if (state->plane == I915_OVERLAY_PLANE) {
			error = i915_overlay_check_picture(display, state, objects[index], images[index], width, height, &picture);
			picture_named = 1;
		} else {
			error = EINVAL;
		}
		if (error != 0)
			return error;
	}

	/* A state whose serial is not past the plane's last one is not recorded. */
	applied = 0U;
	for (index = 0U; index < request->count; index++) {
		state = &request->planes[index];
		request->planes[index].result = GPU_DISPLAY_PLANE_APPLIED;
		if (state->serial <= overlay->serial[state->plane]) {
			request->planes[index].result = GPU_DISPLAY_PLANE_DROPPED;
			continue;
		}
		applied++;
	}

	/* Nothing recorded: the output's last number and the adopted one. */
	if (applied == 0U) {
		request->sequence = rd->sequence;
		request->adopted = drv_i915_present_adopt_read(rd);
		return 0;
	}

	/* The desktop's new frame, and the picture: the committed one, or the one recorded. */
	primary = NULL;
	primary_object = NULL;
	work = overlay->record;
	for (index = 0U; index < request->count; index++) {
		state = &request->planes[index];
		if (request->planes[index].result != GPU_DISPLAY_PLANE_APPLIED)
			continue;
		if (state->plane == GPU_DISPLAY_PLANE_PRIMARY && (state->flags & GPU_DISPLAY_PLANE_IMAGE) != 0U) {
			primary = state;
			primary_object = objects[index];
		} else if (state->plane == I915_OVERLAY_PLANE && picture_named) {
			work = picture;
		}
	}

	/* The update: the previous one's latch, then this one armed by the worker. */
	error = drv_i915_present_commit(device, session, primary_object, primary, &work, &latched);
	if (error != 0)
		return error;

	/* The applied states are recorded: their serials, and the picture (none once hidden). */
	for (index = 0U; index < request->count; index++) {
		state = &request->planes[index];
		if (request->planes[index].result == GPU_DISPLAY_PLANE_APPLIED)
			overlay->serial[state->plane] = state->serial;
	}
	overlay->record = work;
	overlay->record.clean = 0;
	overlay->recorded = work.shown;
	if (!work.shown)
		kern_memset(&overlay->record, 0, sizeof(overlay->record));

	/*
	 * The record's number, adopted at the vblank that latches its update
	 * (or now, when it latched already); armed marks an update whose latch
	 * the next record's wait judges.
	 */
	sequence = drv_i915_present_record(display, latched);
	rd->lease_commits++;
	overlay->commits++;
	overlay->armed = 0;
	if (!latched)
		overlay->armed = 1;

	/* Succeeded: the number and the highest adopted one. */
	request->sequence = sequence;
	request->adopted = drv_i915_present_adopt_read(rd);
	return 0;
}

/*
 * Checks the primary's state in a commit: always shown (the desktop is
 * never hidden), never below, over the whole output unscaled, from a
 * shared frame of the whole output in a 32-bit byte order when it names
 * a new image.  Returns 0 or EINVAL.
 */
static int
i915_overlay_check_primary(
	const struct gpu_display_plane_state *state,
	void *object,
	uint32_t width,
	uint32_t height)
{
	/* The desktop is shown, never below anything. */
	if ((state->flags & GPU_DISPLAY_PLANE_SHOWN) == 0U)
		return EINVAL;
	if ((state->flags & GPU_DISPLAY_PLANE_BELOW) != 0U)
		return EINVAL;

	/* The whole output from the whole frame, unscaled. */
	if (state->src_x != 0U || state->src_y != 0U || state->src_width != width || state->src_height != height)
		return EINVAL;
	if (state->dst_x != 0U || state->dst_y != 0U || state->dst_width != width || state->dst_height != height)
		return EINVAL;

	/* A plane keeping its frame names nothing more. */
	if ((state->flags & GPU_DISPLAY_PLANE_IMAGE) == 0U)
		return 0;

	/* A new frame: a shared one, of a byte order the plane reads, at least the output's size. */
	if (object == NULL)
		return EINVAL;
	if (state->format != GPU_PIXEL_BGRA8888 && state->format != GPU_PIXEL_RGBA8888)
		return EINVAL;
	if (state->width < width || state->height < height)
		return EINVAL;

	/* Succeeded: the desktop's new frame. */
	return 0;
}

/*
 * Checks the overlay's state in a commit and makes the picture it asks
 * for: a hidden picture always (picture->shown 0); a shown one from its
 * new image (an NV12 picture with its descriptor) or from the one
 * recorded, at a source rectangle the planes and the scaler take, shown
 * inside the output.  Returns 0, EINVAL, or ENOSPC when the overlays were
 * given up.
 */
static int
i915_overlay_check_picture(
	struct i915_display *display,
	const struct gpu_display_plane_state *state,
	void *object,
	const struct gpu_image_descriptor *image,
	uint32_t width,
	uint32_t height,
	struct i915_overlay_request *picture)
{
	struct i915_overlay *overlay;
	int available;
	int error;

	overlay = &display->overlay;

	/* The plane exists while the output offers it; given up, it is the limit of the output. */
	available = drv_i915_overlay_available(display);
	if (!available) {
		if (overlay->given_up != NULL)
			return ENOSPC;
		return EINVAL;
	}

	/* A hidden picture is taken whatever its other fields say. */
	kern_memset(picture, 0, sizeof(*picture));
	if ((state->flags & GPU_DISPLAY_PLANE_SHOWN) == 0U)
		return 0;

	/* The picture: a new image, or the one recorded. */
	if ((state->flags & GPU_DISPLAY_PLANE_IMAGE) != 0U) {
		error = i915_overlay_check_image(object, state, image, picture);
		if (error != 0)
			return error;
	} else {
		if (!overlay->recorded)
			return EINVAL;
		*picture = overlay->record;
	}

	/* Where it is taken from and where it is shown. */
	picture->shown = 1;
	picture->below = 0;
	if ((state->flags & GPU_DISPLAY_PLANE_BELOW) != 0U)
		picture->below = 1;
	picture->src_x = state->src_x;
	picture->src_y = state->src_y;
	picture->src_width = state->src_width;
	picture->src_height = state->src_height;
	picture->dst_x = state->dst_x;
	picture->dst_y = state->dst_y;
	picture->dst_width = state->dst_width;
	picture->dst_height = state->dst_height;
	picture->refused = I915_XD_PLANES_OK;
	picture->arrangement = I915_XD_PLANES_NONE;

	/* A shape the planes and the scaler take. */
	error = i915_overlay_check_shape(picture, width, height);
	if (error != 0)
		return error;

	/* Succeeded: the picture to show. */
	return 0;
}

/*
 * Checks a new overlay image against its descriptor and fills the
 * picture's place: NV12 in linear rows (a stride of 64-byte units) or in
 * Y tiles (a stride of whole tiles, the CbCr half on a row of tiles), the
 * plane's stride and offset the descriptor's, its size within the
 * descriptor's, the Y half on a page; the colour space (0 shown as BT.709,
 * see the head of the file) and range.  Returns 0 or EINVAL.
 */
static int
i915_overlay_check_image(
	void *object,
	const struct gpu_display_plane_state *state,
	const struct gpu_image_descriptor *image,
	struct i915_overlay_request *picture)
{
	struct i915_gem_object *storage;
	struct i915_gem_object *source;
	uint64_t uv_offset;
	uint32_t colorspace;
	uint32_t rows;

	/* An NV12 image with the descriptor its import carried. */
	storage = object;
	if (storage == NULL || image == NULL)
		return EINVAL;
	if (state->format != GPU_PIXEL_NV12 || image->format != GPU_PIXEL_NV12)
		return EINVAL;

	/* Linear rows or Y tiles, at a stride of the layout's unit. */
	picture->tiled = 0;
	if (image->tiling == GPU_IMAGE_INTEL_TILE_Y) {
		picture->tiled = 1;
		if ((image->stride % I915_OVERLAY_TILE_WIDTH) != 0U)
			return EINVAL;
	} else if (image->tiling == GPU_IMAGE_LINEAR) {
		if ((image->stride % I915_OVERLAY_LINEAR_UNIT) != 0U)
			return EINVAL;
	} else {
		return EINVAL;
	}

	/* The plane names the descriptor's stride and offset, and no more than its picture. */
	if (state->stride != image->stride || state->offset != image->offset)
		return EINVAL;
	if (state->width > image->width || state->height > image->height)
		return EINVAL;

	/* The Y half starts on a page of the storage. */
	if ((image->offset % I915_OVERLAY_PAGE_BYTES) != 0U)
		return EINVAL;

	/* The CbCr half: where the descriptor puts it, else right after the Y half's rows. */
	uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	if (uv_offset == 0U) {
		rows = image->height;
		if (picture->tiled)
			rows = (image->height + I915_OVERLAY_TILE_ROWS - 1U) / I915_OVERLAY_TILE_ROWS * I915_OVERLAY_TILE_ROWS;
		uv_offset = (uint64_t)image->stride * rows;
	}
	if (uv_offset > UINT32_MAX)
		return EINVAL;
	if (picture->tiled && (uv_offset % ((uint64_t)image->stride * I915_OVERLAY_TILE_ROWS)) != 0U)
		return EINVAL;

	/* The backing the picture lies in, from the Y half to the storage's end. */
	source = storage;
	if (storage->alias_of != NULL)
		source = storage->alias_of;
	if (image->offset >= source->bytes)
		return EINVAL;

	/*
	 * The colour space and range; 0 (BT.601, what every picture says until
	 * its producer names one) is shown as BT.709, as the compositor's
	 * composition shows it.
	 */
	colorspace = (image->layout_parameter & GPU_IMAGE_NV12_COLORSPACE_MASK) >> GPU_IMAGE_NV12_COLORSPACE_SHIFT;
	picture->colorspace = I915_XD_PLANES_BT709;
	if (colorspace == GPU_IMAGE_NV12_BT2020)
		picture->colorspace = I915_XD_PLANES_BT2020;
	picture->full_range = 0;
	if ((image->layout_parameter & GPU_IMAGE_NV12_FULL_RANGE) != 0U)
		picture->full_range = 1;

	/* Succeeded: the picture's place; as a new image, its cache lines go to memory before the planes read it. */
	picture->clean = 1;
	picture->source = source;
	picture->offset = image->offset;
	picture->bytes = source->bytes - image->offset;
	picture->width = state->width;
	picture->height = state->height;
	picture->pitch = image->stride;
	picture->uv_offset = (uint32_t)uv_offset;
	return 0;
}

/*
 * Checks a picture's rectangles: an even source inside the picture, at
 * least 20 by 2 luma pixels and at most 4096 by 4320; a scaled one at
 * least 16 by 16 shown at least 8 by 8 and shrunk less than three times
 * each way; shown inside the output.  Returns 0 or EINVAL.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_atomic_plane.c
 * (intel_plane_check_src_coordinates), display/skl_universal_plane.c
 * (skl_plane_check, icl_plane_min_width), display/skl_scaler.c
 * (skl_update_scaler).
 */
static int
i915_overlay_check_shape(
	const struct i915_overlay_request *picture,
	uint32_t width,
	uint32_t height)
{
	int scaled;

	/* An even source of 4:2:0 samples, inside the picture. */
	if (((picture->src_x | picture->src_y | picture->src_width | picture->src_height) & 1U) != 0U)
		return EINVAL;
	if (picture->src_x > picture->width || picture->src_width > picture->width - picture->src_x)
		return EINVAL;
	if (picture->src_y > picture->height || picture->src_height > picture->height - picture->src_y)
		return EINVAL;

	/* Within what an HDR plane reads. */
	if (picture->src_width < I915_OVERLAY_MIN_SRC_WIDTH || picture->src_height < I915_OVERLAY_MIN_SRC_HEIGHT)
		return EINVAL;
	if (picture->src_width > I915_OVERLAY_MAX_SRC_WIDTH || picture->src_height > I915_OVERLAY_MAX_SRC_HEIGHT)
		return EINVAL;

	/* A scaled picture within the scaler's limits. */
	scaled = 0;
	if (picture->src_width != picture->dst_width || picture->src_height != picture->dst_height)
		scaled = 1;
	if (scaled) {
		if (picture->src_width < I915_OVERLAY_MIN_SCALED_SRC || picture->src_height < I915_OVERLAY_MIN_SCALED_SRC)
			return EINVAL;
		if (picture->dst_width < I915_OVERLAY_MIN_SCALED_DST || picture->dst_height < I915_OVERLAY_MIN_SCALED_DST)
			return EINVAL;
		if ((uint64_t)picture->src_width >= (uint64_t)picture->dst_width * I915_OVERLAY_DOWNSCALE)
			return EINVAL;
		if ((uint64_t)picture->src_height >= (uint64_t)picture->dst_height * I915_OVERLAY_DOWNSCALE)
			return EINVAL;
	}

	/* Shown inside the output. */
	if (picture->dst_x > width || picture->dst_width > width - picture->dst_x)
		return EINVAL;
	if (picture->dst_y > height || picture->dst_height > height - picture->dst_y)
		return EINVAL;

	/* Succeeded: the planes take the shape. */
	return 0;
}

/*
 * Gives the overlays up for the rest of the boot, saying why once: the
 * output no longer offers them, a commit naming the overlay is refused
 * (ENOSPC), and the display sessions are told.
 */
static void
i915_overlay_give_up(
	struct i915_display *display,
	const char *why)
{
	/* Given up already. */
	if (display->overlay.given_up != NULL)
		return;

	/* Succeeded: no overlay from now on. */
	display->overlay.given_up = why;
	kern_logf("i915: resident display: the overlay plane is given up (%s); pictures are composed from now on\n", why);
	i915_overlay_lost(display);
}

/*
 * Tells the display sessions that the driver took the overlay picture off
 * by itself (not for a commit that hid it): the display events report
 * GPU_DISPLAY_EVENT_OVERLAY_LOST and wake the polls for POLLPRI, without a
 * change of the topology.
 */
static void
i915_overlay_lost(
	struct i915_display *display)
{
	/* The core tells every open of the node. */
	drv_gpu_display_overlay_lost(display->device->gpu);
}

/*
 * Lowers the memory bandwidth a plan is checked against to the allowed
 * QGV point's for the active planes of an overlay (the desktop and both
 * halves of the picture).  A display without a description of its memory
 * keeps the bandwidth its screen was given.
 */
static void
i915_overlay_qgv(
	struct i915_display *display,
	struct i915_xd_planes_input *input)
{
	const struct i915_xd_bandwidth *bandwidth;
	const struct i915_xd_platform *platform;
	unsigned allowed;
	unsigned point;

	/* The memory's points, as the start read them. */
	bandwidth = display->rlcd.bandwidth;
	platform = display->rlcd.platform;
	if (bandwidth == NULL || platform == NULL)
		return;

	/* SAGV is kept off, which leaves exactly one point allowed. */
	allowed = drv_i915_xd_bw_allowed_points(bandwidth);
	if (allowed == 0U || (allowed & (allowed - 1U)) != 0U)
		return;

	/* Finds the one allowed point. */
	point = 0U;
	while ((allowed & (1U << point)) == 0U)
		point++;

	/* Succeeded: its bandwidth for the overlay's planes. */
	input->qgv_mbps = drv_i915_xd_bw_point_mbps(bandwidth, platform, I915_OVERLAY_ACTIVE_PLANES, point);
}

/* Makes the planes' view of a shown picture, with the Y half's GGTT address surf (0 before the picture is bound). */
static void
i915_overlay_planes_request(
	const struct i915_overlay_request *request,
	uint32_t surf,
	struct i915_xd_planes_request *planes)
{
	/* The picture's place, its rectangles, its colours. */
	kern_memset(planes, 0, sizeof(*planes));
	planes->shown = 1;
	planes->below = request->below;
	planes->tiled = request->tiled;
	planes->pitch = request->pitch;
	planes->surf = surf;
	planes->uv_offset = request->uv_offset;
	planes->src_x = request->src_x;
	planes->src_y = request->src_y;
	planes->src_width = request->src_width;
	planes->src_height = request->src_height;
	planes->dst_x = request->dst_x;
	planes->dst_y = request->dst_y;
	planes->dst_width = request->dst_width;
	planes->dst_height = request->dst_height;
	planes->colorspace = request->colorspace;
	planes->full_range = request->full_range;
}

/*
 * Reports the error a refused plan gives the commit: EINVAL for a shape
 * or words the planes cannot take, ENOSPC for what the running display
 * cannot carry (the display buffer, the CD clock, the bandwidth).
 */
static int
i915_overlay_refusal_errno(
	unsigned refused)
{
	/* A picture the planes cannot be set up for. */
	if (refused == I915_XD_PLANES_SHAPE || refused == I915_XD_PLANES_WORDS)
		return EINVAL;

	/* Succeeded: the limit of the output. */
	return ENOSPC;
}

/*
 * Finds the slot that binds a picture's pages, or binds them into a free
 * slot or the one used longest ago that the planes neither show nor may
 * still read (its binding given back first), with a share reference on
 * the picture's backing: from the page of its Y half to the backing's
 * end, aligned as its layout asks, with scratch guards on each side.  A
 * window without room gives every slot the planes do not show back and
 * is tried once more.  Returns 0 with the slot, ENOSPC when no slot or no
 * room is left, or EINVAL for pages the window cannot take.
 */
static int
i915_overlay_bind(
	struct i915_display *display,
	const struct i915_overlay_request *request,
	struct i915_overlay_slot **bound)
{
	struct i915_overlay *overlay;
	struct i915_overlay_slot *slot;
	struct i915_device *device;
	struct i915_gt_mem *gm;
	uint64_t physical;
	uint64_t surf;
	unsigned first_page;
	unsigned pages;
	unsigned align_pages;
	unsigned ggtt_page;
	unsigned index;
	int error;

	*bound = NULL;
	overlay = &display->overlay;
	device = display->device;
	gm = &device->gt.mem;

	/* The pages from the Y half's to the backing's end, aligned as the layout asks. */
	first_page = (unsigned)(request->offset / I915_OVERLAY_PAGE_BYTES);
	pages = (unsigned)((request->bytes + I915_OVERLAY_PAGE_BYTES - 1U) / I915_OVERLAY_PAGE_BYTES);
	align_pages = I915_OVERLAY_ALIGN_LINEAR_PAGES;
	if (request->tiled)
		align_pages = I915_OVERLAY_ALIGN_TILED_PAGES;
	if (pages == 0U)
		return EINVAL;

	/* The same pages of the same backing, aligned the same way, are bound already. */
	for (index = 0U; index < I915_OVERLAY_SLOTS; index++) {
		slot = &overlay->slot[index];
		if (slot->source == request->source &&
		    slot->first_page == first_page &&
		    slot->pages == pages &&
		    slot->align_pages == align_pages) {
			overlay->binds++;
			slot->used = overlay->binds;
			*bound = slot;
			return 0;
		}
	}

	/* A slot for the picture: a free one, or the oldest the planes do not read, given back. */
	slot = i915_overlay_victim(display);
	if (slot == NULL)
		return ENOSPC;
	if (slot->source != NULL) {
		overlay->evictions++;
		i915_overlay_release(display, slot);
	}

	/* The picture's pages, aligned and guarded in the display window. */
	physical = (uint64_t)request->source->run.paddr + (uint64_t)first_page * I915_OVERLAY_PAGE_BYTES;
	error = drv_i915_gt_display_bind_run(gm, physical, pages, align_pages, I915_PRESENT_DIRECT_GUARD_PAGES, &ggtt_page);

	/* A window without room is emptied of every picture the planes do not read, and tried once more. */
	if (error == ENOSPC) {
		i915_overlay_release_unshown(display);
		error = drv_i915_gt_display_bind_run(gm, physical, pages, align_pages, I915_PRESENT_DIRECT_GUARD_PAGES, &ggtt_page);
	}

	/* Reports pages the window cannot hold. */
	if (error == ENOSPC) {
		overlay->no_room++;
		return ENOSPC;
	}
	if (error != 0)
		return EINVAL;

	/* The plane's surface register holds a 32-bit GGTT address. */
	surf = (uint64_t)ggtt_page * I915_OVERLAY_PAGE_BYTES;
	if ((surf >> 32) != 0U) {
		drv_i915_gt_display_unbind_run(gm, ggtt_page, pages, I915_PRESENT_DIRECT_GUARD_PAGES);
		overlay->no_room++;
		return ENOSPC;
	}

	/* The slot's reference keeps the backing alive while the planes may read it. */
	mutex_lock(&device->mutex);

	request->source->share_refs++;

	mutex_unlock(&device->mutex);

	/* Succeeded: the slot binds the picture. */
	overlay->binds++;
	slot->source = request->source;
	slot->first_page = first_page;
	slot->pages = pages;
	slot->align_pages = align_pages;
	slot->ggtt_page = ggtt_page;
	slot->surf = (uint32_t)surf;
	slot->used = overlay->binds;
	*bound = slot;
	return 0;
}

/*
 * Chooses the slot a new picture is bound into: a free one, else the one
 * used longest ago that the planes neither show nor may still read.
 * Returns NULL when no slot is free to give up.
 */
static struct i915_overlay_slot *
i915_overlay_victim(
	struct i915_display *display)
{
	struct i915_overlay *overlay;
	struct i915_overlay_slot *slot;
	struct i915_overlay_slot *oldest;
	unsigned index;

	overlay = &display->overlay;

	/* A free slot. */
	for (index = 0U; index < I915_OVERLAY_SLOTS; index++) {
		slot = &overlay->slot[index];
		if (slot->source == NULL)
			return slot;
	}

	/* The oldest slot the planes neither show nor may still read. */
	oldest = NULL;
	for (index = 0U; index < I915_OVERLAY_SLOTS; index++) {
		slot = &overlay->slot[index];
		if (slot->surf == overlay->shown_surf || slot->surf == overlay->leaving_surf)
			continue;
		if (oldest == NULL || slot->used < oldest->used)
			oldest = slot;
	}

	/* Succeeded: the slot, or NULL. */
	return oldest;
}

/* Gives a slot's binding and its share reference back; the slot is free after it. */
static void
i915_overlay_release(
	struct i915_display *display,
	struct i915_overlay_slot *slot)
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

/* Gives back every slot the planes neither show nor may still read. */
static void
i915_overlay_release_unshown(
	struct i915_display *display)
{
	struct i915_overlay *overlay;
	struct i915_overlay_slot *slot;
	unsigned index;

	overlay = &display->overlay;

	/* Each bound slot not read. */
	for (index = 0U; index < I915_OVERLAY_SLOTS; index++) {
		slot = &overlay->slot[index];
		if (slot->source == NULL)
			continue;
		if (slot->surf == overlay->shown_surf || slot->surf == overlay->leaving_surf)
			continue;
		i915_overlay_release(display, slot);
	}
}

/* Gives back every slot: the planes read none of them any more (or read scratch once they are back). */
static void
i915_overlay_release_all(
	struct i915_display *display)
{
	unsigned index;

	/* Each bound slot. */
	for (index = 0U; index < I915_OVERLAY_SLOTS; index++)
		i915_overlay_release(display, &display->overlay.slot[index]);
}

/*
 * Turns the picture's planes and its scaler off directly, outside an
 * update, when no update could take the picture off before the window's
 * end: the output is stopped or lit again next, which turns the desktop's
 * plane off and on, and must not find the picture's planes on.
 */
static void
i915_overlay_planes_off(
	struct i915_display *display)
{
	struct i915_overlay *overlay;
	struct i915_xd_picture *pic;
	struct i915_xd_io *io;
	unsigned pipe;

	overlay = &display->overlay;
	pic = &display->xd.pictures.screen[I915_XD_PICTURE_RESIDENT];
	io = &pic->window;
	pipe = pic->config.pipe;

	/* The picture's halves off: no upsampler, a zero control word armed by a zero surface. */
	if (overlay->state.uv_plane != 0U) {
		drv_i915_xd_plane_off_noarm_n(io, pipe, overlay->state.uv_plane);
		drv_i915_xd_plane_off_arm_n(io, pipe, overlay->state.uv_plane);
	}
	if (overlay->state.y_plane != 0U) {
		drv_i915_xd_plane_off_noarm_n(io, pipe, overlay->state.y_plane);
		drv_i915_xd_plane_off_arm_n(io, pipe, overlay->state.y_plane);
	}

	/* The scaler let go. */
	if (overlay->state.scaled) {
		drv_i915_xd_io_write(io, I915_XD_PS_CTRL(pipe, overlay->state.scaler), 0U);
		drv_i915_xd_io_write(io, I915_XD_PS_WIN_POS(pipe, overlay->state.scaler), 0U);
		drv_i915_xd_io_write(io, I915_XD_PS_WIN_SZ(pipe, overlay->state.scaler), 0U);
	}

	/* Succeeded: only the desktop's plane is left, whatever its number. */
	kern_memset(&overlay->state, 0, sizeof(overlay->state));
	overlay->state.desktop_plane = 1U;
}

/*
 * Logs an update or a refusal of the overlay, while the boot's lines
 * last: the picture's shape and layout, the arrangement, and what the plan
 * found (the CD clock needed, the bandwidth, the ranges of the display
 * buffer).
 */
static void
i915_overlay_log(
	struct i915_display *display,
	const struct i915_overlay_request *request,
	const struct i915_xd_planes_plan *plan,
	const char *what)
{
	struct i915_overlay *overlay;

	overlay = &display->overlay;

	/* The boot's lines are spent. */
	if (overlay->log_lines >= I915_OVERLAY_LOG_LINES)
		return;
	overlay->log_lines++;

	/* A hidden picture says little. */
	if (!request->shown) {
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: overlay %s: hidden (update %u)\n", what, overlay->updates);
		return;
	}

	/* Succeeded: the picture and the plan. */
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: resident display: overlay %s: %ux%u %s pitch %u src %ux%u+%u+%u dst %ux%u+%u+%u %s | cdclk need %u kHz, %u MB/s, ranges %u..%u %u..%u %u..%u (update %u, evictions %u)\n",
	    what,
	    request->width,
	    request->height,
	    request->tiled ? "ytile" : "linear",
	    request->pitch,
	    request->src_width,
	    request->src_height,
	    request->src_x,
	    request->src_y,
	    request->dst_width,
	    request->dst_height,
	    request->dst_x,
	    request->dst_y,
	    request->below ? "under" : "over",
	    plan->min_cdclk_khz,
	    plan->data_mbps,
	    plan->ddb[0].start,
	    plan->ddb[0].end,
	    plan->ddb[1].start,
	    plan->ddb[1].end,
	    plan->ddb[2].start,
	    plan->ddb[2].end,
	    overlay->updates,
	    overlay->evictions);
}
