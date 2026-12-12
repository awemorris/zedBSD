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
#include <kern/kcrt.h>

#include <stdint.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Empties the table for a new firmware epoch.
 */
void
drv_intel_wifi_cmdq_init(
	struct intel_wifi_cmdq *cmdq,
	uint32_t hardware_epoch)
{
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(hardware_epoch);

	/* Not written yet: leaves the table as it is. */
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
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(entry);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_CMDQ_UNSUPPORTED;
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
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(queue);
	UNUSED_PARAMETER(index);
	UNUSED_PARAMETER(answered);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_CMDQ_UNSUPPORTED;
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
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(now_ticks);
	UNUSED_PARAMETER(expired);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_CMDQ_UNSUPPORTED;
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
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(connection_generation);

	/* Not written yet: marks nothing. */
	return 0;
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
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(kind);

	/* Not written yet: reports none. */
	return 0;
}

/*
 * Counts the commands that await their answers.
 */
unsigned
drv_intel_wifi_cmdq_count(
	const struct intel_wifi_cmdq *cmdq)
{
	UNUSED_PARAMETER(cmdq);

	/* Not written yet: reports none. */
	return 0;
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
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(connection_generation);
	UNUSED_PARAMETER(payload);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_CMDQ_UNSUPPORTED;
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
	UNUSED_PARAMETER(cmdq);
	UNUSED_PARAMETER(connection_generation);
	UNUSED_PARAMETER(payload);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_CMDQ_UNSUPPORTED;
}
