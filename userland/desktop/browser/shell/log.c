/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the browser's diagnostic lines say of the pages (log.h): the rules
 * alone, over texts, with nothing of the window or the engine, so that a
 * host test runs them.
 */

#include "shell/log.h"
#include "userland/desktop/typed-log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of a host and of a path said; the rest of each is said by its length. */
#define LOG_HOST_MAX	255U
#define LOG_PATH_MAX	512U

/* The kinds of error a console line's kind is said from: ECMAScript's, and DOMException's names. */
static const char *const log_kinds[] = {
	"Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError",
	"AggregateError", "InternalError", "SuppressedError",
	"AbortError", "ConstraintError", "DataCloneError", "DataError", "EncodingError", "HierarchyRequestError",
	"IndexSizeError", "InUseAttributeError", "InvalidCharacterError", "InvalidModificationError",
	"InvalidNodeTypeError", "InvalidStateError", "NamespaceError", "NetworkError", "NoModificationAllowedError",
	"NotAllowedError", "NotFoundError", "NotReadableError", "NotSupportedError", "OperationError",
	"QuotaExceededError", "ReadOnlyError", "SecurityError", "TimeoutError", "TransactionInactiveError",
	"TypeMismatchError", "UnknownError", "VersionError", "WrongDocumentError"
};

/* Whether a script of input drives the run, which writes the texts whole. */
static int log_scripted;

/* The text of a line being put together, cut where the room ends. */
struct log_line {
	char *room;
	size_t size;
	size_t used;
};

static size_t log_scheme(const char *url);
static int log_scheme_is(const char *url, size_t length, const char *name);
static void log_put(struct log_line *line, const char *bytes, size_t length);
static void log_put_hidden(struct log_line *line, size_t length);
static size_t log_put_authority(struct log_line *line, const char *from, int user_said);
static void log_put_path(struct log_line *line, const char *path, int whole);
static size_t log_find(const char *text, size_t length, const char *needle);
static const char *log_console_kind(const char *text, size_t length);
static const char *log_kind_at(const char *text, size_t length, size_t *taken);
static int log_word_is_error(const char *text, size_t length);
static int log_console_place(const char *text, size_t length, char *host, size_t host_size, unsigned long *number);
static void log_host_of(const char *url, size_t length, char *host, size_t host_size);
static int log_host_byte(char byte);

/*
 * Says once at the program's start whether the lines hide the texts.
 */
void
shell_log_open(
	int scripted)
{
	int shown;

	/* A script's texts are the script's, not the user's. */
	log_scripted = scripted;

	/* The line, once, before anything of a page is said. */
	shown = shell_log_shown();
	if (shown) {
		printf("ZBROWSER LOG texts=shown (the log holds what pages write and where the user went)\n");
	} else {
		printf("ZBROWSER LOG texts=hidden (KL_LOG_TEXT=1 shows them)\n");
	}
	fflush(stdout);
}

/*
 * Tells whether the lines write the texts whole.
 */
int
shell_log_shown(
	void)
{
	int shown;

	/* A scripted run. */
	if (log_scripted)
		return 1;

	/* Succeeded: as the environment asks. */
	shown = typed_log_shown();
	return shown;
}

/*
 * Gives what a line says of a text.
 */
const char *
shell_log_text(
	char *room,
	const char *text)
{
	size_t length;
	int shown;

	/* No text is the empty one. */
	if (text == NULL)
		text = "";

	/* Whole, when the lines write texts. */
	shown = shell_log_shown();
	if (shown)
		return text;

	/* Its length alone. */
	length = strlen(text);
	(void)snprintf(room, SHELL_LOG_TEXT_ROOM, "<%lu>", (unsigned long)length);

	/* Succeeded: the length's text. */
	return room;
}

/*
 * Gives what a line says of a URL.
 */
