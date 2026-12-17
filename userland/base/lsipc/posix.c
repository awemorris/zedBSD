/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of lsipc that do not read the System V tables: the USE% text
 * and the POSIX objects of /dev/shm (lsipc.h is the specification).
 */

#include "userland/base/lsipc/lsipc.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * The first value that lsipc_use_percent does not calculate with: 2^48.
 * Below it, used x 10000 stays under 2^62 and nothing overflows.
 */
#define USE_PERCENT_BOUND	((uint64_t)1 << 48)

/* The prefix of a file of /dev/shm that is a named semaphore, and its length. */
#define SEMAPHORE_PREFIX	"sem."
#define SEMAPHORE_PREFIX_LENGTH	4U

/* How many objects the array of a scan holds before the first growth. */
#define SCAN_FIRST_CAPACITY	16U

static int compare_objects(const void *left, const void *right);
static int add_object(struct lsipc_posix_object **objects, size_t *count, size_t *capacity, const struct lsipc_posix_object *object);
static void fill_object(struct lsipc_posix_object *object, unsigned int kind, const char *name, const struct stat *status);

/*
 * Writes how much of a limit is used, as the USE% column shows it.
 */
int
lsipc_use_percent(
	uint64_t used,
	uint64_t limit,
	char *text,
	size_t size)
{
	char buffer[LSIPC_PERCENT_TEXT_MAX];
	uint64_t hundredths;
	int length;

	/* Refuses a buffer that cannot hold even an empty text. */
	if (text == NULL || size == 0)
		return EINVAL;

	/* Starts with an empty text, which stays when the result does not fit. */
	text[0] = '\0';

	/* Gives "-" when there is no limit to measure against or a number is too large. */
	if (limit == 0 || used >= USE_PERCENT_BOUND || limit >= USE_PERCENT_BOUND) {
		buffer[0] = '-';
		buffer[1] = '\0';
		length = 1;
	} else {
		/*
		 * Rounds half up to the hundredth of a percent: used x 100 / limit
		 * in hundredths is used x 10000 / limit, and adding half of the
		 * limit before the division makes the cut round up at the half.
		 */
		hundredths = (used * 10000U + limit / 2U) / limit;

		/* Writes the whole part, a point, two decimals and the sign. */
		length = snprintf(buffer, sizeof(buffer), "%llu.%02llu%%",
				  (unsigned long long)(hundredths / 100U),
				  (unsigned long long)(hundredths % 100U));
		if (length < 0 || (size_t)length >= sizeof(buffer))
			return ENOBUFS;
	}

	/* Refuses a buffer too small for the text and its NUL. */
	if ((size_t)length >= size)
		return ENOBUFS;

	/* Hands the text to the caller. */
	memcpy(text, buffer, (size_t)length + 1U);

	/* Succeeded: the text is written. */
	return 0;
}

/*
 * Tells what a file of /dev/shm is and gives the object's name.
 */
unsigned int
lsipc_posix_classify(
	const char *entry,
	char *name,
	size_t size)
{
	const char *base;
	unsigned int kind;
	size_t length;
	int same;

	/* Refuses the arguments that cannot be answered. */
	if (entry == NULL || name == NULL || size == 0)
		return LSIPC_POSIX_NONE;

	/* Starts with an empty name, which stays when the entry is no object. */
	name[0] = '\0';

	/* Refuses the empty name. */
	if (entry[0] == '\0')
		return LSIPC_POSIX_NONE;

	/* Refuses the entry of the directory itself. */
	same = strcmp(entry, ".");
	if (same == 0)
		return LSIPC_POSIX_NONE;

	/* Refuses the entry of the parent directory. */
	same = strcmp(entry, "..");
	if (same == 0)
		return LSIPC_POSIX_NONE;

	/* Tells a named semaphore, "sem." and at least one more byte, from a shared memory object. */
	base = entry;
	kind = LSIPC_POSIX_SHM;
	same = strncmp(entry, SEMAPHORE_PREFIX, SEMAPHORE_PREFIX_LENGTH);
	if (same == 0) {
		base = entry + SEMAPHORE_PREFIX_LENGTH;
		kind = LSIPC_POSIX_SEM;

		/* The prefix alone names nothing. */
		if (base[0] == '\0')
			return LSIPC_POSIX_NONE;
	}

	/* Refuses a name that does not fit with its "/" and its NUL. */
	length = strlen(base);
	if (length + 2U > size)
		return LSIPC_POSIX_NONE;

	/* Writes the name as shm_open and sem_open take it. */
	name[0] = '/';
	memcpy(name + 1, base, length + 1U);

	/* Succeeded: the kind of the object. */
	return kind;
}

/*
 * Lists the POSIX objects of a directory.
 */
