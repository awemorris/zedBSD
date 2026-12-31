/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words a child gives for why a connection did not work, and the sentences
 * the user reads for them.
 */

#ifndef REMOTEFILES_WORDS_H
#define REMOTEFILES_WORDS_H

#include <stddef.h>

#include "userland/desktop/remotefiles/servers.h"

const char *rf_word_text(const char *word, const char *scheme);	/* the English sentence; {1} and {2} stand for the server's details */
void rf_word_fill(const char *pattern, const char *word, const struct rf_registration *entry, char *text, size_t size);	/* a sentence of the word, or its translation, with them filled in */
void rf_word_say(const char *word, const struct rf_registration *entry, char *text, size_t size);	/* the English sentence with them filled in */

#endif
