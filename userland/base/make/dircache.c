/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directory cache of make's $(wildcard).
 *
 * A makefile may expand many patterns over the same directories, and each
 * glob would read them again.  glob reads them through the functions here
 * instead (GLOB_ALTDIRFUNC), which read each directory once and keep its
 * names and their types.  The names also answer the stat glob makes of
 * each match, and the opening of a name that the listing already shows is
 * not a directory, without asking the system again.
 *
 * What make itself does not change stays as it was read only until make
 * starts or reaps a command, or touches a file for -t: each of those
 * forgets the whole cache, so a pattern expanded after a recipe sees what
 * the recipe made.
 */

#include "make.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The number of hash chains of the directory cache. */
#define DIRCACHE_HASH_SIZE 1024

/* What the cache knows of a path without asking the system. */
enum dircache_kind {
	DIRCACHE_UNKNOWN,
	DIRCACHE_ABSENT,
	DIRCACHE_DIRECTORY,
	DIRCACHE_REGULAR
};

/* One name of a cached directory, with what readdir said about it. */
struct dircache_name {
	char *name;
	ino_t inode;
	unsigned char type;
};

/*
 * One directory as make last read it, under the exact text glob opened it
 * by.  A directory that could not be opened is kept too, with the error,
 * so that a name tried again fails again at once.  An entry lives until
 * the next dircache_flush().
 */
struct dircache_directory {
	struct dircache_directory *next;
	char *path;
	int error;
	size_t count;
	struct dircache_name *names;
};

/*
 * A reading of a cached directory that glob holds open, from its
 * gl_opendir to its gl_closedir.  entry is what gl_readdir hands back,
 * overwritten by the next call as readdir's is.
 */
struct dircache_stream {
	const struct dircache_directory *directory;
	size_t index;
	struct dirent entry;
};

/*
 * The cached directories, chained by the hash of their path.  Empty at the
 * start, filled as glob opens directories, and emptied by dircache_flush().
 * make runs on one thread, so nothing else guards it.
 */
static struct dircache_directory *dircache_chains[DIRCACHE_HASH_SIZE];

static unsigned long dircache_hash(const char *path, size_t length);
static struct dircache_directory *dircache_find(const char *path, size_t length);
static struct dircache_directory *dircache_enter(const char *path, size_t length, int error);
static void dircache_read(struct dircache_directory *directory);
static enum dircache_kind dircache_classify(const char *path, size_t length, int *error);
static enum dircache_kind dircache_classify_name(const char *parent, size_t parent_length, const char *name, size_t name_length, int *error);
static void *dircache_opendir(const char *path);
static struct dirent *dircache_readdir(void *stream);
static void dircache_closedir(void *stream);
static int dircache_stat(const char *path, struct stat *status);

/*
 * Points a glob_t at the directory cache.
 *
 * The caller passes GLOB_ALTDIRFUNC to glob() with it, and glob then
 * reads directories and stats its matches through the cache.
 */
void
dircache_setup_glob(
	glob_t *found)
{
	/* The readers of the cache, and the system's own lstat. */
	found->gl_opendir = dircache_opendir;
	found->gl_readdir = dircache_readdir;
	found->gl_closedir = dircache_closedir;
	found->gl_lstat = lstat;
	found->gl_stat = dircache_stat;
}

/*
 * Forgets every cached directory.
 *
 * Called whenever something outside the cache may have changed the files:
 * a command started or ended, or make touched a target.
 */
void
dircache_flush(
	void)
{
	struct dircache_directory *directory;
	struct dircache_directory *next;
	size_t chain;
	size_t index;

	/* Frees each directory of each chain, with its names. */
	for (chain = 0; chain < DIRCACHE_HASH_SIZE; chain++) {
		for (directory = dircache_chains[chain]; directory != NULL; directory = next) {
			next = directory->next;
			for (index = 0; index < directory->count; index++)
				free(directory->names[index].name);

			/* Then the array, the path and the entry itself. */
			free(directory->names);
			free(directory->path);
			free(directory);
		}
		dircache_chains[chain] = NULL;
	}
}

/* Hashes the first length bytes of a path (FNV-1a). */
static unsigned long
dircache_hash(
	const char *path,
	size_t length)
{
	unsigned long hash;
	size_t index;

	/* Folds in each byte. */
	hash = 2166136261UL;
	for (index = 0; index < length; index++) {
		hash ^= (unsigned char)path[index];
		hash *= 16777619UL;
	}

	/* The hash, which the caller reduces to a chain. */
	return hash;
}

