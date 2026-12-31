/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The unsent changes on the disk (edit.h).  A change is the file
 * "<number>" of 16 hexadecimal digits, its bytes, the record
 * "<number>.edit", and the hashes "<number>.hash" (edit-hash.c), which go
 * before the record.  The record is a text of one field a line that ends in
 * "end", with the checksum of every byte above it on the line before the end.  A record is
 * written as "<number>.edit.new", flushed and renamed over the old one, and
 * the directory is flushed, so that the record on the disk is whole and is the
 * old one or the new one.
 *
 * The record is durable before the bytes move into the directory, and says
 * SENT, durably, before the bytes are touched again.  Whatever the daemon
 * stops in the middle of, a later run finds the bytes, or a record that says
 * the server has them, or nothing that a program had written.  A record that
 * cannot be understood, and bytes with no record, are kept and counted.
 */

#include "userland/desktop/remotefiles/edit.h"
#include "userland/desktop/remotefiles/cache-internal.h"

#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The longest record: the escaped path and the other lines. */
#define EDITS_RECORD_MOST	(3U * RF_PATH_MOST + 1024U)

/* The digits of a change's number in the name of its files. */
#define EDITS_DIGITS		16U

/* Which of the files of one number a directory holds. */
#define EDITS_BYTES		0x1U
#define EDITS_RECORD		0x2U
#define EDITS_NEW		0x4U
#define EDITS_MARKS		0x8U

/*
 * One rf_edit the library has given out.  It lives until rf_edits_end or
 * rf_edits_close; the edit is its first member, so that the caller's pointer
 * is the entry's.
 */
struct edits_entry {
	struct rf_edit edit;
	char boot[33];			/* of the record an earlier run left */
	struct edits_entry *previous;
	struct edits_entry *following;
};

/* One directory of changes; lock guards next, entries, left and the links of the entries. */
struct rf_edits {
	pthread_mutex_t lock;
	char *directory;
	char boot[33];
	struct rf_cache *cache;
	uint64_t next;			/* the number of the next change */
	unsigned broken;		/* set while the directory is read, then fixed */
	struct edits_entry *entries;	/* every live one */
	struct rf_edit *left;		/* of an earlier run, the oldest first */
};

/* One name of the changes' own found in the directory. */
struct edits_name {
	uint64_t number;
	unsigned kind;			/* EDITS_* */
};

/* The words of a record for the values of enum rf_edit_phase, in their order. */
static const char *const edits_phases[] = { "open", "closed", "sent" };

static int edits_sync_parent(const char *path);
static int edits_scan(struct rf_edits *edits);
static int edits_list(struct rf_edits *edits, struct edits_name **names, size_t *count);
static int edits_name_parse(const char *name, struct edits_name *found);
static int edits_name_compare(const void *a, const void *b);
static int edits_settle(struct rf_edits *edits, uint64_t number, unsigned kinds, struct rf_edit ***tail);
static int edits_read(struct rf_edits *edits, uint64_t number, struct edits_entry **entry);
static int edits_parse(const char *text, size_t length, uint64_t number, struct edits_entry *entry);
static uint64_t edits_sum(const char *text, size_t length);
static int edits_write(struct rf_edits *edits, const struct rf_edit *edit);
static void edits_discard(struct rf_edits *edits, uint64_t number);
static void edits_unlink_marks(struct rf_edits *edits, uint64_t number);
static int edits_number(struct rf_edits *edits, uint64_t *number);
static int edits_entry_new(struct rf_edits *edits, const char *path, const struct rf_version *seen, struct edits_entry **entry);
static void edits_entry_free(struct edits_entry *entry);
static void edits_add(struct rf_edits *edits, struct edits_entry *entry);
static void edits_forget(struct rf_edits *edits, struct edits_entry *entry);

/*
 * Opens the directory of the changes, finishes what only had to be put away,
 * and keeps what an earlier run left for rf_edits_left.
 */
int
rf_edits_open(
	const struct rf_edits_options *options,
	struct rf_edits **edits)
{
	struct rf_edits *made;
	struct stat status;
	size_t length;
	size_t index;
	int digit;
	int made_directory;
	int looked;
	int error;

	/* The boot mark is 32 hexadecimal digits, which a record holds as they are. */
	length = strlen(options->boot);
	if (length != 32U)
		return EINVAL;
	for (index = 0; index < length; index++) {
		digit = rf_cache_hex(options->boot[index]);
		if (digit < 0)
			return EINVAL;
	}

	/* The paths of the files must fit. */
	length = strlen(options->directory);
	if (length + RF_CACHE_FILE_TAIL >= RF_CACHE_FILE_MOST)
		return ENAMETOOLONG;

