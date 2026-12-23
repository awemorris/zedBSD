/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout of the items of a container as tasks of a group (fork.h).
 *
 * The group is cut from the items by their weights (fork_weigh) and the time a unit of weight takes
 * (LAYOUT_KAPPA_LAYOUT).  A task runs its items on a copy of the tree: the copy's arena and fonts are the lane's, and
 * the glyphs are looked up through the lane's cache of them.  A task writes its items, their boxes and what is below
 * them, and the copy; what it would have ended of the memory of the containers above its item is left to the caller
 * of the group (layout_memo_touch).  After the join the caller adds what the copies counted to the tree.
 */

#include "layout/fork.h"
#include "base/forkjoin.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "css/css.h"
#include "text/text.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A loop whose items are estimated to take less than this runs on one thread (most loops are this small). */
#define FORK_LEAST_NS		20000ULL

/* The items a group's arrays are kept on the stack for. */
#define FORK_STACK_ITEMS	32U

/*
 * The most a box in a task may be high: a task runs on a thread of the pool, whose stack is small, whatever the depth
 * of the group.  Lower where the address space is small, and the stacks with it.
 */
#define FORK_HEIGHT_MAX		(sizeof(void *) < 8U ? 48U : 64U)

/* The fewest lanes a check that runs the copies on one thread makes, so that the copies are used where there are no threads. */
#define FORK_COPY_LANES		4U

/* The bytes of a block of a lane's arena. */
#define FORK_ARENA_BLOCK	((size_t)16 * 1024)

/* The chunks a group is cut into at most, for each lane and in all. */
#define FORK_CHUNKS_PER_LANE	4U
#define FORK_CHUNKS_MOST	256U

/* The least weight of a loop whose time is measured. */
#define FORK_TIMED_WEIGHT	64U

/* The longest a check that shuffles waits before a task, in nanoseconds. */
#define FORK_SPIN_NS		20000U

/* The units of a text box that add one to its weight. */
#define FORK_TEXT_UNITS		32U

/* The fonts and glyphs a lane keeps of the ones it looked up. */
struct layout_lane_cache {
	struct layout_font_memo fonts[LAYOUT_FONT_MEMO];
	struct text_glyph_l1 glyphs;
};

/* The fields of a tree that hold while a part of it is laid out and are as they were when it ends. */
struct fork_frame {
	const struct wb_vector *floats;
	const struct layout_box *max_content_root;
	size_t float_count;
	layout_unit containing_height;
	layout_unit origin_x;
	layout_unit origin_y;
	int measuring;
	int narrowest;
	int narrowest_level;
	int max_content_level;
	int containing_height_definite;
	int logical_mode;
	int replay_lead;
	int replay_off;
	int in_columns;
};

/* One group of tasks, on the stack of the caller that forked it: what its tasks are given, and what they counted. */
struct fork_group {
	/* The tree the group was forked on, which nobody writes while the group runs. */
	struct layout_tree *tree;
	struct layout_par *par;
	const struct layout_loop *loop;
	/* The indices of the items in the group, and where each chunk of them ends. */
	const uint32_t *items;
	const uint32_t *ends;
	/* The closed fields of the tree when the group was forked (kept for the checks of a tree that traces). */
	struct fork_frame frame;
	/* What the tasks counted (atomic), and whether one of them ended what the containers above the root remember. */
	uint64_t memo_live;
	uint64_t memo_same;
	uint64_t memo_measured;
	uint64_t memo_stretch;
	uint64_t reuse_grafts;
	int touched_above;
};

