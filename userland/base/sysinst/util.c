/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The package tool's small helpers: messages, whole-file reads and writes,
 * SHA-256 of a file, path checks, directory making and removal, and lists
 * of names.
 *
 * A path that comes from a package (a manifest line, an archive member) is
 * checked by pkg_path_plain before it is joined to the root: it must be
 * absolute and have no empty, "." or ".." component, so that nothing a
 * package names can leave the root.
 */

#include "pkg.h"

#include "userland/base/common/sha256.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* How much of a file one read asks for. */
#define PKG_READ_CHUNK		8192U

static int pkg_remove_tree_depth(const char *path, unsigned depth);
static int pkg_names_grow(struct pkg_names *names);
static int pkg_names_compare(const void *first, const void *second);

/*
 * Writes an error message on the standard error stream.
 *
 * The message is one line, led by the tool's name.
 */
void
pkg_error(
	const char *format,
	...)
{
	va_list arguments;

	/* Writes the tool's name, then the message. */
	fputs("sysinst: ", stderr);
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
}

/*
 * Writes a warning on the standard error stream.
 *
 * A warning is about something the command went on past.
 */
void
pkg_warning(
	const char *format,
	...)
{
	va_list arguments;

	/* Writes the tool's name, then the message. */
	fputs("sysinst: warning: ", stderr);
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
}

/*
 * Reads a whole file into memory.
 *
 * The text is NUL-terminated and the caller frees it.  A file larger than
 * the limit is refused with EFBIG, one that is not a regular file with
 * EINVAL.
 */
int
pkg_read_file(
	const char *path,
	size_t limit,
	char **text,
	size_t *length)
{
	struct stat status;
	char *buffer;
	size_t used;
	ssize_t got;
	int fd;
	int error;

	/* Clears the results until the file is read. */
	*text = NULL;
	*length = 0;

	/* Opens the file. */
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}

	/* Takes the file's kind and size. */
	error = fstat(fd, &status);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		(void)close(fd);
		return error;
	}

	/* Refuses what is not a regular file. */
	if (!S_ISREG(status.st_mode)) {
		pkg_error("%s: not a regular file", path);
		(void)close(fd);
		return EINVAL;
	}

	/* Refuses a file larger than the limit. */
	if ((uint64_t)status.st_size > (uint64_t)limit) {
		pkg_error("%s: too large", path);
		(void)close(fd);
		return EFBIG;
	}

	/* Allocates room for the file and the NUL that ends it. */
	buffer = malloc((size_t)status.st_size + 1U);
	if (buffer == NULL) {
		pkg_error("%s: out of memory", path);
		(void)close(fd);
		return ENOMEM;
	}

	/* Reads the file until its end. */
	used = 0;
	for (;;) {
		got = read(fd, buffer + used, (size_t)status.st_size - used);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			error = errno;
			pkg_error("%s: %s", path, strerror(error));
			free(buffer);
			(void)close(fd);
			return error;
		}
		if (got == 0)
			break;
		used += (size_t)got;
		if (used == (size_t)status.st_size)
			break;
	}

	/* Closes the file. */
	(void)close(fd);

	/* Ends the text. */
	buffer[used] = '\0';

	/* Hands the text to the caller. */
	*text = buffer;
	*length = used;

	/* Succeeded: the whole file is in memory. */
	return 0;
}

/*
 * Writes a new file with the given contents and mode.
 *
 * The file must not exist.  The data is on the disk before the call
 * returns, so that a record renamed into place afterwards is whole.
 */
int
pkg_write_file(
	const char *path,
	const char *text,
	size_t length,
	unsigned mode)
{
	size_t written;
	ssize_t got;
	int fd;
	int error;

	/* Makes the file, which must be new. */
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, (mode_t)mode);
	if (fd < 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}

	/* Writes the contents. */
	written = 0;
	while (written < length) {
		got = write(fd, text + written, length - written);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0) {
			error = EIO;
			if (got < 0)
				error = errno;
			pkg_error("%s: %s", path, strerror(error));
			(void)close(fd);
			return error;
		}
		written += (size_t)got;
	}

	/* Puts the data on the disk. */
	error = fsync(fd);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		(void)close(fd);
		return error;
	}

	/* Closes the file, whose failure counts. */
	error = close(fd);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}

	/* Succeeded: the file is written. */
	return 0;
}

/*
 * Takes the SHA-256 of a file's contents.
 *
 * The file is read through the path given, so a symbolic link is followed
 * by the open: the caller has already looked at the path with lstat when
 * that matters.
 */