	/* Allocates the edits. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps the directory's name. */
	made->directory = strdup(options->directory);
	if (made->directory == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Fills the fields. */
	memcpy(made->boot, options->boot, sizeof(made->boot));
	made->cache = options->cache;
	made->next = 1;

	/* Makes the lock of the lists and numbers. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made->directory);
		free(made);
		return error;
	}

	/* Makes the directory, which may be there from an earlier run. */
	error = 0;
	made_directory = mkdir(made->directory, 0700);
	if (made_directory != 0 && errno != EEXIST)
		error = errno;

	/* What has the name must be a directory. */
	if (error == 0) {
		looked = stat(made->directory, &status);
		if (looked != 0) {
			error = errno;
		} else if (!S_ISDIR(status.st_mode)) {
			error = ENOTDIR;
		}
	}

	/* A directory made now is made durable in its parent: the changes in it must not go with it. */
	if (error == 0 && made_directory == 0)
		error = edits_sync_parent(made->directory);

	/* Reads what an earlier run left. */
	if (error == 0)
		error = edits_scan(made);
	if (error != 0) {
		rf_edits_close(made);
		return error;
	}

	/* Succeeded: the changes are ready. */
	*edits = made;
	return 0;
}

/*
 * Frees every rf_edit the library gave out.  The files stay for the next run.
 */
void
rf_edits_close(
	struct rf_edits *edits)
{
	struct edits_entry *entry;
	struct edits_entry *following;

	/* Frees every live entry. */
	for (entry = edits->entries; entry != NULL; entry = following) {
		following = entry->following;
		edits_entry_free(entry);
	}

	/* Frees the edits themselves. */
	(void)pthread_mutex_destroy(&edits->lock);
	free(edits->directory);
	free(edits);
}

/*
 * Reports the directory the files of the changes are in, for the hashes that
 * are kept beside them.
 */
const char *
rf_edits_directory(
	const struct rf_edits *edits)
{
	/* Succeeded: the name the edits keep. */
	return edits->directory;
}

/*
 * Tells the changes an earlier run left, the oldest first.
 */
struct rf_edit *
rf_edits_left(
	struct rf_edits *edits)
{
	struct rf_edit *left;

	/* Reads the head under the lock, which rf_edits_end changes it with. */
	(void)pthread_mutex_lock(&edits->lock);

	left = edits->left;

	(void)pthread_mutex_unlock(&edits->lock);

	/* Succeeded: the list, which may be empty. */
	return left;
}

/*
 * Tells how many changes on the disk cannot be understood.
 */
unsigned
rf_edits_broken(
	const struct rf_edits *edits)
{
	/* Set once, while the directory was read. */
	return edits->broken;
}

/*
 * Makes a copy in use into a change: the record is made durable, then the
 * bytes move out of the cache into the directory of the changes.
 */
int
rf_edits_take(
	struct rf_edits *edits,
	struct rf_copy *copy,
	struct rf_edit **edit)
{
	struct edits_entry *made;
	char bytes[RF_CACHE_FILE_MOST];
	int error;

	/* Only a copy of the cache with every unit there can stand for the file. */
	if (copy->number == 0 || copy->units.present != copy->units.count)
		return EINVAL;

	/* The change of the server's file in the version the copy is of. */
	error = edits_entry_new(edits, copy->path, &copy->version, &made);
	if (error != 0)
		return error;

	/* A number no file has, and the record of a change that programs may still make. */
	error = edits_number(edits, &made->edit.number);
	if (error != 0) {
		edits_entry_free(made);
		return error;
	}
	made->edit.phase = RF_EDIT_OPEN;
	made->edit.modified = copy->version.modified;
	made->edit.changed = copy->version.changed;

	/* The record first, so that the bytes never lie in the directory without one. */
	error = edits_write(edits, &made->edit);
	if (error != 0) {
		edits_discard(edits, made->edit.number);
		edits_entry_free(made);
		return error;
	}

	/* Moves the bytes; while they have not moved, the record goes again. */
	rf_cache_file(edits->directory, made->edit.number, "", bytes);
	error = rf_cache_lend(edits->cache, copy, bytes);
	if (error != 0) {
		edits_discard(edits, made->edit.number);
		edits_entry_free(made);
		return error;
	}

	/* Makes the move durable; bytes that moved stay with their record when this fails, for the next run. */
	error = rf_cache_sync(edits->directory);
	if (error == 0)
		error = rf_cache_flush(edits->cache);
	if (error != 0) {
		edits_entry_free(made);
		return error;
	}

