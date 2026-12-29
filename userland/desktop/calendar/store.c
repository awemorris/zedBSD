/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's events and memos on the disk (WS155 p002, plan/ws155/
 * phase001/phase.md section 1), under a root (~/Documents/Calendar):
 *
 *   <Work|Personal|Family|Study>/<UID>.ics  one event (iCalendar VEVENT)
 *   Memos/<UID>.ics                          one memo kept on a day (VJOURNAL)
 *   memo.txt                                 the application's memo
 *
 * One file for each thing, so that a folder synchronized with the cloud
 * rarely has two machines write the same file; a change writes a file
 * beside it and renames it over it, a deletion removes it.  Another program
 * may put files of any name there: an item is written back to, and removed
 * from, the file it was read from.  A change reads that file again and
 * writes anew only the lines of the values changed, so that what the store
 * does not hold (other lines, other components) stays; a change that cannot
 * be written so is refused.  The files are read when the store opens.
 * Times are the local time without a zone (iCalendar's floating times); a
 * time in UTC ("Z") from another program is read into the local time.  Only
 * the window's thread touches the store.
 */

#include "calendar.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The longest path, line and file read, with its NUL. */
#define STORE_PATH_MAX		2048U
#define STORE_ROOT_MAX		512U
#define STORE_LINE_MAX		4096U
#define STORE_FILE_MAX		65536U

/*
 * The longest UID and time zone's name a change compares and keeps, with
 * their NUL, the longest name of a component, and how deep they nest.
 */
#define STORE_UID_MAX		1024U
#define STORE_ZONE_MAX		128U
#define STORE_KIND_MAX		24U
#define STORE_DEPTH_MAX		8

/* The folder of the memos kept on days, and the application's memo's file. */
#define STORE_MEMOS		"Memos"
#define STORE_MEMO_FILE		"memo.txt"

/* The longest line of an iCalendar file before it is folded (RFC 5545 section 3.1). */
#define STORE_FOLD		75U

/* How a file wrote a time, so that a changed one is written the same way. */
struct store_form {
	char zone[STORE_ZONE_MAX];
	int utc;
};

/*
 * One component of a file's text (an event, a memo, a time zone): where it
 * stands, where new lines of it go (before its first part, else before its
 * end), and what a change of it must know.  It is filled by one reading of
 * the text and lives no longer than that text.
 */
struct store_part {
	size_t begin;
	size_t insert;
	size_t end;
	char kind[STORE_KIND_MAX];
	char uid[STORE_UID_MAX];
	struct cal_date date;
	struct cal_date end_date;
	int all_day;
	int end_all_day;
	int minute;
	int has_start;
	int has_end;
	int has_duration;
	int repeats;
	struct store_form start_form;
	struct store_form end_form;
};

/* Which of an item's values are written anew: its day and times, title, calendar and words. */
struct store_change {
	int time;
	int title;
	int list;
	int words;
};

/* The folders of the calendars, in their order, and their colors. */
static const char *const store_lists[CAL_LISTS] = { "Work", "Personal", "Family", "Study" };
static const kl_color store_colors[CAL_LISTS] = {
	KL_RGB(0x3b82f6),
	KL_RGB(0xef4444),
	KL_RGB(0x22c55e),
	KL_RGB(0xf5b82e)
};

/* The root folder (empty while the store is closed). */
static char store_root[STORE_ROOT_MAX];

/* The events and memos (allocated), how many, and the room. */
static struct cal_item *store_items;
static size_t store_count;
static size_t store_capacity;

/* The application's memo (allocated, never NULL while the store is open). */
static char *store_memo;

/* The number in the next UID made, so that two made in one second differ. */
static unsigned long store_serial;

static int store_load_folder(const char *folder, int memo, enum cal_list list);
static int store_load_file(const char *path, int memo, enum cal_list list);
static int store_parse(char *text, struct cal_item *item);
static void store_parse_line(char *line, struct cal_item *item, int *inside, int *nested, int *start_set);
static int store_parse_digits(const char *text, size_t count, int *out);
static int store_parse_time(const char *name, const char *value, struct cal_date *date, int *minute, int *all_day);
static int store_write(const struct cal_item *item);
static int store_read(const char *path, char *text, size_t *length);
static void store_compare(const struct cal_item *old, const struct cal_item *made, struct store_change *change);
static int store_rewrite(const struct cal_item *old, const struct cal_item *made, const struct store_change *change, const char *from, const char *to);
static int store_remove(const struct cal_item *item, const char *path);
static void store_line(const char *text, size_t length, size_t *at, char *line, size_t size);
static int store_property(char *line, char **parameters, char **value);
static int store_scan(const char *text, size_t length, size_t *at, int *calendars, struct store_part *part);
static int store_scan_property(const char *name, const char *parameters, const char *value, struct store_part *part);
static void store_form_of(const char *parameters, const char *value, struct store_form *form);
static int store_target(const char *text, size_t length, const struct cal_item *item, struct store_part *target);
static int store_others(const char *text, size_t length, const struct store_part *target, int *repeats, int *foreign);
static int store_same_event(const struct store_part *part, const struct store_part *target);
static int store_spans(const struct store_part *part);
static int store_replaces(const char *name, const struct store_change *change);
static size_t store_put_fields(char *text, size_t at, size_t size, const struct cal_item *item, const struct store_change *change, const struct store_part *form);
static void store_time_line(char *line, size_t size, const char *name, const struct cal_date *date, int minute, const struct store_form *form);
static int store_copy(char *out, size_t *at, const char *from, size_t length);
static size_t store_put(char *text, size_t at, size_t size, const char *line);
static size_t store_put_escaped(char *text, size_t at, size_t size, const char *name, const char *value);
static void store_unescape(char *value);
static int store_words_copy(const char *words, char **copy);
static int store_reserve(void);
static int store_append(const struct cal_item *item);
static void store_free_item(struct cal_item *item);
static void store_path(const struct cal_item *item, char *path, size_t size);
static int store_write_file(const char *path, const char *text, size_t length);

/*
 * Opens the store at a root folder (its folders made when they are not
 * there) and reads every event, memo and the application's memo.
 * Returns 0 or an errno value.
 */
int
cal_store_open(
	const char *root)
{
	char path[STORE_PATH_MAX];
	FILE *file;
	size_t length;
	int list;
	int error;

	/* The root and its folders. */
	cal_store_close();
	(void)snprintf(store_root, sizeof(store_root), "%s", root);
	(void)mkdir(store_root, 0700);
	for (list = 0; list < CAL_LISTS; list++) {
		(void)snprintf(path, sizeof(path), "%s/%s", store_root, store_lists[list]);
		(void)mkdir(path, 0700);
		error = store_load_folder(path, 0, (enum cal_list)list);
		if (error != 0)
			return error;
	}

	/* The memos kept on days. */
	(void)snprintf(path, sizeof(path), "%s/%s", store_root, STORE_MEMOS);
	(void)mkdir(path, 0700);
	error = store_load_folder(path, 1, CAL_WORK);
	if (error != 0)
		return error;

	/* The application's memo (empty when there is none). */
	store_memo = calloc(1U, CAL_MEMO_MAX);
	if (store_memo == NULL)
		return ENOMEM;
	(void)snprintf(path, sizeof(path), "%s/%s", store_root, STORE_MEMO_FILE);
	file = fopen(path, "r");
	if (file != NULL) {
		length = fread(store_memo, 1U, CAL_MEMO_MAX - 1U, file);
		store_memo[length] = '\0';
		fclose(file);
	}

	/* Succeeded: everything is read. */
	return 0;
}

/*
 * Frees everything the store holds.
 */
void
cal_store_close(void)
{
	size_t index;

	/* Each item. */
	for (index = 0; index < store_count; index++)
		store_free_item(&store_items[index]);

	/* The array and the memo. */
	free(store_items);
	store_items = NULL;
	store_count = 0;
	store_capacity = 0;
	free(store_memo);
	store_memo = NULL;
	store_root[0] = '\0';
}

/*
 * Reports the events and memos kept, and how many there are.
 */
const struct cal_item *
cal_items(
	size_t *count)
{
	/* The items read and kept. */
	*count = store_count;
	return store_items;
}

/*
 * Keeps an event: a new one (index -1) gets a UID and is added, an old
 * one is written again (moved to its calendar's folder when its calendar
 * changed).  item->text is the event's DESCRIPTION (NULL or empty for
 * none; it may be the kept item's own), copied before anything is written;
 * a memo's words stay as kept.  *kept is its index.  Returns 0 or an errno
 * value; on an error the file and the kept item are as they were.
 */
int
cal_store_save_event(
	long index,
	const struct cal_item *item,
	long *kept)
{
	struct store_change change;
	struct cal_item made;
	struct cal_item *old;
	struct stat found;
	char old_path[STORE_PATH_MAX];
	char new_path[STORE_PATH_MAX];
	char *words;
	int moved;
	int status;
	int error;

	/* The index asked about, until the event is kept. */
	*kept = index;

	/* A new event: its words and its place made first (a failure after the file is written would keep it twice), then written and added. */
	if (index < 0) {
		made = *item;
		made.memo = 0;
		error = store_words_copy(item->text, &words);
		if (error != 0)
			return error;
		made.text = words;
		error = store_reserve();
		if (error != 0) {
			free(words);
			return error;
		}

		/* Its UID and its file's name. */
		store_serial++;
		(void)snprintf(made.uid, sizeof(made.uid), "%lld-%lu-%ld@keiland", (long long)time(NULL), store_serial, (long)getpid());
		(void)snprintf(made.file, sizeof(made.file), "%s.ics", made.uid);
		error = store_write(&made);
		if (error != 0) {
			free(words);
			return error;
		}

		/* Succeeded: the event is kept, with its words. */
		store_items[store_count] = made;
		store_count++;
		*kept = (long)store_count - 1L;
		return 0;
	}

	/* An old one that is there. */
	if ((size_t)index >= store_count)
		return EINVAL;
	old = &store_items[index];
	store_path(old, old_path, sizeof(old_path));

	/* Its new fields (its UID and file stay; a memo's words too). */
	made = *item;
	(void)snprintf(made.uid, sizeof(made.uid), "%s", old->uid);
	made.memo = old->memo;
	(void)snprintf(made.file, sizeof(made.file), "%s", old->file);

	/* An event's words are copied before anything is written: they may be the kept ones. */
	words = NULL;
	made.text = old->text;
	if (!old->memo) {
		error = store_words_copy(item->text, &words);
		if (error != 0)
			return error;
		made.text = words;
	}

	/* What changed from what was read; times not changed stay as they were read. */
	store_compare(old, &made, &change);
	if (!change.time) {
		made.date = old->date;
		made.all_day = old->all_day;
		made.start = old->start;
		made.end = old->end;
	}

	/* A calendar changed: the file keeps its name, unless the other folder has something of that name. */
	moved = change.list;
	if (moved) {
		store_path(&made, new_path, sizeof(new_path));
		status = lstat(new_path, &found);
		if (status == 0) {
			store_serial++;
			(void)snprintf(made.file, sizeof(made.file), "%lld-%lu-%ld@keiland.ics", (long long)time(NULL), store_serial, (long)getpid());
		}
	}

	/* The file written again; a failure leaves the old file and the kept item as they were. */
	store_path(&made, new_path, sizeof(new_path));
	error = store_rewrite(old, &made, &change, old_path, new_path);
	if (error != 0) {
		free(words);
		return error;
	}

	/* A calendar changed: the file in the old folder goes (a file already gone does not matter). */
	if (moved) {
		status = unlink(old_path);
		if (status != 0)
			(void)status;
	}

	/* The kept item takes the new fields, and an event its new words. */
	if (!old->memo)
		free(old->text);
	*old = made;

	/* Succeeded: the event is kept. */
	*kept = index;
	return 0;
}

/*
 * Removes an event or a memo kept on a day: its file, and its place (the
 * items after it move up one).  Returns 0 or an errno value.
 */
int
cal_store_delete(
	long index)
{
	char path[STORE_PATH_MAX];
	int error;

	/* An item that is there. */
	if (index < 0 || (size_t)index >= store_count)
		return EINVAL;

	/* Its lines out of its file, or the file when nothing else is in it. */
	store_path(&store_items[index], path, sizeof(path));
	error = store_remove(&store_items[index], path);
	if (error != 0)
		return error;

	/* Its place. */
	store_free_item(&store_items[index]);
	memmove(&store_items[index], &store_items[index + 1], (store_count - (size_t)index - 1U) * sizeof(store_items[0]));
	store_count--;

	/* Succeeded: the item is gone. */
	return 0;
}

/*
 * Keeps a memo on a day: its first line as its title, all of its words as
 * its text.  Returns 0 or an errno value.
 */
int
cal_store_add_memo(
	const struct cal_date *date,
	const char *text)
{
	struct cal_item made;
	size_t length;
	int error;

	/* The memo: the day, a UID, the first line, the words. */
	memset(&made, 0, sizeof(made));
	made.memo = 1;
	made.date = *date;
	made.all_day = 1;
	store_serial++;
	(void)snprintf(made.uid, sizeof(made.uid), "%lld-%lu-%ld-memo@keiland", (long long)time(NULL), store_serial, (long)getpid());
	(void)snprintf(made.file, sizeof(made.file), "%s.ics", made.uid);
	length = strcspn(text, "\n");
	if (length >= sizeof(made.title))
		length = sizeof(made.title) - 1U;
	memcpy(made.title, text, length);
	made.title[length] = '\0';
	made.text = (char *)text;

	/* Written, then kept. */
	error = store_write(&made);
	if (error != 0)
		return error;
	error = store_append(&made);
	if (error != 0)
		return error;

	/* Succeeded: the memo is on the day. */
	return 0;
}

/*
 * Reports the application's memo ("" when the store is closed).
 */
const char *
cal_store_memo(void)
{
	/* No store. */
	if (store_memo == NULL)
		return "";

	/* Its words. */
	return store_memo;
}

/*
 * Keeps the application's memo (its file written again).
 */
int
cal_store_set_memo(
	const char *text)
{
	char path[STORE_PATH_MAX];
	int error;

	/* No store. */
	if (store_memo == NULL)
		return EINVAL;

	/* Kept, then written. */
	(void)snprintf(store_memo, CAL_MEMO_MAX, "%s", text);
	(void)snprintf(path, sizeof(path), "%s/%s", store_root, STORE_MEMO_FILE);
	error = store_write_file(path, store_memo, strlen(store_memo));
	if (error != 0)
		return error;

	/* Succeeded: the memo is kept. */
	return 0;
}

/*
 * Reports a calendar's name (the name of its folder too).
 */
const char *
cal_list_name(
	enum cal_list list)
{
	/* A calendar not known. */
	if ((unsigned)list >= CAL_LISTS)
		return "";

	/* Its name. */
	return store_lists[list];
}

/*
 * Reports a calendar's color.
 */
kl_color
cal_list_color(
	enum cal_list list)
{
	/* A calendar not known. */
	if ((unsigned)list >= CAL_LISTS)
		return KL_RGB(0x828282);

	/* Its color. */
	return store_colors[list];
}

/* Reads every .ics file of a folder. */
static int
store_load_folder(
	const char *folder,
	int memo,
	enum cal_list list)
{
	char path[STORE_PATH_MAX + 256U + 2U];
	struct dirent *entry;
	size_t length;
	DIR *directory;
	int differs;
	int error;

	/* The folder (none: nothing in it). */
	directory = opendir(folder);
	if (directory == NULL)
		return 0;

	/* Each .ics file. */
	error = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* Another file. */
		length = strlen(entry->d_name);
		if (length <= 4U)
			continue;
		differs = strcmp(entry->d_name + length - 4U, ".ics");
		if (differs != 0)
			continue;

		/* Its item. */
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		error = store_load_file(path, memo, list);
		if (error != 0)
			break;
	}

	/* The folder is read; a failure to keep an item ends it. */
	closedir(directory);
	if (error != 0)
		return error;

	/* Succeeded: the folder is read. */
	return 0;
}

