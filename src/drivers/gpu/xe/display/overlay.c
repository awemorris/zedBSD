/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane of the panel (see overlay.h).
 *
 * The overlay's state, the reading and checking of a picture, the choice
 * of the slot a picture is bound into, the limits the panel reports, the
 * registers' words of a plane update, the commit that shows, moves or
 * hides a picture, and the way a picture is taken off (the lease's end,
 * the yield and the native display's failure) are made here.
 */

#include "overlay.h"

#include "de-regs.h"
#include "native.h"
#include "outputs.h"
#include "power-well.h"
#include "../image-layout.h"
#include "../session.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Whether the overlay plane is offered in this build.
 *
 * The plane is offered only in a build that defines XE_OVERLAY_ENABLE to 1
 * (CONFIG_CPPFLAGS=-DXE_OVERLAY_ENABLE=1), until it is checked on the
 * hardware; every other build never makes the overlay.
 */
#ifndef XE_OVERLAY_ENABLE
#define XE_OVERLAY_ENABLE		0
#endif

/* The panel is display 1 (bootfb.c), its one overlay plane is plane 1 (overlay.h). */
#define XE_OVERLAY_DISPLAY		1U
#define XE_OVERLAY_PLANE		1U

/* The alignment the plane's surface address needs, which the picture's offset keeps. */
#define XE_OVERLAY_SURFACE_ALIGN	4096U

/* The bytes of one page, the unit a picture's pages are bound in. */
#define XE_OVERLAY_PAGE_BYTES		4096U

/*
 * The alignment a display page table is bound on in the GGTT.
 *
 * It is the value the native display binds its own tables on (512 pages,
 * so the first entry of the table the plane reads starts on a 2 MiB
 * boundary: the plane's surface address names the table's first entry
 * shifted down by 9, which only a table that starts on that boundary can
 * give).  The native display's constant is private to it, so the same
 * value is written out here.
 */
#define XE_OVERLAY_DPT_ALIGNMENT	(512ULL * XE_OVERLAY_PAGE_BYTES)

/* What a universal plane of the pipe does in an arrangement (xe_overlay_role()). */
#define XE_OVERLAY_ROLE_NONE		0U
#define XE_OVERLAY_ROLE_DESKTOP		1U
#define XE_OVERLAY_ROLE_CHROMA		2U
#define XE_OVERLAY_ROLE_LUMA		3U

/*
 * The longest the overlay waits for an update to latch and for the
 * pipe's next frame boundary, in nanoseconds.
 *
 * It is as long as the native display's own limit for a latch, so a
 * latch that does not come fails the flips there (and answers EIO here,
 * the native display's failure having taken the planes off by itself)
 * before this wait gives up.  The wait for a frame boundary uses it too:
 * a pipe that shows no boundary in a second has stopped.
 */
#define XE_OVERLAY_LATCH_NS		1000000000ULL

/* The words of a plane's watermarks: levels 0 to XE_WM_LEVELS - 1, the transition, the SAGV level and its transition. */
#define XE_OVERLAY_WM_WORDS		(XE_WM_LEVELS + 3U)

/* The colour spaces of the input conversion's table, and the coefficients of one of them. */
#define XE_OVERLAY_COLORSPACES		3U
#define XE_OVERLAY_CSC_COEFFICIENTS	9U

/*
 * The plane's pre-offsets of the input conversion (high, medium, low), which
 * move the full-range YCbCr input to the origin the matrix expects.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c (PREOFF_YUV_TO_RGB_HI,
 * PREOFF_YUV_TO_RGB_ME, PREOFF_YUV_TO_RGB_LO).
 */
#define XE_OVERLAY_CSC_PREOFFSET_HIGH	0x1800U
#define XE_OVERLAY_CSC_PREOFFSET_MEDIUM	0x0000U
#define XE_OVERLAY_CSC_PREOFFSET_LOW	0x1800U

/*
 * The desktop's words the overlay writes again when it moves the desktop
 * to another plane: the plane's control, its stride field and its surface.
 *
 * Read with xe_overlay_desktop_now(); a value, copied, never shared.
 */
struct xe_overlay_desktop {
	uint32_t control;
	uint32_t stride;
	uint32_t surface;
};

/*
 * Where one half of a picture starts: the surface address the plane scans
 * and the plane's offset of its first sample in the surface.
 *
 * A value, copied, never shared.  The commit makes the two halves of its
 * picture.
 */
struct xe_overlay_half {
	uint32_t surface;
	uint32_t x;
	uint32_t y;
};

/*
 * A list of register writes one part of a plane update is made of.
 *
 * Kept on the caller's stack for one build; error is E2BIG once a write
 * did not fit, and later writes are then dropped.
 */
struct xe_overlay_list {
	struct xe_native_write *writes;
	unsigned count;
	int error;
};

/*
 * What the build of one plane update reads: the arrangement and picture
 * before and after, the picture's halves, the desktop's words, the pipe,
 * and the scalers the two arrangements use.
 *
 * Kept on the caller's stack for one build; nothing in it is owned.
 */
struct xe_overlay_build_state {
	const struct xe_plane_arrangement *old_plan;
	const struct xe_overlay_picture *old_picture;
	const struct xe_plane_arrangement *new_plan;
	const struct xe_overlay_picture *picture;
	const struct xe_overlay_half *luma;
	const struct xe_overlay_half *chroma;
	const struct xe_overlay_desktop *desktop;
	const struct xe_planes_pipe *pipe;
	uint32_t old_desktop_surface;
	uint32_t old_picture_surface;
	int old_scaler;
	int new_scaler;
};

/*
 * What a commit names, read and checked.
 *
 * primary and picture_state are the request's states of the primary and of
 * the overlay (NULL when the commit does not name them); their objects and
 * the overlay's descriptor are the arrays' entries for them; layout is the
 * primary's new frame (when it names an image); checked is the overlay's
 * picture the commit makes (shown 0: the commit hides it).  The two
 * applied flags are set once the serials are compared.
 *
 * Kept on the caller's stack for one commit; nothing in it is owned.
 */
struct xe_overlay_named {
	struct gpu_display_plane_state *primary;
	struct gpu_display_plane_state *picture_state;
	struct xe_user_object *primary_object;
	struct xe_user_object *picture_object;
	const struct gpu_image_descriptor *picture_image;
	struct xe_frame_layout layout;
	struct xe_overlay_picture checked;
	int primary_applied;
	int picture_applied;
};

/*
 * What one commit changes the planes to: the arrangement and the picture
 * with its halves, the desktop's words now and after, the pipe's facts the
 * plan was made on, and the surface the old picture's planes scan.
 *
 * Kept on the caller's stack for one commit; nothing in it is owned.
 */
struct xe_overlay_change {
	struct xe_plane_arrangement plan;
	struct xe_overlay_picture picture;
	struct xe_overlay_half luma;
	struct xe_overlay_half chroma;
	struct xe_overlay_desktop now;
	struct xe_overlay_desktop desktop;
	struct xe_planes_pipe pipe;
	uint32_t old_picture_surface;
};

/*
 * The input colour conversion's matrices, full-range YCbCr to full-range
 * RGB, one row of nine coefficients for each colour space, indexed by
 * GPU_IMAGE_NV12_BT601, _BT709 and _BT2020.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_program_input_csc(): input_csc_matrix, the rows of
 * DRM_COLOR_YCBCR_BT601, _BT709 and _BT2020).
 */
static const uint16_t xe_overlay_csc[XE_OVERLAY_COLORSPACES][XE_OVERLAY_CSC_COEFFICIENTS] = {
	{ 0x7af8U, 0x7800U, 0x0000U, 0x8b28U, 0x7800U, 0x9ac0U, 0x0000U, 0x7800U, 0x7dd8U },
	{ 0x7c98U, 0x7800U, 0x0000U, 0x9ef8U, 0x7800U, 0xac00U, 0x0000U, 0x7800U, 0x7ed8U },
	{ 0x7bc8U, 0x7800U, 0x0000U, 0x8928U, 0x7800U, 0xaa88U, 0x0000U, 0x7800U, 0x7f10U }
};

static int xe_overlay_offered(struct xe_overlay *overlay);
static int xe_overlay_picture_bytes(const struct gpu_image_descriptor *image, uint64_t uv_offset, uint64_t *bytes);
static int xe_overlay_shape_check(const struct xe_overlay_picture *picture, uint32_t pipe_width, uint32_t pipe_height);
static unsigned xe_overlay_slot_find(struct xe_overlay *overlay, const struct xe_user_object *owner, uint64_t offset, uint64_t bytes, int tile4);
static int xe_overlay_bind(struct xe_overlay *overlay, const struct xe_user_object *owner, uint64_t offset, uint64_t bytes, int tile4, struct xe_overlay_slot *slot);
static int xe_overlay_slot_take(struct xe_overlay *overlay, struct xe_user_object *object, uint64_t offset, uint64_t bytes, int tile4, unsigned *index);
static int xe_overlay_halves(const struct xe_overlay_slot *slot, const struct xe_overlay_picture *picture, struct xe_overlay_half *luma, struct xe_overlay_half *chroma);
static int xe_overlay_check_primary(const struct gpu_display_plane_state *state, struct xe_user_object *object, uint32_t width, uint32_t height, struct xe_frame_layout *layout);
static int xe_overlay_check_picture(const struct xe_overlay *overlay, const struct gpu_display_plane_state *state, struct xe_user_object *object, const struct gpu_image_descriptor *image, uint32_t width, uint32_t height, struct xe_overlay_picture *picture);
static int xe_overlay_fits(const struct xe_planes_pipe *pipe, const struct xe_plane_arrangement *plan);
static int xe_overlay_compressing(struct xe_overlay *overlay);
static int xe_overlay_named_read(const struct xe_overlay *overlay, void *const *objects, const struct gpu_image_descriptor *const *images, struct gpu_display_commit *request, uint32_t width, uint32_t height, struct xe_overlay_named *named);
static void xe_overlay_serials(const struct xe_overlay *overlay, struct xe_overlay_named *named, unsigned *applied);
static void xe_overlay_results(const struct xe_overlay_named *named);
static uint64_t xe_overlay_picture_surface(const struct xe_overlay *overlay, const struct xe_overlay_picture *picture);
static int xe_overlay_commit_bind(struct xe_overlay *overlay, const struct xe_overlay_named *named, struct xe_overlay_picture *picture);
static int xe_overlay_commit_plan(struct xe_overlay *overlay, const struct xe_overlay_named *named, struct xe_overlay_change *change);
static int xe_overlay_commit_desktop(struct xe_overlay *overlay, const struct xe_overlay_named *named, struct xe_overlay_change *change);
static int xe_overlay_write(struct xe_overlay *overlay, const struct xe_native_plane_update *update, int unseen);
static int xe_overlay_change_two(struct xe_overlay *overlay, const struct xe_overlay_change *change);
static int xe_overlay_change_write(struct xe_overlay *overlay, const struct xe_overlay_change *change);
static int xe_overlay_commit_locked(struct xe_overlay *overlay, void *const *objects, const struct gpu_image_descriptor *const *images, struct gpu_display_commit *request, int *recorded);
static int xe_overlay_commit_held(struct xe_overlay *overlay, void *const *objects, const struct gpu_image_descriptor *const *images, struct gpu_display_commit *request, int *recorded);
static void xe_overlay_slot_free(struct xe_overlay *overlay, struct xe_overlay_slot *slot);
static void xe_overlay_slots_free(struct xe_overlay *overlay);
static unsigned xe_overlay_role(const struct xe_plane_arrangement *plan, unsigned plane);
static unsigned xe_overlay_surface_at(const struct xe_plane_arrangement *plan, unsigned plane);
static void xe_overlay_part(const struct xe_plane_arrangement *plan, const struct xe_planes_pipe *pipe, unsigned plane, uint32_t *start, uint32_t *end);
static int xe_overlay_scaler_of(const struct xe_plane_arrangement *plan);
static int xe_overlay_order(const struct xe_plane_arrangement *old_plan, const struct xe_plane_arrangement *new_plan, const struct xe_planes_pipe *pipe, unsigned *order, unsigned *count);
static void xe_overlay_put(struct xe_overlay_list *list, uint32_t offset, uint32_t value);
static uint32_t xe_overlay_at(unsigned plane, uint32_t offset);
static uint32_t xe_overlay_scale(uint32_t source, uint32_t destination);
static uint32_t xe_overlay_phase_word(uint32_t source, uint32_t destination);
static void xe_overlay_scaler_phases(const struct xe_overlay_build_state *state, struct xe_overlay_list *list, int scaler);
static void xe_overlay_scaler_block(const struct xe_overlay_build_state *state, struct xe_overlay_list *list, int scaler);
static void xe_overlay_scaler_detach(struct xe_overlay_list *list, int scaler);
static uint32_t xe_overlay_surface_new(const struct xe_overlay_build_state *state, unsigned plane);
static uint32_t xe_overlay_surface_old(const struct xe_overlay_build_state *state, unsigned plane);
static uint32_t xe_overlay_control_word(const struct xe_overlay_build_state *state, unsigned plane);
static void xe_overlay_geometry(const struct xe_overlay_build_state *state, struct xe_overlay_list *list, unsigned plane);
static void xe_overlay_colour(const struct xe_overlay_build_state *state, struct xe_overlay_list *list, unsigned plane);
static void xe_overlay_watermarks(struct xe_overlay_list *list, unsigned plane, const struct xe_planes_wm *wm);
static void xe_overlay_noarm(const struct xe_overlay_build_state *state, struct xe_overlay_list *list, unsigned plane);
static void xe_overlay_disarm(struct xe_overlay_list *list, unsigned plane);
static void xe_overlay_arm(const struct xe_overlay_build_state *state, struct xe_overlay_list *list, unsigned plane);
static unsigned xe_overlay_latch_pick(const struct xe_overlay_build_state *state, const unsigned *order, unsigned count, uint32_t *surface, int *unseen);
static int xe_overlay_build(const struct xe_plane_arrangement *old_plan, const struct xe_overlay_picture *old_picture, uint32_t old_desktop_surface, uint32_t old_picture_surface, const struct xe_plane_arrangement *new_plan, const struct xe_overlay_picture *picture, const struct xe_overlay_half *luma, const struct xe_overlay_half *chroma, const struct xe_overlay_desktop *desktop, const struct xe_planes_pipe *pipe, struct xe_native_plane_update *update, int *unseen);
static void xe_overlay_desktop_now(struct xe_overlay *overlay, unsigned plane, struct xe_overlay_desktop *desktop);
static void xe_overlay_none(const struct xe_plane_arrangement *old_plan, struct xe_plane_arrangement *none);
static int xe_overlay_frame_wait(struct xe_overlay *overlay);
static int xe_overlay_write_none(struct xe_overlay *overlay);
static int xe_overlay_take_off(struct xe_overlay *overlay, int tell, int settle);
static void xe_overlay_failed_locked(struct xe_overlay *overlay);

/*
 * Makes the panel's overlay once the native display is ready.
 */
int
drv_xe_overlay_init(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	struct xe_de *de;
	struct xe_planes_pipe pipe;
	uint32_t compression;
	const char *compression_text;
	int error;

	/* Leaves the overlay out of a build that does not offer it, so every other function finds none. */
	if (XE_OVERLAY_ENABLE == 0) {
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: overlay: off in this build (XE_OVERLAY_ENABLE)\n");
		return ENODEV;
	}

	/* The overlay needs the native display's engine. */
	de = drv_xe_native_de(device);
	if (de == NULL)
		return ENODEV;

	/*
	 * The panel's pipe must be one the planes can be planned for: pipe A
	 * with a cursor plane, whose window the native display can write in.
	 * Without that no commit could be written, so no overlay is made.
	 */
	error = drv_xe_native_planes_pipe(device, &pipe);
	if (error != 0) {
		kern_logf("xe: overlay: the panel's pipe has no overlay plane\n");
		return ENODEV;
	}

	/* Allocates the overlay, which starts with no picture, no slot and no serial. */
	overlay = kern_calloc(1U, sizeof(*overlay));
	if (overlay == NULL)
		return ENOMEM;

	/* Initializes the lock that orders the overlay's changes. */
	overlay->device = device;
	(void)mutex_init(&overlay->lock, LOCK_RANK_DEVICE, "xe overlay");

	/* Publishes the overlay to the device. */
	device->overlay = overlay;

	/*
	 * Tells whether the frame buffer compressor runs now: it compresses the
	 * frames of the first plane, and the pictures the overlay shows next to
	 * it are composed while it does.
	 */
	compression = drv_xe_de_read(de, XE_DE_FBC_CONTROL);
	compression_text = "off";
	if ((compression & XE_DE_FBC_ENABLE) != 0U)
		compression_text = "on (pictures are composed while it is)";
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: overlay: the panel's overlay plane is ready (%u slots; frame buffer compression %s)\n",
			XE_OVERLAY_SLOTS,
			compression_text);

	/* Succeeded: the overlay is ready, nothing is written to the hardware. */
	return 0;
}

