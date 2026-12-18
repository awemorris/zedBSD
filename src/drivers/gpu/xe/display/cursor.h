/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cursor plane of the native display's pipe (cursor.c).
 *
 * The cursor shows the lease holder's image in the plane's 64x64 ARGB
 * mode from one of two buffers of its own.  Before it can be shown it
 * needs a part of the display buffer and its watermarks: the firmware
 * gave the whole of the pipe's part to the first plane, so the start
 * moves the end of that part to the cursor (or keeps the cursor's part
 * when the firmware gave one) and computes the cursor's watermarks from
 * the memory latencies, the pipe's line total and its pixel rate (the
 * measured refresh times the totals).  The first plane's watermark levels
 * the smaller part cannot hold are turned off.
 *
 * Every function but the arithmetic runs under the native display's
 * cursor lock (native.h drv_xe_native_cursor_lock()), not the lease mutex
 * the flips run under: the cursor's registers and buffers are its own, so
 * a cursor change does not wait for a flip.  The start (drv_xe_cursor_init())
 * runs before any lease and needs no lock.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_CURSOR_H
#define DRIVERS_GPU_XE_DISPLAY_CURSOR_H

#include "../xe.h"
#include <stdint.h>

struct xe_de;

/* The cursor's side in pixels (its 64x64 mode), its pixel's bytes and its image's bytes. */
#define XE_CURSOR_SIDE			64U
#define XE_CURSOR_PIXEL_BYTES		4U
#define XE_CURSOR_BYTES			(XE_CURSOR_SIDE * XE_CURSOR_SIDE * XE_CURSOR_PIXEL_BYTES)

/* The watermark levels of display 20 (with the SAGV level apart). */
#define XE_WM_LEVELS			6U

/*
 * One watermark level of a plane: whether it is on, the blocks and lines
 * it holds, and the smallest part of the display buffer that serves it
 * (0xffff: none can).
 */
struct xe_wm_level {
	uint16_t enable;
	uint16_t blocks;
	uint16_t lines;
	uint16_t min_ddb;
};

/*
 * What a pipe's watermarks are computed from: each level's memory latency
 * in microseconds (0: the level and those above it are off), the SAGV
 * block time (0: none), the pipe's pixel rate in kHz and its line total.
 */
struct xe_wm_pipe {
	uint16_t latency_us[XE_WM_LEVELS];
	uint32_t sagv_block_us;
	uint32_t pixel_rate_khz;
	uint32_t htotal;
};

/*
 * The plan that gives the cursor its part: the first plane's new range
 * and the cursor's (blocks, end excluded), and the cursor's levels, its
 * transition, its SAGV level and that level's transition, each turned off
 * when the cursor's part cannot hold it.  plane_changed is nonzero when
 * the first plane's range moves.
 */
struct xe_cursor_plan {
	uint32_t plane_start;
	uint32_t plane_end;
	uint32_t cursor_start;
	uint32_t cursor_end;
	int plane_changed;
	struct xe_wm_level level[XE_WM_LEVELS];
	struct xe_wm_level trans;
	struct xe_wm_level sagv;
	struct xe_wm_level sagv_trans;
};

/*
 * The cursor plane of one pipe: its two buffers, the one whose address
 * the base holds and the base armed last, whether the lease has an image,
 * whether it asked for it shown, where its top-left corner is, and the
 * image being set, in the plane's B, G, R, A order.
 *
 * While the panel's cursor is held for a sleep or a power off (native.h's
 * XE_HOLD_CURSOR), a set, a move or a hide is recorded only: the image
 * goes into the buffer's memory and front, has_image, shown, x and y
 * change, no register is written and held_changed becomes 1.
 * drv_xe_cursor_restore() writes the recorded state and sets it 0.  The
 * fields change under the native display's cursor lock.
 */
struct xe_cursor {
	struct xe_device *device;
	struct xe_de *de;
	uint32_t at;
	uint32_t pipe_width;
	uint32_t pipe_height;
	int made;
	struct xe_object buffers[2];
	unsigned front;
	uint32_t armed_base;
	int has_image;
	int shown;
	int32_t x;
	int32_t y;
	unsigned held_changed;
	uint32_t image[XE_CURSOR_SIDE * XE_CURSOR_SIDE];
};

/*
 * ==== The device (native.c calls these) ====
 */

