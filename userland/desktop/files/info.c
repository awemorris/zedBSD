/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the information card (Get Info) shows of one file or
 * folder: its status as lstat sees it, the target of a link, its type,
 * extended attributes and the ways it can be opened, and, when asked
 * for, its SHA-256 checksum.
 *
 * The checksum of a large file takes a while, so it is computed a piece at
 * a time from the main loop (fm_info_checksum_step), within a budget of
 * time each round, as the file operations are.  What a folder holds is
 * added up the same way (fm_info_size_step): the folders still to read wait
 * in a list and one is open at a time, links are not followed, and other
 * file systems mounted inside are left out.
 */

#include "files.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sha2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

/* How much of the file one read of the checksum takes. */
#define INFO_CHUNK		(256U * 1024U)

/* The largest list of attribute names read. */
#define INFO_NAMES_MAX		4096

/* How many entries of a folder are added up between two looks at the clock. */
#define INFO_SIZE_ENTRIES	64U

/*
 * The checksum in progress: the hash's state and the buffer the file is
 * read through.  One is allocated when the checksum starts and freed when
 * it ends.
 */
struct info_hash {
	SHA2_CTX context;
	uint8_t buffer[INFO_CHUNK];
};

/* A folder still to be read, and the file system the walk started on. */
struct info_pending {
	char *path;
	dev_t device;
};

/*
 * The adding up in progress: the folders still to read (the last added is
 * read next) and the one that is open.  One is allocated with the first
 * folder and freed when the walk ends.
 */
struct info_walk {
	struct info_pending *pending;
	size_t count;
	size_t room;
	DIR *directory;
	char *path;
	dev_t device;
	unsigned entries;
};

static void info_attributes(struct fm_info *info);
static int info_size_push(struct info_walk *walk, const char *folder, const char *name, dev_t device);
static void info_size_open(struct fm_info *info, struct info_walk *walk);
static void info_size_close(struct info_walk *walk);
static int info_size_entry(struct fm_info *info, struct info_walk *walk, const char *name);
static void info_size_unreadable(struct fm_info *info, int error);
static void info_size_end(struct fm_info *info, unsigned state);
static void info_checksum_end(struct fm_info *info, int error);
static char info_type_letter(mode_t mode);

/*
 * Gathers what the card shows of a path, forgetting what it showed before.
 *
 * Returns 0, or the errno value of a path whose status cannot be read (the
 * card then says so).
 */
int
fm_info_gather(
	struct fm_info *info,
	const char *path)
{
	int error;

	/* Sniffs content for ordinary local files by default. */
	error = fm_info_gather_path(info, path, 1);
	if (error != 0)
		return error;

	/* Succeeded: info populated. */
	return 0;
}

/*
 * Gathers what the card shows of a path, sniffing file bytes only when sniff
 * is nonzero.
 */
int
fm_info_gather_path(
	struct fm_info *info,
	const char *path,
	int sniff)
{
	struct stat status;
	struct stat followed;
	const char *name;
	ssize_t length;
	mode_t mode;
	int is_link;
	int error;

	/* Nothing of the file before. */
	fm_info_release(info);
	if (fm_path_copy(info->path, sizeof(info->path), path) != 0) {
		info->error = ENAMETOOLONG;
		info->mime = fm_mime_guess(path, 0);
		return info->error;
	}
	info->child_count = -1;

	/* The status of the path itself (a link as a link). */
	error = lstat(path, &status);
	if (error != 0) {
		info->error = errno;
		info->mime = fm_mime_guess(path, 0);
		return info->error;
	}

	/* What the status says. */
	info->mode = status.st_mode;
	info->uid = status.st_uid;
	info->gid = status.st_gid;
	info->size = (uint64_t)status.st_size;
	info->links = (long)status.st_nlink;
	info->modified = status.st_mtime;
	info->changed = status.st_ctime;
	info->accessed = status.st_atime;

	/* A link's target, and what the link leads to, which decides its kind. */
	mode = status.st_mode;
	is_link = S_ISLNK(status.st_mode);
	if (is_link != 0) {
		length = readlink(path, info->target, sizeof(info->target) - 1U);
		if (length >= 0)
			info->target[length] = '\0';
		error = stat(path, &followed);
		if (error == 0)
			mode = followed.st_mode;
	}

	/* A folder counts its items; a file's type comes from its name and, when that says little, its first bytes. */
	name = strrchr(path, '/');
	if (name == NULL)
		name = path;
	else
		name++;
	info->folder = S_ISDIR(mode);
	info->mime = fm_mime_guess(name, mode);
	if (info->folder != 0) {
		info->child_count = fm_dir_count(path, 1);
	} else if (sniff != 0) {
		info->mime = fm_mime_sniff(path, info->mime);
	}

	/* Its extended attributes. */
	info_attributes(info);

	/* The ways a file can be opened (a folder opens in the window). */
	if (info->folder == 0)
		info->opener_count = fm_apps_for(path, info->mime, mode, info->openers, FM_OPENERS);

	/* The log line the tests wait for. */
	fm_log("INFO path=%s mode=%04o uid=%lu attributes=%d openers=%d", path, (unsigned)(info->mode & 07777), (unsigned long)info->uid, info->attribute_count, info->opener_count);

	/* Succeeded: the card can show the file. */
	return 0;
}

