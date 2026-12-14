/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure decisions of System V message queues.
 *
 * A receive names a message by its type: zero takes the oldest message, a
 * positive type takes the oldest message of that type (or, with the
 * except flag, of any other type), and a negative type takes the oldest
 * message of the lowest type that does not exceed its absolute value.  The
 * kernel walks its list with ipc_logic_msg_step and carries no part of
 * this rule itself.
 */

#include <kern/ipc-logic.h>

#include <uapi/errno.h>

/*
 * Chooses the message a receive asks for among the queued types.
 *
 * The types are in queue order.  Reports 0 with the index of the chosen
 * message, or ENOMSG when none matches.
 */
int
ipc_logic_msg_select(
	const int64_t *types,
	uint32_t count,
	int64_t msgtyp,
	unsigned except,
	uint32_t *index)
{
	uint32_t position;
	uint32_t best_index;
	int64_t best_type;
	unsigned have_best;
	unsigned verdict;

	/* Starts with no candidate. */
	have_best = 0;
	best_index = 0;
	best_type = 0;

	/* Walks the queue from its head, asking the rule about each message. */
	for (position = 0; position < count; position++) {
		verdict = ipc_logic_msg_step(msgtyp, except, have_best, best_type, types[position]);

		/* A message the request does not want is passed over. */
		if (verdict == IPC_LOGIC_MSG_SKIP)
			continue;

		/* A message that ends the walk is the answer. */
		if (verdict == IPC_LOGIC_MSG_TAKE) {
			*index = position;
			return 0;
		}

		/* A better candidate replaces the one kept so far. */
		have_best = 1;
		best_index = position;
		best_type = types[position];
	}

	/* No message matched. */
	if (have_best == 0)
		return ENOMSG;

	/* Succeeded: the lowest acceptable type, the oldest of it. */
	*index = best_index;
	return 0;
}

/*
 * Judges one message of a list walk against a receive request.
 *
 * Reports IPC_LOGIC_MSG_SKIP, IPC_LOGIC_MSG_BEST (the best message so
 * far; the walk goes on) or IPC_LOGIC_MSG_TAKE (take this message and
 * stop).  best_type is read only when have_best is set.  A message type
 * is at least 1.
 */
unsigned
ipc_logic_msg_step(
	int64_t msgtyp,
	unsigned except,
	unsigned have_best,
	int64_t best_type,
	int64_t type)
{
	/* A message without a valid type is never chosen. */
	if (type < 1)
		return IPC_LOGIC_MSG_SKIP;

	/* Zero asks for the oldest message of any type. */
	if (msgtyp == 0)
		return IPC_LOGIC_MSG_TAKE;

	/* A positive type asks for that type, or for any other with except. */
	if (msgtyp > 0) {
		if (except != 0) {
			if (type != msgtyp)
				return IPC_LOGIC_MSG_TAKE;

			/* The excluded type is passed over. */
			return IPC_LOGIC_MSG_SKIP;
		}

		/* The wanted type ends the walk. */
		if (type == msgtyp)
			return IPC_LOGIC_MSG_TAKE;

		/* Any other type is passed over. */
		return IPC_LOGIC_MSG_SKIP;
	}

	/*
	 * A negative type asks for the lowest type not above its absolute
	 * value.  The absolute value of the smallest 64-bit number does not
	 * fit, so "type <= -msgtyp" is written as "type - 1 <= -(msgtyp + 1)",
	 * which cannot overflow because type is at least 1.
	 */
	if (type - 1 > -(msgtyp + 1))
		return IPC_LOGIC_MSG_SKIP;

	/* Type 1 is the lowest a message can have, so nothing can beat it. */
	if (type == 1)
		return IPC_LOGIC_MSG_TAKE;

	/* The first acceptable message is the best so far. */
	if (have_best == 0)
		return IPC_LOGIC_MSG_BEST;

	/* A lower type replaces the best; an equal type keeps the older one. */
	if (type < best_type)
		return IPC_LOGIC_MSG_BEST;

	/* A higher or equal type does not replace the best. */
	return IPC_LOGIC_MSG_SKIP;
}
