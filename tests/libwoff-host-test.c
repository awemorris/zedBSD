/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test program for libwoff's WOFF 2.0 reader (userland/desktop/libwoff).
 * The expected values are worked out by tests/libwoff-host-test.sh (with
 * fontTools), not by this program.
 *
 *	libwoff-host-test --decode IN OUT [FACE]
 *		decodes the file IN, writes the sfnt to OUT when it was made, and
 *		prints "result N" where N is the value woff2_decode returned
 *	libwoff-host-test --fuzz IN STEP SEEDS
 *		decodes the file IN cut at every STEP-th length (with the length in
 *		its header made to match, and without), and with 1 to 4 bits flipped
 *		(seeds 1 to SEEDS); each must end in 0, EINVAL or ENOTSUP
 *	libwoff-host-test --many FILE...
 *		decodes every FILE; each must end in 0, EINVAL or ENOTSUP
 *	libwoff-host-test --time IN
 *		times the decoding of the file IN
 *
 * The last line printed by --fuzz and --many is "libwoff-host-test: PASS" or
 * FAIL.
 */

#include <woff/woff2.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most bytes the decoder is allowed to take for the decompressed data and for the sfnt. */
#define TEST_LIMIT	(64U * 1024U * 1024U)

static int read_file(const char *path, unsigned char **data, size_t *length);
static int run_decode(const char *input, const char *output, unsigned face);
static int run_fuzz(const char *input, size_t step, unsigned seeds);
static int run_many(int count, char **paths);
static int run_time(const char *input);
static int acceptable(int error);
static void patch_length(unsigned char *bytes, size_t length);

/* Runs the mode the arguments name. */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Decodes one file. */
	if (argc >= 4 && strcmp(argv[1], "--decode") == 0) {
		status = run_decode(argv[2], argv[3], argc >= 5 ? (unsigned)atoi(argv[4]) : 0U);
		return status;
	}

	/* Decodes a file cut and damaged in many ways. */
	if (argc == 5 && strcmp(argv[1], "--fuzz") == 0) {
		status = run_fuzz(argv[2], (size_t)atol(argv[3]), (unsigned)atoi(argv[4]));
		return status;
	}

	/* Decodes many files. */
	if (argc >= 3 && strcmp(argv[1], "--many") == 0) {
		status = run_many(argc - 2, argv + 2);
		return status;
	}

	/* Times a decoding. */
	if (argc == 3 && strcmp(argv[1], "--time") == 0) {
		status = run_time(argv[2]);
		return status;
	}

	/* The arguments are not one of the modes. */
	fprintf(stderr, "usage: libwoff-host-test --decode IN OUT [FACE] | --fuzz IN STEP SEEDS | --many FILE... | --time IN\n");
	return 2;
}

/* Reads a whole file into memory. */
static int
read_file(
	const char *path,
	unsigned char **data,
	size_t *length)
{
	FILE *file;
	long size;

	/* Opens the file and finds how long it is. */
	file = fopen(path, "rb");
	if (file == NULL)
		return 1;
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);

	/* Reads it. */
	*data = (unsigned char *)malloc((size_t)size + 1U);
	if (*data == NULL) {
		fclose(file);
		return 1;
	}
	if (fread(*data, 1, (size_t)size, file) != (size_t)size) {
		fclose(file);
		return 1;
	}
	fclose(file);
	*length = (size_t)size;

	/* Succeeded: the file is in memory. */
	return 0;
}

/* Tells whether a result is one the decoder may give for a damaged or unsupported file. */
static int
acceptable(
	int error)
{
	/* The results of a file that was read, one that is damaged and one that is not supported. */
	if (error == 0)
		return 1;
	if (error == EINVAL)
		return 1;
	if (error == ENOTSUP)
		return 1;

	/* Any other result is a failure of the decoder. */
	return 0;
}

/* Writes the length of the file into its header, where the decoder checks it. */
static void
patch_length(
	unsigned char *bytes,
	size_t length)
{
	/* The length is the 32-bit number at offset 8. */
	bytes[8] = (unsigned char)((length >> 24) & 0xFFU);
	bytes[9] = (unsigned char)((length >> 16) & 0xFFU);
	bytes[10] = (unsigned char)((length >> 8) & 0xFFU);
	bytes[11] = (unsigned char)(length & 0xFFU);
}

/* Decodes a file and writes the result. */
static int
run_decode(
	const char *input,
	const char *output,
	unsigned face)
{
	unsigned char *data;
	unsigned char *sfnt;
	size_t length;
	size_t sfnt_length;
	FILE *file;
	int error;

	/* Reads the file. */
	if (read_file(input, &data, &length) != 0)
		return 2;

	/* Decodes it. */
	error = woff2_decode(data, length, face, TEST_LIMIT, &sfnt, &sfnt_length);
	printf("result %d\n", error);

	/* Writes the sfnt, which must be followed by a zero byte. */
	if (error == 0) {
		if (sfnt[sfnt_length] != 0) {
			printf("no zero byte after the sfnt\n");
			return 1;
		}
		file = fopen(output, "wb");
		if (file == NULL)
			return 2;
		fwrite(sfnt, 1, sfnt_length, file);
		fclose(file);
		free(sfnt);
	} else if (sfnt != NULL) {
		printf("memory returned with an error\n");
		return 1;
	}
	free(data);

	/* Succeeded: the result is printed. */
	return 0;
}

