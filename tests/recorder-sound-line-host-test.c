/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the screen recorder's line of sound (sound-line.h): runs
 * of samples with made times -- aligned, jittered, strayed, with gaps and
 * going back -- laid on a line, and the samples taken back checked against
 * what the rules give.
 *
 * The expected values come from the rules: a drift of up to 960 samples on
 * the average of the last 16 runs (4800 at once) places the run right after
 * the one before; beyond that the run goes at its index, what is missing is
 * silent, what is too much is left out and the seam fades over 96 samples,
 * sample k of a fade-in scaled by k / 96 and of a fade-out by
 * (95 - k) / 96.
 */

#include "userland/desktop/recorder/sound-line.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition, name) check((condition) != 0, (name), __LINE__)

/* The most samples one run or one take of the test has. */
#define RUN_MAX		8192U

static unsigned checks;
static unsigned failures;

static void check(int passed, const char *name, int line);
static void put_value(struct sound_line *line, int16_t value, uint32_t count, int64_t index);
static void put_ramp(struct sound_line *line, int32_t first, uint32_t count, int64_t index);
static int32_t take_one(struct sound_line *line, int64_t index);
static void test_first(struct sound_line *line);
static void test_jitter(struct sound_line *line);
static void test_average(struct sound_line *line);
static void test_jump(struct sound_line *line);
static void test_back(struct sound_line *line);
static void test_before(struct sound_line *line);
static void test_late(struct sound_line *line);
static void test_mix(struct sound_line *line);
static void test_wrap(struct sound_line *line);
static void test_far(struct sound_line *line);

/* Runs every case on one line, started anew for each. */
int
main(
	void)
{
	struct sound_line *line;

	/* The line, too large for the stack. */
	line = malloc(sizeof(*line));
	if (line == NULL)
		return 2;

	/* Each rule. */
	test_first(line);
	test_jitter(line);
	test_average(line);
	test_jump(line);
	test_back(line);
	test_before(line);
	test_late(line);
	test_mix(line);
	test_wrap(line);
	test_far(line);
	free(line);

	/* The last line the script reads. */
	if (failures != 0U) {
		printf("recorder-sound-line-host-test: FAIL (%u checks, %u failed)\n", checks, failures);
		return 1;
	}

	/* The pass line. */
	printf("recorder-sound-line-host-test: PASS (%u checks, 0 failed)\n", checks);

	/* Succeeded: every check passed. */
	return 0;
}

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

	/* A failed check is named. */
	failures++;
	printf("FAIL line %d: %s\n", line, name);
}

/* Puts a run of one value on both channels. */
static void
put_value(
	struct sound_line *line,
	int16_t value,
	uint32_t count,
	int64_t index)
{
	static int16_t frames[RUN_MAX * 2U];
	uint32_t each;

	/* The value on both channels. */
	for (each = 0U; each < count; each++) {
		frames[each * 2U] = value;
		frames[each * 2U + 1U] = value;
	}

	/* The run into the line. */
	sound_line_put(line, frames, count, index);
}

/* Puts a run whose sample k is first + k on the left and its negative on the right. */
static void
put_ramp(
	struct sound_line *line,
	int32_t first,
	uint32_t count,
	int64_t index)
{
	static int16_t frames[RUN_MAX * 2U];
	uint32_t each;

	/* A rising run, the right channel negated. */
	for (each = 0U; each < count; each++) {
		frames[each * 2U] = (int16_t)(first + (int32_t)each);
		frames[each * 2U + 1U] = (int16_t)-(first + (int32_t)each);
	}

	/* The run into the line. */
	sound_line_put(line, frames, count, index);
}

/* Takes the sample at index alone (which lets everything before it go). */
static int32_t
take_one(
	struct sound_line *line,
	int64_t index)
{
	int32_t mix[2];

	/* Adds it into a clear mix. */
	mix[0] = 0;
	mix[1] = 0;
	(void)sound_line_take(line, index, mix, 1U);
	return mix[0];
}

/* The first run goes where it says, without a fade. */
static void
test_first(
	struct sound_line *line)
{
	int32_t mix[2 * 1100];
	uint32_t reached;
	uint32_t each;
	int correct;

	/* A run of 1000 at index 100. */
	printf("first run\n");
	sound_line_start(line);
	put_ramp(line, 1, 1000U, 100);
	CHECK(sound_line_reach(line) == 1100, "reach is the run's end");
	memset(mix, 0, sizeof(mix));
	reached = sound_line_take(line, 0, mix, 1100U);
	CHECK(reached == 1100U, "all reached");
	correct = 1;
	for (each = 0U; each < 100U; each++) {
		if (mix[each * 2U] != 0 || mix[each * 2U + 1U] != 0)
			correct = 0;
	}