	/* Succeeded: the change is on the disk. */
	edits_add(edits, made);
	*edit = &made->edit;
	return 0;
}

/*
 * Makes a change that begins as an empty file, in place of the server's file
 * of the version seen.
 */
int
rf_edits_make(
	struct rf_edits *edits,
	const char *path,
	const struct rf_version *seen,
	struct rf_edit **edit,
	int *descriptor)
{
	struct edits_entry *made;
	struct timespec now;
	char bytes[RF_CACHE_FILE_MOST];
	int opened;
	int unlinked;
	int error;

	/* The change of the server's file. */
	error = edits_entry_new(edits, path, seen, &made);
	if (error != 0)
		return error;

	/* A number no file has. */
	error = edits_number(edits, &made->edit.number);
	if (error != 0) {
		edits_entry_free(made);
		return error;
	}

	/* A truncation is a change at this time. */
	(void)clock_gettime(CLOCK_REALTIME, &now);
	made->edit.phase = RF_EDIT_OPEN;
	made->edit.truncated = 1;
	made->edit.modified = now;
	made->edit.changed = now;

	/* The record first. */
	error = edits_write(edits, &made->edit);
	if (error != 0) {
		edits_discard(edits, made->edit.number);
		edits_entry_free(made);
		return error;
	}

	/* Then the empty file, under a name that nothing has. */
	rf_cache_file(edits->directory, made->edit.number, "", bytes);
	opened = open(bytes, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (opened < 0) {
		error = errno;
		edits_discard(edits, made->edit.number);
		edits_entry_free(made);
		return error;
	}

	/* Makes the name durable; a change nothing was written to yet goes when this fails. */
	error = rf_cache_sync(edits->directory);
	if (error != 0) {
		(void)close(opened);
		unlinked = unlink(bytes);
		if (unlinked == 0)
			edits_discard(edits, made->edit.number);
		edits_entry_free(made);
		return error;
	}

	/* Succeeded: the change is on the disk, and the caller has its descriptor. */
	edits_add(edits, made);
	*edit = &made->edit;
	*descriptor = opened;
	return 0;
}

/*
 * Opens the bytes of a change again.
 */
int
rf_edits_descriptor(
	struct rf_edits *edits,
	const struct rf_edit *edit,
	int *descriptor)
{
	char bytes[RF_CACHE_FILE_MOST];
	int opened;

	/* Opens the file of the bytes for reading and writing. */
	rf_cache_file(edits->directory, edit->number, "", bytes);
	opened = open(bytes, O_RDWR | O_CLOEXEC);
	if (opened < 0)
		return errno;

	/* Succeeded: the descriptor is the caller's. */
	*descriptor = opened;
	return 0;
}

/*
 * Waits until the bytes of a change are on the disk.  The system tells a
 * failure to write them back once to each open description, so the caller
 * passes one that has been open since the change began.
 */
int
rf_edits_sync(
	int descriptor)
{
	int flushed;

	/* Flushes the file of the bytes; its name was made durable when the change was made. */
	flushed = fsync(descriptor);
	if (flushed != 0)
		return errno;

	/* Succeeded: the bytes are on the disk. */
	return 0;
}

/*
 * Writes the record of a change as it now is, durably.
 */
int
rf_edits_save(
	struct rf_edits *edits,
	const struct rf_edit *edit)
{
	int error;

	/* Replaces the record. */
	error = edits_write(edits, edit);
	if (error != 0)
		return error;

	/* Succeeded: the record on the disk says what the edit does. */
	return 0;
}

/*
 * Ends a change the server has, or that nobody wants: the record says so,
 * durably, the bytes go back to the cache or away, and the record goes.
 */
int
rf_edits_end(
	struct rf_edits *edits,
	struct rf_edit *edit,
	const struct rf_version *version)
{
	struct edits_entry *entry;
	enum rf_edit_phase before;
	char bytes[RF_CACHE_FILE_MOST];
	char record[RF_CACHE_FILE_MOST];
	int gone;
	int unlinked;
	int error;

	/* Nothing is done to the bytes before the record says durably that they are no longer needed. */
	before = edit->phase;
	edit->phase = RF_EDIT_SENT;
	error = edits_write(edits, edit);
	if (error != 0) {
		edit->phase = before;
		return error;
	}

	/* The bytes become a copy of the version the server has. */
	rf_cache_file(edits->directory, edit->number, "", bytes);
	gone = 0;
	if (version != NULL) {
		error = rf_cache_put(edits->cache, bytes, edit->path, version);
		if (error == 0)
			gone = 1;
	}

	/* What cannot be a copy, or nobody wants, is deleted. */
	if (gone == 0) {
		unlinked = unlink(bytes);
		if (unlinked == 0 || errno == ENOENT)
			gone = 1;
	}

	/* A record whose bytes are still there is kept, and the next run tries again; the hashes go first. */
	if (gone != 0) {
		edits_unlink_marks(edits, edit->number);
		rf_cache_file(edits->directory, edit->number, ".edit", record);
		(void)unlink(record);
	}

	/* A SENT record that comes back after a power failure is only put away, so a failed flush loses nothing. */
	(void)rf_cache_sync(edits->directory);

	/* The edit is gone. */
	entry = (struct edits_entry *)edit;
	edits_forget(edits, entry);
	edits_entry_free(entry);

	/* Succeeded: the change is finished. */
	return 0;
}

/* Flushes the directory that holds path, so that a new name in it is durable. */
static int
edits_sync_parent(
	const char *path)
{
	char parent[RF_CACHE_FILE_MOST];
	const char *slash;
	size_t length;
	int error;

	/* The part up to the last slash, and the current directory for a bare name. */
	slash = strrchr(path, '/');
	if (slash == NULL) {
		memcpy(parent, ".", 2U);
	} else {
		length = (size_t)(slash - path) + 1U;
		memcpy(parent, path, length);
		parent[length] = '\0';
	}

	/* Flushes it. */
	error = rf_cache_sync(parent);
	if (error != 0)
		return error;

	/* Succeeded: the name is on the disk. */
	return 0;
}

/* Reads the directory: deletes records half written, ends what is over, counts what cannot be understood. */
static int
edits_scan(
	struct rf_edits *edits)
{
	struct edits_name *names;
	struct rf_edit **tail;
	char fresh[RF_CACHE_FILE_MOST];
	size_t count;
	size_t index;
	size_t after;
	uint64_t number;
	uint64_t highest;
	unsigned kinds;
	int error;

	/* Collects the names first, as files are deleted below. */
	names = NULL;
	count = 0;
	error = edits_list(edits, &names, &count);
	if (error != 0)
		return error;

	/* The names of one number lie together, the lowest number first. */
	if (count != 0)
		qsort(names, count, sizeof(*names), edits_name_compare);

	/* Settles each number in turn. */
	highest = 0;
	tail = &edits->left;
	for (index = 0; index < count; index = after) {
		number = names[index].number;
		kinds = 0;
		for (after = index; after < count && names[after].number == number; after++)
			kinds |= names[after].kind;
		highest = number;

		/* A record that was being written is of no use: the old one, or none, stands. */
		if ((kinds & EDITS_NEW) != 0) {
			rf_cache_file(edits->directory, number, ".edit.new", fresh);
			(void)unlink(fresh);
		}
		/* Hashes of no bytes and no record are of nothing. */
		if ((kinds & (EDITS_BYTES | EDITS_RECORD)) == 0) {
			if ((kinds & EDITS_MARKS) != 0)
				edits_unlink_marks(edits, number);
			continue;
		}
		error = edits_settle(edits, number, kinds, &tail);
		if (error != 0)
			break;
	}
	free(names);
	if (error != 0)
		return error;

	/* The numbers go on after every one that is there, the broken ones too. */
	edits->next = highest + 1U;

	/* What was deleted here is deleted again by a later run if this is lost. */
	(void)rf_cache_sync(edits->directory);

	/* Succeeded: the list holds what is left. */
	return 0;
}

/* Collects the files of the changes' own names; others are left alone. */
static int
edits_list(
	struct rf_edits *edits,
	struct edits_name **names,
	size_t *count)
{
	DIR *directory;
	struct dirent *item;
	struct edits_name *list;
	struct edits_name *grown;
	struct edits_name one;
	size_t length;
	size_t room;
	int ours;
	int error;

	/* Opens the directory. */
	directory = opendir(edits->directory);
	if (directory == NULL)
		return errno;

	/* Adds each name of a change. */
	list = NULL;
	length = 0;
	room = 0;
	error = 0;
	for (;;) {
		errno = 0;
		item = readdir(directory);
		if (item == NULL) {
			error = errno;
			break;
		}
		ours = edits_name_parse(item->d_name, &one);
		if (ours == 0)
			continue;

		/* Grows the array when it is full. */
		if (length == room) {
			room = room * 2U + 64U;
			grown = realloc(list, room * sizeof(*list));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			list = grown;
		}
		list[length] = one;
		length++;
	}
	(void)closedir(directory);
	if (error != 0) {
		free(list);
		return error;
	}

	/* Succeeded: the caller frees the array. */
	*names = list;
	*count = length;
	return 0;
}

/* Tells whether a name is one of a change's files, and which. */
static int
edits_name_parse(
	const char *name,
	struct edits_name *found)
{
	uint64_t number;
	unsigned index;
	int digit;
	int compared;

	/* The number is 16 hexadecimal digits, in the form rf_cache_file writes them. */
	number = 0;
	for (index = 0; index < EDITS_DIGITS; index++) {
		digit = rf_cache_hex(name[index]);
		if (digit < 0 || (name[index] >= 'A' && name[index] <= 'F'))
			return 0;
		number = (number << 4) | (uint64_t)digit;
	}
	found->number = number;

	/* The bytes. */
	if (name[EDITS_DIGITS] == '\0') {
		found->kind = EDITS_BYTES;
		return 1;
	}

	/* The record. */
	compared = strcmp(name + EDITS_DIGITS, ".edit");
	if (compared == 0) {
		found->kind = EDITS_RECORD;
		return 1;
	}

	/* The hashes. */
	compared = strcmp(name + EDITS_DIGITS, ".hash");
	if (compared == 0) {
		found->kind = EDITS_MARKS;
		return 1;
	}

	/* A record that was being written. */
	compared = strcmp(name + EDITS_DIGITS, ".edit.new");
	if (compared == 0) {
		found->kind = EDITS_NEW;
		return 1;
	}

	/* Reports another name, which is not the changes'. */
	return 0;
}

/* Orders names for qsort by their numbers. */
static int
edits_name_compare(
	const void *a,
	const void *b)
{
	const struct edits_name *left;
	const struct edits_name *right;

	/* The elements are the names themselves. */
	left = a;
	right = b;

	/* The number decides. */
	if (left->number < right->number)
		return -1;
	if (left->number > right->number)
		return 1;

	/* Succeeded: names of one change. */
	return 0;
}

/* Does what the record of one number asks, or keeps it for rf_edits_left at *tail, or counts it broken. */
static int
edits_settle(
	struct rf_edits *edits,
	uint64_t number,
	unsigned kinds,
	struct rf_edit ***tail)
{
	struct edits_entry *entry;
	struct stat status;
	char bytes[RF_CACHE_FILE_MOST];
	int compared;
	int looked;
	int unlinked;
	int error;

	/* Bytes with no record are of nothing that can be told. */
	if ((kinds & EDITS_RECORD) == 0) {
		edits->broken++;
		return 0;
	}

	/* What has the name of the bytes must be a plain file. */
	rf_cache_file(edits->directory, number, "", bytes);
	if ((kinds & EDITS_BYTES) != 0) {
		looked = lstat(bytes, &status);
		if (looked != 0 || !S_ISREG(status.st_mode)) {
			edits->broken++;
			return 0;
		}
	}

	/* A record that cannot be read or understood is kept with its bytes. */
	entry = NULL;
	error = edits_read(edits, number, &entry);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		edits->broken++;
		return 0;
	}

	/* What the server has, or nobody wants, is put away; a copy cannot be made of a version nobody checked. */
	if (entry->edit.phase == RF_EDIT_SENT) {
		unlinked = 0;
		if ((kinds & EDITS_BYTES) != 0)
			unlinked = unlink(bytes);
		if (unlinked == 0)
			edits_discard(edits, number);
		edits_entry_free(entry);
		return 0;
	}

	/* With no bytes, an open one stopped before anything was answered; a closed one lost them. */
	if ((kinds & EDITS_BYTES) == 0) {
		if (entry->edit.phase == RF_EDIT_OPEN) {
			edits_discard(edits, number);
		} else {
			edits->broken++;
		}
		edits_entry_free(entry);
		return 0;
	}

	/* The rest waits for the caller. */
	compared = memcmp(entry->boot, edits->boot, 32U);
	entry->edit.same_boot = 0;
	if (compared == 0)
		entry->edit.same_boot = 1;
	edits_add(edits, entry);
	**tail = &entry->edit;
	*tail = &entry->edit.next;

	/* Succeeded: the change is in the list. */
	return 0;
}

/* Reads the record of a number into a new entry. */
static int
edits_read(
	struct rf_edits *edits,
	uint64_t number,
	struct edits_entry **entry)
{
	struct edits_entry *made;
	struct stat status;
	char name[RF_CACHE_FILE_MOST];
	char *text;
	size_t length;
	ssize_t got;
	int opened;
	int looked;
	int good;
	int error;

