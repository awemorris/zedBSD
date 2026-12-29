/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the record locks in src/kern/vfs/record-lock.c.
 *
 * A get command (F_GETLK, F_OFD_GETLK) only reports another owner's lock,
 * so it must succeed on a descriptor whatever its open mode is, while a set
 * command still fails with EBADF when the lock type does not agree with the
 * open mode (BUG-813).  The kernel primitives are stubbed in one thread.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/record-lock-host-test.c -o <out> && <out>
 *
 * -DRECORD_LOCK_TEST_SOURCE=\"path\" tests another copy of record-lock.c
 * (mutations).  A relative path is read from the directory of this file.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/unistd.h>

/* Host stubs for the kernel primitives used by src/kern/vfs/record-lock.c. */
#define KERN_KERN_FILE_H
#define KERN_KERN_INODE_H
#define KERN_KERN_KMEM_H
#define KERN_KERN_PROCESS_H
#define KERN_KERN_WAITQ_H

#define LOCK_RANK_RECORD_LOCK 0
#define WAITQ_INTERRUPTIBLE 1
#define INODE_REG 1

struct spinlock {
	int held;
};

struct mutex {
	int held;
};

struct wait_queue {
	uint64_t sequence;
};

struct record_lock_state;

struct inode {
	int i_type;
	struct mutex i_lock;
	int64_t i_size;
	struct record_lock_state *i_record_locks;
};

struct file {
	struct inode *f_inode;
	struct mutex f_lock;
	int64_t f_offset;
	int flags;
	struct file *f_inner;
};

struct process {
	int pid;
	int refs;
};

static void
spin_init(struct spinlock *lock, int rank, const char *name)
{
	(void)rank;
	(void)name;
	lock->held = 0;
}

static unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	lock->held = 1;
	return 0;
}

static void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	lock->held = 0;
}

static void
mutex_lock(struct mutex *mutex)
{
	mutex->held = 1;
}

static void
mutex_unlock(struct mutex *mutex)
{
	mutex->held = 0;
}

static void
waitq_init(struct wait_queue *queue, const char *name)
{
	(void)name;
	queue->sequence = 0;
}

static uint64_t
waitq_sequence(struct wait_queue *queue)
{
	return queue->sequence;
}

/* Nothing in this test may block: a sleep means a wrong conflict. */
static int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock, uint64_t sequence,
    int flags, int timeout)
{
	(void)queue;
	(void)lock;
	(void)sequence;
	(void)flags;
	(void)timeout;
	fprintf(stderr, "unexpected sleep\n");
	exit(2);
}

static void
waitq_wake_all(struct wait_queue *queue)
{
	queue->sequence++;
}

static void *
kern_calloc(size_t count, size_t size)
{
	return calloc(count, size);
}

static void
kern_free(void *pointer)
{
	free(pointer);
}

static void
process_ref(struct process *process)
{
	process->refs++;
}

static void
process_release(struct process *process)
{
	process->refs--;
}

static int
file_status_flags_get(struct file *file)
{
	return file->flags;
}

/* The same decisions as file_access_readable() in src/kern/vfs/file.c. */
static int
file_access_readable(int flags)
{
	int mode;

	mode = flags & O_ACCMODE;
	return mode == O_RDONLY || mode == O_RDWR;
}

/* The same decisions as file_access_writable() in src/kern/vfs/file.c. */
static int
file_access_writable(int flags)
{
	int mode;

	mode = flags & O_ACCMODE;
	return mode == O_WRONLY || mode == O_RDWR;
}

#ifndef RECORD_LOCK_TEST_SOURCE
#define RECORD_LOCK_TEST_SOURCE "../src/kern/vfs/record-lock.c"
#endif
#include RECORD_LOCK_TEST_SOURCE

static int failures;

/* Reports one case; a wanted error of 0 also compares the lock found. */
static void
expect(const char *name, int got_error, int want_error, int got_type,
    int want_type, int got_pid, int want_pid)
{
	int ok;

	ok = got_error == want_error;
	if (want_error == 0)
		ok = ok && got_type == want_type && got_pid == want_pid;
	printf("%s %s: error %d type %d pid %d\n", ok ? "PASS" : "FAIL", name,
	    got_error, got_type, got_pid);
	if (!ok)
		failures++;
}

static struct flock_record
request_make(int type, int64_t start, int64_t length)
{
	struct flock_record request;

	memset(&request, 0, sizeof(request));
	request.type = (int16_t)type;
	request.whence = SEEK_SET;
	request.start = start;
	request.length = length;
	return request;
}

