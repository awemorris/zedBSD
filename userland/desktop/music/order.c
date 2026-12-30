/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Music's queue: the songs of the list a song was started from, in the
 * order they play.
 *
 * The queue keeps the list's order as it was taken and the playing order:
 * the same, or mixed (Fisher-Yates) with the song playing kept first.
 * Repeating one song, all of the queue or nothing decides what follows the
 * end of a song and of the queue.  The queue knows songs only by their
 * indexes: it touches neither the view nor the player, and follows a
 * collection read again by a map from the old indexes to the new.
 */

#include "music.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int order_room(struct mu_order *order, size_t count);
static void order_mix(struct mu_order *order, size_t first);
static uint32_t order_random(struct mu_order *order);
static size_t order_find(const size_t *songs, size_t count, size_t song);

/*
 * Makes the queue of a list's songs, to play from one of them; a song the
 * list does not have is a queue of its own.  Returns 0 or ENOMEM (the
 * queue then empty).
 */
int
mu_order_set(
	struct mu_order *order,
	const size_t *indices,
	size_t count,
	size_t song)
{
	size_t place;
	size_t first;
	int error;

	/* The list, or the song alone. */
	place = order_find(indices, count, song);
	if (place == count) {
		indices = &song;
		count = 1U;
		place = 0U;
	}

	/* Room for it. */
	error = order_room(order, count);
	if (error != 0) {
		order->count = 0U;
		order->at = 0U;
		return error;
	}

	/* Both orders as the list has it, at the song. */
	memcpy(order->base, indices, count * sizeof(*order->base));
	memcpy(order->songs, indices, count * sizeof(*order->songs));
	order->count = count;
	order->at = place;

	/* Mixed: the song first, the others after it. */
	if (order->shuffle && count > 1U) {
		first = order->songs[0];
		order->songs[0] = order->songs[place];
		order->songs[place] = first;
		order->at = 0U;
		order_mix(order, 1U);
	}

	/* Succeeded: the queue is made. */
	return 0;
}

/*
 * Moves through the queue and gives the song there; by_user tells the user
 * pressed Next or Previous (or a song could not play) rather than a song
 * reaching its end.  Returns 0, or ENOENT past either end.
 */
int
mu_order_step(
	struct mu_order *order,
	int step,
	int by_user,
	size_t *song)
{
	long target;
	size_t last;
	size_t other;
	size_t first;

	/* An empty queue has nothing. */
	if (order->count == 0U)
		return ENOENT;

	/* A song at its end repeats itself. */
	if (!by_user && step > 0 && order->repeat == MU_REPEAT_ONE && order->at < order->count) {
		*song = order->songs[order->at];
		return 0;
	}

	/* Before the start there is nothing. */
	target = (long)order->at + step;
	if (target < 0)
		return ENOENT;

	/* Past the end: the start again when all repeats, mixed anew when mixed, the last song not first. */
	if ((size_t)target >= order->count) {
		if (order->repeat != MU_REPEAT_ALL)
			return ENOENT;
		last = order->songs[order->count - 1U];
		if (order->shuffle && order->count > 1U) {
			order_mix(order, 0U);
			if (order->songs[0] == last) {
				other = 1U + order_random(order) % (order->count - 1U);
				first = order->songs[0];
				order->songs[0] = order->songs[other];
				order->songs[other] = first;
			}
		}
		target = (long)((size_t)target % order->count);
	}

	/* Succeeded: the song there. */
	order->at = (size_t)target;
	*song = order->songs[order->at];
	return 0;
}

/*
 * Mixes the queue (the song playing kept first) or puts it back in the
 * list's order (at the song playing).  A queue of one song or none keeps
 * its order.
 */
