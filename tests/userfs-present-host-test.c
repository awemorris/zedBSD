/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and randomized model tests for src/kern/fs/userfs-present.c.
 *
 * Verifies initialization limits, chunk handoff and teardown, duplicate-mark
 * non-overcounting, 32/64-bit boundary arithmetic, word/chunk boundary
 * transitions, and over 100,000 fixed-seed randomized mark/ready/next_absent
 * operations compared against a simple one-byte-per-unit reference model.
 */

#define _XOPEN_SOURCE 700

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/userfs.h>

#include "kern/fs/userfs-present.h"

/* Geometry constants matching the specification of the presence bitmap. */
#define CHUNK_UNITS		(USERFS_PRESENT_CHUNK_BYTES * 8U)
#define CHUNK_BYTES_FILE	((uint64_t)CHUNK_UNITS * (uint64_t)USERFS_UNIT)
#define ONE_TIB			((uint64_t)USERFS_PRESENT_CHUNKS * CHUNK_BYTES_FILE)
#define FETCH_MAX_DEFAULT	((uint64_t)8U * 1024U * 1024U)

/* Total number of individual assertions evaluated during the test run. */
static uint64_t check_count;

/* Total number of assertions that failed during the test run. */
static uint64_t failure_count;

/* Fixed-seed pseudo-random generator state for deterministic model trials. */
static uint64_t prng_state;

/*
 * Simple one-byte-per-unit oracle representing the file's present units.
 *
 * When full_map is NULL, the oracle models a huge 1 TiB file using a small
 * array of marked unit ranges, keeping tests fast even on 32-bit hosts.
 */
struct naive_model {
	uint64_t size;
	uint64_t total_units;
	uint64_t marked_units;
	unsigned all;
	unsigned char *bytes;
};

static void check_int(int actual, int expected, const char *label);
static void check_uint(unsigned actual, unsigned expected, const char *label);
static void check_u64(uint64_t actual, uint64_t expected, const char *label);
static void check_size(size_t actual, size_t expected, const char *label);
static void check_ptr(const void *actual, const void *expected, const char *label);
static uint64_t prng_next(void);
static void free_all_chunks(struct userfs_present *present, unsigned *freed_count);
static void ensure_chunks_for_range(struct userfs_present *present, uint64_t offset, uint64_t end);
static void model_init(struct naive_model *model, uint64_t size, int all);
static void model_destroy(struct naive_model *model);
static void model_mark(struct naive_model *model, uint64_t start, uint64_t end);
static int model_unit(const struct naive_model *model, uint64_t offset);
static size_t model_ready(const struct naive_model *model, uint64_t offset, size_t length);
static int model_next_absent(const struct naive_model *model, uint64_t offset, uint64_t end, uint64_t maximum, uint64_t *start, uint64_t *length);
static void test_init_and_limits(void);
static void test_chunks_and_teardown(void);
static void test_duplicate_mark_no_overcount(void);
static void test_word_mark_edges(void);
static void test_word_and_chunk_boundaries(void);
static void test_overflow_and_edge_cases(void);
static void run_model_suite_for_size(uint64_t size, unsigned operations, int is_huge);
static void test_randomized_against_model(void);

/*
 * Runs every presence-bitmap unit and model test and reports checks and status.
 */
int
main(void)
{
	/* Initializes global counters and the deterministic random seed. */
	check_count = 0U;
	failure_count = 0U;
	prng_state = 0x5553455246533033ULL;

	/* Exercises initialization, chunk ownership, duplicate marks and edges. */
	test_init_and_limits();
	test_chunks_and_teardown();
	test_duplicate_mark_no_overcount();
	test_word_mark_edges();
	test_word_and_chunk_boundaries();
	test_overflow_and_edge_cases();

	/* Compares 100,000+ randomized operations against the one-byte-per-unit model. */
	test_randomized_against_model();

	/* Prints the total number of comparisons evaluated by the suite. */
	printf("checks: %llu\n", (unsigned long long)check_count);

	/* Reports overall failure when any assertion failed. */
	if (failure_count != 0U) {
		printf("userfs-present-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: every presence-bitmap check passed. */
	printf("userfs-present-host-test: PASS\n");
	return 0;
}

/* Records one signed integer comparison. */
static void
check_int(
	int actual,
	int expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%d expected=%d\n",
			       label,
			       actual,
			       expected);
		}

		failure_count++;
	}
}

/* Records one unsigned integer comparison. */
static void
check_uint(
	unsigned actual,
	unsigned expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%u expected=%u\n",
			       label,
			       actual,
			       expected);
		}

		failure_count++;
	}
}

/* Records one 64-bit unsigned integer comparison. */
static void
check_u64(
	uint64_t actual,
	uint64_t expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%llu expected=%llu\n",
			       label,
			       (unsigned long long)actual,
			       (unsigned long long)expected);
		}

		failure_count++;
	}
}

/* Records one size_t comparison. */
static void
check_size(
	size_t actual,
	size_t expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%zu expected=%zu\n",
			       label,
			       actual,
			       expected);
		}

		failure_count++;
	}
}

/* Records one pointer comparison. */
static void
check_ptr(
	const void *actual,
	const void *expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%p expected=%p\n",
			       label,
			       actual,
			       expected);
		}

		failure_count++;
	}
}

/* Generates the next deterministic 64-bit pseudo-random value via xorshift64*. */
static uint64_t
prng_next(void)
{
	uint64_t state;

	/* Advances the fixed-seed xorshift64* generator. */
	state = prng_state;
	state ^= state >> 12;
	state ^= state << 25;
	state ^= state >> 27;
	prng_state = state;

	/* Succeeded: reports the mixed pseudo-random value. */
	return state * 2685821657736338717ULL;
}

/* Detaches and frees every chunk currently installed in present. */
static void
free_all_chunks(
	struct userfs_present *present,
	unsigned *freed_count)
{
	unsigned count;
	uint32_t *chunk;

	/* Pulls chunks out one by one until none remain. */
	count = 0U;
	for (;;) {
		chunk = userfs_present_take_chunk(present);
		if (chunk == NULL)
			break;

		free(chunk);
		count++;
	}

	/* Reports how many chunks were freed when the caller asks. */
	if (freed_count != NULL)
		*freed_count = count;
}

/* Allocates and installs every chunk missing across [offset, end). */
static void
ensure_chunks_for_range(
	struct userfs_present *present,
	uint64_t offset,
	uint64_t end)
{
	unsigned from;
	unsigned missing;
	uint32_t *chunk;
	int rejected;

	/* Iterates missing chunks using the from cursor until all are present. */
	from = 0U;
	for (;;) {
		missing = userfs_present_missing_chunk(present, offset, end, from);
		if (missing >= USERFS_PRESENT_CHUNKS)
			break;

		chunk = (uint32_t *)calloc(1U, USERFS_PRESENT_CHUNK_BYTES);
		if (chunk == NULL) {
			printf("FAIL: out of memory allocating chunk\n");
			exit(1);
		}

		rejected = userfs_present_give_chunk(present, missing, chunk);
		check_int(rejected, 0, "ensure_chunks_for_range give_chunk");
		if (rejected != 0)
			free(chunk);

		from = missing + 1U;
	}
}

