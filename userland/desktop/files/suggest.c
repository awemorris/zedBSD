/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The folders the path's field suggests for its text (the titlebar's path,
 * ui-titlebar.c), looked for away from the window's thread (work.h): reading
 * the folder the path names may take seconds on a file system served by
 * another machine.
 *
 * A second after the last key, one job reads the folder.  A new one, or the
 * field being left, drops the one under way, so that an old list never comes
 * late.
 */

#include "files.h"
#include "mounts.h"
#include "work.h"

#include "userland/desktop/typed-log.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* How long after the last key the path's field suggests folders, in milliseconds. */
#define SUGGEST_REST_MS		1000U

/* How long the window waits for a search, so that a folder that answers soon is shown without another frame. */
#define SUGGEST_WAIT_MS		20U

/* The most entries of a folder looked at for the suggestions, so that a huge folder is not read to its end. */
#define SUGGEST_SCAN		4096U

/*
 * One search: the folder to read, the typed folder (put before each name in
 * the field) and the start of the names, whether hidden folders show, what
 * the log says of the typed path, and the folders found.  The record is the
 * job's until the window takes it.
 */
struct suggest_job {
	char folder[FM_PATH_MAX];
	char typed_folder[FM_TITLEBAR_TEXT];
	char prefix[FM_NAME_MAX];
	char said[FM_PATH_MAX];
	char labels[FM_SUGGESTIONS][FM_NAME_MAX];
	char texts[FM_SUGGESTIONS][FM_TITLEBAR_TEXT];
	int count;
	int hidden;
};

static void suggest_start(struct fm_app *app);
static void suggest_take(struct fm_app *app);
static void suggest_run(struct fm_work *work, void *record);
static void suggest_release(void *record);
static int suggest_folder(const char *folder, const struct dirent *item);
static void suggest_add(struct suggest_job *job, const char *name);

/*
 * Shows the folders a search found, and begins a search a second after the
 * path's field's last key: the folders in the folder the typed path names
 * whose names start with what follows its last slash.
 */
void
fm_location_tick(
	struct fm_app *app)
{
	int done;

	/* A search that finished shows its folders. */
	if (app->suggesting != NULL) {
		done = fm_work_wait(app->suggesting, 0U);
		if (done != 0)
			suggest_take(app);
	}

	/* Nothing typed since the last suggestions, or not a second ago yet. */
	if (app->location_typed_at == 0U)
		return;
	if (app->now < app->location_typed_at + SUGGEST_REST_MS)
		return;

	/* The typing has rested: the suggestions for the text now. */
	app->location_typed_at = 0;
	suggest_start(app);
}

/*
 * Forgets the suggestions being looked for.
 */
void
fm_location_unsuggest(
	struct fm_app *app)
{
	/* The job is let go without waiting; its folders have nowhere to go. */
	fm_work_drop(app->suggesting);
	app->suggesting = NULL;
}

/*
 * Empties the field's list and looks for the folders its text means: the
 * typed path up to its last slash is the folder (a leading ~ the home
 * folder), and what follows is the start of the names.
 */
static void
suggest_start(
	struct fm_app *app)
{
	struct suggest_job *job;
	char typed_folder[FM_TITLEBAR_TEXT];
	char mount[FM_PATH_MAX];
	char room[TYPED_LOG_ROOM];
	const char *said;
	const char *prefix;
	const char *slash;
	size_t prefix_length;
	int written;
	int done;

	/* A new list, empty until the folders are found. */
	fm_location_unsuggest(app);
	app->suggest_count = 0;
	app->suggest_serial++;

	/* What the log lines say of the typed path: the path only when asked for. */
	said = typed_log_text(room, app->location.text);

	/* The folder of the typed path and the start of the names (no slash: nothing to suggest). */
	slash = strrchr(app->location.text, '/');
	if (slash == NULL) {
		fm_log("LOCATION suggest text=%s count=0", said);
		return;
	}
	written = snprintf(typed_folder, sizeof(typed_folder), "%.*s", (int)(slash - app->location.text + 1), app->location.text);
	if (written < 0 || (size_t)written >= sizeof(typed_folder)) {
		fm_log("LOCATION suggest text=%s count=0", said);
		return;
	}

	/* A start longer than a name starts no name. */
	prefix = slash + 1;
	prefix_length = strlen(prefix);
	if (prefix_length >= FM_NAME_MAX) {
		fm_log("LOCATION suggest text=%s count=0", said);
		return;
	}

	/* The job's record; without memory there are no suggestions. */
	job = calloc(1, sizeof(*job));
	if (job == NULL) {
		fm_log("LOCATION suggest text=%s count=0", said);
		return;
	}
	memcpy(job->typed_folder, typed_folder, sizeof(job->typed_folder));
	memcpy(job->prefix, prefix, prefix_length + 1U);
	(void)snprintf(job->said, sizeof(job->said), "%s", said);
	job->hidden = app->show_hidden;

	/* The folder on the disk: a leading ~ is the home folder; one too long for a path suggests nothing. */
	if (typed_folder[0] == '~') {
		written = snprintf(job->folder, sizeof(job->folder), "%s%s", app->home, typed_folder + 1);
	} else {
		written = snprintf(job->folder, sizeof(job->folder), "%s", typed_folder);
	}
	if (written < 0 || (size_t)written >= sizeof(job->folder)) {
		suggest_release(job);
		fm_log("LOCATION suggest text=%s count=0", said);
		return;
	}

