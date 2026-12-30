/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's events and memos on the disk, under a root
 * (~/Documents/Calendar):
 *
 *   <Work|Personal|Family|Study>/<name>.ics  events (iCalendar VEVENT)
 *   <other folder>/<name>.ics                 events of a calendar of its own
 *   Memos/<name>.ics                          memos kept on days (VJOURNAL)
 *   memo.txt                                  the application's memo
 *   .original/<folder>/<name>.ics             a file as it was before the
 *                                             first change made to it here
 *   .original/<folder>/<name>.ics.removed     the last content of a file
 *                                             something was removed from, when
 *                                             that name is taken (then
 *                                             .removed-2 and so on)
 *
 * The files are read and written with Calendar core (core/): an item is one
 * series or one event of a file, so a file may give several.  A change
 * writes only the lines of the values changed, so that what this program
 * does not hold (other lines, other components) stays; a change that cannot
 * be written so is refused.  A file another program changed since it was
 * read is not written over (ESTALE).  The last removal keeps the bytes of
 * its file before and after it, so that cal_store_undo puts it back while
 * the file is as the removal left it.
 *
 * Each calendar has a number, given to its name once for as long as the
 * program runs: the four first, then other folders as they are first seen.
 * A folder whose name starts with a dot, the memos' folder, what is not a
 * folder, a link and the folders past the first sixty by name are not shown.
 *
 * cal_store_read and cal_store_scan touch no global state but the numbers of
 * the names (under a lock), so that they may run on a thread of their own;
 * every other function is the window thread's.
 */

#include "calendar.h"

#include "userland/desktop/calendar/core/copy.h"
#include "userland/desktop/calendar/core/folder.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The longest root, with its NUL. */
#define STORE_ROOT_MAX		512U

/* The longest UID this program makes, with its NUL. */
#define STORE_UID_ROOM		96U

/* The memos' number, past the calendars' (0 to CAL_LOCAL_MAX - 1). */
#define STORE_MEMOS		((int)CAL_LOCAL_MAX)

/* The memos' folder. */
#define STORE_MEMOS_FOLDER	"Memos"

/* The room of a folder's name, and the most folders shown beside the four. */
#define STORE_NAME_ROOM		256U
#define STORE_OTHERS_MAX	((size_t)(CAL_LOCAL_MAX - (unsigned)CAL_LISTS))

/* The colors a folder of its own takes. */
#define STORE_COLORS		8U

/* The application's memo's file, and the folder of the files as they were. */
#define STORE_MEMO_FILE		"memo.txt"
#define STORE_ORIGINAL		".original"

/* The names tried for the last content of one file. */
#define STORE_REMOVED_MAX	1000U

/* What an item holds beside what the view shows. */
struct store_entry {
	struct ce_group *group;
	int64_t number;
};

/* The items read from a root, their groups, and a summary of the files. */
struct cal_data {
	struct cal_item *items;
	struct store_entry *entries;
	size_t count;
	size_t room;
	uint64_t stamp;
	unsigned skipped;
	uint64_t there;		/* the numbers of the calendars read */
	unsigned left_out;	/* the folders not shown for being too many */
};

/* The calendars of a root: their numbers, the four first and then by name. */
struct store_list {
	unsigned numbers[CAL_LOCAL_MAX];
	size_t count;
	unsigned left_out;
};

/* The folder read at the moment. */
struct store_reading {
	struct cal_data *data;
	const char *root;
	int folder;
};

/* The minutes before its start a new event reminds at. */
#define STORE_NEW_ALARM		10

static const char *const store_folders[CAL_LISTS] = { "Work", "Personal", "Family", "Study" };

/* The four's colors first; a folder of its own takes one of all eight by its name. */
static const kl_color store_colors[STORE_COLORS] = {
	KL_RGB(0x3b82f6),
	KL_RGB(0xef4444),
	KL_RGB(0x22c55e),
	KL_RGB(0xf5b82e),
	KL_RGB(0x8b5cf6),
	KL_RGB(0x14b8a6),
	KL_RGB(0xec4899),
	KL_RGB(0xf97316)
};

/* The names given numbers past the four; a name written is never moved. */
static pthread_mutex_t store_names_lock = PTHREAD_MUTEX_INITIALIZER;
static char store_names[CAL_LOCAL_MAX][STORE_NAME_ROOM];
static unsigned store_name_count = CAL_LISTS;

/* The root folder (empty while the store is closed). */
static char store_root[STORE_ROOT_MAX];

/* What is kept now. */
static struct cal_data store_data;

/* The application's memo (allocated, never NULL while the store is open). */
static char *store_memo;

/* The number in the next UID made, and the last item number given. */
static unsigned long store_serial;
static int64_t store_last_number;

/*
 * What the last removal did to one file: its name, the bytes before (and who
 * might read it), and the bytes after it, NULL when the file went away.
 */
struct store_removal {
	int ready;
	int folder;
	char file[256];
	unsigned mode;
	char *before;
	size_t before_length;
	char *after;
	size_t after_length;
};

static struct store_removal store_removal;

/* The revision of what is kept: it changes with every change. */
static uint64_t store_revision = 1;

static int store_file_read(void *context, struct ce_file *file);
static int store_list_read(const char *root, struct store_list *list);
static int store_name_compare(const void *left, const void *right);
static int store_number_of(const char *name);
static const char *store_folder_name(int folder);
static uint64_t store_name_hash(const char *name);
static uint64_t store_file_hash(int folder, const char *name, const struct stat *found);
static uint64_t store_path_hash(const char *root, int folder, const char *name);
static uint64_t store_scan_hash(const char *root);
static int store_add(struct cal_data *data, struct ce_group *group, int folder, const char *file, long at);
static int store_item_of(const struct ce_group *group, int folder, const char *file, struct cal_item *item);
static void store_clock_shown(const struct ce_when *when, struct ce_time *clock);
static void store_cut(char *to, size_t room, const char *from);
static void store_remove_at(size_t index);
static void store_path(const char *root, int folder, const char *file, char *path, size_t size);
static int store_keep_original(int folder, const char *file);
static void store_removal_record(int folder, const char *file, char *before, size_t length, unsigned mode);
static int store_keep_removed(int folder, const char *file, int move);
static int store_original_folder(int folder, char *path, size_t size);
static int store_folder_of(const struct cal_item *item);
static void store_new_uid(char *uid, size_t size, const char *suffix);
static int store_set_category(struct ce_part *part, int folder);
static int store_stamp_component(struct ce_part *part);
static void store_set_when(struct ce_event *event, const struct ce_group *before, const struct cal_item *item);
static int store_spans(const struct ce_event *master);
static int store_write_new(const struct ce_group *after, int folder, long *kept);
static int store_refresh(long index, const struct ce_group *after, int folder, const char *file);
static int store_name_taken(const char *name, const char *except, size_t *others);
static int store_remove_file(unsigned list, const char *file);
static size_t store_entries(const char *path);
static int store_read_again(void);

/*
 * Opens the store at a root folder (its folders made when they are not
 * there) and reads every event, memo and the application's memo.
 * Returns 0 or an errno value.
 */
int
cal_store_open(
	const char *root)
{
	struct cal_data *data;
	int error;

	error = cal_store_begin(root);
	if (error != 0)
		return error;
	data = cal_store_read(store_root);
	if (data == NULL)
		return ENOMEM;
	error = cal_store_adopt(data);
	if (error != 0)
		return error;

	/* Succeeded: everything is read. */
	return 0;
}

/*
 * Opens the store at a root folder without reading the events: makes its
 * folders and reads the application's memo.
 */
int
cal_store_begin(
	const char *root)
{
	char path[CE_PATH_MAX];
	FILE *file;
	size_t length;
	int folder;

	cal_store_close();
	(void)snprintf(store_root, sizeof(store_root), "%s", root);
	(void)mkdir(store_root, 0700);
	for (folder = 0; folder < CAL_LISTS; folder++) {
		(void)snprintf(path, sizeof(path), "%s/%s", store_root, store_folders[folder]);
		(void)mkdir(path, 0700);
	}
	(void)snprintf(path, sizeof(path), "%s/%s", store_root, STORE_MEMOS_FOLDER);
	(void)mkdir(path, 0700);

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

	/* Succeeded: the store is open and empty. */
	return 0;
}

/*
 * Reads every event and memo of a root.  Returns NULL when there is no
 * memory.  Safe on a thread of its own.
 */
