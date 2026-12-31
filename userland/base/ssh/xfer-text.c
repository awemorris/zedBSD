/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of scp and sftp (xfer-text.h): arguments, names from a server,
 * paths, error lines and the progress line.
 */

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#include "xfer-text.h"

/* The longest piece one character of a name is printed as: every byte of it as \ooo. */
#define TEXT_PIECE_MAX	(MB_LEN_MAX * 4U + 1U)

/* The width of the figures at the end of the progress line. */
#define TEXT_FIGURES_WIDTH	36U

/* The width taken for a terminal that does not tell its own. */
#define TEXT_DEFAULT_WIDTH	80U

/* The longest progress line made. */
#define TEXT_LINE_MAX	1024U

static int text_parse_uri(const char *text, struct xfer_place *place);
static int text_parse_colon(const char *text, const char *colon, struct xfer_place *place);
static const char *text_find_colon(const char *text);
static int text_set_authority(const char *text, size_t size, int with_port, struct xfer_place *place);
static int text_decode(const char *text, size_t size, int decode, char **decoded);
static int text_hex_digit(char digit);
static int text_read_port(const char *text, size_t size, unsigned *port);
static size_t text_escape_next(const uint8_t *name, size_t size, mbstate_t *state, char *piece, size_t *columns);
static void text_progress_print(struct xfer_progress *progress);
static void text_format_amount(uint64_t amount, char *out, size_t capacity);

/*
 * Reads one source or destination argument.
 */
int
xfer_place_parse(
	const char *text,
	const char *scheme,
	struct xfer_place *place)
{
	const char *colon;
	size_t length;
	int same;
	int error;

	/* Starts with a local path and nothing else given. */
	memset(place, 0, sizeof(*place));

	/* Takes a URI of the scheme first. */
	length = strlen(scheme);
	same = strncmp(text, scheme, length);
	if (same == 0)
		same = strncmp(text + length, "://", 3U);

	/* The scheme and "://" both match: the argument is a URI. */
	if (same == 0) {
		error = text_parse_uri(text + length + 3U, place);
		if (error != 0) {
			xfer_place_free(place);
			return error;
		}

		/* Succeeded: a remote place from the URI. */
		return 0;
	}

	/* Takes "host:path" when a ":" comes before any "/". */
	colon = text_find_colon(text);
	if (colon != NULL) {
		error = text_parse_colon(text, colon, place);
		if (error != 0) {
			xfer_place_free(place);
			return error;
		}

		/* Succeeded: a remote place. */
		return 0;
	}

	/* The whole text is a path on this machine. */
	place->path = strdup(text);
	if (place->path == NULL)
		return ENOMEM;

	/* Succeeded: a local place. */
	return 0;
}

/*
 * Frees the strings of a place.
 */
void
xfer_place_free(
	struct xfer_place *place)
{
	/* Releases the strings and forgets them. */
	free(place->user);
	free(place->host);
	free(place->path);
	memset(place, 0, sizeof(*place));
}

/*
 * Turns a remote path into the path the server takes from its own
 * starting directory.
 */
int
xfer_path_from_home(
	const char *path,
	const char **relative)
{
	/* The empty path and "~" are the starting directory. */
	*relative = ".";
	if (path[0] == '\0')
		return 0;

	/* A path that does not start with "~" is taken as it is. */
	if (path[0] != '~') {
		*relative = path;
		return 0;
	}

	/* "~user" has no meaning without a server that expands it. */
	if (path[1] != '\0' && path[1] != '/')
		return EINVAL;

	/* Leaves out "~" and the slashes after it. */
	path++;
	while (*path == '/')
		path++;

	/* What is left is the path, if anything is. */
	if (*path != '\0')
		*relative = path;

	/* Succeeded: *relative is the path from the starting directory. */
	return 0;
}

/*
 * Counts the columns a printed name takes.
 */
