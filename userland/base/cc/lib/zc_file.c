/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whole-file reading, atomic writing, and path text operations.
 *
 * A regular file is written to "<path>.tmp<pid>" and renamed over the target,
 * so a failed write never leaves a half-written output; an output that exists
 * and is not a regular file (a device, a pipe, a terminal) is written
 * directly, because a rename would replace it.  Path operations work on
 * the text only and never touch the file system, so they behave the same on
 * the host and on zedBSD.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lib/zc.h"

static int read_stream(FILE *stream, struct zc_buf *contents);
static char *temporary_name(const char *path);
static int last_error(void);

/*
 * Appends the whole contents of the file at path to contents.
 */
int
zc_file_read(
	const char *path,
	struct zc_buf *contents)
{
	FILE *stream;
	size_t old_length;
	int error;
	int is_stdin;

	/* Remembers where the caller's contents end, to restore them on failure. */
	old_length = contents->length;

	/* The path "-" names the standard input. */
	is_stdin = 0;
	if (path[0] == '-' && path[1] == '\0')
		is_stdin = 1;

	/* Opens the file, or takes the standard input. */
	if (is_stdin) {
		stream = stdin;
	} else {
		errno = 0;
		stream = fopen(path, "rb");
		if (stream == NULL) {
			error = last_error();
			return error;
		}
	}

	/* Reads everything up to the end of the file. */
	error = read_stream(stream, contents);

	/* Closes a file this function opened; the standard input stays open. */
	if (!is_stdin)
		fclose(stream);

	/* Puts the contents back as they were when the read failed halfway. */
	if (error != 0) {
		contents->length = old_length;
		return error;
	}

	/* Succeeded: the whole file is appended. */
	return 0;
}

/*
 * Writes size bytes to path atomically with the given mode; an existing
 * output that is not a regular file is written in place instead.
 */
int
zc_file_write(
	const char *path,
	const void *data,
	size_t size,
	unsigned mode)
{
	FILE *stream;
	char *temporary;
	struct stat info;
	size_t written;
	int error;
	int status;

	/* The path "-" names the standard output, which is not renamed into place. */
	if (path[0] == '-' && path[1] == '\0') {
		errno = 0;
		written = 0;
		if (size != 0)
			written = fwrite(data, 1, size, stdout);
		if (written != size) {
			error = last_error();
			return error;
		}
		status = fflush(stdout);
		if (status != 0) {
			error = last_error();
			return error;
		}
		return 0;
	}

	/*
	 * A device, a pipe or a terminal cannot be replaced by a rename and must
	 * keep its identity, so the bytes go straight into it.  The mode is not
	 * applied: the file already exists.
	 */
	status = stat(path, &info);
	if (status == 0 && !S_ISREG(info.st_mode)) {
		errno = 0;
		stream = fopen(path, "wb");
		if (stream == NULL) {
			error = last_error();
			return error;
		}
		written = 0;
		if (size != 0)
			written = fwrite(data, 1, size, stream);
		error = 0;
		if (written != size)
			error = last_error();
		status = fclose(stream);
		if (status != 0 && error == 0)
			error = last_error();
		return error;
	}

	/* Writes beside the target, so the final rename stays on one file system. */
	temporary = temporary_name(path);
	errno = 0;
	stream = fopen(temporary, "wb");
	if (stream == NULL) {
		error = last_error();
		free(temporary);
		return error;
	}

	/* Writes the bytes, then closes to learn whether they all reached the file. */
	written = 0;
	if (size != 0)
		written = fwrite(data, 1, size, stream);
	error = 0;
	if (written != size)
		error = last_error();
	status = fclose(stream);
	if (status != 0 && error == 0)
		error = last_error();
	if (error != 0) {
		remove(temporary);
		free(temporary);
		return error;
	}

	/* Gives the file its final permissions before it appears under its name. */
	status = chmod(temporary, (mode_t)mode);
	if (status != 0) {
		error = last_error();
		remove(temporary);
		free(temporary);
		return error;
	}

	/* Replaces the target in one step, so a reader sees the old or the new file. */
	status = rename(temporary, path);
	if (status != 0) {
		error = last_error();
		remove(temporary);
		free(temporary);
		return error;
	}

	/* Succeeded: the file is in place. */
	free(temporary);
	return 0;
}

/*
 * Tells whether the file at path can be opened for reading: 1 or 0.
 */
int
zc_file_exists(
	const char *path)
{
	FILE *stream;

	/* Tries to open the file; failing to open it means it cannot be read. */
	stream = fopen(path, "rb");
	if (stream == NULL)
		return 0;

	/* Closes it again; only its openability was wanted. */
	fclose(stream);

	/* Succeeded: the file can be opened. */
	return 1;
}

/*
 * Joins a directory and a name into a malloc'd path.
 */
