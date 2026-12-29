/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout of the items of a container as tasks of a group (fork.c): each
 * task lays out its items on a copy of the tree, whose arena and fonts are
 * its lane's, and what the copies counted is added to the tree after the
 * join.  A build is parallel only when the environment asks for it and the
 * pool has threads; otherwise the items are laid out one after another, and
 * what stays of the tree is the same either way.
 *
 * The rule of the lanes' arenas: the caller of a group writes its arena back
 * to its lane before it forks, so that every lane's arena is up to date
 * whenever a task takes it.
 */

#ifndef KEILAND_BROWSER_LAYOUT_FORK_H
#define KEILAND_BROWSER_LAYOUT_FORK_H

#include "base/base.h"
#include "layout/layout.h"
#include "layout/parallel.h"

#include <stddef.h>
#include <stdint.h>

struct layout_lane_cache;

/* What the lanes of a build keep: a lane is a thread that runs tasks, 0 the thread that builds the tree. */
struct layout_lane {
	/* The arena the lane's tasks take boxes' memory from (lane 0's is the tree's own while a group runs). */
	struct wb_arena arena;
	/* The fonts and the glyphs the lane looked up (NULL: no memory for them, the lane does without). */
	struct layout_lane_cache *cache;
	int used;
	/* The records of words kept that the lane's tasks made (struct layout_cuts), moved to the tree as the layout closes. */
	struct layout_cuts *cuts;
};

/* The state of the parallel layout of one build (on the stack of the build). */
struct layout_par {
	struct layout_parallel_env env;
	struct layout_grain grain;
	int grain_ready;
	/* Whether every group is forked, however small (a check, or BROWSER_LAYOUT_GRAIN is 0). */
	int ungated;
	/* The lanes, made by the first group forked (NULL before), and how many. */
	struct layout_lane *lanes;
	unsigned lane_count;
	/* Whether a fork was tried and could not be had (the build goes on on one thread). */
	int refused;
	/* Whether a group ran in the loop being timed on the tree itself (a task has its own mark). */
	int forked;
	uint64_t groups;	/* atomic */
	uint64_t tasks;		/* atomic */
};

/* A loop over the items of a container that may run as a group of tasks. */
struct layout_loop {
	/* The box the items are in. */
	struct layout_box *container;
	size_t count;
	/* The box of an item, and the work on an item: it writes the item, its box, what is below it and the tree it is given only. */
	struct layout_box *(*box_of)(void *context, size_t index);
	int (*run)(struct layout_tree *tree, void *context, size_t index);
	void *context;
};

/* Makes a build's state of its parallel layout and weighs its boxes, when the build is to be parallel; it never fails. */
void layout_par_open(struct layout_par *par, struct layout_tree *tree);

/* Ends the parallel layout of a build: the lanes' memory becomes the tree's.  Does nothing for a serial build. */
void layout_par_close(struct layout_tree *tree);

/*
 * Runs every item of a loop, as tasks of a group when the tree's build is parallel and the items are worth it, and
 * reports the error of the item of the lowest index that failed (0: none).
 */
int layout_fork(struct layout_tree *tree, const struct layout_loop *loop);

#endif
