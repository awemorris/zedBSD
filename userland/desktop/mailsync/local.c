/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mail kept on this computer (local.h).  Every path below the root is
 * walked one directory at a time without following symbolic links.  A message
 * is written under a temporary name, flushed, read back by another descriptor
 * and only then given its own name by a rename that replaces nothing, so that
 * stopping at any point leaves either the whole message or none of it.
 */

#include "userland/desktop/mailsync/local.h"

#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sha2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Bytes read and written at a time. */
#define LOCAL_CHUNK		65536U

/* Room for a temporary file's name: ".tmp-" and sixteen hex digits. */
#define LOCAL_TEMPORARY_ROOM	24

/* How old a temporary file left behind is before it is removed. */
#define LOCAL_STALE_SECONDS	86400

/* How many names are tried when the one made is already there. */
#define LOCAL_NAME_TRIES	8U

/* The points where a test stops the process or makes a step fail. */
#ifdef MB_LOCAL_TEST_HOOKS
extern int mb_local_test_point(const char *point);
#define LOCAL_POINT(point)	mb_local_test_point(point)
#else
#define LOCAL_POINT(point)	0
#endif

/* A list of folder names of one directory. */
struct local_names {
	char **items;
	size_t count;
	size_t room;
};

/* The walk of mb_local_folders. */
struct local_walk {
	int (*each)(void *context, const char *folder, unsigned depth);
	void *context;
	unsigned count;
	char path[MB_LOCAL_PATH_ROOM];
};

static int local_segment_allowed(const char *segment, size_t length);
static int local_path_check(const char *folder, unsigned *depth);
static int local_name_allowed(const char *name);
static const char *local_mark_words(unsigned flags);
static int local_name_read(const char *name, int64_t *date, unsigned *flags);
static int local_number(const char *text, unsigned count);
static int64_t local_seconds(int year, int month, int day, int hour, int minute, int second);
static int local_random_hex(char hex[17]);
static int local_open_folder(const char *folder, int *descriptor);
static int local_open_parent(const char *folder, int *descriptor, const char **leaf);
static int local_sync(int descriptor);
static int local_file_check(int directory, const char *name, struct stat *status);
static int local_rename_new(int from, const char *from_name, int to, const char *to_name);
static int local_rename_directory(int directory, const char *from, const char *to);
static int local_renamed_name(int directory, const char *name, unsigned flags, char renamed[MB_LOCAL_NAME_ROOM]);
static int local_temporary_make(int directory, char temporary[LOCAL_TEMPORARY_ROOM], int *descriptor);
static int local_temporary_name(const char *name);
static void local_sweep(int directory);
static int local_copy(int raw, int to, int64_t length, unsigned char digest[SHA256_DIGEST_LENGTH]);
static int local_write_all(int descriptor, const unsigned char *bytes, size_t length);
static int local_verify(int directory, const char *name, int64_t length, const unsigned char digest[SHA256_DIGEST_LENGTH]);
static int local_publish(int directory, const char *temporary, int64_t date, unsigned flags, char name[MB_LOCAL_NAME_ROOM]);
static int local_folders_walk(struct local_walk *walk, int directory, unsigned depth);
static int local_folders_read(int directory, struct local_names *names);
static void local_names_clear(struct local_names *names);
static int local_names_compare(const void *first, const void *second);

/*
 * Writes the path of the root, ~/Documents/Mail, making what of it is missing;
 * the trash in it is made only when the root itself was just made.
 */