int
pkg_sha256_file(
	const char *path,
	uint8_t digest[32])
{
	struct command_sha256_context context;
	uint8_t buffer[PKG_READ_CHUNK];
	ssize_t got;
	int fd;
	int error;

	/* Opens the file. */
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		error = errno;
		return error;
	}

	/* Starts the digest. */
	command_sha256_init(&context);

	/* Takes the digest of each chunk as it is read. */
	for (;;) {
		got = read(fd, buffer, sizeof(buffer));
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			error = errno;
			(void)close(fd);
			return error;
		}
		if (got == 0)
			break;
		error = command_sha256_update(&context, buffer, (size_t)got);
		if (error != 0) {
			(void)close(fd);
			return error;
		}
	}

	/* Closes the file and finishes the digest. */
	(void)close(fd);
	command_sha256_final(&context, digest);

	/* Succeeded: the digest is the file's. */
	return 0;
}

/*
 * Writes a digest as 64 lowercase hexadecimal digits and a NUL.
 */
void
pkg_digest_text(
	const uint8_t digest[32],
	char text[65])
{
	static const char digits[] = "0123456789abcdef";
	unsigned i;

	/* Writes the two digits of each byte. */
	for (i = 0; i < 32U; i++) {
		text[i * 2U] = digits[digest[i] >> 4];
		text[i * 2U + 1U] = digits[digest[i] & 15U];
	}

	/* Ends the text. */
	text[64] = '\0';
}

/*
 * Joins two strings into one buffer.
 *
 * A result that does not fit is refused with ENAMETOOLONG, never cut.
 */
int
pkg_join(
	char *output,
	size_t capacity,
	const char *first,
	const char *second)
{
	size_t first_length;
	size_t second_length;

	/* Refuses a result that would not fit with its NUL. */
	first_length = strlen(first);
	second_length = strlen(second);
	if (first_length >= capacity || second_length >= capacity - first_length) {
		pkg_error("%s%s: path too long", first, second);
		return ENAMETOOLONG;
	}

	/* Joins the two strings. */
	memcpy(output, first, first_length);
	memcpy(output + first_length, second, second_length + 1U);

	/* Succeeded: the joined path is in the buffer. */
	return 0;
}

/*
 * Reads a positive decimal integer of at most nine digits.
 *
 * The text is exactly the digits (a trailing line feed is the caller's to
 * drop); a sign, a space, an empty text, zero or a larger number is refused
 * with EINVAL and leaves the value alone.
 */
int
pkg_parse_positive(
	const char *text,
	size_t length,
	unsigned *value)
{
	unsigned number;
	size_t i;

	/* Digits only, and few enough that the number cannot overflow. */
	if (length == 0U || length > 9U)
		return EINVAL;
	number = 0;
	for (i = 0; i < length; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;
		number = number * 10U + (unsigned)(text[i] - '0');
	}

	/* Zero is not a version. */
	if (number == 0U)
		return EINVAL;

	/* Succeeded: the number is read. */
	*value = number;
	return 0;
}

/*
 * Tells whether a path from a package is absolute and plain.
 *
 * Plain means it has no empty, "." or ".." component and does not end in a
 * slash; the root "/" alone is not a path a package may name.  Returns 0
 * for a plain path and EINVAL for any other.
 */
int
pkg_path_plain(
	const char *path)
{
	const char *component;
	const char *end;
	size_t length;
	size_t size;

	/* Refuses a path that is not absolute, or is too long to hold. */
	if (path[0] != '/')
		return EINVAL;
	length = strlen(path);
	if (length >= PKG_PATH_MAX)
		return EINVAL;

	/* Looks at each component between the slashes. */
	component = path + 1;
	for (;;) {
		end = strchr(component, '/');
		if (end == NULL)
			size = strlen(component);
		else
			size = (size_t)(end - component);

		/* An empty component, "." or "..". */
		if (size == 0U)
			return EINVAL;
		if (size == 1U && component[0] == '.')
			return EINVAL;
		if (size == 2U &&
		    component[0] == '.' &&
		    component[1] == '.')
			return EINVAL;
		if (end == NULL)
			break;
		component = end + 1;
	}

	/* Succeeded: the path is plain. */
	return 0;
}

/*
 * Tells whether a path is a descendant of a directory.
 *
 * The directory has to be a whole prefix, ending at a slash of the path;
 * returns 1 when it is and 0 when it is not.
 */
int
pkg_path_under(
	const char *path,
	const char *prefix)
{
	size_t length;
	int difference;

	/* The prefix must be the path's start. */
	length = strlen(prefix);
	difference = strncmp(path, prefix, length);
	if (difference != 0)
		return 0;

	/* The path continues with a component of its own. */
	if (path[length] != '/')
		return 0;
	if (path[length + 1U] == '\0')
		return 0;

	/* The path is below the prefix. */
	return 1;
}

