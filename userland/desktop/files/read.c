/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The readings of a folder done away from the window's thread (work.h): the
 * whole listing, names first and then what each item is, and the check that
 * looks now and then whether a listed folder changed.
 *
 * Each job works on a record of its own and the window takes what it found
 * once it is done.  Starting a job asks no file system on the window's
 * thread.
 */

#include "files.h"
#include "mounts.h"
#include "work.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * One reading of a folder: what it is to read and the listing it reads.
 * The record belongs to the job until the window takes the listing.
 */
struct read_folder {
	struct fm_listing listing;
	char *path;
	int hidden;
};

/*
 * One check of a listed folder: copies of the items it looks at, with their
 * place in the listing (first and on), and whether the folder is to be read
 * again.  An item of part marked as selected is one that changed.
 */
struct read_check {
	char *path;
	struct fm_listing part;
	size_t first;
	int again;
};

static void read_folder_run(struct fm_work *work, void *record);
static void read_folder_release(void *record);
static void read_check_run(struct fm_work *work, void *record);
static void read_check_release(void *record);
static int read_copy_items(struct read_check *check, const struct fm_listing *listing, size_t count);
static void read_figures(struct fm_entry *into, const struct fm_entry *from);

/*
 * Starts reading a folder; the job goes ahead of the ones waiting.
 */
struct fm_work *
fm_read_start(
	struct fm_work_pool *pool,
	const char *path,
	int hidden)
{
	struct read_folder *folder;
	struct fm_work *work;
	char mount[FM_PATH_MAX];

	/* What to read, kept as the job's own. */
	folder = calloc(1, sizeof(*folder));
	if (folder == NULL)
		return NULL;
	folder->path = strdup(path);
	if (folder->path == NULL) {
		free(folder);
		return NULL;
	}
	folder->hidden = hidden;

	/* The job, on the mount that holds the folder; a job not started lets the record go. */
	fm_mounts_of(path, mount, sizeof(mount));
	work = fm_work_start(pool, mount, 1, read_folder_run, read_folder_release, folder);

	/* Succeeded: the job, or NULL when memory ran out. */
	return work;
}

/*
 * Moves the listing of a finished reading into an empty one.
 */
void
fm_read_take(
	struct fm_work *work,
	struct fm_listing *listing)
{
	struct read_folder *folder;

	/* The record is left with nothing to free. */
	folder = fm_work_record(work);
	*listing = folder->listing;
	memset(&folder->listing, 0, sizeof(folder->listing));
}

/*
 * Starts a check of a listed folder and of at most count items from first
 * on; NULL when memory runs out.
 */
struct fm_work *
fm_check_start(
	struct fm_work_pool *pool,
	const char *path,
	const struct fm_listing *listing,
	size_t first,
	size_t count)
{
	struct read_check *check;
	struct fm_work *work;
	char mount[FM_PATH_MAX];
	int error;

	/* What to look at: the folder and its time when read. */
	check = calloc(1, sizeof(*check));
	if (check == NULL)
		return NULL;
	check->path = strdup(path);
	if (check->path == NULL) {
		free(check);
		return NULL;
	}
	check->first = first;
	check->part.modified = listing->modified;

	/* Copies of the items, so that the job touches none of the window's. */
	error = read_copy_items(check, listing, count);
	if (error != 0) {
		read_check_release(check);
		return NULL;
	}

	/* The job, on the mount that holds the folder; a job not started lets the record go. */
	fm_mounts_of(path, mount, sizeof(mount));
	work = fm_work_start(pool, mount, 0, read_check_run, read_check_release, check);

	/* Succeeded: the job, or NULL when memory ran out. */
	return work;
}

/*
 * Puts what a finished check found into the listing.
 *
 * An item is touched only when the listing still has it in the same place,
 * since the listing may have been read or sorted again meanwhile.
 */
