/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the plan of several planes (display/xd-planes.c): one
 * plane planned as the screen's plan plans it, bit for bit (the screen's
 * plan of the 5330's panel at two clocks and several buffer widths and
 * pipe sets, and the allocation itself on made-up watermarks); the 5330's
 * panel with an NV12 picture under the desktop (1:1 in Y tiles, enlarged
 * from linear memory, shrunk in Y tiles) against a table computed apart
 * from this code by following Linux v6.8.12's procedure
 * (plan/ws411/tests/s04/linux-ddb.py: each plane's range and watermark
 * words, the CD clock each part needs); a picture shrunk past what the
 * running CD clock carries refused; the other refusals; the display
 * buffer's bandwidth term; and the writes of a plan on the register model.
 *
 *   sh plan/ws411/tests/s04/run-planes-host-test.sh
 */

#include "host-test.h"
#include "xd-fake-regs.h"

#include "../../display/xd-dbuf.h"
#include "../../display/xd-planes.h"
#include "../../display/xd-platform.h"
#include "../../display/xd-screen.h"
#include "../../display/display-internal.h"
#include "../../intel/display-regs-xd.h"

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The 5330's Alder Lake-P. */
#define I915_HP_ADLP			0x46a6U
#define I915_HP_ADLP_REVID		0x0cU

/* The words of one plane in the table: its range, then levels 0 to 5, the transition, the SAGV level 0 and its transition. */
#define I915_HP_WORDS			9U

/* One expected plane: its range and its watermark words. */
struct i915_hp_expect {
	uint16_t start;
	uint16_t end;
	uint32_t words[I915_HP_WORDS];
};

/*
 * The 5330's panel at 138.7 MHz (2080 x 1111, frame start delay 1, the
 * latencies 3/54/83/102/147/147 us, SAGV block 35 us), the pipe's whole
 * joined buffer 0..4096 with the cursor's 36 blocks: the plans of
 * linux-ddb.py.
 */
static const struct i915_hp_expect i915_hp_desktop[1] = {
	{ 0, 4060, { 0x80004010U, 0x80010041U, 0x80018061U, 0x8001c071U, 0x800280a1U, 0x800280a1U, 0x8000001eU, 0x8000c031U, 0x8000003fU } }
};
static const struct i915_hp_expect i915_hp_ytile_1to1[3] = {
	{ 0, 226, { 0x8001000cU, 0x8001000cU, 0x80018012U, 0x8001c015U, 0x8002801dU, 0x8002801dU, 0x80000025U, 0x8001000cU, 0x80000025U } },
	{ 226, 3654, { 0x80004010U, 0x80010041U, 0x80018061U, 0x8001c071U, 0x800280a1U, 0x800280a1U, 0x8000001eU, 0x8000c031U, 0x8000003fU } },
	{ 3654, 4060, { 0x8001000cU, 0x8001000cU, 0x80018012U, 0x8001c015U, 0x8002801dU, 0x8002801dU, 0x80000025U, 0x8001000cU, 0x80000025U } }
};
static const struct i915_hp_expect i915_hp_linear_x2[3] = {
	{ 0, 87, { 0x80004004U, 0x8001000dU, 0x80018013U, 0x8001c016U, 0x8002801fU, 0x8002801fU, 0x80000012U, 0x8000c00aU, 0x80000018U } },
	{ 87, 3923, { 0x80004010U, 0x80010041U, 0x80018061U, 0x8001c071U, 0x800280a1U, 0x800280a1U, 0x8000001eU, 0x8000c031U, 0x8000003fU } },
	{ 3923, 4060, { 0x80004003U, 0x8001000dU, 0x80018013U, 0x8001c016U, 0x8002801fU, 0x8002801fU, 0x80000011U, 0x8000c00aU, 0x80000018U } }
};
static const struct i915_hp_expect i915_hp_ytile_shrunk[3] = {
	{ 0, 671, { 0x80010011U, 0x80024025U, 0x80034035U, 0x80040041U, 0x8005c05dU, 0x8005c05dU, 0x8000002fU, 0x80018019U, 0x8000002fU } },
	{ 671, 2833, { 0x80004010U, 0x80010041U, 0x80018061U, 0x8001c071U, 0x800280a1U, 0x800280a1U, 0x8000001eU, 0x8000c031U, 0x8000003fU } },
	{ 2833, 4060, { 0x80010011U, 0x80024025U, 0x80034035U, 0x80040041U, 0x8005c05dU, 0x8005c05dU, 0x8000002fU, 0x80018019U, 0x8000002fU } }
};

static const struct i915_xd_platform *i915_hp_platform(void);
static void i915_hp_mode(struct i915_display_mode *mode, int clock_khz, uint16_t vtotal);
static void i915_hp_panel_input(struct i915_xd_plan_input *input, const struct i915_xd_platform *platform, const struct i915_display_mode *mode);
static void i915_hp_input(struct i915_xd_planes_input *input, const struct i915_xd_platform *platform, uint32_t pixel_khz, uint16_t vtotal);
static void i915_hp_surface(struct i915_xd_planes_surface *surface, unsigned plane, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, unsigned cpp, unsigned layout, int chroma);
static void i915_hp_nv12(struct i915_xd_planes_input *input, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, unsigned layout);
static uint32_t i915_hp_word(const struct i915_xd_wm_level *level);
static int i915_hp_matches(const struct i915_xd_planes_plan *plan, const struct i915_hp_expect *expect, unsigned count);
static void i915_hp_test_screen(void);
static void i915_hp_test_allocate(void);
static void i915_hp_test_linux(void);
static void i915_hp_test_refusals(void);
static void i915_hp_test_dbuf(void);
static void i915_hp_test_write(void);
static void i915_hp_test_nv12_words(void);
static void i915_hp_test_scaler(void);
static void i915_hp_test_dpt(void);
static void i915_hp_test_build(void);
static void i915_hp_request(struct i915_xd_planes_request *request, int below, int tiled, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh);
static int i915_hp_arm_index(const struct i915_xd_planes_update *update, unsigned plane);
static int i915_hp_order_holds(const struct i915_xd_ddb *now, const struct i915_xd_planes_update *update, const unsigned *order);