/*
 * Makes a pipe's cursor plane ready: its buffers, its part of the display
 * buffer and its watermarks.  at is the pipe's register distance from
 * pipe A's, refresh_millihz the measured refresh, horizontal and vertical
 * the transcoder's total registers.  Returns 0, or the reason the cursor
 * is not offered (ENOSPC for a part too small, ENOMEM, or the binding's
 * error) with nothing changed.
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
	uint32_t vertical);

/*
 * Takes a new image: width by height pixels of rows stride bytes apart,
 * in BGRA or RGBA (rgba nonzero), premultiplied, into the buffer the base
 * does not name, unless it is the image shown already; a shown cursor is
 * pointed at it from the next vertical blank.  Returns 0, or EBUSY while
 * the base armed last has not latched.
 */
int
drv_xe_cursor_set(
	struct xe_cursor *cursor,
	const uint8_t *rows,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	int rgba);

/* Shows the image with its top-left corner at (x, y) from the next vertical blank.  EINVAL without an image. */
int
drv_xe_cursor_move(
	struct xe_cursor *cursor,
	int32_t x,
	int32_t y);

/* Hides the cursor from the next vertical blank; forget nonzero also forgets its image. */
void
drv_xe_cursor_hide(
	struct xe_cursor *cursor,
	int forget);

/*
 * Writes the cursor plane again after the panel's power came back (its
 * cold light): the control and position for the recorded image, position
 * and visibility, then the base (front's buffer) armed; armed_base
 * becomes that base, so the next wait compares the live base with it.
 * The display buffer's part and the watermarks are not written (the cold
 * light writes them).  held_changed becomes 0.
 *
 * Preconditions: the caller holds the native display's cursor lock; the
 * cursor was made (made nonzero), else nothing is written; pipe A's power
 * well is on.
 */
void
drv_xe_cursor_restore(
	struct xe_cursor *cursor);

/* Turns the cursor off and frees its buffers (kept when they may still be read). */
void
drv_xe_cursor_fini(
	struct xe_cursor *cursor);

/*
 * ==== The arithmetic (host-tested) ====
 */

/* Reads the levels' latencies from their registers and corrects them as the levels need. */
void
drv_xe_wm_latency(
	uint32_t lp0_lp1,
	uint32_t lp2_lp3,
	uint32_t lp4_lp5,
	uint16_t *latency_us);

/* Works out the pixel rate in kHz from the refresh in millihertz and the totals, rounded up. */
uint32_t
drv_xe_wm_pixel_rate(
	uint32_t refresh_millihz,
	uint32_t htotal,
	uint32_t vtotal);

/* Computes one level of a linear 32-bit surface of the given width for a latency in microseconds, at least as large as the level below it (NULL for level 0). */
void
drv_xe_wm_level(
	const struct xe_wm_pipe *pipe,
	uint32_t width,
	unsigned latency_us,
	const struct xe_wm_level *prev,
	struct xe_wm_level *level);

/* Computes the transition level from level 0. */
void
drv_xe_wm_transition(
	const struct xe_wm_level *level0,
	struct xe_wm_level *trans);

/* Encodes a level as its register word. */
uint32_t
drv_xe_wm_word(
	const struct xe_wm_level *level);

/* Turns a plane's level word off when a part of the given blocks cannot hold it. */
uint32_t
drv_xe_wm_fit_word(
	uint32_t word,
	uint32_t ddb_blocks);

/*
 * Plans the cursor's part and watermarks from the first plane's and the
 * cursor's buffer registers as the firmware left them.  Returns 0, or
 * ENOSPC when the first plane has no part or too small a one to give.
 */
int
drv_xe_cursor_plan(
	const struct xe_wm_pipe *pipe,
	uint32_t plane_buffer,
	uint32_t cursor_buffer,
	struct xe_cursor_plan *plan);

/* Encodes a position, the image's top-left corner, as the position register holds it. */
uint32_t
drv_xe_cursor_position(
	int32_t x,
	int32_t y);

/* Reports nonzero when a cursor at (x, y) shows a pixel on a pipe of the given extent. */
int
drv_xe_cursor_visible(
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height);

/* Composes an image into the plane's 64x64 B, G, R, A pixels, transparent outside it. */
void
drv_xe_cursor_compose(
	uint32_t *image,
	const uint8_t *rows,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	int rgba);

#endif /* DRIVERS_GPU_XE_DISPLAY_CURSOR_H */
