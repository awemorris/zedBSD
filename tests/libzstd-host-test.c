/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests of libzstd.  The frames written out here are built by hand from RFC
 * 8878, and what each must give is derived from it, not from the decoder.
 *
 *   libzstd-host-test                                        the tests
 *   libzstd-host-test --stream IN OUT IN_STEP OUT_STEP LOG   decodes a file
 *   libzstd-host-test --pairs LIST                           decodes many files
 *   libzstd-host-test --cut IN EXPECTED                      every truncation
 *   libzstd-host-test --flip IN EXPECTED PART PARTS          every flipped bit
 *   libzstd-host-test --blocks IN                            each block alone, cut and flipped
 *   libzstd-host-test --time IN                              the decoding speed
 *
 * In --stream a step of 0 is everything at once and a LOG of 0 is the default
 * window limit, OUT may be - for standard output, and the peak of the memory
 * the library held goes to stderr.  Each line of --pairs is FRAME EXPECTED
 * IN_STEP.  --flip flips the bits whose number is PART modulo PARTS.
 *
 * The program is linked with --wrap of the allocator so that an allocation
 * can be made to fail and what the library holds can be counted.  block.c is
 * included rather than linked, so that its tables can be compared and each
 * block can be given to the block decoder in buffers of the exact size, where
 * the sanitizer sees a byte read or written outside them.
 * tests/libzstd-host-test.sh builds and runs it.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <zstd/zstd.h>

#include "block.c"

/* The number of allocations the counting table can hold at once. */
#define LIVE_MAX	64

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *pointer, size_t size);
void __real_free(void *pointer);

/* The blocks the library (and the test) hold, with their sizes. */
static void *live_pointer[LIVE_MAX];
static size_t live_size[LIVE_MAX];

/* The bytes held now and the most held since the last reset. */
static size_t live_bytes;
static size_t live_peak;

/* The number of allocations that succeed before one fails; negative means that none fails. */
static long allowed = -1;

/* The number of failed checks. */
static int failures;

/* Why the last run of a stream stopped, and what it did. */
struct run {
	size_t code;
	size_t made;
	size_t used;
	unsigned frames;
	int stuck;
};

/* A frame written out by hand and the bytes it makes. */
struct vector {
	const char *name;
	const unsigned char *frame;
	size_t frame_length;
	const unsigned char *content;
	size_t content_length;
};

/* A frame that must be refused. */
struct refusal {
	const char *name;
	const unsigned char *frame;
	size_t length;
	ZSTD_ErrorCode error;
	size_t made_most;
};

/* Frames with no content: a single segment of size 0, and a window of 1 KB. */
static const unsigned char empty_single[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x00, 0x01, 0x00, 0x00 };
static const unsigned char empty_window[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00, 0x01, 0x00, 0x00 };

/* 131073 zero bytes: a repeated-byte block of 131072 and one of 1. */
static const unsigned char rle_two[] = { 0x28, 0xb5, 0x2f, 0xfd, 0xa0, 0x01, 0x00, 0x02, 0x00, 0x02, 0x00, 0x10, 0x00, 0x0b, 0x00, 0x00, 0x00 };

