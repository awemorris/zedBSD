/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The takeover of the firmware's head (the takeover stage, on by default, off
 * with nvrtx.disp=0).
 *
 * After display-client found the head the firmware (GOP) lit, the driver makes
 * the display's core channel and the head's first window channel through the
 * resource manager, writes their context DMA objects and hash-table entries
 * into the display's instance memory, and sends the head the state it is armed
 * with: the same timing, the same output resource (SOR) and control, so the
 * output keeps running.  The window then shows the firmware's console, kept at
 * the VRAM's start (layout and vram-window), so the console goes on where it
 * was; the GPU device (gpu-device) flips away from it and back, and the GPU
 * core has the text console draw on it again once every lease is over (the
 * display's console_surface operation).  With
 * nvrtx.disp.test=1 the window shows a surface of the driver's own instead, a
 * flip moves it to a second one, and each step waits 5 s so the monitor can be
 * watched.
 *
 * The order: every channel is made first (the core, then for each head its
 * two windows with their window-immediate channels and its cursor), the
 * core gets its start without a release, the lit output is inherited and
 * the sinks detected, and the first commit gives the head its mode from the
 * sink's preferred timing (the armed timing when there is no EDID) in two
 * core releases around the window's first image.  Nothing is shown anywhere
 * but on the head the firmware lit (the firmware's output is the only output
 * the driver scans out).
 *
 * A DisplayPort output is taken once its sink and the link the firmware
 * trained are read.  The resource manager does not take that link without
 * training it, so the first commit takes the output off its head, trains the
 * link again (the firmware's lanes and rate first) and sets up the stream
 * before the mode goes back on; then the sink is asked whether it takes the
 * stream (its lanes and its receiver), and the link trained once more when it
 * does not.  A commit that fails is made again in the firmware's own mode,
 * so the console comes back.
 *
 * On the GPU the election started, where the firmware lit nothing and no
 * console of the firmware's is kept, the driver lights an output itself
 * (cold): the first connected output whose sink can be read, on the first
 * head the firmware did not light, with a SOR the resource manager assigns,
 * in the mode the sink prefers (1024x768 without one), showing a black
 * surface until the GPU device's frames come.  A head the firmware lit
 * without a console the driver keeps is taken the same way as the
 * firmware's, showing the black surface.  The test nvrtx.disp.cold=1 turns
 * the firmware's head off first and lights an output as on such a GPU.  An
 * output the driver lit is turned off again before the GSP is stopped
 * (nvrtx_scanout_dark()).  No output is lit when no monitor is connected.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-gpu.h"

/*
 * The control that registers a display channel's push buffer with the
 * resource manager.
 *
 * Value referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/sdk/nvidia/inc/ctrl/ctrl2080/ctrl2080internal.h
 * (NV2080_CTRL_CMD_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER).
 */
#define SCANOUT_CTL_PUSHBUFFER		0x20800a58U

/*
 * The handle of the display root the channels are made under
 * (display-client's): the root's class in the high half.
 *
 * Value referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/sdk/nvidia/inc/class/clc570.h (NVC570_DISPLAY) and Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (r535_disp_init).
 */
#define SCANOUT_HANDLE_ROOT		0xc5700000U

/* A display channel's push buffer: one page of 1024 words, never wrapped. */
#define SCANOUT_PUSH_BYTES		0x1000U
#define SCANOUT_PUSH_WORDS		(SCANOUT_PUSH_BYTES / 4U)

/*
 * Where the channels' put and get are: the core's user area, and each
 * window's page after it.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/inc/swref/published/disp/v03_00/dev_disp.h
 * (NV_UDISP_FE_CHN_ASSY_BASEADR_CORE, NV_UDISP_FE_CHN_ASSY_BASEADR_WIN),
 * Linux v6.19 drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c
 * (r535_chan_user) and NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_PUT, NVC57D_GET).
 */
#define SCANOUT_REG_CORE_USER		0x680000U
#define SCANOUT_REG_WINDOW_USER		0x690000U
#define SCANOUT_WINDOW_USER_STRIDE	0x1000U
#define SCANOUT_USER_PUT_AT		0x0U
#define SCANOUT_USER_GET_AT		0x4U

/*
 * The core's armed state: the core methods' values as last released, from
 * this register on.
 *
 * Value referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/inc/swref/published/disp/v03_00/dev_disp.h
 * (NV_UDISP_FE_CHN_ARMED_BASEADR_CORE).
 */
#define SCANOUT_REG_CORE_ARMED		0x688000U

/*
 * The notifiers: 4 KiB of VRAM just after the instance memory; the core's at
 * 0, window w's at (1 + w) * 64 + 32.
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.h
 * (NV50_DISP_SYNC, NV50_DISP_CORE_NTFY, NV50_DISP_WNDW_NTFY) and NVIDIA
 * open-gpu-doc classes/display/clc57d.h (NV_DISP_NOTIFIER_SIZEOF).
 */
#define SCANOUT_SYNC_AFTER_INSTANCE	0x10000U
#define SCANOUT_SYNC_BYTES		0x1000U
#define SCANOUT_CORE_NOTIFIER_AT	0x0U
#define SCANOUT_WINDOW_SLOT_BYTES	0x40U
#define SCANOUT_WINDOW_NOTIFIER_AT	0x20U
#define SCANOUT_NOTIFIER_BYTES		0x10U

/* How long a notifier is waited for, and the polling step. */
#define SCANOUT_NOTIFIER_TIMEOUT_US	2000000U
#define SCANOUT_NOTIFIER_STEP_US	100U

/* How long each test picture stays up, so it can be seen on the monitor. */
#define SCANOUT_SHOW_US			10000000U
#define SCANOUT_SHOW_RESIDENT_US	3000000U
#define SCANOUT_SHOW_STEP_US		100000U

/* The surfaces: rows in 256-byte steps, each surface on its own 1 MiB step. */
#define SCANOUT_PITCH_ALIGN		256U
#define SCANOUT_SURFACE_ALIGN		0x100000ULL
#define SCANOUT_BAND_COUNT		8U

/*
 * The output resource a head can be driven by: the SOR's index from
 * display-client, at most 8.
 */
#define SCANOUT_SOR_MAX			8U

/* The most words one frame's methods take in a window's push buffer (the image, the flip and the update). */
#define SCANOUT_FRAME_WORDS_MAX		64U

/* The most words a change of the head's view takes in the core (the view's 4, the release's 9), with a margin. */
#define SCANOUT_VIEW_WORDS_MAX		32U

/*
 * The most words a mode commit takes in the core (the output's 8, the view's
 * 4, the mode's 17, the windows' 16, the output LUT's 5, two releases of 9),
 * with a margin.
 */
#define SCANOUT_MODE_WORDS_MAX		128U

/*
 * The SOR capability read once for each SOR output (the caps area's word at
 * 0x13c).
 */
#define SCANOUT_REG_SOR_CAPS		0x64013cU

/*
 * The heads' HDMI infoframe registers: the AVI's control and words, the
 * vendor frame's control, one block of 0x400 for each head.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/engine/disp/gv100.c
 * (gv100_sor_hdmi_infoframe_avi, gv100_sor_hdmi_infoframe_vsi).
 */
#define SCANOUT_REG_AVI_CONTROL		0x6f0000U
#define SCANOUT_REG_AVI_HEADER		0x6f0008U
#define SCANOUT_REG_VSI_CONTROL		0x6f0100U
#define SCANOUT_INFOFRAME_STRIDE	0x400U
#define SCANOUT_INFOFRAME_ENABLE	0x00000001U
#define SCANOUT_VSI_DISABLE_MASK	0x00010001U

/* The LUTs: the head's output LUT and the window's input LUT, in the VRAM after the notifiers. */
#define SCANOUT_OLUT_AFTER_INSTANCE	0x11000U
#define SCANOUT_ILUT_AFTER_INSTANCE	0x14000U

/*
 * The protocols of a TMDS output (single link A or B, dual link): the
 * takeover drives only these.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_SOR_SET_CONTROL_PROTOCOL_SINGLE_TMDS_A, _SINGLE_TMDS_B,
 * _DUAL_TMDS).
 */
#define SCANOUT_PROTOCOL_TMDS_A		1U
#define SCANOUT_PROTOCOL_TMDS_B		2U
#define SCANOUT_PROTOCOL_TMDS_DUAL	5U

/*
 * The protocols of a DisplayPort output (its first or second link).
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_SOR_SET_CONTROL_PROTOCOL_DP_A, _DP_B).
 */
#define SCANOUT_PROTOCOL_DP_A		8U
#define SCANOUT_PROTOCOL_DP_B		9U

/*
 * A DisplayPort output's checks: the links a training tries at most, how
 * long the stream is given to run before the sink is asked about it, and
 * the sink status's bit for a receiver in step with the stream.
 *
 * Value referenced: VESA DisplayPort 1.4 (DPCD 0x205, RECEIVE_PORT_0_STATUS)
 * as Linux v7.2 include/drm/display/drm_dp.h (DP_RECEIVE_PORT_0_STATUS)
 * shows it.
 */
#define SCANOUT_DP_LINKS		9U
#define SCANOUT_DP_SETTLE_US		50000U
#define SCANOUT_DP_IN_STEP		0x01U

/*
 * A SOR's registers read for the log after a DisplayPort commit: its state,
 * and its link's control (the second link's 0x80 further on).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/engine/disp/tu102.c (tu102_sor_dp_links,
 * 0x61c10c) and gv100.c (the SOR's 0x61c000 capability read).
 */
#define SCANOUT_REG_SOR_STATE		0x61c000U
#define SCANOUT_REG_SOR_DP_LINK		0x61c10cU
#define SCANOUT_SOR_REG_STRIDE		0x800U
#define SCANOUT_SOR_LINK_B		0x80U

/*
 * The clock from which a dual-link TMDS output uses both links.
 *
 * Value referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_sor_atomic_enable).
 */
#define SCANOUT_DUAL_LINK_KHZ		165000U

/*
 * The mode an output the driver lights is given when its sink names none
 * (no EDID, or none that decodes): 1024x768 at 60 Hz, which every monitor
 * takes.
 */
#define SCANOUT_FALLBACK_WIDTH		1024U
#define SCANOUT_FALLBACK_HEIGHT		768U
#define SCANOUT_FALLBACK_HZ		60U

/* How long each step of the takeover waits after its mark, so the monitor can be watched at it. */
#define SCANOUT_STEP_US			5000000U

/*
 * The display's error state, read when a notifier does not come: the core's
 * exception, the other exceptions, the supervisor and the core's state.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/engine/disp/gv100.c (gv100_disp_exception,
 * gv100_disp_intr_exc_other, gv100_disp_intr_ctrl_disp,
 * gv100_disp_core_idle, gv100_disp_dmac_idle, gv100_disp_super).
 */
#define SCANOUT_REG_CORE_EXCEPTION	0x611020U
#define SCANOUT_REG_CORE_EXCEPTION_DATA	0x611024U
#define SCANOUT_REG_CORE_EXCEPTION_CODE	0x611028U
#define SCANOUT_REG_EXCEPTION_OTHER	0x611854U
#define SCANOUT_REG_SUPERVISOR		0x611c30U
#define SCANOUT_REG_CORE_STATE		0x610630U
#define SCANOUT_REG_ERROR_DISP		0x611848U
#define SCANOUT_REG_SUPERVISOR_MAIN	0x6107a8U
#define SCANOUT_REG_WINDOW_EXCEPTION	0x61102cU
#define SCANOUT_EXCEPTION_STRIDE	12U
#define SCANOUT_REG_WINDOW_STATUS	0x610664U
#define SCANOUT_REG_WIMM_STATUS		0x6106e4U

/*
 * The output resource's control: the heads that own it are bits 7:0.
 *
 * Value referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_SOR_SET_CONTROL_OWNER_MASK).
 */
#define SCANOUT_SOR_OWNER_MASK		0xffU

/*
 * The cursor channels' user areas: one page for each head.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (r535_chan_user)
 * and NVIDIA open-gpu-kernel-modules 570.144
 * src/common/inc/swref/published/disp/v03_00/dev_disp.h
 * (NV_UDISP_FE_CHN_ASSY_BASEADR_CURS).
 */
#define SCANOUT_REG_CURSOR_USER		0x6d8000U
#define SCANOUT_CURSOR_USER_STRIDE	0x1000U

/*
 * A cursor channel is written once it has four free entries, waited for at
 * most 100 ms.
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/curs507a.c
 * (curs507a_space).
 */
#define SCANOUT_CURSOR_SPACE_LEAST	4U
#define SCANOUT_CURSOR_SPACE_US		100000U

/*
 * The cursor channel's update: release the gathered state (RELEASE_ELV).
 *
 * Value referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/cursc37a.c
 * (cursc37a_update) and NVIDIA open-gpu-doc classes/display/clc57a.h
 * (NVC57A_UPDATE_RELEASE_ELV).
 */
#define SCANOUT_CURSOR_RELEASE		0x00000001U

/* How long the core channel is given to fetch what it has before more is written over it, and the polling step. */
#define SCANOUT_DRAIN_US		100000U
#define SCANOUT_DRAIN_STEP_US		50U

/* The most words a cursor's core methods and update take (the cursor's 9, the update's 9), with a margin. */
#define SCANOUT_CURSOR_WORDS_MAX	32U

/*
 * The heads' raster positions, whose top half counts frames (RG_DPCA): one
 * block of 0x800 for each head.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/inc/swref/published/disp/v03_00/dev_disp.h (NV_PDISP_RG_DPCA).
 */
#define SCANOUT_REG_RG_DPCA		0x616330U
#define SCANOUT_RG_STRIDE		0x800U

static int scanout_cold_allowed(struct nvrtx_gpu *gpu);
static int scanout_firmware_off(struct nvrtx_gpu *gpu);
static int scanout_cold_output(struct nvrtx_gpu *gpu);
static uint32_t scanout_cold_head(const struct nvrtx_display_state *display);
static int scanout_fallback_timing(struct nvrtx_disp_timing *timing);
static int scanout_black_surface(struct nvrtx_gpu *gpu, uint32_t width, uint32_t height);
static void scanout_surfaces_clip(struct nvrtx_gpu *gpu);
static int scanout_read_armed(struct nvrtx_gpu *gpu);
static int scanout_surfaces(struct nvrtx_gpu *gpu);
static int scanout_console_surface(struct nvrtx_gpu *gpu, uint32_t width, uint32_t height);
static int scanout_surface_objects(struct nvrtx_gpu *gpu, uint64_t span);
static int scanout_paint(struct nvrtx_gpu *gpu, const struct nvrtx_disp_surface *surface, int reversed);
static int scanout_channel(struct nvrtx_gpu *gpu, uint32_t class_number, uint32_t instance, struct nvrtx_buffer *buffer, struct nvrtx_push *push);
static int scanout_bind(struct nvrtx_gpu *gpu, uint32_t chid, uint32_t handle, uint32_t flags, uint64_t start, uint64_t limit);
static int scanout_channels(struct nvrtx_gpu *gpu);
static int scanout_cursor_channel(struct nvrtx_gpu *gpu, uint32_t head);
static int scanout_mode(struct nvrtx_gpu *gpu);
static int scanout_luts(struct nvrtx_gpu *gpu);
static int scanout_commit(struct nvrtx_gpu *gpu);
static int scanout_mode_commit(struct nvrtx_gpu *gpu, const struct nvrtx_disp_surface *surface, int takeover);
static int scanout_is_dp(const struct nvrtx_display_state *display);
static uint32_t scanout_output_index(const struct nvrtx_display_state *display);
static int scanout_dp_link(struct nvrtx_gpu *gpu);
static int scanout_dp_train(struct nvrtx_gpu *gpu, uint32_t index);
static int scanout_dp_verify(struct nvrtx_gpu *gpu);
static int scanout_dp_first(struct nvrtx_gpu *gpu, int committed);
static int scanout_window_wind(struct nvrtx_gpu *gpu);
static void scanout_infoframes(struct nvrtx_gpu *gpu);
static int scanout_release_core(struct nvrtx_gpu *gpu, uint32_t window_interlock, const char *what);
static int scanout_kick(struct nvrtx_gpu *gpu, struct nvrtx_push *push, uint32_t user);
static int scanout_notifier_reset(struct nvrtx_gpu *gpu, uint32_t offset);
static int scanout_notifier_wait(struct nvrtx_gpu *gpu, uint32_t offset, uint32_t least, uint32_t user, const char *what);
static void scanout_step(const char *what);
static void scanout_diagnose(struct nvrtx_gpu *gpu);
static int scanout_flip(struct nvrtx_gpu *gpu);
static void scanout_hold(uint32_t microseconds);
static uint32_t scanout_window_user(uint32_t window);
static uint32_t scanout_window_notifier(uint32_t window);
static uint32_t scanout_next_notifier(struct nvrtx_gpu *gpu);
static void scanout_diagnose_window(struct nvrtx_gpu *gpu);
static int scanout_drained(struct nvrtx_gpu *gpu, uint32_t user, uint32_t put);
static int scanout_core_room(struct nvrtx_gpu *gpu, uint32_t words);
static int scanout_core_send_cursor(struct nvrtx_gpu *gpu);
static int scanout_cursor_write(struct nvrtx_gpu *gpu, uint32_t method, uint32_t value);

/*
 * Runs the takeover stage: makes the display's channels, inherits the output
 * the firmware lit, detects the sinks and commits the first mode on the lit
 * head, showing the console on it (with the monitor test, a surface of bands
 * and a flip).  On the GPU the election started without a console of the
 * firmware's (or with nvrtx.disp.cold=1), the driver lights the first
 * connected output itself, or takes the lit head without the console, and
 * shows a black surface.
 *
 * Without a head the firmware lit or one the driver may light, or without a
 * console the head can show, nothing is committed (the scanout rule) and
 * display.taken stays 0.  A failure is returned; the finish's stop frees the
 * channels that were made.
 */
int
nvrtx_scanout_start(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t hold_us;
	bool resident;
	bool test;
	bool own;
	bool cold_wanted;
	int cold;
	int error;

	display = &gpu->display;
	test = nvrtx_stage_disp_test_wanted();

	/* The notifiers live in 4 KiB after the instance memory, cleared. */
	nvrtx_stage_mark("takeover begin");
	display->sync = display->instance + SCANOUT_SYNC_AFTER_INSTANCE;
	error = nvrtx_vram_zero(gpu, display->sync, SCANOUT_SYNC_BYTES);
	if (error != 0)
		return error;

	/* Makes every channel, the core's start first. */
	error = scanout_channels(gpu);
	if (error != 0)
		return error;

	scanout_step("1: channels made");

	/* Inherits the lit output and detects the sinks. */
	error = nvrtx_display_inherit(gpu);
	if (error != 0)
		return error;

	error = nvrtx_display_detect(gpu);
	if (error != 0)
		return error;

	/* Whether the driver may light an output itself; the cold test turns the firmware's head off first. */
	cold = scanout_cold_allowed(gpu);
	cold_wanted = nvrtx_stage_disp_cold_wanted();
	if (display->out_found != 0 && cold_wanted) {
		error = scanout_firmware_off(gpu);
		if (error != 0)
			return error;
	}

	/* Without a lit head the driver lights an output where it may; otherwise it shows nothing anywhere the firmware did not light. */
	if (display->out_found == 0) {
		if (cold == 0) {
			nvrtx_stage_mark("takeover: no head lit by the firmware; nothing committed");
			return 0;
		}

		error = scanout_cold_output(gpu);
		if (error == ENODEV)
			return 0;
		if (error != 0)
			return error;

		display->source = NVRTX_DISP_SOURCE_COLD;
	} else if (gpu->console.mapped == 0 && cold != 0) {
		/* A lit head without a console the driver keeps: taken, with the driver's surface. */
		display->source = NVRTX_DISP_SOURCE_LIT;
	} else {
		/* The firmware's head and its console. */
		display->source = NVRTX_DISP_SOURCE_FIRMWARE;
	}

	/* The head's first window is the one it shows; the hardware must have it. */
	display->window = display->out_head * 2U;
	if ((display->windows_made & (1U << display->window)) == 0U) {
		nvrtx_stage_mark("takeover fail: window %u of head %u is absent", (unsigned)display->window, (unsigned)display->out_head);
		return ENODEV;
	}

	nvrtx_push_init(&display->window_push, (uint8_t *)display->window_buffers[display->window].dma.address, SCANOUT_PUSH_WORDS);
	display->window_made = 1;
	if ((display->cursors_made & (1U << display->out_head)) != 0U)
		display->cursor_made = 1;

	/* Reads a lit head's armed state for the log and the checks (an output the driver lit has none), then the mode. */
	if (display->source != NVRTX_DISP_SOURCE_COLD) {
		error = scanout_read_armed(gpu);
		if (error != 0)
			return error;
	}

	error = scanout_mode(gpu);
	if (error != 0)
		return error;

	/* Places the surface to show; a console that cannot be shown leaves the head alone. */
	error = scanout_surfaces(gpu);
	if (error == ENOTSUP)
		return 0;
	if (error != 0)
		return error;

	/* The identity LUTs. */
	error = scanout_luts(gpu);
	if (error != 0)
		return error;

	/* The first commit. */
	error = scanout_commit(gpu);
	if (error != 0)
		return error;

	/* The console is on the head again, or the driver's black surface on a head it took or lit: the takeover is done. */
	own = nvrtx_stage_disp_own_wanted();
	if (!test && !own) {
		display->taken = 1;
		if (display->source == NVRTX_DISP_SOURCE_FIRMWARE)
			nvrtx_stage_mark("takeover ok: head %u shows the console", (unsigned)display->out_head);
		else
			nvrtx_stage_mark("takeover ok: head %u shows a black surface (%s)", (unsigned)display->out_head, display->source == NVRTX_DISP_SOURCE_COLD ? "cold" : "lit");
		return 0;
	}

	/* The driver's own surface is on the head, without the test's flip and waits: the takeover is done. */
	if (!test) {
		display->taken = 1;
		nvrtx_stage_mark("takeover ok: head %u shows the driver's surface", (unsigned)display->out_head);
		return 0;
	}

	/* Leaves the first picture up, then flips to the second and leaves that up too (shorter when the GPU stays up). */
	hold_us = SCANOUT_SHOW_US;
	resident = nvrtx_stage_resident_wanted();
	if (resident)
		hold_us = SCANOUT_SHOW_RESIDENT_US;
	scanout_hold(hold_us);
	error = scanout_flip(gpu);
	if (error != 0)
		return error;

	scanout_hold(hold_us);

	/* Succeeded: the head shows the driver's surface. */
	display->taken = 1;
	nvrtx_stage_mark("takeover ok: head %u shows the driver's surfaces", (unsigned)display->out_head);
	return 0;
}

/*
 * Frees every channel takeover made before the display's root: the cursors, the
 * window-immediate channels, the windows, the core.  Failures are only shown.
 */
void
nvrtx_scanout_stop(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t index;
	uint32_t handle;
	int failures;
	int error;

	display = &gpu->display;
	failures = 0;

	/* Frees each cursor, window-immediate and window channel that was made. */
	for (index = 0U; index < NVRTX_DISP_WINDOWS; index++) {
		if ((display->cursors_made & (1U << index)) != 0U) {
			handle = (gpu->identity.chip.profile->class_cursor << 16) | index;
			error = nvrtx_rm_free_in(gpu, NVRTX_DISP_CLIENT, handle);
			if (error != 0)
				failures++;
		}
	}

	for (index = 0U; index < NVRTX_DISP_WINDOWS; index++) {
		if ((display->wimms_made & (1U << index)) != 0U) {
			handle = (gpu->identity.chip.profile->class_wimm << 16) | index;
			error = nvrtx_rm_free_in(gpu, NVRTX_DISP_CLIENT, handle);
			if (error != 0)
				failures++;
		}
	}

	for (index = 0U; index < NVRTX_DISP_WINDOWS; index++) {
		if ((display->windows_made & (1U << index)) != 0U) {
			handle = (gpu->identity.chip.profile->class_window << 16) | index;
			error = nvrtx_rm_free_in(gpu, NVRTX_DISP_CLIENT, handle);
			if (error != 0)
				failures++;
		}
	}

	display->cursors_made = 0U;
	display->wimms_made = 0U;
	display->windows_made = 0U;
	display->cursor_made = 0;
	display->window_made = 0;

	/* Frees the core channel. */
	if (display->core_made != 0) {
		handle = gpu->identity.chip.profile->class_core << 16;
		error = nvrtx_rm_free_in(gpu, NVRTX_DISP_CLIENT, handle);
		if (error != 0)
			failures++;
		display->core_made = 0;
	}

	/* Says how the stop went, when anything failed. */
	if (failures != 0)
		nvrtx_stage_mark("takeover: %d channel frees failed; the unload removes the rest", failures);
}

/*
 * Gives back the channels' push buffers.
 *
 * Only once the display no longer reads them: after the GSP is stopped.
 */
void
nvrtx_scanout_release(
	struct nvrtx_gpu *gpu)
{
	uint32_t index;

	/* Frees each push buffer that was allocated. */
	nvrtx_buffer_free(gpu, &gpu->display.core_buffer);
	for (index = 0U; index < NVRTX_DISP_WINDOWS; index++) {
		nvrtx_buffer_free(gpu, &gpu->display.window_buffers[index]);
		nvrtx_buffer_free(gpu, &gpu->display.wimm_buffers[index]);
	}
}

/*
 * Turns the output the driver lit (or took without the firmware's console)
 * off before the GSP is stopped, for the reboot or the shutdown: the output
 * off its head in a core release, then a DisplayPort link off, so no head
 * goes on showing the VRAM of a stopped GPU and the next boot finds no head
 * lit.  The firmware's head is left with its console, as the firmware left
 * it.  The caller holds the node's present lock and its lock; failures are
 * only shown.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_sor_atomic_disable: the output off its head, then its link
 * released) and drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c
 * (r535_dp_release).
 */
void
nvrtx_scanout_dark(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t index;
	int dp;
	int error;

	display = &gpu->display;

	/* Only an output the driver lit or took without the console, once taken. */
	if (display->taken == 0)
		return;
	if (display->source != NVRTX_DISP_SOURCE_LIT && display->source != NVRTX_DISP_SOURCE_COLD)
		return;

	/* A cursor's update finished and room in the core for the release. */
	error = nvrtx_scanout_core_settled(gpu, SCANOUT_NOTIFIER_TIMEOUT_US);
	if (error != 0) {
		nvrtx_stage_mark("takeover dark fail: a core update is still out (%d); the head stays on", error);
		return;
	}

	error = scanout_core_room(gpu, SCANOUT_VIEW_WORDS_MAX);
	if (error != 0) {
		nvrtx_stage_mark("takeover dark fail: no room in the core (%d); the head stays on", error);
		return;
	}

	/* The output off its head. */
	nvrtx_disp_first_core_off(&display->core_push, display->out_head, display->out_sor);
	error = scanout_release_core(gpu, 0U, NULL);
	if (error != 0) {
		nvrtx_stage_mark("takeover dark fail: the core release was not confirmed (%d)", error);
		return;
	}

	/* A DisplayPort output's link off. */
	dp = scanout_is_dp(display);
	index = scanout_output_index(display);
	if (dp != 0 && index < 32U)
		nvrtx_dp_link_off(gpu, index);

	/* The SOR is no longer the output's. */
	display->assigned_sors &= ~(1U << display->out_sor);
	nvrtx_stage_mark("takeover dark: head %u and SOR %u off", (unsigned)display->out_head, (unsigned)display->out_sor);
}

/*
 * Lights the driven output again in the display's mode (display->timing)
 * with a surface, after its monitor came back or its link lost lock (the
 * display's service thread): the mode is committed as a mode change is
 * (scanout_mode_commit()), a DisplayPort link trained again first; then
 * the sink is asked whether it takes the stream, and the link trained and
 * the mode committed once more when it does not.  The caller holds the
 * node's present lock and its lock.
 *
 * Returns 0 once the head shows the surface (as far as a DisplayPort sink
 * says, it takes the stream); EAGAIN or EIO when the sink still does not
 * take it; or the error of the commit.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/nouveau_dp.c
 * (nouveau_dp_irq, nouveau_dp_link_check: a link that lost lock is trained
 * again with the output's mode).
 */
int
nvrtx_scanout_relight(
	struct nvrtx_gpu *gpu,
	const struct nvrtx_disp_surface *surface)
{
	struct nvrtx_display_state *display;
	int dp;
	int error;

	display = &gpu->display;
	dp = scanout_is_dp(display);

	/* The mode, over a link trained again. */
	nvrtx_disp_first_mode(&display->timing, &display->mode);
	if (dp != 0)
		display->dp_retrain = 1;
	error = scanout_mode_commit(gpu, surface, 0);
	if (error != 0) {
		nvrtx_stage_mark("hotplug relight: the commit failed (%d)", error);
		return error;
	}

	/* A TMDS output is on again. */
	if (dp == 0)
		return 0;

	/* The sink takes the stream, or the link is trained once more. */
	error = scanout_dp_verify(gpu);
	if (error == 0)
		return 0;

	nvrtx_stage_mark("hotplug relight: the sink does not take the stream (%d); training the link again", error);
	display->dp_retrain = 1;
	error = scanout_mode_commit(gpu, surface, 0);
	if (error != 0) {
		nvrtx_stage_mark("hotplug relight: the second commit failed (%d)", error);
		return error;
	}

	error = scanout_dp_verify(gpu);
	if (error != 0)
		return error;

	/* Succeeded: the head shows the surface over a link the sink takes. */
	return 0;
}

/*
 * Shows a surface on the taken-over head's window and waits until the flip
 * has begun (the GPU device's frames, the gpu-device stage): the flip is sent
 * (nvrtx_scanout_frame_send()) and its notifier waited for
 * (nvrtx_scanout_frame_wait()).  Returns as the two do.
 */
int
nvrtx_scanout_frame(
	struct nvrtx_gpu *gpu,
	const struct nvrtx_disp_surface *surface)
{
	uint32_t notifier;
	int error;

	/* Sends the flip. */
	error = nvrtx_scanout_frame_send(gpu, surface, &notifier);
	if (error != 0)
		return error;

	/* Waits until the head has begun to show it. */
	error = nvrtx_scanout_frame_wait(gpu, notifier);
	if (error != 0)
		return error;

	/* Succeeded: the head shows the surface. */
	return 0;
}

/*
 * Sends the flip of the taken-over head's window to a surface; its
 * notifier, which says when the flip has begun, is given in *notifier.
 *
 * The window gets the surface's whole image state, so its size, pitch and
 * format may differ from the last one's.  A surface of another size than
 * the head's view (the console smaller than the mode, and a frame of the
 * mode's size after it, or back) changes the view with the flip: the core
 * takes the new viewport input size, the window's release is interlocked
 * with the core and the core's with the window, as in a commit of a head
 * and its plane together.  When a push buffer has no room left it is wound
 * back to its start first.  The caller serializes the frames and the
 * cursor's core updates, and waits for the notifier before the next flip is
 * sent (the window's two notifiers alternate).  Returns ETIMEDOUT when a
 * change of the view does not finish in 2 s.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_disp_atomic_commit_tail, nv50_dmac_wind).
 */
int
nvrtx_scanout_frame_send(
	struct nvrtx_gpu *gpu,
	const struct nvrtx_disp_surface *surface,
	uint32_t *notifier)
{
	struct nvrtx_display_state *display;
	struct nvrtx_push *push;
	uint32_t user;
	uint32_t view_in;
	int with_core;
	int error;

	display = &gpu->display;
	push = &display->window_push;
	user = scanout_window_user(display->window);

	/* The head's view changes with the flip when the surface is not of the view's size. */
	view_in = (surface->height << 16) | (surface->width & 0xffffU);
	with_core = 0;
	if (view_in != display->view_in)
		with_core = 1;

	/* Writes the head's new view into the core, without a release yet, when it changes. */
	if (with_core != 0) {
		/* The core's notifier is about to be reused: a cursor's update still out finishes first. */
		error = nvrtx_scanout_core_settled(gpu, SCANOUT_NOTIFIER_TIMEOUT_US);
		if (error == EBUSY)
			return ETIMEDOUT;
		if (error != 0)
			return error;

		/* Makes room in the core for the view and the release after it. */
		error = scanout_core_room(gpu, SCANOUT_VIEW_WORDS_MAX);
		if (error != 0)
			return error;

		/* The viewport's input is the surface's size, its output the mode's visible size. */
		nvrtx_disp_first_core_view(&display->core_push, display->out_head, view_in, display->mode.active);
	}

	/* Room for the frame in the window's buffer. */
	error = scanout_window_wind(gpu);
	if (error != 0)
		return error;

	/* Clears the window's next notifier, then sends the flip with it and the whole image, and the window's release. */
	*notifier = scanout_next_notifier(gpu);
	error = scanout_notifier_reset(gpu, *notifier);
	if (error != 0)
		return error;

	nvrtx_disp_first_window_flip(push, display->window, surface, gpu->identity.chip.profile->window_storage_pitch, *notifier, with_core);
	error = scanout_kick(gpu, push, user);
	if (error != 0)
		return error;

	display->shown = *surface;

	/* Completes a change of the view: the core's release, interlocked with the window, waited for. */
	if (with_core != 0) {
		error = scanout_release_core(gpu, 1U << display->window, NULL);
		if (error != 0)
			return error;

		/* The head's view is the surface's size from this frame on. */
		display->view_in = view_in;
		nvrtx_stage_mark("gpu-device view %ux%u shown at %ux%u",
		    (unsigned)surface->width,
		    (unsigned)surface->height,
		    (unsigned)(display->mode.active & 0xffffU),
		    (unsigned)(display->mode.active >> 16));
	}

	/* Succeeded: the flip is out; its notifier says when it has begun. */
	return 0;
}

/*
 * Waits until the flip sent with a notifier has begun: from then on the
 * head reads the new surface and no longer the one before it.  The wait
 * reads the notifier alone and touches no channel, so it needs only the
 * caller's serialization of the frames, not the cursor's.  Returns
 * ETIMEDOUT when the flip does not begin in 2 s (the window then still
 * reads the surface it had or the new one).
 */
int
nvrtx_scanout_frame_wait(
	struct nvrtx_gpu *gpu,
	uint32_t notifier)
{
	uint32_t user;
	int error;

	/* The window channel's user area, for the report of a notifier that does not come. */
	user = scanout_window_user(gpu->display.window);

	/* Waits until the flip has begun. */
	error = scanout_notifier_wait(gpu, notifier, 1U, user, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the head shows the surface. */
	return 0;
}

/*
 * Changes the taken-over head's mode to a timing and shows a surface of its
 * visible size (the GPU device's present of a frame of another mode): the
 * mode is committed as takeover's first commit is (scanout_mode_commit()),
 * so the output is off while the head's timing and pixel clock change, and
 * on again with the new raster before the surface is shown.  When that is
 * not confirmed the previous mode is committed again with the surface shown
 * before.  The caller serializes it with the frames and the cursor, as for
 * nvrtx_scanout_frame_send().
 *
 * Returns 0 once the surface is on the head in the new mode; EIO when the
 * change failed and the previous mode and surface are back; ETIMEDOUT or
 * another error when not even that was confirmed (the display is then in
 * an unknown state).
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_disp_atomic_commit_tail: a head's mode changed by turning its output
 * off and on in one core update).
 */
int
nvrtx_scanout_retime(
	struct nvrtx_gpu *gpu,
	const struct nvrtx_disp_timing *timing,
	const struct nvrtx_disp_surface *surface)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_timing old_timing;
	struct nvrtx_disp_mode old_mode;
	struct nvrtx_disp_surface old_surface;
	uint64_t start;
	int error;

	display = &gpu->display;
	old_timing = display->timing;
	old_mode = display->mode;
	old_surface = display->shown;

	/* The new mode, then the commit with the surface. */
	start = nvrtx_now_us();
	display->timing = *timing;
	nvrtx_disp_first_mode(timing, &display->mode);
	error = scanout_mode_commit(gpu, surface, 0);
	if (error == 0) {
		nvrtx_stage_mark("gpu-device mode %ux%u, total %ux%u, clock %u kHz set in %u us",
		    (unsigned)timing->hdisplay,
		    (unsigned)timing->vdisplay,
		    (unsigned)timing->htotal,
		    (unsigned)timing->vtotal,
		    (unsigned)timing->clock_khz,
		    (unsigned)(nvrtx_now_us() - start));
		return 0;
	}

	/* The previous mode and surface again. */
	nvrtx_stage_mark("gpu-device fail: mode %ux%u at %u kHz not set (%d); going back to %ux%u",
	    (unsigned)timing->hdisplay,
	    (unsigned)timing->vdisplay,
	    (unsigned)timing->clock_khz,
	    error,
	    (unsigned)old_timing.hdisplay,
	    (unsigned)old_timing.vdisplay);
	display->timing = old_timing;
	display->mode = old_mode;
	error = scanout_mode_commit(gpu, &old_surface, 0);
	if (error != 0) {
		nvrtx_stage_mark("gpu-device fail: the previous mode did not come back (%d)", error);
		if (error == EIO)
			return ETIMEDOUT;
		return error;
	}

	/* The change failed; the previous mode is back. */
	return EIO;
}

/*
 * Reports whether the taken-over head has its cursor channel (the gpu-device
 * stage): takeover makes every head's cursor channel with the others.  Without
 * it the display has no cursor plane.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/head.c
 * (nv50_head_create).
 */
int
nvrtx_scanout_cursor_start(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;

	display = &gpu->display;

	/* The head's cursor channel was made with the others. */
	if (display->cursor_made == 0) {
		nvrtx_stage_mark("gpu-device: head %u has no cursor channel", (unsigned)display->out_head);
		return ENODEV;
	}

	/* Succeeded: the head's cursor takes a position and an update. */
	nvrtx_stage_mark("gpu-device channel %04x.%u made", (unsigned)gpu->identity.chip.profile->class_cursor, (unsigned)display->out_head);
	return 0;
}

/*
 * Shows the head's cursor: the image at a VRAM offset (64 by 64 A8R8G8B8 on
 * a 256-byte boundary) with its top left at a position word.
 *
 * As a commit of a cursor plane: the cursor channel takes the position and
 * its update, the core the cursor's control, object and offset, then the
 * core's update without an interlock.  The core's notifier is asked for but
 * not waited for (core_pending is set); the caller first makes sure no
 * earlier one is out (nvrtx_scanout_core_settled).  Returns 0, ETIMEDOUT
 * when a channel does not take the words, or E2BIG.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/wndw.c
 * (nv50_wndw_flush_set) and disp.c (nv50_disp_atomic_commit_tail).
 */
int
nvrtx_scanout_cursor_show(
	struct nvrtx_gpu *gpu,
	uint64_t offset,
	uint32_t point)
{
	struct nvrtx_display_state *display;
	int error;

	display = &gpu->display;

	/* The cursor channel: the position, then its update. */
	error = scanout_cursor_write(gpu, NVRTX_CURSOR_POINT_OUT, point);
	if (error != 0)
		return error;

	error = scanout_cursor_write(gpu, NVRTX_CURSOR_UPDATE, SCANOUT_CURSOR_RELEASE);
	if (error != 0)
		return error;

	/* The core, once it has room: the cursor on, read through the VRAM object. */
	error = scanout_core_room(gpu, SCANOUT_CURSOR_WORDS_MAX);
	if (error != 0)
		return error;

	nvrtx_disp_core_cursor_set(&display->core_push, display->out_head, NVRTX_DISP_HANDLE_VRAM, offset);

	/* The core's update with the cursor, not waited for. */
	error = scanout_core_send_cursor(gpu);
	if (error != 0)
		return error;

	/* Succeeded: the cursor shows from a coming frame on. */
	return 0;
}

/*
 * Moves the shown cursor: the cursor channel takes the position and its
 * update alone, no core update (a legacy cursor move).
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_disp_atomic_commit_tail, the legacy cursor update).
 */
int
nvrtx_scanout_cursor_point(
	struct nvrtx_gpu *gpu,
	uint32_t point)
{
	int error;

	/* The position, then the update. */
	error = scanout_cursor_write(gpu, NVRTX_CURSOR_POINT_OUT, point);
	if (error != 0)
		return error;

	error = scanout_cursor_write(gpu, NVRTX_CURSOR_UPDATE, SCANOUT_CURSOR_RELEASE);
	if (error != 0)
		return error;

	/* Succeeded: the cursor moves from a coming frame on. */
	return 0;
}

/*
 * Hides the head's cursor: the core's cursor off and without its object,
 * then the core's update without an interlock (the clear of a cursor
 * plane), its notifier asked for but not waited for.  The caller first
 * makes sure no earlier one is out.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/wndw.c
 * (nv50_wndw_flush_clr).
 */
int
nvrtx_scanout_cursor_clear(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	int error;

	display = &gpu->display;

	/* The core, once it has room: the cursor off. */
	error = scanout_core_room(gpu, SCANOUT_CURSOR_WORDS_MAX);
	if (error != 0)
		return error;

	nvrtx_disp_core_cursor_clear(&display->core_push, display->out_head);

	/* The core's update with the cursor, not waited for. */
	error = scanout_core_send_cursor(gpu);
	if (error != 0)
		return error;

	/* Succeeded: the cursor is gone from a coming frame on. */
	return 0;
}

/*
 * Reports whether the core update last sent without a wait (a cursor's)
 * has finished, waiting for it at most wait_us.  Returns 0 when none is out
 * (core_pending is then clear), EBUSY while it still is, or the error of
 * reading its notifier.
 */
int
nvrtx_scanout_core_settled(
	struct nvrtx_gpu *gpu,
	uint32_t wait_us)
{
	struct nvrtx_display_state *display;
	uint64_t start;
	uint64_t waited;
	uint32_t word;
	int error;

	display = &gpu->display;

	/* Nothing is out. */
	if (display->core_pending == 0)
		return 0;

	/* Polls the core's notifier until it says finished or the time is spent. */
	start = nvrtx_now_us();
	for (;;) {
		error = nvrtx_vram_read32(gpu, display->sync + SCANOUT_CORE_NOTIFIER_AT, &word);
		if (error != 0)
			return error;

		/* The update is done. */
		if ((word >> NVRTX_DISP_NOTIFIER_STATUS_SHIFT) >= NVRTX_DISP_NOTIFIER_FINISHED)
			break;

		/* Still out after the time the caller gives it. */
		waited = nvrtx_now_us() - start;
		if (waited >= wait_us)
			return EBUSY;

		kern_usleep_range(SCANOUT_NOTIFIER_STEP_US, SCANOUT_NOTIFIER_STEP_US * 2U);
	}

	/* Succeeded: nothing of the update reads the old state any more. */
	display->core_pending = 0;
	return 0;
}

/*
 * Reports the taken-over head's frame counter: 16 bits that move by one
 * each frame the head scans out (the raster generator's RG_DPCA), read
 * without side effects.
 */
uint32_t
nvrtx_scanout_frame_counter(
	struct nvrtx_gpu *gpu)
{
	uint32_t position;

	/* The head's raster position: the line in the low half, the frame in the high half. */
	position = nvrtx_rd32(gpu, SCANOUT_REG_RG_DPCA + gpu->display.out_head * SCANOUT_RG_STRIDE);

	/* Succeeded: the frame count. */
	return (position >> NVRTX_DISP_FRAME_COUNT_SHIFT) & NVRTX_DISP_FRAME_COUNT_MASK;
}

/*
 * Whether the driver may light an output itself: on the GPU the election
 * started with no console of the firmware's kept (the firmware's picture
 * is on no GPU a driver keeps), or with the cold test (nvrtx.disp.cold=1).
 */
static int
scanout_cold_allowed(
	struct nvrtx_gpu *gpu)
{
	bool wanted;

	/* The cold test. */
	wanted = nvrtx_stage_disp_cold_wanted();
	if (wanted)
		return 1;

	/* The elected GPU without the firmware's console. */
	if (gpu->console.kept == 0 && gpu->identity.elected != 0)
		return 1;

	/* Any other GPU shows only what the firmware lit. */
	return 0;
}

/*
 * Turns the head the firmware lit off for the cold test: the output off its
 * head in a core release and a DisplayPort link off.  The output is no
 * longer the one driven and its EDID is forgotten; the head stays in
 * lit_mask, so the output is lit again on another head.  Returns 0, ENODEV
 * when the output has no SOR to take off, or the error of the release.
 */
static int
scanout_firmware_off(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t index;
	int dp;
	int error;

	display = &gpu->display;
	nvrtx_stage_mark("takeover cold: the firmware's head %u (output %x, SOR %u) goes off first (nvrtx.disp.cold=1)",
	    (unsigned)display->out_head,
	    (unsigned)display->out_display_id,
	    (unsigned)display->out_sor);

	/* An output with no SOR cannot be taken off its head. */
	if (display->out_sor >= SCANOUT_SOR_MAX)
		return ENODEV;

	/* The output off its head. */
	nvrtx_disp_first_core_off(&display->core_push, display->out_head, display->out_sor);
	error = scanout_release_core(gpu, 0U, "core off");
	if (error != 0)
		return error;

	/* A DisplayPort output's link off (the driver never trained it: the lowest rate). */
	dp = scanout_is_dp(display);
	index = scanout_output_index(display);
	if (dp != 0 && index < 32U)
		nvrtx_dp_link_off(gpu, index);

	/* No output is driven, and no EDID kept, until the cold path picks one. */
	display->out_found = 0;
	display->out_display_id = 0U;
	display->out_sor = NVRTX_DISP_SOR_NONE;
	display->out_protocol = 0U;
	display->edid_length = 0U;
	display->edid_total = 0U;
	display->timing_from_edid = 0;
	kern_memset(&display->sink, 0, sizeof(display->sink));

	/* Succeeded: the firmware's head is dark. */
	return 0;
}

/*
 * Picks the output the driver lights itself and gets it ready: the first
 * output, in the order of its id, that is a SOR's, is connected, was read
 * by the detect and whose sink can be read again (its EDID then kept for
 * the mode); the first head the firmware did not light; and a SOR the
 * resource manager assigns.  Returns 0, ENODEV when no monitor is
 * connected, no head is free or no output got a SOR (nothing is then
 * committed), or another error of a control.
 */
static int
scanout_cold_output(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t index;
	uint32_t display_id;
	uint32_t head;
	uint32_t sor;
	int dp;
	int error;

	display = &gpu->display;

	/* The head the output goes on. */
	head = scanout_cold_head(display);
	if (head >= NVRTX_DISP_HEAD_MAX) {
		nvrtx_stage_mark("takeover cold: no head free (heads %x, lit %x, windows %x); nothing committed",
		    (unsigned)display->head_mask,
		    (unsigned)display->lit_mask,
		    (unsigned)display->windows_made);
		return ENODEV;
	}

	/* Each connected output of a SOR, in the order of its id, until one has its sink read and a SOR. */
	for (index = 0U; index < 32U; index++) {
		display_id = 1U << index;
		if ((display->output_mask & display_id) == 0U)
			continue;
		if (display->output_type[index] != NVRTX_DISP_OUTPUT_SOR)
			continue;
		if ((display->connected_mask & display_id) == 0U)
			continue;
		if ((display->unusable_mask & display_id) != 0U)
			continue;

		/* The output is the one driven while its sink is read again, so its EDID is kept. */
		display->out_found = 1;
		display->out_head = head;
		display->out_display_id = display_id;
		display->out_protocol = display->output_protocol[index];
		display->out_sor = NVRTX_DISP_SOR_NONE;
		display->edid_length = 0U;
		display->edid_total = 0U;
		display->timing_from_edid = 0;
		kern_memset(&display->sink, 0, sizeof(display->sink));
		error = nvrtx_display_sink(gpu, index);
		if (error != 0) {
			nvrtx_stage_mark("takeover cold: output %x: the sink was not read (%d); the next output", (unsigned)display_id, error);
			display->out_found = 0;
			continue;
		}

		/* A SOR for it, none the driver holds for another output. */
		error = nvrtx_display_assign_sor(gpu, index, display->assigned_sors, &sor);
		if (error == 0 && sor >= SCANOUT_SOR_MAX)
			error = ENODEV;
		if (error != 0) {
			display->out_found = 0;
			continue;
		}

		/* Succeeded: the output, its head and its SOR. */
		display->out_sor = sor;
		display->assigned_sors |= 1U << sor;
		dp = scanout_is_dp(display);
		nvrtx_stage_mark("takeover cold: output %x %s protocol %u connector %x, head %u SOR %u",
		    (unsigned)display_id,
		    dp != 0 ? "DisplayPort" : "TMDS",
		    (unsigned)display->out_protocol,
		    (unsigned)display->output_connector[index],
		    (unsigned)head,
		    (unsigned)sor);
		return 0;
	}

	/* No output to light. */
	nvrtx_stage_mark("takeover cold: no monitor on any output (connected %x); nothing committed", (unsigned)display->connected_mask);
	return ENODEV;
}

/*
 * The head an output the driver lights goes on: the first that exists, the
 * firmware did not light and has its first window channel; NVRTX_DISP_HEAD_MAX
 * when there is none.
 */
static uint32_t
scanout_cold_head(
	const struct nvrtx_display_state *display)
{
	uint32_t head;

	/* Each head in order. */
	for (head = 0U; head < NVRTX_DISP_HEAD_MAX; head++) {
		if ((display->head_mask & (1U << head)) == 0U)
			continue;
		if ((display->lit_mask & (1U << head)) != 0U)
			continue;
		if ((display->windows_made & (1U << (head * 2U))) == 0U)
			continue;

		return head;
	}

	/* No head is free. */
	return NVRTX_DISP_HEAD_MAX;
}

/*
 * Sets the timing an output the driver lit is given without one from its
 * sink: the monitor timing of 1024x768 at 60 Hz.  Returns 0 or the error of
 * the timing's computation.
 */
static int
scanout_fallback_timing(
	struct nvrtx_disp_timing *timing)
{
	struct gpu_display_timing listed;
	int error;

	/* The monitor timing, then the head's form of it. */
	error = gpu_display_timing_monitor(SCANOUT_FALLBACK_WIDTH, SCANOUT_FALLBACK_HEIGHT, SCANOUT_FALLBACK_HZ, &listed);
	if (error != 0)
		return error;

	nvrtx_disp_first_timing_from_mode(&listed, timing);

	/* Succeeded: the timing is set. */
	return 0;
}

/*
 * Makes the surface a head the driver lit or took shows without a lease:
 * one object of the mode's size cleared to black, described as both
 * surfaces, as the console is.  It is mapped for the CPU when the window
 * has room, and then holds the console's copy (the display's service
 * thread draws the kernel's text in it); otherwise it stays black.
 * Returns 0, ENODEV without the VRAM allocator, or the error of the
 * allocation or the clear.
 */
static int
scanout_black_surface(
	struct nvrtx_gpu *gpu,
	uint32_t width,
	uint32_t height)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_surface *surface;
	struct nvrtx_bo *object;
	uint64_t span;
	uint32_t pitch;
	unsigned index;
	int error;

	display = &gpu->display;
	object = &display->surface_objects[0];

	/* The VRAM allocator gives the surface its place. */
	if (gpu->memory_state.ready == 0) {
		nvrtx_stage_mark("takeover fail: no VRAM allocator for the black surface");
		return ENODEV;
	}

	/* One object of the mode's size, rows on 256 bytes, on its own 1 MiB step, cleared. */
	pitch = (width * 4U + SCANOUT_PITCH_ALIGN - 1U) & ~(SCANOUT_PITCH_ALIGN - 1U);
	span = (uint64_t)pitch * height;
	span = (span + SCANOUT_SURFACE_ALIGN - 1U) & ~(SCANOUT_SURFACE_ALIGN - 1U);
	error = nvrtx_bo_alloc(gpu, span, SCANOUT_SURFACE_ALIGN, object);
	if (error != 0) {
		nvrtx_stage_mark("takeover fail: no VRAM for the black surface (%d)", error);
		return error;
	}

	error = nvrtx_bo_clear(gpu, object);
	if (error != 0) {
		nvrtx_stage_mark("takeover fail: the black surface was not cleared (%d)", error);
		return error;
	}

	/* Mapped for the console's copy; without room in the window it stays black. */
	display->mirror_ready = 0;
	error = nvrtx_bo_map(gpu, object);
	if (error == 0) {
		display->mirror_ready = 1;
		display->mirror_width = width;
		display->mirror_height = height;
		display->mirror_pitch = pitch;
		nvrtx_stage_mark("takeover mirror %ux%u", (unsigned)width, (unsigned)height);
	} else {
		nvrtx_stage_mark("takeover mirror: not mapped (%d); the surface stays black", error);
	}

	/* Describes it as both surfaces. */
	for (index = 0U; index < 2U; index++) {
		surface = &display->surfaces[index];
		surface->offset = object->vram;
		surface->width = width;
		surface->height = height;
		surface->pitch = pitch;
		surface->handle = NVRTX_DISP_HANDLE_FB;
		surface->format = NVRTX_DISP_FORMAT_A8R8G8B8;
	}

	/* Succeeded: the black surface is ready to be shown. */
	nvrtx_stage_mark("takeover surface: black %ux%u pitch %u at %llx",
	    (unsigned)width,
	    (unsigned)height,
	    (unsigned)pitch,
	    (unsigned long long)object->vram);
	return 0;
}

/*
 * Keeps the black surface within the mode's visible size after the mode
 * was lowered (the head's scaler only enlarges): its rows and pitch stay,
 * only the part shown shrinks.
 */
static void
scanout_surfaces_clip(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	unsigned index;

	display = &gpu->display;

	/* Each of the two surfaces, cut to the mode's size. */
	for (index = 0U; index < 2U; index++) {
		if (display->surfaces[index].width > display->timing.hdisplay)
			display->surfaces[index].width = display->timing.hdisplay;
		if (display->surfaces[index].height > display->timing.vdisplay)
			display->surfaces[index].height = display->timing.vdisplay;
	}
}

/* Reads the head's armed methods (in the copied order) and its output resource's control. */
static int
scanout_read_armed(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t head_base;
	uint32_t index;
	int dp;
	int error;

	display = &gpu->display;

	/* An output display-client could not name cannot be kept. */
	if (display->out_sor >= SCANOUT_SOR_MAX) {
		nvrtx_stage_mark("takeover fail: head %u has no output resource (%x)", (unsigned)display->out_head, (unsigned)display->out_sor);
		return ENODEV;
	}

	/* Reads each copied method of the head. */
	head_base = SCANOUT_REG_CORE_ARMED + NVRTX_CORE_HEAD_FIRST + display->out_head * NVRTX_CORE_HEAD_STRIDE;
	for (index = 0U; index < NVRTX_DISP_HEAD_COPIED; index++)
		display->armed[index] = nvrtx_rd32(gpu, head_base + nvrtx_disp_head_copied[index]);

	/* Reads the output resource's control: its owner heads and protocol. */
	display->sor_control = nvrtx_rd32(gpu, SCANOUT_REG_CORE_ARMED + NVRTX_CORE_SOR_SET_CONTROL + display->out_sor * NVRTX_CORE_SOR_STRIDE);

	/* Shows the viewport, the raster and the control that will be sent back. */
	nvrtx_stage_mark("takeover head %u armed: view %08x raster %08x clock %08x, SOR %u %08x",
	    (unsigned)display->out_head,
	    (unsigned)display->armed[NVRTX_DISP_ARMED_VIEWPORT_IN],
	    (unsigned)display->armed[NVRTX_DISP_ARMED_RASTER_SIZE],
	    (unsigned)display->armed[NVRTX_DISP_ARMED_PIXEL_CLOCK],
	    (unsigned)display->out_sor,
	    (unsigned)display->sor_control);

	/*
	 * Sends nothing when the armed state does not describe the picture on
	 * the screen: a raster of zero or an output not owned by the head would
	 * turn the firmware's picture off.
	 */
	if (display->armed[NVRTX_DISP_ARMED_RASTER_SIZE] == 0U) {
		nvrtx_stage_mark("takeover fail: head %u has no armed raster; the picture is left alone", (unsigned)display->out_head);
		return ENODEV;
	}

	if ((display->sor_control & SCANOUT_SOR_OWNER_MASK & (1U << display->out_head)) == 0U) {
		nvrtx_stage_mark("takeover fail: SOR %u is not armed for head %u; the picture is left alone", (unsigned)display->out_sor, (unsigned)display->out_head);
		return ENODEV;
	}

	/* A DisplayPort output is taken only with its sink and the firmware's link read; nothing else but TMDS is taken. */
	dp = scanout_is_dp(display);
	if (dp != 0) {
		index = scanout_output_index(display);
		if (index >= 32U || display->output_dp[index].max_lanes == 0U) {
			nvrtx_stage_mark("takeover dp: the sink of output %x was not read; the picture is left alone", (unsigned)display->out_display_id);
			return ENODEV;
		}

		error = nvrtx_dp_link_read(gpu, index, &display->dp_firmware_link, &display->dp_firmware_enhanced);
		if (error != 0) {
			nvrtx_stage_mark("takeover dp: the firmware's link was not read (%d); the picture is left alone", error);
			return ENODEV;
		}

		display->dp_firmware_known = 1;
		nvrtx_stage_mark("takeover dp: the firmware's link is rate %02x on %u lanes, framing %d",
		    (unsigned)display->dp_firmware_link.rate,
		    (unsigned)display->dp_firmware_link.lanes,
		    display->dp_firmware_enhanced);
	} else if (display->out_protocol != SCANOUT_PROTOCOL_TMDS_A &&
		   display->out_protocol != SCANOUT_PROTOCOL_TMDS_B &&
		   display->out_protocol != SCANOUT_PROTOCOL_TMDS_DUAL) {
		nvrtx_stage_mark("takeover: protocol %u is neither TMDS nor DisplayPort; the picture is left alone", (unsigned)display->out_protocol);
		return ENODEV;
	}

	/* The mode the head is set to: the armed raster and clock, the visible size from the blank. */
	nvrtx_disp_mode_from_armed(display->armed, &display->mode);
	nvrtx_stage_mark("takeover head %u mode: %ux%u, view out %08x",
	    (unsigned)display->out_head,
	    (unsigned)(display->mode.active & 0xffffU),
	    (unsigned)(display->mode.active >> 16),
	    (unsigned)display->armed[NVRTX_DISP_ARMED_VIEWPORT_OUT]);

	/* Succeeded: the head and its output can be sent back as they are. */
	return 0;
}

/*
 * Places the notifiers after the instance memory and the two surfaces below
 * the graphics and compute arenas' reserve, and paints the surfaces.
 */
static int
scanout_surfaces(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_surface *surface;
	uint64_t span;
	uint64_t candidate;
	uint32_t region;
	uint32_t width;
	uint32_t height;
	unsigned index;
	bool test;
	bool own;
	int error;

	display = &gpu->display;

	/* The surface has the mode's visible size (the viewport in and out). */
	width = display->mode.active & 0xffffU;
	height = display->mode.active >> 16;
	if (width == 0U || height == 0U || width > 0x4000U || height > 0x4000U) {
		nvrtx_stage_mark("takeover fail: the armed visible size is %ux%u", (unsigned)width, (unsigned)height);
		return EINVAL;
	}

	/* Without the monitor test or the driver's own surface the head shows the console, or black on a head without it. */
	test = nvrtx_stage_disp_test_wanted();
	own = nvrtx_stage_disp_own_wanted();
	if (!test && !own && display->source != NVRTX_DISP_SOURCE_FIRMWARE) {
		error = scanout_black_surface(gpu, width, height);
		if (error != 0)
			return error;

		return 0;
	}

	if (!test && !own) {
		error = scanout_console_surface(gpu, width, height);
		if (error != 0)
			return error;

		return 0;
	}

	/*
	 * Takes two surfaces from the VRAM allocator (vram-window), mapped in
	 * the CPU's window when there is one; without the allocator, under the
	 * graphics and compute arenas' reserve in the last usable region, as
	 * before.
	 */
	span = (uint64_t)((width * 4U + SCANOUT_PITCH_ALIGN - 1U) & ~(SCANOUT_PITCH_ALIGN - 1U)) * height;
	span = (span + SCANOUT_SURFACE_ALIGN - 1U) & ~(SCANOUT_SURFACE_ALIGN - 1U);
	if (gpu->memory_state.ready != 0) {
		error = scanout_surface_objects(gpu, span);
	} else {
		error = nvrtx_mmu_vram_block(gpu->static_info, NVRTX_COMPUTE_ARENA_RESERVE + 2U * span, &candidate, &region);
		display->surface_objects[0].vram = candidate;
		display->surface_objects[1].vram = candidate + span;
	}
	if (error != 0) {
		nvrtx_stage_mark("takeover fail: no VRAM for the surfaces (%d)", error);
		return error;
	}

	/* Describes both surfaces: the same size and pitch, read through the VRAM object. */
	for (index = 0U; index < 2U; index++) {
		surface = &display->surfaces[index];
		surface->offset = display->surface_objects[index].vram;
		surface->width = width;
		surface->height = height;
		surface->pitch = (width * 4U + SCANOUT_PITCH_ALIGN - 1U) & ~(SCANOUT_PITCH_ALIGN - 1U);
		surface->handle = NVRTX_DISP_HANDLE_FB;
		surface->format = NVRTX_DISP_FORMAT_A8R8G8B8;
	}

	/* Paints the bands top to bottom on the first, bottom to top on the second. */
	error = scanout_paint(gpu, &display->surfaces[0], 0);
	if (error != 0)
		return error;

	error = scanout_paint(gpu, &display->surfaces[1], 1);
	if (error != 0)
		return error;

	/* Succeeded: the surfaces are ready to be shown. */
	nvrtx_stage_mark("takeover surfaces %ux%u pitch %u at %llx and %llx",
	    (unsigned)width,
	    (unsigned)height,
	    (unsigned)display->surfaces[0].pitch,
	    (unsigned long long)display->surfaces[0].offset,
	    (unsigned long long)display->surfaces[1].offset);
	return 0;
}

/*
 * Describes the firmware's console as both surfaces (the second is never
 * flipped to without the test): its VRAM at the start, its size, pitch and
 * format.  The console is shown only when it was kept (layout, vram-window), is
 * no larger than the mode's visible size and has a pitch the window takes (a
 * multiple of 64 bytes); otherwise ENOTSUP leaves the head to the firmware.  A
 * console smaller than the mode is enlarged by the head's scaler, as the
 * firmware itself shows it (a GOP mode of 640x480 on a monitor driven at its
 * own mode).
 */
static int
scanout_console_surface(
	struct nvrtx_gpu *gpu,
	uint32_t width,
	uint32_t height)
{
	const struct nvrtx_console *console;
	struct nvrtx_disp_surface *surface;
	unsigned index;

	console = &gpu->console;

	/* Leaves the head alone without a console the window reaches. */
	if (console->mapped == 0) {
		nvrtx_stage_mark("takeover: no console kept; the head is left to the firmware");
		return ENOTSUP;
	}

	/* Leaves the head alone without a console size the window can show. */
	if (console->width == 0U || console->height == 0U) {
		nvrtx_stage_mark("takeover: the console has no size; the head is left to the firmware");
		return ENOTSUP;
	}

	/* Leaves the head alone when the console is larger than the mode: the head's scaler only enlarges. */
	if (console->width > width || console->height > height) {
		nvrtx_stage_mark("takeover: the console is %ux%u, larger than the mode %ux%u; the head is left to the firmware",
		    (unsigned)console->width,
		    (unsigned)console->height,
		    (unsigned)width,
		    (unsigned)height);
		return ENOTSUP;
	}

	/* Leaves the head alone when the window cannot take the console's rows. */
	if ((console->pitch & (NVRTX_DISP_PITCH_UNIT - 1U)) != 0U) {
		nvrtx_stage_mark("takeover: the console's pitch %u is not a multiple of %u; the head is left to the firmware",
		    (unsigned)console->pitch,
		    (unsigned)NVRTX_DISP_PITCH_UNIT);
		return ENOTSUP;
	}

	/* Describes the console, at its own size, as both surfaces. */
	for (index = 0U; index < 2U; index++) {
		surface = &gpu->display.surfaces[index];
		surface->offset = 0U;
		surface->width = console->width;
		surface->height = console->height;
		surface->pitch = console->pitch;
		surface->handle = NVRTX_DISP_HANDLE_FB;
		surface->format = NVRTX_DISP_FORMAT_A8R8G8B8;
	}

	/* Succeeded: the console is the surface to show, enlarged to the mode when it is smaller. */
	nvrtx_stage_mark("takeover console %ux%u pitch %u at the VRAM's start, shown at %ux%u",
	    (unsigned)console->width,
	    (unsigned)console->height,
	    (unsigned)console->pitch,
	    (unsigned)width,
	    (unsigned)height);
	return 0;
}

/* Takes the two surfaces' VRAM from the allocator and maps them in the CPU's window when it works. */
static int
scanout_surface_objects(
	struct nvrtx_gpu *gpu,
	uint64_t span)
{
	struct nvrtx_bo *object;
	unsigned index;
	int error;

	/* Each surface is its own object on a 1 MiB boundary. */
	for (index = 0U; index < 2U; index++) {
		object = &gpu->display.surface_objects[index];
		error = nvrtx_bo_alloc(gpu, span, SCANOUT_SURFACE_ALIGN, object);
		if (error != 0)
			return error;

		/*
		 * The CPU's view is for later frames; takeover paints through
		 * PRAMIN, so a missing window is no failure.
		 */
		if (gpu->memory_state.bar1_ready != 0)
			(void)nvrtx_bo_map(gpu, object);
	}

	/* Succeeded: both surfaces have VRAM of their own. */
	return 0;
}

/* Paints eight bands of colour across a surface, in order or reversed. */
static int
scanout_paint(
	struct nvrtx_gpu *gpu,
	const struct nvrtx_disp_surface *surface,
	int reversed)
{
	uint32_t band;
	uint32_t colour;
	uint32_t first_row;
	uint32_t end_row;
	int error;

	/* Fills each band's rows (padding included) with its colour. */
	for (band = 0U; band < SCANOUT_BAND_COUNT; band++) {
		/* The reversed picture starts from the last colour. */
		colour = nvrtx_disp_band_color(band);
		if (reversed != 0)
			colour = nvrtx_disp_band_color(SCANOUT_BAND_COUNT - 1U - band);

		first_row = surface->height * band / SCANOUT_BAND_COUNT;
		end_row = surface->height * (band + 1U) / SCANOUT_BAND_COUNT;
		error = nvrtx_vram_fill(gpu,
		    surface->offset + (uint64_t)first_row * surface->pitch,
		    colour,
		    (size_t)(end_row - first_row) * surface->pitch);
		if (error != 0)
			return error;
	}

	/* Succeeded: the surface holds the picture. */
	return 0;
}

/*
 * Makes one display channel of the display's client: registers its push
 * buffer (one page of coherent system memory) with the resource manager,
 * makes it under the display root with its put at the start, and for a
 * core or window channel binds the notifiers' object and the VRAM's.
 * push, when given, is set up over the buffer.
 */
static int
scanout_channel(
	struct nvrtx_gpu *gpu,
	uint32_t class_number,
	uint32_t instance,
	struct nvrtx_buffer *buffer,
	struct nvrtx_push *push)
{
	uint8_t registration[NVRTX_DISP_PUSHBUFFER_BYTES];
	uint8_t params[NVRTX_DISP_CHANNEL_BYTES];
	const uint8_t *reply;
	size_t reply_length;
	uint32_t chid;
	uint32_t handle;
	int error;

	/* One page of coherent system memory for the push buffer. */
	error = nvrtx_buffer_alloc(gpu, SCANOUT_PUSH_BYTES, buffer);
	if (error != 0)
		return error;

	if (push != NULL)
		nvrtx_push_init(push, (uint8_t *)buffer->dma.address, SCANOUT_PUSH_WORDS);

	/* Registers the push buffer with the resource manager, for this class and instance. */
	nvrtx_disp_pushbuffer_params(registration, buffer->dma.device_address, SCANOUT_PUSH_BYTES, class_number, instance);
	error = nvrtx_rm_control(gpu,
	    gpu->internal_client,
	    gpu->internal_subdevice,
	    SCANOUT_CTL_PUSHBUFFER,
	    registration,
	    sizeof(registration),
	    &reply,
	    &reply_length);
	if (error != 0)
		return error;

	/* Makes the channel under the display root, its put at the start. */
	handle = (class_number << 16) | instance;
	nvrtx_disp_channel_params(params, instance);
	error = nvrtx_rm_allocate_in(gpu, NVRTX_DISP_CLIENT, SCANOUT_HANDLE_ROOT, handle, class_number, params, sizeof(params));
	if (error != 0)
		return error;

	/* A window-immediate channel has no objects. */
	if (class_number == gpu->identity.chip.profile->class_wimm)
		return 0;

	/* The core is channel 0 of the hash table; window w is channel 1 + w. */
	chid = NVRTX_DISP_CHID_CORE;
	if (class_number == gpu->identity.chip.profile->class_window)
		chid = NVRTX_DISP_CHID_WINDOW_FIRST + instance;

	/* Gives it the notifiers' object and the whole VRAM's. */
	error = scanout_bind(gpu, chid, NVRTX_DISP_HANDLE_SYNC, NVRTX_DISP_CONTEXT_DMA_FLAGS, gpu->display.sync, gpu->display.sync + SCANOUT_SYNC_BYTES - 1U);
	if (error != 0)
		return error;

	error = scanout_bind(gpu, chid, NVRTX_DISP_HANDLE_VRAM, NVRTX_DISP_CONTEXT_DMA_FLAGS, 0U, gpu->layout.vram_size - 1U);
	if (error != 0)
		return error;

	/* Succeeded: the channel takes methods. */
	return 0;
}

/*
 * Makes every display channel in order: the core (and sends its start,
 * without a release), then for each head its first window with its
 * window-immediate channel, its second window with its own, and its cursor.
 * Each SOR output's capability word is read once, as an encoder is made.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_display_create, nv50_sor_create) and head.c (nv50_head_create).
 */
static int
scanout_channels(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	struct nvrtx_buffer *buffer;
	uint32_t head;
	uint32_t window;
	uint32_t index;
	int error;

	display = &gpu->display;

	/* The core channel. */
	error = scanout_channel(gpu, gpu->identity.chip.profile->class_core, 0U, &display->core_buffer, &display->core_push);
	if (error != 0)
		return error;

	display->core_made = 1;

	/* The core's start: the channel's get is read first, then the start is sent without a release. */
	(void)nvrtx_rd32(gpu, SCANOUT_REG_CORE_USER + SCANOUT_USER_GET_AT);
	nvrtx_disp_first_core_start(&display->core_push);
	error = scanout_kick(gpu, &display->core_push, SCANOUT_REG_CORE_USER);
	if (error != 0)
		return error;

	/* Each SOR output's capability. */
	for (index = 0U; index < 32U; index++) {
		if ((display->output_mask & (1U << index)) == 0U)
			continue;
		if (display->output_type[index] != NVRTX_DISP_OUTPUT_SOR)
			continue;

		(void)nvrtx_rd32(gpu, SCANOUT_REG_SOR_CAPS);
	}

	/* Each head's two windows, each with its window-immediate channel, then its cursor. */
	for (head = 0U; head < NVRTX_DISP_HEAD_MAX; head++) {
		if ((display->head_mask & (1U << head)) == 0U)
			continue;

		for (window = head * 2U; window < head * 2U + 2U; window++) {
			if ((display->window_mask & (1U << window)) == 0U)
				continue;

			buffer = &display->window_buffers[window];
			error = scanout_channel(gpu, gpu->identity.chip.profile->class_window, window, buffer, NULL);
			if (error != 0)
				return error;

			display->windows_made |= 1U << window;

			buffer = &display->wimm_buffers[window];
			error = scanout_channel(gpu, gpu->identity.chip.profile->class_wimm, window, buffer, NULL);
			if (error != 0)
				return error;

			display->wimms_made |= 1U << window;
		}

		error = scanout_cursor_channel(gpu, head);
		if (error != 0)
			return error;

		display->cursors_made |= 1U << head;
	}

	/* Succeeded: every channel exists. */
	nvrtx_stage_mark("takeover channels: core, windows %x, immediate %x, cursors %x",
	    (unsigned)display->windows_made,
	    (unsigned)display->wimms_made,
	    (unsigned)display->cursors_made);
	return 0;
}

/*
 * Makes a head's cursor channel: the resource manager is told the PIO
 * channel has no push buffer, then makes it under the display root.
 */
static int
scanout_cursor_channel(
	struct nvrtx_gpu *gpu,
	uint32_t head)
{
	uint8_t registration[NVRTX_DISP_PUSHBUFFER_BYTES];
	uint8_t params[NVRTX_DISP_PIO_CHANNEL_BYTES];
	const uint8_t *reply;
	size_t reply_length;
	uint32_t handle;
	int error;

	/* Registers the cursor channel without a push buffer. */
	nvrtx_disp_pio_pushbuffer_params(registration, gpu->identity.chip.profile->class_cursor, head);
	error = nvrtx_rm_control(gpu,
	    gpu->internal_client,
	    gpu->internal_subdevice,
	    SCANOUT_CTL_PUSHBUFFER,
	    registration,
	    sizeof(registration),
	    &reply,
	    &reply_length);
	if (error != 0)
		return error;

	/* Makes the channel under the display root, the head as its instance. */
	handle = (gpu->identity.chip.profile->class_cursor << 16) | head;
	nvrtx_disp_pio_channel_params(params, head);
	error = nvrtx_rm_allocate_in(gpu, NVRTX_DISP_CLIENT, SCANOUT_HANDLE_ROOT, handle, gpu->identity.chip.profile->class_cursor, params, sizeof(params));
	if (error != 0)
		return error;

	/* Succeeded: the head's cursor channel exists. */
	return 0;
}

/*
 * Sets the first commit's mode: the default of the output's mode list when
 * the console fits in it (the head's scaler only enlarges), else the EDID's
 * preferred timing, or the armed timing when there is none; the view and
 * surfaces take its visible size.  The list stays only when it has the mode
 * set (a present can then change the mode to any of it); otherwise the head
 * keeps this one mode.
 */
static int
scanout_mode(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	const struct gpu_display_timing *listed;
	struct gpu_display_timing current;
	const char *source;
	uint32_t found;
	int error;

	display = &gpu->display;

	/* The output's modes over its link. */
	nvrtx_display_modes(gpu);

	/* The timing the commit uses: the EDID's, else the armed one, or the fallback on an output the driver lit. */
	source = "EDID";
	if (display->timing_from_edid == 0 && display->source == NVRTX_DISP_SOURCE_COLD) {
		error = scanout_fallback_timing(&display->timing);
		if (error != 0)
			return error;

		source = "fallback";
	} else if (display->timing_from_edid == 0) {
		nvrtx_disp_first_timing_from_armed(display->armed, &display->timing);
		source = "armed";
	}

	if (display->modes.count != 0U) {
		listed = &display->modes.modes[0];
		if (listed->h_active >= gpu->console.width && listed->v_active >= gpu->console.height) {
			nvrtx_disp_first_timing_from_mode(listed, &display->timing);
			source = "list";
		}
	}

	/* The list stays only with the mode set in it. */
	if (display->modes.count != 0U) {
		nvrtx_disp_first_mode_from_timing(&display->timing, &current);
		current.refresh_mhz = gpu_display_timing_refresh(&current);
		error = gpu_modes_find(&display->modes, current.h_active, current.v_active, current.refresh_mhz, &found);
		if (error != 0) {
			nvrtx_stage_mark("takeover modes: the mode set is not listed; the head keeps it alone");
			display->modes.count = 0U;
		}
	}

	display->first_timing = display->timing;
	nvrtx_disp_first_mode(&display->timing, &display->mode);
	nvrtx_stage_mark("takeover head %u mode (%s): %ux%u, total %ux%u, clock %u kHz, output %08x",
	    (unsigned)display->out_head,
	    source,
	    (unsigned)display->timing.hdisplay,
	    (unsigned)display->timing.vdisplay,
	    (unsigned)display->timing.htotal,
	    (unsigned)display->timing.vtotal,
	    (unsigned)display->timing.clock_khz,
	    (unsigned)display->mode.output_resource);

	/* A mode with no size is refused. */
	if (display->timing.hdisplay == 0U || display->timing.vdisplay == 0U)
		return EINVAL;

	/* Succeeded: the mode is set. */
	return 0;
}

/* Writes the identity output and input LUTs into the VRAM after the notifiers. */
static int
scanout_luts(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint8_t *lut;
	int error;

	display = &gpu->display;
	display->olut = display->instance + SCANOUT_OLUT_AFTER_INSTANCE;
	display->ilut = display->instance + SCANOUT_ILUT_AFTER_INSTANCE;

	/* One LUT's bytes in memory at a time. */
	lut = kern_malloc(NVRTX_DISP_LUT_BYTES);
	if (lut == NULL)
		return ENOMEM;

	nvrtx_disp_first_olut_fill(lut);
	error = nvrtx_vram_write(gpu, display->olut, lut, NVRTX_DISP_LUT_BYTES);
	if (error == 0) {
		nvrtx_disp_first_ilut_fill(lut);
		error = nvrtx_vram_write(gpu, display->ilut, lut, NVRTX_DISP_LUT_BYTES);
	}

	kern_free(lut);

	/* Reports a LUT that could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: both LUTs are in the VRAM. */
	return 0;
}

/*
 * Commits the first mode on the lit head: the window's surface objects,
 * then the mode with the first surface (scanout_mode_commit()).  Returns EIO
 * when a notifier did not confirm it.
 */
static int
scanout_commit(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	int dp;
	int error;

	display = &gpu->display;
	display->window_ntfy = scanout_window_notifier(display->window);

	/* The window's object for the surface it shows (all the VRAM, large pages). */
	error = scanout_bind(gpu, NVRTX_DISP_CHID_WINDOW_FIRST + display->window, NVRTX_DISP_HANDLE_FB, NVRTX_DISP_CONTEXT_DMA_FB_FLAGS, 0U, gpu->layout.vram_size - 1U);
	if (error != 0)
		return error;

	/* Its object for a block-linear surface (the same VRAM, the block-linear kind). */
	error = scanout_bind(gpu, NVRTX_DISP_CHID_WINDOW_FIRST + display->window, NVRTX_DISP_HANDLE_FB_BLOCK_LINEAR, NVRTX_DISP_CONTEXT_DMA_BL_FLAGS, 0U, gpu->layout.vram_size - 1U);
	if (error != 0)
		return error;

	/* The mode and the first surface; a DisplayPort output's stream is checked, and the commit made again when it must be. */
	error = scanout_mode_commit(gpu, &display->surfaces[0], 1);
	if (error == EIO)
		nvrtx_stage_mark("takeover fail: the first commit was not confirmed");
	dp = scanout_is_dp(display);
	if (dp != 0)
		error = scanout_dp_first(gpu, error);
	if (error != 0)
		return error;

	/* Succeeded: the head shows the first surface, its view the surface's size. */
	nvrtx_stage_mark("takeover ok: mode set (%ux%u on SOR %u), surface A %ux%u shown",
	    (unsigned)(display->mode.active & 0xffffU),
	    (unsigned)(display->mode.active >> 16),
	    (unsigned)display->out_sor,
	    (unsigned)display->surfaces[0].width,
	    (unsigned)display->surfaces[0].height);
	return 0;
}

/*
 * Commits the display's mode (display->mode, from display->timing) on the
 * lit head with a surface, as a first commit does: the core's methods (the
 * output taken off and given back with its protocol, the HDMI controls and
 * infoframes in between for an HDMI sink, the head's mode with the view from
 * the surface's size, every window's owner) and its release, waited for;
 * the head's output LUT; the window's whole image, released interlocked
 * with the core; the core's second release, interlocked with the window,
 * waited for; and the window's notifier.  takeover is nonzero for the first
 * commit (fresh channels, the steps marked); otherwise a cursor's core update
 * still out is waited for and both push buffers are given room first.  A
 * notifier that does not come is shown and the commit goes on; any such is
 * reported at the end as EIO.  The caller serializes it with the frames and
 * the cursor.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_disp_atomic_commit_tail, nv50_disp_atomic_commit_core).
 */
static int
scanout_mode_commit(
	struct nvrtx_gpu *gpu,
	const struct nvrtx_disp_surface *surface,
	int takeover)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_first first;
	uint32_t notifier;
	uint32_t window_user;
	int failed;
	int dp;
	int error;

	display = &gpu->display;
	window_user = scanout_window_user(display->window);
	failed = 0;
	dp = scanout_is_dp(display);

	/* A running display: the cursor's update finished, room in the core and the window for the whole commit. */
	if (takeover == 0) {
		error = nvrtx_scanout_core_settled(gpu, SCANOUT_NOTIFIER_TIMEOUT_US);
		if (error == EBUSY)
			return ETIMEDOUT;
		if (error != 0)
			return error;

		error = scanout_core_room(gpu, SCANOUT_MODE_WORDS_MAX);
		if (error != 0)
			return error;

		error = scanout_window_wind(gpu);
		if (error != 0)
			return error;
	}

	/* A DisplayPort output's link carries the mode and its stream is set up before the core has it. */
	if (dp != 0) {
		error = scanout_dp_link(gpu);
		if (error != 0)
			return error;
	}

	/* The window's notifier, cleared before the commit. */
	notifier = scanout_next_notifier(gpu);
	error = scanout_notifier_reset(gpu, notifier);
	if (error != 0)
		return error;

	/* The output off; for an HDMI sink the HDMI controls and the infoframes; the output on with the head's mode and the owners. */
	first.head = display->out_head;
	first.sor = display->out_sor;
	first.display_id = display->out_display_id;
	first.protocol = display->out_protocol;
	if (first.protocol == SCANOUT_PROTOCOL_TMDS_DUAL) {
		/* A dual link drives only a clock of 165 MHz or more to a DVI sink; below that, link A alone. */
		if (display->timing.clock_khz < SCANOUT_DUAL_LINK_KHZ || display->sink.hdmi != 0)
			first.protocol = SCANOUT_PROTOCOL_TMDS_A;
	}
	first.mode = display->mode;
	first.view_in = (surface->height << 16) | (surface->width & 0xffffU);
	if (display->sink.hdmi != 0 && dp == 0) {
		error = nvrtx_display_hdmi(gpu);
		if (error != 0)
			return error;

		scanout_infoframes(gpu);
	}

	nvrtx_disp_first_core_mode(&display->core_push, &first);
	error = scanout_release_core(gpu, 0U, takeover != 0 ? "core mode" : NULL);
	if (error == ETIMEDOUT)
		failed = 1;
	else if (error != 0)
		return error;

	if (takeover != 0)
		scanout_step("2: core released with the mode");

	/* The head's output LUT. */
	nvrtx_disp_first_core_olut(&display->core_push, display->out_head, display->olut);

	/* The window's whole image, released with the core; its get is read first. */
	(void)nvrtx_rd32(gpu, window_user + SCANOUT_USER_GET_AT);
	nvrtx_disp_first_window(&display->window_push,
	    display->window,
	    surface,
	    gpu->identity.chip.profile->window_storage_pitch,
	    notifier,
	    display->ilut);
	error = scanout_kick(gpu, &display->window_push, window_user);
	if (error != 0)
		return error;

	/* The core's second release, interlocked with the window. */
	error = scanout_release_core(gpu, 1U << display->window, takeover != 0 ? "core with window" : NULL);
	if (error == ETIMEDOUT)
		failed = 1;
	else if (error != 0)
		return error;

	/* The window's flip has begun. */
	error = scanout_notifier_wait(gpu, notifier, 1U, window_user, takeover != 0 ? "window first" : NULL);
	if (error == ETIMEDOUT) {
		scanout_diagnose(gpu);
		scanout_diagnose_window(gpu);
		failed = 1;
	} else if (error != 0) {
		return error;
	}

	/* Reports a commit a notifier did not confirm. */
	if (failed != 0)
		return EIO;

	/* Succeeded: the head shows the surface, its view the surface's size. */
	display->view_in = first.view_in;
	display->shown = *surface;
	return 0;
}

