/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cursor plane of the native display's pipe (see cursor.h).
 *
 * The start reads the first plane's and the cursor's parts of the display
 * buffer.  A cursor without a part gets one at the end of the first
 * plane's: as many blocks as the deepest level of a 256-pixel linear
 * cursor needs, at least 32 with one pipe lit.  The first plane's levels
 * the smaller part cannot hold are turned off and its new range written;
 * a write of its surface (the same one) arms them, and the cursor's words
 * follow two refreshes later, so the two parts never overlap on the
 * screen.  The cursor's levels are those of the 64-pixel cursor it shows,
 * each turned off when its part cannot hold it.
 *
 * An image is composed in the plane's order (red and blue swapped for an
 * RGBA image, transparent outside the image) and copied into the buffer
 * the base does not name, unless it is the image already there; its lines
 * are written back, since the display does not snoop the CPU's caches.  A
 * move writes the control, the position and the base, whose write arms
 * them for the next vertical blank; a cursor wholly off the pipe is
 * turned off instead.  While the base armed last has not latched (the
 * plane's live base is another) a new image would overwrite the buffer
 * still read, so it is refused with EBUSY for that moment.
 */

#include "cursor.h"
#include "de-regs.h"
#include "native.h"
#include "power-well.h"
#include "../session.h"
#include <kern/kcrt.h>

#include <kern/klog.h>
#include <kern/sched.h>
#include <kern/clock.h>

#include <uapi/errno.h>
#include <stddef.h>

/*
 * The block the watermarks count in, the most lines a level holds, the
 * memory read latency added when the firmware reports level 0 as 0, the
 * fewest blocks a lone pipe's cursor gets and the width its part is sized
 * for, and the transition's fewest blocks and configurable amount.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_wm_params(),
 * skl_wm_max_lines(), mtl_read_wm_latency(), skl_cursor_allocation(),
 * skl_compute_transition_wm()).
 */
#define XE_WM_BLOCK_BYTES		512U
#define XE_WM_MAX_LINES			255U
#define XE_WM_READ_LATENCY_US		6U
#define XE_WM_CURSOR_MIN_BLOCKS		32U
#define XE_WM_CURSOR_ALLOCATION_WIDTH	256U
#define XE_WM_TRANS_MIN			4U
#define XE_WM_TRANS_AMOUNT		10U

/* A level no part of the display buffer can hold. */
#define XE_WM_TOO_BIG			0xffffU

/* A 16.16 fixed point value of 1. */
#define XE_WM_FIXED_ONE			0x10000ULL

/* How long the start waits for the first plane's new range to be armed, and how many refreshes. */
#define XE_CURSOR_ARM_MS		100U
#define XE_CURSOR_ARM_FRAMES		2U

/* The GGTT alignment of a cursor buffer. */
#define XE_CURSOR_ALIGNMENT		4096U

static uint64_t xe_wm_div_up(uint64_t numerator, uint64_t denominator);
static void xe_cursor_program(struct xe_cursor *cursor, int show);
static void xe_cursor_wait_frames(struct xe_cursor *cursor);
static void xe_cursor_apply(struct xe_cursor *cursor, const struct xe_cursor_plan *plan);
static uint32_t xe_cursor_buffer_word(uint32_t start, uint32_t end);

/*
 * Makes a pipe's cursor plane ready.
 */
int
drv_xe_cursor_init(
	struct xe_cursor *cursor,
	struct xe_device *device,
	struct xe_de *de,
	uint32_t at,
	uint32_t pipe_width,
	uint32_t pipe_height,
	uint32_t refresh_millihz,
	uint32_t horizontal,
	uint32_t vertical)
{
	struct xe_cursor_plan plan;
	struct xe_wm_pipe pipe;
	uint32_t plane_buffer;
	uint32_t cursor_buffer;
	unsigned pat_index;
	unsigned index;
	int error;

	/* Nothing is made yet. */
	kern_memset(cursor, 0, sizeof(*cursor));
	cursor->device = device;
	cursor->de = de;
	cursor->at = at;
	cursor->pipe_width = pipe_width;
	cursor->pipe_height = pipe_height;

	/* What the watermarks are computed from: the latencies, the SAGV block time, the line total and the pixel rate. */
	kern_memset(&pipe, 0, sizeof(pipe));
	drv_xe_wm_latency(drv_xe_de_read(de, XE_DE_LATENCY_LP0_LP1),
			  drv_xe_de_read(de, XE_DE_LATENCY_LP2_LP3),
			  drv_xe_de_read(de, XE_DE_LATENCY_LP4_LP5),
			  pipe.latency_us);
	pipe.sagv_block_us = drv_xe_de_read(de, XE_DE_LATENCY_SAGV) & XE_DE_LATENCY_MASK;
	pipe.htotal = (horizontal >> 16) + 1U;
	pipe.pixel_rate_khz = drv_xe_wm_pixel_rate(refresh_millihz, pipe.htotal, (vertical >> 16) + 1U);

	/* The plan from the parts the firmware left. */
	plane_buffer = drv_xe_de_read(de, XE_DE_PLANE_BUFFER + at);
	cursor_buffer = drv_xe_de_read(de, XE_DE_CURSOR_BUFFER + at);
	error = drv_xe_cursor_plan(&pipe, plane_buffer, cursor_buffer, &plan);
	if (error != 0) {
		kern_logf("xe: display: no part of the display buffer for the cursor (plane 0x%08x, cursor 0x%08x); no cursor plane\n",
		    (unsigned)plane_buffer,
		    (unsigned)cursor_buffer);
		return error;
	}

	/* The two buffers, written back cleared, bound with the uncached attribute the display reads through. */
	pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_kernel_uncached;
	for (index = 0U; index < 2U; index++) {
		/* Makes one buffer. */
		error = drv_xe_object_create(device, XE_CURSOR_BYTES, &cursor->buffers[index]);
		if (error == 0) {
			drv_xe_cpu_flush(cursor->buffers[index].buffer.address, (size_t)cursor->buffers[index].bytes);
			error = drv_xe_object_bind_aligned(device, &cursor->buffers[index], pat_index, XE_CURSOR_ALIGNMENT);
		}
		if (error != 0) {
			drv_xe_object_destroy(device, &cursor->buffers[0]);
			drv_xe_object_destroy(device, &cursor->buffers[1]);
			kern_logf("xe: display: the cursor's buffers could not be made: %d; no cursor plane\n", error);
			return error;
		}
	}

	/* The parts and the watermarks, the cursor off. */
	xe_cursor_apply(cursor, &plan);
	cursor->made = 1;
	cursor->front = 0U;

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: cursor plane ready: blocks %u-%u (plane %u-%u%s), %u MHz pixel rate, levels 0x%x\n",
			(unsigned)plan.cursor_start,
			(unsigned)plan.cursor_end,
			(unsigned)plan.plane_start,
			(unsigned)plan.plane_end,
			plan.plane_changed ? ", moved" : "",
			(unsigned)(pipe.pixel_rate_khz / 1000U),
			(unsigned)((plan.level[0].enable ? 1U : 0U) |
				   (plan.level[1].enable ? 2U : 0U) |
				   (plan.level[2].enable ? 4U : 0U) |
				   (plan.level[3].enable ? 8U : 0U) |
				   (plan.level[4].enable ? 16U : 0U) |
				   (plan.level[5].enable ? 32U : 0U)));

	/* Succeeded: the cursor can be shown. */
	return 0;
}

