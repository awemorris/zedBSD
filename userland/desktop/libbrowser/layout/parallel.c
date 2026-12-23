/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout's helpers for work that runs on the pool's threads (parallel.h).
 */

#include "layout/parallel.h"
#include "base/forkjoin.h"
#include "userland/desktop/portable.h"

#include <stdlib.h>
#include <string.h>

/* How many chunks the grouping of a group's tasks makes at most, whatever its caller asks. */
#define LAYOUT_CHUNKS_MAX 256U

/* The first values of the nanoseconds a unit of weight takes, before anything was measured. */
#define LAYOUT_KAPPA_STYLE_FIRST 30000ULL
#define LAYOUT_KAPPA_PREPARE_FIRST 250ULL
#define LAYOUT_KAPPA_OWN_FIRST 15000ULL
#define LAYOUT_KAPPA_CONSUME_FIRST 1500ULL
#define LAYOUT_KAPPA_RATIO_FIRST 1280ULL
#define LAYOUT_KAPPA_LAYOUT_FIRST 8000ULL

/* A weight under this says too little to be taken for the time of a unit. */
#define LAYOUT_KAPPA_WEIGHT_LEAST 64ULL

/* The wake cost over which a measure is taken for one made while the pool was busy (1 ms): it is used, not kept. */
#define LAYOUT_WAKE_KEEP_NS 1000000ULL

/* How many wake costs a task's and a group's least time are: 8 and 16. */
#define LAYOUT_GRAIN_TASK_WAKES 8ULL
#define LAYOUT_GRAIN_GROUP_WAKES 16ULL

/*
 * What the environment says of the grain of one kind of groups: state -1 until it was read, then 0 or 1 (1: the grain
 * variable is 0, so there is no least time); the least times asked for in nanoseconds (0: not asked for).  Stored
 * before the state is.
 */
struct layout_grain_env {
	int state;
	uint64_t task_ns;
	uint64_t group_ns;
};

/*
 * What the environment says of the layout's threads: -1 until it was read, then the kind; the order and the seed are
 * stored before the kind is, and read after it.  A race between two readers writes the same values.
 */
static int layout_env_kind = -1;
static int layout_env_order;
static uint64_t layout_env_seed;
static int layout_env_gate;

/* The environment of the grain of the style's groups and of the layout's. */
static struct layout_grain_env layout_env_style = { -1, 0, 0 };
static struct layout_grain_env layout_env_layout = { -1, 0, 0 };

/*
 * The pool's wake cost in nanoseconds as this process measured it (0: not measured, or the measure was made while the
 * pool was busy and is to be made again).  It only steers scheduling, so a race between two writers is harmless.
 */
static uint64_t layout_wake_ns;

/*
 * The nanoseconds a unit of weight takes for each kind of work, a moving average of what the passes measured.  It only
 * steers scheduling: two threads noting at once leave one of the two values, which is as good.
 */
static uint64_t layout_kappas[LAYOUT_KAPPAS] = {
	LAYOUT_KAPPA_STYLE_FIRST, LAYOUT_KAPPA_PREPARE_FIRST, LAYOUT_KAPPA_OWN_FIRST, LAYOUT_KAPPA_CONSUME_FIRST, LAYOUT_KAPPA_RATIO_FIRST,
	LAYOUT_KAPPA_LAYOUT_FIRST
};

static void layout_grain_of(struct layout_grain_env *env, const char *zero, const char *task, const char *group, struct layout_grain *grain);
static int layout_grain_env_read(struct layout_grain_env *env, const char *zero, const char *task, const char *group);
static uint64_t layout_grain_read(const char *name);

/*
 * Tells what the environment says of the layout's threads.
 */
void
layout_parallel_env(
	struct layout_parallel_env *env)
{
	const char *value;
	char *end;
	uint64_t seed;
	int kind;
	int order;
	int made;
	int same;
	int forward;
	int gate;

