/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks inflate() and uncompress() against streams written from RFC 1950 and
 * RFC 1951: every split of the buffers gives the same result, no byte past
 * the end of a stream is taken, and broken streams are refused at the bit
 * that decides.
 *
 * Usage: inflate-check tests/libz-inflate-messages.txt userland/base/libz/inflate.c [mutants]
 */

#include <zlib/zlib.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libz-bits.h"
#include "libz-inflate-split.h"

/* The messages of libz-inflate-messages.txt, numbered from 1. */
#define MESSAGES	17

/* The output of one run is cut off here. */
#define OUTPUT_LIMIT	(64u * 1024 * 1024)

/* The mutated streams of a run, unless another number is given. */
#define MUTANTS		200000ul

/* The bases the mutants are made from, and the output past which a run is cut. */
#define MUTATION_BASES	24
#define MUTATION_LIMIT	(1024u * 1024)

/* The bytes put after every stream, which no run may take. */
#define JUNK		16

/* The sizes of the pieces of input and output that every stream is split by. */
static const size_t split_sizes[] = { 1, 2, 3, 7, 8, 9, 15, 16, 17, 257, 258, 259, 32768 };

#define SPLIT_SIZES	(sizeof(split_sizes) / sizeof(split_sizes[0]))

/* The expected messages, read from libz-inflate-messages.txt. */
static char messages[MESSAGES][128];

/* The checks made and the ones that failed. */
static unsigned long checks;
static unsigned long failures;

static void check(int good, const char *name, const char *what);
static void read_messages(const char *path);
static void check_literals(const char *path);
static void run_once(int window_bits, const unsigned char *input, size_t length, const struct split_plan *plan, struct split_record *record);
static void big_plan(struct split_plan *plan, size_t length, size_t out_step);
static unsigned char *with_junk(const unsigned char *stream, size_t length, size_t junk, uint32_t seed);
static void check_stream(const char *name, int window_bits, const unsigned char *bytes, size_t length, int result, const char *message, size_t consumed, const unsigned char *out, size_t out_length);
static void check_good(const char *name, struct test_stream *stream);
static void random_lengths(uint64_t *seed, const unsigned char *present, unsigned int count, unsigned char *lengths);
static void random_block(struct test_stream *stream, uint64_t *seed, unsigned int final_block, size_t elements, unsigned int kind);
static void random_stream(struct test_stream *stream, uint64_t seed, size_t target, int wrapped);
static void check_streams(void);
static void check_long_codes(void);
static void check_repeats(void);
static void check_ends(void);
static void check_partial(const char *name, const struct test_stream *stream);
static void check_partials(void);
static void check_room(void);
static void check_after(void);
static void check_reset(void);
static void check_flush(void);
static void check_init(void);
static void check_table_row(const char *name, int window_bits, const char *hex, int number, size_t consumed);
static void check_table(void);
static void refused(const char *name, const struct test_stream *stream, size_t decided_bits, int number);
static void check_composed(void);
static void check_truncated(const char *name, const struct test_stream *stream);
static void check_truncations(void);
static void check_uncompress(void);
static void check_uncompress_case(const char *name, const unsigned char *source, size_t source_length, size_t room, int result, const unsigned char *out, size_t out_length);
static void check_mutants(unsigned long count);

int
main(
	int argc,
	char **argv)
{
	unsigned long mutants;

	if (argc != 3 && argc != 4) {
		fprintf(stderr, "usage: inflate-check messages.txt inflate.c [mutants]\n");
		return 2;
	}
	mutants = MUTANTS;
	if (argc == 4)
		mutants = strtoul(argv[3], NULL, 10);

	/* The expected texts come from the list, and the source must spell them. */
	read_messages(argv[1]);
	check_literals(argv[2]);

	/* The parts of the test in turn. */
	check_streams();
	check_long_codes();
	check_repeats();
	check_ends();
	check_partials();
	check_room();
	check_after();
	check_reset();
	check_flush();
	check_init();
	check_table();
	check_composed();
	check_truncations();
	check_uncompress();
	check_mutants(mutants);

	/* One line at the end. */
	printf("inflate-check: %lu checks, %lu failures\n", checks, failures);
	if (failures != 0)
		return 1;

	return 0;
}

/* Counts a check and prints it when it fails. */
static void
check(
	int good,
	const char *name,
	const char *what)
{
	checks++;
	if (good)
		return;

	/* Only the first failures are printed, so that a broken build stays readable. */
	failures++;
	if (failures <= 40)
		printf("FAIL %s: %s\n", name, what);
}

/* Reads the numbered messages. */
static void
read_messages(
	const char *path)
{
	FILE *file;
	char line[256];
	char *text;
	int number;
	char *got;

	file = fopen(path, "r");
	if (file == NULL)
		test_stop("messages");

	/* Each line is a number, a tab and the message. */
	for (;;) {
		got = fgets(line, sizeof(line), file);
		if (got == NULL)
			break;
		number = atoi(line);
		text = strchr(line, '\t');
		if (text == NULL || number < 1 || number >= MESSAGES)
			continue;
		text++;
		text[strcspn(text, "\n")] = '\0';
		snprintf(messages[number], sizeof(messages[number]), "%s", text);
	}

	fclose(file);
}

/* Checks that the source holds every message as a string, to the letter. */
static void
check_literals(
	const char *path)
{
	FILE *file;
	char *source;
	char quoted[160];
	const char *found;
	long size;
	size_t got;
	int number;

	file = fopen(path, "r");
	if (file == NULL)
		test_stop("source");
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);
	source = malloc((size_t)size + 1);
	if (source == NULL)
		test_stop("memory");
	got = fread(source, 1, (size_t)size, file);
	source[got] = '\0';
	fclose(file);

	/* Every message, quoted. */
	for (number = 1; number < MESSAGES; number++) {
		snprintf(quoted, sizeof(quoted), "\"%s\"", messages[number]);
		found = strstr(source, quoted);
		check(found != NULL && messages[number][0] != '\0', "message text", messages[number]);
	}

	free(source);
}

/* Runs a fresh stream over an input with a plan. */
static void
run_once(
	int window_bits,
	const unsigned char *input,
	size_t length,
	const struct split_plan *plan,
	struct split_record *record)
{
	z_stream stream;
	int error;

	memset(&stream, 0, sizeof(stream));
	error = inflateInit2(&stream, window_bits);
	if (error != Z_OK)
		test_stop("inflateInit2");
	split_run(&stream, input, length, plan, record);
	inflateEnd(&stream);
}

/* A plan that gives all the input at once. */
static void
big_plan(
	struct split_plan *plan,
	size_t length,
	size_t out_step)
{
	plan->in_first = length;
	if (length == 0)
		plan->in_first = 1;
	plan->in_step = plan->in_first;
	plan->out_step = out_step;
	plan->out_limit = OUTPUT_LIMIT;
	plan->flush = Z_NO_FLUSH;
}

/* Copies a stream and puts bytes after it that must not be read. */
static unsigned char *
with_junk(
	const unsigned char *stream,
	size_t length,
	size_t junk,
	uint32_t seed)
{
	unsigned char *bytes;
	uint64_t state;
	size_t at;

	bytes = malloc(length + junk + 1);
	if (bytes == NULL)
		test_stop("memory");
	if (length != 0)
		memcpy(bytes, stream, length);
	state = (uint64_t)seed * 2654435761u + 1;
	for (at = 0; at < junk; at++)
		bytes[length + at] = (unsigned char)test_random(&state);

	return bytes;
}

/*
 * Runs one stream through every split of the sizes and checks each against
 * the expectation and against one call over the whole of it.
 */