/*
 * Takes a new image into the buffer the base does not name.
 */
int
drv_xe_cursor_set(
	struct xe_cursor *cursor,
	const uint8_t *rows,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	int rgba)
{
	uint32_t live;
	uint32_t *back;
	unsigned spare;
	int held;
	int same;

	/* A held cursor is not read: its plane is off or its power is gone. */
	held = drv_xe_display_held(cursor->device, XE_HOLD_CURSOR);

	/* The base armed last must have latched, so the other buffer is no longer read. */
	if (!held) {
		live = drv_xe_de_read(cursor->de, XE_DE_CURSOR_LIVE + cursor->at) & XE_DE_PLANE_SURFACE_MASK;
		if (cursor->armed_base != 0U && live != cursor->armed_base)
			return EBUSY;
	}

	/* The image in the plane's order. */
	drv_xe_cursor_compose(cursor->image, rows, width, height, stride, rgba);
	cursor->has_image = 1;
	if (held)
		cursor->held_changed = 1U;

	/* The image shown already needs no copy. */
	same = kern_memcmp(cursor->buffers[cursor->front].buffer.address, cursor->image, XE_CURSOR_BYTES);
	if (same == 0)
		return 0;

	/* Into the spare buffer, written back for the display. */
	spare = cursor->front ^ 1U;
	back = cursor->buffers[spare].buffer.address;
	kern_memcpy(back, cursor->image, XE_CURSOR_BYTES);
	drv_xe_cpu_flush(back, XE_CURSOR_BYTES);
	cursor->front = spare;

	/* A shown cursor shows the new image from the next vertical blank; a held one is written when it is restored. */
	if (cursor->shown && !held)
		xe_cursor_program(cursor, 1);

	/* Succeeded: the image is the cursor's. */
	return 0;
}