	/* A record is a plain file. */
	rf_cache_file(edits->directory, number, ".edit", name);
	looked = lstat(name, &status);
	if (looked != 0)
		return errno;

	/* Anything else under the name is not one. */
	if (!S_ISREG(status.st_mode))
		return EINVAL;

	/* One byte more than a record can be, to see that it is not longer. */
	text = malloc(EDITS_RECORD_MOST + 1U);
	if (text == NULL)
		return ENOMEM;

	/* Reads all of it. */
	opened = open(name, O_RDONLY | O_CLOEXEC);
	if (opened < 0) {
		error = errno;
		free(text);
		return error;
	}
	error = 0;
	length = 0;
	while (length <= EDITS_RECORD_MOST) {
		got = read(opened, text + length, EDITS_RECORD_MOST + 1U - length);
		if (got < 0) {
			error = errno;
			break;
		}
		if (got == 0)
			break;
		length += (size_t)got;
	}
	(void)close(opened);
	if (error == 0 && length > EDITS_RECORD_MOST)
		error = EINVAL;

	/* Makes the entry, with room for the longest path. */
	made = NULL;
	if (error == 0) {
		made = calloc(1, sizeof(*made));
		if (made == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		made->edit.path = malloc(RF_PATH_MOST + 1U);
		if (made->edit.path == NULL)
			error = ENOMEM;
	}

	/* Parses it. */
	if (error == 0) {
		good = edits_parse(text, length, number, made);
		if (good == 0)
			error = EINVAL;
	}
	free(text);
	if (error != 0) {
		if (made != NULL)
			edits_entry_free(made);
		return error;
	}

	/* Succeeded: the entry holds the record. */
	*entry = made;
	return 0;
}

/* Fills an entry from the text of a record; 1 when it is a whole record of number. */
static int
edits_parse(
	const char *text,
	size_t length,
	uint64_t number,
	struct edits_entry *entry)
{
	static const char *const head[] = {
		"remote-edit", "number", "phase", "truncated", "sending", "boot"
	};
	static const char *const tail[] = {
		"local-modified", "local-changed", "path"
	};
	const char *values[6];
	const char *after[3];
	size_t lengths[6];
	size_t after_lengths[3];
	const char *cursor;
	const char *end;
	const char *summed;
	const char *checksum;
	uint64_t format;
	uint64_t stated;
	uint64_t sum;
	uint64_t truncated;
	uint64_t sending;
	unsigned index;
	unsigned phase;
	size_t word;
	size_t checksum_length;
	int compared;
	int digit;
	int good;
	int error;

