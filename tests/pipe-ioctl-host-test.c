/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the FIONREAD request on a pipe in src/kern/vfs/pipe.c.
 *
 * The request reports the bytes a read of the pipe could take now, from either
 * end, and refuses every other request with ENOTTY.  The pipe is made by
 * opening a FIFO, as fifo-open-host-test.c does, so that no file layer is
 * needed.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/pipe-ioctl-host-test.c -o <out> && <out>
 *
 * -DPIPE_IOCTL_TEST_PIPE_SOURCE=\"path\" tests another copy of pipe.c (mutations).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/ioctl.h>

/* Host stubs for the kernel primitives used by src/kern/vfs/pipe.c. */
#define KERN_KERN_FILE_H
#define KERN_KERN_INODE_H
#define KERN_KERN_KCRT_H
#define KERN_KERN_KMEM_H
#define KERN_KERN_LOCK_H
#define KERN_KERN_POLL_H
#define KERN_KERN_SIGNAL_H
#define KERN_KERN_THREAD_H
#define KERN_KERN_UACCESS_H
#define KERN_KERN_WAITQ_H

#ifndef O_CLOFORK
#define O_CLOFORK 0x40000000
#endif

#define STUB_SLEEP_LIMIT 4

/* Reports an unreachable user address for a null destination, as the kernel does. */
#define STUB_EFAULT_ADDRESS 0

#define LOCK_RANK_FILE 0
#define WAITQ_INTERRUPTIBLE 1
#define INODE_FIFO 7

typedef struct {
	unsigned value;
} atomic_uint_t;

typedef struct {
	unsigned value;
} refcount_t;

struct spinlock {
	int held;
};

struct mutex {
	int held;
};

struct wait_queue {
	uint64_t sequence;
};

struct thread {
	int unused;
};

struct file;

struct file_ops {
	int (*open)(struct file *file);
	ssize_t (*read)(struct file *file, void *buffer, size_t length);
	ssize_t (*write)(struct file *file, const void *buffer, size_t length);
	int (*ioctl)(struct file *file, unsigned long request, uintptr_t argument);
	int (*poll)(struct file *file, short events, short *revents);
	const void *(*async_key)(struct file *file);
	int (*close)(struct file *file);
};

struct inode {
	int i_type;
	struct mutex i_lock;
	void *i_special;
	void (*i_special_destroy)(void *pointer);
};

struct file {
	const struct file_ops *f_ops;
	void *f_data;
	struct inode *f_inode;
	unsigned f_flags;
};

static struct thread thread0;
static struct thread *curthread = &thread0;
static unsigned stub_sleeps;
static unsigned stub_sigpipes;
static unsigned stub_hangs;
static int (*stub_on_sleep)(unsigned count);

#define atomic_load_acquire(p) ((p)->value)
#define atomic_fetch_add_relaxed(p, v) ((p)->value += (v))
#define atomic_raw_fetch_add_relaxed(p, v) (*(p) += (v))

static inline void
refcount_init(refcount_t *count, unsigned value)
{
	count->value = value;
}

static inline void
refcount_get(refcount_t *count)
{
	count->value++;
}

static inline int
refcount_put(refcount_t *count)
{
	return --count->value == 0;
}

static inline void
spin_init(struct spinlock *lock, int rank, const char *name)
{
	(void)rank;
	(void)name;
	lock->held = 0;
}

static inline unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	lock->held++;
	return 0UL;
}

static inline void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	lock->held--;
}

static inline void
mutex_lock(struct mutex *lock)
{
	lock->held++;
}

static inline void
mutex_unlock(struct mutex *lock)
{
	lock->held--;
}

static inline void
waitq_init(struct wait_queue *queue, const char *name)
{
	(void)name;
	queue->sequence = 1;
}

static inline uint64_t
waitq_sequence(const struct wait_queue *queue)
{
	return queue->sequence;
}

static inline void
waitq_wake_all(struct wait_queue *queue)
{
	queue->sequence++;
}

/* Sleeps like the kernel: no sleep when woken since the sequence, else wait. */
static inline int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t sequence, uint64_t deadline, unsigned flags)
{
	int result;

	(void)deadline;
	(void)flags;
	if (queue->sequence != sequence)
		return EAGAIN;
	stub_sleeps++;

	/* Nobody is left to wake the opener: it would hang for ever. */
	if (stub_sleeps > STUB_SLEEP_LIMIT) {
		stub_hangs++;
		return EINTR;
	}
	result = 0;
	lock->held--;
	if (stub_on_sleep != NULL)
		result = stub_on_sleep(stub_sleeps);
	lock->held++;
	return result;
}

static inline void
poll_notify_object(void *object)
{
	(void)object;
}

static inline void
poll_wait_object(void *object)
{
	(void)object;
}

static inline int
signal_send_thread(struct thread *thread, int number)
{
	(void)thread;
	if (number == SIGPIPE)
		stub_sigpipes++;
	return 0;
}

static inline void *
kern_calloc(size_t count, size_t size)
{
	return calloc(count, size);
}

static inline void
kern_free(void *pointer)
{
	free(pointer);
}

static inline void *
kern_memcpy(void *destination, const void *source, size_t count)
{
	return memcpy(destination, source, count);
}