/* Finds the cached directory opened by exactly this text, or NULL. */
static struct dircache_directory *
dircache_find(
	const char *path,
	size_t length)
{
	struct dircache_directory *directory;
	unsigned long hash;

	/* Looks along the chain of the path's hash. */
	hash = dircache_hash(path, length);
	for (directory = dircache_chains[hash % DIRCACHE_HASH_SIZE];
	     directory != NULL;
	     directory = directory->next) {
		if (strlen(directory->path) != length)
			continue;
		if (memcmp(directory->path, path, length) == 0)
			return directory;
	}

	/* Not cached. */
	return NULL;
}

/* Adds an empty directory under a path, failed with error unless it is 0. */
static struct dircache_directory *
dircache_enter(
	const char *path,
	size_t length,
	int error)
{
	struct dircache_directory *directory;
	unsigned long hash;

	/* Allocates the entry and its path. */
	directory = make_malloc(sizeof(*directory));
	memset(directory, 0, sizeof(*directory));
	directory->path = make_strndup(path, length);
	directory->error = error;

	/* Links it at the head of its chain. */
	hash = dircache_hash(path, length);
	directory->next = dircache_chains[hash % DIRCACHE_HASH_SIZE];
	dircache_chains[hash % DIRCACHE_HASH_SIZE] = directory;

	/* Succeeded: the new entry. */
	return directory;
}

/* Reads a directory from the system into its entry, or keeps why it could not. */
static void
dircache_read(
	struct dircache_directory *directory)
{
	struct dircache_name *grown;
	struct dirent *entry;
	DIR *stream;
	size_t capacity;

	/* Opens the directory, keeping the error of one that cannot be read. */
	stream = opendir(directory->path);
	if (stream == NULL) {
		directory->error = errno;
		return;
	}

	/* Keeps each name and its type, growing the array in steps. */
	capacity = 0;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;

		/* Grows the array when it is full. */
		if (directory->count == capacity) {
			capacity = capacity == 0U ? 16U : capacity * 2U;
			grown = make_realloc(directory->names, capacity * sizeof(*grown));
			directory->names = grown;
		}

		/* Copies the name, which readdir overwrites next time. */
		directory->names[directory->count].name = make_strdup(entry->d_name);
		directory->names[directory->count].inode = entry->d_ino;
		directory->names[directory->count].type = entry->d_type;
		directory->count++;
	}

	/* The names are kept; the stream is not needed. */
	(void)closedir(stream);
}

/*
 * Tells what a path is from the cached directories alone.
 *
 * DIRCACHE_ABSENT stores the errno that stat or opendir would give.  A
 * trailing slash asks for a directory, so a regular file named with one is
 * absent (ENOTDIR).  DIRCACHE_UNKNOWN means the system has to be asked.
 */
static enum dircache_kind
dircache_classify(
	const char *path,
	size_t length,
	int *error)
{
	enum dircache_kind kind;
	size_t name_start;
	size_t end;
	int slash;

	/* Drops trailing slashes, remembering that a directory was asked for. */
	end = length;
	while (end > 0U && path[end - 1U] == '/')
		end--;
	slash = 0;
	if (end < length)
		slash = 1;

	/* The root, or an empty path, is not in any listing. */
	if (end == 0U)
		return DIRCACHE_UNKNOWN;

	/* Finds the last name and the directory before it, with its slash. */
	name_start = end;
	while (name_start > 0U && path[name_start - 1U] != '/')
		name_start--;
	if (name_start == 0U) {
		/* A name with no slash is read from the current directory. */
		kind = dircache_classify_name(".", 1, path, end, error);
	} else {
		kind = dircache_classify_name(path, name_start, path + name_start, end - name_start, error);
	}

	/* A regular file named with a trailing slash is not a directory. */
	if (slash && kind == DIRCACHE_REGULAR) {
		*error = ENOTDIR;
		return DIRCACHE_ABSENT;
	}

	/* What the cache could tell, which may be nothing. */
	return kind;
}

/*
 * Tells what one name in a directory is: from the directory's listing when
 * it is cached, or, for a directory not read, from what the cache knows of
 * the directory itself.
 */