/*
 * Starts computing the file's checksum.
 *
 * Returns 0, EISDIR for something that is not a regular file, ENOMEM, or
 * the errno value of a file that cannot be opened.
 */
int
fm_info_checksum_start(
	struct fm_info *info)
{
	struct info_hash *hash;
	int descriptor;
	int regular;

	/* Only a regular file has one; one already started goes on. */
	if (info->checksum_state == FM_CHECKSUM_RUNNING)
		return 0;
	regular = S_ISREG(info->mode);
	if (regular == 0)
		return EISDIR;

	/* The hash's state and buffer. */
	hash = malloc(sizeof(*hash));
	if (hash == NULL)
		return ENOMEM;

	/* The file. */
	descriptor = open(info->path, O_RDONLY);
	if (descriptor < 0) {
		free(hash);
		info_checksum_end(info, errno);
		return info->checksum_error;
	}

	/* The computation starts from the file's first byte. */
	SHA256Init(&hash->context);
	info->checksum_context = hash;
	info->checksum_descriptor = descriptor;
	info->checksum_done = 0;
	info->checksum_state = FM_CHECKSUM_RUNNING;
	fm_log("CHECKSUM start path=%s", info->path);

	/* Succeeded: the main loop moves it on. */
	return 0;
}

/*
 * Moves the checksum on for about a budget of milliseconds.
 *
 * Returns nonzero when it moved (the card shows its progress or its end).
 */
int
fm_info_checksum_step(
	struct fm_info *info,
	uint64_t budget_ms)
{
	struct info_hash *hash;
	uint8_t digest[SHA256_DIGEST_LENGTH];
	uint64_t deadline;
	uint64_t now;
	ssize_t count;
	int index;

	/* Nothing runs. */
	if (info->checksum_state != FM_CHECKSUM_RUNNING)
		return 0;

	/* Pieces of the file into the hash, until the budget is spent or the file ends. */
	hash = info->checksum_context;
	deadline = fm_ops_clock() + budget_ms;
	for (;;) {
		count = read(info->checksum_descriptor, hash->buffer, sizeof(hash->buffer));
		if (count < 0) {
			info_checksum_end(info, errno);
			return 1;
		}

		/* The end of the file ends the computation. */
		if (count == 0)
			break;

		/* The piece counts. */
		SHA256Update(&hash->context, hash->buffer, (size_t)count);
		info->checksum_done += (uint64_t)count;

		/* The budget spent, the rest waits for the next round. */
		now = fm_ops_clock();
		if (now >= deadline)
			return 1;
	}

	/* The digest, written in hexadecimal. */
	SHA256Final(digest, &hash->context);
	for (index = 0; index < SHA256_DIGEST_LENGTH; index++)
		snprintf(info->checksum + 2 * index, sizeof(info->checksum) - (size_t)(2 * index), "%02x", digest[index]);

	/* The computation is done. */
	info_checksum_end(info, 0);
	fm_log("CHECKSUM done path=%s sha256=%s", info->path, info->checksum);

	/* Succeeded: the card shows the checksum. */
	return 1;
}

/*
 * Adds a folder to the ones whose files are added up, starting the walk
 * when none runs yet.
 *
 * Returns 0, or the errno value when path is not a folder (nothing changes)
 * or the walk cannot be kept (the size is then said to be unknown).
 */
