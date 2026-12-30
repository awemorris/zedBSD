/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculations made, kept newest first and saved in a file of a folder so
 * that they outlive the window.
 */

#ifndef CALCULATOR_HISTORY_H
#define CALCULATOR_HISTORY_H

#include "angle.h"
#include "expression.h"
#include "number.h"

#include <stdint.h>

/* The most calculations kept. */
#define CALC_HISTORY_MAX	200

/* The room of the folder's path. */
#define CALC_HISTORY_PATH	1024

/* One calculation. */
struct calc_history_entry {
	int64_t when;			/* Seconds since 1970. */
	enum number_angle unit;
	struct calc_expression expression;
	struct number answer;
	int added;			/* The file does not have it yet. */
};

/*
 * The calculations made, the newest first, and what changed since the file was
 * last read.  About 400 KB: kept in static storage or from calloc.
 */
struct calc_history {
	struct calc_history_entry entries[CALC_HISTORY_MAX];
	int count;
	char folder[CALC_HISTORY_PATH];		/* "" when nothing is kept. */
	int locked;				/* The file is not one of ours: never written. */
	int changed;				/* There is something to write. */
	int cleared;				/* Everything the file has is to go. */
	uint64_t removed[CALC_HISTORY_MAX];	/* The marks of the lines to take out of the file. */
	int removed_count;
};

/* Starts a history kept in a folder that exists ("" keeps none), with what its file has.  Returns 0 or an errno value. */
int calc_history_open(struct calc_history *history, const char *folder);

/* Adds a calculation as the newest. */
void calc_history_add(struct calc_history *history, int64_t when, enum number_angle unit, const struct calc_expression *expression, const struct number *answer);

/* Takes one away, or all. */
void calc_history_remove(struct calc_history *history, int index);
void calc_history_clear(struct calc_history *history);

/* Brings the file and the memory together, when changed.  Returns 0 or an errno value. */
int calc_history_save(struct calc_history *history);

/* Leaves the file with no calculation, keeping the memory's.  Returns 0 or an errno value. */
int calc_history_forget_file(struct calc_history *history);

/*
 * Keeps the history in folder from now on ("" keeps none).  With a folder,
 * everything the memory holds is to be written again.  Returns 0 or an errno
 * value.
 */
int calc_history_keep(struct calc_history *history, const char *folder);

#endif