/* Initializes the one-byte-per-unit naive reference model. */
static void
model_init(
	struct naive_model *model,
	uint64_t size,
	int all)
{
	uint64_t total_units;

	/* Computes the exact unit count for the file. */
	if (size == 0U) {
		total_units = 0U;
	} else {
		total_units = ((size - 1U) / USERFS_UNIT) + 1U;
	}

	/* Records size and initial presence state. */
	model->size = size;
	model->total_units = total_units;
	model->bytes = NULL;
	if (size == 0U || all != 0) {
		model->all = 1U;
		model->marked_units = total_units;
		return;
	}

	/* Allocates one zeroed byte per unit for the naive oracle. */
	model->all = 0U;
	model->marked_units = 0U;
	model->bytes = (unsigned char *)calloc((size_t)total_units, 1U);
	if (model->bytes == NULL) {
		printf("FAIL: out of memory allocating naive model\n");
		exit(1);
	}
}

/* Releases memory held by the naive reference model. */
static void
model_destroy(
	struct naive_model *model)
{
	/* Frees the per-unit byte array if allocated. */
	if (model->bytes != NULL) {
		free(model->bytes);
		model->bytes = NULL;
	}
}

/* Marks units overlapping [start, end) in the naive one-byte-per-unit model. */
static void
model_mark(
	struct naive_model *model,
	uint64_t start,
	uint64_t end)
{
	uint64_t first_unit;
	uint64_t last_unit;
	uint64_t unit;

	/* Matches the specification's clamping and no-op rules. */
	if (model->all != 0U || start >= model->size)
		return;

	if (end > model->size)
		end = model->size;

	if (end <= start)
		return;

	/* Sets each unit byte, counting only 0-to-1 transitions. */
	first_unit = start / USERFS_UNIT;
	last_unit = (end - 1U) / USERFS_UNIT;
	for (unit = first_unit; unit <= last_unit; unit++) {
		if (model->bytes[unit] == 0U) {
			model->bytes[unit] = 1U;
			model->marked_units++;
		}
	}

	/* Transitions to all-present once every unit is marked. */
	if (model->marked_units == model->total_units)
		model->all = 1U;
}

/* Queries one unit directly from the naive model. */
static int
model_unit(
	const struct naive_model *model,
	uint64_t offset)
{
	uint64_t unit;

	/* Treats complete files and offsets at or beyond EOF as present. */
	if (model->all != 0U || offset >= model->size)
		return 1;

	/* Looks up the unit byte directly. */
	unit = offset / USERFS_UNIT;
	if (model->bytes[unit] != 0U)
		return 1;

	/* Reports that the unit is absent. */
	return 0;
}

/* Computes ready bytes from offset directly from the naive one-byte-per-unit model. */
static size_t
model_ready(
	const struct naive_model *model,
	uint64_t offset,
	size_t length)
{
	uint64_t remaining;
	uint64_t limit;
	uint64_t end_in_file;
	uint64_t first_unit;
	uint64_t last_unit;
	uint64_t unit;
	uint64_t available;

	/* Handles zero length, complete files and offsets at or beyond EOF. */
	if (length == 0U)
		return 0U;

	if (model->all != 0U || offset >= model->size)
		return length;

	/* Restricts unit checking to bytes below EOF. */
	remaining = model->size - offset;
	if ((uint64_t)length <= remaining) {
		limit = (uint64_t)length;
	} else {
		limit = remaining;
	}

	/* Walks unit by unit until an absent byte is seen. */
	end_in_file = offset + limit;
	first_unit = offset / USERFS_UNIT;
	last_unit = (end_in_file - 1U) / USERFS_UNIT;
	for (unit = first_unit; unit <= last_unit; unit++) {
		if (model->bytes[unit] == 0U)
			break;
	}

	/* Returns full length when every unit below EOF is present. */
	if (unit > last_unit)
		return length;

	/* Returns zero when the starting unit itself is absent. */
	if (unit == first_unit)
		return 0U;

	/* Returns the contiguous prefix stopping at the absent unit boundary. */
	available = (unit * (uint64_t)USERFS_UNIT) - offset;

	/* Succeeded: reports the model's ready byte count. */
	return (size_t)available;
}

/* Computes next_absent directly from the naive one-byte-per-unit model. */
static int
model_next_absent(
	const struct naive_model *model,
	uint64_t offset,
	uint64_t end,
	uint64_t maximum,
	uint64_t *start,
	uint64_t *length)
{
	uint64_t first_unit;
	uint64_t last_unit;
	uint64_t unit;
	uint64_t run_start;
	uint64_t run_start_byte;
	uint64_t run_end_byte;
	uint64_t unit_end;

	/* Matches empty and complete edge cases. */
	if (model->all != 0U || offset >= model->size)
		return 0;

	if (end > model->size)
		end = model->size;

	if (end <= offset)
		return 0;

	/* Finds the first absent unit overlapping [offset, end). */
	first_unit = offset / USERFS_UNIT;
	last_unit = (end - 1U) / USERFS_UNIT;
	for (unit = first_unit; unit <= last_unit; unit++) {
		if (model->bytes[unit] == 0U)
			break;
	}

	if (unit > last_unit)
		return 0;

	/* Extends unit by unit while absent, always returning at least the first absent unit. */
	run_start = unit;
	run_start_byte = run_start * (uint64_t)USERFS_UNIT;
	run_end_byte = run_start_byte;
	for (; unit <= last_unit; unit++) {
		if (model->bytes[unit] != 0U)
			break;

		unit_end = (unit + 1U) * (uint64_t)USERFS_UNIT;
		if (unit_end > model->size)
			unit_end = model->size;

		if (unit > run_start && unit_end - run_start_byte > maximum)
			break;

		run_end_byte = unit_end;
	}

	/* Publishes the model's absent span. */
	*start = run_start_byte;
	*length = run_end_byte - run_start_byte;

	/* Succeeded: located the model's first absent span. */
	return 1;
}

