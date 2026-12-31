/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The counting of the bytes IndexedDB keeps against its limits
 * (storage/indexed-room.h).
 */

#include "storage/indexed-room.h"

#include "storage/indexed-io.h"

/*
 * Counts bytes as open.
 */
int
wb_idb_room_take(
	struct wb_idb_room *room,
	uint64_t bytes)
{
	struct wb_idb_budget *budget;
	uint64_t site;
	uint64_t free_bytes;

	/* The site's own limit comes first: no other site's bytes would help. */
	budget = room->budget;
	site = wb_idb_room_add(room->settled, room->open);
	if (site > room->limit || bytes > room->limit - site) {
		budget->short_by = 0;
		return WB_IDB_FULL;
	}

	/* The limit of every site together; what is missing is noted. */
	free_bytes = wb_idb_room_less(budget->limit, budget->used);
	if (budget->used > budget->limit || bytes > free_bytes) {
		budget->short_by = wb_idb_room_add(wb_idb_room_less(budget->used, budget->limit), wb_idb_room_less(bytes, free_bytes));
		return WB_IDB_FULL;
	}

	/* Counts it. */
	room->open = wb_idb_room_add(room->open, bytes);
	budget->used = wb_idb_room_add(budget->used, bytes);

	/* Succeeded: the bytes are open. */
	return WB_IDB_OK;
}

/*
 * Takes open bytes back.
 */
void
wb_idb_room_give(
	struct wb_idb_room *room,
	uint64_t bytes)
{
	uint64_t taken;

	/* No more than is open. */
	taken = bytes;
	if (taken > room->open)
		taken = room->open;

	/* From the site and from the budget. */
	room->open -= taken;
	room->budget->used = wb_idb_room_less(room->budget->used, taken);
}

/*
 * Moves open bytes to settled.
 */
void
wb_idb_room_land(
	struct wb_idb_room *room,
	uint64_t bytes)
{
	uint64_t landed;

	/* No more than is open; the budget's sum does not change. */
	landed = bytes;
	if (landed > room->open)
		landed = room->open;
	room->open -= landed;
	room->settled = wb_idb_room_add(room->settled, landed);
}

/*
 * Replaces the settled bytes of a site.
 */
void
wb_idb_room_settle(
	struct wb_idb_room *room,
	uint64_t settled)
{
	struct wb_idb_budget *budget;

	/* The budget loses the old count and gains the new one. */
	budget = room->budget;
	budget->used = wb_idb_room_add(wb_idb_room_less(budget->used, room->settled), settled);
	room->settled = settled;
}

/*
 * Adds two counts.
 */
uint64_t
wb_idb_room_add(
	uint64_t left,
	uint64_t right)
{
	/* A sum past the largest number stays at it. */
	if (right > UINT64_MAX - left)
		return UINT64_MAX;

	/* Succeeded: the sum. */
	return left + right;
}

/*
 * Takes a count from another.
 */
uint64_t
wb_idb_room_less(
	uint64_t from,
	uint64_t bytes)
{
	/* No count goes below zero. */
	if (bytes > from)
		return 0;

	/* Succeeded: what is left. */
	return from - bytes;
}