/*
 * Forgets the overlay when the device stops.
 */
void
drv_xe_overlay_fini(
	struct xe_device *device)
{
	struct xe_overlay *overlay;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* The lease ended before this, so no picture is on the planes. */
	if (overlay->record.shown != 0 || overlay->arrangement.count != 0U)
		kern_logf("xe: overlay: XXX stopped with a picture on the planes\n");

	/* Gives every slot back; nothing else holds the overlay, so no lock is taken. */
	xe_overlay_slots_free(overlay);

	/* Forgets the overlay. */
	device->overlay = NULL;
	kern_free(overlay);
}

/*
 * Keeps the GPU framework's handle of the node.
 */
void
drv_xe_overlay_publish(
	struct xe_device *device,
	struct drv_gpu_device *gpu)
{
	struct xe_overlay *overlay;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* Keeps the handle the lost pictures are told through. */
	mutex_lock(&overlay->lock);

	overlay->gpu = gpu;

	mutex_unlock(&overlay->lock);
}

/*
 * Reports nonzero when the panel offers its overlay plane now.
 */
int
drv_xe_overlay_available(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	int offered;

	/* Without the overlay nothing is offered. */
	overlay = device->overlay;
	if (overlay == NULL)
		return 0;

	/* Asks whether the plane is offered now. */
	mutex_lock(&overlay->lock);

	offered = xe_overlay_offered(overlay);

	mutex_unlock(&overlay->lock);

	/* Succeeded: whether the plane is offered. */
	return offered;
}

/*
 * Starts a new lease's overlay.
 */
void
drv_xe_overlay_claim(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	unsigned index;
	int give_back;
	int firmware;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* Starts the lease's overlay from nothing. */
	mutex_lock(&overlay->lock);

	/* Every plane's serials count from the new lease's first state. */
	for (index = 0U;
	     index < 1U + GPU_DISPLAY_OVERLAY_MAX;
	     index++)
		overlay->serial[index] = 0U;

	/* The last lease's end took its picture off; a record that is left is a fault in that end. */
	if (overlay->arrangement.count != 0U || overlay->record.shown != 0)
		kern_logf("xe: overlay: XXX a new lease found the last one's picture state; it is forgotten\n");

	/* Forgets the last lease's picture and arrangement. */
	kern_memset(&overlay->record, 0, sizeof(overlay->record));
	kern_memset(&overlay->arrangement, 0, sizeof(overlay->arrangement));

	/*
	 * Gives the slots back, except after the native display failed while the
	 * planes may still read them: they are given back only once the plane
	 * shows the firmware's framebuffer again.
	 */
	give_back = 1;
	if (overlay->given_up != NULL) {
		firmware = drv_xe_native_shows_firmware(device);
		if (firmware == 0)
			give_back = 0;
	}
	if (give_back)
		xe_overlay_slots_free(overlay);

	mutex_unlock(&overlay->lock);
}

/*
 * Changes the planes of the panel (the display commit operation).
 *
 * Checks the named states, drops the ones whose serial is old, binds a new
 * picture, plans and writes the planes in one update (two when the change
 * does not fit one), waits when asked, and records the states.  overlay.h
 * says what is given and returned.
 */
int
drv_xe_overlay_display_commit(
	struct xe_device *device,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request,
	int *recorded)
{
	struct xe_overlay *overlay;
	int offered;
	int error;

	/* Nothing is recorded until the commit says so. */
	*recorded = 0;

	/* Without the overlay nothing is offered. */
	overlay = device->overlay;
	if (overlay == NULL)
		return EOPNOTSUPP;

	/* Changes the planes under the lock, so the offer and the change agree. */
	mutex_lock(&overlay->lock);

	offered = xe_overlay_offered(overlay);
	error = EOPNOTSUPP;
	if (offered) {
		/* While the panel is held for a sleep or a power off the states are checked and recorded as applied, and nothing is written. */
		if (drv_xe_display_held(device, XE_HOLD_PANEL))
			error = xe_overlay_commit_held(overlay, objects, images, request, recorded);
		else
			error = xe_overlay_commit_locked(overlay, objects, images, request, recorded);

		/* A commit that was refused counts as one. */
		if (error == EINVAL || error == ENOSPC)
			overlay->refusals++;
	}

	mutex_unlock(&overlay->lock);

	/* A commit that failed recorded nothing. */
	if (error != 0) {
		*recorded = 0;
		return error;
	}

	/* Succeeded: *recorded tells whether a state was recorded. */
	return 0;
}

/*
 * Takes the picture off the planes at a lease's end.
 *
 * The caller holds the lease mutex, so no presentation or commit runs
 * while the planes are rewritten.  The sessions are not told: the lease
 * is over.  The slots are given back when the picture came off and the
 * pipe showed one frame boundary after it; when it could not be taken off
 * (which does not happen) they are kept for the next claim or the stop,
 * which give them back, because the planes may still read them.
 */
void
drv_xe_overlay_lease_end(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	struct xe_output *lit;
	int settle;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/*
	 * The output that is lit, if any.  A lit external output holds the
	 * power demand's words it saved when it came up, which carry the clock
	 * of that moment, so the CD clock is not lowered while one is lit.
	 */
	lit = NULL;
	if (device->outputs != NULL)
		lit = __atomic_load_n(&device->outputs->lit, __ATOMIC_ACQUIRE);
	settle = 0;
	if (lit == NULL)
		settle = 1;

	/* Takes the picture off the planes. */
	mutex_lock(&overlay->lock);

	/* A held panel shows no picture and has no plane to write: the slots go back and nothing else is written. */
	if (drv_xe_display_held(device, XE_HOLD_PANEL)) {
		xe_overlay_slots_free(overlay);
		kern_memset(&overlay->record, 0, sizeof(overlay->record));
		kern_memset(&overlay->arrangement, 0, sizeof(overlay->arrangement));
		overlay->commit_held = 0U;
		mutex_unlock(&overlay->lock);
		return;
	}

	(void)xe_overlay_take_off(overlay, 0, settle);

	/*
	 * Forgets the picture and the arrangement even when the picture did
	 * not come off: the native display's end of the lease turns planes 2 to
	 * 5 off and writes the first plane's own words back, so none of the
	 * overlay's words is left, and the next lease's first commit starts
	 * from nothing.
	 */
	kern_memset(&overlay->record, 0, sizeof(overlay->record));
	kern_memset(&overlay->arrangement, 0, sizeof(overlay->arrangement));

	mutex_unlock(&overlay->lock);
}

/*
 * Reports the overlay plane's limits.
 */
int
drv_xe_overlay_display_info(
	struct xe_device *device,
	struct gpu_display_overlay_info *request)
{
	struct xe_overlay *overlay;
	uint32_t width;
	uint32_t height;
	int offered;
	int error;

	/* Without the overlay the plane is not offered. */
	overlay = device->overlay;
	if (overlay == NULL)
		return EOPNOTSUPP;

	/* Answers under the lock, so the answer and the offer agree. */
	mutex_lock(&overlay->lock);

	offered = xe_overlay_offered(overlay);
	error = 0;
	if (!offered) {
		/* The plane is not offered now. */
		error = EOPNOTSUPP;
	} else if (request->display_id != XE_OVERLAY_DISPLAY || request->plane != XE_OVERLAY_PLANE) {
		/* The panel's one overlay plane is the only one named. */
		error = ENOENT;
	} else {
		/* The source limits of the plane, the panel's extent, and what the scaler and the stacking allow. */
		drv_xe_native_extent(device, &width, &height);
		request->max_src_width = XE_PLANES_NV12_MAX_WIDTH;
		request->max_src_height = XE_PLANES_MAX_HEIGHT;
		request->max_dst_width = width;
		request->max_dst_height = height;
		request->flags = GPU_DISPLAY_OVERLAY_SCALE_UP |
				 GPU_DISPLAY_OVERLAY_SCALE_DOWN_X |
				 GPU_DISPLAY_OVERLAY_SCALE_DOWN_Y |
				 GPU_DISPLAY_OVERLAY_BELOW;
		request->formats = GPU_DISPLAY_FORMAT_NV12;
	}

	mutex_unlock(&overlay->lock);

	/* Reports the limits, or why there are none. */
	if (error != 0)
		return error;

	/* Succeeded: the request holds the limits. */
	return 0;
}

/*
 * Takes the picture off by itself before an external output is lit.
 *
 * The caller holds the lease mutex (the outputs take it before they ask),
 * so no presentation or commit runs while the planes are rewritten.
 */
void
drv_xe_overlay_yield(
	struct xe_device *device)
{
	struct xe_overlay *overlay;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* Takes the picture off the planes and tells the sessions that showed one. */
	mutex_lock(&overlay->lock);

	(void)xe_overlay_take_off(overlay, 1, 1);

	mutex_unlock(&overlay->lock);
}

/*
 * Takes the overlay's planes off when the native display fails.
 *
 * The native display already turned planes 2 to 5 off by itself and waited
 * for that to latch, so this writes no register.  The failure comes from
 * the native display's calls made under the overlay's lock (a commit's
 * update, the removal's update and wait) as well as from outside it, so the
 * lock is taken only when the caller does not hold it.
 */
void
drv_xe_overlay_native_failed(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	int owned;

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* Asks whether this thread's call is inside the overlay's own. */
	owned = mutex_owned(&overlay->lock);

	/* Takes the lock when the caller does not hold it. */
	if (!owned)
		mutex_lock(&overlay->lock);

	xe_overlay_failed_locked(overlay);

	if (!owned)
		mutex_unlock(&overlay->lock);
}

/*
 * Reads the overlay picture a commit names and checks it.
 */
int
drv_xe_overlay_picture_read(
	const struct gpu_display_plane_state *state,
	const struct gpu_image_descriptor *image,
	uint64_t object_bytes,
	uint32_t pipe_width,
	uint32_t pipe_height,
	struct xe_overlay_picture *picture)
{
	uint64_t bytes;
	uint64_t uv_offset;
	uint64_t luma_bytes;
	uint32_t colorspace;
	int tile4;
	int error;

	/* Starts from no picture, so a refusal leaves nothing behind. */
	kern_memset(picture, 0, sizeof(*picture));

	/* A commit's picture has the descriptor its import carried. */
	if (image == NULL)
		return EINVAL;

	/* Only NV12. */
	if (image->format != GPU_PIXEL_NV12)
		return EINVAL;

	/* A layout parameter of the bits the node knows, and a colour space it names. */
	if ((image->layout_parameter & ~GPU_IMAGE_NV12_KNOWN_MASK) != 0U)
		return EINVAL;
	colorspace = (image->layout_parameter & GPU_IMAGE_NV12_COLORSPACE_MASK) >> GPU_IMAGE_NV12_COLORSPACE_SHIFT;
	if (colorspace > GPU_IMAGE_NV12_BT2020)
		return EINVAL;

	/* The picture's extent is the state's, and the layout does not read outside the descriptor's. */
	if (state->width == 0U || state->height == 0U)
		return EINVAL;
	if (state->width > image->width || state->height > image->height)
		return EINVAL;

	/* The plane's stride and offset are the descriptor's, and its surface lies on a page. */
	if (state->stride != image->stride || state->offset != image->offset)
		return EINVAL;
	if ((image->offset % XE_OVERLAY_SURFACE_ALIGN) != 0U)
		return EINVAL;

	/* Reads where the CbCr rows lie as the descriptor's tiling says. */
	if (image->tiling == GPU_IMAGE_INTEL_TILE_4) {
		/* Tile4: the CbCr offset the parameter gives, in whole tile rows (the bytes call checks it). */
		tile4 = 1;
		uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	} else if (image->tiling == GPU_IMAGE_LINEAR) {
		/* Linear: rows of a pitch the plane takes, the CbCr half where the parameter puts it. */
		tile4 = 0;
		if (image->stride == 0U ||
		    (image->stride % 64U) != 0U ||
		    image->stride < state->width)
			return EINVAL;

		/* The Y rows are the descriptor's height; a CbCr offset of 0 packs the CbCr half right after them. */
		luma_bytes = (uint64_t)image->stride * image->height;
		uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
		if (uv_offset == 0U)
			uv_offset = luma_bytes;
	} else {
		/* Another tiling is not one the plane scans. */
		return EINVAL;
	}

	/* The picture ends where its CbCr rows end, or where its Y rows do if they end later. */
	error = xe_overlay_picture_bytes(image, uv_offset, &bytes);
	if (error != 0)
		return EINVAL;

	/* The picture lies inside its object; the sum cannot wrap. */
	if (image->offset > UINT64_MAX - bytes)
		return EINVAL;
	if (image->offset + bytes > object_bytes)
		return EINVAL;

	/* A picture that is read is a picture to show; the commit decides whether it is hidden. */
	picture->shown = 1;
	if ((state->flags & GPU_DISPLAY_PLANE_BELOW) != 0U)
		picture->below = 1;

	/* How the picture lies: the plane's pitch, the CbCr half's place, the extent. */
	picture->tile4 = tile4;
	picture->pitch = image->stride;
	picture->uv_offset = uv_offset;
	picture->width = state->width;
	picture->height = state->height;

	/* Where the picture is taken from and where it is shown. */
	picture->src_x = state->src_x;
	picture->src_y = state->src_y;
	picture->src_width = state->src_width;
	picture->src_height = state->src_height;
	picture->dst_x = state->dst_x;
	picture->dst_y = state->dst_y;
	picture->dst_width = state->dst_width;
	picture->dst_height = state->dst_height;

	/* The source and the destination are ones the plane and its scaler take; a refusal leaves no picture. */
	error = xe_overlay_shape_check(picture, pipe_width, pipe_height);
	if (error != 0) {
		kern_memset(picture, 0, sizeof(*picture));
		return EINVAL;
	}

	/*
	 * A colour space of 0 (BT.601) is shown as BT.709, as the i915 display
	 * does, so the picture's colours agree with those a compositor makes
	 * when it composes the same picture on the GPU.
	 */
	picture->colorspace = GPU_IMAGE_NV12_BT709;
	if (colorspace == GPU_IMAGE_NV12_BT2020)
		picture->colorspace = GPU_IMAGE_NV12_BT2020;
	if ((image->layout_parameter & GPU_IMAGE_NV12_FULL_RANGE) != 0U)
		picture->full_range = 1;

