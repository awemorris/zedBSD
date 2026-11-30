/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the Gen9 panel's zero-copy flips and cursor plane
 * (display/xd9-flip.c, xd9-outputs.c, xd-dbuf.c) on the model of the
 * hardware (gen9-fake-hw.c): the check that decides whether a presented
 * frame is scanned out directly or copied (every reason), the display
 * window the panel claims, the cursor's position word and visibility, the
 * cursor registers' values and order, the cursor's watermarks in a plan
 * of the display buffer, and the panel's move to that plan when the
 * cursor plane is first used.
 *
 *   sh plan/bugs/BUG-570/run-gen9-scanout-host-test.sh
 *
 * The register offsets the checks compare against are written out from
 * the Kaby Lake PRM, not taken from the production headers.
 */

#include "host-test.h"
#include "gen9-fake-hw.h"

#include "../../display/xd9-flip.h"
#include "../../display/xd9-outputs.h"
#include "../../display/xd-dbuf.h"
#include "gen9-fake-regs.h"

#include <uapi/errno.h>
#include <uapi/gpu.h>

#include <stdio.h>
#include <string.h>

/*
 * The cursor plane's registers of pipe A (each pipe's 0x1000 after the
 * one before): control, base, position, frame buffer compression control.
 *
 * Values referenced: Intel Kaby Lake PRM Volume 2c, Command Reference:
 * Registers (CUR_CTL, CUR_BASE, CUR_POS, CUR_FBC_CTL).
 */
#define I915_HOST_CURCNTR_A		0x70080U
#define I915_HOST_CURBASE_A		0x70084U
#define I915_HOST_CURPOS_A		0x70088U
#define I915_HOST_CUR_FBC_CTL_A		0x700a0U
#define I915_HOST_PIPE_STRIDE		0x1000U

/*
 * The cursor control of the 64x64 ARGB mode with trickle feed off, and a
 * watermark word's enable.
 *
 * Values referenced: Linux v6.8.12
 * drivers/gpu/drm/i915/display/intel_cursor_regs.h
 * (MCURSOR_MODE_64_ARGB_AX, MCURSOR_TRICKLE_FEED_DISABLE).
 */
#define I915_HOST_CURSOR_64_ARGB	0x4027U
#define I915_HOST_WM_ENABLE		0x80000000U

/* The SV7's panel: 1920x1200 at 7680 bytes a row, a 2080-pixel line at 154 MHz. */
#define I915_HOST_SV7_WIDTH		1920U
#define I915_HOST_SV7_HEIGHT		1200U
#define I915_HOST_SV7_STRIDE		7680U
#define I915_HOST_SV7_HTOTAL		2080U
#define I915_HOST_SV7_PIXEL_KHZ		154000U

/* The highest address the GPU reaches on every supported platform (39 bits). */
#define I915_HOST_MAX_ADDRESS		((((uint64_t)1) << 39) - 1U)

static void i915_host_direct(void);
static void i915_host_direct_frame(struct i915_xd9_flip_frame *frame);
static void i915_host_direct_refused(const struct i915_xd9_flip_frame *frame, const char *reason);
static void i915_host_window(void);
static void i915_host_cursor_position(void);
static void i915_host_cursor_registers(void);
static void i915_host_cursor_plan(void);
static void i915_host_cursor_panel(void);
static void i915_host_cursor_unsafe(void);
static void i915_host_cursor_unsafe_check(const struct i915_xd9_pipe_plan *plans, const char *reason, const char *what);

/* The SV7's memory latencies as its PCODE gives them, with the adjustments (the SV7's log). */
static const uint16_t i915_host_sv7_latencies[8] = { 3U, 19U, 28U, 32U, 63U, 77U, 83U, 99U };

/*
 * Checks the zero-copy flips and the cursor plane of the Gen9 panel.
 */
