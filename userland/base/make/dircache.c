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
 * names and their types, sorted so that a name is found by a binary search.
 * The names also answer the stat glob makes of each match, and the opening
 * of a name that the listing already shows is not a directory, without
 * asking the system again.
 *
 * What make itself does not change stays as it was read only until make
 * starts or reaps a command, touches a file for -t, or writes one for
 * $(file): each of those forgets the whole cache, so a pattern expanded
 * after a recipe sees what the recipe made.
 */

#include "make.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The number of hash chains of the directory cache. */
#define DIRCACHE_HASH_SIZE 1024

/* What the cache knows of a path without asking the system. */
enum dircache_kind {
	DIRCACHE_UNKNOWN,
	DIRCACHE_ABSENT,
	DIRCACHE_DIRECTORY,
	DIRCACHE_REGULAR
};

/*
 * What the cache tells of a path besides its kind: the errno stat would
 * give for DIRCACHE_ABSENT, and the file serial number readdir gave for
 * DIRCACHE_DIRECTORY and DIRCACHE_REGULAR.
 */
struct dircache_answer {
	int error;
	ino_t inode;
};

/* One name of a cached directory, with what readdir said about it. */
struct dircache_name {
	char *name;
	size_t length;
	ino_t inode;
	unsigned char type;
};

/* A name to look for in a cached directory, which need not end in a null. */
struct dircache_key {
	const char *name;
	size_t length;
};

/*
 * One directory as make last read it, under the exact text glob opened it
 * by.  A directory that could not be opened is kept too, with the error,
 * so that a name tried again fails again at once.  The names are in the
 * order of strcmp.  searchable is whether the names can be reached through
 * the directory at all (its search permission); complete is whether
 * readdir reached the end, so that a name not listed does not exist.  An
 * entry lives until the next dircache_flush().
 */
struct dircache_directory {
	struct dircache_directory *next;
	char *path;
	size_t length;
	unsigned long hash;
	int error;
	int searchable;
	int complete;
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
static struct dircache_directory *dircache_find(const char *path, size_t length, unsigned long hash);
static struct dircache_directory *dircache_enter(const char *path, size_t length, unsigned long hash);
static void dircache_read(struct dircache_directory *directory);
static int dircache_compare(const char *left, size_t left_length, const char *right, size_t right_length);
static int dircache_order_names(const void *left, const void *right);
static int dircache_search_name(const void *key, const void *element);
static const struct dircache_name *dircache_lookup(const struct dircache_directory *directory, const char *name, size_t name_length);
static enum dircache_kind dircache_classify(const char *path, size_t length, struct dircache_answer *answer);
static enum dircache_kind dircache_classify_name(const char *parent, size_t parent_length, const char *name, size_t name_length, struct dircache_answer *answer);
static void *dircache_opendir(const char *path);
static struct dirent *dircache_readdir(void *stream);
static void dircache_closedir(void *stream);
static int dircache_stat(const char *path, struct stat *status);
#if defined(__GLIBC__) && !defined(_GNU_SOURCE)
static void *dircache_glob_readdir(void *stream);
static int dircache_glob_lstat(const char *path, void *status);
static int dircache_glob_stat(const char *path, void *status);
#endif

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
	found->gl_closedir = dircache_closedir;
#if defined(__GLIBC__) && !defined(_GNU_SOURCE)
	found->gl_readdir = dircache_glob_readdir;
	found->gl_lstat = dircache_glob_lstat;
	found->gl_stat = dircache_glob_stat;
#else
	found->gl_readdir = dircache_readdir;
	found->gl_lstat = lstat;
	found->gl_stat = dircache_stat;
#endif
}