int
lsipc_posix_scan(
	const char *directory,
	struct lsipc_posix_object **objects,
	size_t *count)
{
	DIR *stream;
	struct dirent *entry;
	struct stat status;
	struct lsipc_posix_object *found;
	struct lsipc_posix_object object;
	char path[PATH_MAX];
	char name[LSIPC_POSIX_NAME_MAX];
	unsigned int kind;
	size_t found_count;
	size_t capacity;
	int length;
	int looked;
	int error;
	int read_error;

	/* Refuses a missing argument. */
	if (directory == NULL || objects == NULL || count == NULL)
		return EINVAL;

	/* Starts with an empty list, which stays when the directory has no object. */
	*objects = NULL;
	*count = 0;

	/* Opens the directory; a system without it simply shows nothing. */
	stream = opendir(directory);
	if (stream == NULL) {
		/* Reports why the directory could not be opened. */
		error = errno;
		return error;
	}

	/* Starts the array of objects found. */
	found = NULL;
	found_count = 0;
	capacity = 0;
	error = 0;

	/* Looks at each entry of the directory, keeping the regular files that are objects. */
	errno = 0;
	for (entry = readdir(stream);
	     entry != NULL;
	     entry = readdir(stream)) {
		/* Skips what is not an object. */
		kind = lsipc_posix_classify(entry->d_name, name, sizeof(name));
		if (kind == LSIPC_POSIX_NONE) {
			errno = 0;
			continue;
		}

		/* Builds the path of the file, skipping one that does not fit. */
		length = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(path)) {
			errno = 0;
			continue;
		}

		/* Looks at the file itself, skipping one that vanished or cannot be looked at (the list is best effort). */
		looked = lstat(path, &status);
		if (looked != 0) {
			errno = 0;
			continue;
		}

		/* Keeps regular files only: a directory or a symbolic link is no object. */
		if (!S_ISREG(status.st_mode)) {
			errno = 0;
			continue;
		}

		/* Keeps the object. */
		fill_object(&object, kind, name, &status);
		error = add_object(&found, &found_count, &capacity, &object);
		if (error != 0)
			break;

		errno = 0;
	}

	/* Tells the end of the directory from an error of the read. */
	read_error = errno;
	(void)closedir(stream);
	if (error == 0 && read_error != 0)
		error = read_error;

	/* Gives nothing back when the scan failed. */
	if (error != 0) {
		free(found);
		return error;
	}

	/* Puts shared memory first and the names in byte order. */
	if (found_count > 1U)
		qsort(found, found_count, sizeof(found[0]), compare_objects);

	/* Hands the list to the caller. */
	*objects = found;
	*count = found_count;

	/* Succeeded: the objects are listed. */
	return 0;
}

/*
 * Orders two objects by kind and then by name in byte order.
 */
static int
compare_objects(
	const void *left,
	const void *right)
{
	const struct lsipc_posix_object *left_object;
	const struct lsipc_posix_object *right_object;
	int order;

	/* Reads the two objects. */
	left_object = (const struct lsipc_posix_object *)left;
	right_object = (const struct lsipc_posix_object *)right;

	/* Puts the smaller kind first. */
	if (left_object->kind < right_object->kind)
		return -1;
	if (left_object->kind > right_object->kind)
		return 1;

	/* Orders the same kind by name. */
	order = strcmp(left_object->name, right_object->name);

	/* Reports the order of the names. */
	return order;
}

/*
 * Appends an object to the array, growing it when it is full.
 */
static int
add_object(
	struct lsipc_posix_object **objects,
	size_t *count,
	size_t *capacity,
	const struct lsipc_posix_object *object)
{
	struct lsipc_posix_object *grown;
	size_t new_capacity;

	/* Grows the array by doubling when it is full. */
	if (*count == *capacity) {
		new_capacity = *capacity * 2U;
		if (*capacity == 0)
			new_capacity = SCAN_FIRST_CAPACITY;

		grown = realloc(*objects, new_capacity * sizeof((*objects)[0]));
		if (grown == NULL)
			return ENOMEM;

		*objects = grown;
		*capacity = new_capacity;
	}

	/* Stores the object after the earlier ones. */
	(*objects)[*count] = *object;
	*count = *count + 1U;

	/* Succeeded: the object is in the array. */
	return 0;
}

/*
 * Fills an object from its kind, its name and what lstat said of its file.
 */
static void
fill_object(
	struct lsipc_posix_object *object,
	unsigned int kind,
	const char *name,
	const struct stat *status)
{
	size_t length;

	/* Clears the object so that unused bytes of the name are zero. */
	memset(object, 0, sizeof(*object));

	/* Records what the name says. */
	length = strlen(name);
	object->kind = kind;
	memcpy(object->name, name, length + 1U);

	/* Records what the file says. */
	object->size = (uint64_t)status->st_size;
	object->mode = (unsigned int)(status->st_mode & 0777U);
	object->uid = status->st_uid;
	object->gid = status->st_gid;
	object->mtime = (int64_t)status->st_mtime;
}