static void
check_stream(
	const char *name,
	int window_bits,
	const unsigned char *bytes,
	size_t length,
	int result,
	const char *message,
	size_t consumed,
	const unsigned char *out,
	size_t out_length)
{
	struct split_record base;
	struct split_record record;
	struct split_plan plan;
	unsigned char *input;
	size_t total;
	size_t in_index;
	size_t out_index;
	size_t at;
	uLong adler;
	int same;

	input = with_junk(bytes, length, JUNK, (uint32_t)length);
	total = length + JUNK;

	/* One call with all the input and all the room. */
	big_plan(&plan, total, out_length + 100);
	run_once(window_bits, input, total, &plan, &base);
	check(base.violation == NULL, name, base.violation != NULL ? base.violation : "");
	check(base.result == result, name, "result");
	check(base.total_in == consumed, name, "bytes taken");
	check(base.total_out == out_length && base.out_length == out_length, name, "output length");
	check(out_length == 0 || (base.out_length == out_length && memcmp(base.out, out, out_length) == 0), name, "output");
	check(strcmp(base.message, message) == 0, name, message[0] != '\0' ? message : "message");

	/* The check of a zlib stream is that of its output, and 1 for raw. */
	adler = 1;
	if (window_bits >= 0)
		adler = test_adler(out, out_length);
	check(base.adler == adler, name, "adler");

	/* Every pair of piece sizes gives the same. */
	for (in_index = 0; in_index < SPLIT_SIZES; in_index++) {
		for (out_index = 0; out_index < SPLIT_SIZES; out_index++) {
			plan.in_first = split_sizes[in_index];
			plan.in_step = split_sizes[in_index];
			plan.out_step = split_sizes[out_index];
			run_once(window_bits, input, total, &plan, &record);
			same = split_same(&base, &record);
			check(record.violation == NULL, name, record.violation != NULL ? record.violation : "");
			check(same, name, "split differs");
			split_release(&record);
		}
	}

	/* A small stream also every input size, and every split in two. */
	if (length <= 64) {
		for (at = 1; at <= length + 1; at++) {
			plan.in_first = at;
			plan.in_step = at;
			plan.out_step = 1;
			run_once(window_bits, input, total, &plan, &record);
			same = split_same(&base, &record);
			check(same, name, "input size differs");
			split_release(&record);
			plan.in_step = total;
			plan.out_step = 32768;
			run_once(window_bits, input, total, &plan, &record);
			same = split_same(&base, &record);
			check(same, name, "split in two differs");
			split_release(&record);
		}
	}

	split_release(&base);
	free(input);
}

/* Checks a good stream with its wrapper and without it. */
static void
check_good(
	const char *name,
	struct test_stream *stream)
{
	size_t length;

	length = stream_length(stream);
	check_stream(name, 15, stream->bytes, length, Z_STREAM_END, "", length, stream->out, stream->out_length);
	check_stream(name, -15, stream->bytes + 2, length - 6, Z_STREAM_END, "", length - 6, stream->out, stream->out_length);
}

/*
 * Gives the present symbols of an alphabet the lengths of a complete code with
 * two lengths, in a random order.
 */
static void
random_lengths(
	uint64_t *seed,
	const unsigned char *present,
	unsigned int count,
	unsigned char *lengths)
{
	unsigned int symbols[288];
	unsigned int used;
	unsigned int symbol;
	unsigned int bits;
	unsigned int short_count;
	unsigned int at;
	unsigned int other;
	unsigned int kept;

	/* The symbols that get a code. */
	used = 0;
	for (symbol = 0; symbol < count; symbol++) {
		lengths[symbol] = 0;
		if (present[symbol] != 0) {
			symbols[used] = symbol;
			used++;
		}
	}
	if (used < 2)
		test_stop("alphabet");

	/* In a random order. */
	for (at = used - 1; at > 0; at--) {
		other = test_random(seed) % (at + 1);
		kept = symbols[at];
		symbols[at] = symbols[other];
		symbols[other] = kept;
	}

	/* The shortest length that holds them all, and how many get one less. */
	bits = 1;
	while ((1u << bits) < used)
		bits++;
	short_count = (1u << bits) - used;
	for (at = 0; at < used; at++) {
		if (at < short_count)
			lengths[symbols[at]] = (unsigned char)(bits - 1);
		else
			lengths[symbols[at]] = (unsigned char)bits;
	}
}

/*
 * Writes one random block: kind 0 stored, 1 fixed, 2 described.  Copies reach
 * at most as far as the output made before them.
 */
static void
random_block(
	struct test_stream *stream,
	uint64_t *seed,
	unsigned int final_block,
	size_t elements,
	unsigned int kind)
{
	unsigned char data[3000];
	unsigned char present[288];
	unsigned char literal_lengths[288];
	unsigned char distance_present[30];
	unsigned char distance_lengths[30];
	unsigned int length_codes[29];
	unsigned int distance_codes[30];
	unsigned int length_count;
	unsigned int distance_count;
	unsigned int code;
	unsigned int first;
	unsigned int extra;
	unsigned int length;
	unsigned int distance;
	unsigned int symbol;
	size_t count;
	size_t at;
	unsigned int draw;
	int literal;

	/* A stored block of random bytes. */
	if (kind == 0) {
		count = test_random(seed) % sizeof(data);
		for (at = 0; at < count; at++)
			data[at] = (unsigned char)test_random(seed);
		put_stored(stream, final_block, data, count);
		return;
	}

	/* The alphabets of a described block: some literals and lengths, some distances. */
	length_count = 0;
	distance_count = 0;
	if (kind == 2) {
		memset(present, 0, sizeof(present));
		for (symbol = 0; symbol < 286; symbol++) {
			draw = test_random(seed);
			if (draw % 3 == 0)
				present[symbol] = 1;
		}
		present[256] = 1;
		present['e'] = 1;
		present[260] = 1;
		memset(distance_present, 0, sizeof(distance_present));
		for (symbol = 0; symbol < 30; symbol++) {
			draw = test_random(seed);
			if (draw % 3 == 0)
				distance_present[symbol] = 1;
		}
		distance_present[0] = 1;
		distance_present[4] = 1;
		random_lengths(seed, present, 286, literal_lengths);
		random_lengths(seed, distance_present, 30, distance_lengths);
		put_dynamic(stream, final_block, literal_lengths, 286, distance_lengths, 30);
		for (symbol = 257; symbol < 286; symbol++) {
			if (present[symbol] != 0) {
				length_codes[length_count] = symbol - 257;
				length_count++;
			}
		}
		for (symbol = 0; symbol < 30; symbol++) {
			if (distance_present[symbol] != 0) {
				distance_codes[distance_count] = symbol;
				distance_count++;
			}
		}
	} else {
		put_fixed(stream, final_block);
	}

	/* Literals and copies, the copies only from output already made. */
	for (at = 0; at < elements; at++) {
		/* A literal while there is nothing to copy, and two times in three after. */
		literal = 1;
		if (stream->out_length != 0) {
			draw = test_random(seed);
			if (draw % 3 == 0)
				literal = 0;
		}
		if (literal != 0) {
			symbol = test_random(seed) % 256;
			if (kind == 2) {
				while (stream->literal_lengths[symbol] == 0)
					symbol = (symbol + 1) % 256;
			}
			put_literal(stream, symbol);
			continue;
		}

		/* A length code and its extra value. */
		if (kind == 2)
			code = length_codes[test_random(seed) % length_count];
		else
			code = test_random(seed) % 29;
		length_of_code(code, &first, &extra);
		length = first + test_random(seed) % (1u << extra);
		if (length > 258)
			length = 258;

		/* A distance code that reaches back within the output. */
		if (kind == 2) {
			symbol = distance_codes[test_random(seed) % distance_count];
			distance_of_code(symbol, &first, &extra);
			if (first > stream->out_length) {
				symbol = 0;
				distance_of_code(symbol, &first, &extra);
			}
		} else {
			symbol = test_random(seed) % 30;
			distance_of_code(symbol, &first, &extra);
			while (first > stream->out_length) {
				symbol--;
				distance_of_code(symbol, &first, &extra);
			}
		}
		distance = first + test_random(seed) % (1u << extra);
		if (distance > stream->out_length)
			distance = first;
		if (distance > 32768)
			distance = 32768;

		put_symbol(stream, 257 + code);
		length_of_code(code, &first, &extra);
		put_bits(stream, length - first, extra);
		distance_of_code(symbol, &first, &extra);
		put_distance_code(stream, symbol, distance - first);
		expect_copy(stream, length, distance);
	}

	put_end(stream);
}

