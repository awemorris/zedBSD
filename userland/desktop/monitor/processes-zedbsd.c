/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU card's processes on zedBSD, read from /dev/system one after
 * another in the order of their IDs (KERN_SYSTEM_GET_PROCESS).  The kernel
 * gives no time a process started, so a hash of its command stands for it,
 * with the CPU time it has used never going down.
 */

#include "processes.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <uapi/process.h>
#include <uapi/system.h>

/* The device the processes are asked of. */
#define ZEDBSD_SYSTEM_DEVICE	"/dev/system"

/* The record's states of a process that has ended: waiting to be reaped, and being released (as ps reads them). */
#define ZEDBSD_STATE_ZOMBIE	4U
#define ZEDBSD_STATE_DEAD	5U

static int zedbsd_ask(int descriptor, int32_t after, struct process_info *info);
static void zedbsd_give(const struct process_info *info, struct sm_process *process);

/*
 * Starts a pass over the processes.
 */
int
sm_processes_begin(
	struct sm_processes *list)
{
	/* The device, kept open for the pass. */
	list->descriptor = open(ZEDBSD_SYSTEM_DEVICE, O_RDONLY | O_CLOEXEC);
	if (list->descriptor < 0)
		return errno;

	/* Before the first process. */
	list->cursor = -1;

	/* Succeeded: the pass is started. */
	return 0;
}

/*
 * Gives the next process; returns 0, ENOENT at the end, or an errno value.
 */
int
sm_processes_next(
	struct sm_processes *list,
	struct sm_process *process)
{
	struct process_info info;
	int error;

	/* The one after the last given; one that has ended, waiting to be reaped, is passed over. */
	for (;;) {
		error = zedbsd_ask(list->descriptor, list->cursor, &info);
		if (error != 0)
			return error;

		/* The pass goes on from it. */
		list->cursor = info.pid;
		if (info.state != ZEDBSD_STATE_ZOMBIE && info.state != ZEDBSD_STATE_DEAD)
			break;
	}

	/* The process. */
	zedbsd_give(&info, process);

	/* Succeeded: a process is given. */
	return 0;
}

/*
 * Closes the pass.
 */
void
sm_processes_end(
	struct sm_processes *list)
{
	/* The device. */
	if (list->descriptor >= 0)
		(void)close(list->descriptor);
	list->descriptor = -1;
}

/*
 * Reads one process by its ID; returns 0, ENOENT when there is none, or an
 * errno value.
 */
int
sm_processes_one(
	struct sm_processes *list,
	int pid,
	struct sm_process *process)
{
	struct process_info info;
	int descriptor;
	int error;

	(void)list;

	/* The first process after the ID before it is that process, when it is there. */
	descriptor = open(ZEDBSD_SYSTEM_DEVICE, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	error = zedbsd_ask(descriptor, (int32_t)pid - 1, &info);
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Another ID, or one that has ended: the process asked for has gone. */
	if (info.pid != pid || info.state == ZEDBSD_STATE_ZOMBIE || info.state == ZEDBSD_STATE_DEAD)
		return ENOENT;
	zedbsd_give(&info, process);

	/* Succeeded: the process is read. */
	return 0;
}

/* Asks the kernel for the process after an ID; 0, ENOENT at the end, or an errno value. */
static int
zedbsd_ask(
	int descriptor,
	int32_t after,
	struct process_info *info)
{
	int status;

	/* The cursor in, the record out. */
	memset(info, 0, sizeof(*info));
	info->pid = after;
	status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS, info);
	if (status != 0)
		return errno;

	/* A record of another version or size is not read. */
	if (info->version != KERN_SYSTEM_PROCESS_INFO_VERSION || info->struct_size != sizeof(*info))
		return EINVAL;
	info->command[sizeof(info->command) - 1U] = '\0';

	/* Succeeded: the record is good. */
	return 0;
}

/* Gives a record as the list takes a process. */
static void
zedbsd_give(
	const struct process_info *info,
	struct sm_process *process)
{
	uint64_t hash;
	size_t index;

	/* Its ID, user and CPU time. */
	memset(process, 0, sizeof(*process));
	process->pid = info->pid;
	process->uid = info->uid;
	process->cpu_us = info->cpu_ticks * (1000000U / KERN_PROCESS_TIMES_HZ);

	/* The command, and its hash (FNV-1a) in the place of a start time. */
	hash = 14695981039346656037ULL;
	for (index = 0U; index + 1U < sizeof(process->name) && info->command[index] != '\0'; index++) {
		process->name[index] = info->command[index];
		hash ^= (unsigned char)info->command[index];
		hash *= 1099511628211ULL;
	}

	/* The end of the name, and the hash. */
	process->name[index] = '\0';
	process->started = hash;
}
