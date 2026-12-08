/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the resident output's overlay (display/overlay.c with
 * display/present.c's commit and display.c's operations) on the register
 * model, with a lit screen made by hand (its plan as the 5330's panel's),
 * a model of the GGTT's display window (first fit, aligned and guarded as
 * the real one) and of the share references, and the request worker
 * served on the asking thread: the overlay plane's limits and the query's
 * overlay; the commit's refusals (another session, an old generation, a
 * picture the planes cannot show), each writing and binding nothing; a
 * picture under the desktop and its words; a stale serial DROPPED; the
 * record's number above the adopted one until the vblank adopts it, and
 * the next commit's latch; a shrink past the running CD clock refused
 * with nothing written or bound; the eviction of the picture used
 * longest ago, never the one shown; the display window's room for 24
 * overlay pictures and 4 desktop frames; the lease's end (the desktop
 * alone on plane 1, every picture back) and a claim's serials from 1; the
 * window's end and its tell; the overlays given up (ENOSPC).
 *
 *   sh plan/tools/i915-display/run-xd-host-tests.sh
 */

#include "host-test.h"
#include "xd-fake-regs.h"

#include "../../display/internal.h"
#include "../../display/display.h"
#include "../../display/overlay.h"
#include "../../display/present.h"
#include "../../i915.h"
#include "../../ggtt.h"
#include "../../memory.h"
#include "../../session.h"
#include "../../worker.h"

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <kern/pmem.h>
#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <stdint.h>
#include <string.h>

/* The 5330's Alder Lake-P. */
#define I915_HO_ADLP			0x46a6U
#define I915_HO_ADLP_REVID		0x0cU

/* The resident output's identity without the hotplug path (display.c). */
#define I915_HO_DISPLAY_ID		1U
#define I915_HO_GENERATION		1U

/* The desktop's buffer the lit screen shows. */
#define I915_HO_SURF_A			0x00100000U

/* The pictures' objects, and the bytes of each (a 1080p NV12 picture in Y tiles fits). */
#define I915_HO_OBJECTS			32U
#define I915_HO_OBJECT_BYTES		0x00400000U

/* The display window of the model: its first GGTT page and its pages (the real window's), and the guards. */
#define I915_HO_WINDOW_FIRST		0x10000U
#define I915_HO_WINDOW_PAGES		262144U
#define I915_HO_GUARD			168U

/* The registers of pipe A the checks read. */
#define I915_HO_FRAME			0x70040U
#define I915_HO_PLANE1_CTL		0x70180U
#define I915_HO_PLANE1_COLOR		0x701ccU
#define I915_HO_PLANE1_BUF		0x7027cU
#define I915_HO_PLANE2_CTL		0x70280U
#define I915_HO_PLANE2_COLOR		0x702ccU
#define I915_HO_PLANE4_CTL		0x70480U
#define I915_HO_PLANE4_SURF		0x7049cU

/*
 * The model of the GGTT's display window: which pages are taken, the
 * bindings made and given back, and the share references the slots took
 * and gave back.
 */
struct i915_ho_ggtt {
	uint8_t taken[I915_HO_WINDOW_PAGES];
	unsigned binds;
	unsigned unbinds;
	unsigned bound;
	unsigned share_puts;
	unsigned last_align;
};

static struct i915_device i915_ho_device;
static struct i915_display i915_ho_display;
static struct i915_session i915_ho_session[2];
static struct drv_gpu_ops i915_ho_ops;
static struct i915_xd_backend i915_ho_backend;
static struct i915_ho_ggtt i915_ho_ggtt;
static struct i915_gem_object i915_ho_object[I915_HO_OBJECTS];
static unsigned i915_ho_items;
static unsigned i915_ho_lost;
static unsigned i915_ho_flushes;

static void i915_ho_setup(void);
static void i915_ho_light(void);
static uint64_t i915_ho_claim(unsigned session);
static int i915_ho_commit(unsigned session, uint64_t lease, uint64_t generation, struct gpu_display_plane_state *planes, unsigned count, void **objects, const struct gpu_image_descriptor **images, uint64_t *sequence, uint64_t *adopted);
static void i915_ho_picture(struct gpu_display_plane_state *state, struct gpu_image_descriptor *image, uint64_t serial, int below, uint32_t width, uint32_t height, uint32_t dst_width, uint32_t dst_height, int tiled);
static void i915_ho_primary(struct gpu_display_plane_state *state, uint64_t serial);
static void i915_ho_vblank(void);
static unsigned i915_ho_slots(void);
static void i915_ho_test_info(uint64_t lease);
static void i915_ho_test_refusals(uint64_t lease);
static void i915_ho_test_under(uint64_t lease);
static void i915_ho_test_slots(uint64_t lease);
static void i915_ho_test_budget(void);
static void i915_ho_test_lease_end(uint64_t lease);
static void i915_ho_test_window_end(void);
static void i915_ho_test_given_up(void);
static int i915_ho_power_domain(void *ctx, unsigned use, unsigned index, int thunderbolt);
static int i915_ho_power_get(void *ctx, int domain);
static void i915_ho_power_put(void *ctx, int domain, int cookie);
static void i915_ho_power_put_async(void *ctx, int domain, int cookie, int delay_ms);
static int i915_ho_vblank_get(void *ctx, int pipe);
static void i915_ho_vblank_put(void *ctx, int pipe);
static long i915_ho_vblank_sleep(void *ctx, int pipe, long ticks);
static void i915_ho_irq(void *ctx);
static void i915_ho_arm_event(void *ctx, int pipe);
static int i915_ho_wait_event(void *ctx, int pipe, unsigned timeout_ms);
static void i915_ho_cancel_event(void *ctx, int pipe);
static uint32_t i915_ho_read32(void *ctx, uint32_t reg);
static void i915_ho_error(void *ctx, const char *what);