/* Runs the families. */
int
main(void)
{
	int status;

	i915_hp_test_screen();
	i915_hp_test_allocate();
	i915_hp_test_linux();
	i915_hp_test_refusals();
	i915_hp_test_dbuf();
	i915_hp_test_write();
	i915_hp_test_nv12_words();
	i915_hp_test_scaler();
	i915_hp_test_dpt();
	i915_hp_test_build();

	/* Reports the tally. */
	status = i915_host_report("host_xd_planes_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}

/* The 5330's platform description. */
static const struct i915_xd_platform *
i915_hp_platform(void)
{
	struct i915_xd_choice choice;
	int error;

	error = drv_i915_xd_platform_choose(I915_HP_ADLP, I915_HP_ADLP_REVID, 0, 0U, &choice);
	if (error != 0)
		return NULL;
	return choice.platform;
}

/* The 5330's panel's 1920x1080 timings at a clock and a frame length. */
static void
i915_hp_mode(
	struct i915_display_mode *mode,
	int clock_khz,
	uint16_t vtotal)
{
	memset(mode, 0, sizeof(*mode));
	mode->clock_khz = clock_khz;
	mode->hdisplay = 1920U;
	mode->hsync_start = 1968U;
	mode->hsync_end = 2000U;
	mode->htotal = 2080U;
	mode->vdisplay = 1080U;
	mode->vsync_start = 1083U;
	mode->vsync_end = 1088U;
	mode->vtotal = vtotal;
	mode->edid_bpc = 6;
}

/* The screen plan's input of the 5330's panel (as host-xd-screen-test.c has it). */
static void
i915_hp_panel_input(
	struct i915_xd_plan_input *input,
	const struct i915_xd_platform *platform,
	const struct i915_display_mode *mode)
{
	memset(input, 0, sizeof(*input));
	input->kind = I915_XD_SCREEN_PANEL;
	input->mode = mode;
	input->sink.rate_code = 0x0aU;
	input->sink.max_lanes = 4U;
	input->sink.edp_revision = 0x02U;
	input->platform = platform;
	input->ref_khz = 38400U;
	input->run_pipes = 0x1U;
	input->cdclk.ref_khz = 38400U;
	input->cdclk.vco_khz = 537600U;
	input->cdclk.cdclk_khz = 179200U;
	input->cdclk.bypass_khz = 19200U;
	input->cdclk_max_khz = 652800U;
	input->qgv_mbps = 20000U;
	input->cpp = 4U;
	input->wm.levels = 6U;
	input->wm.latency_us[0] = 3U;
	input->wm.latency_us[1] = 54U;
	input->wm.latency_us[2] = 83U;
	input->wm.latency_us[3] = 102U;
	input->wm.latency_us[4] = 147U;
	input->wm.latency_us[5] = 147U;
	input->wm.latency_us[6] = 144U;
	input->wm.latency_us[7] = 144U;
	input->wm.ipc = 1;
	input->wm.sagv_block_us = 35U;
	input->fb_width = 1920U;
	input->fb_height = 1080U;
	input->frame_start_delay = 1U;
}

/* A plan's input of the 5330's panel with no surface yet: the whole joined buffer, 36 cursor blocks. */
static void
i915_hp_input(
	struct i915_xd_planes_input *input,
	const struct i915_xd_platform *platform,
	uint32_t pixel_khz,
	uint16_t vtotal)
{
	memset(input, 0, sizeof(*input));
	input->platform = platform;
	input->wm.levels = 6U;
	input->wm.latency_us[0] = 3U;
	input->wm.latency_us[1] = 54U;
	input->wm.latency_us[2] = 83U;
	input->wm.latency_us[3] = 102U;
	input->wm.latency_us[4] = 147U;
	input->wm.latency_us[5] = 147U;
	input->wm.ipc = 1;
	input->wm.sagv_block_us = 35U;
	input->pixel_khz = pixel_khz;
	input->htotal = 2080U;
	input->vblank_lines = (uint32_t)vtotal - 1080U;
	input->frame_start_delay = 1U;
	input->pipe_ddb.start = 0U;
	input->pipe_ddb.end = 4096U;
	input->cursor_blocks = 36U;
	input->cdclk_khz = 179200U;
	input->qgv_mbps = 14899U;
}

/* Fills one surface. */
static void
i915_hp_surface(
	struct i915_xd_planes_surface *surface,
	unsigned plane,
	uint32_t sw,
	uint32_t sh,
	uint32_t dw,
	uint32_t dh,
	unsigned cpp,
	unsigned layout,
	int chroma)
{
	surface->plane = plane;
	surface->src_width = sw;
	surface->src_height = sh;
	surface->dst_width = dw;
	surface->dst_height = dh;
	surface->cpp = cpp;
	surface->layout = layout;
	surface->chroma = chroma;
}

/* The underlay: the CbCr half on plane 1, the desktop on plane 2, the Y half on plane 4. */
static void
i915_hp_nv12(
	struct i915_xd_planes_input *input,
	uint32_t sw,
	uint32_t sh,
	uint32_t dw,
	uint32_t dh,
	unsigned layout)
{
	input->count = 3U;
	i915_hp_surface(&input->surface[0], 1U, sw, sh, dw, dh, 2U, layout, 1);
	i915_hp_surface(&input->surface[1], 2U, 1920U, 1080U, 1920U, 1080U, 4U, I915_XD_WM_LINEAR, 0);
	i915_hp_surface(&input->surface[2], 4U, sw, sh, dw, dh, 1U, layout, 0);
}

/* A level's register word. */
static uint32_t
i915_hp_word(
	const struct i915_xd_wm_level *level)
{
	uint32_t word;

	word = ((uint32_t)level->lines << 14) | level->blocks;
	if (level->enable)
		word |= 0x80000000U;
	if (level->ignore_lines)
		word |= 0x40000000U;
	return word;
}

/* Tells whether a plan's ranges and words are the table's. */
static int
i915_hp_matches(
	const struct i915_xd_planes_plan *plan,
	const struct i915_hp_expect *expect,
	unsigned count)
{
	const struct i915_xd_plane_wm *wm;
	unsigned index;
	unsigned level;

	if (plan->count != count)
		return 0;
	for (index = 0U; index < count; index++) {
		wm = &plan->wm[index];
		if (plan->ddb[index].start != expect[index].start || plan->ddb[index].end != expect[index].end)
			return 0;
		for (level = 0U; level < 6U; level++) {
			if (i915_hp_word(&wm->level[level]) != expect[index].words[level])
				return 0;
		}
		if (i915_hp_word(&wm->trans) != expect[index].words[6] ||
		    i915_hp_word(&wm->sagv) != expect[index].words[7] ||
		    i915_hp_word(&wm->sagv_trans) != expect[index].words[8])
			return 0;
	}
	return 1;
}

/*
 * X1-X3: one plane is the screen's plan bit for bit: the 5330's panel at
 * the screen test's clock and the machine's, buffers 640 to 3840 wide,
 * pipe A alone and with pipe B.
 */
static void
i915_hp_test_screen(void)
{
	static const uint32_t widths[] = { 640U, 1280U, 1920U, 2560U, 3840U };
	static const int clocks[] = { 140800, 138700 };
	static const uint16_t vtotals[] = { 1128U, 1111U };
	const struct i915_xd_platform *platform;
	struct i915_xd_plan_input screen_input;
	struct i915_xd_planes_input input;
	struct i915_display_mode mode;
	struct i915_xd_plan screen;
	struct i915_xd_planes_plan plan;
	unsigned clock;
	unsigned width;
	unsigned pipes;
	unsigned compared;
	unsigned same;
	unsigned refused;

	platform = i915_hp_platform();
	i915_host_check(platform != NULL, "X1: the 5330's description");
	if (platform == NULL)
		return;

	/* Every clock, width and pipe set. */
	compared = 0U;
	same = 0U;
	for (clock = 0U; clock < 2U; clock++) {
		for (width = 0U; width < sizeof(widths) / sizeof(widths[0]); width++) {
			for (pipes = 1U; pipes <= 3U; pipes += 2U) {
				i915_hp_mode(&mode, clocks[clock], vtotals[clock]);
				i915_hp_panel_input(&screen_input, platform, &mode);
				screen_input.fb_width = widths[width];
				screen_input.run_pipes = (uint8_t)pipes;
				refused = drv_i915_xd_screen_plan(&screen_input, &screen);
				if (refused != I915_XD_PLAN_OK && refused != I915_XD_PLAN_CDCLK && refused != I915_XD_PLAN_QGV)
					continue;

				/* The same pipe and plane through the plan of several planes. */
				i915_hp_input(&input, platform, screen.pixel_khz, vtotals[clock]);
				input.pipe_ddb = screen.pipe_ddb;
				input.cursor_blocks = (uint16_t)(screen.cursor_ddb.end - screen.cursor_ddb.start);
				input.qgv_mbps = 20000U;
				input.count = 1U;
				i915_hp_surface(&input.surface[0], 1U, widths[width], 1080U, widths[width], 1080U, 4U, I915_XD_WM_LINEAR, 0);
				(void)drv_i915_xd_planes_plan(&input, &plan);
				compared++;
				if (memcmp(&plan.wm[0], &screen.wm, sizeof(screen.wm)) == 0 &&
				    plan.ddb[0].start == screen.plane_ddb.start && plan.ddb[0].end == screen.plane_ddb.end &&
				    plan.cursor_ddb.start == screen.cursor_ddb.start && plan.cursor_ddb.end == screen.cursor_ddb.end)
					same++;
			}
		}
	}
	i915_host_check(compared == 20U, "X2: twenty screen plans compared (2 clocks, 5 widths, 2 pipe sets)");
	i915_host_check(same == compared, "X3: one plane: the watermarks, the plane's range and the cursor's are the screen plan's bit for bit");
}

/*
 * X4: the allocation of one plane is drv_i915_xd_wm_allocate()'s on made-up
 * watermarks: ranges, cursor parts, rates and levels that fit and not.
 */
static void
i915_hp_test_allocate(void)
{
	struct i915_xd_wm_pipe pipe;
	struct i915_xd_plane_wm one;
	struct i915_xd_plane_wm many[1];
	struct i915_xd_ddb range;
	struct i915_xd_ddb ddb_one;
	struct i915_xd_ddb cursor_one;
	struct i915_xd_ddb ddb_many[1];
	struct i915_xd_ddb cursor_many;
	uint64_t rate;
	unsigned seed;
	unsigned index;
	unsigned level;
	unsigned found;
	unsigned same;
	int error_one;
	int error_many;

	memset(&pipe, 0, sizeof(pipe));
	pipe.levels = 6U;
	same = 0U;
	seed = 12345U;
	for (index = 0U; index < 200U; index++) {
		/* Made-up levels: rising smallest allocations, some too big. */
		memset(&one, 0, sizeof(one));
		for (level = 0U; level < 6U; level++) {
			seed = seed * 1103515245U + 12345U;
			one.level[level].enable = 1U;
			one.level[level].blocks = (uint16_t)(10U + level * 20U + (seed >> 24) % 40U);
			one.level[level].lines = (uint16_t)(level + 1U);
			one.level[level].min_ddb = (uint16_t)(one.level[level].blocks + 5U + (seed >> 16) % 300U);
			if ((seed & 0x7fU) == 3U)
				one.level[level].min_ddb = I915_XD_WM_TOO_BIG;
		}
		one.trans.enable = 1U;
		one.trans.blocks = 40U;
		one.trans.min_ddb = (uint16_t)(50U + (seed >> 20) % 900U);
		one.sagv = one.level[0];
		one.sagv.min_ddb = (uint16_t)(one.level[0].min_ddb + (seed >> 12) % 700U);
		one.sagv_trans = one.trans;
		many[0] = one;
		range.start = (uint16_t)((index % 3U) * 512U);
		range.end = (uint16_t)(range.start + 100U + (seed >> 8) % 2000U);
		rate = (index % 7U == 0U) ? 0U : 1920U * 1080U * 4U;
		error_one = drv_i915_xd_wm_allocate(&pipe, &range, (uint16_t)(index % 40U), &one, rate, &ddb_one, &cursor_one);
		error_many = drv_i915_xd_planes_allocate(&pipe, &range, (uint16_t)(index % 40U), 1U, many, &rate, ddb_many, &cursor_many, &found);
		if (error_one == error_many && memcmp(&one, &many[0], sizeof(one)) == 0 &&
		    ddb_one.start == ddb_many[0].start && ddb_one.end == ddb_many[0].end &&
		    cursor_one.start == cursor_many.start && cursor_one.end == cursor_many.end)
			same++;
	}
	i915_host_check(same == 200U, "X4: 200 made-up single planes: the allocation is drv_i915_xd_wm_allocate()'s bit for bit");
}

/*
 * X5-X12: the 5330's panel at 138.7 MHz against linux-ddb.py: the desktop
 * alone; an NV12 picture under it 1:1 in Y tiles, enlarged twice from
 * linear memory, shrunk from 1920x1080 in Y tiles; each plane's range and
 * watermark words and the CD clock each part needs; and the shrink to
 * 854x480 refused for the CD clock.
 */
static void
i915_hp_test_linux(void)
{
	const struct i915_xd_platform *platform;
	struct i915_xd_planes_input input;
	struct i915_xd_planes_plan plan;
	unsigned refused;

	platform = i915_hp_platform();
	if (platform == NULL)
		return;

	/* The desktop alone. */
	i915_hp_input(&input, platform, 138700U, 1111U);
	input.count = 1U;
	i915_hp_surface(&input.surface[0], 1U, 1920U, 1080U, 1920U, 1080U, 4U, I915_XD_WM_LINEAR, 0);
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_OK && i915_hp_matches(&plan, i915_hp_desktop, 1U) &&
			plan.cursor_ddb.start == 4060U && plan.cursor_ddb.end == 4096U,
			"X5: the desktop alone: 0..4060 and Linux's words (the machine's PLANE_BUF_CFG 0x0fdb0000, WM0 0x80004010)");
	i915_host_check(plan.min_cdclk_khz == 69350U && plan.plane_min_cdclk_khz == 69350U && plan.dbuf_min_cdclk_khz == 8669U &&
			plan.bw_min_cdclk_khz == 10836U && plan.data_mbps == 555U,
			"X6: the desktop needs 69.35 MHz (planes 69350, buffer 8669, memory 10836 kHz), 555 MB/s");

	/* 1280x720 in Y tiles, 1:1. */
	i915_hp_nv12(&input, 1280U, 720U, 1280U, 720U, I915_XD_WM_Y_TILED);
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_OK && i915_hp_matches(&plan, i915_hp_ytile_1to1, 3U) && plan.level == 5U,
			"X7: 1280x720 Y tiles 1:1: CbCr 0..226, desktop 226..3654, Y 3654..4060, Linux's words (Y tiles: 4 lines)");
	i915_host_check(plan.min_cdclk_khz == 69350U && plan.dbuf_min_cdclk_khz == 17338U && plan.bw_min_cdclk_khz == 18963U && plan.data_mbps == 971U,
			"X8: needs 69.35 MHz (buffer 17338, memory 18963 kHz), 971 MB/s");

	/* 640x360 in linear memory, enlarged twice. */
	i915_hp_nv12(&input, 640U, 360U, 1280U, 720U, I915_XD_WM_LINEAR);
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_OK && i915_hp_matches(&plan, i915_hp_linear_x2, 3U),
			"X9: 640x360 linear enlarged twice: CbCr 0..87, desktop 87..3923, Y 3923..4060, Linux's words");

	/* 1920x1080 in Y tiles shrunk to 1280x720. */
	i915_hp_nv12(&input, 1920U, 1080U, 1280U, 720U, I915_XD_WM_Y_TILED);
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_OK && i915_hp_matches(&plan, i915_hp_ytile_shrunk, 3U),
			"X10: 1920x1080 Y tiles shrunk to 1280x720: CbCr 0..671, desktop 671..2833, Y 2833..4060, Linux's words");
	i915_host_check(plan.min_cdclk_khz == 156038U && plan.plane_min_cdclk_khz == 156038U && plan.dbuf_min_cdclk_khz == 19505U &&
			plan.bw_min_cdclk_khz == 29122U && plan.data_mbps == 1492U,
			"X11: the shrink needs 156.038 MHz (the planes), under the running 179.2 MHz");

	/* Shrunk to 854x480: past the running CD clock. */
	i915_hp_nv12(&input, 1920U, 1080U, 854U, 480U, I915_XD_WM_Y_TILED);
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_CDCLK && plan.min_cdclk_khz == 350811U,
			"X12: 1920x1080 shrunk to 854x480 needs 350.811 MHz: refused (the CD clock is not changed)");
}