	/* Succeeded: the picture to show; its slot is not chosen yet. */
	return 0;
}

/*
 * Picks the slot a new picture is bound into.
 */
unsigned
drv_xe_overlay_slot_pick(
	const struct xe_overlay_slot *slots,
	uint64_t shown,
	uint64_t leaving)
{
	unsigned index;
	unsigned best;

	/* Takes the free slot with the lowest index. */
	for (index = 0U;
	     index < XE_OVERLAY_SLOTS;
	     index++) {
		if (slots[index].owner == NULL)
			return index;
	}

	/* Otherwise takes the slot used least long ago that the planes neither show nor may still read. */
	best = XE_OVERLAY_SLOTS;
	for (index = 0U;
	     index < XE_OVERLAY_SLOTS;
	     index++) {
		/* An address of 0 names no surface. */
		if (slots[index].ggtt_address != 0U &&
		    (slots[index].ggtt_address == shown ||
		     slots[index].ggtt_address == leaving))
			continue;

		/* A slot used earlier than the best one so far wins; a tie keeps the lower index. */
		if (best == XE_OVERLAY_SLOTS || slots[index].used < slots[best].used)
			best = index;
	}

	/* Succeeded: the slot to give up, or XE_OVERLAY_SLOTS when every slot is shown or leaving. */
	return best;
}

/*
 * Reports nonzero when the plane is offered now; the caller holds the lock.
 *
 * Whether an external output is lit is read from the outputs without their
 * mutex, which this lock is taken after: the outputs write it before they
 * ask the overlay to yield, so a commit after the yield sees it.
 */
static int
xe_overlay_offered(
	struct xe_overlay *overlay)
{
	struct xe_device *device;
	struct xe_output *lit;
	int ready;

	device = overlay->device;

	/* The overlays were given up for the boot. */
	if (overlay->given_up != NULL)
		return 0;

	/* The plane is offered while the native display flips the panel's frames. */
	ready = drv_xe_native_ready(device);
	if (!ready)
		return 0;

	/* A lit external output takes half of the display buffer, so the plane is not offered. */
	if (device->outputs != NULL) {
		lit = __atomic_load_n(&device->outputs->lit, __ATOMIC_ACQUIRE);
		if (lit != NULL)
			return 0;
	}

	/* Succeeded: the plane is offered. */
	return 1;
}

/*
 * Unbinds a slot's picture (and its display page table) and lets its pages go.
 */
static void
xe_overlay_slot_free(
	struct xe_overlay *overlay,
	struct xe_overlay_slot *slot)
{
	int error;

	/* A free slot holds nothing. */
	if (slot->owner == NULL)
		return;

	/* The binding goes; a binding that does not go keeps the pages for good. */
	if (slot->tile4) {
		drv_xe_object_destroy(overlay->device, &slot->dpt);
		error = 0;
		if (slot->dpt.allocated != 0U)
			error = EBUSY;
	} else {
		error = drv_xe_ggtt_unbind(overlay->device, slot->ggtt_address);
	}
	if (error != 0) {
		kern_logf("xe: overlay: XXX a picture's binding could not be removed: %d; its pages are kept\n", error);
	} else {
		drv_xe_user_object_let_go(slot->owner);
	}

	/* The slot is free; a table that could not be removed is kept for good. */
	kern_memset(slot, 0, sizeof(*slot));
}

/*
 * Gives back every slot's picture.
 */
static void
xe_overlay_slots_free(
	struct xe_overlay *overlay)
{
	unsigned index;

	/* Each slot in use. */
	for (index = 0U;
	     index < XE_OVERLAY_SLOTS;
	     index++)
		xe_overlay_slot_free(overlay, &overlay->slot[index]);
}

/*
 * Reports what a plane does in an arrangement.
 *
 * An arrangement the overlay has not written yet (count 0: after the
 * init, a claim or the lease's end) is the firmware's: the desktop alone
 * on plane 1.
 */
static unsigned
xe_overlay_role(
	const struct xe_plane_arrangement *plan,
	unsigned plane)
{
	/* The firmware's arrangement has the desktop on plane 1 and nothing else. */
	if (plan->count == 0U) {
		if (plane == 1U)
			return XE_OVERLAY_ROLE_DESKTOP;
		return XE_OVERLAY_ROLE_NONE;
	}

	/* Compares the plane with the planes the arrangement names. */
	if (plane == plan->desktop_plane)
		return XE_OVERLAY_ROLE_DESKTOP;
	if (plane == plan->chroma_plane)
		return XE_OVERLAY_ROLE_CHROMA;
	if (plane == plan->luma_plane)
		return XE_OVERLAY_ROLE_LUMA;

	/* The plane is off. */
	return XE_OVERLAY_ROLE_NONE;
}

/*
 * Finds the surface of an arrangement that a plane scans; XE_PLANES_MAX
 * when the plane scans none.
 */
static unsigned
xe_overlay_surface_at(
	const struct xe_plane_arrangement *plan,
	unsigned plane)
{
	unsigned index;

	/* Looks for the surface whose plane this is. */
	for (index = 0U;
	     index < plan->count;
	     index++) {
		if (plan->surface[index].plane == plane)
			return index;
	}

	/* The plane scans no surface. */
	return XE_PLANES_MAX;
}

/*
 * Reports a plane's part [start, end) of the display buffer in an
 * arrangement; [0, 0) for a plane that is off.
 */
static void
xe_overlay_part(
	const struct xe_plane_arrangement *plan,
	const struct xe_planes_pipe *pipe,
	unsigned plane,
	uint32_t *start,
	uint32_t *end)
{
	unsigned index;

	/* The firmware's arrangement gives the first plane the pipe's whole share. */
	if (plan->count == 0U) {
		*start = 0U;
		*end = 0U;
		if (plane == 1U) {
			*start = pipe->ddb_start;
			*end = pipe->ddb_end;
		}
		return;
	}

	/* The part of the surface the plane scans, if it scans one. */
	index = xe_overlay_surface_at(plan, plane);
	if (index == XE_PLANES_MAX) {
		*start = 0U;
		*end = 0U;
		return;
	}
	*start = plan->ddb_start[index];
	*end = plan->ddb_end[index];
}

/*
 * Reports the scaler an arrangement binds, XE_PLANES_NO_SCALER for the
 * firmware's arrangement (whose zeroed scaler field would name scaler 0).
 */
static int
xe_overlay_scaler_of(
	const struct xe_plane_arrangement *plan)
{
	/* The firmware's arrangement has no scaler. */
	if (plan->count == 0U)
		return XE_PLANES_NO_SCALER;

	/* An arrangement the planes made names its own. */
	return plan->scaler;
}

/*
 * Decides the order the planes are written in so that no plane's new part
 * of the display buffer overlaps a part another plane still has.
 *
 * Planes turned off go first (their parts become empty); then a plane whose
 * new part overlaps no other plane's current part, the lowest number first.
 * When none is left (a cycle of parts that move into each other), the
 * rest follow in the order of their numbers and the parts may overlap for
 * one frame.  *order holds *count plane numbers.  Reports 1 when the parts
 * may overlap, else 0.
 */
static int
xe_overlay_order(
	const struct xe_plane_arrangement *old_plan,
	const struct xe_plane_arrangement *new_plan,
	const struct xe_planes_pipe *pipe,
	unsigned *order,
	unsigned *count)
{
	unsigned remaining[XE_PLANES_PIPE_PLANES + 1U];
	unsigned cut[XE_PLANES_PIPE_PLANES + 1U];
	uint32_t current_start[XE_PLANES_PIPE_PLANES + 1U];
	uint32_t current_end[XE_PLANES_PIPE_PLANES + 1U];
	uint32_t new_start[XE_PLANES_PIPE_PLANES + 1U];
	uint32_t new_end[XE_PLANES_PIPE_PLANES + 1U];
	unsigned plane;
	unsigned other;
	unsigned picked;
	unsigned left;
	unsigned old_role;
	unsigned new_role;
	int clash;
	int overlap;

	/* Starts from each plane's current part and its new one; a plane that is off in both is not written. */
	left = 0U;
	for (plane = 0U;
	     plane <= XE_PLANES_PIPE_PLANES;
	     plane++) {
		remaining[plane] = 0U;
		cut[plane] = 0U;
		current_start[plane] = 0U;
		current_end[plane] = 0U;
		new_start[plane] = 0U;
		new_end[plane] = 0U;
	}
	for (plane = 1U;
	     plane <= XE_PLANES_PIPE_PLANES;
	     plane++) {
		xe_overlay_part(old_plan, pipe, plane, &current_start[plane], &current_end[plane]);
		xe_overlay_part(new_plan, pipe, plane, &new_start[plane], &new_end[plane]);
		old_role = xe_overlay_role(old_plan, plane);
		new_role = xe_overlay_role(new_plan, plane);
		if (old_role != XE_OVERLAY_ROLE_NONE || new_role != XE_OVERLAY_ROLE_NONE) {
			remaining[plane] = 1U;
			left++;
		}
		if (new_role == XE_OVERLAY_ROLE_NONE)
			cut[plane] = 1U;
	}

	/* Picks the planes one at a time. */
	*count = 0U;
	overlap = 0;
	while (left != 0U) {
		picked = 0U;

		/* A plane that is turned off goes first, and its part becomes empty. */
		for (plane = 1U;
		     plane <= XE_PLANES_PIPE_PLANES && picked == 0U;
		     plane++) {
			if (remaining[plane] != 0U && cut[plane] != 0U)
				picked = plane;
		}
		if (picked != 0U) {
			current_start[picked] = 0U;
			current_end[picked] = 0U;
		}

		/* Otherwise a plane whose new part overlaps no other plane's current part. */
		for (plane = 1U;
		     plane <= XE_PLANES_PIPE_PLANES && picked == 0U;
		     plane++) {
			if (remaining[plane] == 0U)
				continue;
			clash = 0;
			for (other = 1U;
			     other <= XE_PLANES_PIPE_PLANES;
			     other++) {
				if (other == plane)
					continue;
				if (new_start[plane] < current_end[other] && current_start[other] < new_end[plane])
					clash = 1;
			}
			if (!clash)
				picked = plane;
		}
		if (picked != 0U) {
			current_start[picked] = new_start[picked];
			current_end[picked] = new_end[picked];
		}

		/* No plane can go without an overlap: the rest follow in the order of their numbers. */
		if (picked == 0U) {
			overlap = 1;
			for (plane = 1U;
			     plane <= XE_PLANES_PIPE_PLANES;
			     plane++) {
				if (remaining[plane] != 0U) {
					order[*count] = plane;
					(*count)++;
				}
			}
			break;
		}

		/* Writes the picked plane at this place. */
		order[*count] = picked;
		(*count)++;
		remaining[picked] = 0U;
		left--;
	}

	/* Reports whether the parts may overlap for a frame. */
	return overlap;
}

/*
 * Adds one register write to a list; a list that is full keeps E2BIG and
 * drops this and later writes.
 */
static void
xe_overlay_put(
	struct xe_overlay_list *list,
	uint32_t offset,
	uint32_t value)
{
	/* An earlier write did not fit. */
	if (list->error != 0)
		return;

	/* The list is full. */
	if (list->count >= XE_NATIVE_UPDATE_WRITES) {
		list->error = E2BIG;
		return;
	}

	/* Appends the write. */
	list->writes[list->count].offset = offset;
	list->writes[list->count].value = value;
	list->count++;
}

/* Reports the offset of a register of pipe A's plane (the first plane's offset plus the plane's distance). */
static uint32_t
xe_overlay_at(
	unsigned plane,
	uint32_t offset)
{
	/* The registers of plane n lie XE_DE_PLANE_DISTANCE bytes further for each plane before it. */
	return offset + XE_DE_PLANE_AT(0U, plane);
}

/*
 * Reports the scale of a source size over a destination size in 16.16:
 * a shrunk picture's is rounded up, an enlarged one's down.
 *
 * Procedure referenced: Linux 6.12.5 drivers/gpu/drm/drm_rect.c
 * (drm_calc_scale()).  Linux 6.18.67 is thought to use the same
 * expression; that was not checked.
 */
static uint32_t
xe_overlay_scale(
	uint32_t source,
	uint32_t destination)
{
	uint64_t fixed;
	uint64_t scale;

	/* The source in 16.16 against the destination in whole pixels. */
	fixed = (uint64_t)source << 16;
	if (fixed > ((uint64_t)destination << 16))
		scale = (fixed + destination - 1U) / destination;
	else
		scale = fixed / destination;

	/* The scale in 16.16. */
	return (uint32_t)scale;
}

/*
 * Makes a scaler's phase word for a source and a destination size along
 * one axis: the initial phase of the CbCr and luma samples, with the sign
 * folded into the field and the trip bit set for a phase of 0 or more.  The
 * Y phase, which a plane with a chroma upsampler does not use, is 0.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_scaler_calc_phase(): the
 * initial phase -0x8000 plus half the scale, the field's shift by 2 and
 * its mask, the trip).
 */
static uint32_t
xe_overlay_phase_word(
	uint32_t source,
	uint32_t destination)
{
	int32_t phase;
	uint32_t scale;
	uint32_t trip;

	/* The phase of the first sample for this scale. */
	scale = xe_overlay_scale(source, destination);
	phase = -0x8000 + (int32_t)(scale / 2U);

	/* A negative phase is written as its 17-bit complement; a phase of 0 or more sets the trip bit. */
	trip = 0U;
	if (phase < 0)
		phase += 0x10000;
	else
		trip = XE_DE_SCALER_PHASE_TRIP;

	/* The Y phase is 0, and the other field takes the phase. */
	return (((uint32_t)phase >> 2) & XE_DE_SCALER_PHASE_MASK) | trip;
}

/* Writes a scaler's vertical and horizontal initial phases for the new picture. */
static void
xe_overlay_scaler_phases(
	const struct xe_overlay_build_state *state,
	struct xe_overlay_list *list,
	int scaler)
{
	uint32_t base;
	uint32_t word;

	/* The scaler's registers lie XE_DE_SCALER_STRIDE bytes apart. */
	base = (uint32_t)scaler * XE_DE_SCALER_STRIDE;

	/* The vertical phase comes from the heights, the horizontal one from the widths, both in luma pixels. */
	word = xe_overlay_phase_word(state->picture->src_height, state->picture->dst_height);
	xe_overlay_put(list, XE_DE_SCALER_VPHASE + base, word);
	word = xe_overlay_phase_word(state->picture->src_width, state->picture->dst_width);
	xe_overlay_put(list, XE_DE_SCALER_HPHASE + base, word);
}

/*
 * Writes a scaler's block for the new picture, in the order the scaler
 * is programmed: the control bound to the chroma plane, the phases (when
 * the last arrangement used this scaler too; otherwise they were written
 * before the window), the window's position and its size.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_program_plane_scaler()).
 */
static void
xe_overlay_scaler_block(
	const struct xe_overlay_build_state *state,
	struct xe_overlay_list *list,
	int scaler)
{
	uint32_t base;
	uint32_t word;

	/* The scaler's registers lie XE_DE_SCALER_STRIDE bytes apart. */
	base = (uint32_t)scaler * XE_DE_SCALER_STRIDE;

	/* Turns the scaler on, bound to the plane of the picture's CbCr half. */
	word = XE_DE_SCALER_ENABLE | (state->new_plan->chroma_plane << XE_DE_SCALER_BINDING_SHIFT);
	xe_overlay_put(list, XE_DE_SCALER_CONTROL + base, word);

	/* The phases belong in the window when the scaler was on already. */
	if (state->old_scaler == scaler)
		xe_overlay_scaler_phases(state, list, scaler);

	/* Where the picture is shown on the pipe, and its size. */
	word = (state->picture->dst_x << 16) | state->picture->dst_y;
	xe_overlay_put(list, XE_DE_SCALER_POSITION + base, word);
	word = (state->picture->dst_width << 16) | state->picture->dst_height;
	xe_overlay_put(list, XE_DE_SCALER_SIZE + base, word);
}