/* Reads one .ics file into an item (a file that is not one event or memo is skipped). */
static int
store_load_file(
	const char *path,
	int memo,
	enum cal_list list)
{
	struct cal_item item;
	const char *name;
	size_t length;
	char *text;
	int parsed;
	int error;

	/* The file's bytes. */
	text = malloc(STORE_FILE_MAX);
	if (text == NULL)
		return ENOMEM;

	/* A file not read whole still shows what was read; one not read at all is skipped. */
	error = store_read(path, text, &length);
	if (error != 0 && error != ENOTSUP) {
		free(text);
		return 0;
	}

	/* Its event or memo, of the folder's calendar, and its file's name. */
	memset(&item, 0, sizeof(item));
	item.memo = memo;
	item.list = list;
	name = strrchr(path, '/') + 1;
	(void)snprintf(item.file, sizeof(item.file), "%s", name);
	parsed = store_parse(text, &item);
	if (!parsed) {
		free(text);
		free(item.text);
		return 0;
	}

	/* Kept (its words copied). */
	error = store_append(&item);
	free(item.text);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the item is read. */
	return 0;
}

/* Reads an iCalendar text (its lines unfolded) into an item; 1 when it held one event or memo with a day. */
static int
store_parse(
	char *text,
	struct cal_item *item)
{
	char *read_at;
	char *write_at;
	char *line;
	char *next;
	int inside;
	int nested;
	int start_set;