int
main(void)
{
	int status;

	/* The direct scanout check and the display window. */
	i915_host_direct();
	i915_host_window();

	/* The cursor: its words, its registers, its watermarks and the panel's move. */
	i915_host_cursor_position();
	i915_host_cursor_registers();
	i915_host_cursor_plan();
	i915_host_cursor_panel();
	i915_host_cursor_unsafe();

	/* The tally. */
	status = i915_host_report("gen9_scanout_host_test");
	if (status != 0)
		return status;

	/* Succeeded: the flips and the cursor behave as xd9-flip.c describes. */
	return 0;
}

/* Fills a frame the SV7's plane scans out as it is: the compositor's 1920x1200 B, G, R, A image, shared. */
static void
i915_host_direct_frame(
	struct i915_xd9_flip_frame *frame)
{
	memset(frame, 0, sizeof(*frame));
	frame->width = I915_HOST_SV7_WIDTH;
	frame->height = I915_HOST_SV7_HEIGHT;
	frame->stride = I915_HOST_SV7_STRIDE;
	frame->format = GPU_PIXEL_BGRA8888;
	frame->offset = 0U;
	frame->bytes = (uint64_t)I915_HOST_SV7_STRIDE * I915_HOST_SV7_HEIGHT;
	frame->physical = 0x123400000ULL;
	frame->shared = 1;
	frame->max_address = I915_HOST_MAX_ADDRESS;
}

/* Checks that a frame is copied for the given reason on the SV7's plane. */
static void
i915_host_direct_refused(
	const struct i915_xd9_flip_frame *frame,
	const char *reason)
{
	const char *got;
	unsigned first_page;
	unsigned pages;
	char what[96];
	int same;
	int rgbx;

	/* Checks, and compares the reason. */
	got = drv_i915_xd9_flip_direct_check(frame, I915_HOST_SV7_WIDTH, I915_HOST_SV7_HEIGHT, &first_page, &pages, &rgbx);
	snprintf(what, sizeof(what), "direct refused: %s", reason);
	same = 0;
	if (got != NULL)
		same = strcmp(got, reason) == 0;
	i915_host_check(same && pages == 0U, what);
	if (!same)
		printf("  got %s\n", (got != NULL) ? got : "(scanned out)");
}

