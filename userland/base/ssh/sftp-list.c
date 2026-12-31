/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The command ls of sftp.  A directory's names are listed, or the paths a
 * pattern matches; names under the current directory are shown from it.
 * The long form is the server's own line for the file, or with -n or -h
 * one made from the attributes.  Every byte of the server reaches the
 * terminal through xfer_print_name.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "sftp-command.h"

/* The flags ls takes. */
#define LIST_FLAGS		"1afhlnrSt"

/* The room for them, the NUL counted. */
#define LIST_FLAGS_MAX		16U

/* The width of the terminal when it cannot be asked. */
#define LIST_COLUMNS		80U

/* The blanks between the columns. */
#define LIST_GAP		2U

/* A time older than this many seconds shows its year (six months). */
#define LIST_RECENT		(182L * 24L * 60L * 60L)

/*
 * One line of a listing: what is shown, the bytes of the file's own name
 * at its end, the server's long line for it (NULL when there is none) and
 * the attributes.  The strings are allocated.
 */
struct list_item {
	char *shown;
	size_t shown_size;
	size_t name_size;
	char *long_name;
	size_t long_size;
	struct ssh_sftp_attrs attrs;
};

/* The lines of one listing, in the order found. */
struct list_items {
	struct list_item *items;
	size_t count;
	size_t capacity;
};

static int list_directory(struct sftp_session *session, const char *directory, const char *prefix, int all, struct list_items *items);
static int list_matches(struct sftp_session *session, const struct xfer_list *matches, int longs, struct list_items *items);
static int list_long_name(struct sftp_session *session, const char *path, struct xfer_list *parent, char *parent_path, struct list_item *item);
static int list_add(struct list_items *items, const char *shown, size_t shown_size, size_t name_size, const char *long_name, size_t long_size, const struct ssh_sftp_attrs *attrs);
static void list_free(struct list_items *items);
static const char *list_from_here(const struct sftp_session *session, const char *path);
static int list_is_directory(const struct ssh_sftp_attrs *attrs);
static void list_sort(struct list_items *items, const char *seen);
static int list_by_name(const void *first, const void *second);
static int list_by_size(const void *first, const void *second);
static int list_by_time(const void *first, const void *second);
static void list_print(const struct list_items *items, const char *seen);
static void list_print_long(const struct list_item *item, const char *seen);
static void list_mode(const struct ssh_sftp_attrs *attrs, char *mode);
static void list_time(uint32_t seconds, char *out, size_t capacity);
static void list_size(uint64_t size, int human, char *out, size_t capacity);
static void list_decimal(uint64_t value, char *digits);
static unsigned list_width(void);

/*
 * The command ls.
 */
int
sftp_list_command(
	struct sftp_session *session,
	const struct sftp_words *words,
	unsigned index)
{
	struct list_items items;
	struct xfer_list matches;
	struct ssh_sftp_attrs attrs;
	char seen[LIST_FLAGS_MAX];
	char pattern[SFTP_PATTERN_MAX];
	char literal[XFER_PATH_MAX + 1U];
	const char *prefix;
	const char *found;
	size_t length;
	int all;
	int longs;
	int directory;
	int failed;
	int result;
	int error;

	/* The flags, then at most one path. */
	failed = sftp_command_flags("ls", words, &index, LIST_FLAGS, seen, sizeof(seen));
	if (failed != 0)
		return SFTP_FAILED;

	/* -a shows the hidden names; -l and -n give the long form. */
	found = strchr(seen, 'a');
	all = 0;
	if (found != NULL)
		all = 1;

	/* The long form. */
	found = strchr(seen, 'l');
	longs = 0;
	if (found != NULL)
		longs = 1;

	/* -n is a long form too. */
	found = strchr(seen, 'n');
	if (found != NULL)
		longs = 1;

	/* Without a path the current directory, its names shown as they are. */
	memset(&items, 0, sizeof(items));
	if (index >= words->count) {
		result = list_directory(session, session->pwd, "", all, &items);
		if (result == SFTP_DONE) {
			list_sort(&items, seen);
			list_print(&items, seen);
		}

		/* The listing is done with. */
		list_free(&items);
		return result;
	}

	/* The pattern from the current directory. */
	error = sftp_path_pattern(session, words->pattern[index], pattern, sizeof(pattern));
	if (error == 0)
		error = sftp_path_absolute(session, words->literal[index], literal, sizeof(literal));

	/* A path too long ends the command. */
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* The names the pattern matches. */
	memset(&matches, 0, sizeof(matches));
	error = xfer_remote_glob(session->link, pattern, &matches);
	if (error == ENOENT) {
		xfer_list_free(&matches);
		length = strlen(literal);
		fprintf(stderr, "Can't ls: \"");
		xfer_print_name(stderr, (const uint8_t *)literal, length);
		fprintf(stderr, "\" not found\n");
		return SFTP_FAILED;
	}

	/* Another failure of the server. */
	if (error != 0) {
		xfer_list_free(&matches);
		result = sftp_remote_failure(session, error, "Can't ls", literal);
		return result;
	}

	/* One directory is listed; anything else is shown itself. */
	directory = 0;
	if (matches.count == 1U) {
		error = xfer_remote_stat(session->link, matches.entries[0].name, 1, &attrs);
		if (error == 0)
			directory = list_is_directory(&attrs);
	}

	/* The lines of the directory, or of what matched. */
	if (directory) {
		prefix = list_from_here(session, matches.entries[0].name);
		result = list_directory(session, matches.entries[0].name, prefix, all, &items);
	} else {
		result = list_matches(session, &matches, longs, &items);
	}

	/* A listing that was taken is shown. */
	if (result == SFTP_DONE) {
		list_sort(&items, seen);
		list_print(&items, seen);
	}

	/* Names the server sent that may not be used fail the command. */
	if (!directory && matches.refused) {
		fprintf(stderr, "refused a name the server sent\n");
		if (result == SFTP_DONE)
			result = SFTP_FAILED;
	}

	/* Releases both. */
	list_free(&items);
	xfer_list_free(&matches);

	/* The listing or a name failed. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: listed. */
	return SFTP_DONE;
}

