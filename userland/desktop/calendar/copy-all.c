/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copy of a whole calendar (copy-all.h).  A thread of its own writes each
 * event, as it is shown with the changes that wait, into a folder whose name
 * starts with a dot, which the store does not read; then it flushes the
 * folder and renames it to the calendar's name, or that name with a number,
 * never over a folder that is there.  The events are lent by the snapshot
 * the caller holds, and are not changed.
 *
 * A copy that stops or fails removes the files it wrote and then the folder;
 * files it did not write are left, and the folder with them.  A folder left
 * by a program that ended during a copy is cleared a day later.
 */

#include "copy-all.h"
#include "account-read.h"
#include "feed.h"
#include "userland/desktop/calendar/core/copy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The start of the name of the folder a copy is written into. */
#define ALL_PREFIX		".copy-"

/* The milliseconds between two tellings of how far the copy is. */
#define ALL_TELL_MS		100U

/* The most numbers tried after the calendar's name. */
#define ALL_NUMBERS		100U

/* The age in seconds of a folder a copy left, before it is cleared. */
#define ALL_STALE		(24 * 60 * 60)

/* The room of a path. */
#define ALL_PATH_MAX		1536

/* One copy and its thread; the lock guards stop and state. */
struct ca_all {
	pthread_t thread;
	pthread_mutex_t lock;
	const struct ca_calendar *calendar;	/* lent */
	char root[1024];
	char wanted[CE_COPY_NAME_MAX + 1U];
	void (*notify)(void *context);
	void *context;
	uint64_t told_ms;
	int stop;
	struct ca_all_state state;
};

static void *all_run(void *argument);
static int all_write(struct ca_all *all, char name[CE_COPY_NAME_MAX + 1U]);
static int all_events(struct ca_all *all, const char *folder, const char *name);
static int all_event(const struct ca_event *event, const char *folder, const char *name, unsigned *lacks, int *unreadable);
static int all_publish(struct ca_all *all, const char *folder, char name[CE_COPY_NAME_MAX + 1U]);
static void all_name(const char *wanted, unsigned number, char name[CE_COPY_NAME_MAX + 1U]);
static int all_taken(const char *root, const char *name);
static int all_rename(const char *from, const char *to);
static int all_flush(const char *path);
static void all_discard(const char *folder);
static int all_written(const char *name);
static int all_uuid_form(const char *text);
static int all_stopped(struct ca_all *all);
static void all_tell(struct ca_all *all);
static uint64_t all_now_ms(void);

/*
 * Starts a copy of a calendar into a new one under root.  notify is called
 * on the copy's thread when there is more to read and when it ends.  Returns
 * 0, EINVAL, ENAMETOOLONG, ENOMEM or an error of pthread_create.
 */
int
ca_all_start(
	const char *root,
	const struct ca_calendar *calendar,
	void (*notify)(void *context),
	void *context,
	struct ca_all **all)
{
	struct ca_all *made;
	const char *wanted;
	int written;
	int error;

	if (root == NULL || root[0] == '\0' || calendar == NULL || notify == NULL || all == NULL)
		return EINVAL;
	*all = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	written = snprintf(made->root, sizeof(made->root), "%s", root);
	if (written < 0 || (size_t)written >= sizeof(made->root)) {
		free(made);
		return ENAMETOOLONG;
	}

	/* The new calendar's name is the copied one's, when it can name a folder. */
	wanted = calendar->info.name;
	if (wanted == NULL)
		wanted = "";
	error = ce_copy_name(wanted, made->wanted);
	if (error != 0)
		(void)snprintf(made->wanted, sizeof(made->wanted), "Calendar");
	made->calendar = calendar;
	made->notify = notify;
	made->context = context;
	made->state.count = calendar->count;

	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}
	error = pthread_create(&made->thread, NULL, all_run, made);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Succeeded: the copy runs. */
	*all = made;
	return 0;
}