const char *
shell_log_url(
	char *room,
	const char *url)
{
	struct log_line line;
	const char *from;
	size_t scheme;
	size_t taken;
	size_t length;
	int web;
	int file;
	int about;
	int differs;
	int shown;

	/* No URL is the empty one. */
	if (url == NULL)
		url = "";

	/* Whole, when the lines write texts. */
	shown = shell_log_shown();
	if (shown)
		return url;

	/* A text with no scheme (what was typed, a path) is said by its length. */
	line.room = room;
	line.size = SHELL_LOG_URL_ROOM;
	line.used = 0U;
	room[0] = '\0';
	length = strlen(url);
	scheme = log_scheme(url);
	if (scheme == 0U) {
		log_put_hidden(&line, length);
		return room;
	}

	/* Another scheme than the ones whose path is a page's place holds its contents: the scheme alone. */
	web = log_scheme_is(url, scheme, "http") || log_scheme_is(url, scheme, "https");
	file = log_scheme_is(url, scheme, "file");
	about = log_scheme_is(url, scheme, "about");
	if (!web && !file && !about) {
		log_put(&line, url, scheme + 1U);
		log_put_hidden(&line, length - scheme - 1U);
		return room;
	}

	/* An http or https URL with no authority is not one the lines can cut. */
	from = url + scheme + 1U;
	differs = strncmp(from, "//", 2U);
	if (web && differs != 0) {
		log_put_hidden(&line, length);
		return room;
	}

	/* The scheme, the authority (its user information by length) and the path: a site's path by its length alone. */
	log_put(&line, url, scheme + 1U);
	if (differs == 0) {
		log_put(&line, "//", 2U);
		from += 2U;
		taken = log_put_authority(&line, from, 1);
		from += taken;
	}
	log_put_path(&line, from, !web);

	/* Succeeded: what is said of it. */
	return room;
}

/*
 * Gives what a line that says why a page did not load says of its location.
 */
const char *
shell_log_origin(
	char *room,
	const char *url)
{
	struct log_line line;
	const char *from;
	const char *asked;
	const char *said;
	size_t scheme;
	size_t length;
	int web;
	int differs;
	int shown;

	/* No location is the empty one. */
	if (url == NULL)
		url = "";

	/* Whole, when the lines write texts. */
	shown = shell_log_shown();
	if (shown)
		return url;

	/* A file named without a scheme is a path on the disk, unless it may carry a query. */
	line.room = room;
	line.size = SHELL_LOG_URL_ROOM;
	line.used = 0U;
	room[0] = '\0';
	length = strlen(url);
	scheme = log_scheme(url);
	if (scheme == 0U) {
		asked = strpbrk(url, "?#");
		if (asked == NULL)
			return url;
		log_put_hidden(&line, length);
		return room;
	}

	/* Another than http and https: as a URL is said. */
	web = log_scheme_is(url, scheme, "http") || log_scheme_is(url, scheme, "https");
	if (!web) {
		said = shell_log_url(room, url);
		return said;
	}

	/* The origin alone: the scheme, the host and the port. */
	from = url + scheme + 1U;
	differs = strncmp(from, "//", 2U);
	if (differs != 0) {
		log_put_hidden(&line, length);
		return room;
	}
	log_put(&line, url, scheme + 1U);
	log_put(&line, "//", 2U);
	(void)log_put_authority(&line, from + 2U, 0);

	/* Succeeded: the origin. */
	return room;
}

/*
 * Gives what a line says of a console line whose text is hidden.
 */
const char *
shell_log_console(
	char *room,
	const char *text,
	size_t length)
{
	char host[LOG_HOST_MAX + 1U];
	char place[LOG_HOST_MAX + 32U];
	const char *kind;
	unsigned long number;
	int placed;

	/* The kind of the error and the host and line of the place, when the line says them. */
	kind = log_console_kind(text, length);
	number = 0;
	placed = log_console_place(text, length, host, sizeof(host), &number);
	place[0] = '\0';
	if (placed)
		(void)snprintf(place, sizeof(place), "at=%s:%lu ", host, number);

	/* Succeeded: with the line's length. */
	(void)snprintf(room, SHELL_LOG_CONSOLE_ROOM, "%s%s%s%s<%lu>", kind != NULL ? "kind=" : "", kind != NULL ? kind : "",
	    kind != NULL ? " " : "", place, (unsigned long)length);
	return room;
}