int
fm_info_size_add(
	struct fm_info *info,
	const char *path)
{
	struct info_walk *walk;
	struct stat status;
	int error;
	int folder;

	/* A walk that already failed stays failed. */
	if (info->size_state == FM_SIZE_FAILED)
		return ENOMEM;

	/* Only a folder itself is walked, never what a link leads to. */
	error = lstat(path, &status);
	if (error != 0)
		return errno;
	folder = S_ISDIR(status.st_mode);
	if (folder == 0)
		return EINVAL;

	/* The first folder makes the walk. */
	if (info->size_state != FM_SIZE_RUNNING) {
		walk = calloc(1, sizeof(*walk));
		if (walk == NULL) {
			info->size_state = FM_SIZE_FAILED;
			return ENOMEM;
		}

		/* It runs from here on. */
		info->size_context = walk;
		info->size_state = FM_SIZE_RUNNING;
	}

	/* The folder waits to be read. */
	walk = info->size_context;
	error = info_size_push(walk, path, NULL, status.st_dev);
	if (error != 0) {
		info_size_end(info, FM_SIZE_FAILED);
		return error;
	}

	/* Succeeded: the steps add it up. */
	return 0;
}

/*
 * Adds up more of the folders, for about budget_ms milliseconds.
 *
 * Returns nonzero when the walk ran (the totals or its state may have
 * changed), 0 when there is none.
 */
int
fm_info_size_step(
	struct fm_info *info,
	uint64_t budget_ms)
{
	struct info_walk *walk;
	struct dirent *entry;
	uint64_t deadline;
	uint64_t now;
	int dot;
	int dot_dot;
	int error;
	int look;

	/* Nothing runs. */
	if (info->size_state != FM_SIZE_RUNNING)
		return 0;

	/* Entries of the open folder, then the next folder, until the budget is spent. */
	walk = info->size_context;
	deadline = fm_ops_clock() + budget_ms;
	for (;;) {
		look = 0;
		if (walk->directory == NULL) {
			/* No folder waits: every one was added up. */
			if (walk->count == 0U) {
				info_size_end(info, FM_SIZE_DONE);
				return 1;
			}

			/* The next one is opened (or passed over). */
			info_size_open(info, walk);
			look = walk->directory == NULL;
		} else {
			errno = 0;
			entry = readdir(walk->directory);
			if (entry == NULL) {
				/* The folder is read, or could not be read to its end. */
				info_size_unreadable(info, errno);
				info_size_close(walk);
				look = 1;
			} else {
				dot = strcmp(entry->d_name, ".");
				dot_dot = strcmp(entry->d_name, "..");
				if (dot == 0 || dot_dot == 0)
					continue;

				/* A file is added; a folder waits its turn. */
				error = info_size_entry(info, walk, entry->d_name);
				if (error != 0) {
					info_size_end(info, FM_SIZE_FAILED);
					return 1;
				}

				/* Now and then the clock is looked at. */
				walk->entries++;
				look = walk->entries % INFO_SIZE_ENTRIES == 0U;
			}
		}

		/* The budget spent, the rest waits for the next round. */
		if (look == 0)
			continue;
		now = fm_ops_clock();
		if (now >= deadline)
			break;
	}

	/* Succeeded: the walk goes on in the next round. */
	return 1;
}

/*
 * Forgets the file shown, stopping a checksum or an adding up in progress.
 */
void
fm_info_release(
	struct fm_info *info)
{
	/* A checksum in progress stops, its file closed and its state freed. */
	if (info->checksum_state == FM_CHECKSUM_RUNNING)
		info_checksum_end(info, ECANCELED);

	/* So does an adding up: its open folder and its list are freed. */
	if (info->size_state == FM_SIZE_RUNNING)
		info_size_end(info, FM_SIZE_NONE);

	/* Nothing is shown now. */
	memset(info, 0, sizeof(*info));
	info->checksum_descriptor = -1;
}

/*
 * Writes a mode as ls writes it, with its octal value: "-rwxr-xr-x (755)";
 * the set-user-ID, set-group-ID and sticky bits show as s, s and t.
 */
