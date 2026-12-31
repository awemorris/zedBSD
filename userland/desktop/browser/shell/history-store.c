/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The history on disk (see history-store.h).  A visit is appended without
 * reading the history; only its header is read, to know its version and when
 * it was last pruned.  Erasing and pruning write a new file over the old one,
 * so that nothing erased stays in it.
 */

#include "shell/history-store.h"

#include "shell/library-file.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The name of the history's file in the library's folder. */
#define HISTORY_FILE		"history"

/* The largest history that is read (256 MiB). */
#define HISTORY_STORE_MOST	((size_t)256U * 1024U * 1024U)

/* The size beyond which an append prunes (16 MiB). */
#define HISTORY_STORE_LARGE	((long)16 * 1024 * 1024)

/* How long after a pruning the next one is made. */
#define HISTORY_STORE_PRUNE_MS	(24LL * 60LL * 60LL * 1000LL)

/* What the start of the history's file says of it. */
struct history_head {
	int present;		/* the file has a header */
	long size;		/* the file's size, 0 for none */
	int64_t pruned_ms;	/* when it was last pruned */
};

static int history_store_head(const char *folder, struct history_head *head);
static int history_store_start(const char *folder, const char *lines, size_t length, int64_t now_ms, long size);
static int history_store_read(const char *folder, struct history_list *list, size_t *header, size_t *size);
static int history_store_write(const char *folder, struct history_list *list);
static int history_store_prune(const char *folder, int64_t now_ms);
static int history_store_erase_locked(const char *folder, const struct history_erase *erase, size_t *removed);

/*
 * Appends lines to the history.
 */
int
history_store_append(
	const char *folder,
	const char *lines,
	size_t length,
	int64_t now_ms)
{
	struct history_head head;
	long grown;
	int lock;
	int error;
	int old;

	/* The folder, then its lock: nothing of the file is looked at without it. */
	error = library_folder_make(folder);
	if (error != 0)
		return error;

	/* Holds off other programs while the file is written. */
	error = library_lock(folder, &lock);
	if (error != 0)
		return error;

	/* What the file is; a history of another version is left as it is. */
	error = history_store_head(folder, &head);
	if (error != 0) {
		library_unlock(lock);
		return error;
	}

	/* A file with no header (none yet, or not a history) is started anew. */
	if (!head.present) {
		error = history_store_start(folder, lines, length, now_ms, head.size);
		library_unlock(lock);
		return error;
	}

	/* Appends the lines. */
	error = library_file_append(folder, HISTORY_FILE, lines, length);
	if (error != 0) {
		library_unlock(lock);
		return error;
	}

	/* Prunes when due; the lines are kept whether or not that works. */
	grown = head.size + (long)length;
	old = 0;
	if (now_ms - head.pruned_ms >= HISTORY_STORE_PRUNE_MS)
		old = 1;

	/* Prunes a file not pruned for a while, or one grown large. */
	if (old || grown > HISTORY_STORE_LARGE)
		(void)history_store_prune(folder, now_ms);

	/* Lets other programs in. */
	library_unlock(lock);

	/* Succeeded: the lines are in the history. */
	return 0;
}

/*
 * Reads the history.
 */
int
history_store_load(
	const char *folder,
	struct history_list *list)
{
	size_t header;
	size_t size;
	int lock;
	int error;

	/* An empty list until something is read; no folder is an empty history. */
	memset(list, 0, sizeof(*list));
	error = library_lock(folder, &lock);
	if (error == ENOENT)
		return 0;

	/* A lock that cannot be taken ends the load. */
	if (error != 0)
		return error;

	/* Reads it under the lock; no file is an empty history. */
	error = history_store_read(folder, list, &header, &size);
	library_unlock(lock);
	if (error == ENOENT)
		return 0;