/*
 * Tells how far a copy is.
 */
void
ca_all_get(
	struct ca_all *all,
	struct ca_all_state *state)
{
	(void)pthread_mutex_lock(&all->lock);
	*state = all->state;
	(void)pthread_mutex_unlock(&all->lock);
}

/*
 * Asks a copy to stop; its end is told as any.
 */
void
ca_all_stop(
	struct ca_all *all)
{
	(void)pthread_mutex_lock(&all->lock);
	all->stop = 1;
	(void)pthread_mutex_unlock(&all->lock);
}

/*
 * Stops a copy that still runs, waits for it and frees it.
 */
void
ca_all_close(
	struct ca_all *all)
{
	if (all == NULL)
		return;
	ca_all_stop(all);
	(void)pthread_join(all->thread, NULL);
	(void)pthread_mutex_destroy(&all->lock);
	free(all);
}

/*
 * Clears the folders copies left under root more than a day before now.
 */
void
ca_all_sweep(
	const char *root,
	int64_t now)
{
	struct dirent *entry;
	struct stat status;
	char path[ALL_PATH_MAX];
	size_t length;
	DIR *directory;
	int written;
	int different;
	int uuid;
	int result;

	directory = opendir(root);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* Only folders named as a copy names its own. */
		different = strncmp(entry->d_name, ALL_PREFIX, sizeof(ALL_PREFIX) - 1U);
		if (different != 0)
			continue;
		length = strlen(entry->d_name);
		if (length != sizeof(ALL_PREFIX) - 1U + CF_UUID_ROOM - 1U)
			continue;
		uuid = all_uuid_form(entry->d_name + sizeof(ALL_PREFIX) - 1U);
		if (!uuid)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", root, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		result = lstat(path, &status);
		if (result != 0 || !S_ISDIR(status.st_mode))
			continue;
		if (now - (int64_t)status.st_mtime <= ALL_STALE)
			continue;
		all_discard(path);
	}
	(void)closedir(directory);
}

/* The thread: the whole copy, then its end. */
static void *
all_run(
	void *argument)
{
	struct ca_all *all;
	char name[CE_COPY_NAME_MAX + 1U];
	int error;

	all = argument;
	name[0] = '\0';
	error = all_write(all, name);

	(void)pthread_mutex_lock(&all->lock);
	all->state.error = error;
	all->state.finished = 1;
	(void)snprintf(all->state.name, sizeof(all->state.name), "%s", name);
	(void)pthread_mutex_unlock(&all->lock);
	all->notify(all->context);

	return NULL;
}

/* Writes the events into a folder of their own and gives it the name. */
static int
all_write(
	struct ca_all *all,
	char name[CE_COPY_NAME_MAX + 1U])
{
	char uuid[CF_UUID_ROOM];
	char folder[ALL_PATH_MAX];
	unsigned number;
	int written;
	int status;
	int taken;
	int error;

	/* The folder the events go into, hidden from the store. */
	error = cf_uuid(uuid);
	if (error != 0)
		return error;
	written = snprintf(folder, sizeof(folder), "%s/%s%s", all->root, ALL_PREFIX, uuid);
	if (written < 0 || (size_t)written >= sizeof(folder))
		return ENAMETOOLONG;
	status = mkdir(folder, 0700);
	if (status != 0)
		return errno;

	/* The events name the calendar as their category: the first name free now. */
	taken = 1;
	for (number = 1U; number <= ALL_NUMBERS && taken; number++) {
		all_name(all->wanted, number, name);
		taken = all_taken(all->root, name);
	}
	error = all_events(all, folder, name);
	if (error == 0)
		error = all_flush(folder);
	if (error == 0)
		error = all_publish(all, folder, name);
	if (error != 0) {
		all_discard(folder);
		return error;
	}

	/* The calendar is there in full; a failed flush of the root does not take it back. */
	(void)all_flush(all->root);

	/* Succeeded: the new calendar is made. */
	return 0;
}