/* Checks the frames scanned out directly and every reason a frame is copied. */
static void
i915_host_direct(void)
{
	struct i915_xd9_flip_frame frame;
	const char *reason;
	unsigned first_page;
	unsigned pages;
	int rgbx;

	/* The compositor's frame: the whole of it, 2250 pages from the first, B, G, R, X. */
	i915_host_direct_frame(&frame);
	reason = drv_i915_xd9_flip_direct_check(&frame, I915_HOST_SV7_WIDTH, I915_HOST_SV7_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL && first_page == 0U && pages == 2250U && rgbx == 0, "direct: the sv7 frame is scanned out, 2250 pages");

	/* An R, G, B, A frame, read as R, G, B, X. */
	frame.format = GPU_PIXEL_RGBA8888;
	reason = drv_i915_xd9_flip_direct_check(&frame, I915_HOST_SV7_WIDTH, I915_HOST_SV7_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL && rgbx == 1, "direct: rgba read as rgbx");

	/* The plane's control for each order: the firmware's (the SV7's 0x84000000) with the order bit 20. */
	i915_host_check(drv_i915_xd9_flip_plane_control(0x84000000U, 1) == 0x84100000U, "plane control: rgbx order set");
	i915_host_check(drv_i915_xd9_flip_plane_control(0x84100000U, 0) == 0x84000000U, "plane control: bgrx order clear");
	i915_host_check(drv_i915_xd9_flip_plane_control(0x84002000U, 0) == 0x84002000U, "plane control: the rest kept");

	/* A larger frame with padded rows at a page offset: only the rows and pixels the plane reads. */
	i915_host_direct_frame(&frame);
	frame.width = 2048U;
	frame.height = 1300U;
	frame.stride = 8192U;
	frame.offset = 8192U;
	frame.bytes = 8192U + 8192ULL * 1300U;
	reason = drv_i915_xd9_flip_direct_check(&frame, I915_HOST_SV7_WIDTH, I915_HOST_SV7_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL && first_page == 2U && pages == (8192U * 1199U + 7680U + 4095U) / 4096U, "direct: larger padded frame at a page offset");

	/* The longest row the plane steps. */
	i915_host_direct_frame(&frame);
	frame.stride = 32768U;
	frame.bytes = 32768ULL * I915_HOST_SV7_HEIGHT;
	reason = drv_i915_xd9_flip_direct_check(&frame, I915_HOST_SV7_WIDTH, I915_HOST_SV7_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL, "direct: a 32 KiB row");

	/* Ordinary storage. */
	i915_host_direct_frame(&frame);
	frame.shared = 0;
	i915_host_direct_refused(&frame, "not-shared");

	/* A format that is neither 32-bit byte order. */
	i915_host_direct_frame(&frame);
	frame.format = 0U;
	i915_host_direct_refused(&frame, "format");
	i915_host_direct_frame(&frame);
	frame.format = 99U;
	i915_host_direct_refused(&frame, "format");

	/* A frame narrower or shorter than the plane. */
	i915_host_direct_frame(&frame);
	frame.width = 1919U;
	i915_host_direct_refused(&frame, "extent");
	i915_host_direct_frame(&frame);
	frame.height = 1199U;
	i915_host_direct_refused(&frame, "extent");

	/* Rows shorter than the frame, off the 64-byte unit, or beyond 32 KiB. */
	i915_host_direct_frame(&frame);
	frame.stride = 7616U;
	i915_host_direct_refused(&frame, "stride-short");
	i915_host_direct_frame(&frame);
	frame.stride = 7700U;
	frame.bytes = 7700ULL * I915_HOST_SV7_HEIGHT;
	i915_host_direct_refused(&frame, "stride-align");
	i915_host_direct_frame(&frame);
	frame.width = 8200U;
	frame.stride = 32832U;
	frame.bytes = 32832ULL * I915_HOST_SV7_HEIGHT;
	i915_host_direct_refused(&frame, "stride-max");

	/* A start off a page, in the storage or in memory. */
	i915_host_direct_frame(&frame);
	frame.offset = 64U;
	frame.bytes += 64U;
	i915_host_direct_refused(&frame, "offset");
	i915_host_direct_frame(&frame);
	frame.physical += 64U;
	i915_host_direct_refused(&frame, "address");

	/* Rows the storage does not hold, and an offset past it. */
	i915_host_direct_frame(&frame);
	frame.bytes -= 4U;
	i915_host_direct_refused(&frame, "bounds");
	i915_host_direct_frame(&frame);
	frame.offset = frame.bytes + 4096U;
	i915_host_direct_refused(&frame, "bounds");

	/* Memory the display does not reach. */
	i915_host_direct_frame(&frame);
	frame.physical = I915_HOST_MAX_ADDRESS + 1U - 4096U;
	i915_host_direct_refused(&frame, "address");

	/* A plane without an extent. */
	i915_host_direct_frame(&frame);
	reason = drv_i915_xd9_flip_direct_check(&frame, 0U, I915_HOST_SV7_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason != NULL && strcmp(reason, "extent") == 0, "direct refused: a plane without an extent");
}

/* Checks the display window the panel claims: two buffers, four direct frames and the cursor's two buffers. */
static void
i915_host_window(void)
{
	unsigned pages;

	/* 5312 pages for each pair of 1920x1200 buffers, three pairs, and 832 for the cursor's pair. */
	pages = drv_i915_xd9_flip_panel_window_pages(I915_HOST_SV7_STRIDE * I915_HOST_SV7_HEIGHT);
	i915_host_check(pages == 3U * 5312U + 832U, "window: panel, direct frames and cursor, 16768 pages");
	i915_host_check((pages % 32U) == 0U, "window: in 32-page units");
}