/* Runs the families in order. */
int
main(void)
{
	uint64_t lease;
	int status;

	/* The device, its display with a lit resident screen, a lease. */
	i915_ho_setup();
	lease = i915_ho_claim(0U);

	/* The families. */
	i915_ho_test_info(lease);
	i915_ho_test_budget();
	i915_ho_test_refusals(lease);
	i915_ho_test_under(lease);
	i915_ho_test_slots(lease);
	i915_ho_test_lease_end(lease);
	i915_ho_test_window_end();
	i915_ho_test_given_up();

	/* Reports the tally. */
	status = i915_host_report("host_xd_overlay_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}

/* Makes the device and its display, binds the operations, and lights the resident screen by hand. */
static void
i915_ho_setup(void)
{
	struct i915_xd_choice choice;
	unsigned index;
	int error;

	/* The device and the display know each other; the display has an output of 1920x1080 (HDMI: its own mode). */
	i915_ho_device.display = &i915_ho_display;
	i915_ho_display.device = &i915_ho_device;
	i915_ho_display.rctx.lcd = &i915_ho_display.rlcd;
	i915_ho_display.output.kind = I915_OUTPUT_KIND_HDMI;
	i915_ho_display.output.mode.clock_khz = 138700;
	i915_ho_display.output.mode.hdisplay = 1920U;
	i915_ho_display.output.mode.htotal = 2080U;
	i915_ho_display.output.mode.vdisplay = 1080U;
	i915_ho_display.output.mode.vtotal = 1111U;

	/* Alder Lake-P's description. */
	error = drv_i915_xd_platform_choose(I915_HO_ADLP, I915_HO_ADLP_REVID, 0, 0U, &choice);
	i915_host_check(error == 0, "V0: the 5330's description is chosen");
	i915_ho_display.xd.choice = choice;
	drv_i915_xd_pictures_init(&i915_ho_display.xd.pictures, choice.platform);

	/* The pictures' objects: physically contiguous runs. */
	for (index = 0U; index < I915_HO_OBJECTS; index++) {
		i915_ho_object[index].run.paddr = (uintptr_t)(0x100000000ULL + (uint64_t)index * 0x01000000ULL);
		i915_ho_object[index].bytes = I915_HO_OBJECT_BYTES;
	}

	/* The operations the node offers, and the lit screen. */
	drv_i915_display_bind_ops(&i915_ho_device, &i915_ho_ops);
	i915_ho_light();
}

/*
 * Lights the resident screen by hand on the register model: the 5330's
 * panel plan (138.7 MHz, 2080 x 1111, the latencies 3/54/83/102/147/147
 * us, the pipe's buffer 0..4096 with the cursor's 36 blocks and the
 * plane's 0..4060), the desktop on plane 1 at SURF_A, the frame counter at
 * 1000 and the scan line far from the blank.
 */
static void
i915_ho_light(void)
{
	static const uint16_t latency[8] = { 3, 54, 83, 102, 147, 147, 144, 144 };
	struct i915_xd_io_hooks hooks;
	struct i915_xd_picture *pic;

	/* The model: every surface latches as written; the pipe runs. */
	i915_xd_fake_reset();
	i915_xd_fake_hooks(&hooks);
	i915_xd_fake_rule_mirror(0x7019cU, 0xffffffffU, 0x701acU, 0, 0U);
	i915_xd_fake_rule_mirror(0x7029cU, 0xffffffffU, 0x702acU, 0, 0U);
	i915_xd_fake_rule_mirror(0x7049cU, 0xffffffffU, 0x704acU, 0, 0U);
	i915_xd_fake_set(0x70000U, 100U);
	i915_xd_fake_set(I915_HO_FRAME, 1000U);
	i915_xd_fake_set(0x7027cU, 0x0fdb0000U);
	i915_xd_fake_set(0x7019cU, I915_HO_SURF_A);
	i915_xd_fake_set(0x701acU, I915_HO_SURF_A);
	i915_xd_fake_set(I915_HO_PLANE1_CTL, 0x94000000U);
	drv_i915_xd_io_set_hooks(&i915_ho_display.xd.io, &hooks);

	/* The backend's hooks the flips and updates use. */
	memset(&i915_ho_backend, 0, sizeof(i915_ho_backend));
	i915_ho_backend.read32 = i915_ho_read32;
	i915_ho_backend.power_domain = i915_ho_power_domain;
	i915_ho_backend.power_get = i915_ho_power_get;
	i915_ho_backend.power_put = i915_ho_power_put;
	i915_ho_backend.power_put_async = i915_ho_power_put_async;
	i915_ho_backend.vblank_get = i915_ho_vblank_get;
	i915_ho_backend.vblank_put = i915_ho_vblank_put;
	i915_ho_backend.vblank_sleep = i915_ho_vblank_sleep;
	i915_ho_backend.irq_off = i915_ho_irq;
	i915_ho_backend.irq_on = i915_ho_irq;
	i915_ho_backend.arm_event = i915_ho_arm_event;
	i915_ho_backend.wait_event = i915_ho_wait_event;
	i915_ho_backend.cancel_event = i915_ho_cancel_event;
	i915_ho_backend.error = i915_ho_error;

	/* The screen as a light leaves it. */
	pic = &i915_ho_display.xd.pictures.screen[I915_XD_PICTURE_RESIDENT];
	memset(pic, 0, sizeof(*pic));
	pic->pictures = &i915_ho_display.xd.pictures;
	pic->backend = &i915_ho_backend;
	drv_i915_xd_io_set_hooks(&pic->window, &hooks);
	pic->prepared = 1;
	pic->out.lit = 1;
	pic->out.frame_start_delay = 1U;
	pic->plane_armed = 1;
	pic->config.pipe = 0U;
	pic->config.fb_fourcc = I915_FOURCC_XRGB8888;
	pic->config.fb_modifier = I915_MOD_LINEAR;
	pic->config.fb_width = 1920U;
	pic->config.fb_height = 1080U;
	pic->config.fb_pitch = 7680U;
	memcpy(pic->config.wm_latency, latency, sizeof(latency));
	pic->config.wm_levels = 6U;
	pic->config.wm_ipc = 1;
	pic->config.sagv_block_us = 35U;
	pic->config.cdclk.cdclk_khz = 179200U;
	pic->config.qgv_mbps = 14899U;
	pic->plan.mode = i915_ho_display.output.mode;
	pic->plan.pixel_khz = 138700U;
	pic->plan.wm_levels = 6U;
	pic->plan.pipe_ddb.start = 0U;
	pic->plan.pipe_ddb.end = 4096U;
	pic->plan.plane_ddb.start = 0U;
	pic->plan.plane_ddb.end = 4060U;
	pic->plan.cursor_ddb.start = 4060U;
	pic->plan.cursor_ddb.end = 4096U;
	pic->plane.index = 1U;
	pic->plane.pipe = 0U;
	pic->plane.width = 1920U;
	pic->plane.height = 1080U;
	pic->plane.pitch = 7680U;
	pic->plane.surf = I915_HO_SURF_A;
	pic->plane.alpha = 0xffU;
	drv_i915_xd_plane_words(i915_ho_display.xd.choice.platform, &pic->plane);
	pic->flip.current = I915_HO_SURF_A;

	/* The window is up; the overlay starts with the desktop alone. */
	i915_ho_display.resident_up = 1;
	drv_i915_overlay_window_begin(&i915_ho_display);
}

/* Claims the resident output for a session; returns the lease. */
static uint64_t
i915_ho_claim(
	unsigned session)
{
	struct gpu_display_claim claim;
	int error;

	memset(&claim, 0, sizeof(claim));
	claim.version = GPU_ABI_VERSION;
	claim.size = sizeof(claim);
	claim.display_id = I915_HO_DISPLAY_ID;
	claim.generation = I915_HO_GENERATION;
	error = i915_ho_ops.display->claim(&i915_ho_device, &i915_ho_session[session], &claim);
	if (error != 0)
		return 0U;
	return claim.lease;
}

/* Commits planes through the operation; the number and the adopted one when it succeeds. */
static int
i915_ho_commit(
	unsigned session,
	uint64_t lease,
	uint64_t generation,
	struct gpu_display_plane_state *planes,
	unsigned count,
	void **objects,
	const struct gpu_image_descriptor **images,
	uint64_t *sequence,
	uint64_t *adopted)
{
	static struct gpu_display_commit request;
	unsigned index;
	int error;

	memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.lease = lease;
	request.generation = generation;
	request.count = count;
	request.signal_fd = -1;
	for (index = 0U; index < count; index++)
		request.planes[index] = planes[index];
	error = i915_ho_ops.display->commit(&i915_ho_device, &i915_ho_session[session], (void *const *)objects, images, &request);
	for (index = 0U; index < count; index++)
		planes[index].result = request.planes[index].result;
	*sequence = request.sequence;
	*adopted = request.adopted;
	return error;
}

/*
 * A shown NV12 picture's state and its descriptor: width x height, linear
 * (64-byte rows) or Y-tiled (128-byte rows), at (320,180) at dst_width x
 * dst_height, below the desktop or not.
 */
static void
i915_ho_picture(
	struct gpu_display_plane_state *state,
	struct gpu_image_descriptor *image,
	uint64_t serial,
	int below,
	uint32_t width,
	uint32_t height,
	uint32_t dst_width,
	uint32_t dst_height,
	int tiled)
{
	uint32_t unit;

	unit = 64U;
	if (tiled)
		unit = 128U;
	memset(image, 0, sizeof(*image));
	image->version = GPU_ABI_VERSION;
	image->size = sizeof(*image);
	image->width = width;
	image->height = height;
	image->format = GPU_PIXEL_NV12;
	image->stride = (width + unit - 1U) / unit * unit;
	image->tiling = GPU_IMAGE_LINEAR;
	if (tiled)
		image->tiling = GPU_IMAGE_INTEL_TILE_Y;
	memset(state, 0, sizeof(*state));
	state->plane = 1U;
	state->flags = GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_IMAGE;
	if (below)
		state->flags |= GPU_DISPLAY_PLANE_BELOW;
	state->serial = serial;
	state->handle = 1U;
	state->width = width;
	state->height = height;
	state->stride = image->stride;
	state->format = GPU_PIXEL_NV12;
	state->src_width = width;
	state->src_height = height;
	state->dst_x = 320U;
	state->dst_y = 180U;
	state->dst_width = dst_width;
	state->dst_height = dst_height;
	state->wait_fd = -1;
}

/* The primary's state keeping its frame, over the whole output. */
static void
i915_ho_primary(
	struct gpu_display_plane_state *state,
	uint64_t serial)
{
	memset(state, 0, sizeof(*state));
	state->plane = 0U;
	state->flags = GPU_DISPLAY_PLANE_SHOWN;
	state->serial = serial;
	state->src_width = 1920U;
	state->src_height = 1080U;
	state->dst_width = 1920U;
	state->dst_height = 1080U;
	state->wait_fd = -1;
}

/* A vertical blank: the frame counter moves on and the vblank hook runs. */
static void
i915_ho_vblank(void)
{
	i915_xd_fake_set(I915_HO_FRAME, i915_xd_fake_get(I915_HO_FRAME) + 1U);
	drv_i915_present_vblank(&i915_ho_display, 0U);
}

/* The slots that bind a picture now. */
static unsigned
i915_ho_slots(void)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < I915_OVERLAY_SLOTS; index++) {
		if (i915_ho_display.overlay.slot[index].source != NULL)
			count++;
	}
	return count;
}

