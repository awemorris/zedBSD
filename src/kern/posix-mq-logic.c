/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure decisions of POSIX message queues.
 */

#include <kern/ipc-logic.h>

#include <uapi/errno.h>

/*
 * Checks a message-queue name.
 *
 * Every name is refused until the rule is filled in.
 */
int
ipc_logic_mq_name(
	const char *name,
	size_t length)
{
	(void)name;
	(void)length;

	/* Reports that the name is refused. */
	return EINVAL;
}

/*
 * Checks the attributes a queue is created with.
 *
 * Every attribute set is refused until the rule is filled in.
 */
int
ipc_logic_mq_attr(
	int64_t maxmsg,
	int64_t msgsize,
	uint64_t *reserve)
{
	(void)maxmsg;
	(void)msgsize;
	(void)reserve;

	/* Reports that the attributes are refused. */
	return EINVAL;
}

/*
 * Finds the place a message of a priority is queued at.
 *
 * Every message goes to the front until the rule is filled in.
 */
uint32_t
ipc_logic_mq_insert_at(
	const uint32_t *priorities,
	uint32_t count,
	uint32_t priority)
{
	(void)priorities;
	(void)count;
	(void)priority;

	/* Reports the front of the queue. */
	return 0;
}

/*
 * Tells whether a send must notify a registered process.
 *
 * No send notifies until the rule is filled in.
 */
unsigned
ipc_logic_mq_notify_due(
	uint32_t count_before,
	unsigned registered,
	uint32_t receivers_waiting)
{
	(void)count_before;
	(void)registered;
	(void)receivers_waiting;

	/* Reports that no notification is due. */
	return 0;
}