/* Writes a whole random stream of at least target bytes of output. */
static void
random_stream(
	struct test_stream *stream,
	uint64_t seed,
	size_t target,
	int wrapped)
{
	uint64_t state;
	unsigned int kind;
	unsigned int final_block;
	size_t elements;

	state = seed * 0x9e3779b97f4a7c15u + 1;
	stream_init(stream);
	if (wrapped)
		put_wrapper(stream, 0x78, 0x9c);

	/* Block after block until the output is large enough; the last is marked. */
	final_block = 0;
	while (final_block == 0) {
		kind = test_random(&state) % 3;
		elements = test_random(&state) % 400 + 1;
		if (stream->out_length >= target)
			final_block = 1;
		random_block(stream, &state, final_block, elements, kind);
	}

	if (wrapped)
		put_trailer(stream);
}

/* The streams that are split: empty, stored, fixed, described, copies and large ones. */
static void
check_streams(void)
{
	struct test_stream stream;
	unsigned char data[65535];
	uint64_t seed;
	unsigned int offset;
	unsigned int at;
	unsigned int distance;
	unsigned int length;
	unsigned int number;
	char name[64];

	seed = 12345;
	for (at = 0; at < sizeof(data); at++)
		data[at] = (unsigned char)test_random(&seed);

	/* The empty stream E1. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_fixed(&stream, 1);
	put_end(&stream);
	put_trailer(&stream);
	check(stream_length(&stream) == 8 && memcmp(stream.bytes, "\x78\x9c\x03\x00\x00\x00\x00\x01", 8) == 0, "empty", "bytes");
	check_good("empty", &stream);
	stream_free(&stream);

	/* Stored blocks of length 0, 1 and 65535, and three in a row. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_stored(&stream, 1, data, 0);
	put_trailer(&stream);
	check_good("stored 0", &stream);
	stream_free(&stream);

	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_stored(&stream, 1, data, 1);
	put_trailer(&stream);
	check_good("stored 1", &stream);
	stream_free(&stream);

	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_stored(&stream, 1, data, 65535);
	put_trailer(&stream);
	check_good("stored 65535", &stream);
	stream_free(&stream);

	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_stored(&stream, 0, data, 5);
	put_stored(&stream, 0, data, 0);
	put_stored(&stream, 1, data + 5, 10);
	put_trailer(&stream);
	check_good("stored three", &stream);
	stream_free(&stream);

	/* A stored block starting at every bit offset within a byte. */
	for (offset = 0; offset < 8; offset++) {
		stream_init(&stream);
		put_wrapper(&stream, 0x78, 0x9c);
		put_fixed(&stream, 0);
		for (at = 0; at < offset; at++)
			put_literal(&stream, 200);
		put_end(&stream);
		put_stored(&stream, 1, data, 40);
		put_trailer(&stream);
		snprintf(name, sizeof(name), "stored at %u", offset);
		check_good(name, &stream);
		stream_free(&stream);
	}

	/* Random mixtures: fixed, described and stored blocks, small and larger. */
	for (number = 0; number < 12; number++) {
		random_stream(&stream, number + 1, 20 + number * number * 30, 1);
		snprintf(name, sizeof(name), "random %u", number);
		check_good(name, &stream);
		stream_free(&stream);
	}

	/* Every distance 1 to 40 with every length 3 to 258. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_fixed(&stream, 1);
	for (at = 0; at < 40; at++)
		put_literal(&stream, data[at]);
	for (distance = 1; distance <= 40; distance++) {
		for (length = 3; length <= 258; length++)
			put_match(&stream, length, distance);
	}
	put_end(&stream);
	put_trailer(&stream);
	check_good("copies", &stream);
	stream_free(&stream);

	/* The largest distance, and both spellings of length 258. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_stored(&stream, 0, data, 32768);
	put_fixed(&stream, 1);
	put_match(&stream, 258, 32768);
	put_symbol(&stream, 284);
	put_bits(&stream, 31, 5);
	put_distance_code(&stream, 0, 0);
	expect_copy(&stream, 258, 1);
	put_match(&stream, 3, 32768);
	put_match(&stream, 258, 32768);
	put_end(&stream);
	put_trailer(&stream);
	check_good("far", &stream);
	stream_free(&stream);

	/* Large streams, which move the area many times. */
	random_stream(&stream, 100, 100 * 1024, 1);
	check_good("large 100 KiB", &stream);
	stream_free(&stream);
	random_stream(&stream, 200, 1024 * 1024, 1);
	check_good("large 1 MiB", &stream);
	stream_free(&stream);
}