/*
 * Writes the words that turn a scaler off.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_detach_scaler(): the
 * control, the position and the size written 0).
 */
static void
xe_overlay_scaler_detach(
	struct xe_overlay_list *list,
	int scaler)
{
	uint32_t base;

	/* The scaler's registers lie XE_DE_SCALER_STRIDE bytes apart. */
	base = (uint32_t)scaler * XE_DE_SCALER_STRIDE;

	/* Clears the control, the position and the size. */
	xe_overlay_put(list, XE_DE_SCALER_CONTROL + base, 0U);
	xe_overlay_put(list, XE_DE_SCALER_POSITION + base, 0U);
	xe_overlay_put(list, XE_DE_SCALER_SIZE + base, 0U);
}

/* Reports the surface word a plane scans after the update (0 for a plane that is off). */
static uint32_t
xe_overlay_surface_new(
	const struct xe_overlay_build_state *state,
	unsigned plane)
{
	unsigned role;

	/* Each role scans the surface of its own source. */
	role = xe_overlay_role(state->new_plan, plane);
	if (role == XE_OVERLAY_ROLE_DESKTOP)
		return state->desktop->surface & XE_DE_PLANE_SURFACE_MASK;
	if (role == XE_OVERLAY_ROLE_CHROMA)
		return state->chroma->surface;
	if (role == XE_OVERLAY_ROLE_LUMA)
		return state->luma->surface;

	/* A plane that is off has no surface. */
	return 0U;
}

/* Reports the surface word a plane scanned before the update (0 for a plane that was off). */
static uint32_t
xe_overlay_surface_old(
	const struct xe_overlay_build_state *state,
	unsigned plane)
{
	unsigned role;

	/* The desktop's surface was read from the plane; the picture's halves share the slot's address. */
	role = xe_overlay_role(state->old_plan, plane);
	if (role == XE_OVERLAY_ROLE_DESKTOP)
		return state->old_desktop_surface & XE_DE_PLANE_SURFACE_MASK;
	if (role == XE_OVERLAY_ROLE_CHROMA || role == XE_OVERLAY_ROLE_LUMA)
		return state->old_picture_surface;

	/* A plane that was off had no surface. */
	return 0U;
}

/* Makes the control word that turns a plane on for its role. */
static uint32_t
xe_overlay_control_word(
	const struct xe_overlay_build_state *state,
	unsigned plane)
{
	unsigned role;
	uint32_t word;

	/* The desktop keeps the plane's control it was on with. */
	role = xe_overlay_role(state->new_plan, plane);
	if (role == XE_OVERLAY_ROLE_DESKTOP)
		return state->desktop->control | XE_DE_PLANE_ENABLE;

	/* A picture's half is NV12 in the picture's tiling; the Y half is marked. */
	word = XE_DE_PLANE_ENABLE | XE_DE_PLANE_FORMAT_NV12;
	if (state->picture->tile4)
		word |= XE_DE_PLANE_TILING_4;
	else
		word |= XE_DE_PLANE_TILING_LINEAR;
	if (role == XE_OVERLAY_ROLE_LUMA)
		word |= XE_DE_PLANE_Y_HALF;

	/* The control of the CbCr half or the Y half. */
	return word;
}

/*
 * Writes the words of a plane that place and size its surface: the stride,
 * the position, the size, the colour key (only when the plane's role
 * changed), and the offset.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm(): the order of the stride, the position, the
 * size, the key and the offset; link_nv12_planes() in intel_plane.c: the
 * Y plane takes the CbCr plane's destination and the scaler does not
 * move to it).
 */
static void
xe_overlay_geometry(
	const struct xe_overlay_build_state *state,
	struct xe_overlay_list *list,
	unsigned plane)
{
	unsigned role;
	unsigned old_role;
	uint32_t word;
	uint32_t width;
	uint32_t height;
	uint32_t position;

	/* The plane's role now and before. */
	role = xe_overlay_role(state->new_plan, plane);
	old_role = xe_overlay_role(state->old_plan, plane);

	/* The stride is the desktop's own or the picture's. */
	if (role == XE_OVERLAY_ROLE_DESKTOP)
		word = state->desktop->stride;
	else
		word = drv_xe_native_stride_field(state->picture->pitch, state->picture->tile4);
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_STRIDE), word);

	/*
	 * The desktop is at the pipe's origin.  The CbCr half is at the
	 * picture's place unless the scaler places it, and the Y half is
	 * always at the picture's place.
	 */
	position = (state->picture->dst_y << XE_DE_PLANE_Y_SHIFT) | state->picture->dst_x;
	word = position;
	if (role == XE_OVERLAY_ROLE_DESKTOP)
		word = 0U;
	if (role == XE_OVERLAY_ROLE_CHROMA && state->new_scaler >= 0)
		word = 0U;
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_POSITION), word);

	/* The size counts from 0: the pipe's for the desktop, the picture's luma source for both halves. */
	width = state->picture->src_width;
	height = state->picture->src_height;
	if (role == XE_OVERLAY_ROLE_DESKTOP) {
		width = state->pipe->width;
		height = state->pipe->height;
	}
	word = ((height - 1U) << XE_DE_PLANE_Y_SHIFT) | (width - 1U);
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_SIZE), word);

	/* A plane that changed its role gets no colour key and an opaque alpha (the key stays as it was otherwise). */
	if (role != old_role) {
		xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_KEY_VALUE), 0U);
		xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_KEY_MASK), 0U);
		xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_KEY_MAX), XE_DE_PLANE_KEY_OPAQUE);
	}

	/* The offset of the first sample: 0 for the desktop, the half's own for a picture's. */
	word = 0U;
	if (role == XE_OVERLAY_ROLE_CHROMA)
		word = (state->chroma->y << XE_DE_PLANE_Y_SHIFT) | state->chroma->x;
	if (role == XE_OVERLAY_ROLE_LUMA)
		word = (state->luma->y << XE_DE_PLANE_Y_SHIFT) | state->luma->x;
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_OFFSET), word);
}

/*
 * Writes the words of a plane that set its colour: the chroma upsampler
 * (planes 1 to 3), the colour control, and the input conversion when the
 * CbCr half's colour space is new to the plane.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm(): the order; glk_plane_color_ctl() and
 * glk_plane_color_ctl_alpha(); icl_program_input_csc()).
 */
static void
xe_overlay_colour(
	const struct xe_overlay_build_state *state,
	struct xe_overlay_list *list,
	unsigned plane)
{
	unsigned role;
	unsigned old_role;
	uint32_t word;
	unsigned index;
	unsigned colorspace;
	int write_csc;
	const uint16_t *matrix;
	uint32_t offset;

	/* The plane's role now and before. */
	role = xe_overlay_role(state->new_plan, plane);
	old_role = xe_overlay_role(state->old_plan, plane);

	/* The chroma upsampler (planes 1 to 3 have it): on for the CbCr half, siting of MPEG-2, naming the Y half's plane. */
	if (plane <= XE_PLANES_HDR_LAST) {
		word = 0U;
		if (role == XE_OVERLAY_ROLE_CHROMA) {
			word = XE_DE_CHROMA_ENABLE | XE_DE_CHROMA_VPHASE_NEGATIVE | XE_DE_CHROMA_VPHASE_QUARTER;
			if (state->new_plan->luma_plane == 5U)
				word |= XE_DE_CHROMA_Y_PLANE_5;
		}
		xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_CHROMA), word);
	}

	/* The colour control: the desktop blends with premultiplied alpha under a picture; a picture's half converts its input. */
	word = XE_DE_COLOR_GAMMA_OFF;
	if (role == XE_OVERLAY_ROLE_DESKTOP) {
		if (state->new_plan->kind == XE_PLANES_UNDER)
			word |= XE_DE_COLOR_ALPHA_PREMULTIPLIED;
		else
			word |= XE_DE_COLOR_ALPHA_NONE;
	} else {
		word |= XE_DE_COLOR_ALPHA_NONE | XE_DE_COLOR_INPUT_CSC;
		if (state->picture->full_range)
			word |= XE_DE_COLOR_FULL_RANGE;
	}
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_COLOR), word);

	/* Only the CbCr half's plane converts, and only when its conversion changes. */
	if (role != XE_OVERLAY_ROLE_CHROMA)
		return;
	write_csc = 0;
	if (old_role != role)
		write_csc = 1;
	else if (state->old_picture->shown == 0)
		write_csc = 1;
	else if (state->old_picture->colorspace != state->picture->colorspace)
		write_csc = 1;
	if (!write_csc)
		return;

	/* The matrix of the picture's colour space (a value outside the table is BT.709, the shown one). */
	colorspace = state->picture->colorspace;
	if (colorspace >= XE_OVERLAY_COLORSPACES)
		colorspace = GPU_IMAGE_NV12_BT709;
	matrix = xe_overlay_csc[colorspace];

	/* Writes the six coefficient words: the red and green of a row in one word, the blue alone in the next. */
	offset = xe_overlay_at(plane, XE_DE_PLANE_CSC_COEFFICIENT);
	for (index = 0U;
	     index < XE_DE_PLANE_CSC_COEFFICIENTS;
	     index++) {
		if ((index % 2U) == 0U)
			word = ((uint32_t)matrix[(index / 2U) * 3U] << XE_DE_CSC_HIGH_SHIFT) | matrix[(index / 2U) * 3U + 1U];
		else
			word = (uint32_t)matrix[(index / 2U) * 3U + 2U] << XE_DE_CSC_HIGH_SHIFT;
		xe_overlay_put(list, offset + 4U * index, word);
	}

	/* The pre-offsets move the full-range YCbCr to the matrix's origin; the post-offsets are 0. */
	offset = xe_overlay_at(plane, XE_DE_PLANE_CSC_PREOFFSET);
	xe_overlay_put(list, offset, XE_OVERLAY_CSC_PREOFFSET_HIGH);
	xe_overlay_put(list, offset + 4U, XE_OVERLAY_CSC_PREOFFSET_MEDIUM);
	xe_overlay_put(list, offset + 8U, XE_OVERLAY_CSC_PREOFFSET_LOW);
	offset = xe_overlay_at(plane, XE_DE_PLANE_CSC_POSTOFFSET);
	for (index = 0U;
	     index < XE_DE_PLANE_CSC_OFFSETS;
	     index++)
		xe_overlay_put(list, offset + 4U * index, 0U);
}

/*
 * Writes a plane's nine watermark words (the levels, the transition, the
 * SAGV level and its transition); a plane without watermarks writes 0.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_write_plane_wm(): the
 * levels, then the transition, the SAGV level and its transition).
 */
static void
xe_overlay_watermarks(
	struct xe_overlay_list *list,
	unsigned plane,
	const struct xe_planes_wm *wm)
{
	unsigned level;
	uint32_t word;

	/* The levels 0 to XE_WM_LEVELS - 1, four bytes apart. */
	for (level = 0U;
	     level < XE_WM_LEVELS;
	     level++) {
		word = 0U;
		if (wm != NULL)
			word = drv_xe_wm_word(&wm->level[level]);
		xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_WM + 4U * level), word);
	}

	/* The transition level. */
	word = 0U;
	if (wm != NULL)
		word = drv_xe_wm_word(&wm->trans);
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_WM_TRANS), word);

	/* The SAGV level. */
	word = 0U;
	if (wm != NULL)
		word = drv_xe_wm_word(&wm->sagv);
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_WM_SAGV), word);

	/* The SAGV level's transition. */
	word = 0U;
	if (wm != NULL)
		word = drv_xe_wm_word(&wm->sagv_trans);
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_WM_SAGV_TRANS), word);
}

/*
 * Writes the words of a plane that do not arm it: the geometry, the
 * colour, the watermarks and the plane's part of the display buffer.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm(): the order) and skl_watermark.c
 * (skl_plane_ddb_reg_val(): the end is included, so end - 1; an empty part
 * is 0).
 */
static void
xe_overlay_noarm(
	const struct xe_overlay_build_state *state,
	struct xe_overlay_list *list,
	unsigned plane)
{
	unsigned index;
	uint32_t start;
	uint32_t end;
	uint32_t word;

	/* The geometry, then the colour. */
	xe_overlay_geometry(state, list, plane);
	xe_overlay_colour(state, list, plane);

	/* The watermarks of the surface the plane scans. */
	index = xe_overlay_surface_at(state->new_plan, plane);
	if (index == XE_PLANES_MAX)
		xe_overlay_watermarks(list, plane, NULL);
	else
		xe_overlay_watermarks(list, plane, &state->new_plan->wm[index]);

	/* The plane's part of the display buffer. */
	xe_overlay_part(state->new_plan, state->pipe, plane, &start, &end);
	word = 0U;
	if (start < end)
		word = ((end - 1U) << XE_DE_BUFFER_END_SHIFT) | start;
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_BUFFER), word);
}

/*
 * Writes the words that turn a plane off: the chroma upsampler (planes 1
 * to 3), the watermarks, the buffer, and the control and surface, which
 * arm it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_disable_arm()).
 */
static void
xe_overlay_disarm(
	struct xe_overlay_list *list,
	unsigned plane)
{
	/* The chroma upsampler off, for the planes that have one. */
	if (plane <= XE_PLANES_HDR_LAST)
		xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_CHROMA), 0U);

	/* No watermark and no part of the buffer. */
	xe_overlay_watermarks(list, plane, NULL);
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_BUFFER), 0U);

	/* The control and then the surface turn the plane off at the next vertical blank. */
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_CONTROL), 0U);
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_SURFACE), 0U);
}

/*
 * Writes the control and the surface of a plane, which arm its words.  A
 * plane that was off arms itself with the control, so the control comes just
 * before the surface.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_arm(): the control just before the surface).
 */
static void
xe_overlay_arm(
	const struct xe_overlay_build_state *state,
	struct xe_overlay_list *list,
	unsigned plane)
{
	/* The control, then the surface. */
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_CONTROL), xe_overlay_control_word(state, plane));
	xe_overlay_put(list, xe_overlay_at(plane, XE_DE_PLANE_SURFACE), xe_overlay_surface_new(state, plane));
}

/*
 * Picks the plane whose live surface tells that the whole window latched.
 *
 * It is the last plane written whose surface changed, so its surface is the
 * last one the window writes and a latch that is seen means the window's
 * other writes latched with it.  When no surface changed it is the last
 * plane written that stays on, whose surface was live already, and *unseen
 * is 1 when the update turned a plane off, since then no latch shows the
 * plane stopped reading its picture.
 */