/* Whether the output driven is a DisplayPort one. */
static int
scanout_is_dp(
	const struct nvrtx_display_state *display)
{
	/* Either link of the output resource. */
	if (display->out_protocol == SCANOUT_PROTOCOL_DP_A || display->out_protocol == SCANOUT_PROTOCOL_DP_B)
		return 1;

	/* Any other protocol. */
	return 0;
}

/* The index (the bit) of the output driven, 32 when no output is named. */
static uint32_t
scanout_output_index(
	const struct nvrtx_display_state *display)
{
	uint32_t index;

	/* The one bit of the display id. */
	for (index = 0U; index < 32U; index++) {
		if (display->out_display_id == (1U << index))
			return index;
	}

	/* No output. */
	return 32U;
}

/*
 * Gets a DisplayPort output's link ready for the display's mode before the
 * core is given it: the first commit trains the link the firmware left (the
 * resource manager does not take that link without training it), as does a
 * commit whose mode the link cannot carry or one after a check asked for it
 * (dp_retrain) (scanout_dp_train()); then the stream is set up for the mode
 * over the link.  Returns 0 or the error of the step that failed.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_sor_atomic_enable: the link trained and the stream set up before
 * the core's update).
 */
static int
scanout_dp_link(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t index;
	uint32_t clock;
	int carries;
	int train;
	int error;

	display = &gpu->display;
	index = scanout_output_index(display);
	clock = display->timing.clock_khz;
	if (index >= 32U)
		return ENODEV;

	/* Whether the link is trained again. */
	train = 0;
	if (display->dp_link_on == 0) {
		/* The driver has not trained it (the firmware's link is not taken without training). */
		train = 1;
	} else if (display->dp_retrain != 0) {
		/* A check found the sink not taking the stream over it. */
		train = 1;
	} else {
		/* The link does not carry the mode. */
		carries = nvrtx_dp_link_carries(&display->dp_link, clock);
		if (carries == 0)
			train = 1;
	}

	/* The link trained for the mode. */
	if (train != 0) {
		error = scanout_dp_train(gpu, index);
		if (error != 0)
			return error;
	}

	/* The stream of the mode over the link. */
	error = nvrtx_dp_stream(gpu, display->out_head, display->out_sor, display->out_protocol, &display->timing, &display->dp_link);
	if (error != 0)
		return error;

	/* Succeeded: the link and the stream are the mode's. */
	return 0;
}

