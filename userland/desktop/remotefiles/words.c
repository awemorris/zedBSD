/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sentences of words.h.  A word that is not in the table reads as a
 * connection that did not work; the server's own words, in the detail, say
 * more.  A sentence may be of one protocol alone.  The command says the
 * English; the window translates the pattern before it fills its places, so
 * this file uses nothing of the desktop's.
 */

#include "userland/desktop/remotefiles/words.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The sentence of a word that has none of its own. */
#define WORDS_OTHER	"The connection did not work."

/* The ports of the two protocols, for a registration that names none. */
#define WORDS_SFTP_PORT	22U
#define WORDS_SMB_PORT	445U

/* The folder of the servers, under the user's home, as the sentences write it. */
#define WORDS_SERVERS	"~/Servers/"

/*
 * One word and its sentence, for one protocol or (NULL) for any; {1} is the
 * host (the folder for "occupied"), {2} the port, the share or the user.  A
 * line of one protocol stands before the line of the same word for any.
 */
struct words_line {
	const char *word;
	const char *scheme;
	const char *text;
};

static const struct words_line words_lines[] = {
	{ "name", NULL, "The server \"{1}\" could not be found." },
	{ "refused", NULL, "\"{1}\" does not accept connections on port {2}." },
	{ "route", NULL, "\"{1}\" cannot be reached. Check the network." },
	{ "slow", NULL, "\"{1}\" is not answering." },
	{ "password", NULL, "The user name or the password is not right." },
	{ "method", NULL, "\"{1}\" does not offer a way to sign in that this computer knows." },
	{ "key-changed", NULL, "The key of \"{1}\" is not the one seen before. Someone may be posing as it, or it was set up again." },
	{ "share", NULL, "\"{1}\" has no shared folder named \"{2}\"." },
	{ "version", "sftp", "\"{1}\" and this computer have no way to connect in common." },
	{ "version", NULL, "\"{1}\" is too old. SMB 2.1 or later is needed." },
	{ "folder", NULL, "The folder is not there." },
	{ "guest", NULL, "{1} does not know the name \"{2}\", but it lets guests in." },
	{ "access", NULL, "The server does not let you open this folder." },
	{ "occupied", NULL, "\"{1}\" is not empty, so the server cannot be shown there." },
	{ "many", NULL, "Too many servers are connected already." },
	{ "no-files", "sftp", "\"{1}\" does not offer its files over SFTP." },
	{ "lost", NULL, "The connection to \"{1}\" ended." },
	{ "mount", NULL, "The server could not be shown as a folder." },
};

static void words_append(char *text, size_t size, size_t *used, const char *piece, size_t length);

/*
 * Gives the English sentence of a word about a server of a protocol.
 */
const char *
rf_word_text(
	const char *word,
	const char *scheme)
{
	size_t index;
	int same;

	/* Looks the word up, in the line of its protocol when it has one. */
	for (index = 0; index < sizeof(words_lines) / sizeof(words_lines[0]); index++) {
		same = strcmp(words_lines[index].word, word);
		if (same != 0)
			continue;

		/* A line of one protocol is for that one alone. */
		if (words_lines[index].scheme != NULL) {
			same = strcmp(words_lines[index].scheme, scheme);
			if (same != 0)
				continue;
		}
		return words_lines[index].text;
	}

	/* A word without a sentence of its own. */
	return WORDS_OTHER;
}

/*
 * Writes the English sentence of a word about a server, cut when it does not
 * fit.
 */
void
rf_word_say(
	const char *word,
	const struct rf_registration *entry,
	char *text,
	size_t size)
{
	const char *pattern;

	/* The English sentence, its places filled. */
	pattern = rf_word_text(word, entry->place.scheme);
	rf_word_fill(pattern, word, entry, text, size);
}

/*
 * Fills the places of the sentence of a word (as rf_word_text gave it, or its
 * translation) with a server's details, cut when it does not fit.
 */
void
rf_word_fill(
	const char *pattern,
	const char *word,
	const struct rf_registration *entry,
	char *text,
	size_t size)
{
	const char *from;
	const char *first;
	const char *second;
	const char *piece;
	const char *user;
	char folder[sizeof(entry->name) + sizeof(WORDS_SERVERS)];
	char port[16];
	unsigned number;
	size_t used;
	int sftp;
	int same;

	/* The port the registration names, else the protocol's. */
	sftp = strcmp(entry->place.scheme, "sftp");
	number = entry->place.port;
	if (number == 0U) {
		number = WORDS_SMB_PORT;
		if (sftp == 0)
			number = WORDS_SFTP_PORT;
	}
	(void)snprintf(port, sizeof(port), "%u", number);

	/* What {1} stands for: the folder of the server for "occupied", else the host. */
	first = entry->place.host;
	same = strcmp(word, "occupied");
	if (same == 0) {
		(void)snprintf(folder, sizeof(folder), "%s%s", WORDS_SERVERS, entry->name);
		first = folder;
	}

	/* What {2} stands for: the share for "share", the user for "guest", else the port. */
	second = port;
	same = strcmp(word, "share");
	if (same == 0)
		second = entry->place.place;

	/* A guest's sentence names who was refused: the registration's user, else the one of the desktop. */
	same = strcmp(word, "guest");
	if (same == 0) {
		second = entry->place.user;
		if (second[0] == '\0') {
			user = getenv("USER");
			if (user != NULL)
				second = user;
		}
	}

	/* Copies the sentence, filling the places. */
	used = 0U;
	text[0] = '\0';
	from = pattern;
	while (*from != '\0') {
		if (from[0] == '{' && (from[1] == '1' || from[1] == '2') && from[2] == '}') {
			piece = first;
			if (from[1] == '2')
				piece = second;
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