/* A described block whose codes reach 15 bits, with elements of 48 bits. */
static void
check_long_codes(void)
{
	struct test_stream stream;
	unsigned char data[32768];
	unsigned char literal_lengths[285];
	unsigned char distance_lengths[30];
	uint64_t seed;
	unsigned int at;
	unsigned int length_extra;
	unsigned int distance_extra;
	unsigned int distance_symbol;

	seed = 777;
	for (at = 0; at < sizeof(data); at++)
		data[at] = (unsigned char)test_random(&seed);

	/* Lengths 1 to 14 and two of 15, a complete code in both alphabets. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	for (at = 0; at < 14; at++)
		literal_lengths[97 + at] = (unsigned char)(at + 1);
	literal_lengths[256] = 15;
	literal_lengths[284] = 15;
	memset(distance_lengths, 0, sizeof(distance_lengths));
	for (at = 0; at < 14; at++)
		distance_lengths[at] = (unsigned char)(at + 1);
	distance_lengths[28] = 15;
	distance_lengths[29] = 15;

	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_stored(&stream, 0, data, sizeof(data));
	put_dynamic(&stream, 1, literal_lengths, 285, distance_lengths, 30);
	for (at = 0; at < 60; at++) {
		put_literal(&stream, 97 + at % 14);
		length_extra = test_random(&seed) % 31;
		distance_symbol = 28 + (at & 1);
		distance_extra = test_random(&seed) % 8192;
		put_symbol(&stream, 284);
		put_bits(&stream, length_extra, 5);
		put_distance_code(&stream, distance_symbol, distance_extra);
		if (distance_symbol == 28)
			expect_copy(&stream, 227 + length_extra, 16385 + distance_extra);
		else
			expect_copy(&stream, 227 + length_extra, 24577 + distance_extra);
	}
	put_end(&stream);
	put_trailer(&stream);
	check_good("long codes", &stream);
	stream_free(&stream);
}

/* Descriptions with repeats that cross from literal/length lengths into distance ones. */
static void
check_repeats(void)
{
	struct test_stream stream;
	unsigned char literal_lengths[270];
	unsigned char distance_lengths[32];
	unsigned int at;

	/* A 16 that covers the last literal/length length and all the distance ones. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	literal_lengths[65] = 2;
	literal_lengths[66] = 2;
	literal_lengths[256] = 2;
	literal_lengths[257] = 2;
	memset(distance_lengths, 0, sizeof(distance_lengths));
	for (at = 0; at < 4; at++)
		distance_lengths[at] = 2;
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_description_head(&stream, 1, 258, 4, test_description_lengths, 19);
	for (at = 0; at < 257; at++)
		put_item(&stream, literal_lengths[at], 0);
	put_item(&stream, 16, 2);
	set_codes(&stream, literal_lengths, 258, distance_lengths, 4);
	put_literal(&stream, 65);
	put_literal(&stream, 66);
	put_match(&stream, 3, 2);
	put_end(&stream);
	put_trailer(&stream);
	check_good("repeat 16 across", &stream);
	stream_free(&stream);

	/* An 18 that covers trailing zeros of the literal/length lengths and leading ones of the distances. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	literal_lengths[65] = 1;
	literal_lengths[256] = 2;
	literal_lengths[257] = 2;
	memset(distance_lengths, 0, sizeof(distance_lengths));
	distance_lengths[6] = 1;
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_description_head(&stream, 1, 270, 7, test_description_lengths, 19);
	for (at = 0; at < 258; at++)
		put_item(&stream, literal_lengths[at], 0);
	put_item(&stream, 18, 18 - 11);
	put_item(&stream, 1, 0);
	set_codes(&stream, literal_lengths, 270, distance_lengths, 7);
	for (at = 0; at < 9; at++)
		put_literal(&stream, 65);
	put_match(&stream, 3, 9);
	put_end(&stream);
	put_trailer(&stream);
	check_good("repeat 18 across", &stream);
	stream_free(&stream);

	/* 32 distance codes, the most that are accepted, with runs that end exactly at the total. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	literal_lengths[65] = 1;
	literal_lengths[256] = 1;
	memset(distance_lengths, 0, sizeof(distance_lengths));
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_description_head(&stream, 1, 257, 32, test_description_lengths, 19);
	for (at = 0; at < 257; at++)
		put_item(&stream, literal_lengths[at], 0);
	put_item(&stream, 18, 32 - 11);
	set_codes(&stream, literal_lengths, 257, distance_lengths, 32);
	put_literal(&stream, 65);
	put_end(&stream);
	put_trailer(&stream);
	check_good("32 distance codes", &stream);
	stream_free(&stream);

	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_description_head(&stream, 1, 257, 3, test_description_lengths, 19);
	for (at = 0; at < 257; at++)
		put_item(&stream, literal_lengths[at], 0);
	put_item(&stream, 17, 0);
	set_codes(&stream, literal_lengths, 257, distance_lengths, 3);
	put_literal(&stream, 65);
	put_end(&stream);
	put_trailer(&stream);
	check_good("17 to the end", &stream);
	stream_free(&stream);

	/* 16 ending exactly at the total: the last three distance lengths repeat a zero. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_description_head(&stream, 1, 257, 4, test_description_lengths, 19);
	for (at = 0; at < 258; at++)
		put_item(&stream, at < 257 ? literal_lengths[at] : 0, 0);
	put_item(&stream, 16, 0);
	set_codes(&stream, literal_lengths, 257, distance_lengths, 4);
	put_literal(&stream, 65);
	put_end(&stream);
	put_trailer(&stream);
	check_good("16 to the end", &stream);
	stream_free(&stream);
}

/* A raw stream's end at each bit of a byte, and streams followed by few or many bytes. */
static void
check_ends(void)
{
	struct test_stream stream;
	struct split_record record;
	struct split_record base;
	struct split_plan plan;
	unsigned char *input;
	unsigned int extra;
	unsigned int at;
	size_t length;
	size_t junk;
	char name[64];

	/* Eight fixed blocks whose end falls on each bit of the last byte. */
	for (extra = 0; extra < 8; extra++) {
		stream_init(&stream);
		put_fixed(&stream, 1);
		for (at = 0; at < extra; at++)
			put_literal(&stream, 150);
		put_end(&stream);
		check((stream.bit_count - 1) % 8 == (10 + 9 * extra - 1) % 8, "raw end", "bit position");
		length = stream_length(&stream);
		snprintf(name, sizeof(name), "raw end %u", extra);
		check_stream(name, -15, stream.bytes, length, Z_STREAM_END, "", length, stream.out, stream.out_length);
		stream_free(&stream);
	}

	/* Fewer than eight bytes after a stream, and more: the same record. */
	random_stream(&stream, 5, 3000, 1);
	length = stream_length(&stream);
	input = with_junk(stream.bytes, length, 24, 9);
	big_plan(&plan, length + 24, stream.out_length + 100);
	run_once(15, input, length + 24, &plan, &base);
	check(base.result == Z_STREAM_END && base.total_in == length, "junk", "end");
	for (junk = 0; junk <= 9; junk++) {
		big_plan(&plan, length + junk, stream.out_length + 100);
		run_once(15, input, length + junk, &plan, &record);
		check(split_same(&base, &record), "junk", "few bytes after differ");
		split_release(&record);
	}
	split_release(&base);
	free(input);
	stream_free(&stream);
}

/*
 * Gives a stream exactly k bytes of room, once with all of its input in one
 * call and once a byte at a time, which never lets the fast reader run.  Both
 * must take the same bytes and give the same output.
 */
static void
check_partial(
	const char *name,
	const struct test_stream *stream)
{
	z_stream whole;
	z_stream bytewise;
	unsigned char *first;
	unsigned char *second;
	size_t length;
	size_t given;
	size_t k;
	size_t stride;
	size_t at;
	uint64_t seed;
	int result;

	length = stream_length(stream);
	first = malloc(stream->out_length + 1);
	second = malloc(stream->out_length + 1);
	if (first == NULL || second == NULL)
		test_stop("memory");
	seed = length + 3;
	stride = stream->out_length / 300 + 1;

	/* Every small room, then random ones over the whole output. */
	for (at = 0; at < 700; at++) {
		k = at;
		if (at >= 400)
			k = test_random(&seed) % (stream->out_length + 1);
		else if (at >= 300)
			k = (at - 300) * stride;
		if (k > stream->out_length)
			continue;

		memset(&whole, 0, sizeof(whole));
		result = inflateInit(&whole);
		whole.next_in = stream->bytes;
		whole.avail_in = (uInt)length;
		whole.next_out = first;
		whole.avail_out = (uInt)k;
		result = inflate(&whole, Z_NO_FLUSH);

		memset(&bytewise, 0, sizeof(bytewise));
		result = inflateInit(&bytewise);
		given = 0;
		bytewise.next_out = second;
		bytewise.avail_out = (uInt)k;
		for (;;) {
			if (bytewise.avail_in == 0 && given < length) {
				bytewise.next_in = stream->bytes + given;
				bytewise.avail_in = 1;
				given++;
			}
			result = inflate(&bytewise, Z_NO_FLUSH);
			if (result != Z_OK)
				break;
		}

		check(whole.total_in == bytewise.total_in, name, "bytes taken after k of room");
		check(whole.total_out == bytewise.total_out && memcmp(first, second, whole.total_out) == 0, name, "output after k of room");
		inflateEnd(&whole);
		inflateEnd(&bytewise);
	}

	free(first);
	free(second);
}

/* The fast reader against the careful one at every stopping place. */
static void
check_partials(void)
{
	struct test_stream stream;
	unsigned int number;
	char name[64];

	for (number = 1; number <= 8; number++) {
		random_stream(&stream, number + 500, number * 500, 1);
		snprintf(name, sizeof(name), "partial %u", number);
		check_partial(name, &stream);
		stream_free(&stream);
	}
}

/* What is done with no room for output at all. */
static void
check_room(void)
{
	struct test_stream stream;
	z_stream state;
	unsigned char *input;
	unsigned char *output;
	size_t length;
	size_t first_end;
	size_t head;
	unsigned int at;
	unsigned int kind;
	unsigned char literal_lengths[257];
	unsigned char distance_lengths[1];
	int result;

	/* Room of exactly the output: the end of block and the trailer need none. */
	random_stream(&stream, 3, 2000, 1);
	length = stream_length(&stream);
	output = malloc(stream.out_length);
	if (output == NULL)
		test_stop("memory");
	memset(&state, 0, sizeof(state));
	result = inflateInit(&state);
	state.next_in = stream.bytes;
	state.avail_in = (uInt)length;
	state.next_out = output;
	state.avail_out = (uInt)stream.out_length;
	result = inflate(&state, Z_FINISH);
	check(result == Z_STREAM_END && state.avail_out == 0 && state.total_in == length, "exact room", "one call ends");
	inflateEnd(&state);
	free(output);
	stream_free(&stream);

	/* No room from the start: the head and the first literal are taken, then nothing. */
	for (kind = 0; kind < 2; kind++) {
		stream_init(&stream);
		put_wrapper(&stream, 0x78, 0x9c);
		if (kind == 0) {
			put_fixed(&stream, 1);
		} else {
			memset(literal_lengths, 0, sizeof(literal_lengths));
			literal_lengths['A'] = 1;
			literal_lengths[256] = 1;
			distance_lengths[0] = 0;
			put_dynamic(&stream, 1, literal_lengths, 257, distance_lengths, 1);
		}
		put_literal(&stream, 'A');
		first_end = stream.bit_count;
		for (at = 0; at < 20; at++)
			put_literal(&stream, 'A');
		put_end(&stream);
		put_trailer(&stream);
		length = stream_length(&stream);
		input = with_junk(stream.bytes, length, 16, 1);
		memset(&state, 0, sizeof(state));
		result = inflateInit(&state);
		state.next_in = input;
		state.avail_in = (uInt)length + 16;
		state.next_out = NULL;
		state.avail_out = 0;
		result = inflate(&state, Z_NO_FLUSH);
		check(result == Z_OK && state.total_in == (first_end + 7) / 8, "no room", "takes up to the first literal");
		result = inflate(&state, Z_NO_FLUSH);
		check(result == Z_BUF_ERROR && state.total_in == (first_end + 7) / 8, "no room", "then does nothing");
		output = malloc(stream.out_length);
		state.next_out = output;
		state.avail_out = (uInt)stream.out_length;
		result = inflate(&state, Z_NO_FLUSH);
		check(result == Z_STREAM_END && state.total_in == length, "no room", "then finishes");
		check(memcmp(output, stream.out, stream.out_length) == 0, "no room", "output");
		inflateEnd(&state);
		free(output);
		free(input);
		stream_free(&stream);
	}

	/* A stored block's content is not taken without room for it. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_stored(&stream, 1, (const unsigned char *)"stored content", 14);
	put_trailer(&stream);
	length = stream_length(&stream);
	head = 2 + 5;
	memset(&state, 0, sizeof(state));
	result = inflateInit(&state);
	state.next_in = stream.bytes;
	state.avail_in = (uInt)length;
	state.next_out = NULL;
	state.avail_out = 0;
	result = inflate(&state, Z_NO_FLUSH);
	check(result == Z_OK && state.total_in == head, "stored no room", "takes the head only");
	result = inflate(&state, Z_NO_FLUSH);
	check(result == Z_BUF_ERROR && state.total_in == head, "stored no room", "then nothing");
	inflateEnd(&state);
	stream_free(&stream);
}

/* After the end and after a refusal every call says the same and takes nothing. */
static void
check_after(void)
{
	struct test_stream stream;
	z_stream state;
	unsigned char output[4096];
	unsigned char broken[] = { 0x78, 0x9c, 0x07, 0x00, 0x00 };
	size_t length;
	uLong taken;
	int result;
	int call;

	/* The end of a stream. */
	random_stream(&stream, 8, 100, 1);
	length = stream_length(&stream);
	memset(&state, 0, sizeof(state));
	result = inflateInit(&state);
	state.next_in = stream.bytes;
	state.avail_in = (uInt)length;
	state.next_out = output;
	state.avail_out = sizeof(output);
	result = inflate(&state, Z_NO_FLUSH);
	check(result == Z_STREAM_END, "after end", "end");
	taken = state.total_in;
	for (call = 0; call < 3; call++) {
		state.next_in = broken;
		state.avail_in = sizeof(broken);
		result = inflate(&state, Z_NO_FLUSH);
		check(result == Z_STREAM_END && state.total_in == taken && state.avail_in == sizeof(broken), "after end", "same");
	}
	inflateEnd(&state);
	stream_free(&stream);

	/* A broken stream; the message is put back each time. */
	memset(&state, 0, sizeof(state));
	result = inflateInit(&state);
	state.next_in = broken;
	state.avail_in = sizeof(broken);
	state.next_out = output;
	state.avail_out = sizeof(output);
	result = inflate(&state, Z_NO_FLUSH);
	check(result == Z_DATA_ERROR, "after error", "error");
	taken = state.total_in;
	for (call = 0; call < 3; call++) {
		state.msg = NULL;
		result = inflate(&state, Z_NO_FLUSH);
		check(result == Z_DATA_ERROR && state.total_in == taken && state.msg != NULL && strcmp(state.msg, messages[5]) == 0, "after error", "same");
	}
	inflateEnd(&state);
}

/* A reset after the middle, the end and a refusal starts a new stream. */
static void
check_reset(void)
{
	struct test_stream first;
	struct test_stream second;
	struct split_record record;
	struct split_plan plan;
	z_stream state;
	unsigned char output[70000];
	unsigned char broken[] = { 0x07, 0x00 };
	size_t length;
	int window_bits;
	int mode;
	int result;
	const unsigned char *bytes;
	size_t bytes_length;
	const unsigned char *other;
	size_t other_length;

	/* Both a wrapped and a raw stream. */
	random_stream(&first, 31, 50000, 1);
	random_stream(&second, 32, 3000, 1);
	for (window_bits = 15; window_bits >= -15; window_bits -= 30) {
		bytes = first.bytes;
		bytes_length = stream_length(&first);
		other = second.bytes;
		other_length = stream_length(&second);
		if (window_bits < 0) {
			bytes += 2;
			bytes_length -= 6;
			other += 2;
			other_length -= 6;
		}

		/* Reset after half, after the end, after a refusal. */
		for (mode = 0; mode < 3; mode++) {
			memset(&state, 0, sizeof(state));
			result = inflateInit2(&state, window_bits);
			state.next_in = bytes;
			length = bytes_length / 2;
			if (mode == 1)
				length = bytes_length;
			state.avail_in = (uInt)length;
			state.next_out = output;
			state.avail_out = sizeof(output);
			if (mode == 2) {
				state.next_in = broken;
				state.avail_in = sizeof(broken);
			}
			result = inflate(&state, Z_NO_FLUSH);
			result = inflateReset(&state);
			check(result == Z_OK && state.total_in == 0 && state.total_out == 0 && state.adler == 1 && state.msg == NULL, "reset", "values");
			big_plan(&plan, other_length, second.out_length + 10);
			split_run(&state, other, other_length, &plan, &record);
			check(record.result == Z_STREAM_END && record.out_length == second.out_length, "reset", "next stream ends");
			check(memcmp(record.out, second.out, second.out_length) == 0, "reset", "next stream output");
			split_release(&record);
			inflateEnd(&state);
		}
	}

	stream_free(&first);
	stream_free(&second);
}

/* The flush value changes nothing. */
static void
check_flush(void)
{
	static const int values[] = { 0, 1, 2, 3, 4, 5, 6, -1, 99 };
	struct test_stream stream;
	struct split_record base;
	struct split_record record;
	struct split_plan plan;
	size_t length;
	size_t at;
	size_t step;

	random_stream(&stream, 44, 40000, 1);
	length = stream_length(&stream);
	big_plan(&plan, length, stream.out_length + 10);
	run_once(15, stream.bytes, length, &plan, &base);
	for (at = 0; at < sizeof(values) / sizeof(values[0]); at++) {
		for (step = 0; step < 2; step++) {
			big_plan(&plan, length, stream.out_length + 10);
			if (step == 1) {
				plan.in_first = 13;
				plan.in_step = 13;
				plan.out_step = 11;
			}
			plan.flush = values[at];
			run_once(15, stream.bytes, length, &plan, &record);
			check(split_same(&base, &record), "flush", "differs");
			split_release(&record);
		}
	}
	split_release(&base);
	stream_free(&stream);
}

/* The accepted window sizes, the refused calls and the missing buffers. */
static void
check_init(void)
{
	static const int accepted[] = { 0, 8, 9, 10, 11, 12, 13, 14, 15, -8, -9, -10, -11, -12, -13, -14, -15 };
	static const int refused_bits[] = { -7, 7, 16, 31, 47, -16, 1, -1 };
	z_stream state;
	unsigned char byte;
	uLongf length;
	size_t at;
	int result;

	/* Window sizes. */
	for (at = 0; at < sizeof(accepted) / sizeof(accepted[0]); at++) {
		memset(&state, 0, sizeof(state));
		result = inflateInit2(&state, accepted[at]);
		check(result == Z_OK && state.state != NULL, "init", "accepted");
		check(inflateEnd(&state) == Z_OK && state.state == NULL, "init", "end");
		check(inflateEnd(&state) == Z_STREAM_ERROR, "init", "end twice");
		check(inflateReset(&state) == Z_STREAM_ERROR, "init", "reset after end");
	}
	for (at = 0; at < sizeof(refused_bits) / sizeof(refused_bits[0]); at++) {
		memset(&state, 0, sizeof(state));
		state.state = (struct internal_state *)&byte;
		result = inflateInit2(&state, refused_bits[at]);
		check(result == Z_STREAM_ERROR && state.state == NULL, "init", "refused");
	}

	/* The version and the size of the structure. */
	memset(&state, 0, sizeof(state));
	check(inflateInit_(&state, "2", (int)sizeof(state)) == Z_VERSION_ERROR, "init", "version 2");
	check(inflateInit_(&state, NULL, (int)sizeof(state)) == Z_VERSION_ERROR, "init", "version NULL");
	check(inflateInit_(&state, ZLIB_VERSION, (int)sizeof(state) - 1) == Z_VERSION_ERROR, "init", "size");
	check(inflateInit2_(&state, 15, "2", (int)sizeof(state)) == Z_VERSION_ERROR, "init", "version 2 raw");
	check(state.state == NULL, "init", "untouched");
	check(inflateInit_(NULL, ZLIB_VERSION, (int)sizeof(state)) == Z_STREAM_ERROR, "init", "NULL stream");
	check(strcmp(zlibVersion(), ZLIB_VERSION) == 0, "init", "zlibVersion");

	/* inflate() with a stream or a buffer missing. */
	check(inflate(NULL, Z_NO_FLUSH) == Z_STREAM_ERROR, "inflate", "NULL");
	memset(&state, 0, sizeof(state));
	check(inflate(&state, Z_NO_FLUSH) == Z_STREAM_ERROR, "inflate", "not set up");
	check(inflateReset(NULL) == Z_STREAM_ERROR, "inflate", "reset NULL");
	check(inflateEnd(NULL) == Z_STREAM_ERROR, "inflate", "end NULL");
	result = inflateInit(&state);
	state.avail_in = 1;
	check(inflate(&state, Z_NO_FLUSH) == Z_STREAM_ERROR, "inflate", "NULL input");
	state.avail_in = 0;
	state.avail_out = 1;
	check(inflate(&state, Z_NO_FLUSH) == Z_STREAM_ERROR, "inflate", "NULL output");
	state.avail_out = 0;
	check(inflate(&state, Z_NO_FLUSH) == Z_BUF_ERROR, "inflate", "nothing to do");
	inflateEnd(&state);

	/* uncompress() with a buffer missing. */
	byte = 0;
	length = 1;
	check(uncompress(&byte, NULL, &byte, 1) == Z_STREAM_ERROR, "uncompress", "NULL destLen");
	check(uncompress(&byte, &length, NULL, 1) == Z_STREAM_ERROR, "uncompress", "NULL source");
	check(uncompress(NULL, &length, &byte, 1) == Z_STREAM_ERROR, "uncompress", "NULL dest");
}

/* One row of the table of broken streams: bytes in hex, a message and the bytes taken. */
static void
check_table_row(
	const char *name,
	int window_bits,
	const char *hex,
	int number,
	size_t consumed)
{
	unsigned char bytes[64];
	size_t count;
	unsigned int value;
	const char *at;
	int result;
	const char *message;

	count = 0;
	for (at = hex; *at != '\0'; at += 2) {
		sscanf(at, "%2x", &value);
		bytes[count] = (unsigned char)value;
		count++;
	}

	result = Z_DATA_ERROR;
	message = messages[number];
	if (number == 0) {
		result = Z_STREAM_END;
		message = "";
	}
	check_stream(name, window_bits, bytes, count, result, message, consumed, NULL, 0);
}

/* The table of broken streams. */
static void
check_table(void)
{
	check_table_row("table 1a", 15, "7802", 1, 2);
	check_table_row("table 1b gzip", 15, "1f8b", 1, 2);
	check_table_row("table 2", 15, "7709", 2, 2);
	check_table_row("table 3", 15, "881c", 3, 2);
	check_table_row("table 4", 15, "7820", 4, 2);
	check_table_row("table 5a", -15, "07", 5, 1);
	check_table_row("table 5b", -15, "06", 5, 1);
	check_table_row("table 6", -15, "0101000000", 6, 5);
	check_table_row("table 7a", -15, "f50000", 7, 3);
	check_table_row("table 7b", -15, "fd0000", 7, 3);
	check_table_row("table 8", -15, "05000000", 8, 4);
	check_table_row("table 12", -15, "1b03", 12, 2);
	check_table_row("table 13", -15, "033e", 13, 2);
	check_table_row("table 14", -15, "0302", 14, 2);
	check_table_row("table 15", 15, "789c030000000002", 15, 8);
	check_table_row("table E1", 15, "789c030000000001", 0, 8);
}

/*
 * Checks a broken raw stream: the output is what was made before the place,
 * and the bytes taken are those up to the deciding bit.
 */
static void
refused(
	const char *name,
	const struct test_stream *stream,
	size_t decided_bits,
	int number)
{
	check_stream(name, -15, stream->bytes, stream_length(stream), Z_DATA_ERROR, messages[number], (decided_bits + 7) / 8, stream->out, stream->out_length);
}

/* The broken streams that are composed bit by bit, and the accepted edge cases. */
static void
check_composed(void)
{
	struct test_stream stream;
	struct test_stream *s;
	unsigned char cl[19];
	unsigned char literal_lengths[288];
	unsigned char distance_lengths[32];
	unsigned char data[32768];
	static const unsigned int back[4] = { 1, 2, 257, 32767 };
	unsigned int codes[19];
	unsigned int at;
	unsigned int which;
	unsigned int k;
	unsigned int second;
	size_t decided;
	uint64_t seed;
	char name[64];

	s = &stream;
	seed = 4242;
	for (at = 0; at < sizeof(data); at++)
		data[at] = (unsigned char)test_random(&seed);

	/* 8: codes left over in the length code, and too many of them. */
	memset(cl, 0, sizeof(cl));
	cl[18] = 1;
	stream_init(s);
	put_description_head(s, 1, 257, 1, cl, 4);
	refused("8 left over", s, s->bit_count, 8);
	stream_free(s);

	cl[16] = 1;
	cl[17] = 1;
	stream_init(s);
	put_description_head(s, 1, 257, 1, cl, 4);
	refused("8 too many", s, s->bit_count, 8);
	stream_free(s);

	memset(cl, 0, sizeof(cl));
	cl[0] = 2;
	cl[8] = 2;
	stream_init(s);
	put_description_head(s, 1, 257, 1, cl, 19);
	refused("8 two of two", s, s->bit_count, 8);
	stream_free(s);

	/* 9: no end-of-block code; also when the literals are too many. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	memset(distance_lengths, 0, sizeof(distance_lengths));
	literal_lengths[0] = 1;
	literal_lengths[1] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	refused("9", s, s->bit_count, 9);
	stream_free(s);

	literal_lengths[2] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	refused("9 before 10", s, s->bit_count, 9);
	stream_free(s);

	/* 10: the literal/length code too full and too empty, the distance code too. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	literal_lengths[65] = 1;
	literal_lengths[66] = 1;
	literal_lengths[256] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	refused("10 literals too many", s, s->bit_count, 10);
	stream_free(s);

	literal_lengths[66] = 0;
	literal_lengths[256] = 2;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	refused("10 literals left over", s, s->bit_count, 10);
	stream_free(s);

	literal_lengths[256] = 1;
	distance_lengths[0] = 1;
	distance_lengths[1] = 1;
	distance_lengths[2] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 3);
	refused("10 distances too many", s, s->bit_count, 10);
	stream_free(s);

	memset(distance_lengths, 0, sizeof(distance_lengths));
	distance_lengths[0] = 2;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	refused("10 one distance of two bits", s, s->bit_count, 10);
	stream_free(s);

	distance_lengths[0] = 1;
	distance_lengths[1] = 2;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 2);
	refused("10 distances left over", s, s->bit_count, 10);
	stream_free(s);

	/* 11: a repeat at the start, decided by its code. */
	test_codes(test_description_lengths, 19, codes);
	stream_init(s);
	put_description_head(s, 1, 257, 1, test_description_lengths, 19);
	put_code(s, codes[16], test_description_lengths[16]);
	decided = s->bit_count;
	put_bits(s, 0, 2);
	refused("11 16 first", s, decided, 11);
	stream_free(s);

	/* 11: each repeat one past the end. */
	stream_init(s);
	put_description_head(s, 1, 257, 1, test_description_lengths, 19);
	for (at = 0; at < 256; at++)
		put_item(s, 0, 0);
	put_item(s, 16, 0);
	refused("11 16 past", s, s->bit_count, 11);
	stream_free(s);

	stream_init(s);
	put_description_head(s, 1, 257, 1, test_description_lengths, 19);
	for (at = 0; at < 256; at++)
		put_item(s, 0, 0);
	put_item(s, 17, 0);
	refused("11 17 past", s, s->bit_count, 11);
	stream_free(s);

	stream_init(s);
	put_description_head(s, 1, 257, 1, test_description_lengths, 19);
	for (at = 0; at < 248; at++)
		put_item(s, 0, 0);
	put_item(s, 18, 0);
	refused("11 18 past", s, s->bit_count, 11);
	stream_free(s);

	/* 12: 287 of the fixed code. */
	stream_init(s);
	put_fixed(s, 1);
	put_symbol(s, 287);
	refused("12 fixed 287", s, s->bit_count, 12);
	stream_free(s);

	/* 12: the unused pattern of a literal/length code with 256 alone. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	memset(distance_lengths, 0, sizeof(distance_lengths));
	literal_lengths[256] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	decided = s->bit_count + 15;
	put_bits(s, 1, 1);
	put_bits(s, 0, 14);
	refused("12 unused", s, decided, 12);
	stream_free(s);

	/* 13: distance 31 of the fixed code. */
	stream_init(s);
	put_fixed(s, 1);
	put_literal(s, 'a');
	put_symbol(s, 257);
	put_code(s, 31, 5);
	refused("13 fixed 31", s, s->bit_count, 13);
	stream_free(s);

	/* 13: the unused side of a single distance code, and no distance code at all. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	literal_lengths[65] = 1;
	literal_lengths[256] = 2;
	literal_lengths[257] = 2;
	memset(distance_lengths, 0, sizeof(distance_lengths));
	distance_lengths[0] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 258, distance_lengths, 1);
	put_literal(s, 65);
	put_symbol(s, 257);
	decided = s->bit_count + 15;
	put_bits(s, 1, 1);
	put_bits(s, 0, 14);
	refused("13 unused", s, decided, 13);
	stream_free(s);

	distance_lengths[0] = 0;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 258, distance_lengths, 1);
	put_literal(s, 65);
	put_symbol(s, 257);
	decided = s->bit_count + 15;
	put_bits(s, 0, 15);
	refused("13 no distance code", s, decided, 13);
	stream_free(s);

	/* 13: distance 30 of a described code. */
	distance_lengths[0] = 1;
	distance_lengths[30] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 258, distance_lengths, 31);
	put_literal(s, 65);
	put_symbol(s, 257);
	put_code(s, s->distance_codes[30], s->distance_lengths[30]);
	refused("13 distance 30", s, s->bit_count, 13);
	stream_free(s);

	/* 14: one past the output, in the first block and in the second; one less is good. */
	for (which = 0; which < 4; which++) {
		k = back[which];
		for (second = 0; second < 2; second++) {
			stream_init(s);
			if (second != 0)
				put_stored(s, 0, data, k);
			put_fixed(s, 1);
			if (second == 0) {
				for (at = 0; at < k; at++)
					put_literal(s, data[at]);
			}
			put_match(s, 3, k + 1);
			snprintf(name, sizeof(name), "14 past %u block %u", k, second);
			refused(name, s, s->bit_count, 14);
			stream_free(s);

			stream_init(s);
			if (second != 0)
				put_stored(s, 0, data, k);
			put_fixed(s, 1);
			if (second == 0) {
				for (at = 0; at < k; at++)
					put_literal(s, data[at]);
			}
			put_match(s, 3, k);
			put_end(s);
			snprintf(name, sizeof(name), "14 just %u block %u", k, second);
			check_stream(name, -15, s->bytes, stream_length(s), Z_STREAM_END, "", stream_length(s), s->out, s->out_length);
			stream_free(s);
		}
	}

	/* Accepted: no distance code, a single one of one bit, 256 alone, 32 distance codes. */
	memset(literal_lengths, 0, sizeof(literal_lengths));
	literal_lengths[65] = 1;
	literal_lengths[256] = 1;
	memset(distance_lengths, 0, sizeof(distance_lengths));
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	put_literal(s, 65);
	put_end(s);
	check_stream("no distance code", -15, s->bytes, stream_length(s), Z_STREAM_END, "", stream_length(s), s->out, s->out_length);
	stream_free(s);

	literal_lengths[256] = 2;
	literal_lengths[257] = 2;
	distance_lengths[0] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 258, distance_lengths, 1);
	put_literal(s, 65);
	put_match(s, 3, 1);
	put_end(s);
	check_stream("one distance code", -15, s->bytes, stream_length(s), Z_STREAM_END, "", stream_length(s), s->out, s->out_length);
	stream_free(s);

	memset(literal_lengths, 0, sizeof(literal_lengths));
	memset(distance_lengths, 0, sizeof(distance_lengths));
	literal_lengths[256] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 1);
	put_end(s);
	check_stream("256 alone", -15, s->bytes, stream_length(s), Z_STREAM_END, "", stream_length(s), s->out, s->out_length);
	stream_free(s);

	literal_lengths[256] = 1;
	literal_lengths[65] = 1;
	distance_lengths[0] = 1;
	distance_lengths[31] = 1;
	stream_init(s);
	put_dynamic(s, 1, literal_lengths, 257, distance_lengths, 32);
	put_literal(s, 65);
	put_end(s);
	check_stream("32 distance codes used", -15, s->bytes, stream_length(s), Z_STREAM_END, "", stream_length(s), s->out, s->out_length);
	stream_free(s);
}

