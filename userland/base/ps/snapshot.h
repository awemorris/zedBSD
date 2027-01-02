/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The snapshot of the processes the ps report is made from.
 */

#ifndef PS_SNAPSHOT_H
#define PS_SNAPSHOT_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/process.h>
#include <uapi/system.h>

/*
 * One process of the snapshot: what the kernel gives, and its command line
 * (empty when the kernel gives none; the command stands for it then).  The
 * memory is asked for only when a column shows it; the bits of its valid
 * say what is known, and none is set until then.
 */
struct ps_process {
	struct process_info info;
	char arguments[KERN_SYSTEM_PROCESS_ARGUMENTS_MAX];
	struct system_process_memory memory;
};

/*
 * The processes taken, in the order they were given.  items is NULL until a
 * snapshot is taken and again after it fails or is freed.
 */
struct ps_snapshot {
	struct ps_process *items;
	size_t count;
	size_t capacity;
};

/*
 * Gives the process after a process ID ("after" is -1 for the first) into
 * out, which is cleared by the caller.  Returns 0, ENOENT when there is no
 * process after it (the end), or another errno when it failed.
 */
typedef int (*ps_snapshot_next_function)(void *context, int32_t after, struct ps_process *out);

/*
 * Takes every process into s by calling next until it says the end.  The
 * space grows as it needs, so no process is left out.  Returns 0, or the
 * error that kept the snapshot from being taken (EOVERFLOW when the space
 * cannot be counted, ENOMEM when it cannot be had, or next's error); then s
 * holds nothing.
 */
int ps_snapshot_take(struct ps_snapshot *s, ps_snapshot_next_function next, void *context);

/*
 * Frees what the snapshot holds.
 */
void ps_snapshot_free(struct ps_snapshot *s);

#endif
