/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System V shared memory in the kernel.
 */

#include <kern/sysv-ipc.h>

#include <uapi/errno.h>

/*
 * Runs the shared-memory system call.
 *
 * No operation is available until the segments are filled in.
 */
intptr_t
sys_sysv_shm_call(
	const uintptr_t args[6])
{
	(void)args;

	/* Reports that the call is not available. */
	return -ENOSYS;
}

/*
 * Prepares the lock that guards the segments' attach counts.
 *
 * There are no counts yet.
 */
void
sysv_shm_init(
	void)
{
}

/*
 * Unmaps the segments attached in a process's address space.
 *
 * Nothing is attached yet.
 */
void
sysv_shm_process_detach(
	struct process *process)
{
	(void)process;
}

/*
 * Counts a region that maps a segment's file as one more attach.
 *
 * Nothing is counted yet.
 */
void
sysv_shm_region_attached(
	struct file *file)
{
	(void)file;
}

/*
 * Counts one attach fewer for a region that mapped a segment's file.
 *
 * Nothing is counted yet.
 */
void
sysv_shm_region_detached(
	struct file *file)
{
	(void)file;
}
