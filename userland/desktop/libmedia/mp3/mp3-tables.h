/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The numeric tables of MPEG audio Layer III (mp3-tables.c names their source). */

#ifndef LIBMEDIA_MP3_TABLES_H
#define LIBMEDIA_MP3_TABLES_H

#include <stddef.h>
#include <stdint.h>

/* The Huffman tables are numbered up to 24. */
#define MP3_CODEBOOKS		25U

/* One code of a Huffman table: its bits, right-aligned, and how many. */
struct mp3_code {
	uint16_t code;
	uint8_t bits;
};

/* A Huffman table of pairs: the codes of side by side values, row x, column y. */
struct mp3_codebook {
	const struct mp3_code *codes;
	unsigned side;
};

/* What a table_select names: the Huffman table (-1 for none) and the linbits. */
struct mp3_select {
	int table;
	unsigned linbits;
};

extern const struct mp3_codebook mp3_codebooks[MP3_CODEBOOKS];
extern const struct mp3_select mp3_table_select[32];
extern const struct mp3_code mp3_quads[2][16];
extern const uint16_t mp3_band_long[9][23];
extern const uint16_t mp3_band_short[9][14];
extern const uint8_t mp3_slen[2][16];
extern const uint8_t mp3_low_bands[6][3][4];
extern const uint8_t mp3_pretab[22];
extern const int32_t mp3_window[512];

#endif
