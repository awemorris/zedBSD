/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for libbrotli-compat's decoder (userland/desktop/libbrotli-compat).
 *
 *	libbrotli-compat-host-test                   the streams written out here by hand: what they decode to, every
 *	                                              cut of them, a buffer one byte short, and the calls of
 *	                                              <compat/brotli/decode.h>
 *	libbrotli-compat-host-test --file IN OUT SIZE decodes the stream in the file IN into a buffer of SIZE bytes and
 *	                                              writes the result to the file OUT
 *	libbrotli-compat-host-test --fuzz IN SIZE STEP
 *	                                              decodes the stream in IN cut at every STEP-th length, and with
 *	                                              1 to 4 bits flipped (seeds 1 to 2000); each must end in 0 or
 *	                                              EINVAL
 *	libbrotli-compat-host-test --time IN SIZE     times the decoding of the stream in IN
 *
 * The expected output of the hand-written streams is worked out from the
 * format (RFC 7932), not from the decoder.  The last line printed is
 * "libbrotli-compat-host-test: PASS" or FAIL.
 */

#include <compat/brotli/decode.h>

#include "brotli.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How many checks ran and how many of them failed. */
static int checks;
static int failures;

/*
 * A stream written out by hand and what it decodes to.
 *
 * The streams are, in order: the empty stream with a 16-bit window, the empty
 * stream with a 22-bit window, an empty stream with 3 bytes of metadata in it,
 * "hello" in an uncompressed meta-block, "hello hello hello world" in three
 * compressed forms, and "the time of the people", which takes words of the
 * static dictionary.
 */
struct vector {
	const char *name;
	const unsigned char *stream;
	size_t stream_length;
	const char *text;
};

static const unsigned char stream_empty16[] = { 0x06 };
static const unsigned char stream_empty22[] = { 0x3b };
static const unsigned char stream_metadata[] = { 0x2c, 0x01, 0x61, 0x62, 0x63, 0x03 };
static const unsigned char stream_uncompressed[] = { 0x40, 0x00, 0x10, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x03 };
static const unsigned char stream_hello_a[] = {
	0x0b, 0x0b, 0x80, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x20, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x20, 0x68,
	0x65, 0x6c, 0x6c, 0x6f, 0x20, 0x77, 0x6f, 0x72, 0x6c, 0x64, 0x03
};
static const unsigned char stream_hello_b[] = {
	0x1b, 0x16, 0x00, 0x00, 0x24, 0x40, 0x6a, 0x90, 0x64, 0xf2, 0xa8, 0x3c, 0x4f, 0x47, 0x01
};
static const unsigned char stream_hello_c[] = {
	0x1b, 0x16, 0x00, 0xf8, 0x8d, 0x94, 0x6e, 0xde, 0x44, 0x55, 0x86, 0x96, 0x6c, 0x20, 0x6f, 0x35,
	0x48, 0x3c, 0x75, 0x40, 0x09, 0x89, 0x23
};
static const unsigned char stream_words[] = {
	0x1b, 0x15, 0x00, 0xf8, 0x25, 0x00, 0x8a, 0x10, 0x60, 0x2a, 0x0c, 0x7c, 0x1e, 0x0a
};

static const struct vector vectors[] = {
	{ "empty, 16-bit window", stream_empty16, sizeof(stream_empty16), "" },
	{ "empty, 22-bit window", stream_empty22, sizeof(stream_empty22), "" },
	{ "metadata", stream_metadata, sizeof(stream_metadata), "" },
	{ "uncompressed", stream_uncompressed, sizeof(stream_uncompressed), "hello" },
	{ "hello a", stream_hello_a, sizeof(stream_hello_a), "hello hello hello world" },
	{ "hello b", stream_hello_b, sizeof(stream_hello_b), "hello hello hello world" },
	{ "hello c", stream_hello_c, sizeof(stream_hello_c), "hello hello hello world" },
	{ "words", stream_words, sizeof(stream_words), "the time of the people" }
};

static void check(int ok, const char *what, const char *detail);
static int test_vectors(void);
static int test_api(void);
static int read_file(const char *path, unsigned char **data, size_t *length);
static int run_file(const char *input, const char *output, size_t size);
static int run_fuzz(const char *input, size_t size, size_t step);
static int run_time(const char *input, size_t size);