/*
 * Decodes a file cut at many lengths and with bits flipped.  Every result must be
 * 0, EINVAL or ENOTSUP; a sanitizer reports anything else that goes wrong.
 */
static int
run_fuzz(
	const char *input,
	size_t step,
	unsigned seeds)
{
	unsigned char *data;
	unsigned char *copy;
	unsigned char *sfnt;
	size_t length;
	size_t sfnt_length;
	size_t cut;
	size_t flips;
	size_t pick;
	unsigned seed;
	unsigned state;
	unsigned count;
	long runs;
	long bad;
	int error;

	/* Reads the file and makes the copy that is damaged. */
	if (read_file(input, &data, &length) != 0)
		return 2;
	copy = (unsigned char *)malloc(length + 1U);
	if (copy == NULL)
		return 2;
	runs = 0;
	bad = 0;

	/* Cuts the file at every STEP-th length, with the length in the header made to match and without. */
	for (cut = 0;
	     cut < length;
	     cut += step) {
		memcpy(copy, data, cut);
		error = woff2_decode(copy, cut, 0U, TEST_LIMIT, &sfnt, &sfnt_length);
		runs++;
		if (!acceptable(error)) {
			bad++;
			printf("cut %zu returned %d\n", cut, error);
		}
		free(sfnt);
		if (cut >= 12U) {
			patch_length(copy, cut);
			error = woff2_decode(copy, cut, 0U, TEST_LIMIT, &sfnt, &sfnt_length);
			runs++;
			if (!acceptable(error)) {
				bad++;
				printf("patched cut %zu returned %d\n", cut, error);
			}
			free(sfnt);
		}
	}

	/* Flips 1 to 4 bits at places a generator picks, for each seed; the header's length is kept. */
	for (seed = 1;
	     seed <= seeds;
	     seed++) {
		memcpy(copy, data, length);
		state = seed * 2654435761U + 12345U;
		count = 1U + (seed % 4U);
		for (flips = 0;
		     flips < count;
		     flips++) {
			state = state * 1103515245U + 12345U;
			pick = (size_t)(state >> 8) % (length * 8U);
			copy[pick / 8U] = (unsigned char)(copy[pick / 8U] ^ (1U << (pick % 8U)));
		}
		if (length >= 12U)
			patch_length(copy, length);
		error = woff2_decode(copy, length, 0U, TEST_LIMIT, &sfnt, &sfnt_length);
		runs++;
		if (!acceptable(error)) {
			bad++;
			printf("seed %u returned %d\n", seed, error);
		}
		free(sfnt);
	}
	printf("fuzz: %ld runs, %ld unexpected\n", runs, bad);
	free(copy);
	free(data);

	/* Reports whether every run ended well. */
	if (bad != 0) {
		printf("libwoff-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: no run ended any other way. */
	printf("libwoff-host-test: PASS\n");
	return 0;
}

/* Decodes every file named; each must end in 0, EINVAL or ENOTSUP. */
static int
run_many(
	int count,
	char **paths)
{
	unsigned char *data;
	unsigned char *sfnt;
	size_t length;
	size_t sfnt_length;
	long bad;
	long made;
	long refused;
	int index;
	int error;

	/* Decodes each file. */
	bad = 0;
	made = 0;
	refused = 0;
	for (index = 0;
	     index < count;
	     index++) {
		if (read_file(paths[index], &data, &length) != 0) {
			bad++;
			continue;
		}
		error = woff2_decode(data, length, 0U, TEST_LIMIT, &sfnt, &sfnt_length);
		if (!acceptable(error)) {
			bad++;
			printf("%s returned %d\n", paths[index], error);
		}
		if (error == 0)
			made++;
		else
			refused++;
		free(sfnt);
		free(data);
	}
	printf("many: %d files, %ld decoded, %ld refused, %ld unexpected\n", count, made, refused, bad);

	/* Reports whether every file ended well. */
	if (bad != 0) {
		printf("libwoff-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: no file ended any other way. */
	printf("libwoff-host-test: PASS\n");
	return 0;
}

/* Times the decoding of a file (for the record; it decides nothing). */
static int
run_time(
	const char *input)
{
	unsigned char *data;
	unsigned char *sfnt;
	size_t length;
	size_t sfnt_length;
	clock_t start;
	clock_t end;
	int error;

	/* Reads the file. */
	if (read_file(input, &data, &length) != 0)
		return 2;

	/* Decodes it once, timed. */
	start = clock();
	error = woff2_decode(data, length, 0U, TEST_LIMIT, &sfnt, &sfnt_length);
	end = clock();
	if (error != 0) {
		printf("returned %d\n", error);
		return 1;
	}
	printf("decoded %zu bytes of sfnt from %zu in %.1f ms\n", sfnt_length, length,
	       (double)(end - start) * 1000.0 / (double)CLOCKS_PER_SEC);
	free(sfnt);
	free(data);

	/* Succeeded: the time is printed. */
	return 0;
}
