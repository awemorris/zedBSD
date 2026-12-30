/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Image Viewer shares with Files: moving the image shown to the trash,
 * and the applications that open it.
 *
 * Both are Files' own code, built into the viewer from Files' sources, so
 * that the two follow one set of rules: the trash is the freedesktop.org
 * Trash with a volume's own trash for an image on another file system
 * (files/trash.c), and the applications are the ones Files offers for the
 * image's type, its chosen default first (files/apps.c).  Nothing here
 * draws or knows about the window.
 *
 * An image already in a trash is left where it is, as Files leaves it: a
 * second move would rename it and lose where it was.
 *
 * The images moved to the trash are remembered, so that Undo can put them
 * back where they were: never over a file that is there, and the trash's
 * record of one goes only once it is back.
 */

#include "imageview.h"
#include "userland/desktop/files/files.h"
#include "userland/desktop/paths.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The program that keeps a picture and sets it as the wallpaper. */
#define SHARE_SETTINGS		KEILAND_BINDIR "/settings"

/* How many bytes one step of a copy into a trash on another file system moves. */
#define SHARE_COPY_CHUNK	65536U

/* How many images moved to the trash Undo remembers; the oldest is forgotten first. */
#define SHARE_UNDO_MAX		16U

/*
 * One image moved to the trash: the whole path it had, and its path among
 * the trash's files.
 */
struct share_trashed {
	char original[FM_OPS_PATH_MAX];
	char trashed[FM_OPS_PATH_MAX];
};

/*
 * The images this window moved to the trash, the newest last (Undo takes
 * them back in that order).  Only the first share_undo_count entries hold
 * anything; they last as long as the program, and nothing else than this
 * file touches them.
 */
static struct share_trashed share_undo[SHARE_UNDO_MAX];
static size_t share_undo_count;

static int share_ways(const char *path, const char *format, struct ow_way *openers);
static int share_absolute(const char *path, char *absolute, size_t size);
static int share_trash_place(const char *path, const struct stat *status, char *trashed, size_t size);
static void share_remember(const char *original, const char *trashed);
static int share_put_back(const struct share_trashed *entry, mode_t mode);
static int share_copy(const char *source, const char *target, mode_t mode);
static int share_copy_bytes(int in, int out);
static const char *share_type(const char *format);
static const char *share_base(const char *path);

/*
 * Attaches the application and the window the applications that open an
 * image are started from.
 */
void
iv_share_attach(
	struct kl_app *app,
	struct kl_window *window)
{
	/* Files' starts, from the viewer's application and window. */
	fm_apps_attach(app, window);
}

/*
 * Asks Settings to set an image as the wallpaper: it keeps a copy of its own
 * and shows how it went on its Wallpaper page.
 *
 * Returns 0, or the errno value of the path or of a start that failed.
 */
int
iv_share_wallpaper(
	const char *path)
{
	char absolute[FM_OPS_PATH_MAX];
	char *arguments[5];
	int error;

	/* Settings takes a path from the root. */
	error = share_absolute(path, absolute, sizeof(absolute));
	if (error != 0)
		return error;

	/* Settings, on its Wallpaper page, with the picture. */
	arguments[0] = SHARE_SETTINGS;
	arguments[1] = "wallpaper";
	arguments[2] = "set";
	arguments[3] = absolute;
	arguments[4] = NULL;
	error = fm_apps_spawn(arguments);
	if (error != 0)
		return error;

	/* Succeeded: Settings is on its way. */
	return 0;
}

/*
 * Moves a file to its trash (the home trash, or its volume's), with the
 * record of where it was, and writes where it went in the trash.
 *
 * Returns 0, EALREADY for a file that is in a trash already (nothing is
 * changed), or another errno value with the file where it was.
 */
int
iv_share_trash(
	const char *path,
	char *trashed,
	size_t size)
{
	struct stat status;
	char absolute[FM_OPS_PATH_MAX];
	char trash[FM_OPS_PATH_MAX];
	int error;

	/* Only a file that is there. */
	error = lstat(path, &status);
	if (error != 0)
		return errno;

	/* The record of where it was means nothing without the whole path. */
	error = share_absolute(path, absolute, sizeof(absolute));
	if (error != 0)
		return error;

	/* A file among a trash's files is in the trash already. */
	error = fm_trash_of(absolute, trash, sizeof(trash));
	if (error == 0)
		return EALREADY;

	/* The path as given too: a home reached through a link names its trash by the link. */
	if (path[0] == '/') {
		error = fm_trash_of(path, trash, sizeof(trash));
		if (error == 0)
			return EALREADY;
	}

	/* The file into its trash. */
	error = share_trash_place(absolute, &status, trashed, size);
	if (error != 0)
		return error;

	/* Undo can take it back. */
	share_remember(absolute, trashed);

	/* Succeeded: the file is in the trash. */
	return 0;
}

