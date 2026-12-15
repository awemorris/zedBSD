/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure decisions of POSIX message queues.
 *
 * Nothing here touches kernel state, so the rules run unchanged in a host
 * test: the shape of a queue name, the limits of a queue's attributes, the
 * place a message takes in the priority order, and the moment a send must
 * notify a registered process.
 */

#include <kern/ipc-logic.h>

#include <uapi/errno.h>
#include <uapi/posix-mq.h>

/*
 * Checks a message-queue name.
 *
 * The name must begin with a slash, have at least one character after it
 * and have no further slash; the length counts the leading slash.  The
 * shape is judged before the length, so a long name that is also malformed
 * reports EINVAL.  Reports 0, EINVAL or ENAMETOOLONG.
 */
int
ipc_logic_mq_name(
	const char *name,
	size_t length)
{
	size_t index;

	/* Refuses a missing name. */
	if (name == NULL)
		return EINVAL;

	/* A name begins with the slash that stands for the namespace root. */
	if (name[0] != '/')
		return EINVAL;

	/* A name needs at least one character after the slash. */
	if (length < 2U)
		return EINVAL;

	/* A second slash would name a path, which has no meaning here. */
	for (index = 1U; index < length; index++) {
		if (name[index] == '/')
			return EINVAL;
	}

	/* The limit counts the characters after the leading slash. */
	if (length - 1U > KERN_POSIX_MQ_NAME_MAX)
		return ENAMETOOLONG;

	/* Succeeded: the name is usable. */
	return 0;
}

/*
 * Checks the attributes a queue is created with.
 *
 * A value that is not positive is EINVAL.  A value past a limit, or a queue
 * whose text would pass the per-queue byte limit, is ENOSPC.  On success
 * *reserve is the bytes the queue holds against the system-wide limit.
 */
int
ipc_logic_mq_attr(
	int64_t maxmsg,
	int64_t msgsize,
	uint64_t *reserve)
{
	/* A queue holds at least one message. */
	if (maxmsg <= 0)
		return EINVAL;

	/* A message is at least one byte long. */
	if (msgsize <= 0)
		return EINVAL;

	/* A queue past the count limit is refused as lack of space. */
	if (maxmsg > KERN_POSIX_MQ_MAXMSG_MAX)
		return ENOSPC;

	/* A queue past the message size limit is refused the same way. */
	if (msgsize > KERN_POSIX_MQ_MSGSIZE_MAX)
		return ENOSPC;

	/* Both values are small now, so the product cannot overflow. */
	if ((uint64_t)maxmsg * (uint64_t)msgsize > KERN_POSIX_MQ_QUEUE_BYTES_MAX)
		return ENOSPC;

	/* Reports the bytes the queue holds, header of every slot included. */
	if (reserve != NULL)
		*reserve = (uint64_t)maxmsg * ((uint64_t)msgsize + IPC_LOGIC_MQ_FRAME_HEADER);

	/* Succeeded: the attributes are acceptable. */
	return 0;
}

/*
 * Finds the place a message of a priority is queued at.
 *
 * The queue is ordered by priority, highest first; a message goes in front
 * of the first queued message of a lower priority, so messages of one
 * priority keep their arrival order.  A message that no queued one is lower
 * than goes at the end.
 */
uint32_t
ipc_logic_mq_insert_at(
	const uint32_t *priorities,
	uint32_t count,
	uint32_t priority)
{
	uint32_t index;

	/* Looks for the first queued message of a lower priority. */
	for (index = 0U; index < count; index++) {
		if (priorities[index] < priority)
			return index;
	}

	/* Reports the end of the queue: nothing queued is lower. */
	return count;
}

/*
 * Tells whether a send must notify a registered process.
 *
 * The notification is for the message that makes an empty queue non-empty,
 * and only when no receiver is waiting for it: a waiting receiver takes the
 * message itself, which satisfies the notification's purpose.
 */
unsigned
ipc_logic_mq_notify_due(
	uint32_t count_before,
	unsigned registered,
	uint32_t receivers_waiting)
{
	/* Only the message that ends emptiness notifies. */
	if (count_before != 0U)
		return 0U;

	/* Nobody is registered. */
	if (registered == 0U)
		return 0U;

	/* A waiting receiver is woken instead of a notification being sent. */
	if (receivers_waiting != 0U)
		return 0U;

	/* Reports that the registered process must be notified. */
	return 1U;
}
