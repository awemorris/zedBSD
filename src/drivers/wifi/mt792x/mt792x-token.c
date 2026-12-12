/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x transmit token table.
 *
 * Token numbers run from 1 to count, so a zeroed field never names a live
 * token.  The free tokens sit on a stack; a token is on the stack exactly
 * when its in-use mark is clear.  The mark is the only authority on whether
 * a token is out: a notice that names a token whose mark is clear (a
 * duplicate, a stale one or a wrong number) frees nothing.
 *
 * Declared in mt792x-token.h.
 */

#include <stddef.h>
#include <stdint.h>
#include <kern/kcrt.h>

#include <uapi/errno.h>

#include "mt792x-token.h"

/*
 * Empties a table of count tokens.
 *
 * Every token is free; the stack is filled so the lowest numbers come out
 * first.
 */
int
drv_mt792x_token_init(
	struct mt792x_token_table *table,
	uint16_t count)
{
	unsigned index;

	/* Refuses a missing table or a count the table cannot hold. */
	if (table == NULL)
		return EINVAL;
	if (count == 0)
		return EINVAL;
	if (count > MT792X_TOKEN_MAX)
		return EINVAL;

	/* Clears every mark and owner, so no token starts out. */
	kern_memset(table, 0, sizeof(*table));
	table->count = count;
	table->free_count = count;

	/* Stacks the tokens with token 1 on top. */
	for (index = 0;
	     index < (unsigned)count;
	     index++)
		table->free_stack[index] = (uint16_t)((unsigned)count - index);

	/* Succeeded: every token is free. */
	return 0;
}

/*
 * Reports how many tokens are free.
 *
 * A missing table has none.
 */
uint16_t
drv_mt792x_token_free_count(
	const struct mt792x_token_table *table)
{
	/* A missing table has no free token. */
	if (table == NULL)
		return 0;

	/* Reports the size of the free stack. */
	return table->free_count;
}

/*
 * Hands out a free token for one frame.
 *
 * Only a token off the free stack is handed out, and its in-use mark and
 * owner are set before the caller learns its number, so its buffer is never
 * written for two frames at once.
 */
int
drv_mt792x_token_alloc(
	struct mt792x_token_table *table,
	const struct mt792x_token_owner *owner,
	uint16_t *token)
{
	uint16_t number;

	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (owner == NULL)
		return EINVAL;
	if (token == NULL)
		return EINVAL;

	/* Refuses when every token is out. */
	if (table->free_count == 0)
		return ENOBUFS;

	/* Takes the token on top of the free stack. */
	table->free_count--;
	number = table->free_stack[table->free_count];

	/* Marks the token as out and records whose frame it carries. */
	table->in_use[number - 1U] = 1;
	table->owner[number - 1U] = *owner;

	/* Reports the token. */
	*token = number;

	/* Succeeded: the token is out until a notice returns it. */
	return 0;
}

/*
 * Takes back the token a TX-free notice named.
 *
 * The in-use mark is cleared before the token goes back on the stack, so a
 * token returns once however many notices name it.
 */
int
drv_mt792x_token_release(
	struct mt792x_token_table *table,
	uint16_t token,
	struct mt792x_token_owner *owner)
{
	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (owner == NULL)
		return EINVAL;

	/* Refuses a number that names no token of this table. */
	if (token == 0)
		return ERANGE;
	if (token > table->count)
		return ERANGE;

	/* Refuses a token that is not out: a duplicate or stale notice. */
	if (table->in_use[token - 1U] == 0)
		return ENOENT;

	/* Clears the mark first, so a repeat of this notice finds the token free. */
	table->in_use[token - 1U] = 0;

	/* Hands the owner back and forgets it. */
	*owner = table->owner[token - 1U];
	kern_memset(&table->owner[token - 1U], 0, sizeof(table->owner[token - 1U]));

	/* Puts the token on the free stack. */
	table->free_stack[table->free_count] = token;
	table->free_count++;

	/* Succeeded: the token is free and *owner says whose frame it carried. */
	return 0;
}

/*
 * Counts the tokens out whose frame has the TID.
 *
 * The block-ack preparation waits until the count is 0.
 */
uint16_t
drv_mt792x_token_count_tid(
	const struct mt792x_token_table *table,
	uint8_t tid)
{
	unsigned index;
	unsigned count;

	/* A missing table has no token out. */
	if (table == NULL)
		return 0;

	/* Counts the tokens that are out and carry a frame of this TID. */
	count = 0;
	for (index = 0;
	     index < (unsigned)table->count;
	     index++) {
		if (table->in_use[index] == 0)
			continue;
		if (table->owner[index].tid != tid)
			continue;

		count++;
	}

	/* Reports the number of frames of this TID still out. */
	return (uint16_t)count;
}

/*
 * Finds when the oldest token still out was queued.
 *
 * The watchdog compares this with the clock to find a notice that never came.
 */
int
drv_mt792x_token_oldest(
	const struct mt792x_token_table *table,
	uint64_t *queued_ticks)
{
	unsigned index;
	int found;
	uint64_t oldest;

	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (queued_ticks == NULL)
		return EINVAL;

	/* Looks for the smallest queued tick among the tokens that are out. */
	found = 0;
	oldest = 0;
	for (index = 0;
	     index < (unsigned)table->count;
	     index++) {
		if (table->in_use[index] == 0)
			continue;

		if (found == 0 || table->owner[index].queued_ticks < oldest) {
			oldest = table->owner[index].queued_ticks;
			found = 1;
		}
	}

	/* Reports that no token is out. */
	if (found == 0)
		return ENOENT;

	/* Reports the oldest queue time. */
	*queued_ticks = oldest;

	/* Succeeded: *queued_ticks is the age of the oldest token out. */
	return 0;
}

/*
 * Takes back one token still out, at the end of an epoch.
 *
 * Called only after the device has stopped, so no notice can name the token
 * any more; it goes back to the free stack without a report.
 */
int
drv_mt792x_token_drain_next(
	struct mt792x_token_table *table,
	uint16_t *token,
	struct mt792x_token_owner *owner)
{
	unsigned index;

	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (token == NULL)
		return EINVAL;
	if (owner == NULL)
		return EINVAL;

	/* Finds the lowest-numbered token that is out. */
	for (index = 0;
	     index < (unsigned)table->count;
	     index++) {
		if (table->in_use[index] != 0)
			break;
	}

	/* Reports that no token is left out. */
	if (index >= (unsigned)table->count)
		return ENOENT;

	/* Clears the mark, hands the owner back and forgets it. */
	table->in_use[index] = 0;
	*owner = table->owner[index];
	kern_memset(&table->owner[index], 0, sizeof(table->owner[index]));

	/* Puts the token on the free stack and reports its number. */
	*token = (uint16_t)(index + 1U);
	table->free_stack[table->free_count] = (uint16_t)(index + 1U);
	table->free_count++;

	/* Succeeded: one more token is back. */
	return 0;
}