/* V1-V4: the overlay plane's limits, and the query's overlay. */
static void
i915_ho_test_info(
	uint64_t lease)
{
	struct gpu_display_overlay_info info;
	int error;

	i915_host_check(lease != 0U, "V1: the session holds the resident output");

	memset(&info, 0, sizeof(info));
	info.display_id = I915_HO_DISPLAY_ID;
	info.generation = I915_HO_GENERATION;
	info.plane = 1U;
	error = i915_ho_ops.display->overlay_info(&i915_ho_device, &i915_ho_session[0], &info);
	i915_host_check(error == 0 && info.max_src_width == 4096U && info.max_src_height == 4320U && info.max_dst_width == 1920U &&
			info.max_dst_height == 1080U && info.formats == GPU_DISPLAY_FORMAT_NV12 &&
			info.flags == (GPU_DISPLAY_OVERLAY_SCALE_UP | GPU_DISPLAY_OVERLAY_SCALE_DOWN_X | GPU_DISPLAY_OVERLAY_SCALE_DOWN_Y),
			"V2: plane 1: NV12 up to 4096x4320, shown inside 1920x1080, scaled up and down");
	info.plane = 2U;
	error = i915_ho_ops.display->overlay_info(&i915_ho_device, &i915_ho_session[0], &info);
	info.plane = 1U;
	info.display_id = 77U;
	i915_host_check(error == EINVAL && i915_ho_ops.display->overlay_info(&i915_ho_device, &i915_ho_session[0], &info) == ENOENT,
			"V3: plane 2 is EINVAL, a display that is not the resident output ENOENT");

	i915_host_check(drv_i915_overlay_available(&i915_ho_display) && (i915_ho_ops.display->flags & DRV_GPU_DISPLAY_PLANE_BELOW) != 0U,
			"V4: the resident output offers its overlay plane (the query's HAS_OVERLAYS), which may go below the primary");
}