/* X13-X17: the other refusals. */
static void
i915_hp_test_refusals(void)
{
	const struct i915_xd_platform *platform;
	struct i915_xd_planes_input input;
	struct i915_xd_planes_plan plan;
	unsigned refused;

	platform = i915_hp_platform();
	if (platform == NULL)
		return;

	/* No surface, a plane past the pipe's, an empty rectangle, an unknown layout. */
	i915_hp_input(&input, platform, 138700U, 1111U);
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_SHAPE, "X13: no surface is refused (shape)");
	i915_hp_nv12(&input, 1280U, 720U, 1280U, 720U, I915_XD_WM_Y_TILED);
	input.surface[2].plane = 6U;
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_SHAPE, "X14: a plane past the fifth is refused");
	i915_hp_nv12(&input, 1280U, 720U, 0U, 720U, I915_XD_WM_Y_TILED);
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_SHAPE, "X15: an empty destination is refused");

	/* Too little bandwidth, too small a buffer. */
	i915_hp_nv12(&input, 1280U, 720U, 1280U, 720U, I915_XD_WM_Y_TILED);
	input.qgv_mbps = 900U;
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_QGV && plan.data_mbps == 971U, "X16: 971 MB/s over a 900 MB/s QGV point is refused");
	input.qgv_mbps = 14899U;
	input.pipe_ddb.end = 80U;
	refused = drv_i915_xd_planes_plan(&input, &plan);
	i915_host_check(refused == I915_XD_PLANES_WM && plan.wm_error == EINVAL, "X17: a share that holds no level 0 of the three is refused");
	i915_host_check(strcmp(drv_i915_xd_planes_refusal_name(I915_XD_PLANES_CDCLK), "cdclk") == 0, "X18: the refusals are named");
}