/*
 * Puts the last image moved to the trash back where it was, and writes that
 * path.  A file that is there is never replaced, and the trash's record of
 * the image goes only once it is back.
 *
 * Returns 0, ENOENT when there is nothing to put back or the image is no
 * longer in the trash (it is then forgotten), EEXIST when another file is
 * where it was, ENOTDIR when the folder it was in is gone, or another errno
 * value (the image stays in the trash, and can be tried again).
 */
int
iv_share_undo(
	char *path,
	size_t size)
{
	struct share_trashed *entry;
	struct stat status;
	char trash[FM_OPS_PATH_MAX];
	char original[FM_OPS_PATH_MAX];
	char record[2 * FM_OPS_PATH_MAX + 32];
	time_t deleted;
	int match;
	int error;

	/* Without an image moved there is nothing to put back. */
	if (share_undo_count == 0U)
		return ENOENT;

	/* The newest one. */
	entry = &share_undo[share_undo_count - 1U];

	/* It must still be in the trash; one emptied out or restored elsewhere is forgotten. */
	error = lstat(entry->trashed, &status);
	if (error != 0) {
		error = errno;
		if (error == ENOENT)
			share_undo_count--;
		return error;
	}

	/*
	 * And it must still be that image: the record names where it was.
	 * Another file may have taken the name since the trash was emptied.
	 */
	error = fm_trash_of(entry->trashed, trash, sizeof(trash));
	if (error == 0)
		error = fm_trash_info_read(trash, share_base(entry->trashed), original, sizeof(original), &deleted);
	if (error != 0) {
		share_undo_count--;
		return ENOENT;
	}

	/* A record of another path is of another file. */
	match = strcmp(original, entry->original);
	if (match != 0) {
		share_undo_count--;
		return ENOENT;
	}

	/* The image back to its place. */
	error = share_put_back(entry, status.st_mode);

	/* A folder that is gone is told apart from an image that left the trash. */
	if (error == ENOENT)
		return ENOTDIR;
	if (error != 0)
		return error;

	/* Only now the record goes; a record left behind names a file the trash no longer has. */
	snprintf(record, sizeof(record), "%s/info/%s.trashinfo", trash, share_base(entry->trashed));
	(void)unlink(record);

	/* The path for the caller; the image is remembered no longer. */
	snprintf(path, size, "%s", entry->original);
	share_undo_count--;

	/* Succeeded: the image is where it was. */
	return 0;
}

/*
 * Reports whether Undo has an image to put back.
 */
int
iv_share_can_undo(void)
{
	/* Any image moved to the trash and not yet put back. */
	if (share_undo_count != 0U)
		return 1;

	/* Nothing moved. */
	return 0;
}

/*
 * Lists the names of the applications that open an image of a format
 * ("PNG", "JPEG" or "GIF"), as Files offers them, the default first.
 *
 * Returns how many there are (at most capacity).
 */
int
iv_share_openers(
	const char *path,
	const char *format,
	char names[][IV_OPENER_NAME],
	int capacity)
{
	struct ow_way openers[FM_OPENERS];
	size_t length;
	int count;
	int index;

	/* The ways Files offers for the image's type. */
	count = share_ways(path, format, openers);
	if (count > capacity)
		count = capacity;

	/* Their names, for the menu (cut to the menu's length). */
	for (index = 0; index < count; index++) {
		length = strlen(openers[index].name);
		if (length >= IV_OPENER_NAME)
			length = IV_OPENER_NAME - 1;
		memcpy(names[index], openers[index].name, length);
		names[index][length] = '\0';
	}

	/* Reports how many there are. */
	return count;
}

/*
 * Opens an image in the application at a place of iv_share_openers' list.
 *
 * Returns 0, ENOENT when there is no such application, or the errno value
 * of a start that failed.
 */
int
iv_share_open_with(
	const char *path,
	const char *format,
	int index)
{
	struct ow_way openers[FM_OPENERS];
	int count;
	int error;

	/* The ways for the image's type again (the lists may have changed). */
	count = share_ways(path, format, openers);
	if (index < 0 || index >= count)
		return ENOENT;

	/* The application, started on the image apart from the viewer. */
	error = fm_apps_launch(&openers[index], path);
	if (error != 0)
		return error;

	/* Succeeded: the application is on its way. */
	return 0;
}

/*
 * Writes a line of Files' log for the code shared with it, as the
 * viewer's own (Files' launch says what it started).
 */
void
fm_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The viewer's prefix, the message and the end of the line, at once. */
	fputs("IMAGEVIEW ", stderr);
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
	fflush(stderr);
}