/*
 * Trains a DisplayPort output's link for the display's mode: the links that
 * carry it are listed first (the output's last link at the head of the list
 * when it carries the mode, then the most lanes at the lowest rate up), and
 * nothing is changed when there is none; then the output is taken off its
 * head (a core release: the picture goes dark), the link switched off, and
 * the list tried in order until one trains.  The commit that follows puts
 * the output back on.  Returns 0, ERANGE when no link carries the mode, EIO
 * when none trained, or the error of the core's release.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/nouveau_dp.c
 * (nouveau_dp_train: the links tried in turn) and
 * drivers/gpu/drm/nouveau/dispnv50/disp.c (nv50_sor_atomic_disable,
 * nv50_sor_atomic_enable: the output off before its link is trained).
 */
static int
scanout_dp_train(
	struct nvrtx_gpu *gpu,
	uint32_t index)
{
	struct nvrtx_display_state *display;
	struct nvrtx_dp_link list[SCANOUT_DP_LINKS];
	struct nvrtx_dp_link listed[SCANOUT_DP_LINKS];
	struct nvrtx_dp_link last;
	uint32_t clock;
	unsigned count;
	unsigned found;
	unsigned tried;
	int known;
	int carries;
	int error;

	display = &gpu->display;
	clock = display->timing.clock_khz;

	/* The output's last link: the driver's, else the firmware's. */
	known = 0;
	if (display->dp_link_on != 0) {
		last = display->dp_link;
		known = 1;
	} else if (display->dp_firmware_known != 0) {
		last = display->dp_firmware_link;
		known = 1;
	}

	/* The links that carry the mode, the last one first and not again. */
	count = 0U;
	carries = 0;
	if (known != 0)
		carries = nvrtx_dp_link_carries(&last, clock);
	if (carries != 0) {
		list[0] = last;
		count = 1U;
	}

	found = nvrtx_dp_link_list(&display->output_dp[index], display->dp_source_rate, clock, listed, SCANOUT_DP_LINKS - 1U);
	for (tried = 0U; tried < found; tried++) {
		if (count == 1U && listed[tried].rate == list[0].rate && listed[tried].lanes == list[0].lanes)
			continue;

		list[count] = listed[tried];
		count++;
	}

	if (count == 0U) {
		nvrtx_stage_mark("dp link fail: output %x: no link carries %u kHz; nothing changed", (unsigned)display->out_display_id, (unsigned)clock);
		return ERANGE;
	}

	/* The output off its head, then its link off. */
	nvrtx_disp_first_core_off(&display->core_push, display->out_head, display->out_sor);
	error = scanout_release_core(gpu, 0U, NULL);
	if (error != 0)
		return error;

	nvrtx_dp_link_off(gpu, index);
	display->dp_retrain = 0;

	/* Each link in turn. */
	for (tried = 0U; tried < count; tried++) {
		error = nvrtx_dp_link_on(gpu, index, &list[tried]);
		if (error == 0)
			return 0;
	}

	/* No link trained. */
	nvrtx_stage_mark("dp link fail: output %x: none of %u links trained for %u kHz", (unsigned)display->out_display_id, count, (unsigned)clock);
	return EIO;
}