/* Takes the entries of a directory, each shown after prefix. */
static int
list_directory(
	struct sftp_session *session,
	const char *directory,
	const char *prefix,
	int all,
	struct list_items *items)
{
	struct xfer_list entries;
	const struct xfer_entry *entry;
	char shown[2U * XFER_PATH_MAX + 2U];
	size_t index;
	size_t length;
	int result;
	int error;

	/* Asks the server. */
	memset(&entries, 0, sizeof(entries));
	error = xfer_remote_list(session->link, directory, &entries);
	if (error != 0) {
		xfer_list_free(&entries);
		result = sftp_remote_failure(session, error, "Can't ls", directory);
		return result;
	}

	/* The prefix, with a "/" after it unless it is empty or ends in one. */
	length = strlen(prefix);
	if (length > XFER_PATH_MAX)
		length = XFER_PATH_MAX;

	/* Every line starts with the prefix. */
	memcpy(shown, prefix, length);
	if (length > 0 && shown[length - 1U] != '/')
		shown[length++] = '/';

	/* Every entry, the hidden ones only with -a. */
	for (index = 0; index < entries.count; index++) {
		entry = &entries.entries[index];
		if (!all &&
		    entry->name_size > 0 &&
		    entry->name[0] == '.')
			continue;

		/* A name too long for the room is left out. */
		if (entry->name_size > XFER_PATH_MAX)
			continue;

		/* The line is the prefix and the name. */
		memcpy(shown + length, entry->name, entry->name_size);
		error = list_add(items, shown, length + entry->name_size, entry->name_size, entry->long_name, entry->long_size, &entry->attrs);
		if (error != 0) {
			xfer_list_free(&entries);
			fprintf(stderr, "Can't ls: %s\n", strerror(error));
			return SFTP_FAILED;
		}
	}

	/* Succeeded: the lines are taken. */
	xfer_list_free(&entries);
	return SFTP_DONE;
}

/* Takes the paths a pattern matched, directories among several marked with "/". */
static int
list_matches(
	struct sftp_session *session,
	const struct xfer_list *matches,
	int longs,
	struct list_items *items)
{
	struct xfer_list parent;
	struct list_item *item;
	struct ssh_sftp_attrs attrs;
	const char *shown;
	const char *name;
	char marked[XFER_PATH_MAX + 2U];
	char parent_path[XFER_PATH_MAX + 1U];
	size_t index;
	size_t length;
	size_t name_size;
	int directory;
	int result;
	int error;