	/* The samples before it. */
	CHECK(correct, "silence before the run");
	correct = 1;
	for (each = 0U; each < 1000U; each++) {
		if (mix[(100U + each) * 2U] != (int32_t)each + 1 || mix[(100U + each) * 2U + 1U] != -((int32_t)each + 1))
			correct = 0;
	}

	/* The run's own samples. */
	CHECK(correct, "the run unchanged");
	CHECK(line->corrections == 0U, "no seam");
}

/* A clock that jitters 5 ms either way leaves the sound whole. */
static void
test_jitter(
	struct sound_line *line)
{
	int32_t mix[2 * 1024];
	int64_t index;
	int64_t at;
	uint32_t each;
	int run;
	int correct;

	/* Forty runs, every other one late by 240 and every fourth early. */
	printf("jitter\n");
	sound_line_start(line);
	for (run = 0; run < 40; run++) {
		index = (int64_t)run * 1024;
		if (run % 2 == 1)
			index += 240;

		/* Early by the same. */
		if (run % 4 == 2)
			index -= 240;

		/* The run where its clock says. */
		put_ramp(line, run * 100, 1024U, index);
	}

	/* No correction was needed. */
	CHECK(line->corrections == 0U, "no seam");
	CHECK(sound_line_reach(line) == 40 * 1024, "runs one after another");
	correct = 1;
	at = 0;
	for (run = 0; run < 40; run++) {
		memset(mix, 0, sizeof(mix));
		(void)sound_line_take(line, at, mix, 1024U);
		for (each = 0U; each < 1024U; each++) {
			if (mix[each * 2U] != run * 100 + (int32_t)each)
				correct = 0;
		}

		/* Each sample in its place. */
		at += 1024;
	}

	/* All of them matched. */
	CHECK(correct, "every sample in its place");
}

/* A drift of 1200 samples is corrected when the average of 16 runs passes 960: at the 13th run (975), not the 12th (900). */
static void
test_average(
	struct sound_line *line)
{
	int run;

	/* Sixteen on time, twelve late. */
	printf("average drift\n");
	sound_line_start(line);
	for (run = 0; run < 16; run++)
		put_value(line, 1000, 100U, (int64_t)run * 100);

	/* Then late by 1200. */
	for (run = 16; run < 28; run++)
		put_value(line, 1000, 100U, (int64_t)run * 100 + 1200);

	/* Sixteen runs on time, then late ones. */
	CHECK(line->corrections == 0U, "12 runs late: still joined");
	CHECK(sound_line_reach(line) == 2800, "joined up to 2800");
	put_value(line, 1000, 100U, 2800 + 1200);
	CHECK(line->corrections == 1U, "13th run: corrected");
	CHECK(sound_line_reach(line) == 4100, "the run went to its index");

	/* The old sound fades out to 2800, silence, the new one fades in from 4000. */
	CHECK(take_one(line, 2703) == 1000, "before the fade-out");
	CHECK(take_one(line, 2704) == 989, "fade-out starts at 95/96");
	CHECK(take_one(line, 2799) == 0, "fade-out ends silent");
	CHECK(take_one(line, 3000) == 0, "the gap is silent");
	CHECK(take_one(line, 4000) == 0, "fade-in starts silent");
	CHECK(take_one(line, 4001) == 10, "fade-in at 1/96");
	CHECK(take_one(line, 4096) == 1000, "after the fade-in");
}

/* A single run 4801 samples away is corrected at once; 4800 away is not (the average of 17 runs stays small). */
static void
test_jump(
	struct sound_line *line)
{
	int run;

	/* Sixteen runs on time, then a single jump. */
	printf("jump\n");
	sound_line_start(line);
	for (run = 0; run < 16; run++)
		put_value(line, 500, 100U, (int64_t)run * 100);

	/* 4800 away. */
	put_value(line, 500, 100U, 1600 + 4800);
	CHECK(line->corrections == 0U, "4800 is joined");
	CHECK(sound_line_reach(line) == 1700, "joined at 1600");
	put_value(line, 500, 100U, 1700 + 4801);
	CHECK(line->corrections == 1U, "4801 is corrected");
	CHECK(sound_line_reach(line) == 6601, "at its index");
}

/* A run that goes back 5000 samples has the part already placed left out. */
static void
test_back(
	struct sound_line *line)
{
	int run;

	/* Ten runs of 1000 samples. */
	printf("going back\n");
	sound_line_start(line);
	for (run = 0; run < 10; run++)
		put_value(line, 100, 1000U, (int64_t)run * 1000);