/*
 * Fills the ways Files offers for an image of a format, less Quick Look
 * (Files' own window, which the viewer has no use for); reports how many.
 */
static int
share_ways(
	const char *path,
	const char *format,
	struct ow_way *openers)
{
	struct fm_mime mime;
	int count;
	int kept;
	int index;
	int quicklook;

	/* The image's type, as Files knows it. */
	memset(&mime, 0, sizeof(mime));
	mime.type = share_type(format);
	mime.kind = "Image";

	/* The ways Files offers for that type. */
	count = fm_apps_for(path, &mime, S_IFREG | 0644, openers, FM_OPENERS);

	/* Each way but Quick Look is kept, in its order. */
	kept = 0;
	for (index = 0; index < count; index++) {
		quicklook = fm_apps_is_quicklook(&openers[index]);
		if (quicklook != 0)
			continue;
		if (kept != index)
			openers[kept] = openers[index];
		kept++;
	}

	/* Reports how many ways are kept. */
	return kept;
}

/*
 * Writes the whole path of a file: its folder resolved, and its own name
 * as given, so that a link is named itself and not what it leads to.
 *
 * Returns 0, or an errno value.
 */
static int
share_absolute(
	const char *path,
	char *absolute,
	size_t size)
{
	char folder[FM_OPS_PATH_MAX];
	const char *base;
	char *resolved;
	int written;

	/* The folder as given; a bare name is in the working folder. */
	base = share_base(path);
	if (base == path) {
		written = snprintf(folder, sizeof(folder), ".");
	} else {
		written = snprintf(folder, sizeof(folder), "%.*s", (int)(base - path), path);
	}

	/* A folder too long for a path is refused, not cut. */
	if (written < 0 || (size_t)written >= sizeof(folder))
		return ENAMETOOLONG;

	/* The folder from the root; the root itself needs no slash after it. */
	resolved = realpath(folder, NULL);
	if (resolved == NULL)
		return errno;
	if (strcmp(resolved, "/") == 0) {
		written = snprintf(absolute, size, "/%s", base);
	} else {
		written = snprintf(absolute, size, "%s/%s", resolved, base);
	}
	free(resolved);

	/* A whole path too long is refused as well. */
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the whole path is written. */
	return 0;
}

/*
 * Moves a file into its trash: the record first, then a rename, or a copy
 * and the file's removal across file systems.  Returns 0, or an errno value
 * with nothing of it left in the trash.
 */
static int
share_trash_place(
	const char *path,
	const struct stat *status,
	char *trashed,
	size_t size)
{
	char trash[FM_OPS_PATH_MAX];
	char name[FM_OPS_PATH_MAX];
	char record[2 * FM_OPS_PATH_MAX + 32];
	int written;
	int error;

	/* The file's trash: its volume's, or the home trash. */
	error = fm_trash_for(path, trash, sizeof(trash));
	if (error != 0)
		return error;

	/* A name in the trash nothing has. */
	error = fm_trash_name(trash, share_base(path), name, sizeof(name));
	if (error != 0)
		return error;

	/* Where the file goes among the trash's files. */
	written = snprintf(trashed, size, "%s/files/%s", trash, name);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* The record of where it was and when. */
	snprintf(record, sizeof(record), "%s/info/%s.trashinfo", trash, name);
	error = fm_trash_info_write(record, path, time(NULL));
	if (error != 0)
		return error;

	/* Within one file system a rename. */
	error = rename(path, trashed);
	if (error == 0)
		return 0;
	error = errno;

	/* Another failure than a crossing of file systems takes the record back. */
	if (error != EXDEV) {
		(void)unlink(record);
		return error;
	}

	/* Across file systems a copy, then the file's removal. */
	error = share_copy(path, trashed, status->st_mode);
	if (error == 0) {
		error = unlink(path);
		if (error != 0)
			error = errno;
	}

	/* A copy or a removal that failed leaves the file where it was, and nothing in the trash. */
	if (error != 0) {
		(void)unlink(trashed);
		(void)unlink(record);
		return error;
	}

	/* Succeeded: the file is in the trash. */
	return 0;
}