	/* The lines before the version's. */
	cursor = text;
	end = text + length;
	for (index = 0; index < 6U; index++) {
		good = rf_cache_line(&cursor, end, head[index], &values[index], &lengths[index]);
		if (good == 0)
			return 0;
	}

	/* The version of the server's file. */
	good = rf_cache_version_parse(&cursor, end, &entry->edit.seen);
	if (good == 0)
		return 0;

	/* The lines after it, and the last line, after which nothing comes. */
	for (index = 0; index < 3U; index++) {
		good = rf_cache_line(&cursor, end, tail[index], &after[index], &after_lengths[index]);
		if (good == 0)
			return 0;
	}

	/* The checksum of every byte above its line, and then the end. */
	summed = cursor;
	good = rf_cache_line(&cursor, end, "sum", &checksum, &checksum_length);
	if (good == 0 || checksum_length != 16U)
		return 0;
	if (end - cursor != 4)
		return 0;
	compared = memcmp(cursor, "end\n", 4);
	if (compared != 0)
		return 0;
	sum = 0;
	for (index = 0; index < 16U; index++) {
		digit = rf_cache_hex(checksum[index]);
		if (digit < 0)
			return 0;
		sum = (sum << 4) | (uint64_t)digit;
	}
	if (sum != edits_sum(text, (size_t)(summed - text)))
		return 0;

