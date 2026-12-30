/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The item counts of the folders a listing shows ("12 items"), asked away
 * from the window's thread (work.h): counting opens and reads a folder, which
 * may take seconds on a file system served by another machine.
 *
 * The drawing asks for a folder's count with fm_count_want and draws nothing
 * in its place until it came.  fm_count_tick gives the folders asked about to
 * one job at a time for the tab shown, all on one mount, and puts the counts
 * into the listing as they come.  A count asked under another setting of
 * hidden files is not used.
 */

#include "files.h"
#include "mounts.h"
#include "work.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How often, at most, a job wakes the window for the counts that came, in milliseconds. */
#define COUNT_TELL_MS	100U

/*
 * One job's folders: the paths it counts, what it found, and whether hidden
 * items count.  paths, count and hidden do not change once the job started.
 * The first done counts are there, and the window took the first taken of
 * them; counts and done are under the job's lock, taken is the window's.
 */
struct count_job {
	char *paths[FM_COUNTS];
	int counts[FM_COUNTS];
	unsigned count;
	unsigned done;
	unsigned taken;
	int hidden;
};

static void count_begin(struct fm_app *app, struct fm_tab *tab);
static int count_take(struct fm_app *app, struct fm_tab *tab);
static struct fm_entry *count_find(struct fm_listing *listing, const char *path);
static void count_run(struct fm_work *work, void *record);
static void count_release(void *record);
static uint64_t count_now(void);

/*
 * Asks for the item count of a folder of the listing shown, without waiting.
 *
 * Nothing is asked while the listing is being read again (its items are about
 * to be replaced), when the folder was asked already, or when as many as one
 * job takes are waiting (the drawing asks again after those came).
 */
void
fm_count_want(
	struct fm_app *app,
	const struct fm_entry *entry)
{
	struct fm_tab *tab;
	char *path;
	unsigned index;
	int differs;

	/* A reading under way replaces the items. */
	tab = fm_ui_tab(app);
	if (tab->reading != NULL)
		return;

	/* A folder asked already. */
	for (index = 0U; index < app->count_wanted_count; index++) {
		differs = strcmp(app->count_wanted[index], entry->path);
		if (differs == 0)
			return;
	}

	/* No more room until these are counted. */
	if (app->count_wanted_count >= FM_COUNTS)
		return;

	/* A copy of the path, since the listing may go before it is counted. */
	path = strdup(entry->path);
	if (path == NULL)
		return;
	app->count_wanted[app->count_wanted_count] = path;
	app->count_wanted_count++;
}

/*
 * Puts the counts that came into the listing of the tab shown, and starts
 * counting what was asked for.
 *
 * Returns nonzero when a count came, so that the window is drawn again.
 */
int
fm_count_tick(
	struct fm_app *app)
{
	struct fm_tab *tab;
	int came;

	/* What the job under way has found. */
	tab = fm_ui_tab(app);
	came = 0;
	if (tab->counting != NULL)
		came = count_take(app, tab);

	/* A listing being read again is counted once it is there. */
	if (tab->reading != NULL) {
		fm_count_forget(app);
		return came;
	}

	/* One job at a time for what was asked. */
	if (tab->counting == NULL && app->count_wanted_count != 0U)
		count_begin(app, tab);

	/* Reports whether a count came. */
	return came;
}

/*
 * Forgets the folders asked about and not yet counted.
 */
void
fm_count_forget(
	struct fm_app *app)
{
	unsigned index;

	/* Each copy of a path. */
	for (index = 0U; index < app->count_wanted_count; index++) {
		free(app->count_wanted[index]);
		app->count_wanted[index] = NULL;
	}

	/* Nothing is asked. */
	app->count_wanted_count = 0U;
}