int
mb_local_root(
	char *path,
	size_t room)
{
	const char *home;
	struct stat status;
	char documents[MB_LOCAL_PATH_ROOM];
	char trash[MB_LOCAL_PATH_ROOM];
	int written;
	int made;
	int descriptor;
	int error;

	/* The directory of the user. */
	if (path == NULL || room == 0U)
		return EINVAL;
	path[0] = '\0';
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return ENOENT;

	/* Documents, flushed into the home when made. */
	written = snprintf(documents, sizeof(documents), "%s/Documents", home);
	if (written < 0 || (size_t)written >= sizeof(documents))
		return ENAMETOOLONG;
	made = mkdir(documents, 0700);
	if (made < 0 && errno != EEXIST)
		return errno;
	if (made == 0) {
		descriptor = open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (descriptor < 0)
			return errno;
		error = local_sync(descriptor);
		(void)close(descriptor);
		if (error != 0)
			return error;
	}

	/* The root. */
	written = snprintf(path, room, "%s/Mail", documents);
	if (written < 0 || (size_t)written >= room)
		return ENAMETOOLONG;
	made = mkdir(path, 0700);
	if (made < 0 && errno != EEXIST)
		return errno;
	if (made != 0) {
		error = stat(path, &status);
		if (error != 0)
			return errno;
		if (!S_ISDIR(status.st_mode))
			return ENOTDIR;
		return 0;
	}

	/* A new root has a trash. */
	written = snprintf(trash, sizeof(trash), "%s/%s", path, MB_LOCAL_TRASH);
	if (written < 0 || (size_t)written >= sizeof(trash))
		return ENAMETOOLONG;
	made = mkdir(trash, 0700);
	if (made < 0 && errno != EEXIST)
		return errno;

	/* Both reach the disk. */
	descriptor = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	error = local_sync(descriptor);
	(void)close(descriptor);
	if (error != 0)
		return error;
	descriptor = open(documents, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	error = local_sync(descriptor);
	(void)close(descriptor);

	/* Succeeded: the root is made, unless the flush failed. */
	return error;
}

/*
 * Puts a message of length bytes, read from raw at its start, into a folder
 * under a new name; when 0 is returned it is on the disk under that name.
 */
int
mb_local_put(
	const char *folder,
	int raw,
	int64_t length,
	int64_t date,
	unsigned flags,
	char name[MB_LOCAL_NAME_ROOM])
{
	unsigned char digest[SHA256_DIGEST_LENGTH];
	char temporary[LOCAL_TEMPORARY_ROOM];
	int directory;
	int descriptor;
	int failed;
	int closed;
	int error;

	/* The request. */
	if (name == NULL)
		return EINVAL;
	name[0] = '\0';
	if (raw < 0 || length < 0 || (flags & ~(MB_LOCAL_UNREAD | MB_LOCAL_DRAFT)) != 0U)
		return EINVAL;
	if (length > MB_LOCAL_BYTES_MAX)
		return EFBIG;

	/* The folder, without what a put stopped long ago left in it. */
	error = local_open_folder(folder, &directory);
	if (error != 0)
		return error;
	local_sweep(directory);

	/* Written under a temporary name, flushed and closed. */
	error = local_temporary_make(directory, temporary, &descriptor);
	if (error != 0) {
		(void)close(directory);
		return error;
	}
	error = local_copy(raw, descriptor, length, digest);
	if (error == 0) {
		failed = LOCAL_POINT("sync");
		if (failed != 0)
			error = failed;
		else
			error = local_sync(descriptor);
	}
	failed = LOCAL_POINT("close");
	closed = close(descriptor);
	if (error == 0 && failed != 0)
		error = failed;
	if (error == 0 && closed != 0)
		error = errno;

	/* Read back, then given its name. */
	if (error == 0)
		error = local_verify(directory, temporary, length, digest);
	if (error == 0)
		error = local_publish(directory, temporary, date, flags, name);
	if (error != 0) {
		(void)unlinkat(directory, temporary, 0);
		(void)close(directory);
		return error;
	}

	/* The name reaches the disk; when that fails the file is left. */
	failed = LOCAL_POINT("dirsync");
	if (failed != 0)
		error = failed;
	else
		error = local_sync(directory);
	(void)close(directory);
	if (error != 0) {
		name[0] = '\0';
		return error;
	}

	/* Succeeded: the message is on the disk. */
	return 0;
}

/* Opens a message of a folder for reading. */
int
mb_local_open(
	const char *folder,
	const char *name,
	int *descriptor)
{
	struct stat status;
	int directory;
	int opened;
	int allowed;
	int error;

	/* The request. */
	if (descriptor == NULL)
		return EINVAL;
	*descriptor = -1;
	allowed = local_name_allowed(name);
	if (!allowed)
		return EINVAL;

	/* The message of the folder, never through a link. */
	error = local_open_folder(folder, &directory);
	if (error != 0)
		return error;
	opened = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	error = errno;
	(void)close(directory);
	if (opened < 0)
		return error;

	/* Only a plain file is a message. */
	error = fstat(opened, &status);
	if (error != 0 || !S_ISREG(status.st_mode)) {
		(void)close(opened);
		return EINVAL;
	}

	/* Succeeded: the caller closes it. */
	*descriptor = opened;
	return 0;
}

/*
 * Gives a message other marks by renaming its file; a file not named as a
 * message gets such a name, dated by its last change.
 */
int
mb_local_mark(
	const char *folder,
	const char *name,
	unsigned flags,
	char renamed[MB_LOCAL_NAME_ROOM])
{
	struct stat status;
	char made[MB_LOCAL_NAME_ROOM];
	int64_t date;
	unsigned old_flags;
	unsigned attempt;
	int directory;
	int formed;
	int allowed;
	int differs;
	int error;

	/* The request. */
	if (renamed == NULL)
		return EINVAL;
	renamed[0] = '\0';
	allowed = local_name_allowed(name);
	if (!allowed || (flags & ~(MB_LOCAL_UNREAD | MB_LOCAL_DRAFT)) != 0U)
		return EINVAL;

	/* The message. */
	error = local_open_folder(folder, &directory);
	if (error != 0)
		return error;
	error = local_file_check(directory, name, &status);
	if (error != 0) {
		(void)close(directory);
		return error;
	}

	/* Its name with the new marks: the date and the digits stay when it has them. */
	formed = local_name_read(name, &date, &old_flags);
	if (formed) {
		(void)snprintf(made, sizeof(made), "%.32s%s.eml", name, local_mark_words(flags));
		differs = strcmp(made, name);
		if (differs == 0) {
			(void)close(directory);
			(void)snprintf(renamed, MB_LOCAL_NAME_ROOM, "%s", name);
			return 0;
		}
	} else {
		error = mb_local_name((int64_t)status.st_mtime, flags, made);
		if (error != 0) {
			(void)close(directory);
			return error;
		}
		date = (int64_t)status.st_mtime;
	}

	/* Renamed over nothing; a name already there gets new digits. */
	error = EEXIST;
	for (attempt = 0U; attempt < LOCAL_NAME_TRIES && error == EEXIST; attempt++) {
		if (attempt != 0U) {
			error = mb_local_name(date, flags, made);
			if (error != 0)
				break;
		}
		error = local_rename_new(directory, name, directory, made);
	}
	if (error == 0)
		error = local_sync(directory);
	(void)close(directory);
	if (error != 0)
		return error;

	/* Succeeded: the message has its new name. */
	(void)snprintf(renamed, MB_LOCAL_NAME_ROOM, "%s", made);
	return 0;
}

/* Moves a message to another folder, under another name when its own is taken there. */
int
mb_local_move(
	const char *from,
	const char *name,
	const char *to,
	char renamed[MB_LOCAL_NAME_ROOM])
{
	struct stat status;
	struct stat source;
	struct stat target;
	char made[MB_LOCAL_NAME_ROOM];
	unsigned attempt;
	int from_directory;
	int to_directory;
	int allowed;
	int failed;
	int error;

	/* The request. */
	if (renamed == NULL)
		return EINVAL;
	renamed[0] = '\0';
	allowed = local_name_allowed(name);
	if (!allowed)
		return EINVAL;

	/* The message and the two folders. */
	error = local_open_folder(from, &from_directory);
	if (error != 0)
		return error;
	error = local_file_check(from_directory, name, &status);
	if (error != 0) {
		(void)close(from_directory);
		return error;
	}
	error = local_open_folder(to, &to_directory);
	if (error != 0) {
		(void)close(from_directory);
		return error;
	}

	/* A move to where it is changes nothing. */
	error = fstat(from_directory, &source);
	if (error == 0)
		error = fstat(to_directory, &target);
	if (error != 0) {
		error = errno;
		(void)close(to_directory);
		(void)close(from_directory);
		return error;
	}
	if (source.st_dev == target.st_dev && source.st_ino == target.st_ino) {
		(void)close(to_directory);
		(void)close(from_directory);
		(void)snprintf(renamed, MB_LOCAL_NAME_ROOM, "%s", name);
		return 0;
	}

	/* Renamed over nothing; a name already there gets new digits. */
	(void)snprintf(made, sizeof(made), "%s", name);
	error = EEXIST;
	for (attempt = 0U; attempt < LOCAL_NAME_TRIES && error == EEXIST; attempt++) {
		if (attempt != 0U) {
			error = local_renamed_name(from_directory, name, 0U, made);
			if (error != 0)
				break;
		}
		failed = LOCAL_POINT("move_rename");
		if (failed != 0)
			error = failed;
		else
			error = local_rename_new(from_directory, name, to_directory, made);
	}

	/* Where it went reaches the disk first, then where it left. */
	if (error == 0)
		error = local_sync(to_directory);
	if (error == 0)
		error = local_sync(from_directory);
	(void)close(to_directory);
	(void)close(from_directory);
	if (error != 0)
		return error;

	/* Succeeded: the message is in the other folder. */
	(void)snprintf(renamed, MB_LOCAL_NAME_ROOM, "%s", made);
	return 0;
}

/* Deletes a message: to the trash, or for good when it is in the trash. */
int
mb_local_remove(
	const char *folder,
	const char *name)
{
	struct stat status;
	char renamed[MB_LOCAL_NAME_ROOM];
	unsigned depth;
	int root;
	int made;
	int directory;
	int differs;
	int inside;
	int allowed;
	int error;

	/* The request. */
	allowed = local_name_allowed(name);
	if (!allowed)
		return EINVAL;
	error = local_path_check(folder, &depth);
	if (error != 0)
		return error;

	/* Whether the folder is the trash or below it. */
	inside = 0;
	differs = strncmp(folder, MB_LOCAL_TRASH, sizeof(MB_LOCAL_TRASH) - 1U);
	if (differs == 0 && (folder[sizeof(MB_LOCAL_TRASH) - 1U] == '\0' || folder[sizeof(MB_LOCAL_TRASH) - 1U] == '/'))
		inside = 1;

	/* In the trash: gone for good. */
	if (inside) {
		error = local_open_folder(folder, &directory);
		if (error != 0)
			return error;
		error = local_file_check(directory, name, &status);
		if (error == 0) {
			made = unlinkat(directory, name, 0);
			if (made != 0)
				error = errno;
		}
		if (error == 0)
			error = local_sync(directory);
		(void)close(directory);
		return error;
	}

	/* Elsewhere: the trash is made when the user removed it. */
	error = local_open_folder("", &root);
	if (error != 0)
		return error;
	made = mkdirat(root, MB_LOCAL_TRASH, 0700);
	if (made != 0 && errno != EEXIST) {
		error = errno;
		(void)close(root);
		return error;
	}
	if (made == 0)
		error = local_sync(root);
	(void)close(root);
	if (error != 0)
		return error;

	/* Moved there; when that fails it stays where it is. */
	error = mb_local_move(folder, name, MB_LOCAL_TRASH, renamed);
	return error;
}

/*
 * Gives each message of a folder, in no order; a value other than 0 from each
 * ends the listing and is returned.
 */
int
mb_local_list(
	const char *folder,
	int (*each)(void *context, const char *name, int64_t size, int64_t date, unsigned flags),
	void *context)
{
	struct stat status;
	const struct dirent *entry;
	DIR *stream;
	int64_t date;
	unsigned flags;
	int directory;
	int allowed;
	int formed;
	int failed;
	int error;

	/* The folder. */
	if (each == NULL)
		return EINVAL;
	error = local_open_folder(folder, &directory);
	if (error != 0)
		return error;
	stream = fdopendir(directory);
	if (stream == NULL) {
		error = errno;
		(void)close(directory);
		return error;
	}

	/* Each plain file named as a message of this computer may be. */
	error = 0;
	while (error == 0) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		allowed = local_name_allowed(entry->d_name);
		if (!allowed)
			continue;
		failed = fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW);
		if (failed != 0 || !S_ISREG(status.st_mode))
			continue;
		date = (int64_t)status.st_mtime;
		flags = 0U;
		formed = local_name_read(entry->d_name, &date, &flags);
		if (!formed) {
			date = (int64_t)status.st_mtime;
			flags = 0U;
		}
		error = each(context, entry->d_name, (int64_t)status.st_size, date, flags);
	}
	(void)closedir(stream);

	/* Succeeded when 0: every message was given. */
	return error;
}

