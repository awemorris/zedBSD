/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The comparing of characters for find in a page: a text and the words looked
 * for are folded into keys (what is taken for the same letter, white space and
 * unseen characters), and the keys are matched a part at a time.
 */

#ifndef BROWSER_PAGE_FIND_TEXT_H
#define BROWSER_PAGE_FIND_TEXT_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* Compares the characters as they were typed; only white space and what cannot be seen are taken alike. */
#define FIND_TEXT_AS_TYPED	1U

/* Keeps a run of white space with a no-break space in it at the ends of a block, as it is drawn. */
#define FIND_TEXT_HARD_SPACES	2U

/* The most places one search keeps. */
#define FIND_TEXT_PLACES_MAX	20000U

/* A character that is taken for others (find-fold-table.c): the one to four it stands for, the rest 0. */
struct find_fold {
	uint16_t from;
	uint16_t to[4];
};

extern const struct find_fold find_fold_table[];
extern const size_t find_fold_table_count;

/*
 * A text as it is compared: each key with the units of the text it came from (from, and to after the last).  A key of 0 is
 * where the text is parted (a unit of 0), which no words have.
 */
struct find_keys {
	uint16_t *keys;
	uint32_t *from;
	uint32_t *to;
	size_t count;
	size_t capacity;
};

/* The folding of one text, a part at a time: how far it came, and the white space it is in (space_from to space_to). */
struct find_folding {
	const uint16_t *text;
	uint32_t length;
	unsigned flags;
	/* Whether the text is the words looked for, whose white space at the ends counts. */
	int words;
	uint32_t at;
	int space;
	int space_line;
	int space_hard;
	uint32_t space_from;
	uint32_t space_to;
};

/* A place the words were found at, in the text's units. */
struct find_place {
	uint32_t from;
	uint32_t to;
};

/* The words as they are looked for: their keys, and for each how many of the first keys go on after a miss. */
struct find_words {
	struct find_keys keys;
	uint32_t *back;
};

/* A search of keys, a part at a time: how far it came, and how many of the words' keys are met there. */
struct find_matching {
	size_t at;
	size_t met;
	int capped;
	/* Whether places that overlap the one before are found too. */
	int overlapping;
};

void find_keys_release(struct find_keys *keys);
void find_text_begin(struct find_folding *folding, const uint16_t *text, uint32_t length, unsigned flags);
int find_text_fold(struct find_folding *folding, struct find_keys *keys, uint32_t units, int *done);
int find_words_make(struct find_words *words, const uint16_t *text, uint32_t length, unsigned flags);
void find_words_release(struct find_words *words);
int find_text_match(struct find_matching *matching, const struct find_keys *keys, const struct find_words *words, size_t steps,
    struct wb_vector *places);

#endif /* BROWSER_PAGE_FIND_TEXT_H */