/* Exercises userfs_present_init() on empty, 1 TiB, over-1-TiB and all-present files. */
static void
test_init_and_limits(void)
{
	struct userfs_present present;
	uint64_t start;
	uint64_t length;
	int error;
	int found;
	unsigned missing;
	size_t ready;

	/* Checks NULL pointer rejection. */
	error = userfs_present_init(NULL, 0U, 0);
	check_int(error, EINVAL, "init NULL");

	/* Empty file with all=0 automatically becomes all=1. */
	error = userfs_present_init(&present, 0U, 0);
	check_int(error, 0, "init size=0 all=0");
	check_u64(present.size, 0U, "size=0 size");
	check_u64(present.units, 0U, "size=0 units");
	check_uint(present.all, 1U, "size=0 all");
	ready = userfs_present_ready(&present, 0U, 128U);
	check_size(ready, 128U, "size=0 ready");
	found = userfs_present_next_absent(&present, 0U, 128U, FETCH_MAX_DEFAULT, &start, &length);
	check_int(found, 0, "size=0 next_absent");
	check_int(userfs_present_unit(&present, 0U), 1, "size=0 unit(0)");
	missing = userfs_present_missing_chunk(&present, 0U, 128U, 0U);
	check_uint(missing, USERFS_PRESENT_CHUNKS, "size=0 missing_chunk");

	/* Exact 1 TiB with all=0 succeeds and starts with zero units present. */
	error = userfs_present_init(&present, ONE_TIB, 0);
	check_int(error, 0, "init 1 TiB all=0");
	check_u64(present.size, ONE_TIB, "1 TiB size");
	check_u64(present.units, 0U, "1 TiB units");
	check_uint(present.all, 0U, "1 TiB all");
	missing = userfs_present_missing_chunk(&present, ONE_TIB - USERFS_UNIT, ONE_TIB, 0U);
	check_uint(missing, USERFS_PRESENT_CHUNKS - 1U, "1 TiB last chunk index");

	/* 1 TiB + 1 with all=0 fails with EFBIG. */
	error = userfs_present_init(&present, ONE_TIB + 1U, 0);
	check_int(error, EFBIG, "init 1 TiB + 1 all=0");
	check_ptr(userfs_present_take_chunk(&present), NULL, "EFBIG clean chunks");

	/* 1 TiB + 1 and INT64_MAX with all=1 succeed without chunk tracking. */
	error = userfs_present_init(&present, ONE_TIB + 1U, 1);
	check_int(error, 0, "init 1 TiB + 1 all=1");
	check_uint(present.all, 1U, "1 TiB + 1 all=1 flag");
	check_u64(present.units, ((ONE_TIB) / USERFS_UNIT) + 1U, "1 TiB + 1 all=1 units");
	ready = userfs_present_ready(&present, ONE_TIB, 4096U);
	check_size(ready, 4096U, "1 TiB + 1 all=1 ready");
	found = userfs_present_next_absent(&present, 0U, ONE_TIB + 1U, FETCH_MAX_DEFAULT, &start, &length);
	check_int(found, 0, "1 TiB + 1 all=1 next_absent");

	/* INT64_MAX with all=1 succeeds and computes unit count without overflow. */
	error = userfs_present_init(&present, (uint64_t)INT64_MAX, 1);
	check_int(error, 0, "init INT64_MAX all=1");
	check_uint(present.all, 1U, "INT64_MAX all=1 flag");
	check_u64(present.units, (((uint64_t)INT64_MAX - 1U) / USERFS_UNIT) + 1U, "INT64_MAX units");
	check_int(userfs_present_unit(&present, (uint64_t)INT64_MAX - 1U), 1, "INT64_MAX unit");
}

/* Exercises missing_chunk, give_chunk, take_chunk and userfs_present_all teardown. */
static void
test_chunks_and_teardown(void)
{
	struct userfs_present present;
	uint32_t *chunk0;
	uint32_t *chunk0_dup;
	uint32_t *chunk1;
	uint32_t *taken;
	unsigned missing;
	unsigned freed;
	int error;
	int rejected;

	/* Sets up a 4 GiB file spanning chunks 0 and 1. */
	error = userfs_present_init(&present, 2U * CHUNK_BYTES_FILE, 0);
	check_int(error, 0, "chunks init 4 GiB");

	/* Exact end at 2 GiB needs only chunk 0, not chunk 1. */
	missing = userfs_present_missing_chunk(&present, 0U, CHUNK_BYTES_FILE, 0U);
	check_uint(missing, 0U, "missing [0, 2 GiB) from 0");
	missing = userfs_present_missing_chunk(&present, 0U, CHUNK_BYTES_FILE, 1U);
	check_uint(missing, USERFS_PRESENT_CHUNKS, "missing [0, 2 GiB) from 1");

	/* Crossing 2 GiB by one byte requires both chunk 0 and chunk 1. */
	missing = userfs_present_missing_chunk(&present, CHUNK_BYTES_FILE - 1U, CHUNK_BYTES_FILE + 1U, 0U);
	check_uint(missing, 0U, "missing crossing from 0");
	missing = userfs_present_missing_chunk(&present, CHUNK_BYTES_FILE - 1U, CHUNK_BYTES_FILE + 1U, 1U);
	check_uint(missing, 1U, "missing crossing from 1");
	missing = userfs_present_missing_chunk(&present, CHUNK_BYTES_FILE - 1U, CHUNK_BYTES_FILE + 1U, 2U);
	check_uint(missing, USERFS_PRESENT_CHUNKS, "missing crossing from 2");

	/* Allocates chunks and tests acceptance, duplicate rejection and bounds checks. */
	chunk0 = (uint32_t *)calloc(1U, USERFS_PRESENT_CHUNK_BYTES);
	chunk0_dup = (uint32_t *)calloc(1U, USERFS_PRESENT_CHUNK_BYTES);
	chunk1 = (uint32_t *)calloc(1U, USERFS_PRESENT_CHUNK_BYTES);
	if (chunk0 == NULL || chunk0_dup == NULL || chunk1 == NULL) {
		printf("FAIL: out of memory in test_chunks_and_teardown\n");
		exit(1);
	}

	rejected = userfs_present_give_chunk(&present, 0U, chunk0);
	check_int(rejected, 0, "give chunk 0");
	rejected = userfs_present_give_chunk(&present, 0U, chunk0_dup);
	check_int(rejected, 1, "give duplicate chunk 0 rejected");
	check_ptr(present.chunks[0], chunk0, "duplicate did not overwrite chunk 0");
	rejected = userfs_present_give_chunk(&present, USERFS_PRESENT_CHUNKS, chunk0_dup);
	check_int(rejected, 1, "give out-of-range chunk rejected");
	rejected = userfs_present_give_chunk(&present, 1U, NULL);
	check_int(rejected, 1, "give NULL chunk rejected");

	/* Now only chunk 1 is missing across the boundary. */
	missing = userfs_present_missing_chunk(&present, CHUNK_BYTES_FILE - 1U, CHUNK_BYTES_FILE + 1U, 0U);
	check_uint(missing, 1U, "missing after chunk 0 given");
	rejected = userfs_present_give_chunk(&present, 1U, chunk1);
	check_int(rejected, 0, "give chunk 1");
	missing = userfs_present_missing_chunk(&present, 0U, 2U * CHUNK_BYTES_FILE, 0U);
	check_uint(missing, USERFS_PRESENT_CHUNKS, "no missing chunks left");

	/* Calling userfs_present_all() rejects further chunks while still letting take_chunk drain attached ones. */
	userfs_present_all(&present);
	check_uint(present.all, 1U, "present_all sets all");
	rejected = userfs_present_give_chunk(&present, 2U, chunk0_dup);
	check_int(rejected, 1, "give_chunk rejected after present_all");
	free(chunk0_dup);

	/* Verifies take_chunk returns chunk0, then chunk1, then NULL. */
	taken = userfs_present_take_chunk(&present);
	check_ptr(taken, chunk0, "take_chunk returns chunk0");
	free(taken);
	taken = userfs_present_take_chunk(&present);
	check_ptr(taken, chunk1, "take_chunk returns chunk1");
	free(taken);
	taken = userfs_present_take_chunk(&present);
	check_ptr(taken, NULL, "take_chunk empty returns NULL");
	free_all_chunks(&present, &freed);
	check_uint(freed, 0U, "no remaining chunks");
}

