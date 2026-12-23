/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout's helpers for work that runs on the pool's threads: the environment it is run by, when a group of tasks is
 * worth forking, and how long a unit of the work takes.
 */

#ifndef KEILAND_BROWSER_LAYOUT_PARALLEL_H
#define KEILAND_BROWSER_LAYOUT_PARALLEL_H

#include <stddef.h>
#include <stdint.h>

/* The values of the environment the layout's threads are run by, read once for the process (page_parallel_mode reads the same). */
enum layout_parallel_kind {
	LAYOUT_PARALLEL_OFF,
	LAYOUT_PARALLEL_ON,
	LAYOUT_PARALLEL_VERIFY,
	LAYOUT_PARALLEL_SHUFFLE,
	LAYOUT_PARALLEL_SERIAL_COPY
};

/* The order the chunks of a group are handed out in when the layout is run for a check (BROWSER_LAYOUT_PARALLEL_ORDER). */
enum layout_parallel_order_kind {
	LAYOUT_ORDER_FORWARD,
	LAYOUT_ORDER_REVERSE,
	LAYOUT_ORDER_SEED
};

/*
 * Whether the gain of computing the styles ahead decides it (BROWSER_LAYOUT_STYLE_GATE): the default (on), not asked
 * (off: only the size of the work decides), or always no once the gain is known (skip).
 */
enum layout_style_gate {
	LAYOUT_GATE_ON,
	LAYOUT_GATE_OFF,
	LAYOUT_GATE_SKIP
};

/* What BROWSER_LAYOUT_PARALLEL, BROWSER_LAYOUT_PARALLEL_ORDER and BROWSER_LAYOUT_STYLE_GATE say. */
struct layout_parallel_env {
	/* BROWSER_LAYOUT_PARALLEL. */
	enum layout_parallel_kind kind;
	/* BROWSER_LAYOUT_PARALLEL_ORDER. */
	enum layout_parallel_order_kind order;
	/* The number of the seed (the order is LAYOUT_ORDER_SEED), else 0. */
	uint64_t seed;
	/* BROWSER_LAYOUT_STYLE_GATE. */
	enum layout_style_gate gate;
};

/* Tells what the environment says of the layout's threads; it is read once for the process. */
void layout_parallel_env(struct layout_parallel_env *env);

/* When a group is worth forking: the least time of a task and of a group of tasks after the heaviest, in nanoseconds. */
struct layout_grain {
	uint64_t task_ns;
	uint64_t group_ns;
};

/*
 * The grain of the style's groups: 8 and 16 times the pool's wake cost (wb_fork_wake_cost, measured for the
 * process and kept here), or what BROWSER_LAYOUT_STYLE_GRAIN=0 (both 0), BROWSER_LAYOUT_STYLE_TASK_US and
 * BROWSER_LAYOUT_STYLE_GROUP_US set.  Call it once a pass, on the thread that forks.
 */
void layout_grain_style(struct layout_grain *grain);

/*
 * The grain of the layout's groups, as the style's: the multiples of the same wake cost, or what
 * BROWSER_LAYOUT_GRAIN=0, BROWSER_LAYOUT_TASK_US and BROWSER_LAYOUT_GROUP_US set.
 */
void layout_grain_layout(struct layout_grain *grain);

/* Tells whether BROWSER_LAYOUT_GRAIN is 0 (the environment alone is read: the wake cost is not measured). */
int layout_grain_layout_zero(void);

/*
 * Groups count tasks of the estimated times est (in their order) into at most most chunks of neighbours, each at least
 * grain->task_ns when it can be, and tells whether they are worth forking on lanes lanes: the number of chunks, with
 * ends[c] the index after chunk c and order[] the chunks from the heaviest (the order to hand them out), or 0 when they
 * are to run one after another (fewer than two chunks, one lane, the second heaviest chunk under task_ns, or the
 * chunks but the heaviest under group_ns).  ends and order hold most entries.
 */
size_t layout_chunks(const uint64_t *est, size_t count, const struct layout_grain *grain, unsigned lanes, uint32_t *ends, uint32_t *order, size_t most);

/* The kinds of work whose time a unit of weight is kept for. */
enum layout_kappa_kind {
	/* One unit of weight of the style's computing (an element). */
	LAYOUT_KAPPA_STYLE,
	/* One element of the walk that weighs the elements and makes ready what the lanes only read. */
	LAYOUT_KAPPA_PREPARE,
	/* The engine's own style of an element, sharing included (first 15000 ns). */
	LAYOUT_KAPPA_OWN,
	/* The engine's taking of a style computed ahead: finding it, checking its parent, copying and committing it (first 1500 ns). */
	LAYOUT_KAPPA_CONSUME,
	/* A lane's style of an element over the engine's own style of an element sharing did not give, times 1024 (first 1280). */
	LAYOUT_KAPPA_RATIO,
	/* One unit of weight of a loop over a container's items (first 8000 ns). */
	LAYOUT_KAPPA_LAYOUT,
	LAYOUT_KAPPAS
};

/* Tells the nanoseconds a unit of weight takes, kept for the process as a moving average. */
uint64_t layout_kappa(enum layout_kappa_kind kind);

/* Notes that weight units of weight took ns nanoseconds (a small weight says too little: it is not noted). */
void layout_kappa_note(enum layout_kappa_kind kind, uint64_t ns, uint64_t weight);

#endif
