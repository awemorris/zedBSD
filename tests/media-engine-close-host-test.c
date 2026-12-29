/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for closing libmedia engines whose file did not open: the thread
 * of such an engine waits to be ended, and media_engine_close wakes it at once
 * instead of waiting for a timer to run out.  Fifty engines on a file that is
 * no movie are closed within 0.2 seconds in all, and a thousand engines opened
 * and closed at once all end (no wake is lost).
 *
 * Usage:
 *   media-engine-close-host-test BROKEN_FILE
 */

#include "userland/desktop/libmedia/media.h"

#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* How many engines are opened, waited for and closed. */
#define TEST_ENGINES		50

/* The time all the closes may take (seconds). */
#define TEST_CLOSE_LIMIT	0.2

/* How many engines are opened and closed at once. */
#define TEST_ROUNDS		1000

/* The longest wait for an engine to fail its open (seconds). */
#define TEST_OPEN_LIMIT		10.0

/* The monotonic clock in seconds. */
static double
now(void)
{
	struct timespec time;

	(void)clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

/* Waits a millisecond. */
static void
pause_ms(void)
{
	struct timespec time;

	time.tv_sec = 0;
	time.tv_nsec = 1000000L;
	(void)nanosleep(&time, NULL);
}

/* Opens an engine on a file; NULL when it cannot be opened at all. */
static struct media_engine *
open_engine(
	const char *path)
{
	struct media_engine *engine;
	int error;

	error = media_engine_open(path, NULL, NULL, 0U, NULL, NULL, NULL, &engine);
	if (error != 0)
		return NULL;
	return engine;
}

int
main(
	int argc,
	char **argv)
{
	struct media_status status;
	struct media_engine *engine;
	double began;
	double took;
	int i;

	/* The file that is no movie. */
	if (argc != 2) {
		fprintf(stderr, "usage: media-engine-close-host-test BROKEN_FILE\n");
		return 2;
	}

	/* Fifty engines, each one opened, waited for until its open has failed, and closed. */
	took = 0.0;
	for (i = 0; i < TEST_ENGINES; i++) {
		engine = open_engine(argv[1]);
		if (engine == NULL) {
			printf("FAIL: engine %d did not open\n", i);
			return 1;
		}
		began = now();
		for (;;) {
			media_engine_status(engine, &status);
			if (status.state == MEDIA_FAILED)
				break;
			if (now() - began > TEST_OPEN_LIMIT) {
				printf("FAIL: engine %d did not fail its open (state %u)\n", i, status.state);
				return 1;
			}
			pause_ms();
		}
		began = now();
		media_engine_close(engine);
		took += now() - began;
	}
	printf("%d closes: %.3f s\n", TEST_ENGINES, took);
	if (took > TEST_CLOSE_LIMIT) {
		printf("FAIL: the closes waited for the threads' timers\n");
		return 1;
	}

	/* Opened and closed at once, many times over. */
	began = now();
	for (i = 0; i < TEST_ROUNDS; i++) {
		engine = open_engine(argv[1]);
		if (engine == NULL) {
			printf("FAIL: round %d did not open\n", i);
			return 1;
		}
		media_engine_close(engine);
	}
	took = now() - began;
	printf("%d rounds: %.3f s\n", TEST_ROUNDS, took);
	return 0;
}
