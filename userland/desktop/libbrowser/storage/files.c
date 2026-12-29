/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files backend of the storage: one file per record under a directory.
 *
 * Every record lives in its own file, so a write replaces exactly one file
 * through wb_os_file_replace and a reader finds the old record or the new
 * one, never a mixture.  The backend keeps no record in memory: each call
 * goes to the disk, builds the path from the space and the key, and uses
 * only the calls of base/os-file.h.
 *
 * A replace flushes the file but not its directory.  IndexedDB keeps records
 * that name other records, so a write of BROWSER_STORAGE_INDEXED flushes the
 * space's directory too (and once per open the directory above, which holds
 * the space's own entry) before it succeeds; the other spaces do not, as a
 * record of theirs stands alone.  The temporary files a crash left behind are
 * removed before the first write of their space in an open: the lock on the
 * directory says nobody else is writing them.
 */

#include "storage/files.h"
#include "storage/records.h"
#include "base/os-file.h"
#include "base/base.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The length of the suffix ".ls" that the files of localStorage records end in. */
#define FILES_LOCAL_SUFFIX_LENGTH	3U

/* The spaces below this number have their temporary files removed; the engine's are all below it. */
#define FILES_SWEEP_SPACES		32U

/* What the name of a replace's temporary file adds to the record's name, before two numbers. */
#define FILES_TEMPORARY_INFIX		".tmp"

/*
 * One open files backend.
 *
 * directory is the absolute form of the directory given at open, without a
 * trailing '/', so a program that changes its current directory afterwards
 * still reaches the same files; lock is this process's hold on it.  Both
 * live from the open to the close call.  swept has the bit of each space
 * (below FILES_SWEEP_SPACES) whose temporary files were removed;
 * parent_flushed says that the directory was flushed after IndexedDB's
 * directory was made in it.  Only the one thread that calls the backend
 * changes them.
 */
struct files_context {
	char *directory;
	struct wb_os_lock *lock;
	uint32_t swept;
	int parent_flushed;
};

/*
 * What a walk for temporary files carries: whether the space's records end in
 * the localStorage suffix, and the names found, each followed by a NUL.
 */
struct files_sweep {
	int is_local;
	struct wb_buffer names;
};

/*
 * What a walk over a space's directory carries: the function the walk
 * hands each valid key to, whether that function stopped the walk, and the
 * value it stopped with (kept apart from the walk's own errors, which
 * include ENOENT).
 */
struct files_walk {
	int is_local;
	int (*each)(void *each_context, const char *key);
	void *each_context;
	int stopped;
	int stop_value;
};

static int files_read(void *context, unsigned space, const char *key, struct browser_storage_sink *sink, int *found);
static int files_write(void *context, unsigned space, const char *key, const void *bytes, size_t length);
static int files_remove(void *context, unsigned space, const char *key);
static int files_list(void *context, unsigned space, int (*each)(void *each_context, const char *key), void *each_context);
static int files_clear(void *context, unsigned space);
static void files_close(void *context);
static int files_free_space(void *context, uint64_t *free_bytes);

/*
 * The table the backend hands out.  It is constant and shared by every open
 * backend; the state of each lives in its context.
 */
static const struct browser_storage_calls files_calls = {
	BROWSER_STORAGE_VERSION,
	files_read,
	files_write,
	files_remove,
	files_list,
	files_clear,
	files_close,
	files_free_space
};

static int files_build_directory(const char *directory, char **absolute);
static int files_space_path(const struct files_context *files, unsigned space, struct wb_buffer *path);
static int files_record_path(const struct files_context *files, unsigned space, const char *key, struct wb_buffer *path);
static int files_walk(const struct files_context *files, unsigned space, int (*each)(void *each_context, const char *key), void *each_context);
static int files_walk_entry(void *context, const char *name);
static int files_remove_record(const struct files_context *files, unsigned space, const char *key);
static int files_collect_key(void *each_context, const char *key);
static void files_sweep_temporaries(struct files_context *files, unsigned space);
static int files_sweep_entry(void *context, const char *name);
static int files_is_temporary(const char *name, int is_local);
static size_t files_skip_digits(const char *text);
static int files_flush_indexed(struct files_context *files);

/*
 * Opens the files backend over a directory.
 *
 * The directory is made when missing and locked for this process, so a
 * second open of it, here or in another process, is refused with EBUSY.
 */
