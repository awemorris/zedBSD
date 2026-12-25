/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Times a libz through its public calls alone, so that the same program can be
 * linked against another one.
 *
 * Usage: bench file...
 *
 * Each file (up to 32 MiB of it) is one input.  The input compressed at level
 * 6 is timed twice through inflation: one uncompress() call, and inflate()
 * with 4 KiB of room at a time.  The input itself is timed through
 * compress2() at levels 1, 6 and 9.  Every time is the median of 7 runs, in MB
 * (1e6 bytes) of uncompressed data per second; the compressed sizes are
 * printed too.  The last lines are the totals over all the files: all the
 * bytes over the sum of the median times.
 *
 * Build, from the directory holding the build tree (the header as
 * zlib/zlib.h under -I):
 *   cc -std=c99 -O2 -Ibuild/include tests/bench.c <the libz sources or
 *   library> -o build/bench
 * Run on one core of a quiet machine, for example with taskset.
 */

#define _POSIX_C_SOURCE 200112L

#include <zlib/zlib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The runs of each measurement, and the most of a file that is read. */
#define RUNS		7
#define INPUT_MAX	(32u * 1024 * 1024)

/* The room of the second way of inflation. */
#define SMALL_ROOM	4096u

/* The measurements made for every file. */
enum measure {
	MEASURE_UNCOMPRESS,
	MEASURE_STREAM,
	MEASURE_DEFLATE_1,
	MEASURE_DEFLATE_6,
	MEASURE_DEFLATE_9,
	MEASURES
};

/* The names printed for them. */
static const char *const measure_names[MEASURES] = {
	"inflate one call", "inflate 4 KiB", "deflate level 1", "deflate level 6", "deflate level 9"
};

static double seconds(void);
static int compare_times(const void *first, const void *second);
static double median(double *times);
static void stop(const char *what);
static double time_uncompress(const unsigned char *packed, size_t packed_length, unsigned char *out, size_t length);
static double time_stream(const unsigned char *packed, size_t packed_length, unsigned char *out, size_t length);
static double time_compress(const unsigned char *data, size_t length, unsigned char *packed, uLong bound, int level, uLongf *packed_length);

int
main(
	int argc,
	char **argv)
{
	double total_time[MEASURES];
	double total_bytes;
	double elapsed;
	unsigned char *data;
	unsigned char *packed;
	unsigned char *out;
	FILE *file;
	size_t length;
	uLongf packed_length;
	uLongf level_length;
	uLong bound;
	int index;
	int measure;
	int result;
	static const int levels[3] = { 1, 6, 9 };

	/* Needs at least one file. */
	if (argc < 2)
		stop("usage: bench file...");

	/* Clears the totals and takes the room for the inputs. */
	for (measure = 0; measure < MEASURES; measure++)
		total_time[measure] = 0.0;
	total_bytes = 0.0;
	data = malloc(INPUT_MAX);
	if (data == NULL)
		stop("memory");

	/* File after file. */
	for (index = 1; index < argc; index++) {
		/* Reads the file; an empty one is passed over. */
		file = fopen(argv[index], "rb");
		if (file == NULL)
			stop(argv[index]);
		length = fread(data, 1, INPUT_MAX, file);
		fclose(file);
		if (length == 0)
			continue;

		/* The room for the stream and for the data back. */
		bound = compressBound(length);
		packed = malloc(bound);
		out = malloc(length);
		if (packed == NULL || out == NULL)
			stop("memory");
		total_bytes += (double)length;

		/* Compression at the three levels. */
		for (measure = 0; measure < 3; measure++) {
			elapsed = time_compress(data, length, packed, bound, levels[measure], &level_length);
			total_time[MEASURE_DEFLATE_1 + measure] += elapsed;
			printf("%s: %s: %.1f MB/s, %lu bytes\n", argv[index], measure_names[MEASURE_DEFLATE_1 + measure], (double)length / elapsed / 1e6, (unsigned long)level_length);
		}

		/* Inflation of the level 6 stream both ways. */
		packed_length = bound;
		result = compress2(packed, &packed_length, data, length, 6);
		if (result != Z_OK)
			stop("compress2");

		/* One call, checked against the input. */
		elapsed = time_uncompress(packed, packed_length, out, length);
		result = memcmp(out, data, length);
		if (result != 0)
			stop("uncompress gave other data");
		total_time[MEASURE_UNCOMPRESS] += elapsed;
		printf("%s: %s: %.1f MB/s\n", argv[index], measure_names[MEASURE_UNCOMPRESS], (double)length / elapsed / 1e6);

		/* Small pieces of room, into a cleared buffer. */
		memset(out, 0, length);
		elapsed = time_stream(packed, packed_length, out, length);
		result = memcmp(out, data, length);
		if (result != 0)
			stop("inflate gave other data");
		total_time[MEASURE_STREAM] += elapsed;
		printf("%s: %s: %.1f MB/s\n", argv[index], measure_names[MEASURE_STREAM], (double)length / elapsed / 1e6);
		free(packed);
		free(out);
	}

	/* The totals. */
	for (measure = 0; measure < MEASURES; measure++)
		printf("total: %s: %.1f MB/s\n", measure_names[measure], total_bytes / total_time[measure] / 1e6);
	free(data);

	/* Succeeded: every measurement is printed. */
	return 0;
}

