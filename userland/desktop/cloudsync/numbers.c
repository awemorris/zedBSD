/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of folder numbers (numbers.h).
 *
 * Opening reads the table of a daemon before on this boot and gives each
 * folder still shown its number again, the last line of a number or of a folder
 * winning, then writes the table anew with what was kept.  A folder is noted
 * once, before its number is answered, with one write.  A table that cannot be
 * read, parsed or written is emptied or left unwritten, and nothing else fails:
 * only running out of memory is told to the caller.
 */

#include "userland/desktop/cloudsync/numbers.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/base/libuserfs/userfs.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <sys/types.h>
#include <unistd.h>

/* No table is read beyond this; a larger one is given up. */
#define NUMBERS_FILE_MAX	(8U * 1024U * 1024U)
/* The most lines a table is given; folders after that are not noted. */
#define NUMBERS_LINES_MAX	65536U
/* Room for an object in the table: every byte of an id as three, and its prefix. */
#define NUMBERS_OBJECT_ROOM	(CL_ID_MAX * 3U + 16U)
/* Room for one line: a number, a space, an object and the newline. */
#define NUMBERS_LINE_ROOM	(NUMBERS_OBJECT_ROOM + 24U)
/* The slots of a set of numbers at the start; it doubles when half full. */
#define NUMBERS_SLOTS		256U
/* The multiplier that spreads numbers over the slots. */
#define NUMBERS_SPREAD		0x9e3779b97f4a7c15ULL

/* A set of numbers, open addressed; 0 is an empty slot. */
struct numbers_set {
	uint64_t *slots;
	size_t room;
	size_t count;
};

/* One folder of the table: its number and its object, encoded. */
struct numbers_line {
	uint64_t node;
	char *object;
};

/* The table of one mount. */
struct cl_numbers {
	pthread_mutex_t lock;		/* guards everything below */
	int descriptor;			/* the table, appended to; -1: no longer written */
	struct numbers_set noted;	/* the numbers in it */
	unsigned lines;			/* the folders' lines in it */
};

static int numbers_read(const char *path, char **text, size_t *length);
static int numbers_parse(char *text, size_t length, const char *boot, struct numbers_line **lines, size_t *count);
static int numbers_parse_line(char *line, struct numbers_line *parsed);
static int numbers_restore(struct cl_account *account, const struct numbers_line *lines, size_t count, struct numbers_set *taken, struct numbers_line *kept, size_t *kept_count);
static int numbers_write_anew(struct cl_numbers *numbers, const char *path, const char *boot, const struct numbers_line *kept, size_t count);
static int numbers_write_all(int descriptor, const char *bytes, size_t length);
static void numbers_empty(const char *path);
static int numbers_set_has(const struct numbers_set *set, uint64_t node);
static int numbers_set_add(struct numbers_set *set, uint64_t node);
static size_t numbers_set_slot(const uint64_t *slots, size_t room, uint64_t node);
static void numbers_told(const char *reason);

/*
 * Reads the table at path, gives the folders it still shows their numbers in
 * the account's tree again, and writes the table anew.  boot is the value that
 * stays while the machine has not stopped: a table of another is given up.
 * To be called before the first request of the mount is served and without the
 * account's lock.  Returns 0 whatever became of the table, else ENOMEM or
 * EINVAL, with *numbers NULL.
 */
int
cl_numbers_open(
	const char *path,
	const char *boot,
	struct cl_account *account,
	struct cl_numbers **numbers)
{
	struct cl_numbers *made;
	struct numbers_set taken;
	struct numbers_line *lines;
	struct numbers_line *kept;
	char *text;
	size_t length;
	size_t count;
	size_t kept_count;
	size_t at;
	int error;

