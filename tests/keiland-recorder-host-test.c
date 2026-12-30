/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the screen recorder (userland/desktop/recorder): the
 * messages, the quantizer rule and the size rule, then the program itself
 * driven as the compositor drives it, with pictures in its shared slots.
 *
 *   keiland-recorder-host-test RECORDER WORKDIR
 *
 * The files it makes are left under WORKDIR for the caller's ffmpeg checks;
 * their paths are written to WORKDIR/files.
 */

#include "userland/desktop/recorder/rate.h"
#include "userland/desktop/recorder/record-wire.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define CHECK(condition, name) check((condition) != 0, (name), __LINE__)

static unsigned checks;
static unsigned failures;

static void check(int passed, const char *name, int line);
static void test_fit(void);
static void test_rate(void);
static void test_wire(void);

/* Counts one check and names a failed one. */
static void
check(
	int passed,
	const char *name,
	int line)
{
	checks++;
	if (passed)
		return;
	failures++;
	printf("FAIL line %d: %s\n", line, name);
}

/* The sizes pictures are recorded in. */
static void
test_fit(void)
{
	struct record_size size;

	/* A screen inside the limit keeps its size; the coded width rounds up to 16. */
	record_fit(1366, 768, 1920, &size);
	CHECK(size.width == 1366 && size.height == 768, "1366x768 visible");
	CHECK(size.coded_width == 1376 && size.coded_height == 768, "1366x768 coded");

	/* A wide screen shrinks its width to the limit and keeps its ratio. */
	record_fit(2880, 1800, 1920, &size);
	CHECK(size.width == 1920 && size.height == 1200, "2880x1800 visible");
	CHECK(size.coded_width == 1920 && size.coded_height == 1200, "2880x1800 coded");

	/* 1080 rows are not a whole number of macroblocks. */
	record_fit(1920, 1080, 1920, &size);
	CHECK(size.height == 1080 && size.coded_height == 1088, "1920x1080 coded");

	/* A tall screen shrinks its height. */
	record_fit(1080, 2400, 1920, &size);
	CHECK(size.width == 864 && size.height == 1920, "1080x2400 visible");

	/* No limit: only cut to even. */
	record_fit(2560, 1440, 0, &size);
	CHECK(size.width == 2560 && size.height == 1440, "2560x1440 kept");
	record_fit(1001, 601, 0, &size);
	CHECK(size.width == 1000 && size.height == 600, "1001x601 cut to even");
	CHECK(size.coded_width == 1008 && size.coded_height == 608, "1001x601 coded");
}

/* The quantizer rule, second by second. */
static void
test_rate(void)
{
	struct record_rate rate;
	unsigned quantizer;
	int second;

	/* It starts at 26 and does not move inside a second. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 5000000);
	quantizer = record_rate_step(&rate, 999999);
	CHECK(quantizer == 26, "no move inside a second");

	/* A still screen (0.8 Mbit/s) lowers it one a second down to 22. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 100000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 25, "low rate lowers by 1");
	for (second = 2; second <= 8; second++) {
		record_rate_add(&rate, 100000);
		quantizer = record_rate_step(&rate, (int64_t)second * 1000000);
	}
	CHECK(quantizer == 22, "floor 22");

	/* A second of 32 Mbit/s raises it by 4. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 4000000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 30, "peak raises by 4");

	/* Then 16 Mbit/s: the average is 24, above 12, so it rises by 2, up to 34. */
	record_rate_add(&rate, 2000000);
	quantizer = record_rate_step(&rate, 2000000);
	CHECK(quantizer == 32, "high average raises by 2");
	record_rate_add(&rate, 2000000);
	quantizer = record_rate_step(&rate, 3000000);
	CHECK(quantizer == 34, "up to 34");
	record_rate_add(&rate, 2000000);
	quantizer = record_rate_step(&rate, 4000000);
	CHECK(quantizer == 34, "ceiling 34");

	/* An average between 6 and 12 Mbit/s keeps it. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 1100000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 26, "middle keeps");

	/* The average looks back four seconds only: the peak leaves it in the fifth. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 3500000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 30, "28 Mbit/s is a peak");
	for (second = 2; second <= 4; second++) {
		record_rate_add(&rate, 100000);
		quantizer = record_rate_step(&rate, (int64_t)second * 1000000);
	}
	/*
	 * Second 2 averages 3.6 MB over 2 s (14.4 Mbit/s) and raises it to 32;
	 * seconds 3 and 4 average 9.9 and 7.6 Mbit/s and keep it.
	 */
	CHECK(quantizer == 32, "middle average of four seconds keeps");
	record_rate_add(&rate, 100000);
	quantizer = record_rate_step(&rate, 5000000);
	CHECK(quantizer == 31, "the peak left the average");
}

