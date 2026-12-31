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
 * Each job works on a record of its own.  While a reading goes on, the
 * window may take a copy of the names and then the figures of the items as
 * they come; the rest it takes once the job is done.  Starting a job asks no
 * file system on the window's thread.
 */

#include "files.h"
#include "mounts.h"
#include "work.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* How often, at most, a reading wakes the window for the figures that came, in milliseconds. */
#define READ_TELL_MS	100U

/*
 * One reading of a folder: what it is to read and the listing it reads.
 * The record belongs to the job until the window takes the listing.
 *
 * shown is the job's copy of the names for the window to take while the
 * figures are asked; names_ready says it is there.  The first done items of
 * listing have their figures.  shown, names_ready, done and the writing of
 * a listing's item are under the job's lock.
 */
struct read_folder {
	struct fm_listing listing;
	struct fm_listing shown;
	char *path;
	size_t done;
	int names_ready;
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
static void read_show_names(struct fm_work *work, struct read_folder *folder);
static uint64_t read_now(void);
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
 * Moves the names of a reading still under way into an empty listing, once;
 * reports 1 when there were some to take.
 */
int
fm_read_names(
	struct fm_work *work,
	struct fm_listing *listing)
{
	struct read_folder *folder;
	int ready;

	/* The copy changes hands under the job's lock: the record keeps an empty one. */
	folder = fm_work_record(work);
	fm_work_lock(work);

	ready = folder->names_ready;
	if (ready != 0) {
		*listing = folder->shown;
		memset(&folder->shown, 0, sizeof(folder->shown));
		folder->names_ready = 0;
	}

	fm_work_unlock(work);

	/* Reports whether the listing now holds the names. */
	return ready;
}

/*
 * Puts the figures that came since into a listing made by fm_read_names;
 * returns how many items changed.
 */
size_t
fm_read_figures(
	struct fm_work *work,
	struct fm_listing *listing)
{
	struct read_folder *folder;
	struct fm_entry *entry;
	size_t changed;
	size_t index;

	/* Each item still without figures whose place the job has passed. */
	folder = fm_work_record(work);
	changed = 0U;
	fm_work_lock(work);

	for (index = 0U; index < listing->count; index++) {
		entry = &listing->entries[index];
		if (entry->known != 0 || entry->place >= folder->done)
			continue;
		read_figures(entry, &folder->listing.entries[entry->place]);
		changed++;
	}

	fm_work_unlock(work);

	/* Reports how many items have their figures now. */
	return changed;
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
	struct fm_entry now;
	uint64_t told;
	uint64_t at;
	size_t index;
	int dropped;

	/* The names; a folder that cannot be read keeps its error in the listing. */
	folder = record;
	(void)fm_dir_read_names(&folder->listing, folder->path, folder->hidden);

	/* A folder read whole and not empty shows its names while the items are asked. */
	if (folder->listing.error == 0 && folder->listing.count != 0U)
		read_show_names(work, folder);

	/* What each item is, asked on a copy so that no lock is held while the file system answers. */
	told = read_now();
	for (index = 0U; index < folder->listing.count; index++) {
		dropped = fm_work_dropped(work);
		if (dropped != 0)
			return;
		now = folder->listing.entries[index];
		(void)fm_dir_status(&now);

		fm_work_lock(work);
		folder->listing.entries[index] = now;
		folder->done = index + 1U;
		fm_work_unlock(work);

		/* The window is woken for what came now and then. */
		at = read_now();
		if (at - told >= READ_TELL_MS) {
			told = at;
			fm_work_tell(work);
		}
	}
}

/* Makes a copy of a reading's names for the window to take; without memory only the whole listing is shown. */
static void
read_show_names(
	struct fm_work *work,
	struct read_folder *folder)
{
	struct fm_listing shown;
	struct fm_entry *entry;
	size_t index;

	/* As many items as the listing has. */
	memset(&shown, 0, sizeof(shown));
	shown.entries = calloc(folder->listing.count, sizeof(shown.entries[0]));
	if (shown.entries == NULL)
		return;
	shown.capacity = folder->listing.count;
	shown.modified = folder->listing.modified;

	/* Each with its own name and path, and its place in the reading (a listing just read has no details). */
	for (index = 0U; index < folder->listing.count; index++) {
		entry = &shown.entries[index];
		*entry = folder->listing.entries[index];
		entry->detail = NULL;
		entry->place = index;
		entry->name = strdup(folder->listing.entries[index].name);
		entry->path = strdup(folder->listing.entries[index].path);
		shown.count++;
		if (entry->name == NULL || entry->path == NULL) {
			fm_dir_free(&shown);
			return;
		}
	}

	/* The copy is there to be taken. */
	fm_work_lock(work);
	folder->shown = shown;
	folder->names_ready = 1;
	fm_work_unlock(work);

	/* The window is woken for it. */
	fm_work_tell(work);
}

/* Tells a time in milliseconds that only goes forward. */
static uint64_t
read_now(void)
{
	struct timespec now;

	/* The monotonic clock; its failure leaves the time at the start. */
	now.tv_sec = 0;
	now.tv_nsec = 0;
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Seconds and nanoseconds in milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Lets a reading's record go. */
static void
read_folder_release(
	void *record)
{
	struct read_folder *folder;

	/* The listings, the path and the record. */
	folder = record;
	fm_dir_free(&folder->listing);
	fm_dir_free(&folder->shown);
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
	into->known = from->known;
}
