/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pictures of the user's own that the Wallpaper page keeps
 * (see wallpaper-own.h).
 *
 * A chosen picture is copied into keiland/wallpapers of the user's data
 * folder.  The original is only read.  The copy is written under a name of
 * its own and then given its name with link(2), which never replaces a file
 * that is there: a picture of the same name and the same bytes is used as it
 * is, one of other bytes is kept beside the first with a number.  Only a PNG
 * or a JPEG, told by its first bytes, is kept.
 */

#include "wallpaper-own.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The most bytes a picture kept may have, and the bytes copied or compared at a time. */
#define OWN_BYTES_MAX		(64L * 1024L * 1024L)
#define OWN_BLOCK		16384U

/* The most bytes of a kept name before its number and ending, and the last number tried. */
#define OWN_STEM_MAX		60U
#define OWN_NUMBER_MAX		99

/* The longest path built here. */
#define OWN_PATH_MAX		1024U

/* The first bytes read to tell a PNG and a JPEG apart. */
#define OWN_MAGIC_SIZE		8U

static int own_open(const char *from, int *source, off_t *length, const char **ending);
static const char *own_base(const char *path);
static int own_inside(const char *from, const char *folder);
static void own_stem(const char *from, char *stem, size_t size);
static int own_make_folder(const char *folder);
static int own_same(const char *path, int source, off_t length);
static int own_copy(int source, const char *folder, char *temporary, size_t size);
static int own_write_all(int descriptor, const unsigned char *bytes, size_t length);
static int own_name(const char *temporary, const char *path);

/*
 * Gives the folder the kept pictures are in: keiland/wallpapers under
 * $XDG_DATA_HOME when it is an absolute path, else under
 * $HOME/.local/share.  It does not make it.  Returns 0, ENOENT without a
 * home, or ENAMETOOLONG.
 */
int
se_wallpaper_own_folder(
	char *path,
	size_t size)
{
	const char *data;
	const char *home;
	int written;

	/* $XDG_DATA_HOME/keiland/wallpapers. */
	data = getenv("XDG_DATA_HOME");
	if (data != NULL && data[0] == '/') {
		written = snprintf(path, size, "%s/keiland/wallpapers", data);
		if (written < 0 || (size_t)written >= size)
			return ENAMETOOLONG;
		return 0;
	}

	/* $HOME/.local/share/keiland/wallpapers. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return ENOENT;
	written = snprintf(path, size, "%s/.local/share/keiland/wallpapers", home);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the folder. */
	return 0;
}

/*
 * Keeps a chosen picture in the user's wallpaper folder and gives the path
 * to set in kept (a picture already in the folder is given as it is).
 *
 * Returns 0; EINVAL for a file that is not a PNG or a JPEG of 1 byte to
 * 64 MB or cannot be read; ENAMETOOLONG for a path that does not fit kept;
 * EEXIST when every numbered name is taken; else the errno value of writing
 * the folder.  Nothing is left behind on a failure, and the picture given is
 * never changed.
 */
int
se_wallpaper_own_keep(
	const char *from,
	char *kept,
	size_t size)
{
	char folder[OWN_PATH_MAX];
	char path[OWN_PATH_MAX];
	char temporary[OWN_PATH_MAX];
	char stem[OWN_STEM_MAX + 1U];
	struct stat status;
	const char *ending;
	off_t length;
	int source;
	int number;
	int written;
	int inside;
	int same;
	int found;
	int error;

	/* The folder's name. */
	error = se_wallpaper_own_folder(folder, sizeof(folder));
	if (error != 0)
		return error;

	/* The picture, open and known to be one. */
	error = own_open(from, &source, &length, &ending);
	if (error != 0)
		return error;

	/* One already in the folder is used where it is. */
	inside = own_inside(from, folder);
	if (inside != 0) {
		(void)close(source);
		written = snprintf(kept, size, "%s/%s", folder, own_base(from));
		if (written < 0 || (size_t)written >= size)
			return ENAMETOOLONG;
		return 0;
	}

	/* The folder, made when it is not there. */
	error = own_make_folder(folder);
	if (error != 0) {
		(void)close(source);
		return error;
	}

	/* Each name in turn until the picture is there under one. */
	own_stem(from, stem, sizeof(stem));
	temporary[0] = '\0';
	error = EEXIST;
	for (number = 1; number <= OWN_NUMBER_MAX; number++) {
		/* The first name has no number. */
		if (number == 1)
			written = snprintf(path, sizeof(path), "%s/%s%s", folder, stem, ending);
		else
			written = snprintf(path, sizeof(path), "%s/%s-%d%s", folder, stem, number, ending);
		if (written < 0 || (size_t)written >= sizeof(path) || (size_t)written >= size) {
			error = ENAMETOOLONG;
			break;
		}

		/* A name that is taken serves when it holds the same bytes. */
		found = stat(path, &status);
		if (found == 0) {
			same = own_same(path, source, length);
			if (same == 0)
				continue;
			error = 0;
			break;
		}

		/* Only a free name is written to. */
		if (errno != ENOENT) {
			error = errno;
			break;
		}

		/* The copy is written once, then given the name. */
		if (temporary[0] == '\0') {
			error = own_copy(source, folder, temporary, sizeof(temporary));
			if (error != 0)
				break;
		}

		/* A name taken meanwhile moves on to the next. */
		error = own_name(temporary, path);
		if (error == 0)
			temporary[0] = '\0';
		if (error != EEXIST)
			break;
	}

	/* The copy that got no name goes. */
	if (temporary[0] != '\0')
		(void)unlink(temporary);
	(void)close(source);
	if (error != 0)
		return error;

	/* Succeeded: the path to set. */
	(void)snprintf(kept, size, "%s", path);
	return 0;
}