/*
 * Shows the image at (x, y).
 */
int
drv_xe_cursor_move(
	struct xe_cursor *cursor,
	int32_t x,
	int32_t y)
{
	int visible;

	/* A move needs an image. */
	if (!cursor->has_image)
		return EINVAL;

	/* The place, shown when a part of the cursor is on the pipe. */
	cursor->x = x;
	cursor->y = y;
	cursor->shown = 1;

	/* A held cursor only records the place; it is written when the cursor is restored. */
	if (drv_xe_display_held(cursor->device, XE_HOLD_CURSOR)) {
		cursor->held_changed = 1U;
		return 0;
	}
	visible = drv_xe_cursor_visible(x, y, cursor->pipe_width, cursor->pipe_height);
	xe_cursor_program(cursor, visible);

	/* Succeeded: the move takes effect at the next vertical blank. */
	return 0;
}

/*
 * Hides the cursor.
 */
void
drv_xe_cursor_hide(
	struct xe_cursor *cursor,
	int forget)
{
	/* Nothing made shows nothing. */
	if (!cursor->made)
		return;

	/* Off from the next vertical blank; a held cursor only records that, and is written when it is restored. */
	cursor->shown = 0;
	if (drv_xe_display_held(cursor->device, XE_HOLD_CURSOR))
		cursor->held_changed = 1U;
	else
		xe_cursor_program(cursor, 0);

	/* A lease's end forgets the image too. */
	if (forget)
		cursor->has_image = 0;
}

/*
 * Turns the cursor off and frees its buffers.  The buffers stay when the
 * plane may still read one (its live base is not yet 0).
 */
void
drv_xe_cursor_fini(
	struct xe_cursor *cursor)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t live;

	/* Nothing made has nothing to free. */
	if (!cursor->made)
		return;

	/* Off, then waits for the plane to leave its buffer. */
	drv_xe_cursor_hide(cursor, 1);
	deadline = clock_ticks() + kern_ms_to_ticks(XE_CURSOR_ARM_MS);
	for (;;) {
		/* The plane reads no buffer once its live base is 0. */
		live = drv_xe_de_read(cursor->de, XE_DE_CURSOR_LIVE + cursor->at) & XE_DE_PLANE_SURFACE_MASK;
		if (live == 0U)
			break;

		/* The time ran out: the buffers stay for good. */
		now = clock_ticks();
		if (now >= deadline) {
			kern_logf("xe: display: XXX the cursor plane still reads 0x%08x; its buffers are kept\n", (unsigned)live);
			cursor->made = 0;
			return;
		}

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(1U));
	}

	/* The buffers go. */
	drv_xe_object_destroy(cursor->device, &cursor->buffers[0]);
	drv_xe_object_destroy(cursor->device, &cursor->buffers[1]);
	cursor->made = 0;
}

/*
 * Reads the levels' latencies: two levels a register.  A level above 0
 * with no latency turns off the levels above it; a level above 0 that
 * is on is at least the level below it; when level 0 reads 0 the
 * memory's read latency is added to every level still on.  The extra
 * microsecond for memories of 16 Gb parts is for older displays only
 * and is not added.
 *
 * Procedure referenced: Linux 7.2
 * drivers/gpu/drm/i915/display/skl_watermark.c (mtl_read_wm_latency(),
 * adjust_wm_latency(), sanitize_wm_latency(),
 * make_wm_latency_monotonic(), increase_wm_latency(),
 * need_16gb_dimm_wa()).
 */