/*
 * Makes a name of a new message's file: its date in UTC (now when 0), sixteen
 * random hex digits and its marks.
 */
int
mb_local_name(
	int64_t date,
	unsigned flags,
	char name[MB_LOCAL_NAME_ROOM])
{
	struct tm parts;
	struct tm *broken;
	char hex[17];
	time_t seconds;
	int error;

	/* The request. */
	if (name == NULL)
		return EINVAL;
	name[0] = '\0';
	if ((flags & ~(MB_LOCAL_UNREAD | MB_LOCAL_DRAFT)) != 0U)
		return EINVAL;

	/* The date; one the name cannot hold is taken as now. */
	seconds = (time_t)date;
	broken = NULL;
	if (date != 0)
		broken = gmtime_r(&seconds, &parts);
	if (broken == NULL || parts.tm_year + 1900 < 0 || parts.tm_year + 1900 > 9999) {
		seconds = time(NULL);
		broken = gmtime_r(&seconds, &parts);
		if (broken == NULL)
			return EOVERFLOW;
	}

	/* The digits, then the whole name. */
	error = local_random_hex(hex);
	if (error != 0)
		return error;
	(void)snprintf(name, MB_LOCAL_NAME_ROOM, "%04d%02d%02d-%02d%02d%02d-%s%s.eml",
		       parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
		       parts.tm_hour, parts.tm_min, parts.tm_sec, hex, local_mark_words(flags));

	/* Succeeded: the name is filled. */
	return 0;
}