struct cal_data *
cal_store_read(
	const char *root)
{
	struct store_reading reading;
	struct store_list list;
	char path[CE_PATH_MAX];
	const char *name;
	struct cal_data *data;
	size_t at;
	int folder;
	int error;

	data = calloc(1U, sizeof(*data));
	if (data == NULL)
		return NULL;
	error = store_list_read(root, &list);
	if (error != 0) {
		free(data);
		return NULL;
	}
	data->left_out = list.left_out;
	reading.data = data;
	reading.root = root;

	/* The calendars' folders, then the memos'. */
	for (at = 0; at <= list.count; at++) {
		folder = STORE_MEMOS;
		if (at < list.count) {
			folder = (int)list.numbers[at];
			data->there |= (uint64_t)1 << folder;
		}
		name = store_folder_name(folder);

		/* A folder of its own is part of what is there, empty too. */
		if (folder >= CAL_LISTS && folder < STORE_MEMOS)
			data->stamp += store_name_hash(name);
		reading.folder = folder;
		(void)snprintf(path, sizeof(path), "%s/%s", root, name);

		/* A folder that cannot be read shows nothing. */
		error = ce_folder_read(path, store_file_read, &reading, &data->skipped);
		if (error == ENOMEM) {
			cal_data_free(data);
			return NULL;
		}
	}

	/* Succeeded: the data is the caller's. */
	return data;
}

/*
 * Releases data that was not adopted.
 */
void
cal_data_free(
	struct cal_data *data)
{
	size_t index;

	if (data == NULL)
		return;
	for (index = 0; index < data->count; index++) {
		free(data->items[index].text);
		ce_group_free(data->entries[index].group);
	}
	free(data->items);
	free(data->entries);
	free(data);
}

/*
 * Puts data read from the store's root in place of what is kept; an item
 * that was there before keeps its number.  The data is taken over.
 */
int
cal_store_adopt(
	struct cal_data *data)
{
	const struct cal_item *item;
	const struct cal_item *old;
	unsigned char *claimed;
	size_t index;
	size_t step;
	size_t at;

	if (data == NULL)
		return EINVAL;
	claimed = calloc(store_data.count + 1U, 1U);
	if (claimed == NULL) {
		cal_data_free(data);
		return ENOMEM;
	}

	/* The same thing is the same file, UID and turn; it is looked for where it stood first. */
	for (index = 0; index < data->count; index++) {
		item = &data->items[index];
		for (step = 0; step < store_data.count; step++) {
			at = (index + step) % store_data.count;
			old = &store_data.items[at];
			if (claimed[at] != 0 || old->memo != item->memo || old->list != item->list)
				continue;
			if (strcmp(old->file, item->file) != 0 || strcmp(old->uid, item->uid) != 0)
				continue;
			if (strcmp(store_data.entries[at].group->master->original, data->entries[index].group->master->original) != 0)
				continue;
			claimed[at] = 1;
			data->entries[index].number = store_data.entries[at].number;
			break;
		}
		if (data->entries[index].number == 0)
			data->entries[index].number = ++store_last_number;
	}
	free(claimed);

	/* The old items go. */
	for (index = 0; index < store_data.count; index++) {
		free(store_data.items[index].text);
		ce_group_free(store_data.entries[index].group);
	}
	free(store_data.items);
	free(store_data.entries);
	if (data->left_out != 0U && data->left_out != store_data.left_out)
		cal_log("LISTS left_out=%u", data->left_out);
	store_data = *data;
	free(data);
	store_revision++;

	/* Succeeded: the new items are kept. */
	return 0;
}

/*
 * Tells whether the files on the disk differ from what is kept.
 */
int
cal_store_stale(void)
{
	uint64_t stamp;

	if (store_root[0] == '\0')
		return 0;
	stamp = store_scan_hash(store_root);
	return stamp != store_data.stamp;
}

/*
 * Reports the revision of what is kept.
 */
uint64_t
cal_store_revision(void)
{
	return store_revision;
}

/*
 * Reports the summary of the files as they were read and written.
 */
uint64_t
cal_store_stamp(void)
{
	return store_data.stamp;
}

/*
 * Summarizes the files of a root as they are now; safe on a thread of its own.
 */
uint64_t
cal_store_scan(
	const char *root)
{
	return store_scan_hash(root);
}

/*
 * Reports what is kept, for reading.
 */
const struct cal_data *
cal_store_data(void)
{
	return &store_data;
}

/*
 * Reports how many items data holds.
 */
size_t
cal_data_count(
	const struct cal_data *data)
{
	return data->count;
}

/*
 * Reports an item of data.
 */
const struct cal_item *
cal_data_item(
	const struct cal_data *data,
	size_t index)
{
	return &data->items[index];
}

/*
 * Reports the series or event of an item of data.
 */
const struct ce_group *
cal_data_group(
	const struct cal_data *data,
	size_t index)
{
	return data->entries[index].group;
}

/*
 * Frees everything the store holds.
 */
void
cal_store_close(void)
{
	size_t index;

	for (index = 0; index < store_data.count; index++) {
		free(store_data.items[index].text);
		ce_group_free(store_data.entries[index].group);
	}
	free(store_data.items);
	free(store_data.entries);
	memset(&store_data, 0, sizeof(store_data));
	store_revision++;
	free(store_memo);
	store_memo = NULL;
	store_root[0] = '\0';
	cal_store_undo_forget();
}

/*
 * Reports the events and memos kept, and how many there are.
 */
const struct cal_item *
cal_items(
	size_t *count)
{
	*count = store_data.count;
	return store_data.items;
}

/*
 * Reports the series or event of an item, or NULL.
 */
const struct ce_group *
cal_store_group(
	long index)
{
	if (index < 0 || (size_t)index >= store_data.count)
		return NULL;
	return store_data.entries[index].group;
}

/*
 * Reports the number of an item, which it keeps when the files are read
 * again (0 for an index not there).
 */
int64_t
cal_store_number(
	long index)
{
	if (index < 0 || (size_t)index >= store_data.count)
		return 0;
	return store_data.entries[index].number;
}

/*
 * Reports the index of the item of a number, or -1.
 */
long
cal_store_index(
	int64_t number)
{
	size_t index;

	for (index = 0; index < store_data.count; index++) {
		if (store_data.entries[index].number == number)
			return (long)index;
	}

	return -1;
}

/*
 * Writes a series or an event: a new one (index -1) into a file of its own,
 * an old one into the file it was read from (moved to its calendar's folder
 * when its calendar changed; a NULL after changes only the calendar).
 * *kept is its index.  Returns 0 or an errno value; on an error the file and
 * the item are as they were.
 */
int
cal_store_put(
	long index,
	unsigned list,
	const struct ce_group *after,
	long *kept)
{
	const struct ce_group *before;
	const struct cal_item *item;
	struct ce_ics *ics;
	struct ce_part *part;
	struct stat found;
	char path[CE_PATH_MAX];
	char target[CE_PATH_MAX];
	char name[256];
	char uid[STORE_UID_ROOM];
	uint64_t old_hash;
	int folder;
	int new_folder;
	int moved;
	int error;

	*kept = index;
	if (list >= (unsigned)cal_list_count())
		return EINVAL;
	store_revision++;
	if (index < 0) {
		if (after == NULL)
			return EINVAL;
		error = store_write_new(after, after->memo != 0 ? STORE_MEMOS : (int)list, kept);
		if (error != 0)
			return error;
		return 0;
	}

	if ((size_t)index >= store_data.count)
		return EINVAL;
	item = &store_data.items[index];
	before = store_data.entries[index].group;
	folder = store_folder_of(item);
	new_folder = item->memo ? STORE_MEMOS : (int)list;
	moved = new_folder != folder;
	if (after == NULL && !moved)
		return 0;
	(void)snprintf(name, sizeof(name), "%s", item->file);
	store_path(store_root, folder, name, path, sizeof(path));

	error = ce_file_read(path, &ics);
	if (error == ENOENT)
		error = ESTALE;
	if (error != 0)
		return error;

	/* Moving the file would move other things with it. */
	if (moved && ce_ics_foreign(ics, before) != 0) {
		ce_ics_free(ics);
		return ENOTSUP;
	}
	part = NULL;
	error = ce_ics_master(ics, before, &part);
	if (error == 0)
		error = ce_ics_apply(ics, before, after != NULL ? after : before, (int64_t)time(NULL));
	if (error == 0 && moved) {
		error = store_stamp_component(part);
		if (error == 0)
			error = store_set_category(part, new_folder);
	}

	/* The file as it was is kept before the first change. */
	if (error == 0)
		error = store_keep_original(folder, name);
	if (error != 0) {
		ce_ics_free(ics);
		return error;
	}

	/* A moved file keeps its name, unless the other folder has one of that name. */
	old_hash = store_path_hash(store_root, folder, name);
	store_path(store_root, new_folder, name, target, sizeof(target));
	if (moved && lstat(target, &found) == 0) {
		store_new_uid(uid, sizeof(uid), "");
		(void)snprintf(name, sizeof(name), "%s.ics", uid);
		store_path(store_root, new_folder, name, target, sizeof(target));
	}
	error = ce_file_write(target, ics);
	ce_ics_free(ics);
	if (error != 0)
		return error;
	if (moved)
		(void)unlink(path);
	store_data.stamp += store_path_hash(store_root, new_folder, name) - old_hash;

	/* The item follows the file as it now reads. */
	error = store_refresh(index, after != NULL ? after : before, new_folder, name);
	if (error != 0)
		return error;

	/* Succeeded: the change is kept. */
	return 0;
}