/*
 * Tells whether a string is usable as a package name.
 *
 * A name is a letter, a digit or one of the marks . _ + - with a letter or
 * a digit first, so that it is one component of a path and never begins a
 * hidden entry.  Returns 1 for a usable name and 0 for any other.
 */
int
pkg_name_valid(
	const char *name)
{
	size_t length;
	size_t i;
	char character;

	/* A name is not empty and fits the tool's limit. */
	length = strlen(name);
	if (length == 0U || length >= PKG_NAME_MAX)
		return 0;

	/* Looks at each character. */
	for (i = 0; i < length; i++) {
		character = name[i];
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= 'A' && character <= 'Z')
			continue;
		if (character >= '0' && character <= '9')
			continue;
		if (i == 0U)
			return 0;
		if (character == '.' ||
		    character == '_' ||
		    character == '+' ||
		    character == '-')
			continue;
		return 0;
	}

	/* The name is usable. */
	return 1;
}

/*
 * Makes a directory and the ones above it that are missing.
 *
 * The path is absolute and plain and lies under the root.  Each directory
 * made is added to the list (when there is one), outermost first, as the
 * path it has from the root; a directory that is there already, or a
 * symbolic link to one, is left alone.
 */
int
pkg_mkdir_p(
	const char *root,
	const char *path,
	struct pkg_names *created)
{
	char partial[PKG_PATH_MAX];
	char full[PKG_PATH_MAX];
	struct stat status;
	size_t length;
	size_t end;
	int error;

	/* Refuses a path that is not plain. */
	error = pkg_path_plain(path);
	if (error != 0) {
		pkg_error("%s: not a plain absolute path", path);
		return error;
	}

	/* Walks the path one directory deeper each time. */
	length = strlen(path);
	for (end = 1; end <= length; end++) {
		if (path[end] != '/' && path[end] != '\0')
			continue;

		/* Names the directory down to this component, under the root. */
		memcpy(partial, path, end);
		partial[end] = '\0';
		error = pkg_join(full, sizeof(full), root, partial);
		if (error != 0)
			return error;

		/* Looks for the directory. */
		error = stat(full, &status);
		if (error == 0) {
			if (!S_ISDIR(status.st_mode)) {
				pkg_error("%s: not a directory", full);
				return ENOTDIR;
			}
			continue;
		}
		if (errno != ENOENT) {
			error = errno;
			pkg_error("%s: %s", full, strerror(error));
			return error;
		}

		/* Makes the missing directory. */
		error = mkdir(full, 0755);
		if (error != 0) {
			error = errno;
			pkg_error("%s: %s", full, strerror(error));
			return error;
		}

		/* Remembers it, so that the record can name it. */
		if (created != NULL) {
			error = pkg_names_add(created, partial);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the directory is there. */
	return 0;
}

/*
 * Makes a directory and all the ones above it that are missing.
 *
 * This is for the root a new system is made in (-r), which is not one of
 * the package's directories and so is not recorded.  The path may be
 * relative.
 */
int
pkg_mkdir_all(
	const char *path)
{
	char partial[PKG_PATH_MAX];
	struct stat status;
	size_t length;
	size_t end;
	int error;

	/* The path has to fit the buffer. */
	length = strlen(path);
	if (length >= sizeof(partial)) {
		pkg_error("%s: path too long", path);
		return ENAMETOOLONG;
	}

	/* Walks the path one directory deeper each time. */
	for (end = 1; end <= length; end++) {
		if (path[end] != '/' && path[end] != '\0')
			continue;

		/* Names the directory down to this component. */
		memcpy(partial, path, end);
		partial[end] = '\0';

		/* Looks for it, and makes it when it is not there. */
		error = stat(partial, &status);
		if (error == 0) {
			if (!S_ISDIR(status.st_mode)) {
				pkg_error("%s: not a directory", partial);
				return ENOTDIR;
			}
			continue;
		}
		if (errno != ENOENT) {
			error = errno;
			pkg_error("%s: %s", partial, strerror(error));
			return error;
		}
		error = mkdir(partial, 0755);
		if (error != 0) {
			error = errno;
			pkg_error("%s: %s", partial, strerror(error));
			return error;
		}
	}

	/* Succeeded: the directory is there. */
	return 0;
}

/*
 * Removes a file, or a directory with everything in it.
 *
 * A symbolic link is removed, never followed.  The walk goes no deeper
 * than PKG_TREE_DEPTH_MAX directories.
 */
int
pkg_remove_tree(
	const char *path)
{
	int error;

	/* Removes the tree from its top. */
	error = pkg_remove_tree_depth(path, 0);
	if (error != 0)
		return error;

	/* Succeeded: the tree is gone. */
	return 0;
}

/*
 * Appends a copy of a name to a list.
 */
int
pkg_names_add(
	struct pkg_names *names,
	const char *name)
{
	char *copy;
	size_t size;
	int error;

	/* Makes room for one more. */
	error = pkg_names_grow(names);
	if (error != 0)
		return error;

	/* Copies the name. */
	size = strlen(name) + 1U;
	copy = malloc(size);
	if (copy == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}
	memcpy(copy, name, size);

	/* Appends the copy. */
	names->item[names->count] = copy;
	names->count++;

	/* Succeeded: the name is in the list. */
	return 0;
}

/*
 * Sorts a list of names by their bytes.
 *
 * A directory sorts after the directory it is in, so a list of directories
 * read from the end gives the deepest first.
 */
void
pkg_names_sort(
	struct pkg_names *names)
{
	/* Orders the items. */
	if (names->count > 1U)
		qsort(names->item, names->count, sizeof(names->item[0]), pkg_names_compare);
}

/*
 * Frees a list of names and its strings.
 */
void
pkg_names_free(
	struct pkg_names *names)
{
	size_t i;

	/* Frees each string. */
	for (i = 0; i < names->count; i++)
		free(names->item[i]);

	/* Frees the array and empties the list. */
	free(names->item);
	names->item = NULL;
	names->count = 0;
	names->capacity = 0;
}

/*
 * Tells whether a list holds a name.
 *
 * Returns 1 when it does and 0 when it does not.
 */
int
pkg_names_has(
	const struct pkg_names *names,
	const char *name)
{
	size_t i;
	int difference;

	/* Compares the name with each item. */
	for (i = 0; i < names->count; i++) {
		difference = strcmp(names->item[i], name);
		if (difference == 0)
			return 1;
	}

	/* The list does not hold it. */
	return 0;
}

/* Removes one path of a tree, going into a directory first. */
static int
pkg_remove_tree_depth(
	const char *path,
	unsigned depth)
{
	char child[PKG_PATH_MAX];
	struct stat status;
	struct dirent *entry;
	DIR *directory;
	int length;
	int difference;
	int error;
	int first_error;

	/* Looks at the path itself, not at what a link points to. */
	error = lstat(path, &status);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}

	/* Anything but a directory is just unlinked. */
	if (!S_ISDIR(status.st_mode)) {
		error = unlink(path);
		if (error != 0) {
			error = errno;
			pkg_error("%s: %s", path, strerror(error));
			return error;
		}
		return 0;
	}

	/* Refuses a tree deeper than the walk allows. */
	if (depth >= PKG_TREE_DEPTH_MAX) {
		pkg_error("%s: directories nested too deep", path);
		return ELOOP;
	}

	/* Opens the directory. */
	directory = opendir(path);
	if (directory == NULL) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}