/* The monotonic clock in seconds. */
static double
seconds(void)
{
	struct timespec now;

	/* Reads the clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

/* Orders two times for qsort(). */
static int
compare_times(
	const void *first,
	const void *second)
{
	double left;
	double right;

	/* Compares the two values. */
	left = *(const double *)first;
	right = *(const double *)second;
	if (left < right)
		return -1;
	if (left > right)
		return 1;

	return 0;
}

/* The middle of the runs. */
static double
median(
	double *times)
{
	/* Sorts the runs. */
	qsort(times, RUNS, sizeof(times[0]), compare_times);

	return times[RUNS / 2];
}

/* Stops with a message. */
static void
stop(
	const char *what)
{
	/* Says why and leaves. */
	fprintf(stderr, "bench: %s\n", what);
	exit(2);
}

/* The median time of one uncompress() call over the whole stream. */
static double
time_uncompress(
	const unsigned char *packed,
	size_t packed_length,
	unsigned char *out,
	size_t length)
{
	double times[RUNS];
	double start;
	uLongf got;
	int run;
	int result;

	/* Times each run of the call. */
	for (run = 0; run < RUNS; run++) {
		got = length;
		start = seconds();
		result = uncompress(out, &got, packed, packed_length);
		times[run] = seconds() - start;
		if (result != Z_OK || got != length)
			stop("uncompress");
	}

	return median(times);
}

/* The median time of inflate() with 4 KiB of room at a time. */
static double
time_stream(
	const unsigned char *packed,
	size_t packed_length,
	unsigned char *out,
	size_t length)
{
	double times[RUNS];
	double start;
	z_stream stream;
	size_t room;
	int run;
	int result;

	/* Times each run, from the stream's start to its end. */
	for (run = 0; run < RUNS; run++) {
		memset(&stream, 0, sizeof(stream));
		start = seconds();
		result = inflateInit(&stream);
		if (result != Z_OK)
			stop("inflateInit");
		stream.next_in = packed;
		stream.avail_in = (uInt)packed_length;
		/* Takes the output a small piece at a time. */
		do {
			room = length - stream.total_out;
			if (room > SMALL_ROOM)
				room = SMALL_ROOM;
			stream.next_out = out + stream.total_out;
			stream.avail_out = (uInt)room;
			result = inflate(&stream, Z_NO_FLUSH);
		} while (result == Z_OK);
		if (result != Z_STREAM_END)
			stop("inflate");
		inflateEnd(&stream);
		times[run] = seconds() - start;
	}

	return median(times);
}

/* The median time of compress2() at a level. */
static double
time_compress(
	const unsigned char *data,
	size_t length,
	unsigned char *packed,
	uLong bound,
	int level,
	uLongf *packed_length)
{
	double times[RUNS];
	double start;
	int run;
	int result;

	/* Times each run of the call. */
	for (run = 0; run < RUNS; run++) {
		*packed_length = bound;
		start = seconds();
		result = compress2(packed, packed_length, data, length, level);
		times[run] = seconds() - start;
		if (result != Z_OK)
			stop("compress2");
	}

	return median(times);
}