	/* No directory is listed yet for the long lines. */
	memset(&parent, 0, sizeof(parent));
	parent_path[0] = '\0';
	result = SFTP_DONE;
	for (index = 0; index < matches->count; index++) {
		shown = list_from_here(session, matches->entries[index].name);
		length = strlen(shown);
		if (length > XFER_PATH_MAX)
			continue;

		/* A directory shown among several names gets a "/". */
		memcpy(marked, shown, length);
		attrs = matches->entries[index].attrs;
		directory = list_is_directory(&attrs);
		if (directory && matches->count > 1U)
			marked[length++] = '/';

		/* The line is kept with its own name at its end. */
		xfer_last_name(shown, &name, &name_size);
		error = list_add(items, marked, length, name_size, NULL, 0, &attrs);
		if (error != 0) {
			fprintf(stderr, "Can't ls: %s\n", strerror(error));
			result = SFTP_FAILED;
			break;
		}

		/* The long line comes from the listing of the file's directory. */
		if (!longs)
			continue;

		/* The line just added. */
		item = &items->items[items->count - 1U];
		result = list_long_name(session, matches->entries[index].name, &parent, parent_path, item);
		if (result != SFTP_DONE)
			break;
	}

	/* The last directory listed is no longer needed. */
	xfer_list_free(&parent);

	/* A long line or the memory failed. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: the lines are taken. */
	return SFTP_DONE;
}

/* Gives item the server's long line of path, keeping the last directory listed in parent. */
static int
list_long_name(
	struct sftp_session *session,
	const char *path,
	struct xfer_list *parent,
	char *parent_path,
	struct list_item *item)
{
	const struct xfer_entry *entry;
	const char *name;
	const char *slash;
	char directory[XFER_PATH_MAX + 1U];
	size_t name_size;
	size_t length;
	size_t index;
	int result;
	int same;
	int error;

	/* The directory of the path and the name in it. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return SFTP_DONE;

	/* A path right under "/" keeps that "/" as its directory. */
	length = (size_t)(slash - path);
	if (length == 0)
		length = 1U;

	/* Splits the two. */
	memcpy(directory, path, length);
	directory[length] = '\0';
	name = slash + 1;
	name_size = strlen(name);

	/* Lists the directory once. */
	same = strcmp(directory, parent_path);
	if (same != 0) {
		xfer_list_free(parent);
		memcpy(parent_path, directory, length + 1U);
		error = xfer_remote_list(session->link, directory, parent);
		if (error == EPIPE) {
			result = sftp_remote_failure(session, error, "Can't ls", directory);
			return result;
		}
	}

	/* Takes the line of the same name, when the listing has one. */
	for (index = 0; index < parent->count; index++) {
		entry = &parent->entries[index];
		if (entry->name_size != name_size)
			continue;

		/* Of the same bytes. */
		same = memcmp(entry->name, name, name_size);
		if (same != 0)
			continue;


		/* A line the memory cannot hold is left to the attributes. */
		item->long_name = malloc(entry->long_size + 1U);
		if (item->long_name == NULL)
			return SFTP_DONE;

		/* Copies it without a NUL; its size travels with it. */
		memcpy(item->long_name, entry->long_name, entry->long_size);
		item->long_size = entry->long_size;
		break;
	}

	/* Succeeded: the line is taken, or the attributes will make one. */
	return SFTP_DONE;
}