/*
 * Checks that a DisplayPort output's sink takes the stream after a commit:
 * the head's frames go on, every lane is still locked and aligned, and the
 * sink's receiver is in step with the stream.  The sink's bytes, the frames
 * and the SOR's registers are in the log either way.  Returns 0, EIO when a
 * lane or the frames are wrong, EAGAIN when the receiver is not in step, or
 * the error of the sink's read.
 *
 * None of these proves the picture is on the monitor (a converter can say
 * all is well on a dark screen); they only find the failures they can.
 */
static int
scanout_dp_verify(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint8_t state[4];
	uint32_t index;
	uint32_t before;
	uint32_t frames;
	uint32_t sor_base;
	uint32_t link_at;
	int error;

	display = &gpu->display;
	index = scanout_output_index(display);
	if (index >= 32U)
		return ENODEV;

	/* The frames the head scans out over a short wait. */
	before = nvrtx_scanout_frame_counter(gpu);
	kern_usleep_range(SCANOUT_DP_SETTLE_US, SCANOUT_DP_SETTLE_US);
	frames = (nvrtx_scanout_frame_counter(gpu) - before) & NVRTX_DISP_FRAME_COUNT_MASK;

	/* The sink's lanes and its receiver. */
	kern_memset(state, 0, sizeof(state));
	error = nvrtx_dp_check(gpu, index, display->dp_link.lanes, state);
	sor_base = SCANOUT_REG_SOR_STATE + display->out_sor * SCANOUT_SOR_REG_STRIDE;
	link_at = SCANOUT_REG_SOR_DP_LINK + display->out_sor * SCANOUT_SOR_REG_STRIDE;
	if (display->out_protocol == SCANOUT_PROTOCOL_DP_B)
		link_at += SCANOUT_SOR_LINK_B;
	nvrtx_stage_mark("dp stream head=%u sor=%u sink=%02x lanes=%02x %02x align=%02x frames=%u",
	    (unsigned)display->out_head, (unsigned)display->out_sor,
	    (unsigned)state[3], (unsigned)state[0], (unsigned)state[1], (unsigned)state[2], (unsigned)frames);
	nvrtx_stage_mark("dp stream sor %08x link %08x", (unsigned)nvrtx_rd32(gpu, sor_base), (unsigned)nvrtx_rd32(gpu, link_at));
	if (error != 0)
		return error;

	/* No frames: the head is not running. */
	if (frames == 0U)
		return EIO;

	/* A receiver out of step. */
	if ((state[3] & SCANOUT_DP_IN_STEP) == 0U)
		return EAGAIN;

	/* Succeeded: as far as the sink says, it takes the stream. */
	return 0;
}