	/* The format, and the number of the files the record lies beside. */
	good = rf_cache_decimal(values[0], lengths[0], 1U, &format);
	if (good == 0 || format != 1U)
		return 0;
	good = rf_cache_decimal(values[1], lengths[1], UINT64_MAX, &stated);
	if (good == 0 || stated != number)
		return 0;

	/* The phase is one of the three words. */
	for (phase = 0; phase < 3U; phase++) {
		word = strlen(edits_phases[phase]);
		if (lengths[2] != word)
			continue;
		compared = memcmp(values[2], edits_phases[phase], word);
		if (compared == 0)
			break;
	}
	if (phase == 3U)
		return 0;

	/* The two flags. */
	good = rf_cache_decimal(values[3], lengths[3], 1U, &truncated);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(values[4], lengths[4], 1U, &sending);
	if (good == 0)
		return 0;

	/* The boot mark is 32 hexadecimal digits. */
	if (lengths[5] != 32U)
		return 0;
	for (index = 0; index < 32U; index++) {
		digit = rf_cache_hex(values[5][index]);
		if (digit < 0)
			return 0;
	}

	/* The times the programs saw. */
	good = rf_cache_time(after[0], after_lengths[0], &entry->edit.modified);
	if (good == 0)
		return 0;
	good = rf_cache_time(after[1], after_lengths[1], &entry->edit.changed);
	if (good == 0)
		return 0;