static void fork_stores(struct layout_tree *tree, const struct layout_loop *loop);
static int fork_loop(struct layout_tree *tree, const struct layout_loop *loop);
static int fork_timed_loop(struct layout_tree *tree, const struct layout_loop *loop, uint64_t total);
static int fork_group(struct layout_tree *tree, const struct layout_loop *loop, int *forked);
static int fork_lanes_make(struct layout_par *par);
static void fork_order_make(const struct layout_par *par, uint64_t key, uint32_t *order, size_t chunks);
static int fork_task(void *context, size_t chunk, unsigned lane_index);
static void fork_join(struct layout_tree *tree, struct fork_group *group);
static int fork_fits(const struct layout_box *box);
static void fork_weigh(struct layout_tree *tree);
static uint32_t fork_weight(const struct layout_tree *tree, const struct layout_box *box);
static uint32_t fork_add(uint32_t left, size_t right);
static uint64_t fork_mix(uint64_t seed, uint64_t key);
static void fork_spin(const struct layout_par *par, uint64_t key);
static void fork_frame_take(struct fork_frame *frame, const struct layout_tree *tree);
static void fork_frame_check(const struct fork_frame *want, const struct layout_tree *have);
static void fork_field_check(const char *name, long long want, long long have);
static void fork_memo_check(const struct layout_tree *tree, const struct layout_box *container);

/*
 * Makes a build's state of its parallel layout.
 */
void
layout_par_open(
	struct layout_par *par,
	struct layout_tree *tree)
{
	unsigned lanes;
	int forced;
	int zero;

	/* A serial build until it is found to be a parallel one. */
	memset(par, 0, sizeof(*par));
	tree->par = NULL;
	layout_parallel_env(&par->env);
	if (par->env.kind == LAYOUT_PARALLEL_OFF)
		return;

	/* A comparison, a profile (whose records one thread keeps) and an empty tree are serial. */
	forced = layout_serial_forced();
	if (forced || tree->construct_profile || tree->root == NULL)
		return;
	lanes = wb_fork_lanes();
	if (par->env.kind == LAYOUT_PARALLEL_SERIAL_COPY && lanes < FORK_COPY_LANES)
		lanes = FORK_COPY_LANES;
	if (lanes <= 1U)
		return;
	par->lane_count = lanes;

	/* A check forks every group, however small. */
	zero = layout_grain_layout_zero();
	if (par->env.kind == LAYOUT_PARALLEL_SHUFFLE || par->env.kind == LAYOUT_PARALLEL_SERIAL_COPY || zero)
		par->ungated = 1;

	/* The weights the groups are cut by; the boxes' height is kept in the stats. */
	fork_weigh(tree);
	wb_stats_max(WB_STAT_LAYOUT_FORK_HEIGHT_MAX, (int64_t)tree->root->task_height);
	tree->par = par;
}

/*
 * Ends the parallel layout of a build.
 */
void
layout_par_close(
	struct layout_tree *tree)
{
	struct layout_par *par;
	uint64_t groups;
	uint64_t tasks;
	unsigned lane;

	par = tree->par;
	if (par == NULL)
		return;

	/*
	 * The memory the lanes took is the tree's: the other lanes' behind lane 1's first, so that the tree's long list of
	 * blocks is walked once.  Lane 0's arena is the tree's own.
	 */
	if (par->lanes != NULL) {
		for (lane = 2U; lane < par->lane_count; lane++)
			wb_arena_adopt(&par->lanes[1].arena, &par->lanes[lane].arena);
		wb_arena_adopt(&tree->arena, &par->lanes[1].arena);
		for (lane = 0; lane < par->lane_count; lane++)
			free(par->lanes[lane].cache);
		free(par->lanes);
		par->lanes = NULL;
	}

	/* What was forked is counted. */
	groups = portable_atomic_load(&par->groups, PORTABLE_RELAXED);
	tasks = portable_atomic_load(&par->tasks, PORTABLE_RELAXED);
	wb_stats_add(WB_STAT_LAYOUT_FORK_GROUPS_COUNT, (int64_t)groups);
	wb_stats_add(WB_STAT_LAYOUT_FORK_TASKS_COUNT, (int64_t)tasks);
	tree->par = NULL;
}