/*
 * Finishes the first commit on a DisplayPort output (committed is that
 * commit's error): a commit that went through is checked
 * (scanout_dp_verify()) and, when the sink does not take the stream, made
 * again over a link trained again; a receiver still out of step is only
 * noted.  A commit that failed is made again in the firmware's own mode
 * over a trained link (its own link first), so the console comes back; on
 * an output the driver lit, in the fallback mode (1024x768) instead.
 * Returns 0 when the head shows its surface, else the error of the last
 * commit (the picture is then lost).
 */
static int
scanout_dp_first(
	struct nvrtx_gpu *gpu,
	int committed)
{
	struct nvrtx_display_state *display;
	int error;

	display = &gpu->display;

	/* A commit that went through, checked, and made again over a new link when the sink does not take it. */
	if (committed == 0) {
		error = scanout_dp_verify(gpu);
		if (error == 0)
			return 0;

		nvrtx_stage_mark("takeover dp: the sink does not take the stream (%d); training the link again", error);
		display->dp_retrain = 1;
		committed = scanout_mode_commit(gpu, &display->surfaces[0], 0);
		if (committed == 0) {
			error = scanout_dp_verify(gpu);
			if (error != 0)
				nvrtx_stage_mark("dp stream not in sync (%d); the commit is left as it is", error);
			return 0;
		}
	}

	/* The firmware's own mode over a trained link, its own first; an output the driver lit goes to the fallback mode. */
	if (display->source == NVRTX_DISP_SOURCE_COLD) {
		nvrtx_stage_mark("takeover dp: the commit failed (%d); %ux%u instead", committed, SCANOUT_FALLBACK_WIDTH, SCANOUT_FALLBACK_HEIGHT);
		error = scanout_fallback_timing(&display->timing);
		if (error != 0)
			return committed;
	} else {
		nvrtx_stage_mark("takeover dp: the commit failed (%d); the firmware's mode again", committed);
		nvrtx_disp_first_timing_from_armed(display->armed, &display->timing);
	}

	if (display->source != NVRTX_DISP_SOURCE_FIRMWARE)
		scanout_surfaces_clip(gpu);
	nvrtx_disp_first_mode(&display->timing, &display->mode);
	display->first_timing = display->timing;
	display->modes.count = 0U;
	display->dp_retrain = 1;
	error = scanout_mode_commit(gpu, &display->surfaces[0], 0);
	if (error != 0) {
		nvrtx_stage_mark("takeover dp: the firmware's picture is lost (%d)", error);
		return error;
	}

	(void)scanout_dp_verify(gpu);

	/* Succeeded: the console is on the head in the firmware's mode. */
	return 0;
}

