/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * POSIX message queues in the kernel.
 */

#include <kern/posix-mq.h>

/*
 * Removes the message-queue notifications a process registered.
 *
 * There is nothing to remove until queues exist.
 */
void
posix_mq_process_exit(
	struct process *process)
{
	(void)process;
}
