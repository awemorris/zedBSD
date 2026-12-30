/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The history of calculations and its file.
 *
 * The file is "history" in the folder: its first line names the form and its
 * version, and each line after it is one calculation, the newest first: the
 * time in seconds since 1970, "d" or "r" for degrees or radians, the
 * expression as calc_expression_write gives it, and the answer as
 * number_to_text gives it, TABs between.  A broken line is skipped; a file
 * that is not this form is never written.
 *
 * Several windows share the file: a save reads it again, takes out the lines
 * this window removed, puts in the calculations it added, and replaces the
 * file in one step, so that another window's calculations stay.  The lock of
 * "history.lock" beside it is held from the reading to the replacing.
 */

#include "history.h"

#include <sys/file.h>
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The file, the name it is written under, the file a writer locks, and its first line. */
#define HISTORY_NAME		"history"
#define HISTORY_NEW_NAME	"history.new"
#define HISTORY_LOCK_NAME	"history.lock"
#define HISTORY_FIRST_LINE	"calculator-history 1"

/* The largest file read, the bytes read at once, and the room of a line: longer ones are skipped. */
#define HISTORY_FILE_MAX	(1024L * 1024L)
#define HISTORY_CHUNK		4096
#define HISTORY_LINE_ROOM	(CALC_TEXT_ROOM + 200)

/* The room of the file's path. */
#define HISTORY_PATH_ROOM	(CALC_HISTORY_PATH + 32)

/* The fields of a line. */
#define HISTORY_FIELDS		4

/* What one reading of the file keeps. */
struct history_reading {
	struct calc_history_entry *entries;	/* CALC_HISTORY_MAX of them. */
	int count;
	const uint64_t *removed;		/* The marks of the lines to leave out. */
	int removed_count;
	int drop_all;				/* Keep no line at all. */
	int lines;				/* The lines met so far. */
	int foreign;				/* The first line is not ours. */
};

/* A calculation to be written, with its time for the sorting. */
struct history_item {
	const struct calc_history_entry *entry;
	int64_t when;
};

/*
 * The file's calculations while a save merges them with the memory's, and the
 * merged order.  Static, so that a save needs no memory that may be lacking.
 */
static struct calc_history_entry history_found[CALC_HISTORY_MAX];
static struct history_item history_order[2 * CALC_HISTORY_MAX];

static int history_lock(const char *folder);
static int history_read(const char *folder, struct history_reading *reading);
static int history_read_open(int fd, struct history_reading *reading);
static void history_take_line(struct history_reading *reading, const char *line, size_t length, int long_line);
static int history_parse(struct calc_history_entry *entry, const char *line, size_t length);
static int history_parse_time(int64_t *when, const char *text, size_t length);
static size_t history_format(const struct calc_history_entry *entry, char *line);
static size_t history_format_time(int64_t when, char *text);
static uint64_t history_mark(const char *line, size_t length);
static void history_note_removed(struct calc_history *history, const struct calc_history_entry *entry);
static int history_merge(const struct calc_history *history, int found);
static void history_sort(struct history_item *items, int count);
static int history_write(const char *folder, int count);
static int history_write_lines(int fd, int count);
static int history_write_all(int fd, const char *bytes, size_t size);
static int history_sync_folder(const char *folder);
static void history_written(struct calc_history *history);

/*
 * Starts a history kept in folder ("" keeps none) with the calculations its
 * file has.  Returns 0 or an errno value; a file that is not a history is
 * then never written.
 */
int
calc_history_open(
	struct calc_history *history,
	const char *folder)
{
	struct history_reading reading;
	size_t length;
	int error;

	/* An empty history, and where it is kept. */
	memset(history, 0, sizeof(*history));
	length = strlen(folder);
	if (length >= sizeof(history->folder))
		return ENAMETOOLONG;
	memcpy(history->folder, folder, length + 1U);
	if (length == 0U)
		return 0;

	/* The calculations the file has. */
	memset(&reading, 0, sizeof(reading));
	reading.entries = history->entries;
	error = history_read(history->folder, &reading);
	if (reading.foreign != 0)
		history->locked = 1;
	if (error != 0)
		return error;
	history->count = reading.count;

	/* Succeeded. */
	return 0;
}

