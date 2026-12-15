/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x transmit token table.
 *
 * A token number is (generation << MT792X_TOKEN_SLOT_BITS) | slot.  The
 * slot names the buffer; the generation counts the slot's hand-outs, so a
 * notice for an earlier hand-out of a slot that has since been handed out
 * again names a different number from the one now out.  The free slots sit
 * in a circular queue: a slot is handed out from the head and put back at the
 * tail, so a slot that came back is reused only after every slot that was
 * free before it.  A slot's in-use mark is the authority on whether it is
 * out; the queue holds exactly the slots whose mark is clear.
 *
 * Declared in mt792x-token.h.
 */

#include <stddef.h>
#include <stdint.h>
#include <drivers/kapi/kcrt.h>

#include <uapi/errno.h>

#include "mt792x-token.h"

/* Bit 15 of a token number, which the chip's 15-bit MSDU ID never carries. */
#define TOKEN_BIT15 0x8000U

/* The mask of the generation once it has been shifted down to bit 0. */
#define TOKEN_GENERATION_MASK 0x3fU

static int token_split(const struct mt792x_token_table *table, uint16_t token, uint16_t *slot, uint8_t *generation);
static int token_check(const struct mt792x_token_table *table, uint16_t token, uint16_t *slot);
static void token_queue_push(struct mt792x_token_table *table, uint16_t slot);
static uint16_t token_queue_pop(struct mt792x_token_table *table);

/*
 * Empties a table of count slots.
 *
 * Every slot is free, queued in the order 0, 1, ..., count - 1.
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

	/* Clears every mark, generation and owner, so no slot starts out. */
	kern_memset(table, 0, sizeof(*table));
	table->count = count;
	table->free_count = count;
	table->free_head = 0;

	/* Queues the slots with slot 0 at the head. */
	for (index = 0;
	     index < (unsigned)count;
	     index++)
		table->free_queue[index] = (uint16_t)index;

	/* Succeeded: every slot is free. */
	return 0;
}

/*
 * Reports how many slots are free.
 *
 * A missing table has none.
 */
uint16_t
drv_mt792x_token_free_count(
	const struct mt792x_token_table *table)
{
	/* A missing table has no free slot. */
	if (table == NULL)
		return 0;

	/* Reports the length of the free queue. */
	return table->free_count;
}

/*
 * Hands out the free slot at the head of the queue for one frame.
 *
 * The slot's mark, generation and owner are set before the caller learns the
 * token, so its buffer is never written for two frames at once.
 */
int
drv_mt792x_token_alloc(
	struct mt792x_token_table *table,
	const struct mt792x_token_owner *owner,
	uint16_t *token)
{
	uint16_t slot;
	uint8_t generation;

	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (owner == NULL)
		return EINVAL;
	if (token == NULL)
		return EINVAL;

	/* Refuses when every slot is out. */
	if (table->free_count == 0)
		return ENOBUFS;

	/* Takes the slot at the head of the free queue. */
	slot = token_queue_pop(table);

	/* Advances the slot's generation; the one after the last is 1, never 0. */
	generation = table->generation[slot];
	if (generation >= MT792X_TOKEN_GENERATION_LAST)
		generation = 1;
	else
		generation = (uint8_t)(generation + 1U);
	table->generation[slot] = generation;

	/* Marks the slot as out and records whose frame it carries. */
	table->in_use[slot] = 1;
	table->owner[slot] = *owner;

	/* Reports the token number of this hand-out. */
	*token = (uint16_t)(((unsigned)generation << MT792X_TOKEN_SLOT_BITS) | (unsigned)slot);

	/* Succeeded: the slot is out until a notice returns it. */
	return 0;
}

/*
 * Finds the slot a token number names while that hand-out is out.
 *
 * It changes nothing; the caller fills the slot's buffer.
 */
int
drv_mt792x_token_slot(
	const struct mt792x_token_table *table,
	uint16_t token,
	uint16_t *slot)
{
	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (slot == NULL)
		return EINVAL;

	/* Checks the number against the table and reports the slot. */
	return token_check(table, token, slot);
}

/*
 * Takes back the token a TX-free notice named.
 *
 * The slot's mark is cleared before the slot goes back on the queue, so a
 * token returns once however many notices name it.
 */
int
drv_mt792x_token_release(
	struct mt792x_token_table *table,
	uint16_t token,
	struct mt792x_token_owner *owner)
{
	uint16_t slot;
	int error;

	/* Refuses missing arguments. */
	if (table == NULL)
		return EINVAL;
	if (owner == NULL)
		return EINVAL;

	/* Refuses a number that names no slot that is out under this generation. */
	slot = 0;
	error = token_check(table, token, &slot);
	if (error != 0)
		return error;

	/* Clears the mark first, so a repeat of this notice finds the slot free. */
	table->in_use[slot] = 0;

	/* Hands the owner back and forgets it. */
	*owner = table->owner[slot];
	kern_memset(&table->owner[slot], 0, sizeof(table->owner[slot]));

