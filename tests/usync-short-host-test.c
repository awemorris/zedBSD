/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests what a wait on a user word (src/kern/proc/usync.c) does when memory
 * is too short to read the word: it sleeps for a short while and asks its
 * caller to look again, and never reports ENOMEM, which a lock call would
 * hand to a program that goes on without the lock.
 *
 * The sleep, the clock and the user memory are the test's own.
 */

#include <kern/clock.h>
#include <kern/lock.h>
#include <kern/uaccess.h>
#include <kern/usync.h>
#include <kern/waitq.h>
#include <uapi/errno.h>

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));

#define NOW		1000U
#define KEY		0x10000U
#define WORD		0x20000U

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			exit(1); \
		} \
	} while (0)

static int pin_error;
static int wake_in_pin;
static uint64_t sequence_now = 7;
static uint32_t word_value;
static int sleep_result;
static unsigned sleeps;
static uint64_t slept_until;
static unsigned slept_flags;
static int locks_held;
static int pins_held;

static void start(int error, int result);

/* The stubs. */

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	locks_held++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long state)
{
	(void)lock;
	(void)state;
	locks_held--;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	(void)queue;
	return sequence_now;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)lock;
	CHECK(locks_held == 1);
	CHECK(pins_held == 0);

	/* As the kernel does, refuses to sleep past a wake that has happened. */
	if (observed != sequence_now)
		return EAGAIN;
	sleeps++;
	slept_until = deadline;
	slept_flags = flags;
	return sleep_result;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

uint64_t
sched_ticks(
	void)
{
	return NOW;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds / 2U;
}

int
uaccess_pin(
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct uaccess_pin *pin)
{
	(void)prot;
	(void)pin;
	CHECK(address == WORD && size == 4);
	CHECK(locks_held == 0);
	if (wake_in_pin)
		sequence_now++;
	if (pin_error != 0)
		return pin_error;
	pins_held++;
	return 0;
}

int
copyin_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	void *destination,
	size_t size)
{
	(void)pin;
	CHECK(offset == 0 && size == 4);
	*(uint32_t *)destination = word_value;
	return 0;
}

void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	(void)pin;
	pins_held--;
}

/* Sets what the pin and the sleep report and forgets the sleeps before. */
static void
start(
	int error,
	int result)
{
	pin_error = error;
	wake_in_pin = 0;
	sleep_result = result;
	word_value = 1;
	sleeps = 0;
	slept_until = 0;
	slept_flags = 0;
}

int
main(
	void)
{
	uint64_t pause;

	usync_init();
	pause = kern_ms_to_ticks(10U);
	CHECK(pause != 0);

	/* A word that can be read waits as asked, for as long as asked. */
	start(0, 0);
	CHECK(usync_wait(WORD, 1, KEY, 0, 0, 0) == 0);
	CHECK(sleeps == 1 && slept_until == 0);
	CHECK(slept_flags == WAITQ_INTERRUPTIBLE);
	CHECK(usync_wait(WORD, 2, KEY, 0, 0, 0) == EAGAIN);
	CHECK(sleeps == 1);

	/* Short memory sleeps for the pause, and asks to look again. */
	start(ENOMEM, ETIMEDOUT);
	CHECK(usync_wait(WORD, 1, KEY, 0, 0, 0) == EAGAIN);
	CHECK(sleeps == 1 && slept_until == NOW + pause);
	CHECK(slept_flags == WAITQ_INTERRUPTIBLE);

	/* A later deadline does not lengthen the pause, nor end it as a time-out. */
	start(ENOMEM, ETIMEDOUT);
	CHECK(usync_wait(WORD, 1, KEY, 0, NOW + pause + 1U, 1) == EAGAIN);
	CHECK(slept_until == NOW + pause);
	CHECK(slept_flags == (WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE));

	/* A deadline that comes first is kept and reported. */
	start(ENOMEM, ETIMEDOUT);
	CHECK(usync_wait(WORD, 1, KEY, 0, NOW + pause, 0) == ETIMEDOUT);
	CHECK(slept_until == NOW + pause);
	start(ENOMEM, ETIMEDOUT);
	CHECK(usync_wait(WORD, 1, KEY, 0, NOW - 1U, 0) == ETIMEDOUT);
	CHECK(slept_until == NOW - 1U);

	/* A wake asks to look again; a signal ends the wait. */
	start(ENOMEM, 0);
	CHECK(usync_wait(WORD, 1, KEY, 0, 0, 0) == EAGAIN);
	start(ENOMEM, EINTR);
	CHECK(usync_wait(WORD, 1, KEY, 0, 0, 1) == EINTR);

	/* A wake while the read waited for memory is seen, even past the deadline. */
	start(ENOMEM, ETIMEDOUT);
	wake_in_pin = 1;
	CHECK(usync_wait(WORD, 1, KEY, 0, NOW - 1U, 0) == EAGAIN);
	CHECK(sleeps == 0);
	CHECK(usync_wait(WORD, 1, KEY, 0, 0, 0) == EAGAIN);
	CHECK(sleeps == 0);

	/* The pause of a wait that could not read its timeout sleeps once, as short. */
	start(0, ETIMEDOUT);
	CHECK(usync_pause(KEY, 0, 1) == EAGAIN);
	CHECK(sleeps == 1 && slept_until == NOW + pause);
	CHECK(slept_flags == (WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE));
	start(0, EINTR);
	CHECK(usync_pause(KEY, 0, 0) == EINTR);

	/* A bad address is still an error, without a sleep. */
	start(EFAULT, 0);
	CHECK(usync_wait(WORD, 1, KEY, 0, 0, 0) == EFAULT);
	CHECK(sleeps == 0);

	/* Nothing stays held. */
	CHECK(locks_held == 0 && pins_held == 0);
	printf("usync-short-host-test: PASS\n");
	return 0;
}