/*
 * Forgets every cached directory.
 *
 * Called whenever something outside the cache may have changed the files:
 * a command started or ended, make touched a target, or $(file) wrote one.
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
	size_t length,
	unsigned long hash)
{
	struct dircache_directory *directory;

	/* Looks along the chain of the path's hash, comparing the cheap parts first. */
	for (directory = dircache_chains[hash % DIRCACHE_HASH_SIZE];
	     directory != NULL;
	     directory = directory->next) {
		if (directory->hash != hash || directory->length != length)
			continue;
		if (memcmp(directory->path, path, length) == 0)
			return directory;
	}

	/* Not cached. */
	return NULL;
}

/* Adds a directory not read yet under a path. */
static struct dircache_directory *
dircache_enter(
	const char *path,
	size_t length,
	unsigned long hash)
{
	struct dircache_directory *directory;

	/* Allocates the entry and its path. */
	directory = make_malloc(sizeof(*directory));
	memset(directory, 0, sizeof(*directory));
	directory->path = make_strndup(path, length);
	directory->length = length;
	directory->hash = hash;

	/* Links it at the head of its chain. */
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

	/*
	 * A directory that can be read but not searched lists names that a
	 * stat through it cannot reach, so its names are left to the system.
	 * make is not set-user-ID, so the real IDs that access checks are the
	 * ones stat uses.
	 */
	directory->searchable = access(directory->path, X_OK) == 0;

	/* Keeps each name and its type, growing the array in steps. */
	capacity = 0;
	directory->complete = 1;
	for (;;) {
		/* Tells the end of the names from a failure to read them. */
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			if (errno != 0)
				directory->complete = 0;
			break;
		}

		/* Grows the array when it is full. */
		if (directory->count == capacity) {
			capacity = capacity == 0U ? 16U : capacity * 2U;
			grown = make_realloc(directory->names, capacity * sizeof(*grown));
			directory->names = grown;
		}

		/* Copies the name, which readdir overwrites next time. */
		directory->names[directory->count].length = strlen(entry->d_name);
		directory->names[directory->count].name = make_strndup(entry->d_name, directory->names[directory->count].length);
		directory->names[directory->count].inode = entry->d_ino;
		directory->names[directory->count].type = entry->d_type;
		directory->count++;
	}

	/* The names are kept; the stream is not needed. */
	(void)closedir(stream);

	/* Sorts the names for the binary search; glob sorts what it finds itself. */
	if (directory->count > 1U)
		qsort(directory->names, directory->count, sizeof(*directory->names), dircache_order_names);
}

/*
 * Orders two names of known lengths as strcmp orders them: by their bytes
 * as unsigned char, and a name before any longer one it begins.
 */
static int
dircache_compare(
	const char *left,
	size_t left_length,
	const char *right,
	size_t right_length)
{
	size_t shorter;
	int order;

	/* Compares the bytes both names have. */
	shorter = left_length < right_length ? left_length : right_length;
	order = memcmp(left, right, shorter);
	if (order != 0)
		return order;

	/* The shorter name of two that agree so far comes first. */
	if (left_length < right_length)
		return -1;
	if (left_length > right_length)
		return 1;

	/* The same name. */
	return 0;
}

/* Orders two names of a directory for qsort. */
static int
dircache_order_names(
	const void *left,
	const void *right)
{
	const struct dircache_name *left_name;
	const struct dircache_name *right_name;

	/* Compares the names by their text. */
	left_name = left;
	right_name = right;
	return dircache_compare(left_name->name, left_name->length, right_name->name, right_name->length);
}

/* Orders a name looked for against a name of a directory, for bsearch. */
static int
dircache_search_name(
	const void *key,
	const void *element)
{
	const struct dircache_key *wanted;
	const struct dircache_name *name;

	/* Compares the name looked for with the listed one. */
	wanted = key;
	name = element;
	return dircache_compare(wanted->name, wanted->length, name->name, name->length);
}