/* X19-X21: the display buffer's bandwidth term on the 5330's four slices of 1024 blocks. */
static void
i915_hp_test_dbuf(void)
{
	const struct i915_xd_platform *platform;
	struct i915_xd_ddb ddb[3];
	uint32_t rates[3];

	platform = i915_hp_platform();
	if (platform == NULL)
		return;

	/* One plane over the whole buffer: its rate over 64. */
	ddb[0].start = 0U;
	ddb[0].end = 4060U;
	rates[0] = 640000U;
	i915_host_check(drv_i915_xd_planes_dbuf_cdclk(platform, 1U, ddb, rates) == 10000U, "X19: one plane: its data rate over 64");

	/* Two planes on slice 0 share it: twice the faster one. */
	ddb[0].end = 500U;
	ddb[1].start = 500U;
	ddb[1].end = 1000U;
	rates[1] = 128000U;
	i915_host_check(drv_i915_xd_planes_dbuf_cdclk(platform, 2U, ddb, rates) == 20000U, "X20: two planes on one slice: twice the faster over 64");

	/* An empty range counts nowhere. */
	ddb[2].start = 0U;
	ddb[2].end = 0U;
	rates[2] = 9999999U;
	i915_host_check(drv_i915_xd_planes_dbuf_cdclk(platform, 3U, ddb, rates) == 20000U, "X21: a plane without a range counts on no slice");
}