/* Remembers an image moved to the trash for Undo, forgetting the oldest when the list is full. */
static void
share_remember(
	const char *original,
	const char *trashed)
{
	struct share_trashed *entry;
	size_t original_length;
	size_t trashed_length;

	/* A path too long to keep whole is not remembered (it could name another file). */
	original_length = strlen(original);
	trashed_length = strlen(trashed);
	if (original_length >= FM_OPS_PATH_MAX || trashed_length >= FM_OPS_PATH_MAX)
		return;

	/* A full list loses its oldest entry. */
	if (share_undo_count == SHARE_UNDO_MAX) {
		memmove(&share_undo[0], &share_undo[1], (SHARE_UNDO_MAX - 1U) * sizeof(share_undo[0]));
		share_undo_count--;
	}

	/* The newest entry, at the end. */
	entry = &share_undo[share_undo_count];
	memcpy(entry->original, original, original_length + 1U);
	memcpy(entry->trashed, trashed, trashed_length + 1U);
	share_undo_count++;
}

/*
 * Moves a trashed image back to where it was: a rename that takes nothing's
 * place, or a copy into a new file and the trash's file's removal across
 * file systems.  Returns 0, or an errno value with the image still in the
 * trash.
 */
static int
share_put_back(
	const struct share_trashed *entry,
	mode_t mode)
{
	int error;

	/* Within one file system a rename that refuses a taken place. */
	error = fm_ops_rename_new(entry->trashed, entry->original);
	if (error == 0)
		return 0;
	if (error != EXDEV)
		return error;

	/* Across file systems a copy into a new file, never over one that is there. */
	error = share_copy(entry->trashed, entry->original, mode);
	if (error != 0)
		return error;

	/* The image is back; the trash's file left behind loses nothing. */
	(void)unlink(entry->trashed);

	/* Succeeded: the image is where it was. */
	return 0;
}

/*
 * Copies a regular file to a new path with its permissions; returns 0 or an
 * errno value, having removed the file it made (never one that was there).
 */
static int
share_copy(
	const char *source,
	const char *target,
	mode_t mode)
{
	int in;
	int out;
	int regular;
	int synced;
	int closed;
	int error;

	/* Only a regular file is copied. */
	regular = S_ISREG(mode);
	if (regular == 0)
		return EXDEV;

	/* The file to read. */
	in = open(source, O_RDONLY);
	if (in < 0)
		return errno;

	/* The new file, which must not be there yet. */
	out = open(target, O_WRONLY | O_CREAT | O_EXCL, mode & 0777);
	if (out < 0) {
		error = errno;
		close(in);
		return error;
	}

	/* The bytes. */
	error = share_copy_bytes(in, out);

	/* On the disk before the source may be removed, so that a loss of power leaves no empty copy. */
	if (error == 0) {
		synced = fsync(out);
		if (synced != 0)
			error = errno;
	}

	/* Both files closed (a failed close of the copy loses its last bytes). */
	close(in);
	closed = close(out);
	if (closed != 0 && error == 0)
		error = errno;

	/* A copy that failed takes back the file it made; its source is as it was. */
	if (error != 0) {
		(void)unlink(target);
		return error;
	}

	/* Succeeded: the copy is whole. */
	return 0;
}

/* Copies every byte of one descriptor to another; returns 0 or an errno value. */
static int
share_copy_bytes(
	int in,
	int out)
{
	unsigned char *buffer;
	ssize_t got;
	ssize_t put;
	ssize_t done;
	int error;

	/* The buffer a step moves. */
	buffer = malloc(SHARE_COPY_CHUNK);
	if (buffer == NULL)
		return ENOMEM;

	/* Each chunk, written in full, until the end of the file. */
	error = 0;
	for (;;) {
		got = read(in, buffer, SHARE_COPY_CHUNK);
		if (got == 0)
			break;
		if (got < 0) {
			error = errno;
			break;
		}

		/* The chunk, perhaps in several writes. */
		done = 0;
		while (done < got) {
			put = write(out, buffer + done, (size_t)(got - done));
			if (put < 0) {
				error = errno;
				break;
			}

			/* The part written moves the chunk on. */
			done += put;
		}

		/* A write that failed ends the copy. */
		if (error != 0)
			break;
	}

	/* The buffer goes. */
	free(buffer);

	/* Reports a copy that failed. */
	if (error != 0)
		return error;

	/* Succeeded: every byte is copied. */
	return 0;
}

/* Reports the MIME type of a format the viewer reads. */
static const char *
share_type(
	const char *format)
{
	int match;

	/* An image not read at all is taken for a PNG picture. */
	if (format == NULL)
		return "image/png";

	/* A JPEG picture. */
	match = strcmp(format, "JPEG");
	if (match == 0)
		return "image/jpeg";

	/* A GIF picture. */
	match = strcmp(format, "GIF");
	if (match == 0)
		return "image/gif";

	/* A PNG picture, and anything else the viewer read as one. */
	return "image/png";
}

/* Reports the last part of a path. */
static const char *
share_base(
	const char *path)
{
	const char *slash;

	/* The part after the last slash, or the whole path. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return path;

	/* The name after the slash. */
	return slash + 1;
}