/*
 * Runs the tests the command line asks for.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The decoding of a file, for a comparison with another decoder. */
	if (argc == 5 && strcmp(argv[1], "--file") == 0)
		return run_file(argv[2], argv[3], (size_t)strtoul(argv[4], NULL, 10));

	/* The cut and flipped streams of a file. */
	if (argc == 5 && strcmp(argv[1], "--fuzz") == 0) {
		status = run_fuzz(argv[2], (size_t)strtoul(argv[3], NULL, 10), (size_t)strtoul(argv[4], NULL, 10));
		printf("libbrotli-compat-host-test: %s\n", status == 0 ? "PASS" : "FAIL");
		return status;
	}

	/* The speed of the decoding of a file. */
	if (argc == 4 && strcmp(argv[1], "--time") == 0)
		return run_time(argv[2], (size_t)strtoul(argv[3], NULL, 10));

	/* The streams written out by hand. */
	test_vectors();
	test_api();
	printf("%d checks, %d failed\n", checks, failures);
	printf("libbrotli-compat-host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
	if (failures != 0)
		return 1;
	return 0;
}

/*
 * Counts one check, and says so when it failed.
 */
static void
check(
	int ok,
	const char *what,
	const char *detail)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL %s: %s\n", what, detail);
	}
}

/*
 * Decodes each stream written out by hand and checks the result, every cut of
 * it, a buffer one byte short, and the bytes behind the stream.
 */
static int
test_vectors(void)
{
	unsigned char out[64];
	unsigned char padded[64];
	size_t length;
	size_t used;
	size_t cut;
	size_t i;
	size_t text_length;
	int error;

	for (i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
		text_length = strlen(vectors[i].text);

		/* The stream decodes to the text and takes all of its bytes. */
		memset(out, 0xaa, sizeof(out));
		error = brotli_decode(vectors[i].stream, vectors[i].stream_length, out, sizeof(out), &length, &used);
		check(error == 0, vectors[i].name, "returns 0");
		check(length == text_length, vectors[i].name, "output length");
		check(memcmp(out, vectors[i].text, text_length) == 0, vectors[i].name, "output bytes");
		check(used == vectors[i].stream_length, vectors[i].name, "input used");

		/* Bytes behind the stream are left alone. */
		memcpy(padded, vectors[i].stream, vectors[i].stream_length);
		padded[vectors[i].stream_length] = 0x55;
		error = brotli_decode(padded, vectors[i].stream_length + 1U, out, sizeof(out), &length, &used);
		check(error == 0, vectors[i].name, "returns 0 with bytes behind");
		check(used == vectors[i].stream_length, vectors[i].name, "input used with bytes behind");

		/* No cut of the stream is a stream. */
		for (cut = 0; cut < vectors[i].stream_length; cut++) {
			error = brotli_decode(vectors[i].stream, cut, out, sizeof(out), &length, &used);
			check(error != 0, vectors[i].name, "a cut stream is refused");
		}

		/* A buffer one byte short is refused. */
		if (text_length > 0) {
			error = brotli_decode(vectors[i].stream, vectors[i].stream_length, out, text_length - 1U, &length, &used);
			check(error == EINVAL, vectors[i].name, "a buffer one byte short is refused");
		}
	}

	/* A stream whose last byte has bits that are not zero (0x0e: the window, then a last empty meta-block, then a 1). */
	{
		static const unsigned char dirty[] = { 0x0e };

		error = brotli_decode(dirty, sizeof(dirty), out, sizeof(out), &length, &used);
		check(error == EINVAL, "dirty padding", "refused");
	}

	/* Succeeded: the streams are checked. */
	return 0;
}

/*
 * Checks the calls of <compat/brotli/decode.h>.
 */
static int
test_api(void)
{
	unsigned char out[64];
	size_t size;
	BrotliDecoderResult result;

	/* A stream decodes and the size says how much. */
	size = sizeof(out);
	result = BrotliDecoderDecompress(sizeof(stream_hello_a), stream_hello_a, &size, out);
	check(result == BROTLI_DECODER_RESULT_SUCCESS, "api", "success");
	check(size == 23U, "api", "decoded size");
	check(memcmp(out, "hello hello hello world", 23U) == 0, "api", "decoded bytes");

	/* A stream that is cut is an error. */
	size = sizeof(out);
	result = BrotliDecoderDecompress(sizeof(stream_hello_a) - 1U, stream_hello_a, &size, out);
	check(result == BROTLI_DECODER_RESULT_ERROR, "api", "cut stream is an error");

	/* A buffer too small is an error. */
	size = 5;
	result = BrotliDecoderDecompress(sizeof(stream_hello_a), stream_hello_a, &size, out);
	check(result == BROTLI_DECODER_RESULT_ERROR, "api", "small buffer is an error");

	/* The version has a major number. */
	check((BrotliDecoderVersion() >> 24) >= 1U, "api", "version");

	/* Succeeded: the calls are checked. */
	return 0;
}