/* Writes each event, counting those left out and those lacking something. */
static int
all_events(
	struct ca_all *all,
	const char *folder,
	const char *name)
{
	const struct ca_event *event;
	unsigned lacks;
	size_t at;
	int unreadable;
	int stopped;
	int error;

	for (at = 0; at < all->calendar->count; at++) {
		stopped = all_stopped(all);
		if (stopped)
			return ECANCELED;
		event = &all->calendar->events[at];
		error = all_event(event, folder, name, &lacks, &unreadable);
		if (error != 0)
			return error;

		(void)pthread_mutex_lock(&all->lock);
		all->state.done++;
		if (unreadable)
			all->state.left_out++;
		else if (lacks != 0U)
			all->state.lacking++;
		(void)pthread_mutex_unlock(&all->lock);
		all_tell(all);
	}

	/* Succeeded: every event was looked at. */
	return 0;
}

/*
 * Writes one event's copy into the folder.  An event that cannot be made
 * into a copy sets unreadable; a failure of memory or of the disk is
 * returned and ends the whole.
 */
static int
all_event(
	const struct ca_event *event,
	const char *folder,
	const char *name,
	unsigned *lacks,
	int *unreadable)
{
	struct ce_group *copy;
	struct ce_ics *ics;
	char uuid[CF_UUID_ROOM];
	int error;

	*lacks = 0U;
	*unreadable = 0;
	error = cf_uuid(uuid);
	if (error != 0)
		return error;
	copy = NULL;
	ics = NULL;
	error = cf_copy_text(event->group, NULL, uuid, &ics, &copy, lacks);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		*unreadable = 1;
		return 0;
	}
	error = cf_copy_keep(folder, uuid, name, ics);
	ce_group_free(copy);
	ce_ics_free(ics);
	if (error != 0)
		return error;

	/* Succeeded: the event's file is there. */
	return 0;
}

/* Renames the folder to the calendar's name, or the next one free. */
static int
all_publish(
	struct ca_all *all,
	const char *folder,
	char name[CE_COPY_NAME_MAX + 1U])
{
	char path[ALL_PATH_MAX];
	unsigned number;
	int written;
	int stopped;
	int taken;
	int error;

	stopped = all_stopped(all);
	if (stopped)
		return ECANCELED;
	for (number = 1U; number <= ALL_NUMBERS; number++) {
		all_name(all->wanted, number, name);
		taken = all_taken(all->root, name);
		if (taken)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", all->root, name);
		if (written < 0 || (size_t)written >= sizeof(path))
			return ENAMETOOLONG;
		error = all_rename(folder, path);
		if (error == EEXIST || error == ENOTEMPTY)
			continue;
		return error;
	}

	/* Every number is taken. */
	return EEXIST;
}

/* Gives the calendar's name, with a number from the second on, cut so that the number fits. */
static void
all_name(
	const char *wanted,
	unsigned number,
	char name[CE_COPY_NAME_MAX + 1U])
{
	char suffix[16];
	size_t length;
	size_t room;

	suffix[0] = '\0';
	if (number > 1U)
		(void)snprintf(suffix, sizeof(suffix), " %u", number);
	length = strlen(wanted);
	room = CE_COPY_NAME_MAX - strlen(suffix);
	if (length > room) {
		length = room;
		while (length > 0U && ((unsigned char)wanted[length] & 0xC0U) == 0x80U)
			length--;
	}
	(void)snprintf(name, CE_COPY_NAME_MAX + 1U, "%.*s%s", (int)length, wanted, suffix);
}

/* Tells whether the root holds a name, in any case of its letters; a root that cannot be read holds it. */
static int
all_taken(
	const char *root,
	const char *name)
{
	struct dirent *entry;
	DIR *directory;
	int different;
	int taken;

	directory = opendir(root);
	if (directory == NULL)
		return 1;
	taken = 0;
	while (!taken) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		different = strcasecmp(entry->d_name, name);
		if (different == 0)
			taken = 1;
	}
	(void)closedir(directory);

	return taken;
}

