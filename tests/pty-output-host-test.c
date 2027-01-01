/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how a pseudo terminal's output reaches its master.
 *
 * tests/pty-output-host-test.sh cuts the output path out of
 * src/kern/tty/tty.c into a header, and this file includes it over stand-ins
 * for the locks, the wait queue and the files.  The master is a reader that
 * is as quick as can be: it is asleep until it is woken, and reads all there
 * is at each wakeup, so every wakeup that finds bytes is one read of its own.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#include <uapi/termios.h>

#include "kern/tty/tty-output.h"

#ifndef O_NONBLOCK
#define O_NONBLOCK 0x0004
#endif

#define TTY_INPUT_MAX 1024U
#define WAITQ_INTERRUPTIBLE 1

/* The stand-ins for the kernel's objects. */
struct spinlock {
	int held;
};

struct wait_queue {
	int unused;
};

struct file {
	int flags;
};

struct tty {
	struct spinlock lock;
	struct wait_queue write_waitq;
	struct termios termios;
	uint8_t input[TTY_INPUT_MAX];
	unsigned input_head;
	unsigned input_tail;
	unsigned input_used;
	unsigned line_used;
	struct tty_column output_column;
	struct tty_column line_column;
	unsigned line_shown;
};

struct pty_pair {
	struct spinlock lock;
	struct wait_queue output_waitq;
	struct tty slave;
	uint8_t output[4096];
	unsigned output_head;
	unsigned output_tail;
	unsigned output_used;
	unsigned active;
	unsigned master_open;
};

struct tty_input_result {
	uint8_t echo[256U * 6U + 4U];
	size_t echo_length;
};

/* The master: whether it reads when woken, and each read it made. */
#define READS_MAX 8192U

static struct pty_pair pair;
static int master_reads;
static uint8_t read_bytes[65536];
static size_t read_used;
static size_t read_ends[READS_MAX];
static unsigned read_count;

/* What a sleep for room does: the bytes the master takes, or an error (EINTR). */
static unsigned sleep_takes;
static int sleep_error;
static unsigned sleep_count;

/* The delays waited out: how much the master had read when each began. */
static size_t delay_at[16];
static unsigned delay_count;
static int delay_error;

static unsigned failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* Takes bytes out of the ring as one read of the master. */
static void
master_take(unsigned count)
{
	if (count > pair.output_used)
		count = pair.output_used;
	if (count == 0)
		return;
	while (count != 0) {
		read_bytes[read_used] = pair.output[pair.output_tail];
		read_used++;
		pair.output_tail = (pair.output_tail + 1U) % sizeof(pair.output);
		pair.output_used--;
		count--;
	}
	read_ends[read_count] = read_used;
	read_count++;
}

/* A lock is taken when no lock is held: the path nests none. */
static unsigned locks_held;

static unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	CHECK(locks_held == 0);
	CHECK(lock->held == 0);
	lock->held = 1;
	locks_held++;
	return 0;
}

static void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	CHECK(lock->held == 1);
	lock->held = 0;
	locks_held--;
}

static void
waitq_wake_all(struct wait_queue *queue)
{
	(void)queue;
	if (master_reads)
		master_take(pair.output_used);
}

static uint64_t
waitq_sequence(struct wait_queue *queue)
{
	(void)queue;
	return 0;
}

static int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock, uint64_t sequence,
    uint64_t deadline, int flags)
{
	(void)queue;
	(void)sequence;
	(void)deadline;
	(void)flags;
	CHECK(lock->held == 1);
	sleep_count++;
	if (sleep_error != 0 || sleep_count > 100000U)
		return EINTR;
	master_take(sleep_takes);
	return 0;
}

static void
poll_notify(void)
{
}

static void
file_async_notify(const void *key)
{
	(void)key;
}

static int
file_status_flags_get(const struct file *file)
{
	return file->flags;
}

static int
tty_output_sleep(struct tty *tty, unsigned milliseconds)
{
	(void)tty;
	(void)milliseconds;
	CHECK(locks_held == 0);
	delay_at[delay_count] = read_used;
	delay_count++;
	return delay_error;
}

#define kern_memcpy memcpy

static ssize_t pty_output_bytes(struct pty_pair *pair, const uint8_t *bytes, size_t length, int nonblocking);

#ifndef PTY_EXTRACTED
#error "PTY_EXTRACTED names the header cut out of tty.c"
#endif
#include PTY_EXTRACTED

/* Starts a case: an open pair whose ring holds some bytes already, under output flags. */
static void
begin(unsigned oflag, unsigned filled, int reads)
{
	memset(&pair, 0, sizeof(pair));
	memset(pair.output, '.', sizeof(pair.output));
	pair.active = 1;
	pair.master_open = 1;
	pair.output_tail = 4000U;
	pair.output_used = filled;
	pair.output_head = (pair.output_tail + filled) % sizeof(pair.output);
	pair.slave.termios.c_oflag = oflag;
	master_reads = reads;
	read_used = 0;
	read_count = 0;
	sleep_takes = 1;
	sleep_error = 0;
	sleep_count = 0;
	delay_count = 0;
	delay_error = 0;
}

