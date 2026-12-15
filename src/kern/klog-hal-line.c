/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines the HAL prints, put together without a lock.
 *
 * A CPU takes a free slot of the pool for the first character of a line,
 * fills it, and publishes it as ready when the line ends.  A drain, with the
 * lock of the ring held, hands the ready lines over oldest first.  Nothing
 * here waits: a character that finds no free slot is counted and dropped.
 */

#include "kern/klog-hal-line.h"

static int slot_before(uint32_t first, uint32_t second);

/*
 * Puts one character into the line a CPU is building.
 */
int
klog_hal_line_putc(
	struct klog_hal_pool *pool,
	uint8_t *open,
	int character)
{
	struct klog_hal_slot *slot;
	uint32_t index;
	uint32_t expected;
	uint32_t sequence;
	int taken;

	/* Refuses a missing pool or line. */
	if (pool == NULL || open == NULL)
		return 0;

	/* Looks for a free slot when this CPU has no line open. */
	if (*open == 0U) {
		taken = 0;
		for (index = 0; index < KLOG_HAL_SLOTS; index++) {
			expected = KLOG_HAL_SLOT_FREE;
			taken = __atomic_compare_exchange_n(&pool->slots[index].state,
							    &expected,
							    KLOG_HAL_SLOT_OPEN,
							    0,
							    __ATOMIC_ACQUIRE,
							    __ATOMIC_RELAXED);
			if (taken)
				break;
		}

		/* Counts the character as lost when every slot is in use. */
		if (!taken) {
			(void)__atomic_fetch_add(&pool->lost, 1U, __ATOMIC_RELAXED);
			return 0;
		}

		/* Starts the line empty. */
		slot = &pool->slots[index];
		slot->used = 0;
		*open = (uint8_t)(index + 1U);
	}

	/* Adds the character to the open line. */
	slot = &pool->slots[*open - 1U];
	slot->text[slot->used] = (char)character;
	slot->used++;

	/* The line goes on until a newline or until the slot is full. */
	if (character != '\n' && slot->used < KLOG_HAL_LINE_BYTES)
		return 0;

	/*
	 * Publishes the complete line: the sequence says where it stands among
	 * the lines, and the release makes the text visible to the drain.
	 */
	sequence = __atomic_fetch_add(&pool->next_sequence, 1U, __ATOMIC_RELAXED);
	slot->sequence = sequence;
	__atomic_store_n(&slot->state, KLOG_HAL_SLOT_READY, __ATOMIC_RELEASE);
	*open = 0U;

	/* Succeeded: the line is complete and waits for the ring. */
	return 1;
}

/*
 * Hands every complete line, the oldest first, to append, and frees it.
 */
size_t
klog_hal_line_drain(
	struct klog_hal_pool *pool,
	void (*append)(void *context, const char *bytes, size_t length),
	void *context,
	uint32_t *lost)
{
	struct klog_hal_slot *slot;
	uint32_t index;
	uint32_t best;
	uint32_t state;
	size_t round;
	size_t handed;
	int found;

	/* Refuses a missing pool or destination. */
	if (pool == NULL || append == NULL)
		return 0;

	/* Takes the lines one at a time, each time the oldest of those that are ready. */
	handed = 0;
	for (round = 0; round < KLOG_HAL_SLOTS; round++) {
		found = 0;
		best = 0;
		for (index = 0; index < KLOG_HAL_SLOTS; index++) {
			state = __atomic_load_n(&pool->slots[index].state, __ATOMIC_ACQUIRE);
			if (state != KLOG_HAL_SLOT_READY)
				continue;

			/* The first ready line is the oldest so far. */
			if (!found) {
				best = index;
				found = 1;
				continue;
			}

			/* A line completed earlier replaces the oldest so far. */
			if (slot_before(pool->slots[index].sequence, pool->slots[best].sequence))
				best = index;
		}

		/* Nothing is ready any more. */
		if (!found)
			break;

		/* Hands the line over and gives the slot back for the next line. */
		slot = &pool->slots[best];
		append(context, slot->text, slot->used);
		__atomic_store_n(&slot->state, KLOG_HAL_SLOT_FREE, __ATOMIC_RELEASE);
		handed++;
	}

	/* Takes the count of the lost characters, so that each is reported once. */
	if (lost != NULL)
		*lost = __atomic_exchange_n(&pool->lost, 0U, __ATOMIC_ACQ_REL);

	/* Succeeded: reports how many lines were handed over. */
	return handed;
}

/*
 * Tells whether the first sequence number was given before the second,
 * also after the numbers wrapped around.
 */
static int
slot_before(
	uint32_t first,
	uint32_t second)
{
	int32_t distance;

	/* The signed distance is right while the two are within half the range. */
	distance = (int32_t)(first - second);
	if (distance < 0)
		return 1;

	/* Not before: the same or later. */
	return 0;
}