/*
 * Makes a UID no other made by this program has, for a new series.
 */
void
cal_store_uid(
	char *uid,
	size_t size)
{
	store_new_uid(uid, size, "");
}

/*
 * Parts the series of an item in two files: the later series (made) is
 * written first into a file of its own, made from the old file's bytes, so
 * that what this program does not know (attachments, categories and other
 * lines) is in both; then the old file is cut to the earlier series (kept).
 * *new_index is the later series' item.  Returns 0 or an errno value
 * (ESTALE when the file was changed elsewhere); on an error the files and
 * the items are as they were.
 */
int
cal_store_part(
	long index,
	const struct ce_group *kept,
	const struct ce_group *made,
	long *new_index)
{
	const struct cal_item *item;
	const struct ce_group *before;
	struct ce_ics *ics;
	struct ce_ics *fresh;
	char path[CE_PATH_MAX];
	char later[CE_PATH_MAX];
	char name[256];
	char later_name[STORE_UID_ROOM + 8U];
	char uid[STORE_UID_ROOM];
	uint64_t old_hash;
	int folder;
	int written;
	int error;

	if (index < 0 || (size_t)index >= store_data.count || kept == NULL || made == NULL)
		return EINVAL;
	store_revision++;
	item = &store_data.items[index];
	before = store_data.entries[index].group;
	folder = store_folder_of(item);
	(void)snprintf(name, sizeof(name), "%s", item->file);
	store_path(store_root, folder, name, path, sizeof(path));
	old_hash = store_path_hash(store_root, folder, name);

	error = ce_file_read(path, &ics);
	if (error == ENOENT)
		error = ESTALE;
	if (error != 0)
		return error;

	/* The later series, from the old file's bytes, into a new file. */
	fresh = NULL;
	written = 0;
	error = ce_ics_split(ics, before, made, (int64_t)time(NULL), &fresh);
	store_new_uid(uid, sizeof(uid), "");
	(void)snprintf(later_name, sizeof(later_name), "%s.ics", uid);
	store_path(store_root, folder, later_name, later, sizeof(later));
	if (error == 0) {
		error = ce_file_write(later, fresh);
		written = error == 0;
	}

	/* The old file, cut to the earlier series; the file as it was is kept before. */
	if (error == 0)
		error = ce_ics_apply(ics, before, kept, (int64_t)time(NULL));
	if (error == 0)
		error = store_keep_original(folder, name);
	if (error == 0)
		error = ce_file_write(path, ics);
	ce_ics_free(ics);
	ce_ics_free(fresh);
	if (error != 0) {
		/* The new file alone is taken back: this call made it. */
		if (written)
			(void)unlink(later);
		return error;
	}

	/* The items follow the two files. */
	store_data.stamp += store_path_hash(store_root, folder, name) - old_hash;
	store_data.stamp += store_path_hash(store_root, folder, later_name);
	error = store_refresh(index, kept, folder, name);
	if (error != 0)
		return error;
	error = store_refresh(-1, made, folder, later_name);
	if (error != 0)
		return error;

	/* Succeeded: the later series is the last item. */
	*new_index = (long)store_data.count - 1L;
	return 0;
}

/*
 * Keeps an event: a new one (index -1) gets a UID and is added, an old one
 * is written again (moved to its calendar's folder when its calendar
 * changed).  item->text is the event's DESCRIPTION (NULL or empty for none;
 * it may be the kept item's own); a memo's words stay as kept.  A title
 * change reaches every turn of a series; a change of times that cannot be
 * written without losing something is refused (ENOTSUP).  *kept is its
 * index.  Returns 0 or an errno value; on an error the file and the kept
 * item are as they were.
 */
int
cal_store_save_event(
	long index,
	const struct cal_item *item,
	long *kept)
{
	const struct cal_item *old;
	const struct ce_group *group;
	const struct ce_event *master;
	struct ce_group *made;
	struct ce_group *changed;
	struct ce_group *tail;
	struct ce_event *values;
	struct ce_edit edit;
	char uid[STORE_UID_ROOM];
	const char *old_words;
	const char *words;
	int old_end;
	int end;
	int time_changed;
	int series;
	int error;

	*kept = index;
	if (index < 0) {
		made = ce_group_new();
		if (made == NULL)
			return ENOMEM;
		store_new_uid(uid, sizeof(uid), "");
		error = ce_event_text(&made->master->uid, uid);
		if (error == 0)
			error = ce_event_text(&made->master->title, item->title);
		if (error == 0 && item->text != NULL && item->text[0] != '\0')
			error = ce_event_text(&made->master->notes, item->text);
		store_set_when(made->master, NULL, item);

		/* A new event reminds ten minutes before; one of the whole day does not. */
		if (item->all_day == 0) {
			made->master->alarms[0] = STORE_NEW_ALARM;
			made->master->alarm_count = 1U;
		}
		if (error == 0 && item->text != NULL && strlen(item->text) > CE_NOTES_MAX)
			error = EMSGSIZE;
		if (error == 0)
			error = cal_store_put(-1, item->list, made, kept);
		ce_group_free(made);
		if (error != 0)
			return error;
		if (item->all_day != 0) {
			store_data.items[*kept].start = item->start;
			store_data.items[*kept].end = item->end;
		}

		/* Succeeded: the event is kept. */
		return 0;
	}

	if ((size_t)index >= store_data.count)
		return EINVAL;
	old = &store_data.items[index];
	group = store_data.entries[index].group;
	master = group->master;

	/* What changed from what was read; an end before the start is the start. */
	old_end = old->end < old->start ? old->start : old->end;
	end = item->end < item->start ? item->start : item->end;
	time_changed = !cal_same_day(&old->date, &item->date) || old->all_day != item->all_day ||
		       (!item->all_day && (old->start != item->start || old_end != end));
	words = item->text != NULL ? item->text : "";
	old_words = old->text != NULL ? old->text : "";
	memset(&edit, 0, sizeof(edit));
	if (strcmp(old->title, item->title) != 0)
		edit.fields |= CE_F_TITLE;
	if (!old->memo && strcmp(old_words, words) != 0)
		edit.fields |= CE_F_NOTES;
	if (time_changed)
		edit.fields |= CE_F_WHEN;

	/* Details that would be cut when read again, or were cut when read, are not written. */
	if ((edit.fields & CE_F_NOTES) != 0) {
		if (strlen(words) > CE_NOTES_MAX)
			return EMSGSIZE;
		if ((master->marks & CE_NOTES_CUT) != 0)
			return ENOTSUP;
	}

	/* A series' days, a length, and an end on another day would not follow new times. */
	series = group->rule_count != 0 || group->date_count != 0 || group->gone_count != 0 || group->change_count != 0 || master->original[0] != '\0';
	if (time_changed && (series || store_spans(master) || (master->marks & (CE_END_UNREAD | CE_LENGTH_DURATION)) != 0))
		return ENOTSUP;

	changed = NULL;
	values = NULL;
	tail = NULL;
	error = 0;
	if (edit.fields != 0) {
		error = ce_event_copy(master, &values);
		if (error == 0 && (edit.fields & CE_F_TITLE) != 0)
			error = ce_event_text(&values->title, item->title);
		if (error == 0 && (edit.fields & CE_F_NOTES) != 0)
			error = ce_event_text(&values->notes, words);
		if (error == 0 && time_changed)
			store_set_when(values, group, item);
		edit.event = values;
		if (error == 0)
			error = ce_group_change(group, CE_REACH_ALL, NULL, &edit, NULL, &changed, &tail);
	}
	if (error == 0)
		error = cal_store_put(index, item->list, changed, kept);

	/* An all-day item keeps the times the editor holds, which the file does not. */
	if (error == 0 && item->all_day != 0) {
		store_data.items[*kept].start = item->start;
		store_data.items[*kept].end = item->end;
	}
	ce_event_free(values);
	ce_group_free(changed);
	ce_group_free(tail);
	if (error != 0)
		return error;

	/* Succeeded: the event is kept. */
	return 0;
}

/*
 * Keeps the file of an item as it is now with the files as they were, before
 * something of the item is removed by writing the file anew.  Returns 0 or an
 * errno value.
 */
int
cal_store_keep(
	long index)
{
	const struct cal_item *item;
	int folder;
	int error;

	if (index < 0 || (size_t)index >= store_data.count)
		return EINVAL;
	item = &store_data.items[index];
	folder = store_folder_of(item);
	error = store_keep_removed(folder, item->file, 0);
	if (error != 0)
		return error;

	/* Succeeded: the content is kept. */
	return 0;
}

/*
 * Gives the path of the folder of one of this computer's calendars.  Returns 0,
 * ENOENT or ENAMETOOLONG.
 */