/* Finds a name in the sorted names of a cached directory, or NULL. */
static const struct dircache_name *
dircache_lookup(
	const struct dircache_directory *directory,
	const char *name,
	size_t name_length)
{
	struct dircache_key key;

	/* An empty directory has nothing to search. */
	if (directory->count == 0U)
		return NULL;

	/* Searches the names, which dircache_read() sorted. */
	key.name = name;
	key.length = name_length;
	return bsearch(&key, directory->names, directory->count, sizeof(*directory->names), dircache_search_name);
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
	struct dircache_answer *answer)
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
		kind = dircache_classify_name(".", 1, path, end, answer);
	} else {
		kind = dircache_classify_name(path, name_start, path + name_start, end - name_start, answer);
	}

	/* A regular file named with a trailing slash is not a directory. */
	if (slash && kind == DIRCACHE_REGULAR) {
		answer->error = ENOTDIR;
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
	struct dircache_answer *answer)
{
	const struct dircache_directory *directory;
	const struct dircache_name *found;
	enum dircache_kind kind;

	/* Dot-dot may leave through a link; the system resolves it. */
	if (name_length == 2U && name[0] == '.' && name[1] == '.')
		return DIRCACHE_UNKNOWN;

	/*
	 * A directory that could not be opened tells about its names only when
	 * it is missing or not a directory; one that could not be read for
	 * want of permission may still be searched.
	 */
	directory = dircache_find(parent, parent_length, dircache_hash(parent, parent_length));
	if (directory != NULL && directory->error != 0) {
		if (directory->error != ENOENT && directory->error != ENOTDIR)
			return DIRCACHE_UNKNOWN;
		answer->error = directory->error;
		return DIRCACHE_ABSENT;
	}

	/* Nothing reached through a directory that cannot be searched is known. */
	if (directory != NULL && !directory->searchable)
		return DIRCACHE_UNKNOWN;

	/* A dot is the directory itself. */
	if (name_length == 1U && name[0] == '.') {
		/* Read and searchable, so a directory, which lists itself as dot. */
		if (directory != NULL) {
			found = dircache_lookup(directory, name, name_length);
			answer->inode = found != NULL ? found->inode : 0;
			return DIRCACHE_DIRECTORY;
		}

		/*
		 * Not read: its own parent may show it is not there or not a
		 * directory, but not whether it can be searched.
		 */
		if (parent_length == 1U && parent[0] == '.')
			return DIRCACHE_UNKNOWN;
		kind = dircache_classify(parent, parent_length, answer);
		if (kind == DIRCACHE_REGULAR) {
			answer->error = ENOTDIR;
			return DIRCACHE_ABSENT;
		}
		if (kind == DIRCACHE_ABSENT)
			return DIRCACHE_ABSENT;
		return DIRCACHE_UNKNOWN;
	}

	/* A directory not read yet tells only that its own path is no directory. */
	if (directory == NULL) {
		if (parent_length == 1U && parent[0] == '.')
			return DIRCACHE_UNKNOWN;
		kind = dircache_classify(parent, parent_length, answer);
		if (kind == DIRCACHE_ABSENT)
			return DIRCACHE_ABSENT;

		/* Otherwise the name has to be asked of the system. */
		return DIRCACHE_UNKNOWN;
	}

	/* Looks for the name in the listing. */
	found = dircache_lookup(directory, name, name_length);
	if (found != NULL) {
		/* A link, or a name of no known type, is resolved by the system. */
		answer->inode = found->inode;
		if (found->type == DT_DIR)
			return DIRCACHE_DIRECTORY;
		if (found->type == DT_REG)
			return DIRCACHE_REGULAR;
		return DIRCACHE_UNKNOWN;
	}

	/* Only a whole listing shows that a name not in it does not exist. */
	if (!directory->complete)
		return DIRCACHE_UNKNOWN;
	answer->error = ENOENT;
	return DIRCACHE_ABSENT;
}