/*
 * Runs every item of a loop.
 *
 * A container's first loop over its items must go through here: it is where the anonymous blocks are given the line
 * stores of the previous tree, before any task runs.
 */
int
layout_fork(
	struct layout_tree *tree,
	const struct layout_loop *loop)
{
	struct layout_par *par;
	struct layout_box *box;
	uint64_t total;
	uint64_t kappa;
	size_t index;
	int forked;
	int error;

	/* The line stores are handed out first, the same way whether the loop is forked or not. */
	fork_stores(tree, loop);

	/* A serial build, one item, a box cut into columns (the cut reads the positions of the flow) or a fork that failed before. */
	par = tree->par;
	if (par == NULL || loop->count < 2U || tree->in_columns > 0 || par->refused) {
		error = fork_loop(tree, loop);
		return error;
	}

	/* The weight of the items; a part of a box cut into columns is laid out with the box, on one thread. */
	total = 0;
	for (index = 0; index < loop->count; index++) {
		box = loop->box_of(loop->context, index);
		if (box->continuation) {
			error = fork_loop(tree, loop);
			return error;
		}
		total += fork_weight(tree, box);
	}

	/* A small loop is not worth a fork (the common way out). */
	kappa = layout_kappa(LAYOUT_KAPPA_LAYOUT);
	if (!par->ungated && total * kappa < FORK_LEAST_NS) {
		error = fork_timed_loop(tree, loop, total);
		return error;
	}

	/*
	 * The grain, read when the first loop worth forking is met (measuring the wake of the pool starts its threads).
	 * The first group is made by the thread that builds the tree, so no other thread reads it before it is here.  A
	 * wake that cannot be measured means no thread can be woken.
	 */
	if (!par->grain_ready) {
		par->grain.task_ns = 0;
		par->grain.group_ns = 0;
		if (!par->ungated) {
			layout_grain_layout(&par->grain);
			if (par->grain.task_ns == 0U && par->grain.group_ns == 0U)
				par->refused = 1;
		}
		par->grain_ready = 1;
		if (par->refused) {
			error = fork_timed_loop(tree, loop, total);
			return error;
		}
	}

	/* The group, or the loop when it is not to be had. */
	error = fork_group(tree, loop, &forked);
	if (forked)
		return error;
	error = fork_timed_loop(tree, loop, total);
	return error;
}

/*
 * Gives the anonymous items of a container built again the line stores the previous tree's anonymous blocks of its
 * element held, in the order of the items (layout_reuse_store): the order a serial layout places their first lines in.
 * Done before the items are laid out, so that no two tasks take from the element's list at once: after it either every
 * anonymous item has a store or the list is spent.
 */
static void
fork_stores(
	struct layout_tree *tree,
	const struct layout_loop *loop)
{
	const struct layout_box *container;
	struct layout_box *box;
	size_t index;

	container = loop->container;
	if (tree->reuse == NULL || tree->reuse_boxes == 0U || container->node == NULL || container->born != tree->serial)
		return;
	for (index = 0; index < loop->count; index++) {
		box = loop->box_of(loop->context, index);
		if (box->node == NULL && box->kind == LAYOUT_ANONYMOUS_BLOCK && box->line_store.base == NULL)
			layout_reuse_store(tree, box);
	}
}

/* Runs the items of a loop one after another, up to the first that fails. */
static int
fork_loop(
	struct layout_tree *tree,
	const struct layout_loop *loop)
{
	struct fork_frame want;
	size_t index;
	int error;

	/* A tree that traces is checked: each item leaves the closed fields of the tree as it found them. */
	memset(&want, 0, sizeof(want));
	if (tree->trace)
		fork_frame_take(&want, tree);
	for (index = 0; index < loop->count; index++) {
		error = loop->run(tree, loop->context, index);
		if (error != 0)
			return error;
		if (tree->trace)
			fork_frame_check(&want, tree);
	}

	/* Succeeded. */
	return 0;
}