	/* Read once: what was read before is given. */
	made = portable_atomic_load(&layout_env_kind, PORTABLE_ACQUIRE);
	if (made >= 0) {
		env->kind = (enum layout_parallel_kind)made;
		env->order = (enum layout_parallel_order_kind)portable_atomic_load(&layout_env_order, PORTABLE_RELAXED);
		env->seed = portable_atomic_load(&layout_env_seed, PORTABLE_RELAXED);
		env->gate = (enum layout_style_gate)portable_atomic_load(&layout_env_gate, PORTABLE_RELAXED);
		return;
	}

	/* BROWSER_LAYOUT_PARALLEL; an unknown value is off. */
	kind = LAYOUT_PARALLEL_OFF;
	value = getenv("BROWSER_LAYOUT_PARALLEL");
	if (value != NULL) {
		same = strcmp(value, "on") == 0;
		if (same)
			kind = LAYOUT_PARALLEL_ON;
		same = strcmp(value, "verify") == 0;
		if (same)
			kind = LAYOUT_PARALLEL_VERIFY;
		same = strcmp(value, "shuffle") == 0;
		if (same)
			kind = LAYOUT_PARALLEL_SHUFFLE;
		same = strcmp(value, "serial-copy") == 0;
		if (same)
			kind = LAYOUT_PARALLEL_SERIAL_COPY;
	}

	/* BROWSER_LAYOUT_PARALLEL_ORDER: reverse, forward, or a seed (seed=N or N); anything else is forward. */
	order = LAYOUT_ORDER_FORWARD;
	seed = 0;
	value = getenv("BROWSER_LAYOUT_PARALLEL_ORDER");
	if (value != NULL) {
		same = strcmp(value, "reverse") == 0;
		forward = strcmp(value, "forward") == 0;
		if (same) {
			order = LAYOUT_ORDER_REVERSE;
		} else if (value[0] != '\0' && !forward) {
			same = strncmp(value, "seed=", 5) == 0;
			if (same)
				value += 5;
			seed = strtoull(value, &end, 10);
			if (end != value && *end == '\0')
				order = LAYOUT_ORDER_SEED;
			else
				seed = 0;
		}
	}

	/* BROWSER_LAYOUT_STYLE_GATE: off, skip, or on (anything else). */
	gate = LAYOUT_GATE_ON;
	value = getenv("BROWSER_LAYOUT_STYLE_GATE");
	if (value != NULL) {
		same = strcmp(value, "off") == 0;
		if (same)
			gate = LAYOUT_GATE_OFF;
		same = strcmp(value, "skip") == 0;
		if (same)
			gate = LAYOUT_GATE_SKIP;
	}

	/* Keeps what was read, the kind last: it says the others are there. */
	portable_atomic_store(&layout_env_gate, gate, PORTABLE_RELAXED);
	portable_atomic_store(&layout_env_seed, seed, PORTABLE_RELAXED);
	portable_atomic_store(&layout_env_order, order, PORTABLE_RELAXED);
	portable_atomic_store(&layout_env_kind, kind, PORTABLE_RELEASE);
	env->kind = (enum layout_parallel_kind)kind;
	env->order = (enum layout_parallel_order_kind)order;
	env->seed = seed;
	env->gate = (enum layout_style_gate)gate;
}

/*
 * Tells the grain of the style's groups.
 */
void
layout_grain_style(
	struct layout_grain *grain)
{
	layout_grain_of(&layout_env_style, "BROWSER_LAYOUT_STYLE_GRAIN", "BROWSER_LAYOUT_STYLE_TASK_US",
	    "BROWSER_LAYOUT_STYLE_GROUP_US", grain);
}

/*
 * Tells the grain of the layout's groups.
 */
void
layout_grain_layout(
	struct layout_grain *grain)
{
	layout_grain_of(&layout_env_layout, "BROWSER_LAYOUT_GRAIN", "BROWSER_LAYOUT_TASK_US", "BROWSER_LAYOUT_GROUP_US",
	    grain);
}