/*
 * Cuts a stream at every length: never a data error, everything given is
 * taken, and the rest completes it.
 */
static void
check_truncated(
	const char *name,
	const struct test_stream *stream)
{
	z_stream state;
	unsigned char *output;
	unsigned char *piece;
	size_t length;
	size_t cut;
	size_t stride;
	int result;

	length = stream_length(stream);
	output = malloc(stream->out_length + 1);
	if (output == NULL)
		test_stop("memory");

	/* Every length for a small stream, a sample for a large one. */
	stride = 1;
	if (length > 3000)
		stride = length / 997;
	for (cut = 0; cut < length; cut += stride) {
		memset(&state, 0, sizeof(state));
		result = inflateInit(&state);
		piece = malloc(cut + 1);
		memcpy(piece, stream->bytes, cut);
		state.next_in = piece;
		state.avail_in = (uInt)cut;
		state.next_out = output;
		state.avail_out = (uInt)stream->out_length;
		result = inflate(&state, Z_NO_FLUSH);
		if (result == Z_OK)
			result = inflate(&state, Z_NO_FLUSH);
		check(result == Z_BUF_ERROR && state.total_in == cut, name, "cut stream");
		state.next_in = stream->bytes + cut;
		state.avail_in = (uInt)(length - cut);
		result = inflate(&state, Z_NO_FLUSH);
		check(result == Z_STREAM_END, name, "completed");
		check(state.total_out == stream->out_length, name, "completed length");
		check(stream->out_length == 0 || memcmp(output, stream->out, stream->out_length) == 0, name, "completed output");
		inflateEnd(&state);
		free(piece);
	}

	free(output);
}

