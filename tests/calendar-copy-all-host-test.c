/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the copy of a whole calendar (userland/desktop/calendar/copy-all.c):
 * what is written and counted of a series, an all-day event, a meeting, a
 * zone nobody knows and an event that cannot be copied, the name with a
 * number, a program killed at each step, a stop, writes that fail, the
 * clearing of what older copies left, and five thousand events.
 *
 *     calendar-copy-all-host-test FOLDER
 *
 * Prints "PASS name" or "FAIL name" for each check and ends with
 * "calendar-copy-all: PASS" or "calendar-copy-all: FAIL (N)".
 */

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/copy-all.h"
#include "userland/desktop/calendar/core/copy.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/ical.h"
#include "userland/desktop/calendar/core/zone.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

/* Where a child ends itself. */
#define TEST_KILL_NONE		0
#define TEST_KILL_MADE		1	/* after the hidden folder is made */
#define TEST_KILL_WRITTEN	2	/* after the first file */
#define TEST_KILL_BEFORE	3	/* before the rename */
#define TEST_KILL_AFTER		4	/* after the rename */

/* A uuid-shaped name for folders made by hand. */
#define TEST_UUID		"00000000-0000-4000-8000-00000000000"

int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode);
int __real_renameat2(int from_folder, const char *from, int to_folder, const char *to, unsigned flags);
int __wrap_renameat2(int from_folder, const char *from, int to_folder, const char *to, unsigned flags);
int __real_ce_copy_write(const char *folder, const char *file, const char *text, size_t length);
int __wrap_ce_copy_write(const char *folder, const char *file, const char *text, size_t length);

/* The folder of the test, the checks that failed, and what the wrappers do. */
static const char *test_folder;
static int test_failures;
static unsigned test_roots;
static int test_kill;
static int test_fail_at;
static int test_fail_error;
static int test_stop_at;
static unsigned test_writes;
static struct ca_all *test_all;

int main(int argc, char **argv);
static void test_expect(const char *name, int good);
static void test_root(char *root, size_t size, const char *label);
static void test_group(struct ca_event *event, const char *body);
static void test_calendar(struct ca_calendar *calendar, struct ca_event *events);
static void test_notify(void *context);
static int test_run(const char *root, const struct ca_calendar *calendar, struct ca_all_state *state);
static unsigned test_files(const char *root, const char *folder, const char *ending);
static unsigned test_hidden(const char *root);
static int test_is(const char *root, const char *name);
static int test_holds(const char *root, const char *folder, const char *text);
static void test_case_copy(const struct ca_calendar *calendar);
static void test_case_kill(const struct ca_calendar *calendar);
static void test_case_fail(const struct ca_calendar *calendar);
static void test_case_sweep(void);
static void test_case_many(void);
static void test_touch(const char *path, const char *name);