/* The content size written in 1, 2, 4 and 8 bytes. */
static const unsigned char size_one[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x05, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char size_two[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x60, 0x2c, 0x00, 0x63, 0x09, 0x00, 'A' };
static const unsigned char size_four[] = { 0x28, 0xb5, 0x2f, 0xfd, 0xa0, 0x05, 0x00, 0x00, 0x00, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char size_eight[] = { 0x28, 0xb5, 0x2f, 0xfd, 0xe0, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };

/* A dictionary number of 0 in 1, 2 and 4 bytes means no dictionary. */
static const unsigned char dictionary_none_one[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x21, 0x00, 0x05, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char dictionary_none_two[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x22, 0x00, 0x00, 0x05, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char dictionary_none_four[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x23, 0x00, 0x00, 0x00, 0x00, 0x05, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };

/* "abc" with its checksum (the XXH64 of "abc" ends in ad770999), and the unused bit of the descriptor set. */
static const unsigned char checksum_abc[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x24, 0x03, 0x19, 0x00, 0x00, 'a', 'b', 'c', 0x99, 0x09, 0x77, 0xad };
static const unsigned char unused_bit[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x30, 0x05, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };

/* Skippable frames: three bytes of user data, and none. */
static const unsigned char skip_three[] = { 0x50, 0x2a, 0x4d, 0x18, 0x03, 0x00, 0x00, 0x00, 0x11, 0x22, 0x33 };
static const unsigned char skip_none[] = { 0x5f, 0x2a, 0x4d, 0x18, 0x00, 0x00, 0x00, 0x00 };

/* A window of 128 MB, the largest at the default limit, with no content. */
static const unsigned char window_limit[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x88, 0x01, 0x00, 0x00 };

/* The refused frames. */
static const unsigned char bad_magic[] = { 0x29, 0xb5, 0x2f, 0xfd, 0x20, 0x00, 0x01, 0x00, 0x00 };
static const unsigned char bad_reserved[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x28, 0x05, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char bad_type[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x05, 0x2f, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char bad_raw_size[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00, 0x09, 0x20, 0x00 };
static const unsigned char bad_rle_size[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00, 0x0b, 0x20, 0x00, 0x00 };
static const unsigned char bad_packed_size[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00, 0x0d, 0x00, 0x10 };
static const unsigned char bad_packed_empty[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00, 0x05, 0x00, 0x00 };
static const unsigned char bad_dictionary[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x21, 0x07, 0x05, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char bad_window_28[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x90, 0x01, 0x00, 0x00 };
static const unsigned char bad_window_27[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x89, 0x01, 0x00, 0x00 };
static const unsigned char bad_window_41[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0xff, 0x01, 0x00, 0x00 };
static const unsigned char bad_window_single[] = { 0x28, 0xb5, 0x2f, 0xfd, 0xe0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01, 0x00, 0x00 };
static const unsigned char bad_size_small[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x80, 0x00, 0x04, 0x00, 0x00, 0x00, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char bad_size_blocks[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x80, 0x00, 0x04, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 'h', 'e', 0x19, 0x00, 0x00, 'l', 'l', 'o' };
static const unsigned char bad_size_large[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x80, 0x00, 0x06, 0x00, 0x00, 0x00, 0x29, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o' };
static const unsigned char bad_checksum[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x24, 0x03, 0x19, 0x00, 0x00, 'a', 'b', 'c', 0x98, 0x09, 0x77, 0xad };

/* A compressed block of no literals and no sequences: nothing. */
static const unsigned char packed_empty[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x00, 0x15, 0x00, 0x00, 0x00, 0x00 };

/* Raw literals "abc" and no sequences, the count 0 written in 1 and in 2 bytes. */
static const unsigned char no_sequences_one[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x03, 0x2d, 0x00, 0x00, 0x18, 'a', 'b', 'c', 0x00 };
static const unsigned char no_sequences_two[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x03, 0x35, 0x00, 0x00, 0x18, 'a', 'b', 'c', 0x80, 0x00 };

/*
 * One sequence with the three codes each one symbol (modes 0x54): 3 literals
 * "abc", offset code 2 whose two bits 10 make the value 6, so the distance 3,
 * and a match of 3.
 */
static const unsigned char one_sequence[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x06, 0x55, 0x00, 0x00, 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x03, 0x02, 0x00, 0x06 };

/* The same with the bits 00 (distance 1) and the match code 7 (length 10): the match overlaps itself. */
static const unsigned char overlapping[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x0d, 0x55, 0x00, 0x00, 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x03, 0x02, 0x07, 0x04 };

/*
 * Repeat offsets over three blocks; the history of offsets starts as 1, 4, 8.
 * Block 1: 8 literals, offset value 7 (distance 4), match 3.  Block 2: no
 * literals, three matches of 3 with offset values 2, 3, 2, which with no
 * literals mean the third offset (4), the first minus 1 (3) and the third
 * again (4).  Block 3: two sequences of 1 literal and a match of 3 with the
 * values 2 (the second offset, 3) and 3 (the third offset, 4).
 */
static const unsigned char repeats[] = {
	0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x1c,
	0x7c, 0x00, 0x00, 0x40, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 0x01, 0x54, 0x08, 0x02, 0x00, 0x07,
	0x3c, 0x00, 0x00, 0x00, 0x03, 0x54, 0x00, 0x01, 0x00, 0x0a,
	0x4d, 0x00, 0x00, 0x10, 'x', 'y', 0x02, 0x54, 0x01, 0x01, 0x00, 0x05
};

/*
 * Huffman literals: the tree of the weights 4, 3, 2, 0, 1 and the deduced 1,
 * written directly; the codes are 0:1, 1:01, 2:001, 4:0000, 5:0001, so the
 * stream 10 0d is the symbols 0, 1, 5, 4.
 */
static const unsigned char huffman_one[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x04, 0x55, 0x00, 0x00, 0x42, 0x80, 0x01, 0x84, 0x43, 0x20, 0x10, 0x10, 0x0d, 0x00 };

/*
 * Four streams of two symbols each with the same tree, a stored block, and a
 * block that uses the tree again (the symbols 0, 0).
 */
static const unsigned char huffman_four[] = {
	0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x0b,
	0x9c, 0x00, 0x00, 0x86, 0xc0, 0x03, 0x84, 0x43, 0x20, 0x10, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x07, 0x15, 0x49, 0x01, 0x01, 0x00,
	0x08, 0x00, 0x00, 'Z',
	0x2d, 0x00, 0x00, 0x23, 0x40, 0x00, 0x07, 0x00
};

static const unsigned char content_abcabc[] = { 'a', 'b', 'c', 'a', 'b', 'c' };
static const unsigned char content_overlap[] = { 'a', 'b', 'c', 'c', 'c', 'c', 'c', 'c', 'c', 'c', 'c', 'c', 'c' };
static const unsigned char content_repeats[] = "ABCDEFGHEFGHEFHEFFHExHExyHEx";
static const unsigned char content_huffman_one[] = { 0, 1, 5, 4 };
static const unsigned char content_huffman_four[] = { 0, 0, 1, 1, 2, 2, 4, 5, 'Z', 0, 0 };

/* A frame of one compressed block with a window of 1 KB, the block's bytes after it. */
#define PACKED(size_low)	0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x00, (unsigned char)((size_low) << 3 | 5), 0x00, 0x00

/* A tree used again before any tree, tables used again before any tables, and a reserved bit of the modes. */
static const unsigned char bad_no_tree[] = { PACKED(5), 0x13, 0x40, 0x00, 0x01, 0x00 };
static const unsigned char bad_no_tables[] = { PACKED(4), 0x00, 0x01, 0xfc, 0x01 };
static const unsigned char bad_modes_bit[] = { PACKED(10), 0x18, 'a', 'b', 'c', 0x01, 0x55, 0x03, 0x02, 0x00, 0x06 };

/* Sequences that reach before the output, that make distance 0, and whose bits do not end at the end. */
static const unsigned char bad_far[] = { PACKED(10), 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x03, 0x02, 0x00, 0x07 };
static const unsigned char bad_zero[] = { PACKED(7), 0x00, 0x01, 0x54, 0x00, 0x01, 0x00, 0x03 };
static const unsigned char bad_bits_left[] = { PACKED(10), 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x03, 0x02, 0x00, 0x0d };
static const unsigned char bad_bits_short[] = { PACKED(10), 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x03, 0x02, 0x00, 0x02 };
static const unsigned char bad_bits_zero[] = { PACKED(10), 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x03, 0x02, 0x00, 0x00 };

/* More literals than there are, more output than the window of 5, and a code out of range. */
static const unsigned char bad_literals_short[] = { PACKED(10), 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x04, 0x02, 0x00, 0x06 };
static const unsigned char bad_output_long[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x05, 0x55, 0x00, 0x00, 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x03, 0x02, 0x00, 0x06 };
static const unsigned char bad_code[] = { PACKED(10), 0x18, 'a', 'b', 'c', 0x01, 0x54, 0x24, 0x02, 0x00, 0x06 };

/* Trees whose weights do not reach a power of 2, have no pair of weight 1, are all 0, or need 12 bits. */
static const unsigned char bad_weights_sum[] = { PACKED(7), 0x12, 0xc0, 0x00, 0x81, 0x31, 0x07, 0x00 };
static const unsigned char bad_weights_pair[] = { PACKED(7), 0x12, 0xc0, 0x00, 0x81, 0x22, 0x07, 0x00 };
static const unsigned char bad_weights_none[] = { PACKED(7), 0x12, 0xc0, 0x00, 0x81, 0x00, 0x07, 0x00 };
static const unsigned char bad_weights_deep[] = { PACKED(7), 0x12, 0xc0, 0x00, 0x81, 0xc1, 0x07, 0x00 };

/* A Huffman stream with bits left over, and one that ends too soon. */
static const unsigned char bad_huffman_left[] = { PACKED(10), 0x32, 0x80, 0x01, 0x84, 0x43, 0x20, 0x10, 0x10, 0x0d, 0x00 };
static const unsigned char bad_huffman_short[] = { PACKED(10), 0x52, 0x80, 0x01, 0x84, 0x43, 0x20, 0x10, 0x10, 0x0d, 0x00 };

/* Literals of 131073 bytes in a window of 256 KB. */
static const unsigned char bad_literals_long[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x40, 0x2d, 0x00, 0x00, 0x1d, 0x00, 0x20, 'z', 0x00 };

/* The tables of the predefined codes, as the format's appendix lists them: symbol, bits and base of each state. */
static const struct zstd_state appendix_lengths[64] = {
	{ 0, 4, 0 }, { 0, 4, 16 }, { 1, 5, 32 }, { 3, 5, 0 }, { 4, 5, 0 }, { 6, 5, 0 },
	{ 7, 5, 0 }, { 9, 5, 0 }, { 10, 5, 0 }, { 12, 5, 0 }, { 14, 6, 0 }, { 16, 5, 0 },
	{ 18, 5, 0 }, { 19, 5, 0 }, { 21, 5, 0 }, { 22, 5, 0 }, { 24, 5, 0 }, { 25, 5, 32 },
	{ 26, 5, 0 }, { 27, 6, 0 }, { 29, 6, 0 }, { 31, 6, 0 }, { 0, 4, 32 }, { 1, 4, 0 },
	{ 2, 5, 0 }, { 4, 5, 32 }, { 5, 5, 0 }, { 7, 5, 32 }, { 8, 5, 0 }, { 10, 5, 32 },
	{ 11, 5, 0 }, { 13, 6, 0 }, { 16, 5, 32 }, { 17, 5, 0 }, { 19, 5, 32 }, { 20, 5, 0 },
	{ 22, 5, 32 }, { 23, 5, 0 }, { 25, 4, 0 }, { 25, 4, 16 }, { 26, 5, 32 }, { 28, 6, 0 },
	{ 30, 6, 0 }, { 0, 4, 48 }, { 1, 4, 16 }, { 2, 5, 32 }, { 3, 5, 32 }, { 5, 5, 32 },
	{ 6, 5, 32 }, { 8, 5, 32 }, { 9, 5, 32 }, { 11, 5, 32 }, { 12, 5, 32 }, { 15, 6, 0 },
	{ 17, 5, 32 }, { 18, 5, 32 }, { 20, 5, 32 }, { 21, 5, 32 }, { 23, 5, 32 }, { 24, 5, 32 },
	{ 35, 6, 0 }, { 34, 6, 0 }, { 33, 6, 0 }, { 32, 6, 0 }
};
static const struct zstd_state appendix_matches[64] = {
	{ 0, 6, 0 }, { 1, 4, 0 }, { 2, 5, 32 }, { 3, 5, 0 }, { 5, 5, 0 }, { 6, 5, 0 },
	{ 8, 5, 0 }, { 10, 6, 0 }, { 13, 6, 0 }, { 16, 6, 0 }, { 19, 6, 0 }, { 22, 6, 0 },
	{ 25, 6, 0 }, { 28, 6, 0 }, { 31, 6, 0 }, { 33, 6, 0 }, { 35, 6, 0 }, { 37, 6, 0 },
	{ 39, 6, 0 }, { 41, 6, 0 }, { 43, 6, 0 }, { 45, 6, 0 }, { 1, 4, 16 }, { 2, 4, 0 },
	{ 3, 5, 32 }, { 4, 5, 0 }, { 6, 5, 32 }, { 7, 5, 0 }, { 9, 6, 0 }, { 12, 6, 0 },
	{ 15, 6, 0 }, { 18, 6, 0 }, { 21, 6, 0 }, { 24, 6, 0 }, { 27, 6, 0 }, { 30, 6, 0 },
	{ 32, 6, 0 }, { 34, 6, 0 }, { 36, 6, 0 }, { 38, 6, 0 }, { 40, 6, 0 }, { 42, 6, 0 },
	{ 44, 6, 0 }, { 1, 4, 32 }, { 1, 4, 48 }, { 2, 4, 16 }, { 4, 5, 32 }, { 5, 5, 32 },
	{ 7, 5, 32 }, { 8, 5, 32 }, { 11, 6, 0 }, { 14, 6, 0 }, { 17, 6, 0 }, { 20, 6, 0 },
	{ 23, 6, 0 }, { 26, 6, 0 }, { 29, 6, 0 }, { 52, 6, 0 }, { 51, 6, 0 }, { 50, 6, 0 },
	{ 49, 6, 0 }, { 48, 6, 0 }, { 47, 6, 0 }, { 46, 6, 0 }
};
static const struct zstd_state appendix_offsets[32] = {
	{ 0, 5, 0 }, { 6, 4, 0 }, { 9, 5, 0 }, { 15, 5, 0 }, { 21, 5, 0 }, { 3, 5, 0 },
	{ 7, 4, 0 }, { 12, 5, 0 }, { 18, 5, 0 }, { 23, 5, 0 }, { 5, 5, 0 }, { 8, 4, 0 },
	{ 14, 5, 0 }, { 20, 5, 0 }, { 2, 5, 0 }, { 7, 4, 16 }, { 11, 5, 0 }, { 17, 5, 0 },
	{ 22, 5, 0 }, { 4, 5, 0 }, { 8, 4, 16 }, { 13, 5, 0 }, { 19, 5, 0 }, { 1, 5, 0 },
	{ 6, 4, 16 }, { 10, 5, 0 }, { 16, 5, 0 }, { 28, 5, 0 }, { 27, 5, 0 }, { 26, 5, 0 },
	{ 25, 5, 0 }, { 24, 5, 0 }
};

static const unsigned char content_hello[] = { 'h', 'e', 'l', 'l', 'o' };
static const unsigned char content_abc[] = { 'a', 'b', 'c' };
static unsigned char content_zeros[131073];
static unsigned char content_letters[300];

static void check(int good, const char *what, const char *name);
static void run_stream(ZSTD_DStream *stream, const unsigned char *bytes, size_t length, size_t in_step, unsigned char *out, size_t capacity, size_t out_step, struct run *run);
static void test_hash(void);
static void test_default_tables(void);
static void test_block_mutations(void);
static void compare_table(const char *name, const int8_t *shares, unsigned count, unsigned log, const struct zstd_state *expected);
static void mutate_frame(const char *name, const unsigned char *frame, size_t length, size_t most);
static void mutate_block(struct zstd_tables *tables, const struct zstd_history *history, const unsigned char *block, size_t size, size_t limit, size_t most, size_t *decoded);
static void decode_alone(const struct zstd_tables *tables, const struct zstd_history *history, const unsigned char *block, size_t size, size_t limit, size_t *decoded);
static void test_vectors(void);
static void test_frames(void);
static void test_refusals(void);
static void test_parameters(void);
static void test_one_shot(void);
static void test_cuts(void);
static void test_full_blocks(void);
static void test_random_blocks(void);
static void test_memory(void);
static unsigned char *read_file(const char *path, size_t *length);
static int mode_stream(char **argv);
static int mode_pairs(char **argv);
static int mode_cut(char **argv);
static int mode_flip(char **argv);
static int mode_time(char **argv);
static int mode_blocks(char **argv);
static void live_add(void *pointer, size_t size);
static void live_remove(void *pointer);

/*
 * Runs the tests, or one of the file modes.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Decodes a file for the shell script. */
	if (argc == 7 && strcmp(argv[1], "--stream") == 0) {
		status = mode_stream(argv);
		return status;
	}

	/* Decodes many files. */
	if (argc == 3 && strcmp(argv[1], "--pairs") == 0) {
		status = mode_pairs(argv);
		return status;
	}

	/* Truncates a file at every length. */
	if (argc == 4 && strcmp(argv[1], "--cut") == 0) {
		status = mode_cut(argv);
		return status;
	}

	/* Flips each bit of a file. */
	if (argc == 6 && strcmp(argv[1], "--flip") == 0) {
		status = mode_flip(argv);
		return status;
	}

	/* Gives each block of a file to the block decoder, cut and flipped. */
	if (argc == 3 && strcmp(argv[1], "--blocks") == 0) {
		status = mode_blocks(argv);
		return status;
	}

	/* Times the decoding of a file. */
	if (argc == 3 && strcmp(argv[1], "--time") == 0) {
		status = mode_time(argv);
		return status;
	}

	memset(content_letters, 'A', sizeof(content_letters));

	/* The tests of the checksum and of the frames. */
	test_hash();
	test_default_tables();
	test_vectors();
	test_block_mutations();
	test_frames();
	test_refusals();
	test_parameters();
	test_one_shot();
	test_cuts();
	test_memory();
	test_full_blocks();
	test_random_blocks();

	/* Reports how they went. */
	if (failures != 0) {
		printf("%d checks failed: FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("all checks: PASS\n");
	return 0;
}

/*
 * The allocator of the program: it fails when the test asked for that, and
 * counts what is held.
 */
void *
__wrap_malloc(
	size_t size)
{
	void *pointer;

	/* Fails the allocation the test chose. */
	if (allowed == 0)
		return NULL;
	if (allowed > 0)
		allowed--;

	/* Takes the block and counts it. */
	pointer = __real_malloc(size);
	live_add(pointer, size);

	/* Succeeded: the block, or NULL. */
	return pointer;
}

/*
 * The zeroed allocation, with the same failures and counts.
 */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	/* Fails the allocation the test chose. */
	if (allowed == 0)
		return NULL;
	if (allowed > 0)
		allowed--;

	/* Takes the block and counts it. */
	pointer = __real_calloc(count, size);
	live_add(pointer, count * size);

	/* Succeeded: the block, or NULL. */
	return pointer;
}

/*
 * The resizing allocation, with the same failures and counts.
 */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	void *larger;

	/* Fails the allocation the test chose, keeping the old block. */
	if (allowed == 0)
		return NULL;
	if (allowed > 0)
		allowed--;

	/* Moves the block and counts the new size in place of the old. */
	larger = __real_realloc(pointer, size);
	if (larger != NULL) {
		live_remove(pointer);
		live_add(larger, size);
	}

	/* Succeeded: the block, or NULL. */
	return larger;
}

/*
 * Frees a block and counts it.
 */
void
__wrap_free(
	void *pointer)
{
	/* Takes it off the count and gives it back. */
	live_remove(pointer);
	__real_free(pointer);
}

/* Counts a block that was taken. */
static void
live_add(
	void *pointer,
	size_t size)
{
	int slot;

	/* A failed allocation holds nothing. */
	if (pointer == NULL)
		return;

	/* Puts it in a free place of the table. */
	for (slot = 0; slot < LIVE_MAX; slot++) {
		if (live_pointer[slot] == NULL) {
			live_pointer[slot] = pointer;
			live_size[slot] = size;
			live_bytes += size;
			if (live_bytes > live_peak)
				live_peak = live_bytes;
			return;
		}
	}

	/* The table is never that full. */
	printf("FAIL the table of live blocks is full\n");
	exit(1);
}

/* Takes a block off the count. */
static void
live_remove(
	void *pointer)
{
	int slot;

	/* Freeing nothing changes nothing. */
	if (pointer == NULL)
		return;

	/* Finds it and forgets it. */
	for (slot = 0; slot < LIVE_MAX; slot++) {
		if (live_pointer[slot] == pointer) {
			live_pointer[slot] = NULL;
			live_bytes -= live_size[slot];
			return;
		}
	}
}

/* Counts a check and names a failed one. */
static void
check(
	int good,
	const char *what,
	const char *name)
{
	/* A held check says nothing. */
	if (good)
		return;

	failures++;
	printf("FAIL %s: %s\n", what, name);
}

/*
 * Decodes a stream in pieces: the input arrives in_step bytes at a time and
 * the output is taken out_step bytes at a time.  It stops at an error, when
 * all input is used and a frame has ended, or when nothing moves any more.
 */
static void
run_stream(
	ZSTD_DStream *stream,
	const unsigned char *bytes,
	size_t length,
	size_t in_step,
	unsigned char *out,
	size_t capacity,
	size_t out_step,
	struct run *run)
{
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	size_t code;
	size_t before_in;
	size_t before_out;
	size_t piece;
	unsigned error;
	int idle;

	/* Starts with nothing arrived and nothing made. */
	input.src = bytes;
	input.size = 0;
	input.pos = 0;
	output.dst = out;
	output.pos = 0;
	run->frames = 0;
	run->stuck = 0;
	code = 1;
	idle = 0;

	/* Calls the decoder until it has nothing more to do. */
	for (;;) {
		/* Lets more input arrive once the last piece is used. */
		if (input.pos == input.size && input.size < length) {
			piece = length - input.size;
			if (in_step != 0 && piece > in_step)
				piece = in_step;
			input.size += piece;
		}

		/* Gives it room for one more piece of output. */
		output.size = capacity;
		if (out_step != 0 && capacity - output.pos > out_step)
			output.size = output.pos + out_step;

		before_in = input.pos;
		before_out = output.pos;
		code = ZSTD_decompressStream(stream, &output, &input);
		error = ZSTD_isError(code);
		if (error != 0)
			break;

		/* A frame ended: stop when the input is used up. */
		if (code == 0) {
			run->frames++;
			if (input.pos == length)
				break;
			continue;
		}

		/* Nothing moved: with all input arrived there is nothing more to do. */
		if (input.pos == before_in && output.pos == before_out) {
			if (input.size == length)
				break;

			/* Input left unused and room left is a decoder that stalls. */
			idle++;
			if (idle > 4) {
				run->stuck = 1;
				break;
			}
		} else {
			idle = 0;
		}
	}

	run->code = code;
	run->made = output.pos;
	run->used = input.pos;
}

/* The checksum: the two published values, and one piece against byte by byte. */
static void
test_hash(void)
{
	struct zstd_hash whole;
	struct zstd_hash pieces;
	unsigned char bytes[100];
	uint64_t value;
	uint64_t other;
	size_t length;
	size_t at;

	/* The XXH64 of nothing and of "abc". */
	zstd_hash_start(&whole);
	value = zstd_hash_end(&whole);
	check(value == UINT64_C(0xef46db3751d8e999), "T1 hash", "empty");

	zstd_hash_start(&whole);
	zstd_hash_add(&whole, content_abc, 3);
	value = zstd_hash_end(&whole);
	check(value == UINT64_C(0x44bc2cf5ad770999), "T1 hash", "abc");

	/* Every length up to 100, at once and a byte at a time. */
	for (at = 0; at < sizeof(bytes); at++)
		bytes[at] = (unsigned char)at;
	for (length = 1; length <= sizeof(bytes); length++) {
		zstd_hash_start(&whole);
		zstd_hash_add(&whole, bytes, length);
		value = zstd_hash_end(&whole);
		zstd_hash_start(&pieces);
		for (at = 0; at < length; at++)
			zstd_hash_add(&pieces, bytes + at, 1);
		other = zstd_hash_end(&pieces);
		check(value == other, "T1 hash", "byte by byte");
	}
}

/* The predefined tables against the format's appendix. */
static void
test_default_tables(void)
{
	/* Each of the three codes of a sequence. */
	compare_table("literals length table", default_lengths, LENGTH_CODES, DEFAULT_LENGTH_LOG, appendix_lengths);
	compare_table("match length table", default_matches, MATCH_CODES, DEFAULT_MATCH_LOG, appendix_matches);
	compare_table("offset table", default_offsets, DEFAULT_OFFSET_CODES, DEFAULT_OFFSET_LOG, appendix_offsets);
}

/* Builds one predefined table and compares it state by state. */
static void
compare_table(
	const char *name,
	const int8_t *shares,
	unsigned count,
	unsigned log,
	const struct zstd_state *expected)
{
	struct zstd_state cells[1U << DEFAULT_LENGTH_LOG];
	struct zstd_fse table;
	int16_t counts[SYMBOLS_MOST];
	unsigned at;
	int same;

	/* Builds it as the decoder does. */
	for (at = 0; at < count; at++)
		counts[at] = shares[at];
	table.cells = cells;
	zstd_build_fse(&table, counts, count, log);

	/* Every state has the symbol, the bits and the base listed. */
	for (at = 0; at < 1U << log; at++) {
		same = 0;
		if (cells[at].symbol == expected[at].symbol && cells[at].bits == expected[at].bits && cells[at].base == expected[at].base)
			same = 1;
		check(same, "state of the appendix", name);
	}
}

/* The compressed blocks of the frames written out by hand, cut and flipped. */
static void
test_block_mutations(void)
{
	/* Every length and every bit of each block. */
	mutate_frame("empty packed", packed_empty, sizeof(packed_empty), 100000);
	mutate_frame("no sequences", no_sequences_one, sizeof(no_sequences_one), 100000);
	mutate_frame("one sequence", one_sequence, sizeof(one_sequence), 100000);
	mutate_frame("overlapping match", overlapping, sizeof(overlapping), 100000);
	mutate_frame("repeat offsets", repeats, sizeof(repeats), 100000);
	mutate_frame("huffman one stream", huffman_one, sizeof(huffman_one), 100000);
	mutate_frame("huffman four streams", huffman_four, sizeof(huffman_four), 100000);
}

/*
 * Walks the blocks of a frame, decoding each, and before that gives every
 * compressed one to the decoder cut short and with bits flipped, from the
 * state the blocks before left.  At most most cuts and most flips a block.
 */
static void
mutate_frame(
	const char *name,
	const unsigned char *frame,
	size_t length,
	size_t most)
{
	static const size_t dictionary_bytes[] = { 0, 1, 2, 4 };
	struct zstd_tables *tables;
	struct zstd_history history;
	unsigned char *content;
	size_t at;
	size_t size;
	size_t capacity;
	size_t decoded;
	size_t compressed;
	size_t fields;
	size_t byte;
	uint64_t window;
	size_t limit;
	uint32_t header;
	unsigned descriptor;
	unsigned single;
	unsigned type;
	int last;
	int error;

	/* The frame header: the window, and the length of the rest of it. */
	descriptor = frame[4];
	single = (descriptor >> 5) & 1U;
	fields = descriptor >> 6;
	at = 5;
	window = 0;
	if (single == 0) {
		window = (uint64_t)1 << (10U + (frame[at] >> 3));
		window += (window >> 3) * (frame[at] & 7U);
		at++;
	}
	at += dictionary_bytes[descriptor & 3U];
	if (fields == 0)
		size = single;
	else
		size = (size_t)1 << fields;
	if (single != 0) {
		window = 0;
		for (byte = size; byte > 0; byte--)
			window = (window << 8) | frame[at + byte - 1U];
		if (size == 2U)
			window += 256U;
	}
	at += size;
	limit = ZSTD_BLOCK_MAX;
	if (window < limit)
		limit = (size_t)window;

	/* The tables and the output the blocks share. */
	capacity = 4U << 20;
	tables = zstd_tables_new();
	content = malloc(capacity);
	if (tables == NULL || content == NULL) {
		check(0, "memory for the mutations", name);
		return;
	}
	memset(&history, 0, sizeof(history));
	history.bytes = content;
	history.size = capacity;
	history.window = (size_t)window;

	/* Block after block. */
	decoded = 0;
	compressed = 0;
	for (last = 0; last == 0 && at + 3U <= length;) {
		header = frame[at] | ((uint32_t)frame[at + 1U] << 8) | ((uint32_t)frame[at + 2U] << 16);
		at += 3;
		last = (int)(header & 1U);
		type = (header >> 1) & 3U;
		size = header >> 3;
		if (history.made + ZSTD_BLOCK_MAX > capacity) {
			check(0, "content too long for the mutations", name);
			break;
		}
		if (type == 0) {
			memcpy(content + history.made, frame + at, size);
			history.made += size;
			at += size;
			continue;
		}
		if (type == 1U) {
			memset(content + history.made, frame[at], size);
			history.made += size;
			at += 1U;
			continue;
		}
		mutate_block(tables, &history, frame + at, size, limit, most, &decoded);
		error = zstd_block_decode(tables, &history, frame + at, size, limit);
		check(error == 0, "the whole block decodes", name);
		if (error != 0)
			break;
		compressed++;
		at += size;
	}

	printf("     blocks of %s: %zu compressed, %zu mutations still decode\n", name, compressed, decoded);
	zstd_tables_free(tables);
	free(content);
}

/* Decodes a block cut at each length and with each bit flipped. */
static void
mutate_block(
	struct zstd_tables *tables,
	const struct zstd_history *history,
	const unsigned char *block,
	size_t size,
	size_t limit,
	size_t most,
	size_t *decoded)
{
	unsigned char *flipped;
	size_t length;
	size_t bit;
	size_t step;

	/* Each length short of the whole, spread over the block. */
	step = size / most + 1U;
	for (length = 0; length < size; length += step)
		decode_alone(tables, history, block, length, limit, decoded);

	/* Each bit, spread the same way, on a step that reaches every place in a byte. */
	flipped = malloc(size + 1U);
	if (flipped == NULL) {
		check(0, "memory for the mutations", "flip");
		return;
	}
	memcpy(flipped, block, size);
	step = size * 8U / most + 1U;
	if (step % 2U == 0)
		step++;
	for (bit = 0; bit < size * 8U; bit += step) {
		flipped[bit / 8U] ^= (unsigned char)(1U << (bit % 8U));
		decode_alone(tables, history, flipped, size, limit, decoded);
		flipped[bit / 8U] ^= (unsigned char)(1U << (bit % 8U));
	}
	free(flipped);
}

/*
 * Decodes a block from a copy of the state, with the block and the output in
 * buffers of exactly their sizes.
 */
static void
decode_alone(
	const struct zstd_tables *tables,
	const struct zstd_history *history,
	const unsigned char *block,
	size_t size,
	size_t limit,
	size_t *decoded)
{
	struct zstd_tables *copy;
	struct zstd_history alone;
	unsigned char *exact;
	unsigned char *bytes;
	unsigned char *output;
	int error;

	/* The state the block starts from. */
	copy = malloc(sizeof(*copy));
	exact = malloc(size + 1U);
	output = malloc(history->made + limit + 1U);
	if (copy == NULL || exact == NULL || output == NULL) {
		check(0, "memory for the mutations", "copy");
		free(copy);
		free(exact);
		free(output);
		return;
	}
	memcpy(copy, tables, offsetof(struct zstd_tables, literals));
	copy->lengths.cells = copy->length_cells;
	copy->offsets.cells = copy->offset_cells;
	copy->matches.cells = copy->match_cells;

	/* Each of the block and the output ends where its buffer ends. */
	bytes = exact + 1;
	memcpy(bytes, block, size);
	alone = *history;
	alone.bytes = output + 1;
	alone.size = history->made + limit;
	memcpy(alone.bytes, history->bytes, history->made);

	/* Either an error or no more than the block may make. */
	error = zstd_block_decode(copy, &alone, bytes, size, limit);
	if (error == 0) {
		check(alone.made - history->made <= limit, "block within its limit", "mutation");
		(*decoded)++;
	}

	free(copy);
	free(exact);
	free(output);
}

/* Frames that decode, in pieces of several sizes. */
static void
test_vectors(void)
{
	static const struct vector vectors[] = {
		{ "empty single", empty_single, sizeof(empty_single), content_hello, 0 },
		{ "empty window", empty_window, sizeof(empty_window), content_hello, 0 },
		{ "rle two", rle_two, sizeof(rle_two), content_zeros, sizeof(content_zeros) },
		{ "size 1", size_one, sizeof(size_one), content_hello, 5 },
		{ "size 2", size_two, sizeof(size_two), content_letters, sizeof(content_letters) },
		{ "size 4", size_four, sizeof(size_four), content_hello, 5 },
		{ "size 8", size_eight, sizeof(size_eight), content_hello, 5 },
		{ "dictionary 0 in 1", dictionary_none_one, sizeof(dictionary_none_one), content_hello, 5 },
		{ "dictionary 0 in 2", dictionary_none_two, sizeof(dictionary_none_two), content_hello, 5 },
		{ "dictionary 0 in 4", dictionary_none_four, sizeof(dictionary_none_four), content_hello, 5 },
		{ "checksum", checksum_abc, sizeof(checksum_abc), content_abc, 3 },
		{ "unused bit", unused_bit, sizeof(unused_bit), content_hello, 5 },
		{ "skippable 3", skip_three, sizeof(skip_three), content_hello, 0 },
		{ "skippable 0", skip_none, sizeof(skip_none), content_hello, 0 },
		{ "window 2^27", window_limit, sizeof(window_limit), content_hello, 0 },
		{ "empty packed", packed_empty, sizeof(packed_empty), content_hello, 0 },
		{ "no sequences 1", no_sequences_one, sizeof(no_sequences_one), content_abc, 3 },
		{ "no sequences 2", no_sequences_two, sizeof(no_sequences_two), content_abc, 3 },
		{ "one sequence", one_sequence, sizeof(one_sequence), content_abcabc, 6 },
		{ "overlapping match", overlapping, sizeof(overlapping), content_overlap, sizeof(content_overlap) },
		{ "repeat offsets", repeats, sizeof(repeats), content_repeats, 28 },
		{ "huffman one stream", huffman_one, sizeof(huffman_one), content_huffman_one, sizeof(content_huffman_one) },
		{ "huffman four streams", huffman_four, sizeof(huffman_four), content_huffman_four, sizeof(content_huffman_four) }
	};
	static const size_t in_steps[] = { 1, 3, 0 };
	static const size_t out_steps[] = { 1, 1000, 0 };
	static unsigned char out[140000];
	ZSTD_DStream *stream;
	struct run run;
	size_t at;
	unsigned in;
	unsigned step;
	int same;

	/* Each frame in each combination of pieces. */
	for (at = 0; at < sizeof(vectors) / sizeof(vectors[0]); at++) {
		for (in = 0; in < 3U; in++) {
			for (step = 0; step < 3U; step++) {
				stream = ZSTD_createDStream();
				run_stream(stream, vectors[at].frame, vectors[at].frame_length, in_steps[in], out, sizeof(out), out_steps[step], &run);
				check(run.code == 0, "T3 result 0", vectors[at].name);
				check(run.frames == 1, "T3 one frame", vectors[at].name);
				check(run.used == vectors[at].frame_length, "T3 all used", vectors[at].name);
				check(run.made == vectors[at].content_length, "T3 length", vectors[at].name);
				same = run.made == vectors[at].content_length && memcmp(out, vectors[at].content, run.made) == 0;
				check(same, "T3 content", vectors[at].name);
				check(!run.stuck, "T3 moves", vectors[at].name);
				ZSTD_freeDStream(stream);
			}
		}
	}
}

/* Frames one after another, with skippable ones between. */
static void
test_frames(void)
{
	static const size_t steps[] = { 1, 7, 0 };
	unsigned char bytes[128];
	unsigned char out[64];
	ZSTD_DStream *stream;
	struct run run;
	size_t length;
	unsigned at;
	int same;

	/* "hello", a skippable frame, "abc" and another skippable frame. */
	length = 0;
	memcpy(bytes + length, size_one, sizeof(size_one));
	length += sizeof(size_one);
	memcpy(bytes + length, skip_three, sizeof(skip_three));
	length += sizeof(skip_three);
	memcpy(bytes + length, checksum_abc, sizeof(checksum_abc));
	length += sizeof(checksum_abc);
	memcpy(bytes + length, skip_none, sizeof(skip_none));
	length += sizeof(skip_none);

	/* Each frame ends with 0 and the next begins at the next call. */
	for (at = 0; at < 3U; at++) {
		stream = ZSTD_createDStream();
		run_stream(stream, bytes, length, steps[at], out, sizeof(out), steps[at], &run);
		check(run.code == 0, "T4 result", "frames");
		check(run.frames == 4, "T4 count", "frames");
		same = run.made == 8 && memcmp(out, "helloabc", 8) == 0;
		check(same, "T4 content", "frames");
		ZSTD_freeDStream(stream);
	}
}

/* Every refused case of the format and of the limits. */
static void
test_refusals(void)
{
	static const struct refusal refusals[] = {
		{ "magic", bad_magic, sizeof(bad_magic), ZSTD_error_prefix_unknown, 0 },
		{ "reserved bit", bad_reserved, sizeof(bad_reserved), ZSTD_error_frameParameter_unsupported, 0 },
		{ "block type 3", bad_type, sizeof(bad_type), ZSTD_error_corruption_detected, 0 },
		{ "raw block larger than window", bad_raw_size, sizeof(bad_raw_size), ZSTD_error_corruption_detected, 0 },
		{ "repeated block larger than window", bad_rle_size, sizeof(bad_rle_size), ZSTD_error_corruption_detected, 0 },
		{ "compressed block over 128 KB", bad_packed_size, sizeof(bad_packed_size), ZSTD_error_corruption_detected, 0 },
		{ "compressed block of 0", bad_packed_empty, sizeof(bad_packed_empty), ZSTD_error_corruption_detected, 0 },
		{ "dictionary", bad_dictionary, sizeof(bad_dictionary), ZSTD_error_dictionary_wrong, 0 },
		{ "window 2^28", bad_window_28, sizeof(bad_window_28), ZSTD_error_frameParameter_windowTooLarge, 0 },
		{ "window over 2^27", bad_window_27, sizeof(bad_window_27), ZSTD_error_frameParameter_windowTooLarge, 0 },
		{ "window 2^41", bad_window_41, sizeof(bad_window_41), ZSTD_error_frameParameter_windowTooLarge, 0 },
		{ "single segment too large", bad_window_single, sizeof(bad_window_single), ZSTD_error_frameParameter_windowTooLarge, 0 },
		{ "more than the content size", bad_size_small, sizeof(bad_size_small), ZSTD_error_corruption_detected, 0 },
		{ "second block over the content size", bad_size_blocks, sizeof(bad_size_blocks), ZSTD_error_corruption_detected, 2 },
		{ "less than the content size", bad_size_large, sizeof(bad_size_large), ZSTD_error_corruption_detected, 5 },
		{ "checksum", bad_checksum, sizeof(bad_checksum), ZSTD_error_checksum_wrong, 3 },
		{ "tree used again before one", bad_no_tree, sizeof(bad_no_tree), ZSTD_error_corruption_detected, 0 },
		{ "tables used again before any", bad_no_tables, sizeof(bad_no_tables), ZSTD_error_corruption_detected, 0 },
		{ "reserved bit of the modes", bad_modes_bit, sizeof(bad_modes_bit), ZSTD_error_corruption_detected, 0 },
		{ "match before the output", bad_far, sizeof(bad_far), ZSTD_error_corruption_detected, 0 },
		{ "distance 0", bad_zero, sizeof(bad_zero), ZSTD_error_corruption_detected, 0 },
		{ "sequence bits left", bad_bits_left, sizeof(bad_bits_left), ZSTD_error_corruption_detected, 0 },
		{ "sequence bits short", bad_bits_short, sizeof(bad_bits_short), ZSTD_error_corruption_detected, 0 },
		{ "sequence stream of 0", bad_bits_zero, sizeof(bad_bits_zero), ZSTD_error_corruption_detected, 0 },
		{ "literals short", bad_literals_short, sizeof(bad_literals_short), ZSTD_error_corruption_detected, 0 },
		{ "output past the window", bad_output_long, sizeof(bad_output_long), ZSTD_error_corruption_detected, 0 },
		{ "code out of range", bad_code, sizeof(bad_code), ZSTD_error_corruption_detected, 0 },
		{ "weights not a power of 2", bad_weights_sum, sizeof(bad_weights_sum), ZSTD_error_corruption_detected, 0 },
		{ "no pair of weight 1", bad_weights_pair, sizeof(bad_weights_pair), ZSTD_error_corruption_detected, 0 },
		{ "weights all 0", bad_weights_none, sizeof(bad_weights_none), ZSTD_error_corruption_detected, 0 },
		{ "tree of 12 bits", bad_weights_deep, sizeof(bad_weights_deep), ZSTD_error_corruption_detected, 0 },
		{ "huffman bits left", bad_huffman_left, sizeof(bad_huffman_left), ZSTD_error_corruption_detected, 0 },
		{ "huffman bits short", bad_huffman_short, sizeof(bad_huffman_short), ZSTD_error_corruption_detected, 0 },
		{ "literals over 128 KB", bad_literals_long, sizeof(bad_literals_long), ZSTD_error_corruption_detected, 0 }
	};
	static const size_t steps[] = { 1, 0 };
	unsigned char out[64];
	ZSTD_DStream *stream;
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	ZSTD_ErrorCode error;
	struct run run;
	const char *name;
	size_t at;
	size_t code;
	unsigned step;
	int named;

	/* Each case in one piece and a byte at a time. */
	for (at = 0; at < sizeof(refusals) / sizeof(refusals[0]); at++) {
		for (step = 0; step < 2U; step++) {
			stream = ZSTD_createDStream();
			run_stream(stream, refusals[at].frame, refusals[at].length, steps[step], out, sizeof(out), steps[step], &run);
			error = ZSTD_getErrorCode(run.code);
			check(error == refusals[at].error, "T5 error", refusals[at].name);
			check(run.made <= refusals[at].made_most, "T5 bytes given", refusals[at].name);

			/* The error stays, even for good input. */
			input.src = size_one;
			input.size = sizeof(size_one);
			input.pos = 0;
			output.dst = out;
			output.size = sizeof(out);
			output.pos = 0;
			code = ZSTD_decompressStream(stream, &output, &input);
			check(code == run.code, "T5 sticky", refusals[at].name);
			check(input.pos == 0, "T5 nothing read after an error", refusals[at].name);

			/* It has a name. */
			name = ZSTD_getErrorName(code);
			named = name != NULL && name[0] != '\0';
			check(named, "T5 name", refusals[at].name);
			ZSTD_freeDStream(stream);
		}
	}
}

/* The window limit a caller sets, and what the calls report. */
static void
test_parameters(void)
{
	static const unsigned char kilobyte_more[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x01, 0x01, 0x00, 0x00 };
	static const unsigned char single_1025[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x60, 0x01, 0x03, 0x0b, 0x20, 0x00, 'A' };
	unsigned char out[2048];
	ZSTD_DStream *stream;
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	ZSTD_ErrorCode error;
	struct run run;
	const char *name;
	size_t code;
	unsigned bad;

	/* Values outside 10 to 27, and a parameter there is none of. */
	stream = ZSTD_createDStream();
	code = ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 9);
	error = ZSTD_getErrorCode(code);
	check(error == ZSTD_error_parameter_outOfBound, "parameter", "9");
	code = ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 28);
	error = ZSTD_getErrorCode(code);
	check(error == ZSTD_error_parameter_outOfBound, "parameter", "28");
	code = ZSTD_DCtx_setParameter(stream, (ZSTD_dParameter)101, 20);
	error = ZSTD_getErrorCode(code);
	check(error == ZSTD_error_parameter_unsupported, "parameter", "unknown");

	/* A limit of 1 KB takes a 1 KB window and refuses 1 KB and 128 bytes. */
	code = ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 10);
	check(code == 0, "parameter", "10");
	run_stream(stream, empty_window, sizeof(empty_window), 0, out, sizeof(out), 0, &run);
	check(run.code == 0, "T5 window limit", "1 KB passes");
	code = ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 11);
	check(code == 0, "parameter", "after a frame");
	code = ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 10);
	check(code == 0, "parameter", "back to 10");
	run_stream(stream, kilobyte_more, sizeof(kilobyte_more), 0, out, sizeof(out), 0, &run);
	error = ZSTD_getErrorCode(run.code);
	check(error == ZSTD_error_frameParameter_windowTooLarge, "T5 window limit", "1 KB and 128");
	ZSTD_freeDStream(stream);

	/* A single segment's window is its content size. */
	stream = ZSTD_createDStream();
	ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 10);
	run_stream(stream, single_1025, sizeof(single_1025), 0, out, sizeof(out), 0, &run);
	error = ZSTD_getErrorCode(run.code);
	check(error == ZSTD_error_frameParameter_windowTooLarge, "T5 window limit", "single segment of 1025");
	ZSTD_freeDStream(stream);

	/* Not in the middle of a frame; the stream is not spoilt by that. */
	stream = ZSTD_createDStream();
	input.src = size_one;
	input.size = 7;
	input.pos = 0;
	output.dst = out;
	output.size = sizeof(out);
	output.pos = 0;
	code = ZSTD_decompressStream(stream, &output, &input);
	bad = ZSTD_isError(code);
	check(code != 0 && bad == 0, "parameter", "first part of a frame");
	code = ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, 20);
	bad = ZSTD_isError(code);
	check(bad != 0, "parameter", "mid-frame");
	input.size = sizeof(size_one);
	code = ZSTD_decompressStream(stream, &output, &input);
	check(code == 0, "parameter", "the frame goes on");
	ZSTD_freeDStream(stream);

	/* What is no error, and nothing to free. */
	bad = ZSTD_isError(0);
	check(bad == 0, "names", "0 is no error");
	error = ZSTD_getErrorCode(131072);
	check(error == ZSTD_error_no_error, "names", "a size");
	name = ZSTD_getErrorName(0);
	check(name != NULL, "names", "name of 0");
	code = ZSTD_freeDStream(NULL);
	check(code == 0, "names", "free NULL");
}

/* Whole frames held in memory. */
static void
test_one_shot(void)
{
	static unsigned char out[140000];
	unsigned char bytes[64];
	ZSTD_ErrorCode error;
	size_t length;
	size_t code;
	int same;

	/* Two frames make their content together. */
	memcpy(bytes, size_one, sizeof(size_one));
	memcpy(bytes + sizeof(size_one), checksum_abc, sizeof(checksum_abc));
	length = sizeof(size_one) + sizeof(checksum_abc);
	code = ZSTD_decompress(out, 8, bytes, length);
	same = code == 8 && memcmp(out, "helloabc", 8) == 0;
	check(same, "one shot", "two frames");

	/* Room too small, input cut short, nothing at all. */
	code = ZSTD_decompress(out, 7, bytes, length);
	error = ZSTD_getErrorCode(code);
	check(error == ZSTD_error_dstSize_tooSmall, "one shot", "7 bytes of room");
	code = ZSTD_decompress(out, 8, bytes, length - 1);
	error = ZSTD_getErrorCode(code);
	check(error == ZSTD_error_srcSize_wrong, "one shot", "cut");
	code = ZSTD_decompress(out, 8, bytes, 0);
	check(code == 0, "one shot", "no input");
	code = ZSTD_decompress(NULL, 0, empty_single, sizeof(empty_single));
	check(code == 0, "one shot", "empty without room");
	code = ZSTD_decompress(out, 100, rle_two, sizeof(rle_two));
	error = ZSTD_getErrorCode(code);
	check(error == ZSTD_error_dstSize_tooSmall, "one shot", "repeated block without room");
	code = ZSTD_decompress(out, sizeof(out), rle_two, sizeof(rle_two));
	check(code == sizeof(content_zeros), "one shot", "repeated blocks");
	code = ZSTD_decompress(out, sizeof(out), bad_magic, sizeof(bad_magic));
	error = ZSTD_getErrorCode(code);
	check(error == ZSTD_error_prefix_unknown, "one shot", "magic");
}

/* Every truncation of the hand-written frames: no 0, no error, and a prefix of the content. */
static void
test_cuts(void)
{
	static const struct vector vectors[] = {
		{ "rle two", rle_two, sizeof(rle_two), content_zeros, sizeof(content_zeros) },
		{ "size 2", size_two, sizeof(size_two), content_letters, sizeof(content_letters) },
		{ "size 8", size_eight, sizeof(size_eight), content_hello, 5 },
		{ "dictionary 0 in 4", dictionary_none_four, sizeof(dictionary_none_four), content_hello, 5 },
		{ "checksum", checksum_abc, sizeof(checksum_abc), content_abc, 3 },
		{ "skippable 3", skip_three, sizeof(skip_three), content_hello, 0 }
	};
	static unsigned char out[140000];
	ZSTD_DStream *stream;
	struct run run;
	unsigned char *piece;
	size_t at;
	size_t length;
	unsigned bad;
	int same;

	/* Each length gets a block of exactly that size, so a read beyond it is seen. */
	for (at = 0; at < sizeof(vectors) / sizeof(vectors[0]); at++) {
		for (length = 0; length < vectors[at].frame_length; length++) {
			piece = malloc(length + 1);
			memcpy(piece, vectors[at].frame, length);
			stream = ZSTD_createDStream();
			run_stream(stream, piece, length, 0, out, sizeof(out), 0, &run);
			bad = ZSTD_isError(run.code);
			check(run.code != 0 && bad == 0, "T7 cut wants more", vectors[at].name);
			same = run.made <= vectors[at].content_length && memcmp(out, vectors[at].content, run.made) == 0;
			check(same, "T7 prefix", vectors[at].name);
			ZSTD_freeDStream(stream);
			free(piece);
		}
	}
}

/* Each allocation in turn fails: the decoder reports it and leaves nothing behind. */
static void
test_memory(void)
{
	static unsigned char out[140000];
	static const unsigned char *const frames[] = { rle_two, packed_empty };
	static const size_t lengths[] = { sizeof(rle_two), sizeof(packed_empty) };
	ZSTD_DStream *stream;
	ZSTD_ErrorCode error;
	struct run run;
	size_t held;
	unsigned which;
	long turn;
	int done;

	/* Fails the first allocation, then the second, until one run makes none fail. */
	for (which = 0; which < 2U; which++) {
		done = 0;
		for (turn = 0; turn < 20 && !done; turn++) {
			held = live_bytes;
			allowed = turn;
			stream = ZSTD_createDStream();
			if (stream != NULL) {
				run_stream(stream, frames[which], lengths[which], 0, out, sizeof(out), 0, &run);
				error = ZSTD_getErrorCode(run.code);
				if (error != ZSTD_error_memory_allocation)
					done = 1;
				ZSTD_freeDStream(stream);
			}

			/* What was still allowed tells whether a failure happened. */
			if (allowed > 0)
				done = 1;
			allowed = -1;
			check(live_bytes == held, "T8 nothing left", "allocation failure");
		}

		check(done, "T8 ends", "allocation failure");
		check(turn > 1, "T8 fails at least once", "allocation failure");
	}
}

/*
 * A block that is exactly 128 KB packed (raw literals of 131068 bytes) and one
 * that makes exactly 128 KB (131072 repeated literals), in a window of 256 KB.
 */
static void
test_full_blocks(void)
{
	static unsigned char frame[131072 + 16];
	static unsigned char out[140000];
	static unsigned char expected[131072];
	static const unsigned char repeated[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x40, 0x2d, 0x00, 0x00, 0x0d, 0x00, 0x20, 'z', 0x00 };
	static const unsigned char start[] = { 0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x40, 0x05, 0x00, 0x10, 0xcc, 0xff, 0x1f };
	ZSTD_DStream *stream;
	struct run run;
	size_t at;
	int same;

	/* The literals are a counting pattern, so that a misplaced byte shows. */
	for (at = 0; at < 131068; at++)
		expected[at] = (unsigned char)(at * 7 + (at >> 8));
	memcpy(frame, start, sizeof(start));
	memcpy(frame + sizeof(start), expected, 131068);
	frame[sizeof(start) + 131068] = 0x00;
	stream = ZSTD_createDStream();
	run_stream(stream, frame, sizeof(start) + 131068 + 1, 4096, out, sizeof(out), 0, &run);
	same = run.code == 0 && run.made == 131068 && memcmp(out, expected, 131068) == 0;
	check(same, "T3 block of 128 KB", "raw literals");
	ZSTD_freeDStream(stream);

	/* A block of exactly 128 KB of output. */
	memset(expected, 'z', sizeof(expected));
	stream = ZSTD_createDStream();
	run_stream(stream, repeated, sizeof(repeated), 1, out, sizeof(out), 0, &run);
	same = run.code == 0 && run.made == 131072 && memcmp(out, expected, 131072) == 0;
	check(same, "T3 block of 128 KB", "repeated literals");
	ZSTD_freeDStream(stream);
}

/* Random bytes as the content of a compressed block: no crash, no endless run. */
static void
test_random_blocks(void)
{
	static unsigned char frame[1100];
	static unsigned char out[4096];
	ZSTD_DStream *stream;
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	uint32_t seed;
	uint32_t header;
	size_t size;
	size_t at;
	size_t code;
	unsigned turn;

	/* A fixed seed: the same blocks every time. */
	seed = 2463534242U;
	for (turn = 0; turn < 20000U; turn++) {
		seed ^= seed << 13;
		seed ^= seed >> 17;
		seed ^= seed << 5;
		size = 1U + seed % 64U;
		if (turn % 7U == 0)
			size = 1U + seed % 900U;

		/* A window of 1 KB and one last compressed block of that size. */
		header = (uint32_t)size << 3 | 5U;
		memcpy(frame, "\x28\xb5\x2f\xfd\x00\x00", 6);
		frame[6] = (unsigned char)header;
		frame[7] = (unsigned char)(header >> 8);
		frame[8] = (unsigned char)(header >> 16);
		for (at = 0; at < size; at++) {
			seed ^= seed << 13;
			seed ^= seed >> 17;
			seed ^= seed << 5;
			frame[9 + at] = (unsigned char)(seed >> 11);
		}

		/* Every other one starts as a Huffman or sequence block would. */
		if (turn % 2U == 0)
			frame[9] = (unsigned char)((frame[9] & 0xfcU) | 2U);
		if (turn % 4U == 1U) {
			frame[9] = 0x00;
			frame[10] = (unsigned char)(1U + (turn % 5U));
			frame[11] &= 0xfcU;
		}

		/* One call reads the whole frame: the room is larger than the window. */
		stream = ZSTD_createDStream();
		input.src = frame;
		input.size = 9 + size;
		input.pos = 0;
		output.dst = out;
		output.size = sizeof(out);
		output.pos = 0;
		code = ZSTD_decompressStream(stream, &output, &input);
		ZSTD_freeDStream(stream);
		check(code != 0 || output.pos <= 1024, "T6 result", "random block");
		check(output.pos <= 1024, "T6 output within the window", "random block");
	}
}

/* Decodes each frame of a list and compares. */
static int
mode_pairs(
	char **argv)
{
	static char frame_name[4096];
	static char expected_name[4096];
	ZSTD_DStream *stream;
	struct run run;
	unsigned char *frame;
	unsigned char *expected;
	unsigned char *out;
	FILE *list;
	size_t frame_length;
	size_t expected_length;
	unsigned long step;
	unsigned long count;
	int same;
	int fields;

	/* Reads a line at a time. */
	list = fopen(argv[2], "r");
	if (list == NULL) {
		perror(argv[2]);
		return 2;
	}
	count = 0;
	for (;;) {
		fields = fscanf(list, "%4095s %4095s %lu", frame_name, expected_name, &step);
		if (fields != 3)
			break;
		frame = read_file(frame_name, &frame_length);
		expected = read_file(expected_name, &expected_length);
		out = malloc(expected_length + 1);
		stream = ZSTD_createDStream();
		run_stream(stream, frame, frame_length, (size_t)step, out, expected_length, 0, &run);
		same = run.code == 0 && run.used == frame_length && run.made == expected_length;
		if (same && expected_length != 0)
			same = memcmp(out, expected, expected_length) == 0;
		check(same, "T2 decoded", frame_name);
		ZSTD_freeDStream(stream);
		free(out);
		free(expected);
		free(frame);
		count++;
		if (failures > 10)
			break;
	}
	fclose(list);

	/* Reports how it went. */
	if (failures != 0 || count == 0)
		return 1;

	/* Succeeded: every frame matched. */
	printf("%lu frames: PASS\n", count);
	return 0;
}

/* Flips each bit of a frame in turn: no crash, and no success with other content. */
static int
mode_flip(
	char **argv)
{
	ZSTD_DStream *stream;
	struct run run;
	unsigned char *bytes;
	unsigned char *expected;
	unsigned char *out;
	unsigned char *piece;
	size_t length;
	size_t expected_length;
	size_t bit;
	size_t parts;
	clock_t started;
	double seconds;
	double worst;
	unsigned long taken;
	unsigned long succeeded;

	/* Reads the frame and what it gives unflipped. */
	bytes = read_file(argv[2], &length);
	expected = read_file(argv[3], &expected_length);
	out = malloc(expected_length + 1024);
	parts = (size_t)strtoul(argv[5], NULL, 10);
	worst = 0;
	taken = 0;
	succeeded = 0;

	/* Each bit of this part in a block of exactly the frame's size. */
	for (bit = (size_t)strtoul(argv[4], NULL, 10); bit < length * 8; bit += parts) {
		piece = malloc(length);
		memcpy(piece, bytes, length);
		piece[bit / 8] ^= (unsigned char)(1U << (bit % 8));
		stream = ZSTD_createDStream();
		started = clock();
		run_stream(stream, piece, length, 3, out, expected_length + 1024, 0, &run);
		seconds = (double)(clock() - started) / CLOCKS_PER_SEC;
		if (seconds > worst)
			worst = seconds;
		check(!run.stuck, "T4 moves", argv[2]);

		/* A frame that ended with success must have made what the unflipped one does. */
		if (run.frames >= 1) {
			succeeded++;
			check(run.made >= expected_length && memcmp(out, expected, expected_length) == 0, "T4 changed content accepted", argv[2]);
		}
		ZSTD_freeDStream(stream);
		free(piece);
		taken++;
		if (failures > 10)
			break;
	}

	free(bytes);
	free(expected);
	free(out);
	check(worst < 2.0, "T4 time", argv[2]);

	/* Reports how it went. */
	if (failures != 0)
		return 1;

	/* Succeeded: every flip behaved. */
	printf("%lu flips, %lu still whole, worst %.3f s: PASS\n", taken, succeeded, worst);
	return 0;
}

/* --blocks: each compressed block of a frame alone, cut and flipped. */
static int
mode_blocks(
	char **argv)
{
	unsigned char *frame;
	size_t length;

	/* The frame. */
	frame = read_file(argv[2], &length);
	if (frame == NULL)
		return 2;

	/* At most this many cuts and flips of each block. */
	mutate_frame(argv[2], frame, length, 3000);
	free(frame);
	if (failures != 0)
		return 1;

	/* Succeeded: no mutation made the decoder do more than it may. */
	return 0;
}

/* Times ten decodings of a frame held in memory and reports the median speed. */
static int
mode_time(
	char **argv)
{
	unsigned char *bytes;
	unsigned char *out;
	size_t length;
	size_t capacity;
	size_t made;
	double times[10];
	double middle;
	double swap;
	clock_t started;
	int turn;
	int at;
	unsigned error;

	/* Room for a few tens of megabytes. */
	bytes = read_file(argv[2], &length);
	capacity = (size_t)64 << 20;
	out = malloc(capacity);
	made = 0;

	/* Ten runs. */
	for (turn = 0; turn < 10; turn++) {
		started = clock();
		made = ZSTD_decompress(out, capacity, bytes, length);
		times[turn] = (double)(clock() - started) / CLOCKS_PER_SEC;
		error = ZSTD_isError(made);
		if (error != 0) {
			printf("failed\n");
			return 1;
		}
	}

	/* The median is the mean of the fifth and sixth of the sorted times. */
	for (turn = 0; turn < 10; turn++) {
		for (at = turn + 1; at < 10; at++) {
			if (times[at] < times[turn]) {
				swap = times[at];
				times[at] = times[turn];
				times[turn] = swap;
			}
		}
	}
	middle = (times[4] + times[5]) / 2;
	printf("decoded %lu bytes from %lu: %.1f MB/s\n", (unsigned long)made, (unsigned long)length, (double)made / 1e6 / middle);
	free(out);
	free(bytes);

	/* Succeeded: the speed is reported. */
	return 0;
}

/* Reads a whole file. */
static unsigned char *
read_file(
	const char *path,
	size_t *length)
{
	unsigned char *bytes;
	FILE *file;
	long end;
	size_t got;

	/* Finds the size and reads it all. */
	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}
	fseek(file, 0, SEEK_END);
	end = ftell(file);
	fseek(file, 0, SEEK_SET);
	bytes = malloc((size_t)end + 1);
	got = fread(bytes, 1, (size_t)end, file);
	fclose(file);
	if (got != (size_t)end) {
		fprintf(stderr, "%s: short read\n", path);
		exit(2);
	}

	/* Succeeded: the bytes of the file. */
	*length = got;
	return bytes;
}

