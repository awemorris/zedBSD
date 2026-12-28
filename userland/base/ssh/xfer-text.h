/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of scp and sftp: the "host:path" and URI forms of an
 * argument, the names a server sends (which of them may become names on
 * this side, and how they are printed), path strings, error lines and
 * the progress line.
 *
 * A server's bytes reach a terminal only through xfer_print_name and the
 * functions here that call it: a byte or a character that is not
 * printable in the locale is written as \ooo.  The caller sets the
 * locale of LC_CTYPE; without it only ASCII is printable.
 */

#ifndef SSH_XFER_TEXT_H
#define SSH_XFER_TEXT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The longest path on either side, the same as the protocol's limit. */
#define XFER_PATH_MAX	4096U

/* The most bytes of a name the progress line keeps. */
#define XFER_PROGRESS_NAME_MAX	512U

/*
 * One source or destination argument: a path on this machine, or a path
 * on a remote host with the user and the port given for it.  port 0 means
 * none was given; user is NULL when none was given.  The strings are
 * allocated by xfer_place_parse and freed by xfer_place_free.
 */
struct xfer_place {
	int remote;
	char *user;
	char *host;
	unsigned port;
	char *path;
};

/*
 * The progress line of one file, from xfer_progress_start to
 * xfer_progress_end.  A line that is not enabled prints nothing.
 */
struct xfer_progress {
	int enabled;
	int64_t started_us;
	int64_t printed_us;
	uint64_t total;
	uint64_t first;
	uint64_t done;
	size_t name_size;
	uint8_t name[XFER_PROGRESS_NAME_MAX];
};

/*
 * Reads "[user@]host:[path]", "[user@][v6]:[path]" or
 * "scheme://[user@]host[:port][/path]" into place; anything else is a
 * local path.  Returns 0, EINVAL (a bad URI, or an empty host or one that
 * starts with "-") or ENOMEM.
 */
int xfer_place_parse(const char *text, const char *scheme, struct xfer_place *place);

/* Frees the strings of place and clears it. */
void xfer_place_free(struct xfer_place *place);

/*
 * Gives a remote path as the server takes it: "" and "~" are ".", "~/x"
 * is "x".  *relative points into path or at a constant.  Returns 0 or
 * EINVAL ("~user").
 */
int xfer_path_from_home(const char *path, const char **relative);

/*
 * Finds the last name of a path, its trailing slashes left out.  *size is
 * 0 when there is none, or when it is "." or "..".
 */
void xfer_last_name(const char *path, const char **name, size_t *size);

/* Writes directory, "/" and name into joined (capacity bytes).  Returns 0 or ENAMETOOLONG. */
int xfer_path_join(const char *directory, const char *name, size_t name_size, char *joined, size_t capacity);

/*
 * Judges a name of a directory listing before it becomes part of a path:
 * 0 use it, EAGAIN pass over it ("." and ".."), EPROTO refuse it (empty,
 * a "/" or a NUL inside, or too long).
 */
int xfer_entry_name_check(const uint8_t *name, size_t size);

/* Writes name to stream with every byte that is not printable as \ooo. */
void xfer_print_name(FILE *stream, const uint8_t *name, size_t size);

/* Returns the columns of a terminal that xfer_print_name fills with the name. */
size_t xfer_name_width(const uint8_t *name, size_t size);

/* Writes "program: path: reason[: detail]" to stderr; path and detail go through xfer_print_name. */
void xfer_print_error(const char *program, const char *path, const char *reason, const uint8_t *detail, size_t detail_size);

/* Returns a clock that only moves forward, in microseconds. */
int64_t xfer_clock_us(void);

/*
 * Starts the progress line of a file of total bytes (0 when not known) of
 * which done are there already.  It prints only when quiet is 0 and
 * standard output is a terminal this program is in the foreground of.
 */
void xfer_progress_start(struct xfer_progress *progress, const char *name, uint64_t total, uint64_t done, int quiet);

/* Records that done bytes are there and prints the line at most once a second. */
void xfer_progress_update(struct xfer_progress *progress, uint64_t done);

/* Prints the line a last time and leaves it on the screen. */
void xfer_progress_end(struct xfer_progress *progress);

#endif