	/* Reports why the history could not be read. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes visits out of the history.
 */
int
history_store_erase(
	const char *folder,
	const struct history_erase *erase,
	size_t *removed)
{
	int lock;
	int error;

	/* Nothing has gone yet; no folder holds nothing to take out. */
	*removed = 0U;
	error = library_lock(folder, &lock);
	if (error == ENOENT)
		return 0;

	/* A lock that cannot be taken ends the erasing. */
	if (error != 0)
		return error;

	/* Erases under the lock, so that no append is lost. */
	error = history_store_erase_locked(folder, erase, removed);
	library_unlock(lock);

	/* Reports why the visits could not be erased. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads what the start of the file says.  No file and a file that is not a
 * history give no header.  Returns ENOTSUP for another version.
 */
static int
history_store_head(
	const char *folder,
	struct history_head *head)
{
	char start[HISTORY_HEADER_MAX];
	char *path;
	FILE *file;
	uint64_t generation;
	size_t got;
	size_t used;
	size_t room;
	long size;
	int status;
	int error;

	/* Nothing until the file is read. */
	head->present = 0;
	head->size = 0;
	head->pruned_ms = 0;

	/* Opens the file; none is fine. */
	room = strlen(folder) + sizeof("/" HISTORY_FILE);
	path = malloc(room);
	if (path == NULL)
		return ENOMEM;

	/* Opens the history file. */
	snprintf(path, room, "%s/%s", folder, HISTORY_FILE);
	file = fopen(path, "rb");
	error = errno;
	free(path);
	if (file == NULL) {
		if (error == ENOENT)
			return 0;

		/* Another failure is reported. */
		return error;
	}

	/* Reads its start and finds its size. */
	got = fread(start, 1U, sizeof(start), file);
	status = fseek(file, 0L, SEEK_END);
	size = ftell(file);
	error = errno;
	fclose(file);
	if (status != 0 || size < 0)
		return error;

	/* The file's size. */
	head->size = size;

	/* The header, when there is one. */
	error = history_read_header(start, got, &generation, &head->pruned_ms, &used);
	if (error != 0)
		return error;

	/* A header was read. */
	if (used != 0U)
		head->present = 1;

	/* Succeeded: what the file is is known. */
	return 0;
}

/*
 * Starts the file with a header of generation 1 and the lines.  A file that
 * holds something else is replaced; an empty or absent one is appended to.
 */
static int
history_store_start(
	const char *folder,
	const char *lines,
	size_t length,
	int64_t now_ms,
	long size)
{
	struct history_list empty;
	char header[HISTORY_HEADER_MAX];
	char *bytes;
	size_t header_length;
	int error;

	/* The header of a new history. */
	memset(&empty, 0, sizeof(empty));
	empty.generation = 1U;
	empty.pruned_ms = now_ms;
	error = history_header(&empty, header, sizeof(header));
	if (error != 0)
		return error;

	/* The header and the lines written as one. */
	header_length = strlen(header);
	bytes = malloc(header_length + length);
	if (bytes == NULL)
		return ENOMEM;

	/* The header and the lines go together. */
	memcpy(bytes, header, header_length);
	memcpy(bytes + header_length, lines, length);
	if (size == 0)
		error = library_file_append(folder, HISTORY_FILE, bytes, header_length + length);
	else
		error = library_file_replace(folder, HISTORY_FILE, bytes, header_length + length);

	/* The joined bytes are written and no longer needed. */
	free(bytes);

	/* Reports why the lines could not be written. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads the whole file into a list, and gives the length of its header and of the whole. */
static int
history_store_read(
	const char *folder,
	struct history_list *list,
	size_t *header,
	size_t *size)
{
	char *data;
	uint64_t generation;
	int64_t pruned;
	size_t length;
	int error;

	/* The file's bytes. */
	error = library_file_read(folder, HISTORY_FILE, HISTORY_STORE_MOST, &data, &length);
	if (error != 0)
		return error;

	/* Where the lines begin, and the lines. */
	error = history_read_header(data, length, &generation, &pruned, header);
	if (error == 0)
		error = history_parse(list, data, length);

	/* The file's bytes are read into the list. */
	free(data);
	if (error != 0) {
		history_release(list);
		return error;
	}

	/* Succeeded: the list holds the file. */
	*size = length;
	return 0;
}

/* Writes a list over the file with the next generation. */
static int
history_store_write(
	const char *folder,
	struct history_list *list)
{
	char *text;
	size_t length;
	int error;

	/* The next generation says the file is written anew. */
	list->generation++;
	error = history_text(list, &text, &length);
	if (error != 0)
		return error;

	/* Puts the new file in the old one's place. */
	error = library_file_replace(folder, HISTORY_FILE, text, length);
	free(text);

	/* Reports why the file could not be written. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes out what is too old or too many and writes the file anew, under the lock. */
static int
history_store_prune(
	const char *folder,
	int64_t now_ms)
{
	struct history_list list;
	size_t header;
	size_t size;
	int error;

	/* Reads it; a file that cannot be read whole is left as it is. */
	memset(&list, 0, sizeof(list));
	error = history_store_read(folder, &list, &header, &size);
	if (error != 0)
		return error;

	/* Prunes, notes when, and writes it. */
	history_prune(&list, now_ms);
	list.pruned_ms = now_ms;
	error = history_store_write(folder, &list);
	history_release(&list);

	/* Reports why the history could not be written. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes the matching visits out of the file, under the lock. */
static int
history_store_erase_locked(
	const char *folder,
	const struct history_erase *erase,
	size_t *removed)
{
	struct history_list list;
	size_t header;
	size_t size;
	size_t gone;
	int everything;
	int error;

	/* Reads it; no file holds nothing to take out. */
	memset(&list, 0, sizeof(list));
	error = history_store_read(folder, &list, &header, &size);
	if (error == ENOENT)
		return 0;

	/* A file that cannot be read is left as it is. */
	if (error != 0)
		return error;

	/*
	 * Erasing everything also takes out whatever else the file holds (lines
	 * that cannot be read), so that none of it stays on the disk.
	 */
	everything = 0;
	if (erase->from_ms == INT64_MIN &&
	    erase->to_ms == INT64_MAX &&
	    erase->url == NULL &&
	    erase->host == NULL)
		everything = 1;

	/* Takes out the matching ones; a file with nothing to take out is not written. */
	gone = history_remove(&list, erase);
	if (gone == 0U && (!everything || size == header)) {
		history_release(&list);
		return 0;
	}

	/* Writes what stays. */
	error = history_store_write(folder, &list);
	history_release(&list);
	if (error != 0)
		return error;

	/* Succeeded: the file holds only the rest. */
	*removed = gone;
	return 0;
}