/*
 * Reads a whole file into memory.  Returns 0, or 1 when it cannot be read.
 */
static int
read_file(
	const char *path,
	unsigned char **data,
	size_t *length)
{
	FILE *file;
	long size;

	file = fopen(path, "rb");
	if (file == NULL)
		return 1;
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);
	*data = malloc((size_t)size + 1U);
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

/*
 * Decodes a file and writes the result.  The exit status is 0 only when the
 * decoding returned 0.
 */
static int
run_file(
	const char *input,
	const char *output,
	size_t size)
{
	unsigned char *data;
	unsigned char *out;
	size_t length;
	size_t written;
	size_t used;
	FILE *file;
	int error;

	if (read_file(input, &data, &length) != 0)
		return 2;
	out = malloc(size + 1U);
	if (out == NULL)
		return 2;
	error = brotli_decode(data, length, out, size, &written, &used);
	if (error != 0) {
		printf("decode returned %d\n", error);
		return 1;
	}
	file = fopen(output, "wb");
	if (file == NULL)
		return 2;
	fwrite(out, 1, written, file);
	fclose(file);
	free(out);
	free(data);

	/* Succeeded: the result is in the output file. */
	return 0;
}

/*
 * Decodes a stream cut at many lengths and with bits flipped.  Every result
 * must be 0 or EINVAL; a sanitizer reports anything else that goes wrong.
 */
static int
run_fuzz(
	const char *input,
	size_t size,
	size_t step)
{
	unsigned char *data;
	unsigned char *copy;
	unsigned char *out;
	size_t length;
	size_t written;
	size_t used;
	size_t cut;
	size_t flips;
	size_t pick;
	unsigned seed;
	unsigned state;
	unsigned count;
	long runs;
	long bad;
	int error;

	if (read_file(input, &data, &length) != 0)
		return 2;
	copy = malloc(length + 1U);
	out = malloc(size + 64U);
	if (copy == NULL || out == NULL)
		return 2;
	runs = 0;
	bad = 0;

	/* Cuts the stream at every STEP-th length. */
	for (cut = 0; cut < length; cut += step) {
		error = brotli_decode(data, cut, out, size + 64U, &written, &used);
		runs++;
		if (error != 0 && error != EINVAL) {
			bad++;
			printf("cut %zu returned %d\n", cut, error);
		}
	}

	/* Flips 1 to 4 bits at places a generator picks, for seeds 1 to 2000. */
	for (seed = 1; seed <= 2000U; seed++) {
		memcpy(copy, data, length);
		state = seed * 2654435761U + 12345U;
		count = 1U + (seed % 4U);
		for (flips = 0; flips < count; flips++) {
			state = state * 1103515245U + 12345U;
			pick = (size_t)(state >> 8) % (length * 8U);
			copy[pick / 8U] = (unsigned char)(copy[pick / 8U] ^ (1U << (pick % 8U)));
		}
		error = brotli_decode(copy, length, out, size + 64U, &written, &used);
		runs++;
		if (error != 0 && error != EINVAL) {
			bad++;
			printf("seed %u returned %d\n", seed, error);
		}
	}
	printf("fuzz: %ld runs, %ld unexpected\n", runs, bad);
	free(copy);
	free(out);
	free(data);

	/* Reports whether every run ended in 0 or EINVAL. */
	if (bad != 0)
		return 1;

	/* Succeeded: no run ended any other way. */
	return 0;
}

/*
 * Times the decoding of a file (for the record; it decides nothing).
 */
static int
run_time(
	const char *input,
	size_t size)
{
	unsigned char *data;
	unsigned char *out;
	size_t length;
	size_t written;
	size_t used;
	clock_t start;
	clock_t end;
	int error;

	if (read_file(input, &data, &length) != 0)
		return 2;
	out = malloc(size + 1U);
	if (out == NULL)
		return 2;
	start = clock();
	error = brotli_decode(data, length, out, size, &written, &used);
	end = clock();
	printf("decoded %zu bytes from %zu in %.1f ms (returned %d)\n", written, length,
	       (double)(end - start) * 1000.0 / (double)CLOCKS_PER_SEC, error);
	free(out);
	free(data);
	if (error != 0)
		return 1;
	return 0;
}