/* Verifies repeated marks of already-set units never overcount units or trigger premature all=1. */
static void
test_duplicate_mark_no_overcount(void)
{
	struct userfs_present present;
	uint64_t start;
	uint64_t length;
	unsigned freed;
	unsigned repeat;
	int error;
	int found;
	size_t ready;

	/* Uses a 3-unit file and marks unit 0 repeatedly; units must stay 1 and all must stay 0. */
	error = userfs_present_init(&present, (uint64_t)3U * USERFS_UNIT, 0);
	check_int(error, 0, "dup init 3 units");
	ensure_chunks_for_range(&present, 0U, (uint64_t)3U * USERFS_UNIT);

	/* Marks unit 0 ten times in a row. */
	for (repeat = 0U; repeat < 10U; repeat++) {
		userfs_present_mark(&present, 0U, USERFS_UNIT);
		check_u64(present.units, 1U, "dup mark unit 0 keeps units == 1");
		check_uint(present.all, 0U, "dup mark unit 0 keeps all == 0");
	}

	/* Units 1 and 2 must still be reported absent. */
	check_int(userfs_present_unit(&present, 0U), 1, "dup unit 0 present");
	check_int(userfs_present_unit(&present, USERFS_UNIT), 0, "dup unit 1 absent");
	check_int(userfs_present_unit(&present, (uint64_t)2U * USERFS_UNIT), 0, "dup unit 2 absent");
	ready = userfs_present_ready(&present, 0U, (size_t)3U * USERFS_UNIT);
	check_size(ready, USERFS_UNIT, "dup ready stops at unit 1");
	found = userfs_present_next_absent(&present, 0U, (uint64_t)3U * USERFS_UNIT, FETCH_MAX_DEFAULT, &start, &length);
	check_int(found, 1, "dup next_absent finds units 1..2");
	check_u64(start, USERFS_UNIT, "dup next_absent start");
	check_u64(length, (uint64_t)2U * USERFS_UNIT, "dup next_absent length");

	/* Marks overlapping [0, 2 units) twice; only unit 1 is new, so units must become 2 and all stays 0. */
	userfs_present_mark(&present, 0U, (uint64_t)2U * USERFS_UNIT);
	check_u64(present.units, 2U, "overlap mark raises units to 2");
	check_uint(present.all, 0U, "overlap mark keeps all == 0");
	userfs_present_mark(&present, 0U, (uint64_t)2U * USERFS_UNIT);
	check_u64(present.units, 2U, "repeated overlap mark keeps units == 2");
	check_uint(present.all, 0U, "repeated overlap mark keeps all == 0");
	check_int(userfs_present_unit(&present, (uint64_t)2U * USERFS_UNIT), 0, "unit 2 still absent");

	/* Marking the final absent unit brings units to 3 and flips all to 1. */
	userfs_present_mark(&present, (uint64_t)2U * USERFS_UNIT, (uint64_t)3U * USERFS_UNIT);
	check_u64(present.units, 3U, "final mark reaches 3 units");
	check_uint(present.all, 1U, "final mark sets all == 1");
	userfs_present_mark(&present, 0U, (uint64_t)3U * USERFS_UNIT);
	check_u64(present.units, 3U, "post-all mark keeps units == 3");

	/* Cleans up chunks. */
	free_all_chunks(&present, &freed);
	check_uint(freed, 1U, "dup test freed 1 chunk");

	/* Also tests a 2-unit partial-tail file (65537 bytes) marked on unit 0 three times. */
	error = userfs_present_init(&present, (uint64_t)USERFS_UNIT + 1U, 0);
	check_int(error, 0, "dup init 65537");
	ensure_chunks_for_range(&present, 0U, (uint64_t)USERFS_UNIT + 1U);
	userfs_present_mark(&present, 0U, USERFS_UNIT);
	userfs_present_mark(&present, 0U, USERFS_UNIT);
	userfs_present_mark(&present, 0U, USERFS_UNIT);
	check_u64(present.units, 1U, "65537 dup unit 0 keeps units == 1");
	check_uint(present.all, 0U, "65537 dup unit 0 keeps all == 0");
	check_int(userfs_present_unit(&present, USERFS_UNIT), 0, "65537 tail byte still absent");
	found = userfs_present_next_absent(&present, 0U, (uint64_t)USERFS_UNIT + 1U, FETCH_MAX_DEFAULT, &start, &length);
	check_int(found, 1, "65537 tail still found absent");
	check_u64(start, USERFS_UNIT, "65537 tail start");
	check_u64(length, 1U, "65537 tail length");
	free_all_chunks(&present, &freed);
	check_uint(freed, 1U, "65537 dup test freed 1 chunk");
}