/*
 * V5-V9: refusals: another session, an old generation, pictures the planes
 * cannot show; each leaves the number, the registers and the window as
 * they were.
 */
static void
i915_ho_test_refusals(
	uint64_t lease)
{
	struct gpu_display_plane_state planes[2];
	struct gpu_image_descriptor image;
	const struct gpu_image_descriptor *images[2];
	void *objects[2];
	uint64_t sequence;
	uint64_t adopted;
	unsigned writes;
	unsigned binds;
	unsigned refused;
	int error;

	objects[0] = NULL;
	objects[1] = &i915_ho_object[0];
	images[0] = NULL;
	images[1] = &image;
	writes = i915_xd_fake_writes();
	binds = i915_ho_ggtt.binds;

	/* Another session, an old generation. */
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	error = i915_ho_commit(1U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted);
	i915_host_check(error == EBUSY, "V5: another session's commit on the lease is EBUSY");
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION + 1U, planes, 1U, &objects[1], &images[1], &sequence, &adopted);
	i915_host_check(error == ESTALE, "V6: an old generation is ESTALE");

	/* Pictures the planes cannot show, one at a time. */
	refused = 0U;
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	planes[0].format = GPU_PIXEL_BGRA8888;
	image.format = GPU_PIXEL_BGRA8888;
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	planes[0].src_x = 1U;
	planes[0].src_width = 1278U;
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_ho_picture(&planes[0], &image, 1U, 1, 18U, 64U, 18U, 64U, 0);
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_ho_picture(&planes[0], &image, 1U, 1, 1920U, 1080U, 640U, 360U, 0);
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	planes[0].dst_x = 700U;
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	planes[0].stride = 1344U;
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	image.tiling = 0x00010001U;
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 1);
	image.layout_parameter = (1280U * 16U) >> 6;
	if (i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted) == EINVAL)
		refused++;
	i915_host_check(refused == 8U,
			"V7: EINVAL: BGRA on the overlay, an odd source, a source narrower than 20, a shrink of three, a rectangle past the output, a stride not the descriptor's, an unknown layout, a Y-tiled CbCr half off a row of tiles");

	/* The primary is never hidden. */
	i915_ho_primary(&planes[0], 1U);
	planes[0].flags = 0U;
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[0], &images[0], &sequence, &adopted);
	i915_host_check(error == EINVAL, "V8: a hidden primary is EINVAL");

	i915_host_check(i915_xd_fake_writes() == writes && i915_ho_ggtt.binds == binds && i915_ho_items == 0U && i915_ho_display.rd.sequence == 0U,
			"V9: no refusal wrote a register, bound a picture or reached the worker");
}