	/* The run's sample k is k; its samples before 10000 (k < 5000) are left out. */
	put_ramp(line, 0, 6000U, 5000);
	CHECK(line->corrections == 1U, "corrected");
	CHECK(sound_line_reach(line) == 11000, "appended after the old sound");
	CHECK(take_one(line, 9000) == 100, "old sound kept");
	CHECK(take_one(line, 9999) == 0, "old sound faded out");
	CHECK(take_one(line, 10000) == 0, "new sound fades in from the old end");
	CHECK(take_one(line, 10500) == 5500, "sample 5500 of the run at 10500");
	CHECK(take_one(line, 10999) == 5999, "the run's last sample");
}

/* Samples before the recording's start are left out. */
static void
test_before(
	struct sound_line *line)
{
	int32_t mix[2 * 100];
	uint32_t reached;

	/* A run that starts 50 samples before the recording. */
	printf("before the start\n");
	sound_line_start(line);
	put_ramp(line, 0, 100U, -50);
	CHECK(sound_line_reach(line) == 50, "reach 50");
	memset(mix, 0, sizeof(mix));
	reached = sound_line_take(line, 0, mix, 100U);
	CHECK(reached == 50U, "50 reached");
	CHECK(mix[0] == 50 && mix[49 * 2] == 99 && mix[50 * 2] == 0, "samples 50..99 of the run");
}

/* Samples that come after their place was handed out are left out. */
static void
test_late(
	struct sound_line *line)
{
	int32_t mix[2 * 2000];
	uint32_t reached;

	/* 1000 samples, all taken before the next run comes. */
	printf("late\n");
	sound_line_start(line);
	put_value(line, 9, 1000U, 0);
	memset(mix, 0, sizeof(mix));
	reached = sound_line_take(line, 0, mix, 2000U);
	CHECK(reached == 1000U, "1000 reached");
	put_ramp(line, 0, 1500U, 1000);
	memset(mix, 0, sizeof(mix));
	reached = sound_line_take(line, 2000, mix, 1000U);
	CHECK(reached == 500U, "the part after 2000 only");
	CHECK(mix[0] == 1000 && mix[499 * 2] == 1499 && mix[500 * 2] == 0, "run's samples 1000..1499");
}

/* The line adds to what is in the mix already; what is missing leaves it. */
static void
test_mix(
	struct sound_line *line)
{
	int32_t mix[2 * 20];
	uint32_t each;

	/* Forty values of 30000 already in the mix. */
	printf("adding\n");
	sound_line_start(line);
	put_value(line, 30000, 10U, 0);
	for (each = 0U; each < 40U; each++)
		mix[each] = 30000;

	/* The line added to them. */
	(void)sound_line_take(line, 0, mix, 20U);
	CHECK(mix[0] == 60000 && mix[19] == 60000, "sum beyond 16 bits kept");
	CHECK(mix[20] == 30000 && mix[39] == 30000, "missing adds nothing");
}

/* The ring wraps many times with the reader 1000 samples behind. */
static void
test_wrap(
	struct sound_line *line)
{
	int32_t mix[2 * 1024];
	int64_t put;
	int64_t taken;
	uint32_t each;
	int correct;

	/* The ramp put a run at a time, the reader 2024 behind. */
	printf("wrap\n");
	sound_line_start(line);
	put = 0;
	taken = 0;
	correct = 1;
	while (put < 300000) {
		put_ramp(line, (int32_t)(put % 20000), 1000U, put);
		put += 1000;
		while (put - taken >= 2024) {
			memset(mix, 0, sizeof(mix));
			(void)sound_line_take(line, taken, mix, 1024U);
			for (each = 0U; each < 1024U; each++) {
				if (mix[each * 2U] != (int32_t)((taken + each) / 1000 * 1000 % 20000 + (taken + each) % 1000))
					correct = 0;
			}

			/* Every sample is where it was put. */
			taken += 1024;
		}
	}

	/* Nothing lost in the wrapping. */
	CHECK(correct, "every sample in its place");
	CHECK(line->corrections == 0U, "no seam");
}

/* A run far beyond the ring is not kept, and the real runs after it are. */
static void
test_far(
	struct sound_line *line)
{
	printf("far\n");
	sound_line_start(line);
	put_value(line, 4, 1000U, 0);
	put_value(line, 4, 1000U, 10000000);
	CHECK(sound_line_reach(line) == 1000, "nothing written that far");
	put_value(line, 4, 1000U, 1000);
	CHECK(line->corrections == 2U, "there and back");
	CHECK(sound_line_reach(line) == 2000, "written at its index");
	CHECK(take_one(line, 1500) == 4, "heard");
}