/* Renames a folder, never over another one. */
static int
all_rename(
	const char *from,
	const char *to)
{
	struct stat status;
	int result;

#ifdef RENAME_NOREPLACE
	result = renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE);
	if (result == 0)
		return 0;
	if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP)
		return errno;
#endif

	/* Without it: looked at first. */
	result = lstat(to, &status);
	if (result == 0)
		return EEXIST;
	if (errno != ENOENT)
		return errno;
	result = rename(from, to);
	if (result != 0)
		return errno;

	/* Succeeded: the folder has its name. */
	return 0;
}

/* Flushes a folder's entries to the disk. */
static int
all_flush(
	const char *path)
{
	int status;
	int error;
	int fd;

	fd = open(path, O_RDONLY | O_DIRECTORY);
	if (fd < 0)
		return errno;
	error = 0;
	status = fsync(fd);
	if (status != 0)
		error = errno;
	(void)close(fd);

	return error;
}

/* Removes a copy's folder: the files a copy writes, then the folder when nothing else is in it. */
static void
all_discard(
	const char *folder)
{
	struct dirent *entry;
	char path[ALL_PATH_MAX];
	DIR *directory;
	int written;
	int ours;

	directory = opendir(folder);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		ours = all_written(entry->d_name);
		if (!ours)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		(void)unlink(path);
	}
	(void)closedir(directory);
	(void)rmdir(folder);
}

/* Tells whether a file's name is one a copy writes: <uuid>.ics, or its draft .<uuid>.ics.new (with a number). */
static int
all_written(
	const char *name)
{
	const char *tail;
	size_t digits;
	size_t length;
	int different;
	int uuid;
	int hidden;

	hidden = name[0] == '.';
	if (hidden)
		name++;
	uuid = all_uuid_form(name);
	if (!uuid)
		return 0;
	tail = name + CF_UUID_ROOM - 1U;
	if (!hidden) {
		different = strcmp(tail, ".ics");
		return different == 0;
	}
	different = strncmp(tail, ".ics.new", 8U);
	if (different != 0)
		return 0;
	tail += 8;
	if (tail[0] == '\0')
		return 1;

	/* A draft's number. */
	if (tail[0] != '.' || tail[1] == '\0')
		return 0;
	digits = strspn(tail + 1, "0123456789");
	length = strlen(tail + 1);

	return digits == length;
}

/* Tells whether a text starts with a uuid as cf_uuid writes one. */
static int
all_uuid_form(
	const char *text)
{
	const char *digit;
	size_t at;

	for (at = 0; at < CF_UUID_ROOM - 1U; at++) {
		if (at == 8U || at == 13U || at == 18U || at == 23U) {
			if (text[at] != '-')
				return 0;
			continue;
		}
		if (text[at] == '\0')
			return 0;
		digit = strchr("0123456789abcdef", text[at]);
		if (digit == NULL)
			return 0;
	}

	return 1;
}

/* Tells whether the copy was asked to stop. */
static int
all_stopped(
	struct ca_all *all)
{
	int stopped;

	(void)pthread_mutex_lock(&all->lock);
	stopped = all->stop;
	(void)pthread_mutex_unlock(&all->lock);

	return stopped;
}

/* Tells how far the copy is, at most once in a while. */
static void
all_tell(
	struct ca_all *all)
{
	uint64_t now;

	now = all_now_ms();
	if (now - all->told_ms < ALL_TELL_MS)
		return;
	all->told_ms = now;
	all->notify(all->context);
}

/* The monotonic clock in milliseconds. */
static uint64_t
all_now_ms(void)
{
	struct timespec now;

	memset(&now, 0, sizeof(now));
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}