size_t
xfer_name_width(
	const uint8_t *name,
	size_t size)
{
	mbstate_t state;
	char piece[TEXT_PIECE_MAX];
	size_t columns;
	size_t total;
	size_t taken;
	size_t offset;

	/* Adds up what each character or escape takes. */
	memset(&state, 0, sizeof(state));
	total = 0;
	for (offset = 0; offset < size; offset += taken) {
		taken = text_escape_next(name + offset, size - offset, &state, piece, &columns);
		total += columns;
	}

	/* Succeeded: the columns. */
	return total;
}

/*
 * Finds the last name of a path.
 */
void
xfer_last_name(
	const char *path,
	const char **name,
	size_t *size)
{
	size_t end;
	size_t start;

	/* Leaves out the slashes at the end. */
	end = strlen(path);
	while (end > 0 && path[end - 1U] == '/')
		end--;

	/* The name starts after the slash before it. */
	start = end;
	while (start > 0 && path[start - 1U] != '/')
		start--;

	/* Takes the name between them. */
	*name = path + start;
	*size = end - start;

	/* "." and ".." are not names of their own. */
	if (*size == 1U && (*name)[0] == '.')
		*size = 0;

	/* ".." names the directory above. */
	if (*size == 2U &&
	    (*name)[0] == '.' &&
	    (*name)[1] == '.')
		*size = 0;
}

/*
 * Joins a directory and a name into one path.
 */
int
xfer_path_join(
	const char *directory,
	const char *name,
	size_t name_size,
	char *joined,
	size_t capacity)
{
	size_t length;
	size_t slash;

	/* A slash goes between, unless the directory ends with one or is empty. */
	length = strlen(directory);
	slash = 0;
	if (length > 0 && directory[length - 1U] != '/')
		slash = 1U;

	/* Refuses a path that does not fit, its NUL counted. */
	if (length >= capacity ||
	    name_size >= capacity - length ||
	    slash >= capacity - length - name_size)
		return ENAMETOOLONG;

	/* Writes the two parts. */
	memcpy(joined, directory, length);
	if (slash != 0)
		joined[length] = '/';

	/* Writes the name after them, and the end of the string. */
	memcpy(joined + length + slash, name, name_size);
	joined[length + slash + name_size] = '\0';

	/* Succeeded: joined holds the path. */
	return 0;
}

/*
 * Judges a name of a directory listing.
 */
int
xfer_entry_name_check(
	const uint8_t *name,
	size_t size)
{
	const void *found;

	/* Refuses no name and a name too long for a path. */
	if (size == 0 || size > XFER_PATH_MAX)
		return EPROTO;

	/* Refuses a NUL, which would cut the name short. */
	found = memchr(name, '\0', size);
	if (found != NULL)
		return EPROTO;

	/* Refuses a "/", which would leave the directory. */
	found = memchr(name, '/', size);
	if (found != NULL)
		return EPROTO;

	/* Every listing has "." and ".."; they are passed over. */
	if (size == 1U && name[0] == '.')
		return EAGAIN;

	/* And "..", the directory above. */
	if (size == 2U &&
	    name[0] == '.' &&
	    name[1] == '.')
		return EAGAIN;

	/* Succeeded: the name may be used. */
	return 0;
}

/*
 * Prints a name or a message with everything unprintable escaped.
 */
void
xfer_print_name(
	FILE *stream,
	const uint8_t *name,
	size_t size)
{
	mbstate_t state;
	char piece[TEXT_PIECE_MAX];
	size_t columns;
	size_t taken;
	size_t offset;

	/* Writes one character or escape at a time. */
	memset(&state, 0, sizeof(state));
	for (offset = 0; offset < size; offset += taken) {
		taken = text_escape_next(name + offset, size - offset, &state, piece, &columns);
		(void)fputs(piece, stream);
	}
}

/*
 * Prints one error line about a path.
 */