/* X22-X24: a plan's writes on the register model: planes 1, 2 and 4 of pipe A. */
static void
i915_hp_test_write(void)
{
	const struct i915_xd_platform *platform;
	struct i915_xd_planes_input input;
	struct i915_xd_planes_plan plan;
	struct i915_xd_io_hooks hooks;
	struct i915_xd_io io;

	platform = i915_hp_platform();
	if (platform == NULL)
		return;

	/* The plan of the 1:1 Y-tiled underlay, written. */
	i915_hp_input(&input, platform, 138700U, 1111U);
	i915_hp_nv12(&input, 1280U, 720U, 1280U, 720U, I915_XD_WM_Y_TILED);
	(void)drv_i915_xd_planes_plan(&input, &plan);
	i915_xd_fake_reset();
	i915_xd_fake_hooks(&hooks);
	drv_i915_xd_io_init(&io, NULL, NULL);
	drv_i915_xd_io_set_hooks(&io, &hooks);
	drv_i915_xd_planes_write(&io, platform, 0U, &input, &plan);

	i915_host_check(i915_xd_fake_get(0x7027cU) == 0x00e10000U && i915_xd_fake_get(0x7037cU) == 0x0e4500e2U &&
			i915_xd_fake_get(0x7057cU) == 0x0fdb0e46U,
			"X22: PLANE_BUF_CFG of planes 1, 2 and 4: 0..225, 226..3653, 3654..4059");
	i915_host_check(i915_xd_fake_get(0x70240U) == 0x8001000cU && i915_xd_fake_get(0x70340U) == 0x80004010U &&
			i915_xd_fake_get(0x70540U) == 0x8001000cU && i915_xd_fake_get(0x70254U) == 0x8002801dU,
			"X23: PLANE_WM level 0 of planes 1, 2 and 4, level 5 of plane 1");
	i915_host_check(i915_xd_fake_get(0x70268U) == 0x80000025U && i915_xd_fake_get(0x70358U) == 0x8000c031U &&
			i915_xd_fake_get(0x7055cU) == 0x80000025U,
			"X24: the transition, SAGV and SAGV transition words land on their planes");
}

/*
 * N1-N9: the words of an NV12 plane pair against the words the 5330
 * scanned out correctly in S00 (1280x720 at (320,180), BT.709 limited) and
 * Linux v6.8.12's values (skl_universal_plane.c icl_program_input_csc's
 * matrices; the CUS, colour control and control bits of i915_reg.h).
 */
