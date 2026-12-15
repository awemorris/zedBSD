/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi table of commands sent without waiting.
 *
 * Adding a command records its ring slot, its connection, its deadline and
 * its followup; the table is full at INTEL_WIFI_CMDQ_SLOTS and the caller
 * then does not send.  An answer is matched by its ring slot and frees the
 * entry; an answer to no entry is reported, never guessed at.  An entry
 * whose deadline has passed is reported so the caller can treat it as a
 * command timeout of the firmware epoch.
 *
 * When a connection ends, its entries stay until their answers arrive (the
 * commands are already on the ring), but they are marked canceled so the
 * answer runs no followup.
 *
 * Rate tables are frequent and only the newest matters: while one is
 * unanswered, the next is held instead of sent, and a newer one replaces
 * the held one.  The caller takes the held table when the unanswered one is
 * answered.
 */

#include "intel-wifi-cmdq.h"
#include <drivers/kapi/kcrt.h>

#include <stdint.h>

/*
 * The kinds and followups that may be recorded.
 *
 * Kinds run from the first to the last command the table tracks; followups
 * from NONE to the last followup of the enumeration.
 */
#define CMDQ_KIND_FIRST INTEL_WIFI_CMDQ_RATEFW_CONFIG
#define CMDQ_KIND_LAST INTEL_WIFI_CMDQ_QUEUE_CONFIG
#define CMDQ_FOLLOWUP_LAST INTEL_WIFI_CMDQ_FOLLOWUP_RX_SESSION_STATION

/* Finds the entry that records one command ring slot, or NULL. */
static struct intel_wifi_cmdq_entry *cmdq_find(struct intel_wifi_cmdq *cmdq, uint8_t queue, uint8_t index);

/*
 * Empties the table for a new firmware epoch.
 */
void
drv_intel_wifi_cmdq_init(
	struct intel_wifi_cmdq *cmdq,
	uint32_t hardware_epoch)
{
	/* Refuses a missing table. */
	if (cmdq == NULL)
		return;

	/* Clears every entry, the held table and the padding. */
	kern_memset(cmdq, 0, sizeof(*cmdq));

	/* Stamps the table with the firmware boot it belongs to. */
	cmdq->hardware_epoch = hardware_epoch;
}

/*
 * Records a command just put on the command ring.
 *
 * Reports FULL when every slot is taken and INVALID when the ring slot is
 * already recorded or the kind or followup is unknown.
 */
int
drv_intel_wifi_cmdq_add(
	struct intel_wifi_cmdq *cmdq,
	const struct intel_wifi_cmdq_entry *entry)
{
	struct intel_wifi_cmdq_entry *duplicate;
	struct intel_wifi_cmdq_entry *free_entry;
	unsigned slot;

	/* Refuses missing arguments. */
	if (cmdq == NULL || entry == NULL)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Refuses a kind the table does not track. */
	if (entry->kind < CMDQ_KIND_FIRST || entry->kind > CMDQ_KIND_LAST)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Refuses a followup the driver does not run. */
	if (entry->followup > CMDQ_FOLLOWUP_LAST)
		return INTEL_WIFI_CMDQ_INVALID;

	/*
	 * Refuses a ring slot that is still recorded: a second answer to it
	 * could not be told apart.
	 */
	duplicate = cmdq_find(cmdq, entry->queue, entry->index);
	if (duplicate != NULL)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Looks for a free entry. */
	free_entry = NULL;
	for (slot = 0U; slot < INTEL_WIFI_CMDQ_SLOTS; slot++) {
		if (cmdq->entry[slot].in_use == 0U) {
			free_entry = &cmdq->entry[slot];
			break;
		}
	}

	/* Refuses the command when every entry awaits an answer. */
	if (free_entry == NULL)
		return INTEL_WIFI_CMDQ_FULL;

	/*
	 * Records the command.  Whatever the caller put in the two state
	 * bytes is replaced: a new command is in use and not canceled.
	 */
	*free_entry = *entry;
	free_entry->canceled = 0U;
	free_entry->in_use = 1U;

	/* Succeeded: the command awaits its answer. */
	return INTEL_WIFI_CMDQ_OK;
}

/*
 * Matches an answer to its command and frees the entry.
 *
 * Copies the entry to answered.  Reports NOT_FOUND for a ring slot no entry
 * holds and STALE for a canceled entry (freed too; its followup must not
 * run).
 */