	if (path == NULL || boot == NULL || account == NULL || numbers == NULL)
		return EINVAL;
	*numbers = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->descriptor = -1;
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}

	/* What an earlier daemon left; one that cannot be read or parsed is nothing. */
	text = NULL;
	length = 0U;
	lines = NULL;
	count = 0U;
	error = numbers_read(path, &text, &length);
	if (error == EFBIG)
		numbers_told("size");
	else if (error != 0 && error != ENOENT && error != ENOMEM)
		numbers_told("read");
	if (error == 0)
		error = numbers_parse(text, length, boot, &lines, &count);
	if (error != ENOMEM)
		error = 0;

	/* The folders get their numbers back. */
	memset(&taken, 0, sizeof(taken));
	kept = NULL;
	kept_count = 0U;
	if (error == 0 && count > 0U) {
		kept = calloc(count, sizeof(*kept));
		if (kept == NULL)
			error = ENOMEM;
	}
	if (error == 0 && count > 0U)
		error = numbers_restore(account, lines, count, &taken, kept, &kept_count);

	/* The table anew with what was kept, appended to from here on. */
	if (error == 0) {
		error = numbers_write_anew(made, path, boot, kept, kept_count);
		if (error != 0 && error != ENOMEM) {
			numbers_empty(path);
			numbers_told("write");
			error = 0;
		}
	}
	if (error == 0 && made->descriptor >= 0) {
		made->noted = taken;
		memset(&taken, 0, sizeof(taken));
		made->lines = (unsigned)kept_count;
	}

	for (at = 0U; at < kept_count; at++)
		free(kept[at].object);
	free(kept);
	free(taken.slots);
	free(lines);
	free(text);
	if (error != 0) {
		cl_numbers_close(made);
		return error;
	}
	*numbers = made;

	/* Succeeded: the numbers are back. */
	return 0;
}

/*
 * Notes the number of a folder before it is answered to the kernel; a number
 * noted before is not written again.  A short or failed write empties the table
 * and ends its writing.  Nothing happens for a NULL table.
 */
void
cl_numbers_note(
	struct cl_numbers *numbers,
	uint64_t node,
	const char *object)
{
	char encoded[NUMBERS_OBJECT_ROOM];
	char line[NUMBERS_LINE_ROOM];
	ssize_t written;
	int present;
	int length;
	int status;
	int error;

	if (numbers == NULL || node == 0U || object == NULL)
		return;

	(void)pthread_mutex_lock(&numbers->lock);

	/* Only a new number, while the table is written and not full. */
	present = 1;
	if (numbers->descriptor >= 0 && numbers->lines < NUMBERS_LINES_MAX)
		present = numbers_set_has(&numbers->noted, node);
	error = EINVAL;
	if (present == 0)
		error = cl_account_encode_object(object, encoded, sizeof(encoded));
	if (error != 0) {
		(void)pthread_mutex_unlock(&numbers->lock);
		return;
	}

	/* One line with one write, so that a kill leaves whole lines and at most one cut one. */
	length = snprintf(line, sizeof(line), "%llu %s\n", (unsigned long long)node, encoded);
	written = write(numbers->descriptor, line, (size_t)length);
	if (written != (ssize_t)length) {
		status = ftruncate(numbers->descriptor, 0);
		(void)status;
		(void)close(numbers->descriptor);
		numbers->descriptor = -1;
		numbers_told("write");
	} else {
		/* Without room in the set the folder may be written again, which the reading allows. */
		(void)numbers_set_add(&numbers->noted, node);
		numbers->lines++;
	}

	(void)pthread_mutex_unlock(&numbers->lock);
}

/* Closes the table, which stays for the next daemon.  Nothing for NULL. */
void
cl_numbers_close(
	struct cl_numbers *numbers)
{
	if (numbers == NULL)
		return;
	if (numbers->descriptor >= 0)
		(void)close(numbers->descriptor);
	free(numbers->noted.slots);
	(void)pthread_mutex_destroy(&numbers->lock);
	free(numbers);
}

/* The whole table: ENOENT none, EFBIG too large, else an errno. */
static int
numbers_read(
	const char *path,
	char **text,
	size_t *length)
{
	char *bytes;
	char *grown;
	size_t room;
	size_t used;
	ssize_t got;
	int descriptor;
	int error;

	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0)
		return errno;

	/* Read to the end, the buffer doubling; one byte beyond the limit is too large. */
	bytes = NULL;
	room = 0U;
	used = 0U;
	error = 0;
	for (;;) {
		if (used == room) {
			if (used > NUMBERS_FILE_MAX) {
				error = EFBIG;
				break;
			}
			if (room == 0U)
				room = 4096U;
			else
				room *= 2U;
			grown = realloc(bytes, room + 1U);
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			bytes = grown;
		}
		got = read(descriptor, bytes + used, room - used);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			error = errno;
			break;
		}
		if (got == 0)
			break;
		used += (size_t)got;
	}
	(void)close(descriptor);
	if (error == 0 && used > NUMBERS_FILE_MAX)
		error = EFBIG;
	if (error != 0) {
		free(bytes);
		return error;
	}
	bytes[used] = '\0';
	*text = bytes;
	*length = used;

	/* Succeeded: all of it. */
	return 0;
}

/*
 * The folders' lines, cut in place.  A table of another boot, or with a line
 * that cannot be read, gives none; a last line without its newline, which a
 * daemon killed while writing left, is passed over.
 */
