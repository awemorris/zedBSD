/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads and rewrites the text of the remembered RDP server certificates
 * (rdp-known.h gives its form).  No file is touched here: the text comes from
 * the caller and a changed text goes back to it, so every length is checked
 * against the bytes given.
 */

#include "rdp-known.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest host name a line holds. */
#define KNOWN_HOST_MAX		255U

/* The hexadecimal digits of a SHA-256 fingerprint. */
#define KNOWN_DIGITS		(RDP_KNOWN_FINGERPRINT - 1U)

/* Room for the longest line written: the host in brackets, the port, "sha256:" and the digits. */
#define KNOWN_LINE_MAX		384U

/* The word before the digits of a fingerprint. */
#define KNOWN_PREFIX		"sha256:"

static int known_host_valid(const char *host);
static int known_fingerprint_valid(const char *fingerprint);
static int known_digit(char byte);
static char known_lower(char byte);
static int known_blank(char byte);
static void known_line_span(const char *text, size_t size, size_t start, size_t *length, size_t *next);
static int known_line_server(const char *line, size_t length, const char *host, uint16_t port, const char **fingerprint);
static unsigned known_search(const char *text, size_t size, const char *host, uint16_t port, const char **fingerprint);

/*
 * Finds the fingerprint of a server in the text.
 */
int
rdp_known_find(
	const char *text,
	size_t size,
	const char *host,
	uint16_t port,
	char *fingerprint,
	size_t fingerprint_size)
{
	const char *found;
	unsigned line;
	int valid;

	/* Refuses a place too small for a fingerprint. */
	if (fingerprint == NULL || fingerprint_size < RDP_KNOWN_FINGERPRINT)
		return EINVAL;

	/* The result is "" until a line is found. */
	fingerprint[0] = '\0';

	/* Refuses a server that no line can name. */
	valid = known_host_valid(host);
	if (valid == 0 || port == 0U)
		return EINVAL;

	/* A text too long to be this file is not read at all. */
	if (size > RDP_KNOWN_FILE_MAX)
		return EFBIG;

	/* Takes the fingerprint of the first usable line, when there is one. */
	found = NULL;
	line = known_search(text, size, host, port, &found);
	if (line != 0U) {
		memcpy(fingerprint, found, KNOWN_DIGITS);
		fingerprint[KNOWN_DIGITS] = '\0';
	}

	/* Succeeded: the fingerprint is given, or "" for a server not in the text. */
	return 0;
}

/*
 * Makes the text with the server's line put in or replaced.
 */
int
rdp_known_set(
	const char *text,
	size_t size,
	const char *host,
	uint16_t port,
	const char *fingerprint,
	char **out,
	size_t *out_size)
{
	char entry[KNOWN_LINE_MAX];
	char name[KNOWN_HOST_MAX + 1U];
	const char *found;
	const char *colon;
	char *made;
	size_t capacity;
	size_t used;
	size_t start;
	size_t length;
	size_t next;
	size_t ending;
	size_t entry_length;
	size_t i;
	int replaced;
	int same;
	int valid;
	int written;

	/* Refuses missing places for the result. */
	if (out == NULL || out_size == NULL)
		return EINVAL;

	/* Nothing is given until the text is made. */
	*out = NULL;
	*out_size = 0U;

	/* Refuses a server or a fingerprint that a line cannot hold. */
	valid = known_host_valid(host);
	if (valid == 0 || port == 0U)
		return EINVAL;

	/* Refuses a fingerprint that is not 64 digits. */
	valid = known_fingerprint_valid(fingerprint);
	if (valid == 0)
		return EINVAL;

	/* A missing text is an empty one, and a text too long is not rewritten. */
	if (text == NULL)
		size = 0U;

	/* Refuses a text too long to rewrite. */
	if (size > RDP_KNOWN_FILE_MAX)
		return EFBIG;

	/* Writes the new line, with the host in small letters. */
	for (i = 0U; host[i] != '\0'; i++)
		name[i] = known_lower(host[i]);

	/* Ends the name. */
	name[i] = '\0';
	colon = strchr(name, ':');
	if (colon != NULL) {
		written = snprintf(entry, sizeof(entry), "[%s]:%u " KNOWN_PREFIX "%s",
				   name, (unsigned)port, fingerprint);
	} else {
		written = snprintf(entry, sizeof(entry), "%s:%u " KNOWN_PREFIX "%s",
				   name, (unsigned)port, fingerprint);
	}

	/* Refuses a line that did not fit. */
	if (written < 0 || (size_t)written >= sizeof(entry))
		return EINVAL;

	/* Keeps the line's length. */
	entry_length = (size_t)written;

	/* Makes room for the whole text, the new line, two newlines and the NUL. */
	capacity = size + entry_length + 3U;
	made = (char *)malloc(capacity);
	if (made == NULL)
		return ENOMEM;

	/*
	 * Copies every line, putting the new one where the server's first
	 * usable line was and dropping its further usable lines.
	 */
	used = 0U;
	replaced = 0;
	for (start = 0U; start < size; start = next) {
		known_line_span(text, size, start, &length, &next);
		found = NULL;
		same = known_line_server(text + start, length, host, port, &found);
		if (same == 0) {
			memcpy(made + used, text + start, next - start);
			used += next - start;
		} else if (replaced == 0) {
			/* The new line keeps the old one's line ending. */
			memcpy(made + used, entry, entry_length);
			used += entry_length;
			ending = next - start - length;
			memcpy(made + used, text + start + length, ending);
			used += ending;
			replaced = 1;
		}
	}

	/* A server not yet in the text gets its line at the end, after a newline. */
	if (replaced == 0) {
		if (used > 0U && made[used - 1U] != '\n') {
			made[used] = '\n';
			used++;
		}

		/* Appends the line and its newline. */
		memcpy(made + used, entry, entry_length);
		used += entry_length;
		made[used] = '\n';
		used++;
	}

	/* Ends the text. */
	made[used] = '\0';

	/* Refuses a result over the longest file. */
	if (used > RDP_KNOWN_FILE_MAX) {
		free(made);
		return EFBIG;
	}

	/* Hands the text to the caller. */
	*out = made;
	*out_size = used;

	/* Succeeded: the caller owns the new text. */
	return 0;
}