void
drv_xe_wm_latency(
	uint32_t lp0_lp1,
	uint32_t lp2_lp3,
	uint32_t lp4_lp5,
	uint16_t *latency_us)
{
	unsigned levels;
	unsigned level;

	/* The even level in the low half, the odd one in the high half. */
	latency_us[0] = (uint16_t)(lp0_lp1 & XE_DE_LATENCY_MASK);
	latency_us[1] = (uint16_t)((lp0_lp1 >> XE_DE_LATENCY_ODD_SHIFT) & XE_DE_LATENCY_MASK);
	latency_us[2] = (uint16_t)(lp2_lp3 & XE_DE_LATENCY_MASK);
	latency_us[3] = (uint16_t)((lp2_lp3 >> XE_DE_LATENCY_ODD_SHIFT) & XE_DE_LATENCY_MASK);
	latency_us[4] = (uint16_t)(lp4_lp5 & XE_DE_LATENCY_MASK);
	latency_us[5] = (uint16_t)((lp4_lp5 >> XE_DE_LATENCY_ODD_SHIFT) & XE_DE_LATENCY_MASK);

	/* The first level above 0 with no latency ends the levels. */
	levels = XE_WM_LEVELS;
	for (level = 1U; level < XE_WM_LEVELS; level++) {
		if (latency_us[level] == 0U) {
			levels = level;
			break;
		}
	}

	/* The levels from there up are off. */
	for (level = levels; level < XE_WM_LEVELS; level++)
		latency_us[level] = 0U;

	/* A level on is at least the level below it. */
	for (level = 1U; level < levels; level++) {
		if (latency_us[level] < latency_us[level - 1U])
			latency_us[level] = latency_us[level - 1U];
	}

	/* Level 0 read as 0: the read latency on every level still on. */
	if (latency_us[0] == 0U) {
		for (level = 0U; level < levels; level++)
			latency_us[level] = (uint16_t)(latency_us[level] + XE_WM_READ_LATENCY_US);
	}
}

/*
 * Works out the pixel rate from the refresh and the totals, rounded up
 * so the watermarks are never short.
 */
uint32_t
drv_xe_wm_pixel_rate(
	uint32_t refresh_millihz,
	uint32_t htotal,
	uint32_t vtotal)
{
	uint64_t rate;

	/* Pixels a frame times frames a second, in kHz. */
	rate = xe_wm_div_up((uint64_t)refresh_millihz * htotal * vtotal, 1000000ULL);

	/* Succeeded: the rate. */
	return (uint32_t)rate;
}

/*
 * Computes one level of a linear 32-bit surface: the blocks the surface
 * must hold to ride out the latency, by the bytes fetched in it (method
 * 1) or the lines crossed in it (method 2) as the line time decides, at
 * least a line's blocks and at least the blocks and lines of the level
 * below it (prev; NULL for level 0), and the smallest part that serves
 * them.  A latency of 0 or more lines than a level holds makes a level
 * no part can hold.  The level must not be prev.
 *
 * Procedure referenced: Linux 7.2
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_wm_params(),
 * skl_wm_method1(), skl_wm_method2(), skl_compute_plane_wm(), for a
 * linear surface on display 20).
 */
void
drv_xe_wm_level(
	const struct xe_wm_pipe *pipe,
	uint32_t width,
	unsigned latency_us,
	const struct xe_wm_level *prev,
	struct xe_wm_level *level)
{
	uint64_t bytes_per_line;
	uint64_t blocks_per_line;
	uint64_t linetime_us;
	uint64_t method1;
	uint64_t method2;
	uint64_t selected;
	uint64_t blocks;
	uint64_t lines;
	uint64_t min_ddb;

	/* A level without a latency, or a pipe without a rate, is off. */
	kern_memset(level, 0, sizeof(*level));
	level->min_ddb = XE_WM_TOO_BIG;
	if (latency_us == 0U || pipe->pixel_rate_khz == 0U || pipe->htotal == 0U)
		return;

	/* A line's bytes and blocks (one more block for a linear surface), and the line time rounded up. */
	bytes_per_line = (uint64_t)width * XE_CURSOR_PIXEL_BYTES;
	blocks_per_line = xe_wm_div_up(bytes_per_line, XE_WM_BLOCK_BYTES) + 1U;
	linetime_us = xe_wm_div_up(xe_wm_div_up(((uint64_t)pipe->htotal * 1000U) << 16, pipe->pixel_rate_khz), XE_WM_FIXED_ONE);

	/* Method 1: the bytes fetched in the latency, plus a block, in 16.16. */
	method1 = xe_wm_div_up(((uint64_t)latency_us * pipe->pixel_rate_khz * XE_CURSOR_PIXEL_BYTES) << 16, 1000U * XE_WM_BLOCK_BYTES) + XE_WM_FIXED_ONE;

	/* Method 2: the lines crossed in the latency, each a line's blocks, in 16.16. */
	method2 = xe_wm_div_up((uint64_t)latency_us * pipe->pixel_rate_khz, (uint64_t)pipe->htotal * 1000U) * (blocks_per_line << 16);

	/* Method 2 for a surface narrower than a block or a latency of a line or more; method 1 otherwise. */
	if ((XE_CURSOR_PIXEL_BYTES * (uint64_t)pipe->htotal) / XE_WM_BLOCK_BYTES < 1U && bytes_per_line / XE_WM_BLOCK_BYTES < 1U) {
		selected = method2;
	} else if (latency_us >= linetime_us) {
		selected = method2;
	} else {
		selected = method1;
	}