/* Truncation of streams of every kind. */
static void
check_truncations(void)
{
	struct test_stream stream;
	unsigned char data[100];
	uint64_t number;
	unsigned int at;
	char name[64];

	for (at = 0; at < sizeof(data); at++)
		data[at] = (unsigned char)at;

	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_fixed(&stream, 0);
	put_literal(&stream, 'x');
	put_match(&stream, 100, 1);
	put_end(&stream);
	put_stored(&stream, 1, data, sizeof(data));
	put_trailer(&stream);
	check_truncated("cut fixed stored", &stream);
	stream_free(&stream);

	for (number = 1; number <= 6; number++) {
		random_stream(&stream, number, number * 200, 1);
		snprintf(name, sizeof(name), "cut random %u", (unsigned int)number);
		check_truncated(name, &stream);
		stream_free(&stream);
	}

	random_stream(&stream, 90, 20000, 1);
	check_truncated("cut large", &stream);
	stream_free(&stream);
}

/* One call of uncompress() with buffers of exactly the given sizes. */
static void
check_uncompress_case(
	const char *name,
	const unsigned char *source,
	size_t source_length,
	size_t room,
	int result,
	const unsigned char *out,
	size_t out_length)
{
	unsigned char *input;
	unsigned char *output;
	uLongf length;
	int got;

	/* Buffers of exactly the sizes, so that an address checker sees any overrun. */
	input = malloc(source_length);
	output = malloc(room);
	if (input == NULL || (output == NULL && room != 0))
		test_stop("memory");
	if (source_length != 0)
		memcpy(input, source, source_length);

	length = room;
	got = uncompress(output, &length, input, source_length);
	check(got == result, name, "uncompress result");
	check(length == out_length, name, "uncompress length");
	check(out_length == 0 || memcmp(output, out, out_length) == 0, name, "uncompress output");

	free(input);
	free(output);
}

