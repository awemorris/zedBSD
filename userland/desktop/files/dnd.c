/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drag and drop with other windows through the compositor: the
 * compositor's side of ui-drag.c, through libkeiland's window.
 *
 * Items dragged out of the window offer their file names as
 * "text/uri-list" (file:// URIs, one per line) and as text (a path a line)
 * with the move and copy actions, and the compositor carries the drag (answering
 * the press that started it); its end (dropped or not) comes among the
 * window's inputs (window.c).  A drag of file names coming over the window
 * comes as the drop events: the interface finds its target and the main
 * loop answers the compositor (the names taken or not, move preferred); at the
 * drop the names are read (the window's own drag's directly) and the drop
 * is finished with the action carried out, or given up.
 */

#include "window.h"

#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* The most names tried for a dropped picture's or text's new file ("Image", "Image 2", ...). */
#define DND_NAME_TRIES		1000

/* The type that carries file names, and the text of the paths (a line each) for applications that take text. */
#define DND_URI_LIST		"text/uri-list"
#define DND_TEXT		"text/plain;charset=utf-8"

static int dnd_uris(char *const *paths, size_t count, char **text, size_t *length);
static int dnd_parse(const char *text, size_t length, char ***paths, size_t *count);
static int dnd_lines(char *const *paths, size_t count, char **text, size_t *length);
static int dnd_hex(int character);
static int dnd_local_host(const char *host, size_t length);
static int dnd_write_new(const char *folder, const char *stem, const char *extension, const char *data, size_t length, char *path, size_t size);

/*
 * Starts a drag and drop of paths from the window, answering the press
 * that started the drag within it, with the picture the compositor shows at
 * the pointer (NULL for its own badge).  Returns 0, or an errno value (the
 * interface then ends its drag).
 */
int
fm_dnd_start(
	struct fm_window *window,
	char *const *paths,
	size_t count,
	const struct kl_drag_icon *icon)
{
	struct kl_drag_data data[2];
	char *uris;
	char *text;
	size_t uris_length;
	size_t text_length;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;
	int error;

	/* With a drag already, there is none. */
	if (window->dragging)
		return ENOTSUP;

	/* The names it offers, as URIs and as text. */
	error = dnd_uris(paths, count, &uris, &uris_length);
	if (error != 0)
		return error;
	error = dnd_lines(paths, count, &text, &text_length);
	if (error != 0) {
		free(uris);
		return error;
	}

	/* The drag, which moves, copies or asks (the window keeps copies of the names). */
	data[0].type = DND_URI_LIST;
	data[0].data = uris;
	data[0].length = uris_length;
	data[1].type = DND_TEXT;
	data[1].data = text;
	data[1].length = text_length;
	error = kl_window_start_drag_icon(window->kui, data, 2U, KL_DND_COPY | KL_DND_MOVE | KL_DND_ASK, window->button_serial, icon);
	free(uris);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the compositor carries it from the window's surface. */
	window->dragging = 1;
	said_length = typed_log_bytes(length_room, uris_length);
	fm_log("DND start items=%lu%s", (unsigned long)count, said_length);
	return 0;
}

/*
 * Answers the compositor for the drag over the window: its file names are taken
 * with the actions accepted (FM_DND_*) and the one preferred, or not (0).
 */
void
fm_dnd_answer(
	struct fm_window *window,
	int accept,
	uint32_t preferred)
{
	/* The actions with the one preferred, or nothing. */
	if (accept != 0) {
		kl_window_answer_drop(window->kui, (unsigned)accept, preferred);
	} else {
		kl_window_answer_drop(window->kui, 0U, 0U);
	}
}

/*
 * Answers the compositor for a picture or text over the desktop:
 * taken as a copy, or not.
 */
void
fm_dnd_answer_content(
	struct fm_window *window,
	int accept)
{
	/* A copy, or nothing. */
	if (accept != 0) {
		kl_window_answer_drop(window->kui, KL_DND_COPY, KL_DND_COPY);
	} else {
		kl_window_answer_drop(window->kui, 0U, 0U);
	}
}

/*
 * Reads the picture or the text dropped on the window and writes it into
 * a new file of a folder: a picture as "Image.png", text as
 * "Text Clipping.txt" (in the user's language), with " 2", " 3" ... when
 * the name is taken.  Returns 0 with the new file's path, or an errno
 * value.
 */
int
fm_dnd_receive_content(
	struct fm_window *window,
	const char *folder,
	char *path,
	size_t size)
{
	const char *stem;
	const char *extension;
	unsigned type;
	size_t length;
	char *data;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;
	int error;

	/* Nothing yet. */
	path[0] = '\0';

	/* What was dropped. */
	error = kl_window_receive_drop(window->kui, &data, &length, &type);
	if (error != 0)
		return error;

	/* A picture or text, each with its name. */
	if (type == KL_DROP_IMAGE) {
		stem = kl_tr("Image");
		extension = ".png";
	} else if (type == KL_DROP_TEXT) {
		stem = kl_tr("Text Clipping");
		extension = ".txt";
	} else {
		free(data);
		return ENOENT;
	}

	/* The new file. */
	error = dnd_write_new(folder, stem, extension, data, length, path, size);
	free(data);
	if (error != 0)
		return error;

	/* Succeeded: the file written. */
	said_length = typed_log_bytes(length_room, length);
	fm_log("DND content path=%s%s type=%u", path, said_length, type);
	return 0;
}

/*
 * Reads the file names of the drag dropped on the window.  Returns 0 with
 * the paths (fm_paths_free frees them), or an errno value.
 */
int
fm_dnd_receive(
	struct fm_window *window,
	char ***paths,
	size_t *count)
{
	unsigned type;
	size_t length;
	char *text;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;
	int error;

	/* Nothing yet. */
	*paths = NULL;
	*count = 0;

	/* The names, as the source wrote them. */
	error = kl_window_receive_drop(window->kui, &text, &length, &type);
	if (error != 0)
		return error;
	if (type != KL_DROP_URIS) {
		free(text);
		return ENOENT;
	}

	/* The names from the text. */
	error = 0;
	if (text != NULL)
		error = dnd_parse(text, length, paths, count);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the paths dropped. */
	said_length = typed_log_bytes(length_room, length);
	fm_log("DND receive%s items=%lu", said_length, (unsigned long)*count);
	return 0;
}

/*
 * Tells the compositor that the drop is done with an action (the one chosen
 * after "ask" is said first), and lets its offer go.
 */
void
fm_dnd_finish(
	struct fm_window *window,
	uint32_t action)
{
	/* Finished with the action. */
	kl_window_finish_drop(window->kui, action);
}

/*
 * Gives up a dropped drag (its "ask" was cancelled): the offer goes without
 * its finish, and the compositor cancels the drag's source.
 */
void
fm_dnd_abort(
	struct fm_window *window)
{
	/* Given up. */
	kl_window_finish_drop(window->kui, 0U);
}

/*
 * Writes paths as a "text/uri-list": a file:// URI a line (CRLF), with the
 * bytes outside the unreserved set and "/" written as %XX.  Returns 0 with
 * the text (the caller frees it), or ENOMEM.
 */
static int
dnd_uris(
	char *const *paths,
	size_t count,
	char **text,
	size_t *length)
{
	static const char hex[] = "0123456789ABCDEF";
	const unsigned char *byte;
	size_t capacity;
	size_t used;
	size_t index;
	char *out;
	int plain;

	/* Room for the worst case: every byte as %XX, the scheme and the line's end. */
	capacity = 1;
	for (index = 0; index < count; index++)
		capacity += strlen(paths[index]) * 3U + 16U;
	out = malloc(capacity);
	if (out == NULL)
		return ENOMEM;

	/* Each path. */
	used = 0;
	for (index = 0; index < count; index++) {
		/* The scheme. */
		memcpy(out + used, "file://", 7U);
		used += 7U;

		/* Each byte, plain or written as %XX. */
		for (byte = (const unsigned char *)paths[index]; *byte != '\0'; byte++) {
			plain = 0;
			if ((*byte >= 'a' && *byte <= 'z') || (*byte >= 'A' && *byte <= 'Z') || (*byte >= '0' && *byte <= '9'))
				plain = 1;
			if (*byte == '/' || *byte == '-' || *byte == '_' || *byte == '.' || *byte == '~')
				plain = 1;
			if (plain) {
				out[used++] = (char)*byte;
			} else {
				out[used++] = '%';
				out[used++] = hex[*byte >> 4];
				out[used++] = hex[*byte & 15U];
			}
		}

		/* The line's end. */
		out[used++] = '\r';
		out[used++] = '\n';
	}

	/* Succeeded: the text. */
	out[used] = '\0';
	*text = out;
	*length = used;
	return 0;
}

/*
 * Reads a "text/uri-list" into paths: each file:// line of this machine
 * (comments, other schemes and other hosts left out), its %XX bytes decoded
 * and the slashes a folder's URI may end in taken off.  A line with a NUL or
 * an encoded slash is left out: its path would not be the one it names.
 * Returns 0 with the paths, or ENOMEM.
 */
static int
dnd_parse(
	const char *text,
	size_t length,
	char ***paths,
	size_t *count)
{
	const char *line;
	const char *end;
	const char *from;
	char **grown;
	char *path;
	size_t used;
	int scheme;
	int local;
	int refused;
	int high;
	int low;

	/* Each line. */
	line = text;
	while (line < text + length) {
		/* The line's end (LF, with or without CR). */
		end = line;
		while (end < text + length && *end != '\n')
			end++;

		/* Only a file URI with a path ("file://" and an optional host, then "/"). */
		from = NULL;
		scheme = 1;
		if ((size_t)(end - line) > 7U)
			scheme = strncmp(line, "file://", 7U);
		if (scheme == 0) {
			from = line + 7;
			while (from < end && *from != '/')
				from++;

			/* A path on another machine is not one here. */
			local = dnd_local_host(line + 7, (size_t)(from - (line + 7)));
			if (local == 0)
				from = NULL;
		}

		/* The path, decoded. */
		if (from != NULL && from < end) {
			path = malloc((size_t)(end - from) + 1U);
			if (path == NULL)
				return ENOMEM;
			used = 0;
			refused = 0;
			while (from < end && *from != '\r') {
				/* A %XX byte's two digits, when there are. */
				high = -1;
				low = -1;
				if (*from == '%' && from + 2 < end) {
					high = dnd_hex(from[1]);
					low = dnd_hex(from[2]);
				}

				/* A NUL would cut the path short, and an encoded slash would split a name. */
				if (*from == '\0' || (high >= 0 && low >= 0 && (high * 16 + low == 0 || high * 16 + low == '/'))) {
					refused = 1;
					break;
				}

				/* The byte it stands for, or the character as it is. */
				if (high >= 0 && low >= 0) {
					path[used++] = (char)(high * 16 + low);
					from += 3;
				} else {
					path[used++] = *from;
					from++;
				}
			}

			/* A refused line gives no path. */
			if (refused != 0) {
				free(path);
				line = end + 1;
				continue;
			}

			/* The end of the path. */
			path[used] = '\0';

			/* Takes the slashes off the end, so that the path ends in the item's name (the root stays "/"). */
			used = strlen(path);
			while (used > 1U && path[used - 1U] == '/') {
				used--;
				path[used] = '\0';
			}

			/* One more path. */
			grown = realloc(*paths, (*count + 1U) * sizeof(*grown));
			if (grown == NULL) {
				free(path);
				return ENOMEM;
			}

			/* The path joins the others. */
			*paths = grown;
			(*paths)[*count] = path;
			(*count)++;
		}

		/* The next line. */
		line = end + 1;
	}

	/* Succeeded: the paths. */
	return 0;
}

/*
 * Writes paths as text: each on a line of its own.  Returns 0 with the
 * text (the caller frees it), or ENOMEM.
 */
static int
dnd_lines(
	char *const *paths,
	size_t count,
	char **text,
	size_t *length)
{
	size_t capacity;
	size_t used;
	size_t size;
	size_t index;
	char *out;

	/* Room for every path and its line break. */
	capacity = 1;
	for (index = 0; index < count; index++)
		capacity += strlen(paths[index]) + 1U;
	out = malloc(capacity);
	if (out == NULL)
		return ENOMEM;

	/* Each path and its line break. */
	used = 0;
	for (index = 0; index < count; index++) {
		size = strlen(paths[index]);
		memcpy(out + used, paths[index], size);
		used += size;
		out[used++] = '\n';
	}

	/* Succeeded: the text. */
	out[used] = '\0';
	*text = out;
	*length = used;
	return 0;
}

/* Returns a hexadecimal digit's value, or -1. */
static int
dnd_hex(
	int character)
{
	/* The three ranges. */
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Tells whether a URI's host is this machine: none, "localhost" or its own name. */
static int
dnd_local_host(
	const char *host,
	size_t length)
{
	char name[256];
	size_t size;
	int status;
	int differs;

	/* No host is here. */
	if (length == 0U)
		return 1;

	/* "localhost" is too. */
	if (length == 9U) {
		differs = strncasecmp(host, "localhost", 9U);
		if (differs == 0)
			return 1;
	}

	/* The machine's own name. */
	status = gethostname(name, sizeof(name));
	if (status != 0)
		return 0;
	name[sizeof(name) - 1U] = '\0';
	size = strlen(name);
	if (size != length)
		return 0;
	differs = strncasecmp(host, name, length);
	if (differs != 0)
		return 0;

	/* It is this one. */
	return 1;
}

/*
 * Writes data into a new file of a folder, named the stem and the
 * extension, or the stem with " 2", " 3" ... while a name is taken (never
 * over a file).  Returns 0 with the path, or an errno value.
 */
static int
dnd_write_new(
	const char *folder,
	const char *stem,
	const char *extension,
	const char *data,
	size_t length,
	char *path,
	size_t size)
{
	size_t written;
	ssize_t count;
	int descriptor;
	int number;
	int fitted;
	int closed;
	int error;

	/* The first name not taken, made by this call alone (O_EXCL). */
	descriptor = -1;
	for (number = 1; number <= DND_NAME_TRIES; number++) {
		/* The name with its number (none for the first). */
		if (number == 1) {
			fitted = snprintf(path, size, "%s/%s%s", folder, stem, extension);
		} else {
			fitted = snprintf(path, size, "%s/%s %d%s", folder, stem, number, extension);
		}

		/* A name that does not fit is no file. */
		if (fitted < 0 || (size_t)fitted >= size)
			return ENAMETOOLONG;

		/* Made, or taken already. */
		descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
		if (descriptor >= 0)
			break;
		if (errno != EEXIST)
			return errno;
	}

	/* Every name taken. */
	if (descriptor < 0)
		return EEXIST;

	/* All of the data. */
	written = 0;
	error = 0;
	while (written < length) {
		count = write(descriptor, data + written, length - written);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			error = errno;
			if (error == 0)
				error = EIO;
			break;
		}

		/* The part written. */
		written += (size_t)count;
	}

	/* The file closed; a short one stays for the user to see, with the error reported. */
	closed = close(descriptor);
	if (closed != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	/* Succeeded: the new file. */
	return 0;
}