int
fm_check_take(
	struct fm_work *work,
	struct fm_listing *listing,
	size_t *changed)
{
	struct read_check *check;
	struct fm_entry *into;
	const struct fm_entry *from;
	size_t index;
	size_t at;
	int match;

	/* A folder that moved is read again, nothing put in. */
	*changed = 0U;
	check = fm_work_record(work);
	if (check->again != 0)
		return 1;

	/* Each item that changed, into the same item of the listing. */
	for (index = 0U; index < check->part.count; index++) {
		from = &check->part.entries[index];
		if (from->selected == 0)
			continue;

		/* The place may be gone or hold another item now. */
		at = check->first + index;
		if (at >= listing->count)
			continue;
		into = &listing->entries[at];
		match = strcmp(into->path, from->path);
		if (match != 0)
			continue;

		/* What the item is now. */
		read_figures(into, from);
		(*changed)++;
	}

	/* Succeeded: the listing is up to date for the items looked at. */
	return 0;
}

/* Reads a folder's names, then asks what each item is, stopping when the job was dropped. */
static void
read_folder_run(
	struct fm_work *work,
	void *record)
{
	struct read_folder *folder;
	size_t index;
	int dropped;

	/* The names; a folder that cannot be read keeps its error in the listing. */
	folder = record;
	(void)fm_dir_read_names(&folder->listing, folder->path, folder->hidden);

	/* What each item is. */
	for (index = 0U; index < folder->listing.count; index++) {
		dropped = fm_work_dropped(work);
		if (dropped != 0)
			return;
		(void)fm_dir_status(&folder->listing.entries[index]);
	}
}

/* Lets a reading's record go. */
static void
read_folder_release(
	void *record)
{
	struct read_folder *folder;

	/* The listing, the path and the record. */
	folder = record;
	fm_dir_free(&folder->listing);
	free(folder->path);
	free(folder);
}

/* Looks whether the folder moved and, if not, which of the items changed. */
static void
read_check_run(
	struct fm_work *work,
	void *record)
{
	struct read_check *check;
	struct stat status;
	size_t changed;
	size_t index;
	int dropped;
	int error;

	/* A folder that cannot be asked changes nothing. */
	check = record;
	error = stat(check->path, &status);
	if (error != 0)
		return;

	/* A folder that moved is read again. */
	if (status.st_mtime != check->part.modified) {
		check->again = 1;
		return;
	}

	/* Each item, marked when it changed. */
	for (index = 0U; index < check->part.count; index++) {
		dropped = fm_work_dropped(work);
		if (dropped != 0)
			return;
		changed = fm_dir_refresh(&check->part, index, 1U);
		if (changed != 0U)
			check->part.entries[index].selected = 1;
	}
}

/* Lets a check's record go. */
static void
read_check_release(
	void *record)
{
	struct read_check *check;

	/* The copies, the path and the record. */
	check = record;
	fm_dir_free(&check->part);
	free(check->path);
	free(check);
}

/* Copies at most count items of the listing, from the check's first one, into its part.  Returns 0 or ENOMEM. */
static int
read_copy_items(
	struct read_check *check,
	const struct fm_listing *listing,
	size_t count)
{
	struct fm_entry *entry;
	size_t index;

	/* As many as the listing has from there on. */
	if (check->first >= listing->count)
		return 0;
	if (count > listing->count - check->first)
		count = listing->count - check->first;
	if (count == 0U)
		return 0;
	check->part.entries = calloc(count, sizeof(check->part.entries[0]));
	if (check->part.entries == NULL)
		return ENOMEM;
	check->part.capacity = count;

	/* Each item with its own name and path, unmarked. */
	for (index = 0U; index < count; index++) {
		entry = &check->part.entries[index];
		*entry = listing->entries[check->first + index];
		entry->detail = NULL;
		entry->selected = 0;
		entry->name = strdup(listing->entries[check->first + index].name);
		entry->path = strdup(listing->entries[check->first + index].path);
		check->part.count++;
		if (entry->name == NULL || entry->path == NULL)
			return ENOMEM;
	}

	/* Succeeded: the part holds the copies. */
	return 0;
}

/* Puts what a check learned of an item into the listing's item. */
static void
read_figures(
	struct fm_entry *into,
	const struct fm_entry *from)
{
	/* What lstat tells; the names, the selection and the cut stay the window's. */
	into->mime = from->mime;
	into->size = from->size;
	into->blocks = from->blocks;
	into->mode = from->mode;
	into->uid = from->uid;
	into->gid = from->gid;
	into->modified = from->modified;
	into->changed = from->changed;
	into->accessed = from->accessed;
	into->folder = from->folder;
	into->link = from->link;
	into->child_count = from->child_count;
}
