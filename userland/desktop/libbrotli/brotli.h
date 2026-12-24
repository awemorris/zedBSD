/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Brotli decoder of libbrotli (brotli.c): the compressed data format of RFC 7932,
 * decoded all at once into a buffer the caller holds.  It is written from the
 * RFC's text, except for the building and the reading of the prefix codes,
 * which are altered from puff.c of zlib; the two functions that read the code
 * lengths of a complex prefix code (brotli_read_length_code and
 * brotli_read_complex_code), which follow the Brotli library 1.1.0; and the
 * change of letters to upper case and the undoing of the move-to-front
 * transform, which are adapted from the RFC's own code.  brotli.c holds their
 * notices.  The static tables of the format (the dictionary, the word
 * transformations and the context lookup tables) are the committed dict.c,
 * made from the RFC by tools/gen-brotli-dict.py.
 *
 * It depends on the C library only (malloc, memcpy), so that a host test can
 * link it alone.
 */

#ifndef KEILAND_LIBBROTLI_BROTLI_H
#define KEILAND_LIBBROTLI_BROTLI_H

#include <stddef.h>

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

/* The three lookup tables (Lut0, Lut1, Lut2) the literal context modes compute a context number with. */
extern const unsigned char brotli_context_lut[3][256];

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

#endif