/* Exercises 32-unit word marking across partial words, full words, edges and chunk boundaries. */
static void
test_word_mark_edges(void)
{
	struct userfs_present present;
	uint64_t size;
	uint64_t u;
	uint64_t base;
	unsigned freed;
	int error;

	/* Uses a 200-unit file so partial and full words never flip all prematurely. */
	size = (uint64_t)200U * USERFS_UNIT;
	error = userfs_present_init(&present, size, 0);
	check_int(error, 0, "word_mark init 200 units");
	ensure_chunks_for_range(&present, 0U, size);

	/*
	 * Prepares words 0..5 before a broad mark:
	 *   word 0 (units 0..31):   unaligned leading edge starts inside word 0 (unit 30)
	 *   word 1 (units 32..63):  completely empty -> word-fill (+32)
	 *   word 2 (units 64..95):  partially set (units 64, 79, 95) -> bit-by-bit (+29)
	 *   word 3 (units 96..127): completely full -> word-skip (+0)
	 *   word 4 (units 128..159): partially set (31 of 32 bits) -> bit-by-bit (+1)
	 *   word 5 (units 160..191): unaligned trailing edge ends at unit 162 (+2)
	 */
	userfs_present_mark(&present, (uint64_t)64U * USERFS_UNIT, (uint64_t)65U * USERFS_UNIT);
	userfs_present_mark(&present, (uint64_t)79U * USERFS_UNIT, (uint64_t)80U * USERFS_UNIT);
	userfs_present_mark(&present, (uint64_t)95U * USERFS_UNIT, (uint64_t)96U * USERFS_UNIT);
	userfs_present_mark(&present, (uint64_t)96U * USERFS_UNIT, (uint64_t)128U * USERFS_UNIT);
	userfs_present_mark(&present, (uint64_t)128U * USERFS_UNIT, (uint64_t)159U * USERFS_UNIT);
	check_u64(present.units, 66U, "word_mark setup count");
	check_uint(present.all, 0U, "word_mark setup all == 0");

	/* Marks [unit 30, unit 162) spanning edges, empty, partial and full words. */
	userfs_present_mark(&present, (uint64_t)30U * USERFS_UNIT, (uint64_t)162U * USERFS_UNIT);
	check_u64(present.units, 132U, "word_mark mixed span exact units");
	check_uint(present.all, 0U, "word_mark mixed span keeps all == 0");

	/* Verifies every unit bit in [0, 200) matches the expected span [30, 162). */
	for (u = 0U; u < 200U; u++) {
		if (u >= 30U && u < 162U) {
			check_int(userfs_present_unit(&present, u * (uint64_t)USERFS_UNIT), 1, "word_mark inside present");
		} else {
			check_int(userfs_present_unit(&present, u * (uint64_t)USERFS_UNIT), 0, "word_mark outside absent");
		}
	}

	/* Re-marking the exact same span (now all full words) must add zero units. */
	userfs_present_mark(&present, (uint64_t)30U * USERFS_UNIT, (uint64_t)162U * USERFS_UNIT);
	check_u64(present.units, 132U, "word_mark repeat keeps units unchanged");
	check_uint(present.all, 0U, "word_mark repeat keeps all == 0");

	/* Re-marking aligned words 1..4 alone must also add zero units. */
	userfs_present_mark(&present, (uint64_t)32U * USERFS_UNIT, (uint64_t)160U * USERFS_UNIT);
	check_u64(present.units, 132U, "word_mark aligned full words add zero");
	free_all_chunks(&present, &freed);
	check_uint(freed, 1U, "word_mark 200 freed 1 chunk");

	/* Exercises exact 31-unit, 32-unit, and unaligned 32-unit range edge cases. */
	error = userfs_present_init(&present, (uint64_t)96U * USERFS_UNIT, 0);
	check_int(error, 0, "word_mark edges init");
	ensure_chunks_for_range(&present, 0U, (uint64_t)96U * USERFS_UNIT);

	/* [0, 31 units) must leave unit 31 clear. */
	userfs_present_mark(&present, 0U, (uint64_t)31U * USERFS_UNIT);
	check_u64(present.units, 31U, "word_mark [0, 31) units");
	check_int(userfs_present_unit(&present, (uint64_t)31U * USERFS_UNIT), 0, "word_mark unit 31 clear");

	/* Unaligned 32-unit span [33, 65) starts at bit 1 and crosses into word 2 bit 0. */
	userfs_present_mark(&present, (uint64_t)33U * USERFS_UNIT, (uint64_t)65U * USERFS_UNIT);
	check_u64(present.units, 63U, "word_mark unaligned [33, 65) units");
	check_int(userfs_present_unit(&present, (uint64_t)32U * USERFS_UNIT), 0, "word_mark unit 32 clear");
	check_int(userfs_present_unit(&present, (uint64_t)33U * USERFS_UNIT), 1, "word_mark unit 33 set");
	check_int(userfs_present_unit(&present, (uint64_t)64U * USERFS_UNIT), 1, "word_mark unit 64 set");
	check_int(userfs_present_unit(&present, (uint64_t)65U * USERFS_UNIT), 0, "word_mark unit 65 clear");

	/* Aligned [32, 64) covers a 31-bit-set partial word; must add only 1 unit, not 32. */
	userfs_present_mark(&present, (uint64_t)32U * USERFS_UNIT, (uint64_t)64U * USERFS_UNIT);
	check_u64(present.units, 64U, "word_mark partial word [32, 64) adds 1");
	check_uint(present.all, 0U, "word_mark partial word keeps all == 0");
	free_all_chunks(&present, &freed);
	check_uint(freed, 1U, "word_mark edges freed 1 chunk");

	/* Exercises multi-word sparse/dense partial-word bulk marking (1 bit set, 1 bit clear, alternating). */
	error = userfs_present_init(&present, (uint64_t)512U * USERFS_UNIT, 0);
	check_int(error, 0, "word_mark partial-word sweep init");
	ensure_chunks_for_range(&present, 0U, (uint64_t)512U * USERFS_UNIT);
	for (u = 0U; u < 10U; u++) {
		uint64_t wbase = u * 32U;

		if ((u % 3U) == 0U) {
			/* 1 bit set in word. */
			userfs_present_mark(&present,
					    (wbase + (u % 32U)) * (uint64_t)USERFS_UNIT,
					    (wbase + (u % 32U) + 1U) * (uint64_t)USERFS_UNIT);
		} else if ((u % 3U) == 1U) {
			/* 31 bits set in word (1 bit clear at bit 17). */
			userfs_present_mark(&present,
					    wbase * (uint64_t)USERFS_UNIT,
					    (wbase + 17U) * (uint64_t)USERFS_UNIT);
			userfs_present_mark(&present,
					    (wbase + 18U) * (uint64_t)USERFS_UNIT,
					    (wbase + 32U) * (uint64_t)USERFS_UNIT);
		} else {
			/* Alternating bits (16 bits set). */
			unsigned b;
			for (b = 0U; b < 32U; b += 2U) {
				userfs_present_mark(&present,
						    (wbase + b) * (uint64_t)USERFS_UNIT,
						    (wbase + b + 1U) * (uint64_t)USERFS_UNIT);
			}
		}
	}
	/* Words 0,3,6,9 (4 words * 1 = 4) + words 1,4,7 (3 * 31 = 93) + words 2,5,8 (3 * 16 = 48) = 145. */
	check_u64(present.units, 145U, "word_mark partial-word sweep setup");
	userfs_present_mark(&present, 0U, (uint64_t)320U * USERFS_UNIT);
	check_u64(present.units, 320U, "word_mark partial-word sweep exact count");
	check_uint(present.all, 0U, "word_mark partial-word sweep keeps all == 0");
	for (u = 0U; u < 512U; u++) {
		check_int(userfs_present_unit(&present, u * (uint64_t)USERFS_UNIT),
			  u < 320U ? 1 : 0,
			  "word_mark partial-word sweep unit state");
	}
	free_all_chunks(&present, &freed);
	check_uint(freed, 1U, "word_mark partial-word sweep freed 1 chunk");

	/* Exercises partial-tail EOF landing on bit 31 (word-aligned total) vs bit 30. */
	error = userfs_present_init(&present, ((uint64_t)32U * USERFS_UNIT) - 123U, 0);
	check_int(error, 0, "word_mark tail32 init");
	ensure_chunks_for_range(&present, 0U, present.size);
	userfs_present_mark(&present, 0U, present.size);
	check_u64(present.units, 32U, "word_mark tail32 units");
	check_uint(present.all, 1U, "word_mark tail32 sets all");
	free_all_chunks(&present, &freed);

	error = userfs_present_init(&present, ((uint64_t)31U * USERFS_UNIT) - 123U, 0);
	check_int(error, 0, "word_mark tail31 init");
	ensure_chunks_for_range(&present, 0U, present.size);
	userfs_present_mark(&present, 0U, present.size);
	check_u64(present.units, 31U, "word_mark tail31 units");
	check_uint(present.all, 1U, "word_mark tail31 sets all");
	free_all_chunks(&present, &freed);

	/* Exercises 2 GiB chunk 0 / chunk 1 boundary with empty, partial, full words and unaligned edges. */
	size = CHUNK_BYTES_FILE + ((uint64_t)128U * USERFS_UNIT);
	error = userfs_present_init(&present, size, 0);
	check_int(error, 0, "word_mark chunk boundary init");
	base = (uint64_t)CHUNK_UNITS;
	ensure_chunks_for_range(&present, (base - 96U) * (uint64_t)USERFS_UNIT, (base + 96U) * (uint64_t)USERFS_UNIT);

	/* Sets last word of chunk 0 partially and first word of chunk 1 completely. */
	userfs_present_mark(&present, (base - 17U) * (uint64_t)USERFS_UNIT, (base - 15U) * (uint64_t)USERFS_UNIT);
	userfs_present_mark(&present, base * (uint64_t)USERFS_UNIT, (base + 32U) * (uint64_t)USERFS_UNIT);
	check_u64(present.units, 34U, "word_mark chunk boundary setup");

	/* Marks [base - 65, base + 65) across chunk 0/1 boundary: total 130 units (96 new). */
	userfs_present_mark(&present, (base - 65U) * (uint64_t)USERFS_UNIT, (base + 65U) * (uint64_t)USERFS_UNIT);
	check_u64(present.units, 130U, "word_mark across chunk boundary exact units");
	check_uint(present.all, 0U, "word_mark across chunk boundary all == 0");
	check_int(userfs_present_unit(&present, (base - 66U) * (uint64_t)USERFS_UNIT), 0, "before chunk span clear");
	check_int(userfs_present_unit(&present, (base - 65U) * (uint64_t)USERFS_UNIT), 1, "start of chunk span set");
	check_int(userfs_present_unit(&present, (base - 1U) * (uint64_t)USERFS_UNIT), 1, "last unit chunk 0 set");
	check_int(userfs_present_unit(&present, base * (uint64_t)USERFS_UNIT), 1, "first unit chunk 1 set");
	check_int(userfs_present_unit(&present, (base + 64U) * (uint64_t)USERFS_UNIT), 1, "end of chunk span set");
	check_int(userfs_present_unit(&present, (base + 65U) * (uint64_t)USERFS_UNIT), 0, "after chunk span clear");

	/* Re-marks exact aligned chunk boundary words [base - 64, base + 64): must add 0. */
	userfs_present_mark(&present, (base - 64U) * (uint64_t)USERFS_UNIT, (base + 64U) * (uint64_t)USERFS_UNIT);
	check_u64(present.units, 130U, "word_mark repeat chunk boundary adds 0");
	free_all_chunks(&present, &freed);
	check_uint(freed, 2U, "word_mark chunk boundary freed 2 chunks");
}