/* Checks the cursor's position word and when a cursor shows on the pipe. */
static void
i915_host_cursor_position(void)
{
	/* Positive coordinates: x in the lower half, y in the upper. */
	i915_host_check(drv_i915_xd9_cursor_position(10, 20) == 0x0014000aU, "cursor position 10,20");

	/* Negative ones: the magnitude with the sign bit of its half. */
	i915_host_check(drv_i915_xd9_cursor_position(-5, 7) == 0x00078005U, "cursor position -5,7");
	i915_host_check(drv_i915_xd9_cursor_position(3, -9) == 0x80090003U, "cursor position 3,-9");
	i915_host_check(drv_i915_xd9_cursor_position(-63, -63) == 0x803f803fU, "cursor position -63,-63");

	/* A cursor shows while one of its pixels is on the pipe. */
	i915_host_check(drv_i915_xd9_cursor_visible(-63, 0, 1920U, 1200U) == 1, "cursor visible: one column left");
	i915_host_check(drv_i915_xd9_cursor_visible(-64, 0, 1920U, 1200U) == 0, "cursor hidden: wholly left");
	i915_host_check(drv_i915_xd9_cursor_visible(0, -64, 1920U, 1200U) == 0, "cursor hidden: wholly above");
	i915_host_check(drv_i915_xd9_cursor_visible(1919, 1199, 1920U, 1200U) == 1, "cursor visible: the last pixel");
	i915_host_check(drv_i915_xd9_cursor_visible(1920, 0, 1920U, 1200U) == 0, "cursor hidden: wholly right");
	i915_host_check(drv_i915_xd9_cursor_visible(0, 1200, 1920U, 1200U) == 0, "cursor hidden: wholly below");
}

/* Checks the cursor registers' values and that the base is written last, on pipes A and B. */
static void
i915_host_cursor_registers(void)
{
	int control;
	int position;
	int base;

	/* Shown on pipe A at 100,50 from a buffer at 0xec0000. */
	i915_gen9_fake_reset();
	drv_i915_xd9_cursor_program(i915_gen9_fake_xd(), 0U, 1, 100, 50, 0x00ec0000U);
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURCNTR_A) == I915_HOST_CURSOR_64_ARGB, "cursor shown: 64x64 ARGB mode");
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURPOS_A) == 0x00320064U, "cursor shown: position");
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURBASE_A) == 0x00ec0000U, "cursor shown: base");
	i915_host_check(i915_gen9_fake_written_at(I915_HOST_CUR_FBC_CTL_A, 0xffffffffU, 0U) >= 0, "cursor shown: compression off");

	/* The base's write, which arms the others, comes after them. */
	control = i915_gen9_fake_written_at(I915_HOST_CURCNTR_A, 0xffffffffU, I915_HOST_CURSOR_64_ARGB);
	position = i915_gen9_fake_written_at(I915_HOST_CURPOS_A, 0xffffffffU, 0x00320064U);
	base = i915_gen9_fake_written_at(I915_HOST_CURBASE_A, 0xffffffffU, 0x00ec0000U);
	i915_host_check(control >= 0 && position > control && base > position, "cursor shown: control, position, then base");

	/* Off: no mode, no base, the base last. */
	drv_i915_xd9_cursor_program(i915_gen9_fake_xd(), 0U, 0, 0, 0, 0U);
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURCNTR_A) == 0U && i915_gen9_fake_get(I915_HOST_CURBASE_A) == 0U, "cursor off: control and base 0");
	control = i915_gen9_fake_written_at(I915_HOST_CURCNTR_A, 0xffffffffU, 0U);
	base = i915_gen9_fake_written_at(I915_HOST_CURBASE_A, 0xffffffffU, 0U);
	i915_host_check(control >= 0 && base > control, "cursor off: base written last");

	/* Pipe B's registers, a negative position. */
	i915_gen9_fake_reset();
	drv_i915_xd9_cursor_program(i915_gen9_fake_xd(), 1U, 1, -10, 1199, 0x00f00000U);
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURCNTR_A + I915_HOST_PIPE_STRIDE) == I915_HOST_CURSOR_64_ARGB, "cursor pipe B: control");
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURPOS_A + I915_HOST_PIPE_STRIDE) == 0x04af800aU, "cursor pipe B: position");
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURBASE_A + I915_HOST_PIPE_STRIDE) == 0x00f00000U, "cursor pipe B: base");
	i915_host_check(i915_gen9_fake_get(I915_HOST_CURCNTR_A) == 0U, "cursor pipe B: pipe A untouched");
}