/*
 * Writes the lit head's HDMI infoframes as an HDMI enable does: the AVI
 * frame of the RGB picture, and the vendor frame turned off (a mode without
 * an HDMI code or 3D has none).
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_hdmi_enable) and drivers/gpu/drm/nouveau/nvkm/engine/disp/gv100.c
 * (gv100_sor_hdmi_infoframe_avi, gv100_sor_hdmi_infoframe_vsi).
 */
static void
scanout_infoframes(
	struct nvrtx_gpu *gpu)
{
	uint32_t words[5];
	uint32_t base;
	uint32_t index;
	uint32_t value;

	base = gpu->display.out_head * SCANOUT_INFOFRAME_STRIDE;
	nvrtx_disp_first_avi(words);

	/* The AVI frame off, its five words, then on. */
	value = nvrtx_rd32(gpu, SCANOUT_REG_AVI_CONTROL + base);
	nvrtx_wr32(gpu, SCANOUT_REG_AVI_CONTROL + base, value & ~SCANOUT_INFOFRAME_ENABLE);
	for (index = 0U; index < 5U; index++)
		nvrtx_wr32(gpu, SCANOUT_REG_AVI_HEADER + base + index * 4U, words[index]);
	value = nvrtx_rd32(gpu, SCANOUT_REG_AVI_CONTROL + base);
	nvrtx_wr32(gpu, SCANOUT_REG_AVI_CONTROL + base, value | SCANOUT_INFOFRAME_ENABLE);