/* Exercises 32-bit word boundaries and 2 GiB chunk boundaries in ready and next_absent. */
static void
test_word_and_chunk_boundaries(void)
{
	struct userfs_present present;
	uint64_t size;
	uint64_t start;
	uint64_t length;
	unsigned freed;
	int error;
	int found;
	size_t ready;

	/* Uses a file spanning 35 units past the 2 GiB chunk 0 / chunk 1 boundary. */
	size = CHUNK_BYTES_FILE + ((uint64_t)35U * USERFS_UNIT) + 17U;
	error = userfs_present_init(&present, size, 0);
	check_int(error, 0, "boundary init");

	/* Marks a full 32-unit word (units 0..31) and verifies word-skipping stops at unit 32. */
	ensure_chunks_for_range(&present, 0U, (uint64_t)64U * USERFS_UNIT);
	userfs_present_mark(&present, 0U, (uint64_t)32U * USERFS_UNIT);
	ready = userfs_present_ready(&present, 0U, (size_t)40U * USERFS_UNIT);
	check_size(ready, (size_t)32U * USERFS_UNIT, "ready skips full 32-bit word and stops at 32");
	ready = userfs_present_ready(&present, 123U, (size_t)40U * USERFS_UNIT);
	check_size(ready, ((size_t)32U * USERFS_UNIT) - 123U, "ready unaligned skips word");
	found = userfs_present_next_absent(&present, 0U, (uint64_t)64U * USERFS_UNIT, FETCH_MAX_DEFAULT, &start, &length);
	check_int(found, 1, "next_absent skips full word");
	check_u64(start, (uint64_t)32U * USERFS_UNIT, "next_absent starts at unit 32");
	check_u64(length, (uint64_t)32U * USERFS_UNIT, "next_absent spans units 32..63");

	/* Marks 33 units straddling the 2 GiB chunk boundary (last unit of chunk 0 + 32 units of chunk 1). */
	ensure_chunks_for_range(&present, CHUNK_BYTES_FILE - USERFS_UNIT, CHUNK_BYTES_FILE + ((uint64_t)32U * USERFS_UNIT));
	userfs_present_mark(&present, CHUNK_BYTES_FILE - USERFS_UNIT, CHUNK_BYTES_FILE + ((uint64_t)32U * USERFS_UNIT));
	ready = userfs_present_ready(&present, CHUNK_BYTES_FILE - USERFS_UNIT, (size_t)40U * USERFS_UNIT);
	check_size(ready, (size_t)33U * USERFS_UNIT, "ready crosses 2 GiB boundary and full word");
	found = userfs_present_next_absent(&present, CHUNK_BYTES_FILE - USERFS_UNIT, size, FETCH_MAX_DEFAULT, &start, &length);
	check_int(found, 1, "next_absent past 2 GiB word");
	check_u64(start, CHUNK_BYTES_FILE + ((uint64_t)32U * USERFS_UNIT), "next_absent start at chunk 1 unit 32");
	check_u64(length, ((uint64_t)3U * USERFS_UNIT) + 17U, "next_absent reaches partial EOF");

	/* Marks the final 3 units + 17 bytes; ready from chunk 1 unit 0 must cover past EOF too. */
	userfs_present_mark(&present, CHUNK_BYTES_FILE + ((uint64_t)32U * USERFS_UNIT), size);
	ready = userfs_present_ready(&present, CHUNK_BYTES_FILE, (size_t)100U * USERFS_UNIT);
	check_size(ready, (size_t)100U * USERFS_UNIT, "ready extends past EOF when tail is present");

	/* Frees all attached chunks. */
	free_all_chunks(&present, &freed);
	check_uint(freed, 2U, "boundary test freed 2 chunks");
}