static int
numbers_parse(
	char *text,
	size_t length,
	const char *boot,
	struct numbers_line **lines,
	size_t *count)
{
	struct numbers_line *made;
	char *at;
	char *end;
	char *newline;
	void *zero;
	size_t boot_length;
	size_t rows;
	size_t used;
	int differs;
	int error;

	if (length == 0U)
		return 0;
	zero = memchr(text, '\0', length);
	if (zero != NULL) {
		numbers_told("content");
		return 0;
	}

	/* The first line is the boot's. */
	boot_length = strlen(boot);
	differs = 1;
	if (length > boot_length && text[boot_length] == '\n')
		differs = memcmp(text, boot, boot_length);
	if (differs != 0) {
		numbers_told("boot");
		return 0;
	}

	/* The whole lines after it, counted and then cut. */
	at = text + boot_length + 1U;
	end = text + length;
	while (end > at && end[-1] != '\n')
		end--;
	rows = 0U;
	for (newline = at; newline < end; newline++) {
		if (*newline == '\n')
			rows++;
	}
	if (rows == 0U)
		return 0;
	made = calloc(rows, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	for (used = 0U; used < rows; used++) {
		newline = memchr(at, '\n', (size_t)(end - at));
		*newline = '\0';
		error = numbers_parse_line(at, &made[used]);
		if (error != 0) {
			free(made);
			numbers_told("content");
			return 0;
		}
		at = newline + 1;
	}
	*lines = made;
	*count = rows;

	/* Succeeded: parsed. */
	return 0;
}

/* One line, "<number> <object>": the number not 0, the object one word. */
static int
numbers_parse_line(
	char *line,
	struct numbers_line *parsed)
{
	uint64_t node;
	uint64_t digit;
	char *at;
	char *object;
	char *space;
	size_t length;

	/* The number, in decimal. */
	node = 0U;
	for (at = line; *at >= '0' && *at <= '9'; at++) {
		digit = (uint64_t)(*at - '0');
		if (node > (UINT64_MAX - digit) / 10U)
			return EINVAL;
		node = node * 10U + digit;
	}
	if (at == line || *at != ' ' || node == 0U)
		return EINVAL;

	/* The object, without spaces and no longer than one can be. */
	object = at + 1;
	length = strlen(object);
	space = strchr(object, ' ');
	if (length == 0U || length >= NUMBERS_OBJECT_ROOM || space != NULL)
		return EINVAL;
	parsed->node = node;
	parsed->object = object;

	/* Succeeded: read. */
	return 0;
}

/*
 * Gives the folders their numbers again, from the last line back, so that the
 * last line of a number or of a folder wins.  A line whose folder is not shown
 * any more, or is no folder, is dropped.  taken gets the numbers given, kept
 * the lines of them with each folder's id of now.
 */
static int
numbers_restore(
	struct cl_account *account,
	const struct numbers_line *lines,
	size_t count,
	struct numbers_set *taken,
	struct numbers_line *kept,
	size_t *kept_count)
{
	const struct numbers_line *line;
	struct cl_seen seen;
	char id[CL_ID_MAX + 1U];
	char current[CL_ID_MAX + 1U];
	char encoded[NUMBERS_OBJECT_ROOM];
	char *copy;
	size_t at;
	int present;
	int error;

	cl_account_lock(account);
	error = 0;
	for (at = count; at > 0U && error == 0; at--) {
		line = &lines[at - 1U];
		present = numbers_set_has(taken, line->node);
		if (present != 0)
			continue;

		/* The folder as it is now; an id made here may have become the service's. */
		error = cl_account_decode_item_key(line->object, id, sizeof(id));
		if (error == 0)
			error = cl_tree_get(account->tree, id, &seen);
		if (error != 0) {
			if (error != ENOMEM)
				error = 0;
			continue;
		}
		if (seen.kind != CL_FOLDER || seen.node == USERFS_ROOT_NODE)
			continue;
		present = numbers_set_has(taken, seen.node);
		if (present != 0)
			continue;
		(void)snprintf(current, sizeof(current), "%s", seen.object);

		/* Its number back; one that another thing holds stays with it. */
		error = cl_tree_take(account->tree, current, line->node);
		if (error != 0) {
			if (error != ENOMEM)
				error = 0;
			continue;
		}
		error = numbers_set_add(taken, line->node);
		if (error != 0)
			continue;
		error = cl_account_encode_object(current, encoded, sizeof(encoded));
		if (error != 0) {
			error = 0;
			continue;
		}
		copy = strdup(encoded);
		if (copy == NULL) {
			error = ENOMEM;
			continue;
		}
		kept[*kept_count].node = line->node;
		kept[*kept_count].object = copy;
		(*kept_count)++;
	}
	cl_account_unlock(account);
	if (error != 0)
		return error;

	/* Succeeded: restored. */
	return 0;
}

/* Writes the boot's line and the kept ones into a new file, puts it at path, and appends to it from then on. */
static int
numbers_write_anew(
	struct cl_numbers *numbers,
	const char *path,
	const char *boot,
	const struct numbers_line *kept,
	size_t count)
{
	char temporary[PATH_MAX];
	char line[NUMBERS_LINE_ROOM];
	size_t at;
	int descriptor;
	int written;
	int status;
	int error;

	written = snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path);
	if (written < 0 || (size_t)written >= sizeof(temporary))
		return ENAMETOOLONG;
	descriptor = mkstemp(temporary);
	if (descriptor < 0)
		return errno;
	(void)fcntl(descriptor, F_SETFD, FD_CLOEXEC);

	/* The boot's line, then the folders'. */
	written = snprintf(line, sizeof(line), "%s\n", boot);
	error = numbers_write_all(descriptor, line, (size_t)written);
	for (at = 0U; at < count && error == 0; at++) {
		written = snprintf(line, sizeof(line), "%llu %s\n", (unsigned long long)kept[at].node, kept[at].object);
		error = numbers_write_all(descriptor, line, (size_t)written);
	}

	/* In place whole; the notes that follow are appended. */
	if (error == 0) {
		status = fcntl(descriptor, F_SETFL, O_APPEND);
		if (status != 0)
			error = errno;
	}
	if (error == 0) {
		status = rename(temporary, path);
		if (status != 0)
			error = errno;
	}
	if (error != 0) {
		(void)close(descriptor);
		(void)unlink(temporary);
		return error;
	}
	numbers->descriptor = descriptor;

	/* Succeeded: written. */
	return 0;
}

