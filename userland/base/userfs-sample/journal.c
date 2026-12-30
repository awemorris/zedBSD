/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of the changes userfs-sample is making, the copy of a changed
 * file back over its source, and the putting back of what a daemon left
 * behind.
 *
 * A line of the record is
 *
 *   node path cache size mtime mtime_nsec MODIFYING|DONE boot
 *
 * with the bytes of path and cache that could split a line written as %XX.
 * A line is written with one write and made durable before the change it
 * speaks of goes on.  Before a MODIFYING line the cache directory is made
 * durable too, so that a line never outlives the name of its cache file.
 *
 * The table of node numbers is
 *
 *   boot first
 *   index type path
 *
 * with the path written like a field of the record.  A line is written with
 * one write, so a daemon that dies leaves at most its last line unfinished.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "journal.h"

/* The name of the record in the cache directory. */
#define JOURNAL_NAME			"journal"

/* The name of the table of node numbers in the cache directory. */
#define JOURNAL_NUMBERS_NAME		"numbers"

/* The characters of a cache file's name: the prefix and the six of mkstemp(). */
#define JOURNAL_CACHE_LENGTH		(sizeof(JOURNAL_CACHE_PREFIX) - 1U + 6U)

/* The bytes of a component of a path, without its NUL. */
#define JOURNAL_COMPONENT_MAX		255U

/* The most bytes of a record read at once; a sample never writes more. */
#define JOURNAL_BYTES_MAX		(64U * 1024U * 1024U)

/* The bytes of one line: two paths escaped, the figures and the boot. */
#define JOURNAL_LINE_MAX		(6U * PATH_MAX + 256U)

/* How much of a file is copied at a time. */
#define JOURNAL_COPY_UNIT		(64U * 1024U)

/* The names tried for a copy before giving up. */
#define JOURNAL_TRIES			1000U

/* An open record. */
struct journal {
	int descriptor;
	int directory;			/* the cache directory */
};

static char *journal_join(const char *directory, const char *name);
static int journal_load(const char *cache_directory, const char *name, char **bytes, size_t *length);
static int journal_figure(const char *text, uint64_t *value);
static int journal_numbers_parse(char *bytes, size_t length, const char *boot, uint64_t *first,
    struct journal_number **lines, size_t *count);
static int journal_boot_read(const char *path, char boot[JOURNAL_BOOT_LENGTH + 1U]);
static void journal_boot_make(char boot[JOURNAL_BOOT_LENGTH + 1U]);
static int journal_write_all(int descriptor, const void *bytes, size_t length);
static size_t journal_escape(char *line, size_t room, size_t used, const char *text);
static char *journal_field(char **cursor);
static int journal_unescape(char *text);
static int journal_parse(char *line, struct journal_record *record);
static int journal_keep(struct journal_record **records, size_t *count, size_t *room, const struct journal_record *record);
static int journal_done(struct journal *journal, const struct journal_record *record, const char *boot);
static int journal_recover_one(struct journal *journal, int source, const char *cache_directory, const char *boot,
    const struct journal_record *record);
static int journal_beside(int source, const char *path, char *beside, size_t room);
static void journal_sweep(const char *cache_directory, const struct journal_record *records, size_t count);

/*
 * Gives the value of this boot: the one the file at path holds, or a new one
 * written there when the file is not there or holds none.  The value is set
 * even when it cannot be kept, and then the errno is returned.
 */
int
journal_boot(
	const char *path,
	char boot[JOURNAL_BOOT_LENGTH + 1U])
{
	int descriptor;
	int error;

	error = journal_boot_read(path, boot);
	if (error == 0)
		return 0;

	journal_boot_make(boot);

	/* A file that holds no value is written anew. */
	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;
	error = journal_write_all(descriptor, boot, JOURNAL_BOOT_LENGTH);
	if (close(descriptor) != 0 && error == 0)
		error = errno;

	/* Reports 0 once the next daemon of this boot reads the same value. */
	return error;
}

/*
 * Opens the record of a cache directory, made when it is not there.  A last
 * line that was not finished is dropped, so that the next line stands alone.
 */
int
journal_open(
	const char *cache_directory,
	struct journal **result)
{
	struct journal *journal;
	char *bytes;
	char *path;
	size_t length;
	size_t whole;
	int error;