/* Opens a directory for glob from the cache, reading it on first use. */
static void *
dircache_opendir(
	const char *path)
{
	struct dircache_directory *directory;
	struct dircache_stream *stream;
	struct dircache_answer answer;
	enum dircache_kind kind;
	unsigned long hash;
	size_t length;

	/* Reads a directory not cached yet, unless the cache shows it cannot be one. */
	length = strlen(path);
	hash = dircache_hash(path, length);
	directory = dircache_find(path, length, hash);
	if (directory == NULL) {
		/* Fails at once, keeping nothing, for a path known not to be a directory. */
		answer.error = 0;
		answer.inode = 0;
		kind = dircache_classify(path, length, &answer);
		if (kind == DIRCACHE_REGULAR) {
			errno = ENOTDIR;
			return NULL;
		}
		if (kind == DIRCACHE_ABSENT) {
			errno = answer.error;
			return NULL;
		}

		/* Otherwise reads it, or keeps why it could not be read. */
		directory = dircache_enter(path, length, hash);
		dircache_read(directory);
	}

	/* Fails as opendir did. */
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
	memcpy(reading->entry.d_name, name->name, name->length + 1U);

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

/*
 * Stats a path for glob, from the cache when it can tell, else the system.
 *
 * An answer from the cache fills only st_mode with the file type, and
 * st_ino with the serial number readdir gave (which, at a mount point, is
 * that of the directory mounted over); every other member is zero.  That
 * is enough because the glob of the libc looks at nothing but S_ISDIR of
 * what gl_stat returns.  A glob that came to use more, such as st_dev and
 * st_ino to find loops, would need the cache to answer only through the
 * system.
 */
static int
dircache_stat(
	const char *path,
	struct stat *status)
{
	struct dircache_answer answer;
	enum dircache_kind kind;
	int error;

	/* Asks the cache first. */
	answer.error = 0;
	answer.inode = 0;
	kind = dircache_classify(path, strlen(path), &answer);

	/* Fails as stat would for a path the cache shows is not there. */
	if (kind == DIRCACHE_ABSENT) {
		errno = answer.error;
		return -1;
	}

	/* A directory needs no more than its type and serial number. */
	if (kind == DIRCACHE_DIRECTORY) {
		memset(status, 0, sizeof(*status));
		status->st_mode = S_IFDIR;
		status->st_ino = answer.inode;
		return 0;
	}

	/* Nor does a regular file. */
	if (kind == DIRCACHE_REGULAR) {
		memset(status, 0, sizeof(*status));
		status->st_mode = S_IFREG;
		status->st_ino = answer.inode;
		return 0;
	}

	/* Succeeded or failed as the system says, for what the cache cannot tell. */
	error = stat(path, status);
	if (error != 0)
		return -1;

	/* Succeeded: the system's answer. */
	return 0;
}

#if defined(__GLIBC__) && !defined(_GNU_SOURCE)
/* Adapts dircache_readdir to glibc's non-GNU glob_t callback signature. */
static void *
dircache_glob_readdir(
	void *stream)
{
	struct dirent *entry;

	/* Reads the next entry from the cached directory stream. */
	entry = dircache_readdir(stream);

	/* Succeeded: returns the entry pointer (or NULL at end). */
	return entry;
}

/* Adapts lstat to glibc's non-GNU glob_t callback signature. */
static int
dircache_glob_lstat(
	const char *path,
	void *status)
{
	int error;

	/* Queries the path without following a trailing symlink. */
	error = lstat(path, (struct stat *)status);
	if (error != 0)
		return -1;

	/* Succeeded: status holds the lstat result. */
	return 0;
}

/* Adapts dircache_stat to glibc's non-GNU glob_t callback signature. */
static int
dircache_glob_stat(
	const char *path,
	void *status)
{
	int error;

	/* Queries the path through the directory cache. */
	error = dircache_stat(path, (struct stat *)status);
	if (error != 0)
		return -1;

	/* Succeeded: status holds the stat result. */
	return 0;
}
#endif
