/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A package's +MANIFEST, and the check of an installed package against it.
 *
 * +MANIFEST has one line a file, fields separated by TABs:
 *
 *   f PATH MODE SHA256      a regular file
 *   l PATH TARGET           a symbolic link
 *
 * PATH is absolute (from the root of the system the package is installed
 * in) and plain, and lies under the package's prefix.  MODE is the file's
 * permission bits, written in octal ("755") or as ls -l prints them
 * ("-rwxr-xr-x"), which is what the stage's script records.  A directory
 * has no line: the install makes the directories its files need.
 *
 * The parsed manifest is sorted by path, so that a path is found by
 * bisection and a path given twice is found by looking at neighbours.
 */

#include "pkg.h"

#include "../../desktop/installer/admin/index.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The most fields a line has. */
#define MANIFEST_FIELDS_MAX	4U

static int manifest_add_line(struct pkg_manifest *manifest, char **field, unsigned count, const char *prefix, unsigned number);
static int manifest_grow(struct pkg_manifest *manifest);
static int manifest_compare(const void *first, const void *second);
static unsigned manifest_verify_file(const char *name, const char *full, const struct pkg_entry *entry);
static unsigned manifest_verify_link(const char *name, const char *full, const struct pkg_entry *entry);
static void manifest_problem(const char *name, const char *path, const char *format, ...);


/*
 * Reads a +MANIFEST into a sorted manifest.
 *
 * prefix is the directory every path must lie under, or NULL to skip that
 * check.  The text is copied, so the caller keeps it.  Returns EINVAL,
 * after saying which line, for a line of another shape, a path that is not
 * plain or is outside the prefix, a mode or digest that cannot be read, or
 * a path given twice.
 */
int
manifest_parse(
	const char *text,
	size_t length,
	const char *prefix,
	struct pkg_manifest *manifest)
{
	char *line;
	char *newline;
	char *field[MANIFEST_FIELDS_MAX];
	char *tab;
	unsigned count;
	unsigned number;
	size_t i;
	int difference;
	int error;

	/* Starts with an empty manifest that owns a copy of the text. */
	memset(manifest, 0, sizeof(*manifest));
	manifest->text = malloc(length + 1U);
	if (manifest->text == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}
	memcpy(manifest->text, text, length);
	manifest->text[length] = '\0';

	/* Reads each line. */
	line = manifest->text;
	number = 0;
	while (*line != '\0') {
		newline = strchr(line, '\n');
		if (newline != NULL)
			*newline = '\0';
		number++;

		/* An empty line says nothing. */
		if (*line != '\0') {
			/* Cuts the line into its fields at the TABs. */
			count = 0;
			field[count] = line;
			count++;
			tab = strchr(line, '\t');
			while (tab != NULL && count < MANIFEST_FIELDS_MAX) {
				*tab = '\0';
				field[count] = tab + 1;
				count++;
				tab = strchr(tab + 1, '\t');
			}

			/* A line with more fields than any kind has is refused. */
			if (tab != NULL) {
				pkg_error("+MANIFEST: line %u: too many fields", number);
				manifest_free(manifest);
				return EINVAL;
			}

			/* Adds the entry the line describes. */
			error = manifest_add_line(manifest, field, count, prefix, number);
			if (error != 0) {
				manifest_free(manifest);
				return error;
			}
		}
		if (newline == NULL)
			break;
		line = newline + 1;
	}

	/* Puts the entries in order of their paths. */
	if (manifest->count > 1U)
		qsort(manifest->entry, manifest->count, sizeof(manifest->entry[0]), manifest_compare);

	/* A path given twice would be installed twice. */
	for (i = 1; i < manifest->count; i++) {
		difference = strcmp(manifest->entry[i - 1U].path, manifest->entry[i].path);
		if (difference == 0) {
			pkg_error("+MANIFEST: %s is listed twice", manifest->entry[i].path);
			manifest_free(manifest);
			return EINVAL;
		}
	}

	/* Succeeded: the manifest is read and sorted. */
	return 0;
}

/*
 * Frees a manifest and empties it.
 */
void
manifest_free(
	struct pkg_manifest *manifest)
{
	/* Frees the entries and the text their strings point into. */
	free(manifest->entry);
	free(manifest->text);
	memset(manifest, 0, sizeof(*manifest));
}

/*
 * Finds the entry of a path.
 *
 * Returns the entry, or NULL when the manifest does not list the path.
 */
const struct pkg_entry *
manifest_find(
	const struct pkg_manifest *manifest,
	const char *path)
{
	size_t low;
	size_t high;
	size_t middle;
	int difference;

	/* Bisects the sorted entries. */
	low = 0;
	high = manifest->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		difference = strcmp(path, manifest->entry[middle].path);
		if (difference == 0)
			return &manifest->entry[middle];
		if (difference < 0)
			high = middle;
		else
			low = middle + 1U;
	}

	/* The path is not listed. */
	return NULL;
}

/*
 * Reads a file's mode as a manifest writes it.
 *
 * It is up to four octal digits, or the ten characters ls -l prints for a
 * regular file (a dot, plus sign or at sign after them is allowed, which
 * some systems add).  The result is the permission bits, set-ID and sticky
 * bits included.  Returns EINVAL for anything else.
 */