/*
 * Changes where the history is kept: nowhere, or a folder that exists.
 *
 * The calculations in the memory become new ones for a folder, so that the
 * next save writes them all; what was to be taken out of a file before no
 * longer matters.
 */
int
calc_history_keep(
	struct calc_history *history,
	const char *folder)
{
	size_t length;
	int i;

	length = strlen(folder);
	if (length >= sizeof(history->folder))
		return ENAMETOOLONG;
	memcpy(history->folder, folder, length + 1U);

	/* A new place is judged anew when written. */
	history->locked = 0;
	history->removed_count = 0;
	history->cleared = 0;
	history->changed = 0;
	if (length == 0U)
		return 0;

	/* Everything in the memory is to be written. */
	for (i = 0; i < history->count; i++)
		history->entries[i].added = 1;
	history->changed = 1;

	/* Succeeded: the next save writes it. */
	return 0;
}

/*
 * Adds a calculation as the newest.  The same expression in the same unit as
 * the newest one only takes its place with the new time and answer.
 */
void
calc_history_add(
	struct calc_history *history,
	int64_t when,
	enum number_angle unit,
	const struct calc_expression *expression,
	const struct number *answer)
{
	struct calc_history_entry *newest;
	int same;
	int kept;

	if (expression->count == 0)
		return;

	/* The newest again: its line in the file, if it has one, is to go. */
	newest = &history->entries[0];
	same = 0;
	if (history->count > 0 && newest->unit == unit)
		same = calc_expression_same(&newest->expression, expression);
	if (same == 0) {
		/* The others move down; the oldest of a full history drops. */
		kept = history->count;
		if (kept >= CALC_HISTORY_MAX)
			kept = CALC_HISTORY_MAX - 1;
		memmove(&history->entries[1], &history->entries[0], (size_t)kept * sizeof(history->entries[0]));
		history->count = kept + 1;
	} else if (newest->added == 0) {
		history_note_removed(history, newest);
	}

	newest->when = when;
	newest->unit = unit;
	newest->expression = *expression;
	newest->expression.caret = expression->count;
	newest->answer = *answer;
	newest->added = 1;
	history->changed = 1;
}

/*
 * Takes away the calculation at index; a save takes its line out of the file.
 */
void
calc_history_remove(
	struct calc_history *history,
	int index)
{
	int after;

	if (index < 0 || index >= history->count)
		return;

	/* A line the file has is remembered so that the save leaves it out. */
	if (history->entries[index].added == 0)
		history_note_removed(history, &history->entries[index]);

	after = history->count - index - 1;
	memmove(&history->entries[index], &history->entries[index + 1], (size_t)after * sizeof(history->entries[0]));
	history->count--;
	history->changed = 1;
}

/*
 * Takes away every calculation; a save empties the file.
 */
void
calc_history_clear(
	struct calc_history *history)
{
	history->count = 0;
	history->removed_count = 0;
	history->cleared = 1;
	history->changed = 1;
}

/*
 * Brings the file and the memory together and writes the file, when
 * something changed.  Returns 0 or an errno value; on failure the memory is
 * as it was and a later save tries again.
 */
int
calc_history_save(
	struct calc_history *history)
{
	struct history_reading reading;
	int count;
	int lock;
	int error;

	/* Nothing to keep, nowhere to keep it, or a file that is not ours. */
	if (history->folder[0] == '\0')
		return 0;
	if (history->locked != 0)
		return EPERM;
	if (history->changed == 0)
		return 0;
	if (history->removed_count > CALC_HISTORY_MAX)
		return ENOSPC;

	/* No other window's save falls between the reading and the replacing. */
	lock = history_lock(history->folder);
	if (lock < 0)
		return errno;