/* Gives the length of a URL's scheme (the letters before its first ':'), or 0 without one; a single letter is a drive's. */
static size_t
log_scheme(
	const char *url)
{
	const char *at;
	char one;

	/* A scheme begins with a letter. */
	one = (char)(url[0] | 0x20);
	if (one < 'a' || one > 'z')
		return 0;

	/* Its letters, digits and "+-." up to the ':'. */
	for (at = url + 1; *at != '\0'; at++) {
		if (*at == ':')
			break;
		one = (char)(*at | 0x20);
		if ((one < 'a' || one > 'z') && (*at < '0' || *at > '9') && *at != '+' && *at != '-' && *at != '.')
			return 0;
	}
	if (*at != ':' || at - url < 2)
		return 0;

	/* Succeeded: the scheme's length. */
	return (size_t)(at - url);
}

/* Tells whether a URL's scheme of length bytes is a name, whatever the case of its letters. */
static int
log_scheme_is(
	const char *url,
	size_t length,
	const char *name)
{
	size_t index;

	/* As long as the name. */
	if (strlen(name) != length)
		return 0;

	/* Each letter. */
	for (index = 0; index < length; index++) {
		if ((char)(url[index] | 0x20) != name[index])
			return 0;
	}

	/* Succeeded: the scheme. */
	return 1;
}

/* Adds bytes to a line, as many as fit. */
static void
log_put(
	struct log_line *line,
	const char *bytes,
	size_t length)
{
	size_t room;

	/* The room left, with the end's byte. */
	room = line->size - 1U - line->used;
	if (length > room)
		length = room;

	/* Added. */
	memcpy(line->room + line->used, bytes, length);
	line->used += length;
	line->room[line->used] = '\0';
}

/* Adds a hidden part's length to a line. */
static void
log_put_hidden(
	struct log_line *line,
	size_t length)
{
	char said[SHELL_LOG_TEXT_ROOM];
	int written;

	/* "<n>". */
	written = snprintf(said, sizeof(said), "<%lu>", (unsigned long)length);
	log_put(line, said, (size_t)written);
}

/*
 * Adds a URL's authority, from after "//": the user information before the
 * last '@' by its length (or left out when user_said is 0) and the host and
 * port.  Returns the bytes of the URL the authority took.
 */
static size_t
log_put_authority(
	struct log_line *line,
	const char *from,
	int user_said)
{
	const char *end;
	const char *host;
	const char *at;
	size_t length;
	size_t said;

	/* The authority ends at the path, the query or the fragment. */
	end = from + strcspn(from, "/\\?#");

	/* The user information ends at the last '@'. */
	host = from;
	for (at = from; at < end; at++) {
		if (*at == '@')
			host = at + 1;
	}
	if (host != from && user_said) {
		log_put_hidden(line, (size_t)(host - from) - 1U);
		log_put(line, "@", 1U);
	}

	/* The host and port, cut where they are too long. */
	length = (size_t)(end - host);
	said = length;
	if (said > LOG_HOST_MAX)
		said = LOG_HOST_MAX;
	log_put(line, host, said);
	if (said < length)
		log_put_hidden(line, length - said);

	/* Succeeded: what the authority took. */
	return (size_t)(end - from);
}

/*
 * Adds a URL's path, and its query and fragment by their lengths.  whole (a
 * file's and about's) writes the path, cut at a character's start when too
 * long; else only its first '/' and the length of the rest, since a site's
 * path may be a secret link of its own.
 */
static void
log_put_path(
	struct log_line *line,
	const char *path,
	int whole)
{
	const char *rest;
	size_t length;
	size_t said;
	size_t after;

	/* The path ends at the query or the fragment. */
	length = strcspn(path, "?#");
	said = length;
	if (!whole && said > 1U)
		said = 1U;
	if (said > LOG_PATH_MAX) {
		said = LOG_PATH_MAX;
		while (said > 0U && ((unsigned char)path[said] & 0xc0U) == 0x80U)
			said--;
	}
	log_put(line, path, said);
	if (said < length)
		log_put_hidden(line, length - said);

	/* The '?' or '#', and the length of all after it. */
	rest = path + length;
	if (*rest == '\0')
		return;
	log_put(line, rest, 1U);
	after = strlen(rest + 1);
	if (after != 0U)
		log_put_hidden(line, after);
}

