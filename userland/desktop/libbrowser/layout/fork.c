/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout of the items of a container as tasks of a group (fork.h).
 */

#include "layout/fork.h"
#include "base/forkjoin.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <stdlib.h>
#include <string.h>

/* The fewest lanes a check that runs the copies on one thread makes, so that the copies are used where there are no threads. */
#define FORK_COPY_LANES		4U

/* The units of a text box that add one to its weight. */
#define FORK_TEXT_UNITS		32U

static int fork_loop(struct layout_tree *tree, const struct layout_loop *loop);
static void fork_weigh(struct layout_tree *tree);
static uint32_t fork_weight(const struct layout_tree *tree, const struct layout_box *box);
static uint32_t fork_add(uint32_t left, size_t right);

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
 */
int
layout_fork(
	struct layout_tree *tree,
	const struct layout_loop *loop)
{
	int error;

	error = fork_loop(tree, loop);
	return error;
}

/* Runs the items of a loop one after another, up to the first that fails. */
static int
fork_loop(
	struct layout_tree *tree,
	const struct layout_loop *loop)
{
	size_t index;
	int error;

	for (index = 0; index < loop->count; index++) {
		error = loop->run(tree, loop->context, index);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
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