	/* The blocks rounded up plus one, at least a line's; the lines rounded up. */
	blocks = xe_wm_div_up(selected, XE_WM_FIXED_ONE) + 1U;
	if (blocks < blocks_per_line)
		blocks = blocks_per_line;
	lines = xe_wm_div_up(selected, blocks_per_line << 16);

	/* At least the level below's blocks and lines, which the part search relies on. */
	if (prev != NULL) {
		if (blocks < prev->blocks)
			blocks = prev->blocks;
		if (lines < prev->lines)
			lines = prev->lines;
	}

	/* More lines than a level holds: no part can hold it. */
	if (lines > XE_WM_MAX_LINES)
		return;

	/* The smallest part: a tenth more than the blocks, and above them. */
	min_ddb = blocks + xe_wm_div_up(blocks, 10U);
	if (min_ddb < blocks)
		min_ddb = blocks;
	min_ddb++;

	/* Succeeded: the level is on. */
	level->enable = 1U;
	level->blocks = (uint16_t)blocks;
	level->lines = (uint16_t)lines;
	level->min_ddb = (uint16_t)min_ddb;
}

/*
 * Computes the transition level from level 0: its blocks less one
 * (the selected result) plus the fewest blocks and the configurable
 * amount, plus one.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_compute_transition_wm(), a linear surface on display 11 and later).
 */
void
drv_xe_wm_transition(
	const struct xe_wm_level *level0,
	struct xe_wm_level *trans)
{
	uint32_t blocks;

	/* Off with level 0. */
	kern_memset(trans, 0, sizeof(*trans));
	trans->min_ddb = XE_WM_TOO_BIG;
	if (!level0->enable)
		return;

	/* Level 0's selected result, the fewest blocks and the amount, plus one. */
	blocks = (uint32_t)level0->blocks - 1U + XE_WM_TRANS_MIN + XE_WM_TRANS_AMOUNT + 1U;

	/* Succeeded: the transition is on until the part says otherwise. */
	trans->enable = 1U;
	trans->blocks = (uint16_t)blocks;
	trans->min_ddb = level0->min_ddb;
	if (trans->min_ddb < blocks + 1U)
		trans->min_ddb = (uint16_t)(blocks + 1U);
}

/*
 * Encodes a level as its register word: the enable, the lines and the
 * blocks; an off level is 0.
 */
uint32_t
drv_xe_wm_word(
	const struct xe_wm_level *level)
{
	uint32_t word;

	/* An off level holds nothing. */
	if (!level->enable)
		return 0U;

	/* Succeeded: the word. */
	word = XE_DE_WM_ENABLE;
	word |= ((uint32_t)level->lines << XE_DE_WM_LINES_SHIFT) & XE_DE_WM_LINES_MASK;
	word |= (uint32_t)level->blocks & XE_DE_WM_BLOCKS_MASK;
	return word;
}

/*
 * Turns a plane's level word off when a part of the given blocks cannot
 * hold it: the smallest part a linear surface's level needs is its blocks
 * and a tenth more, plus one.
 */
uint32_t
drv_xe_wm_fit_word(
	uint32_t word,
	uint32_t ddb_blocks)
{
	uint32_t blocks;
	uint32_t needed;

	/* An off level stays off. */
	if ((word & XE_DE_WM_ENABLE) == 0U)
		return word;

	/* The part the level needs. */
	blocks = word & XE_DE_WM_BLOCKS_MASK;
	needed = blocks + (blocks + 9U) / 10U + 1U;
	if (needed > ddb_blocks)
		return 0U;

	/* Succeeded: the level still fits. */
	return word;
}

/*
 * Plans the cursor's part and watermarks.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_cursor_allocation(),
 * skl_crtc_allocate_plane_ddb(): the cursor's part at the end of the
 * pipe's; skl_check_wm_level(): a level whose smallest part is larger
 * than the part is off; tgl_compute_sagv_wm()).
 */
int
drv_xe_cursor_plan(
	const struct xe_wm_pipe *pipe,
	uint32_t plane_buffer,
	uint32_t cursor_buffer,
	struct xe_cursor_plan *plan)
{
	struct xe_wm_level level;
	struct xe_wm_level below;
	const struct xe_wm_level *prev;
	uint32_t plane_start;
	uint32_t plane_end;
	uint32_t size;
	uint32_t blocks;
	unsigned index;
	unsigned off;

	kern_memset(plan, 0, sizeof(*plan));