/*
 * Runs a loop on one thread and notes how long a unit of its weight took.  A loop in which a group ran is not noted:
 * the group made the clock's time shorter than the work.
 */
static int
fork_timed_loop(
	struct layout_tree *tree,
	const struct layout_loop *loop,
	uint64_t total)
{
	uint64_t began;
	uint64_t took;
	int *mark;
	int was;
	int error;

	/* A loop too light to say anything is not timed. */
	if (total < FORK_TIMED_WEIGHT) {
		error = fork_loop(tree, loop);
		return error;
	}

	/* The mark of a group run while the loop is: the task's, or the build's on the tree itself. */
	mark = &tree->par->forked;
	if (tree->task != NULL)
		mark = &tree->task->forked;
	was = *mark;
	*mark = 0;
	began = wb_os_monotonic_ns();
	error = fork_loop(tree, loop);
	took = wb_os_monotonic_ns() - began;
	if (*mark == 0)
		layout_kappa_note(LAYOUT_KAPPA_LAYOUT, took, total);
	*mark |= was;
	return error;
}

/*
 * Runs a loop as a group of tasks, when its items are worth it.  Sets *forked when the group ran (or was tried): the
 * result is then the loop's.  Kept apart from the serial loop so that a loop that is not forked does not recurse on a
 * frame that holds the group's arrays.
 */
static int
fork_group(
	struct layout_tree *tree,
	const struct layout_loop *loop,
	int *forked)
{
	struct fork_group group;
	struct layout_par *par;
	struct layout_box *box;
	uint64_t est_stack[FORK_STACK_ITEMS];
	uint32_t parts_stack[3U * FORK_STACK_ITEMS];
	uint64_t *est;
	uint32_t *items;
	uint32_t *ends;
	uint32_t *order;
	void *memory;
	uint64_t kappa;
	size_t spares;
	size_t count;
	size_t shorts;
	size_t most;
	size_t chunks;
	size_t index;
	unsigned me;
	int fits;
	int shared;
	int error;

	par = tree->par;
	count = loop->count;
	*forked = 0;

	/* The group's arrays: the items in it, their estimated times, and the chunks' ends and order. */
	memory = NULL;
	est = est_stack;
	items = parts_stack;
	if (count > FORK_STACK_ITEMS) {
		memory = malloc(count * (sizeof(*est) + 3U * sizeof(*items)));
		if (memory == NULL)
			return 0;
		est = memory;
		items = (uint32_t *)(void *)(est + count);
	}
	ends = items + count;
	order = ends + count;

	/* The items low enough for a thread of the pool. */
	kappa = layout_kappa(LAYOUT_KAPPA_LAYOUT);
	shorts = 0;
	for (index = 0; index < count; index++) {
		box = loop->box_of(loop->context, index);
		fits = fork_fits(box);
		if (!fits)
			continue;
		items[shorts] = (uint32_t)index;
		est[shorts] = fork_weight(tree, box) * kappa;
		shorts++;
	}

	/* The chunks; none when they are not worth a fork. */
	most = (size_t)FORK_CHUNKS_PER_LANE * par->lane_count;
	if (most > FORK_CHUNKS_MOST)
		most = FORK_CHUNKS_MOST;
	if (most > shorts)
		most = shorts;
	chunks = layout_chunks(est, shorts, &par->grain, par->lane_count, ends, order, most);
	if (chunks == 0U) {
		free(memory);
		return 0;
	}

	/* The lanes, made by the first group (which only the thread that builds the tree makes). */
	if (par->lanes == NULL) {
		error = fork_lanes_make(par);
		if (error != 0) {
			par->refused = 1;
			free(memory);
			return 0;
		}
	}

	/* The outermost group shares the text system with the lanes for as long as it runs. */
	shared = 0;
	if (tree->task == NULL) {
		error = text_system_share(tree->text, 1);
		if (error != 0) {
			par->refused = 1;
			free(memory);
			return 0;
		}
		shared = 1;
	}
	*forked = 1;

	/* This thread's lane, whose arena is brought up to date before the fork. */
	me = 0;
	if (tree->task != NULL)
		me = tree->task->lane;
	par->lanes[me].arena = tree->arena;

	/* The order the chunks are handed out in: the heaviest first, or the one a check asks for. */
	fork_order_make(par, (uint64_t)loop->container->task_weight * 31U + count + (uint64_t)tree->measuring, order, chunks);

	/* The group, on this stack. */
	memset(&group, 0, sizeof(group));
	group.tree = tree;
	group.par = par;
	group.loop = loop;
	group.items = items;
	group.ends = ends;
	spares = 0;
	if (tree->trace) {
		fork_frame_take(&group.frame, tree);
		fork_memo_check(tree, loop->container);
		spares = layout_reuse_spares_left(tree, loop->container);
	}
	(void)portable_atomic_add_fetch(&par->groups, 1U, PORTABLE_RELAXED);
	(void)portable_atomic_add_fetch(&par->tasks, chunks, PORTABLE_RELAXED);
	error = 0;
	if (par->env.kind == LAYOUT_PARALLEL_SERIAL_COPY) {
		/* A check: the chunks run on this thread, each on a lane of its own, in the order asked for. */
		for (index = 0; index < chunks && error == 0; index++)
			error = fork_task(&group, order[index], order[index] % par->lane_count);
	} else {
		error = wb_fork_run(chunks, order, fork_task, &group, me);
	}

	/* The tasks took nothing from the container's list of line stores: the stores were handed out before. */
	if (tree->trace)
		assert(layout_reuse_spares_left(tree, loop->container) == spares);

	/* This thread's arena is the tree's again, and the text system its own. */
	tree->arena = par->lanes[me].arena;
	if (shared)
		(void)text_system_share(tree->text, 0);
	fork_join(tree, &group);

	/* The items left out of the group, on this thread, in their order: their own loops fork where they can. */
	for (index = 0; index < count && error == 0; index++) {
		box = loop->box_of(loop->context, index);
		fits = fork_fits(box);
		if (!fits)
			error = loop->run(tree, loop->context, index);
	}
	free(memory);
	return error;
}