	/* The path is one a server can be asked for; the top is no file. */
	good = rf_cache_unescape(after[2], after_lengths[2], entry->edit.path);
	if (good == 0 || entry->edit.path[0] == '\0')
		return 0;
	error = rf_path_check(entry->edit.path);
	if (error != 0)
		return 0;

	/* Succeeded: the entry says what the record does. */
	memcpy(entry->boot, values[5], 32U);
	entry->edit.number = number;
	entry->edit.phase = (enum rf_edit_phase)phase;
	entry->edit.truncated = (int)truncated;
	entry->edit.sending = (int)sending;
	return 1;
}

/* The checksum of a record's bytes: FNV-1a of 64 bits, which catches a byte changed on the disk. */
static uint64_t
edits_sum(
	const char *text,
	size_t length)
{
	uint64_t sum;
	size_t index;

	/* Folds in one byte after another. */
	sum = UINT64_C(0xcbf29ce484222325);
	for (index = 0; index < length; index++) {
		sum ^= (unsigned char)text[index];
		sum *= UINT64_C(0x100000001b3);
	}

	/* Succeeded: the checksum. */
	return sum;
}

/* Replaces the record of a change, whole or not at all, and flushes its name. */
static int
edits_write(
	struct rf_edits *edits,
	const struct rf_edit *edit)
{
	const struct edits_entry *entry;
	const char *boot;
	char *text;
	char *path;
	char name[RF_CACHE_FILE_MOST];
	char fresh[RF_CACHE_FILE_MOST];
	size_t length;
	size_t done;
	ssize_t wrote;
	int opened;
	int flushed;
	int closed;
	int renamed;
	int error;

	/* The escaped path, at most three bytes for each. */
	path = malloc(3U * RF_PATH_MOST + 1U);
	if (path == NULL)
		return ENOMEM;
	rf_cache_escape(edit->path, path);
	text = malloc(EDITS_RECORD_MOST);
	if (text == NULL) {
		free(path);
		return ENOMEM;
	}

	/*
	 * A change left open by another boot keeps that boot while it stays open,
	 * as its bytes may still be torn; any other record is of this boot.
	 */
	entry = (const struct edits_entry *)edit;
	boot = edits->boot;
	if (edit->same_boot == 0 && edit->phase == RF_EDIT_OPEN)
		boot = entry->boot;

	/* The lines in the order edits_parse reads them. */
	length = (size_t)snprintf(text, EDITS_RECORD_MOST,
				  "remote-edit 1\n"
				  "number %llu\n"
				  "phase %s\n"
				  "truncated %d\n"
				  "sending %d\n"
				  "boot %s\n",
				  (unsigned long long)edit->number,
				  edits_phases[edit->phase],
				  edit->truncated != 0,
				  edit->sending != 0,
				  boot);
	length += rf_cache_version_print(&edit->seen, text + length, EDITS_RECORD_MOST - length);
	length += (size_t)snprintf(text + length, EDITS_RECORD_MOST - length,
				   "local-modified %lld.%09ld\n"
				   "local-changed %lld.%09ld\n"
				   "path %s\n",
				   (long long)edit->modified.tv_sec, (long)edit->modified.tv_nsec,
				   (long long)edit->changed.tv_sec, (long)edit->changed.tv_nsec,
				   path);
	free(path);
	length += (size_t)snprintf(text + length, EDITS_RECORD_MOST - length,
				   "sum %016llx\nend\n",
				   (unsigned long long)edits_sum(text, length));

	/* Writes the new record beside the old one. */
	rf_cache_file(edits->directory, edit->number, ".edit", name);
	rf_cache_file(edits->directory, edit->number, ".edit.new", fresh);
	opened = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (opened < 0) {
		error = errno;
		free(text);
		return error;
	}

	/* Writes all of it, in as many pieces as the disk takes. */
	error = 0;
	for (done = 0; done < length; done += (size_t)wrote) {
		wrote = write(opened, text + done, length - done);
		if (wrote <= 0) {
			error = EIO;
			if (wrote < 0)
				error = errno;
			break;
		}
	}
	free(text);

	/* The bytes of the record are on the disk before it takes the old one's place. */
	if (error == 0) {
		flushed = fsync(opened);
		if (flushed != 0)
			error = errno;
	}

	/* A close can still report that a write failed. */
	closed = close(opened);
	if (closed != 0 && error == 0)
		error = errno;

	/* Puts it in place. */
	if (error == 0) {
		renamed = rename(fresh, name);
		if (renamed != 0)
			error = errno;
	}
	if (error != 0) {
		(void)unlink(fresh);
		return error;
	}

	/* A failed flush of the name leaves the new record, which may not outlive a power failure. */
	error = rf_cache_sync(edits->directory);
	if (error != 0)
		return error;

	/* Succeeded: the record is in place. */
	return 0;
}

/* Deletes the record of a number whose bytes are not in the directory. */
static void
edits_discard(
	struct rf_edits *edits,
	uint64_t number)
{
	char name[RF_CACHE_FILE_MOST];

	/* The hashes go before the record; marks left alone would only be cleared later. */
	edits_unlink_marks(edits, number);

	/* A record that comes back says nothing more than it did. */
	rf_cache_file(edits->directory, number, ".edit", name);
	(void)unlink(name);
	(void)rf_cache_sync(edits->directory);
}

/* Deletes the hashes of a number, if there are any. */
static void
edits_unlink_marks(
	struct rf_edits *edits,
	uint64_t number)
{
	char name[RF_CACHE_FILE_MOST];

	rf_cache_file(edits->directory, number, ".hash", name);
	(void)unlink(name);
}

/* Gives a number that no file of the directory has. */
static int
edits_number(
	struct rf_edits *edits,
	uint64_t *number)
{
	static const char *const tails[] = { "", ".edit", ".edit.new", ".hash" };
	char name[RF_CACHE_FILE_MOST];
	uint64_t one;
	unsigned index;
	int error;

	/* Passes over a number of which any file is there. */
	for (;;) {
		(void)pthread_mutex_lock(&edits->lock);

		one = edits->next;
		edits->next++;

		(void)pthread_mutex_unlock(&edits->lock);

		/* Every name of the number. */
		error = 0;
		for (index = 0; error == 0 && index < 4U; index++) {
			rf_cache_file(edits->directory, one, tails[index], name);
			error = rf_cache_name_free(name);
		}
		if (error != EEXIST)
			break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the number is the caller's. */
	*number = one;
	return 0;
}

/* Makes an entry of this run for the server's file at path, in no list. */
static int
edits_entry_new(
	struct rf_edits *edits,
	const char *path,
	const struct rf_version *seen,
	struct edits_entry **entry)
{
	struct edits_entry *made;
	int error;

	/* The record of a path the parser refuses could never be read back. */
	if (path[0] == '\0')
		return EINVAL;
	error = rf_path_check(path);
	if (error != 0)
		return error;

	/* Allocates the entry. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps its own copy of the path. */
	made->edit.path = strdup(path);
	if (made->edit.path == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Fills what every new change has. */
	memcpy(made->boot, edits->boot, sizeof(made->boot));
	made->edit.same_boot = 1;
	made->edit.seen = *seen;

	/* Succeeded: the entry is the caller's. */
	*entry = made;
	return 0;
}

/* Frees an entry and its path. */
static void
edits_entry_free(
	struct edits_entry *entry)
{
	/* The path, then the entry. */
	free(entry->edit.path);
	free(entry);
}

/* Puts an entry on the list of the live ones. */
static void
edits_add(
	struct rf_edits *edits,
	struct edits_entry *entry)
{
	/* Heads the list. */
	(void)pthread_mutex_lock(&edits->lock);

	entry->following = edits->entries;
	if (edits->entries != NULL)
		edits->entries->previous = entry;
	edits->entries = entry;

	(void)pthread_mutex_unlock(&edits->lock);
}

/* Takes an entry off the list of the live ones and off the list of what was left. */
static void
edits_forget(
	struct rf_edits *edits,
	struct edits_entry *entry)
{
	struct rf_edit **link;

	/* Both lists change together. */
	(void)pthread_mutex_lock(&edits->lock);

	if (entry->previous != NULL) {
		entry->previous->following = entry->following;
	} else {
		edits->entries = entry->following;
	}
	if (entry->following != NULL)
		entry->following->previous = entry->previous;

	/* The list of what was left, if it is on it. */
	for (link = &edits->left; *link != NULL; link = &(*link)->next) {
		if (*link == &entry->edit) {
			*link = entry->edit.next;
			break;
		}
	}

	(void)pthread_mutex_unlock(&edits->lock);
}
