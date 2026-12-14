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
 * registers' words of a plane update, and the way a picture is taken off
 * (the lease's end, the yield and the native display's failure) are made
 * here.  XXX: the commit is not implemented yet; the overlay is not
 * offered to a client until it is.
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
static int xe_overlay_take_off(struct xe_overlay *overlay, int tell);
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
	uint32_t compression;
	const char *compression_text;

	/* Leaves the overlay out of a build that does not offer it, so every other function finds none. */
	if (XE_OVERLAY_ENABLE == 0) {
		kern_logf("xe: overlay: off in this build (XE_OVERLAY_ENABLE)\n");
		return ENODEV;
	}

	/* The overlay needs the native display's engine. */
	de = drv_xe_native_de(device);
	if (de == NULL)
		return ENODEV;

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
	kern_logf("xe: overlay: the panel's overlay plane is ready (%u slots; frame buffer compression %s)\n",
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
 */
int
drv_xe_overlay_display_commit(
	struct xe_device *device,
	void *const *objects,
	const struct gpu_image_descriptor *const *images,
	struct gpu_display_commit *request,
	int *recorded)
{
	(void)device;
	(void)objects;
	(void)images;
	(void)request;
	(void)recorded;

	/* Not implemented: the overlay is not offered. */
	return EOPNOTSUPP;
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

	/* Does nothing without the overlay. */
	overlay = device->overlay;
	if (overlay == NULL)
		return;

	/* Takes the picture off the planes. */
	mutex_lock(&overlay->lock);

	(void)xe_overlay_take_off(overlay, 0);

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

	(void)xe_overlay_take_off(overlay, 1);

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
	uint64_t chroma_bytes;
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

	/* Reads where the Y rows and the CbCr rows lie as the descriptor's tiling says. */
	if (image->tiling == GPU_IMAGE_INTEL_TILE_4) {
		/* Tile4: the bytes the tiles take, from the CbCr offset the parameter gives. */
		error = xe_image_nv12_tile4_bytes(image, &bytes);
		if (error != 0)
			return EINVAL;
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

		/* The picture ends where its CbCr rows end, or where its Y rows do if they end later. */
		chroma_bytes = (uint64_t)image->stride * (((uint64_t)image->height + 1U) / 2U);
		bytes = uv_offset + chroma_bytes;
		if (bytes < luma_bytes)
			bytes = luma_bytes;
	} else {
		/* Another tiling is not one the plane scans. */
		return EINVAL;
	}

	/* The picture lies inside its object; the sum cannot wrap. */
	if (image->offset > UINT64_MAX - bytes)
		return EINVAL;
	if (image->offset + bytes > object_bytes)
		return EINVAL;

	/* The source starts and ends on whole chroma samples. */
	if ((state->src_x % 2U) != 0U ||
	    (state->src_y % 2U) != 0U ||
	    (state->src_width % 2U) != 0U ||
	    (state->src_height % 2U) != 0U)
		return EINVAL;

	/* The source is a size the plane and its scaler take. */
	if (state->src_width < XE_PLANES_NV12_MIN_WIDTH ||
	    state->src_width > XE_PLANES_NV12_MAX_WIDTH ||
	    state->src_height < XE_PLANES_NV12_MIN_HEIGHT ||
	    state->src_height > XE_PLANES_MAX_HEIGHT)
		return EINVAL;

	/* The source lies inside the picture. */
	if ((uint64_t)state->src_x + state->src_width > state->width)
		return EINVAL;
	if ((uint64_t)state->src_y + state->src_height > state->height)
		return EINVAL;

	/* The destination is not empty and lies inside the pipe. */
	if (state->dst_width == 0U || state->dst_height == 0U)
		return EINVAL;
	if ((uint64_t)state->dst_x + state->dst_width > pipe_width)
		return EINVAL;
	if ((uint64_t)state->dst_y + state->dst_height > pipe_height)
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
 */
static int
xe_overlay_take_off(
	struct xe_overlay *overlay,
	int tell)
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

	/* Gives the slots back only when the boundary came. */
	if (error == 0)
		xe_overlay_slots_free(overlay);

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