/* Checks the cursor's watermarks in a plan of the SV7's panel, and the words written with and without the cursor. */
static void
i915_host_cursor_plan(void)
{
	struct i915_xd9_pipe_plan pipes[3];
	const struct i915_xd_wm_level *level;
	uint32_t word;
	unsigned index;
	unsigned size;
	int fits;
	int rising;
	int error;

	/* The SV7's panel alone on pipe A, its cursor used. */
	memset(pipes, 0, sizeof(pipes));
	pipes[0].active = 1;
	pipes[0].hdisplay = I915_HOST_SV7_WIDTH;
	pipes[0].htotal = I915_HOST_SV7_HTOTAL;
	pipes[0].pixel_khz = I915_HOST_SV7_PIXEL_KHZ;
	pipes[0].plane_width = I915_HOST_SV7_WIDTH;
	pipes[0].cursor_on = 1;
	error = drv_i915_xd9_dbuf_plan(drv_i915_xd_platform_display9_class(I915_XD_KIND_KBL, I915_XD_POWER_CLASS_U), i915_host_sv7_latencies, pipes, 3U);
	i915_host_check(error == 0, "cursor plan: the panel fits");
	i915_host_check(pipes[0].plane_ddb.start == 0U && pipes[0].plane_ddb.end == 860U && pipes[0].cursor_ddb.start == 860U && pipes[0].cursor_ddb.end == 892U, "cursor plan: plane 0-859, cursor 860-891");

	/* Level 0 is on; every level on fits the cursor's 32 blocks and holds at least the one below. */
	size = (unsigned)(pipes[0].cursor_ddb.end - pipes[0].cursor_ddb.start);
	fits = 1;
	rising = 1;
	for (index = 0U; index < I915_XD_WM_LEVELS; index++) {
		level = &pipes[0].cursor_wm.level[index];
		if (!level->enable)
			continue;
		if (level->min_ddb > size)
			fits = 0;
		if (index > 0U && pipes[0].cursor_wm.level[index - 1U].enable && level->blocks < pipes[0].cursor_wm.level[index - 1U].blocks)
			rising = 0;
	}
	i915_host_check(pipes[0].cursor_wm.level[0].enable != 0U && pipes[0].cursor_wm.level[0].blocks != 0U, "cursor plan: level 0 on");
	i915_host_check(fits, "cursor plan: every level fits the cursor's part");
	i915_host_check(rising, "cursor plan: the levels rise");
	i915_host_check(pipes[0].cursor_wm.trans.enable == 0U, "cursor plan: no transition watermark");

	/* Written with the cursor used: its levels as planned, its transition off, its part. */
	i915_gen9_fake_reset();
	drv_i915_xd9_wm_write_pipe(i915_gen9_fake_xd(), 0U, &pipes[0]);
	word = i915_gen9_fake_get(I915_SKL_CUR_WM_A_0);
	i915_host_check((word & I915_HOST_WM_ENABLE) != 0U && (word & 0x7ffU) == pipes[0].cursor_wm.level[0].blocks, "cursor plan: level 0 word");
	i915_host_check(i915_gen9_fake_get(I915_SKL_CUR_BUF_CFG_A) == ((891U << 16) | 860U), "cursor plan: cursor part word");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_BUF_CFG_1_A) == (859U << 16), "cursor plan: plane part word");
	i915_host_check(i915_gen9_fake_written_at(0x70168U, 0xffffffffU, 0U) >= 0, "cursor plan: transition word off");

	/* Written without the cursor: every level off, the same part. */
	pipes[0].cursor_on = 0;
	i915_gen9_fake_reset();
	drv_i915_xd9_wm_write_pipe(i915_gen9_fake_xd(), 0U, &pipes[0]);
	i915_host_check(i915_gen9_fake_get(I915_SKL_CUR_WM_A_0) == 0U && i915_gen9_fake_get(I915_SKL_CUR_WM_A_0 + 28U) == 0U, "cursor unused: levels off");
	i915_host_check(i915_gen9_fake_get(I915_SKL_CUR_BUF_CFG_A) == ((891U << 16) | 860U), "cursor unused: cursor part kept");
}

