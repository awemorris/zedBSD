/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of the installed licenses (licenses-load.h).
 *
 * A root is read directory by directory: the names, what each is (without
 * following a link), the index, and the table licenses.c makes of them.
 * Items that two directories tell alike, byte for byte, are shown once
 * (as far as a bounded amount of text read tells), and the rows are put
 * in the order of the list.  Every name, value and
 * text leaves here safe to draw.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <keiland/keiland_thread.h>

#include "licenses-load.h"

/* The most names of a root that are listed (beyond them they are only counted). */
#define LOAD_ROOT_NAME_MAX	65536U

/* The most characters shown of a name of an item, a version, a license, a page, a note and a file's name. */
#define LOAD_NAME_SHOWN		200U
#define LOAD_VERSION_SHOWN	64U
#define LOAD_LICENSE_SHOWN	200U
#define LOAD_WWW_SHOWN		300U
#define LOAD_NOTE_SHOWN		1023U
#define LOAD_FILE_SHOWN		128U

/* The first size of the buffer a file is read into. */
#define LOAD_BUFFER_FIRST	4096U

/*
 * A reading under way.  lock guards stop, abandoned and done; the thread
 * alone writes the result until done is set, and the interface reads it
 * only after that.  abandoned says that nobody waits any more, so the
 * thread frees the job itself when it ends.
 */
struct se_license_job {
	struct kl_mutex lock;
	struct kl_thread *thread;
	int stop;
	int abandoned;
	int done;
	int is_text;
	char *roots[SE_LICENSE_ROOTS];
	char *directory;
	char *name;
	struct se_license_list list;
	struct se_license_text_read text;
	size_t compared;
	int error;
};

/*
 * The names of one directory; more counts those beyond the limit, and
 * partial is 1 when reading them failed before the end.
 */
struct load_names {
	char **names;
	size_t count;
	size_t room;
	size_t more;
	int partial;
};

/*
 * What is kept beside a row while its root is read, for merging it with
 * another: the item it came from (NULL for a row that is none), the sizes
 * of the item's texts (and their bytes once they were read), the sum of
 * the sizes, the directory's table, whether the sizes were found and the
 * texts can be compared at all, whether the directory holds names no item
 * names (or not all of its names are known), and whether the row was
 * merged away.
 */
struct load_row_state {
	const struct se_license_item *item;
	struct se_license_text *texts;
	size_t bytes;
	size_t directory;
	int sized;
	int comparable;
	int texts_read;
	int has_others;
	int dropped;
};

/*
 * One root being read: the rows of its group with a state beside each, and
 * the tables of its directories, which the states point into.
 */
struct load_root {
	struct se_license_job *job;
	struct se_license_group *group;
	struct load_row_state *states;
	struct se_license_table *tables;
	size_t table_count;
	size_t table_room;
	int descriptor;
};

static void load_job_run(void *argument);
static int load_job_new(int is_text, struct se_license_job **job);
static void load_job_free(struct se_license_job *job);
static void load_job_start(struct se_license_job *job);
static int load_stopped(struct se_license_job *job);
static int load_list(struct se_license_job *job);
static int load_root(struct load_root *root, const char *path, int added);
static int load_root_entries(struct load_root *root, DIR *directory);
static void load_root_free(struct load_root *root);
static void load_group_lost(struct se_license_group *group);
static void load_group_clear(struct se_license_group *group);
static int load_read_names(DIR *directory, size_t max, struct load_names *names);
static void load_names_free(struct load_names *names);
static int load_compare_names(const void *left, const void *right);
static enum se_license_kind load_kind(int directory, const char *name);
static int load_open_file(int directory, const char *name, int *file);
static int load_open_directory(int parent, const char *name, int *descriptor);
static int load_read_bytes(int directory, const char *name, size_t max, char **bytes, size_t *length, int *truncated);
static int load_directory(struct load_root *root, const char *name);
static int load_directory_names(struct load_root *root, const char *name, DIR *directory);
static int load_table_rows(struct load_root *root, const char *name, size_t table_index);
static int load_item_row(struct load_root *root, const char *name, size_t table_index, size_t item_index, const struct se_license_files *others);
static int load_unread_row(struct load_root *root, const char *name);
static int load_file_row(struct load_root *root, const char *name, enum se_license_kind kind);
static int load_add_row(struct load_root *root, const char *name, const char *directory, struct se_license_row **row);
static int load_add_shared(struct load_root *root, const struct se_license_entry *entries, size_t count, const struct se_license_files **shared);
static int load_add_files(struct se_license_file **files, size_t *file_count, const struct se_license_entry *entries, size_t count, int other);
static char *load_row_name(const char *name, const char *directory);
static char *load_file_shown(const char *name);
static int load_visible(const char *string, size_t max);
static int load_blank(uint32_t codepoint);
static char *load_bytes_line(const char *string, size_t max);
static int load_merge(struct load_root *root);
static int load_item_sizes(struct load_root *root, size_t index);
static int load_sizes_alike(const struct load_row_state *first, const struct load_row_state *second);
static int load_item_texts(struct load_root *root, size_t index);
static void load_compact(struct load_root *root);
static int load_compare_rows(const void *left, const void *right);
static int load_compare_folded(const char *left, const char *right);
static void load_row_free(struct se_license_row *row);
static void load_text(struct se_license_job *job);
static size_t load_trim_cut(const char *bytes, size_t length);
static int load_utf8_valid(const char *bytes, size_t length);
static uint32_t load_decode(const char *bytes, size_t length, int utf8, size_t *index);
static int load_unsafe(uint32_t codepoint);
static size_t load_encode(uint32_t codepoint, char *out);

/*
 * Starts reading the two roots on a thread of its own.
 */
int
se_license_list_start(
	const char *system_root,
	const char *added_root,
	struct se_license_job **job)
{
	struct se_license_job *started;
	int error;

	/* No job until it is made. */
	*job = NULL;

	/* A job for a list. */
	error = load_job_new(0, &started);
	if (error != 0)
		return error;

	/* Its own copy of the system's root. */
	started->roots[SE_LICENSE_ROOT_SYSTEM] = strdup(system_root);
	if (started->roots[SE_LICENSE_ROOT_SYSTEM] == NULL) {
		load_job_free(started);
		return ENOMEM;
	}

	/* And of the added packages', when there are any. */
	if (added_root != NULL) {
		started->roots[SE_LICENSE_ROOT_ADDED] = strdup(added_root);
		if (started->roots[SE_LICENSE_ROOT_ADDED] == NULL) {
			load_job_free(started);
			return ENOMEM;
		}
	}

	/* The reading begins. */
	load_job_start(started);
	*job = started;

	/* Succeeded: the job runs. */
	return 0;
}

/*
 * Starts reading one text on a thread of its own.
 */
int
se_license_text_start(
	const char *root,
	const char *directory,
	const char *name,
	struct se_license_job **job)
{
	struct se_license_job *started;
	int error;

	/* No job until it is made. */
	*job = NULL;

	/* A job for a text. */
	error = load_job_new(1, &started);
	if (error != 0)
		return error;

	/* Its own copies of where the file is. */
	started->roots[SE_LICENSE_ROOT_SYSTEM] = strdup(root);
	if (started->roots[SE_LICENSE_ROOT_SYSTEM] == NULL) {
		load_job_free(started);
		return ENOMEM;
	}

	/* And of the file's name. */
	started->name = strdup(name);
	if (started->name == NULL) {
		load_job_free(started);
		return ENOMEM;
	}

	/* A file in a directory of the root keeps its directory's name. */
	if (directory != NULL) {
		started->directory = strdup(directory);
		if (started->directory == NULL) {
			load_job_free(started);
			return ENOMEM;
		}
	}

	/* The reading begins. */
	load_job_start(started);
	*job = started;

	/* Succeeded: the job runs. */
	return 0;
}

/*
 * Tells whether a job has finished its reading.
 */
int
se_license_job_done(
	struct se_license_job *job)
{
	int done;

	/* The thread's word under its lock. */
	kl_mutex_lock(&job->lock);

	done = job->done;

	kl_mutex_unlock(&job->lock);

	/* Reports whether the reading has ended. */
	return done;
}

/*
 * Takes the list a finished job read, and ends the job.
 */
int
se_license_list_take(
	struct se_license_job *job,
	struct se_license_list *list)
{
	int error;