/* Exercises maximum caps, non-aligned caps, EOF offsets and SIZE_MAX/UINT64_MAX overflow guards. */
static void
test_overflow_and_edge_cases(void)
{
	struct userfs_present present;
	uint64_t start;
	uint64_t length;
	unsigned freed;
	int error;
	int found;
	size_t ready;

	/* Sets up a 100000-byte file (unit 0 = 65536 bytes, unit 1 = 34464 bytes). */
	error = userfs_present_init(&present, 100000U, 0);
	check_int(error, 0, "edge init 100000");

	/* Caps smaller than one unit (including zero) still return at least one absent unit. */
	found = userfs_present_next_absent(&present, 0U, 100000U, 0U, &start, &length);
	check_int(found, 1, "next_absent maximum=0 returns 1 unit");
	check_u64(start, 0U, "maximum=0 start");
	check_u64(length, USERFS_UNIT, "maximum=0 length");
	found = userfs_present_next_absent(&present, 0U, 100000U, 1000U, &start, &length);
	check_int(found, 1, "next_absent maximum=1000 < unit 0 returns 1 unit");
	check_u64(start, 0U, "maximum=1000 start");
	check_u64(length, USERFS_UNIT, "maximum=1000 length");

	/* Cap of 100000 fits both unit 0 and short tail unit 1 ending at EOF. */
	found = userfs_present_next_absent(&present, 0U, 100000U, 100000U, &start, &length);
	check_int(found, 1, "next_absent maximum=100000 fits to EOF");
	check_u64(start, 0U, "maximum=100000 start");
	check_u64(length, 100000U, "maximum=100000 length");

	/* Cap of 99999 cannot reach EOF, so it rounds down to whole unit 0 (65536). */
	found = userfs_present_next_absent(&present, 0U, 100000U, 99999U, &start, &length);
	check_int(found, 1, "next_absent maximum=99999 rounds to unit");
	check_u64(start, 0U, "maximum=99999 start");
	check_u64(length, USERFS_UNIT, "maximum=99999 length");

	/* Cap of 40000 starting in the short tail unit (34464 bytes) fits to EOF. */
	found = userfs_present_next_absent(&present, USERFS_UNIT, 100000U, 40000U, &start, &length);
	check_int(found, 1, "next_absent short tail within cap");
	check_u64(start, USERFS_UNIT, "short tail start");
	check_u64(length, 100000U - USERFS_UNIT, "short tail length");

	/* Caps smaller than the short tail unit still return the single tail unit ending at EOF. */
	found = userfs_present_next_absent(&present, USERFS_UNIT, 100000U, 34463U, &start, &length);
	check_int(found, 1, "next_absent short tail smaller cap returns tail unit");
	check_u64(start, USERFS_UNIT, "short tail smaller cap start");
	check_u64(length, 100000U - USERFS_UNIT, "short tail smaller cap length");
	found = userfs_present_next_absent(&present, USERFS_UNIT, 100000U, 0U, &start, &length);
	check_int(found, 1, "next_absent short tail zero cap returns tail unit");
	check_u64(start, USERFS_UNIT, "short tail zero cap start");
	check_u64(length, 100000U - USERFS_UNIT, "short tail zero cap length");

	/* Tests SIZE_MAX ready length and UINT64_MAX end/maximum without overflow. */
	ensure_chunks_for_range(&present, 0U, 100000U);
	userfs_present_mark(&present, USERFS_UNIT, 100000U);

	/* Small caps still report 0 when every unit in [offset, end) is already present. */
	found = userfs_present_next_absent(&present, USERFS_UNIT, 100000U, 0U, &start, &length);
	check_int(found, 0, "next_absent present tail with maximum=0 returns 0");
	found = userfs_present_next_absent(&present, USERFS_UNIT, 100000U, 1000U, &start, &length);
	check_int(found, 0, "next_absent present tail with maximum=1000 returns 0");
	ready = userfs_present_ready(&present, USERFS_UNIT, SIZE_MAX);
	check_size(ready, SIZE_MAX, "ready SIZE_MAX when tail unit present");
	ready = userfs_present_ready(&present, 0U, SIZE_MAX);
	check_size(ready, 0U, "ready SIZE_MAX when unit 0 absent");
	ready = userfs_present_ready(&present, 100000U, SIZE_MAX);
	check_size(ready, SIZE_MAX, "ready SIZE_MAX at EOF");
	ready = userfs_present_ready(&present, UINT64_MAX, SIZE_MAX);
	check_size(ready, SIZE_MAX, "ready SIZE_MAX at UINT64_MAX");
	found = userfs_present_next_absent(&present, 0U, UINT64_MAX, UINT64_MAX, &start, &length);
	check_int(found, 1, "next_absent UINT64_MAX end and maximum");
	check_u64(start, 0U, "UINT64_MAX start");
	check_u64(length, USERFS_UNIT, "UINT64_MAX length");

	/* Tests NULL output pointers on next_absent. */
	found = userfs_present_next_absent(&present, 0U, 100000U, FETCH_MAX_DEFAULT, NULL, NULL);
	check_int(found, 1, "next_absent NULL outputs");

	/* Cleans up. */
	free_all_chunks(&present, &freed);
	check_uint(freed, 1U, "edge test freed 1 chunk");
}