/*
 * V10-V17: a picture under the desktop: its planes and words, its slot;
 * the number above the adopted one until the vblank; a stale serial
 * DROPPED; the next commit's latch; the wait; a shrink past the running
 * CD clock refused with nothing written.
 */
static void
i915_ho_test_under(
	uint64_t lease)
{
	struct gpu_display_plane_state planes[2];
	struct gpu_image_descriptor image;
	struct gpu_display_wait wait;
	const struct gpu_image_descriptor *images[2];
	void *objects[2];
	struct i915_overlay *overlay;
	uint64_t sequence;
	uint64_t adopted;
	uint64_t first;
	unsigned writes;
	unsigned binds;
	int error;

	overlay = &i915_ho_display.overlay;
	objects[0] = NULL;
	objects[1] = &i915_ho_object[0];
	images[0] = NULL;
	images[1] = &image;

	/* The primary keeps its frame (serial 1), the picture 1280x720 linear under it (serial 1). */
	i915_ho_primary(&planes[0], 1U);
	i915_ho_picture(&planes[1], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 2U, objects, images, &sequence, &adopted);
	first = sequence;
	i915_host_check(error == 0 && planes[0].result == GPU_DISPLAY_PLANE_APPLIED && planes[1].result == GPU_DISPLAY_PLANE_APPLIED &&
			sequence == 1U && adopted < sequence && i915_ho_items == 1U,
			"V10: under the desktop: both planes APPLIED, number 1 armed, the adopted number below it");
	i915_host_check(i915_xd_fake_get(I915_HO_PLANE1_CTL) == 0x81000000U && i915_xd_fake_get(I915_HO_PLANE4_CTL) == 0x81080000U &&
			i915_xd_fake_get(I915_HO_PLANE2_CTL) == 0x94000000U && i915_xd_fake_get(I915_HO_PLANE2_COLOR) == 0x00002020U &&
			i915_ho_slots() == 1U && i915_ho_object[0].share_refs == 1U && i915_ho_ggtt.last_align == 64U &&
			i915_xd_fake_get(I915_HO_PLANE4_SURF) == overlay->shown_surf && overlay->state.arrangement == I915_XD_PLANES_UNDER &&
			i915_ho_flushes == 1U,
			"V11: NV12 on planes 1 and 4, the desktop on plane 2 premultiplied; one slot (256 KiB aligned, a share reference), the Y surface the slot's; the new image written back once");

	/* A stale serial is not recorded, and nothing is written. */
	writes = i915_xd_fake_writes();
	i915_ho_picture(&planes[0], &image, 1U, 0, 1280U, 720U, 1280U, 720U, 0);
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted);
	i915_host_check(error == 0 && planes[0].result == GPU_DISPLAY_PLANE_DROPPED && sequence == first && i915_xd_fake_writes() == writes &&
			i915_ho_items == 1U,
			"V12: a stale serial: DROPPED, the output's last number, nothing written");

	/* The wait: not adopted yet (EAGAIN with no time), then the vblank adopts it. */
	memset(&wait, 0, sizeof(wait));
	wait.version = GPU_ABI_VERSION;
	wait.size = sizeof(wait);
	wait.lease = lease;
	wait.sequence = first;
	error = i915_ho_ops.display->wait(&i915_ho_device, &i915_ho_session[0], &wait);
	i915_ho_vblank();
	i915_host_check(error == EAGAIN && i915_ho_ops.display->wait(&i915_ho_device, &i915_ho_session[0], &wait) == 0 && wait.completed_sequence == first,
			"V13: the commit's number is EAGAIN for a wait with no time, then adopted at the vblank that latches it");

	/* Over the desktop, scaled: the latch of the one before is the frame's; a new number. */
	i915_ho_picture(&planes[0], &image, 2U, 0, 640U, 360U, 1280U, 720U, 0);
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted);
	i915_host_check(error == 0 && sequence == first + 1U && adopted == first && i915_xd_fake_get(I915_HO_PLANE1_CTL) == 0x94000000U && i915_ho_flushes == 2U &&
			i915_xd_fake_get(I915_HO_PLANE2_CTL) == 0x81000000U && i915_xd_fake_get(0x68180U) == 0x84000000U && overlay->state.scaled &&
			i915_ho_slots() == 1U,
			"V14: over the desktop, twice enlarged: number 2 armed, 1 adopted; the picture on plane 2 through scaler 0; the same slot");

	/* The latch of an armed commit that never comes (the frame stays): the next commit's wait fails with EIO. */
	i915_ho_vblank();

	/* A 1080p picture shrunk to 854x480 needs more CD clock than runs: ENOSPC, nothing written or bound. */
	writes = i915_xd_fake_writes();
	binds = i915_ho_ggtt.binds;
	i915_ho_picture(&planes[0], &image, 3U, 1, 1920U, 1080U, 854U, 480U, 1);
	objects[1] = &i915_ho_object[1];
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted);
	i915_host_check(error == ENOSPC && i915_ho_ggtt.binds == binds && i915_ho_display.rd.sequence == first + 1U &&
			i915_xd_fake_get(I915_HO_PLANE2_CTL) == 0x81000000U && overlay->serial[1] == 2U,
			"V15: a shrink past the running CD clock: ENOSPC, nothing bound, the planes and the serial as they were");
	i915_host_check(i915_xd_fake_writes() == writes,
			"V16: ENOSPC wrote no register");

	/* Back under the desktop 1:1, Y-tiled: 1 MiB alignment. */
	i915_ho_picture(&planes[0], &image, 4U, 1, 1280U, 720U, 1280U, 720U, 1);
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, &objects[1], &images[1], &sequence, &adopted);
	i915_host_check(error == 0 && i915_ho_ggtt.last_align == 256U && i915_xd_fake_get(I915_HO_PLANE1_CTL) == 0x81001000U &&
			i915_xd_fake_get(0x68180U) == 0U && !overlay->state.scaled && (i915_xd_fake_get(0x42084U) & 0x40000000U) != 0U,
			"V17: a Y-tiled picture: bound on 1 MiB, Y tiles on plane 1, the scaler let go, the display page table off");
	i915_ho_vblank();
}