/* Appends one line.  Returns 0 or ENOMEM. */
static int
list_add(
	struct list_items *items,
	const char *shown,
	size_t shown_size,
	size_t name_size,
	const char *long_name,
	size_t long_size,
	const struct ssh_sftp_attrs *attrs)
{
	struct list_item *grown;
	struct list_item *item;
	size_t capacity;

	/* Grows the array by doubling. */
	if (items->count == items->capacity) {
		capacity = items->capacity * 2U + 16U;
		grown = realloc(items->items, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* The larger array is the listing's now. */
		items->items = grown;
		items->capacity = capacity;
	}

	/* Copies the strings. */
	item = &items->items[items->count];
	memset(item, 0, sizeof(*item));
	item->shown = malloc(shown_size + 1U);
	if (item->shown == NULL)
		return ENOMEM;

	/* Keeps what is shown, ended. */
	memcpy(item->shown, shown, shown_size);
	item->shown[shown_size] = '\0';
	item->shown_size = shown_size;
	item->name_size = name_size;
	if (long_name != NULL) {
		item->long_name = malloc(long_size + 1U);
		if (item->long_name == NULL) {
			free(item->shown);
			return ENOMEM;
		}

		/* The server's line too. */
		memcpy(item->long_name, long_name, long_size);
		item->long_size = long_size;
	}

	/* The attributes and the count. */
	item->attrs = *attrs;
	items->count++;

	/* Succeeded: the line is kept. */
	return 0;
}

/* Frees the lines. */
static void
list_free(
	struct list_items *items)
{
	size_t index;

	/* Releases the strings, then the array. */
	for (index = 0; index < items->count; index++) {
		free(items->items[index].shown);
		free(items->items[index].long_name);
	}

	/* Then the array. */
	free(items->items);
	memset(items, 0, sizeof(*items));
}

/* Returns path from the current directory when it is under it. */
static const char *
list_from_here(
	const struct sftp_session *session,
	const char *path)
{
	size_t length;
	int same;

	/* "/" is the start of every path. */
	length = strlen(session->pwd);
	if (length == 1U &&
	    path[0] == '/' &&
	    path[1] != '\0')
		return path + 1;

	/* Takes off the current directory and its "/". */
	same = strncmp(path, session->pwd, length);
	if (same == 0 &&
	    path[length] == '/' &&
	    path[length + 1U] != '\0')
		return path + length + 1U;

	/* The current directory itself is shown as nothing. */
	if (same == 0 && path[length] == '\0')
		return "";

	/* Elsewhere the whole path is shown. */
	return path;
}

/* Returns whether the attributes are those of a directory. */
static int
list_is_directory(
	const struct ssh_sftp_attrs *attrs)
{
	/* The type travels in the permissions. */
	if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) == 0)
		return 0;

	/* A directory. */
	if (S_ISDIR((mode_t)attrs->permissions))
		return 1;

	/* Succeeded: anything else. */
	return 0;
}

/* Sorts by name, or with -S by size or with -t by time; -r turns the order round; -f leaves it. */
static void
list_sort(
	struct list_items *items,
	const char *seen)
{
	struct list_item swapped;
	int (*compare)(const void *, const void *);
	const char *found;
	size_t index;

	/* -f keeps the server's order. */
	found = strchr(seen, 'f');
	if (found != NULL || items->count == 0)
		return;

	/* By name, unless -t or -S say otherwise; -S wins over -t. */
	compare = list_by_name;
	found = strchr(seen, 't');
	if (found != NULL)
		compare = list_by_time;

	/* By size. */
	found = strchr(seen, 'S');
	if (found != NULL)
		compare = list_by_size;

	/* Orders the lines. */
	qsort(items->items, items->count, sizeof(items->items[0]), compare);

	/* -r. */
	found = strchr(seen, 'r');
	if (found == NULL)
		return;

	/* Swaps the ends toward the middle. */
	for (index = 0; index < items->count / 2U; index++) {
		swapped = items->items[index];
		items->items[index] = items->items[items->count - 1U - index];
		items->items[items->count - 1U - index] = swapped;
	}
}

/* Orders two lines by the bytes of what is shown. */
static int
list_by_name(
	const void *first,
	const void *second)
{
	const struct list_item *one;
	const struct list_item *other;
	int order;

	/* The strings are compared as they are. */
	one = first;
	other = second;
	order = strcmp(one->shown, other->shown);

	/* Succeeded: their order. */
	return order;
}

/* Orders two lines by size, the larger first. */
static int
list_by_size(
	const void *first,
	const void *second)
{
	const struct list_item *one;
	const struct list_item *other;
	int result;

	/* The larger file comes first; equal ones by name. */
	one = first;
	other = second;
	if (one->attrs.size > other->attrs.size)
		return -1;

	/* The smaller file comes after. */
	if (one->attrs.size < other->attrs.size)
		return 1;

	/* Equal ones are ordered by name. */
	result = list_by_name(first, second);

	/* Succeeded: their order. */
	return result;
}

/* Orders two lines by modification time, the newer first. */
static int
list_by_time(
	const void *first,
	const void *second)
{
	const struct list_item *one;
	const struct list_item *other;
	int result;

	/* The newer file comes first; equal ones by name. */
	one = first;
	other = second;
	if (one->attrs.mtime > other->attrs.mtime)
		return -1;

	/* The older file comes after. */
	if (one->attrs.mtime < other->attrs.mtime)
		return 1;

	/* Equal ones are ordered by name. */
	result = list_by_name(first, second);

	/* Succeeded: their order. */
	return result;
}