/* Decodes a file in pieces into a file; 0 when the whole input made whole frames. */
static int
mode_stream(
	char **argv)
{
	static unsigned char chunk[65536];
	ZSTD_DStream *stream;
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	const char *name;
	unsigned char *bytes;
	FILE *file;
	size_t length;
	size_t in_step;
	size_t out_step;
	size_t piece;
	size_t code;
	size_t before_in;
	int window;
	unsigned error;

	/* Reads the arguments and the input. */
	in_step = (size_t)strtoul(argv[4], NULL, 10);
	out_step = (size_t)strtoul(argv[5], NULL, 10);
	window = atoi(argv[6]);
	if (out_step == 0 || out_step > sizeof(chunk))
		out_step = sizeof(chunk);
	bytes = read_file(argv[2], &length);
	if (strcmp(argv[3], "-") == 0)
		file = stdout;
	else
		file = fopen(argv[3], "wb");
	if (file == NULL) {
		perror(argv[3]);
		return 2;
	}

	/* Counts what the library holds from here. */
	live_peak = live_bytes;
	stream = ZSTD_createDStream();
	if (window != 0)
		ZSTD_DCtx_setParameter(stream, ZSTD_d_windowLogMax, window);

	input.src = bytes;
	input.size = 0;
	input.pos = 0;
	code = 1;

	/* Decodes and writes each piece as it comes. */
	for (;;) {
		if (input.pos == input.size && input.size < length) {
			piece = length - input.size;
			if (in_step != 0 && piece > in_step)
				piece = in_step;
			input.size += piece;
		}

		output.dst = chunk;
		output.size = out_step;
		output.pos = 0;
		before_in = input.pos;
		code = ZSTD_decompressStream(stream, &output, &input);
		error = ZSTD_isError(code);
		if (error != 0)
			break;
		fwrite(chunk, 1, output.pos, file);

		/* The end of the input after a frame, or nothing more moving. */
		if (code == 0 && input.pos == length)
			break;
		if (code != 0 && output.pos == 0 && input.pos == before_in && input.size == length)
			break;
	}

	if (file == stdout)
		fflush(file);
	else
		fclose(file);
	ZSTD_freeDStream(stream);
	free(bytes);
	fprintf(stderr, "peak %lu\n", (unsigned long)live_peak);

	/* Reports a stream that did not end well. */
	if (code != 0) {
		name = ZSTD_getErrorName(code);
		fprintf(stderr, "failed: %s (%lu)\n", error != 0 ? name : "input ended early", (unsigned long)code);
		return 1;
	}

	/* Succeeded: the file was decoded whole. */
	return 0;
}

