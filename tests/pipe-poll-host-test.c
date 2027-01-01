/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for what poll says of a pipe in src/kern/vfs/pipe.c.
 *
 * A write of up to PIPE_BUF bytes is whole or nothing, so the write end is
 * ready only while that many bytes fit: an event loop that writes when poll
 * says it may must not go round without writing.  Nor does a read or a write
 * that moved nothing tell of a change, which a program that reads or writes on
 * SIGIO would take as another turn.  The pipe is made by opening a FIFO, as
 * fifo-open-host-test.c does, so that no file layer is needed.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/pipe-poll-host-test.c -o <out> && <out>
 *
 * -DPIPE_POLL_TEST_PIPE_SOURCE=\"path\" tests another copy of pipe.c (mutations).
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

/* How often the pipe told of a change. */
static unsigned stub_notices;

static inline void
poll_notify_object(void *object)
{
	(void)object;
	stub_notices++;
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

#ifndef PIPE_POLL_TEST_PIPE_SOURCE
#define PIPE_POLL_TEST_PIPE_SOURCE "../src/kern/vfs/pipe.c"
#endif
#include PIPE_POLL_TEST_PIPE_SOURCE

/* How often the event loop below may go round before it is called endless. */
#define LOOP_LIMIT 1000U

/* The FIFO both ends of a case are opened on. */
static struct inode node;

/* How many checks did not hold. */
static unsigned failures;

/* The bytes the writes take and the reads fill. */
static char bytes[KERN_PIPE_CAPACITY];

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* Opens a read end and a write end, neither of which waits. */
static void
open_ends(struct file *reader, struct file *writer)
{
	memset(&node, 0, sizeof(node));
	node.i_type = INODE_FIFO;
	memset(reader, 0, sizeof(*reader));
	memset(writer, 0, sizeof(*writer));
	reader->f_inode = &node;
	reader->f_ops = &fifo_file_ops;
	reader->f_flags = O_RDONLY | O_NONBLOCK;
	CHECK(fifo_open_file(reader) == 0);
	writer->f_inode = &node;
	writer->f_ops = &fifo_file_ops;
	writer->f_flags = O_WRONLY | O_NONBLOCK;
	CHECK(fifo_open_file(writer) == 0);
}

/* Drops the pipe the inode holds, once both ends are closed. */
static void
drop_pipe(void)
{
	if (node.i_special != NULL)
		fifo_special_destroy(node.i_special);
	node.i_special = NULL;
	CHECK(pipe_count() == 0);
}

/* Closes both ends and the pipe the inode holds. */
static void
close_ends(struct file *reader, struct file *writer)
{
	CHECK(pipe_close_file(reader) == 0);
	CHECK(pipe_close_file(writer) == 0);
	drop_pipe();
}

/* Fills the pipe and reads until the given room is left. */
static void
leave_room(struct file *reader, struct file *writer, size_t room)
{
	CHECK(pipe_write_file(writer, bytes, sizeof(bytes)) == (ssize_t)sizeof(bytes));
	if (room != 0)
		CHECK(pipe_read_file(reader, bytes, room) == (ssize_t)room);
}

/* Reports which of the asked conditions an end has. */
static short
ask(struct file *file, short events)
{
	short found;

	found = -1;
	CHECK(file->f_ops->poll(file, events, &found) == 0);
	return found;
}

/*
 * An event loop that writes messages of PIPE_BUF bytes when poll says it may
 * does not go round without writing, whatever little room a reader left.
 */
static void
test_event_loop_waits(void)
{
	struct file reader;
	struct file writer;
	unsigned empty_turns;
	size_t room;

	for (room = 0; room <= KERN_PIPE_BUF; room++) {
		open_ends(&reader, &writer);
		leave_room(&reader, &writer, room);

		/* Goes on while poll says ready and the write takes nothing. */
		empty_turns = 0;
		while (empty_turns < LOOP_LIMIT) {
			if ((ask(&writer, POLLOUT) & POLLOUT) == 0)
				break;
			if (pipe_write_file(&writer, bytes, KERN_PIPE_BUF) > 0)
				break;
			empty_turns++;
		}

		if (empty_turns != 0) {
			printf("FAIL room %u: %u turns were ready and wrote nothing\n",
			    (unsigned)room, empty_turns);
			failures++;
		}
		close_ends(&reader, &writer);
	}
}

/* The write end becomes ready at a room of exactly PIPE_BUF bytes. */
static void
test_ready_at_pipe_buf(void)
{
	static const size_t rooms[] = {
		0, 1, KERN_PIPE_BUF - 1, KERN_PIPE_BUF, KERN_PIPE_BUF + 1,
		KERN_PIPE_CAPACITY
	};
	struct file reader;
	struct file writer;
	short expected;
	size_t i;

	for (i = 0; i < sizeof(rooms) / sizeof(rooms[0]); i++) {
		open_ends(&reader, &writer);
		leave_room(&reader, &writer, rooms[i]);
		expected = 0;
		if (rooms[i] >= KERN_PIPE_BUF)
			expected = POLLOUT | POLLWRNORM;
		CHECK(ask(&writer, POLLOUT | POLLWRNORM) == expected);
		CHECK(ask(&writer, POLLOUT) == (expected & POLLOUT));
		CHECK(ask(&writer, 0) == 0);
		close_ends(&reader, &writer);
	}
}

/* A write of any length takes something when the write end was ready. */
static void
test_ready_write_moves_bytes(void)
{
	static const size_t lengths[] = {
		1, KERN_PIPE_BUF - 1, KERN_PIPE_BUF, KERN_PIPE_BUF + 1, 4096
	};
	struct file reader;
	struct file writer;
	size_t i;

	for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		open_ends(&reader, &writer);
		leave_room(&reader, &writer, KERN_PIPE_BUF);
		CHECK(ask(&writer, POLLOUT) == POLLOUT);
		CHECK(pipe_write_file(&writer, bytes, lengths[i]) > 0);
		close_ends(&reader, &writer);
	}
}