int
cal_store_folder(
	unsigned list,
	char *path,
	size_t size)
{
	int there;
	int written;

	there = cal_list_there(list);
	if (store_root[0] == '\0' || !there)
		return ENOENT;
	written = snprintf(path, size, "%s/%s", store_root, cal_list_name(list));
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the path is the folder's. */
	return 0;
}

/*
 * Gives the text of the file of an item, as a copy of the event is made from
 * it; NULL with foreign set when the file holds more than the event.  Returns
 * 0 or an errno value.
 */
int
cal_store_copy_source(
	long index,
	char **text,
	int *foreign)
{
	const struct cal_item *item;
	struct ce_ics *ics;
	char path[CE_PATH_MAX];
	size_t length;
	int folder;
	int error;

	*text = NULL;
	*foreign = 0;
	if (index < 0 || (size_t)index >= store_data.count)
		return EINVAL;
	item = &store_data.items[index];
	folder = store_folder_of(item);
	store_path(store_root, folder, item->file, path, sizeof(path));
	error = ce_file_read(path, &ics);
	if (error != 0)
		return error;

	/* Other events or to-dos of the file are no part of the copy. */
	*foreign = ce_ics_foreign(ics, store_data.entries[index].group);
	if (*foreign == 0) {
		length = 0;
		error = ce_ics_write(ics, text, &length);
	}
	ce_ics_free(ics);
	if (error != 0)
		return error;

	/* Succeeded: text is the caller's. */
	return 0;
}

/*
 * Reports whether another calendar of one's own may be made: a folder past
 * the calendars' numbers would not be shown.
 */
int
cal_store_room(void)
{
	size_t others;
	int error;

	if (store_root[0] == '\0')
		return 0;
	others = 0;
	error = store_name_taken("", NULL, &others);
	if (error != 0 && error != EEXIST)
		return 0;

	return others < STORE_OTHERS_MAX;
}

/*
 * Removes the folder of one of this computer's calendars when nothing is in
 * it; one that holds anything stays, and is read again.  Returns 0, EPERM for
 * the four, ENOENT, ENOTEMPTY or an errno value.
 */
int
cal_store_remove_empty(
	unsigned list)
{
	char path[CE_PATH_MAX];
	int there;
	int status;
	int error;

	if (store_root[0] == '\0')
		return EINVAL;
	if (list < (unsigned)CAL_LISTS)
		return EPERM;
	there = cal_list_there(list);
	if (!there)
		return ENOENT;

	/* rmdir leaves a folder with anything in it as it is. */
	(void)snprintf(path, sizeof(path), "%s/%s", store_root, cal_list_name(list));
	error = 0;
	status = rmdir(path);
	if (status != 0)
		error = errno;
	if (error == EEXIST)
		error = ENOTEMPTY;

	/* What is kept follows the disk. */
	status = store_read_again();
	if (error != 0)
		return error;
	if (status != 0)
		return status;

	/* Succeeded: the empty folder is gone. */
	return 0;
}

/*
 * Says that a file under the root was written by another part of the program,
 * so that what is read is read again.
 */
void
cal_store_touched(void)
{
	store_revision++;
}

/*
 * Removes an event or a memo kept on a day: its lines out of its file, or
 * the file when nothing else is in it (the items after it move up one).
 * cal_store_undo can put the file back.  Returns 0 or an errno value.
 */
int
cal_store_delete(
	long index)
{
	const struct cal_item *item;
	const struct ce_group *group;
	struct ce_ics *ics;
	struct stat found;
	char path[CE_PATH_MAX];
	char name[256];
	char *before;
	size_t length;
	uint64_t old_hash;
	unsigned mode;
	int folder;
	int empty;
	int status;
	int error;

	if (index < 0 || (size_t)index >= store_data.count)
		return EINVAL;
	store_revision++;
	cal_store_undo_forget();
	item = &store_data.items[index];
	group = store_data.entries[index].group;
	folder = store_folder_of(item);
	(void)snprintf(name, sizeof(name), "%s", item->file);
	store_path(store_root, folder, name, path, sizeof(path));
	old_hash = store_path_hash(store_root, folder, name);
	mode = 0600U;
	status = lstat(path, &found);
	if (status == 0)
		mode = (unsigned)found.st_mode & 0777U;

	/* A file already gone is no error. */
	error = ce_file_bytes(path, &before, &length);
	if (error == ENOENT) {
		store_remove_at((size_t)index);
		return 0;
	}
	if (error != 0)
		return error;
	error = ce_ics_read(before, length, &ics);
	if (error != 0) {
		free(before);
		return error;
	}
	error = ce_ics_apply(ics, group, NULL, (int64_t)time(NULL));

	/* The last content is kept: a file with nothing else in it goes there whole. */
	empty = 0;
	if (error == 0) {
		empty = ce_ics_empty(ics);
		error = store_keep_removed(folder, name, empty);
	}
	if (error == 0 && empty == 0)
		error = ce_file_write(path, ics);
	ce_ics_free(ics);
	if (error != 0) {
		free(before);
		return error;
	}
	store_data.stamp += store_path_hash(store_root, folder, name) - old_hash;
	store_removal_record(folder, name, before, length, mode);

	/* Succeeded: the item is gone. */
	store_remove_at((size_t)index);
	return 0;
}

/*
 * Removes some turns of a series: left is the series as it stays.  The file
 * as it was is kept with the files as they were, and cal_store_undo can put
 * it back.  Returns 0 or an errno value (ESTALE when the file was changed
 * elsewhere).
 */
int
cal_store_delete_turns(
	long index,
	const struct ce_group *left)
{
	const struct cal_item *item;
	struct stat found;
	char path[CE_PATH_MAX];
	char name[256];
	char *before;
	size_t length;
	unsigned mode;
	long kept;
	int folder;
	int status;
	int error;

	if (index < 0 || (size_t)index >= store_data.count || left == NULL)
		return EINVAL;
	cal_store_undo_forget();
	item = &store_data.items[index];
	folder = store_folder_of(item);
	(void)snprintf(name, sizeof(name), "%s", item->file);
	store_path(store_root, folder, name, path, sizeof(path));
	mode = 0600U;
	status = lstat(path, &found);
	if (status == 0)
		mode = (unsigned)found.st_mode & 0777U;
	error = ce_file_bytes(path, &before, &length);
	if (error == ENOENT)
		error = ESTALE;
	if (error != 0)
		return error;

	/* The turns written out stay with the files as they were. */
	error = cal_store_keep(index);
	if (error == 0)
		error = cal_store_put(index, item->list, left, &kept);
	if (error != 0) {
		free(before);
		return error;
	}
	store_removal_record(folder, name, before, length, mode);

	/* Succeeded: the turns are gone. */
	return 0;
}

/*
 * Reports whether the removal before can be put back.
 */
int
cal_store_can_undo(void)
{
	return store_removal.ready;
}

/*
 * Puts the file of the last removal back as it was before it, byte for byte,
 * when the file is still as the removal left it (ESTALE otherwise), and reads
 * the store again.  The removal is forgotten either way.  Returns 0, ENOENT
 * when there is none, ESTALE or an errno value.
 */
int
cal_store_undo(void)
{
	struct stat found;
	char path[CE_PATH_MAX];
	char *now;
	size_t length;
	int same;
	int status;
	int gone;
	int error;

	if (!store_removal.ready)
		return ENOENT;
	store_path(store_root, store_removal.folder, store_removal.file, path, sizeof(path));
	gone = store_removal.after == NULL;

	/* Nothing changed the file since: it is gone as it was left, or holds what was written. */
	error = 0;
	if (gone) {
		status = lstat(path, &found);
		if (status == 0)
			error = ESTALE;
		else if (errno != ENOENT)
			error = errno;
	} else {
		now = NULL;
		error = ce_file_bytes(path, &now, &length);
		if (error == ENOENT)
			error = ESTALE;
		if (error == 0) {
			same = length == store_removal.after_length && memcmp(now, store_removal.after, length) == 0;
			if (!same)
				error = ESTALE;
		}
		free(now);
	}

	/* Written beside and renamed over, so that a failure leaves what is there. */
	if (error == 0) {
		error = ce_file_save(path, store_removal.before, store_removal.before_length);
		if (error == ENOENT)
			error = ESTALE;
	}
	if (error == 0 && gone) {
		status = chmod(path, (mode_t)store_removal.mode);
		if (status != 0)
			cal_log("UNDO mode errno=%d", errno);
	}
	cal_store_undo_forget();
	if (error != 0)
		return error;

	/* The store follows the file as it is again; a reading that fails is done later. */
	error = store_read_again();
	if (error != 0)
		cal_store_touched();

	/* Succeeded: the file is as it was before. */
	return 0;
}

/*
 * Forgets the removal that could be put back.
 */