static enum dircache_kind
dircache_classify_name(
	const char *parent,
	size_t parent_length,
	const char *name,
	size_t name_length,
	int *error)
{
	const struct dircache_directory *directory;
	enum dircache_kind kind;
	size_t index;

	/* A dot is the directory itself, which its own parent may tell about. */
	if (name_length == 1U && name[0] == '.') {
		if (parent_length == 1U && parent[0] == '.')
			return DIRCACHE_UNKNOWN;
		kind = dircache_classify(parent, parent_length, error);
		if (kind == DIRCACHE_REGULAR) {
			*error = ENOTDIR;
			return DIRCACHE_ABSENT;
		}

		/* A directory, an absent path, or nothing known, as for the parent. */
		return kind;
	}

	/* Dot-dot may leave through a link; the system resolves it. */
	if (name_length == 2U && name[0] == '.' && name[1] == '.')
		return DIRCACHE_UNKNOWN;

	/* A directory not read yet tells only that its own path is no directory. */
	directory = dircache_find(parent, parent_length);
	if (directory == NULL) {
		if (parent_length == 1U && parent[0] == '.')
			return DIRCACHE_UNKNOWN;
		kind = dircache_classify(parent, parent_length, error);
		if (kind == DIRCACHE_ABSENT)
			return DIRCACHE_ABSENT;

		/* Otherwise the name has to be asked of the system. */
		return DIRCACHE_UNKNOWN;
	}

	/*
	 * A directory that could not be opened tells about its names only when
	 * it is missing or not a directory; one that could not be read for
	 * want of permission may still be searched.
	 */
	if (directory->error != 0) {
		if (directory->error != ENOENT && directory->error != ENOTDIR)
			return DIRCACHE_UNKNOWN;
		*error = directory->error;
		return DIRCACHE_ABSENT;
	}

	/* Looks for the name in the listing. */
	for (index = 0; index < directory->count; index++) {
		if (strlen(directory->names[index].name) != name_length)
			continue;
		if (memcmp(directory->names[index].name, name, name_length) != 0)
			continue;

		/* A link, or a name of no known type, is resolved by the system. */
		if (directory->names[index].type == DT_DIR)
			return DIRCACHE_DIRECTORY;
		if (directory->names[index].type == DT_REG)
			return DIRCACHE_REGULAR;
		return DIRCACHE_UNKNOWN;
	}

	/* The listing was whole, so a name not in it does not exist. */
	*error = ENOENT;
	return DIRCACHE_ABSENT;
}

/* Opens a directory for glob from the cache, reading it on first use. */
static void *
dircache_opendir(
	const char *path)
{
	struct dircache_directory *directory;
	struct dircache_stream *stream;
	enum dircache_kind kind;
	size_t length;
	int error;

	/* Reads a directory not cached yet, unless the cache shows it cannot be one. */
	length = strlen(path);
	directory = dircache_find(path, length);
	if (directory == NULL) {
		error = 0;
		kind = dircache_classify(path, length, &error);
		if (kind == DIRCACHE_REGULAR) {
			directory = dircache_enter(path, length, ENOTDIR);
		} else if (kind == DIRCACHE_ABSENT) {
			directory = dircache_enter(path, length, error);
		} else {
			directory = dircache_enter(path, length, 0);
			dircache_read(directory);
		}
	}

	/* Fails as opendir did, or would have. */
	if (directory->error != 0) {
		errno = directory->error;
		return NULL;
	}

	/* Starts a reading at the first name. */
	stream = make_malloc(sizeof(*stream));
	memset(stream, 0, sizeof(*stream));
	stream->directory = directory;
	stream->index = 0;

	/* Succeeded: the reading, which glob hands back to gl_readdir. */
	return stream;
}

/* Returns the next name of a cached directory to glob, or NULL at the end. */
static struct dirent *
dircache_readdir(
	void *stream)
{
	struct dircache_stream *reading;
	const struct dircache_name *name;

	/* Ends after the last name. */
	reading = stream;
	if (reading->index >= reading->directory->count)
		return NULL;

	/* Fills the entry with the next name, which came from readdir and so fits. */
	name = &reading->directory->names[reading->index];
	reading->index++;
	reading->entry.d_ino = name->inode;
	reading->entry.d_type = name->type;
	strcpy(reading->entry.d_name, name->name);

	/* Succeeded: the entry, valid until the next call. */
	return &reading->entry;
}

/* Ends glob's reading of a cached directory; the directory stays cached. */
static void
dircache_closedir(
	void *stream)
{
	/* Only the reading is freed. */
	free(stream);
}

/* Stats a path for glob, from the cache when it can tell, else the system. */
static int
dircache_stat(
	const char *path,
	struct stat *status)
{
	enum dircache_kind kind;
	int error;

	/* Asks the cache first. */
	error = 0;
	kind = dircache_classify(path, strlen(path), &error);

	/* Fails as stat would for a path the cache shows is not there. */
	if (kind == DIRCACHE_ABSENT) {
		errno = error;
		return -1;
	}

	/* A directory needs no more than its type, since glob asks only that. */
	if (kind == DIRCACHE_DIRECTORY) {
		memset(status, 0, sizeof(*status));
		status->st_mode = S_IFDIR;
		return 0;
	}

	/* Nor does a regular file. */
	if (kind == DIRCACHE_REGULAR) {
		memset(status, 0, sizeof(*status));
		status->st_mode = S_IFREG;
		return 0;
	}

	/* Succeeded or failed as the system says, for what the cache cannot tell. */
	error = stat(path, status);
	if (error != 0)
		return -1;

	/* Succeeded: the system's answer. */
	return 0;
}
