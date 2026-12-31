/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests Files' readings done away from the window's thread
 * (userland/desktop/files/read.c, with dir.c, work.c and mounts.c): a
 * folder read by a job is what fm_dir_read reads, the window's thread asks
 * no file system, the names are there to take before the items are asked, a
 * dropped reading stops at its next item, and a check looks only at what it
 * was asked to.
 *
 * stat, lstat, opendir and readdir are wrapped: they are counted, the
 * window's thread apart, a pool's lstat stops at a gate when a case says so,
 * and readdir can be made to know no kind or to fail.  The argument is an empty folder
 * to work in.
 */

#include "files.h"
#include "ops.h"
#include "mounts.h"
#include "work.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

/* How long a wait that must succeed may take. */
#define LONG_MS		10000U

/* How often each way reads the folder of the timing, and how much slower the job may be (it also copies the names for the window). */
#define TIMED_READS	31
#define TIMED_ITEMS	1000
#define TIMED_MARGIN	5.0

/* The gate: the lock and condition the wrapped lstat waits on, and what was asked; the lock protects them all. */
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_changed = PTHREAD_COND_INITIALIZER;
static int gate_closed;
static int gate_held;

/* The window's thread, and how often it and everyone asked the file system. */
static pthread_t window_thread;
static int window_asks;
static int total_lstats;

/* When set, readdir knows no kind. */
static int no_kinds;

/* When set, readdir fails, as for a server that stopped answering. */
static int readdir_fails;

/* The process's threads before any pool. */
static int base_threads;

/* How many checks failed. */
static int failures;

int __real_stat(const char *path, struct stat *status);
int __wrap_stat(const char *path, struct stat *status);
int __real_lstat(const char *path, struct stat *status);
int __wrap_lstat(const char *path, struct stat *status);
DIR *__real_opendir(const char *path);
DIR *__wrap_opendir(const char *path);
struct dirent *__real_readdir(DIR *folder);
struct dirent *__wrap_readdir(DIR *folder);

static void check(int holds, const char *what);
static void count_reset(void);
static int count_window(void);
static int count_lstats(void);
static void gate_shut(int shut);
static int gate_waits_for_a_thread(void);
static int threads_now(void);
static int threads_settle(int expected);
static void write_file(const char *path, const char *text);
static const struct fm_entry *entry_of(const struct fm_listing *listing, const char *name);
static void read_through_pool(struct fm_work_pool *pool, const char *path, int hidden, struct fm_listing *listing);
static void compare_listings(struct fm_listing *direct, struct fm_listing *job, const char *what);
static double milliseconds_since(const struct timespec *start);
static int compare_doubles(const void *first, const void *second);
static void *nothing(void *argument);
static void case_same_as_direct(void);
static void case_unreadable(void);
static void case_no_kinds(void);
static void case_partial(void);
static void case_dropped(void);
static void case_check(void);
static void case_trash(void);
static void case_mounts(void);
static void case_timing(void);