	*result = NULL;
	journal = calloc(1U, sizeof(*journal));
	path = journal_join(cache_directory, JOURNAL_NAME);
	if (journal == NULL || path == NULL) {
		free(journal);
		free(path);
		return ENOMEM;
	}

	journal->descriptor = open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
	error = journal->descriptor < 0 ? errno : 0;
	free(path);
	if (error != 0) {
		free(journal);
		return error;
	}

	error = journal_load(cache_directory, JOURNAL_NAME, &bytes, &length);
	if (error == 0) {
		for (whole = length; whole > 0U && bytes[whole - 1U] != '\n'; whole--)
			;
		if (whole < length && ftruncate(journal->descriptor, (off_t)whole) != 0)
			error = errno;
		free(bytes);
	}

	/* The record's name is made durable with it. */
	journal->directory = -1;
	if (error == 0) {
		journal->directory = open(cache_directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (journal->directory < 0 || fsync(journal->directory) != 0 || fsync(journal->descriptor) != 0)
			error = errno;
	}
	if (error != 0) {
		journal_close(journal);
		return error;
	}

	/* Succeeded: the record can be appended to. */
	*result = journal;
	return 0;
}

/* Closes a record; NULL is nothing. */
void
journal_close(
	struct journal *journal)
{
	if (journal == NULL)
		return;