/* Writes all of length bytes, or returns an errno. */
static int
numbers_write_all(
	int descriptor,
	const char *bytes,
	size_t length)
{
	ssize_t written;

	while (length > 0U) {
		written = write(descriptor, bytes, length);
		if (written < 0 && errno == EINTR)
			continue;
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
		bytes += written;
		length -= (size_t)written;
	}

	/* Succeeded: all written. */
	return 0;
}

/* Empties a table that could not be written anew, so that no old line is read later. */
static void
numbers_empty(
	const char *path)
{
	int descriptor;
	int status;

	descriptor = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0)
		return;
	status = ftruncate(descriptor, 0);
	(void)status;
	(void)close(descriptor);
}

/* 1 when the number is in the set; 0, which marks an empty slot, never is. */
static int
numbers_set_has(
	const struct numbers_set *set,
	uint64_t node)
{
	size_t slot;

	if (set->room == 0U || node == 0U)
		return 0;
	slot = numbers_set_slot(set->slots, set->room, node);
	if (set->slots[slot] == node)
		return 1;
	return 0;
}

/* Puts a number into the set, which doubles when it would be half full. */
static int
numbers_set_add(
	struct numbers_set *set,
	uint64_t node)
{
	uint64_t *grown;
	size_t room;
	size_t slot;
	size_t at;

	if ((set->count + 1U) * 2U > set->room) {
		room = set->room * 2U;
		if (room == 0U)
			room = NUMBERS_SLOTS;
		grown = calloc(room, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		for (at = 0U; at < set->room; at++) {
			if (set->slots[at] == 0U)
				continue;
			slot = numbers_set_slot(grown, room, set->slots[at]);
			grown[slot] = set->slots[at];
		}
		free(set->slots);
		set->slots = grown;
		set->room = room;
	}
	slot = numbers_set_slot(set->slots, set->room, node);
	if (set->slots[slot] == 0U) {
		set->slots[slot] = node;
		set->count++;
	}

	/* Succeeded: it is there. */
	return 0;
}

/* The slot of a number: the one holding it, else the empty one it would take.  The set is never full. */
static size_t
numbers_set_slot(
	const uint64_t *slots,
	size_t room,
	uint64_t node)
{
	size_t slot;

	slot = (size_t)((node * NUMBERS_SPREAD) >> 32) % room;
	while (slots[slot] != 0U && slots[slot] != node)
		slot = (slot + 1U) % room;

	return slot;
}

/* Logs why a table was given up, by its kind alone. */
static void
numbers_told(
	const char *reason)
{
	syslog(LOG_WARNING, "cloudsync: the table of folder numbers was given up (%s)", reason);
}
