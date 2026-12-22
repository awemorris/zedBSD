/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The measuring of the layout (BROWSER_LAYOUT_PAR_PROFILE=1): where the time
 * of a build goes and how large the independent parts of the box tree are,
 * which is what tells whether laying out parts of the tree on several threads
 * would pay.  Off (the default), every call here is a test of one flag.
 *
 * With it on, a flex or grid container writes one line on standard error as
 * its layout ends (its place in the tree, its items, the weight and height of
 * their subtrees, and the time of each of its phases), and a build writes one
 * line of its own (the time of its stages, the memory of its arena, the stack
 * it used, the histograms of the sizes of the parts).  The times leave out the
 * time the measuring itself takes (the clock of the profile stands still while
 * it works), so the lines of nested containers add up.  A build also writes a line of the parts of
 * the building of its boxes (the styles kept, committed or computed, the boxes, the texts, the images, the
 * pseudo-elements, the fix-ups) and of the parts of the cascade; those times are the process's clock as it is,
 * as they are only compared with the build's.  The profile is of the
 * layout that runs on one thread: its records are statics.
 *
 * The phases of a flex container are its items' base sizes (M1), their
 * automatic minimums (M2), their layout at the flexed size (L) and their
 * stretch across the line (S); a grid container has its columns' sizing
 * (which measures the items), L, its rows' sizing and S.  A phase's time
 * includes the layout of everything below the items.
 */

#ifndef KEILAND_BROWSER_LAYOUT_PROFILE_H
#define KEILAND_BROWSER_LAYOUT_PROFILE_H

#include <stddef.h>
#include <stdint.h>

struct css_cascade_times;
struct layout_box;
struct layout_tree;

/* The kinds of container a record is of. */
enum layout_profile_kind {
	LAYOUT_PROFILE_FLEX,
	LAYOUT_PROFILE_GRID
};

/* The phases of a container's layout (a flex container has the first four, a grid container the last four). */
enum layout_profile_phase {
	LAYOUT_PROFILE_M1,
	LAYOUT_PROFILE_M2,
	LAYOUT_PROFILE_L,
	LAYOUT_PROFILE_S,
	LAYOUT_PROFILE_COLUMNS,
	LAYOUT_PROFILE_ROWS,
	LAYOUT_PROFILE_PHASES
};

/* One container's record while it is laid out. */
struct layout_profile;

/* Tells whether the profile is on (BROWSER_LAYOUT_PAR_PROFILE is 1), read once. */
int layout_profile_on(void);

/*
 * The time in microseconds: the engine's clock less the time the measuring has taken
 * (the clock itself when the profile is off), so that the stages of a build can be
 * timed with it.
 */
int64_t layout_profile_now(void);

/*
 * Starts a build's measuring (before its boxes are built): the stack to watch is
 * marked from here, and the counters of the build are cleared.
 */
void layout_profile_build_begin(void);

/* Ends the building of the boxes and starts the layout proper (the stack each used is told apart). */
void layout_profile_layout_begin(void);

/*
 * Ends a build's measuring and writes its line: the microseconds of its stages
 * (the boxes built, the first pass, the root's absolute places, the second pass,
 * the rest), the tree it made, and its arena.
 */
void layout_profile_build_end(const struct layout_tree *tree, int64_t build_us, int64_t pass1_us, int64_t absolute_us, int64_t pass2_us, int64_t post_us);

/* Starts a container's record (NULL when the profile is off). */
struct layout_profile *layout_profile_begin(const struct layout_tree *tree, const struct layout_box *box, enum layout_profile_kind kind);

/* Counts an item of the container: the size of its subtree. */
void layout_profile_item(struct layout_profile *profile, const struct layout_box *item);

/* Gives the shape of the container's lines (flex: lines) or tracks (grid: columns and rows). */
void layout_profile_shape(struct layout_profile *profile, size_t first, size_t second);

/* Gives the record of the container whose layout is under way (NULL when there is none or the profile is off). */
struct layout_profile *layout_profile_current(void);

/* Reads the clock for a task of a phase (one item's) that starts now (0 when the profile is off). */
int64_t layout_profile_start(struct layout_profile *profile);

/* Ends the task: adds the time since start to a phase of the container. */
void layout_profile_add(struct layout_profile *profile, enum layout_profile_phase phase, int64_t start);

/* Ends a container's record: writes its line, and adds its times to the process's counters when no container encloses it. */
void layout_profile_end(struct layout_profile *profile, int error);

/* The parts of the building of the boxes the construct line tells. */
enum layout_construct_part {
	LAYOUT_CONSTRUCT_AHEAD,		/* layout_ahead_run */
	LAYOUT_CONSTRUCT_KEPT,		/* styles the walk was given from the kept ones */
	LAYOUT_CONSTRUCT_COMMIT,	/* styles computed ahead and committed */
	LAYOUT_CONSTRUCT_MISS,		/* styles the walk computed itself */
	LAYOUT_CONSTRUCT_REUSE,		/* layout_reuse_take */
	LAYOUT_CONSTRUCT_BOX,		/* box_new of an element, with layout_reuse_expand */
	LAYOUT_CONSTRUCT_TEXT,		/* box_new of a text */
	LAYOUT_CONSTRUCT_IMAGE,		/* the image lookups */
	LAYOUT_CONSTRUCT_PSEUDO,	/* ::before, ::after, ::details-content, ::first-letter, ::first-line */
	LAYOUT_CONSTRUCT_FIX,		/* box_fix_children */
	LAYOUT_CONSTRUCT_PARTS
};

/* The monotonic clock in nanoseconds for a part that starts now (0 when the profile is off). */
int64_t layout_profile_construct_start(void);

/* Adds the time since start to a part, and one to its count (nothing when the profile is off). */
void layout_profile_construct_add(enum layout_construct_part part, int64_t start);

/* Where the cascades of the build add their times (NULL when the profile is off). */
struct css_cascade_times *layout_profile_cascade_times(void);

/* Notes the tree's number and the way the styles are given (a layout_ahead_mode) for the construct line, which layout_profile_build_end writes. */
void layout_profile_construct_note(uint64_t tree, int mode);

#endif