/* The one trash of the trash case. */
int
fm_trash_list(
	char ***trashes,
	size_t *count)
{
	char **list;

	/* One trash named "can" under the folder of the test. */
	list = calloc(1, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	list[0] = strdup("can");
	*trashes = list;
	*count = 1U;

	/* Succeeded: the list is the caller's. */
	return 0;
}

/* Joins a folder and a name. */
int
fm_path_join(
	char *dst,
	size_t size,
	const char *folder,
	const char *name)
{
	int written;

	/* The two with a slash between them. */
	written = snprintf(dst, size, "%s/%s", folder, name);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the path is written. */
	return 0;
}

/* Frees a list of paths. */
void
fm_paths_free(
	char **paths,
	size_t count)
{
	size_t index;

	/* Each path, then the list. */
	for (index = 0; index < count; index++)
		free(paths[index]);
	free(paths);
}

/* Records that the item "photo.png.2" was "/home/pics/photo.png". */
int
fm_trash_info_read(
	const char *trash,
	const char *name,
	char *original,
	size_t size,
	time_t *deleted)
{
	int same;

	/* Only the item of the case has a record. */
	(void)trash;
	same = strcmp(name, "photo.png.2");
	if (same != 0)
		return ENOENT;
	snprintf(original, size, "%s", "/home/pics/photo.png");
	*deleted = 100;

	/* Succeeded: the record was read. */
	return 0;
}

/* Runs the checks in the folder named by the argument. */
int
main(
	int argc,
	char **argv)
{
	pthread_t warm;
	int error;

	/* The folder, and the threads there are before any pool. */
	if (argc != 2 || chdir(argv[1]) != 0)
		return 2;
	window_thread = pthread_self();
	error = pthread_create(&warm, NULL, nothing, NULL);
	if (error != 0)
		return 2;
	(void)pthread_join(warm, NULL);
	base_threads = threads_now();

	/* Each case. */
	case_same_as_direct();
	case_unreadable();
	case_no_kinds();
	case_partial();
	case_dropped();
	case_check();
	case_trash();
	case_mounts();
	case_timing();

	/* The outcome. */
	if (failures != 0) {
		printf("files-read: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("files-read: PASS\n");
	return 0;
}

/* Counts a stat. */
int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	int outcome;

	/* The window's thread is counted apart. */
	pthread_mutex_lock(&gate_lock);

	if (pthread_equal(pthread_self(), window_thread))
		window_asks++;

	pthread_mutex_unlock(&gate_lock);

	/* The real one. */
	outcome = __real_stat(path, status);
	return outcome;
}

/* Counts an lstat, and holds a pool's thread at the gate while it is shut. */
int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	int window;
	int outcome;

	/* Counted, the window's thread apart; another thread waits while the gate is shut. */
	window = pthread_equal(pthread_self(), window_thread);
	pthread_mutex_lock(&gate_lock);

	total_lstats++;
	if (window != 0)
		window_asks++;
	while (window == 0 && gate_closed != 0) {
		gate_held = 1;
		pthread_cond_broadcast(&gate_changed);
		pthread_cond_wait(&gate_changed, &gate_lock);
	}

	pthread_mutex_unlock(&gate_lock);

	/* The real one. */
	outcome = __real_lstat(path, status);
	return outcome;
}

/* Counts an opendir. */
DIR *
__wrap_opendir(
	const char *path)
{
	DIR *folder;

	/* The window's thread is counted apart. */
	pthread_mutex_lock(&gate_lock);

	if (pthread_equal(pthread_self(), window_thread))
		window_asks++;

	pthread_mutex_unlock(&gate_lock);

	/* The real one. */
	folder = __real_opendir(path);
	return folder;
}

/* Reads an entry, without its kind when a case says so. */
struct dirent *
__wrap_readdir(
	DIR *folder)
{
	struct dirent *item;

	/* A server that stopped answering. */
	if (readdir_fails != 0) {
		errno = EIO;
		return NULL;
	}

	/* The real entry. */
	item = __real_readdir(folder);
	if (item != NULL && no_kinds != 0)
		item->d_type = DT_UNKNOWN;

	/* The entry, or NULL at the end. */
	return item;
}

/* Counts and names a check that does not hold. */
static void
check(
	int holds,
	const char *what)
{
	/* One that holds says nothing. */
	if (holds)
		return;

	/* The check that failed. */
	printf("not so: %s\n", what);
	failures++;
}

/* Starts the counts of the file system again. */
static void
count_reset(void)
{
	/* Both counts. */
	pthread_mutex_lock(&gate_lock);

	window_asks = 0;
	total_lstats = 0;

	pthread_mutex_unlock(&gate_lock);
}

/* How often the window's thread asked the file system. */
static int
count_window(void)
{
	int count;

	/* A copy taken under the lock. */
	pthread_mutex_lock(&gate_lock);

	count = window_asks;

	pthread_mutex_unlock(&gate_lock);

	/* Reports it. */
	return count;
}

/* How many lstats there were. */
static int
count_lstats(void)
{
	int count;

	/* A copy taken under the lock. */
	pthread_mutex_lock(&gate_lock);

	count = total_lstats;

	pthread_mutex_unlock(&gate_lock);

	/* Reports it. */
	return count;
}

/* Shuts or opens the gate of the pool's lstat. */
static void
gate_shut(
	int shut)
{
	/* The new state, told to whoever waits. */
	pthread_mutex_lock(&gate_lock);

	gate_closed = shut;
	gate_held = 0;
	pthread_cond_broadcast(&gate_changed);

	pthread_mutex_unlock(&gate_lock);
}

/* Waits until a pool's thread is held at the gate; reports whether it came in time. */
static int
gate_waits_for_a_thread(void)
{
	struct timespec until;
	int held;
	int error;

	/* The time to give up at. */
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += (time_t)(LONG_MS / 1000U);

	/* Waits for the gate to hold someone. */
	pthread_mutex_lock(&gate_lock);

	error = 0;
	while (gate_held == 0 && error != ETIMEDOUT)
		error = pthread_cond_timedwait(&gate_changed, &gate_lock, &until);
	held = gate_held;

	pthread_mutex_unlock(&gate_lock);

	/* Reports whether it came. */
	return held;
}

/* Counts the process's threads. */
static int
threads_now(void)
{
	struct dirent *item;
	DIR *tasks;
	int count;

	/* One entry for each thread. */
	tasks = __real_opendir("/proc/self/task");
	if (tasks == NULL)
		return -1;
	count = 0;
	for (;;) {
		item = __real_readdir(tasks);
		if (item == NULL)
			break;
		if (item->d_name[0] != '.')
			count++;
	}
	closedir(tasks);

	/* Reports the count. */
	return count;
}

/* Waits for the thread count to come to a value, at most LONG_MS; reports whether it did. */
static int
threads_settle(
	int expected)
{
	struct timespec pause;
	unsigned waited;
	int count;

	/* Looks again every 10 ms. */
	pause.tv_sec = 0;
	pause.tv_nsec = 10000000L;
	for (waited = 0U; waited < LONG_MS; waited += 10U) {
		count = threads_now();
		if (count == expected)
			return 1;
		(void)nanosleep(&pause, NULL);
	}

	/* It did not. */
	return 0;
}

/* Writes a file anew. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	/* The whole text. */
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Finds an item by its name; NULL when it is not listed. */
static const struct fm_entry *
entry_of(
	const struct fm_listing *listing,
	const char *name)
{
	size_t index;
	int same;

	/* Each item. */
	for (index = 0; index < listing->count; index++) {
		same = strcmp(listing->entries[index].name, name);
		if (same == 0)
			return &listing->entries[index];
	}

	/* Not listed. */
	return NULL;
}

/* Reads a folder by a job and takes what it read. */
static void
read_through_pool(
	struct fm_work_pool *pool,
	const char *path,
	int hidden,
	struct fm_listing *listing)
{
	struct fm_work *work;
	int done;

	/* The job, waited for, its listing moved out. */
	work = fm_read_start(pool, path, hidden);
	check(work != NULL, "a reading starts");
	done = fm_work_wait(work, LONG_MS);
	check(done == 1, "a reading ends");
	memset(listing, 0, sizeof(*listing));
	fm_read_take(work, listing);
	fm_work_drop(work);
}

/* Checks that two listings of one folder say the same, each sorted by name. */
static void
compare_listings(
	struct fm_listing *direct,
	struct fm_listing *job,
	const char *what)
{
	const struct fm_entry *a;
	const struct fm_entry *b;
	size_t index;
	int same;

	/* The same folder, the same outcome. */
	check(direct->count == job->count, what);
	check(direct->error == job->error, what);
	check(direct->modified == job->modified, what);
	if (direct->count != job->count)
		return;

	/* Item by item. */
	fm_dir_sort(direct, FM_SORT_NAME, 0);
	fm_dir_sort(job, FM_SORT_NAME, 0);
	for (index = 0; index < direct->count; index++) {
		a = &direct->entries[index];
		b = &job->entries[index];
		same = strcmp(a->name, b->name);
		check(same == 0, what);
		same = strcmp(a->path, b->path);
		check(same == 0, what);
		check(a->size == b->size && a->blocks == b->blocks, what);
		check(a->mode == b->mode && a->uid == b->uid && a->gid == b->gid, what);
		check(a->modified == b->modified && a->changed == b->changed, what);
		check(a->folder == b->folder && a->link == b->link, what);
		check(a->mime == b->mime && a->child_count == b->child_count, what);
		check(a->detail == NULL && b->detail == NULL, what);
	}
}

/* The time since a start, in milliseconds. */
static double
milliseconds_since(
	const struct timespec *start)
{
	struct timespec now;

	/* The difference of the two times. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)(now.tv_sec - start->tv_sec) * 1000.0 + (double)(now.tv_nsec - start->tv_nsec) / 1000000.0;
}

/* Orders two times. */
static int
compare_doubles(
	const void *first,
	const void *second)
{
	double a;
	double b;

	/* The smaller first. */
	a = *(const double *)first;
	b = *(const double *)second;
	if (a < b)
		return -1;
	if (a > b)
		return 1;

	/* The same. */
	return 0;
}

/* A thread that does nothing. */
static void *
nothing(
	void *argument)
{
	(void)argument;

	/* Nothing to give back. */
	return NULL;
}

/* A reading by a job says what fm_dir_read says, without the window's thread asking. */
static void
case_same_as_direct(void)
{
	struct fm_listing direct;
	struct fm_listing job;
	struct fm_work_pool *pool;
	int hidden;

	/* A folder of files, folders, links of every kind and a hidden file. */
	(void)mkdir("all", 0755);
	write_file("all/a.txt", "one");
	write_file("all/b.png", "picture");
	write_file("all/.hidden", "secret");
	(void)mkdir("all/inner", 0755);
	(void)symlink("a.txt", "all/to-file");
	(void)symlink("inner", "all/to-folder");
	(void)symlink("nowhere", "all/to-nothing");

	/* Both ways, with and without the hidden files. */
	pool = fm_work_open();
	for (hidden = 0; hidden < 2; hidden++) {
		memset(&direct, 0, sizeof(direct));
		(void)fm_dir_read(&direct, "all", hidden);
		count_reset();
		read_through_pool(pool, "all", hidden, &job);
		check(count_window() == 0, "the window's thread asks no file system for a reading");
		compare_listings(&direct, &job, "a job reads what fm_dir_read reads");
		check(job.count == (size_t)(6 + hidden), "the items are counted");
		fm_dir_free(&direct);
		fm_dir_free(&job);
	}
	fm_work_close(pool);
	check(threads_settle(base_threads) == 1, "the pool's threads end");
}

/* An empty folder, a missing one and one that may not be read. */
static void
case_unreadable(void)
{
	struct fm_listing job;
	struct fm_work_pool *pool;

	/* An empty folder. */
	(void)mkdir("empty", 0755);
	pool = fm_work_open();
	read_through_pool(pool, "empty", 0, &job);
	check(job.count == 0U && job.error == 0, "an empty folder has nothing and no error");
	fm_dir_free(&job);

	/* A missing one. */
	read_through_pool(pool, "missing", 0, &job);
	check(job.count == 0U && job.error == ENOENT, "a missing folder says ENOENT");
	fm_dir_free(&job);

	/* One that stops answering part way says so, not that it is empty. */
	readdir_fails = 1;
	read_through_pool(pool, "all", 0, &job);
	readdir_fails = 0;
	check(job.error == EIO, "a folder that stops answering says EIO");
	fm_dir_free(&job);

	/* One that may not be read (root may read everything). */
	(void)mkdir("closed", 0755);
	(void)chmod("closed", 0);
	if (geteuid() != 0) {
		read_through_pool(pool, "closed", 0, &job);
		check(job.count == 0U && job.error == EACCES, "a closed folder says EACCES");
		fm_dir_free(&job);
	}
	(void)chmod("closed", 0755);
	fm_work_close(pool);
	check(threads_settle(base_threads) == 1, "the pool's threads end");
}

/* Without a kind from readdir an item is a file until its status is asked. */
static void
case_no_kinds(void)
{
	struct fm_listing listing;
	const struct fm_entry *entry;
	int error;

	/* Names alone, the kinds unknown. */
	memset(&listing, 0, sizeof(listing));
	no_kinds = 1;
	error = fm_dir_read_names(&listing, "all", 0);
	no_kinds = 0;
	check(error == 0 && listing.count == 6U, "the names are read");
	entry = entry_of(&listing, "inner");
	check(entry != NULL && entry->folder == 0 && entry->link == 0, "an unknown kind is a file for now");
	entry = entry_of(&listing, "to-file");
	check(entry != NULL && entry->link == 0, "an unknown link is a file for now");
	fm_dir_free(&listing);

	/* With the kinds, a folder and a link are known without a status. */
	memset(&listing, 0, sizeof(listing));
	count_reset();
	error = fm_dir_read_names(&listing, "all", 0);
	check(error == 0 && count_lstats() == 0, "names ask no status");
	entry = entry_of(&listing, "inner");
	check(entry != NULL && entry->folder == 1, "a folder is known by its name's kind");
	entry = entry_of(&listing, "to-file");
	check(entry != NULL && entry->link == 1 && entry->folder == 0, "a link is known by its name's kind");
	fm_dir_free(&listing);
}

/* The names are taken once while the items are asked, and their figures after; a place is kept for each. */
static void
case_partial(void)
{
	struct fm_work_pool *pool;
	struct fm_work *work;
	struct fm_listing names;
	struct fm_listing whole;
	struct fm_entry missing;
	char path[64];
	size_t index;
	size_t known;
	size_t changed;
	int taken;
	int right;
	int done;

	/* Five files of different sizes. */
	(void)mkdir("part", 0755);
	for (index = 0U; index < 5U; index++) {
		snprintf(path, sizeof(path), "part/p%u", (unsigned)index);
		write_file(path, "xxxxx" + 4U - index);
	}

	/* The reading stands at its first item: the names are there, without figures. */
	pool = fm_work_open();
	gate_shut(1);
	work = fm_read_start(pool, "part", 0);
	check(gate_waits_for_a_thread() == 1, "the reading asks its first item");
	memset(&names, 0, sizeof(names));
	count_reset();
	taken = fm_read_names(work, &names);
	check(taken == 1 && names.count == 5U && names.error == 0, "the names are taken while the items are asked");
	check(fm_read_figures(work, &names) == 0U, "no figures came yet");
	check(count_window() == 0, "the window's thread asks no file system for the names");
	known = 0U;
	for (index = 0U; index < names.count; index++)
		known += (size_t)names.entries[index].known;
	check(known == 0U, "the names come without figures");

	/* They are taken once. */
	memset(&whole, 0, sizeof(whole));
	taken = fm_read_names(work, &whole);
	check(taken == 0 && whole.count == 0U, "the names are taken once");

	/* The items answer: each name gets the figures of its own place. */
	gate_shut(0);
	done = fm_work_wait(work, LONG_MS);
	check(done == 1, "the reading ends");
	fm_dir_sort(&names, FM_SORT_NAME, 1);
	changed = fm_read_figures(work, &names);
	right = 0;
	for (index = 0U; index < names.count; index++) {
		if (names.entries[index].known != 0 &&
		    names.entries[index].size == (uint64_t)(names.entries[index].name[1] - '0') + 1U)
			right++;
	}
	check(changed == 5U && right == 5, "each figure goes to its own item");
	check(fm_read_figures(work, &names) == 0U, "a figure comes once");
	fm_read_take(work, &whole);
	check(whole.count == 5U && whole.entries[0].known != 0, "the whole listing is still taken");
	fm_work_drop(work);
	fm_dir_free(&names);
	fm_dir_free(&whole);

	/* An empty folder and a missing one have no names to take ahead. */
	work = fm_read_start(pool, "empty", 0);
	(void)fm_work_wait(work, LONG_MS);
	memset(&names, 0, sizeof(names));
	check(fm_read_names(work, &names) == 0, "an empty folder shows nothing ahead");
	fm_work_drop(work);
	work = fm_read_start(pool, "missing", 0);
	(void)fm_work_wait(work, LONG_MS);
	check(fm_read_names(work, &names) == 0, "a folder that cannot be read shows nothing ahead");
	fm_work_drop(work);
	fm_work_close(pool);
	check(threads_settle(base_threads) == 1, "the pool's threads end");

	/* An item that cannot be asked has been asked all the same. */
	memset(&missing, 0, sizeof(missing));
	missing.name = "gone";
	missing.path = "part/gone";
	check(fm_dir_status(&missing) != 0 && missing.known == 1, "a failed status is an answer");
}

/* A reading dropped while it asks goes no further than the item it is at. */
static void
case_dropped(void)
{
	struct fm_work_pool *pool;
	struct fm_work *work;
	char path[64];
	int index;

	/* Twenty files. */
	(void)mkdir("twenty", 0755);
	for (index = 0; index < 20; index++) {
		snprintf(path, sizeof(path), "twenty/f%02d", index);
		write_file(path, "x");
	}

	/* The reading stops in its first lstat, where it is dropped. */
	pool = fm_work_open();
	count_reset();
	gate_shut(1);
	work = fm_read_start(pool, "twenty", 0);
	check(gate_waits_for_a_thread() == 1, "the reading asks its first item");
	fm_work_drop(work);
	gate_shut(0);
	fm_work_close(pool);
	check(threads_settle(base_threads) == 1, "the dropped reading ends");
	check(count_lstats() == 1, "it asks no further item");
}

/* A check: a folder that moved, one that did not, its range, a failed folder and a changed listing. */
static void
case_check(void)
{
	struct fm_listing listing;
	struct fm_listing other;
	struct fm_work_pool *pool;
	struct fm_work *work;
	const struct fm_entry *entry;
	struct utimbuf times;
	size_t changed;
	int again;
	int done;
	int error;

	/* A folder of three files, read and sorted. */
	(void)mkdir("watch", 0755);
	write_file("watch/a", "1");
	write_file("watch/b", "2");
	write_file("watch/c", "3");
	pool = fm_work_open();
	read_through_pool(pool, "watch", 0, &listing);
	fm_dir_sort(&listing, FM_SORT_NAME, 0);

	/* Nothing changed. */
	count_reset();
	work = fm_check_start(pool, "watch", &listing, 0U, 128U);
	done = fm_work_wait(work, LONG_MS);
	again = fm_check_take(work, &listing, &changed);
	fm_work_drop(work);
	check(done == 1 && again == 0 && changed == 0U, "nothing changed");
	check(count_window() == 0, "the window's thread asks no file system for a check");

	/* A file grew: only it is new, and the listing keeps its place. */
	write_file("watch/b", "22222");
	work = fm_check_start(pool, "watch", &listing, 0U, 128U);
	(void)fm_work_wait(work, LONG_MS);
	again = fm_check_take(work, &listing, &changed);
	fm_work_drop(work);
	entry = &listing.entries[1];
	check(again == 0 && changed == 1U && entry->size == 5U, "a grown file is told");

	/* Only the range asked for is looked at: the second and the third. */
	write_file("watch/a", "111");
	count_reset();
	work = fm_check_start(pool, "watch", &listing, 1U, 2U);
	(void)fm_work_wait(work, LONG_MS);
	again = fm_check_take(work, &listing, &changed);
	fm_work_drop(work);
	check(again == 0 && changed == 0U && listing.entries[0].size == 1U, "an item outside the range is not looked at");
	check(count_lstats() == 2, "only the items of the range are asked");

	/* A range past the end asks nothing. */
	count_reset();
	work = fm_check_start(pool, "watch", &listing, 9U, 128U);
	(void)fm_work_wait(work, LONG_MS);
	again = fm_check_take(work, &listing, &changed);
	fm_work_drop(work);
	check(again == 0 && changed == 0U && count_lstats() == 0, "past the end there is nothing");

	/* The listing was sorted the other way meanwhile: the same place is another file, left alone. */
	write_file("watch/c", "33333333");
	work = fm_check_start(pool, "watch", &listing, 2U, 1U);
	(void)fm_work_wait(work, LONG_MS);
	fm_dir_sort(&listing, FM_SORT_NAME, 1);
	again = fm_check_take(work, &listing, &changed);
	fm_work_drop(work);
	entry = entry_of(&listing, "a");
	check(again == 0 && changed == 0U && entry->size == 1U, "another item in the place is not touched");
	fm_dir_sort(&listing, FM_SORT_NAME, 0);

	/* The listing was replaced by a shorter one meanwhile. */
	work = fm_check_start(pool, "watch", &listing, 2U, 1U);
	(void)fm_work_wait(work, LONG_MS);
	memset(&other, 0, sizeof(other));
	again = fm_check_take(work, &other, &changed);
	fm_work_drop(work);
	check(again == 0 && changed == 0U, "a shorter listing is not touched");

	/* The folder's own time differs: read again, no item looked at. */
	times.actime = listing.modified - 10;
	times.modtime = listing.modified - 10;
	error = utime("watch", &times);
	check(error == 0, "the folder's time is set");
	count_reset();
	work = fm_check_start(pool, "watch", &listing, 0U, 128U);
	(void)fm_work_wait(work, LONG_MS);
	again = fm_check_take(work, &listing, &changed);
	fm_work_drop(work);
	check(again == 1 && changed == 0U && count_lstats() == 0, "a moved folder is to be read again");

	/* The folder cannot be asked: nothing changes. */
	work = fm_check_start(pool, "gone", &listing, 0U, 128U);
	(void)fm_work_wait(work, LONG_MS);
	again = fm_check_take(work, &listing, &changed);
	fm_work_drop(work);
	check(again == 0 && changed == 0U && listing.count == 3U, "a folder that fails changes nothing");
	fm_dir_free(&listing);
	fm_work_close(pool);
	check(threads_settle(base_threads) == 1, "the pool's threads end");
}

/* The trash still names an item after what it was, with that name's kind. */
static void
case_trash(void)
{
	struct fm_listing listing;
	const struct fm_entry *entry;
	int error;

	/* One trash with one item kept as "photo.png.2". */
	(void)mkdir("can", 0755);
	(void)mkdir("can/files", 0755);
	write_file("can/files/photo.png.2", "picture");
	memset(&listing, 0, sizeof(listing));
	error = fm_dir_read_trash(&listing);
	entry = entry_of(&listing, "photo.png");
	check(error == 0 && entry != NULL, "the trashed item shows under its name");
	if (entry != NULL) {
		check(entry->mime == fm_mime_guess("photo.png", entry->mode), "with that name's kind");
		check(entry->size == 7U && entry->extra_time == 100, "with its status and its record");
	}
	fm_dir_free(&listing);
}

/* The mount of a path, asked without the file system. */
static void
case_mounts(void)
{
	static const char *const cloud[] = { "/home/me/cloud" };
	struct kl_machine_mount mounts[3];
	char mount[64];
	char small[4];
	int same;

	/* The root, a mount, and one inside it. */
	memset(mounts, 0, sizeof(mounts));
	snprintf(mounts[0].path, sizeof(mounts[0].path), "%s", "/");
	snprintf(mounts[1].path, sizeof(mounts[1].path), "%s", "/net/a");
	snprintf(mounts[2].path, sizeof(mounts[2].path), "%s", "/net/a/deeper");
	fm_mounts_set(mounts, 3U);
	fm_mounts_set_cloud(cloud, 1U);
	count_reset();

	/* The longest one that holds the path, by whole names. */
	fm_mounts_of("/net/a/x", mount, sizeof(mount));
	same = strcmp(mount, "/net/a");
	check(same == 0, "a path below a mount");
	fm_mounts_of("/net/a", mount, sizeof(mount));
	same = strcmp(mount, "/net/a");
	check(same == 0, "a mount itself");
	fm_mounts_of("/net/a/deeper/x", mount, sizeof(mount));
	same = strcmp(mount, "/net/a/deeper");
	check(same == 0, "the deepest mount");
	fm_mounts_of("/net/ab", mount, sizeof(mount));
	check(mount[0] == '\0', "a name that only starts the same is not below");
	fm_mounts_of("/usr/bin", mount, sizeof(mount));
	check(mount[0] == '\0', "the root is not a mount here");
	fm_mounts_of("/home/me/cloud/f", mount, sizeof(mount));
	same = strcmp(mount, "/home/me/cloud");
	check(same == 0, "a cloud drive is a mount");
	fm_mounts_of("/net/a/x", small, sizeof(small));
	check(small[0] == '\0', "a mount too long for the room is nothing");
	check(count_window() == 0 && count_lstats() == 0, "no file system is asked");
	fm_mounts_set(NULL, 0U);
	fm_mounts_set_cloud(NULL, 0U);
}

/* A reading by a job takes little longer than reading in place. */
static void
case_timing(void)
{
	double direct_times[TIMED_READS];
	double job_times[TIMED_READS];
	struct timespec start;
	struct fm_listing listing;
	struct fm_work_pool *pool;
	char path[64];
	int index;

	/* A thousand files. */
	(void)mkdir("thousand", 0755);
	for (index = 0; index < TIMED_ITEMS; index++) {
		snprintf(path, sizeof(path), "thousand/f%04d", index);
		write_file(path, "x");
	}

	/* Each way, turn by turn. */
	pool = fm_work_open();
	for (index = 0; index < TIMED_READS; index++) {
		memset(&listing, 0, sizeof(listing));
		clock_gettime(CLOCK_MONOTONIC, &start);
		(void)fm_dir_read(&listing, "thousand", 0);
		direct_times[index] = milliseconds_since(&start);
		fm_dir_free(&listing);
		clock_gettime(CLOCK_MONOTONIC, &start);
		read_through_pool(pool, "thousand", 0, &listing);
		job_times[index] = milliseconds_since(&start);
		fm_dir_free(&listing);
	}
	fm_work_close(pool);
	check(threads_settle(base_threads) == 1, "the pool's threads end");

	/* The medians. */
	qsort(direct_times, TIMED_READS, sizeof(direct_times[0]), compare_doubles);
	qsort(job_times, TIMED_READS, sizeof(job_times[0]), compare_doubles);
	printf("1000 items: in place %.2f ms, by a job %.2f ms (medians of %d)\n", direct_times[TIMED_READS / 2], job_times[TIMED_READS / 2], TIMED_READS);
	check(job_times[TIMED_READS / 2] <= direct_times[TIMED_READS / 2] + TIMED_MARGIN, "a job is at most a little slower");
}