	/* The thread ends before its result is taken. */
	if (job->thread != NULL)
		(void)kl_thread_join(job->thread);

	/* Forgets the thread that has been joined. */
	job->thread = NULL;

	/* The result moves to the caller, the job keeping nothing of it. */
	*list = job->list;
	memset(&job->list, 0, sizeof(job->list));
	error = job->error;
	load_job_free(job);

	/* A reading that failed leaves no list. */
	if (error != 0) {
		se_license_list_free(list);
		return error;
	}

	/* Succeeded: the caller owns the list. */
	return 0;
}

/*
 * Takes the text a finished job read, and ends the job.
 */
void
se_license_text_take(
	struct se_license_job *job,
	struct se_license_text_read *text)
{
	/* The thread ends before its result is taken. */
	if (job->thread != NULL)
		(void)kl_thread_join(job->thread);

	/* Forgets the thread that has been joined. */
	job->thread = NULL;

	/* The result moves to the caller. */
	*text = job->text;
	memset(&job->text, 0, sizeof(job->text));
	load_job_free(job);
}

/*
 * Lets a job go without waiting for it.
 */
void
se_license_job_drop(
	struct se_license_job *job)
{
	struct kl_thread *thread;

	/* Nothing to drop. */
	if (job == NULL)
		return;

	/* A finished job is ended at once; one still reading ends by itself. */
	kl_mutex_lock(&job->lock);

	if (job->done == 0) {
		job->abandoned = 1;
		job->stop = 1;
		thread = job->thread;

		kl_mutex_unlock(&job->lock);

		/* The job belongs to the thread from here. */
		(void)kl_thread_detach(thread);
		return;
	}

	kl_mutex_unlock(&job->lock);

	/* The thread is done: it is joined and the job freed. */
	se_license_job_end(job);
}

/*
 * Stops a job and waits for it.
 */
void
se_license_job_end(
	struct se_license_job *job)
{
	/* Nothing to end. */
	if (job == NULL)
		return;

	/* The thread is asked to stop at its next name. */
	kl_mutex_lock(&job->lock);

	job->stop = 1;

	kl_mutex_unlock(&job->lock);

	/* It ends, and the job goes with what it read. */
	if (job->thread != NULL)
		(void)kl_thread_join(job->thread);

	/* Forgets the thread that has been joined. */
	job->thread = NULL;
	load_job_free(job);
}

/*
 * Reports how many files a row has, its own and its directory's others.
 */
size_t
se_license_row_file_count(
	const struct se_license_row *row)
{
	size_t count;

	/* The row's own, and the shared others when it has some. */
	count = row->file_count;
	if (row->others != NULL)
		count += row->others->count;

	/* Succeeded: both together. */
	return count;
}

/*
 * Reports a row's file at an index below its count of files.
 */
const struct se_license_file *
se_license_row_file(
	const struct se_license_row *row,
	size_t index)
{
	/* The row's own come first. */
	if (index < row->file_count)
		return &row->files[index];

	/* Succeeded: one of the directory's others. */
	return &row->others->files[index - row->file_count];
}

/*
 * Frees what a list holds and leaves it empty.
 */
void
se_license_list_free(
	struct se_license_list *list)
{
	struct se_license_group *group;
	unsigned root;

	/* The rows and the tables of each root, and its path. */
	for (root = 0; root < SE_LICENSE_ROOTS; root++) {
		group = &list->groups[root];
		load_group_clear(group);
		free(group->path);
	}

	/* The list is empty again. */
	memset(list, 0, sizeof(*list));
}

/*
 * Frees what a text holds and leaves it empty.
 */
void
se_license_text_free(
	struct se_license_text_read *text)
{
	/* The bytes, and nothing left behind. */
	free(text->text);
	memset(text, 0, sizeof(*text));
}

/*
 * Makes a copy of a string that came from the disk, safe to draw on one
 * line.
 */
char *
se_license_clean_line(
	const char *string,
	size_t max)
{
	char *out;
	uint32_t codepoint;
	size_t length;
	size_t index;
	size_t used;
	size_t count;
	size_t room;
	int utf8;
	int unsafe;

	/* A character takes at most four bytes, so the copy is bounded by the characters kept. */
	length = strlen(string);
	room = max;
	if (length < room)
		room = length;

	/* Allocates the copy. */
	out = malloc(room * 4U + 4U);
	if (out == NULL)
		return NULL;

	/* Bytes that are not UTF-8 are each a character of ISO-8859-1. */
	utf8 = load_utf8_valid(string, length);

	/* Each character, a space for one that must not be drawn, until the limit. */
	used = 0;
	count = 0;
	index = 0;
	while (index < length) {
		if (count == max) {
			used += load_encode(0x2026U, &out[used]);
			break;
		}

		/* The next character. */
		codepoint = load_decode(string, length, utf8, &index);
		unsafe = load_unsafe(codepoint);
		if (unsafe)
			codepoint = ' ';

		/* Writes the character into the copy. */
		used += load_encode(codepoint, &out[used]);
		count++;
	}

	/* The end of the string. */
	out[used] = '\0';

	/* Succeeded: the caller owns the copy. */
	return out;
}

/*
 * Makes a copy of a text that came from the disk, safe to draw.
 */