/*
 * Types one byte of a line and takes it back as the erase character does,
 * leaving the echo of the erasure in the result.
 */
static void
erase_one(uint8_t byte, struct tty_input_result *result)
{
	unsigned before;

	pair.slave.input[0] = byte;
	pair.slave.input_head = 1;
	pair.slave.input_used = 1;
	pair.slave.line_shown = 1;
	memset(result, 0, sizeof(*result));
	before = tty_edit_column(&pair.slave);
	tty_edit_remove_character_locked(&pair.slave);
	tty_edit_show_taken_back_locked(&pair.slave, result, before);
}

static ssize_t
send(struct file *file, const char *bytes, size_t size, int echo)
{
	return tty_output_pty(&pair.slave, &pair, file, (const uint8_t *)bytes, size, echo);
}

/* Whether the master's reads were exactly one, of these bytes. */
static int
read_once(const char *bytes, size_t size)
{
	return read_count == 1U && read_used == size && memcmp(read_bytes, bytes, size) == 0;
}

/* (a) One Backspace is one read, and so are the erasure of a control byte and of a whole line. */
static void
test_erase(void)
{
	struct tty_input_result result;
	unsigned index;
	unsigned at;
	int split;

	begin(OPOST | ONLCR, 0, 1);
	pair.slave.termios.c_lflag = ECHO | ECHOE | ECHOCTL;
	pair.slave.output_column.column = 5;
	erase_one('a', &result);
	CHECK(send(NULL, (const char *)result.echo, result.echo_length, 1) == 3);
	CHECK(read_once("\b \b", 3));
	CHECK(pair.slave.output_column.column == 4);

	/* An echo leaves the line shown as it is. */
	CHECK(pair.slave.line_shown == 1U);

	begin(OPOST | ONLCR, 0, 1);
	pair.slave.termios.c_lflag = ECHO | ECHOE | ECHOCTL;
	erase_one(0x01, &result);
	(void)send(NULL, (const char *)result.echo, result.echo_length, 1);
	CHECK(read_once("\b \b\b \b", 6));

	/* A line of 80 is one read; the reads of a longer one each hold whole erasures. */
	for (index = 0; index < 2U; index++) {
		begin(OPOST | ONLCR, 0, 1);
		pair.slave.termios.c_lflag = ECHO | ECHOE | ECHOKE;
		pair.slave.input_used = 80U + index * 170U;
		pair.slave.input_head = pair.slave.input_used;
		pair.slave.line_shown = 1;
		memset(pair.slave.input, 'x', sizeof(pair.slave.input));
		memset(&result, 0, sizeof(result));
		tty_kill_line_locked(&pair.slave, &result);
		CHECK(result.echo_length == (80U + index * 170U) * 3U);
		(void)send(NULL, (const char *)result.echo, result.echo_length, 1);
		CHECK(read_used == result.echo_length);
		if (index == 0) {
			CHECK(read_count == 1U);
		} else {
			CHECK(read_count <= 4U);
			split = 0;
			for (at = 0; at < read_count; at++) {
				if (read_ends[at] % 3U != 0)
					split = 1;
			}
			CHECK(!split);
		}
	}
}

/* (b) An echo shows nothing of itself until all of it has room, and a signal drops it whole. */
static void
test_echo_full(void)
{
	begin(OPOST, 4094U, 0);
	CHECK(send(NULL, "\b \b", 3, 1) == 3);
	CHECK(sleep_count == 1U);
	CHECK(read_used == 1U);
	CHECK(pair.output_used == 4096U);

	begin(OPOST, 4094U, 0);
	pair.slave.output_column.column = 7;
	sleep_error = EINTR;
	(void)send(NULL, "\b \b", 3, 1);
	CHECK(pair.output_used == 4094U);
	CHECK(pair.slave.output_column.column == 7U);

	/* A master that closed takes nothing. */
	begin(OPOST, 4094U, 0);
	pair.master_open = 0;
	CHECK(send(NULL, "\b \b", 3, 1) == -EIO);
	CHECK(pair.output_used == 4094U);
	CHECK(sleep_count == 0U);
}

/* (c) A write is one read too, its newlines sent as two bytes; without OPOST the bytes pass as they are. */
static void
test_write(void)
{
	struct file file = { 0 };

	/* A program's write also leaves a line being edited not shown as typed. */
	begin(OPOST | ONLCR, 0, 1);
	pair.slave.line_shown = 1;
	CHECK(send(&file, "ab\ncd", 5, 0) == 5);
	CHECK(read_once("ab\r\ncd", 6));
	CHECK(pair.slave.output_column.column == 2U);
	CHECK(pair.slave.line_shown == 0U);

	begin(0, 0, 1);
	pair.slave.output_column.column = 9;
	pair.slave.line_shown = 1;
	CHECK(send(&file, "ab\ncd", 5, 0) == 5);
	CHECK(read_once("ab\ncd", 5));
	CHECK(pair.slave.output_column.column == 9U);
	CHECK(pair.slave.line_shown == 0U);

	/* An empty write does nothing. */
	begin(OPOST, 0, 1);
	CHECK(send(&file, "", 0, 0) == 0);
	CHECK(read_count == 0U);
}