void
cal_store_undo_forget(void)
{
	free(store_removal.before);
	free(store_removal.after);
	memset(&store_removal, 0, sizeof(store_removal));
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
	struct ce_group *made;
	struct cal_item item;
	char uid[STORE_UID_ROOM];
	char title[128];
	char *first;
	size_t length;
	long kept;
	int error;

	made = ce_group_new();
	if (made == NULL)
		return ENOMEM;
	made->memo = 1;
	store_new_uid(uid, sizeof(uid), "-memo");
	length = strcspn(text, "\n");
	first = malloc(length + 1U);
	if (first == NULL) {
		ce_group_free(made);
		return ENOMEM;
	}
	memcpy(first, text, length);
	first[length] = '\0';
	store_cut(title, sizeof(title), first);
	free(first);

	memset(&item, 0, sizeof(item));
	item.date = *date;
	item.all_day = 1;
	store_set_when(made->master, NULL, &item);
	error = ce_event_text(&made->master->uid, uid);
	if (error == 0)
		error = ce_event_text(&made->master->title, title);
	if (error == 0)
		error = ce_event_text(&made->master->notes, text);
	if (error == 0)
		error = cal_store_put(-1, CAL_WORK, made, &kept);
	ce_group_free(made);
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
	if (store_memo == NULL)
		return "";
	return store_memo;
}

/*
 * Keeps the application's memo (its file written again).
 */
int
cal_store_set_memo(
	const char *text)
{
	char path[CE_PATH_MAX];
	int error;

	if (store_memo == NULL)
		return EINVAL;
	(void)snprintf(store_memo, CAL_MEMO_MAX, "%s", text);
	(void)snprintf(path, sizeof(path), "%s/%s", store_root, STORE_MEMO_FILE);
	error = ce_file_save(path, store_memo, strlen(store_memo));
	if (error != 0)
		return error;

	/* Succeeded: the memo is kept. */
	return 0;
}

/*
 * Makes a calendar of its own: a folder of the root named after the wanted
 * name.  EEXIST says one of that name is there (whatever its letters' case),
 * EINVAL that nothing is left of the name or that it is the memos', ENOSPC
 * that no more calendars can be shown.
 */
int
cal_store_make(
	const char *name,
	unsigned *list)
{
	char clean[CE_COPY_NAME_MAX + 1U];
	char path[CE_PATH_MAX];
	size_t others;
	int number;
	int status;
	int error;

	if (name == NULL || list == NULL || store_root[0] == '\0')
		return EINVAL;
	error = ce_copy_name(name, clean);
	if (error != 0)
		return error;
	error = store_name_taken(clean, NULL, &others);
	if (error != 0)
		return error;

	/* A calendar past the numbers would not be shown. */
	if (others >= STORE_OTHERS_MAX)
		return ENOSPC;
	number = store_number_of(clean);
	if (number < 0)
		return ENOSPC;

	(void)snprintf(path, sizeof(path), "%s/%s", store_root, clean);
	status = mkdir(path, 0700);
	if (status != 0)
		return errno;

	/* It is there at once, and the files are as the store knows them. */
	store_data.there |= (uint64_t)1 << number;
	store_data.stamp += store_name_hash(clean);
	store_revision++;
	*list = (unsigned)number;

	/* Succeeded: the calendar is made. */
	return 0;
}

/*
 * Gives a calendar of its own another name: its folder is renamed, with all
 * that is in it, and the files are read again.  *now is its new number.
 * EPERM for the four, EEXIST when the name is taken.
 */
int
cal_store_rename(
	unsigned list,
	const char *name,
	unsigned *now)
{
	char clean[CE_COPY_NAME_MAX + 1U];
	char from[CE_PATH_MAX];
	char to[CE_PATH_MAX];
	struct stat found;
	const char *old;
	int number;
	int order;
	int status;
	int there;
	int error;

	if (name == NULL || now == NULL || store_root[0] == '\0')
		return EINVAL;
	if (list < (unsigned)CAL_LISTS)
		return EPERM;
	there = cal_list_there(list);
	if (!there)
		return ENOENT;
	error = ce_copy_name(name, clean);
	if (error != 0)
		return error;
	old = cal_list_name(list);
	order = strcmp(old, clean);
	if (order == 0) {
		*now = list;
		return 0;
	}

	/* The new name is taken by no other folder; only its case may change. */
	error = store_name_taken(clean, old, NULL);
	if (error != 0)
		return error;
	number = store_number_of(clean);
	if (number < 0)
		return ENOSPC;
	(void)snprintf(from, sizeof(from), "%s/%s", store_root, old);
	(void)snprintf(to, sizeof(to), "%s/%s", store_root, clean);
	status = lstat(to, &found);
	if (status == 0)
		return EEXIST;
	status = rename(from, to);
	if (status != 0)
		return errno;

	/* The events are read again under the new number. */
	error = store_read_again();
	if (error != 0)
		return error;
	*now = (unsigned)number;

	/* Succeeded: the calendar has its new name. */
	return 0;
}

/*
 * Removes a calendar of its own: the files its events were read from, a copy
 * of each kept first, then its folder when nothing else is in it.  *left
 * counts what stays there.  EPERM for the four; an error says a file could
 * not be removed, and what is left is still shown.
 */
int
cal_store_remove(
	unsigned list,
	size_t *left)
{
	char path[CE_PATH_MAX];
	char file[256];
	size_t index;
	size_t at;
	int there;
	int status;
	int order;
	int error;

	if (left == NULL || store_root[0] == '\0')
		return EINVAL;
	*left = 0;
	if (list < (unsigned)CAL_LISTS)
		return EPERM;
	there = cal_list_there(list);
	if (!there)
		return ENOENT;

	/* Every file the calendar's events were read from, once each. */
	error = 0;
	index = 0;
	while (error == 0 && index < store_data.count) {
		if (store_data.items[index].memo != 0 || store_data.items[index].list != list) {
			index++;
			continue;
		}
		(void)snprintf(file, sizeof(file), "%s", store_data.items[index].file);
		error = store_remove_file(list, file);
		if (error != 0)
			break;

		/* The items of the file are gone with it. */
		for (at = store_data.count; at > index; at--) {
			if (store_data.items[at - 1U].memo != 0 || store_data.items[at - 1U].list != list)
				continue;
			order = strcmp(store_data.items[at - 1U].file, file);
			if (order == 0)
				store_remove_at(at - 1U);
		}
	}

	/* The folder goes when nothing is left in it. */
	(void)snprintf(path, sizeof(path), "%s/%s", store_root, cal_list_name(list));
	if (error == 0) {
		status = rmdir(path);
		if (status != 0 && (errno == ENOTEMPTY || errno == EEXIST))
			*left = store_entries(path);
		else if (status != 0)
			error = errno;
	}

	/* What is kept follows the disk. */
	status = store_read_again();
	if (error != 0)
		return error;
	if (status != 0)
		return status;

	/* Succeeded: the calendar's events are removed. */
	return 0;
}

/*
 * Reports a calendar's name (the name of its folder too).
 */
const char *
cal_list_name(
	unsigned list)
{
	const char *name;

	if (list < CAL_LISTS)
		return store_folders[list];

	/* A name given a number stays where it is, so it may be used after the lock. */
	name = "";
	(void)pthread_mutex_lock(&store_names_lock);
	if (list < store_name_count)
		name = store_names[list];
	(void)pthread_mutex_unlock(&store_names_lock);

	return name;
}

/*
 * Reports a calendar's name for the log: one of the four's, else "other",
 * as a folder's name is the user's.
 */
const char *
cal_list_log(
	unsigned list)
{
	if (list < CAL_LISTS)
		return store_folders[list];
	return "other";
}

/*
 * Reports one past the highest number given to a calendar.
 */
int
cal_list_count(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&store_names_lock);
	count = store_name_count;
	(void)pthread_mutex_unlock(&store_names_lock);

	return (int)count;
}

/*
 * Tells whether a calendar's folder was there at the last reading; the four
 * always are.
 */
int
cal_list_there(
	unsigned list)
{
	if (list < CAL_LISTS)
		return 1;
	if (list >= CAL_LOCAL_MAX)
		return 0;
	return (store_data.there & ((uint64_t)1 << list)) != 0U;
}

/*
 * Gives the numbers of the calendars there in the order they are shown: the
 * four, then the others by name.  Returns how many.
 */
size_t
cal_lists_sorted(
	unsigned lists[CAL_LOCAL_MAX])
{
	const char *name;
	const char *before;
	unsigned count;
	unsigned list;
	size_t written;
	size_t at;
	int there;
	int order;

	for (written = 0; written < CAL_LISTS; written++)
		lists[written] = (unsigned)written;

	/* Each other one is put in its place among those written. */
	count = (unsigned)cal_list_count();
	for (list = CAL_LISTS; list < count; list++) {
		there = cal_list_there(list);
		if (!there)
			continue;
		name = cal_list_name(list);
		for (at = written; at > CAL_LISTS; at--) {
			before = cal_list_name(lists[at - 1U]);
			order = strcmp(before, name);
			if (order < 0)
				break;
			lists[at] = lists[at - 1U];
		}
		lists[at] = list;
		written++;
	}

	return written;
}