int
se_license_clean_text(
	const char *bytes,
	size_t length,
	char **cleaned,
	size_t *cleaned_length)
{
	char *out;
	char *grown;
	uint32_t codepoint;
	size_t index;
	size_t used;
	size_t room;
	size_t column;
	size_t spaces;
	int utf8;
	int unsafe;
	int compared;

	/* Nothing is given until the whole text is made. */
	*cleaned = NULL;
	*cleaned_length = 0;

	/* A buffer as long as the text, grown when tabs or ISO-8859-1 lengthen it. */
	room = length + 16U;
	out = malloc(room);
	if (out == NULL)
		return ENOMEM;

	/* Bytes that are not UTF-8 are read as ISO-8859-1, the whole text one way. */
	utf8 = load_utf8_valid(bytes, length);

	/* A byte order mark at the start says nothing. */
	index = 0;
	if (utf8 != 0 && length >= 3U) {
		compared = memcmp(bytes, "\xef\xbb\xbf", 3U);
		if (compared == 0)
			index = 3U;
	}

	/* Each character, with its column in its line for the tabs. */
	used = 0;
	column = 0;
	while (index < length) {
		/* Room for the longest thing one character can become (a tab's eight spaces). */
		if (used + 16U > room) {
			room = room * 2U + 16U;
			grown = realloc(out, room);
			if (grown == NULL) {
				free(out);
				return ENOMEM;
			}

			/* Takes the larger buffer. */
			out = grown;
		}

		/* The next character. */
		codepoint = load_decode(bytes, length, utf8, &index);

		/* A CR before an LF goes; the LF ends the line. */
		if (codepoint == '\r' &&
		    index < length &&
		    bytes[index] == '\n')
			continue;

		/* A line's end is kept and starts a new column. */
		if (codepoint == '\n') {
			out[used] = '\n';
			used++;
			column = 0;
			continue;
		}

		/* A tab goes to the next eighth column. */
		if (codepoint == '\t') {
			spaces = 8U - column % 8U;
			memset(&out[used], ' ', spaces);
			used += spaces;
			column += spaces;
			continue;
		}

		/* Anything else that must not be drawn is a space. */
		unsafe = load_unsafe(codepoint);
		if (unsafe)
			codepoint = ' ';

		/* Writes the character into the copy. */
		used += load_encode(codepoint, &out[used]);
		column++;
	}

	/* The end of the text. */
	out[used] = '\0';
	*cleaned = out;
	*cleaned_length = used;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/* Reads what a job was made for, and hands its result over or frees it. */
static void
load_job_run(
	void *argument)
{
	struct se_license_job *job;
	int abandoned;

	/* The work the job was made for. */
	job = argument;
	if (job->is_text) {
		load_text(job);
	} else {
		job->error = load_list(job);
	}

	/* A job nobody waits for is freed here; else it is marked done. */
	kl_mutex_lock(&job->lock);

	abandoned = job->abandoned;
	if (abandoned == 0)
		job->done = 1;

	kl_mutex_unlock(&job->lock);

	/* The abandoned job's memory goes with its thread. */
	if (abandoned != 0)
		load_job_free(job);
}

/* Makes an empty job with its lock. */
static int
load_job_new(
	int is_text,
	struct se_license_job **job)
{
	struct se_license_job *made;
	int error;

	/* The job, zeroed. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Its lock. */
	error = kl_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Hands the job to the caller. */
	made->is_text = is_text;
	*job = made;

	/* Succeeded: the job is ready to be filled. */
	return 0;
}

/* Frees a job and whatever it holds; no thread uses it any more. */
static void
load_job_free(
	struct se_license_job *job)
{
	unsigned root;

	/* What it was asked. */
	for (root = 0; root < SE_LICENSE_ROOTS; root++)
		free(job->roots[root]);

	/* Frees the names of the file to read. */
	free(job->directory);
	free(job->name);

	/* What it read and nobody took. */
	se_license_list_free(&job->list);
	se_license_text_free(&job->text);

	/* The lock, and the job. */
	kl_mutex_destroy(&job->lock);
	free(job);
}

/* Starts a job's thread; without a thread the reading is done at once. */
static void
load_job_start(
	struct se_license_job *job)
{
	struct kl_thread_options options;
	int error;

	/* A quiet thread: the reader waits for it, but nothing else is slowed. */
	memset(&options, 0, sizeof(options));
	options.name = "licenses";
	options.run = load_job_run;
	options.argument = job;
	options.priority = KL_THREAD_PRIORITY_LOW;
	error = kl_thread_start(&options, &job->thread);

	/* Without a thread the work is done here, and the job is done at once. */
	if (error != 0) {
		job->thread = NULL;
		load_job_run(job);
	}
}

/* Tells whether the job was asked to stop. */
static int
load_stopped(
	struct se_license_job *job)
{
	int stop;

	/* The interface's word under the lock. */
	kl_mutex_lock(&job->lock);

	stop = job->stop;

	kl_mutex_unlock(&job->lock);

	/* Reports whether the reading is to stop. */
	return stop;
}

/* Reads both roots of a list job. */
static int
load_list(
	struct se_license_job *job)
{
	struct load_root root;
	unsigned index;
	int added;
	int error;

	/* Each root that is given, into its group. */
	for (index = 0; index < SE_LICENSE_ROOTS; index++) {
		if (job->roots[index] == NULL)
			continue;

		/* A root read alone, with its own states and tables. */
		memset(&root, 0, sizeof(root));
		root.job = job;
		root.group = &job->list.groups[index];
		root.descriptor = -1;
		added = 0;
		if (index == SE_LICENSE_ROOT_ADDED)
			added = 1;

		/* Reads the root, then frees what its reading used. */
		error = load_root(&root, job->roots[index], added);
		load_root_free(&root);

		/* A job asked to stop ends at once. */
		if (error == ECANCELED)
			return error;

		/* Any other failure is this root's alone: it is said unreadable and the others stay. */
		if (error != 0)
			load_group_lost(&job->list.groups[index]);
	}

	/* Succeeded: both roots are read, or said unreadable. */
	return 0;
}

/* Reads one root into its group, merging and ordering its rows. */
static int
load_root(
	struct load_root *root,
	const char *path,
	int added)
{
	DIR *directory;
	int error;

	/* The root's path, for the messages that name it. */
	root->group->path = strdup(path);
	if (root->group->path == NULL)
		return ENOMEM;

	/* An added packages' root that is not there is nothing to show; anything else that cannot be opened is said. */
	root->descriptor = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (root->descriptor < 0) {
		if (added && errno == ENOENT)
			return 0;

		/* Says that the root is there and cannot be read. */
		root->group->present = 1;
		root->group->unreadable = 1;
		return 0;
	}

	/* The names are read from the descriptor, which the stream then owns. */
	root->group->present = 1;
	directory = fdopendir(root->descriptor);
	if (directory == NULL) {
		(void)close(root->descriptor);
		root->descriptor = -1;
		root->group->unreadable = 1;
		return 0;
	}

	/* Each directory and file of the root, then the rows merged and ordered. */
	root->descriptor = dirfd(directory);
	error = load_root_entries(root, directory);
	if (error == 0)
		error = load_merge(root);

	/* Drops the rows merged away and orders the rest. */
	if (error == 0) {
		load_compact(root);

		/* The rows in the order of the list. */
		if (root->group->row_count > 1U)
			qsort(root->group->rows, root->group->row_count, sizeof(*root->group->rows), load_compare_rows);
	}

	/* The stream and its descriptor go. */
	(void)closedir(directory);
	root->descriptor = -1;

	/* Reports a failure of the reading. */
	if (error != 0)
		return error;

	/* Succeeded: the root is read. */
	return 0;
}

/* Makes a row or rows of each name of a root, in the order of the names. */
static int
load_root_entries(
	struct load_root *root,
	DIR *directory)
{
	struct load_names names;
	enum se_license_kind kind;
	size_t index;
	size_t taken;
	int stopped;
	int error;

	/* The names of the root, in order. */
	memset(&names, 0, sizeof(names));
	error = load_read_names(directory, LOAD_ROOT_NAME_MAX, &names);
	if (error != 0) {
		load_names_free(&names);
		return error;
	}

	/* What is beyond the limit is only counted; names not all read are said so. */
	root->group->more += names.more;
	if (names.partial)
		root->group->partial = 1;

	/* Takes no more names than a root shows. */
	taken = names.count;
	if (taken > SE_LICENSE_DIRECTORY_MAX) {
		root->group->more += taken - SE_LICENSE_DIRECTORY_MAX;
		taken = SE_LICENSE_DIRECTORY_MAX;
	}

	/* A directory gives its items; a file standing in the root gives a row of its own. */
	for (index = 0; index < taken && error == 0; index++) {
		stopped = load_stopped(root->job);
		if (stopped) {
			error = ECANCELED;
			break;
		}

		/* What the name is, without following a link. */
		kind = load_kind(root->descriptor, names.names[index]);
		if (kind == SE_LICENSE_DIRECTORY) {
			error = load_directory(root, names.names[index]);
		} else {
			error = load_file_row(root, names.names[index], kind);
		}
	}

	/* The names go. */
	load_names_free(&names);

	/* Reports a failure of the reading. */
	if (error != 0)
		return error;

	/* Succeeded: every name has its row. */
	return 0;
}

/* Frees what reading a root used besides its group. */
static void
load_root_free(
	struct load_root *root)
{
	size_t row;
	size_t text;
	size_t table;

	/* The texts read for merging. */
	for (row = 0; root->states != NULL && row < root->group->row_room; row++) {
		if (root->states[row].texts == NULL)
			continue;

		/* Frees the bytes of each text read. */
		for (text = 0; text < root->states[row].item->file_count; text++)
			free((char *)root->states[row].texts[text].bytes);

		/* Frees the array of the texts. */
		free(root->states[row].texts);
	}

	/* The states, and the tables the states pointed into. */
	free(root->states);
	for (table = 0; table < root->table_count; table++)
		se_license_table_free(&root->tables[table]);

	/* Frees the array of the tables. */
	free(root->tables);
}

/* Makes the group of a root whose reading failed: nothing of it, and said unreadable. */
static void
load_group_lost(
	struct se_license_group *group)
{
	/* What was made of it goes; its path stays for the message. */
	load_group_clear(group);
	group->more = 0;
	group->present = 1;
	group->unreadable = 1;
	group->errors = 0;
	group->partial = 0;
}

/* Frees the rows of a group and the tables they point to. */
static void
load_group_clear(
	struct se_license_group *group)
{
	struct se_license_files *files;
	struct se_license_files *next;
	size_t index;

	/* The rows. */
	for (index = 0; index < group->row_count; index++)
		load_row_free(&group->rows[index]);

	/* Empties the array of rows. */
	free(group->rows);
	group->rows = NULL;
	group->row_count = 0;
	group->row_room = 0;

	/* The tables of the other files, one for each directory that had some. */
	for (files = group->shared;
	     files != NULL;
	     files = next) {
		next = files->next;
		for (index = 0; index < files->count; index++) {
			free(files->files[index].name);
			free(files->files[index].shown);
		}

		/* Frees the table of files. */
		free(files->files);
		free(files);
	}

	/* Leaves the group with no table. */
	group->shared = NULL;
}

/* Reads the names of a directory, "." and ".." left out, in the order of their bytes. */
static int
load_read_names(
	DIR *directory,
	size_t max,
	struct load_names *names)
{
	struct dirent *entry;
	char **grown;
	char *copy;
	size_t room;
	int compared;
	int parent_compared;

	/* Each name of the directory. */
	for (;;) {
		/* The end of the names leaves errno as it was; a failure sets it, and the names read stay. */
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL) {
			if (errno != 0)
				names->partial = 1;

			/* Stops at the end of the names. */
			break;
		}

		/* The directory itself and the one above are not names of it. */
		compared = strcmp(entry->d_name, ".");
		parent_compared = strcmp(entry->d_name, "..");
		if (compared == 0 || parent_compared == 0)
			continue;

		/* Beyond the limit, only counted. */
		if (names->count >= max) {
			names->more++;
			continue;
		}

		/* Room for one more. */
		if (names->count == names->room) {
			room = names->room * 2U + 16U;
			grown = realloc(names->names, room * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;

			/* Takes the longer list. */
			names->names = grown;
			names->room = room;
		}

		/* The name, kept. */
		copy = strdup(entry->d_name);
		if (copy == NULL)
			return ENOMEM;

		/* Adds the copy to the list. */
		names->names[names->count] = copy;
		names->count++;
	}

	/* The names in the order of their bytes. */
	if (names->count > 1U)
		qsort(names->names, names->count, sizeof(*names->names), load_compare_names);

	/* Succeeded: the names are listed. */
	return 0;
}

/* Frees a list of names. */
static void
load_names_free(
	struct load_names *names)
{
	size_t index;

	/* Each name, then the list. */
	for (index = 0; index < names->count; index++)
		free(names->names[index]);

	/* Frees the array of names. */
	free(names->names);
}

/* Orders two names by their bytes. */
static int
load_compare_names(
	const void *left,
	const void *right)
{
	const char *const *first;
	const char *const *second;
	int compared;

	/* The two names. */
	first = left;
	second = right;
	compared = strcmp(*first, *second);

	/* Reports which comes first. */
	return compared;
}

/* Tells what a name in a directory is, without following a link. */
static enum se_license_kind
load_kind(
	int directory,
	const char *name)
{
	struct stat status;
	int file;
	int error;

	/* The name itself. */
	error = fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW);
	if (error != 0)
		return SE_LICENSE_UNREADABLE;

	/* A link is not followed. */
	if (S_ISLNK(status.st_mode))
		return SE_LICENSE_LINK;

	/* A directory is read on its own. */
	if (S_ISDIR(status.st_mode))
		return SE_LICENSE_DIRECTORY;

	/* A fifo, a socket or a device is not a text. */
	if (!S_ISREG(status.st_mode))
		return SE_LICENSE_SPECIAL;

	/* A plain file must also open. */
	error = load_open_file(directory, name, &file);
	if (error != 0)
		return SE_LICENSE_UNREADABLE;

	/* Closes the file opened only to try it. */
	(void)close(file);

	/* Succeeded: a file that can be read. */
	return SE_LICENSE_FILE;
}