static unsigned
xe_overlay_latch_pick(
	const struct xe_overlay_build_state *state,
	const unsigned *order,
	unsigned count,
	uint32_t *surface,
	int *unseen)
{
	unsigned index;
	unsigned plane;
	unsigned changed;
	unsigned last;
	unsigned old_role;
	unsigned new_role;
	uint32_t changed_surface;
	uint32_t last_surface;
	uint32_t before;
	uint32_t after;
	int cut;

	/* Looks through the planes in the order they are written. */
	changed = 0U;
	changed_surface = 0U;
	last = 0U;
	last_surface = 0U;
	cut = 0;
	for (index = 0U;
	     index < count;
	     index++) {
		plane = order[index];
		old_role = xe_overlay_role(state->old_plan, plane);
		new_role = xe_overlay_role(state->new_plan, plane);
		if (new_role == XE_OVERLAY_ROLE_NONE) {
			if (old_role != XE_OVERLAY_ROLE_NONE)
				cut = 1;
			continue;
		}

		/* A plane that stays on, and whether its surface differs from the one before. */
		before = xe_overlay_surface_old(state, plane);
		after = xe_overlay_surface_new(state, plane);
		last = plane;
		last_surface = after;
		if (before != after) {
			changed = plane;
			changed_surface = after;
		}
	}

	/* A changed surface decides; the update is seen at the latch. */
	*unseen = 0;
	if (changed != 0U) {
		*surface = changed_surface;
		return changed;
	}

	/* Otherwise the last plane that stays on is already live; a plane turned off is not seen to stop. */
	*unseen = cut;
	*surface = last_surface;
	return last;
}

/*
 * Builds the register writes that change the pipe's planes from one
 * arrangement and picture to another.
 *
 * *update holds the writes before the window (what no frame before the
 * change reads: the words of a plane that is off and the scaler's phases),
 * the writes of the window in an order that keeps the parts of the display
 * buffer apart (a plane's control and surface arm it, so they come after its
 * other words; the latch plane's pair comes last of all the planes' words, so
 * its surface is the last one written, then the scaler that is no longer
 * used is turned off), the plane the desktop is on, and the plane and surface
 * the latch is seen on.
 *
 * *unseen is 1 when the update turns a plane off and no surface changes: its
 * latch cannot be seen, so the caller waits for a frame boundary before
 * giving the slot of the picture that plane read back.
 *
 * The one risk left is for a write that crosses windows (or is written
 * without one): the latch plane's surface is armed before the surfaces of
 * the planes after it in the order, so the display buffer's order may break
 * for one frame.  In one window everything takes effect at the same vertical
 * blank.
 *
 * Returns 0, or E2BIG when the writes do not fit XE_NATIVE_UPDATE_WRITES
 * (*update is then zeroed and not to be used).
 */
static int
xe_overlay_build(
	const struct xe_plane_arrangement *old_plan,
	const struct xe_overlay_picture *old_picture,
	uint32_t old_desktop_surface,
	uint32_t old_picture_surface,
	const struct xe_plane_arrangement *new_plan,
	const struct xe_overlay_picture *picture,
	const struct xe_overlay_half *luma,
	const struct xe_overlay_half *chroma,
	const struct xe_overlay_desktop *desktop,
	const struct xe_planes_pipe *pipe,
	struct xe_native_plane_update *update,
	int *unseen)
{
	/* Once per boot, so a log that repeats on every update does not flood. */
	static unsigned said;
	struct xe_overlay_build_state state;
	struct xe_overlay_list before;
	struct xe_overlay_list window;
	unsigned order[XE_PLANES_PIPE_PLANES];
	unsigned count;
	unsigned index;
	unsigned plane;
	unsigned old_role;
	unsigned new_role;
	unsigned latch_plane;
	uint32_t latch_surface;
	int overlap;
	int error;

	/* Starts from an empty update. */
	kern_memset(update, 0, sizeof(*update));
	*unseen = 0;

	/* What the build reads. */
	state.old_plan = old_plan;
	state.old_picture = old_picture;
	state.new_plan = new_plan;
	state.picture = picture;
	state.luma = luma;
	state.chroma = chroma;
	state.desktop = desktop;
	state.pipe = pipe;
	state.old_desktop_surface = old_desktop_surface;
	state.old_picture_surface = old_picture_surface;
	state.old_scaler = xe_overlay_scaler_of(old_plan);
	state.new_scaler = xe_overlay_scaler_of(new_plan);

	/* Decides the order of the planes; a cycle of parts is logged once. */
	overlap = xe_overlay_order(old_plan, new_plan, pipe, order, &count);
	if (overlap != 0 && said == 0U) {
		said = 1U;
		kern_logf("xe: overlay: XXX no order keeps the planes' parts of the display buffer apart; one frame may share blocks\n");
	}

	/* Decides the latch plane first: it follows from the order, the roles and the surfaces alone. */
	latch_surface = 0U;
	latch_plane = xe_overlay_latch_pick(&state, order, count, &latch_surface, unseen);

	/* The lists write into the update's two arrays. */
	before.writes = update->before;
	before.count = 0U;
	before.error = 0;
	window.writes = update->window;
	window.count = 0U;
	window.error = 0;

	/* Before the window: the phases of a scaler that was off, then the words of each plane that was off. */
	if (state.new_scaler >= 0 && state.new_scaler != state.old_scaler)
		xe_overlay_scaler_phases(&state, &before, state.new_scaler);
	for (index = 0U;
	     index < count;
	     index++) {
		plane = order[index];
		old_role = xe_overlay_role(old_plan, plane);
		new_role = xe_overlay_role(new_plan, plane);
		if (old_role == XE_OVERLAY_ROLE_NONE && new_role != XE_OVERLAY_ROLE_NONE)
			xe_overlay_noarm(&state, &before, plane);
	}

	/* In the window: each plane's words in the order, the latch plane's control and surface held back. */
	for (index = 0U;
	     index < count;
	     index++) {
		plane = order[index];
		old_role = xe_overlay_role(old_plan, plane);
		new_role = xe_overlay_role(new_plan, plane);

		/* A plane turned off. */
		if (new_role == XE_OVERLAY_ROLE_NONE) {
			xe_overlay_disarm(&window, plane);
			continue;
		}

		/* A plane that was on writes its words that do not arm; one that was off wrote them before the window. */
		if (old_role != XE_OVERLAY_ROLE_NONE)
			xe_overlay_noarm(&state, &window, plane);

		/* The scaler of the CbCr half goes before the control that uses it. */
		if (new_role == XE_OVERLAY_ROLE_CHROMA && state.new_scaler >= 0)
			xe_overlay_scaler_block(&state, &window, state.new_scaler);

		/* The plane arms itself, except the latch plane, which arms last. */
		if (plane != latch_plane)
			xe_overlay_arm(&state, &window, plane);
	}

	/* The latch plane's control and surface, together, after every other plane's words. */
	if (latch_plane != 0U)
		xe_overlay_arm(&state, &window, latch_plane);

	/* A scaler the new arrangement does not use goes off after the planes that used it. */
	if (state.old_scaler >= 0 && state.old_scaler != state.new_scaler)
		xe_overlay_scaler_detach(&window, state.old_scaler);

	/* An update that does not fit is not used. */
	error = before.error;
	if (error == 0)
		error = window.error;
	if (error != 0) {
		kern_memset(update, 0, sizeof(*update));
		return error;
	}

	/* The counts, the plane the desktop moves to and the latch. */
	update->before_count = before.count;
	update->window_count = window.count;
	update->desktop_plane = new_plan->desktop_plane;
	update->latch_plane = latch_plane;
	update->latch_surface = latch_surface;

	/* Succeeded: the update. */
	return 0;
}

/*
 * Reads the words of the plane the desktop is on now.
 *
 * The caller holds the lease mutex, so no presentation or commit changes
 * these meanwhile; they are the armed words, which are the desktop's newest
 * frame.  The words are only read.  Without the native display's engine they
 * are 0.
 */
static void
xe_overlay_desktop_now(
	struct xe_overlay *overlay,
	unsigned plane,
	struct xe_overlay_desktop *desktop)
{
	struct xe_de *de;

	/* Starts from nothing. */
	kern_memset(desktop, 0, sizeof(*desktop));

	/* Without the engine there is nothing to read. */
	de = drv_xe_native_de(overlay->device);
	if (de == NULL)
		return;

	/* The plane's control, stride field and surface. */
	desktop->control = drv_xe_de_read(de, xe_overlay_at(plane, XE_DE_PLANE_CONTROL));
	desktop->stride = drv_xe_de_read(de, xe_overlay_at(plane, XE_DE_PLANE_STRIDE));
	desktop->surface = drv_xe_de_read(de, xe_overlay_at(plane, XE_DE_PLANE_SURFACE));
}

/*
 * Makes the arrangement without a picture from the one with it, when the
 * planes cannot plan it: the desktop alone on plane 1 with the desktop's
 * own surface and watermarks, over the one range that holds all the
 * parts the old arrangement used.
 */
static void
xe_overlay_none(
	const struct xe_plane_arrangement *old_plan,
	struct xe_plane_arrangement *none)
{
	unsigned index;
	unsigned desktop;
	int found;
	uint32_t start;
	uint32_t end;

	/* The desktop alone on plane 1, with no scaler. */
	kern_memset(none, 0, sizeof(*none));
	none->kind = XE_PLANES_NONE;
	none->desktop_plane = 1U;
	none->scaler = XE_PLANES_NO_SCALER;
	none->count = 1U;
	none->surface[0].role = XE_PLANES_DESKTOP;
	none->surface[0].plane = 1U;

	/* The old desktop's surface and watermarks move to plane 1. */
	desktop = xe_overlay_surface_at(old_plan, old_plan->desktop_plane);
	if (desktop != XE_PLANES_MAX) {
		none->surface[0] = old_plan->surface[desktop];
		none->surface[0].plane = 1U;
		none->wm[0] = old_plan->wm[desktop];
		none->data_rate[0] = old_plan->data_rate[desktop];
	}

	/* The smallest range that holds every part the old arrangement used (an empty part is not one). */
	found = 0;
	start = 0U;
	end = 0U;
	for (index = 0U;
	     index < old_plan->count;
	     index++) {
		if (old_plan->ddb_start[index] >= old_plan->ddb_end[index])
			continue;
		if (!found || old_plan->ddb_start[index] < start)
			start = old_plan->ddb_start[index];
		if (!found || old_plan->ddb_end[index] > end)
			end = old_plan->ddb_end[index];
		found = 1;
	}
	none->ddb_start[0] = start;
	none->ddb_end[0] = end;
}

/*
 * Waits for the pipe to pass one frame boundary after the writes before it.
 *
 * Why: a plane turned off reads its picture until the next vertical blank,
 * and an update that changes no surface shows no latch; the frame counter
 * moves at the vertical blank's start, where the registers latch.  The
 * count is read after the writes, since a wait from a count before them
 * could return at an earlier boundary.  Both lock holders of the removal
 * (the lease mutex and the overlay's lock) are held, and the native
 * display's refresh takes neither.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vblank.c (the diagram at the head of
 * the file: where the registers latch and the frame counter advances).
 *
 * Returns 0, ETIMEDOUT when no boundary came in XE_OVERLAY_LATCH_NS, or EIO
 * when the flips failed.
 */
static int
xe_overlay_frame_wait(
	struct xe_overlay *overlay)
{
	struct xe_device *device;
	uint64_t now;
	uint64_t next;
	uint64_t cursor;
	int error;

	device = overlay->device;

	/* Reads the boundaries counted so far (a cursor of 0 does not wait). */
	error = drv_xe_native_refresh(device, 0U, 0U, &now);
	if (error != 0)
		return error;

	/* A cursor of 0 means no wait, so a count of 0 waits for the first boundary instead. */
	cursor = now;
	if (now == 0U)
		cursor = 1U;

	/* Waits for a boundary after that count. */
	error = drv_xe_native_refresh(device, cursor, XE_OVERLAY_LATCH_NS, &next);
	if (error == ETIMEDOUT)
		kern_logf("xe: overlay: XXX no frame passed after the planes changed; the pictures' slots are kept\n");

	/* Reports whether a boundary passed. */
	return error;
}

/*
 * Writes the update that takes the picture off the planes and waits for it
 * to latch.
 *
 * The caller holds the overlay's lock and the lease mutex.  On success the
 * arrangement is the one without a picture and no picture is recorded;
 * on EINVAL (an update that cannot be made, which does not happen) and
 * ETIMEDOUT (no latch seen, which does not happen) the arrangement and the
 * record stay; on EIO the failure's helper has cleared both.
 *
 * Returns 0, EIO, EINVAL or ETIMEDOUT.
 */
static int
xe_overlay_write_none(
	struct xe_overlay *overlay)
{
	struct xe_device *device;
	struct xe_planes_pipe pipe;
	struct xe_plane_arrangement none;
	struct xe_planes_video video;
	struct xe_overlay_desktop desktop;
	struct xe_overlay_picture empty;
	struct xe_native_plane_update update;
	uint64_t tick;
	uint32_t old_picture_surface;
	int unseen;
	int error;

	device = overlay->device;

	/* The arrangement without the picture: planned for the pipe, or made from the old one when the pipe's facts or the plan are missing. */
	error = drv_xe_native_planes_pipe(device, &pipe);
	if (error != 0) {
		/* The native display lost its window's plan, or the pipe's facts cannot be read; the flips are alive. */
		kern_memset(&pipe, 0, sizeof(pipe));
		drv_xe_native_extent(device, &pipe.width, &pipe.height);
		xe_overlay_none(&overlay->arrangement, &none);
	} else {
		/* Plans the desktop alone, in either layout a present may flip it to. */
		kern_memset(&video, 0, sizeof(video));
		video.shown = 0;
		error = drv_xe_planes_plan(&pipe, XE_PLANES_EITHER, &video, &none);
		if (error != 0) {
			kern_logf("xe: overlay: XXX the planes without the picture could not be planned: %d\n", error);
			xe_overlay_none(&overlay->arrangement, &none);
		}
	}

	/* Reads the desktop's words from the plane it is on, and the surface the picture's planes scan. */
	xe_overlay_desktop_now(overlay, overlay->arrangement.desktop_plane, &desktop);
	old_picture_surface = 0U;
	if (overlay->record.shown != 0 && overlay->record.slot < XE_OVERLAY_SLOTS)
		old_picture_surface = (uint32_t)overlay->slot[overlay->record.slot].ggtt_address;

	/* Builds the update; no picture is shown, so the halves are none. */
	kern_memset(&empty, 0, sizeof(empty));
	error = xe_overlay_build(&overlay->arrangement,
				 &overlay->record,
				 desktop.surface,
				 old_picture_surface,
				 &none,
				 &empty,
				 NULL,
				 NULL,
				 &desktop,
				 &pipe,
				 &update,
				 &unseen);
	if (error != 0) {
		kern_logf("xe: overlay: XXX the picture could not be taken off: %d\n", error);
		return EINVAL;
	}

	/* Writes the update in the native display's window; a failure there took the planes off by itself and told the overlay. */
	error = drv_xe_native_plane_update(device, &update);
	if (error == EIO)
		return EIO;
	if (error != 0) {
		kern_logf("xe: overlay: XXX the picture could not be taken off: %d\n", error);
		return EINVAL;
	}

	/* Waits for the update to latch. */
	error = drv_xe_native_wait(device, XE_OVERLAY_LATCH_NS, &tick);
	if (error == EIO)
		return EIO;
	if (error != 0) {
		kern_logf("xe: overlay: XXX the picture's removal did not latch\n");
		return error;
	}

	/* The picture is off the planes. */
	overlay->arrangement = none;
	kern_memset(&overlay->record, 0, sizeof(overlay->record));
	overlay->updates++;

	/* Succeeded: the arrangement without the picture is on the planes. */
	return 0;
}

/*
 * Takes the picture off the planes, waits for the pipe to pass a frame
 * boundary, and gives the slots back once the planes cannot read them.
 *
 * The caller holds the overlay's lock and the lease mutex.  A slot is
 * given back only when planes 2 to 5 are known not to read an overlay
 * picture; then the sessions are told when tell is nonzero and a picture
 * was shown.
 *
 * Returns 0 when planes 2 to 5 show no overlay picture and the slots are
 * back; EIO when the flips failed (the failure's helper cleared the picture
 * and decided about the slots); EINVAL when the update could not be made
 * (the picture stays on the planes; slot, record and arrangement are
 * kept); ETIMEDOUT when the picture came off but no frame boundary came
 * (the slots are kept).
 *
 * settle: nonzero lets the CD clock go back to the base once no plane reads
 * a picture (the picture is off and a frame boundary passed, or nothing was
 * written in this lease); the clock stays where it is on every other path.
 */