	/* The vendor frame off. */
	value = nvrtx_rd32(gpu, SCANOUT_REG_VSI_CONTROL + base);
	nvrtx_wr32(gpu, SCANOUT_REG_VSI_CONTROL + base, value & ~SCANOUT_VSI_DISABLE_MASK);
}

/*
 * Sends a core release with the windows in the mask interlocked, after
 * clearing the core's notifier, and waits for it.  A notifier that does
 * not come shows the display's error state and returns ETIMEDOUT.
 */
static int
scanout_release_core(
	struct nvrtx_gpu *gpu,
	uint32_t window_interlock,
	const char *what)
{
	struct nvrtx_display_state *display;
	int error;

	display = &gpu->display;

	/* Clears the notifier, then sends the release. */
	error = scanout_notifier_reset(gpu, SCANOUT_CORE_NOTIFIER_AT);
	if (error != 0)
		return error;

	nvrtx_disp_first_core_release(&display->core_push, window_interlock);
	error = scanout_kick(gpu, &display->core_push, SCANOUT_REG_CORE_USER);
	if (error != 0)
		return error;

	/* Waits for the core to finish it. */
	error = scanout_notifier_wait(gpu, SCANOUT_CORE_NOTIFIER_AT, NVRTX_DISP_NOTIFIER_FINISHED, SCANOUT_REG_CORE_USER, what);
	if (error == ETIMEDOUT) {
		scanout_diagnose(gpu);
		return ETIMEDOUT;
	}

	if (error != 0)
		return error;

	/* Succeeded: the core has released the state. */
	return 0;
}

/*
 * Writes one context DMA object into the instance memory and enters it in
 * the hash table for one channel, probing past the slots already taken.
 */
static int
scanout_bind(
	struct nvrtx_gpu *gpu,
	uint32_t chid,
	uint32_t handle,
	uint32_t flags,
	uint64_t start,
	uint64_t limit)
{
	struct nvrtx_display_state *display;
	uint8_t object[NVRTX_DISP_CONTEXT_DMA_BYTES];
	uint8_t entry[NVRTX_DISP_RAMHT_ENTRY_BYTES];
	uint32_t slot;
	uint32_t used;
	uint32_t client;
	int taken;
	int error;

	display = &gpu->display;

	/* The objects follow the hash table. */
	if (display->object_next == 0U)
		display->object_next = NVRTX_DISP_RAMHT_BYTES;

	/* The slots taken are recorded; more than the record holds is refused. */
	if (display->ramht_count >= NVRTX_DISP_RAMHT_USED_MAX)
		return ENOSPC;

	/* Writes the object over the range. */
	nvrtx_disp_context_dma_flags(object, flags, start, limit);
	error = nvrtx_vram_write(gpu, display->instance + display->object_next, object, sizeof(object));
	if (error != 0)
		return error;

	/* Finds the first free slot from the handle's hash on. */
	slot = nvrtx_disp_ramht_hash(chid, handle);
	for (;;) {
		/* Looks the slot up among the taken ones. */
		taken = 0;
		for (used = 0U; used < display->ramht_count; used++) {
			if (display->ramht_slots[used] == slot)
				taken = 1;
		}

		/* A free slot ends the search; a taken one moves to the next. */
		if (taken == 0)
			break;

		slot = (slot + 1U) % NVRTX_DISP_RAMHT_ENTRIES;
	}

	/* Enters the handle with the channel, the low bits of the owning client, and the object's offset. */
	client = NVRTX_DISP_CLIENT;
	nvrtx_disp_ramht_entry(entry, handle, chid, client, display->object_next);
	error = nvrtx_vram_write(gpu, display->instance + (uint64_t)slot * NVRTX_DISP_RAMHT_ENTRY_BYTES, entry, sizeof(entry));
	if (error != 0)
		return error;

	/* Succeeded: the object and its slot are taken. */
	display->ramht_slots[display->ramht_count] = slot;
	display->ramht_count++;
	display->object_next += NVRTX_DISP_CONTEXT_DMA_STEP;
	return 0;
}