	/* The job, on the mount that holds the folder, ahead of the ones waiting; a job not started lets the record go. */
	fm_mounts_of(job->folder, mount, sizeof(mount));
	app->suggesting = fm_work_start(app->work, mount, 1, suggest_run, suggest_release, job);
	if (app->suggesting == NULL) {
		fm_log("LOCATION suggest text=%s count=0", said);
		return;
	}

	/* A folder that answers soon is shown at once. */
	done = fm_work_wait(app->suggesting, SUGGEST_WAIT_MS);
	if (done != 0)
		suggest_take(app);
}

/* Puts the folders a finished search found into the field's list. */
static void
suggest_take(
	struct fm_app *app)
{
	const struct suggest_job *job;

	/* The record is the window's now. */
	job = fm_work_record(app->suggesting);
	memcpy(app->suggest_labels, job->labels, sizeof(app->suggest_labels));
	memcpy(app->suggest_texts, job->texts, sizeof(app->suggest_texts));
	app->suggest_count = job->count;
	app->suggest_serial++;
	app->dirty = 1;

	/* The log line the tests read. */
	fm_log("LOCATION suggest text=%s count=%d", job->said, job->count);

	/* The job goes, its record with it. */
	fm_location_unsuggest(app);
}

/*
 * Reads the folder of a search for the names that start as typed and that are
 * folders, stopping when the job was dropped.  Hidden folders show only when
 * the start is a dot or hidden files are shown; the start is matched without
 * regard to ASCII case.
 */
static void
suggest_run(
	struct fm_work *work,
	void *record)
{
	struct suggest_job *job;
	struct dirent *item;
	DIR *directory;
	size_t prefix_length;
	size_t scanned;
	int dropped;
	int differs;
	int is_folder;

	/* The folder's entries; one that cannot be read suggests nothing. */
	job = record;
	directory = opendir(job->folder);
	if (directory == NULL)
		return;

	/* Each entry whose name starts as typed and that is a folder, as many as are kept. */
	prefix_length = strlen(job->prefix);
	scanned = 0;
	for (;;) {
		dropped = fm_work_dropped(work);
		if (dropped != 0)
			break;
		item = readdir(directory);
		if (item == NULL || scanned == SUGGEST_SCAN)
			break;
		scanned++;

		/* The folder itself and its parent are not suggested. */
		differs = strcmp(item->d_name, ".");
		if (differs == 0)
			continue;
		differs = strcmp(item->d_name, "..");
		if (differs == 0)
			continue;

		/* A hidden name only when asked for (the start is a dot) or hidden files are shown. */
		if (item->d_name[0] == '.' && job->prefix[0] != '.' && job->hidden == 0)
			continue;

		/* The start of the name as typed. */
		differs = strncasecmp(item->d_name, job->prefix, prefix_length);
		if (differs != 0)
			continue;

		/* A folder (a link to one counts). */
		is_folder = suggest_folder(job->folder, item);
		if (is_folder == 0)
			continue;
		suggest_add(job, item->d_name);
	}

	/* The folder is read. */
	(void)closedir(directory);
}

/* Lets a search's record go. */
static void
suggest_release(
	void *record)
{
	/* The record holds no other memory. */
	free(record);
}

/* Tells whether an entry of a folder is a folder, or a link to one; its type when the folder gives it, else from stat. */
static int
suggest_folder(
	const char *folder,
	const struct dirent *item)
{
	struct stat status;
	char path[FM_PATH_MAX];
	int written;
	int error;

	/* A folder by the entry's type. */
	if (item->d_type == DT_DIR)
		return 1;

	/* A file of another known type is no folder; a link or an unknown type is looked at. */
	if (item->d_type != DT_UNKNOWN && item->d_type != DT_LNK)
		return 0;
	written = snprintf(path, sizeof(path), "%s%s", folder, item->d_name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	error = stat(path, &status);
	if (error != 0)
		return 0;
	if (S_ISDIR(status.st_mode) == 0)
		return 0;

	/* Succeeded: a folder (followed). */
	return 1;
}

/*
 * Adds a folder to what a search found in the order of the names (without
 * regard to ASCII case): its label is its name and a slash, its text the
 * typed folder, its name and a slash, so that typing can go on into it.
 * A name after the last of a full list is not kept.
 */
static void
suggest_add(
	struct suggest_job *job,
	const char *name)
{
	char label[FM_NAME_MAX];
	char text[FM_TITLEBAR_TEXT];
	int written;
	int place;
	int order;

	/* The folder as shown and as put in the field; one too long for either is not suggested. */
	written = snprintf(label, sizeof(label), "%s/", name);
	if (written < 0 || (size_t)written >= sizeof(label))
		return;
	written = snprintf(text, sizeof(text), "%s%s/", job->typed_folder, name);
	if (written < 0 || (size_t)written >= sizeof(text))
		return;

	/* Its place among the names already kept. */
	place = 0;
	while (place < job->count) {
		order = strcasecmp(name, job->labels[place]);
		if (order < 0)
			break;
		place++;
	}

	/* A full list keeps only the first names. */
	if (place == FM_SUGGESTIONS)
		return;

	/* The names after it move down one (the last of a full list goes). */
	if (job->count == FM_SUGGESTIONS)
		job->count--;
	memmove(job->labels[place + 1], job->labels[place], (size_t)(job->count - place) * sizeof(job->labels[0]));
	memmove(job->texts[place + 1], job->texts[place], (size_t)(job->count - place) * sizeof(job->texts[0]));

	/* The folder in its place. */
	memcpy(job->labels[place], label, sizeof(label));
	memcpy(job->texts[place], text, sizeof(text));
	job->count++;
}