static int
xe_overlay_take_off(
	struct xe_overlay *overlay,
	int tell,
	int settle)
{
	struct xe_device *device;
	int shown;
	int ready;
	int firmware;
	int error;

	device = overlay->device;

	/* The flips failed: the failure's helper took the planes off and waited, and nothing is written. */
	ready = drv_xe_native_ready(device);
	if (ready == 0) {
		firmware = drv_xe_native_shows_firmware(device);
		if (firmware != 0) {
			xe_overlay_slots_free(overlay);
			return 0;
		}
		return EIO;
	}

	/* This lease has written nothing: planes 2 to 5 show no picture of the overlay. */
	shown = overlay->record.shown;
	if (overlay->arrangement.count == 0U) {
		xe_overlay_slots_free(overlay);

		/* No plane reads a picture, so the clock may go back. */
		if (settle != 0)
			drv_xe_native_cdclk_settle(device);

		return 0;
	}

	/*
	 * A picture that is shown, or hidden by a commit that has armed its
	 * update and not seen it latch, is taken off with an update.  An
	 * arrangement without a picture needs none; the wait below sees the
	 * hiding commit's update latch.
	 */
	if (overlay->arrangement.kind != XE_PLANES_NONE) {
		error = xe_overlay_write_none(overlay);
		if (error != 0)
			return error;
	}

	/* Waits for a frame boundary, after which the planes read none of the pictures. */
	error = xe_overlay_frame_wait(overlay);

	/* Gives the slots back, and lets the CD clock go back, only when the boundary came. */
	if (error == 0) {
		xe_overlay_slots_free(overlay);
		if (settle != 0)
			drv_xe_native_cdclk_settle(device);
	}

	/* The picture is off whether or not the boundary came, so the sessions that showed one are told. */
	if (tell && shown)
		drv_gpu_display_overlay_lost(overlay->gpu);

	/* Reports whether the slots were given back. */
	return error;
}

/*
 * Forgets the picture and the arrangement after the native display failed,
 * gives up the overlay for the boot, and tells the sessions; the caller
 * holds the overlay's lock.
 */
static void
xe_overlay_failed_locked(
	struct xe_overlay *overlay)
{
	int firmware;

	/* The overlays are given up for the rest of the boot. */
	if (overlay->given_up == NULL)
		overlay->given_up = "the native display failed";

	/* The planes were turned off by the native display, so nothing of the picture or the arrangement is left. */
	kern_memset(&overlay->record, 0, sizeof(overlay->record));
	kern_memset(&overlay->arrangement, 0, sizeof(overlay->arrangement));

	/*
	 * The slots go back only when the plane shows the firmware's
	 * framebuffer, which the native display reaches after its latch and a
	 * frame boundary; this code waits for none.
	 */
	firmware = drv_xe_native_shows_firmware(overlay->device);
	if (firmware != 0)
		xe_overlay_slots_free(overlay);
	else
		kern_logf("xe: overlay: XXX the planes may still read the pictures; their bindings are kept\n");

	/* Tells the sessions the picture is gone. */
	drv_gpu_display_overlay_lost(overlay->gpu);

	/* Says why. */
	kern_logf("xe: overlay: the native display failed; the overlay is given up\n");
}

/*
 * Works out the bytes a picture takes from its descriptor and the CbCr
 * half's offset.
 *
 * A Tile4 picture takes the bytes its tiles take.  A linear one ends where
 * its CbCr rows end, or where its Y rows do if they end later; the Y rows
 * are the descriptor's height (the state may show less of them).  Returns
 * 0, or EINVAL for a Tile4 picture the tiles cannot hold.
 */
static int
xe_overlay_picture_bytes(
	const struct gpu_image_descriptor *image,
	uint64_t uv_offset,
	uint64_t *bytes)
{
	uint64_t luma_bytes;
	uint64_t chroma_bytes;
	uint64_t total;
	int error;

	/* A Tile4 picture takes the tiles' bytes. */
	if (image->tiling == GPU_IMAGE_INTEL_TILE_4) {
		error = xe_image_nv12_tile4_bytes(image, &total);
		if (error != 0)
			return EINVAL;
		*bytes = total;

		/* Succeeded: the bytes of the Tile4 picture. */
		return 0;
	}

	/* A linear picture ends where its CbCr rows end, or where its Y rows do if they end later. */
	luma_bytes = (uint64_t)image->stride * image->height;
	chroma_bytes = (uint64_t)image->stride * (((uint64_t)image->height + 1U) / 2U);
	total = uv_offset + chroma_bytes;
	if (total < luma_bytes)
		total = luma_bytes;
	*bytes = total;

	/* Succeeded: the bytes of the linear picture. */
	return 0;
}

/*
 * Checks a picture's source and destination rectangles.
 *
 * The source starts and ends on whole chroma samples, is a size the plane
 * and its scaler take and lies inside the picture; the destination is not
 * empty and lies inside the pipe.  Every sum is made in 64 bits.  Returns 0
 * or EINVAL.
 */
static int
xe_overlay_shape_check(
	const struct xe_overlay_picture *picture,
	uint32_t pipe_width,
	uint32_t pipe_height)
{
	/* The source starts and ends on whole chroma samples. */
	if ((picture->src_x % 2U) != 0U ||
	    (picture->src_y % 2U) != 0U ||
	    (picture->src_width % 2U) != 0U ||
	    (picture->src_height % 2U) != 0U)
		return EINVAL;

	/* The source is a size the plane and its scaler take. */
	if (picture->src_width < XE_PLANES_NV12_MIN_WIDTH ||
	    picture->src_width > XE_PLANES_NV12_MAX_WIDTH ||
	    picture->src_height < XE_PLANES_NV12_MIN_HEIGHT ||
	    picture->src_height > XE_PLANES_MAX_HEIGHT)
		return EINVAL;

	/* The source lies inside the picture. */
	if ((uint64_t)picture->src_x + picture->src_width > picture->width)
		return EINVAL;
	if ((uint64_t)picture->src_y + picture->src_height > picture->height)
		return EINVAL;

	/* The destination is not empty and lies inside the pipe. */
	if (picture->dst_width == 0U || picture->dst_height == 0U)
		return EINVAL;
	if ((uint64_t)picture->dst_x + picture->dst_width > pipe_width)
		return EINVAL;
	if ((uint64_t)picture->dst_y + picture->dst_height > pipe_height)
		return EINVAL;

	/* Succeeded: the rectangles are ones the plane shows. */
	return 0;
}

/*
 * Finds the slot that holds exactly this picture's binding.
 *
 * Returns the slot's index, or XE_OVERLAY_SLOTS when none holds it.
 */
static unsigned
xe_overlay_slot_find(
	struct xe_overlay *overlay,
	const struct xe_user_object *owner,
	uint64_t offset,
	uint64_t bytes,
	int tile4)
{
	struct xe_overlay_slot *slot;
	unsigned index;

	/* A slot of the same pages, range and layout is the same binding. */
	for (index = 0U;
	     index < XE_OVERLAY_SLOTS;
	     index++) {
		slot = &overlay->slot[index];
		if (slot->owner != owner)
			continue;
		if (slot->offset != offset)
			continue;
		if (slot->bytes != bytes)
			continue;
		if (slot->tile4 != tile4)
			continue;

		/* Succeeded: this slot holds the picture. */
		return index;
	}

	/* No slot holds it. */
	return XE_OVERLAY_SLOTS;
}

/*
 * Binds a picture of an owner's pages for the planes, with the uncached
 * attribute the display reads through, and records its binding in a free
 * slot.
 *
 * A linear picture's pages go straight into the GGTT.  A Tile4 picture gets
 * a display page table of its pages, written back for the display (which
 * does not snoop the CPU's caches) and bound on its alignment, so the
 * address the plane scans is the table's.  The offset is on a page (the
 * picture's reading checked it) and offset + bytes lies inside the object,
 * so the pages the binding spans end inside the object's last page.
 *
 * The slot's owner and the hold on the pages are the caller's; on an error
 * the slot is left free.  Returns 0, or ENOSPC when the table could not be
 * made, filled or bound or the pages could not be bound (the resources the
 * display's binding needs are short).
 */
static int
xe_overlay_bind(
	struct xe_overlay *overlay,
	const struct xe_user_object *owner,
	uint64_t offset,
	uint64_t bytes,
	int tile4,
	struct xe_overlay_slot *slot)
{
	struct xe_device *device;
	uint64_t bus_address;
	uint64_t span;
	unsigned pat_index;
	int error;

	device = overlay->device;
	pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_kernel_uncached;
	bus_address = (uint64_t)owner->run.paddr + offset;

	/* A linear picture: its pages, whole, straight into the GGTT. */
	if (!tile4) {
		span = xe_image_align(bytes, XE_OVERLAY_PAGE_BYTES);
		error = drv_xe_ggtt_bind(device, bus_address, span, pat_index, &slot->ggtt_address);
		if (error != 0) {
			kern_logf("xe: overlay: a picture could not be bound: %d\n", error);
			return ENOSPC;
		}

		/* The slot remembers what it holds. */
		slot->offset = offset;
		slot->bytes = bytes;
		slot->tile4 = 0;

		/* Succeeded: the plane reads the picture at its own range. */
		return 0;
	}

	/* A Tile4 picture: a table with an entry for each of its pages. */
	error = drv_xe_object_create(device, drv_xe_native_dpt_bytes(bytes), &slot->dpt);
	if (error != 0) {
		kern_logf("xe: overlay: a picture could not be bound: %d\n", error);
		return ENOSPC;
	}

	/* The entries of the picture's pages. */
	error = drv_xe_native_dpt_fill(slot->dpt.buffer.address, bus_address, bytes, pat_index);
	if (error != 0) {
		drv_xe_object_destroy(device, &slot->dpt);
		kern_memset(&slot->dpt, 0, sizeof(slot->dpt));
		kern_logf("xe: overlay: a picture could not be bound: %d\n", error);
		return ENOSPC;
	}

	/* Writes the table back, since the display does not snoop the caches. */
	drv_xe_cpu_flush(slot->dpt.buffer.address, (size_t)slot->dpt.bytes);

	/* The table into the GGTT on its alignment. */
	error = drv_xe_object_bind_aligned(device, &slot->dpt, pat_index, XE_OVERLAY_DPT_ALIGNMENT);
	if (error != 0) {
		drv_xe_object_destroy(device, &slot->dpt);
		kern_memset(&slot->dpt, 0, sizeof(slot->dpt));
		kern_logf("xe: overlay: a picture could not be bound: %d\n", error);
		return ENOSPC;
	}

	/* The plane reads the picture through the table, which starts with it. */
	slot->ggtt_address = slot->dpt.ggtt_address;
	slot->offset = offset;
	slot->bytes = bytes;
	slot->tile4 = 1;

	/* Succeeded: the plane reads the picture through its table. */
	return 0;
}

/*
 * Finds or makes the slot a picture is bound in, and stamps its use.
 *
 * The picture is the range of the object's pages, whose owner is the
 * object itself or the object an alias shares its pages with.  A binding
 * that is there is used again; otherwise the slot is a free one, or the one
 * used longest ago that the planes do not show, whose picture is given back
 * first.  The planes read only the picture the record shows: the commit
 * waited for the update before it to latch (and for the frame boundary after
 * an update that turned a plane off), so a picture an earlier update took
 * off is not read any more.  The hold on the pages is taken after the
 * binding, so a binding that fails holds nothing.
 *
 * Returns 0 with *index, or ENOSPC when every slot is shown or the picture
 * could not be bound.
 */
static int
xe_overlay_slot_take(
	struct xe_overlay *overlay,
	struct xe_user_object *object,
	uint64_t offset,
	uint64_t bytes,
	int tile4,
	unsigned *index)
{
	struct xe_user_object *owner;
	struct xe_overlay_slot *slot;
	unsigned found;
	uint64_t shown;
	int error;

	/* The pages' owner; an alias and its owner share one binding. */
	owner = object;
	if (object->alias_of != NULL)
		owner = object->alias_of;

	/* Counts the bind; the slot's stamp is this count. */
	overlay->binds++;

	/* A picture bound already is shown again. */
	found = xe_overlay_slot_find(overlay, owner, offset, bytes, tile4);
	if (found != XE_OVERLAY_SLOTS) {
		overlay->slot[found].used = overlay->binds;
		*index = found;

		/* Succeeded: the picture was bound. */
		return 0;
	}

	/* The surface the planes show now is the record's; no other slot is read. */
	shown = xe_overlay_picture_surface(overlay, &overlay->record);

	/* A free slot, or the one used longest ago that the planes do not show. */
	found = drv_xe_overlay_slot_pick(overlay->slot, shown, 0U);
	if (found == XE_OVERLAY_SLOTS)
		return ENOSPC;
	slot = &overlay->slot[found];

	/* Gives the old picture back. */
	if (slot->owner != NULL) {
		xe_overlay_slot_free(overlay, slot);
		overlay->evictions++;
	}

	/* Binds the picture; a failure leaves the slot free. */
	error = xe_overlay_bind(overlay, owner, offset, bytes, tile4, slot);
	if (error != 0)
		return error;

	/* The slot holds the pages from the binding on; the planes may read them. */
	slot->owner = drv_xe_user_object_hold(object);
	slot->used = overlay->binds;
	*index = found;

	/* Succeeded: the picture is bound in a slot. */
	return 0;
}

/*
 * Makes the two halves' places in the picture's slot.
 *
 * Both halves scan the slot's surface, which is where the picture starts
 * (the picture's offset is on a page, so a linear binding starts there
 * too).  The Y half's offset is the source's corner.  The CbCr half's is
 * half of it plus the CbCr rows' place: the CbCr offset's whole rows are
 * added to y and its remainder (in bytes, two to a sample) to x.  A Tile4
 * picture's CbCr offset is a whole number of tile rows, so its remainder
 * is 0.
 *
 * Linux gives a Tile4 picture's CbCr half a surface of its own (its place
 * in the table, on a 2 MiB boundary) and a remaining x and y.  Here the
 * halves share one surface and the CbCr half's y reaches its rows.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_fb.c (intel_fb_offset_to_xy()) and
 * skl_universal_plane.c (skl_check_nv12_aux_surface()).
 *
 * Returns 0, or EINVAL when an offset does not fit the register's field.
 */
static int
xe_overlay_halves(
	const struct xe_overlay_slot *slot,
	const struct xe_overlay_picture *picture,
	struct xe_overlay_half *luma,
	struct xe_overlay_half *chroma)
{
	uint64_t luma_x;
	uint64_t luma_y;
	uint64_t chroma_x;
	uint64_t chroma_y;

	/* Both halves scan the slot's surface. */
	luma->surface = (uint32_t)slot->ggtt_address;
	chroma->surface = (uint32_t)slot->ggtt_address;

	/* The Y half's first sample is the source's corner. */
	luma_x = picture->src_x;
	luma_y = picture->src_y;

	/* The CbCr half's first sample: half the corner, and the CbCr rows' place (two bytes a sample). */
	chroma_x = (uint64_t)picture->src_x / 2U + (picture->uv_offset % picture->pitch) / 2U;
	chroma_y = (uint64_t)picture->src_y / 2U + picture->uv_offset / picture->pitch;