/* Makes the lanes of a build.  0 or ENOMEM. */
static int
fork_lanes_make(
	struct layout_par *par)
{
	unsigned lane;

	par->lanes = calloc(par->lane_count, sizeof(*par->lanes));
	if (par->lanes == NULL)
		return ENOMEM;
	for (lane = 1U; lane < par->lane_count; lane++)
		wb_arena_init(&par->lanes[lane].arena, FORK_ARENA_BLOCK);
	return 0;
}

/*
 * Puts the order a group's chunks are handed out in as the environment asks: shuffled by the seed (always for a
 * shuffling check, and when the order is a seed), or reversed; the heaviest first is what it was given.  The seed of a
 * group is made of the seed of the environment and the group's key, not of the time or the thread.
 */
static void
fork_order_make(
	const struct layout_par *par,
	uint64_t key,
	uint32_t *order,
	size_t chunks)
{
	uint64_t state;
	uint32_t keep;
	size_t index;
	size_t other;

	/* A shuffle, or a seed: the chunks in a random order that the seed makes. */
	if (par->env.kind == LAYOUT_PARALLEL_SHUFFLE || par->env.order == LAYOUT_ORDER_SEED) {
		for (index = 0; index < chunks; index++)
			order[index] = (uint32_t)index;
		state = fork_mix(par->env.seed, key);
		for (index = chunks - 1U; index > 0U; index--) {
			state = fork_mix(state, index);
			other = (size_t)(state % (index + 1U));
			keep = order[index];
			order[index] = order[other];
			order[other] = keep;
		}
		return;
	}

	/* Backwards. */
	if (par->env.order == LAYOUT_ORDER_REVERSE) {
		for (index = 0; index < chunks / 2U; index++) {
			keep = order[index];
			order[index] = order[chunks - 1U - index];
			order[chunks - 1U - index] = keep;
		}
	}
}

