/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the blocking open of a FIFO in src/kern/vfs/pipe.c.
 *
 * An opener that waits for the other side must return once that side has
 * joined, even when the other side already left again before the opener ran
 * (BUG-770).  The wait queue is modelled in one thread: when the opener
 * sleeps, a hook runs what another CPU would do meanwhile.  A second sleep
 * with nothing left to wake the opener would hang for ever, so the stub
 * counts it.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/fifo-open-host-test.c -o <out> && <out>
 *
 * -DFIFO_TEST_PIPE_SOURCE=\"path\" tests another copy of pipe.c (mutations).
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

/* The test never asks FIONREAD, so the copy to the user is not reached. */
static inline int
copyout(const void *source, uintptr_t destination, size_t size)
{
	(void)source;
	(void)destination;
	(void)size;
	return EFAULT;
}

#ifndef FIFO_TEST_PIPE_SOURCE
#define FIFO_TEST_PIPE_SOURCE "../src/kern/vfs/pipe.c"
#endif
#include FIFO_TEST_PIPE_SOURCE

static struct inode node;
static unsigned failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* What another CPU does at the Nth sleep of the opener. */
struct step {
	int active;
	unsigned flags;
	int write;
	int keep;
	int interrupt;
};

#define STEP_MAX 4

static struct step steps[STEP_MAX];
static struct file kept;

/* Opens the FIFO as the other side would on another CPU. */
static int
peer_open(struct file *file, unsigned flags)
{
	memset(file, 0, sizeof(*file));
	file->f_inode = &node;
	file->f_ops = &fifo_file_ops;
	file->f_flags = flags;
	return fifo_open_file(file);
}

/* Runs the step of this sleep: opens, may write one byte, closes or keeps. */
static int
run_step(unsigned count)
{
	struct file peer;
	struct file *use;
	struct step *step;
	char byte;

	byte = 'x';
	if (count >= STEP_MAX || !steps[count].active)
		return 0;
	step = &steps[count];
	use = step->keep ? &kept : &peer;
	CHECK(peer_open(use, step->flags) == 0);
	if (step->write)
		CHECK(pipe_write_file(use, &byte, 1) == 1);
	if (!step->keep)
		CHECK(pipe_close_file(use) == 0);
	if (step->interrupt)
		return EINTR;
	return 0;
}

/* Starts a case with a FIFO that nobody has opened. */
static void
case_begin(void)
{
	memset(&node, 0, sizeof(node));
	node.i_type = INODE_FIFO;
	memset(steps, 0, sizeof(steps));
	stub_sleeps = 0;
	stub_sigpipes = 0;
	stub_on_sleep = run_step;
}

/* Ends a case and drops the pipe attached to the inode. */
static void
case_end(void)
{
	stub_on_sleep = NULL;
	if (node.i_special != NULL)
		fifo_special_destroy(node.i_special);
	node.i_special = NULL;
	CHECK(pipe_count() == 0);
}

/* (a) A reader returns when a writer opened, wrote and closed meanwhile. */
static void
test_reader_writer_passes(void)
{
	struct file self;
	char byte;

	case_begin();
	steps[1] = (struct step){ .active = 1, .flags = O_WRONLY, .write = 1 };
	byte = 0;
	CHECK(peer_open(&self, O_RDONLY) == 0);
	CHECK(stub_sleeps == 1);
	CHECK(pipe_read_file(&self, &byte, 1) == 1);
	CHECK(byte == 'x');
	CHECK(pipe_close_file(&self) == 0);
	case_end();
}

/* (b) A writer returns when a reader opened and closed meanwhile. */
static void
test_writer_reader_passes(void)
{
	struct file self;
	char byte;

	case_begin();
	steps[1] = (struct step){ .active = 1, .flags = O_RDONLY | O_NONBLOCK };
	byte = 'y';
	CHECK(peer_open(&self, O_WRONLY) == 0);
	CHECK(stub_sleeps == 1);
	CHECK(pipe_write_file(&self, &byte, 1) == -EPIPE);
	CHECK(stub_sigpipes == 1);
	CHECK(pipe_close_file(&self) == 0);
	case_end();
}