int
manifest_mode_parse(
	const char *text,
	unsigned *mode)
{
	static const unsigned bits[3][3] = {
		{ 0400U, 0200U, 0100U },
		{ 0040U, 0020U, 0010U },
		{ 0004U, 0002U, 0001U }
	};
	static const unsigned special[3] = { 04000U, 02000U, 01000U };
	size_t length;
	size_t i;
	unsigned value;
	unsigned group;
	unsigned position;
	char character;

	/* The octal form. */
	length = strlen(text);
	if (length > 0U &&
	    text[0] >= '0' &&
	    text[0] <= '7') {
		if (length > 4U)
			return EINVAL;
		value = 0;
		for (i = 0; i < length; i++) {
			if (text[i] < '0' || text[i] > '7')
				return EINVAL;
			value = value * 8U + (unsigned)(text[i] - '0');
		}
		*mode = value;
		return 0;
	}

	/* The ls -l form: a dash for a regular file, then three groups of three. */
	if (length == 11U &&
	    (text[10] == '.' ||
	     text[10] == '+' ||
	     text[10] == '@'))
		length = 10U;
	if (length != 10U || text[0] != '-')
		return EINVAL;
	value = 0;
	for (group = 0; group < 3U; group++) {
		for (position = 0; position < 3U; position++) {
			character = text[1U + group * 3U + position];

			/* A dash is a bit not set. */
			if (character == '-')
				continue;

			/* The letter this position is written with. */
			if (position == 0U && character == 'r') {
				value |= bits[group][position];
			} else if (position == 1U && character == 'w') {
				value |= bits[group][position];
			} else if (position == 2U && character == 'x') {
				value |= bits[group][position];
			} else if (position == 2U &&
				   (character == 's' ||
				    character == 't')) {
				/* A set-ID or sticky bit over an execute bit that is set. */
				value |= bits[group][position];
				value |= special[group];
			} else if (position == 2U &&
				   (character == 'S' ||
				    character == 'T')) {
				/* The same over an execute bit that is not. */
				value |= special[group];
			} else {
				return EINVAL;
			}
		}
	}

	/* Reports the permission bits. */
	*mode = value;

	/* Succeeded: the mode is read. */
	return 0;
}

/*
 * Checks an installed package against its manifest.
 *
 * Each file's kind, mode and SHA-256, and each link's target, is compared
 * with the line.  A problem is written on the standard output, one line
 * naming the package and the path.  Returns how many problems were found.
 */
unsigned
manifest_verify(
	const struct pkg_conf *conf,
	const char *name,
	const struct pkg_manifest *manifest)
{
	char full[PKG_PATH_MAX];
	const struct pkg_entry *entry;
	size_t i;
	unsigned problems;
	int error;

	/* Checks each entry in turn. */
	problems = 0;
	for (i = 0; i < manifest->count; i++) {
		entry = &manifest->entry[i];

		/* Names the entry as it is on the disk, under the root. */
		error = pkg_join(full, sizeof(full), conf->root, entry->path);
		if (error != 0) {
			problems++;
			continue;
		}

		/* A file and a link have their own checks. */
		if (entry->kind == PKG_ENTRY_FILE)
			problems += manifest_verify_file(name, full, entry);
		else
			problems += manifest_verify_link(name, full, entry);
	}

	/* Reports how many problems there were. */
	return problems;
}

/* Reads one line's fields into the manifest as an entry. */
static int
manifest_add_line(
	struct pkg_manifest *manifest,
	char **field,
	unsigned count,
	const char *prefix,
	unsigned number)
{
	struct pkg_entry *entry;
	int under;
	int error;

	/* A line is of a kind with one letter. */
	if (field[0][0] == '\0' || field[0][1] != '\0') {
		pkg_error("+MANIFEST: line %u: unknown line kind", number);
		return EINVAL;
	}

	/* Makes room for the entry. */
	error = manifest_grow(manifest);
	if (error != 0)
		return error;
	entry = &manifest->entry[manifest->count];
	memset(entry, 0, sizeof(*entry));

	/* A file has four fields, a link three. */
	if (field[0][0] == 'f') {
		entry->kind = PKG_ENTRY_FILE;
		if (count != 4U) {
			pkg_error("+MANIFEST: line %u: a file line has four fields", number);
			return EINVAL;
		}
	} else if (field[0][0] == 'l') {
		entry->kind = PKG_ENTRY_LINK;
		if (count != 3U) {
			pkg_error("+MANIFEST: line %u: a link line has three fields", number);
			return EINVAL;
		}
	} else {
		pkg_error("+MANIFEST: line %u: unknown line kind '%s'", number, field[0]);
		return EINVAL;
	}

	/* The path is plain and below the prefix. */
	entry->path = field[1];
	error = pkg_path_plain(entry->path);
	if (error != 0) {
		pkg_error("+MANIFEST: line %u: bad path '%s'", number, entry->path);
		return EINVAL;
	}
	if (prefix != NULL) {
		under = pkg_path_under(entry->path, prefix);
		if (!under) {
			pkg_error("+MANIFEST: line %u: %s is outside %s", number, entry->path, prefix);
			return EINVAL;
		}
	}

	/* A link has a target. */
	if (entry->kind == PKG_ENTRY_LINK) {
		entry->target = field[2];
		if (entry->target[0] == '\0') {
			pkg_error("+MANIFEST: line %u: empty link target", number);
			return EINVAL;
		}
		manifest->count++;
		return 0;
	}

	/* A file has a mode and a digest. */
	error = manifest_mode_parse(field[2], &entry->mode);
	if (error != 0) {
		pkg_error("+MANIFEST: line %u: bad mode '%s'", number, field[2]);
		return EINVAL;
	}
	error = index_hex_digest(field[3], entry->digest);
	if (error != 0) {
		pkg_error("+MANIFEST: line %u: bad SHA-256", number);
		return EINVAL;
	}

	/* Succeeded: the entry is added. */
	manifest->count++;
	return 0;
}