/* Gives the place of the first needle in length bytes of text, or length without one. */
static size_t
log_find(
	const char *text,
	size_t length,
	const char *needle)
{
	size_t wanted;
	size_t at;
	int differs;

	/* Each place the needle would fit in. */
	wanted = strlen(needle);
	for (at = 0; at + wanted <= length; at++) {
		differs = memcmp(text + at, needle, wanted);
		if (differs == 0)
			return at;
	}

	/* None. */
	return length;
}

/*
 * Gives the kind of error a console line says: a known name where the line
 * starts (after "Uncaught " and "(in promise) "), else one heading a word of
 * the line before the stack's first frame (as console.error("Failed", error)
 * writes it), else "other" for an uncaught exception or a name of its own
 * that ends in "Error", else NULL.  Only the fixed names are ever given.
 */
static const char *
log_console_kind(
	const char *text,
	size_t length)
{
	const char *kind;
	size_t at;
	size_t found;
	size_t start;
	size_t index;
	size_t taken;
	int uncaught;
	int named;
	int other;

	/* Past what an uncaught exception's line says first. */
	at = 0;
	uncaught = 0;
	if (length >= 9U && memcmp(text, "Uncaught ", 9U) == 0) {
		at = 9U;
		uncaught = 1;
	}
	if (length - at >= 13U && memcmp(text + at, "(in promise) ", 13U) == 0)
		at += 13U;

	/* A known kind, as a word of its own. */
	kind = log_kind_at(text + at, length - at, &taken);
	if (kind != NULL)
		return kind;
	other = uncaught;
	named = log_word_is_error(text + at, length - at);
	if (named)
		other = 1;

	/* Each word of the line before the stack's first frame, for a name with its ':' or at the line's end. */
	found = log_find(text, length, "\n    at ");
	if (found < length) {
		start = found;
		while (start > 0U && text[start - 1U] != '\n')
			start--;
		for (index = start; index < found; index++) {
			if (index != start && text[index - 1U] != ' ')
				continue;
			kind = log_kind_at(text + index, found - index, &taken);
			if (kind != NULL && (taken == found - index || text[index + taken] == ':'))
				return kind;
			named = log_word_is_error(text + index, found - index);
			if (named)
				other = 1;
		}
	}

	/* Succeeded: an error of another kind, or none. */
	if (other)
		return "other";
	return NULL;
}

/* Gives the known kind whose name starts length bytes of text as a word of its own, and the name's length; NULL without one. */
static const char *
log_kind_at(
	const char *text,
	size_t length,
	size_t *taken)
{
	size_t index;
	size_t name;
	int differs;

	/* Each known name. */
	for (index = 0; index < sizeof(log_kinds) / sizeof(log_kinds[0]); index++) {
		name = strlen(log_kinds[index]);
		if (length < name)
			continue;
		differs = memcmp(text, log_kinds[index], name);
		if (differs != 0)
			continue;
		if (length == name || text[name] == ':' || text[name] == ' ' || text[name] == '\n') {
			*taken = name;
			return log_kinds[index];
		}
	}

	/* Succeeded: none. */
	return NULL;
}

/* Tells whether length bytes of text start with a name that ends in "Error" and its ':', such as "ChunkLoadError:". */
static int
log_word_is_error(
	const char *text,
	size_t length)
{
	size_t end;
	char byte;

	/* The name's letters, digits and '_'. */
	for (end = 0; end < length; end++) {
		byte = (char)(text[end] | 0x20);
		if ((byte < 'a' || byte > 'z') && (text[end] < '0' || text[end] > '9') && text[end] != '_')
			break;
	}

	/* Ending in "Error", then the ':'. */
	if (end < 5U || end >= length || text[end] != ':')
		return 0;
	if (memcmp(text + end - 5U, "Error", 5U) != 0)
		return 0;

	/* Succeeded: an error's name. */
	return 1;
}

/*
 * Finds the place a console line says it was made at: the last "(at
 * URL:LINE:COLUMN)" of an uncaught exception's line, else the first frame
 * "at ... URL:LINE:COLUMN" of a stack.  Gives its host and line.  Returns 1,
 * or 0 without one.
 */