	/* The file's calculations, without the ones removed here. */
	memset(&reading, 0, sizeof(reading));
	reading.entries = history_found;
	reading.removed = history->removed;
	reading.removed_count = history->removed_count;
	reading.drop_all = history->cleared;
	error = history_read(history->folder, &reading);
	if (reading.foreign != 0)
		history->locked = 1;

	/* The new file, in place of the old one. */
	if (error == 0) {
		count = history_merge(history, reading.count);
		error = history_write(history->folder, count);
	}
	if (error == 0)
		history_written(history);
	(void)close(lock);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Leaves the file with its first line only, keeping the memory's
 * calculations, which are not written back.  Returns 0 or an errno value.
 */
int
calc_history_forget_file(
	struct calc_history *history)
{
	struct history_reading reading;
	int lock;
	int error;
	int i;

	if (history->folder[0] == '\0')
		return 0;
	if (history->locked != 0)
		return EPERM;

	/* No other window's save falls between the reading and the replacing. */
	lock = history_lock(history->folder);
	if (lock < 0)
		return errno;

	/* Only a history is written over. */
	memset(&reading, 0, sizeof(reading));
	reading.entries = history_found;
	reading.drop_all = 1;
	error = history_read(history->folder, &reading);
	if (reading.foreign != 0)
		history->locked = 1;
	if (error == 0)
		error = history_write(history->folder, 0);
	(void)close(lock);
	if (error != 0)
		return error;

	/* Nothing waits to be written. */
	for (i = 0; i < history->count; i++)
		history->entries[i].added = 0;
	history->removed_count = 0;
	history->cleared = 0;
	history->changed = 0;

	/* Succeeded. */
	return 0;
}

/* Takes the lock beside the file; returns its descriptor, held until closed, or -1 with errno set. */
static int
history_lock(
	const char *folder)
{
	char path[HISTORY_PATH_ROOM];
	int fd;
	int result;
	int error;

	(void)snprintf(path, sizeof(path), "%s/%s", folder, HISTORY_LOCK_NAME);
	fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (fd < 0)
		return -1;

	/* Waits for another window's save. */
	do {
		result = flock(fd, LOCK_EX);
	} while (result != 0 && errno == EINTR);
	if (result != 0) {
		error = errno;
		(void)close(fd);
		errno = error;
		return -1;
	}

	/* Succeeded: the lock is held. */
	return fd;
}

/*
 * Reads the folder's file into reading; a missing file is an empty one.  A
 * file that is not a history sets reading->foreign.  Returns 0 or an errno
 * value.
 */
static int
history_read(
	const char *folder,
	struct history_reading *reading)
{
	char path[HISTORY_PATH_ROOM];
	int fd;
	int error;

	(void)snprintf(path, sizeof(path), "%s/%s", folder, HISTORY_NAME);

	/* Not following a link, nor waiting on a pipe put in the file's place. */
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) {
		error = errno;
		if (error == ENOENT)
			return 0;
		if (error == ELOOP)
			reading->foreign = 1;
		return error;
	}

	error = history_read_open(fd, reading);
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads an open file of no more than HISTORY_FILE_MAX bytes, a line at a time. */
static int
history_read_open(
	int fd,
	struct history_reading *reading)
{
	struct stat status;
	char chunk[HISTORY_CHUNK];
	char line[HISTORY_LINE_ROOM];
	size_t length;
	ssize_t got;
	long total;
	int long_line;
	int result;
	int i;

	/* A regular file within the limit, or it is not ours. */
	result = fstat(fd, &status);
	if (result != 0)
		return errno;
	if (!S_ISREG(status.st_mode)) {
		reading->foreign = 1;
		return EINVAL;
	}
	if (status.st_size > (off_t)HISTORY_FILE_MAX) {
		reading->foreign = 1;
		return EFBIG;
	}

	/* The lines, gathered from the chunks; the file may grow while read. */
	length = 0U;
	long_line = 0;
	total = 0L;
	for (;;) {
		got = read(fd, chunk, sizeof(chunk));
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			return errno;
		if (got == 0)
			break;
		total += (long)got;
		if (total > HISTORY_FILE_MAX) {
			reading->foreign = 1;
			return EFBIG;
		}
		for (i = 0; i < (int)got; i++) {
			if (chunk[i] == '\n') {
				history_take_line(reading, line, length, long_line);
				length = 0U;
				long_line = 0;
			} else if (length < sizeof(line)) {
				line[length] = chunk[i];
				length++;
			} else {
				long_line = 1;
			}
		}
	}