	(void)close(journal->descriptor);
	if (journal->directory >= 0)
		(void)close(journal->directory);
	free(journal);
}

/* Appends a line and makes it durable. */
int
journal_append(
	struct journal *journal,
	const struct journal_record *record)
{
	struct stat status;
	char *line;
	size_t used;
	int written;
	int error;

	line = malloc(JOURNAL_LINE_MAX);
	if (line == NULL)
		return ENOMEM;

	written = snprintf(line, JOURNAL_LINE_MAX, "%llu ", (unsigned long long)record->node);
	used = (size_t)written;
	used = journal_escape(line, JOURNAL_LINE_MAX, used, record->path);
	used = journal_escape(line, JOURNAL_LINE_MAX, used, record->cache);
	written = 0;
	if (used != 0U) {
		written = snprintf(line + used, JOURNAL_LINE_MAX - used, "%llu %lld %u %s %s\n",
		    (unsigned long long)record->size, (long long)record->mtime, (unsigned)record->mtime_nsec,
		    record->modifying != 0 ? "MODIFYING" : "DONE", record->boot);
	}
	if (written <= 0 || (size_t)written >= JOURNAL_LINE_MAX - used) {
		free(line);
		return ENAMETOOLONG;
	}
	used += (size_t)written;

	/* A change is recorded only once its cache file's name is durable. */
	error = 0;
	if (record->modifying != 0 && fsync(journal->directory) != 0)
		error = errno;

	/* A line that could not be written whole is taken back. */
	if (error == 0 && fstat(journal->descriptor, &status) != 0)
		error = errno;
	if (error == 0) {
		error = journal_write_all(journal->descriptor, line, used);
		if (error != 0)
			(void)ftruncate(journal->descriptor, status.st_size);
	}
	if (error == 0 && fsync(journal->descriptor) != 0)
		error = errno;
	free(line);

	/* Reports 0 once the line is durable. */
	return error;
}

/*
 * Gives the changes not yet over: for each cache file whose latest complete
 * line says MODIFYING, that line.  Lines that cannot be read are passed over.
 */
int
journal_read(
	const char *cache_directory,
	struct journal_record **records,
	size_t *count)
{
	struct journal_record record;
	struct journal_record *held;
	char *bytes;
	char *line;
	char *end;
	size_t length;
	size_t held_count;
	size_t room;
	size_t kept;
	size_t i;
	int error;

	*records = NULL;
	*count = 0U;
	error = journal_load(cache_directory, JOURNAL_NAME, &bytes, &length);
	if (error != 0)
		return error;

	held = NULL;
	held_count = 0U;
	room = 0U;
	line = bytes;
	while (error == 0) {
		end = memchr(line, '\n', length - (size_t)(line - bytes));
		if (end == NULL)
			break;
		*end = '\0';
		if (strlen(line) == (size_t)(end - line) && journal_parse(line, &record) == 0)
			error = journal_keep(&held, &held_count, &room, &record);
		line = end + 1;
	}
	free(bytes);
	if (error != 0) {
		journal_records_free(held, held_count);
		return error;
	}

	/* Only the changes that are not over are given. */
	kept = 0U;
	for (i = 0U; i < held_count; i++) {
		if (held[i].modifying != 0) {
			held[kept++] = held[i];
		} else {
			free(held[i].path);
			free(held[i].cache);
		}
	}

	/* Succeeded: the caller frees the records. */
	*records = held;
	*count = kept;
	return 0;
}

/* Frees what journal_read gave. */
void
journal_records_free(
	struct journal_record *records,
	size_t count)
{
	size_t i;

	for (i = 0U; i < count; i++) {
		free(records[i].path);
		free(records[i].cache);
	}
	free(records);
}

/*
 * Opens the directory that holds the last component of a path of the source,
 * without following a symbolic link on the way.  The top is "." in itself.
 */
int
journal_open_parent(
	int source,
	const char *path,
	int *directory,
	const char **leaf)
{
	const char *start;
	const char *slash;
	char component[JOURNAL_COMPONENT_MAX + 1U];
	size_t length;
	int current;
	int next;
	int error;

	current = openat(source, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (current < 0)
		return errno;

	start = path;
	for (;;) {
		slash = strchr(start, '/');
		if (slash == NULL)
			break;

		length = (size_t)(slash - start);
		if (length > JOURNAL_COMPONENT_MAX) {
			(void)close(current);
			return ENAMETOOLONG;
		}
		memcpy(component, start, length);
		component[length] = '\0';

		next = openat(current, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next < 0) {
			error = errno;
			(void)close(current);
			return error;
		}
		(void)close(current);
		current = next;
		start = slash + 1;
	}

	*directory = current;
	*leaf = start[0] == '\0' ? "." : start;

	/* Succeeded: the caller closes the directory. */
	return 0;
}

/*
 * Copies a cache file into a new file at the source's top, with the mode of
 * the source file like, when there is one, and the given time, or the cache
 * file's when mtime is NULL.  The copy is durable; its name is written to
 * temporary.
 */
int
journal_copy(
	int source,
	const char *cache_path,
	const char *like,
	const struct timespec *mtime,
	char *temporary,
	size_t room)
{
	struct timespec times[2];
	struct stat status;
	struct stat old;
	const char *leaf;
	char *buffer;
	mode_t mode;
	ssize_t got;
	unsigned i;
	int directory;
	int from;
	int to;
	int error;

	from = open(cache_path, O_RDONLY | O_CLOEXEC);
	if (from < 0)
		return errno;
	if (fstat(from, &status) != 0) {
		error = errno;
		(void)close(from);
		return error;
	}

	mode = 0644;
	if (journal_open_parent(source, like, &directory, &leaf) == 0) {
		if (fstatat(directory, leaf, &old, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(old.st_mode))
			mode = old.st_mode & 0777;
		(void)close(directory);
	}

	to = -1;
	for (i = 0U; i < JOURNAL_TRIES && to < 0; i++) {
		(void)snprintf(temporary, room, "%s%ld.%u", JOURNAL_UPLOAD_PREFIX, (long)getpid(), i);
		to = openat(source, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (to < 0 && errno != EEXIST)
			break;
	}
	if (to < 0) {
		error = errno;
		(void)close(from);
		return error;
	}

	error = 0;
	buffer = malloc(JOURNAL_COPY_UNIT);
	if (buffer == NULL)
		error = ENOMEM;
	while (error == 0) {
		got = read(from, buffer, JOURNAL_COPY_UNIT);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			error = errno;
		if (got <= 0)
			break;
		error = journal_write_all(to, buffer, (size_t)got);
	}
	free(buffer);

	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_OMIT;
	times[1] = status.st_mtim;
	if (mtime != NULL)
		times[1] = *mtime;
	if (error == 0 && (fchmod(to, mode) != 0 || futimens(to, times) != 0 || fsync(to) != 0))
		error = errno;
	if (close(to) != 0 && error == 0)
		error = errno;
	(void)close(from);
	if (error != 0) {
		(void)unlinkat(source, temporary, 0);
		return error;
	}

	/* Succeeded: the copy waits to take its place. */
	return 0;
}

/* Puts a copy in the place of a path of the source, durably. */
int
journal_replace(
	int source,
	const char *temporary,
	const char *path)
{
	const char *leaf;
	int directory;
	int error;

	error = journal_open_parent(source, path, &directory, &leaf);
	if (error != 0)
		return error;

	if (renameat(source, temporary, directory, leaf) != 0 || fsync(directory) != 0)
		error = errno;
	(void)close(directory);

	/* Reports 0 once the source holds the copy. */
	return error;
}

/*
 * Puts back every change left behind: one of this boot over its source, one
 * of another boot beside it as <name>.recovered-<number>.  Then removes the
 * cache files no change needs.  Only for a daemon whose mount has succeeded,
 * so that nothing writes these files any more.
 */
int
journal_recover(
	struct journal *journal,
	int source,
	const char *cache_directory,
	const char *boot)
{
	struct journal_record *records;
	size_t count;
	size_t i;
	int first;
	int error;

	error = journal_read(cache_directory, &records, &count);
	if (error != 0)
		return error;

	/* A change that cannot be put back stays for the next daemon. */
	first = 0;
	for (i = 0U; i < count; i++) {
		error = journal_recover_one(journal, source, cache_directory, boot, &records[i]);
		if (error != 0) {
			fprintf(stderr, "userfs-sample: %s: not put back, kept in %s: %s\n", records[i].path,
			    records[i].cache, strerror(error));
			if (first == 0)
				first = error;
		}
	}
	journal_records_free(records, count);

	error = journal_read(cache_directory, &records, &count);
	if (error != 0)
		return error;
	journal_sweep(cache_directory, records, count);
	journal_records_free(records, count);

	/* Reports 0 once every change is put back. */
	return first;
}

/*
 * Opens the table of node numbers of a cache directory.  A table of this boot
 * that is whole is read; any other is made anew with *first.  A last line
 * that was not finished is dropped, as its number was never answered.
 */
int
journal_numbers_open(
	const char *cache_directory,
	const char *boot,
	uint64_t *first,
	struct journal_number **lines,
	size_t *count,
	int *descriptor)
{
	char header[JOURNAL_BOOT_LENGTH + 32U];
	char *bytes;
	char *path;
	uint64_t begins;
	size_t length;
	size_t whole;
	int table;
	int written;
	int error;

	*lines = NULL;
	*count = 0U;
	*descriptor = -1;
	path = journal_join(cache_directory, JOURNAL_NUMBERS_NAME);
	if (path == NULL)
		return ENOMEM;
	table = open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
	error = table < 0 ? errno : 0;
	free(path);
	if (error != 0)
		return error;

	begins = *first;
	error = journal_load(cache_directory, JOURNAL_NUMBERS_NAME, &bytes, &length);
	if (error == 0) {
		for (whole = length; whole > 0U && bytes[whole - 1U] != '\n'; whole--)
			;
		error = journal_numbers_parse(bytes, whole, boot, &begins, lines, count);
		if (error == 0 && whole < length && ftruncate(table, (off_t)whole) != 0)
			error = errno;
		free(bytes);
	}

	/* The table's first number is taken only when its lines are. */
	if (error == 0)
		*first = begins;

	/* A table that cannot be used is made anew, with no line. */
	if (error != 0) {
		journal_numbers_free(*lines, *count);
		*lines = NULL;
		*count = 0U;
		written = snprintf(header, sizeof(header), "%s %llu\n", boot, (unsigned long long)*first);
		error = ftruncate(table, 0) != 0 ? errno : 0;
		if (error == 0)
			error = journal_write_all(table, header, (size_t)written);
	}

	/* A table left half made would give numbers again: it is emptied. */
	if (error != 0) {
		(void)ftruncate(table, 0);
		(void)close(table);
		return error;
	}

	/* Succeeded: the caller appends to the table and frees the lines. */
	*descriptor = table;
	return 0;
}

/* Appends a line to the table of node numbers. */
int
journal_number_append(
	int descriptor,
	const struct journal_number *line)
{
	char *text;
	size_t used;
	int written;
	int error;

	text = malloc(JOURNAL_LINE_MAX);
	if (text == NULL)
		return ENOMEM;

	written = snprintf(text, JOURNAL_LINE_MAX, "%llu %u ", (unsigned long long)line->index, (unsigned)line->type);
	used = journal_escape(text, JOURNAL_LINE_MAX, (size_t)written, line->path);
	if (used == 0U) {
		free(text);
		return ENAMETOOLONG;
	}
	text[used++] = '\n';
	error = journal_write_all(descriptor, text, used);
	free(text);

	/* Reports 0 once the line is in the table. */
	return error;
}

/* Frees what journal_numbers_open gave. */
void
journal_numbers_free(
	struct journal_number *lines,
	size_t count)
{
	size_t i;

	for (i = 0U; i < count; i++)
		free(lines[i].path);
	free(lines);
}

/* Makes the path of a name in a directory. */
static char *
journal_join(
	const char *directory,
	const char *name)
{
	char *path;
	size_t size;

	size = strlen(directory) + strlen(name) + 2U;
	path = malloc(size);
	if (path != NULL)
		(void)snprintf(path, size, "%s/%s", directory, name);

	/* Reports the path, or NULL with no memory. */
	return path;
}

/* Reads a whole file of a cache directory; one that is not there is empty. */
static int
journal_load(
	const char *cache_directory,
	const char *name,
	char **bytes,
	size_t *length)
{
	struct stat status;
	char *path;
	char *room;
	size_t size;
	size_t done;
	ssize_t got;
	int descriptor;
	int error;

	path = journal_join(cache_directory, name);
	if (path == NULL)
		return ENOMEM;
	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	error = descriptor < 0 ? errno : 0;
	free(path);

	size = 0U;
	if (error == 0 && fstat(descriptor, &status) != 0)
		error = errno;
	if (error == 0 && (uint64_t)status.st_size > JOURNAL_BYTES_MAX)
		error = EFBIG;
	if (error == 0)
		size = (size_t)status.st_size;
	if (error != 0 && error != ENOENT) {
		if (descriptor >= 0)
			(void)close(descriptor);
		return error;
	}

	room = malloc(size + 1U);
	if (room == NULL) {
		if (descriptor >= 0)
			(void)close(descriptor);
		return ENOMEM;
	}

	error = 0;
	for (done = 0U; done < size; done += (size_t)got) {
		got = read(descriptor, room + done, size - done);
		if (got < 0 && errno == EINTR) {
			got = 0;
			continue;
		}
		if (got < 0)
			error = errno;
		if (got <= 0)
			break;
	}
	if (descriptor >= 0)
		(void)close(descriptor);
	if (error != 0) {
		free(room);
		return error;
	}

	/* Succeeded: the caller frees the bytes. */
	room[done] = '\0';
	*bytes = room;
	*length = done;
	return 0;
}

/* Reads a figure written in decimal, with nothing before or after it. */
static int
journal_figure(
	const char *text,
	uint64_t *value)
{
	unsigned long long figure;
	char *end;

	if (isdigit((unsigned char)text[0]) == 0)
		return EINVAL;
	errno = 0;
	figure = strtoull(text, &end, 10);
	if (*end != '\0' || errno == ERANGE)
		return EINVAL;

	/* Succeeded: the figure is read. */
	*value = (uint64_t)figure;
	return 0;
}

/*
 * Reads the finished lines of a table of node numbers, changing the bytes.
 * The table must be of this boot, and every index either one seen before or
 * the next one, so that no number is given again.  *first is changed only
 * when the whole table is read; on an error the caller frees the lines given.
 */
static int
journal_numbers_parse(
	char *bytes,
	size_t length,
	const char *boot,
	uint64_t *first,
	struct journal_number **lines,
	size_t *count)
{
	struct journal_number *grown;
	struct journal_number line;
	char *fields[3];
	char *cursor;
	char *start;
	char *end;
	uint64_t begins;
	uint64_t next;
	uint64_t type;
	size_t room;
	unsigned i;
	int header;

	room = 0U;
	begins = 0U;
	next = 1U;
	header = 1;
	for (start = bytes; start < bytes + length; start = end + 1) {
		end = memchr(start, '\n', length - (size_t)(start - bytes));
		if (end == NULL)
			return EINVAL;
		*end = '\0';
		if (strlen(start) != (size_t)(end - start))
			return EINVAL;

		cursor = start;
		if (header != 0) {
			fields[0] = journal_field(&cursor);
			fields[1] = journal_field(&cursor);
			if (fields[0] == NULL || fields[1] == NULL || cursor != NULL || strcmp(fields[0], boot) != 0 ||
			    journal_figure(fields[1], &begins) != 0 || begins == 0U)
				return EINVAL;
			header = 0;
			continue;
		}

		/* The path is followed by a space, so that an empty one is a field too. */
		for (i = 0U; i < 3U; i++) {
			fields[i] = journal_field(&cursor);
			if (fields[i] == NULL)
				return EINVAL;
		}
		if (cursor == NULL || *cursor != '\0' || journal_unescape(fields[2]) != 0)
			return EINVAL;
		if (journal_figure(fields[0], &line.index) != 0 || journal_figure(fields[1], &type) != 0)
			return EINVAL;
		if (line.index == 0U || line.index > next || line.index > UINT64_MAX - begins)
			return EINVAL;
		if (type != 0U && type != S_IFREG && type != S_IFDIR)
			return EINVAL;
		line.type = (uint32_t)type;

		if (*count == room) {
			room = room == 0U ? 64U : room * 2U;
			grown = realloc(*lines, room * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			*lines = grown;
		}
		line.path = strdup(fields[2]);
		if (line.path == NULL)
			return ENOMEM;
		(*lines)[(*count)++] = line;
		if (line.index == next)
			next++;
	}

	/* A file with no header is no table yet. */
	if (header != 0)
		return EINVAL;

	/* Succeeded: numbers go on from where the table's daemon began them. */
	*first = begins;
	return 0;
}

/* Reads the value of a boot from a file that holds one. */
static int
journal_boot_read(
	const char *path,
	char boot[JOURNAL_BOOT_LENGTH + 1U])
{
	char bytes[JOURNAL_BOOT_LENGTH + 1U];
	ssize_t got;
	size_t i;
	int descriptor;

	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	got = read(descriptor, bytes, sizeof(bytes));
	(void)close(descriptor);
	if (got != (ssize_t)JOURNAL_BOOT_LENGTH)
		return EINVAL;
	for (i = 0U; i < JOURNAL_BOOT_LENGTH; i++) {
		if (strchr("0123456789abcdef", bytes[i]) == NULL || bytes[i] == '\0')
			return EINVAL;
	}

	/* Succeeded: the value is this boot's. */
	memcpy(boot, bytes, JOURNAL_BOOT_LENGTH);
	boot[JOURNAL_BOOT_LENGTH] = '\0';
	return 0;
}

/* Makes a new value of a boot, never computed from the clock alone. */
static void
journal_boot_make(
	char boot[JOURNAL_BOOT_LENGTH + 1U])
{
	static const char digits[] = "0123456789abcdef";
	unsigned char bytes[JOURNAL_BOOT_LENGTH / 2U];
	struct timespec now;
	ssize_t got;
	size_t i;
	int descriptor;

	got = -1;
	descriptor = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (descriptor >= 0) {
		got = read(descriptor, bytes, sizeof(bytes));
		(void)close(descriptor);
	}
	if (got != (ssize_t)sizeof(bytes)) {
		/* Without random bytes the value still differs between daemons. */
		(void)clock_gettime(CLOCK_REALTIME, &now);
		for (i = 0U; i < sizeof(bytes); i++)
			bytes[i] = (unsigned char)((unsigned long)now.tv_nsec >> (i % 4U * 8U)) ^
			    (unsigned char)((unsigned long)getpid() + i);
	}

	for (i = 0U; i < sizeof(bytes); i++) {
		boot[i * 2U] = digits[bytes[i] >> 4];
		boot[i * 2U + 1U] = digits[bytes[i] & 0x0fU];
	}
	boot[JOURNAL_BOOT_LENGTH] = '\0';
}

/* Writes every byte. */
static int
journal_write_all(
	int descriptor,
	const void *bytes,
	size_t length)
{
	size_t done;
	ssize_t written;

	for (done = 0U; done < length; done += (size_t)written) {
		written = write(descriptor, (const char *)bytes + done, length - done);
		if (written < 0 && errno == EINTR) {
			written = 0;
			continue;
		}
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
	}

	/* Succeeded: every byte is written. */
	return 0;
}

/*
 * Puts a field, escaped, and a space after the used bytes of a line; gives
 * the new count, or 0 when the line has no room or had none.
 */
static size_t
journal_escape(
	char *line,
	size_t room,
	size_t used,
	const char *text)
{
	static const char digits[] = "0123456789ABCDEF";
	const unsigned char *byte;

	if (used == 0U)
		return 0U;

	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		if (used + 4U >= room)
			return 0U;
		if (*byte <= 0x20U || *byte == '%' || *byte == 0x7fU) {
			line[used++] = '%';
			line[used++] = digits[*byte >> 4];
			line[used++] = digits[*byte & 0x0fU];
		} else {
			line[used++] = (char)*byte;
		}
	}
	if (used + 1U >= room)
		return 0U;
	line[used++] = ' ';

	/* Reports the bytes now used. */
	return used;
}

/* Cuts the next field of a line off; NULL when there is none. */
static char *
journal_field(
	char **cursor)
{
	char *field;
	char *space;

	field = *cursor;
	if (field == NULL || *field == '\0')
		return NULL;
	space = strchr(field, ' ');
	if (space == NULL) {
		*cursor = NULL;
	} else {
		*space = '\0';
		*cursor = space + 1;
	}

	/* Reports the field. */
	return field;
}

/* Turns %XX back into bytes, in place; a NUL or a broken escape is refused. */
static int
journal_unescape(
	char *text)
{
	char *from;
	char *to;
	char digits[3];
	char *end;
	unsigned long value;

	to = text;
	for (from = text; *from != '\0'; from++) {
		if (*from != '%') {
			*to++ = *from;
			continue;
		}
		if (from[1] == '\0' || from[2] == '\0')
			return EINVAL;
		digits[0] = from[1];
		digits[1] = from[2];
		digits[2] = '\0';
		value = strtoul(digits, &end, 16);
		if (end != digits + 2 || value == 0UL)
			return EINVAL;
		*to++ = (char)value;
		from += 2;
	}
	*to = '\0';

	/* Succeeded: the text holds the bytes. */
	return 0;
}

/* Reads a line into a record that points into it. */
static int
journal_parse(
	char *line,
	struct journal_record *record)
{
	char *fields[8];
	char *cursor;
	char *end;
	unsigned long long node;
	unsigned long long size;
	long long mtime;
	unsigned long nsec;
	unsigned i;

	cursor = line;
	for (i = 0U; i < 8U; i++) {
		fields[i] = journal_field(&cursor);
		if (fields[i] == NULL)
			return EINVAL;
	}
	if (cursor != NULL)
		return EINVAL;

	node = strtoull(fields[0], &end, 10);
	if (*end != '\0')
		return EINVAL;
	if (journal_unescape(fields[1]) != 0 || journal_unescape(fields[2]) != 0)
		return EINVAL;
	size = strtoull(fields[3], &end, 10);
	if (*end != '\0')
		return EINVAL;
	mtime = strtoll(fields[4], &end, 10);
	if (*end != '\0')
		return EINVAL;
	nsec = strtoul(fields[5], &end, 10);
	if (*end != '\0' || nsec >= 1000000000UL)
		return EINVAL;
	if (strcmp(fields[6], "MODIFYING") != 0 && strcmp(fields[6], "DONE") != 0)
		return EINVAL;
	if (strlen(fields[7]) != JOURNAL_BOOT_LENGTH || strchr(fields[2], '/') != NULL)
		return EINVAL;

	memset(record, 0, sizeof(*record));
	record->node = (uint64_t)node;
	record->path = fields[1];
	record->cache = fields[2];
	record->size = (uint64_t)size;
	record->mtime = (int64_t)mtime;
	record->mtime_nsec = (uint32_t)nsec;
	record->modifying = strcmp(fields[6], "MODIFYING") == 0;
	memcpy(record->boot, fields[7], JOURNAL_BOOT_LENGTH + 1U);

	/* Succeeded: the record is read. */
	return 0;
}

/* Puts a record, with its own copies of the names, in the place of its cache file's earlier one. */
static int
journal_keep(
	struct journal_record **records,
	size_t *count,
	size_t *room,
	const struct journal_record *record)
{
	struct journal_record *grown;
	struct journal_record copy;
	size_t next;
	size_t i;

	copy = *record;
	copy.path = strdup(record->path);
	copy.cache = strdup(record->cache);
	if (copy.path == NULL || copy.cache == NULL) {
		free(copy.path);
		free(copy.cache);
		return ENOMEM;
	}

	for (i = 0U; i < *count; i++) {
		if (strcmp((*records)[i].cache, copy.cache) == 0) {
			free((*records)[i].path);
			free((*records)[i].cache);
			(*records)[i] = copy;
			return 0;
		}
	}

	if (*count == *room) {
		next = *room == 0U ? 16U : *room * 2U;
		grown = realloc(*records, next * sizeof(*grown));
		if (grown == NULL) {
			free(copy.path);
			free(copy.cache);
			return ENOMEM;
		}
		*records = grown;
		*room = next;
	}
	(*records)[(*count)++] = copy;

	/* Succeeded: the record is held. */
	return 0;
}

/* Records that a change is over. */
static int
journal_done(
	struct journal *journal,
	const struct journal_record *record,
	const char *boot)
{
	struct journal_record done;
	int error;

	done = *record;
	done.modifying = 0;
	memcpy(done.boot, boot, JOURNAL_BOOT_LENGTH + 1U);
	error = journal_append(journal, &done);

	/* Reports 0 once the change will not be put back again. */
	return error;
}

/* Puts one change back and records it over. */
static int
journal_recover_one(
	struct journal *journal,
	int source,
	const char *cache_directory,
	const char *boot,
	const struct journal_record *record)
{
	struct stat status;
	const char *target;
	char temporary[64];
	char beside[PATH_MAX];
	char *cache_path;
	int error;

	cache_path = journal_join(cache_directory, record->cache);
	if (cache_path == NULL)
		return ENOMEM;

	/* A cache file that is gone has nothing left to put back. */
	if (stat(cache_path, &status) != 0) {
		error = errno;
		if (error == ENOENT)
			error = journal_done(journal, record, boot);
		free(cache_path);
		return error;
	}

	/* What another boot left may be half written: the source stays as it is. */
	error = 0;
	target = record->path;
	if (strcmp(record->boot, boot) != 0) {
		error = journal_beside(source, record->path, beside, sizeof(beside));
		target = beside;
	}

	if (error == 0)
		error = journal_copy(source, cache_path, record->path, NULL, temporary, sizeof(temporary));
	if (error == 0) {
		error = journal_replace(source, temporary, target);
		if (error != 0)
			(void)unlinkat(source, temporary, 0);
	}
	if (error == 0)
		error = journal_done(journal, record, boot);
	if (error == 0)
		(void)unlink(cache_path);
	free(cache_path);

	/* Reports 0 once the change is in the source. */
	return error;
}

/* Gives the first <path>.recovered-<number> that is not taken. */
static int
journal_beside(
	int source,
	const char *path,
	char *beside,
	size_t room)
{
	struct stat status;
	const char *leaf;
	unsigned number;
	int directory;
	int written;
	int taken;
	int error;

	for (number = 1U; number <= JOURNAL_TRIES; number++) {
		written = snprintf(beside, room, "%s.recovered-%u", path, number);
		if (written < 0 || (size_t)written >= room)
			return ENAMETOOLONG;
		error = journal_open_parent(source, beside, &directory, &leaf);
		if (error != 0)
			return error;
		taken = fstatat(directory, leaf, &status, AT_SYMLINK_NOFOLLOW) == 0;
		error = errno;
		(void)close(directory);
		if (taken == 0 && error != ENOENT)
			return error;
		if (taken == 0)
			return 0;
	}

	/* Every number is taken. */
	return EEXIST;
}

/* Removes the cache files of contents that no change still needs. */
static void
journal_sweep(
	const char *cache_directory,
	const struct journal_record *records,
	size_t count)
{
	const struct dirent *entry;
	DIR *stream;
	char *path;
	size_t i;

	stream = opendir(cache_directory);
	if (stream == NULL)
		return;

	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		if (strlen(entry->d_name) != JOURNAL_CACHE_LENGTH ||
		    strncmp(entry->d_name, JOURNAL_CACHE_PREFIX, sizeof(JOURNAL_CACHE_PREFIX) - 1U) != 0)
			continue;
		for (i = 0U; i < count; i++) {
			if (strcmp(records[i].cache, entry->d_name) == 0)
				break;
		}
		if (i < count)
			continue;
		path = journal_join(cache_directory, entry->d_name);
		if (path != NULL)
			(void)unlink(path);
		free(path);
	}
	(void)closedir(stream);
}