static void
i915_hp_test_nv12_words(void)
{
	const struct i915_xd_platform *platform;
	struct i915_xd_planes_nv12 picture;
	struct i915_xd_planes_nv12_words words;
	int error;

	platform = i915_hp_platform();
	if (platform == NULL)
		return;

	/* The decoder's layout: Y tiles, the CbCr half one row of tiles past 720 rows (736 = 23 * 32). */
	memset(&picture, 0, sizeof(picture));
	picture.uv_plane = 1U;
	picture.y_plane = 4U;
	picture.tiled = 1;
	picture.pitch = 1280U;
	picture.surf = 0xbe400000U;
	picture.uv_offset = 0xe6000U;
	picture.src_width = 1280U;
	picture.src_height = 720U;
	picture.dst_x = 320U;
	picture.dst_y = 180U;
	picture.colorspace = I915_XD_PLANES_BT709;
	error = drv_i915_xd_planes_nv12_words(platform, &picture, &words);
	i915_host_check(error == 0 && words.uv_ctl == 0x81001000U && words.y_ctl == 0x81081000U && words.color_ctl == 0x00102000U &&
			words.cus_ctl == 0x80009000U && words.stride == 0x0000000aU && words.size == 0x02cf04ffU,
			"N1: Y tiles: the controls, colour control, upsampler, stride (10 tiles), size the 5330 scanned out in S00");
	i915_host_check(words.uv_pos == 0x00b40140U && words.y_pos == 0x00b40140U && words.uv_surf == 0xbe4e6000U && words.y_surf == 0xbe400000U &&
			words.uv_offset == 0U && words.y_offset == 0U,
			"N2: Y tiles: both halves at (320,180), the CbCr half's surface at its row of tiles");
	i915_host_check(words.csc[0] == 0x7c987800U && words.csc[1] == 0U && words.csc[2] == 0x9ef87800U && words.csc[3] == 0xac000000U &&
			words.csc[4] == 0x00007800U && words.csc[5] == 0x7ed80000U && words.preoff[0] == 0x1800U && words.preoff[1] == 0U &&
			words.preoff[2] == 0x1800U && words.postoff[0] == 0U,
			"N3: BT.709's input CSC and pre-offsets (Linux's matrix)");

	/* Linear, with its CbCr half on a page: the 5330's S00 linear words. */
	picture.tiled = 0;
	picture.surf = 0xbe100000U;
	picture.uv_offset = 0x100000U;
	error = drv_i915_xd_planes_nv12_words(platform, &picture, &words);
	i915_host_check(error == 0 && words.uv_ctl == 0x81000000U && words.y_ctl == 0x81080000U && words.stride == 0x14U &&
			words.uv_surf == 0xbe200000U && words.uv_offset == 0U,
			"N4: linear: no tiling bits, 20 units of 64 bytes, the CbCr surface on its 256 KiB");

	/* Linear with the CbCr half right after 360 rows of 640: its 256 KiB, then 360 rows. */
	picture.pitch = 640U;
	picture.src_width = 640U;
	picture.src_height = 360U;
	picture.uv_offset = 640U * 360U;
	picture.scaled = 1;
	error = drv_i915_xd_planes_nv12_words(platform, &picture, &words);
	i915_host_check(error == 0 && words.uv_surf == 0xbe100000U && words.uv_offset == 0x01680000U && words.uv_pos == 0U && words.y_pos == 0x00b40140U,
			"N5: a linear CbCr half off 256 KiB: its 256 KiB, then the rest in rows and CbCr pairs; under a scaler the CbCr plane at the origin");
	picture.uv_offset = 640U * 360U + 640U + 128U;
	error = drv_i915_xd_planes_nv12_words(platform, &picture, &words);
	i915_host_check(error == 0 && words.uv_surf == 0xbe100000U && words.uv_offset == 0x01690040U,
			"N5b: and one row and 64 CbCr pairs further");
	picture.uv_offset = 640U * 360U;

	/* The other colour spaces, full range, the Y half on plane 5. */
	picture.colorspace = I915_XD_PLANES_BT601;
	picture.full_range = 1;
	picture.y_plane = 5U;
	error = drv_i915_xd_planes_nv12_words(platform, &picture, &words);
	i915_host_check(error == 0 && words.csc[0] == 0x7af87800U && words.csc[3] == 0x9ac00000U && words.color_ctl == 0x10102000U &&
			words.cus_ctl == 0xc0009000U,
			"N6: BT.601's matrix, full range (range correction off), the upsampler naming plane 5");
	picture.colorspace = I915_XD_PLANES_BT2020;
	error = drv_i915_xd_planes_nv12_words(platform, &picture, &words);
	i915_host_check(error == 0 && words.csc[2] == 0x89287800U && words.csc[5] == 0x7f100000U, "N7: BT.2020's matrix");

	/* Refusals. */
	picture.y_plane = 3U;
	i915_host_check(drv_i915_xd_planes_nv12_words(platform, &picture, &words) == EINVAL, "N8: a Y half on plane 3 is refused");
	picture.y_plane = 4U;
	picture.uv_plane = 4U;
	error = drv_i915_xd_planes_nv12_words(platform, &picture, &words);
	picture.uv_plane = 1U;
	picture.tiled = 1;
	picture.pitch = 1280U;
	picture.uv_offset = 1280U * 16U;
	i915_host_check(error == EINVAL && drv_i915_xd_planes_nv12_words(platform, &picture, &words) == EINVAL,
			"N9: a CbCr half on an SDR plane, and a Y-tiled CbCr half off a row of tiles, are refused");
	picture.uv_offset = 0xe6000U;
	picture.pitch = 1344U;
	i915_host_check(drv_i915_xd_planes_nv12_words(platform, &picture, &words) == EINVAL, "N10: a Y-tiled pitch not of 128 bytes is refused");
	picture.pitch = 1280U;
	picture.src_width = 1279U;
	i915_host_check(drv_i915_xd_planes_nv12_words(platform, &picture, &words) == EINVAL, "N11: an odd source is refused");
}

/*
 * S1-S5: the scaler's words against the 5330's S00 values (640x360 to
 * 1280x720 at (320,180)) and Linux's phase (skl_scaler_calc_phase).
 */
static void
i915_hp_test_scaler(void)
{
	struct i915_xd_planes_scaler scaler;
	int error;

	error = drv_i915_xd_planes_scaler_words(1U, 640U, 360U, 320U, 180U, 1280U, 720U, &scaler);
	i915_host_check(error == 0 && scaler.ctrl == 0x82000000U && scaler.win_pos == 0x014000b4U && scaler.win_sz == 0x050002d0U &&
			scaler.hphase == 0x3000U && scaler.vphase == 0x3000U,
			"S1: twice up, bound to plane 1: the 5330's S00 words (phases 0x3000)");
	error = drv_i915_xd_planes_scaler_words(1U, 1920U, 1080U, 320U, 180U, 1280U, 720U, &scaler);
	i915_host_check(error == 0 && scaler.hphase == 0x1001U && scaler.vphase == 0x1001U, "S2: 1.5 down: phase 0.25 with the trip bit");
	error = drv_i915_xd_planes_scaler_words(2U, 1920U, 1080U, 0U, 0U, 1920U, 1080U, &scaler);
	i915_host_check(error == 0 && scaler.ctrl == 0x84000000U && scaler.hphase == 0x0001U, "S3: 1:1 on plane 2: binding 2, phase 0 tripped");
	i915_host_check(drv_i915_xd_planes_scaler_phase(2U, 0x10000U, 1) == 0x0001U && drv_i915_xd_planes_scaler_phase(2U, 0x10000U, 0) == 0x3000U,
			"S4: a subsampled component's co-sited and centred phases at 1:1");
	i915_host_check(drv_i915_xd_planes_scaler_words(6U, 1U, 1U, 0U, 0U, 1U, 1U, &scaler) == EINVAL &&
			drv_i915_xd_planes_scaler_words(1U, 0U, 1U, 0U, 0U, 1U, 1U, &scaler) == EINVAL,
			"S5: a plane past the fifth and an empty rectangle are refused");
}

