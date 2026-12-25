/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Several threads make their first compression at the same moment and must get
 * the same bytes, which decompress to the input.  Each run of the program is
 * one trial, since the first use of anything in the library happens once per
 * process; the runner starts it many times, and also under a thread checker.
 */

#define _POSIX_C_SOURCE 200112L

#include <zlib/zlib.h>

#include <pthread.h>
#include <stdio.h>
#include <string.h>

/* The threads that start together. */
#define THREADS		8

/* A text short enough that the fixed codes are the shortest way. */
static const unsigned char input[] = "Eight threads!";

/* What one thread made. */
struct result {
	unsigned char packed[256];
	unsigned char unpacked[256];
	uLongf packed_length;
	uLongf unpacked_length;
	int good;
};

/* The barrier every thread waits at before its first call. */
static pthread_barrier_t barrier;

static void *work(void *argument);

int
main(void)
{
	static struct result results[THREADS];
	pthread_t threads[THREADS];
	int index;
	int error;
	int failures;

	/* The barrier the threads meet at. */
	error = pthread_barrier_init(&barrier, NULL, THREADS);
	if (error != 0)
		return 2;
	/* Starts the threads. */
	for (index = 0; index < THREADS; index++) {
		error = pthread_create(&threads[index], NULL, work, &results[index]);
		if (error != 0)
			return 2;
	}
	/* Waits for all of them. */
	for (index = 0; index < THREADS; index++) {
		error = pthread_join(threads[index], NULL);
		if (error != 0)
			return 2;
	}
	pthread_barrier_destroy(&barrier);

	/* The same stream, of the fixed codes, and the input back from it. */
	failures = 0;
	for (index = 0; index < THREADS; index++) {
		if (results[index].good == 0)
			failures++;
		if (results[index].packed_length != results[0].packed_length) {
			failures++;
		} else {
			error = memcmp(results[index].packed, results[0].packed, results[0].packed_length);
			if (error != 0)
				failures++;
		}
	}

	/* The block head after the header: the last block, fixed codes. */
	if ((results[0].packed[2] & 7u) != 3u)
		failures++;

	/* Reports a failed trial. */
	if (failures != 0) {
		printf("threads-check: %d failures\n", failures);
		return 1;
	}

	/* Succeeded: every thread made the same good stream. */
	return 0;
}

/* Compresses and decompresses once, after everybody is ready. */
static void *
work(
	void *argument)
{
	struct result *result;
	int error;

	/* Waits for the others, so that the first calls overlap. */
	result = argument;
	pthread_barrier_wait(&barrier);

	/* Compresses the text. */
	result->packed_length = sizeof(result->packed);
	error = compress2(result->packed, &result->packed_length, input, sizeof(input), 6);
	if (error != Z_OK)
		return NULL;

	/* Decompresses what was made. */
	result->unpacked_length = sizeof(result->unpacked);
	error = uncompress(result->unpacked, &result->unpacked_length, result->packed, result->packed_length);
	if (error != Z_OK)
		return NULL;

	/* The text must be back. */
	if (result->unpacked_length != sizeof(input))
		return NULL;
	error = memcmp(result->unpacked, input, sizeof(input));
	if (error != 0)
		return NULL;
	result->good = 1;

	/* Succeeded: the result says whether this thread was good. */
	return NULL;
}