/* A short write is whole or nothing, and a long one takes the room there is. */
static void
test_write_into_little_room(void)
{
	struct file reader;
	struct file writer;

	open_ends(&reader, &writer);
	leave_room(&reader, &writer, 100);
	CHECK(pipe_write_file(&writer, bytes, KERN_PIPE_BUF) == -EAGAIN);
	CHECK(pipe_write_file(&writer, bytes, 101) == -EAGAIN);
	CHECK(pipe_write_file(&writer, bytes, KERN_PIPE_BUF + 1) == 100);
	CHECK(pipe_write_file(&writer, bytes, KERN_PIPE_BUF + 1) == -EAGAIN);
	close_ends(&reader, &writer);
}

/* The read end is ready with one byte, and with the end of the data. */
static void
test_read_end(void)
{
	struct file reader;
	struct file writer;

	open_ends(&reader, &writer);
	CHECK(ask(&reader, POLLIN) == 0);
	CHECK(pipe_write_file(&writer, bytes, 1) == 1);
	CHECK(ask(&reader, POLLIN | POLLOUT) == POLLIN);
	CHECK(pipe_read_file(&reader, bytes, 1) == 1);
	CHECK(pipe_close_file(&writer) == 0);
	CHECK(ask(&reader, POLLIN) == (POLLIN | POLLHUP));
	CHECK(pipe_close_file(&reader) == 0);
	drop_pipe();
}

/* A read or a write tells of a change once when it moved bytes, and never when it moved none. */
static void
test_tells_only_of_changes(void)
{
	struct file reader;
	struct file writer;

	open_ends(&reader, &writer);

	/* Nothing to read. */
	stub_notices = 0;
	CHECK(pipe_read_file(&reader, bytes, 1) == -EAGAIN);
	CHECK(stub_notices == 0);

	/* Room for none of a short write, whole or nothing. */
	leave_room(&reader, &writer, 100);
	stub_notices = 0;
	CHECK(pipe_write_file(&writer, bytes, KERN_PIPE_BUF) == -EAGAIN);
	CHECK(stub_notices == 0);

	/* A part of a long write is told of, and the next one, which finds no room, is not. */
	CHECK(pipe_write_file(&writer, bytes, KERN_PIPE_BUF + 1) == 100);
	CHECK(stub_notices == 1);
	CHECK(pipe_write_file(&writer, bytes, KERN_PIPE_BUF + 1) == -EAGAIN);
	CHECK(stub_notices == 1);

	/* The room a read makes is told of. */
	CHECK(pipe_read_file(&reader, bytes, 1) == 1);
	CHECK(stub_notices == 2);
	close_ends(&reader, &writer);
}

/* A write end nobody reads is in error, not ready, however full the pipe is. */
static void
test_no_reader(void)
{
	struct file reader;
	struct file writer;

	open_ends(&reader, &writer);
	CHECK(pipe_close_file(&reader) == 0);
	CHECK(ask(&writer, POLLOUT) == POLLERR);
	CHECK(pipe_close_file(&writer) == 0);
	drop_pipe();
}

int
main(void)
{
	test_event_loop_waits();
	test_ready_at_pipe_buf();
	test_ready_write_moves_bytes();
	test_write_into_little_room();
	test_read_end();
	test_tells_only_of_changes();
	test_no_reader();

	if (failures != 0) {
		printf("pipe-poll-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("pipe-poll-host-test: ok\n");
	return 0;
}