	/* The plane's offset fields are 16 bits wide. */
	if (luma_x > XE_DE_PLANE_X_MASK ||
	    luma_y > XE_DE_PLANE_X_MASK ||
	    chroma_x > XE_DE_PLANE_X_MASK ||
	    chroma_y > XE_DE_PLANE_X_MASK)
		return EINVAL;

	/* The places. */
	luma->x = (uint32_t)luma_x;
	luma->y = (uint32_t)luma_y;
	chroma->x = (uint32_t)chroma_x;
	chroma->y = (uint32_t)chroma_y;

	/* Succeeded: the halves' places. */
	return 0;
}

/*
 * Checks the primary's state and lays out its new frame.
 *
 * The primary is shown, covers the pipe whole (its source and destination
 * are the pipe's extent), and is not below anything.  A new image is a
 * 32-bit RGB frame at least as large as the pipe, whose layout the panel
 * takes (rotation by 180 degrees is refused by the core, which this panel
 * does not offer).  Returns 0 with *layout when an image is named, or
 * EINVAL.
 */
static int
xe_overlay_check_primary(
	const struct gpu_display_plane_state *state,
	struct xe_user_object *object,
	uint32_t width,
	uint32_t height,
	struct xe_frame_layout *layout)
{
	struct gpu_display_present present;
	int error;

	/* The primary is shown and nothing is under it. */
	if ((state->flags & GPU_DISPLAY_PLANE_SHOWN) == 0U)
		return EINVAL;
	if ((state->flags & GPU_DISPLAY_PLANE_BELOW) != 0U)
		return EINVAL;

	/* It covers the pipe whole. */
	if (state->src_x != 0U ||
	    state->src_y != 0U ||
	    state->src_width != width ||
	    state->src_height != height)
		return EINVAL;
	if (state->dst_x != 0U ||
	    state->dst_y != 0U ||
	    state->dst_width != width ||
	    state->dst_height != height)
		return EINVAL;

	/* Without a new image the primary keeps the one it has. */
	if ((state->flags & GPU_DISPLAY_PLANE_IMAGE) == 0U)
		return 0;

	/* A new image is a frame the panel can show. */
	if (object == NULL)
		return EINVAL;
	if (state->format != GPU_PIXEL_BGRA8888 && state->format != GPU_PIXEL_RGBA8888)
		return EINVAL;
	if (state->width < width || state->height < height)
		return EINVAL;

	/* Lays the frame out as a presentation of it would. */
	kern_memset(&present, 0, sizeof(present));
	present.offset = state->offset;
	present.stride = state->stride;
	present.width = state->width;
	present.height = state->height;
	present.format = state->format;
	error = drv_xe_frame_layout(object, &present, layout);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the primary's new frame is laid out. */
	return 0;
}

/*
 * Checks the overlay's state and makes the picture it names.
 *
 * A state that is not shown hides the picture (*picture is zero).  A shown
 * state with an image names a new picture, which is read and checked; one
 * without an image moves or resizes the recorded picture (and says whether
 * it is under the desktop), so a picture must be recorded and the new
 * rectangles must fit it.  Returns 0 or EINVAL.
 */
static int
xe_overlay_check_picture(
	const struct xe_overlay *overlay,
	const struct gpu_display_plane_state *state,
	struct xe_user_object *object,
	const struct gpu_image_descriptor *image,
	uint32_t width,
	uint32_t height,
	struct xe_overlay_picture *picture)
{
	int error;

	/* A state that is not shown hides the picture. */
	if ((state->flags & GPU_DISPLAY_PLANE_SHOWN) == 0U) {
		kern_memset(picture, 0, sizeof(*picture));
		return 0;
	}

	/* A new picture is read from its image and its descriptor. */
	if ((state->flags & GPU_DISPLAY_PLANE_IMAGE) != 0U) {
		if (object == NULL || image == NULL)
			return EINVAL;

		error = drv_xe_overlay_picture_read(state, image, object->bytes, width, height, picture);
		if (error != 0)
			return EINVAL;

		/* Succeeded: the new picture. */
		return 0;
	}

	/* Without an image the recorded picture is moved; there must be one. */
	if (overlay->record.shown == 0)
		return EINVAL;

	/* The recorded picture, shown where the state says. */
	*picture = overlay->record;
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

	/* The new rectangles must fit the picture and the pipe. */
	error = xe_overlay_shape_check(picture, width, height);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the recorded picture with its new rectangles. */
	return 0;
}

/*
 * Refuses a plan the planes cannot hold with the memory's slow points.
 *
 * With a SAGV block time the display must be able to wait for the memory to
 * come back, so every plane's SAGV level must be enabled.  Linux stops SAGV
 * to carry a plan that does not hold it; this does not, and the picture is
 * composed by the client instead.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (intel_sagv_pre_plane_update()).
 *
 * Returns 0, or ENOSPC.
 */
static int
xe_overlay_fits(
	const struct xe_planes_pipe *pipe,
	const struct xe_plane_arrangement *plan)
{
	/* Once per boot, so a refusal that repeats on every commit does not flood. */
	static unsigned said;
	unsigned index;

	/* A pipe without a SAGV block time has no slow points. */
	if (pipe->wm.sagv_block_us == 0U)
		return 0;

	/* Each plane must keep up while the memory is slow. */
	for (index = 0U;
	     index < plan->count;
	     index++) {
		if (plan->wm[index].sagv.enable != 0U)
			continue;

		if (said == 0U) {
			said = 1U;
			kern_logf("xe: overlay: a picture is composed: the planes cannot keep up with the memory's slow points\n");
		}

		/* The plan does not fit. */
		return ENOSPC;
	}

	/* Succeeded: every plane keeps up with the memory's slow points. */
	return 0;
}

/*
 * Refuses a picture while the frame buffer compressor runs.
 *
 * The compressor compresses the first plane's frames and Linux keeps it to
 * RGB formats; an NV12 plane next to it would change the format under a
 * compressor that stays on.  Returns 0, or ENOSPC when it runs.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_fbc.c (the checks of the plane's pixel
 * format).
 */
static int
xe_overlay_compressing(
	struct xe_overlay *overlay)
{
	/* Once per boot, so a refusal that repeats on every commit does not flood. */
	static unsigned said;
	struct xe_de *de;
	uint32_t control;

	/* Reads the compressor's control. */
	de = drv_xe_native_de(overlay->device);
	control = drv_xe_de_read(de, XE_DE_FBC_CONTROL);
	if ((control & XE_DE_FBC_ENABLE) == 0U)
		return 0;

	/* The compressor runs: the picture is composed instead. */
	if (said == 0U) {
		said = 1U;
		kern_logf("xe: overlay: a picture is composed while frame buffer compression is on\n");
	}

	/* The picture is refused. */
	return ENOSPC;
}

/*
 * Reads and checks the states a commit names.
 *
 * Only the primary (plane 0) and overlay 1 are named.  objects and images
 * are indexed as request->planes.  Nothing is changed.  Returns 0 or
 * EINVAL.
 */
static int
xe_overlay_named_read(
	const struct xe_overlay *overlay,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request,
	uint32_t width,
	uint32_t height,
	struct xe_overlay_named *named)
{
	struct gpu_display_plane_state *state;
	struct xe_user_object *object;
	unsigned index;
	int error;

	/* Starts from nothing named. */
	kern_memset(named, 0, sizeof(*named));

	/* The request names no more planes than it has room for. */
	if (request->count > 1U + GPU_DISPLAY_OVERLAY_MAX)
		return EINVAL;

	/* Checks each named state. */
	for (index = 0U;
	     index < request->count;
	     index++) {
		state = &request->planes[index];
		object = (struct xe_user_object *)objects[index];

		/* The primary, then the overlay; no other plane exists. */
		if (state->plane == GPU_DISPLAY_PLANE_PRIMARY) {
			error = xe_overlay_check_primary(state, object, width, height, &named->layout);
			if (error != 0)
				return error;
			named->primary = state;
			named->primary_object = object;
		} else if (state->plane == XE_OVERLAY_PLANE) {
			error = xe_overlay_check_picture(overlay, state, object, images[index], width, height, &named->checked);
			if (error != 0)
				return error;
			named->picture_state = state;
			named->picture_object = object;
			named->picture_image = images[index];
		} else {
			return EINVAL;
		}
	}

	/* Succeeded: the named states are ones the panel takes. */
	return 0;
}

/*
 * Compares each named state's serial with the plane's last recorded one.
 *
 * A state whose serial is not above it is dropped; the others are applied.
 * *applied is the number of states applied.  Nothing is recorded yet.
 */
static void
xe_overlay_serials(
	const struct xe_overlay *overlay,
	struct xe_overlay_named *named,
	unsigned *applied)
{
	/* Starts with none applied. */
	*applied = 0U;

	/* The primary's serial. */
	if (named->primary != NULL && named->primary->serial > overlay->serial[0]) {
		named->primary_applied = 1;
		(*applied)++;
	}

	/* The overlay's serial. */
	if (named->picture_state != NULL && named->picture_state->serial > overlay->serial[XE_OVERLAY_PLANE]) {
		named->picture_applied = 1;
		(*applied)++;
	}
}

/* Tells each named state whether it was applied or dropped. */
static void
xe_overlay_results(
	const struct xe_overlay_named *named)
{
	/* The primary's result. */
	if (named->primary != NULL) {
		named->primary->result = GPU_DISPLAY_PLANE_DROPPED;
		if (named->primary_applied)
			named->primary->result = GPU_DISPLAY_PLANE_APPLIED;
	}

	/* The overlay's result. */
	if (named->picture_state != NULL) {
		named->picture_state->result = GPU_DISPLAY_PLANE_DROPPED;
		if (named->picture_applied)
			named->picture_state->result = GPU_DISPLAY_PLANE_APPLIED;
	}
}

/*
 * Reports the surface address the planes scan for a picture: its slot's
 * address, or 0 for no picture.
 */
static uint64_t
xe_overlay_picture_surface(
	const struct xe_overlay *overlay,
	const struct xe_overlay_picture *picture)
{
	/* No picture is shown. */
	if (picture->shown == 0)
		return 0U;

	/* The slot the picture is bound in. */
	return overlay->slot[picture->slot].ggtt_address;
}

/*
 * Binds the picture a commit shows, or stamps the use of the one it keeps.
 *
 * A new picture (a shown state with an image) is bound; a picture that
 * only moves keeps its slot, whose use is stamped; a commit that does not
 * name the overlay changes no use.  *picture's slot is set.  Returns 0, or
 * EINVAL (never in practice: the picture was read already) or ENOSPC.
 */
static int
xe_overlay_commit_bind(
	struct xe_overlay *overlay,
	const struct xe_overlay_named *named,
	struct xe_overlay_picture *picture)
{
	uint64_t bytes;
	unsigned index;
	int error;

	/* Nothing to bind for a picture that is not shown, or that the commit does not name. */
	if (picture->shown == 0)
		return 0;
	if (!named->picture_applied)
		return 0;

	/* A picture that only moves keeps its slot, which is used again. */
	if ((named->picture_state->flags & GPU_DISPLAY_PLANE_IMAGE) == 0U) {
		overlay->binds++;
		overlay->slot[picture->slot].used = overlay->binds;

		/* Succeeded: the picture's slot is used again. */
		return 0;
	}

	/* A new picture takes the bytes its descriptor says. */
	error = xe_overlay_picture_bytes(named->picture_image, picture->uv_offset, &bytes);
	if (error != 0)
		return EINVAL;

	/* Finds or makes the picture's slot. */
	error = xe_overlay_slot_take(overlay,
				     named->picture_object,
				     named->picture_image->offset,
				     bytes,
				     picture->tile4,
				     &index);
	if (error != 0)
		return error;
	picture->slot = index;

	/* Succeeded: the picture is bound. */
	return 0;
}

/*
 * Plans the planes for the picture a commit shows.
 *
 * Binds the picture first (the header's order: bind, plan), makes the
 * halves' places, plans the arrangement and refuses one that cannot keep
 * up with the memory's slow points.  A plan that is refused leaves the
 * bound picture in its slot, which an eviction may take back as it is not
 * shown.  Returns 0, EINVAL or ENOSPC.
 */
static int
xe_overlay_commit_plan(
	struct xe_overlay *overlay,
	const struct xe_overlay_named *named,
	struct xe_overlay_change *change)
{
	struct xe_planes_video video;
	struct xe_overlay_picture *picture;
	int error;

	picture = &change->picture;

	/* Binds the picture the commit shows. */
	error = xe_overlay_commit_bind(overlay, named, picture);
	if (error != 0)
		return error;

	/* The halves' places in the picture's slot. */
	if (picture->shown != 0) {
		error = xe_overlay_halves(&overlay->slot[picture->slot], picture, &change->luma, &change->chroma);
		if (error != 0)
			return error;
	}

	/* The picture as the planner takes it. */
	kern_memset(&video, 0, sizeof(video));
	video.shown = picture->shown;
	video.below = picture->below;
	video.layout = XE_PLANES_LINEAR;
	if (picture->tile4)
		video.layout = XE_PLANES_TILE4;
	video.src_x = picture->src_x;
	video.src_y = picture->src_y;
	video.src_width = picture->src_width;
	video.src_height = picture->src_height;
	video.dst_x = picture->dst_x;
	video.dst_y = picture->dst_y;
	video.dst_width = picture->dst_width;
	video.dst_height = picture->dst_height;

	/* Plans the planes, the desktop in either layout a present may flip it to. */
	error = drv_xe_planes_plan(&change->pipe, XE_PLANES_EITHER, &video, &change->plan);
	if (error != 0)
		return error;

	/* A picture the planes cannot keep up with is composed instead. */
	if (picture->shown != 0) {
		error = xe_overlay_fits(&change->pipe, &change->plan);
		if (error != 0)
			return error;
	}

	/* Succeeded: the arrangement for the picture. */
	return 0;
}

/*
 * Makes the desktop's words before and after the commit.
 *
 * The words now are read from the plane the desktop is on (plane 1 while
 * the overlay has written nothing).  When the primary names a new frame it
 * is made ready (a shared frame is scanned out where it lies) and its words
 * follow: the plane's control with its colour order and tiling, the stride
 * field and the surface.  Otherwise the words stay.
 *
 * The primary's frame may have been copied into the buffer the plane does
 * not show, which advances the native display's buffer, and a commit that
 * then fails to write leaves it advanced: the next presentation may copy
 * into the buffer the plane shows now (a frame that is torn once; it
 * cannot fault).  It happens only when the builder fails, which it does
 * not.
 *
 * Returns 0, EIO (the native display failed) or EINVAL (the frame does not
 * suit the plane).
 */
static int
xe_overlay_commit_desktop(
	struct xe_overlay *overlay,
	const struct xe_overlay_named *named,
	struct xe_overlay_change *change)
{
	struct xe_native_desktop frame;
	unsigned plane;
	uint32_t control;
	int error;

	/* The plane the desktop is on and its words now. */
	plane = 1U;
	if (overlay->arrangement.count != 0U)
		plane = overlay->arrangement.desktop_plane;
	xe_overlay_desktop_now(overlay, plane, &change->now);
	change->desktop = change->now;

	/* Without a new frame the desktop's words stay. */
	if (named->primary == NULL || !named->primary_applied)
		return 0;
	if ((named->primary->flags & GPU_DISPLAY_PLANE_IMAGE) == 0U)
		return 0;

	/* Makes the frame ready where it lies (a shared frame) or in the buffer the plane does not show. */
	error = drv_xe_native_desktop_surface(overlay->device, named->primary_object, &named->layout, 1, &frame);
	if (error == EINVAL)
		return EINVAL;
	if (error != 0)
		return EIO;