/* Runs the cases. */
int
main(
	int argc,
	char **argv)
{
	static struct ca_event events[5];
	struct ca_calendar calendar;

	if (argc != 2) {
		fprintf(stderr, "usage: calendar-copy-all-host-test FOLDER\n");
		return 2;
	}
	(void)setenv("TZ", "Asia/Tokyo", 1);
	(void)ce_zone_system_again();
	test_folder = argv[1];
	test_calendar(&calendar, events);

	test_case_copy(&calendar);
	test_case_kill(&calendar);
	test_case_fail(&calendar);
	test_case_sweep();
	test_case_many();

	if (test_failures != 0) {
		printf("calendar-copy-all: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendar-copy-all: PASS\n");
	return 0;
}

/* The feed's log, not printed. */
void
cal_log(
	const char *format,
	...)
{
	(void)format;
}

/* Ends the program after the hidden folder is made, when asked to. */
int
__wrap_mkdir(
	const char *path,
	mode_t mode)
{
	const char *hidden;
	int status;

	status = __real_mkdir(path, mode);
	hidden = strstr(path, "/.copy-");
	if (hidden != NULL && test_kill == TEST_KILL_MADE)
		(void)raise(SIGKILL);

	return status;
}

/* Ends the program around the rename, when asked to. */
int
__wrap_renameat2(
	int from_folder,
	const char *from,
	int to_folder,
	const char *to,
	unsigned flags)
{
	int status;

	if (test_kill == TEST_KILL_BEFORE)
		(void)raise(SIGKILL);
	status = __real_renameat2(from_folder, from, to_folder, to, flags);
	if (test_kill == TEST_KILL_AFTER)
		(void)raise(SIGKILL);

	return status;
}

/* Writes a copy's file, or fails, stops or ends the program as asked. */
int
__wrap_ce_copy_write(
	const char *folder,
	const char *file,
	const char *text,
	size_t length)
{
	int error;

	test_writes++;
	if (test_fail_at != 0 && test_writes == (unsigned)test_fail_at)
		return test_fail_error;
	error = __real_ce_copy_write(folder, file, text, length);
	if (test_stop_at != 0 && test_writes == (unsigned)test_stop_at)
		ca_all_stop(test_all);
	if (test_kill == TEST_KILL_WRITTEN)
		(void)raise(SIGKILL);

	return error;
}

/* Says whether a check holds. */
static void
test_expect(
	const char *name,
	int good)
{
	if (good) {
		printf("PASS %s\n", name);
		return;
	}
	printf("FAIL %s\n", name);
	test_failures++;
}

/* A new root under the test's folder, holding a calendar "Work" already. */
static void
test_root(
	char *root,
	size_t size,
	const char *label)
{
	char path[1200];

	test_roots++;
	(void)snprintf(root, size, "%s/%u-%s", test_folder, test_roots, label);
	(void)mkdir(root, 0700);
	(void)snprintf(path, sizeof(path), "%s/Work", root);
	(void)mkdir(path, 0700);
}

/* An event of the account from one component's lines. */
static void
test_group(
	struct ca_event *event,
	const char *body)
{
	struct ce_group **groups;
	struct ce_ics *ics;
	char text[1024];
	size_t count;
	int error;

	memset(event, 0, sizeof(*event));
	(void)snprintf(text, sizeof(text), "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\nBEGIN:VEVENT\r\nUID:one\r\nDTSTAMP:20260101T000000Z\r\n%sEND:VEVENT\r\nEND:VCALENDAR\r\n", body);
	error = ce_ics_read(text, strlen(text), &ics);
	if (error != 0)
		exit(2);
	error = ce_ics_groups(ics, &groups, &count);
	if (error != 0 || count == 0U)
		exit(2);
	error = ce_group_copy(groups[0], &event->group);
	if (error != 0)
		exit(2);
	ce_groups_free(groups, count);
	ce_ics_free(ics);
}

/* The five events: a series, an all-day one, a meeting, a zone nobody knows with its moment and without. */
static void
test_calendar(
	struct ca_calendar *calendar,
	struct ca_event *events)
{
	struct ce_event *master;

	test_group(&events[0], "DTSTART;TZID=Asia/Tokyo:20261001T100000\r\nDTEND;TZID=Asia/Tokyo:20261001T110000\r\nRRULE:FREQ=WEEKLY;BYDAY=TH\r\nSUMMARY:Standup\r\n");
	test_group(&events[1], "DTSTART;VALUE=DATE:20261002\r\nDTEND;VALUE=DATE:20261003\r\nSUMMARY:Holiday\r\n");
	events[1].group->master->more |= CE_MORE_OTHER;
	test_group(&events[2], "DTSTART;TZID=Asia/Tokyo:20261008T100000\r\nDTEND;TZID=Asia/Tokyo:20261008T110000\r\nSUMMARY:Review\r\n");
	events[2].group->master->people_all = 3U;
	test_group(&events[3], "DTSTART;TZID=Nowhere/Town:20261009T090000\r\nDTEND;TZID=Nowhere/Town:20261009T100000\r\nSUMMARY:Visit\r\n");
	master = events[3].group->master;
	master->start.instant = 1791536400;
	master->end.instant = 1791540000;
	test_group(&events[4], "DTSTART;TZID=Nowhere/Town:20261012T090000\r\nDTEND;TZID=Nowhere/Town:20261012T100000\r\nSUMMARY:Lost\r\n");

	memset(calendar, 0, sizeof(*calendar));
	calendar->info.name = "Work";
	calendar->events = events;
	calendar->count = 5U;
}

/* The copy's telling: nothing is waited on. */
static void
test_notify(
	void *context)
{
	(void)context;
}

/* Runs a copy to its end and gives where it got. */
static int
test_run(
	const char *root,
	const struct ca_calendar *calendar,
	struct ca_all_state *state)
{
	struct timespec nap;
	unsigned turns;
	int error;

	test_writes = 0U;
	error = ca_all_start(root, calendar, test_notify, NULL, &test_all);
	if (error != 0)
		return error;
	nap.tv_sec = 0;
	nap.tv_nsec = 5000000L;
	for (turns = 0U; turns < 120000U; turns++) {
		ca_all_get(test_all, state);
		if (state->finished)
			break;
		(void)nanosleep(&nap, NULL);
	}
	ca_all_get(test_all, state);
	ca_all_close(test_all);
	test_all = NULL;

	/* Succeeded: the state at its end is the caller's. */
	return 0;
}

/* The number of files of a folder whose names end as given. */
static unsigned
test_files(
	const char *root,
	const char *folder,
	const char *ending)
{
	struct dirent *entry;
	char path[1400];
	size_t length;
	size_t tail;
	DIR *directory;
	unsigned count;
	int different;

	(void)snprintf(path, sizeof(path), "%s/%s", root, folder);
	directory = opendir(path);
	if (directory == NULL)
		return 0U;
	count = 0U;
	tail = strlen(ending);
	for (entry = readdir(directory); entry != NULL; entry = readdir(directory)) {
		length = strlen(entry->d_name);
		if (length < tail)
			continue;
		different = strcmp(entry->d_name + length - tail, ending);
		if (different == 0)
			count++;
	}
	(void)closedir(directory);

	return count;
}

/* The number of hidden folders of copies under a root. */
static unsigned
test_hidden(
	const char *root)
{
	struct dirent *entry;
	DIR *directory;
	unsigned count;
	int different;

	directory = opendir(root);
	if (directory == NULL)
		return 0U;
	count = 0U;
	for (entry = readdir(directory); entry != NULL; entry = readdir(directory)) {
		different = strncmp(entry->d_name, ".copy-", 6U);
		if (different == 0)
			count++;
	}
	(void)closedir(directory);

	return count;
}

/* Tells whether a root holds a name. */
static int
test_is(
	const char *root,
	const char *name)
{
	char path[1400];
	struct stat status;
	int error;

	(void)snprintf(path, sizeof(path), "%s/%s", root, name);
	error = lstat(path, &status);

	return error == 0;
}

/* Tells whether a file of a folder holds a text. */
static int
test_holds(
	const char *root,
	const char *folder,
	const char *text)
{
	struct dirent *entry;
	static char bytes[8192];
	char path[1700];
	size_t length;
	DIR *directory;
	FILE *file;
	int found;

	(void)snprintf(path, sizeof(path), "%s/%s", root, folder);
	directory = opendir(path);
	if (directory == NULL)
		return 0;
	found = 0;
	for (entry = readdir(directory); entry != NULL && !found; entry = readdir(directory)) {
		if (entry->d_name[0] == '.')
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s/%s", root, folder, entry->d_name);
		file = fopen(path, "rb");
		if (file == NULL)
			continue;
		length = fread(bytes, 1U, sizeof(bytes) - 1U, file);
		bytes[length] = '\0';
		(void)fclose(file);
		if (strstr(bytes, text) != NULL)
			found = 1;
	}
	(void)closedir(directory);

	return found;
}

/* The five events: four files, one left out, two lacking, under "Work 2". */
static void
test_case_copy(
	const struct ca_calendar *calendar)
{
	struct ca_all_state state;
	char root[1024];
	int error;
	int good;

	test_root(root, sizeof(root), "copy");
	error = test_run(root, calendar, &state);
	test_expect("copy-ran", error == 0 && state.finished && state.error == 0);
	test_expect("copy-counts", state.done == 5U && state.count == 5U && state.left_out == 1U && state.lacking == 2U);
	good = strcmp(state.name, "Work 2") == 0 && test_files(root, "Work 2", ".ics") == 4U;
	test_expect("copy-numbered", good);
	test_expect("copy-own-untouched", test_files(root, "Work", ".ics") == 0U);
	test_expect("copy-nothing-hidden", test_hidden(root) == 0U);
	test_expect("copy-category", test_holds(root, "Work 2", "CATEGORIES:Work 2\r\n"));
	test_expect("copy-rule", test_holds(root, "Work 2", "RRULE:FREQ=WEEKLY;BYDAY=TH\r\n"));
	test_expect("copy-moment", test_holds(root, "Work 2", "DTSTART:20261009T090000Z\r\n"));
	test_expect("copy-no-lost", !test_holds(root, "Work 2", "SUMMARY:Lost"));

	/* A second copy takes the next number. */
	error = test_run(root, calendar, &state);
	test_expect("copy-again", error == 0 && state.error == 0 && strcmp(state.name, "Work 3") == 0);
}

/* A program killed at any step leaves either no new calendar or a whole one. */
static void
test_case_kill(
	const struct ca_calendar *calendar)
{
	static const char *const names[4] = { "kill-made", "kill-written", "kill-before-rename", "kill-after-rename" };
	static const int points[4] = { TEST_KILL_MADE, TEST_KILL_WRITTEN, TEST_KILL_BEFORE, TEST_KILL_AFTER };
	struct ca_all_state state;
	char root[1024];
	unsigned files;
	pid_t child;
	pid_t waited;
	int status;
	int at;
	int killed;
	int good;

	for (at = 0; at < 4; at++) {
		test_root(root, sizeof(root), "kill");
		(void)fflush(stdout);
		child = fork();
		if (child < 0)
			exit(2);
		if (child == 0) {
			test_kill = points[at];
			(void)test_run(root, calendar, &state);
			_exit(0);
		}
		waited = waitpid(child, &status, 0);
		killed = waited == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
		files = test_files(root, "Work 2", ".ics");
		good = killed && (!test_is(root, "Work 2") || files == 4U);
		if (points[at] == TEST_KILL_AFTER)
			good = good && files == 4U;
		else
			good = good && !test_is(root, "Work 2");
		test_expect(names[at], good);
	}
}

/* A stop and writes that fail leave nothing behind. */
static void
test_case_fail(
	const struct ca_calendar *calendar)
{
	static const int errors[2] = { ENOSPC, EIO };
	static const char *const names[2] = { "fail-no-room", "fail-read-back" };
	struct ca_all_state state;
	char root[1024];
	int error;
	int at;
	int good;

	test_root(root, sizeof(root), "stop");
	test_stop_at = 2;
	error = test_run(root, calendar, &state);
	test_stop_at = 0;
	good = error == 0 && state.error == ECANCELED && state.done == 2U;
	test_expect("stop", good);
	test_expect("stop-nothing-left", !test_is(root, "Work 2") && test_hidden(root) == 0U);

	for (at = 0; at < 2; at++) {
		test_root(root, sizeof(root), "fail");
		test_fail_at = 3;
		test_fail_error = errors[at];
		error = test_run(root, calendar, &state);
		test_fail_at = 0;
		good = error == 0 && state.error == errors[at] && !test_is(root, "Work 2") && test_hidden(root) == 0U;
		test_expect(names[at], good);
	}
}

/* Writes an empty file of a name in a folder. */
static void
test_touch(
	const char *path,
	const char *name)
{
	char file[1600];
	int fd;

	(void)snprintf(file, sizeof(file), "%s/%s", path, name);
	fd = open(file, O_WRONLY | O_CREAT, 0600);
	if (fd < 0)
		exit(2);
	(void)close(fd);
}

/* Only an old copy's folder of its own files goes; new ones, other names and other files stay. */
static void
test_case_sweep(void)
{
	static const char *const folders[5] = { ".copy-" TEST_UUID "1", ".copy-" TEST_UUID "2", ".copy-" TEST_UUID "3", ".copy-mine", ".other" };
	char root[1024];
	char path[1400];
	struct utimbuf old;
	int64_t now;
	int at;

	test_root(root, sizeof(root), "sweep");
	now = (int64_t)time(NULL);
	old.actime = (time_t)(now - 2 * 24 * 60 * 60);
	old.modtime = old.actime;
	for (at = 0; at < 5; at++) {
		(void)snprintf(path, sizeof(path), "%s/%s", root, folders[at]);
		(void)mkdir(path, 0700);
		test_touch(path, TEST_UUID "a.ics");
		test_touch(path, "." TEST_UUID "b.ics.new");
		test_touch(path, "." TEST_UUID "c.ics.new.2");
		if (at == 1)
			test_touch(path, "notes.txt");
		if (at != 2)
			(void)utime(path, &old);
	}
	ca_all_sweep(root, now);
	test_expect("sweep-old", !test_is(root, folders[0]));
	test_expect("sweep-other-file", test_is(root, folders[1]) && test_files(root, folders[1], ".txt") == 1U && test_files(root, folders[1], ".ics") == 0U);
	test_expect("sweep-new", test_files(root, folders[2], ".ics") == 1U);
	test_expect("sweep-unknown-name", test_files(root, folders[3], ".ics") == 1U && test_files(root, folders[4], ".ics") == 1U);
}

/* Five thousand events, and the time they take. */
static void
test_case_many(void)
{
	static struct ca_event events[5000];
	struct ca_calendar calendar;
	struct ca_all_state state;
	struct timespec before;
	struct timespec after;
	char root[1024];
	size_t at;
	double seconds;
	int error;

	test_group(&events[0], "DTSTART;TZID=Asia/Tokyo:20261008T100000\r\nDTEND;TZID=Asia/Tokyo:20261008T110000\r\nSUMMARY:Many\r\n");
	for (at = 1U; at < 5000U; at++)
		events[at] = events[0];
	memset(&calendar, 0, sizeof(calendar));
	calendar.info.name = "Big";
	calendar.events = events;
	calendar.count = 5000U;

	test_root(root, sizeof(root), "many");
	(void)clock_gettime(CLOCK_MONOTONIC, &before);
	error = test_run(root, &calendar, &state);
	(void)clock_gettime(CLOCK_MONOTONIC, &after);
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	printf("calendar-copy-all: 5000 events in %.1f s\n", seconds);
	test_expect("many", error == 0 && state.error == 0 && state.done == 5000U && test_files(root, "Big", ".ics") == 5000U);
}