/* (d) A write that must not wait takes the bytes that fit whole, and moves the column by those alone. */
static void
test_nonblocking(void)
{
	struct file file = { O_NONBLOCK };

	begin(OPOST | ONLCR, 4093U, 0);
	CHECK(send(&file, "ab\ncd", 5, 0) == 2);
	CHECK(pair.output_used == 4095U);
	CHECK(pair.slave.output_column.column == 2U);

	/* A newline does not go in by half. */
	begin(OPOST | ONLCR, 4095U, 0);
	pair.slave.output_column.column = 3;
	CHECK(send(&file, "\nab", 3, 0) == -EAGAIN);
	CHECK(pair.output_used == 4095U);
	CHECK(pair.slave.output_column.column == 3U);
	CHECK(sleep_count == 0U);

	begin(OPOST | ONLCR, 4094U, 0);
	CHECK(send(&file, "\nab", 3, 0) == 1);
	CHECK(pair.output_used == 4096U);

	/* A full ring takes nothing; a carriage return that sends nothing counts as written. */
	begin(OPOST | ONOCR, 4096U, 0);
	CHECK(send(&file, "x", 1, 0) == -EAGAIN);
	CHECK(send(&file, "\rx", 2, 0) == 1);
	CHECK(sleep_count == 0U);
}

/* (e) A write larger than the ring arrives whole and in order, and a signal reports what went in. */
static void
test_blocking(void)
{
	static char text[10000];
	struct file file = { 0 };
	size_t at;
	int wrong;

	for (at = 0; at < sizeof(text); at++)
		text[at] = (char)('a' + at % 23U);
	begin(OPOST | ONLCR, 0, 0);
	sleep_takes = 7;
	CHECK(send(&file, text, sizeof(text), 0) == (ssize_t)sizeof(text));
	master_take(4096U);
	CHECK(read_used == sizeof(text));
	CHECK(memcmp(read_bytes, text, sizeof(text)) == 0);
	CHECK(pair.slave.output_column.column == sizeof(text));

	begin(OPOST | ONLCR, 4000U, 0);
	sleep_error = EINTR;
	CHECK(send(&file, text, sizeof(text), 0) == 96);
	CHECK(pair.slave.output_column.column == 96U);

	begin(OPOST | ONLCR, 4096U, 0);
	sleep_error = EINTR;
	CHECK(send(&file, text, sizeof(text), 0) == -EINTR);

	/* Newlines are never cut in two, wherever the ring fills up. */
	memset(text, '\n', sizeof(text));
	begin(OPOST | ONLCR, 1U, 0);
	sleep_takes = 1;
	CHECK(send(&file, text, 3000, 0) == 3000);
	master_take(4096U);
	CHECK(read_used == 6001U);
	wrong = 0;
	for (at = 0; at < 3000U; at++) {
		if (read_bytes[1U + at * 2U] != '\r' || read_bytes[2U + at * 2U] != '\n')
			wrong = 1;
	}
	CHECK(!wrong);

	begin(OPOST | ONLCR, 4095U, 0);
	sleep_error = EINTR;
	CHECK(send(&file, "\n", 1, 0) == -EINTR);
	CHECK(pair.output_used == 4095U);

	/* The master closes: what went in is reported first, and then the error. */
	begin(OPOST | ONLCR, 4090U, 0);
	pair.master_open = 0;
	CHECK(send(&file, "0123456789", 10, 0) == 6);
	CHECK(send(&file, "6789", 4, 0) == -EIO);
}

/* (f) A delay is waited out after the bytes up to it are with the master, and not by an echo or a file that must not wait. */
static void
test_delay(void)
{
	struct file file = { 0 };

	begin(OPOST | BS1, 0, 1);
	CHECK(send(&file, "ab\bcd", 5, 0) == 5);
	CHECK(delay_count == 1U && delay_at[0] == 3U);
	CHECK(read_count == 2U && read_ends[0] == 3U && read_ends[1] == 5U);

	begin(OPOST | BS1, 0, 1);
	delay_error = EINTR;
	CHECK(send(&file, "ab\bcd", 5, 0) == 3);
	CHECK(read_used == 3U);
	CHECK(pair.slave.output_column.column == 1U);

	begin(OPOST | BS1, 0, 1);
	(void)send(NULL, "\b \b", 3, 1);
	CHECK(delay_count == 0U);
	CHECK(read_once("\b \b", 3));

	begin(OPOST | BS1, 0, 1);
	file.flags = O_NONBLOCK;
	CHECK(send(&file, "ab\bcd", 5, 0) == 5);
	CHECK(delay_count == 0U);
	CHECK(read_once("ab\bcd", 5));
}

int
main(void)
{
	test_erase();
	test_echo_full();
	test_write();
	test_nonblocking();
	test_blocking();
	test_delay();

	if (failures != 0) {
		printf("pty-output-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("pty-output-host-test: ok\n");
	return 0;
}