int
browser_storage_files_open(
	const char *directory,
	const struct browser_storage_calls **calls,
	void **context)
{
	struct files_context *files;
	int error;

	/* Leaves the results empty first, so every failure below reports them as NULL. */
	if (calls != NULL)
		*calls = NULL;
	if (context != NULL)
		*context = NULL;

	/* Refuses arguments that are missing. */
	if (directory == NULL)
		return EINVAL;
	if (directory[0] == '\0')
		return EINVAL;
	if (calls == NULL)
		return EINVAL;
	if (context == NULL)
		return EINVAL;

	/* Allocates the context the table's calls work on. */
	files = (struct files_context *)calloc(1, sizeof(*files));
	if (files == NULL)
		return ENOMEM;

	/* Makes the directory and every missing directory above it. */
	error = wb_os_make_directories(directory);
	if (error != 0) {
		free(files);
		return error;
	}

	/* Takes the process's lock on the directory; another holder makes it EBUSY. */
	error = wb_os_lock_open(directory, &files->lock);
	if (error != 0) {
		free(files);
		return error;
	}

	/* Fixes the directory's absolute form for the paths of every later call. */
	error = files_build_directory(directory, &files->directory);
	if (error != 0) {
		wb_os_lock_close(files->lock);
		free(files);
		return error;
	}

	/* Hands the table and the context to the caller. */
	*calls = &files_calls;
	*context = files;

	/* Succeeded: the directory is locked and ready. */
	return 0;
}

/*
 * Makes the absolute, separator-free form of a directory that exists.
 */
static int
files_build_directory(
	const char *directory,
	char **absolute)
{
	struct wb_buffer buffer;
	char *copy;
	size_t length;
	int error;

	/* Starts an empty buffer for the resolved path. */
	wb_buffer_init(&buffer);

	/* Resolves the directory against the current directory. */
	error = wb_os_full_path(directory, &buffer);
	if (error != 0) {
		wb_buffer_release(&buffer);
		return error;
	}

	/* Drops trailing '/' so a path is the directory, '/', and a name. */
	length = buffer.length;
	while (length > 0 && buffer.data[length - 1] == '/')
		length--;

	/* Copies the result to a block the context owns. */
	copy = (char *)malloc(length + 1);
	if (copy == NULL) {
		wb_buffer_release(&buffer);
		return ENOMEM;
	}

	/* Copies the resolved path for the caller. */
	memcpy(copy, buffer.data, length);
	copy[length] = '\0';
	wb_buffer_release(&buffer);

	/* Succeeded: the caller owns the copy. */
	*absolute = copy;
	return 0;
}

/*
 * Appends the path of a space's directory to a buffer.
 */
static int
files_space_path(
	const struct files_context *files,
	unsigned space,
	struct wb_buffer *path)
{
	int error;

	/* Starts with the backend's directory. */
	error = wb_buffer_append_string(path, files->directory);
	if (error != 0)
		return error;
	error = wb_buffer_append_byte(path, '/');
	if (error != 0)
		return error;

	/* Adds the name of the space's directory: fixed names for the three spaces, a number for others. */
	if (space == BROWSER_STORAGE_COOKIES) {
		error = wb_buffer_append_string(path, WB_STORAGE_FILES_COOKIES);
	} else if (space == BROWSER_STORAGE_CACHE) {
		error = wb_buffer_append_string(path, WB_STORAGE_FILES_CACHE);
	} else if (space == BROWSER_STORAGE_LOCAL) {
		error = wb_buffer_append_string(path, WB_STORAGE_FILES_LOCAL);
	} else {
		error = wb_buffer_printf(path, "%s%u", WB_STORAGE_FILES_OTHER, space);
	}

	/* Reports why the path could not be built. */
	if (error != 0)
		return error;

	/* Succeeded: the path names the space's directory. */
	return 0;
}

/*
 * Appends the path of a record's file to a buffer.
 */
static int
files_record_path(
	const struct files_context *files,
	unsigned space,
	const char *key,
	struct wb_buffer *path)
{
	int error;

	/* Starts with the space's directory. */
	error = files_space_path(files, space, path);
	if (error != 0)
		return error;

	/* Adds the key as the file name. */
	error = wb_buffer_append_byte(path, '/');
	if (error != 0)
		return error;
	error = wb_buffer_append_string(path, key);
	if (error != 0)
		return error;

	/* A localStorage record's name carries the suffix of the files of earlier engines. */
	if (space == BROWSER_STORAGE_LOCAL) {
		error = wb_buffer_append_string(path, WB_STORAGE_FILES_LOCAL_SUFFIX);
		if (error != 0)
			return error;
	}

