/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU card's processes on Linux, read from /proc: each process's
 * directory owns its user, and its stat file gives the command, the CPU
 * time in clock ticks (fields 14 and 15) and the time it started (field
 * 22), which tells apart two processes with the same ID.
 */

#include "processes.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int linux_read(int pid, struct sm_process *process);

/*
 * Starts a pass over the processes.
 */
int
sm_processes_begin(
	struct sm_processes *list)
{
	/* The directory of the processes. */
	list->directory = opendir("/proc");
	if (list->directory == NULL)
		return errno;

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
	struct dirent *entry;
	char *rest;
	long pid;
	int error;
	int digit;

	/* Each entry whose name is a process's number; one that went meanwhile is skipped. */
	for (;;) {
		errno = 0;
		entry = readdir(list->directory);
		if (entry == NULL)
			break;
		digit = isdigit((unsigned char)entry->d_name[0]);
		if (!digit)
			continue;
		pid = strtol(entry->d_name, &rest, 10);
		if (*rest != '\0' || pid <= 0)
			continue;
		error = linux_read((int)pid, process);
		if (error == 0)
			return 0;
	}

	/* The end of the directory, or why it could not be read. */
	if (errno != 0)
		return errno;
	return ENOENT;
}

/*
 * Closes the pass.
 */
void
sm_processes_end(
	struct sm_processes *list)
{
	/* The directory. */
	if (list->directory != NULL)
		(void)closedir(list->directory);
	list->directory = NULL;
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
	int error;

	(void)list;

	/* Its files say it, or it has gone. */
	error = linux_read(pid, process);
	if (error != 0)
		return error;

	/* Succeeded: the process is read. */
	return 0;
}

/* Reads a process's directory and stat file; 0, ENOENT when it has gone or cannot be read. */
static int
linux_read(
	int pid,
	struct sm_process *process)
{
	char path[64];
	char line[1024];
	struct stat status;
	unsigned long long user_ticks;
	unsigned long long system_ticks;
	unsigned long long started;
	const char *open_paren;
	const char *close_paren;
	ssize_t length;
	char state;
	size_t size;
	long ticks;
	int descriptor;
	int error;
	int fields;

	/* The directory's owner is the process's user. */
	(void)snprintf(path, sizeof(path), "/proc/%d", pid);
	error = stat(path, &status);
	if (error != 0)
		return ENOENT;

	/* The stat line. */
	(void)snprintf(path, sizeof(path), "/proc/%d/stat", pid);
	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return ENOENT;
	length = read(descriptor, line, sizeof(line) - 1U);
	(void)close(descriptor);
	if (length <= 0)
		return ENOENT;
	line[length] = '\0';

	/* The command is between the first '(' and the last ')', and may hold spaces and parentheses. */
	open_paren = strchr(line, '(');
	close_paren = strrchr(line, ')');
	if (open_paren == NULL || close_paren == NULL || close_paren < open_paren)
		return ENOENT;

	/* The fields after it, from the state (3) on. */
	fields = sscanf(close_paren + 1,
			" %c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %*d %*d %llu",
			&state,
			&user_ticks,
			&system_ticks,
			&started);
	if (fields != 4)
		return ENOENT;

	/* One that has ended, waiting to be reaped, has gone. */
	if (state == 'Z' || state == 'X')
		return ENOENT;

	/* The ticks of a second. */
	ticks = sysconf(_SC_CLK_TCK);
	if (ticks <= 0)
		return EINVAL;

	/* The process. */
	memset(process, 0, sizeof(*process));
	process->pid = pid;
	process->uid = (uint32_t)status.st_uid;
	process->started = started;
	process->cpu_us = (uint64_t)(user_ticks + system_ticks) * 1000000U / (uint64_t)ticks;
	size = (size_t)(close_paren - open_paren - 1);
	if (size >= sizeof(process->name))
		size = sizeof(process->name) - 1U;
	memcpy(process->name, open_paren + 1, size);
	process->name[size] = '\0';

	/* Succeeded: the process is read. */
	return 0;
}