int
drv_intel_wifi_cmdq_answer(
	struct intel_wifi_cmdq *cmdq,
	uint8_t queue,
	uint8_t index,
	struct intel_wifi_cmdq_entry *answered)
{
	struct intel_wifi_cmdq_entry *found;
	int canceled;

	/* Refuses missing arguments. */
	if (cmdq == NULL || answered == NULL)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Finds the command the answer names. */
	found = cmdq_find(cmdq, queue, index);

	/* Reports an answer that no command awaits, leaving the table as it is. */
	if (found == NULL)
		return INTEL_WIFI_CMDQ_NOT_FOUND;

	/* Hands the command to the caller and frees its entry. */
	*answered = *found;
	canceled = (found->canceled != 0U);
	kern_memset(found, 0, sizeof(*found));

	/* Reports an answer to a command of a connection that has ended. */
	if (canceled)
		return INTEL_WIFI_CMDQ_STALE;

	/* Succeeded: the caller runs the command's followup. */
	return INTEL_WIFI_CMDQ_OK;
}

/*
 * Finds a command whose answer is overdue.
 *
 * Reports EXPIRED with the oldest overdue entry in expired, or OK when
 * every deadline is still ahead.
 */
int
drv_intel_wifi_cmdq_expired(
	const struct intel_wifi_cmdq *cmdq,
	uint64_t now_ticks,
	struct intel_wifi_cmdq_entry *expired)
{
	const struct intel_wifi_cmdq_entry *oldest;
	unsigned slot;

	/* Refuses missing arguments. */
	if (cmdq == NULL || expired == NULL)
		return INTEL_WIFI_CMDQ_INVALID;

	/*
	 * Picks the overdue entry with the smallest deadline.  A canceled
	 * command counts too: its answer still has to come back from the
	 * ring, and a missing one is a firmware timeout all the same.
	 */
	oldest = NULL;
	for (slot = 0U; slot < INTEL_WIFI_CMDQ_SLOTS; slot++) {
		if (cmdq->entry[slot].in_use == 0U)
			continue;
		if (now_ticks < cmdq->entry[slot].deadline_ticks)
			continue;
		if (oldest == NULL ||
		    cmdq->entry[slot].deadline_ticks < oldest->deadline_ticks) {
			oldest = &cmdq->entry[slot];
		}
	}

	/* Reports that no deadline has passed. */
	if (oldest == NULL)
		return INTEL_WIFI_CMDQ_OK;

	/* Succeeded: reports the overdue command, which stays recorded. */
	*expired = *oldest;
	return INTEL_WIFI_CMDQ_EXPIRED;
}

/*
 * Marks every command of a connection canceled and drops its held table.
 *
 * Returns how many entries were marked.
 */
unsigned
drv_intel_wifi_cmdq_cancel(
	struct intel_wifi_cmdq *cmdq,
	uint64_t connection_generation)
{
	unsigned count;
	unsigned slot;

	/* Refuses a missing table. */
	if (cmdq == NULL)
		return 0U;

	/* Marks the commands of the connection that are not marked yet. */
	count = 0U;
	for (slot = 0U; slot < INTEL_WIFI_CMDQ_SLOTS; slot++) {
		if (cmdq->entry[slot].in_use == 0U)
			continue;
		if (cmdq->entry[slot].connection_generation != connection_generation)
			continue;
		if (cmdq->entry[slot].canceled != 0U)
			continue;
		cmdq->entry[slot].canceled = 1U;
		count++;
	}

	/* Drops a held rate table that belongs to the ended connection. */
	if (cmdq->held_table_valid != 0U &&
	    cmdq->held_table_generation == connection_generation) {
		kern_memset(cmdq->held_table, 0, sizeof(cmdq->held_table));
		cmdq->held_table_valid = 0U;
		cmdq->held_table_generation = 0U;
	}

	/* Reports how many commands were newly marked. */
	return count;
}

/*
 * Tells whether a command of a kind awaits its answer: 1 when one does,
 * 0 when none does.
 */
int
drv_intel_wifi_cmdq_pending(
	const struct intel_wifi_cmdq *cmdq,
	enum intel_wifi_cmdq_kind kind)
{
	unsigned slot;

	/* Reports none for a missing table. */
	if (cmdq == NULL)
		return 0;