/* Opens a picture to keep: a regular PNG or JPEG of 1 byte to 64 MB.  Returns 0, or EINVAL. */
static int
own_open(
	const char *from,
	int *source,
	off_t *length,
	const char **ending)
{
	static const unsigned char png[OWN_MAGIC_SIZE] = { 0x89U, 'P', 'N', 'G', '\r', '\n', 0x1aU, '\n' };
	unsigned char magic[OWN_MAGIC_SIZE];
	struct stat status;
	ssize_t got;
	int descriptor;
	int differs;
	int result;

	/* A FIFO or another device does not hold the open. */
	descriptor = open(from, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return EINVAL;

	/* A regular file of a size a picture has. */
	result = fstat(descriptor, &status);
	if (result != 0 || !S_ISREG(status.st_mode) || status.st_size <= 0 || status.st_size > (off_t)OWN_BYTES_MAX) {
		(void)close(descriptor);
		return EINVAL;
	}

	/* Its first bytes tell what it is. */
	memset(magic, 0, sizeof(magic));
	got = pread(descriptor, magic, sizeof(magic), (off_t)0);
	*ending = NULL;
	if (got >= 3 && magic[0] == 0xffU && magic[1] == 0xd8U && magic[2] == 0xffU)
		*ending = ".jpg";
	if (got == (ssize_t)sizeof(magic)) {
		differs = memcmp(magic, png, sizeof(png));
		if (differs == 0)
			*ending = ".png";
	}

	/* Another file is not kept. */
	if (*ending == NULL) {
		(void)close(descriptor);
		return EINVAL;
	}

	/* Succeeded: the open picture and its size. */
	*source = descriptor;
	*length = status.st_size;
	return 0;
}

/* Gives the part of a path after its last slash. */
static const char *
own_base(
	const char *path)
{
	const char *slash;

	/* A path without a slash is its own name. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return path;

	/* Succeeded: the name. */
	return slash + 1;
}

/* Tells whether a file's folder is the kept pictures' folder (1), by the folders' device and inode. */
static int
own_inside(
	const char *from,
	const char *folder)
{
	char parent[OWN_PATH_MAX];
	struct stat ours;
	struct stat theirs;
	const char *base;
	size_t length;
	int status;

	/* The folder the file is in. */
	base = own_base(from);
	length = (size_t)(base - from);
	if (length == 0U || length >= sizeof(parent))
		return 0;
	memcpy(parent, from, length);
	parent[length] = '\0';

	/* The same directory, however it is named. */
	status = stat(folder, &ours);
	if (status != 0)
		return 0;
	status = stat(parent, &theirs);
	if (status != 0)
		return 0;
	if (ours.st_dev != theirs.st_dev || ours.st_ino != theirs.st_ino)
		return 0;

	/* It is. */
	return 1;
}

/*
 * Gives the name a picture is kept by, without its ending: the file's name
 * without a picture's ending, at most OWN_STEM_MAX bytes cut at a UTF-8
 * character's edge, a control character made into '_', and "picture" for a
 * hidden or empty name.
 */
static void
own_stem(
	const char *from,
	char *stem,
	size_t size)
{
	static const char *const endings[] = { ".png", ".jpg", ".jpeg" };
	const char *base;
	const char *dot;
	size_t length;
	size_t index;
	int differs;

	/* A hidden name would be hidden in the folder too. */
	base = own_base(from);
	if (base[0] == '.' || base[0] == '\0') {
		(void)snprintf(stem, size, "%s", "picture");
		return;
	}

	/* A picture's ending goes; the kept one is by what the file is. */
	length = strlen(base);
	dot = strrchr(base, '.');
	for (index = 0; dot != NULL && index < sizeof(endings) / sizeof(endings[0]); index++) {
		differs = strcasecmp(dot, endings[index]);
		if (differs == 0) {
			length = (size_t)(dot - base);
			break;
		}
	}

	/* A long name is cut before a character, never inside one. */
	if (length > size - 1U) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)base[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* The bytes, control characters replaced. */
	for (index = 0; index < length; index++) {
		stem[index] = base[index];
		if ((unsigned char)base[index] < 0x20U || base[index] == 0x7f)
			stem[index] = '_';
	}
	stem[length] = '\0';
	if (length == 0U)
		(void)snprintf(stem, size, "%s", "picture");
}

/* Makes a folder and the folders above it that are not there, readable by the user alone.  Returns 0 or an errno value. */
static int
own_make_folder(
	const char *folder)
{
	char path[OWN_PATH_MAX];
	struct stat status;
	char *slash;
	int result;

	/* Each part of the path in turn. */
	(void)snprintf(path, sizeof(path), "%s", folder);
	slash = path;
	for (;;) {
		slash = strchr(slash + 1, '/');
		if (slash != NULL)
			*slash = '\0';

		/* A part that is there already stays. */
		result = mkdir(path, 0700);
		if (result != 0 && errno != EEXIST)
			return errno;
		if (slash == NULL)
			break;
		*slash = '/';
	}

	/* The whole must be a folder. */
	result = stat(folder, &status);
	if (result != 0)
		return errno;
	if (!S_ISDIR(status.st_mode))
		return ENOTDIR;

	/* Succeeded: the folder is there. */
	return 0;
}

/* Tells whether a file holds the bytes of the open picture (1); one that cannot be read does not (0). */
static int
own_same(
	const char *path,
	int source,
	off_t length)
{
	unsigned char one[OWN_BLOCK];
	unsigned char other[OWN_BLOCK];
	struct stat status;
	ssize_t got;
	ssize_t wanted;
	off_t offset;
	int descriptor;
	int result;
	int same;

	/* A regular file of the same size. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return 0;
	result = fstat(descriptor, &status);
	if (result != 0 || !S_ISREG(status.st_mode) || status.st_size != length) {
		(void)close(descriptor);
		return 0;
	}

	/* Both, side by side. */
	same = 1;
	offset = 0;
	while (offset < length) {
		got = pread(source, one, sizeof(one), offset);
		if (got <= 0) {
			same = 0;
			break;
		}
		wanted = pread(descriptor, other, (size_t)got, offset);
		if (wanted != got || memcmp(one, other, (size_t)got) != 0) {
			same = 0;
			break;
		}
		offset += got;
	}
	(void)close(descriptor);

	/* Whether every byte was the same. */
	return same;
}

/*
 * Copies the open picture into a new file of a name of its own in the
 * folder, on the disk when it returns.  Returns 0 with the file's path in
 * temporary, or an errno value (EINVAL for a picture that cannot be read
 * or grew too long), with no file left.
 */
static int
own_copy(
	int source,
	const char *folder,
	char *temporary,
	size_t size)
{
	unsigned char block[OWN_BLOCK];
	ssize_t got;
	off_t offset;
	int descriptor;
	int written;
	int result;
	int error;

	/* A file no other program has; mkstemp makes it the user's alone. */
	written = snprintf(temporary, size, "%s/.keep-XXXXXX", folder);
	if (written < 0 || (size_t)written >= size) {
		temporary[0] = '\0';
		return ENAMETOOLONG;
	}
	descriptor = mkstemp(temporary);
	if (descriptor < 0) {
		error = errno;
		temporary[0] = '\0';
		return error;
	}

	/* The bytes, to the end of the picture. */
	error = 0;
	offset = 0;
	while (error == 0) {
		got = pread(source, block, sizeof(block), offset);
		if (got == 0)
			break;
		if (got < 0 || offset + got > (off_t)OWN_BYTES_MAX) {
			error = EINVAL;
			break;
		}
		error = own_write_all(descriptor, block, (size_t)got);
		offset += got;
	}

	/* On the disk before it takes its name. */
	if (error == 0) {
		result = fsync(descriptor);
		if (result != 0)
			error = errno;
	}
	if (error == 0) {
		result = fchmod(descriptor, 0600);
		if (result != 0)
			error = errno;
	}
	result = close(descriptor);
	if (error == 0 && result != 0)
		error = errno;

	/* A copy that failed goes. */
	if (error != 0) {
		(void)unlink(temporary);
		temporary[0] = '\0';
		return error;
	}

	/* Succeeded: the copy is whole. */
	return 0;
}

/* Writes all of the bytes.  Returns 0 or an errno value. */
static int
own_write_all(
	int descriptor,
	const unsigned char *bytes,
	size_t length)
{
	ssize_t put;
	size_t done;

	/* Until every byte is out. */
	done = 0U;
	while (done < length) {
		put = write(descriptor, bytes + done, length - done);
		if (put < 0 && errno == EINTR)
			continue;
		if (put < 0)
			return errno;
		done += (size_t)put;
	}

	/* Succeeded: all written. */
	return 0;
}

/*
 * Gives a copy its name without replacing a file that is there.  Returns 0,
 * EEXIST when the name is taken, or an errno value; on a failure the copy
 * keeps its own name.
 */
static int
own_name(
	const char *temporary,
	const char *path)
{
	int descriptor;
	int result;
	int error;

	/* link(2) refuses a name that is taken. */
	result = link(temporary, path);
	if (result == 0) {
		(void)unlink(temporary);
		return 0;
	}
	error = errno;
	if (error != EPERM && error != ENOTSUP && error != EOPNOTSUPP)
		return error;

	/* A file system without links: the name is taken empty, then the copy moves onto it. */
	descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;
	(void)close(descriptor);
	result = rename(temporary, path);
	if (result != 0) {
		error = errno;
		(void)unlink(path);
		return error;
	}

	/* Succeeded: the copy has its name. */
	return 0;
}