void
mu_order_shuffle(
	struct mu_order *order,
	int on)
{
	size_t current;
	size_t first;

	/* Kept for the queues to come. */
	order->shuffle = on != 0;

	/* Nothing to move. */
	if (order->count < 2U)
		return;

	/* The song playing (or the last, past the end). */
	if (order->at >= order->count)
		order->at = order->count - 1U;
	current = order->songs[order->at];

	/* Back to the list's order, at that song. */
	if (!order->shuffle) {
		memcpy(order->songs, order->base, order->count * sizeof(*order->songs));
		order->at = order_find(order->songs, order->count, current);
		return;
	}

	/* That song first, the others mixed after it. */
	first = order->songs[0];
	order->songs[0] = current;
	order->songs[order->at] = first;
	order->at = 0U;
	order_mix(order, 1U);
}

/*
 * Follows a collection read again: map[old] is a song's new index, or
 * MU_ORDER_GONE when it went (an index of count or more is gone too).  The
 * songs gone leave the queue; the place stays at the song playing, or at
 * the first one left after it.
 */
void
mu_order_renumber(
	struct mu_order *order,
	const size_t *map,
	size_t count)
{
	size_t index;
	size_t kept;
	size_t place;
	size_t song;

	/* The playing order, the place counting only what stays before it. */
	kept = 0U;
	place = 0U;
	for (index = 0U; index < order->count; index++) {
		if (index == order->at)
			place = kept;
		song = order->songs[index];
		if (song >= count || map[song] == MU_ORDER_GONE)
			continue;
		order->songs[kept] = map[song];
		kept++;
	}

	/* Past the end stays past the end. */
	if (order->at >= order->count)
		place = kept;

	/* The list's order. */
	kept = 0U;
	for (index = 0U; index < order->count; index++) {
		song = order->base[index];
		if (song >= count || map[song] == MU_ORDER_GONE)
			continue;
		order->base[kept] = map[song];
		kept++;
	}

	/* What is left. */
	order->count = kept;
	order->at = place;
}

/*
 * Frees the queue (its switches and its seed stay).
 */
void
mu_order_release(
	struct mu_order *order)
{
	/* The two orders. */
	free(order->songs);
	free(order->base);
	order->songs = NULL;
	order->base = NULL;
	order->room = 0U;
	order->count = 0U;
	order->at = 0U;
}

/* Makes room for a queue of count songs. */
static int
order_room(
	struct mu_order *order,
	size_t count)
{
	size_t *songs;
	size_t *base;

	/* Room enough. */
	if (count <= order->room)
		return 0;

	/* Both orders grow together. */
	songs = realloc(order->songs, count * sizeof(*songs));
	if (songs == NULL)
		return ENOMEM;
	order->songs = songs;
	base = realloc(order->base, count * sizeof(*base));
	if (base == NULL)
		return ENOMEM;
	order->base = base;

	/* Succeeded: room is made. */
	order->room = count;
	return 0;
}

/* Mixes the playing order from a place to its end (Fisher-Yates). */
static void
order_mix(
	struct mu_order *order,
	size_t first)
{
	size_t index;
	size_t other;
	size_t song;

	/* Each place from the end takes one of the songs not yet placed. */
	for (index = order->count; index > first + 1U; index--) {
		other = first + order_random(order) % (index - first);
		song = order->songs[index - 1U];
		order->songs[index - 1U] = order->songs[other];
		order->songs[other] = song;
	}
}

/* The next number of the queue's generator (xorshift). */
static uint32_t
order_random(
	struct mu_order *order)
{
	uint32_t value;

	/* A seed of zero would stay zero. */
	value = order->seed;
	if (value == 0U)
		value = 0x9e3779b9U;

	/* Succeeded: the next state is the number. */
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	order->seed = value;
	return value;
}

/* The place of a song in a list, or count when it is not there. */
static size_t
order_find(
	const size_t *songs,
	size_t count,
	size_t song)
{
	size_t index;

	/* The first place it has. */
	for (index = 0U; index < count; index++) {
		if (songs[index] == song)
			break;
	}

	/* Succeeded: the place, or count. */
	return index;
}