/* Makes a folder inside another. */
int
mb_local_folder(
	const char *parent,
	const char *name)
{
	unsigned depth;
	size_t parent_length;
	size_t name_length;
	int directory;
	int allowed;
	int made;
	int error;

	/* The request: the new folder's path must be one allowed. */
	error = local_path_check(parent, &depth);
	if (error != 0)
		return error;
	if (name == NULL)
		return EINVAL;
	name_length = strlen(name);
	allowed = local_segment_allowed(name, name_length);
	parent_length = strlen(parent);
	if (!allowed || depth >= MB_LOCAL_DEPTH_MAX || parent_length + 1U + name_length >= MB_LOCAL_PATH_ROOM)
		return EINVAL;

	/* Made, and flushed into its parent. */
	error = local_open_folder(parent, &directory);
	if (error != 0)
		return error;
	made = mkdirat(directory, name, 0700);
	if (made != 0) {
		error = errno;
		(void)close(directory);
		return error;
	}
	error = local_sync(directory);
	(void)close(directory);

	/* Succeeded when 0: the folder is on the disk. */
	return error;
}

/* Gives a folder another name; the root and the trash keep theirs. */
int
mb_local_folder_rename(
	const char *folder,
	const char *name)
{
	struct stat status;
	const char *leaf;
	unsigned depth;
	size_t name_length;
	int directory;
	int allowed;
	int differs;
	int failed;
	int error;

	/* The request. */
	error = local_path_check(folder, &depth);
	if (error != 0)
		return error;
	differs = strcmp(folder, MB_LOCAL_TRASH);
	if (depth == 0U || differs == 0)
		return EPERM;
	if (name == NULL)
		return EINVAL;
	name_length = strlen(name);
	allowed = local_segment_allowed(name, name_length);
	if (!allowed || strlen(folder) + name_length >= MB_LOCAL_PATH_ROOM)
		return EINVAL;

	/* No other folder becomes the trash. */
	differs = strcmp(name, MB_LOCAL_TRASH);
	if (depth == 1U && differs == 0)
		return EPERM;

	/* The folder. */
	error = local_open_parent(folder, &directory, &leaf);
	if (error != 0)
		return error;
	failed = fstatat(directory, leaf, &status, AT_SYMLINK_NOFOLLOW);
	if (failed != 0) {
		error = errno;
		(void)close(directory);
		return error;
	}
	if (!S_ISDIR(status.st_mode)) {
		(void)close(directory);
		return ENOTDIR;
	}

	/* Renamed over nothing. */
	differs = strcmp(leaf, name);
	if (differs != 0) {
		error = local_rename_directory(directory, leaf, name);
		if (error == 0)
			error = local_sync(directory);
	}
	(void)close(directory);

	/* Succeeded when 0: the folder has its name. */
	return error;
}