	/*
	 * Looks for a command of the kind.  A canceled one still awaits its
	 * answer from the ring, so it counts.
	 */
	for (slot = 0U; slot < INTEL_WIFI_CMDQ_SLOTS; slot++) {
		if (cmdq->entry[slot].in_use == 0U)
			continue;
		if (cmdq->entry[slot].kind != (uint8_t)kind)
			continue;
		return 1;
	}

	/* Reports that no command of the kind awaits an answer. */
	return 0;
}

/*
 * Counts the commands that await their answers.
 */
unsigned
drv_intel_wifi_cmdq_count(
	const struct intel_wifi_cmdq *cmdq)
{
	unsigned count;
	unsigned slot;

	/* Reports none for a missing table. */
	if (cmdq == NULL)
		return 0U;

	/* Counts the entries in use. */
	count = 0U;
	for (slot = 0U; slot < INTEL_WIFI_CMDQ_SLOTS; slot++) {
		if (cmdq->entry[slot].in_use != 0U)
			count++;
	}

	/* Reports the number of commands awaiting an answer. */
	return count;
}

/*
 * Holds a rate table to send once the unanswered one is answered.
 *
 * Replaces a table already held.  Reports INVALID for a payload of another
 * length than INTEL_WIFI_RATETABLE_SIZE.
 */
int
drv_intel_wifi_cmdq_table_hold(
	struct intel_wifi_cmdq *cmdq,
	uint64_t connection_generation,
	const uint8_t *payload,
	size_t length)
{
	/* Refuses missing arguments. */
	if (cmdq == NULL || payload == NULL)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Refuses a payload that is not exactly one rate table. */
	if (length != INTEL_WIFI_RATETABLE_SIZE)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Keeps the table, replacing the one held before: only the newest matters. */
	kern_memcpy(cmdq->held_table, payload, INTEL_WIFI_RATETABLE_SIZE);
	cmdq->held_table_generation = connection_generation;
	cmdq->held_table_valid = 1U;

	/* Succeeded: the table waits for the unanswered one. */
	return INTEL_WIFI_CMDQ_OK;
}

/*
 * Takes the held rate table of a connection.
 *
 * Reports NOT_FOUND when none is held, STALE (and drops it) when the held
 * table belongs to another connection, and INVALID when capacity is too
 * small.
 */
int
drv_intel_wifi_cmdq_table_take(
	struct intel_wifi_cmdq *cmdq,
	uint64_t connection_generation,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments. */
	if (cmdq == NULL || payload == NULL || length == NULL)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Reports that no table is held. */
	if (cmdq->held_table_valid == 0U)
		return INTEL_WIFI_CMDQ_NOT_FOUND;

	/* Drops a table that belongs to another connection. */
	if (cmdq->held_table_generation != connection_generation) {
		kern_memset(cmdq->held_table, 0, sizeof(cmdq->held_table));
		cmdq->held_table_valid = 0U;
		cmdq->held_table_generation = 0U;
		return INTEL_WIFI_CMDQ_STALE;
	}

	/* Refuses a buffer too small, keeping the table for a retry. */
	if (capacity < INTEL_WIFI_RATETABLE_SIZE)
		return INTEL_WIFI_CMDQ_INVALID;

	/* Hands the table to the caller and empties the hold. */
	kern_memcpy(payload, cmdq->held_table, INTEL_WIFI_RATETABLE_SIZE);
	*length = INTEL_WIFI_RATETABLE_SIZE;
	kern_memset(cmdq->held_table, 0, sizeof(cmdq->held_table));
	cmdq->held_table_valid = 0U;
	cmdq->held_table_generation = 0U;

	/* Succeeded: the caller sends the held table. */
	return INTEL_WIFI_CMDQ_OK;
}

/* Finds the entry that records one command ring slot, or NULL. */
static struct intel_wifi_cmdq_entry *
cmdq_find(
	struct intel_wifi_cmdq *cmdq,
	uint8_t queue,
	uint8_t index)
{
	unsigned slot;

	/* Looks for a used entry that names the ring slot. */
	for (slot = 0U; slot < INTEL_WIFI_CMDQ_SLOTS; slot++) {
		if (cmdq->entry[slot].in_use == 0U)
			continue;
		if (cmdq->entry[slot].queue != queue)
			continue;
		if (cmdq->entry[slot].index != index)
			continue;
		return &cmdq->entry[slot];
	}

	/* Reports that no entry records the ring slot. */
	return NULL;
}