/*
 * Opens a plain file of a directory for reading.  A link is not followed,
 * a fifo does not block, and what was opened is looked at through its
 * descriptor.
 */
static int
load_open_file(
	int directory,
	const char *name,
	int *file)
{
	struct stat status;
	int descriptor;
	int error;
	int failed;

	/* Nothing is given until the file is open. */
	*file = -1;

	/* The name, opened as it is. */
	descriptor = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* What was opened, not what the name was a moment ago. */
	failed = fstat(descriptor, &status);
	if (failed != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Only a plain file is read. */
	if (!S_ISREG(status.st_mode)) {
		(void)close(descriptor);
		return EINVAL;
	}

	/* Hands the file to the caller. */
	*file = descriptor;

	/* Succeeded: the caller closes it. */
	return 0;
}

/* Opens a directory of a directory, without following a link. */
static int
load_open_directory(
	int parent,
	const char *name,
	int *descriptor)
{
	int opened;

	/* Nothing is given until the directory is open. */
	*descriptor = -1;

	/* The name, opened only as a directory. */
	opened = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (opened < 0)
		return errno;

	/* Hands the directory to the caller. */
	*descriptor = opened;

	/* Succeeded: the caller closes it. */
	return 0;
}

/* Reads at most max bytes of a plain file, NUL-terminated; truncated says there were more. */
static int
load_read_bytes(
	int directory,
	const char *name,
	size_t max,
	char **bytes,
	size_t *length,
	int *truncated)
{
	char *buffer;
	char *grown;
	size_t room;
	size_t used;
	size_t wanted;
	ssize_t taken;
	int file;
	int error;

	/* Nothing is given until the file is read. */
	*bytes = NULL;
	*length = 0;
	*truncated = 0;

	/* The file. */
	error = load_open_file(directory, name, &file);
	if (error != 0)
		return error;

	/* A buffer that grows as the file is read. */
	room = LOAD_BUFFER_FIRST;
	buffer = malloc(room + 1U);
	if (buffer == NULL) {
		(void)close(file);
		return ENOMEM;
	}

	/* One byte more than the limit is read, to know there was more. */
	used = 0;
	error = 0;
	while (used <= max) {
		/* A full buffer is made larger. */
		if (used == room) {
			room = room * 2U;
			grown = realloc(buffer, room + 1U);
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}

			/* Takes the larger buffer. */
			buffer = grown;
		}

		/* As much as the buffer and the limit hold. */
		wanted = room - used;
		if (wanted > max + 1U - used)
			wanted = max + 1U - used;

		/* Reads the next bytes. */
		taken = read(file, &buffer[used], wanted);
		if (taken < 0 && errno == EINTR)
			continue;

		/* Stops the reading at a failure. */
		if (taken < 0) {
			error = errno;
			break;
		}

		/* The end of the file. */
		if (taken == 0)
			break;

		/* Counts the bytes read. */
		used += (size_t)taken;
	}

	/* The file goes. */
	(void)close(file);
	if (error != 0) {
		free(buffer);
		return error;
	}

	/* Only the limit's bytes are kept. */
	if (used > max) {
		used = max;
		*truncated = 1;
	}

	/* Ends the bytes as a string and hands them to the caller. */
	buffer[used] = '\0';
	*bytes = buffer;
	*length = used;

	/* Succeeded: the caller owns the bytes. */
	return 0;
}

/* Reads one directory of a root and makes its rows. */
static int
load_directory(
	struct load_root *root,
	const char *name)
{
	DIR *directory;
	int descriptor;
	int error;

	/* A directory that cannot be opened is shown as such. */
	error = load_open_directory(root->descriptor, name, &descriptor);
	if (error != 0) {
		error = load_unread_row(root, name);
		return error;
	}

	/* Its names are read from the descriptor, which the stream then owns. */
	directory = fdopendir(descriptor);
	if (directory == NULL) {
		(void)close(descriptor);
		error = load_unread_row(root, name);
		return error;
	}

	/* Its table and its rows. */
	error = load_directory_names(root, name, directory);
	(void)closedir(directory);

	/* Reports a failure of the reading. */
	if (error != 0)
		return error;

	/* Succeeded: the directory has its rows. */
	return 0;
}

