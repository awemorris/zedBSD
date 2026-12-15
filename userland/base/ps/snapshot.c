/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The snapshot of the processes the ps report is made from.
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "snapshot.h"

/* How many processes the first space holds; each growth doubles it. */
#define PS_SNAPSHOT_FIRST_CAPACITY	256U

/*
 * The function that gets and grows the space.
 *
 * It is a variable only so that the host check can make it fail.
 */
static void *(*ps_snapshot_realloc)(void *, size_t) = realloc;

static int ps_snapshot_grow(struct ps_snapshot *s);

/* Takes every process into a snapshot. */
int
ps_snapshot_take(
	struct ps_snapshot *s,
	ps_snapshot_next_function next,
	void *context)
{
	struct ps_process *process;
	int32_t cursor;
	int error;

	/* Starts with nothing. */
	s->items = NULL;
	s->count = 0;
	s->capacity = 0;

	/* Asks for each process after the one before, until there is none. */
	cursor = -1;
	for (;;) {
		/* Makes room for one more. */
		if (s->count == s->capacity) {
			error = ps_snapshot_grow(s);
			if (error != 0)
				goto failed;
		}
		process = &s->items[s->count];
		memset(process, 0, sizeof(*process));
		error = next(context, cursor, process);
		if (error == ENOENT)
			break;
		if (error != 0)
			goto failed;

		/* Keeps the process. */
		cursor = process->info.pid;
		s->count++;
	}

	/* Succeeded: the snapshot holds every process. */
	return 0;

failed:
	/* Gives back what was taken, so that a failed snapshot holds nothing. */
	ps_snapshot_free(s);
	return error;
}

/* Frees what a snapshot holds. */
void
ps_snapshot_free(
	struct ps_snapshot *s)
{
	free(s->items);
	s->items = NULL;
	s->count = 0;
	s->capacity = 0;
}

/*
 * Doubles the space of a snapshot (or makes the first one), keeping what it
 * holds.  Returns 0, EOVERFLOW when the new size cannot be counted, or
 * ENOMEM when the space cannot be had.
 */
static int
ps_snapshot_grow(
	struct ps_snapshot *s)
{
	struct ps_process *items;
	size_t capacity;

	/* Works out the new count of processes. */
	if (s->capacity == 0) {
		capacity = PS_SNAPSHOT_FIRST_CAPACITY;
	} else {
		if (s->capacity > SIZE_MAX / 2U)
			return EOVERFLOW;
		capacity = s->capacity * 2U;
	}

	/* Refuses a size that cannot be counted. */
	if (capacity > SIZE_MAX / sizeof(*items))
		return EOVERFLOW;

	/* Gets the space; the processes taken so far move with it. */
	items = ps_snapshot_realloc(s->items, capacity * sizeof(*items));
	if (items == NULL)
		return ENOMEM;
	s->items = items;
	s->capacity = capacity;

	/* Succeeded. */
	return 0;
}
