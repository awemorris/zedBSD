/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bookmarks on disk (see bookmark.h): the file "bookmarks" of the
 * library's folder.  Every change is made to the file as it is at that
 * moment, under the folder's lock, and the whole file is written anew and
 * renamed over, so that two browsers changing at once both keep their changes
 * and a browser that dies keeps the old file whole.
 */

#include "shell/bookmark.h"

#include "shell/library-file.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The names of the files in the library's folder. */
#define BOOKMARK_FILE		"bookmarks"
#define BOOKMARK_SAVED_FILE	"bookmarks.saved"

/* The largest file of bookmarks that is read (256 MiB). */
#define BOOKMARK_STORE_MOST	((size_t)256U * 1024U * 1024U)

static int bookmark_store_read(const char *folder, struct bookmark_list *list, char **data, size_t *length);
static int bookmark_store_change_locked(const char *folder, struct bookmark_change *changes, size_t count, struct bookmark_list *list);
static int bookmark_store_write(const char *folder, struct bookmark_list *list);

/*
 * Reads the bookmarks.
 */
int
bookmark_store_load(
	const char *folder,
	struct bookmark_list *list)
{
	char *data;
	size_t length;
	int lock;
	int error;

	/* An empty tree until something is read; no folder holds no bookmarks. */
	memset(list, 0, sizeof(*list));
	list->next_id = 1U;
	error = library_lock(folder, &lock);
	if (error == ENOENT)
		return 0;

	/* A lock that cannot be taken ends the load. */
	if (error != 0)
		return error;

	/* Reads it under the lock; no file is an empty tree. */
	error = bookmark_store_read(folder, list, &data, &length);
	library_unlock(lock);
	if (error != 0) {
		bookmark_release(list);
		list->next_id = 1U;
		return error;
	}

	/* The file's bytes are read into the list. */
	free(data);

	/* Succeeded: the list holds the file. */
	return 0;
}

/*
 * Makes changes to the bookmarks, all of them or none.
 */
int
bookmark_store_change(
	const char *folder,
	struct bookmark_change *changes,
	size_t count,
	struct bookmark_list *list)
{
	int lock;
	int error;

	/* The folder, then its lock: nothing of the file is looked at without it. */
	memset(list, 0, sizeof(*list));
	error = library_folder_make(folder);
	if (error != 0)
		return error;

	/* Holds off other programs while the file is changed. */
	error = library_lock(folder, &lock);
	if (error != 0)
		return error;

	/* Reads, changes and writes under the one lock. */
	error = bookmark_store_change_locked(folder, changes, count, list);
	library_unlock(lock);
	if (error != 0)
		bookmark_release(list);

	/* Reports why the bookmarks could not be changed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the file into a list, and gives its bytes, which the caller frees; no
 * file gives an empty tree and no bytes.
 */
static int
bookmark_store_read(
	const char *folder,
	struct bookmark_list *list,
	char **data,
	size_t *length)
{
	int error;

	/* The file's bytes. */
	*data = NULL;
	*length = 0U;
	error = library_file_read(folder, BOOKMARK_FILE, BOOKMARK_STORE_MOST, data, length);
	if (error == ENOENT) {
		list->next_id = 1U;
		return 0;
	}

	/* A file that cannot be read is not written over. */
	if (error != 0)
		return error;

	/* The tree in them. */
	error = bookmark_parse(list, *data, *length);
	if (error != 0) {
		free(*data);
		*data = NULL;
		return error;
	}

	/* Succeeded: the list holds the file. */
	return 0;
}

/* Reads the tree, makes the changes and writes it, under the lock. */
static int
bookmark_store_change_locked(
	const char *folder,
	struct bookmark_change *changes,
	size_t count,
	struct bookmark_list *list)
{
	char *data;
	size_t length;
	size_t i;
	size_t number;
	uint32_t last_folder;
	int made;
	int error;

	/* The file as it is now; one that cannot be read is left alone. */
	error = bookmark_store_read(folder, list, &data, &length);
	if (error != 0)
		return error;

	/*
	 * Every change, or nothing is written.  A folder an earlier change made
	 * is named by that change's number; filling such a folder leaves the
	 * folder added to as it was.
	 */
	last_folder = list->last_folder;
	made = 0;
	for (i = 0U; i < count && error == 0; i++) {
		if ((changes[i].parent & BOOKMARK_MADE) != 0U) {
			number = changes[i].parent & ~BOOKMARK_MADE;
			if (number >= i) {
				error = EINVAL;
				break;
			}

			/* What follows goes into the folder just made. */
			changes[i].parent = changes[number].id;
			made = 1;
		}

		/* Makes the change. */
		error = bookmark_apply(list, &changes[i]);
	}

	/* A folder made is where the next bookmark goes. */
	if (made)
		list->last_folder = last_folder;

	/* What cannot be read of the old file is kept aside before it is lost. */
	if (error == 0 && list->skipped != 0U)
		error = library_file_replace(folder, BOOKMARK_SAVED_FILE, data, length);

	/* The old file's bytes are no longer needed. */
	free(data);
	if (error != 0)
		return error;

	/* The new file. */
	error = bookmark_store_write(folder, list);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the new tree. */
	list->skipped = 0U;
	return 0;
}

/* Writes a list over the file with the next generation. */
static int
bookmark_store_write(
	const char *folder,
	struct bookmark_list *list)
{
	char *text;
	size_t length;
	int error;

	/* The next generation says the file is written anew. */
	list->generation++;
	error = bookmark_text(list, &text, &length);
	if (error != 0)
		return error;

	/* Puts the new file in the old one's place. */
	error = library_file_replace(folder, BOOKMARK_FILE, text, length);
	free(text);

	/* Reports why the file could not be written. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