int
main(void)
{
	struct inode inode = { INODE_REG, { 0 }, 100, NULL };
	struct process parent = { 100, 1 };
	struct process child = { 200, 1 };
	struct file parent_file = { &inode, { 0 }, 0, O_RDWR, NULL };
	struct file read_file = { &inode, { 0 }, 0, O_RDONLY, NULL };
	struct file write_file = { &inode, { 0 }, 0, O_WRONLY, NULL };
	struct file ofd_file = { &inode, { 0 }, 0, O_RDWR, NULL };
	struct flock_record request;
	int error;

	/* The parent write-locks 0..3 as a process owner. */
	request = request_make(F_WRLCK, 0, 4);
	error = record_lock_fcntl(&parent, &parent_file, F_SETLK, &request);
	expect("setup F_SETLK F_WRLCK", error, 0, 0, 0, 0, 0);

	/* A get command ignores the open mode (the bug). */
	request = request_make(F_WRLCK, 2, 4);
	error = record_lock_fcntl(&child, &read_file, F_GETLK, &request);
	expect("F_GETLK F_WRLCK on O_RDONLY", error, 0, request.type,
	    F_WRLCK, request.pid, 100);

	request = request_make(F_WRLCK, 2, 4);
	error = record_lock_fcntl(&child, &parent_file, F_GETLK, &request);
	expect("F_GETLK F_WRLCK on O_RDWR", error, 0, request.type,
	    F_WRLCK, request.pid, 100);

	request = request_make(F_RDLCK, 2, 4);
	error = record_lock_fcntl(&child, &write_file, F_GETLK, &request);
	expect("F_GETLK F_RDLCK on O_WRONLY", error, 0, request.type,
	    F_WRLCK, request.pid, 100);

	request = request_make(F_WRLCK, 2, 4);
	error = record_lock_fcntl(&child, &read_file, F_OFD_GETLK, &request);
	expect("F_OFD_GETLK F_WRLCK on O_RDONLY", error, 0, request.type,
	    F_WRLCK, request.pid, 100);

	request = request_make(F_RDLCK, 2, 4);
	error = record_lock_fcntl(&child, &write_file, F_OFD_GETLK, &request);
	expect("F_OFD_GETLK F_RDLCK on O_WRONLY", error, 0, request.type,
	    F_WRLCK, request.pid, 100);

	/* No conflict: the range lies beyond the lock. */
	request = request_make(F_WRLCK, 10, 4);
	error = record_lock_fcntl(&child, &read_file, F_GETLK, &request);
	expect("F_GETLK F_WRLCK on O_RDONLY without conflict", error, 0,
	    request.type, F_UNLCK, request.pid, 0);

	/* A set command still checks the lock type against the open mode. */
	request = request_make(F_WRLCK, 10, 4);
	error = record_lock_fcntl(&child, &read_file, F_SETLK, &request);
	expect("F_SETLK F_WRLCK on O_RDONLY", error, EBADF, 0, 0, 0, 0);

	request = request_make(F_RDLCK, 10, 4);
	error = record_lock_fcntl(&child, &write_file, F_SETLK, &request);
	expect("F_SETLK F_RDLCK on O_WRONLY", error, EBADF, 0, 0, 0, 0);

	request = request_make(F_WRLCK, 10, 4);
	error = record_lock_fcntl(&child, &read_file, F_OFD_SETLK, &request);
	expect("F_OFD_SETLK F_WRLCK on O_RDONLY", error, EBADF, 0, 0, 0, 0);

	request = request_make(F_RDLCK, 10, 4);
	error = record_lock_fcntl(&child, &write_file, F_SETLKW, &request);
	expect("F_SETLKW F_RDLCK on O_WRONLY", error, EBADF, 0, 0, 0, 0);

	/* A lock owned by an open file description reports pid -1. */
	request = request_make(F_WRLCK, 50, 0);
	error = record_lock_fcntl(&parent, &ofd_file, F_OFD_SETLK, &request);
	expect("setup F_OFD_SETLK F_WRLCK", error, 0, 0, 0, 0, 0);

	request = request_make(F_RDLCK, 60, 1);
	error = record_lock_fcntl(&child, &write_file, F_GETLK, &request);
	expect("F_GETLK F_RDLCK on O_WRONLY against an OFD lock", error, 0,
	    request.type, F_WRLCK, request.pid, -1);

	/* A whole-file lock never looks at the open mode. */
	error = record_lock_flock(&child, &read_file, LOCK_EX | LOCK_NB);
	expect("flock LOCK_EX on O_RDONLY conflicts", error, EAGAIN, 0, 0, 0,
	    0);

	record_lock_inode_destroy(&inode);
	printf("%s (%d failures)\n", failures != 0 ? "FAILED" : "OK", failures);
	return failures != 0;
}