/*
 * Checks the panel's move to the plan when its cursor plane is first
 * used: the firmware gave the plane the whole buffer and the cursor none.
 */
static void
i915_host_cursor_panel(void)
{
	static struct i915_xd9_outputs outputs;
	struct i915_xd9_panel panel;
	unsigned writes;
	int cursor_part;
	int base;
	int error;

	/* The board without sinks, the firmware's parts, and the outputs beside the SV7's panel. */
	i915_gen9_fake_reset();
	i915_gen9_fake.frames_run = 1;
	i915_gen9_fake_set(I915_SKL_PLANE_BUF_CFG_1_A, 891U << 16);
	i915_gen9_fake_set(I915_SKL_CUR_BUF_CFG_A, 0U);
	i915_gen9_fake_set(I915_HOST_CURBASE_A, 0U);
	memset(&panel, 0, sizeof(panel));
	panel.pipe = 0U;
	panel.ddi = I915_SKL_PORT_A;
	panel.dpll = 0U;
	panel.hdisplay = I915_HOST_SV7_WIDTH;
	panel.htotal = I915_HOST_SV7_HTOTAL;
	panel.pixel_khz = I915_HOST_SV7_PIXEL_KHZ;
	drv_i915_xd9_outputs_init(&outputs, i915_gen9_fake_xd(), drv_i915_xd_platform_display9_class(I915_XD_KIND_KBL, I915_XD_POWER_CLASS_U), &panel, 337500U, i915_host_sv7_latencies);

	/* The cursor's first use moves the panel's pipe to the plan. */
	error = drv_i915_xd9_outputs_panel_cursor(&outputs);
	i915_host_check(error == 0 && outputs.panel_cursor == 1, "panel cursor: planned");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_BUF_CFG_1_A) == (859U << 16), "panel cursor: the plane gives 32 blocks up");
	i915_host_check(i915_gen9_fake_get(I915_SKL_CUR_BUF_CFG_A) == ((891U << 16) | 860U), "panel cursor: the cursor's part");
	i915_host_check((i915_gen9_fake_get(I915_SKL_CUR_WM_A_0) & I915_HOST_WM_ENABLE) != 0U, "panel cursor: level 0 on");

	/* The cursor's base is written again after its part, arming it. */
	cursor_part = i915_gen9_fake_written_at(I915_SKL_CUR_BUF_CFG_A, 0xffffffffU, (891U << 16) | 860U);
	base = i915_gen9_fake_written_at(I915_HOST_CURBASE_A, 0xffffffffU, 0U);
	i915_host_check(cursor_part >= 0 && base > cursor_part, "panel cursor: the base arms the part");

	/* A second use writes nothing. */
	writes = i915_gen9_fake.log_count;
	error = drv_i915_xd9_outputs_panel_cursor(&outputs);
	i915_host_check(error == 0 && i915_gen9_fake.log_count == writes, "panel cursor: once");
}