/* Starts one job for the folders asked about that still have no count, on the mount of the first of them. */
static void
count_begin(
	struct fm_app *app,
	struct fm_tab *tab)
{
	struct count_job *job;
	const struct fm_entry *entry;
	char mount[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char *path;
	unsigned index;
	unsigned kept;
	int differs;

	/* The job's record; without memory the drawing asks again later. */
	job = calloc(1, sizeof(*job));
	if (job == NULL) {
		fm_count_forget(app);
		return;
	}
	job->hidden = app->show_hidden;

	/* Each folder asked about that the listing still wants a count for: into the job when on the first one's mount, kept else. */
	mount[0] = '\0';
	kept = 0U;
	for (index = 0U; index < app->count_wanted_count; index++) {
		path = app->count_wanted[index];
		app->count_wanted[index] = NULL;
		entry = count_find(&tab->listing, path);
		if (entry == NULL || entry->child_count != FM_COUNT_UNKNOWN) {
			free(path);
			continue;
		}

		/* The mount that holds it, which the first one chooses for the job. */
		fm_mounts_of(path, here, sizeof(here));
		if (job->count == 0U)
			memcpy(mount, here, sizeof(mount));
		differs = strcmp(here, mount);
		if (differs != 0) {
			app->count_wanted[kept] = path;
			kept++;
			continue;
		}

		/* The job's from here. */
		job->paths[job->count] = path;
		job->count++;
	}

	/* The others wait for the next job. */
	app->count_wanted_count = kept;
	if (job->count == 0U) {
		free(job);
		return;
	}

	/* A job that cannot start lets its record go; the drawing asks again. */
	tab->counting = fm_work_start(app->work, mount, 0, count_run, count_release, job);
}

/*
 * Puts the counts a tab's job has found so far into its listing, and lets the
 * job go once it is done or its setting of hidden files is not the window's.
 * Returns nonzero when a count was put in.
 */
static int
count_take(
	struct fm_app *app,
	struct fm_tab *tab)
{
	struct count_job *job;
	struct fm_entry *entry;
	int stale;
	int came;
	int done;

	/* Whether it finished, looked at before its counts so that none is missed. */
	done = fm_work_wait(tab->counting, 0U);
	job = fm_work_record(tab->counting);
	came = 0;
	stale = 0;
	fm_work_lock(tab->counting);

	/* Counts made with another setting of hidden files would be wrong. */
	if (job->hidden != app->show_hidden)
		stale = 1;

	/* Each count not taken yet, into its folder of the listing. */
	while (stale == 0 && job->taken < job->done) {
		entry = count_find(&tab->listing, job->paths[job->taken]);
		if (entry != NULL) {
			entry->child_count = job->counts[job->taken];
			came = 1;
		}
		job->taken++;
	}

	fm_work_unlock(tab->counting);

	/* A job done or of no use any more. */
	if (done != 0 || stale != 0) {
		fm_work_drop(tab->counting);
		tab->counting = NULL;
	}

	/* A stale job's folders are asked again by the next frame. */
	if (stale != 0)
		came = 1;

	/* Reports whether the window has something new to draw. */
	return came;
}

/* Finds the folder of a listing by its path; NULL when the listing has none. */
static struct fm_entry *
count_find(
	struct fm_listing *listing,
	const char *path)
{
	struct fm_entry *entry;
	size_t index;
	int differs;

	/* Each folder of the listing. */
	for (index = 0U; index < listing->count; index++) {
		entry = &listing->entries[index];
		if (entry->folder == 0 || entry->path == NULL)
			continue;
		differs = strcmp(entry->path, path);
		if (differs == 0)
			return entry;
	}

	/* Not listed. */
	return NULL;
}

/* Counts each folder of a job, stopping when the job was dropped. */
static void
count_run(
	struct fm_work *work,
	void *record)
{
	struct count_job *job;
	uint64_t told;
	uint64_t at;
	unsigned index;
	int found;
	int dropped;

	/* Each folder, one that cannot be read having no count to show. */
	job = record;
	told = count_now();
	for (index = 0U; index < job->count; index++) {
		dropped = fm_work_dropped(work);
		if (dropped != 0)
			return;
		found = fm_dir_count(job->paths[index], job->hidden);
		if (found < 0)
			found = FM_COUNT_NONE;

		fm_work_lock(work);
		job->counts[index] = found;
		job->done = index + 1U;
		fm_work_unlock(work);

		/* The window is woken for what came now and then. */
		at = count_now();
		if (at - told >= COUNT_TELL_MS) {
			told = at;
			fm_work_tell(work);
		}
	}
}

/* Lets a job's record go. */
static void
count_release(
	void *record)
{
	struct count_job *job;
	unsigned index;

	/* The paths and the record. */
	job = record;
	for (index = 0U; index < job->count; index++)
		free(job->paths[index]);
	free(job);
}

/* Tells a time in milliseconds that only goes forward. */
static uint64_t
count_now(void)
{
	struct timespec now;

	/* The monotonic clock; its failure leaves the time at the start. */
	now.tv_sec = 0;
	now.tv_nsec = 0;
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Seconds and nanoseconds in milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}