/* Reads the names and the index of an open directory into a table, and makes its rows. */
static int
load_directory_names(
	struct load_root *root,
	const char *name,
	DIR *directory)
{
	struct load_names names;
	struct se_license_entry *entries;
	struct se_license_table *tables;
	struct se_license_table *table;
	char *index;
	size_t index_length;
	size_t entry;
	size_t room;
	size_t first;
	size_t row;
	int descriptor;
	int truncated;
	int compared;
	int partial;
	int error;

	/* The names of the directory. */
	memset(&names, 0, sizeof(names));
	error = load_read_names(directory, SE_LICENSE_ENTRY_MAX, &names);
	if (error != 0) {
		load_names_free(&names);
		return error;
	}

	/* What is beyond the limit is only counted; names not all read are said so. */
	root->group->more += names.more;
	partial = names.partial;

	/* A directory known to hold nothing has nothing to show, and no row. */
	if (names.count == 0 &&
	    names.more == 0 &&
	    !partial) {
		load_names_free(&names);
		return 0;
	}

	/* What each is, and the index's bytes when it is a plain file. */
	descriptor = dirfd(directory);
	entries = calloc(names.count + 1U, sizeof(*entries));
	if (entries == NULL) {
		load_names_free(&names);
		return ENOMEM;
	}

	/* Starts with no index read. */
	index = NULL;
	index_length = 0;
	for (entry = 0; entry < names.count; entry++) {
		entries[entry].name = names.names[entry];
		entries[entry].kind = load_kind(descriptor, names.names[entry]);
		compared = strcmp(names.names[entry], SE_LICENSE_INDEX_NAME);
		if (compared != 0 || entries[entry].kind != SE_LICENSE_FILE)
			continue;

		/* A longer index is refused by its reader; one that cannot be read is told so. */
		(void)load_read_bytes(descriptor, names.names[entry], SE_LICENSE_INDEX_MAX + 1U, &index, &index_length, &truncated);
	}

	/* Room for the directory's table. */
	if (root->table_count == root->table_room) {
		room = root->table_room * 2U + 16U;
		tables = realloc(root->tables, room * sizeof(*tables));
		if (tables == NULL) {
			free(index);
			free(entries);
			load_names_free(&names);
			return ENOMEM;
		}

		/* Takes the longer array of tables. */
		root->tables = tables;
		root->table_room = room;
	}

	/* The table made of the index and the names. */
	table = &root->tables[root->table_count];
	error = se_license_table_read(table, index, index_length, entries, names.count);
	free(index);
	free(entries);
	load_names_free(&names);
	if (error != 0)
		return error;

	/* Counts the table. */
	root->table_count++;

	/* A wrong item of an index is remembered for the group. */
	if (table->dropped_count != 0U)
		root->group->errors = 1;

	/* The directory's rows. */
	first = root->group->row_count;
	error = load_table_rows(root, name, root->table_count - 1U);
	if (error != 0)
		return error;

	/* A directory read in part is said so, and its rows are not merged away: its unread names are unknown. */
	if (partial) {
		root->group->partial = 1;
		for (row = first; row < root->group->row_count; row++) {
			root->group->rows[row].partial = 1;
			root->states[row].has_others = 1;
		}
	}

	/* Succeeded: the directory is read. */
	return 0;
}

/* Makes the rows of a directory's table: one for each item, or one for a directory without an index. */
static int
load_table_rows(
	struct load_root *root,
	const char *name,
	size_t table_index)
{
	const struct se_license_table *table;
	const struct se_license_files *others;
	struct se_license_row *row;
	size_t item;
	int error;

	/* The directory's table. */
	table = &root->tables[table_index];

	/* Without an index the directory is one row under its own name, holding every file. */
	if (table->indexed == 0) {
		error = load_add_row(root, name, name, &row);
		if (error != 0)
			return error;

		/* A full list has only counted the row. */
		if (row == NULL)
			return 0;

		/* Remembers a wrong item of the index. */
		if (table->dropped_count != 0U)
			row->errors = 1;

		/* Gives the row every file of the directory. */
		error = load_add_files(&row->files, &row->file_count, table->others, table->other_count, 1);
		if (error != 0)
			return error;

		/* Succeeded: the directory has its row. */
		return 0;
	}

	/* The files no item names are kept once, for all the items' rows. */
	others = NULL;
	if (table->other_count != 0U && root->group->row_count < SE_LICENSE_ROW_MAX) {
		error = load_add_shared(root, table->others, table->other_count, &others);
		if (error != 0)
			return error;
	}

	/* One row for each item. */
	for (item = 0; item < table->item_count; item++) {
		error = load_item_row(root, name, table_index, item, others);
		if (error != 0)
			return error;
	}

	/* Succeeded: every item has its row. */
	return 0;
}

/* Makes the row of one item of a table. */
static int
load_item_row(
	struct load_root *root,
	const char *name,
	size_t table_index,
	size_t item_index,
	const struct se_license_files *others)
{
	const struct se_license_table *table;
	const struct se_license_item *item;
	struct se_license_row *row;
	struct load_row_state *state;
	int error;

	/* The item and its row under the item's name. */
	table = &root->tables[table_index];
	item = &table->items[item_index];
	error = load_add_row(root, item->name, name, &row);
	if (error != 0)
		return error;

	/* A full list has only counted the row. */
	if (row == NULL)
		return 0;

	/* The version the index gives, made safe. */
	free(row->version);
	row->version = se_license_clean_line(item->version, LOAD_VERSION_SHOWN);
	if (row->version == NULL)
		return ENOMEM;

	/* The license expression, made safe. */
	free(row->license);
	row->license = se_license_clean_line(item->license, LOAD_LICENSE_SHOWN);
	if (row->license == NULL)
		return ENOMEM;

	/* The page of the origin, made safe. */
	free(row->www);
	row->www = se_license_clean_line(item->www, LOAD_WWW_SHOWN);
	if (row->www == NULL)
		return ENOMEM;

	/* The sentence the license requires, made safe. */
	free(row->note);
	row->note = se_license_clean_line(item->note, LOAD_NOTE_SHOWN);
	if (row->note == NULL)
		return ENOMEM;

	/* Remembers a wrong item of the index. */
	if (table->dropped_count != 0U)
		row->errors = 1;

	/* The texts the item names, then the files beside them; those no item names are shared. */
	error = load_add_files(&row->files, &row->file_count, item->files, item->file_count, 0);
	if (error != 0)
		return error;

	/* Adds the files beside the texts. */
	error = load_add_files(&row->files, &row->file_count, item->extras, item->extra_count, 1);
	if (error != 0)
		return error;

	/* Points the row to the directory's other files. */
	row->others = others;

	/* What merging needs, beside the row. */
	state = &root->states[root->group->row_count - 1U];
	state->item = item;
	state->directory = table_index;
	state->has_others = 0;
	if (table->other_count != 0U)
		state->has_others = 1;

	/* Succeeded: the item has its row. */
	return 0;
}

/* Makes the row of a directory that cannot be read. */
static int
load_unread_row(
	struct load_root *root,
	const char *name)
{
	struct se_license_row *row;
	int error;

	/* The directory's own name, and that it cannot be read. */
	error = load_add_row(root, name, name, &row);
	if (error != 0)
		return error;

	/* Marks the row unreadable unless the list is full. */
	if (row != NULL)
		row->unreadable = 1;

	/* Succeeded: the directory is listed. */
	return 0;
}

/* Makes the row of a file (or whatever else is there) standing in the root. */
static int
load_file_row(
	struct load_root *root,
	const char *name,
	enum se_license_kind kind)
{
	struct se_license_entry entry;
	struct se_license_row *row;
	int error;

	/* A row under the file's name, with the file as its text. */
	error = load_add_row(root, name, NULL, &row);
	if (error != 0)
		return error;

	/* A full list has only counted the row. */
	if (row == NULL)
		return 0;

	/* Describes the file as the only name of the row. */
	entry.name = name;
	entry.kind = kind;
	error = load_add_files(&row->files, &row->file_count, &entry, 1U, 0);
	if (error != 0)
		return error;

	/* Succeeded: the file is listed. */
	return 0;
}

/*
 * Adds a row with a name and a directory (NULL: none) to the group, with
 * the other values empty.  *row is NULL when the group is full; the row is
 * only counted then.
 */
static int
load_add_row(
	struct load_root *root,
	const char *name,
	const char *directory,
	struct se_license_row **row)
{
	struct se_license_group *group;
	struct se_license_row *rows;
	struct se_license_row *made;
	struct load_row_state *states;
	size_t room;
	int compared;

	/* A full group only counts what more there is. */
	*row = NULL;
	group = root->group;
	if (group->row_count >= SE_LICENSE_ROW_MAX) {
		group->more++;
		return 0;
	}

	/* Room for the row and its state, the two growing together. */
	if (group->row_count == group->row_room) {
		room = group->row_room * 2U + 16U;
		rows = realloc(group->rows, room * sizeof(*rows));
		if (rows == NULL)
			return ENOMEM;

		/* Takes the longer array of rows. */
		group->rows = rows;

		/* Grows the states beside the rows. */
		states = realloc(root->states, room * sizeof(*states));
		if (states == NULL)
			return ENOMEM;

		/* Zeroes the new states and takes the longer array. */
		memset(&states[group->row_room], 0, (room - group->row_room) * sizeof(*states));
		root->states = states;
		group->row_room = room;
	}

	/* The row, counted at once so that a failure below still frees it. */
	made = &group->rows[group->row_count];
	memset(made, 0, sizeof(*made));
	root->states[group->row_count].item = NULL;
	group->row_count++;

	/* Its name, made safe and visible. */
	made->name = load_row_name(name, directory);
	if (made->name == NULL)
		return ENOMEM;

	/* An empty version. */
	made->version = strdup("");
	if (made->version == NULL)
		return ENOMEM;

