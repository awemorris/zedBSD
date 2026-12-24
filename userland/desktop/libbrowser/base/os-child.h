/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The child processes of the operating-system layer: starting a helper
 * program that is cut off from the system, talking to it over pipes and a
 * nameless file both sides read and write, waiting on those descriptors,
 * and ending and collecting it.  The engine uses it to read content it does
 * not trust in a process that holds nothing of the engine's.
 *
 * os-child-posix.c and os-child-win32.c implement it; the conventions are
 * those of os.h.  zedBSD and Linux can start such a child (zedBSD with
 * sandbox_spawn, so the child is in its sandbox from its first instruction;
 * Linux with a new process that keeps only the files handed to it, has no
 * environment, the limits set and no new privileges, after which the program
 * confines itself, and ends if it cannot); FreeBSD and Windows cannot, and
 * wb_os_child_available says so.
 *
 * Unlike the rest of the layer, wb_os_child_spawn, wb_os_child_kill and
 * wb_os_child_reap of one child are called from one thread that lives longer
 * than the child: a Linux child may be told to end when the thread that
 * started it does, and the record is freed by whoever collects it.
 *
 * A thread that writes to a child's pipe blocks SIGPIPE first
 * (wb_os_child_block_sigpipe), so a child that ended gives it EPIPE instead
 * of ending this process.
 */

#ifndef KEILAND_BROWSER_OS_CHILD_H
#define KEILAND_BROWSER_OS_CHILD_H

#include "base/os.h"

#include <stddef.h>
#include <stdint.h>

/* The most files handed to a child; its numbers for them are 0 to WB_OS_CHILD_FILES_MAX - 1. */
#define WB_OS_CHILD_FILES_MAX	16U

/* The most descriptors one wait looks at. */
#define WB_OS_CHILD_WAIT_MAX	8U

/* The longest one wait lasts, in milliseconds. */
#define WB_OS_CHILD_WAIT_MS_MAX	1000

/* What a wait looks for and what it finds on a descriptor. */
#define WB_OS_CHILD_READABLE	1U	/* bytes or the end of the file can be read */
#define WB_OS_CHILD_WRITABLE	2U	/* bytes can be written */
#define WB_OS_CHILD_HANGUP	4U	/* the other end is gone, or the descriptor failed (found only) */

/*
 * A child process started by the layer.  wb_os_child_spawn creates it and
 * wb_os_child_reap frees it once the child has ended; until then the child
 * stays the caller's to kill and collect.
 */
struct wb_os_child;

/* One file handed to a child: the caller's descriptor and the number the child has it as. */
struct wb_os_child_file {
	int from;	/* the caller's descriptor; it stays the caller's */
	int to;		/* 0 to WB_OS_CHILD_FILES_MAX - 1, each used once */
};

/*
 * What a child is started with.  A number not named in files is closed in
 * the child (2 included), the environment is empty, and the limits are the
 * smaller of the caller's and these, each of which is more than 0.
 */
struct wb_os_child_plan {
	const char *path;			/* the program; on zedBSD a static one */
	char *const *argv;			/* the arguments, ended by NULL; argv[0] is not NULL */
	const struct wb_os_child_file *files;	/* file_count entries; NULL only when file_count is 0 */
	size_t file_count;			/* at most WB_OS_CHILD_FILES_MAX */
	uint64_t memory_max;			/* the address space, in bytes */
	uint64_t cpu_seconds;			/* the processor time, user and system, in seconds */
	uint64_t write_max;			/* the size a written file may grow to, in bytes */
};

/* One descriptor of a wait.  The caller fills descriptor and wants; wb_os_child_wait fills found. */
struct wb_os_child_wait_item {
	intptr_t descriptor;	/* a descriptor of this layer or a waker's socket; -1: skipped */
	unsigned wants;		/* WB_OS_CHILD_READABLE and/or WB_OS_CHILD_WRITABLE */
	unsigned found;		/* written by the wait: any of the three flags */
};

/* How a child ended. */
struct wb_os_child_end {
	int signalled;		/* 1: ended by a signal; 0: ended itself */
	int code;		/* the signal's number, or the exit status */
	uint64_t cpu_ms;	/* the processor time it used, user and system, in milliseconds */
};

/*
 * Reports whether this system can start an isolated child: 1 on zedBSD and
 * Linux, 0 elsewhere (where every function below that returns an errno value
 * gives ENOTSUP for starting one).
 */
int wb_os_child_available(void);

/*
 * Reports whether there is a program at path that this process may run, for
 * deciding before anything is started whether a child of it can be: 1 or 0
 * (Windows: 0).
 */
int wb_os_child_program(const char *path);

/*
 * Creates a file with no name, of size bytes, to share with a child: it is
 * gone when the last descriptor of it is closed.
 *
 * size:       more than 0.
 * descriptor: receives the read-write, close-on-exec descriptor, or -1 on
 *             failure.
 * The size is sealed on Linux, and no side may map it.
 * Returns 0, EINVAL, ENOSPC, ENOMEM, EMFILE, EACCES, EEXIST, EPERM, EIO,
 * ENOTSUP.
 */
