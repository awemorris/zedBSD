/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure decisions of System V message queues.
 */

#include <kern/ipc-logic.h>

#include <uapi/errno.h>

/*
 * Chooses the message a receive asks for among the queued types.
 *
 * No message is ever chosen until the rule is filled in.
 */
int
ipc_logic_msg_select(
	const int64_t *types,
	uint32_t count,
	int64_t msgtyp,
	unsigned except,
	uint32_t *index)
{
	(void)types;
	(void)count;
	(void)msgtyp;
	(void)except;
	(void)index;

	/* Reports that no message is chosen. */
	return ENOMSG;
}

/*
 * Judges one message of a list walk against a receive request.
 *
 * Every message is skipped until the rule is filled in.
 */
unsigned
ipc_logic_msg_step(
	int64_t msgtyp,
	unsigned except,
	unsigned have_best,
	int64_t best_type,
	int64_t type)
{
	(void)msgtyp;
	(void)except;
	(void)have_best;
	(void)best_type;
	(void)type;

	/* Reports that the message is skipped. */
	return IPC_LOGIC_MSG_SKIP;
}
