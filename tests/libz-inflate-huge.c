/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * uncompress() with a source and an output of more than 4 GiB, using only a
 * few tens of MiB of memory: both are one file mapped over and over.
 *
 * The stream is a zlib wrapper around 209800 stored blocks of 20475 bytes, so
 * that a block and its 5-byte head make a period of 20480 bytes, five pages.
 *
 * Usage: inflate-huge directory
 */

#define _DEFAULT_SOURCE

#include <zlib/zlib.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if ULONG_MAX > 0xffffffffUL

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

/* One stored block: its content and, with the 5-byte head, one period. */
#define CONTENT		20475ul
#define PERIOD		20480ul

/* The blocks of the stream, and the periods held by the input file. */
#define BLOCKS		209800ul
#define FILE_PERIODS	1024ul

/* The size of the file the output is mapped onto. */
#define OUTPUT_FILE	(16ul * 1024 * 1024)

/* The lengths of the whole stream and of its output. */
#define SOURCE_LENGTH	(2ul + BLOCKS * PERIOD + 9ul)
#define OUTPUT_LENGTH	(BLOCKS * CONTENT)

static unsigned long checks;
static unsigned long failures;

static void check(int good, const char *what);
static void stop(const char *what);
static int open_file(const char *directory, const char *name, size_t size);
static unsigned char *map_repeated(int descriptor, size_t file_size, size_t length);
static uint32_t expected_adler(const unsigned char *content);

int
main(
	int argc,
	char **argv)
{
	static unsigned char period[PERIOD];
	unsigned char *source;
	unsigned char *output;
	unsigned char *first_page;
	unsigned char *last_page;
	uint64_t seed;
	size_t at;
	size_t end;
	size_t page_start;
	size_t last_offset;
	uLongf length;
	uint32_t sum;
	int input_file;
	int output_file;
	int result;
	void *mapped;
	ssize_t written;

	if (argc != 2) {
		fprintf(stderr, "usage: inflate-huge directory\n");
		return 2;
	}

	/* The period: the head of a stored block that is not the last, and its bytes. */
	period[0] = 0x00;
	period[1] = 0xfb;
	period[2] = 0x4f;
	period[3] = 0x04;
	period[4] = 0xb0;
	seed = 2463534242u;
	for (at = 5; at < PERIOD; at++) {
		seed ^= seed << 13;
		seed ^= seed >> 7;
		seed ^= seed << 17;
		period[at] = (unsigned char)(seed >> 40);
	}

	/* The input file: offset f holds the byte (f - 2) mod the period. */
	input_file = open_file(argv[1], "huge-in.bin", PERIOD * FILE_PERIODS);
	for (at = 0; at < FILE_PERIODS; at++) {
		written = pwrite(input_file, period, PERIOD - 2, (off_t)(at * PERIOD + 2));
		if (written != (ssize_t)(PERIOD - 2))
			stop("write");
		written = pwrite(input_file, period + PERIOD - 2, 2, (off_t)(((at + 1) * PERIOD) % (PERIOD * FILE_PERIODS)));
		if (written != 2)
			stop("write");
	}

	/* The whole stream in memory: the file repeated, with its head and end written privately. */
	source = map_repeated(input_file, PERIOD * FILE_PERIODS, SOURCE_LENGTH);
	mapped = mmap(source, PERIOD, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, input_file, 0);
	if (mapped == MAP_FAILED)
		stop("map head");
	first_page = source;
	first_page[0] = 0x78;
	first_page[1] = 0x01;
	end = 2 + BLOCKS * PERIOD;
	page_start = end - 2;
	last_offset = page_start % (PERIOD * FILE_PERIODS);
	mapped = mmap(source + page_start, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, input_file, (off_t)last_offset);
	if (mapped == MAP_FAILED)
		stop("map end");
	last_page = source + end;
	sum = expected_adler(period + 5);
	last_page[0] = 0x01;
	last_page[1] = 0x00;
	last_page[2] = 0x00;
	last_page[3] = 0xff;
	last_page[4] = 0xff;
	last_page[5] = (unsigned char)(sum >> 24);
	last_page[6] = (unsigned char)(sum >> 16);
	last_page[7] = (unsigned char)(sum >> 8);
	last_page[8] = (unsigned char)sum;

	/* The output: a small file repeated, which inflate() never reads back. */
	output_file = open_file(argv[1], "huge-out.bin", OUTPUT_FILE);
	output = map_repeated(output_file, OUTPUT_FILE, OUTPUT_LENGTH + 1024);

	/* The whole stream with exactly enough room. */
	length = OUTPUT_LENGTH;
	result = uncompress(output, &length, source, SOURCE_LENGTH);
	check(result == Z_OK, "result");
	check(length == OUTPUT_LENGTH, "length");
	check(memcmp(output + OUTPUT_LENGTH - CONTENT, period + 5, CONTENT) == 0, "last block");
	printf("inflate-huge: source %lu, output %lu\n", SOURCE_LENGTH, (unsigned long)length);

	/* One byte too little room. */
	length = OUTPUT_LENGTH - 1;
	result = uncompress(output, &length, source, SOURCE_LENGTH);
	check(result == Z_BUF_ERROR && length == OUTPUT_LENGTH - 1, "one byte short");

	/* Room of 2^32, whose low 32 bits are zero. */
	length = 1ul << 32;
	result = uncompress(output, &length, source, SOURCE_LENGTH);
	check(result == Z_BUF_ERROR && length == 1ul << 32, "room 2^32");

	/* A source of 2^32 bytes, cut inside the stream. */
	length = OUTPUT_LENGTH;
	result = uncompress(output, &length, source, 1ul << 32);
	check(result == Z_BUF_ERROR, "source 2^32");

	printf("inflate-huge: %lu checks, %lu failures\n", checks, failures);
	if (failures != 0)
		return 1;

	return 0;
}