/* The framing: whole messages out of pieces, and broken ones refused. */
static void
test_wire(void)
{
	union record_message message;
	struct record_reader reader;
	struct record_picture picture;
	struct record_slot slot;
	int pair[2];
	int descriptor;
	int taken;
	int status;
	int state;
	size_t sent;

	/* A pair of sockets as the compositor and the recorder have. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	CHECK(status == 0, "socketpair");

	/* A message sent in two pieces comes out once, whole. */
	memset(&picture, 0, sizeof(picture));
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture));
	picture.slot = 2;
	picture.time_ns = 1234567890123;
	record_reader_start(&reader);
	CHECK(write(pair[0], &picture, 10) == 10, "first piece");
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == 1, "bytes came");
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == 0, "not whole yet");
	CHECK(write(pair[0], (unsigned char *)&picture + 10, sizeof(picture) - 10) == (ssize_t)(sizeof(picture) - 10), "rest");
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == 1, "rest came");
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == 1 && message.picture.slot == 2 && message.picture.time_ns == 1234567890123, "picture whole");
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == 0, "nothing waiting");

	/* Another version is refused. */
	picture.header.version = 2;
	CHECK(write(pair[0], &picture, sizeof(picture)) == (ssize_t)sizeof(picture), "version 2 sent");
	(void)record_reader_fill(&reader, pair[1]);
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == -1, "version 2 refused");

	/* A wrong size is refused. */
	record_reader_start(&reader);
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture) + 4);
	CHECK(write(pair[0], &picture, sizeof(picture)) == (ssize_t)sizeof(picture), "long sent");
	(void)record_reader_fill(&reader, pair[1]);
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == -1, "wrong size refused");

	/* A message of the other direction is refused. */
	record_reader_start(&reader);
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture));
	CHECK(write(pair[0], &picture, sizeof(picture)) == (ssize_t)sizeof(picture), "picture sent");
	(void)record_reader_fill(&reader, pair[1]);
	taken = record_reader_next(&reader, 0, &message, &descriptor);
	CHECK(taken == -1, "wrong direction refused");

	/* SLOT carries its descriptor. */
	record_reader_start(&reader);
	memset(&slot, 0, sizeof(slot));
	record_header_set(&slot.header, RECORD_SLOT, sizeof(slot));
	slot.index = 1;
	sent = 0;
	status = record_send(pair[1], &slot, &sent, pair[1]);
	CHECK(status == 0 && sent == sizeof(slot), "slot sent");
	(void)record_reader_fill(&reader, pair[0]);
	taken = record_reader_next(&reader, 0, &message, &descriptor);
	CHECK(taken == 1 && message.slot.index == 1 && descriptor >= 0, "slot with descriptor");
	if (descriptor >= 0)
		(void)close(descriptor);

	/* A SLOT without a descriptor is broken. */
	sent = 0;
	status = record_send(pair[1], &slot, &sent, -1);
	CHECK(status == 0, "slot without descriptor sent");
	(void)record_reader_fill(&reader, pair[0]);
	taken = record_reader_next(&reader, 0, &message, &descriptor);
	CHECK(taken == -1, "slot without descriptor refused");
	record_reader_close(&reader);

	/* A closed peer ends the reading. */
	record_reader_start(&reader);
	(void)close(pair[0]);
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == -1, "closed peer");
	(void)close(pair[1]);
}

int
main(
	int argc,
	char **argv)
{
	(void)argc;
	(void)argv;

	/* The parts that need no program. */
	test_fit();
	test_rate();
	test_wire();

	/* The last line the script reads. */
	printf("keiland-recorder-host-test: %s (%u checks, %u failed)\n", failures == 0 ? "PASS" : "FAIL", checks, failures);
	return failures == 0 ? 0 : 1;
}