/*
 * Finds the number of the line rdp_known_find takes.
 */
unsigned
rdp_known_line(
	const char *text,
	size_t size,
	const char *host,
	uint16_t port)
{
	const char *found;
	unsigned line;
	int valid;

	/* A server that no line can name, or a text too long, has no line. */
	valid = known_host_valid(host);
	if (valid == 0 || port == 0U || size > RDP_KNOWN_FILE_MAX)
		return 0U;

	/* Looks for the server's first usable line. */
	found = NULL;
	line = known_search(text, size, host, port, &found);

	/* Succeeded: the line's number, or 0. */
	return line;
}

/* Tells whether a host can be named in a line: 1 to 255 bytes, no blank, control, '#' or bracket. */
static int
known_host_valid(
	const char *host)
{
	size_t i;
	unsigned char byte;

	/* A missing or empty host is not one. */
	if (host == NULL || host[0] == '\0')
		return 0;

	/* Looks at every byte, stopping past the longest name. */
	for (i = 0U; host[i] != '\0'; i++) {
		if (i >= KNOWN_HOST_MAX)
			return 0;

		/* Refuses a blank or a control byte. */
		byte = (unsigned char)host[i];
		if (byte <= 0x20U || byte == 0x7fU)
			return 0;

		/* Refuses the bytes that mark comments and brackets. */
		if (byte == '#' || byte == '[' || byte == ']')
			return 0;
	}

	/* Succeeded: the host can be written. */
	return 1;
}

/* Tells whether a text is exactly 64 small hexadecimal digits. */
static int
known_fingerprint_valid(
	const char *fingerprint)
{
	size_t i;
	int digit;

	/* A missing fingerprint is not one. */
	if (fingerprint == NULL)
		return 0;

	/* Every digit, then the end; the NUL is no digit, so a short text stops here. */
	for (i = 0U; i < KNOWN_DIGITS; i++) {
		digit = known_digit(fingerprint[i]);
		if (digit == 0)
			return 0;
	}

	/* Refuses anything after the digits. */
	if (fingerprint[KNOWN_DIGITS] != '\0')
		return 0;

	/* Succeeded: the fingerprint is whole. */
	return 1;
}

/* Tells whether a byte is a small hexadecimal digit. */
static int
known_digit(
	char byte)
{
	/* A decimal digit. */
	if (byte >= '0' && byte <= '9')
		return 1;

	/* A small letter up to f. */
	if (byte >= 'a' && byte <= 'f')
		return 1;

	/* Succeeded: not a digit of a fingerprint. */
	return 0;
}

/* Lowers an ASCII capital letter; every other byte stays. */
static char
known_lower(
	char byte)
{
	/* Only ASCII, so that the locale does not change which hosts are the same. */
	if (byte >= 'A' && byte <= 'Z')
		return (char)(byte - 'A' + 'a');

	/* Succeeded: the byte itself. */
	return byte;
}

/* Tells whether a byte separates the parts of a line. */
static int
known_blank(
	char byte)
{
	/* A space or a tab. */
	if (byte == ' ' || byte == '\t')
		return 1;

	/* Succeeded: not a blank. */
	return 0;
}

/* Finds a line's length without its "\n" or "\r\n", and where the next line starts. */
static void
known_line_span(
	const char *text,
	size_t size,
	size_t start,
	size_t *length,
	size_t *next)
{
	size_t end;

	/* Runs to the newline or the end of the text. */
	end = start;
	while (end < size && text[end] != '\n')
		end++;

	/* A line without a newline ends at the end of the text. */
	*next = end;
	if (end < size)
		*next = end + 1U;

	/* A carriage return before the end belongs to the line ending. */
	if (end > start && text[end - 1U] == '\r')
		end--;

	/* Gives the line's length without its ending. */
	*length = end - start;
}

/*
 * Tells whether a line is a usable line of the server: 1 with *fingerprint at
 * its 64 digits (not NUL-terminated), 0 otherwise.
 */