	/* Unfolded: a line end followed by a space or a tab joins the lines. */
	read_at = text;
	write_at = text;
	while (*read_at != '\0') {
		/* A fold after CR LF. */
		if (read_at[0] == '\r' && read_at[1] == '\n' && (read_at[2] == ' ' || read_at[2] == '\t')) {
			read_at += 3;
			continue;
		}

		/* A fold after a bare line feed. */
		if (read_at[0] == '\n' && (read_at[1] == ' ' || read_at[1] == '\t')) {
			read_at += 2;
			continue;
		}

		/* Any other byte. */
		*write_at = *read_at;
		write_at++;
		read_at++;
	}

	/* The unfolded text's end. */
	*write_at = '\0';

	/* Each line of the first VEVENT or VJOURNAL. */
	inside = 0;
	nested = 0;
	start_set = 0;
	for (line = text; line != NULL && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next = '\0';
			next++;
		}

		/* Without its CR. */
		line[strcspn(line, "\r")] = '\0';
		store_parse_line(line, item, &inside, &nested, &start_set);
		if (inside < 0)
			break;
	}

	/* Only an item with a day. */
	if (!start_set)
		return 0;

	/* An item. */
	return 1;
}

/*
 * Reads one line of an item: inside is 1 within its VEVENT or VJOURNAL, -1
 * after its end; nested counts the parts (such as an alarm) open within it.
 */
static void
store_parse_line(
	char *line,
	struct cal_item *item,
	int *inside,
	int *nested,
	int *start_set)
{
	struct cal_date end;
	char *colon;
	char *name_end;
	char *copied;
	size_t length;
	int all_day;
	int minute;
	int same;
	int error;

	/* A part within the item begins: none of its lines, nor of the parts within it, is the item's. */
	if (*inside == 1) {
		same = strncmp(line, "BEGIN:", 6U);
		if (same == 0) {
			(*nested)++;
			return;
		}

		/* The part's lines, to its end. */
		if (*nested > 0) {
			same = strncmp(line, "END:", 4U);
			if (same == 0)
				(*nested)--;
			return;
		}
	}

	/* The start and the end of the component. */
	same = strcmp(line, "BEGIN:VEVENT");
	if (same != 0)
		same = strcmp(line, "BEGIN:VJOURNAL");
	if (same == 0) {
		*inside = 1;
		return;
	}

	/* Its end. */
	same = strcmp(line, "END:VEVENT");
	if (same != 0)
		same = strcmp(line, "END:VJOURNAL");
	if (same == 0 && *inside == 1) {
		*inside = -1;
		return;
	}

	/* Lines outside it. */
	if (*inside != 1)
		return;

	/* The name (before its parameters) and the value. */
	colon = strchr(line, ':');
	if (colon == NULL)
		return;
	*colon = '\0';
	colon++;
	name_end = strchr(line, ';');

	/* The name alone. */
	if (name_end != NULL)
		*name_end = '\0';

	/* The UID. */
	same = strcmp(line, "UID");
	if (same == 0) {
		(void)snprintf(item->uid, sizeof(item->uid), "%s", colon);
		return;
	}

	/* The title. */
	same = strcmp(line, "SUMMARY");
	if (same == 0) {
		store_unescape(colon);
		(void)snprintf(item->title, sizeof(item->title), "%s", colon);
		return;
	}

	/* Its words. */
	same = strcmp(line, "DESCRIPTION");
	if (same == 0) {
		store_unescape(colon);
		length = strlen(colon);
		copied = malloc(length + 1U);
		if (copied == NULL)
			return;
		memcpy(copied, colon, length + 1U);
		free(item->text);
		item->text = copied;
		return;
	}

	/* The start (its day). */
	same = strcmp(line, "DTSTART");
	if (same == 0) {
		error = store_parse_time(line, colon, &item->date, &minute, &all_day);
		if (error != 0)
			return;
		item->all_day = all_day;
		item->start = minute;
		*start_set = 1;
		return;
	}

	/* The end (its time only, on the start's day). */
	same = strcmp(line, "DTEND");
	if (same == 0) {
		error = store_parse_time(line, colon, &end, &minute, &all_day);
		if (error == 0 && !all_day)
			item->end = minute;
	}
}