/* Removes a folder that holds nothing but temporary files; the root and the trash stay. */
int
mb_local_folder_remove(
	const char *folder)
{
	const struct dirent *entry;
	const char *leaf;
	DIR *stream;
	unsigned depth;
	int directory;
	int inside;
	int differs;
	int temporary;
	int removed;
	int error;

	/* The request. */
	error = local_path_check(folder, &depth);
	if (error != 0)
		return error;
	differs = strcmp(folder, MB_LOCAL_TRASH);
	if (depth == 0U || differs == 0)
		return EPERM;

	/* What it holds; only temporary files left behind may go with it. */
	error = local_open_folder(folder, &inside);
	if (error != 0)
		return error;
	stream = fdopendir(inside);
	if (stream == NULL) {
		error = errno;
		(void)close(inside);
		return error;
	}
	while (error == 0) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		differs = strcmp(entry->d_name, ".");
		if (differs != 0)
			differs = strcmp(entry->d_name, "..");
		if (differs == 0)
			continue;
		temporary = local_temporary_name(entry->d_name);
		if (!temporary)
			error = ENOTEMPTY;
	}
	if (error == 0) {
		rewinddir(stream);
		for (;;) {
			entry = readdir(stream);
			if (entry == NULL)
				break;
			temporary = local_temporary_name(entry->d_name);
			if (temporary)
				(void)unlinkat(dirfd(stream), entry->d_name, 0);
		}
	}
	(void)closedir(stream);
	if (error != 0)
		return error;

	/* Removed from its parent. */
	error = local_open_parent(folder, &directory, &leaf);
	if (error != 0)
		return error;
	removed = unlinkat(directory, leaf, AT_REMOVEDIR);
	if (removed != 0)
		error = errno;
	if (error == EEXIST)
		error = ENOTEMPTY;
	if (error == 0)
		error = local_sync(directory);
	(void)close(directory);

	/* Succeeded when 0: the folder is gone. */
	return error;
}

/*
 * Gives each folder below the root by name, a folder before those in it and
 * the trash last, at most MB_LOCAL_FOLDERS_MAX of them; a value other than 0
 * from each ends it and is returned.
 */
int
mb_local_folders(
	int (*each)(void *context, const char *folder, unsigned depth),
	void *context)
{
	struct local_walk walk;
	int root;
	int error;

	/* The root. */
	if (each == NULL)
		return EINVAL;
	error = local_open_folder("", &root);
	if (error != 0)
		return error;

	/* Down from it. */
	walk.each = each;
	walk.context = context;
	walk.count = 0U;
	walk.path[0] = '\0';
	error = local_folders_walk(&walk, root, 1U);
	(void)close(root);

	/* Succeeded when 0: every folder was given. */
	return error;
}

/* Whether a segment of a folder's path is allowed. */
static int
local_segment_allowed(
	const char *segment,
	size_t length)
{
	size_t at;
	unsigned char byte;

	/* No empty one, no hidden one (nor "." or ".."), none too long. */
	if (length == 0U || length >= MB_LOCAL_NAME_ROOM || segment[0] == '.')
		return 0;

	/* No separator and no control character. */
	for (at = 0U; at < length; at++) {
		byte = (unsigned char)segment[at];
		if (byte < 0x20U || byte == 0x7fU || byte == '/')
			return 0;
	}
	return 1;
}

/* Checks a folder's path and tells how deep it is. */
static int
local_path_check(
	const char *folder,
	unsigned *depth)
{
	const char *segment;
	const char *slash;
	size_t length;
	int allowed;

	/* The root. */
	*depth = 0U;
	if (folder == NULL)
		return EINVAL;
	length = strlen(folder);
	if (length >= MB_LOCAL_PATH_ROOM)
		return EINVAL;
	if (length == 0U)
		return 0;

	/* Each segment, a leading or trailing '/' making an empty one. */
	segment = folder;
	for (;;) {
		slash = strchr(segment, '/');
		if (slash == NULL)
			length = strlen(segment);
		else
			length = (size_t)(slash - segment);
		allowed = local_segment_allowed(segment, length);
		if (!allowed)
			return EINVAL;
		(*depth)++;
		if (*depth > MB_LOCAL_DEPTH_MAX)
			return EINVAL;
		if (slash == NULL)
			break;
		segment = slash + 1;
	}

	/* Succeeded: the path is allowed. */
	return 0;
}

/* Whether a file's name may be a message's: allowed as a segment and ending in ".eml". */
static int
local_name_allowed(
	const char *name)
{
	size_t length;
	int allowed;
	int differs;

	if (name == NULL)
		return 0;
	length = strlen(name);
	allowed = local_segment_allowed(name, length);
	if (!allowed || length < 4U)
		return 0;
	differs = strcmp(name + length - 4U, ".eml");
	return differs == 0;
}

/* The part of a name that holds the marks. */
static const char *
local_mark_words(
	unsigned flags)
{
	if ((flags & (MB_LOCAL_UNREAD | MB_LOCAL_DRAFT)) == (MB_LOCAL_UNREAD | MB_LOCAL_DRAFT))
		return "-u-d";
	if ((flags & MB_LOCAL_UNREAD) != 0U)
		return "-u";
	if ((flags & MB_LOCAL_DRAFT) != 0U)
		return "-d";
	return "";
}

/* Reads the date and the marks from a name of this computer's form; 0 when it is not of it. */
static int
local_name_read(
	const char *name,
	int64_t *date,
	unsigned *flags)
{
	const char *at;
	int digit;
	int year;
	int month;
	int day;
	int hour;
	int minute;
	int second;
	unsigned index;
	unsigned marks;
	int differs;

	/* The date and the time, "YYYYMMDD-HHMMSS-". */
	for (index = 0U; index < 16U; index++) {
		digit = name[index] >= '0' && name[index] <= '9';
		if (index == 8U || index == 15U)
			digit = name[index] == '-';
		if (!digit)
			return 0;
	}
	year = local_number(name, 4U);
	month = local_number(name + 4, 2U);
	day = local_number(name + 6, 2U);
	hour = local_number(name + 9, 2U);
	minute = local_number(name + 11, 2U);
	second = local_number(name + 13, 2U);
	if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60)
		return 0;

	/* Sixteen hex digits. */
	for (index = 16U; index < 32U; index++) {
		if (!((name[index] >= '0' && name[index] <= '9') || (name[index] >= 'a' && name[index] <= 'f')))
			return 0;
	}

	/* The marks, in this order, and the end. */
	at = name + 32;
	marks = 0U;
	differs = strncmp(at, "-u", 2U);
	if (differs == 0) {
		marks |= MB_LOCAL_UNREAD;
		at += 2;
	}
	differs = strncmp(at, "-d", 2U);
	if (differs == 0) {
		marks |= MB_LOCAL_DRAFT;
		at += 2;
	}
	differs = strcmp(at, ".eml");
	if (differs != 0)
		return 0;

	*date = local_seconds(year, month, day, hour, minute, second);
	*flags = marks;
	return 1;
}

