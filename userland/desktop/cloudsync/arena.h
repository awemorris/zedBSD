/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A place for many small records and texts that live as long as the cloud tree
 * does: pieces of one mebibyte, filled from the front.
 *
 * A record is named by a number from 1 on and a text by another number, so a
 * link takes four bytes.  A piece never moves: a pointer to a record and the
 * bytes of a text stay good until that record or that text is given back.  What
 * is given back is used again for the next of the same size; memory goes back to
 * the system only when the whole place is freed.  Nothing here is locked; the
 * caller holds the tree's lock.
 */

#ifndef CLOUDSYNC_ARENA_H
#define CLOUDSYNC_ARENA_H

#include <stddef.h>
#include <stdint.h>

#define CL_ARENA_PIECE	(1024U * 1024U)

struct cl_arena;

int cl_arena_new(size_t record, struct cl_arena **arena);	/* record: bytes of one, 16 to 4096; EINVAL, ENOMEM */
int cl_arena_take(struct cl_arena *arena, uint32_t *number);	/* a record of zeroes; ENOMEM */
void cl_arena_give(struct cl_arena *arena, uint32_t number);	/* 0: nothing. Its bytes 4 to 15 read as zeroes until it is taken again */
void *cl_arena_at(const struct cl_arena *arena, uint32_t number);	/* NULL: 0, or a number never taken */
uint32_t cl_arena_last(const struct cl_arena *arena);		/* the largest number ever taken */
int cl_arena_text(struct cl_arena *arena, const char *text, uint32_t *number);	/* a copy; NULL is 0 and "" is 1; EMSGSIZE: no piece holds it; ENOMEM */
const char *cl_arena_read(const struct cl_arena *arena, uint32_t number);	/* NULL for 0 */
void cl_arena_drop(struct cl_arena *arena, uint32_t number);	/* 0 and 1: nothing */
void cl_arena_free(struct cl_arena *arena);			/* NULL: nothing */

#endif