	/* The first plane's part as the firmware left it (the register holds its last block). */
	plane_start = plane_buffer & XE_DE_BUFFER_START_MASK;
	plane_end = (plane_buffer & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT;
	if (plane_end != 0U)
		plane_end++;
	if (plane_end <= plane_start)
		return ENOSPC;

	/* A cursor part the firmware gave is kept. */
	if ((cursor_buffer & XE_DE_BUFFER_END_MASK) != 0U) {
		plan->cursor_start = cursor_buffer & XE_DE_BUFFER_START_MASK;
		plan->cursor_end = ((cursor_buffer & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT) + 1U;
		plan->plane_start = plane_start;
		plan->plane_end = plane_end;
	} else {
		/* The blocks of the deepest level a 256-pixel cursor can have, at least the lone pipe's fewest. */
		blocks = XE_WM_CURSOR_MIN_BLOCKS;
		prev = NULL;
		for (index = 0U; index < XE_WM_LEVELS; index++) {
			drv_xe_wm_level(pipe, XE_WM_CURSOR_ALLOCATION_WIDTH, pipe->latency_us[index], prev, &level);
			if (!level.enable)
				break;
			if (level.min_ddb > blocks)
				blocks = level.min_ddb;
			below = level;
			prev = &below;
		}

		/* The first plane keeps at least as much as the cursor takes. */
		if (plane_end - plane_start < 2U * blocks)
			return ENOSPC;

		/* The cursor at the end of the first plane's part. */
		plan->plane_start = plane_start;
		plan->plane_end = plane_end - blocks;
		plan->cursor_start = plane_end - blocks;
		plan->cursor_end = plane_end;
		plan->plane_changed = 1;
	}
	size = plan->cursor_end - plan->cursor_start;

	/* The shown cursor's levels; the first its part cannot hold turns it and those above it off. */
	off = 0U;
	prev = NULL;
	for (index = 0U; index < XE_WM_LEVELS; index++) {
		drv_xe_wm_level(pipe, XE_CURSOR_SIDE, pipe->latency_us[index], prev, &plan->level[index]);
		below = plan->level[index];
		prev = &below;
		if (!plan->level[index].enable || plan->level[index].min_ddb > size)
			off = 1U;
		if (off) {
			kern_memset(&plan->level[index], 0, sizeof(plan->level[index]));
			plan->level[index].min_ddb = XE_WM_TOO_BIG;
		}
	}

	/* A cursor without level 0 cannot be shown. */
	if (!plan->level[0].enable)
		return ENOSPC;

	/* The transition, the SAGV level (level 0's latency plus the block time) and its transition, each when it fits. */
	drv_xe_wm_transition(&plan->level[0], &plan->trans);
	if (plan->trans.min_ddb > size)
		kern_memset(&plan->trans, 0, sizeof(plan->trans));
	if (pipe->sagv_block_us != 0U)
		drv_xe_wm_level(pipe, XE_CURSOR_SIDE, pipe->sagv_block_us + pipe->latency_us[0], &plan->level[0], &plan->sagv);
	if (!plan->sagv.enable || plan->sagv.min_ddb > size)
		kern_memset(&plan->sagv, 0, sizeof(plan->sagv));
	drv_xe_wm_transition(&plan->sagv, &plan->sagv_trans);
	if (!plan->sagv_trans.enable || plan->sagv_trans.min_ddb > size)
		kern_memset(&plan->sagv_trans, 0, sizeof(plan->sagv_trans));

	/* Succeeded: the plan. */
	return 0;
}

/*
 * Encodes a position: each coordinate's magnitude, with its sign bit
 * when it is negative.
 */
uint32_t
drv_xe_cursor_position(
	int32_t x,
	int32_t y)
{
	uint32_t position;
	uint32_t magnitude;

	/* The horizontal coordinate in the low half. */
	position = 0U;
	if (x < 0) {
		magnitude = (uint32_t)(-(int64_t)x);
		position |= XE_DE_CURSOR_X_SIGN | (magnitude & XE_DE_CURSOR_MAGNITUDE);
	} else {
		position |= (uint32_t)x & XE_DE_CURSOR_MAGNITUDE;
	}

	/* The vertical one in the high half. */
	if (y < 0) {
		magnitude = (uint32_t)(-(int64_t)y);
		position |= XE_DE_CURSOR_Y_SIGN | ((magnitude & XE_DE_CURSOR_MAGNITUDE) << XE_DE_CURSOR_Y_SHIFT);
	} else {
		position |= ((uint32_t)y & XE_DE_CURSOR_MAGNITUDE) << XE_DE_CURSOR_Y_SHIFT;
	}

	/* Succeeded: the register's word. */
	return position;
}

/*
 * Reports nonzero when a 64x64 cursor at (x, y) shows a pixel on the pipe.
 */
int
drv_xe_cursor_visible(
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height)
{
	/* Wholly left of or above the pipe. */
	if ((int64_t)x + (int64_t)XE_CURSOR_SIDE <= 0)
		return 0;
	if ((int64_t)y + (int64_t)XE_CURSOR_SIDE <= 0)
		return 0;

	/* Wholly right of or below it. */
	if ((int64_t)x >= (int64_t)width)
		return 0;
	if ((int64_t)y >= (int64_t)height)
		return 0;

	/* Succeeded: a part of it is on the pipe. */
	return 1;
}

/*
 * Composes an image into the plane's pixels: B, G, R, A in memory (red
 * and blue swapped from an RGBA image), transparent (all zero) outside the
 * image.
 */
void
drv_xe_cursor_compose(
	uint32_t *image,
	const uint8_t *rows,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	int rgba)
{
	const uint8_t *pixel;
	uint32_t value;
	uint32_t row;
	uint32_t column;

	/* Transparent first. */
	kern_memset(image, 0, XE_CURSOR_BYTES);

	/* Every pixel of the image, at most the plane's side. */
	if (width > XE_CURSOR_SIDE)
		width = XE_CURSOR_SIDE;
	if (height > XE_CURSOR_SIDE)
		height = XE_CURSOR_SIDE;
	for (row = 0U; row < height; row++) {
		for (column = 0U; column < width; column++) {
			pixel = rows + (size_t)row * stride + (size_t)column * XE_CURSOR_PIXEL_BYTES;

			/* The bytes as a little-endian word: B, G, R, A, or R, G, B, A to be swapped. */
			value = (uint32_t)pixel[0] | ((uint32_t)pixel[1] << 8) | ((uint32_t)pixel[2] << 16) | ((uint32_t)pixel[3] << 24);
			if (rgba)
				value = (value & 0xff00ff00U) | ((value & 0x00ff0000U) >> 16) | ((value & 0x000000ffU) << 16);
			image[row * XE_CURSOR_SIDE + column] = value;
		}
	}
}

/* Divides, rounding up. */
static uint64_t
xe_wm_div_up(
	uint64_t numerator,
	uint64_t denominator)
{
	/* Succeeded: the quotient rounded up. */
	return (numerator + denominator - 1U) / denominator;
}

/*
 * Shows the cursor (show nonzero) at its place from its front buffer, or
 * turns it off: the compression off, the control and the position first,
 * then the base, whose write arms them for the next vertical blank.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cursor.c (i9xx_cursor_update_arm():
 * the base written last; i9xx_cursor_ctl(): the 64x64 ARGB mode alone on
 * display 20).
 */
static void
xe_cursor_program(
	struct xe_cursor *cursor,
	int show)
{
	uint32_t control;
	uint32_t position;
	uint32_t base;

	/* Off: no mode, no place, no base. */
	control = 0U;
	position = 0U;
	base = 0U;

	/* On: the mode, the place and the front buffer. */
	if (show) {
		control = XE_DE_CURSOR_MODE_64_ARGB;
		position = drv_xe_cursor_position(cursor->x, cursor->y);
		base = (uint32_t)cursor->buffers[cursor->front].ggtt_address & XE_DE_PLANE_SURFACE_MASK;
	}

	/* The base last. */
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_COMPRESSION + cursor->at, 0U);
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_CONTROL + cursor->at, control);
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_POSITION + cursor->at, position);
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_BASE + cursor->at, base);
	cursor->armed_base = base;
}