void
xfer_print_error(
	const char *program,
	const char *path,
	const char *reason,
	const uint8_t *detail,
	size_t detail_size)
{
	size_t length;

	/* The program and the path. */
	(void)fprintf(stderr, "%s: ", program);
	length = strlen(path);
	xfer_print_name(stderr, (const uint8_t *)path, length);

	/* The reason, and the server's words after it when there are any. */
	(void)fprintf(stderr, ": %s", reason);
	if (detail_size > 0) {
		(void)fputs(": ", stderr);
		xfer_print_name(stderr, detail, detail_size);
	}

	/* Ends the line. */
	(void)fputc('\n', stderr);
}

/*
 * Returns the monotonic clock in microseconds.
 */
int64_t
xfer_clock_us(void)
{
	struct timespec now;
	int failed;

	/* Without the clock every time is the same, and nothing is paced. */
	failed = clock_gettime(CLOCK_MONOTONIC, &now);
	if (failed != 0)
		return 0;

	/* Succeeded: the seconds and the nanoseconds as microseconds. */
	return (int64_t)now.tv_sec * 1000000 + (int64_t)(now.tv_nsec / 1000);
}

/*
 * Starts the progress line of one file.
 */
void
xfer_progress_start(
	struct xfer_progress *progress,
	const char *name,
	uint64_t total,
	uint64_t done,
	int quiet)
{
	pid_t foreground;
	pid_t group;
	size_t length;
	int terminal;

	/* Keeps what the line shows. */
	memset(progress, 0, sizeof(*progress));
	progress->total = total;
	progress->first = done;
	progress->done = done;
	length = strlen(name);
	if (length > XFER_PROGRESS_NAME_MAX)
		length = XFER_PROGRESS_NAME_MAX;

	/* Keeps the name, cut to what the line holds. */
	memcpy(progress->name, name, length);
	progress->name_size = length;

	/* Prints only on a terminal this program is in the foreground of. */
	if (quiet)
		return;

	/* Nothing is printed to a file or a pipe. */
	terminal = isatty(STDOUT_FILENO);
	if (!terminal)
		return;

	/* Nothing is printed by a program in the background. */
	foreground = tcgetpgrp(STDOUT_FILENO);
	group = getpgrp();
	if (foreground != group)
		return;

	/* The line appears after the first second, or when the file ends. */
	progress->enabled = 1;
	progress->started_us = xfer_clock_us();
	progress->printed_us = progress->started_us;
}

/*
 * Records the bytes done and refreshes the line once a second.
 */
void
xfer_progress_update(
	struct xfer_progress *progress,
	uint64_t done)
{
	int64_t now;

	/* Keeps the count even when nothing is printed. */
	progress->done = done;
	if (!progress->enabled)
		return;

	/* Prints again once a second has passed. */
	now = xfer_clock_us();
	if (now - progress->printed_us < 1000000)
		return;

	/* The line is due again. */
	progress->printed_us = now;
	text_progress_print(progress);
}

/*
 * Prints the final state of the line and ends it.
 */
void
xfer_progress_end(
	struct xfer_progress *progress)
{
	/* A line that was never shown needs no end. */
	if (!progress->enabled)
		return;

	/* Prints the last figures and moves to the next line. */
	text_progress_print(progress);
	(void)fputc('\n', stdout);
	(void)fflush(stdout);
	progress->enabled = 0;
}

/* Reads "[user@]host[:port][/path]", the part of a URI after "scheme://". */
static int
text_parse_uri(
	const char *text,
	struct xfer_place *place)
{
	const char *slash;
	const char *path;
	size_t authority;
	int error;

	/* The authority ends at the first slash. */
	slash = strchr(text, '/');
	if (slash == NULL) {
		authority = strlen(text);
		path = "";
	} else {
		authority = (size_t)(slash - text);
		path = slash + 1;
	}

	/* Takes the user, the host and the port. */
	place->remote = 1;
	error = text_set_authority(text, authority, 1, place);
	if (error != 0)
		return error;

	/* One slash is from the starting directory; a second makes the path absolute. */
	error = text_decode(path, strlen(path), 1, &place->path);
	if (error != 0)
		return error;