char *
zc_path_join(
	const char *directory,
	const char *name)
{
	char *joined;
	size_t directory_length;
	size_t name_length;
	int needs_separator;

	/* An absolute name stands alone. */
	if (name[0] == '/') {
		joined = zc_xstrdup(name);
		return joined;
	}

	/* The current directory adds nothing, so line markers do not depend on the host. */
	if (directory[0] == '\0' || (directory[0] == '.' && directory[1] == '\0')) {
		joined = zc_xstrdup(name);
		return joined;
	}

	/* A directory that already ends in '/' needs no separator of its own. */
	directory_length = strlen(directory);
	name_length = strlen(name);
	needs_separator = 1;
	if (directory[directory_length - 1] == '/')
		needs_separator = 0;

	/* Builds "directory", the separator if any, then the name. */
	joined = zc_xmalloc(directory_length + 1 + name_length + 1);
	memcpy(joined, directory, directory_length);
	if (needs_separator) {
		joined[directory_length] = '/';
		directory_length++;
	}
	memcpy(joined + directory_length, name, name_length + 1);

	/* Succeeded: the caller frees the joined path. */
	return joined;
}

/*
 * Returns the part of path after its last '/', or path itself.
 */
const char *
zc_path_basename(
	const char *path)
{
	const char *slash;

	/* Finds the last separator. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return path;

	/* Succeeded: the text after the last separator. */
	return slash + 1;
}

/*
 * Returns a malloc'd copy of path up to its last '/'.
 */
char *
zc_path_dirname(
	const char *path)
{
	const char *slash;
	size_t length;
	char *directory;

	/* A path with no separator lives in the current directory. */
	slash = strrchr(path, '/');
	if (slash == NULL) {
		directory = zc_xstrdup(".");
		return directory;
	}

	/* Drops the separators that join the directory to the name. */
	length = (size_t)(slash - path);
	while (length > 1 && path[length - 1] == '/')
		length--;

	/* A name directly under the root has the root as its directory. */
	if (length == 0)
		length = 1;

	/* Succeeded: the directory part, copied. */
	directory = zc_xstrndup(path, length);
	return directory;
}

/*
 * Returns a malloc'd basename of path with its suffix replaced.
 */
char *
zc_path_with_suffix(
	const char *path,
	const char *suffix)
{
	const char *base;
	const char *old_suffix;
	size_t stem_length;
	size_t suffix_length;
	char *result;

	/* Works on the last component only; the directory is dropped. */
	base = zc_path_basename(path);
	old_suffix = zc_path_suffix(base);

	/* The stem is everything before the old suffix, or the whole name without one. */
	stem_length = (size_t)(old_suffix - base);
	if (old_suffix[0] == '\0')
		stem_length = strlen(base);

	/* Builds the stem followed by the new suffix. */
	suffix_length = strlen(suffix);
	result = zc_xmalloc(stem_length + suffix_length + 1);
	memcpy(result, base, stem_length);
	memcpy(result + stem_length, suffix, suffix_length + 1);

	/* Succeeded: the caller frees the new name. */
	return result;
}

/*
 * Returns the suffix of path's basename from its last '.', or "".
 */
const char *
zc_path_suffix(
	const char *path)
{
	const char *base;
	const char *dot;

	/* Looks for the last '.' in the last component. */
	base = zc_path_basename(path);
	dot = strrchr(base, '.');

	/* A name with no '.' has no suffix. */
	if (dot == NULL)
		return base + strlen(base);

	/* A leading '.' marks a hidden file, not a suffix. */
	if (dot == base)
		return base + strlen(base);

	/* Succeeded: the text from the last '.' on. */
	return dot;
}

/* Reads to EOF; 0 or an errno value. */
static int
read_stream(
	FILE *stream,
	struct zc_buf *contents)
{
	unsigned char *chunk;
	size_t count;
	int failed;
	int error;

	/* Reads in blocks of 64 KiB, which is kept off the stack. */
	chunk = zc_xmalloc(65536);
	errno = 0;
	for (;;) {
		count = fread(chunk, 1, 65536, stream);
		zc_buf_append(contents, chunk, count);

		/* A short block means the end of the file or an error. */
		if (count < 65536)
			break;
	}
	free(chunk);

	/* Tells a read error apart from the plain end of the file. */
	failed = ferror(stream);
	if (failed != 0) {
		error = last_error();
		return error;
	}

	/* Succeeded: everything up to the end of the file was appended. */
	return 0;
}

/* Returns "<path>.tmp<pid>". */
static char *
temporary_name(
	const char *path)
{
	char *name;
	size_t length;
	unsigned long pid;

	/* Leaves room for ".tmp", a process number of up to 20 digits, and the NUL. */
	length = strlen(path);
	name = zc_xmalloc(length + 4 + 20 + 1);

	/* Names the file after the process, so two runs never share a temporary file. */
	pid = (unsigned long)getpid();
	sprintf(name, "%s.tmp%lu", path, pid);

	/* Succeeded: the caller frees the name. */
	return name;
}

/* Returns errno, or EIO when errno was not set. */
static int
last_error(void)
{
	/* A failure that left errno at 0 is reported as a generic I/O error. */
	if (errno == 0)
		return EIO;

	/* Succeeded: the error number. */
	return errno;
}