/* Makes room in a manifest for one more entry. */
static int
manifest_grow(
	struct pkg_manifest *manifest)
{
	struct pkg_entry *bigger;
	size_t capacity;

	/* A manifest has a limit of entries. */
	if (manifest->count >= PKG_ENTRIES_MAX) {
		pkg_error("+MANIFEST: too many entries");
		return EFBIG;
	}

	/* A manifest with room needs nothing. */
	if (manifest->count < manifest->capacity)
		return 0;

	/* Doubles the room, starting from 64 entries. */
	capacity = manifest->capacity * 2U;
	if (capacity == 0U)
		capacity = 64U;
	bigger = realloc(manifest->entry, capacity * sizeof(manifest->entry[0]));
	if (bigger == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}
	manifest->entry = bigger;
	manifest->capacity = capacity;

	/* Succeeded: the manifest has room. */
	return 0;
}

/* Orders two entries by path for qsort. */
static int
manifest_compare(
	const void *first,
	const void *second)
{
	const struct pkg_entry *left;
	const struct pkg_entry *right;
	int difference;

	/* Compares the paths. */
	left = first;
	right = second;
	difference = strcmp(left->path, right->path);

	/* Reports their order. */
	return difference;
}

/* Checks one installed file against its line; returns how many problems there are (0 or 1). */
static unsigned
manifest_verify_file(
	const char *name,
	const char *full,
	const struct pkg_entry *entry)
{
	struct stat status;
	uint8_t digest[32];
	unsigned mode;
	int difference;
	int error;

	/* Looks at the path, not at what a link there points to. */
	error = lstat(full, &status);
	if (error != 0) {
		manifest_problem(name, entry->path, "%s", strerror(errno));
		return 1;
	}

	/* It has to be a regular file. */
	if (!S_ISREG(status.st_mode)) {
		manifest_problem(name, entry->path, "not a regular file");
		return 1;
	}

	/* Its permission bits have to be the recorded ones. */
	mode = (unsigned)status.st_mode & 07777U;
	if (mode != entry->mode) {
		manifest_problem(name, entry->path, "mode is %04o, expected %04o", mode, entry->mode);
		return 1;
	}

	/* Its contents have to be the recorded ones. */
	error = pkg_sha256_file(full, digest);
	if (error != 0) {
		manifest_problem(name, entry->path, "%s", strerror(error));
		return 1;
	}
	difference = memcmp(digest, entry->digest, sizeof(digest));
	if (difference != 0) {
		manifest_problem(name, entry->path, "checksum differs");
		return 1;
	}

	/* No problem was found. */
	return 0;
}

/* Checks one installed link against its line; returns how many problems there are (0 or 1). */
static unsigned
manifest_verify_link(
	const char *name,
	const char *full,
	const struct pkg_entry *entry)
{
	char target[PKG_PATH_MAX];
	struct stat status;
	ssize_t length;
	int difference;
	int error;

	/* Looks at the path, not at what it points to. */
	error = lstat(full, &status);
	if (error != 0) {
		manifest_problem(name, entry->path, "%s", strerror(errno));
		return 1;
	}

	/* It has to be a symbolic link. */
	if (!S_ISLNK(status.st_mode)) {
		manifest_problem(name, entry->path, "not a symbolic link");
		return 1;
	}

	/* Reads where it points. */
	length = readlink(full, target, sizeof(target) - 1U);
	if (length < 0) {
		manifest_problem(name, entry->path, "%s", strerror(errno));
		return 1;
	}
	target[length] = '\0';

	/* It has to point where the manifest says. */
	difference = strcmp(target, entry->target);
	if (difference != 0) {
		manifest_problem(name, entry->path, "points to %s, expected %s", target, entry->target);
		return 1;
	}

	/* No problem was found. */
	return 0;
}

/* Writes one verification problem on the standard output. */
static void
manifest_problem(
	const char *name,
	const char *path,
	const char *format,
	...)
{
	va_list arguments;

	/* Writes the package and the path, then what is wrong. */
	printf("%s: %s: ", name, path);
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	putchar('\n');
}