/* Compares operations randomized operations on one file size against the naive byte model. */
static void
run_model_suite_for_size(
	uint64_t size,
	unsigned operations,
	int is_huge)
{
	struct userfs_present present;
	struct naive_model model;
	unsigned step;
	unsigned op;
	unsigned freed;
	uint64_t base_unit;
	uint64_t window_units;
	uint64_t total_units;
	uint64_t offset;
	uint64_t end;
	uint64_t maximum;
	uint64_t actual_start;
	uint64_t actual_length;
	uint64_t expect_start;
	uint64_t expect_length;
	size_t req_length;
	size_t actual_ready;
	size_t expect_ready;
	int error;
	int actual_found;
	int expect_found;
	int actual_unit;
	int expect_unit;

	/* Initializes both the implementation and the naive reference model. */
	error = userfs_present_init(&present, size, 0);
	check_int(error, 0, "model suite init");
	model_init(&model, size, 0);
	total_units = model.total_units;

	/* Runs randomized mark, ready, next_absent and unit comparisons. */
	for (step = 0U; step < operations; step++) {
		/* Periodically resets once all=1 is reached so partial states keep getting exercised. */
		if (present.all != 0U && size != 0U && (prng_next() % 16U) == 0U) {
			free_all_chunks(&present, NULL);
			model_destroy(&model);
			error = userfs_present_init(&present, size, 0);
			check_int(error, 0, "model suite reinit");
			model_init(&model, size, 0);
		}

		/* Picks a focus window (around chunk boundaries on huge files, anywhere on smaller ones). */
		if (size == 0U) {
			offset = prng_next() % 4096U;
			end = offset + (prng_next() % 4096U);
		} else if (is_huge != 0) {
			/* Focuses on chunk 0, chunk 0/1 boundary, middle chunk 255/256, and final chunk 511. */
			op = (unsigned)(prng_next() % 4U);
			if (op == 0U) {
				base_unit = 0U;
			} else if (op == 1U) {
				base_unit = (uint64_t)CHUNK_UNITS - 64U;
			} else if (op == 2U) {
				base_unit = ((uint64_t)256U * CHUNK_UNITS) - 64U;
			} else {
				base_unit = total_units - 128U;
			}

			window_units = 128U;
			offset = (base_unit + (prng_next() % window_units)) * (uint64_t)USERFS_UNIT;
			if ((prng_next() % 3U) != 0U)
				offset += prng_next() % USERFS_UNIT;

			if (offset > size)
				offset = size;

			end = offset + ((prng_next() % 48U) * (uint64_t)USERFS_UNIT) + (prng_next() % USERFS_UNIT);
			if ((prng_next() % 8U) == 0U)
				end = offset + ((64U + (prng_next() % 1024U)) * (uint64_t)USERFS_UNIT) + (prng_next() % USERFS_UNIT);

			if ((prng_next() % 64U) == 0U)
				end = offset + (((uint64_t)CHUNK_UNITS + 128U) * (uint64_t)USERFS_UNIT);

			if (op == 3U && (prng_next() % 4U) == 0U)
				end = size;
		} else {
			if (total_units <= 64U) {
				offset = prng_next() % (size + USERFS_UNIT);
				end = offset + (prng_next() % (size + USERFS_UNIT));
			} else {
				/* Focuses near start, chunk boundary or end for 2 GiB +/- 1 unit files. */
				op = (unsigned)(prng_next() % 4U);
				if (op == 0U) {
					base_unit = 0U;
				} else if (op == 1U && total_units > 64U) {
					base_unit = total_units - 64U;
				} else if (op == 2U && total_units > CHUNK_UNITS) {
					base_unit = (uint64_t)CHUNK_UNITS - 32U;
				} else {
					base_unit = prng_next() % total_units;
				}

				offset = (base_unit * (uint64_t)USERFS_UNIT) + (prng_next() % USERFS_UNIT);
				if ((prng_next() % 10U) == 0U)
					offset = size + (prng_next() % 1024U);

				end = offset + ((prng_next() % 40U) * (uint64_t)USERFS_UNIT) + (prng_next() % USERFS_UNIT);
				if ((prng_next() % 8U) == 0U)
					end = offset + ((64U + (prng_next() % 512U)) * (uint64_t)USERFS_UNIT) + (prng_next() % USERFS_UNIT);

				if ((prng_next() % 64U) == 0U)
					end = offset + ((2048U + (prng_next() % 4096U)) * (uint64_t)USERFS_UNIT);
			}
		}

		/* Exercises mark on one third of steps, including duplicate marks of set units. */
		if ((prng_next() % 3U) == 0U) {
			ensure_chunks_for_range(&present, offset, end);
			userfs_present_mark(&present, offset, end);
			model_mark(&model, offset, end);
			check_u64(present.units, model.marked_units, "model mark units");
			check_uint(present.all, model.all, "model mark all");
		}

		/* Exercises ready across arbitrary offsets and lengths on every step. */
		if (is_huge != 0 || total_units > 64U) {
			req_length = (size_t)((prng_next() % 48U) * USERFS_UNIT + (prng_next() % USERFS_UNIT));
		} else {
			req_length = (size_t)(prng_next() % (size + (2U * USERFS_UNIT)));
		}

		if ((prng_next() % 32U) == 0U)
			req_length = 0U;

		actual_ready = userfs_present_ready(&present, offset, req_length);
		expect_ready = model_ready(&model, offset, req_length);
		check_size(actual_ready, expect_ready, "model ready");

		/* Exercises next_absent with varied caps on every step. */
		op = (unsigned)(prng_next() % 5U);
		if (op == 0U) {
			maximum = FETCH_MAX_DEFAULT;
		} else if (op == 1U) {
			maximum = (uint64_t)((prng_next() % 8U) + 1U) * USERFS_UNIT;
		} else if (op == 2U) {
			maximum = (prng_next() % (4U * USERFS_UNIT)) + 1U;
		} else if (op == 3U) {
			maximum = 0U;
		} else {
			maximum = UINT64_MAX;
		}

		actual_start = 0xdeadbeefU;
		actual_length = 0xdeadbeefU;
		expect_start = 0xdeadbeefU;
		expect_length = 0xdeadbeefU;
		actual_found = userfs_present_next_absent(&present,
							  offset,
							  end,
							  maximum,
							  &actual_start,
							  &actual_length);
		expect_found = model_next_absent(&model,
						 offset,
						 end,
						 maximum,
						 &expect_start,
						 &expect_length);
		check_int(actual_found, expect_found, "model next_absent found");
		if (actual_found != 0 && expect_found != 0) {
			check_u64(actual_start, expect_start, "model next_absent start");
			check_u64(actual_length, expect_length, "model next_absent length");
		}

		/* Exercises single-unit presence query on every step. */
		actual_unit = userfs_present_unit(&present, offset);
		expect_unit = model_unit(&model, offset);
		check_int(actual_unit, expect_unit, "model unit");
	}

	/* Cleans up all chunks and model storage. */
	free_all_chunks(&present, &freed);
	model_destroy(&model);
}

/* Runs 100,000+ randomized operations across every required boundary file size. */
static void
test_randomized_against_model(void)
{
	/* Tests every small, unit-boundary, chunk-boundary and 1 TiB size against the naive oracle. */
	run_model_suite_for_size(0U, 4000U, 0);
	run_model_suite_for_size(1U, 8000U, 0);
	run_model_suite_for_size(USERFS_UNIT - 1U, 8000U, 0);
	run_model_suite_for_size(USERFS_UNIT, 10000U, 0);
	run_model_suite_for_size(USERFS_UNIT + 1U, 10000U, 0);
	run_model_suite_for_size(((uint64_t)5U * USERFS_UNIT) + 1U, 16000U, 0);
	run_model_suite_for_size(CHUNK_BYTES_FILE - USERFS_UNIT, 12000U, 0);
	run_model_suite_for_size(CHUNK_BYTES_FILE, 12000U, 0);
	run_model_suite_for_size(CHUNK_BYTES_FILE + USERFS_UNIT, 12000U, 0);
	run_model_suite_for_size(ONE_TIB, 12000U, 1);
}