/* uncompress() at the edges of its buffers. */
static void
check_uncompress(void)
{
	struct test_stream stream;
	unsigned char *source;
	size_t length;
	size_t out_length;

	/* The empty stream, with no room at all. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_fixed(&stream, 1);
	put_end(&stream);
	put_trailer(&stream);
	check_uncompress_case("uncompress empty", stream.bytes, stream_length(&stream), 0, Z_OK, NULL, 0);
	stream_free(&stream);

	/* One byte of output. */
	stream_init(&stream);
	put_wrapper(&stream, 0x78, 0x9c);
	put_fixed(&stream, 1);
	put_literal(&stream, 'z');
	put_end(&stream);
	put_trailer(&stream);
	check_uncompress_case("uncompress one", stream.bytes, stream_length(&stream), 1, Z_OK, stream.out, 1);
	check_uncompress_case("uncompress one no room", stream.bytes, stream_length(&stream), 0, Z_BUF_ERROR, NULL, 0);
	stream_free(&stream);

	/* Room exact and one short, input one byte short, bytes after, a broken stream. */
	random_stream(&stream, 61, 5000, 1);
	length = stream_length(&stream);
	out_length = stream.out_length;
	source = with_junk(stream.bytes, length, 40, 3);
	check_uncompress_case("uncompress exact", source, length, out_length, Z_OK, stream.out, out_length);
	check_uncompress_case("uncompress short room", source, length, out_length - 1, Z_BUF_ERROR, stream.out, out_length - 1);
	check_uncompress_case("uncompress short input", source, length - 1, out_length, Z_BUF_ERROR, stream.out, out_length);
	check_uncompress_case("uncompress bytes after", source, length + 40, out_length + 7, Z_OK, stream.out, out_length);
	source[length - 1] ^= 1;
	check_uncompress_case("uncompress broken", source, length, out_length, Z_DATA_ERROR, stream.out, out_length);
	free(source);
	stream_free(&stream);
}