void
fm_mode_text(
	mode_t mode,
	char *text,
	size_t size)
{
	char letters[11];

	/* The kind of file. */
	letters[0] = info_type_letter(mode);

	/* The owner's read, write and execute (s with set-user-ID). */
	letters[1] = '-';
	letters[2] = '-';
	letters[3] = '-';
	if ((mode & S_IRUSR) != 0)
		letters[1] = 'r';
	if ((mode & S_IWUSR) != 0)
		letters[2] = 'w';
	if ((mode & S_IXUSR) != 0)
		letters[3] = 'x';
	if ((mode & S_ISUID) != 0) {
		letters[3] = 'S';
		if ((mode & S_IXUSR) != 0)
			letters[3] = 's';
	}

	/* The group's (s with set-group-ID). */
	letters[4] = '-';
	letters[5] = '-';
	letters[6] = '-';
	if ((mode & S_IRGRP) != 0)
		letters[4] = 'r';
	if ((mode & S_IWGRP) != 0)
		letters[5] = 'w';
	if ((mode & S_IXGRP) != 0)
		letters[6] = 'x';
	if ((mode & S_ISGID) != 0) {
		letters[6] = 'S';
		if ((mode & S_IXGRP) != 0)
			letters[6] = 's';
	}

	/* Everyone else's (t with the sticky bit). */
	letters[7] = '-';
	letters[8] = '-';
	letters[9] = '-';
	if ((mode & S_IROTH) != 0)
		letters[7] = 'r';
	if ((mode & S_IWOTH) != 0)
		letters[8] = 'w';
	if ((mode & S_IXOTH) != 0)
		letters[9] = 'x';
	if ((mode & S_ISVTX) != 0) {
		letters[9] = 'T';
		if ((mode & S_IXOTH) != 0)
			letters[9] = 't';
	}

	/* The letters and the octal value. */
	letters[10] = '\0';
	snprintf(text, size, "%s (%o)", letters, (unsigned)(mode & 07777));
}

/*
 * Puts a folder on the list of those to read: folder itself, or name inside
 * it.  Returns 0 or ENOMEM.
 */
static int
info_size_push(
	struct info_walk *walk,
	const char *folder,
	const char *name,
	dev_t device)
{
	struct info_pending *pending;
	const char *separator;
	char *path;
	size_t length;
	size_t folder_length;
	size_t room;

	/* A separator only between a folder that does not end with one and a name. */
	folder_length = strlen(folder);
	separator = "/";
	if (name == NULL || folder_length == 0U || folder[folder_length - 1U] == '/')
		separator = "";
	if (name == NULL)
		name = "";

	/* The path, as long as it needs to be. */
	length = folder_length + strlen(separator) + strlen(name) + 1U;
	path = malloc(length);
	if (path == NULL)
		return ENOMEM;
	snprintf(path, length, "%s%s%s", folder, separator, name);

	/* The list grows by halves as needed. */
	if (walk->count == walk->room) {
		room = walk->room + walk->room / 2U + 16U;
		pending = realloc(walk->pending, room * sizeof(*pending));
		if (pending == NULL) {
			free(path);
			return ENOMEM;
		}

		/* The larger list. */
		walk->pending = pending;
		walk->room = room;
	}

	/* The folder waits last, so it is read next. */
	walk->pending[walk->count].path = path;
	walk->pending[walk->count].device = device;
	walk->count++;

	/* Succeeded: it is on the list. */
	return 0;
}

/*
 * Takes the last folder off the list and opens it.  A folder on another
 * file system, or one that is gone or became a link, is passed over; one
 * that cannot be read is noted.
 */
static void
info_size_open(
	struct fm_info *info,
	struct info_walk *walk)
{
	struct info_pending pending;
	struct stat status;
	DIR *directory;
	int descriptor;
	int error;

	/* The next folder. */
	walk->count--;
	pending = walk->pending[walk->count];

	/* Opened as the folder itself, never through a link put in its place. */
	descriptor = open(pending.path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0) {
		info_size_unreadable(info, errno);
		free(pending.path);
		return;
	}

	/* Another file system mounted inside is not counted. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		info_size_unreadable(info, errno);
		(void)close(descriptor);
		free(pending.path);
		return;
	}

	/* Left out, silently. */
	if (status.st_dev != pending.device) {
		(void)close(descriptor);
		free(pending.path);
		return;
	}

	/* Its entries are read one at a time. */
	directory = fdopendir(descriptor);
	if (directory == NULL) {
		info_size_unreadable(info, errno);
		(void)close(descriptor);
		free(pending.path);
		return;
	}

	/* This folder is the open one now. */
	walk->directory = directory;
	walk->path = pending.path;
	walk->device = pending.device;
}

/* Closes the open folder, when one is. */
static void
info_size_close(
	struct info_walk *walk)
{
	/* None is open. */
	if (walk->directory == NULL)
		return;

	/* The folder and its path go. */
	(void)closedir(walk->directory);
	walk->directory = NULL;
	free(walk->path);
	walk->path = NULL;
}