/* Counts a check and prints it when it fails. */
static void
check(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;

	failures++;
	printf("FAIL inflate-huge: %s\n", what);
}

/* Stops the test when the setup cannot be made. */
static void
stop(
	const char *what)
{
	perror(what);
	exit(2);
}

/* Opens a file of a given size in a directory. */
static int
open_file(
	const char *directory,
	const char *name,
	size_t size)
{
	char path[1024];
	int descriptor;
	int error;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	descriptor = open(path, O_RDWR | O_CREAT, 0600);
	if (descriptor < 0)
		stop(path);
	error = ftruncate(descriptor, (off_t)size);
	if (error != 0)
		stop(path);

	return descriptor;
}

/* Maps a file again and again over one range of addresses. */
static unsigned char *
map_repeated(
	int descriptor,
	size_t file_size,
	size_t length)
{
	unsigned char *range;
	void *mapped;
	size_t size;
	size_t at;
	size_t piece;

	/* Reserves the whole range first. */
	size = (length + 8191) / 4096 * 4096;
	range = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (range == MAP_FAILED)
		stop("reserve");

	/* Then puts the file over it, piece after piece. */
	for (at = 0; at < size; at += file_size) {
		piece = size - at;
		if (piece > file_size)
			piece = file_size;
		mapped = mmap(range + at, piece, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, descriptor, 0);
		if (mapped == MAP_FAILED)
			stop("map");
	}

	return range;
}

/* The Adler-32 of the content repeated once per block (RFC 1950, 2.2). */
static uint32_t
expected_adler(
	const unsigned char *content)
{
	uint32_t low;
	uint32_t high;
	unsigned long block;
	size_t at;
	size_t stop_at;

	low = 1;
	high = 0;
	for (block = 0; block < BLOCKS; block++) {
		/* The sums are reduced often enough to stay within 32 bits. */
		for (at = 0; at < CONTENT; at = stop_at) {
			stop_at = at + 5000;
			if (stop_at > CONTENT)
				stop_at = CONTENT;
			for (; at < stop_at; at++) {
				low += content[at];
				high += low;
			}
			low %= 65521u;
			high %= 65521u;
		}
	}

	return (high << 16) | low;
}

#else

int
main(void)
{
	/* A uLong of 32 bits cannot hold such lengths. */
	printf("inflate-huge: not applicable (uLong is 32 bits)\n");
	return 0;
}

#endif