/*
 * Changes one to four bits of small streams, or takes random bytes, and checks
 * that one call, a byte at a time and random pieces record the same, without
 * breaking the protocol.
 */
static void
check_mutants(
	unsigned long count)
{
	struct test_stream bases[MUTATION_BASES];
	struct split_record records[3];
	struct split_plan plan;
	unsigned char bytes[600];
	uint64_t seed;
	unsigned long number;
	unsigned long accepted;
	unsigned long refused_count;
	size_t length;
	size_t at;
	unsigned int which;
	unsigned int flips;
	unsigned int bit;
	int window_bits;
	int way;
	int same;
	unsigned int draw;

	/* Small streams of every kind of block. */
	for (which = 0; which < MUTATION_BASES; which++) {
		random_stream(&bases[which], which + 9000, 30 + which * 6, 1);
		length = stream_length(&bases[which]);
		if (length > sizeof(bytes))
			bases[which].bit_count = sizeof(bytes) * 8;
	}

	seed = 31337;
	accepted = 0;
	refused_count = 0;
	for (number = 0; number < count; number++) {
		/* A stream with its wrapper or without, or bytes at random. */
		window_bits = 15;
		draw = test_random(&seed);
		if (draw % 2 != 0)
			window_bits = -15;
		draw = test_random(&seed);
		if (draw % 8 == 0) {
			length = 1 + test_random(&seed) % 300;
			for (at = 0; at < length; at++)
				bytes[at] = (unsigned char)test_random(&seed);
		} else {
			which = test_random(&seed) % MUTATION_BASES;
			length = stream_length(&bases[which]);
			memcpy(bytes, bases[which].bytes, length);
			if (window_bits < 0 && length > 6) {
				length -= 6;
				memcpy(bytes, bases[which].bytes + 2, length);
			}
			flips = 1 + test_random(&seed) % 4;
			for (at = 0; at < flips; at++) {
				bit = test_random(&seed) % (unsigned int)(length * 8);
				bytes[bit / 8] ^= (unsigned char)(1u << (bit % 8));
			}
		}

		/* One call, a byte at a time, and random pieces. */
		big_plan(&plan, length, 4096);
		plan.out_limit = MUTATION_LIMIT;
		run_once(window_bits, bytes, length, &plan, &records[0]);
		plan.in_first = 1;
		plan.in_step = 1;
		plan.out_step = 4096;
		run_once(window_bits, bytes, length, &plan, &records[1]);
		plan.in_first = 1 + test_random(&seed) % 40;
		plan.in_step = 1 + test_random(&seed) % 40;
		plan.out_step = 1 + test_random(&seed) % 600;
		run_once(window_bits, bytes, length, &plan, &records[2]);

		/* Outputs cut at the limit differ in where they were cut. */
		same = 1;
		for (way = 0; way < 3; way++) {
			check(records[way].violation == NULL, "mutant protocol", records[way].violation != NULL ? records[way].violation : "");
			if (records[way].out_length > MUTATION_LIMIT)
				same = 0;
		}
		if (same != 0) {
			check(split_same(&records[0], &records[1]), "mutant", "one byte at a time differs");
			check(split_same(&records[0], &records[2]), "mutant", "random pieces differ");
		}
		if (records[0].result == Z_STREAM_END)
			accepted++;
		if (records[0].result == Z_DATA_ERROR)
			refused_count++;
		for (way = 0; way < 3; way++)
			split_release(&records[way]);
	}

	for (which = 0; which < MUTATION_BASES; which++)
		stream_free(&bases[which]);
	printf("mutants: %lu run, %lu accepted, %lu refused\n", count, accepted, refused_count);
}