	/* Succeeded: the place is filled. */
	return 0;
}

/* Reads "[user@]host:path" with the ":" already found. */
static int
text_parse_colon(
	const char *text,
	const char *colon,
	struct xfer_place *place)
{
	int error;

	/* Takes the user and the host before the ":". */
	place->remote = 1;
	error = text_set_authority(text, (size_t)(colon - text), 0, place);
	if (error != 0)
		return error;

	/* Keeps the path as it is written. */
	place->path = strdup(colon + 1);
	if (place->path == NULL)
		return ENOMEM;

	/* Succeeded: the place is filled. */
	return 0;
}

/* Finds the ":" that separates a host from a path, or NULL for a local path. */
static const char *
text_find_colon(
	const char *text)
{
	const char *at;
	int bracket;

	/* A leading ":" is part of a file name. */
	if (text[0] == ':')
		return NULL;

	/* A "[" at the start or after "@" holds an address with colons of its own. */
	bracket = 0;
	if (text[0] == '[')
		bracket = 1;

	/* Looks for the first ":" before any "/". */
	for (at = text; *at != '\0'; at++) {
		if (*at == '@' && at[1] == '[')
			bracket = 1;

		/* A ":" right after the "]" ends a bracketed address. */
		if (*at == ']' &&
		    at[1] == ':' &&
		    bracket)
			return at + 1;

		/* A ":" outside brackets ends the host. */
		if (*at == ':' && !bracket)
			return at;

		/* A "/" first makes the text a local path. */
		if (*at == '/')
			return NULL;
	}

	/* No separator: the text is a local path. */
	return NULL;
}

/* Splits "[user@]host" (and ":port" in a URI) of size bytes into place. */
static int
text_set_authority(
	const char *text,
	size_t size,
	int with_port,
	struct xfer_place *place)
{
	const char *host;
	const char *end;
	const char *port;
	const char *at_sign;
	size_t host_size;
	size_t at;
	size_t index;
	int error;

	/* The user ends at the last "@". */
	at = size;
	for (index = 0; index < size; index++) {
		if (text[index] == '@')
			at = index;
	}

	/* Takes the user when one is written and it is not empty. */
	host = text;
	host_size = size;
	if (at < size) {
		if (at > 0) {
			error = text_decode(text, at, with_port, &place->user);
			if (error != 0)
				return error;
		}

		/* The host is after the "@". */
		host = text + at + 1U;
		host_size = size - at - 1U;
	}

	/* A bracketed address loses its brackets; a port follows the "]" or the host's last ":". */
	port = NULL;
	end = host + host_size;
	if (host_size > 0 && host[0] == '[') {
		host++;
		for (index = 0; host + index < end && host[index] != ']'; index++)
			continue;

		/* An unclosed bracket is refused. */
		if (host + index >= end)
			return EINVAL;

		/* The host is what the brackets hold. */
		host_size = index;
		if (host + index + 1 < end) {
			if (!with_port || host[index + 1U] != ':')
				return EINVAL;

			/* The port follows the ":" after the "]". */
			port = host + index + 2U;
		}
	} else if (with_port) {
		for (index = 0; index < host_size && host[index] != ':'; index++)
			continue;

		/* A ":" in the host starts the port. */
		if (index < host_size) {
			port = host + index + 1U;
			host_size = index;
		}
	}

	/* Reads the port of a URI. */
	if (port != NULL) {
		error = text_read_port(port, (size_t)(end - port), &place->port);
		if (error != 0)
			return error;
	}

	/* Keeps the host. */
	error = text_decode(host, host_size, with_port, &place->host);
	if (error != 0)
		return error;

	/* Refuses no host and one that ssh would take for an option. */
	if (place->host[0] == '\0' || place->host[0] == '-')
		return EINVAL;

	/* An "@" left in the host of a URI would split it again. */
	at_sign = strchr(place->host, '@');
	if (with_port && at_sign != NULL)
		return EINVAL;

	/* Succeeded: the authority is in place. */
	return 0;
}