/* D1: the DPT switch: bit 30 set, the rest kept, the old value reported. */
static void
i915_hp_test_dpt(void)
{
	struct i915_xd_io_hooks hooks;
	struct i915_xd_io io;
	uint32_t old;

	i915_xd_fake_reset();
	i915_xd_fake_hooks(&hooks);
	drv_i915_xd_io_init(&io, NULL, NULL);
	drv_i915_xd_io_set_hooks(&io, &hooks);
	i915_xd_fake_set(0x42084U, 0x00000012U);
	old = drv_i915_xd_planes_dpt_off(&io);
	i915_host_check(old == 0x12U && i915_xd_fake_get(0x42084U) == 0x40000012U, "D1: CHICKEN_MISC_2 gets bit 30, keeping the rest");
}

/* A picture request: 4:2:0 at (320,180) of the pipe, BT.709 limited. */
static void
i915_hp_request(
	struct i915_xd_planes_request *request,
	int below,
	int tiled,
	uint32_t sw,
	uint32_t sh,
	uint32_t dw,
	uint32_t dh)
{
	memset(request, 0, sizeof(*request));
	request->shown = 1;
	request->below = below;
	request->tiled = tiled;
	request->pitch = tiled ? ((sw + 127U) / 128U) * 128U : ((sw + 63U) / 64U) * 64U;
	request->surf = 0xbe400000U;
	request->uv_offset = request->pitch * ((sh + 31U) / 32U) * 32U;
	request->src_width = sw;
	request->src_height = sh;
	request->dst_x = 320U;
	request->dst_y = 180U;
	request->dst_width = dw;
	request->dst_height = dh;
	request->colorspace = I915_XD_PLANES_BT709;
}

/* The index of a plane's arm in an update, or -1. */
static int
i915_hp_arm_index(
	const struct i915_xd_planes_update *update,
	unsigned plane)
{
	unsigned index;

	for (index = 0U; index < update->arm_count; index++) {
		if (update->arm[index].plane == plane)
			return (int)index;
	}
	return -1;
}

/*
 * Replays an order of arms from the ranges now: each arm's new range must
 * overlap no range another plane has at its turn.
 */
static int
i915_hp_order_holds(
	const struct i915_xd_ddb *now,
	const struct i915_xd_planes_update *update,
	const unsigned *order)
{
	struct i915_xd_ddb ranges[I915_XD_PLANES_PIPE_PLANES + 1U];
	const struct i915_xd_planes_arm *arm;
	unsigned index;
	unsigned other;

	memcpy(ranges, now, sizeof(ranges));
	for (index = 0U; index < update->arm_count; index++) {
		arm = &update->arm[order[index]];
		for (other = 1U; other <= I915_XD_PLANES_PIPE_PLANES; other++) {
			if (other == arm->plane || arm->ddb.end <= arm->ddb.start || ranges[other].end <= ranges[other].start)
				continue;
			if (arm->ddb.start < ranges[other].end && ranges[other].start < arm->ddb.end)
				return 0;
		}
		ranges[arm->plane] = arm->ddb;
	}
	return 1;
}

/*
 * B1-B10: the updates of the overlay's arrangements on the 5330's panel
 * (the plan of S04 for each picture): none to under (the desktop to plane
 * 2 premultiplied on its planned range, the picture's halves armed on
 * planes 1 and 4, the arms in an order no range overlaps), under to over
 * scaled (scaler 0 attached for plane 2, nothing detached), over to under
 * scaled (the other scaler attached for plane 1, the first let go after
 * the planes), under to none (planes 2 and 4 off before the desktop takes
 * plane 1's whole range back, the scaler let go), a shrink past the
 * running CD clock refused with nothing made, crossing ranges forced.
 */