int wb_os_child_shared_file(size_t size, int *descriptor);

/*
 * Creates a pipe to talk to a child over.  Both ends are close-on-exec; the
 * caller's end is non-blocking and the child's end blocks.
 *
 * toward_child: 1 when the caller writes and the child reads; 0 when the
 *               child writes and the caller reads.
 * parent_end:   receives the caller's end, or -1 on failure.
 * child_end:    receives the end to hand to the child, or -1 on failure.
 * Returns 0, EINVAL, EMFILE, ENOMEM, EIO, ENOTSUP (Windows).
 */
int wb_os_child_pipe(int toward_child, int *parent_end, int *child_end);

/*
 * Starts a child.  On Linux every limit is in force before the program runs
 * and the program confines itself; on zedBSD the child is in its sandbox
 * from the start.  A child that could not be started this way is not started
 * at all.
 *
 * child: receives the record, or NULL on failure.
 * Returns 0, EINVAL (a malformed plan, or a limit of 0), ECHILD (the
 * process ignores SIGCHLD or has SA_NOCLDWAIT, so the child could not be
 * collected), ENOENT, EACCES, ENOTDIR, ENAMETOOLONG, ENOEXEC, ENOMEM (also
 * the system's process limit), EMFILE, EBADF (a file not open), EPERM, EIO,
 * ENOTSUP.
 */
int wb_os_child_spawn(const struct wb_os_child_plan *plan, struct wb_os_child **child);

/*
 * Lowers a child's scheduling priority.
 *
 * nice: 0 to 19, the larger the lower.
 * Returns 0, EINVAL, EPERM, EACCES, ESRCH, EIO, ENOTSUP.
 */
int wb_os_child_nice(struct wb_os_child *child, int nice);

/*
 * Ends a child at once (SIGKILL).  It still has to be collected.  A child
 * that has ended already is not an error.
 *
 * Returns 0, EINVAL, EPERM, EIO, ENOTSUP.
 */
int wb_os_child_kill(struct wb_os_child *child);

/*
 * Collects a child that has ended and frees its record.
 *
 * block: 1 to wait until it ends; 0 to look only.
 * end:   receives how it ended (not NULL).
 * Returns 0, EAGAIN (still running, only when block is 0), EINVAL (no child
 * or no end), ENOTSUP, ECHILD (the system has already collected it) or EIO.
 * The record stays after EAGAIN, EINVAL and ENOTSUP and is freed after every
 * other return, with end zeroed unless it is 0.
 */
int wb_os_child_reap(struct wb_os_child *child, int block, struct wb_os_child_end *end);

/*
 * Waits until one of the descriptors can be read or written, or until the
 * time is over.  A wait a signal cuts short returns 0 with nothing found, as
 * a wait that ran out of time does.
 *
 * items:      count items, at most WB_OS_CHILD_WAIT_MAX.
 * timeout_ms: 0 to WB_OS_CHILD_WAIT_MS_MAX; a negative or larger value
 *             waits WB_OS_CHILD_WAIT_MS_MAX.
 * Returns 0, EINVAL, ENOMEM, EIO, ENOTSUP.
 */
int wb_os_child_wait(struct wb_os_child_wait_item *items, size_t count, int timeout_ms);

/*
 * Blocks SIGPIPE in the calling thread alone, for its life; the process's
 * setting does not change.  Returns 0 or an errno value (ENOTSUP: Windows,
 * which has no SIGPIPE).
 */
int wb_os_child_block_sigpipe(void);

/*
 * Writes what fits of length bytes to a descriptor of this layer.
 *
 * written: receives the bytes written, 0 on failure.
 * Returns 0, EINVAL, EAGAIN (the pipe is full), EPIPE (the reader is gone),
 * EBADF, EIO, ENOTSUP.
 */
int wb_os_child_write(int descriptor, const void *bytes, size_t length, size_t *written);

/*
 * Reads what there is, up to capacity bytes, from a descriptor of this
 * layer.
 *
 * count: receives the bytes read; 0 with a return of 0 is the end of the
 *        file.
 * Returns 0, EINVAL, EAGAIN (nothing to read yet), EBADF, EIO, ENOTSUP.
 */
int wb_os_child_read(int descriptor, void *bytes, size_t capacity, size_t *count);

/*
 * Reads exactly length bytes of a shared file from an offset, without
 * moving the file's position (which the child shares).
 *
 * Returns 0, EINVAL, EBADF, EIO (also when the file is shorter), ENOTSUP.
 */
int wb_os_child_read_at(int descriptor, void *bytes, size_t length, uint64_t offset);

/* Closes a descriptor of this layer; -1 does nothing. */
void wb_os_child_close(int descriptor);

#endif