/* The number a run of decimal digits writes. */
static int
local_number(
	const char *text,
	unsigned count)
{
	unsigned index;
	int value;

	value = 0;
	for (index = 0U; index < count; index++)
		value = value * 10 + (text[index] - '0');
	return value;
}

/* The seconds since 1970 of a date and time in UTC. */
static int64_t
local_seconds(
	int year,
	int month,
	int day,
	int hour,
	int minute,
	int second)
{
	int64_t years;
	int64_t era;
	int64_t of_era;
	int64_t of_year;
	int64_t days;
	int march;

	/* Days from 1970-01-01, counting years from March. */
	years = year;
	march = month - 3;
	if (month <= 2) {
		years--;
		march = month + 9;
	}
	era = years / 400;
	if (years < 0 && years % 400 != 0)
		era--;
	of_era = years - era * 400;
	of_year = (153 * march + 2) / 5 + day - 1;
	days = era * 146097 + of_era * 365 + of_era / 4 - of_era / 100 + of_year - 719468;

	return days * 86400 + hour * 3600 + minute * 60 + second;
}

/* Makes sixteen random hex digits. */
static int
local_random_hex(
	char hex[17])
{
	unsigned char bytes[8];
	size_t done;
	ssize_t got;
	unsigned index;
	int failed;

	/* Eight random bytes, over signals and short reads. */
	done = 0U;
	while (done < sizeof(bytes)) {
		got = getrandom(bytes + done, sizeof(bytes) - done, 0U);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			return errno;
		if (got == 0)
			return EIO;
		done += (size_t)got;
	}

	/* A test may make them the same each time. */
	failed = LOCAL_POINT("random");
	if (failed != 0)
		memset(bytes, 0, sizeof(bytes));

	for (index = 0U; index < 8U; index++)
		(void)snprintf(hex + index * 2U, 3U, "%02x", bytes[index]);
	return 0;
}

/* Opens a folder, one segment at a time without following links. */
static int
local_open_folder(
	const char *folder,
	int *descriptor)
{
	char root[MB_LOCAL_PATH_ROOM];
	char path[MB_LOCAL_PATH_ROOM];
	char *segment;
	char *slash;
	unsigned depth;
	int current;
	int next;
	int error;

	/* The path. */
	*descriptor = -1;
	error = local_path_check(folder, &depth);
	if (error != 0)
		return error;
	error = mb_local_root(root, sizeof(root));
	if (error != 0)
		return error;

	/* The root itself may be reached through links of the user's. */
	current = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (current < 0)
		return errno;

	/* Down, segment by segment. */
	(void)snprintf(path, sizeof(path), "%s", folder);
	segment = path;
	while (depth != 0U) {
		slash = strchr(segment, '/');
		if (slash != NULL)
			*slash = '\0';
		next = openat(current, segment, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		error = errno;
		(void)close(current);
		if (next < 0)
			return error;
		current = next;
		depth--;
		if (slash != NULL)
			segment = slash + 1;
	}

	/* Succeeded: the caller closes it. */
	*descriptor = current;
	return 0;
}

/* Opens the folder a folder (not the root) is in, and points at its last segment. */
static int
local_open_parent(
	const char *folder,
	int *descriptor,
	const char **leaf)
{
	char parent[MB_LOCAL_PATH_ROOM];
	char *slash;
	int error;

	(void)snprintf(parent, sizeof(parent), "%s", folder);
	slash = strrchr(parent, '/');
	if (slash == NULL) {
		parent[0] = '\0';
		*leaf = folder;
	} else {
		*slash = '\0';
		*leaf = folder + (slash - parent) + 1;
	}
	error = local_open_folder(parent, descriptor);
	return error;
}

/* Flushes a file or a directory to the disk. */
static int
local_sync(
	int descriptor)
{
	int synced;

	synced = fsync(descriptor);
	if (synced != 0)
		return errno;
	return 0;
}

/* Checks that a name of a folder is a plain file, and tells its state. */
static int
local_file_check(
	int directory,
	const char *name,
	struct stat *status)
{
	int failed;

	failed = fstatat(directory, name, status, AT_SYMLINK_NOFOLLOW);
	if (failed != 0)
		return errno;
	if (!S_ISREG(status->st_mode))
		return EINVAL;
	return 0;
}

/*
 * Renames a file without replacing one: EEXIST when the name is taken.  Where
 * the file system has no such rename, a link and an unlink do it.
 */
static int
local_rename_new(
	int from,
	const char *from_name,
	int to,
	const char *to_name)
{
	int done;
	int error;

#ifdef RENAME_NOREPLACE
	done = renameat2(from, from_name, to, to_name, RENAME_NOREPLACE);
	if (done == 0)
		return 0;
	if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP)
		return errno;
#endif
	done = linkat(from, from_name, to, to_name, 0);
	if (done != 0)
		return errno;
	done = unlinkat(from, from_name, 0);
	if (done != 0) {
		error = errno;
		(void)unlinkat(to, to_name, 0);
		return error;
	}
	return 0;
}