/*
 * Tells whether BROWSER_LAYOUT_GRAIN is 0.
 */
int
layout_grain_layout_zero(void)
{
	int zero;

	/* The environment only: no wake cost is measured. */
	zero = layout_grain_env_read(&layout_env_layout, "BROWSER_LAYOUT_GRAIN", "BROWSER_LAYOUT_TASK_US",
	    "BROWSER_LAYOUT_GROUP_US");
	return zero;
}

/*
 * Groups the tasks of a group into chunks of neighbours and tells whether they are worth forking.
 */
size_t
layout_chunks(
	const uint64_t *est,
	size_t count,
	const struct layout_grain *grain,
	unsigned lanes,
	uint32_t *ends,
	uint32_t *order,
	size_t most)
{
	uint64_t sums[LAYOUT_CHUNKS_MAX];
	uint64_t total;
	uint64_t target;
	uint64_t held;
	uint64_t acc;
	size_t chunks;
	size_t index;
	size_t left;
	size_t right;
	uint32_t keep;

	/* One lane, or fewer than two tasks, runs one after another. */
	if (lanes <= 1U || count < 2U || most == 0U)
		return 0;
	if (most > LAYOUT_CHUNKS_MAX)
		most = LAYOUT_CHUNKS_MAX;

	/* The chunk's least time: the grain's, or an equal share when the grain would make more chunks than most. */
	total = 0;
	for (index = 0; index < count; index++)
		total += est[index];
	target = (total + most - 1U) / most;
	if (target < grain->task_ns)
		target = grain->task_ns;
	if (target == 0U)
		target = 1U;

	/* Neighbours are put together until a chunk reaches the least time; what is left is the last chunk. */
	chunks = 0;
	acc = 0;
	for (index = 0; index < count; index++) {
		acc += est[index];
		if (acc < target)
			continue;
		ends[chunks] = (uint32_t)(index + 1U);
		sums[chunks] = acc;
		chunks++;
		acc = 0;
	}
	if (acc != 0U || (chunks != 0U && ends[chunks - 1U] != (uint32_t)count)) {
		if (chunks == 0U || chunks == most || acc < grain->task_ns) {
			/* The rest is too small, or there is no room for one more chunk: it joins the chunk before it. */
			if (chunks != 0U) {
				ends[chunks - 1U] = (uint32_t)count;
				sums[chunks - 1U] += acc;
			} else {
				ends[0] = (uint32_t)count;
				sums[0] = acc;
				chunks = 1;
			}
		} else {
			ends[chunks] = (uint32_t)count;
			sums[chunks] = acc;
			chunks++;
		}
	}

	/* A single chunk is not worth a fork. */
	if (chunks < 2U)
		return 0;

	/* The chunks from the heaviest, the lower index first among equals (an insertion sort: there are few). */
	for (index = 0; index < chunks; index++)
		order[index] = (uint32_t)index;
	for (left = 1U; left < chunks; left++) {
		keep = order[left];
		held = sums[keep];
		for (right = left; right > 0U; right--) {
			if (sums[order[right - 1U]] >= held)
				break;
			order[right] = order[right - 1U];
		}
		order[right] = keep;
	}

	/* The second heaviest chunk, and what is left after the heaviest, must be worth the fork. */
	if (sums[order[1]] < grain->task_ns)
		return 0;
	if (total - sums[order[0]] < grain->group_ns)
		return 0;

	/* The chunks are worth forking. */
	return chunks;
}

/*
 * Tells how many nanoseconds a unit of weight of a kind of work takes.
 */
uint64_t
layout_kappa(
	enum layout_kappa_kind kind)
{
	uint64_t value;

	/* The moving average, or the first value. */
	value = portable_atomic_load(&layout_kappas[kind], PORTABLE_RELAXED);
	return value;
}

/*
 * Notes the time weight units of weight took.
 */