/* Hands the methods written so far to a channel: the put moves to the end of the buffer's words. */
static int
scanout_kick(
	struct nvrtx_gpu *gpu,
	struct nvrtx_push *push,
	uint32_t user)
{
	/* A buffer that overflowed would send a cut sequence. */
	if (push->overflow != 0) {
		nvrtx_stage_mark("takeover fail: a push buffer overflowed (%u words)", (unsigned)push->count);
		return E2BIG;
	}

	/* The words are in memory before the put moves; the put is a byte offset. */
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	nvrtx_wr32(gpu, user + SCANOUT_USER_PUT_AT, push->count * 4U);

	/* Succeeded: the channel fetches up to the put. */
	return 0;
}

/* Clears one notifier (status not begun) before the update that writes it. */
static int
scanout_notifier_reset(
	struct nvrtx_gpu *gpu,
	uint32_t offset)
{
	int error;

	/* Clears its four words. */
	error = nvrtx_vram_zero(gpu, gpu->display.sync + offset, SCANOUT_NOTIFIER_BYTES);
	if (error != 0)
		return error;

	/* Succeeded: the notifier reads not begun. */
	return 0;
}

/*
 * Waits until a notifier's status reaches least; on a timeout shows the
 * notifier and the channel's get and put.  what names the wait in the marks;
 * NULL (a frame of the GPU device) marks only a timeout.
 */
static int
scanout_notifier_wait(
	struct nvrtx_gpu *gpu,
	uint32_t offset,
	uint32_t least,
	uint32_t user,
	const char *what)
{
	uint64_t start;
	uint64_t waited;
	uint32_t word;
	uint32_t get;
	uint32_t put;
	int error;

	/* Polls until the status is reached or the time, measured, is spent. */
	start = nvrtx_now_us();
	word = 0U;
	for (;;) {
		error = nvrtx_vram_read32(gpu, gpu->display.sync + offset, &word);
		if (error != 0)
			return error;

		/* The status is the word's top two bits. */
		waited = nvrtx_now_us() - start;
		if ((word >> NVRTX_DISP_NOTIFIER_STATUS_SHIFT) >= least) {
			if (what != NULL)
				nvrtx_stage_mark("takeover %s notified after %u us", what, (unsigned)waited);
			return 0;
		}

		if (waited > SCANOUT_NOTIFIER_TIMEOUT_US)
			break;

		kern_usleep_range(SCANOUT_NOTIFIER_STEP_US, SCANOUT_NOTIFIER_STEP_US * 2U);
	}

	/* The notifier never came: shows where the channel stopped. */
	get = nvrtx_rd32(gpu, user + SCANOUT_USER_GET_AT);
	put = nvrtx_rd32(gpu, user + SCANOUT_USER_PUT_AT);
	if (what == NULL)
		what = "frame";
	nvrtx_stage_mark("takeover fail: %s notifier %08x after 2 s, get %x put %x",
	    what,
	    (unsigned)word,
	    (unsigned)get,
	    (unsigned)put);
	return ETIMEDOUT;
}

/* Marks one step of the takeover; with the monitor test it waits, so the monitor can be watched at it. */
static void
scanout_step(
	const char *what)
{
	bool test;

	/* Only the mark without the test. */
	test = nvrtx_stage_disp_test_wanted();
	if (!test) {
		nvrtx_stage_mark("takeover step %s", what);
		return;
	}

	/* The mark, then the wait. */
	nvrtx_stage_mark("takeover step %s (5 s)", what);
	scanout_hold(SCANOUT_STEP_US);
}

/* Shows the display's error state after a notifier did not come. */
static void
scanout_diagnose(
	struct nvrtx_gpu *gpu)
{
	/* The core channel's exception: its status (method in bits 11:0, reason in 14:12), data and code. */
	nvrtx_stage_mark("takeover core exception %08x data %08x code %08x",
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_EXCEPTION),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_EXCEPTION_DATA),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_EXCEPTION_CODE));

	/* The other exceptions, the supervisor's pending steps and the core's state. */
	nvrtx_stage_mark("takeover other %08x supervisor %08x core state %08x",
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_EXCEPTION_OTHER),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_SUPERVISOR),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_STATE));

	/* The display's error detail, the supervisor's mode switch, and window 0's exception. */
	nvrtx_stage_mark("takeover error %08x supervisor main %08x window exception %08x",
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_ERROR_DISP),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_SUPERVISOR_MAIN),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_WINDOW_EXCEPTION));
}

/*
 * Flips the window to the second surface (a commit of a plane alone) and
 * waits for its notifier.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_disp_atomic_commit_tail).
 */
static int
scanout_flip(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	uint32_t notifier;
	uint32_t user;
	int error;

	display = &gpu->display;
	user = scanout_window_user(display->window);

	/* Clears the window's next notifier, then flips with it, on the window alone. */
	notifier = scanout_next_notifier(gpu);
	error = scanout_notifier_reset(gpu, notifier);
	if (error != 0)
		return error;

	nvrtx_disp_first_window_flip(&display->window_push,
	    display->window,
	    &display->surfaces[1],
	    gpu->identity.chip.profile->window_storage_pitch,
	    notifier,
	    0);
	error = scanout_kick(gpu, &display->window_push, user);
	if (error != 0)
		return error;

	/* Waits until the flip has begun (the window's notifier leaves "not begun"). */
	error = scanout_notifier_wait(gpu, notifier, 1U, user, "window flip");
	if (error == ETIMEDOUT)
		scanout_diagnose_window(gpu);
	if (error != 0)
		return error;

	/* Succeeded: the second surface is on the head. */
	nvrtx_stage_mark("takeover ok: flip, surface B shown");
	return 0;
}

/* Keeps the current picture up for a while, so it can be seen. */
static void
scanout_hold(
	uint32_t microseconds)
{
	uint64_t start;
	uint64_t now;

	/* Waits, measured, in short steps. */
	start = nvrtx_now_us();
	for (;;) {
		now = nvrtx_now_us();
		if (now - start >= microseconds)
			break;

		kern_usleep_range(SCANOUT_SHOW_STEP_US, SCANOUT_SHOW_STEP_US);
	}
}

/*
 * Waits until a channel's get reaches a byte offset of its push buffer (its
 * put): the channel has fetched every word it was given.
 */
static int
scanout_drained(
	struct nvrtx_gpu *gpu,
	uint32_t user,
	uint32_t put)
{
	uint64_t start;
	uint64_t waited;
	uint32_t get;

	/* Polls the get until it stands at the put or the time is spent. */
	start = nvrtx_now_us();
	for (;;) {
		get = nvrtx_rd32(gpu, user + SCANOUT_USER_GET_AT);
		if (get == put)
			break;

		/* The channel did not fetch its words in time: shows where it stopped. */
		waited = nvrtx_now_us() - start;
		if (waited > SCANOUT_DRAIN_US) {
			nvrtx_stage_mark("gpu-device fail: channel at %x stopped, get %x put %x", (unsigned)user, (unsigned)get, (unsigned)put);
			return ETIMEDOUT;
		}

		kern_usleep_range(SCANOUT_DRAIN_STEP_US, SCANOUT_DRAIN_STEP_US * 2U);
	}

	/* Succeeded: the channel has every word. */
	return 0;
}

/*
 * Winds the window's push buffer back to its start when a frame might not
 * fit before its end: a jump to the start where the get stands, and the put
 * moved to the start, so the channel fetches the jump and stops there (the
 * put never covers the jump, or the channel would run the old words again
 * after it).
 */
static int
scanout_window_wind(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_push *push;
	uint32_t user;

	push = &gpu->display.window_push;
	user = scanout_window_user(gpu->display.window);

	/* The frame fits before the end, with a word left for the jump. */
	if (push->count + SCANOUT_FRAME_WORDS_MAX + 1U <= push->capacity)
		return 0;

	/* Jumps back to the start and moves the put there. */
	nvrtx_push_jump(push, 0U);
	if (push->overflow != 0)
		return E2BIG;

	push->count = 0U;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	nvrtx_wr32(gpu, user + SCANOUT_USER_PUT_AT, 0U);

	/* Succeeded: the buffer is empty from its start. */
	return 0;
}

/*
 * Makes room for words more of the core's methods: once the core has
 * fetched everything it was given, the buffer is wound back to its start
 * when the words would not fit before its end (a jump to the start where
 * the get stands, the put moved to the start, and the channel left to take
 * the jump), so nothing unfetched is written over.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_dmac_wind).
 */
static int
scanout_core_room(
	struct nvrtx_gpu *gpu,
	uint32_t words)
{
	struct nvrtx_push *push;
	int error;

	push = &gpu->display.core_push;

	/* The core has fetched up to its put. */
	error = scanout_drained(gpu, SCANOUT_REG_CORE_USER, push->count * 4U);
	if (error != 0)
		return error;

	/* The words fit before the end, with a word left for a later jump. */
	if (push->count + words + 1U <= push->capacity)
		return 0;

	/* Jumps back to the start and moves the put there. */
	nvrtx_push_jump(push, 0U);
	if (push->overflow != 0)
		return E2BIG;

	push->count = 0U;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	nvrtx_wr32(gpu, SCANOUT_REG_CORE_USER + SCANOUT_USER_PUT_AT, 0U);

	/* Waits until the core has taken the jump. */
	error = scanout_drained(gpu, SCANOUT_REG_CORE_USER, 0U);
	if (error != 0)
		return error;

	/* Succeeded: the buffer is empty from its start. */
	return 0;
}

/*
 * Sends the core's update for a cursor change (no interlock), with the
 * core's notifier asked for and not waited for: core_pending is set until
 * nvrtx_scanout_core_settled() sees it finished.
 */
static int
scanout_core_send_cursor(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	int error;

	display = &gpu->display;

	/* Clears the notifier, then sends the update. */
	error = scanout_notifier_reset(gpu, SCANOUT_CORE_NOTIFIER_AT);
	if (error != 0)
		return error;

	nvrtx_disp_core_update_cursor(&display->core_push, SCANOUT_CORE_NOTIFIER_AT);
	error = scanout_kick(gpu, &display->core_push, SCANOUT_REG_CORE_USER);
	if (error != 0)
		return error;

	/* Succeeded: the update is out; its notifier will say when it is done. */
	display->core_pending = 1;
	return 0;
}

/*
 * Writes one register of the head's cursor channel once the channel has
 * room for it (four free entries within 100 ms).
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/curs507a.c
 * (curs507a_space).
 */
static int
scanout_cursor_write(
	struct nvrtx_gpu *gpu,
	uint32_t method,
	uint32_t value)
{
	uint64_t start;
	uint64_t waited;
	uint32_t user;
	uint32_t free_entries;

	/* The head's own page of the cursor channels. */
	user = SCANOUT_REG_CURSOR_USER + gpu->display.out_head * SCANOUT_CURSOR_USER_STRIDE;

	/* Polls the free entries until there are enough or the time is spent. */
	start = nvrtx_now_us();
	for (;;) {
		free_entries = nvrtx_rd32(gpu, user + NVRTX_CURSOR_FREE) & NVRTX_CURSOR_FREE_COUNT_MASK;
		if (free_entries >= SCANOUT_CURSOR_SPACE_LEAST)
			break;

		/* The channel did not make room in time. */
		waited = nvrtx_now_us() - start;
		if (waited > SCANOUT_CURSOR_SPACE_US) {
			nvrtx_stage_mark("gpu-device fail: cursor channel has %u free entries", (unsigned)free_entries);
			return ETIMEDOUT;
		}

		kern_usleep_range(SCANOUT_DRAIN_STEP_US, SCANOUT_DRAIN_STEP_US * 2U);
	}

	/* Writes the register. */
	nvrtx_wr32(gpu, user + method, value);

	/* Succeeded: the channel took the word. */
	return 0;
}

/* Reports where one window channel's put and get are. */
static uint32_t
scanout_window_user(
	uint32_t window)
{
	/* Each window has its own page after the first. */
	return SCANOUT_REG_WINDOW_USER + window * SCANOUT_WINDOW_USER_STRIDE;
}

/* Reports where one window's notifier is in the notifiers' VRAM. */
static uint32_t
scanout_window_notifier(
	uint32_t window)
{
	/* After the core's slot, one slot for each window, the notifier in its second half. */
	return (1U + window) * SCANOUT_WINDOW_SLOT_BYTES + SCANOUT_WINDOW_NOTIFIER_AT;
}

/*
 * Takes the window's notifier for the next flip and moves to the other one
 * (the two 16-byte halves of the window's slot are used in turn).
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/wndw.c
 * (nv50_wndw_ntfy_enable).
 */
static uint32_t
scanout_next_notifier(
	struct nvrtx_gpu *gpu)
{
	uint32_t notifier;

	/* This flip's notifier, then the other for the next. */
	notifier = gpu->display.window_ntfy;
	gpu->display.window_ntfy ^= SCANOUT_NOTIFIER_BYTES;

	/* Succeeded: the notifier's offset in the sync object. */
	return notifier;
}

/* Shows the window channel's state after its notifier did not come: its exception, its status and its window-immediate channel's. */
static void
scanout_diagnose_window(
	struct nvrtx_gpu *gpu)
{
	uint32_t window;

	window = gpu->display.window;

	/* The window's exception (channel 1 + window), its status, its immediate channel's status, and its get and put. */
	nvrtx_stage_mark("takeover window %u exception %08x data %08x code %08x status %08x immediate %08x",
	    (unsigned)window,
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_EXCEPTION + (1U + window) * SCANOUT_EXCEPTION_STRIDE),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_EXCEPTION_DATA + (1U + window) * SCANOUT_EXCEPTION_STRIDE),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_EXCEPTION_CODE + (1U + window) * SCANOUT_EXCEPTION_STRIDE),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_WINDOW_STATUS + window * 4U),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_WIMM_STATUS + window * 4U));
	nvrtx_stage_mark("takeover other %08x supervisor %08x core state %08x error %08x",
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_EXCEPTION_OTHER),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_SUPERVISOR),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_CORE_STATE),
	    (unsigned)nvrtx_rd32(gpu, SCANOUT_REG_ERROR_DISP));
}