/*
 * V18-V20: the slots: 30 pictures one after the other fill the 24 slots
 * and evict the one used longest ago, never the one shown; every slot
 * holds one share reference.
 */
static void
i915_ho_test_slots(
	uint64_t lease)
{
	struct gpu_display_plane_state planes[1];
	struct gpu_image_descriptor image;
	const struct gpu_image_descriptor *images[1];
	void *objects[1];
	uint64_t sequence;
	uint64_t adopted;
	unsigned index;
	unsigned refs;
	unsigned failures;
	int error;

	images[0] = &image;
	failures = 0U;
	for (index = 2U; index < 2U + 30U; index++) {
		objects[0] = &i915_ho_object[index % I915_HO_OBJECTS];
		i915_ho_picture(&planes[0], &image, 10U + index, 1, 1280U, 720U, 1280U, 720U, 0);
		error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, objects, images, &sequence, &adopted);
		if (error != 0)
			failures++;
		i915_ho_vblank();
	}

	/* Every slot full, the evictions counted, each slot's backing referenced once. */
	refs = 0U;
	for (index = 0U; index < I915_HO_OBJECTS; index++)
		refs += i915_ho_object[index].share_refs;
	i915_host_check(failures == 0U && i915_ho_slots() == I915_OVERLAY_SLOTS && refs == I915_OVERLAY_SLOTS &&
			i915_ho_display.overlay.evictions >= 6U,
			"V18: 30 pictures: every commit taken, 24 slots bound with one reference each, the oldest evicted");
	i915_host_check(i915_ho_object[(2U + 29U) % I915_HO_OBJECTS].share_refs == 1U && i915_ho_object[2].share_refs == 0U,
			"V19: the picture shown stays bound; the one used longest ago went first");
	i915_host_check(i915_ho_ggtt.bound == I915_OVERLAY_SLOTS && i915_ho_ggtt.unbinds == i915_ho_ggtt.binds - I915_OVERLAY_SLOTS,
			"V20: the window holds exactly the slots' bindings");
}

/*
 * V21: the display window's room on the model of the real window (1 GiB,
 * first fit, aligned, 168 guard pages each side): the two panel buffers
 * (1920x1080 XRGB, 256 KiB), 24 Y-tiled 1080p NV12 pictures (1 MiB) and
 * 4 desktop frames scanned out directly (256 KiB) fit together.
 */
static void
i915_ho_test_budget(void)
{
	unsigned ggtt_page;
	unsigned index;
	unsigned failures;
	unsigned pages;
	int error;

	/* An empty window. */
	memset(&i915_ho_ggtt, 0, sizeof(i915_ho_ggtt));
	failures = 0U;

	/* The panel buffers and the desktop frames: 1920x1080 at 7680 bytes a row, 2025 pages. */
	for (index = 0U; index < 2U + 4U; index++) {
		error = drv_i915_gt_display_bind_run(NULL, 0x200000000ULL, 2025U, 64U, I915_HO_GUARD, &ggtt_page);
		if (error != 0)
			failures++;
	}

	/* The pictures: 1920x1088 in Y tiles, 1.5 bytes a pixel, 765 pages. */
	pages = (1920U * 1088U * 3U / 2U + 4095U) / 4096U;
	for (index = 0U; index < I915_OVERLAY_SLOTS; index++) {
		error = drv_i915_gt_display_bind_run(NULL, 0x300000000ULL, pages, 256U, I915_HO_GUARD, &ggtt_page);
		if (error != 0)
			failures++;
	}
	i915_host_check(failures == 0U && i915_ho_ggtt.bound == 30U,
			"V21: the panel buffers, 4 desktop frames and 24 Y-tiled 1080p pictures fit the display window together");

	/* The window back to empty for the rest. */
	memset(&i915_ho_ggtt, 0, sizeof(i915_ho_ggtt));
}

/*
 * V22-V24: the lease's end hides the picture (the desktop alone on plane
 * 1, opaque, on its own range) before the hold and gives every picture
 * back; the next claim's serials count from 1.
 */
