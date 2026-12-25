/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * compress2() with lengths beyond 32 bits: an input of more than 4 GiB (pages
 * of zeros the system shares, so little memory is used) and a room given as
 * more than 4 GiB.  The large stream is read back with uncompress() into one
 * file mapped over and over.
 *
 * Usage: deflate-huge directory
 */

#define _DEFAULT_SOURCE

#include <zlib/zlib.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if ULONG_MAX > 0xffffffffUL

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

/* The input, the room for its compressed form and the size of the output file. */
#define INPUT_LENGTH	((1ul << 32) + 5ul)
#define PACKED_ROOM	(64ul * 1024 * 1024)
#define OUTPUT_FILE	(16ul * 1024 * 1024)

/* The checks made and failed; the program has one thread. */
static unsigned long checks;
static unsigned long failures;

static void check(int good, const char *what);
static void stop(const char *what);
static unsigned char *map_output(const char *directory, size_t length);

int
main(
	int argc,
	char **argv)
{
	unsigned char *input;
	unsigned char *packed;
	unsigned char *output;
	unsigned char small[100];
	uLongf packed_length;
	uLongf length;
	int result;

	/* Needs the directory of the output file. */
	if (argc != 2) {
		fprintf(stderr, "usage: deflate-huge directory\n");
		return 2;
	}

	/* A room beyond 32 bits, of which only a little is used. */
	length = (1ul << 32) + 10ul;
	result = compress2(small, &length, (const Bytef *)"hello", 5, 6);
	check(result == Z_OK && length > 8 && length < sizeof(small), "compress2 with a room of 2^32 + 10");
	length = (1ul << 32) + 10ul;
	result = compress(small, &length, (const Bytef *)"hello", 5);
	check(result == Z_OK, "compress with a room of 2^32 + 10");

	/* An input beyond 32 bits, never written, so it reads as zeros. */
	input = mmap(NULL, INPUT_LENGTH, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (input == MAP_FAILED)
		stop("input");
	packed = malloc(PACKED_ROOM);
	if (packed == NULL)
		stop("memory");
	packed_length = PACKED_ROOM;
	result = compress2(packed, &packed_length, input, INPUT_LENGTH, 1);
	check(result == Z_OK, "compress2 of 2^32 + 5 bytes");

	/* All of it is in the stream: the whole length comes back and its checksum agrees. */
	output = map_output(argv[1], INPUT_LENGTH + 4096);
	length = INPUT_LENGTH;
	result = uncompress(output, &length, packed, packed_length);
	check(result == Z_OK && length == INPUT_LENGTH, "uncompress of the whole");

	/* The sizes and the totals. */
	printf("deflate-huge: input %lu, compressed %lu\n", INPUT_LENGTH, (unsigned long)packed_length);

	printf("deflate-huge: %lu checks, %lu failures\n", checks, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: nothing was cut short. */
	return 0;
}

/* Counts a check and prints it when it fails. */
static void
check(
	int good,
	const char *what)
{
	/* A good check only counts. */
	checks++;
	if (good)
		return;

	/* Names the one that failed. */
	failures++;
	printf("FAIL deflate-huge: %s\n", what);
}

/* Stops the test when the setup cannot be made. */
static void
stop(
	const char *what)
{
	/* Says why and leaves. */
	perror(what);
	exit(2);
}

/* Maps one file over and over to cover a length. */
static unsigned char *
map_output(
	const char *directory,
	size_t length)
{
	char path[1024];
	unsigned char *range;
	void *mapped;
	size_t size;
	size_t at;
	size_t piece;
	int descriptor;
	int error;

	/* The file, of the size that is mapped repeatedly. */
	snprintf(path, sizeof(path), "%s/huge-zero-out.bin", directory);
	descriptor = open(path, O_RDWR | O_CREAT, 0600);
	if (descriptor < 0)
		stop(path);
	error = ftruncate(descriptor, (off_t)OUTPUT_FILE);
	if (error != 0)
		stop(path);

	/* Reserves the whole range. */
	size = (length + 4095) / 4096 * 4096;
	range = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (range == MAP_FAILED)
		stop("reserve");
	/* Maps the file into every part of the range. */
	for (at = 0; at < size; at += OUTPUT_FILE) {
		piece = size - at;
		if (piece > OUTPUT_FILE)
			piece = OUTPUT_FILE;
		mapped = mmap(range + at, piece, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, descriptor, 0);
		if (mapped == MAP_FAILED)
			stop("map");
	}

	/* Succeeded: the range covers the length. */
	return range;
}

#else

int
main(void)
{
	/* A uLong of 32 bits cannot hold such lengths. */
	printf("deflate-huge: not applicable (uLong is 32 bits)\n");
	return 0;
}

#endif