/* Truncates the input at every length: no 0, no error, and a prefix of the expected content. */
static int
mode_cut(
	char **argv)
{
	ZSTD_DStream *stream;
	struct run run;
	unsigned char *bytes;
	unsigned char *expected;
	unsigned char *out;
	unsigned char *piece;
	size_t length;
	size_t expected_length;
	size_t cut;
	unsigned error;

	/* Reads the frame and what it must give. */
	bytes = read_file(argv[2], &length);
	expected = read_file(argv[3], &expected_length);
	out = malloc(expected_length + 1);

	/* Each length in a block of exactly that size. */
	for (cut = 0; cut < length; cut++) {
		piece = malloc(cut + 1);
		memcpy(piece, bytes, cut);
		stream = ZSTD_createDStream();
		run_stream(stream, piece, cut, 0, out, expected_length, 0, &run);
		error = ZSTD_isError(run.code);
		check(run.code != 0 && error == 0, "T7 cut wants more", argv[2]);
		check(run.made <= expected_length && memcmp(out, expected, run.made) == 0, "T7 prefix", argv[2]);
		ZSTD_freeDStream(stream);
		free(piece);
		if (failures != 0)
			break;
	}

	free(bytes);
	free(expected);
	free(out);

	/* Reports how it went. */
	if (failures != 0)
		return 1;

	/* Succeeded: every cut behaved. */
	printf("%lu cuts: PASS\n", (unsigned long)length);
	return 0;
}