/* Reads count decimal digits into *out; returns 0 or EINVAL. */
static int
store_parse_digits(
	const char *text,
	size_t count,
	int *out)
{
	size_t index;
	int value;

	/* Every byte must be an ASCII digit before any further byte is read. */
	value = 0;
	for (index = 0; index < count; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;
		value = value * 10 + (text[index] - '0');
	}
	*out = value;
	return 0;
}

/*
 * Reads a date or a date and time ("20261007", "20261007T100000",
 * "20261007T010000Z" in UTC, made local); all_day is 1 for a date.
 */
static int
store_parse_time(
	const char *name,
	const char *value,
	struct cal_date *date,
	int *minute,
	int *all_day)
{
	struct tm parts;
	struct tm local;
	struct tm *converted;
	time_t moment;
	int year;
	int month;
	int day;
	int days;
	int hour;
	int minutes;
	int second;
	int utc;
	int error;

	UNUSED_PARAMETER(name);
	if (value == NULL)
		return EINVAL;

	/* The date: YYYYMMDD, all decimal digits within the Gregorian calendar. */
	error = store_parse_digits(value, 4U, &year);
	if (error != 0)
		return EINVAL;
	error = store_parse_digits(value + 4, 2U, &month);
	if (error != 0)
		return EINVAL;
	error = store_parse_digits(value + 6, 2U, &day);
	if (error != 0)
		return EINVAL;
	if (year < 1 || month < 1 || month > 12)
		return EINVAL;
	days = cal_days_in_month(year, month);
	if (day < 1 || day > days)
		return EINVAL;

	/* A date alone. */
	if (value[8] == '\0') {
		date->year = year;
		date->month = month;
		date->day = day;
		*minute = 0;
		*all_day = 1;
		return 0;
	}
	if (value[8] != 'T')
		return EINVAL;

	/* The time after T: HHMM, optional SS, optional trailing Z. */
	error = store_parse_digits(value + 9, 2U, &hour);
	if (error != 0)
		return EINVAL;
	error = store_parse_digits(value + 11, 2U, &minutes);
	if (error != 0)
		return EINVAL;
	if (hour > 23 || minutes > 59)
		return EINVAL;
	utc = 0;
	if (value[13] == '\0') {
		utc = 0;
	} else if (value[13] == 'Z' && value[14] == '\0') {
		utc = 1;
	} else {
		error = store_parse_digits(value + 13, 2U, &second);
		if (error != 0 || second > 60)
			return EINVAL;
		if (value[15] == '\0')
			utc = 0;
		else if (value[15] == 'Z' && value[16] == '\0')
			utc = 1;
		else
			return EINVAL;
	}

	/* In UTC: the local day and time of that moment. */
	if (utc != 0) {
		memset(&parts, 0, sizeof(parts));
		parts.tm_year = year - 1900;
		parts.tm_mon = month - 1;
		parts.tm_mday = day;
		parts.tm_hour = hour;
		parts.tm_min = minutes;
		errno = 0;
		moment = timegm(&parts);
		if (moment == (time_t)-1 && errno != 0)
			return EINVAL;
		converted = localtime_r(&moment, &local);
		if (converted == NULL)
			return EINVAL;
		year = local.tm_year + 1900;
		month = local.tm_mon + 1;
		day = local.tm_mday;
		hour = local.tm_hour;
		minutes = local.tm_min;
	}

	/* Succeeded: the day and time are read. */
	date->year = year;
	date->month = month;
	date->day = day;
	*minute = hour * 60 + minutes;
	*all_day = 0;
	return 0;
}

/* Writes a new item's file (an event as a VEVENT, a memo as a VJOURNAL). */
static int
store_write(
	const struct cal_item *item)
{
	struct store_change change;
	const char *component;
	char path[STORE_PATH_MAX];
	char line[256];
	char *text;
	size_t length;
	int error;

	/* The text. */
	text = malloc(STORE_FILE_MAX);
	if (text == NULL)
		return ENOMEM;
	length = 0;
	length = store_put(text, length, STORE_FILE_MAX, "BEGIN:VCALENDAR");
	length = store_put(text, length, STORE_FILE_MAX, "VERSION:2.0");
	length = store_put(text, length, STORE_FILE_MAX, "PRODID:-//Keiland//Calendar//EN");
	component = "VEVENT";
	if (item->memo)
		component = "VJOURNAL";
	(void)snprintf(line, sizeof(line), "BEGIN:%s", component);
	length = store_put(text, length, STORE_FILE_MAX, line);
	(void)snprintf(line, sizeof(line), "UID:%s", item->uid);
	length = store_put(text, length, STORE_FILE_MAX, line);

	/* Every value of the item: a memo has no calendar. */
	change.time = 1;
	change.title = 1;
	change.list = !item->memo;
	change.words = 1;
	length = store_put_fields(text, length, STORE_FILE_MAX, item, &change, NULL);

	/* The ends. */
	(void)snprintf(line, sizeof(line), "END:%s", component);
	length = store_put(text, length, STORE_FILE_MAX, line);
	length = store_put(text, length, STORE_FILE_MAX, "END:VCALENDAR");

	/* Written. */
	store_path(item, path, sizeof(path));
	error = ENOSPC;
	if (length < STORE_FILE_MAX)
		error = store_write_file(path, text, length);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the item. */
	return 0;
}

/*
 * Reads a file into a room of STORE_FILE_MAX bytes, with a NUL after them.
 * Returns 0, ENOTSUP when the text is not the whole file (more bytes, a
 * failed read, or a NUL within), or the errno of a file that is not opened.
 */