	/* An empty license. */
	made->license = strdup("");
	if (made->license == NULL)
		return ENOMEM;

	/* An empty page of origin. */
	made->www = strdup("");
	if (made->www == NULL)
		return ENOMEM;

	/* An empty note. */
	made->note = strdup("");
	if (made->note == NULL)
		return ENOMEM;

	/* Its directory, as it is, to open its files; the system's own entry comes first. */
	if (directory != NULL) {
		made->directory = strdup(directory);
		if (made->directory == NULL)
			return ENOMEM;

		/* Finds the system's own entry by its directory's name. */
		compared = strcmp(directory, "zedbsd");
		if (compared == 0 && group == &root->job->list.groups[SE_LICENSE_ROOT_SYSTEM])
			made->first = 1;
	}

	/* Hands the row to the caller. */
	*row = made;

	/* Succeeded: the row is in the group. */
	return 0;
}

/* Makes the table of a directory's other files and links it to the group, which frees it. */
static int
load_add_shared(
	struct load_root *root,
	const struct se_license_entry *entries,
	size_t count,
	const struct se_license_files **shared)
{
	struct se_license_files *made;
	int error;

	/* Nothing is given until the table is made. */
	*shared = NULL;

	/* The table, linked at once so that a failure below still frees it. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Puts the table first in the group's list. */
	made->next = root->group->shared;
	root->group->shared = made;

	/* The names in it. */
	error = load_add_files(&made->files, &made->count, entries, count, 1);
	if (error != 0)
		return error;

	/* Hands the table to the caller. */
	*shared = made;

	/* Succeeded: the rows may point to it. */
	return 0;
}