	/* Puts the slot at the tail of the free queue; its generation stays. */
	token_queue_push(table, slot);

	/* Succeeded: the slot is free and *owner says whose frame it carried. */
	return 0;
}

/*
 * Counts the slots out whose frame has the TID.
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

	/* A missing table has no slot out. */
	if (table == NULL)
		return 0;

	/* Counts the slots that are out and carry a frame of this TID. */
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

	/* Looks for the smallest queued tick among the slots that are out. */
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

	/* Reports that no slot is out. */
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
 * any more; the slot goes to the tail of the free queue without a report.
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

	/* Finds the lowest-numbered slot that is out. */
	for (index = 0;
	     index < (unsigned)table->count;
	     index++) {
		if (table->in_use[index] != 0)
			break;
	}

	/* Reports that no slot is left out. */
	if (index >= (unsigned)table->count)
		return ENOENT;

	/* Clears the mark, hands the owner back and forgets it. */
	table->in_use[index] = 0;
	*owner = table->owner[index];
	kern_memset(&table->owner[index], 0, sizeof(table->owner[index]));

	/* Reports the full token number, generation included. */
	*token = (uint16_t)(((unsigned)table->generation[index] << MT792X_TOKEN_SLOT_BITS) | index);

	/* Puts the slot at the tail of the free queue; its generation stays. */
	token_queue_push(table, (uint16_t)index);

	/* Succeeded: one more slot is back. */
	return 0;
}

/*
 * Splits a token number into its slot and generation.
 *
 * Refuses (ERANGE) a number this table never hands out: bit 15 set, a
 * generation of 0 or above the last, or a slot at or above the count.
 */
static int
token_split(
	const struct mt792x_token_table *table,
	uint16_t token,
	uint16_t *slot,
	uint8_t *generation)
{
	unsigned token_slot;
	unsigned token_generation;

	/* The chip's MSDU ID is 15 bits wide, so bit 15 is never part of a token. */
	if ((token & TOKEN_BIT15) != 0)
		return ERANGE;

	/* Separates the low bits (the slot) from the next bits (the generation). */
	token_slot = (unsigned)token & MT792X_TOKEN_SLOT_MASK;
	token_generation = ((unsigned)token >> MT792X_TOKEN_SLOT_BITS) & TOKEN_GENERATION_MASK;

	/* Generation 0 is the empty value of a zeroed field, and 63 is never handed out. */
	if (token_generation == 0)
		return ERANGE;
	if (token_generation > MT792X_TOKEN_GENERATION_LAST)
		return ERANGE;

	/* A slot this table does not have. */
	if (token_slot >= (unsigned)table->count)
		return ERANGE;

	/* Reports the two parts. */
	*slot = (uint16_t)token_slot;
	*generation = (uint8_t)token_generation;

	/* Succeeded: the number is one this table can hand out. */
	return 0;
}

/*
 * Checks that a token number names a slot that is out under that number's
 * generation, and reports the slot.
 *
 * The errors come in the order ERANGE, ENOENT (the slot is not out), ESTALE
 * (the slot is out under another generation).  It writes only *slot, and
 * only on success.
 */
static int
token_check(
	const struct mt792x_token_table *table,
	uint16_t token,
	uint16_t *found_slot)
{
	uint16_t slot;
	uint8_t generation;
	int error;

	/* Refuses a number this table never hands out. */
	slot = 0;
	generation = 0;
	error = token_split(table, token, &slot, &generation);
	if (error != 0)
		return error;

	/* Refuses a slot that is not out: a duplicate notice after it came back. */
	if (table->in_use[slot] == 0)
		return ENOENT;

	/* Refuses a slot out for a later hand-out than the number names. */
	if (table->generation[slot] != generation)
		return ESTALE;

	/* Reports the slot. */
	*found_slot = slot;

	/* Succeeded: the slot is out under this number. */
	return 0;
}

/*
 * Puts a slot at the tail of the free queue.
 *
 * The caller has cleared the slot's mark, so the queue has room.
 */
static void
token_queue_push(
	struct mt792x_token_table *table,
	uint16_t slot)
{
	unsigned tail;

	/* The tail is free_count places after the head, counted around the circle. */
	tail = ((unsigned)table->free_head + (unsigned)table->free_count) % (unsigned)table->count;

	/* Stores the slot and lengthens the queue. */
	table->free_queue[tail] = slot;
	table->free_count++;
}

/*
 * Takes the slot at the head of the free queue.
 *
 * The caller has checked the queue is not empty.
 */
static uint16_t
token_queue_pop(
	struct mt792x_token_table *table)
{
	uint16_t slot;

	/* Takes the head. */
	slot = table->free_queue[table->free_head];

	/* Moves the head on around the circle and shortens the queue. */
	table->free_head = (uint16_t)(((unsigned)table->free_head + 1U) % (unsigned)table->count);
	table->free_count--;

	/* Reports the slot. */
	return slot;
}