static void
i915_ho_test_lease_end(
	uint64_t lease)
{
	struct gpu_display_release release;
	struct gpu_display_plane_state planes[1];
	struct gpu_image_descriptor image;
	const struct gpu_image_descriptor *images[1];
	void *objects[1];
	uint64_t second;
	uint64_t sequence;
	uint64_t adopted;
	unsigned index;
	unsigned refs;
	int error;

	/* A picture shown under the desktop. */
	objects[0] = &i915_ho_object[5];
	images[0] = &image;
	i915_ho_picture(&planes[0], &image, 100U, 1, 1280U, 720U, 1280U, 720U, 0);
	error = i915_ho_commit(0U, lease, I915_HO_GENERATION, planes, 1U, objects, images, &sequence, &adopted);
	i915_ho_vblank();
	i915_host_check(error == 0 && i915_ho_slots() == I915_OVERLAY_SLOTS && i915_xd_fake_get(I915_HO_PLANE2_COLOR) == 0x00002020U,
			"V22: a picture under the desktop before the lease ends");

	/* The release: the picture hidden and latched before the hold, every picture back. */
	memset(&release, 0, sizeof(release));
	release.version = GPU_ABI_VERSION;
	release.size = sizeof(release);
	release.lease = lease;
	error = i915_ho_ops.display->release(&i915_ho_device, &i915_ho_session[0], &release);
	refs = 0U;
	for (index = 0U; index < I915_HO_OBJECTS; index++)
		refs += i915_ho_object[index].share_refs;
	i915_host_check(error == 0 && i915_xd_fake_get(I915_HO_PLANE1_CTL) == 0x94000000U && i915_xd_fake_get(I915_HO_PLANE1_COLOR) == 0x00002000U &&
			i915_xd_fake_get(I915_HO_PLANE1_BUF) == 0x0fdb0000U && i915_xd_fake_get(I915_HO_PLANE2_CTL) == 0U &&
			i915_xd_fake_get(I915_HO_PLANE4_CTL) == 0U && i915_ho_slots() == 0U && refs == 0U && !i915_ho_display.overlay.active,
			"V23: the lease's end: the desktop alone on plane 1, opaque, on its own range; planes 2 and 4 off; every picture back");

	/* A new claim: serials from 1 again. */
	second = i915_ho_claim(1U);
	i915_ho_picture(&planes[0], &image, 1U, 1, 1280U, 720U, 1280U, 720U, 0);
	error = i915_ho_commit(1U, second, I915_HO_GENERATION, planes, 1U, objects, images, &sequence, &adopted);
	i915_ho_vblank();
	i915_host_check(second != 0U && second != lease && error == 0 && planes[0].result == GPU_DISPLAY_PLANE_APPLIED && sequence > 1U,
			"V24: the next lease's serial 1 is APPLIED; its number goes on from the last lease's");
}

/* V25: the window's end takes the picture off by itself, gives every picture back and tells the sessions. */
static void
i915_ho_test_window_end(void)
{
	unsigned lost;

	lost = i915_ho_lost;
	drv_i915_overlay_window_end(&i915_ho_display);
	i915_host_check(i915_xd_fake_get(I915_HO_PLANE1_CTL) == 0x94000000U && i915_xd_fake_get(I915_HO_PLANE2_CTL) == 0U &&
			i915_xd_fake_get(I915_HO_PLANE4_CTL) == 0U && i915_ho_slots() == 0U && i915_ho_lost == lost + 1U &&
			!i915_ho_display.overlay.active,
			"V25: the window's end: the desktop alone on plane 1, every picture back, the sessions told once");
}

/* V26-V27: an update a commit armed that does not latch gives the overlays up: no overlay offered, ENOSPC. */
static void
i915_ho_test_given_up(void)
{
	struct gpu_display_plane_state planes[1];
	struct gpu_image_descriptor image;
	const struct gpu_image_descriptor *images[1];
	void *objects[1];
	uint64_t sequence;
	uint64_t adopted;
	uint64_t lease;
	int error;

	lease = i915_ho_display.rd.lease;
	i915_ho_display.overlay.armed = 1;
	drv_i915_overlay_latch_failed(&i915_ho_display);
	i915_host_check(!drv_i915_overlay_available(&i915_ho_display) && i915_ho_display.overlay.given_up != NULL,
			"V26: given up: the output offers no overlay plane");

	objects[0] = &i915_ho_object[6];
	images[0] = &image;
	i915_ho_picture(&planes[0], &image, 50U, 1, 1280U, 720U, 1280U, 720U, 0);
	error = i915_ho_commit(1U, lease, I915_HO_GENERATION, planes, 1U, objects, images, &sequence, &adopted);
	i915_host_check(error == ENOSPC, "V27: a commit naming the overlay after it is ENOSPC (the compositor composes)");
}

/* The power domain of DC off. */
static int
i915_ho_power_domain(
	void *ctx,
	unsigned use,
	unsigned index,
	int thunderbolt)
{
	(void)ctx;
	(void)use;
	(void)index;
	(void)thunderbolt;
	return 1;
}

/* A power reference: always given. */
static int
i915_ho_power_get(
	void *ctx,
	int domain)
{
	(void)ctx;
	(void)domain;
	return 1;
}

/* A power reference back. */
static void
i915_ho_power_put(
	void *ctx,
	int domain,
	int cookie)
{
	(void)ctx;
	(void)domain;
	(void)cookie;
}

/* A power reference back later. */
static void
i915_ho_power_put_async(
	void *ctx,
	int domain,
	int cookie,
	int delay_ms)
{
	(void)ctx;
	(void)domain;
	(void)cookie;
	(void)delay_ms;
}

/* A vertical blank reference. */
static int
i915_ho_vblank_get(
	void *ctx,
	int pipe)
{
	(void)ctx;
	(void)pipe;
	return 0;
}

