/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the SFTP relay's worker wait: a worker with nothing to
 * do waits (after the channel opened, after it closed and after the
 * connection ended), and no signal is lost, wherever the worker is.
 *
 * Build on Linux with the tree's top as the include path, -D_GNU_SOURCE,
 * -Iapps/terminal/common, -Iapps/keiland/include, sftp-link.c, the SSH
 * library's modules, libkeiland's platform/thread-posix.c and
 * socket-posix.c, and -lcrypto -lpthread.
 */

#include "sftp-link.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* The worker's longest wait, in milliseconds (as sftp-worker.c waits). */
#define WAIT_MS		50U

/* How many checks ran, and how many of them failed. */
static int checks;
static int failures;

#define CHECK(cond) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
	} \
} while (0)

static uint64_t now_us(void);
static unsigned count_waits(struct sftp_link *link);
static uint64_t time_wait(struct sftp_link *link);
static void push_later(void *arg);

int
main(void)
{
	struct kl_thread_options options;
	struct sftp_link *link;
	struct kl_thread *thread;
	uint8_t bytes[64];
	size_t got;
	uint64_t taken;
	unsigned waits;
	int eof;
	int closed;
	int error;

	/* A relay whose channel opened. */
	link = NULL;
	error = sftp_link_create(NULL, &link);
	CHECK(error == 0);
	if (error != 0)
		return 1;
	sftp_link_push_reply(link, 1U, 1, 0U, NULL);

	/* The reply ends one wait, and then the worker waits. */
	taken = time_wait(link);
	CHECK(taken < 30000U);
	waits = count_waits(link);
	printf("waits in 1 s, channel open: %u\n", waits);
	CHECK(waits <= 25U);

	/* A signal that came while the worker was not waiting ends its next wait. */
	sftp_link_wake_worker(link);
	taken = time_wait(link);
	CHECK(taken < 30000U);

	/* So do bytes that came, whether or not they were read before the wait. */
	memset(bytes, 0, sizeof(bytes));
	sftp_link_push_in(link, bytes, sizeof(bytes));
	(void)sftp_link_read(link, bytes, sizeof(bytes), &got, &eof, &closed);
	CHECK(got == sizeof(bytes));
	taken = time_wait(link);
	CHECK(taken < 30000U);

	/* Bytes that come during the wait end it. */
	memset(&options, 0, sizeof(options));
	options.run = push_later;
	options.argument = link;
	error = kl_thread_start(&options, &thread);
	CHECK(error == 0);
	taken = time_wait(link);
	CHECK(taken < 45000U);
	if (error == 0)
		(void)kl_thread_join(thread);

	/* A connection that ended, with those bytes never read, leaves the worker waiting too. */
	sftp_link_end(link);
	taken = time_wait(link);
	CHECK(taken < 30000U);
	waits = count_waits(link);
	printf("waits in 1 s, connection ended: %u\n", waits);
	CHECK(waits <= 25U);
	sftp_link_release(link);

	/* Reports the result. */
	printf("checks %d, failures %d\n", checks, failures);
	if (failures != 0) {
		printf("sftp-link-wait-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("sftp-link-wait-host-test: PASS\n");
	return 0;
}

/* Returns the monotonic time in microseconds. */
static uint64_t
now_us(void)
{
	struct timespec now;

	/* The clock, in one number. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U;
}

/* Counts how often a worker with nothing to do goes round in a second. */
static unsigned
count_waits(
	struct sftp_link *link)
{
	uint64_t end;
	uint64_t now;
	unsigned waits;

	/* Waits as the worker's loop does. */
	waits = 0U;
	now = now_us();
	end = now + 1000000U;
	while (now < end) {
		sftp_link_wait(link, WAIT_MS);
		waits++;
		now = now_us();
	}

	/* Reports the rounds. */
	return waits;
}

/* Times one wait, in microseconds. */
static uint64_t
time_wait(
	struct sftp_link *link)
{
	uint64_t start;
	uint64_t end;

	/* The wait, between two readings of the clock. */
	start = now_us();
	sftp_link_wait(link, WAIT_MS);
	end = now_us();
	return end - start;
}

/* Gives the relay bytes a little later. */
static void
push_later(
	void *arg)
{
	uint8_t bytes[4];

	/* The worker is waiting by now. */
	kl_thread_sleep(10U);
	memset(bytes, 0, sizeof(bytes));
	sftp_link_push_in(arg, bytes, sizeof(bytes));
}