/* Waits for the pipe to scan XE_CURSOR_ARM_FRAMES frames out, at most XE_CURSOR_ARM_MS. */
static void
xe_cursor_wait_frames(
	struct xe_cursor *cursor)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t first;
	uint32_t count;

	/* The frame counter now, and the time limit. */
	first = drv_xe_de_read(cursor->de, XE_DE_FRAME_COUNT + cursor->at);
	deadline = clock_ticks() + kern_ms_to_ticks(XE_CURSOR_ARM_MS);

	/* Reads the counter until it has moved far enough or the time runs out. */
	for (;;) {
		count = drv_xe_de_read(cursor->de, XE_DE_FRAME_COUNT + cursor->at);
		if (count - first >= XE_CURSOR_ARM_FRAMES)
			return;

		/* The time ran out; the parts were armed on the frames that passed. */
		now = clock_ticks();
		if (now >= deadline)
			return;

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(1U));
	}
}

/*
 * Writes the plan: the first plane's levels its smaller part cannot hold
 * turned off and its new range, armed by its surface written again; two
 * refreshes later the cursor's levels and range, armed by its base (off).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (skl_write_plane_wm()) and intel_cursor.c (skl_write_cursor_wm()).
 */
static void
xe_cursor_apply(
	struct xe_cursor *cursor,
	const struct xe_cursor_plan *plan)
{
	uint32_t size;
	uint32_t word;
	uint32_t surface;
	unsigned index;
	unsigned dropped;

	/* The first plane: its levels against its new part, the first that does not fit turning off those above. */
	if (plan->plane_changed) {
		size = plan->plane_end - plan->plane_start;
		dropped = 0U;
		for (index = 0U; index < XE_WM_LEVELS; index++) {
			word = drv_xe_de_read(cursor->de, XE_DE_PLANE_WM + cursor->at + index * 4U);
			if (dropped)
				word = 0U;
			word = drv_xe_wm_fit_word(word, size);
			if (word == 0U)
				dropped = 1U;
			drv_xe_de_write(cursor->de, XE_DE_PLANE_WM + cursor->at + index * 4U, word);
		}

		/* Its transition and SAGV levels, each when it fits. */
		word = drv_xe_de_read(cursor->de, XE_DE_PLANE_WM_TRANS + cursor->at);
		drv_xe_de_write(cursor->de, XE_DE_PLANE_WM_TRANS + cursor->at, drv_xe_wm_fit_word(word, size));
		word = drv_xe_de_read(cursor->de, XE_DE_PLANE_WM_SAGV + cursor->at);
		drv_xe_de_write(cursor->de, XE_DE_PLANE_WM_SAGV + cursor->at, drv_xe_wm_fit_word(word, size));
		word = drv_xe_de_read(cursor->de, XE_DE_PLANE_WM_SAGV_TRANS + cursor->at);
		drv_xe_de_write(cursor->de, XE_DE_PLANE_WM_SAGV_TRANS + cursor->at, drv_xe_wm_fit_word(word, size));

		/* Its new range, armed by its surface written again, then two refreshes for it to take effect. */
		drv_xe_de_write(cursor->de, XE_DE_PLANE_BUFFER + cursor->at, xe_cursor_buffer_word(plan->plane_start, plan->plane_end));
		surface = drv_xe_de_read(cursor->de, XE_DE_PLANE_SURFACE + cursor->at);
		drv_xe_de_write(cursor->de, XE_DE_PLANE_SURFACE + cursor->at, surface);
		xe_cursor_wait_frames(cursor);
	}

	/* The cursor's levels, its transition, its SAGV levels and its range. */
	for (index = 0U; index < XE_WM_LEVELS; index++)
		drv_xe_de_write(cursor->de, XE_DE_CURSOR_WM + cursor->at + index * 4U, drv_xe_wm_word(&plan->level[index]));
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_WM_TRANS + cursor->at, drv_xe_wm_word(&plan->trans));
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_WM_SAGV + cursor->at, drv_xe_wm_word(&plan->sagv));
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_WM_SAGV_TRANS + cursor->at, drv_xe_wm_word(&plan->sagv_trans));
	drv_xe_de_write(cursor->de, XE_DE_CURSOR_BUFFER + cursor->at, xe_cursor_buffer_word(plan->cursor_start, plan->cursor_end));

	/* Armed with the cursor off. */
	xe_cursor_program(cursor, 0);
}

/* Encodes a range of blocks, end excluded, as a buffer register holds it (its last block). */
static uint32_t
xe_cursor_buffer_word(
	uint32_t start,
	uint32_t end)
{
	/* Succeeded: the first and the last block. */
	return (start & XE_DE_BUFFER_START_MASK) | (((end - 1U) << XE_DE_BUFFER_END_SHIFT) & XE_DE_BUFFER_END_MASK);
}

/*
 * Writes the cursor plane again after the panel's power came back: the
 * control and the position for the recorded image, place and visibility,
 * then the base, whose write arms them; the base armed is the one written,
 * so the next set waits for it to latch.
 */
void
drv_xe_cursor_restore(
	struct xe_cursor *cursor)
{
	int show;

	/* A cursor that was not made has no plane to write. */
	if (!cursor->made)
		return;

	/* Shown when the lease has an image, asked it shown and a part of it is on the pipe. */
	show = 0;
	if (cursor->shown && cursor->has_image)
		show = drv_xe_cursor_visible(cursor->x, cursor->y, cursor->pipe_width, cursor->pipe_height);

	/* The base last; the image's buffer is the one the base names. */
	xe_cursor_program(cursor, show);
	cursor->held_changed = 0U;
}