/* Copies size bytes into a new string, undoing %XX when decode is set. */
static int
text_decode(
	const char *text,
	size_t size,
	int decode,
	char **decoded)
{
	char *made;
	size_t from;
	size_t to;
	int high;
	int low;

	/* The result is never longer than the input. */
	made = malloc(size + 1U);
	if (made == NULL)
		return ENOMEM;

	/* Copies byte by byte. */
	to = 0;
	for (from = 0; from < size; from++) {
		if (!decode || text[from] != '%') {
			made[to] = text[from];
			to++;
			continue;
		}

		/* Takes the two hexadecimal digits. */
		high = -1;
		low = -1;
		if (size - from >= 3U) {
			high = text_hex_digit(text[from + 1U]);
			low = text_hex_digit(text[from + 2U]);
		}

		/* Refuses a bad escape and an encoded NUL. */
		if (high < 0 ||
		    low < 0 ||
		    (high == 0 && low == 0)) {
			free(made);
			return EINVAL;
		}

		/* Writes the byte the escape names. */
		made[to] = (char)(high * 16 + low);
		to++;
		from += 2U;
	}

	/* Succeeded: the caller owns the string. */
	made[to] = '\0';
	*decoded = made;
	return 0;
}

/* Returns the value of a hexadecimal digit, or -1. */
static int
text_hex_digit(
	char digit)
{
	/* The decimal digits. */
	if (digit >= '0' && digit <= '9')
		return digit - '0';

	/* The letters of either case. */
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;

	/* The upper case letters. */
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Reads a port from 1 to 65535. */
static int
text_read_port(
	const char *text,
	size_t size,
	unsigned *port)
{
	unsigned number;
	size_t index;

	/* Refuses no digits. */
	if (size == 0)
		return EINVAL;

	/* Adds the digits, stopping before the number leaves the range. */
	number = 0;
	for (index = 0; index < size; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;

		/* Appends the digit. */
		number = number * 10U + (unsigned)(text[index] - '0');
		if (number > 65535U)
			return EINVAL;
	}

	/* Refuses port 0. */
	if (number == 0)
		return EINVAL;

	/* Succeeded: *port is the number. */
	*port = number;
	return 0;
}

/*
 * Gives the printed form of the character at the start of name: the
 * character itself, or every byte of it as \ooo.  Returns how many bytes
 * were taken; *columns is the width of the piece on a terminal (a wide
 * character takes two, a combining mark none).
 */
static size_t
text_escape_next(
	const uint8_t *name,
	size_t size,
	mbstate_t *state,
	char *piece,
	size_t *columns)
{
	wchar_t character;
	size_t taken;
	size_t index;
	int printable;
	int width;

	/* ASCII is one byte in every locale. */
	printable = 0;
	taken = 1U;
	width = 1;
	if (name[0] < 0x80U) {
		if (name[0] >= 0x20U && name[0] != 0x7fU)
			printable = 1;
	} else {
		/* Reads one multibyte character. */
		taken = mbrtowc(&character, (const char *)name, size, state);
		if (taken == (size_t)-1 ||
		    taken == (size_t)-2 ||
		    taken == 0 ||
		    taken > MB_LEN_MAX) {
			/* A broken or cut character is escaped one byte at a time. */
			memset(state, 0, sizeof(*state));
			taken = 1U;
		} else if (character > 0x9f) {
			/* The C1 controls (0x80 to 0x9f) are never printed as they are. */
			printable = iswprint((wint_t)character);

			/* A character the width table gives no width is escaped too, so the columns stay true. */
			width = wcwidth(character);
			if (width < 0)
				printable = 0;
		}
	}

	/* Writes the character, or its bytes as octal escapes. */
	if (printable) {
		memcpy(piece, name, taken);
		piece[taken] = '\0';
		*columns = (size_t)width;
	} else {
		for (index = 0; index < taken; index++)
			(void)sprintf(piece + index * 4U, "\\%03o", (unsigned)name[index]);

		/* Each escaped byte takes four columns. */
		*columns = taken * 4U;
	}

	/* Returns the bytes taken. */
	return taken;
}

/* Prints the progress line over the previous one. */
static void
text_progress_print(
	struct xfer_progress *progress)
{
	struct winsize window;
	mbstate_t state;
	char line[TEXT_LINE_MAX];
	char piece[TEXT_PIECE_MAX];
	char amount[32];
	char rate[32];
	char remaining[32];
	uint64_t elapsed;
	uint64_t speed;
	uint64_t left;
	uint64_t percent;
	size_t width;
	size_t name_width;
	size_t columns;
	size_t used;
	size_t length;
	size_t offset;
	size_t taken;
	size_t piece_size;
	int failed;

	/* The width of the terminal. */
	width = TEXT_DEFAULT_WIDTH;
	failed = ioctl(STDOUT_FILENO, TIOCGWINSZ, &window);
	if (failed == 0 && window.ws_col > 0)
		width = window.ws_col;

	/* Keeps the line within its buffer. */
	if (width > TEXT_LINE_MAX / 2U)
		width = TEXT_LINE_MAX / 2U;

	/* The name gets what the figures leave, and 8 columns on a narrow terminal. */
	name_width = 8U;
	if (width > TEXT_FIGURES_WIDTH + 8U)
		name_width = width - TEXT_FIGURES_WIDTH;

	/* The name, escaped and cut to its column. */
	memset(&state, 0, sizeof(state));
	used = 0;
	length = 0;
	for (offset = 0; offset < progress->name_size; offset += taken) {
		taken = text_escape_next(progress->name + offset, progress->name_size - offset, &state, piece, &columns);
		piece_size = strlen(piece);
		if (used + columns > name_width || length + piece_size >= sizeof(line) / 2U)
			break;

		/* Appends the piece. */
		memcpy(line + length, piece, piece_size);
		length += piece_size;
		used += columns;
	}

	/* Pads the name to the column. */
	while (used < name_width && length + 1U < sizeof(line) / 2U) {
		line[length] = ' ';
		length++;
		used++;
	}

	/* The share done, the speed since the start and the time left. */
	percent = 100U;
	if (progress->total > progress->done)
		percent = progress->done / (progress->total / 100U + 1U);

	/* The speed since the start. */
	elapsed = (uint64_t)(xfer_clock_us() - progress->started_us);
	speed = 0;
	if (elapsed > 0 && progress->done >= progress->first)
		speed = (progress->done - progress->first) * 1000000U / elapsed;

	/* The count and the speed, each with a unit. */
	text_format_amount(progress->done, amount, sizeof(amount));
	text_format_amount(speed, rate, sizeof(rate));

	/* The time left, when the speed is known and it is under 100 hours. */
	remaining[0] = '\0';
	if (speed > 0 && progress->total > progress->done) {
		left = (progress->total - progress->done) / speed;
		if (left < 360000U)
			(void)snprintf(remaining, sizeof(remaining), "%02lu:%02lu", (unsigned long)(left / 60U), (unsigned long)(left % 60U));
	}

	/* Writes the line over the last one. */
	line[length] = '\0';
	(void)printf("\r%s %3lu%% %7s %7s/s %6s", line, (unsigned long)percent, amount, rate, remaining);
	(void)fflush(stdout);
}

/* Formats a byte count with a unit that keeps it under five digits. */
static void
text_format_amount(
	uint64_t amount,
	char *out,
	size_t capacity)
{
	static const char *const units[] = { "B", "KB", "MB", "GB", "TB", "PB", "EB" };
	unsigned unit;

	/* Divides until four digits are enough. */
	unit = 0;
	while (amount >= 10000U && unit + 1U < sizeof(units) / sizeof(units[0])) {
		amount /= 1024U;
		unit++;
	}

	/* Writes the number and its unit. */
	(void)snprintf(out, capacity, "%lu%s", (unsigned long)amount, units[unit]);
}