static int
log_console_place(
	const char *text,
	size_t length,
	char *host,
	size_t host_size,
	unsigned long *number)
{
	size_t start;
	size_t found;
	size_t end;
	size_t at;
	size_t digit;
	size_t column;
	size_t paren;
	unsigned long line;

	/* The last "(at " of the line. */
	start = length;
	at = 0;
	for (;;) {
		found = log_find(text + at, length - at, " (at ");
		if (found == length - at)
			break;
		start = at + found + 5U;
		at = start;
	}

	/* Else the first frame of a stack, its URL after its '(' when it has one. */
	if (start == length) {
		found = log_find(text, length, "\n    at ");
		if (found == length)
			return 0;
		start = found + 8U;
		end = start + log_find(text + start, length - start, "\n");
		paren = start + log_find(text + start, end - start, " (");
		if (paren < end)
			start = paren + 2U;
	}
	end = start + log_find(text + start, length - start, "\n");

	/* The first ":digits:digits" that ends the URL (at the line's end or before ')'). */
	for (at = start; at < end; at++) {
		if (text[at] != ':')
			continue;
		line = 0;
		for (digit = at + 1U; digit < end && text[digit] >= '0' && text[digit] <= '9'; digit++)
			line = line * 10U + (unsigned long)(text[digit] - '0');
		if (digit == at + 1U || digit >= end || text[digit] != ':')
			continue;
		for (column = digit + 1U; column < end && text[column] >= '0' && text[column] <= '9'; column++)
			;
		if (column == digit + 1U || (column < end && text[column] != ')'))
			continue;

		/* Succeeded: the URL before it, and its line. */
		log_host_of(text + start, at - start, host, host_size);
		*number = line;
		return 1;
	}

	/* No place. */
	return 0;
}

/* Gives what is said of the host of a script's URL of length bytes: the host, "file" for a file, or the scheme. */
static void
log_host_of(
	const char *url,
	size_t length,
	char *host,
	size_t host_size)
{
	size_t scheme;
	size_t end;
	size_t from;
	size_t index;
	int allowed;

	/* Code that is no script of a URL. */
	if (length >= 11U && memcmp(url, "<anonymous>", 11U) == 0) {
		(void)snprintf(host, host_size, "<anonymous>");
		return;
	}

	/* A file's path, which has no scheme (the ':' of the line's number ends a word that would look like one). */
	scheme = log_scheme(url);
	if (scheme == 0U || scheme >= length) {
		(void)snprintf(host, host_size, "file");
		return;
	}

	/* Without an authority right after the scheme (data:, about:), the scheme alone. */
	if (length - scheme < 3U || url[scheme + 1U] != '/' || url[scheme + 2U] != '/') {
		(void)snprintf(host, host_size, "%.*s", (int)scheme, url);
		return;
	}

	/* The host and port, without the user information. */
	from = scheme + 3U;
	for (end = from; end < length && url[end] != '/' && url[end] != '\\' && url[end] != '?' && url[end] != '#'; end++)
		;
	for (index = from; index < end; index++) {
		if (url[index] == '@')
			from = index + 1U;
	}
	if (end == from) {
		(void)snprintf(host, host_size, "file");
		return;
	}

	/* A place written into a page's own text may hold anything: only a host's bytes are said. */
	for (index = from; index < end; index++) {
		allowed = log_host_byte(url[index]);
		if (!allowed) {
			(void)snprintf(host, host_size, "?");
			return;
		}
	}
	(void)snprintf(host, host_size, "%.*s", (int)(end - from > LOG_HOST_MAX ? LOG_HOST_MAX : end - from), url + from);
}

/* Tells whether a byte may be in a host and port: letters, digits, ".-_:[]" and the bytes of other scripts. */
static int
log_host_byte(
	char byte)
{
	char lower;

	/* A byte of another script's character. */
	if ((unsigned char)byte >= 0x80U)
		return 1;

	/* A letter or a digit. */
	lower = (char)(byte | 0x20);
	if (lower >= 'a' && lower <= 'z')
		return 1;
	if (byte >= '0' && byte <= '9')
		return 1;

	/* Succeeded: whether it is one of the host's punctuation. */
	if (byte != '\0' && strchr(".-_:[]", byte) != NULL)
		return 1;
	return 0;
}
