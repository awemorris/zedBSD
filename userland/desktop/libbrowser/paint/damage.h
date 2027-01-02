/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of a frame that differ from the frame submitted before it (the
 * damage).  A frame is listed as the things its commands draw, in painting
 * order, each with a hash of what makes its pixels and the box of pixels it
 * may touch; the two lists are compared, and the boxes of the things that are
 * not in both, in the same order, are the damage.  A common subsequence of
 * the two lists keeps the order in which its things paint over each other, so
 * every pixel that differs is inside the damage.  A frame that cannot be
 * compared has the whole target as its damage, with the reason.
 */

#ifndef KEILAND_BROWSER_PAINT_DAMAGE_H
#define KEILAND_BROWSER_PAINT_DAMAGE_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

struct paint_gpu;
struct paint_gpu_job;

/* The most rectangles the damage is told in, and the most things a list holds (a longer one is not compared). */
#define PAINT_DAMAGE_RECTS		4
#define PAINT_DAMAGE_ELEMENTS_MAX	8192U

/* Why the damage of a frame is the whole target (PAINT_DAMAGE_PART: it is not). */
#define PAINT_DAMAGE_PART		0
#define PAINT_DAMAGE_MANY		1
#define PAINT_DAMAGE_FIRST		2
#define PAINT_DAMAGE_TURNED		3
#define PAINT_DAMAGE_SPLIT		4
#define PAINT_DAMAGE_VIDEO		5
#define PAINT_DAMAGE_DROPPED		6
#define PAINT_DAMAGE_SIZE		7
#define PAINT_DAMAGE_ATLAS		8
#define PAINT_DAMAGE_CANVAS		9
#define PAINT_DAMAGE_SCROLL		10
#define PAINT_DAMAGE_SKIPPED		11
#define PAINT_DAMAGE_MEMORY		12

/*
 * The damage of a frame: full says it is the whole target (and reason why),
 * else it is count rectangles (left, top, right, bottom in pixels, inside the
 * target; none when the two frames are the same).
 */
struct paint_damage {
	int full;
	int reason;
	int count;
	int rects[PAINT_DAMAGE_RECTS][4];
};

/*
 * One thing of a list: hash of all that makes its pixels and box of the
 * pixels it may touch; unnamed when what it draws cannot be told (it is then
 * in no common subsequence).  A picture read from a texture of its own is
 * also told apart from its serial (shape: the hash without it), so that two
 * serials of one lineage differ only where the newer one says its pixels
 * changed since changed_since (changed: that box in the target, empty when
 * nowhere).  lineage is 0 for a thing that cannot be told so.
 */
struct paint_damage_element {
	uint64_t hash;
	uint64_t shape;
	uint64_t lineage;
	uint64_t serial;
	uint64_t changed_since;
	int box[4];
	int changed[4];
	int unnamed;
};

/*
 * What of a frame decides whether it can be compared with the one before it:
 * the target's size, the atlas's generation, the canvas pixel, the scroll,
 * and whether it shows a video through a hole, divides its drawing for a
 * backdrop or a blend, left out images that did not fit, or is turned.
 */
struct paint_damage_state {
	int width;
	int height;
	uint64_t atlas_generation;
	uint32_t canvas;
	int64_t scroll_y;
	int64_t pin_scroll;
	int64_t roll_y;
	int roll_set;
	int video;
	int split;
	int dropped;
	int turned;
};

/*
 * The lists and states of the frame staged now and of the frame submitted
 * last.  listed says the current frame's list was made, has_previous that
 * previous holds the list of the frame submitted last and has_last that last
 * holds its state; full_run counts the frames in a row whose damage was the
 * whole target, after some of which a list is made only now and then.
 */
struct paint_damage_tracker {
	struct wb_vector current;
	struct wb_vector previous;
	struct paint_damage_state state;
	struct paint_damage_state last;
	unsigned long full_run;
	int has_last;
	int has_previous;
	int listed;
	int overflow;
	int failed;
	int pending;
};

/* The comparison (damage.c). */
void paint_damage_open(struct paint_damage_tracker *tracker);
void paint_damage_close(struct paint_damage_tracker *tracker);
int paint_damage_start(struct paint_damage_tracker *tracker, const struct paint_damage_state *state);
void paint_damage_add(struct paint_damage_tracker *tracker, const struct paint_damage_element *element);
void paint_damage_finish(struct paint_damage_tracker *tracker, struct paint_damage *damage);
void paint_damage_submitted(struct paint_damage_tracker *tracker, int submitted);

/* The list of the frame the renderer staged (damage.c). */
void paint_damage_list(const struct paint_gpu *gpu, struct paint_damage_tracker *tracker);
int paint_damage_job_hash(const struct paint_gpu *gpu, const struct paint_gpu_job *job, uint64_t *hash);

#endif