/* A vertical blank reference back. */
static void
i915_ho_vblank_put(
	void *ctx,
	int pipe)
{
	(void)ctx;
	(void)pipe;
}

/* A sleep until the next blank: it comes at once. */
static long
i915_ho_vblank_sleep(
	void *ctx,
	int pipe,
	long ticks)
{
	(void)ctx;
	(void)pipe;
	return ticks;
}

/* Interrupts off or on. */
static void
i915_ho_irq(
	void *ctx)
{
	(void)ctx;
}

/* An event armed. */
static void
i915_ho_arm_event(
	void *ctx,
	int pipe)
{
	(void)ctx;
	(void)pipe;
}

/* The wait for an event: the blank comes, and with it a new frame. */
static int
i915_ho_wait_event(
	void *ctx,
	int pipe,
	unsigned timeout_ms)
{
	(void)ctx;
	(void)pipe;
	(void)timeout_ms;
	i915_xd_fake_set(I915_HO_FRAME, i915_xd_fake_get(I915_HO_FRAME) + 1U);
	return 0;
}

/* An event given up. */
static void
i915_ho_cancel_event(
	void *ctx,
	int pipe)
{
	(void)ctx;
	(void)pipe;
}

/* A read through the backend: the model's. */
static uint32_t
i915_ho_read32(
	void *ctx,
	uint32_t reg)
{
	(void)ctx;
	return i915_xd_fake_get(reg);
}

/* An error of the screen: none expected. */
static void
i915_ho_error(
	void *ctx,
	const char *what)
{
	(void)ctx;
	i915_host_check(0, what);
}

/* Serves a display item on the asking thread, as the worker does inside the window. */
int
drv_i915_worker_sync_display(
	struct i915_device *device,
	enum i915_worker_sync_kind kind,
	const struct i915_worker_present *present)
{
	i915_ho_items++;
	if (kind == I915_WORKER_SYNC_PRESENT_BLOB)
		return drv_i915_present_blob_frame(device, present);
	if (kind == I915_WORKER_SYNC_RELEASE) {
		drv_i915_present_hold_released(device);
		return 0;
	}
	return EINVAL;
}

/*
 * Models drv_i915_gt_display_bind_run(): the first aligned place in the
 * window whose run and guards are free, taken.
 */
int
drv_i915_gt_display_bind_run(
	struct i915_gt_mem *gm,
	uint64_t phys,
	unsigned pages,
	unsigned align_pages,
	unsigned guard_pages,
	unsigned *ggtt_page_out)
{
	unsigned object_page;
	unsigned start;
	unsigned page;
	unsigned span;
	int free_run;

	(void)gm;
	(void)phys;
	i915_ho_ggtt.last_align = align_pages;
	span = guard_pages + pages + guard_pages;
	for (object_page = (I915_HO_WINDOW_FIRST + guard_pages + align_pages - 1U) & ~(align_pages - 1U);
	     object_page + pages + guard_pages <= I915_HO_WINDOW_FIRST + I915_HO_WINDOW_PAGES;
	     object_page += align_pages) {
		start = object_page - guard_pages - I915_HO_WINDOW_FIRST;
		free_run = 1;
		for (page = 0U; page < span; page++) {
			if (i915_ho_ggtt.taken[start + page]) {
				free_run = 0;
				break;
			}
		}
		if (!free_run)
			continue;
		for (page = 0U; page < span; page++)
			i915_ho_ggtt.taken[start + page] = 1U;
		*ggtt_page_out = object_page;
		i915_ho_ggtt.binds++;
		i915_ho_ggtt.bound++;
		return 0;
	}
	return ENOSPC;
}

/* Models drv_i915_gt_display_unbind_run(): the run and its guards free again. */
void
drv_i915_gt_display_unbind_run(
	struct i915_gt_mem *gm,
	unsigned ggtt_page,
	unsigned pages,
	unsigned guard_pages)
{
	unsigned start;
	unsigned page;

	(void)gm;
	start = ggtt_page - guard_pages - I915_HO_WINDOW_FIRST;
	for (page = 0U; page < guard_pages + pages + guard_pages; page++)
		i915_ho_ggtt.taken[start + page] = 0U;
	i915_ho_ggtt.unbinds++;
	i915_ho_ggtt.bound--;
}

/* Models drv_i915_gem_share_put(): one reference fewer. */
void
drv_i915_gem_share_put(
	struct i915_gem_registry *registry,
	struct i915_gem_object *object)
{
	(void)registry;
	object->share_refs--;
	i915_ho_ggtt.share_puts++;
}

/* Counts the cache writebacks of committed images. */
void
drv_i915_gt_clflush(
	const volatile void *address,
	size_t bytes)
{
	(void)address;
	(void)bytes;
	i915_ho_flushes++;
}

/* Counts the core's tells that the display took an overlay picture off. */
void
drv_gpu_display_overlay_lost(
	struct drv_gpu_device *device)
{
	(void)device;
	i915_ho_lost++;
}

/*
 * Stand-ins the binding of the operations links but this test never
 * reaches: the boot framebuffer's memory and the core's event
 * publication.
 */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	(void)size;
	(void)alignment;
	(void)max_address;
	(void)boundary;
	(void)run;
	i915_host_check(0, "the boot framebuffer is not allocated in this test");
	return ENOMEM;
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	(void)run;
	return 0;
}

void
drv_gpu_display_changed(
	struct drv_gpu_device *device,
	uint64_t sequence)
{
	(void)device;
	(void)sequence;
}