	/* A last line without its newline, and a file without even a first one. */
	if (length > 0U || long_line != 0)
		history_take_line(reading, line, length, long_line);
	if (reading->lines == 0)
		reading->foreign = 1;
	if (reading->foreign != 0)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Takes one line: the first names the form, the others hold calculations. */
static void
history_take_line(
	struct history_reading *reading,
	const char *line,
	size_t length,
	int long_line)
{
	struct calc_history_entry *entry;
	uint64_t mark;
	size_t first;
	int order;
	int parsed;
	int i;

	reading->lines++;
	if (reading->lines == 1) {
		first = strlen(HISTORY_FIRST_LINE);
		order = -1;
		if (long_line == 0 && length == first)
			order = memcmp(line, HISTORY_FIRST_LINE, first);
		if (order != 0)
			reading->foreign = 1;
		return;
	}

	/* A foreign file's lines, lines too long and those over the limit are left. */
	if (reading->foreign != 0 || long_line != 0)
		return;
	if (reading->drop_all != 0 || reading->count >= CALC_HISTORY_MAX)
		return;

	/* A line this window removed. */
	mark = history_mark(line, length);
	for (i = 0; i < reading->removed_count; i++) {
		if (reading->removed[i] == mark)
			return;
	}

	entry = &reading->entries[reading->count];
	parsed = history_parse(entry, line, length);
	if (parsed != 0)
		reading->count++;
}

/* Reads a calculation's line into entry.  Returns 0 for a broken one. */
static int
history_parse(
	struct calc_history_entry *entry,
	const char *line,
	size_t length)
{
	size_t start[HISTORY_FIELDS];
	size_t size[HISTORY_FIELDS];
	enum number_status status;
	size_t i;
	int field;
	int read;
	int good;

	/* The four fields, the TABs between them. */
	field = 0;
	start[0] = 0U;
	for (i = 0U; i < length; i++) {
		if (line[i] != '\t')
			continue;
		if (field == HISTORY_FIELDS - 1)
			return 0;
		size[field] = i - start[field];
		field++;
		start[field] = i + 1U;
	}
	if (field != HISTORY_FIELDS - 1)
		return 0;
	size[field] = length - start[field];

	/* The time and the unit. */
	good = history_parse_time(&entry->when, line + start[0], size[0]);
	if (good == 0 || size[1] != 1U)
		return 0;
	if (line[start[1]] == 'd')
		entry->unit = NUMBER_DEGREES;
	else if (line[start[1]] == 'r')
		entry->unit = NUMBER_RADIANS;
	else
		return 0;

	/* An expression that holds something, and its answer. */
	calc_expression_clear(&entry->expression);
	read = calc_expression_read(&entry->expression, line + start[2], size[2]);
	if (read == 0 || entry->expression.count == 0)
		return 0;
	status = number_from_text(&entry->answer, line + start[3], size[3]);
	if (status != NUMBER_OK)
		return 0;
	entry->added = 0;

	/* Succeeded. */
	return 1;
}

/* Reads a time: digits, with "-" before 1970.  Returns 0 for what is not one. */
static int
history_parse_time(
	int64_t *when,
	const char *text,
	size_t length)
{
	uint64_t value;
	uint64_t limit;
	uint64_t digit;
	size_t i;
	int negative;

	negative = 0;
	i = 0U;
	if (length > 0U && text[0] == '-') {
		negative = 1;
		i = 1U;
	}
	if (i >= length)
		return 0;

	/* The digits, within what the time holds. */
	limit = (uint64_t)INT64_MAX;
	value = 0U;
	for (; i < length; i++) {
		if (text[i] < '0' || text[i] > '9')
			return 0;
		digit = (uint64_t)(text[i] - '0');
		if (value > (limit - digit) / 10U)
			return 0;
		value = value * 10U + digit;
	}

	*when = (int64_t)value;
	if (negative != 0)
		*when = -(int64_t)value;

	/* Succeeded. */
	return 1;
}

/* Writes an entry's line, without its newline, into HISTORY_LINE_ROOM bytes.  Returns its length. */
static size_t
history_format(
	const struct calc_history_entry *entry,
	char *line)
{
	size_t length;
	size_t added;

	length = history_format_time(entry->when, line);
	line[length++] = '\t';
	line[length++] = entry->unit == NUMBER_RADIANS ? 'r' : 'd';
	line[length++] = '\t';

	added = calc_expression_write(&entry->expression, line + length, HISTORY_LINE_ROOM - length);
	length += added;
	line[length++] = '\t';
	added = number_to_text(&entry->answer, line + length, HISTORY_LINE_ROOM - length);
	length += added;

	/* Succeeded: the line's length. */
	return length;
}

/* Writes a time as digits.  Returns their length. */
static size_t
history_format_time(
	int64_t when,
	char *text)
{
	char digits[24];
	uint64_t value;
	size_t length;
	size_t count;

	length = 0U;
	value = (uint64_t)when;
	if (when < 0) {
		text[length++] = '-';
		value = (uint64_t)(-(when + 1)) + 1U;
	}

	/* The digits from the last, then in their order. */
	count = 0U;
	do {
		digits[count++] = (char)('0' + (int)(value % 10U));
		value /= 10U;
	} while (value != 0U);
	while (count > 0U)
		text[length++] = digits[--count];

	/* Succeeded: the length. */
	return length;
}

/* The mark of a line: its 64-bit FNV-1a. */
static uint64_t
history_mark(
	const char *line,
	size_t length)
{
	uint64_t mark;
	uint64_t prime;
	size_t i;

	mark = ((uint64_t)0xcbf29ce4UL << 32) | (uint64_t)0x84222325UL;
	prime = ((uint64_t)0x100UL << 32) | (uint64_t)0x1b3UL;
	for (i = 0U; i < length; i++) {
		mark ^= (uint64_t)(unsigned char)line[i];
		mark *= prime;
	}

	/* Succeeded: the mark. */
	return mark;
}

/* Remembers the line of an entry the file has, to take it out at the save. */
static void
history_note_removed(
	struct calc_history *history,
	const struct calc_history_entry *entry)
{
	char line[HISTORY_LINE_ROOM];
	size_t length;

	/* More removals than lines cannot happen; if it did, the save refuses. */
	if (history->removed_count >= CALC_HISTORY_MAX) {
		history->removed_count = CALC_HISTORY_MAX + 1;
		return;
	}

	length = history_format(entry, line);
	history->removed[history->removed_count] = history_mark(line, length);
	history->removed_count++;
}

/*
 * Puts the memory's new calculations and the file's found ones in order, the
 * newest first and one of each run of the same, into history_order.  Returns
 * how many.
 */
static int
history_merge(
	const struct calc_history *history,
	int found)
{
	const struct calc_history_entry *entry;
	const struct calc_history_entry *last;
	int count;
	int kept;
	int same;
	int i;

	/* The memory's first, so that they come first among equal times. */
	count = 0;
	for (i = 0; i < history->count; i++) {
		if (history->entries[i].added == 0)
			continue;
		history_order[count].entry = &history->entries[i];
		history_order[count].when = history->entries[i].when;
		count++;
	}
	for (i = 0; i < found; i++) {
		history_order[count].entry = &history_found[i];
		history_order[count].when = history_found[i].when;
		count++;
	}
	history_sort(history_order, count);

	/* The same calculation running is kept once, the newest; no more than the limit. */
	kept = 0;
	for (i = 0; i < count && kept < CALC_HISTORY_MAX; i++) {
		entry = history_order[i].entry;
		same = 0;
		if (kept > 0) {
			last = history_order[kept - 1].entry;
			if (last->unit == entry->unit)
				same = calc_expression_same(&last->expression, &entry->expression);
		}
		if (same != 0)
			continue;
		history_order[kept] = history_order[i];
		kept++;
	}

	/* Succeeded: the calculations to write. */
	return kept;
}

/* Sorts by time, the newest first, keeping the order of equal times. */
static void
history_sort(
	struct history_item *items,
	int count)
{
	struct history_item moving;
	int i;
	int place;

	for (i = 1; i < count; i++) {
		moving = items[i];
		place = i;
		while (place > 0 && items[place - 1].when < moving.when) {
			items[place] = items[place - 1];
			place--;
		}
		items[place] = moving;
	}
}

/*
 * Writes the first count of history_order as the folder's file: under another
 * name, 0600, flushed, then renamed over the old one, and the folder flushed.
 * A file left under the other name is written over next time.
 */
static int
history_write(
	const char *folder,
	int count)
{
	char path[HISTORY_PATH_ROOM];
	char fresh[HISTORY_PATH_ROOM];
	struct stat status;
	int fd;
	int result;
	int error;

	(void)snprintf(path, sizeof(path), "%s/%s", folder, HISTORY_NAME);
	(void)snprintf(fresh, sizeof(fresh), "%s/%s", folder, HISTORY_NEW_NAME);
	fd = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (fd < 0)
		return errno;

	/* A pipe or a device left under the name is refused; the umask does not decide who reads. */
	error = 0;
	result = fstat(fd, &status);
	if (result != 0)
		error = errno;
	else if (!S_ISREG(status.st_mode))
		error = EINVAL;
	if (error == 0) {
		result = fchmod(fd, 0600);
		if (result != 0)
			error = errno;
	}

	if (error == 0)
		error = history_write_lines(fd, count);
	if (error == 0) {
		result = fsync(fd);
		if (result != 0)
			error = errno;
	}
	result = close(fd);
	if (result != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	/* The new file takes the old one's place only when complete. */
	result = rename(fresh, path);
	if (result != 0)
		return errno;
	error = history_sync_folder(folder);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes the first line and the first count of history_order. */
static int
history_write_lines(
	int fd,
	int count)
{
	char line[HISTORY_LINE_ROOM + 1];
	size_t length;
	int error;
	int i;

	error = history_write_all(fd, HISTORY_FIRST_LINE "\n", strlen(HISTORY_FIRST_LINE) + 1U);
	if (error != 0)
		return error;
	for (i = 0; i < count; i++) {
		length = history_format(history_order[i].entry, line);
		line[length++] = '\n';
		error = history_write_all(fd, line, length);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Writes all of the bytes. */
static int
history_write_all(
	int fd,
	const char *bytes,
	size_t size)
{
	size_t done;
	ssize_t put;

	done = 0U;
	while (done < size) {
		put = write(fd, bytes + done, size - done);
		if (put < 0 && errno == EINTR)
			continue;
		if (put < 0)
			return errno;
		done += (size_t)put;
	}

	/* Succeeded. */
	return 0;
}

/* Flushes the folder, so that the rename survives a crash. */
static int
history_sync_folder(
	const char *folder)
{
	int fd;
	int result;
	int error;

	fd = open(folder, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	error = 0;
	result = fsync(fd);
	if (result != 0 && errno != EINVAL)
		error = errno;
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded: a file system that cannot flush a folder is accepted. */
	return 0;
}

/* After a save: the memory takes the calculations the file now has. */
static void
history_written(
	struct calc_history *history)
{
	struct history_reading reading;
	int error;
	int i;

	/* The merged calculations, read back from the file just written. */
	memset(&reading, 0, sizeof(reading));
	reading.entries = history_found;
	error = history_read(history->folder, &reading);
	if (error == 0) {
		memcpy(history->entries, history_found, (size_t)reading.count * sizeof(history_found[0]));
		history->count = reading.count;
	}

	/* What was waiting is in the file. */
	for (i = 0; i < history->count; i++)
		history->entries[i].added = 0;
	history->removed_count = 0;
	history->cleared = 0;
	history->changed = 0;
}