	/* The plane's control keeps what it was on with and takes the frame's colour order and tiling. */
	control = change->now.control & ~(XE_DE_PLANE_RGB_ORDER | XE_DE_PLANE_TILING_MASK);
	if (frame.format == GPU_PIXEL_RGBA8888)
		control |= XE_DE_PLANE_RGB_ORDER;
	if (frame.tile4)
		control |= XE_DE_PLANE_TILING_4;
	else
		control |= XE_DE_PLANE_TILING_LINEAR;

	/* The desktop's words after the commit. */
	change->desktop.control = control;
	change->desktop.stride = drv_xe_native_stride_field(frame.stride, frame.tile4);
	change->desktop.surface = frame.surface;

	/* Succeeded: the desktop's words after the commit. */
	return 0;
}

/*
 * Writes one plane update and, when it turned a plane off with no change of
 * surface, waits for a frame boundary.
 *
 * The native display writes the update in its window (and without one when
 * none is found); a failure there took the planes off by itself and told the
 * overlay.  An update whose latch cannot be seen (unseen) leaves the plane
 * it turned off reading its picture until the next vertical blank, so the
 * boundary is waited for, or the next commit could take the picture's slot
 * away while it is read.  When no boundary comes in a second the pipe has
 * stopped, and the planes read nothing meanwhile; the next vertical blank
 * latches the update before any read.
 *
 * Returns 0, or EIO (the native display failed, or an update it refused,
 * which does not happen).
 */
static int
xe_overlay_write(
	struct xe_overlay *overlay,
	const struct xe_native_plane_update *update,
	int unseen)
{
	int error;

	/* Writes the update. */
	error = drv_xe_native_plane_update(overlay->device, update);
	if (error == EIO)
		return EIO;
	if (error != 0) {
		kern_logf("xe: overlay: XXX the planes' update was refused: %d\n", error);
		return EIO;
	}

	/* The update is written. */
	overlay->updates++;

	/* An update whose latch is not seen is followed by a frame boundary. */
	if (unseen) {
		error = xe_overlay_frame_wait(overlay);
		if (error == EIO)
			return EIO;
	}

	/* Succeeded: the update is armed. */
	return 0;
}

/*
 * Changes the planes in two updates when one does not hold the writes.
 *
 * The first takes the picture off (the desktop alone, with the desktop's
 * words as they are now) and waits for it to latch; the second puts the
 * arrangement and the picture on, with the desktop's new frame if there is
 * one, so a new frame is never shown while the writes are split.  The
 * picture is off for one frame.  The first update's own latch need not be
 * seen: the second update waits for it to latch, and the second's latch
 * (its picture planes' surfaces change) is seen after the first's.  The old
 * picture's slot is the record's until the commit's slot take, which runs
 * before the first update, so it is not given back meanwhile.
 *
 * The second update does not fail to fit (the arrangement without a picture
 * to one with it takes at most 40 writes).  If its build failed, the
 * picture would be off while the sessions think it is shown, so they are
 * told it is lost.
 *
 * Returns 0, EIO, or EINVAL when nothing was written.
 */
static int
xe_overlay_change_two(
	struct xe_overlay *overlay,
	const struct xe_overlay_change *change)
{
	struct xe_plane_arrangement none;
	struct xe_planes_video video;
	struct xe_overlay_picture empty;
	struct xe_native_plane_update update;
	const struct xe_overlay_half *luma;
	const struct xe_overlay_half *chroma;
	uint64_t tick;
	int unseen;
	int error;

	/* The arrangement without the picture. */
	kern_memset(&video, 0, sizeof(video));
	error = drv_xe_planes_plan(&change->pipe, XE_PLANES_EITHER, &video, &none);
	if (error != 0) {
		kern_logf("xe: overlay: XXX the planes without the picture could not be planned: %d\n", error);
		xe_overlay_none(&overlay->arrangement, &none);
	}

	/* The first update takes the picture off, with the desktop's words as they are now. */
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: overlay: the change takes two updates (the picture is off for one frame)\n");
	kern_memset(&empty, 0, sizeof(empty));
	error = xe_overlay_build(&overlay->arrangement,
				 &overlay->record,
				 change->now.surface,
				 change->old_picture_surface,
				 &none,
				 &empty,
				 NULL,
				 NULL,
				 &change->now,
				 &change->pipe,
				 &update,
				 &unseen);
	if (error != 0) {
		kern_logf("xe: overlay: XXX the picture could not be taken off: %d\n", error);
		return EINVAL;
	}

	/* Writes it; its latch is not seen apart from the second's. */
	error = xe_overlay_write(overlay, &update, 0);
	if (error != 0)
		return error;

	/* Waits for it to latch. */
	error = drv_xe_native_wait(overlay->device, XE_OVERLAY_LATCH_NS, &tick);
	if (error == EIO)
		return EIO;
	if (error != 0) {
		kern_logf("xe: overlay: XXX the picture's removal did not latch\n");
		return EIO;
	}

	/* The planes show the desktop alone and no picture. */
	overlay->arrangement = none;
	kern_memset(&overlay->record, 0, sizeof(overlay->record));

	/* The second update puts the arrangement and the picture on, with the desktop's new words. */
	luma = NULL;
	chroma = NULL;
	if (change->picture.shown != 0) {
		luma = &change->luma;
		chroma = &change->chroma;
	}
	error = xe_overlay_build(&none,
				 &empty,
				 change->now.surface,
				 0U,
				 &change->plan,
				 &change->picture,
				 luma,
				 chroma,
				 &change->desktop,
				 &change->pipe,
				 &update,
				 &unseen);
	if (error != 0) {
		kern_logf("xe: overlay: XXX the second of two updates does not fit; the picture stays off\n");
		drv_gpu_display_overlay_lost(overlay->gpu);
		return EIO;
	}

	/* Writes it. */
	error = xe_overlay_write(overlay, &update, unseen);
	if (error != 0)
		return error;

	/* Succeeded: the arrangement and the picture are armed. */
	return 0;
}

/*
 * Builds the update that makes the planes what the change says and writes
 * it, in two updates when one does not hold the writes.
 *
 * Returns 0, or EIO (the native display failed) or EINVAL.
 */
static int
xe_overlay_change_write(
	struct xe_overlay *overlay,
	const struct xe_overlay_change *change)
{
	struct xe_native_plane_update update;
	const struct xe_overlay_half *luma;
	const struct xe_overlay_half *chroma;
	int unseen;
	int error;

	/* A picture that is not shown has no halves. */
	luma = NULL;
	chroma = NULL;
	if (change->picture.shown != 0) {
		luma = &change->luma;
		chroma = &change->chroma;
	}

	/* Builds the one update. */
	error = xe_overlay_build(&overlay->arrangement,
				 &overlay->record,
				 change->now.surface,
				 change->old_picture_surface,
				 &change->plan,
				 &change->picture,
				 luma,
				 chroma,
				 &change->desktop,
				 &change->pipe,
				 &update,
				 &unseen);

	/* Writes in two updates what does not fit one. */
	if (error == E2BIG) {
		error = xe_overlay_change_two(overlay, change);
		if (error != 0)
			return error;

		/* Succeeded: the two updates are armed. */
		return 0;
	}
	if (error != 0) {
		kern_logf("xe: overlay: XXX the planes' update could not be made: %d\n", error);
		return EIO;
	}

	/* Writes the update. */
	error = xe_overlay_write(overlay, &update, unseen);
	if (error != 0)
		return error;

	/* Succeeded: the update is armed. */
	return 0;
}

/*
 * Changes the planes as a commit asks; the caller holds the lease mutex
 * and the overlay's lock, and the overlay is offered.
 *
 * Checks the named states first and writes nothing before they are all
 * good (a refusal leaves nothing recorded).  Then drops the states whose
 * serial is old, waits for the flip or update before to latch (the planes
 * then read only the recorded picture), binds, plans, makes the desktop's
 * words, writes, records, and waits for the update to latch when asked.  The
 * results of the named states are told once the commit is over without an
 * error.
 *
 * Returns 0 (with *recorded nonzero when a state was recorded), EINVAL,
 * ENOSPC, or EIO when the native display failed (it took the planes off by
 * itself and the failure cleared the record and the arrangement).
 */
static int
xe_overlay_commit_locked(
	struct xe_overlay *overlay,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request,
	int *recorded)
{
	struct xe_device *device;
	struct xe_overlay_named named;
	struct xe_overlay_change change;
	uint32_t width;
	uint32_t height;
	uint64_t tick;
	unsigned applied;
	uint32_t need;
	int raised;
	int hide;
	int error;

	device = overlay->device;

	/* The extent the panel shows frames at. */
	drv_xe_native_extent(device, &width, &height);

	/* Checks every named state; a refusal changes nothing. */
	error = xe_overlay_named_read(overlay, objects, images, request, width, height, &named);
	if (error != 0)
		return error;

	/* Drops the states whose serial is old; with none left there is nothing to change. */
	xe_overlay_serials(overlay, &named, &applied);
	if (applied == 0U) {
		xe_overlay_results(&named);

		/* Succeeded: every named state was dropped. */
		return 0;
	}

	/* The picture the commit leaves: the named one, or the recorded one. */
	kern_memset(&change, 0, sizeof(change));
	change.picture = overlay->record;
	if (named.picture_applied)
		change.picture = named.checked;

	/* A picture is composed while the frame buffer compressor runs; hiding one is not refused. */
	if (change.picture.shown != 0) {
		error = xe_overlay_compressing(overlay);
		if (error != 0)
			return error;
	}

	/* Waits for the flip or update before to latch: from then on the planes read only the recorded picture. */
	error = drv_xe_native_wait(device, XE_OVERLAY_LATCH_NS, &tick);
	if (error == EIO)
		return EIO;
	if (error != 0) {
		kern_logf("xe: overlay: XXX the update before did not latch\n");
		return EIO;
	}

	/* The pipe's facts the plan is made on; the native display lost its window's plan when it cannot give them. */
	error = drv_xe_native_planes_pipe(device, &change.pipe);
	if (error != 0)
		return EIO;

	/* The highest CD clock the plan may count on: the planes' need is raised to before they are written. */
	change.pipe.cdclk_khz = drv_xe_native_cdclk_ceiling(device);

	/* Binds the picture and plans the planes. */
	error = xe_overlay_commit_plan(overlay, &named, &change);
	if (error != 0)
		return error;

	/*
	 * Raises the CD clock to what the planes need before any is written.
	 * The old picture is read until the new update latches, so the larger
	 * of the two arrangements' needs is asked for.  A plan that fits the
	 * ceiling but not the clock leaves the picture composed by the program.
	 */
	need = overlay->arrangement.min_cdclk_khz;
	if (change.plan.min_cdclk_khz > need)
		need = change.plan.min_cdclk_khz;
	error = drv_xe_native_cdclk_raise(device, need);
	if (error != 0) {
		kern_logf("xe: overlay: the CD clock cannot carry the planes (%u kHz, error %d); the picture is composed\n", (unsigned)need, error);
		return ENOSPC;
	}

	/* The desktop's words before and after, and the surface the old picture's planes scan. */
	error = xe_overlay_commit_desktop(overlay, &named, &change);
	if (error != 0)
		return error;
	change.old_picture_surface = (uint32_t)xe_overlay_picture_surface(overlay, &overlay->record);

	/* Writes the update (or the two updates). */
	error = xe_overlay_change_write(overlay, &change);
	if (error != 0)
		return error;

	/* Records the states that were applied, the picture and the arrangement. */
	if (named.primary_applied)
		overlay->serial[GPU_DISPLAY_PLANE_PRIMARY] = named.primary->serial;
	if (named.picture_applied)
		overlay->serial[XE_OVERLAY_PLANE] = named.picture_state->serial;
	overlay->record = change.picture;
	overlay->arrangement = change.plan;
	overlay->commits++;
	*recorded = 1;
	xe_overlay_results(&named);

	/*
	 * A commit that hides the picture while the clock runs raised lets it
	 * go back once the hiding update has latched, since no plane reads a
	 * shrunk picture after it.
	 */
	hide = 0;
	if (change.picture.shown == 0) {
		raised = drv_xe_native_cdclk_raised(device);
		if (raised != 0)
			hide = 1;
	}

	/* Waits for the update to latch when the commit asks for it. */
	if ((request->flags & GPU_DISPLAY_COMMIT_WAIT) != 0U) {
		error = drv_xe_native_wait(device, XE_OVERLAY_LATCH_NS, &tick);
		if (error == EIO)
			return EIO;
		if (error != 0)
			kern_logf("xe: overlay: XXX the commit's update did not latch\n");

		/* The hiding update latched: the clock goes back. */
		if (error == 0 && hide != 0)
			drv_xe_native_cdclk_settle(device);
	} else if (hide != 0) {
		/* The commit did not ask to wait, but the clock may not go back before the hiding update latches. */
		error = drv_xe_native_wait(device, XE_OVERLAY_LATCH_NS, &tick);
		if (error == EIO)
			return EIO;
		if (error != 0) {
			kern_logf("xe: overlay: the CD clock stays raised (the hiding update did not latch)\n");
			return 0;
		}

		/* The hiding update latched: the clock goes back. */
		drv_xe_native_cdclk_settle(device);
	}

	/* Succeeded: the commit is recorded and armed. */
	return 0;
}

/*
 * Records a commit made while the panel is held for a sleep or a power
 * off: the named states are checked as a commit's are, the ones whose
 * serial is above the plane's last are recorded as applied, and no picture
 * is bound, no plane written and no clock raised.  The picture and the
 * arrangement the last update left stay what they are (the sleep's yield
 * took the picture off), and commit_held is set for the wake to tell the
 * sessions the picture is lost.  The caller holds the overlay's lock.
 *
 * Returns 0, or what the check of a state refuses.
 */
static int
xe_overlay_commit_held(
	struct xe_overlay *overlay,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request,
	int *recorded)
{
	struct xe_overlay_named named;
	uint32_t width;
	uint32_t height;
	unsigned applied;
	int error;

	/* The extent the panel shows frames at. */
	drv_xe_native_extent(overlay->device, &width, &height);

	/* Checks every named state; a refusal changes nothing. */
	error = xe_overlay_named_read(overlay, objects, images, request, width, height, &named);
	if (error != 0)
		return error;

	/* Drops the states whose serial is old. */
	xe_overlay_serials(overlay, &named, &applied);
	xe_overlay_results(&named);
	if (applied == 0U)
		return 0;

	/* The applied states' serials are recorded, so an older state is dropped later; nothing else is. */
	if (named.primary_applied)
		overlay->serial[GPU_DISPLAY_PLANE_PRIMARY] = named.primary->serial;
	if (named.picture_applied)
		overlay->serial[XE_OVERLAY_PLANE] = named.picture_state->serial;
	overlay->commit_held = 1U;
	overlay->commits++;
	*recorded = 1;

	/* Succeeded: the commit is recorded and the wake tells the sessions. */
	return 0;
}

/* Tells the sessions the overlay picture recorded while the panel was held is lost. */
void
drv_xe_overlay_wake(
	struct xe_device *device)
{
	struct xe_overlay *overlay;
	int lost;

	/* Without the overlay there is nothing recorded. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* A commit recorded while the panel was held is forgotten, and the sessions are told. */
	mutex_lock(&overlay->lock);

	lost = 0;
	if (overlay->commit_held != 0U) {
		overlay->commit_held = 0U;
		lost = 1;
	}

	mutex_unlock(&overlay->lock);

	/* Tells the sessions the picture they committed is not shown; they commit it again. */
	if (lost)
		drv_gpu_display_overlay_lost(overlay->gpu);
}