/*
 * Renames a folder without replacing one.  Where the file system has no such
 * rename, an empty folder of the new name is made first and renamed over.
 */
static int
local_rename_directory(
	int directory,
	const char *from,
	const char *to)
{
	int done;
	int error;

#ifdef RENAME_NOREPLACE
	done = renameat2(directory, from, directory, to, RENAME_NOREPLACE);
	if (done == 0)
		return 0;
	if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP)
		return errno;
#endif
	done = mkdirat(directory, to, 0700);
	if (done != 0)
		return errno;
	done = renameat(directory, from, directory, to);
	if (done != 0) {
		error = errno;
		(void)unlinkat(directory, to, AT_REMOVEDIR);
		return error;
	}
	return 0;
}

/* Makes another name for a message's file: its date and marks kept, new digits. */
static int
local_renamed_name(
	int directory,
	const char *name,
	unsigned flags,
	char renamed[MB_LOCAL_NAME_ROOM])
{
	struct stat status;
	int64_t date;
	unsigned marks;
	int formed;
	int error;

	/* A name of another form is dated by the file and gets the marks given. */
	formed = local_name_read(name, &date, &marks);
	if (!formed) {
		error = local_file_check(directory, name, &status);
		if (error != 0)
			return error;
		date = (int64_t)status.st_mtime;
		marks = flags;
	}
	error = mb_local_name(date, marks, renamed);
	return error;
}

/* Makes a new temporary file in a folder. */
static int
local_temporary_make(
	int directory,
	char temporary[LOCAL_TEMPORARY_ROOM],
	int *descriptor)
{
	char hex[17];
	unsigned attempt;
	int failed;
	int error;

	error = EEXIST;
	for (attempt = 0U; attempt < LOCAL_NAME_TRIES && error == EEXIST; attempt++) {
		error = local_random_hex(hex);
		if (error != 0)
			return error;
		(void)snprintf(temporary, LOCAL_TEMPORARY_ROOM, ".tmp-%s", hex);
		failed = LOCAL_POINT("open");
		if (failed != 0)
			return failed;
		*descriptor = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (*descriptor < 0)
			error = errno;
	}
	return error;
}

/* Whether a name is that of a temporary file of this part. */
static int
local_temporary_name(
	const char *name)
{
	size_t length;
	unsigned index;
	int differs;

	length = strlen(name);
	if (length != 21U)
		return 0;
	differs = strncmp(name, ".tmp-", 5U);
	if (differs != 0)
		return 0;
	for (index = 5U; index < 21U; index++) {
		if (!((name[index] >= '0' && name[index] <= '9') || (name[index] >= 'a' && name[index] <= 'f')))
			return 0;
	}
	return 1;
}

/* Removes the temporary files of a folder left behind more than a day ago. */
static void
local_sweep(
	int directory)
{
	struct stat status;
	const struct dirent *entry;
	DIR *stream;
	time_t now;
	int own;
	int temporary;
	int failed;

	/* A descriptor of its own for the listing. */
	own = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (own < 0)
		return;
	stream = fdopendir(own);
	if (stream == NULL) {
		(void)close(own);
		return;
	}

	/* The stale ones. */
	now = time(NULL);
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		temporary = local_temporary_name(entry->d_name);
		if (!temporary)
			continue;
		failed = fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW);
		if (failed != 0 || !S_ISREG(status.st_mode))
			continue;
		if (now - status.st_mtime > LOCAL_STALE_SECONDS)
			(void)unlinkat(dirfd(stream), entry->d_name, 0);
	}
	(void)closedir(stream);
}

/* Copies a message of length bytes from the start of raw, digesting it. */
static int
local_copy(
	int raw,
	int to,
	int64_t length,
	unsigned char digest[SHA256_DIGEST_LENGTH])
{
	SHA2_CTX sha;
	unsigned char *buffer;
	int64_t done;
	ssize_t got;
	int failed;
	int error;

	buffer = malloc(LOCAL_CHUNK);
	if (buffer == NULL)
		return ENOMEM;
	SHA256Init(&sha);

	/* All of it, and nothing past the length told. */
	done = 0;
	error = 0;
	while (error == 0) {
		got = pread(raw, buffer, LOCAL_CHUNK, (off_t)done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			error = errno;
			break;
		}
		if (got == 0)
			break;
		if (done + got > length) {
			error = EIO;
			break;
		}
		SHA256Update(&sha, buffer, (size_t)got);
		failed = LOCAL_POINT("write");
		if (failed != 0)
			error = failed;
		else
			error = local_write_all(to, buffer, (size_t)got);
		done += got;
	}
	free(buffer);
	if (error != 0)
		return error;
	if (done != length)
		return EIO;
	SHA256Final(digest, &sha);
	return 0;
}

/* Writes all of the bytes. */
static int
local_write_all(
	int descriptor,
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t put;

	done = 0U;
	while (done < length) {
		put = write(descriptor, bytes + done, length - done);
		if (put < 0 && errno == EINTR)
			continue;
		if (put < 0)
			return errno;
		done += (size_t)put;
	}
	return 0;
}