/* Adds names to a list of files, as texts (other 0) or as the files beside them (other 1). */
static int
load_add_files(
	struct se_license_file **files,
	size_t *file_count,
	const struct se_license_entry *entries,
	size_t count,
	int other)
{
	struct se_license_file *grown;
	struct se_license_file *file;
	size_t index;

	/* Nothing to add. */
	if (count == 0U)
		return 0;

	/* Room for them all. */
	grown = realloc(*files, (*file_count + count) * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	/* Takes the longer array of files. */
	*files = grown;

	/* Each name, as it is and as it is shown. */
	for (index = 0; index < count; index++) {
		/* Counted at once, with no strings yet, so that a failure below still frees them. */
		file = &grown[*file_count];
		file->name = NULL;
		file->shown = NULL;
		file->kind = entries[index].kind;
		file->other = other;
		(*file_count)++;

		/* The name as the directory has it. */
		file->name = strdup(entries[index].name);
		if (file->name == NULL)
			return ENOMEM;

		/* The name as it is shown. */
		file->shown = load_file_shown(entries[index].name);
		if (file->shown == NULL)
			return ENOMEM;
	}

	/* Succeeded: the files are in the list. */
	return 0;
}

/*
 * Makes the name a row is shown under: its own; when nothing of it can be
 * seen, its directory's; when neither can, the bytes written out.
 */
static char *
load_row_name(
	const char *name,
	const char *directory)
{
	const char *source;
	char *made;
	int visible;

	/* The name itself. */
	visible = load_visible(name, LOAD_NAME_SHOWN);
	if (visible) {
		made = se_license_clean_line(name, LOAD_NAME_SHOWN);
		return made;
	}

	/* The directory's name stands for one that cannot be seen. */
	source = name;
	if (directory != NULL) {
		source = directory;
		visible = load_visible(directory, LOAD_NAME_SHOWN);
		if (visible) {
			made = se_license_clean_line(directory, LOAD_NAME_SHOWN);
			return made;
		}
	}

	/* Neither can be seen: its bytes. */
	made = load_bytes_line(source, LOAD_NAME_SHOWN);

	/* Succeeded: the caller owns it, NULL without memory. */
	return made;
}

/* Makes the name a file is shown under: its own, or its bytes when nothing of it can be seen. */
static char *
load_file_shown(
	const char *name)
{
	char *made;
	int visible;

	/* A name that can be seen. */
	visible = load_visible(name, LOAD_FILE_SHOWN);
	if (visible) {
		made = se_license_clean_line(name, LOAD_FILE_SHOWN);
		return made;
	}

	/* Else its bytes. */
	made = load_bytes_line(name, LOAD_FILE_SHOWN);

	/* Succeeded: the caller owns it, NULL without memory. */
	return made;
}

/* Tells whether any of a string's first max characters can be seen. */
static int
load_visible(
	const char *string,
	size_t max)
{
	uint32_t codepoint;
	size_t length;
	size_t index;
	size_t count;
	int utf8;
	int blank;

	/* Read as the string will be shown. */
	length = strlen(string);
	utf8 = load_utf8_valid(string, length);

	/* The first character that leaves a mark. */
	index = 0;
	for (count = 0; count < max && index < length; count++) {
		codepoint = load_decode(string, length, utf8, &index);
		blank = load_blank(codepoint);
		if (!blank)
			return 1;
	}

	/* Succeeded: nothing to see. */
	return 0;
}

/* Tells whether a character leaves no mark: a space, or one of no width that only shapes others. */
static int
load_blank(
	uint32_t codepoint)
{
	int unsafe;

	/* The characters that are drawn as a space. */
	unsafe = load_unsafe(codepoint);
	if (unsafe)
		return 1;

	/* The spaces leave no mark. */
	if (codepoint == ' ' ||
	    codepoint == 0xa0U ||
	    codepoint == 0x1680U ||
	    codepoint == 0x3000U)
		return 1;

	/* The soft hyphen, the joiners and the other marks of no width, and the spaces of the general punctuation. */
	if (codepoint == 0xadU ||
	    codepoint == 0x034fU ||
	    codepoint == 0x180eU)
		return 1;
	if (codepoint >= 0x2000U && codepoint <= 0x200fU)
		return 1;

	/* The separators, the embeddings of direction and the narrow space. */
	if (codepoint >= 0x2028U && codepoint <= 0x202fU)
		return 1;

	/* The invisible operators and isolates. */
	if (codepoint >= 0x205fU && codepoint <= 0x206fU)
		return 1;

	/* The fillers and the blank pattern. */
	if (codepoint == 0x115fU ||
	    codepoint == 0x1160U ||
	    codepoint == 0x2800U)
		return 1;
	if (codepoint == 0x3164U || codepoint == 0xffa0U)
		return 1;

	/* The variation selectors of the basic plane. */
	if (codepoint >= 0xfe00U && codepoint <= 0xfe0fU)
		return 1;

	/* The tags and the selectors above the basic planes. */
	if (codepoint >= 0xe0000U && codepoint <= 0xe0fffU)
		return 1;

	/* Succeeded: a character that can be seen. */
	return 0;
}

/* Writes a string's bytes as \xNN, at most max characters of them and an ellipsis; NULL without memory. */
static char *
load_bytes_line(
	const char *string,
	size_t max)
{
	static const char digits[] = "0123456789abcdef";
	char *out;
	unsigned byte;
	size_t length;
	size_t shown;
	size_t index;
	size_t used;

	/* Four characters for each byte that is shown. */
	length = strlen(string);
	shown = length;
	if (shown > max / 4U)
		shown = max / 4U;

	/* Allocates the copy. */
	out = malloc(shown * 4U + 4U);
	if (out == NULL)
		return NULL;

	/* Each byte written out. */
	used = 0;
	for (index = 0; index < shown; index++) {
		byte = (unsigned char)string[index];
		out[used] = '\\';
		out[used + 1U] = 'x';
		out[used + 2U] = digits[byte >> 4];
		out[used + 3U] = digits[byte & 0x0fU];
		used += 4U;
	}

	/* What was left out is marked. */
	if (shown < length)
		used += load_encode(0x2026U, &out[used]);

	/* Ends the string. */
	out[used] = '\0';

	/* Succeeded: the caller owns it. */
	return out;
}

/*
 * Marks the rows of items that an earlier directory of the root tells
 * alike, byte for byte.  A row whose directory holds names no item names
 * stays, so that those names are not lost with it.  Without memory, or
 * past the bytes of text a list compares, the rows not yet marked stay.
 */
static int
load_merge(
	struct load_root *root)
{
	struct load_row_state *states;
	size_t later;
	size_t earlier;
	int compared;
	int same;
	int alike;
	int stopped;
	int error;

	/* Each row of an item against the earlier ones of other directories. */
	states = root->states;
	for (later = 1; later < root->group->row_count; later++) {
		if (states[later].item == NULL || states[later].has_others)
			continue;

		/* A merge reads texts, so a job asked to stop leaves at once. */
		stopped = load_stopped(root->job);
		if (stopped)
			return ECANCELED;

		/* The first earlier row that tells the same thing takes it. */
		error = 0;
		for (earlier = 0; earlier < later; earlier++) {
			if (states[earlier].item == NULL ||
			    states[earlier].dropped ||
			    states[earlier].directory == states[later].directory)
				continue;

			/* Only rows of the same name are worth looking at the texts of. */
			compared = strcmp(states[earlier].item->name, states[later].item->name);
			if (compared != 0)
				continue;

			/* The sizes of both, found once. */
			error = load_item_sizes(root, earlier);
			if (error != 0)
				break;

			/* Finds the sizes of the later row's texts. */
			error = load_item_sizes(root, later);
			if (error != 0)
				break;

			/* Texts of different sizes are not read. */
			alike = load_sizes_alike(&states[earlier], &states[later]);
			if (!alike)
				continue;

			/* The texts of both, read once. */
			error = load_item_texts(root, earlier);
			if (error != 0)
				break;

			/* Reads the later row's texts. */
			error = load_item_texts(root, later);
			if (error != 0)
				break;

			/* The same in every value and every byte: the later row goes. */
			same = se_license_item_same(states[earlier].item, states[earlier].texts, states[later].item, states[later].texts);
			if (same) {
				states[later].dropped = 1;
				break;
			}
		}

		/* Without memory the merging stops here: the rows stay apart. */
		if (error == ENOMEM)
			return 0;

		/* A failure other than memory goes to the caller. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the rows to leave out are marked. */
	return 0;
}

/* Finds the size of each text of a row's item, once; a row with a text that is not a whole plain file cannot be compared. */
static int
load_item_sizes(
	struct load_root *root,
	size_t index)
{
	struct load_row_state *state;
	const struct se_license_item *item;
	struct stat status;
	size_t file;
	int directory;
	int failed;
	int error;

	/* A row looked at already keeps its sizes. */
	state = &root->states[index];
	if (state->sized)
		return 0;

	/* Room for each text of the item. */
	item = state->item;
	state->texts = calloc(item->file_count + 1U, sizeof(*state->texts));
	if (state->texts == NULL)
		return ENOMEM;

	/* Remembers that the row has been looked at. */
	state->sized = 1;

	/* The item's directory; one that cannot be opened leaves the row uncomparable. */
	error = load_open_directory(root->descriptor, root->group->rows[index].directory, &directory);
	if (error != 0)
		return 0;

	/* Each text's size, as long as every one is a plain file that is read whole. */
	state->comparable = 1;
	for (file = 0; file < item->file_count; file++) {
		if (item->files[file].kind != SE_LICENSE_FILE) {
			state->comparable = 0;
			break;
		}

		/* Looks at the text without following a link. */
		failed = fstatat(directory, item->files[file].name, &status, AT_SYMLINK_NOFOLLOW);

		/* Only a whole plain file within the limit is compared. */
		if (failed != 0 ||
		    !S_ISREG(status.st_mode) ||
		    status.st_size > SE_LICENSE_FILE_BYTES) {
			state->comparable = 0;
			break;
		}

		/* Keeps the text's size and adds it to the row's. */
		state->texts[file].length = (size_t)status.st_size;
		state->bytes += (size_t)status.st_size;
	}

	/* The directory goes. */
	(void)close(directory);

	/* Succeeded: the sizes are known. */
	return 0;
}

/* Tells whether two rows could be alike by their texts' count and sizes. */
static int
load_sizes_alike(
	const struct load_row_state *first,
	const struct load_row_state *second)
{
	size_t file;

	/* Both comparable, with no extra files and as many texts. */
	if (!first->comparable || !second->comparable)
		return 0;

	/* An item with extra files is never merged. */
	if (first->item->extra_count != 0U || second->item->extra_count != 0U)
		return 0;

	/* The items must have as many texts. */
	if (first->item->file_count != second->item->file_count)
		return 0;

	/* Each pair of texts as long as each other. */
	for (file = 0; file < first->item->file_count; file++) {
		if (first->texts[file].length != second->texts[file].length)
			return 0;
	}

	/* Succeeded: their bytes are worth reading. */
	return 1;
}

/*
 * Reads the texts of a row's item whole, once, within the bytes a list
 * compares; a text that is not read stays NULL.
 */
static int
load_item_texts(
	struct load_root *root,
	size_t index)
{
	struct load_row_state *state;
	const struct se_license_item *item;
	char *bytes;
	char *shrunk;
	size_t length;
	size_t file;
	int directory;
	int truncated;
	int error;

	/* A row read already keeps its texts. */
	state = &root->states[index];
	if (state->texts_read)
		return 0;

	/* Past the bytes a list compares, nothing more is read. */
	if (state->bytes > SE_LICENSE_MERGE_BYTES - root->job->compared)
		return 0;

	/* Remembers that the texts have been read. */
	state->texts_read = 1;

	/* The item's directory. */
	error = load_open_directory(root->descriptor, root->group->rows[index].directory, &directory);
	if (error != 0)
		return 0;

	/* Each text whole, no longer than it was found to be. */
	item = state->item;
	for (file = 0; file < item->file_count; file++) {
		bytes = NULL;
		error = load_read_bytes(directory, item->files[file].name, state->texts[file].length, &bytes, &length, &truncated);
		if (error == ENOMEM) {
			(void)close(directory);
			return ENOMEM;
		}

		/* One that changed or was not read is compared with nothing. */
		if (error != 0 ||
		    truncated ||
		    length != state->texts[file].length) {
			free(bytes);
			continue;
		}

		/* The buffer is kept no larger than the text. */
		shrunk = realloc(bytes, length + 1U);
		if (shrunk != NULL)
			bytes = shrunk;

		/* Keeps the text and counts its bytes against the list's. */
		state->texts[file].bytes = bytes;
		root->job->compared += length;
	}

	/* The directory goes. */
	(void)close(directory);

	/* Succeeded: the texts are read. */
	return 0;
}

/* Removes the rows that were merged away. */
static void
load_compact(
	struct load_root *root)
{
	struct se_license_group *group;
	size_t row;
	size_t kept;

	/* The rows kept move up over the ones dropped. */
	group = root->group;
	kept = 0;
	for (row = 0; row < group->row_count; row++) {
		if (root->states[row].item != NULL && root->states[row].dropped) {
			load_row_free(&group->rows[row]);
			continue;
		}

		/* Moves the row up. */
		group->rows[kept] = group->rows[row];
		kept++;
	}

	/* The count of the rows that stay. */
	group->row_count = kept;
}

/* Orders two rows: the system's own entry, then by name (ASCII case aside), then by directory. */
static int
load_compare_rows(
	const void *left,
	const void *right)
{
	const struct se_license_row *first;
	const struct se_license_row *second;
	const char *first_directory;
	const char *second_directory;
	int compared;

	/* The system's own entry is before every other. */
	first = left;
	second = right;
	if (first->first != second->first)
		return second->first - first->first;

	/* By name, then by its bytes when only the case differs. */
	compared = load_compare_folded(first->name, second->name);
	if (compared != 0)
		return compared;

	/* Then by the bytes of the name. */
	compared = strcmp(first->name, second->name);
	if (compared != 0)
		return compared;

	/* Rows of one name by their directories. */
	first_directory = "";
	if (first->directory != NULL)
		first_directory = first->directory;

	/* Takes the second row's directory, "" for a file in the root. */
	second_directory = "";
	if (second->directory != NULL)
		second_directory = second->directory;

	/* Compares the directories. */
	compared = strcmp(first_directory, second_directory);

	/* Reports which comes first. */
	return compared;
}

/* Compares two strings with the ASCII letters' case aside. */
static int
load_compare_folded(
	const char *left,
	const char *right)
{
	unsigned first;
	unsigned second;

	/* Byte by byte, upper case letters counted as lower case. */
	for (;;) {
		first = (unsigned char)*left;
		second = (unsigned char)*right;
		if (first >= 'A' && first <= 'Z')
			first += 'a' - 'A';

		/* Folds the second letter too. */
		if (second >= 'A' && second <= 'Z')
			second += 'a' - 'A';

		/* Stops at the first difference or the end. */
		if (first != second || first == 0U)
			break;

		/* Goes to the next byte. */
		left++;
		right++;
	}

	/* Reports the order of the first bytes that differ. */
	return (int)first - (int)second;
}

/* Frees what a row holds. */
static void
load_row_free(
	struct se_license_row *row)
{
	size_t file;

	/* The files' names. */
	for (file = 0; file < row->file_count; file++) {
		free(row->files[file].name);
		free(row->files[file].shown);
	}

	/* Frees the array of files. */
	free(row->files);

	/* The values. */
	free(row->name);
	free(row->version);
	free(row->license);
	free(row->www);
	free(row->note);
	free(row->directory);
}

/* Reads the text of a text job. */
static void
load_text(
	struct se_license_job *job)
{
	char *bytes;
	size_t length;
	int root;
	int directory;
	int truncated;
	int error;

	/* The root. */
	root = open(job->roots[SE_LICENSE_ROOT_SYSTEM], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (root < 0) {
		job->text.error = errno;
		return;
	}

	/* The file's directory, when it is not in the root itself. */
	directory = root;
	if (job->directory != NULL) {
		error = load_open_directory(root, job->directory, &directory);
		if (error != 0) {
			(void)close(root);
			job->text.error = error;
			return;
		}
	}

	/* The bytes, at most the limit's. */
	error = load_read_bytes(directory, job->name, SE_LICENSE_FILE_BYTES, &bytes, &length, &truncated);
	if (directory != root)
		(void)close(directory);

	/* Closes the root. */
	(void)close(root);
	if (error != 0) {
		job->text.error = error;
		return;
	}

	/* A cut file is not left with half a character, which would make it all ISO-8859-1. */
	if (truncated)
		length = load_trim_cut(bytes, length);

	/* The text made safe to draw. */
	error = se_license_clean_text(bytes, length, &job->text.text, &job->text.length);
	free(bytes);
	if (error != 0) {
		job->text.error = error;
		return;
	}

	/* Says whether the file was cut. */
	job->text.truncated = truncated;
}

/* Reports the length of bytes without a character the cut left unfinished at their end. */
static size_t
load_trim_cut(
	const char *bytes,
	size_t length)
{
	size_t start;
	size_t need;
	unsigned lead;

	/* The last character's first byte, at most four back. */
	start = length;
	while (start > 0U &&
	       length - start < 3U &&
	       ((unsigned char)bytes[start - 1U] & 0xc0U) == 0x80U) {
		start--;
	}

	/* Bytes that are all continuations are left as they are. */
	if (start == 0U)
		return length;

	/* Stands on the lead byte. */
	start--;

	/* How many bytes its lead byte asks for. */
	lead = (unsigned char)bytes[start];
	need = 1U;
	if (lead >= 0xc0U)
		need = 2U;

	/* A lead byte from 0xe0 asks for three. */
	if (lead >= 0xe0U)
		need = 3U;

	/* A lead byte from 0xf0 asks for four. */
	if (lead >= 0xf0U)
		need = 4U;

	/* A character that is not all there is left out. */
	if (length - start < need)
		return start;

	/* Succeeded: the last character is whole. */
	return length;
}

/* Tells whether the bytes are UTF-8: no overlong form, no surrogate, nothing above U+10FFFF. */
static int
load_utf8_valid(
	const char *bytes,
	size_t length)
{
	const unsigned char *next;
	const unsigned char *end;
	unsigned char lead;
	unsigned char low;
	unsigned char high;
	int follow;
	int step;

	/* Each character in turn. */
	next = (const unsigned char *)bytes;
	end = next + length;
	while (next < end) {
		lead = *next;
		next++;
		if (lead < 0x80U)
			continue;

		/* The first byte says how many follow and what the second may be. */
		low = 0x80;
		high = 0xbf;
		if (lead >= 0xc2U && lead <= 0xdfU) {
			follow = 1;
		} else if (lead >= 0xe0U && lead <= 0xefU) {
			follow = 2;
			if (lead == 0xe0U)
				low = 0xa0;

			/* After 0xed, a second byte above 0x9f would name a surrogate. */
			if (lead == 0xedU)
				high = 0x9f;
		} else if (lead >= 0xf0U && lead <= 0xf4U) {
			follow = 3;
			if (lead == 0xf0U)
				low = 0x90;

			/* After 0xf4, a second byte above 0x8f would pass U+10FFFF. */
			if (lead == 0xf4U)
				high = 0x8f;
		} else {
			return 0;
		}

		/* A character cut short by the end of the bytes is wrong. */
		if (end - next < follow)
			return 0;

		/* Refuses a second byte outside its range. */
		if (*next < low || *next > high)
			return 0;

		/* Goes past the second byte. */
		next++;

		/* The rest are plain continuation bytes. */
		for (step = 1; step < follow; step++) {
			if ((*next & 0xc0U) != 0x80U)
				return 0;

			/* Goes past the continuation byte. */
			next++;
		}
	}

	/* Succeeded: every byte belongs to a character. */
	return 1;
}

/* Reports the character at *index and moves past it: of UTF-8 (which was checked), or one byte of ISO-8859-1. */
static uint32_t
load_decode(
	const char *bytes,
	size_t length,
	int utf8,
	size_t *index)
{
	uint32_t codepoint;
	unsigned lead;
	int follow;

	/* The first byte. */
	lead = (unsigned char)bytes[*index];
	*index += 1U;
	if (!utf8 || lead < 0x80U)
		return lead;

	/* The bits of the lead byte, and how many bytes follow. */
	if (lead >= 0xf0U) {
		codepoint = lead & 0x07U;
		follow = 3;
	} else if (lead >= 0xe0U) {
		codepoint = lead & 0x0fU;
		follow = 2;
	} else {
		codepoint = lead & 0x1fU;
		follow = 1;
	}

	/* Six bits from each byte after it. */
	while (follow > 0 && *index < length) {
		codepoint = (codepoint << 6) | ((unsigned char)bytes[*index] & 0x3fU);
		*index += 1U;
		follow--;
	}

	/* Succeeded: the character. */
	return codepoint;
}

/* Tells whether a character must not be drawn: a control, or one that moves the direction or breaks the line. */
static int
load_unsafe(
	uint32_t codepoint)
{
	/* The controls of ASCII. */
	if (codepoint < 0x20U)
		return 1;

	/* The delete character and the C1 controls. */
	if (codepoint >= 0x7fU && codepoint <= 0x9fU)
		return 1;

	/* The marks of direction. */
	if (codepoint == 0x061cU ||
	    codepoint == 0x200eU ||
	    codepoint == 0x200fU)
		return 1;

	/* The embeddings and overrides of direction. */
	if (codepoint >= 0x202aU && codepoint <= 0x202eU)
		return 1;

	/* The isolates of direction. */
	if (codepoint >= 0x2066U && codepoint <= 0x2069U)
		return 1;

	/* The separators of lines and paragraphs, and the byte order mark. */
	if (codepoint == 0x2028U ||
	    codepoint == 0x2029U ||
	    codepoint == 0xfeffU)
		return 1;

	/* Succeeded: a character that may be drawn. */
	return 0;
}

/* Writes a character as UTF-8 (out holds four bytes) and reports its length. */
static size_t
load_encode(
	uint32_t codepoint,
	char *out)
{
	/* One byte. */
	if (codepoint < 0x80U) {
		out[0] = (char)codepoint;
		return 1U;
	}

	/* Two bytes. */
	if (codepoint < 0x800U) {
		out[0] = (char)(0xc0U | (codepoint >> 6));
		out[1] = (char)(0x80U | (codepoint & 0x3fU));
		return 2U;
	}

	/* Three bytes. */
	if (codepoint < 0x10000U) {
		out[0] = (char)(0xe0U | (codepoint >> 12));
		out[1] = (char)(0x80U | ((codepoint >> 6) & 0x3fU));
		out[2] = (char)(0x80U | (codepoint & 0x3fU));
		return 3U;
	}

	/* Four bytes. */
	out[0] = (char)(0xf0U | (codepoint >> 18));
	out[1] = (char)(0x80U | ((codepoint >> 12) & 0x3fU));
	out[2] = (char)(0x80U | ((codepoint >> 6) & 0x3fU));
	out[3] = (char)(0x80U | (codepoint & 0x3fU));
	return 4U;
}