/*
 * Reports the numbers of the calendars data holds, a bit each.
 */
uint64_t
cal_data_there(
	const struct cal_data *data)
{
	uint64_t four;

	/* The four are there before any reading. */
	four = ((uint64_t)1 << CAL_LISTS) - 1U;

	return data->there | four;
}

/*
 * Reports one of the colors a calendar may take, the four's first; a number
 * past them wraps round.
 */
kl_color
cal_palette_color(
	unsigned at)
{
	return store_colors[at % STORE_COLORS];
}

/*
 * Reports a calendar's color.
 */
kl_color
cal_list_color(
	unsigned list)
{
	const unsigned char *byte;
	const char *name;
	unsigned sum;

	if (list < CAL_LISTS)
		return store_colors[list];
	name = cal_list_name(list);
	if (name[0] == '\0')
		return KL_RGB(0x828282);

	/* A folder's color follows from its name alone. */
	sum = 0U;
	for (byte = (const unsigned char *)name; *byte != '\0'; byte++)
		sum += *byte;

	return store_colors[sum % STORE_COLORS];
}

/* Takes the groups of one file as items. */
static int
store_file_read(
	void *context,
	struct ce_file *file)
{
	struct store_reading *reading;
	struct stat found;
	char path[CE_PATH_MAX];
	size_t index;
	int error;

	reading = context;
	store_path(reading->root, reading->folder, file->path, path, sizeof(path));
	if (lstat(path, &found) == 0)
		reading->data->stamp += store_file_hash(reading->folder, file->path, &found);

	/* Each group taken is no longer the list's; the others are freed here. */
	error = 0;
	for (index = 0; index < file->count; index++) {
		if (error == 0)
			error = store_add(reading->data, file->groups[index], reading->folder, file->path, -1);
		if (error != 0)
			ce_group_free(file->groups[index]);
	}
	free(file->groups);
	file->groups = NULL;
	if (error != 0)
		return error;

	/* Succeeded: the file's items are kept. */
	return 0;
}

/* Summarizes one file: a change of any of these is a change of the file. */
static uint64_t
store_file_hash(
	int folder,
	const char *name,
	const struct stat *found)
{
	uint64_t values[5];
	const unsigned char *byte;
	uint64_t hash;
	size_t i;

	hash = 14695981039346656037ULL;
	for (byte = (const unsigned char *)name; *byte != '\0'; byte++)
		hash = (hash ^ *byte) * 1099511628211ULL;
	values[0] = (uint64_t)folder;
	values[1] = (uint64_t)found->st_size;
	values[2] = (uint64_t)found->st_mtim.tv_sec;
	values[3] = (uint64_t)found->st_mtim.tv_nsec;
	values[4] = (uint64_t)found->st_ino;
	for (i = 0; i < 5; i++)
		hash = (hash ^ values[i]) * 1099511628211ULL;

	return hash;
}

/* Summarizes a file of a folder; 0 for one not there. */
static uint64_t
store_path_hash(
	const char *root,
	int folder,
	const char *name)
{
	struct stat found;
	char path[CE_PATH_MAX];

	store_path(root, folder, name, path, sizeof(path));
	if (lstat(path, &found) != 0)
		return 0;
	return store_file_hash(folder, name, &found);
}

/* Summarizes every .ics file under a root, as the reading does. */
static uint64_t
store_scan_hash(
	const char *root)
{
	struct store_list list;
	char path[CE_PATH_MAX];
	struct dirent *entry;
	const char *name;
	uint64_t stamp;
	size_t length;
	size_t at;
	DIR *directory;
	int folder;
	int error;

	/* Folders that cannot be listed make a summary that differs, so they are read again. */
	error = store_list_read(root, &list);
	if (error != 0)
		return 0;

	stamp = 0;
	for (at = 0; at <= list.count; at++) {
		folder = STORE_MEMOS;
		if (at < list.count)
			folder = (int)list.numbers[at];
		name = store_folder_name(folder);
		if (folder >= CAL_LISTS && folder < STORE_MEMOS)
			stamp += store_name_hash(name);
		(void)snprintf(path, sizeof(path), "%s/%s", root, name);
		directory = opendir(path);
		if (directory == NULL)
			continue;
		for (;;) {
			entry = readdir(directory);
			if (entry == NULL)
				break;
			length = strlen(entry->d_name);
			if (length <= 4U || strcmp(entry->d_name + length - 4U, ".ics") != 0)
				continue;
			stamp += store_path_hash(root, folder, entry->d_name);
		}
		closedir(directory);
	}

	return stamp;
}

/*
 * Lists the calendars of a root with their numbers: the four, then its other
 * folders by name.  Returns 0 or ENOMEM.
 */
static int
store_list_read(
	const char *root,
	struct store_list *list)
{
	struct dirent *entry;
	struct stat found;
	char path[CE_PATH_MAX];
	char **names;
	char **grown;
	size_t count;
	size_t room;
	size_t at;
	DIR *directory;
	int number;
	int order;
	int status;
	int error;
	int i;

	memset(list, 0, sizeof(*list));
	for (i = 0; i < CAL_LISTS; i++)
		list->numbers[list->count++] = (unsigned)i;

	/* A root that cannot be listed has only the four. */
	directory = opendir(root);
	if (directory == NULL)
		return 0;

	/* The names of the other folders. */
	names = NULL;
	count = 0U;
	room = 0U;
	error = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		order = strcasecmp(entry->d_name, STORE_MEMOS_FOLDER);
		if (order == 0)
			continue;
		for (i = 0; i < CAL_LISTS; i++) {
			order = strcmp(entry->d_name, store_folders[i]);
			if (order == 0)
				break;
		}
		if (i < CAL_LISTS)
			continue;

		/* A folder itself, not a link to one. */
		(void)snprintf(path, sizeof(path), "%s/%s", root, entry->d_name);
		status = lstat(path, &found);
		if (status != 0 || !S_ISDIR(found.st_mode))
			continue;
		if (count == room) {
			grown = realloc(names, (room * 2U + 16U) * sizeof(*names));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			names = grown;
			room = room * 2U + 16U;
		}
		names[count] = strdup(entry->d_name);
		if (names[count] == NULL) {
			error = ENOMEM;
			break;
		}
		count++;
	}
	(void)closedir(directory);

	/* The first by name are shown, those past them and past the numbers not. */
	if (error == 0 && count != 0U) {
		qsort(names, count, sizeof(*names), store_name_compare);
		for (at = 0; at < count; at++) {
			number = -1;
			if (at < STORE_OTHERS_MAX)
				number = store_number_of(names[at]);
			if (number < 0) {
				list->left_out++;
				continue;
			}
			list->numbers[list->count++] = (unsigned)number;
		}
	}
	for (at = 0; at < count; at++)
		free(names[at]);
	free(names);
	if (error != 0)
		return error;

	/* Succeeded: the calendars are listed. */
	return 0;
}

/* Orders two names by their bytes. */
static int
store_name_compare(
	const void *left,
	const void *right)
{
	const char *const *one;
	const char *const *other;

	one = left;
	other = right;

	return strcmp(*one, *other);
}

/* Gives a folder's number, a new one for a name not seen before; -1 with none left. */
static int
store_number_of(
	const char *name)
{
	unsigned at;
	int number;
	int order;

	(void)pthread_mutex_lock(&store_names_lock);
	number = -1;
	for (at = CAL_LISTS; at < store_name_count; at++) {
		order = strcmp(store_names[at], name);
		if (order == 0) {
			number = (int)at;
			break;
		}
	}
	if (number < 0 && store_name_count < CAL_LOCAL_MAX) {
		(void)snprintf(store_names[store_name_count], sizeof(store_names[0]), "%s", name);
		number = (int)store_name_count;
		store_name_count++;
	}
	(void)pthread_mutex_unlock(&store_names_lock);

	return number;
}

/* The folder of a number. */
static const char *
store_folder_name(
	int folder)
{
	if (folder == STORE_MEMOS)
		return STORE_MEMOS_FOLDER;
	return cal_list_name((unsigned)folder);
}

/* Summarizes a folder's name. */
static uint64_t
store_name_hash(
	const char *name)
{
	const unsigned char *byte;
	uint64_t hash;

	hash = 14695981039346656037ULL;
	for (byte = (const unsigned char *)name; *byte != '\0'; byte++)
		hash = (hash ^ *byte) * 1099511628211ULL;

	return (hash ^ 0x2fU) * 1099511628211ULL;
}

/*
 * Adds a group as an item at the end (at -1) or in place of the item at; the
 * group is taken over when this succeeds.
 */