/* Reads a temporary file back through another descriptor and compares it. */
static int
local_verify(
	int directory,
	const char *name,
	int64_t length,
	const unsigned char digest[SHA256_DIGEST_LENGTH])
{
	unsigned char read_back[SHA256_DIGEST_LENGTH];
	unsigned char *buffer;
	SHA2_CTX sha;
	int64_t done;
	ssize_t got;
	int descriptor;
	int failed;
	int differs;
	int error;

	failed = LOCAL_POINT("reopen");
	if (failed != 0)
		return failed;
	descriptor = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	buffer = malloc(LOCAL_CHUNK);
	if (buffer == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* The whole of it. */
	SHA256Init(&sha);
	done = 0;
	error = 0;
	for (;;) {
		failed = LOCAL_POINT("read");
		if (failed != 0) {
			error = failed;
			break;
		}
		got = read(descriptor, buffer, LOCAL_CHUNK);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			error = errno;
		if (got <= 0)
			break;
		SHA256Update(&sha, buffer, (size_t)got);
		done += got;
	}
	free(buffer);
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Its size and its digest. */
	SHA256Final(read_back, &sha);
	differs = memcmp(read_back, digest, SHA256_DIGEST_LENGTH);
	if (done != length || differs != 0)
		return EIO;
	return 0;
}

/* Gives a verified temporary file its message's name. */
static int
local_publish(
	int directory,
	const char *temporary,
	int64_t date,
	unsigned flags,
	char name[MB_LOCAL_NAME_ROOM])
{
	char made[MB_LOCAL_NAME_ROOM];
	unsigned attempt;
	int failed;
	int error;

	error = EEXIST;
	for (attempt = 0U; attempt < LOCAL_NAME_TRIES && error == EEXIST; attempt++) {
		error = mb_local_name(date, flags, made);
		if (error != 0)
			break;
		failed = LOCAL_POINT("rename");
		if (failed != 0)
			error = failed;
		else
			error = local_rename_new(directory, temporary, directory, made);
	}
	if (error == 0)
		(void)snprintf(name, MB_LOCAL_NAME_ROOM, "%s", made);
	return error;
}

/* Gives the folders of a directory and those below, depth first; the trash of the root last. */
static int
local_folders_walk(
	struct local_walk *walk,
	int directory,
	unsigned depth)
{
	struct local_names names;
	const char *separator;
	size_t base;
	size_t index;
	size_t order;
	size_t trash;
	int below;
	int written;
	int differs;
	int error;

	/* Its folders, by name. */
	error = local_folders_read(directory, &names);
	if (error != 0)
		return error;
	trash = names.count;
	for (index = 0U; index < names.count && depth == 1U; index++) {
		differs = strcmp(names.items[index], MB_LOCAL_TRASH);
		if (differs == 0)
			trash = index;
	}

	/* Each, then those in it. */
	base = strlen(walk->path);
	for (order = 0U; order <= names.count && error == 0; order++) {
		index = order;
		if (order == names.count)
			index = trash;
		if (index == names.count || (order != names.count && index == trash))
			continue;
		if (walk->count >= MB_LOCAL_FOLDERS_MAX)
			break;
		separator = "/";
		if (base == 0U)
			separator = "";
		written = snprintf(walk->path + base, sizeof(walk->path) - base, "%s%s", separator, names.items[index]);
		if (written < 0 || (size_t)written >= sizeof(walk->path) - base) {
			walk->path[base] = '\0';
			continue;
		}
		walk->count++;
		error = walk->each(walk->context, walk->path, depth);
		if (error == 0 && depth < MB_LOCAL_DEPTH_MAX) {
			below = openat(directory, names.items[index], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (below >= 0) {
				error = local_folders_walk(walk, below, depth + 1U);
				(void)close(below);
			}
		}
		walk->path[base] = '\0';
	}
	local_names_clear(&names);
	return error;
}

/* Reads the names of the folders of a directory, sorted. */
static int
local_folders_read(
	int directory,
	struct local_names *names)
{
	struct stat status;
	const struct dirent *entry;
	DIR *stream;
	char **grown;
	size_t room;
	size_t length;
	int own;
	int allowed;
	int failed;
	int error;

	memset(names, 0, sizeof(*names));
	own = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (own < 0)
		return errno;
	stream = fdopendir(own);
	if (stream == NULL) {
		error = errno;
		(void)close(own);
		return error;
	}

	/* Directories whose names are allowed; links are passed over. */
	error = 0;
	while (error == 0) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		length = strlen(entry->d_name);
		allowed = local_segment_allowed(entry->d_name, length);
		if (!allowed)
			continue;
		failed = fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW);
		if (failed != 0 || !S_ISDIR(status.st_mode))
			continue;
		if (names->count == names->room) {
			room = names->room * 2U + 16U;
			grown = realloc(names->items, room * sizeof(*grown));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			names->items = grown;
			names->room = room;
		}
		names->items[names->count] = strdup(entry->d_name);
		if (names->items[names->count] == NULL) {
			error = ENOMEM;
			break;
		}
		names->count++;
	}
	(void)closedir(stream);
	if (error != 0) {
		local_names_clear(names);
		return error;
	}

	if (names->count > 1U)
		qsort(names->items, names->count, sizeof(*names->items), local_names_compare);
	return 0;
}

/* Frees a list of names. */
static void
local_names_clear(
	struct local_names *names)
{
	size_t index;

	for (index = 0U; index < names->count; index++)
		free(names->items[index]);
	free(names->items);
	memset(names, 0, sizeof(*names));
}

/* Orders two names. */
static int
local_names_compare(
	const void *first,
	const void *second)
{
	const char *const *one;
	const char *const *other;

	one = first;
	other = second;
	return strcmp(*one, *other);
}