static inline unsigned
file_status_flags_get(const struct file *file)
{
	return file->f_flags;
}

static inline int
file_create_pseudo(const struct file_ops *ops, int flags, void *data,
    struct file **result)
{
	(void)ops;
	(void)flags;
	(void)data;
	(void)result;
	return ENOMEM;
}

static inline int
file_close(struct file *file)
{
	(void)file;
	return 0;
}

/* Copies a value out to the host address the test passes as the user address. */
static inline int
copyout(const void *source, uintptr_t destination, size_t size)
{
	if (destination == STUB_EFAULT_ADDRESS)
		return EFAULT;
	memcpy((void *)destination, source, size);
	return 0;
}

#ifndef PIPE_IOCTL_TEST_PIPE_SOURCE
#define PIPE_IOCTL_TEST_PIPE_SOURCE "../src/kern/vfs/pipe.c"
#endif
#include PIPE_IOCTL_TEST_PIPE_SOURCE

static struct inode node;
static unsigned failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* Asks FIONREAD of a pipe end; returns the ioctl's error and the count in *count. */
static int
ask(struct file *file, int *count)
{
	*count = -1;
	return file->f_ops->ioctl(file, FIONREAD, (uintptr_t)count);
}

/* Opens both ends of a FIFO that nobody has opened. */
static void
open_ends(struct file *reader, struct file *writer)
{
	memset(&node, 0, sizeof(node));
	node.i_type = INODE_FIFO;
	memset(reader, 0, sizeof(*reader));
	memset(writer, 0, sizeof(*writer));
	reader->f_inode = &node;
	reader->f_ops = &fifo_file_ops;
	reader->f_flags = O_RDWR;
	CHECK(fifo_open_file(reader) == 0);
	writer->f_inode = &node;
	writer->f_ops = &fifo_file_ops;
	writer->f_flags = O_RDWR;
	CHECK(fifo_open_file(writer) == 0);
}

/* Closes both ends and the pipe the inode holds. */
static void
close_ends(struct file *reader, struct file *writer)
{
	CHECK(pipe_close_file(reader) == 0);
	CHECK(pipe_close_file(writer) == 0);
	if (node.i_special != NULL)
		fifo_special_destroy(node.i_special);
	node.i_special = NULL;
	CHECK(pipe_count() == 0);
}

/* The count follows what was written and what was read, and is the same from both ends. */
static void
test_count_follows_traffic(void)
{
	struct file reader;
	struct file writer;
	char buffer[16];
	int count;

	open_ends(&reader, &writer);

	/* An empty pipe has nothing to read. */
	CHECK(ask(&reader, &count) == 0);
	CHECK(count == 0);

	/* Five bytes written are five bytes to read, from either end. */
	CHECK(pipe_write_file(&writer, "hello", 5) == 5);
	CHECK(ask(&reader, &count) == 0);
	CHECK(count == 5);
	CHECK(ask(&writer, &count) == 0);
	CHECK(count == 5);

	/* A read of two leaves three. */
	CHECK(pipe_read_file(&reader, buffer, 2) == 2);
	CHECK(ask(&reader, &count) == 0);
	CHECK(count == 3);

	/* Reading the rest leaves none. */
	CHECK(pipe_read_file(&reader, buffer, 3) == 3);
	CHECK(ask(&reader, &count) == 0);
	CHECK(count == 0);
	close_ends(&reader, &writer);
}

/* A full pipe reports its whole capacity. */
static void
test_full_pipe(void)
{
	struct file reader;
	struct file writer;
	static char fill[KERN_PIPE_CAPACITY];
	int count;

	open_ends(&reader, &writer);
	memset(fill, 'x', sizeof(fill));
	CHECK(pipe_write_file(&writer, fill, sizeof(fill)) == (ssize_t)sizeof(fill));
	CHECK(ask(&reader, &count) == 0);
	CHECK(count == (int)KERN_PIPE_CAPACITY);
	close_ends(&reader, &writer);
}

/* Another request is not the pipe's: ENOTTY, and nothing is written. */
static void
test_other_request_refused(void)
{
	struct file reader;
	struct file writer;
	int count;

	open_ends(&reader, &writer);
	count = 77;
	CHECK(pipe_write_file(&writer, "abc", 3) == 3);
	CHECK(reader.f_ops->ioctl(&reader, FIONREAD + 1, (uintptr_t)&count) == ENOTTY);
	CHECK(count == 77);
	close_ends(&reader, &writer);
}

/* An unreachable destination is reported, not hidden. */
static void
test_bad_destination(void)
{
	struct file reader;
	struct file writer;

	open_ends(&reader, &writer);
	CHECK(pipe_write_file(&writer, "abc", 3) == 3);
	CHECK(reader.f_ops->ioctl(&reader, FIONREAD, 0) == EFAULT);
	close_ends(&reader, &writer);
}

int
main(void)
{
	test_count_follows_traffic();
	test_full_pipe();
	test_other_request_refused();
	test_bad_destination();

	if (failures != 0) {
		printf("pipe-ioctl-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("pipe-ioctl-host-test: ok\n");
	return 0;
}
