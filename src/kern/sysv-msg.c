/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System V message queues in the kernel.
 */

#include <kern/sysv-ipc.h>

#include <uapi/errno.h>

/*
 * Runs the message-queue system call.
 *
 * No operation is available until the queues are filled in.
 */
intptr_t
sys_sysv_msg_call(
	const uintptr_t args[6])
{
	(void)args;

	/* Reports that the call is not available. */
	return -ENOSYS;
}