	/* Succeeded: the path names the record's file. */
	return 0;
}

/*
 * Reads a record whole and appends it to the sink in pieces.
 */
static int
files_read(
	void *context,
	unsigned space,
	const char *key,
	struct browser_storage_sink *sink,
	int *found)
{
	const struct files_context *files;
	struct wb_buffer path;
	struct wb_buffer bytes;
	size_t offset;
	size_t piece;
	int valid;
	int error;
	const char *path_text;

	/* Refuses a place to report to that is missing. */
	if (found == NULL)
		return EINVAL;

	/* Starts from "not found", which is also what every early exit reports. */
	*found = 0;

	/* Refuses arguments that are missing. */
	if (context == NULL)
		return EINVAL;
	if (key == NULL)
		return EINVAL;
	if (sink == NULL)
		return EINVAL;

	/* Refuses a key that could name something outside the space's directory. */
	valid = wb_storage_key_valid(key);
	if (!valid)
		return EINVAL;

	/* Takes the context the engine handed over and starts the buffers. */
	files = (const struct files_context *)context;
	wb_buffer_init(&path);
	wb_buffer_init(&bytes);

	/* Builds the record's path. */
	error = files_record_path(files, space, key, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* Reads the file whole. */
	path_text = wb_buffer_string(&path);
	error = wb_os_file_read(path_text, &bytes);
	wb_buffer_release(&path);

	/* A missing file, or a missing space directory, is a record that is not there. */
	if (error == ENOENT || error == ENOTDIR) {
		wb_buffer_release(&bytes);
		return 0;
	}

	/* Reports why the file could not be read. */
	if (error != 0) {
		wb_buffer_release(&bytes);
		return error;
	}

	/* Hands the bytes to the sink in pieces of at most WB_STORAGE_FILES_PIECE. */
	offset = 0;
	while (offset < bytes.length) {
		piece = bytes.length - offset;
		if (piece > WB_STORAGE_FILES_PIECE)
			piece = WB_STORAGE_FILES_PIECE;

		/* Hands the next piece to the sink. */
		error = browser_storage_sink_append(sink, bytes.data + offset, piece);
		if (error != 0) {
			wb_buffer_release(&bytes);
			return error;
		}

		/* Moves past the piece that was handed over. */
		offset += piece;
	}

	/* Releases the file's bytes. */
	wb_buffer_release(&bytes);

	/* Succeeded: the record exists and the sink holds all of it. */
	*found = 1;
	return 0;
}

/*
 * Creates or replaces a record's file in one step.
 */
static int
files_write(
	void *context,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length)
{
	struct files_context *files;
	struct wb_buffer path;
	int valid;
	int error;
	const char *path_text;

	/* Refuses arguments that are missing. */
	if (context == NULL)
		return EINVAL;
	if (key == NULL)
		return EINVAL;
	if (bytes == NULL && length != 0)
		return EINVAL;

	/* Refuses a key that could name something outside the space's directory. */
	valid = wb_storage_key_valid(key);
	if (!valid)
		return EINVAL;

	/* Takes the context the engine handed over and starts the buffer. */
	files = (struct files_context *)context;
	wb_buffer_init(&path);

	/* Makes the space's directory on its first write. */
	error = files_space_path(files, space, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* Makes the directories the record's file lives in. */
	path_text = wb_buffer_string(&path);
	error = wb_os_make_directories(path_text);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* Removes what a crash left in the directory, once, before this open writes there. */
	files_sweep_temporaries(files, space);

	/* Builds the record's path. */
	wb_buffer_clear(&path);
	error = files_record_path(files, space, key, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* Replaces the file, so a reader or a crash sees the old bytes or the new bytes in full. */
	path_text = wb_buffer_string(&path);
	error = wb_os_file_replace(path_text, bytes, length);
	wb_buffer_release(&path);
	if (error != 0)
		return error;

	/* IndexedDB's writes succeed only once the new name is on the disk too. */
	if (space == BROWSER_STORAGE_INDEXED) {
		error = files_flush_indexed(files);
		if (error != 0)
			return error;
	}

	/* Succeeded: the record holds exactly these bytes. */
	return 0;
}

/*
 * Removes a record; a record that is not there is not an error.
 */
static int
files_remove(
	void *context,
	unsigned space,
	const char *key)
{
	int valid;
	int error;

	/* Refuses arguments that are missing. */
	if (context == NULL)
		return EINVAL;
	if (key == NULL)
		return EINVAL;

	/* Refuses a key that could name something outside the space's directory. */
	valid = wb_storage_key_valid(key);
	if (!valid)
		return EINVAL;

	/* Removes the record's file. */
	error = files_remove_record((const struct files_context *)context, space, key);
	if (error != 0)
		return error;

	/* Succeeded: the record is gone, or never was. */
	return 0;
}

/*
 * Calls each with every key of a space.
 */
static int
files_list(
	void *context,
	unsigned space,
	int (*each)(void *each_context, const char *key),
	void *each_context)
{
	int error;

	/* Refuses arguments that are missing. */
	if (context == NULL)
		return EINVAL;
	if (each == NULL)
		return EINVAL;

	/* Walks the space's directory. */
	error = files_walk((const struct files_context *)context, space, each, each_context);
	if (error != 0)
		return error;

	/* Succeeded: each was called with every key and never stopped the walk. */
	return 0;
}

/*
 * Removes every record of a space.
 *
 * The keys are gathered first, since the directory should not change while
 * it is walked; then each record is removed.  A failure is remembered and
 * the rest is still tried.
 */
static int
files_clear(
	void *context,
	unsigned space)
{
	const struct files_context *files;
	struct wb_buffer keys;
	size_t offset;
	size_t length;
	int first_error;
	int error;

	/* Refuses a context that is missing. */
	if (context == NULL)
		return EINVAL;

	/* Takes the context the engine handed over and starts the list of keys. */
	files = (const struct files_context *)context;
	wb_buffer_init(&keys);

	/* Gathers the keys of the space, each followed by a NUL. */
	error = files_walk(files, space, files_collect_key, &keys);
	if (error != 0) {
		wb_buffer_release(&keys);
		return error;
	}

	/* Removes each gathered record and keeps the first failure. */
	first_error = 0;
	offset = 0;
	while (offset < keys.length) {
		length = strlen((const char *)keys.data + offset);

		/* Removes the record of this key. */
		error = files_remove_record(files, space, (const char *)keys.data + offset);
		if (error != 0 && first_error == 0)
			first_error = error;

		/* Moves to the next key. */
		offset += length + 1;
	}

	/* Releases the list of keys. */
	wb_buffer_release(&keys);

	/* Reports the first record that could not be removed. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every record of the space is gone. */
	return 0;
}

/*
 * Reports the bytes the records may still grow by on the directory's file
 * system.
 */
static int
files_free_space(
	void *context,
	uint64_t *free_bytes)
{
	const struct files_context *files;
	int error;

	/* Refuses a context that is missing. */
	if (context == NULL)
		return EINVAL;

	/* Asks the operating system about the directory. */
	files = (const struct files_context *)context;
	error = wb_os_file_space(files->directory, free_bytes);
	if (error != 0)
		return error;

	/* Succeeded: the free bytes. */
	return 0;
}

/*
 * Releases the directory lock and frees the context.
 */
static void
files_close(
	void *context)
{
	struct files_context *files;

	/* A context that is not there needs nothing. */
	if (context == NULL)
		return;

	/* Takes the context the engine handed over. */
	files = (struct files_context *)context;

	/* Lets another process or open use the directory. */
	wb_os_lock_close(files->lock);

	/* Frees the directory's path and the context. */
	free(files->directory);
	free(files);
}

/*
 * Calls each with every valid key found in a space's directory.
 *
 * A missing directory, or a file where the directory should be, lists
 * nothing.  The value each stops the walk with is returned as it is.
 */
static int
files_walk(
	const struct files_context *files,
	unsigned space,
	int (*each)(void *each_context, const char *key),
	void *each_context)
{
	struct files_walk walk;
	struct wb_buffer path;
	int error;
	const char *path_text;

	/* Starts an empty buffer for the path. */
	wb_buffer_init(&path);

	/* Builds the space directory's path. */
	error = files_space_path(files, space, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* Prepares what the walk hands each entry. */
	memset(&walk, 0, sizeof(walk));
	walk.is_local = (space == BROWSER_STORAGE_LOCAL);
	walk.each = each;
	walk.each_context = each_context;

	/* Visits every name in the directory. */
	path_text = wb_buffer_string(&path);
	error = wb_os_list(path_text, files_walk_entry, &walk);
	wb_buffer_release(&path);

	/* The caller's own stop value wins, whatever number it is. */
	if (walk.stopped)
		return walk.stop_value;

	/* A space that was never written has no directory. */
	if (error == ENOENT || error == ENOTDIR)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: every key was passed on. */
	return 0;
}

/*
 * Passes one directory entry on when its name is a valid key.
 */
static int
files_walk_entry(
	void *context,
	const char *name)
{
	struct files_walk *walk;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	size_t length;
	int valid;
	int error;
	int difference;

	/* Takes the walk's state and measures the name. */
	walk = (struct files_walk *)context;
	length = strlen(name);

	/* A localStorage name is the key and the suffix; anything without the suffix is not a record. */
	if (walk->is_local) {
		if (length <= FILES_LOCAL_SUFFIX_LENGTH)
			return 0;
		difference = strcmp(name + length - FILES_LOCAL_SUFFIX_LENGTH, WB_STORAGE_FILES_LOCAL_SUFFIX);
		if (difference != 0)
			return 0;
		length -= FILES_LOCAL_SUFFIX_LENGTH;
	}

	/* A name too long or too short for a key, such as a replace's temporary file, is skipped. */
	if (length == 0)
		return 0;
	if (length > BROWSER_STORAGE_KEY_MAX)
		return 0;

	/* Copies the key's text out of the name. */
	memcpy(key, name, length);
	key[length] = '\0';

	/* A name with characters outside the key alphabet is some other file. */
	valid = wb_storage_key_valid(key);
	if (!valid)
		return 0;

	/* Hands the key on; a non-zero answer stops the walk and is remembered. */
	error = walk->each(walk->each_context, key);
	if (error != 0) {
		walk->stopped = 1;
		walk->stop_value = error;
		return error;
	}

	/* Succeeded: the walk goes on to the next name. */
	return 0;
}

/*
 * Removes one record's file; a file that is not there counts as removed.
 */
static int
files_remove_record(
	const struct files_context *files,
	unsigned space,
	const char *key)
{
	struct wb_buffer path;
	int error;
	const char *path_text;

	/* Starts an empty buffer for the path. */
	wb_buffer_init(&path);

	/* Builds the record's path. */
	error = files_record_path(files, space, key, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* Removes the file. */
	path_text = wb_buffer_string(&path);
	error = wb_os_file_remove(path_text);
	wb_buffer_release(&path);

	/* A record that was not there, or whose space directory was not, is already removed. */
	if (error == ENOENT || error == ENOTDIR)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the record is not there. */
	return 0;
}

/*
 * Appends a key and a NUL to the buffer a clear gathers them in.
 */
static int
files_collect_key(
	void *each_context,
	const char *key)
{
	struct wb_buffer *keys;
	int error;

	/* Takes the buffer the keys are collected in. */
	keys = (struct wb_buffer *)each_context;

	/* Adds the key with its terminating NUL, which separates it from the next. */
	error = wb_buffer_append(keys, key, strlen(key) + 1);
	if (error != 0)
		return error;

	/* Succeeded: the key is gathered. */
	return 0;
}

/*
 * Removes the temporary files a replace left in a space's directory when the
 * program ended before the rename, once per space in an open.  A failure only
 * leaves a file that takes room.
 */
static void
files_sweep_temporaries(
	struct files_context *files,
	unsigned space)
{
	struct files_sweep sweep;
	struct wb_buffer path;
	struct wb_buffer file_path;
	const char *path_text;
	const char *name;
	const char *file_text;
	size_t offset;
	uint32_t bit;
	int error;

	/* Each space is swept once. */
	if (space >= FILES_SWEEP_SPACES)
		return;
	bit = (uint32_t)1U << space;
	if ((files->swept & bit) != 0)
		return;
	files->swept |= bit;

	/* Builds the space directory's path. */
	wb_buffer_init(&path);
	error = files_space_path(files, space, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return;
	}

	/* Gathers the temporary files first, since the directory should not change while it is walked. */
	sweep.is_local = (space == BROWSER_STORAGE_LOCAL);
	wb_buffer_init(&sweep.names);
	path_text = wb_buffer_string(&path);
	error = wb_os_list(path_text, files_sweep_entry, &sweep);
	if (error != 0) {
		wb_buffer_release(&sweep.names);
		wb_buffer_release(&path);
		return;
	}

	/* Removes each of them. */
	wb_buffer_init(&file_path);
	for (offset = 0;
	     offset < sweep.names.length;
	     offset += strlen(name) + 1U) {
		name = (const char *)sweep.names.data + offset;

		/* Builds the file's path in the space's directory. */
		wb_buffer_clear(&file_path);
		error = wb_buffer_printf(&file_path, "%s/%s", path_text, name);
		if (error != 0)
			break;

		/* Removes it; a directory of such a name is left alone by the call. */
		file_text = wb_buffer_string(&file_path);
		(void)wb_os_file_remove(file_text);
	}

	/* Releases the names and the paths. */
	wb_buffer_release(&file_path);
	wb_buffer_release(&sweep.names);
	wb_buffer_release(&path);
}

/*
 * Keeps one directory entry when it is a temporary file of a record.
 */
static int
files_sweep_entry(
	void *context,
	const char *name)
{
	struct files_sweep *sweep;
	int temporary;
	int error;

	/* Takes the walk's state. */
	sweep = (struct files_sweep *)context;

	/* Only the names a replace gives its temporary files are kept. */
	temporary = files_is_temporary(name, sweep->is_local);
	if (temporary == 0)
		return 0;

	/* Adds the name with its terminating NUL. */
	error = wb_buffer_append(&sweep->names, name, strlen(name) + 1U);
	if (error != 0)
		return error;

	/* Succeeded: the walk goes on. */
	return 0;
}

/*
 * Reports whether a name is exactly that of a replace's temporary file of a
 * record: a key, the localStorage suffix for that space, ".tmp", a number, a
 * dot and a number.
 */
static int
files_is_temporary(
	const char *name,
	int is_local)
{
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	const char *rest;
	size_t key_length;
	size_t digits;
	int difference;
	int valid;

	/* The key is everything before the first dot, which no key holds. */
	rest = strchr(name, '.');
	if (rest == NULL)
		return 0;
	key_length = (size_t)(rest - name);
	if (key_length == 0 || key_length > BROWSER_STORAGE_KEY_MAX)
		return 0;
	memcpy(key, name, key_length);
	key[key_length] = '\0';
	valid = wb_storage_key_valid(key);
	if (valid == 0)
		return 0;

	/* A localStorage record's name has its suffix before the temporary part. */
	if (is_local != 0) {
		difference = strncmp(rest, WB_STORAGE_FILES_LOCAL_SUFFIX, FILES_LOCAL_SUFFIX_LENGTH);
		if (difference != 0)
			return 0;
		rest += FILES_LOCAL_SUFFIX_LENGTH;
	}

	/* Then ".tmp" and the replace's counter. */
	difference = strncmp(rest, FILES_TEMPORARY_INFIX, strlen(FILES_TEMPORARY_INFIX));
	if (difference != 0)
		return 0;
	rest += strlen(FILES_TEMPORARY_INFIX);
	digits = files_skip_digits(rest);
	if (digits == 0)
		return 0;
	rest += digits;

	/* Then a dot, the process's number and nothing more. */
	if (*rest != '.')
		return 0;
	rest++;
	digits = files_skip_digits(rest);
	if (digits == 0)
		return 0;
	if (rest[digits] != '\0')
		return 0;

	/* Succeeded: the name is a temporary file's. */
	return 1;
}

/*
 * Counts the decimal digits a text starts with.
 */
static size_t
files_skip_digits(
	const char *text)
{
	size_t length;

	/* Walks while the byte is a digit. */
	length = 0;
	while (text[length] >= '0' && text[length] <= '9')
		length++;

	/* How many digits there are. */
	return length;
}

/*
 * Flushes IndexedDB's directory after a write there, and once in an open the
 * directory above it, so the directory's own entry is on the disk too (it may
 * have been made by this write, or by a run that ended before flushing it).
 */
static int
files_flush_indexed(
	struct files_context *files)
{
	struct wb_buffer path;
	const char *path_text;
	int error;

	/* Flushes the space's directory, which holds the record's new name. */
	wb_buffer_init(&path);
	error = files_space_path(files, BROWSER_STORAGE_INDEXED, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}
	path_text = wb_buffer_string(&path);
	error = wb_os_directory_sync(path_text);
	wb_buffer_release(&path);
	if (error != 0)
		return error;

	/* Flushes the directory above until that once succeeds. */
	if (files->parent_flushed == 0) {
		error = wb_os_directory_sync(files->directory);
		if (error != 0)
			return error;
		files->parent_flushed = 1;
	}

	/* Succeeded: the record's name is on the disk. */
	return 0;
}