/* Checks that a plan of pipe A is found unsafe for the given reason, or safe (reason NULL). */
static void
i915_host_cursor_unsafe_check(
	const struct i915_xd9_pipe_plan *plans,
	const char *reason,
	const char *what)
{
	const char *got;
	int same;

	/* Checks, and compares the reason. */
	got = drv_i915_xd9_cursor_plan_unsafe(plans, 0U);
	same = 0;
	if (got == NULL && reason == NULL)
		same = 1;
	if (got != NULL && reason != NULL)
		same = strcmp(got, reason) == 0;
	i915_host_check(same, what);
	if (!same)
		printf("  got %s\n", (got != NULL) ? got : "(safe)");
}

/* Checks the plan that is written, and every plan the cursor's first use refuses to write. */
static void
i915_host_cursor_unsafe(void)
{
	struct i915_xd9_pipe_plan good[3];
	struct i915_xd9_pipe_plan plans[3];
	int error;

	/* The SV7's panel planned with its cursor: safe. */
	memset(good, 0, sizeof(good));
	good[0].active = 1;
	good[0].hdisplay = I915_HOST_SV7_WIDTH;
	good[0].htotal = I915_HOST_SV7_HTOTAL;
	good[0].pixel_khz = I915_HOST_SV7_PIXEL_KHZ;
	good[0].plane_width = I915_HOST_SV7_WIDTH;
	good[0].cursor_on = 1;
	error = drv_i915_xd9_dbuf_plan(drv_i915_xd_platform_display9_class(I915_XD_KIND_KBL, I915_XD_POWER_CLASS_U), i915_host_sv7_latencies, good, 3U);
	i915_host_check(error == 0, "unsafe: the sv7 plan fits");
	i915_host_cursor_unsafe_check(good, NULL, "unsafe: the sv7 plan is safe");

	/* A pipe the plan did not reach. */
	memcpy(plans, good, sizeof(plans));
	plans[0].computed = 0;
	i915_host_cursor_unsafe_check(plans, "not-planned", "unsafe: not planned");

	/* A plane or a cursor without a part. */
	memcpy(plans, good, sizeof(plans));
	plans[0].plane_ddb.end = plans[0].plane_ddb.start;
	i915_host_cursor_unsafe_check(plans, "plane-empty", "unsafe: the plane has no part");
	memcpy(plans, good, sizeof(plans));
	plans[0].cursor_ddb.start = plans[0].cursor_ddb.end;
	i915_host_cursor_unsafe_check(plans, "cursor-empty", "unsafe: the cursor has no part");

	/* Parts that overlap, or leave the pipe's share. */
	memcpy(plans, good, sizeof(plans));
	plans[0].plane_ddb.end = (uint16_t)(plans[0].cursor_ddb.start + 1U);
	i915_host_cursor_unsafe_check(plans, "overlap", "unsafe: plane and cursor overlap");
	memcpy(plans, good, sizeof(plans));
	plans[0].cursor_ddb.end = (uint16_t)(plans[0].pipe_ddb.end + 1U);
	i915_host_cursor_unsafe_check(plans, "outside-share", "unsafe: the cursor leaves the share");

	/* Another lit pipe's share that meets the panel's. */
	memcpy(plans, good, sizeof(plans));
	plans[1].active = 1;
	plans[1].pipe_ddb.start = (uint16_t)(plans[0].pipe_ddb.end - 1U);
	plans[1].pipe_ddb.end = (uint16_t)(plans[0].pipe_ddb.end + 10U);
	i915_host_cursor_unsafe_check(plans, "pipe-overlap", "unsafe: another pipe's share overlaps");

	/* Level 0 off for the plane or the cursor. */
	memcpy(plans, good, sizeof(plans));
	plans[0].wm.level[0].enable = 0U;
	i915_host_cursor_unsafe_check(plans, "plane-level-0-off", "unsafe: plane level 0 off");
	memcpy(plans, good, sizeof(plans));
	plans[0].cursor_wm.level[0].enable = 0U;
	i915_host_cursor_unsafe_check(plans, "cursor-level-0-off", "unsafe: cursor level 0 off");
}