/*
 * A task of a group (wb_fork_task): the items of one chunk, on a copy of the tree, with the lane's arena and caches.
 * A lane runs one task at a time, so its state needs no lock.
 */
static int
fork_task(
	void *context,
	size_t chunk,
	unsigned lane_index)
{
	struct fork_group *group;
	struct layout_lane *lane;
	struct layout_tree copy;
	struct layout_task task;
	struct text_glyph_l1 *glyphs;
	struct text_glyph_l1 *before;
	struct layout_box *box;
	const struct layout_loop *loop;
	uint64_t began;
	uint64_t weight;
	size_t first;
	size_t end;
	size_t index;
	int forbade;
	int error;

	group = context;
	loop = group->loop;
	assert(lane_index < group->par->lane_count);
	lane = &group->par->lanes[lane_index];
	lane->used = 1;

	/* The lane's caches, made by its first task; without memory the lane does without. */
	if (lane->cache == NULL)
		lane->cache = calloc(1, sizeof(*lane->cache));

	/* A check that shuffles waits a little first, so that the chunks do not begin in the order they were handed out in. */
	if (group->par->env.kind == LAYOUT_PARALLEL_SHUFFLE)
		fork_spin(group->par, chunk);
	began = wb_os_monotonic_ns();

	/* The copy of the tree the items are laid out on. */
	copy = *group->tree;
	copy.arena = lane->arena;
	copy.font_memo = NULL;
	glyphs = NULL;
	if (lane->cache != NULL) {
		copy.font_memo = lane->cache->fonts;
		glyphs = &lane->cache->glyphs;
	}
	memset(&task, 0, sizeof(task));
	task.lane = lane_index;
	copy.task = &task;

	/* The lane's glyphs, and no computing of styles (the thread that builds holds the engine). */
	before = text_glyph_l1_enter(glyphs);
	forbade = css_compute_forbid(1);

	/* The chunk's items, from where the chunk before it ended, up to the first that fails. */
	first = 0;
	if (chunk != 0U)
		first = group->ends[chunk - 1U];
	end = group->ends[chunk];
	weight = 0;
	for (index = first; index < end; index++) {
		box = loop->box_of(loop->context, group->items[index]);
		weight += fork_weight(group->tree, box);
	}
	error = 0;
	for (index = first; index < end; index++) {
		task.root = loop->box_of(loop->context, group->items[index]);
		error = loop->run(&copy, loop->context, group->items[index]);
		if (error != 0)
			break;

		/* A tree that traces is checked: the item left the closed fields as they were, and placed nothing. */
		if (copy.trace) {
			fork_frame_check(&group->frame, &copy);
			assert(copy.document_height == group->tree->document_height);
			assert(copy.try_pending == group->tree->try_pending);
			assert(copy.position_pass == group->tree->position_pass);
		}
	}

	/* The thread as it was before the task (a task run by a thread of the pool leaves no mark on it). */
	(void)text_glyph_l1_enter(before);
	(void)css_compute_forbid(forbade);
	lane->arena = copy.arena;

	/* What the copy counted (the counts only grow). */
	(void)portable_atomic_add_fetch(&group->memo_live, (uint64_t)(copy.memo_live - group->tree->memo_live), PORTABLE_RELAXED);
	(void)portable_atomic_add_fetch(&group->memo_same, copy.memo_same - group->tree->memo_same, PORTABLE_RELAXED);
	(void)portable_atomic_add_fetch(&group->memo_measured, copy.memo_measured - group->tree->memo_measured, PORTABLE_RELAXED);
	(void)portable_atomic_add_fetch(&group->memo_stretch, copy.memo_stretch - group->tree->memo_stretch, PORTABLE_RELAXED);
	(void)portable_atomic_add_fetch(&group->reuse_grafts, copy.reuse_grafts - group->tree->reuse_grafts, PORTABLE_RELAXED);
	if (task.touched_above)
		portable_atomic_store(&group->touched_above, 1, PORTABLE_RELAXED);

	/* The time of a unit of weight, unless a group ran inside (which made the time shorter than the work). */
	if (!task.forked)
		layout_kappa_note(LAYOUT_KAPPA_LAYOUT, wb_os_monotonic_ns() - began, weight);

	/*
	 * The error of the lowest chunk that failed is the group's (wb_fork_run).  With a shuffled order, or items left
	 * out of the group, it need not be the one a serial loop reports; the only error today is ENOMEM.
	 */
	return error;
}