static int
known_line_server(
	const char *line,
	size_t length,
	const char *host,
	uint16_t port,
	const char **fingerprint)
{
	const char *close;
	const char *colon;
	const char *name;
	const char *digits;
	size_t name_length;
	size_t host_length;
	size_t start;
	size_t end;
	size_t pos;
	size_t i;
	unsigned long number;
	int blank;
	int digit;
	int different;
	char left;
	char right;

	/* Skips the blanks before the server. */
	pos = 0U;
	while (pos < length) {
		blank = known_blank(line[pos]);
		if (blank == 0)
			break;

		/* Counts the blank. */
		pos++;
	}

	/* The server is the text up to the next blank; a comment line has none. */
	start = pos;
	while (pos < length) {
		blank = known_blank(line[pos]);
		if (blank != 0)
			break;

		/* Counts the byte of the server. */
		pos++;
	}

	/* A line with no server, or a comment, is not the server's. */
	end = pos;
	if (end == start || line[start] == '#')
		return 0;

	/* Splits it into the host and the port: "[v6]:port" or "host:port" with one colon. */
	if (line[start] == '[') {
		name = line + start + 1U;
		close = (const char *)memchr(name, ']', end - start - 1U);
		if (close == NULL)
			return 0;

		/* Refuses a bracketed host without a colon, so not an IPv6 one. */
		name_length = (size_t)(close - name);
		colon = (const char *)memchr(name, ':', name_length);
		if (colon == NULL)
			return 0;

		/* The port follows the closing bracket and a colon. */
		digits = close + 1;
		if (digits >= line + end || *digits != ':')
			return 0;

		/* Steps past the colon. */
		digits++;
	} else {
		name = line + start;
		colon = (const char *)memchr(name, ':', end - start);
		if (colon == NULL)
			return 0;

		/* The port follows the colon. */
		name_length = (size_t)(colon - name);
		digits = colon + 1;
	}

	/* The port is 1 to 65535 in decimal, without a leading 0. */
	if (digits >= line + end || *digits == '0')
		return 0;

	/* Reads the port's digits. */
	number = 0U;
	for (i = 0U; digits + i < line + end; i++) {
		if (digits[i] < '0' || digits[i] > '9')
			return 0;

		/* Adds the digit and refuses a number past the last port. */
		number = number * 10U + (unsigned long)(digits[i] - '0');
		if (number > 65535U)
			return 0;
	}

	/* Refuses another port. */
	if (number != (unsigned long)port)
		return 0;

	/* The host is the one asked about, without regard to ASCII case. */
	host_length = strlen(host);
	if (name_length != host_length)
		return 0;

	/* Compares the names letter by letter. */
	different = 0;
	for (i = 0U; i < name_length; i++) {
		left = known_lower(name[i]);
		right = known_lower(host[i]);
		if (left != right)
			different = 1;
	}

	/* Refuses another host. */
	if (different != 0)
		return 0;

	/* Skips the blanks before the fingerprint. */
	while (pos < length) {
		blank = known_blank(line[pos]);
		if (blank == 0)
			break;

		/* Counts the blank. */
		pos++;
	}

	/* The fingerprint is "sha256:" and 64 small hexadecimal digits. */
	if (length - pos < sizeof(KNOWN_PREFIX) - 1U + KNOWN_DIGITS)
		return 0;

	/* Refuses another kind of fingerprint. */
	different = memcmp(line + pos, KNOWN_PREFIX, sizeof(KNOWN_PREFIX) - 1U);
	if (different != 0)
		return 0;

	/* Checks the 64 digits. */
	pos += sizeof(KNOWN_PREFIX) - 1U;
	for (i = 0U; i < KNOWN_DIGITS; i++) {
		digit = known_digit(line[pos + i]);
		if (digit == 0)
			return 0;
	}

	/* Gives the digits to the caller. */
	*fingerprint = line + pos;
	pos += KNOWN_DIGITS;

	/* Only blanks and a comment after a blank may follow. */
	if (pos < length) {
		blank = known_blank(line[pos]);
		if (blank == 0)
			return 0;
	}
	while (pos < length) {
		blank = known_blank(line[pos]);
		if (blank == 0)
			break;

		/* Skips the blanks before a comment. */
		pos++;
	}

	/* Refuses anything but a comment. */
	if (pos < length && line[pos] != '#')
		return 0;

	/* Succeeded: a usable line of the server. */
	return 1;
}

/* Finds the server's first usable line: its number from 1, or 0, with *fingerprint at its digits. */
static unsigned
known_search(
	const char *text,
	size_t size,
	const char *host,
	uint16_t port,
	const char **fingerprint)
{
	size_t start;
	size_t length;
	size_t next;
	unsigned line;
	int same;

	/* A missing text is an empty one. */
	if (text == NULL)
		return 0U;

	/* Looks at each line in turn. */
	line = 0U;
	for (start = 0U; start < size; start = next) {
		known_line_span(text, size, start, &length, &next);
		line++;
		same = known_line_server(text + start, length, host, port, fingerprint);
		if (same != 0)
			return line;
	}

	/* Succeeded: the server is not in the text. */
	return 0U;
}