/*
 * Adds one entry of the open folder: a file's bytes to the total, a folder
 * to the list; anything else (a link among them) counts for nothing.
 * Returns 0 or ENOMEM.
 */
static int
info_size_entry(
	struct fm_info *info,
	struct info_walk *walk,
	const char *name)
{
	struct stat status;
	int descriptor;
	int error;
	int folder;
	int regular;

	/* The entry as it is, a link as a link. */
	descriptor = dirfd(walk->directory);
	error = fstatat(descriptor, name, &status, AT_SYMLINK_NOFOLLOW);
	if (error != 0) {
		info_size_unreadable(info, errno);
		return 0;
	}

	/* A folder waits its turn, on the file system the walk started on. */
	folder = S_ISDIR(status.st_mode);
	if (folder != 0) {
		error = info_size_push(walk, walk->path, name, walk->device);
		if (error != 0)
			return error;
		return 0;
	}

	/* A file's bytes, once for each of its names. */
	regular = S_ISREG(status.st_mode);
	if (regular != 0) {
		info->size_total += (uint64_t)status.st_size;
		info->size_files++;
	}

	/* Succeeded: the entry is counted. */
	return 0;
}

/*
 * Notes a folder or entry that could not be read; one that went away
 * meanwhile is passed over silently.
 */
static void
info_size_unreadable(
	struct fm_info *info,
	int error)
{
	/* Nothing went wrong, or it is no longer there. */
	if (error == 0 || error == ENOENT || error == ENOTDIR || error == ELOOP)
		return;

	/* The total says that something was left out. */
	info->size_unread = 1;
}

/*
 * Ends the walk: its open folder and list are freed, and state says how it
 * ended (FM_SIZE_NONE when the card closed).
 */
static void
info_size_end(
	struct fm_info *info,
	unsigned state)
{
	struct info_walk *walk;
	size_t index;

	/* The open folder and every one still waiting. */
	walk = info->size_context;
	info_size_close(walk);
	for (index = 0U; index < walk->count; index++)
		free(walk->pending[index].path);
	free(walk->pending);
	free(walk);
	info->size_context = NULL;
	info->size_state = state;

	/* The log line the tests wait for. */
	if (state == FM_SIZE_DONE)
		fm_log("INFO size path=%s files=%llu bytes=%llu unread=%d", info->path, (unsigned long long)info->size_files, (unsigned long long)info->size_total, info->size_unread);
}

/* Reads the names of the file's extended attributes (the names only). */
static void
info_attributes(
	struct fm_info *info)
{
	char *names;
	char *name;
	ssize_t length;

	/* Room for the names. */
	names = malloc(INFO_NAMES_MAX);
	if (names == NULL)
		return;

	/* The names, one after another, each ending in a NUL; a file system without them has none. */
	length = llistxattr(info->path, names, INFO_NAMES_MAX);
	if (length <= 0) {
		free(names);
		return;
	}

	/* Each name, as many as the card lists. */
	name = names;
	while (name < names + length) {
		if (info->attribute_count == FM_INFO_ATTRIBUTES) {
			info->attributes_more = 1;
			break;
		}

		/* The name. */
		snprintf(info->attributes[info->attribute_count].name, sizeof(info->attributes[0].name), "%s", name);
		info->attribute_count++;

		/* The next name. */
		name += strlen(name) + 1U;
	}

	/* The names are copied. */
	free(names);
}

/* Ends the checksum: its file closed, its state freed, and its outcome kept (0 for done). */
static void
info_checksum_end(
	struct fm_info *info,
	int error)
{
	/* The file and the hash. */
	if (info->checksum_descriptor >= 0)
		close(info->checksum_descriptor);
	info->checksum_descriptor = -1;
	free(info->checksum_context);
	info->checksum_context = NULL;

	/* Done, or failed with a reason. */
	info->checksum_error = error;
	info->checksum_state = FM_CHECKSUM_DONE;
	if (error != 0)
		info->checksum_state = FM_CHECKSUM_FAILED;
}

/* Returns the letter ls gives a kind of file. */
static char
info_type_letter(
	mode_t mode)
{
	/* Each kind's letter; anything else is a regular file. */
	switch (mode & S_IFMT) {
	case S_IFDIR:
		return 'd';
	case S_IFLNK:
		return 'l';
	case S_IFCHR:
		return 'c';
	case S_IFBLK:
		return 'b';
	case S_IFIFO:
		return 'p';
	case S_IFSOCK:
		return 's';
	default:
		break;
	}

	/* A regular file. */
	return '-';
}