/* Adds what a group's tasks counted to the tree it was forked on, once they are done. */
static void
fork_join(
	struct layout_tree *tree,
	struct fork_group *group)
{
	int touched;

	tree->memo_live += (size_t)portable_atomic_load(&group->memo_live, PORTABLE_RELAXED);
	tree->memo_same += portable_atomic_load(&group->memo_same, PORTABLE_RELAXED);
	tree->memo_measured += portable_atomic_load(&group->memo_measured, PORTABLE_RELAXED);
	tree->memo_stretch += portable_atomic_load(&group->memo_stretch, PORTABLE_RELAXED);
	tree->reuse_grafts += portable_atomic_load(&group->reuse_grafts, PORTABLE_RELAXED);

	/* What the tasks stopped at their items: the container and what is above it, once. */
	touched = portable_atomic_load(&group->touched_above, PORTABLE_RELAXED);
	if (touched)
		layout_memo_touch(tree, group->loop->container);

	/* A group ran in the loop being timed. */
	if (tree->task != NULL)
		tree->task->forked = 1;
	else
		tree->par->forked = 1;
}

/* Tells whether a box may go to a thread of the pool: it was weighed, and is not too high for its stack. */
static int
fork_fits(
	const struct layout_box *box)
{
	return box->task_height >= 1U && box->task_height <= FORK_HEIGHT_MAX;
}

/*
 * Weighs every box of a tree: its own weight (one, and one a FORK_TEXT_UNITS units of text) and height, with those of
 * the boxes below it.  A box taken from the previous tree that was weighed there keeps what it has.  Boxes are walked
 * down first, then across, then up to the next of an ancestor, without recursion.
 */
static void
fork_weigh(
	struct layout_tree *tree)
{
	struct layout_box *box;
	struct layout_box *parent;
	uint32_t weight;

	box = tree->root;
	while (box != NULL) {
		if (box->born == tree->serial || box->task_height == 0U) {
			box->task_weight = fork_add(1U, box->text_length / FORK_TEXT_UNITS);
			box->task_height = 1U;
			if (box->first_child != NULL) {
				box = box->first_child;
				continue;
			}
		}

		/* The box is weighed, and so is each ancestor whose last child it ends: each adds to its parent. */
		for (;;) {
			if (box == tree->root)
				return;
			parent = box->parent;
			weight = fork_weight(tree, box);
			parent->task_weight = fork_add(parent->task_weight, weight);
			if (box->task_height + 1U > parent->task_height)
				parent->task_height = box->task_height + 1U;
			if (box->next != NULL)
				break;
			box = parent;
		}
		box = box->next;
	}
}

/* Tells the weight a box stands for in a group: one when the layout of the previous tree is likely to be used for it. */
static uint32_t
fork_weight(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	if (box->born != tree->serial && tree->reuse_sealed_ok)
		return 1U;
	return box->task_weight;
}

/* Adds to a weight, held at the most a weight can be. */
static uint32_t
fork_add(
	uint32_t left,
	size_t right)
{
	if (right > (size_t)(UINT32_MAX - left))
		return UINT32_MAX;
	return left + (uint32_t)right;
}

