/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Fixed vocabulary of reasons why a local change could not be saved or an
 * account cannot synchronize.
 *
 * Every reason word maps to a classification flag and short English keys
 * suitable for kl_tr.  Unknown words map to the "refused" entry so callers
 * always receive a valid descriptor.
 */

#ifndef LIBONLINE_WORDS_H
#define LIBONLINE_WORDS_H

/* Classification flags describing how a failure reason should be handled. */
#define OL_WORD_AUTO	1U	/* tried again by itself, every 30 minutes */
#define OL_WORD_USER	2U	/* waits for the user, or for the object to change */
#define OL_WORD_ACCOUNT	4U	/* the account's trouble, shown with the account */

/*
 * Descriptor for one known synchronization failure word.
 *
 * Instances live in static read-only storage for the lifetime of the process.
 * reason and next are English message keys meant to be translated with kl_tr.
 */
struct ol_word {
	const char *word;
	unsigned flags;
	const char *reason;
	const char *next;
};

const struct ol_word *ol_word_find(const char *word);	/* never NULL: "refused" for one not known */

#endif