/* Prints the lines: long, one a line, or in columns across the terminal. */
static void
list_print(
	const struct list_items *items,
	const char *seen)
{
	const char *found;
	const struct list_item *item;
	size_t index;
	size_t width;
	size_t widest;
	size_t columns;
	size_t column;
	size_t taken;
	int longs;
	int one;

	/* The long form. */
	found = strchr(seen, 'l');
	longs = 0;
	if (found != NULL)
		longs = 1;

	/* -n is a long form too. */
	found = strchr(seen, 'n');
	if (found != NULL)
		longs = 1;

	/* Printed so, there are no columns to work out. */
	if (longs) {
		for (index = 0; index < items->count; index++)
			list_print_long(&items->items[index], seen);

		/* All printed. */
		return;
	}

	/* The widest name decides the columns. */
	found = strchr(seen, '1');
	one = 0;
	if (found != NULL)
		one = 1;

	/* The widest of what is shown. */
	widest = 0;
	for (index = 0; index < items->count; index++) {
		width = xfer_name_width((const uint8_t *)items->items[index].shown, items->items[index].shown_size);
		if (width > widest)
			widest = width;
	}

	/* As many columns as the terminal holds, and at least one. */
	columns = list_width() / (widest + LIST_GAP);
	if (columns == 0 || one)
		columns = 1;

	/* Prints across, each name filled to the width of a column. */
	column = 0;
	for (index = 0; index < items->count; index++) {
		item = &items->items[index];
		xfer_print_name(stdout, (const uint8_t *)item->shown, item->shown_size);
		column++;
		if (column == columns || index + 1U == items->count) {
			fputc('\n', stdout);
			column = 0;
			continue;
		}

		/* Fills to the next column. */
		taken = xfer_name_width((const uint8_t *)item->shown, item->shown_size);
		for (; taken < widest + LIST_GAP; taken++)
			fputc(' ', stdout);
	}
}

/* Prints one line of the long form. */
static void
list_print_long(
	const struct list_item *item,
	const char *seen)
{
	const char *found;
	char mode[11];
	char size[24];
	char when[32];
	size_t prefix;
	size_t end;
	int numeric;
	int human;
	int same;

	/* The server's line ends with the name; what is shown takes its place. */
	found = strchr(seen, 'n');
	numeric = 0;
	if (found != NULL)
		numeric = 1;

	/* And -h sizes in units. */
	found = strchr(seen, 'h');
	human = 0;
	if (found != NULL)
		human = 1;

	/* Neither asked for: the server's own line. */
	if (!numeric &&
	    !human &&
	    item->long_name != NULL &&
	    item->long_size >= item->name_size) {
		prefix = item->long_size - item->name_size;
		end = item->shown_size;
		if (end > item->name_size && item->shown[end - 1U] == '/')
			end--;

		/* The server's line is split only when it ends with the name. */
		same = memcmp(item->long_name + prefix, item->shown + end - item->name_size, item->name_size);
		if (same == 0) {
			xfer_print_name(stdout, (const uint8_t *)item->long_name, prefix);
			xfer_print_name(stdout, (const uint8_t *)item->shown, item->shown_size);
		} else {
			xfer_print_name(stdout, (const uint8_t *)item->long_name, item->long_size);
		}

		/* Ends the line. */
		fputc('\n', stdout);
		return;
	}

	/* A line made from the attributes, the owners as numbers. */
	list_mode(&item->attrs, mode);
	list_size(item->attrs.size, human, size, sizeof(size));
	list_time(item->attrs.mtime, when, sizeof(when));
	printf("%s    ? %-8lu %-8lu %8s %s ", mode, (unsigned long)item->attrs.uid, (unsigned long)item->attrs.gid, size, when);
	xfer_print_name(stdout, (const uint8_t *)item->shown, item->shown_size);
	fputc('\n', stdout);
}

