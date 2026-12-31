/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Brotli decoder of libbrotli (brotli.c): the compressed data format of RFC 7932,
 * decoded all at once into a buffer the caller holds, or piece by piece by the core that
 * stream.c drives.  The data of the format that cannot be computed (the
 * static dictionary, the bit depths of its words and the word transformations) is the committed
 * dictionary.c, made from the RFC by tools/gen-brotli-dict.py.
 *
 * It depends on the C library only (malloc, memcpy) and on the types of
 * <brotli/types.h>, so that a host test can link it alone.
 */

#ifndef KEILAND_LIBBROTLI_BROTLI_H
#define KEILAND_LIBBROTLI_BROTLI_H

#include <brotli/types.h>

#include <stddef.h>

/* Why the core stopped, besides an errno value. */
#define BROTLI_CORE_DONE	0
#define BROTLI_CORE_INPUT	(-1)
#define BROTLI_CORE_OUTPUT	(-2)

/*
 * One of the 121 word transformations of the static dictionary: the bytes put
 * before the word, what is done to the word, and the bytes put after it.
 * The kind is 0 for the word as it is, 1 for the first letter turned to upper
 * case, 2 for every letter turned to upper case, 3 to 11 for the word without
 * its first 1 to 9 bytes, and 12 to 20 for the word without its last 1 to 9
 * bytes.
 */
struct brotli_transform {
	const unsigned char *prefix;
	unsigned char prefix_length;
	unsigned char kind;
	const unsigned char *suffix;
	unsigned char suffix_length;
};

/* The static dictionary (122784 bytes: the words of each length from 4 to 24, one length after another). */
extern const unsigned char brotli_dictionary[122784];

/* How many bits of a word number choose a word of each length (the length has 2 to the power of that many words). */
extern const unsigned char brotli_dictionary_bits[25];

/* The word transformations. */
extern const struct brotli_transform brotli_transforms[121];

/*
 * Decodes a whole Brotli stream into out, which holds out_size bytes.
 *
 * Returns 0 when the stream ends properly, with *out_length the bytes
 * written and *in_used the bytes of in the stream took (what follows them is
 * not read).  Returns EINVAL for a damaged stream, one that ends early, or
 * one whose output would pass out_size, and ENOMEM when memory for the
 * decoder's tables is not to be had.  After an error the bytes written to out
 * mean nothing.
 */
int brotli_decode(const unsigned char *in, size_t in_size, unsigned char *out, size_t out_size, size_t *out_length, size_t *in_used);

/* The memory a decoder takes when its caller gives no functions: malloc and free. */
void *brotli_default_get(void *opaque, size_t size);
void brotli_default_give(void *opaque, void *address);

/*
 * The core of the decoder.  It is given input and output and run; it stops
 * with BROTLI_CORE_INPUT or BROTLI_CORE_OUTPUT and goes on from there when run
 * again with more.
 */
struct brotli_state;

int brotli_state_create(struct brotli_state **made, brotli_alloc_func get, brotli_free_func give, void *opaque);
void brotli_state_destroy(struct brotli_state *state);

/* Points the core at the input that has not been taken; final: no more follows.  The bits it already holds stay. */
void brotli_state_input(struct brotli_state *state, const unsigned char *in, size_t size, int final);

/* Tells how many bytes of that input the core took (whole bytes still in its accumulator count as taken). */
size_t brotli_state_taken(const struct brotli_state *state);

/* Tells how many whole bytes of the accumulator are left when the stream is done. */
size_t brotli_state_left(const struct brotli_state *state);

/* Points the core at its output: position bytes of out are what it made last. */
void brotli_state_output(struct brotli_state *state, unsigned char *out, size_t size, size_t position);
size_t brotli_state_made(const struct brotli_state *state);

/* The window in bytes, 0 until the stream's first bits are read. */
size_t brotli_state_window(const struct brotli_state *state);

/* Runs the core: BROTLI_CORE_DONE, BROTLI_CORE_INPUT, BROTLI_CORE_OUTPUT, EINVAL or ENOMEM. */
int brotli_state_run(struct brotli_state *state);

#endif
