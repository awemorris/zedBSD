/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sentences of words.h.  A word that is not in the table reads as a
 * connection that did not work; the server's own words, in the detail, say
 * more.
 */

#include "userland/desktop/remotefiles/words.h"

#include <stdio.h>
#include <string.h>

/* The sentence of a word that has none of its own. */
#define WORDS_OTHER	"The connection did not work."

/* The ports of the two protocols, for a registration that names none. */
#define WORDS_SFTP_PORT	22U
#define WORDS_SMB_PORT	445U

/* One word and its sentence; {1} is the host, {2} the port, the share or the user. */
struct words_line {
	const char *word;
	const char *text;
};

static const struct words_line words_lines[] = {
	{ "name", "The server \"{1}\" could not be found." },
	{ "refused", "\"{1}\" does not accept connections on port {2}." },
	{ "route", "\"{1}\" cannot be reached. Check the network." },
	{ "slow", "\"{1}\" is not answering." },
	{ "password", "The user name or the password is not right." },
	{ "method", "\"{1}\" does not offer a way to sign in that this computer knows." },
	{ "key-changed", "The key of \"{1}\" is not the one seen before. Someone may be posing as it, or it was set up again." },
	{ "share", "\"{1}\" has no shared folder named \"{2}\"." },
	{ "version", "\"{1}\" is too old. SMB 2.1 or later is needed." },
	{ "folder", "The folder is not there." },
	{ "guest", "{1} does not know the name \"{2}\", but it lets guests in." },
	{ "access", "The server does not let you open this folder." },
	{ "occupied", "\"{1}\" is not empty, so the server cannot be shown there." },
	{ "many", "Too many servers are connected already." },
};

static void words_append(char *text, size_t size, size_t *used, const char *piece, size_t length);

/*
 * Gives the English sentence of a word.
 */
const char *
rf_word_text(
	const char *word)
{
	size_t index;
	int same;

	/* Looks the word up. */
	for (index = 0; index < sizeof(words_lines) / sizeof(words_lines[0]); index++) {
		same = strcmp(words_lines[index].word, word);
		if (same == 0)
			return words_lines[index].text;
	}

	/* A word without a sentence of its own. */
	return WORDS_OTHER;
}

/*
 * Writes the sentence of a word about a server, cut when it does not fit.
 */
void
rf_word_say(
	const char *word,
	const struct rf_registration *entry,
	char *text,
	size_t size)
{
	const char *from;
	const char *piece;
	char port[16];
	unsigned number;
	size_t used;
	int sftp;
	int same;

	/* What {2} stands for: the share for "share", the user for "guest", else the port. */
	sftp = strcmp(entry->place.scheme, "sftp");
	number = entry->place.port;
	if (number == 0U)
		number = sftp == 0 ? WORDS_SFTP_PORT : WORDS_SMB_PORT;
	(void)snprintf(port, sizeof(port), "%u", number);

	/* Copies the sentence, filling the places. */
	used = 0U;
	text[0] = '\0';
	from = rf_word_text(word);
	while (*from != '\0') {
		if (from[0] == '{' && (from[1] == '1' || from[1] == '2') && from[2] == '}') {
			piece = entry->place.host;
			if (from[1] == '2') {
				piece = port;
				same = strcmp(word, "share");
				if (same == 0)
					piece = entry->place.place;
				same = strcmp(word, "guest");
				if (same == 0)
					piece = entry->place.user;
			}
			words_append(text, size, &used, piece, strlen(piece));
			from += 3;
			continue;
		}
		words_append(text, size, &used, from, 1U);
		from++;
	}
}

/* Appends a piece to text, cut between characters when it does not fit. */
static void
words_append(
	char *text,
	size_t size,
	size_t *used,
	const char *piece,
	size_t length)
{
	size_t room;

	/* What still fits. */
	room = size - 1U - *used;
	if (length > room) {
		length = room;
		while (length > 0U && ((unsigned char)piece[length] & 0xc0U) == 0x80U)
			length--;
	}

	memcpy(text + *used, piece, length);
	*used += length;
	text[*used] = '\0';
}