static int
store_add(
	struct cal_data *data,
	struct ce_group *group,
	int folder,
	const char *file,
	long at)
{
	struct cal_item item;
	struct cal_item *items;
	struct store_entry *entries;
	size_t room;
	int error;

	if (at < 0 && data->count == data->room) {
		room = data->room * 2U + 64U;
		items = realloc(data->items, room * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		data->items = items;
		entries = realloc(data->entries, room * sizeof(*entries));
		if (entries == NULL)
			return ENOMEM;
		data->entries = entries;
		data->room = room;
	}
	error = store_item_of(group, folder, file, &item);
	if (error != 0)
		return error;

	if (at < 0) {
		data->items[data->count] = item;
		data->entries[data->count].group = group;
		data->entries[data->count].number = 0;
		data->count++;
	} else {
		free(data->items[at].text);
		ce_group_free(data->entries[at].group);
		data->items[at] = item;
		data->entries[at].group = group;
	}

	/* Succeeded: the item holds the group. */
	return 0;
}

/* Makes what the view shows of a group: its master on the system's clock. */
static int
store_item_of(
	const struct ce_group *group,
	int folder,
	const char *file,
	struct cal_item *item)
{
	const struct ce_event *master;
	struct ce_time start;
	struct ce_time end;
	size_t length;

	master = group->master;
	memset(item, 0, sizeof(*item));
	item->memo = folder == STORE_MEMOS;
	item->list = item->memo ? (unsigned)CAL_WORK : (unsigned)folder;
	store_cut(item->uid, sizeof(item->uid), master->uid);
	store_cut(item->title, sizeof(item->title), master->title);
	(void)snprintf(item->file, sizeof(item->file), "%s", file);
	if (master->notes != NULL && master->notes[0] != '\0') {
		length = strlen(master->notes) + 1U;
		item->text = malloc(length);
		if (item->text == NULL)
			return ENOMEM;
		memcpy(item->text, master->notes, length);
	}

	/* An end that could not be read, or is not written (a time of no length), is none. */
	store_clock_shown(&master->start, &start);
	store_clock_shown(&master->end, &end);
	item->date.year = start.year;
	item->date.month = start.month;
	item->date.day = start.day;
	item->all_day = master->start.all_day;
	if (item->all_day == 0) {
		item->start = start.hour * 60 + start.minute;
		if ((master->marks & CE_END_UNREAD) == 0 && memcmp(&start, &end, sizeof(start)) != 0)
			item->end = end.hour * 60 + end.minute;
	}

	/* Succeeded: the item is made. */
	return 0;
}

/* Reads a time on the system's clock; a floating time or an unknown zone is taken as written. */
static void
store_clock_shown(
	const struct ce_when *when,
	struct ce_time *clock)
{
	int east;

	*clock = when->clock;
	if (when->all_day != 0 || when->zone == NULL)
		return;
	ce_zone_clock(ce_zone_system(), ce_zone_instant(when->zone, &when->clock, NULL), clock, &east);
}

/* Copies a text into a room, cut at a character's start. */
static void
store_cut(
	char *to,
	size_t room,
	const char *from)
{
	size_t length;

	if (from == NULL)
		from = "";
	length = strlen(from);
	if (length >= room) {
		length = room - 1U;
		while (length > 0 && ((unsigned char)from[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(to, from, length);
	to[length] = '\0';
}

/* Takes one item out of the list. */
static void
store_remove_at(
	size_t index)
{
	free(store_data.items[index].text);
	ce_group_free(store_data.entries[index].group);
	memmove(&store_data.items[index], &store_data.items[index + 1U], (store_data.count - index - 1U) * sizeof(store_data.items[0]));
	memmove(&store_data.entries[index], &store_data.entries[index + 1U], (store_data.count - index - 1U) * sizeof(store_data.entries[0]));
	store_data.count--;
}

/* Makes a file's path under a root. */
static void
store_path(
	const char *root,
	int folder,
	const char *file,
	char *path,
	size_t size)
{
	const char *name;

	name = store_folder_name(folder);
	(void)snprintf(path, size, "%s/%s/%s", root, name, file);
}

/*
 * Remembers what a removal did to a file, taking over its bytes from before;
 * the bytes after it are read now.  When they cannot be read, there is no
 * putting back.
 */
static void
store_removal_record(
	int folder,
	const char *file,
	char *before,
	size_t length,
	unsigned mode)
{
	char path[CE_PATH_MAX];
	int error;

	cal_store_undo_forget();
	store_path(store_root, folder, file, path, sizeof(path));
	error = ce_file_bytes(path, &store_removal.after, &store_removal.after_length);
	if (error != 0 && error != ENOENT) {
		free(before);
		return;
	}
	store_removal.folder = folder;
	store_removal.mode = mode;
	(void)snprintf(store_removal.file, sizeof(store_removal.file), "%s", file);
	store_removal.before = before;
	store_removal.before_length = length;
	store_removal.ready = 1;
}

/* Keeps a copy of a file as it is, once, before the first change to it. */
static int
store_keep_original(
	int folder,
	const char *file)
{
	char from[CE_PATH_MAX];
	char to[CE_PATH_MAX];
	char directory[CE_PATH_MAX];
	int written;
	int error;

	error = store_original_folder(folder, directory, sizeof(directory));
	if (error != 0)
		return error;
	store_path(store_root, folder, file, from, sizeof(from));
	written = snprintf(to, sizeof(to), "%s/%s", directory, file);
	if (written < 0 || (size_t)written >= sizeof(to))
		return ENAMETOOLONG;
	error = ce_file_keep(from, to);
	if (error != 0)
		return error;

	/* Succeeded: a copy is there. */
	return 0;
}

/*
 * Keeps the last content of a file something is about to be removed from, in
 * the folder of the files as they were, under a name no file there has: the
 * file's own, else with ".removed", ".removed-2" and so on.  With move the
 * file itself goes there; else it is copied and stays.
 */
static int
store_keep_removed(
	int folder,
	const char *file,
	int move)
{
	struct stat found;
	char from[CE_PATH_MAX];
	char to[CE_PATH_MAX];
	char directory[CE_PATH_MAX];
	unsigned at;
	int written;
	int status;
	int error;

	error = store_original_folder(folder, directory, sizeof(directory));
	if (error != 0)
		return error;

	/* The first name of these that is free; nothing kept before is written over. */
	for (at = 0; at < STORE_REMOVED_MAX; at++) {
		if (at == 0U)
			written = snprintf(to, sizeof(to), "%s/%s", directory, file);
		else if (at == 1U)
			written = snprintf(to, sizeof(to), "%s/%s.removed", directory, file);
		else
			written = snprintf(to, sizeof(to), "%s/%s.removed-%u", directory, file, at);
		if (written < 0 || (size_t)written >= sizeof(to))
			return ENAMETOOLONG;
		status = lstat(to, &found);
		if (status == 0)
			continue;
		if (errno != ENOENT)
			return errno;
		break;
	}
	if (at == STORE_REMOVED_MAX)
		return EEXIST;

	store_path(store_root, folder, file, from, sizeof(from));
	if (move) {
		status = rename(from, to);
		if (status != 0 && errno != ENOENT)
			return errno;
	} else {
		error = ce_file_keep(from, to);
		if (error != 0)
			return error;
	}

	/* Succeeded: the content is kept. */
	return 0;
}

/* Makes the folder of one calendar's files as they were, and reports its path. */
static int
store_original_folder(
	int folder,
	char *path,
	size_t size)
{
	const char *name;
	int written;
	int status;

	name = store_folder_name(folder);
	written = snprintf(path, size, "%s/%s", store_root, STORE_ORIGINAL);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;
	(void)mkdir(path, 0700);
	written = snprintf(path, size, "%s/%s/%s", store_root, STORE_ORIGINAL, name);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;
	status = mkdir(path, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;

	/* Succeeded: the folder is there. */
	return 0;
}

/* The folder of an item. */
static int
store_folder_of(
	const struct cal_item *item)
{
	return item->memo ? STORE_MEMOS : (int)item->list;
}

/* Makes a UID that no other made by this program has. */
static void
store_new_uid(
	char *uid,
	size_t size,
	const char *suffix)
{
	store_serial++;
	(void)snprintf(uid, size, "%lld-%lu-%ld%s@keiland", (long long)time(NULL), store_serial, (long)getpid(), suffix);
}

/* Writes the calendar of a component as its one category. */
static int
store_set_category(
	struct ce_part *part,
	int folder)
{
	struct ce_line *line;
	struct ce_line *next;
	const char *name;
	char *value;
	int error;

	line = ce_line_next(part, "CATEGORIES", NULL);
	if (line != NULL) {
		for (next = ce_line_next(part, "CATEGORIES", line); next != NULL; next = ce_line_next(part, "CATEGORIES", line))
			ce_line_remove(next);
	}
	/* The name as text: its commas would otherwise make more categories. */
	name = store_folder_name(folder);
	error = ce_text_write(name, &value);
	if (error != 0)
		return error;
	error = ce_part_set(part, "CATEGORIES", NULL, value);
	free(value);
	if (error != 0)
		return error;

	/* Succeeded: the category says the calendar. */
	return 0;
}

/* Writes the time of a change into a component. */
static int
store_stamp_component(
	struct ce_part *part)
{
	struct tm parts;
	char stamp[72];
	time_t now;
	int error;

	now = time(NULL);
	(void)gmtime_r(&now, &parts);
	(void)snprintf(stamp, sizeof(stamp), "%04d%02d%02dT%02d%02d%02dZ", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
	error = ce_part_set(part, "DTSTAMP", NULL, stamp);
	if (error != 0)
		return error;

	/* Succeeded: the component says when it was written. */
	return 0;
}

/*
 * Puts an item's day and times into an event, in the zone the event was in
 * (before), or without a zone for a new event and one that lasted all day.
 */
static void
store_set_when(
	struct ce_event *event,
	const struct ce_group *before,
	const struct cal_item *item)
{
	const struct ce_event *old;
	struct ce_when *when;
	struct ce_time clock;
	int minute;
	int east;
	int pass;

	old = NULL;
	if (before != NULL && before->master->start.all_day == 0 && item->all_day == 0)
		old = before->master;
	for (pass = 0; pass < 2; pass++) {
		when = pass == 0 ? &event->start : &event->end;
		memset(&clock, 0, sizeof(clock));
		clock.year = item->date.year;
		clock.month = item->date.month;
		clock.day = item->date.day;
		if (item->all_day != 0) {
			ce_clock_add(&clock, pass, 0);
		} else {
			minute = pass == 0 || item->end < item->start ? item->start : item->end;
			clock.hour = minute / 60;
			clock.minute = minute % 60;
		}

		memset(when, 0, sizeof(*when));
		when->all_day = item->all_day;
		when->instant = CE_NO_INSTANT;
		if (old != NULL) {
			when->zone = pass == 0 ? old->start.zone : old->end.zone;
			memcpy(when->zone_name, pass == 0 ? old->start.zone_name : old->end.zone_name, sizeof(when->zone_name));
		}
		if (when->zone != NULL)
			ce_zone_clock(when->zone, ce_zone_instant(ce_zone_system(), &clock, NULL), &clock, &east);
		when->clock = clock;
	}
}

/* Tells whether an event ends on another day than it starts (for all day, more than one day). */
static int
store_spans(
	const struct ce_event *master)
{
	struct ce_time start;
	struct ce_time end;
	struct ce_time next;

	if (master->start.all_day != 0) {
		next = master->start.clock;
		ce_clock_add(&next, 1, 0);
		return memcmp(&next, &master->end.clock, sizeof(next)) != 0 &&
		       memcmp(&master->start.clock, &master->end.clock, sizeof(next)) != 0;
	}

	store_clock_shown(&master->start, &start);
	store_clock_shown(&master->end, &end);
	return start.year != end.year || start.month != end.month || start.day != end.day;
}

/* Writes a new series or event into a file of its own in a folder. */
static int
store_write_new(
	const struct ce_group *after,
	int folder,
	long *kept)
{
	struct ce_ics *ics;
	struct ce_part *calendar;
	struct ce_part *part;
	char path[CE_PATH_MAX];
	char uid[STORE_UID_ROOM];
	char name[STORE_UID_ROOM + 8U];
	int error;

	error = ce_ics_new(after, (int64_t)time(NULL), &ics);
	if (error != 0)
		return error;

	/* Its calendar is written into it, as its folder says. */
	if (after->memo == 0) {
		calendar = ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL);
		part = calendar == NULL ? NULL : ce_part_next(calendar, "VEVENT", NULL);
		error = part == NULL ? EINVAL : store_set_category(part, folder);
	}
	store_new_uid(uid, sizeof(uid), after->memo != 0 ? "-memo" : "");
	(void)snprintf(name, sizeof(name), "%s.ics", uid);
	store_path(store_root, folder, name, path, sizeof(path));
	if (error == 0)
		error = ce_file_write(path, ics);
	ce_ics_free(ics);
	if (error != 0)
		return error;
	store_data.stamp += store_path_hash(store_root, folder, name);
	error = store_refresh(-1, after, folder, name);
	if (error != 0)
		return error;

	/* Succeeded: the new item is the last. */
	*kept = (long)store_data.count - 1L;
	return 0;
}

/*
 * Reads the file again and puts into an item (index, or a new one for -1)
 * the group of it that is the written one.
 */
static int
store_refresh(
	long index,
	const struct ce_group *after,
	int folder,
	const char *file)
{
	struct ce_ics *ics;
	struct ce_group **groups;
	char path[CE_PATH_MAX];
	const char *uid;
	const char *other;
	size_t count;
	size_t i;
	long chosen;
	int error;

	store_path(store_root, folder, file, path, sizeof(path));
	error = ce_file_read(path, &ics);
	if (error != 0)
		return error;
	error = ce_ics_groups(ics, &groups, &count);
	ce_ics_free(ics);
	if (error != 0)
		return error;

	/* The one with the same UID and turn, and among those the same content. */
	uid = after->master->uid != NULL ? after->master->uid : "";
	chosen = -1;
	for (i = 0; i < count; i++) {
		other = groups[i]->master->uid != NULL ? groups[i]->master->uid : "";
		if (groups[i]->memo != after->memo || strcmp(other, uid) != 0 || strcmp(groups[i]->master->original, after->master->original) != 0)
			continue;
		if (chosen < 0 || ce_group_same(groups[i], after) != 0)
			chosen = (long)i;
	}
	if (chosen < 0) {
		ce_groups_free(groups, count);
		return ESTALE;
	}

	error = store_add(&store_data, groups[chosen], folder, file, index);
	if (error == 0) {
		groups[chosen] = NULL;
		if (index < 0)
			store_data.entries[store_data.count - 1U].number = ++store_last_number;
	}
	ce_groups_free(groups, count);
	if (error != 0)
		return error;

	/* Succeeded: the item is as the file has it. */
	return 0;
}

/*
 * Tells EEXIST when a folder or file of the root other than except takes a
 * name, whatever its letters' case, or one of the four does.  others counts
 * the folders shown beside the four.
 */
static int
store_name_taken(
	const char *name,
	const char *except,
	size_t *others)
{
	struct dirent *entry;
	struct stat found;
	char path[CE_PATH_MAX];
	DIR *directory;
	size_t count;
	int taken;
	int order;
	int status;
	int i;

	taken = 0;
	for (i = 0; i < CAL_LISTS; i++) {
		order = strcasecmp(store_folders[i], name);
		if (order == 0)
			taken = 1;
	}

	directory = opendir(store_root);
	if (directory == NULL)
		return errno;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		if (except != NULL) {
			order = strcmp(entry->d_name, except);
			if (order == 0)
				continue;
		}
		order = strcasecmp(entry->d_name, name);
		if (order == 0)
			taken = 1;

		/* The folders of calendars of their own are counted. */
		order = strcasecmp(entry->d_name, STORE_MEMOS_FOLDER);
		if (order == 0)
			continue;
		for (i = 0; i < CAL_LISTS; i++) {
			order = strcmp(entry->d_name, store_folders[i]);
			if (order == 0)
				break;
		}
		(void)snprintf(path, sizeof(path), "%s/%s", store_root, entry->d_name);
		status = lstat(path, &found);
		if (i == CAL_LISTS && status == 0 && S_ISDIR(found.st_mode))
			count++;
	}
	(void)closedir(directory);
	if (others != NULL)
		*others = count;
	if (taken != 0)
		return EEXIST;

	/* Succeeded: the name is free. */
	return 0;
}

/* Moves one file of a calendar to the files as they were; a link stays. */
static int
store_remove_file(
	unsigned list,
	const char *file)
{
	struct stat found;
	char path[CE_PATH_MAX];
	int status;
	int error;

	store_path(store_root, (int)list, file, path, sizeof(path));
	status = lstat(path, &found);
	if (status != 0 && errno == ENOENT)
		return 0;
	if (status != 0)
		return errno;
	if (!S_ISREG(found.st_mode))
		return 0;

	error = store_keep_removed((int)list, file, 1);
	if (error != 0)
		return error;

	/* Succeeded: the file is gone. */
	return 0;
}

/* Counts what a folder holds. */
static size_t
store_entries(
	const char *path)
{
	struct dirent *entry;
	DIR *directory;
	size_t count;
	int dot;
	int dots;

	directory = opendir(path);
	if (directory == NULL)
		return 0;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		dot = strcmp(entry->d_name, ".");
		dots = strcmp(entry->d_name, "..");
		if (dot != 0 && dots != 0)
			count++;
	}
	(void)closedir(directory);

	return count;
}

/* Reads the root again and keeps what it holds now. */
static int
store_read_again(void)
{
	struct cal_data *data;
	int error;

	data = cal_store_read(store_root);
	if (data == NULL)
		return ENOMEM;
	error = cal_store_adopt(data);
	if (error != 0)
		return error;

	/* Succeeded: the store follows the disk. */
	return 0;
}