static void
i915_hp_test_build(void)
{
	const struct i915_xd_platform *platform;
	struct i915_xd_planes_input input;
	struct i915_xd_planes_request request;
	struct i915_xd_planes_state now;
	struct i915_xd_planes_state next;
	struct i915_xd_planes_update update;
	struct i915_xd_planes_plan plan;
	struct i915_xd_ddb screen;
	struct i915_xd_ddb ranges[I915_XD_PLANES_PIPE_PLANES + 1U];
	struct i915_xd_planes_arm crossing[2];
	unsigned order[I915_XD_PLANES_PIPE_PLANES];
	unsigned refused;
	unsigned forced;
	int uv;
	int y;
	int desktop;

	platform = i915_hp_platform();
	if (platform == NULL)
		return;
	i915_hp_input(&input, platform, 138700U, 1111U);
	screen.start = 0U;
	screen.end = 4060U;

	/* None (a newly lit pipe) to a 1280x720 Y-tiled picture under the desktop, 1:1. */
	memset(&now, 0, sizeof(now));
	i915_hp_request(&request, 1, 1, 1280U, 720U, 1280U, 720U);
	refused = drv_i915_xd_planes_build(&input, &screen, 0U, 1920U, 1080U, &now, &request, &update, &next, &plan);
	uv = i915_hp_arm_index(&update, 1U);
	y = i915_hp_arm_index(&update, 4U);
	desktop = i915_hp_arm_index(&update, 2U);
	i915_host_check(refused == I915_XD_PLANES_OK && next.arrangement == I915_XD_PLANES_UNDER && next.uv_plane == 1U && next.y_plane == 4U &&
			next.desktop_plane == 2U && !next.scaled && update.desktop_plane == 2U && update.premultiplied && update.planned && update.tiled &&
			update.desktop_ddb.start == 226U && update.desktop_ddb.end == 3654U,
			"B1: none to under: the desktop to plane 2, premultiplied, on its planned range 226..3654; Y tiles");
	i915_host_check(update.arm_count == 3U && uv >= 0 && y >= 0 && desktop >= 0 && update.arm[desktop].desktop &&
			update.arm[uv].ctl == 0x81001000U && update.arm[y].ctl == 0x81081000U && update.arm[y].surf == 0xbe400000U &&
			update.arm[uv].ddb.end == 226U && update.arm[y].ddb.start == 3654U && update.attach_count == 0U && update.detach_count == 0U &&
			update.wm_count == 2U,
			"B2: the CbCr half on plane 1 and the Y half on plane 4 with their ranges and words; no scaler; plane 1 is not turned off");

	/* Their order from plane 1's whole range now. */
	memset(ranges, 0, sizeof(ranges));
	ranges[1] = screen;
	forced = drv_i915_xd_planes_arm_order(ranges, update.arm, update.arm_count, order);
	i915_host_check(forced == 0U && order[0] == (unsigned)uv && i915_hp_order_holds(ranges, &update, order),
			"B3: plane 1 shrinks first, then no arm's range meets another's");

	/* Under to over, 640x360 linear enlarged twice: scaler 0 for plane 2. */
	now = next;
	ranges[1] = update.arm[uv].ddb;
	ranges[2] = update.desktop_ddb;
	ranges[4] = update.arm[y].ddb;
	i915_hp_request(&request, 0, 0, 640U, 360U, 1280U, 720U);
	refused = drv_i915_xd_planes_build(&input, &screen, 0U, 1920U, 1080U, &now, &request, &update, &next, &plan);
	forced = drv_i915_xd_planes_arm_order(ranges, update.arm, update.arm_count, order);
	i915_host_check(refused == I915_XD_PLANES_OK && next.arrangement == I915_XD_PLANES_OVER && next.uv_plane == 2U && next.desktop_plane == 1U &&
			next.scaled && next.scaler == 0U && !update.premultiplied && update.desktop_plane == 1U && update.arm_count == 3U &&
			update.attach_count == 3U && update.attach[0].offset == 0x68180U && update.attach[0].value == 0x84000000U &&
			update.attach[2].offset == 0x68174U && update.detach_count == 0U && forced == 0U && i915_hp_order_holds(ranges, &update, order),
			"B4: under to over scaled: desktop on plane 1 opaque, scaler 0 bound to plane 2 before the arms, nothing let go, no range met");

	/* Over to under, still scaled: the CbCr plane moves, so scaler 1 is attached and scaler 0 let go. */
	now = next;
	ranges[1] = update.desktop_ddb;
	ranges[2] = update.arm[i915_hp_arm_index(&update, 2U)].ddb;
	ranges[4] = update.arm[i915_hp_arm_index(&update, 4U)].ddb;
	i915_hp_request(&request, 1, 0, 640U, 360U, 1280U, 720U);
	refused = drv_i915_xd_planes_build(&input, &screen, 0U, 1920U, 1080U, &now, &request, &update, &next, &plan);
	forced = drv_i915_xd_planes_arm_order(ranges, update.arm, update.arm_count, order);
	i915_host_check(refused == I915_XD_PLANES_OK && next.arrangement == I915_XD_PLANES_UNDER && next.scaled && next.scaler == 1U &&
			update.attach_count == 3U && update.attach[0].offset == 0x68280U && update.attach[0].value == 0x82000000U &&
			update.detach_count == 3U && update.detach[0].offset == 0x68180U && update.detach[0].value == 0U &&
			update.detach[2].offset == 0x68174U && forced == 0U && i915_hp_order_holds(ranges, &update, order),
			"B5: over to under scaled: the other scaler (1) bound to plane 1 first, scaler 0 let go after the planes");
	i915_host_check(update.noarm_count != 0U && update.noarm[update.noarm_count - 2U].offset == 0x68288U &&
			update.noarm[update.noarm_count - 1U].offset == 0x68294U,
			"B6: the new scaler's phases go with the words that do not arm");

	/* Under to none: planes 2 and 4 off, the desktop back on plane 1's whole range after them, the scaler let go. */
	now = next;
	ranges[1] = update.arm[i915_hp_arm_index(&update, 1U)].ddb;
	ranges[2] = update.desktop_ddb;
	ranges[4] = update.arm[i915_hp_arm_index(&update, 4U)].ddb;
	refused = drv_i915_xd_planes_build(&input, &screen, 0U, 1920U, 1080U, &now, NULL, &update, &next, &plan);
	forced = drv_i915_xd_planes_arm_order(ranges, update.arm, update.arm_count, order);
	desktop = i915_hp_arm_index(&update, 1U);
	i915_host_check(refused == I915_XD_PLANES_OK && next.arrangement == I915_XD_PLANES_NONE && next.desktop_plane == 1U && !next.scaled &&
			update.desktop_plane == 1U && !update.premultiplied && !update.planned && update.arm_count == 3U && desktop >= 0 &&
			update.arm[desktop].desktop && update.arm[desktop].ddb.end == 4060U &&
			update.arm[i915_hp_arm_index(&update, 2U)].ctl == 0U && update.arm[i915_hp_arm_index(&update, 4U)].surf == 0U &&
			update.wm_count == 2U && update.wm[0].ddb.end == 0U && update.detach_count == 3U && update.detach[0].offset == 0x68280U,
			"B7: under to none: the desktop on plane 1 on the screen's range, planes 2 and 4 off with no range, scaler 1 let go");
	i915_host_check(forced == 0U && order[2] == (unsigned)desktop && i915_hp_order_holds(ranges, &update, order) &&
			update.noarm_count == 1U && update.noarm[0].offset == 0x702c8U && update.noarm[0].value == 0U,
			"B8: the planes turned off go first, the desktop's whole range last; plane 2's upsampler off");

	/* A 1080p picture shrunk to 854x480 needs more CD clock than runs: refused, nothing made. */
	memset(&now, 0, sizeof(now));
	i915_hp_request(&request, 1, 1, 1920U, 1080U, 854U, 480U);
	refused = drv_i915_xd_planes_build(&input, &screen, 0U, 1920U, 1080U, &now, &request, &update, &next, &plan);
	i915_host_check(refused == I915_XD_PLANES_CDCLK && update.arm_count == 0U && update.noarm_count == 0U && update.wm_count == 0U,
			"B9: a shrink past the running CD clock is refused before anything is made");

	/* Two ranges that each take the other's: they go as they come, counted. */
	memset(ranges, 0, sizeof(ranges));
	ranges[1].start = 0U;
	ranges[1].end = 100U;
	ranges[2].start = 100U;
	ranges[2].end = 200U;
	memset(crossing, 0, sizeof(crossing));
	crossing[0].plane = 1U;
	crossing[0].ddb.start = 100U;
	crossing[0].ddb.end = 200U;
	crossing[1].plane = 2U;
	crossing[1].ddb.start = 0U;
	crossing[1].ddb.end = 100U;
	forced = drv_i915_xd_planes_arm_order(ranges, crossing, 2U, order);
	i915_host_check(forced == 2U && order[0] == 0U && order[1] == 1U, "B10: crossing ranges go in their own order, counted");
}