void
layout_kappa_note(
	enum layout_kappa_kind kind,
	uint64_t ns,
	uint64_t weight)
{
	uint64_t old;
	uint64_t next;

	/* A small weight says too little. */
	if (weight < LAYOUT_KAPPA_WEIGHT_LEAST)
		return;

	/* A quarter of the new unit time and three quarters of the old one; never 0. */
	old = portable_atomic_load(&layout_kappas[kind], PORTABLE_RELAXED);
	next = (3U * old + ns / weight) / 4U;
	if (next == 0U)
		next = 1U;
	portable_atomic_store(&layout_kappas[kind], next, PORTABLE_RELAXED);
}

/* The grain of one kind of groups, from its environment variables or the pool's wake cost. */
static void
layout_grain_of(
	struct layout_grain_env *env,
	const char *zero,
	const char *task,
	const char *group,
	struct layout_grain *grain)
{
	uint64_t cost;
	uint64_t task_ns;
	uint64_t group_ns;
	int none;

	/* No least time at all: every group of two tasks is forked. */
	none = layout_grain_env_read(env, zero, task, group);
	if (none == 1) {
		grain->task_ns = 0;
		grain->group_ns = 0;
		return;
	}

	/*
	 * The multiples of the pool's wake cost.  The cost is measured once for the process and kept; one measured while
	 * the pool was busy (over a millisecond) is used for this pass and measured again by the next.
	 */
	cost = portable_atomic_load(&layout_wake_ns, PORTABLE_RELAXED);
	if (cost == 0) {
		cost = wb_fork_wake_cost();
		if (cost != 0 && cost <= LAYOUT_WAKE_KEEP_NS)
			portable_atomic_store(&layout_wake_ns, cost, PORTABLE_RELAXED);
	}
	grain->task_ns = cost * LAYOUT_GRAIN_TASK_WAKES;
	grain->group_ns = cost * LAYOUT_GRAIN_GROUP_WAKES;

	/* A time the environment asks for replaces the multiple. */
	task_ns = portable_atomic_load(&env->task_ns, PORTABLE_RELAXED);
	if (task_ns != 0)
		grain->task_ns = task_ns;
	group_ns = portable_atomic_load(&env->group_ns, PORTABLE_RELAXED);
	if (group_ns != 0)
		grain->group_ns = group_ns;
}

/* Reads the environment of the grain of one kind of groups, once; tells whether its grain variable is 0. */
static int
layout_grain_env_read(
	struct layout_grain_env *env,
	const char *zero,
	const char *task,
	const char *group)
{
	const char *value;
	uint64_t task_ns;
	uint64_t group_ns;
	int parsed;
	int none;
	int same;

	/* What was read before is given. */
	parsed = portable_atomic_load(&env->state, PORTABLE_ACQUIRE);
	if (parsed >= 0)
		return parsed;
	none = 0;
	value = getenv(zero);
	if (value != NULL) {
		same = strcmp(value, "0") == 0;
		if (same)
			none = 1;
	}
	task_ns = layout_grain_read(task);
	group_ns = layout_grain_read(group);

	/* Keeps what was read, the state last: it says the others are there. */
	portable_atomic_store(&env->task_ns, task_ns, PORTABLE_RELAXED);
	portable_atomic_store(&env->group_ns, group_ns, PORTABLE_RELAXED);
	portable_atomic_store(&env->state, none, PORTABLE_RELEASE);
	return none;
}

/* Reads a least time the environment asks for in microseconds, as nanoseconds (0: not asked for, or not a number). */
static uint64_t
layout_grain_read(
	const char *name)
{
	const char *value;
	char *end;
	uint64_t number;

	/* Only a number counts. */
	value = getenv(name);
	if (value == NULL || value[0] == '\0')
		return 0;
	number = strtoull(value, &end, 10);
	if (*end != '\0')
		return 0;

	/* In nanoseconds. */
	return number * 1000U;
}