/* (c) A peer that came and went before the open does not satisfy it. */
static void
test_old_generation_waits(void)
{
	struct file old;
	struct file self;

	/* A writer opened and closed before the reader came. */
	case_begin();
	steps[2] = (struct step){ .active = 1, .flags = O_WRONLY };
	CHECK(peer_open(&old, O_RDWR) == 0);
	CHECK(pipe_close_file(&old) == 0);
	CHECK(peer_open(&self, O_RDONLY) == 0);
	CHECK(stub_sleeps == 2);
	CHECK(pipe_close_file(&self) == 0);
	case_end();

	/* A reader opened and closed before the writer came. */
	case_begin();
	steps[2] = (struct step){ .active = 1, .flags = O_RDONLY | O_NONBLOCK };
	CHECK(peer_open(&old, O_RDWR) == 0);
	CHECK(pipe_close_file(&old) == 0);
	CHECK(peer_open(&self, O_WRONLY) == 0);
	CHECK(stub_sleeps == 2);
	CHECK(pipe_close_file(&self) == 0);
	case_end();
}

/* (d) Another reader opening does not end a reader's wait. */
static void
test_other_reader_does_not_wake(void)
{
	struct file self;

	case_begin();
	steps[1] = (struct step){ .active = 1, .flags = O_RDONLY | O_NONBLOCK };
	steps[2] = (struct step){ .active = 1, .flags = O_WRONLY };
	CHECK(peer_open(&self, O_RDONLY) == 0);
	CHECK(stub_sleeps == 2);
	CHECK(pipe_close_file(&self) == 0);
	case_end();
}

/* (e) An opener for both directions wakes a waiting reader or writer. */
static void
test_read_write_opener_wakes_both(void)
{
	struct file self;

	/* A waiting reader is woken. */
	case_begin();
	steps[1] = (struct step){ .active = 1, .flags = O_RDWR, .keep = 1 };
	CHECK(peer_open(&self, O_RDONLY) == 0);
	CHECK(stub_sleeps == 1);
	CHECK(pipe_close_file(&self) == 0);
	CHECK(pipe_close_file(&kept) == 0);
	case_end();

	/* A waiting writer is woken. */
	case_begin();
	steps[1] = (struct step){ .active = 1, .flags = O_RDWR, .keep = 1 };
	CHECK(peer_open(&self, O_WRONLY) == 0);
	CHECK(stub_sleeps == 1);
	CHECK(pipe_close_file(&self) == 0);
	CHECK(pipe_close_file(&kept) == 0);
	case_end();

	/* The opener for both directions does not wait itself. */
	case_begin();
	CHECK(peer_open(&self, O_RDWR) == 0);
	CHECK(stub_sleeps == 0);
	CHECK(pipe_close_file(&self) == 0);
	case_end();
}

/* (g) An interrupted open leaves no stale data in the emptied pipe. */
static void
test_interrupted_open_empties_ring(void)
{
	struct file self;
	struct file reader;
	struct file writer;
	char byte;

	case_begin();

	/* A writer passes with one byte, and the sleep reports a signal. */
	steps[1] = (struct step){ .active = 1, .flags = O_WRONLY, .write = 1,
	    .interrupt = 1 };
	CHECK(peer_open(&self, O_RDONLY) == EINTR);
	CHECK(stub_sleeps == 1);
	stub_on_sleep = NULL;

	/* The next pair of openers does not read the old byte. */
	CHECK(peer_open(&reader, O_RDONLY | O_NONBLOCK) == 0);
	CHECK(peer_open(&writer, O_WRONLY) == 0);
	byte = 0;
	CHECK(pipe_read_file(&reader, &byte, 1) == -EAGAIN);
	CHECK(pipe_close_file(&reader) == 0);
	CHECK(pipe_close_file(&writer) == 0);
	case_end();
}

int
main(void)
{
	test_reader_writer_passes();
	test_writer_reader_passes();
	test_old_generation_waits();
	test_other_reader_does_not_wake();
	test_read_write_opener_wakes_both();
	test_interrupted_open_empties_ring();

	if (failures != 0) {
		printf("fifo-open-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("fifo-open-host-test: ok\n");
	return 0;
}