/* Mixes a seed and a number into a number that has no order to it (a step of splitmix64); it keeps no state. */
static uint64_t
fork_mix(
	uint64_t seed,
	uint64_t key)
{
	uint64_t z;

	z = seed + (key + 1U) * 0x9e3779b97f4a7c15ULL;
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
	return z ^ (z >> 31);
}

/* Waits up to FORK_SPIN_NS, as long as the seed and the number of the task say. */
static void
fork_spin(
	const struct layout_par *par,
	uint64_t key)
{
	uint64_t until;
	uint64_t now;

	/* The pool has no way to yield, so the wait runs the clock. */
	now = wb_os_monotonic_ns();
	until = now + fork_mix(par->env.seed, key) % FORK_SPIN_NS;
	while (now < until)
		now = wb_os_monotonic_ns();
}

/* Keeps the closed fields of a tree. */
static void
fork_frame_take(
	struct fork_frame *frame,
	const struct layout_tree *tree)
{
	frame->floats = tree->floats;
	frame->float_count = 0;
	if (tree->floats != NULL)
		frame->float_count = tree->floats->count;
	frame->max_content_root = tree->max_content_root;
	frame->containing_height = tree->containing_height;
	frame->origin_x = tree->origin_x;
	frame->origin_y = tree->origin_y;
	frame->measuring = tree->measuring;
	frame->narrowest = tree->narrowest;
	frame->narrowest_level = tree->narrowest_level;
	frame->max_content_level = tree->max_content_level;
	frame->containing_height_definite = tree->containing_height_definite;
	frame->logical_mode = tree->logical_mode;
	frame->replay_lead = tree->replay_lead;
	frame->replay_off = tree->replay_off;
	frame->in_columns = tree->in_columns;
}

/* Stops the process when an item left a closed field of the tree other than it found it. */
static void
fork_frame_check(
	const struct fork_frame *want,
	const struct layout_tree *have)
{
	struct fork_frame now;

	fork_frame_take(&now, have);
	fork_field_check("floats", (long long)(uintptr_t)want->floats, (long long)(uintptr_t)now.floats);
	fork_field_check("float count", (long long)want->float_count, (long long)now.float_count);
	fork_field_check("max_content_root", (long long)(uintptr_t)want->max_content_root, (long long)(uintptr_t)now.max_content_root);
	fork_field_check("containing_height", want->containing_height, now.containing_height);
	fork_field_check("origin_x", want->origin_x, now.origin_x);
	fork_field_check("origin_y", want->origin_y, now.origin_y);
	fork_field_check("measuring", want->measuring, now.measuring);
	fork_field_check("narrowest", want->narrowest, now.narrowest);
	fork_field_check("narrowest_level", want->narrowest_level, now.narrowest_level);
	fork_field_check("max_content_level", want->max_content_level, now.max_content_level);
	fork_field_check("containing_height_definite", want->containing_height_definite, now.containing_height_definite);
	fork_field_check("logical_mode", want->logical_mode, now.logical_mode);
	fork_field_check("replay_lead", want->replay_lead, now.replay_lead);
	fork_field_check("replay_off", want->replay_off, now.replay_off);
	fork_field_check("in_columns", want->in_columns, now.in_columns);
}

/* Stops the process when a field is not what it was. */
static void
fork_field_check(
	const char *name,
	long long want,
	long long have)
{
	if (want == have)
		return;
	fprintf(stderr, "layout-fork: %s is %lld after an item, %lld before\n", name, have, want);
	abort();
}

/*
 * Checks, for a tree that holds no record (none made by it, none taken), that none above a container holds either:
 * a task's touch ends early on such a tree, so what is above the items must hold nothing.
 */
static void
fork_memo_check(
	const struct layout_tree *tree,
	const struct layout_box *container)
{
	const struct layout_box *box;

	if (!tree->memo_on || tree->reuse != NULL || tree->memo_live != 0U)
		return;
	for (box = container; box != NULL; box = box->parent)
		assert(box->memo == NULL || !box->memo->valid);
}