/* Writes the ten characters of the type and the mode. */
static void
list_mode(
	const struct ssh_sftp_attrs *attrs,
	char *mode)
{
	static const char letters[] = "rwxrwxrwx";
	mode_t permissions;
	unsigned bit;

	/* Unknown without the permissions. */
	memcpy(mode, "??????????", 11U);
	if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) == 0)
		return;

	/* What the server said of the file. */
	permissions = (mode_t)attrs->permissions;

	/* The type. */
	mode[0] = '-';
	if (S_ISDIR(permissions))
		mode[0] = 'd';
	else if (S_ISLNK(permissions))
		mode[0] = 'l';
	else if (S_ISCHR(permissions))
		mode[0] = 'c';
	else if (S_ISBLK(permissions))
		mode[0] = 'b';
	else if (S_ISFIFO(permissions))
		mode[0] = 'p';
	else if (S_ISSOCK(permissions))
		mode[0] = 's';

	/* The nine permissions, and the three special bits over them. */
	for (bit = 0; bit < 9U; bit++) {
		mode[1U + bit] = '-';
		if ((permissions & (0400U >> bit)) != 0)
			mode[1U + bit] = letters[bit];
	}

	/* The set-user-ID bit shows over the owner's execute. */
	if ((permissions & S_ISUID) != 0) {
		mode[3] = 'S';
		if ((permissions & S_IXUSR) != 0)
			mode[3] = 's';
	}

	/* The set-group-ID bit over the group's. */
	if ((permissions & S_ISGID) != 0) {
		mode[6] = 'S';
		if ((permissions & S_IXGRP) != 0)
			mode[6] = 's';
	}

	/* The sticky bit over the others'. */
	if ((permissions & S_ISVTX) != 0) {
		mode[9] = 'T';
		if ((permissions & S_IXOTH) != 0)
			mode[9] = 't';
	}
}

/* Writes a time as ls does: the time of day when recent, else the year. */
static void
list_time(
	uint32_t seconds,
	char *out,
	size_t capacity)
{
	struct tm *parts;
	time_t when;
	time_t now;
	size_t length;
	const char *format;

	/* The local form of the time. */
	when = (time_t)seconds;
	now = time(NULL);
	parts = localtime(&when);
	if (parts == NULL) {
		(void)snprintf(out, capacity, "?");
		return;
	}

	/* A recent time shows the hour, another the year. */
	format = "%b %d %H:%M";
	if (when > now || now - when > (time_t)LIST_RECENT)
		format = "%b %d  %Y";

	/* The date, or "?" when it does not fit. */
	length = strftime(out, capacity, format, parts);
	if (length == 0) {
		(void)snprintf(out, capacity, "?");
		return;
	}

	/* A day of one digit is filled with a blank. */
	if (length > 4U && out[4] == '0')
		out[4] = ' ';
}

/* Writes a size in bytes, or with -h in the largest unit that keeps it under 1024, rounded. */
static void
list_size(
	uint64_t size,
	int human,
	char *out,
	size_t capacity)
{
	static const char units[] = "BKMGTPE";
	char digits[24];
	uint64_t scaled;
	uint64_t number;
	unsigned fraction;
	unsigned unit;

	/* The count of bytes. */
	if (!human || size < 1024U) {
		list_decimal(size, digits);
		if (human)
			(void)snprintf(out, capacity, "%sB", digits);
		else
			(void)snprintf(out, capacity, "%s", digits);

		/* Small enough for one unit: the bytes themselves. */
		return;
	}

	/* Divides by 1024 while it is that large, keeping the rest of the last step. */
	scaled = size;
	for (unit = 1U; unit < 6U && scaled / 1024U >= 1024U; unit++)
		scaled /= 1024U;

	/* The whole part of the largest unit and its tenth, rounded. */
	number = scaled / 1024U;
	fraction = (unsigned)((10U * (scaled % 1024U) + 512U) / 1024U);
	if (fraction == 10U) {
		number++;
		fraction = 0;
	}

	/* From 100 on without the decimal. */
	if (number >= 100U) {
		if (fraction >= 5U)
			number++;

		/* The whole number alone. */
		list_decimal(number, digits);
		(void)snprintf(out, capacity, "%s%c", digits, units[unit]);
		return;
	}

	/* With one decimal. */
	list_decimal(number, digits);
	(void)snprintf(out, capacity, "%s.%u%c", digits, fraction, units[unit]);
}

/* Writes a number of 64 bits in decimal into 24 bytes. */
static void
list_decimal(
	uint64_t value,
	char *digits)
{
	char reversed[24];
	unsigned count;
	unsigned index;

	/* The digits come out lowest first. */
	count = 0;
	do {
		reversed[count++] = (char)('0' + value % 10U);
		value /= 10U;
	} while (value != 0);
	for (index = 0; index < count; index++)
		digits[index] = reversed[count - 1U - index];

	/* Ends the string. */
	digits[count] = '\0';
}

/* Returns the columns of the terminal on stdout. */
static unsigned
list_width(void)
{
	struct winsize window;
	int failed;

	/* Asks the terminal. */
	failed = ioctl(STDOUT_FILENO, TIOCGWINSZ, &window);
	if (failed != 0 || window.ws_col == 0)
		return LIST_COLUMNS;

	/* Succeeded: its width. */
	return window.ws_col;
}
