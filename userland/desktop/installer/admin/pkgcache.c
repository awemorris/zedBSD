/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The package cache of the new root (pkgcache.h): the files sysinst downloaded
 * are unlinked once the packages are installed.  The walk is bounded (a
 * cache has a directory an architecture and a few files in each), looks at
 * each name without following a symbolic link, and unlinks a regular file
 * only; anything else is left where it is.  An error is logged and counted,
 * and the walk goes on with the next name.
 */

#include "pkgcache.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

/* The longest path of the cache that is looked at. */
#define PKGCACHE_PATH_MAX	1024U

static int pkgcache_clean_directory(const char *directory, unsigned *removed);
static int pkgcache_clean_pass(const char *directory, unsigned *removed);

/*
 * Unlinks the downloaded files of a package cache.
 *
 * Every regular file directly in a directory of the cache is unlinked and
 * counted in removed.  Returns 0 when the cache was cleaned or is not
 * there, or the first errno value that stopped a file from being
 * unlinked, after logging each one; the caller may go on either way.
 */
int
pkgcache_clean(
	const char *cache,
	unsigned *removed)
{
	char path[PKGCACHE_PATH_MAX];
	struct dirent *entry;
	struct stat status;
	DIR *directory;
	unsigned looked;
	int first_error;
	int written;
	int error;

	/* Nothing is removed yet. */
	*removed = 0;
	first_error = 0;

	/* Opens the cache; a root without one has nothing to clean. */
	directory = opendir(cache);
	if (directory == NULL) {
		error = errno;
		if (error == ENOENT)
			return 0;
		syslog(LOG_WARNING, "package cache %s: %s", cache, strerror(error));
		return error;
	}

	/* Walks the directories of the cache, one an architecture. */
	looked = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* Passes over the names of the directory itself and its parent. */
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;

		/* Stops at too many names; a cache has a few. */
		looked++;
		if (looked > PKGCACHE_DIRECTORIES_MAX) {
			syslog(LOG_WARNING, "package cache %s: too many entries, the rest is kept", cache);
			break;
		}

		/* Names the entry. */
		written = snprintf(path, sizeof(path), "%s/%s", cache, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path)) {
			syslog(LOG_WARNING, "package cache %s: a name is too long", cache);
			if (first_error == 0)
				first_error = ENAMETOOLONG;
			continue;
		}

		/* Looks at the entry itself, not at what a link points to. */
		error = lstat(path, &status);
		if (error != 0) {
			error = errno;
			syslog(LOG_WARNING, "package cache %s: %s", path, strerror(error));
			if (first_error == 0)
				first_error = error;
			continue;
		}

		/* Cleans a directory; a file or a link directly in the cache is not sysinst's download. */
		if (S_ISDIR(status.st_mode)) {
			error = pkgcache_clean_directory(path, removed);
			if (error != 0 && first_error == 0)
				first_error = error;
		}
	}
	closedir(directory);

	/* Succeeded, or the first error that was logged. */
	return first_error;
}

/*
 * Unlinks the regular files directly in one directory of the cache, and
 * adds their number to removed.
 *
 * A directory read while its names are being unlinked may skip a name, so
 * the directory is read again until a pass unlinks nothing (a few times
 * at most).  Returns 0, or the first errno value of a name that could not
 * be looked at or unlinked, after logging each.
 */
static int
pkgcache_clean_directory(
	const char *directory,
	unsigned *removed)
{
	unsigned before;
	unsigned pass;
	int first_error;
	int error;

	/* Reads the directory again after each pass that unlinked something. */
	first_error = 0;
	for (pass = 0; pass < PKGCACHE_PASSES_MAX; pass++) {
		before = *removed;
		error = pkgcache_clean_pass(directory, removed);
		if (error != 0 && first_error == 0)
			first_error = error;
		if (*removed == before)
			break;
	}

	/* Succeeded, or the first error that was logged. */
	return first_error;
}

/* Reads one directory of the cache once and unlinks its regular files. */
static int
pkgcache_clean_pass(
	const char *directory,
	unsigned *removed)
{
	char path[PKGCACHE_PATH_MAX];
	struct dirent *entry;
	struct stat status;
	DIR *stream;
	unsigned looked;
	int first_error;
	int written;
	int error;

	/* Opens the directory. */
	stream = opendir(directory);
	if (stream == NULL) {
		error = errno;
		syslog(LOG_WARNING, "package cache %s: %s", directory, strerror(error));
		return error;
	}

	/* Goes through the names. */
	first_error = 0;
	looked = 0;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;

		/* Passes over the names of the directory itself and its parent. */
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;

		/* Stops at too many names. */
		looked++;
		if (looked > PKGCACHE_ENTRIES_MAX) {
			syslog(LOG_WARNING, "package cache %s: too many entries, the rest is kept", directory);
			break;
		}

		/* Names the file. */
		written = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path)) {
			syslog(LOG_WARNING, "package cache %s: a name is too long", directory);
			if (first_error == 0)
				first_error = ENAMETOOLONG;
			continue;
		}

		/* Looks at the name itself, not at what a link points to. */
		error = lstat(path, &status);
		if (error != 0) {
			error = errno;
			syslog(LOG_WARNING, "package cache %s: %s", path, strerror(error));
			if (first_error == 0)
				first_error = error;
			continue;
		}

		/* Keeps what is not a regular file: a directory, a link or a device is not sysinst's download. */
		if (!S_ISREG(status.st_mode))
			continue;

		/* Unlinks the downloaded file. */
		error = unlink(path);
		if (error != 0) {
			error = errno;
			syslog(LOG_WARNING, "package cache %s: cannot remove: %s", path, strerror(error));
			if (first_error == 0)
				first_error = error;
			continue;
		}
		(*removed)++;
	}
	closedir(stream);

	/* Succeeded, or the first error that was logged. */
	return first_error;
}