static int
store_read(
	const char *path,
	char *text,
	size_t *length)
{
	size_t as_text;
	FILE *file;
	int past;
	int failed;

	/* The file. */
	*length = 0;
	text[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return errno;

	/* Up to the most a file keeps, and whether anything is past that. */
	*length = fread(text, 1U, STORE_FILE_MAX - 1U, file);
	text[*length] = '\0';
	past = fgetc(file);
	failed = ferror(file);
	fclose(file);

	/* Not all of the file is in the text. */
	as_text = strlen(text);
	if (past != EOF || failed != 0 || as_text != *length)
		return ENOTSUP;

	/* Succeeded: the text is the file. */
	return 0;
}

/* Finds which values of an item differ from what was read. */
static void
store_compare(
	const struct cal_item *old,
	const struct cal_item *made,
	struct store_change *change)
{
	const char *old_words;
	const char *words;
	int old_end;
	int end;
	int same;

	/* The day, and whether it lasts all of it. */
	memset(change, 0, sizeof(*change));
	same = cal_same_day(&old->date, &made->date);
	if (!same || old->all_day != made->all_day)
		change->time = 1;

	/* The times; an end before the start is the start, as the editor has it. */
	old_end = old->end;
	if (old_end < old->start)
		old_end = old->start;
	end = made->end;
	if (end < made->start)
		end = made->start;
	if (!made->all_day && (old->start != made->start || old_end != end))
		change->time = 1;

	/* The title. */
	same = strcmp(old->title, made->title);
	if (same != 0)
		change->title = 1;

	/* The calendar (a memo has none). */
	if (!made->memo && old->list != made->list)
		change->list = 1;

	/* The words. */
	old_words = old->text != NULL ? old->text : "";
	words = made->text != NULL ? made->text : "";
	same = strcmp(old_words, words);
	if (same != 0)
		change->words = 1;
}

/*
 * Writes an item's changed values into the file it was read from, keeping
 * every other line byte for byte, and puts the result at its (perhaps new)
 * place.  Returns 0, ENOTSUP for a change that cannot be written without
 * losing something (the file is then not touched), or another errno value.
 */
static int
store_rewrite(
	const struct cal_item *old,
	const struct cal_item *made,
	const struct store_change *change,
	const char *from,
	const char *to)
{
	struct store_part target;
	char line[STORE_LINE_MAX];
	char *text;
	char *out;
	char *block;
	char *parameters;
	char *value;
	const char *first_end;
	size_t length;
	size_t block_length;
	size_t at;
	size_t line_at;
	size_t next;
	size_t i;
	int bare;
	int depth;
	int property;
	int begins;
	int ends;
	int replaced;
	int repeats;
	int foreign;
	int spans;
	int error;

	/* The file as it is now, the new lines' room and the result's. */
	text = malloc(STORE_FILE_MAX);
	out = malloc(STORE_FILE_MAX);
	block = malloc(STORE_FILE_MAX);
	error = ENOMEM;
	if (text == NULL || out == NULL || block == NULL)
		goto done;
	error = store_read(from, text, &length);
	if (error != 0)
		goto done;

	/* The item's component in it, and what else the file holds. */
	error = store_target(text, length, old, &target);
	if (error != 0)
		goto done;
	error = store_others(text, length, &target, &repeats, &foreign);
	if (error != 0)
		goto done;

	/* A repeating event's days, and an end not on the start's day, would not follow new times. */
	error = ENOTSUP;
	spans = store_spans(&target);
	if (change->time && (repeats || spans))
		goto done;

	/* Moving the file would move other events with it. */
	if (change->list && foreign)
		goto done;

	/* The new lines, ended as the file's first line is. */
	block_length = store_put_fields(block, 0, STORE_FILE_MAX, made, change, &target);
	error = ENOSPC;
	if (block_length >= STORE_FILE_MAX)
		goto done;
	first_end = strchr(text, '\n');
	bare = first_end != NULL && (first_end == text || first_end[-1] != '\r');
	if (bare) {
		at = 0;
		for (i = 0; i < block_length; i++) {
			if (block[i] == '\r')
				continue;
			block[at] = block[i];
			at++;
		}

		/* Shorter by the CRs. */
		block_length = at;
	}

	/* What stands before the component. */
	at = 0;
	error = store_copy(out, &at, text, target.begin);
	if (error != 0)
		goto done;

	/* The component, line by line: the changed values' own lines give way to the new ones. */
	depth = 0;
	for (line_at = target.begin; line_at < target.end; line_at = next) {
		next = line_at;
		store_line(text, length, &next, line, sizeof(line));
		if (line_at == target.insert) {
			error = store_copy(out, &at, block, block_length);
			if (error != 0)
				goto done;
		}

		/* Whether the line opens or closes a part, or is a value of the component itself. */
		property = store_property(line, &parameters, &value);
		begins = property && strcmp(line, "BEGIN") == 0;
		ends = property && strcmp(line, "END") == 0;
		replaced = 0;
		if (depth == 1 && property && !begins && !ends)
			replaced = store_replaces(line, change);
		if (begins)
			depth++;
		if (ends)
			depth--;
		if (replaced)
			continue;

		/* Kept byte for byte, its folds with it. */
		error = store_copy(out, &at, text + line_at, next - line_at);
		if (error != 0)
			goto done;
	}

	/* What stands after it, then the file in place. */
	error = store_copy(out, &at, text + target.end, length - target.end);
	if (error != 0)
		goto done;
	error = store_write_file(to, out, at);

done:
	free(text);
	free(out);
	free(block);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the change. */
	return 0;
}

/*
 * Takes an item out of its file: its component, and with a UID every other
 * one of its kind with that UID (a repeating event's changed days).  A file
 * then holding only time zones is removed; one holding more is written again.
 * A file already gone is no error.  Returns 0 or an errno value.
 */
static int
store_remove(
	const struct cal_item *item,
	const char *path)
{
	struct store_part target;
	struct store_part part;
	char *text;
	char *out;
	size_t length;
	size_t scan_at;
	size_t copied;
	size_t at;
	int calendars;
	int found;
	int removed;
	int zone;
	int others;
	int status;
	int error;

	/* The file as it is now, and the result's room. */
	text = malloc(STORE_FILE_MAX);
	out = malloc(STORE_FILE_MAX);
	error = ENOMEM;
	if (text == NULL || out == NULL)
		goto done;
	error = store_read(path, text, &length);
	if (error == ENOENT) {
		error = 0;
		goto done;
	}

	/* A file not read whole is left. */
	if (error != 0)
		goto done;
	error = store_target(text, length, item, &target);
	if (error != 0)
		goto done;

	/* Each component: the item's are left out of the result. */
	calendars = 0;
	others = 0;
	scan_at = 0;
	copied = 0;
	at = 0;
	for (;;) {
		found = store_scan(text, length, &scan_at, &calendars, &part);
		if (found == 0)
			break;

		/* A text not understood to its end is left as it is. */
		error = ENOTSUP;
		if (found < 0)
			goto done;
		removed = store_same_event(&part, &target);
		if (!removed) {
			zone = strcmp(part.kind, "VTIMEZONE") == 0;
			if (!zone)
				others = 1;
			continue;
		}

		/* What stands between the last one removed and this one. */
		error = store_copy(out, &at, text + copied, part.begin - copied);
		if (error != 0)
			goto done;
		copied = part.end;
	}

	/* Nothing else in it: the file goes. */
	if (!others) {
		error = 0;
		status = unlink(path);
		if (status != 0 && errno != ENOENT)
			error = errno;
		goto done;
	}

	/* The rest written again. */
	error = store_copy(out, &at, text + copied, length - copied);
	if (error != 0)
		goto done;
	error = store_write_file(path, out, at);

done:
	free(text);
	free(out);
	if (error != 0)
		return error;

	/* Succeeded: the item is out of the file. */
	return 0;
}

/*
 * Reads the line at *at with the lines folded onto it, without their ends,
 * into a room (cut to it), and moves *at past them.
 */
static void
store_line(
	const char *text,
	size_t length,
	size_t *at,
	char *line,
	size_t size)
{
	size_t used;

	/* Each physical line of it. */
	used = 0;
	for (;;) {
		while (*at < length && text[*at] != '\n') {
			if (text[*at] != '\r' && used + 1U < size) {
				line[used] = text[*at];
				used++;
			}

			(*at)++;
		}

		/* Its line feed. */
		if (*at < length)
			(*at)++;

		/* A line starting with a space or a tab goes on with it. */
		if (*at >= length || (text[*at] != ' ' && text[*at] != '\t'))
			break;
		(*at)++;
	}

	/* The line's end. */
	line[used] = '\0';
}

/*
 * Splits a line in place into its name (left in line), its parameters (NULL
 * for none) and its value; a colon or semicolon within quotes is not one.
 * Returns 0 for a line without a value.
 */
static int
store_property(
	char *line,
	char **parameters,
	char **value)
{
	size_t at;
	int quoted;

	/* The first colon outside quotes ends the name and parameters. */
	*parameters = NULL;
	*value = NULL;
	quoted = 0;
	for (at = 0; line[at] != '\0'; at++) {
		if (line[at] == '"')
			quoted = !quoted;
		if (quoted)
			continue;

		/* The first semicolon ends the name. */
		if (line[at] == ';' && *parameters == NULL) {
			line[at] = '\0';
			*parameters = line + at + 1U;
		} else if (line[at] == ':') {
			line[at] = '\0';
			*value = line + at + 1U;
			return 1;
		}
	}

	/* No value. */
	return 0;
}

/*
 * Reads the next component of a file's text from *at (the VCALENDAR around
 * them counted in *calendars).  Returns 1 for one, 0 at the text's end, -1
 * for a text whose components are not closed as they were opened.
 */
static int
store_scan(
	const char *text,
	size_t length,
	size_t *at,
	int *calendars,
	struct store_part *part)
{
	char open[STORE_DEPTH_MAX][STORE_KIND_MAX];
	char line[STORE_LINE_MAX];
	char *parameters;
	char *value;
	size_t line_at;
	size_t kind_length;
	int property;
	int begins;
	int ends;
	int calendar;
	int differs;
	int depth;
	int error;

	/* The next component's first line. */
	memset(part, 0, sizeof(*part));
	depth = 0;
	while (*at < length) {
		line_at = *at;
		store_line(text, length, at, line, sizeof(line));
		property = store_property(line, &parameters, &value);
		begins = property && strcmp(line, "BEGIN") == 0;
		ends = property && strcmp(line, "END") == 0;

		/* The calendar around the components. */
		calendar = depth == 0 && (begins || ends) && strcmp(value, "VCALENDAR") == 0;
		if (calendar) {
			*calendars += begins ? 1 : -1;
			if (*calendars < 0)
				return -1;
			continue;
		}

		/* A component or a part of it opens. */
		if (begins) {
			kind_length = strlen(value);
			if (depth == STORE_DEPTH_MAX || kind_length >= STORE_KIND_MAX)
				return -1;
			if (depth == 0) {
				part->begin = line_at;
				memcpy(part->kind, value, kind_length + 1U);
			} else if (depth == 1 && part->insert == 0U) {
				part->insert = line_at;
			}

			/* Its name, for its end. */
			memcpy(open[depth], value, kind_length + 1U);
			depth++;
			continue;
		}

		/* One closes: the one opened last. */
		if (ends) {
			if (depth == 0)
				return -1;
			depth--;
			differs = strcmp(value, open[depth]);
			if (differs != 0)
				return -1;
			if (depth != 0)
				continue;
			if (part->insert == 0U)
				part->insert = line_at;
			part->end = *at;
			return 1;
		}

		/* A value of the component itself. */
		if (depth != 1 || !property)
			continue;
		error = store_scan_property(line, parameters, value, part);
		if (error != 0)
			return -1;
	}

	/* The text's end: nothing may be open. */
	if (depth != 0 || *calendars != 0)
		return -1;

	/* No more components. */
	return 0;
}

/* Takes one value of a component into what a change must know of it; nonzero for one too long to keep. */
static int
store_scan_property(
	const char *name,
	const char *parameters,
	const char *value,
	struct store_part *part)
{
	size_t length;
	int end_minute;
	int same;
	int error;

	/* The UID, whole. */
	same = strcmp(name, "UID");
	if (same == 0) {
		length = strlen(value);
		if (length >= sizeof(part->uid))
			return ENOTSUP;
		memcpy(part->uid, value, length + 1U);
		return 0;
	}

	/* The start. */
	same = strcmp(name, "DTSTART");
	if (same == 0) {
		error = store_parse_time(name, value, &part->date, &part->minute, &part->all_day);
		if (error == 0) {
			part->has_start = 1;
			store_form_of(parameters, value, &part->start_form);
		}

		/* An end not written takes the start's way. */
		if (!part->has_end)
			part->end_form = part->start_form;
		return 0;
	}

	/* The end. */
	same = strcmp(name, "DTEND");
	if (same == 0) {
		part->has_end = 1;
		store_form_of(parameters, value, &part->end_form);
		error = store_parse_time(name, value, &part->end_date, &end_minute, &part->end_all_day);
		if (error != 0)
			part->has_duration = 1;
		return 0;
	}

	/* A length instead of an end. */
	same = strcmp(name, "DURATION");
	if (same == 0) {
		part->has_duration = 1;
		return 0;
	}

	/* A repeating event, or one day of one. */
	same = strcmp(name, "RRULE");
	if (same != 0)
		same = strcmp(name, "RDATE");
	if (same != 0)
		same = strcmp(name, "EXDATE");
	if (same != 0)
		same = strcmp(name, "RECURRENCE-ID");
	if (same == 0)
		part->repeats = 1;

	/* A value a change need not know. */
	return 0;
}

/* Takes the time zone's name (TZID) and whether the time is in UTC from a time's line. */
static void
store_form_of(
	const char *parameters,
	const char *value,
	struct store_form *form)
{
	const char *at;
	size_t length;
	int quoted;
	int differs;

	/* In UTC. */
	memset(form, 0, sizeof(*form));
	form->utc = strchr(value, 'Z') != NULL;

	/* Each parameter, to the zone's. */
	at = parameters;
	while (at != NULL && *at != '\0') {
		quoted = 0;
		for (length = 0; at[length] != '\0'; length++) {
			if (at[length] == '"')
				quoted = !quoted;
			if (at[length] == ';' && !quoted)
				break;
		}

		/* The zone's name, as it stands. */
		differs = strncmp(at, "TZID=", 5U);
		if (differs == 0 && length - 5U < sizeof(form->zone)) {
			memcpy(form->zone, at + 5, length - 5U);
			form->zone[length - 5U] = '\0';
			return;
		}

		/* The next. */
		at += length;
		if (*at == ';')
			at++;
	}
}

/*
 * Finds the component an item was read from: the first event or memo of the
 * file, which must still be that item (its UID, or without one its start).
 * Returns 0, or ENOTSUP for another one or a text not understood.
 */
static int
store_target(
	const char *text,
	size_t length,
	const struct cal_item *item,
	struct store_part *target)
{
	size_t at;
	int calendars;
	int found;
	int event;
	int memo;
	int differs;
	int same;

	/* The first event or memo. */
	at = 0;
	calendars = 0;
	for (;;) {
		found = store_scan(text, length, &at, &calendars, target);
		if (found <= 0)
			return ENOTSUP;
		event = strcmp(target->kind, "VEVENT") == 0;
		memo = strcmp(target->kind, "VJOURNAL") == 0;
		if (event || memo)
			break;
	}

	/* The same UID, as much of it as the item holds. */
	if (item->uid[0] != '\0') {
		differs = strncmp(target->uid, item->uid, sizeof(item->uid) - 1U);
		if (differs != 0)
			return ENOTSUP;
		return 0;
	}

	/* Without one: no UID, and the same start. */
	same = cal_same_day(&target->date, &item->date);
	if (target->uid[0] != '\0' || !target->has_start || !same)
		return ENOTSUP;
	if (target->all_day != item->all_day || (!item->all_day && target->minute != item->start))
		return ENOTSUP;

	/* Succeeded: it is the item's. */
	return 0;
}

/*
 * Reads all the components: whether the item's event repeats, and whether
 * the file holds anything else than it and time zones.  Returns 0, or
 * ENOTSUP for a text not understood to its end.
 */
static int
store_others(
	const char *text,
	size_t length,
	const struct store_part *target,
	int *repeats,
	int *foreign)
{
	struct store_part part;
	size_t at;
	int calendars;
	int found;
	int ours;
	int zone;

	/* Each component. */
	*repeats = 0;
	*foreign = 0;
	at = 0;
	calendars = 0;
	for (;;) {
		found = store_scan(text, length, &at, &calendars, &part);
		if (found < 0)
			return ENOTSUP;
		if (found == 0)
			break;
		ours = store_same_event(&part, target);
		zone = strcmp(part.kind, "VTIMEZONE") == 0;
		if (ours && part.repeats)
			*repeats = 1;
		if (!ours && !zone)
			*foreign = 1;
	}

	/* Succeeded: all are read. */
	return 0;
}

/* Reports whether a component is the item's: itself, or one of its kind with its UID. */
static int
store_same_event(
	const struct store_part *part,
	const struct store_part *target)
{
	int differs;

	/* Itself. */
	if (part->begin == target->begin)
		return 1;

	/* Another of the same UID. */
	if (target->uid[0] == '\0')
		return 0;
	differs = strcmp(part->kind, target->kind);
	if (differs != 0)
		return 0;
	differs = strcmp(part->uid, target->uid);
	return differs == 0;
}

/* Reports whether a component's end is one the store cannot write again: a length, or another day. */
static int
store_spans(
	const struct store_part *part)
{
	struct cal_date next;
	int same;
	int follows;

	/* A length, or no end at all. */
	if (part->has_duration)
		return 1;
	if (!part->has_end)
		return 0;
	if (part->all_day != part->end_all_day)
		return 1;

	/* On the start's day, or for all day the day after it. */
	same = cal_same_day(&part->date, &part->end_date);
	if (same)
		return 0;
	next = part->date;
	cal_add_days(&next, 1);
	follows = cal_same_day(&next, &part->end_date);
	if (part->all_day && follows)
		return 0;

	/* Another day. */
	return 1;
}

/*
 * Reports whether a line of the item's component is one the store writes
 * anew for a change; every other line is kept.
 */
static int
store_replaces(
	const char *name,
	const struct store_change *change)
{
	int same;

	/* When it was written. */
	same = strcmp(name, "DTSTAMP");
	if (same == 0)
		return 1;

	/* Its start and end. */
	same = strcmp(name, "DTSTART");
	if (same != 0)
		same = strcmp(name, "DTEND");
	if (same != 0)
		same = strcmp(name, "DURATION");
	if (same == 0)
		return change->time;

	/* Its title. */
	same = strcmp(name, "SUMMARY");
	if (same == 0)
		return change->title;

	/* Its calendar. */
	same = strcmp(name, "CATEGORIES");
	if (same == 0)
		return change->list;

	/* Its words. */
	same = strcmp(name, "DESCRIPTION");
	if (same == 0)
		return change->words;

	/* A line the store does not hold. */
	return 0;
}

/*
 * Appends the lines of an item's changed values (and when they were written);
 * times take the way the form's component wrote them (NULL: local times).
 * Returns the length after.
 */
static size_t
store_put_fields(
	char *text,
	size_t at,
	size_t size,
	const struct cal_item *item,
	const struct store_change *change,
	const struct store_part *form)
{
	const struct store_form *start_form;
	const struct store_form *end_form;
	struct cal_date next;
	char line[256];
	time_t now;
	struct tm stamp;

	/* When it was written, in UTC. */
	now = time(NULL);
	(void)gmtime_r(&now, &stamp);
	(void)snprintf(line, sizeof(line), "DTSTAMP:%04d%02d%02dT%02d%02d%02dZ", stamp.tm_year + 1900, stamp.tm_mon + 1, stamp.tm_mday, stamp.tm_hour, stamp.tm_min, stamp.tm_sec);
	at = store_put(text, at, size, line);

	/* Its day, or its start and end. */
	start_form = NULL;
	end_form = NULL;
	if (form != NULL) {
		start_form = &form->start_form;
		end_form = &form->end_form;
	}

	/* A memo's day has no end. */
	if (change->time && item->all_day) {
		(void)snprintf(line, sizeof(line), "DTSTART;VALUE=DATE:%04d%02d%02d", item->date.year, item->date.month, item->date.day);
		at = store_put(text, at, size, line);
		if (!item->memo) {
			next = item->date;
			cal_add_days(&next, 1);
			(void)snprintf(line, sizeof(line), "DTEND;VALUE=DATE:%04d%02d%02d", next.year, next.month, next.day);
			at = store_put(text, at, size, line);
		}
	} else if (change->time) {
		store_time_line(line, sizeof(line), "DTSTART", &item->date, item->start, start_form);
		at = store_put(text, at, size, line);
		store_time_line(line, sizeof(line), "DTEND", &item->date, item->end, end_form);
		at = store_put(text, at, size, line);
	}

	/* Its title and words. */
	if (change->title)
		at = store_put_escaped(text, at, size, "SUMMARY", item->title);
	if (change->words &&
	    item->text != NULL &&
	    (item->memo || item->text[0] != '\0'))
		at = store_put_escaped(text, at, size, "DESCRIPTION", item->text);

	/* Its calendar. */
	if (change->list) {
		(void)snprintf(line, sizeof(line), "CATEGORIES:%s", store_lists[item->list]);
		at = store_put(text, at, size, line);
	}

	/* The length with them. */
	return at;
}

/* Makes a timed DTSTART or DTEND line: local, in a zone by name, or in UTC. */
static void
store_time_line(
	char *line,
	size_t size,
	const char *name,
	const struct cal_date *date,
	int minute,
	const struct store_form *form)
{
	struct tm parts;
	struct tm utc;
	time_t moment;

	/* In UTC: the local day and time turned back, as they were read. */
	if (form != NULL && form->utc) {
		memset(&parts, 0, sizeof(parts));
		parts.tm_year = date->year - 1900;
		parts.tm_mon = date->month - 1;
		parts.tm_mday = date->day;
		parts.tm_hour = minute / 60;
		parts.tm_min = minute % 60;
		parts.tm_isdst = -1;
		moment = mktime(&parts);
		(void)gmtime_r(&moment, &utc);
		(void)snprintf(line, size, "%s:%04d%02d%02dT%02d%02d00Z", name, utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min);
		return;
	}

	/* In a zone: its name kept with the time. */
	if (form != NULL && form->zone[0] != '\0') {
		(void)snprintf(line, size, "%s;TZID=%s:%04d%02d%02dT%02d%02d00", name, form->zone, date->year, date->month, date->day, minute / 60, minute % 60);
		return;
	}

	/* The local time without a zone. */
	(void)snprintf(line, size, "%s:%04d%02d%02dT%02d%02d00", name, date->year, date->month, date->day, minute / 60, minute % 60);
}

/* Appends bytes to a file's text being made; ENOSPC when it would be longer than is read. */
static int
store_copy(
	char *out,
	size_t *at,
	const char *from,
	size_t length)
{
	/* Past the most a file keeps. */
	if (*at + length >= STORE_FILE_MAX)
		return ENOSPC;

	/* The bytes. */
	memcpy(out + *at, from, length);
	*at += length;
	return 0;
}

/* Appends a line with its CR LF, folded at 75 bytes (not inside a UTF-8 character); returns the length after. */
static size_t
store_put(
	char *text,
	size_t at,
	size_t size,
	const char *line)
{
	size_t length;
	size_t done;
	size_t part;
	size_t room;

	/* Each piece of the line. */
	length = strlen(line);
	done = 0;
	room = STORE_FOLD;
	while (done < length) {
		/* As much as fits on the line, back to a character's start. */
		part = length - done;
		if (part > room) {
			part = room;
			while (part > 0U && ((unsigned char)line[done + part] & 0xc0U) == 0x80U)
				part--;
		}

		/* The piece, and a fold when more follows. */
		if (at + part + 3U >= size)
			return size;
		memcpy(text + at, line + done, part);
		at += part;
		done += part;
		if (done < length) {
			memcpy(text + at, "\r\n ", 3U);
			at += 3U;
			room = STORE_FOLD - 1U;
		}
	}

	/* The line's end. */
	if (at + 2U >= size)
		return size;
	memcpy(text + at, "\r\n", 2U);
	return at + 2U;
}

/*
 * Appends a property with its text escaped (backslash, semicolon, comma,
 * line ends), however long; size (no room) when it cannot be made.
 */
static size_t
store_put_escaped(
	char *text,
	size_t at,
	size_t size,
	const char *name,
	const char *value)
{
	char *line;
	size_t length;
	size_t index;

	/* Room for the name, the colon, every byte escaped and the NUL. */
	line = malloc(strlen(value) * 2U + strlen(name) + 2U);
	if (line == NULL)
		return size;

	/* The name, then the escaped value. */
	length = strlen(name);
	memcpy(line, name, length);
	line[length] = ':';
	length++;
	for (index = 0; value[index] != '\0'; index++) {
		/* A line end as \n. */
		if (value[index] == '\n') {
			line[length] = '\\';
			line[length + 1U] = 'n';
			length += 2U;
			continue;
		}

		/* A CR is dropped. */
		if (value[index] == '\r')
			continue;

		/* A backslash, a semicolon and a comma escaped. */
		if (value[index] == '\\' || value[index] == ';' || value[index] == ',') {
			line[length] = '\\';
			length++;
		}

		/* The byte. */
		line[length] = value[index];
		length++;
	}

	/* The line's end. */
	line[length] = '\0';

	/* The line, folded into the file's text. */
	at = store_put(text, at, size, line);
	free(line);
	return at;
}

/* Takes the escapes of an iCalendar text away in place. */
static void
store_unescape(
	char *value)
{
	size_t read_at;
	size_t write_at;

	/* Each byte; an escape gives the byte after it (\n a line end). */
	read_at = 0;
	write_at = 0;
	while (value[read_at] != '\0') {
		if (value[read_at] == '\\' && value[read_at + 1U] != '\0') {
			read_at++;
			value[write_at] = value[read_at];
			if (value[read_at] == 'n' || value[read_at] == 'N')
				value[write_at] = '\n';
		} else {
			value[write_at] = value[read_at];
		}

		/* The next. */
		read_at++;
		write_at++;
	}

	/* The text's end. */
	value[write_at] = '\0';
}

/* Copies an event's words for the store: NULL for none; ENOMEM. */
static int
store_words_copy(
	const char *words,
	char **copy)
{
	size_t size;

	/* No words. */
	*copy = NULL;
	if (words == NULL || words[0] == '\0')
		return 0;

	/* A copy of them. */
	size = strlen(words) + 1U;
	*copy = malloc(size);
	if (*copy == NULL)
		return ENOMEM;
	memcpy(*copy, words, size);

	/* Succeeded: the copy is the store's. */
	return 0;
}

/* Makes room in the array for one item more; ENOMEM. */
static int
store_reserve(void)
{
	struct cal_item *grown;
	size_t capacity;

	/* Room already. */
	if (store_count < store_capacity)
		return 0;

	/* Twice as many. */
	capacity = store_capacity * 2U;
	if (capacity == 0U)
		capacity = 64U;
	grown = realloc(store_items, capacity * sizeof(grown[0]));
	if (grown == NULL)
		return ENOMEM;
	store_items = grown;
	store_capacity = capacity;

	/* Succeeded: one more fits. */
	return 0;
}

/* Appends an item (its words copied). */
static int
store_append(
	const struct cal_item *item)
{
	struct cal_item *kept;
	size_t length;
	int error;

	/* Room for one more. */
	error = store_reserve();
	if (error != 0)
		return error;

	/* The item, its words of its own. */
	kept = &store_items[store_count];
	*kept = *item;
	kept->text = NULL;
	if (item->text != NULL) {
		length = strlen(item->text) + 1U;
		kept->text = malloc(length);
		if (kept->text == NULL)
			return ENOMEM;
		memcpy(kept->text, item->text, length);
	}

	/* Succeeded: one more item. */
	store_count++;
	return 0;
}

/* Frees an item's words. */
static void
store_free_item(
	struct cal_item *item)
{
	/* Its words. */
	free(item->text);
	item->text = NULL;
}

/* Makes an item's file's path: its calendar's folder (Memos for a memo) and its file's name. */
static void
store_path(
	const struct cal_item *item,
	char *path,
	size_t size)
{
	/* The folder and the name. */
	if (item->memo)
		(void)snprintf(path, size, "%s/%s/%s", store_root, STORE_MEMOS, item->file);
	else
		(void)snprintf(path, size, "%s/%s/%s", store_root, store_lists[item->list], item->file);
}

/*
 * Writes a file beside its place, on the disk before it is renamed over it,
 * so that a failure leaves the file that was there.  The new file's name is
 * short, as the name it replaces may be as long as a name may be.
 */
static int
store_write_file(
	const char *path,
	const char *text,
	size_t length)
{
	char fresh[STORE_PATH_MAX + 32U];
	const char *slash;
	size_t written;
	FILE *file;
	int closed;
	int status;
	int error;

	/* The new file, in the same folder. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return EINVAL;
	(void)snprintf(fresh, sizeof(fresh), "%.*s/.calendar-%ld.new", (int)(slash - path), path, (long)getpid());
	file = fopen(fresh, "w");
	if (file == NULL)
		return errno;

	/* Its bytes, onto the disk. */
	written = fwrite(text, 1U, length, file);
	status = fflush(file);
	if (status == 0)
		status = fsync(fileno(file));
	closed = fclose(file);
	if (written != length || status != 0 || closed != 0) {
		(void)unlink(fresh);
		return EIO;
	}

	/* In place. */
	status = rename(fresh, path);
	if (status != 0) {
		error = errno;
		(void)unlink(fresh);
		return error;
	}

	/* Succeeded: the file is written. */
	return 0;
}