	/* Removes each entry of the directory, going on past a failure to report it once. */
	first_error = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* Passes over the directory's own entries. */
		difference = strcmp(entry->d_name, ".");
		if (difference == 0)
			continue;
		difference = strcmp(entry->d_name, "..");
		if (difference == 0)
			continue;

		/* Names the entry, which must fit the buffer. */
		length = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
		error = 0;
		if (length < 0 || (size_t)length >= sizeof(child)) {
			pkg_error("%s/%s: path too long", path, entry->d_name);
			error = ENAMETOOLONG;
		}

		/* Removes the entry. */
		if (error == 0)
			error = pkg_remove_tree_depth(child, depth + 1U);

		/* Keeps the first failure. */
		if (error != 0 && first_error == 0)
			first_error = error;
	}

	/* Closes the directory. */
	(void)closedir(directory);

	/* Stops at the first failure, which has been reported. */
	if (first_error != 0)
		return first_error;

	/* Removes the directory, now empty. */
	error = rmdir(path);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}

	/* Succeeded: the directory and all below it are gone. */
	return 0;
}

/* Makes room in a list for one more name. */
static int
pkg_names_grow(
	struct pkg_names *names)
{
	char **bigger;
	size_t capacity;

	/* A list with room needs nothing. */
	if (names->count < names->capacity)
		return 0;

	/* Doubles the room, starting from sixteen names. */
	capacity = names->capacity * 2U;
	if (capacity == 0U)
		capacity = 16U;
	bigger = realloc(names->item, capacity * sizeof(names->item[0]));
	if (bigger == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}
	names->item = bigger;
	names->capacity = capacity;

	/* Succeeded: the list has room. */
	return 0;
}

/* Orders two names for qsort. */
static int
pkg_names_compare(
	const void *first,
	const void *second)
{
	const char *const *left;
	const char *const *right;
	int difference;

	/* Reads the two strings the items point at. */
	left = first;
	right = second;
	difference = strcmp(*left, *right);

	/* Reports their order. */
	return difference;
}
