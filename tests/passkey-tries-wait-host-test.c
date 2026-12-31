/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of passkey's count of wrong PINs (userland/base/passkey/tries.c)
 * and of the wait of an account without a password: after five wrong PINs it
 * gets one more look every PASSKEY_TRIES_WAIT_S seconds.  No time is waited
 * for: the test writes the time of the last look into the account's file.
 *
 * Build and run with tests/passkey-tries-wait-host-test.sh.
 */

#include "userland/base/passkey/tries.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The longest path and text of a count's file or a time's file the test writes. */
#define TEST_PATH_SIZE		512U
#define TEST_TEXT_SIZE		64U

/* The checks run and failed. */
static int test_checks;
static int test_failures;

static void check(int good, const char *what);
static long long now_seconds(void);
static void file_path(uid_t uid, const char *suffix, char *path, size_t size);
static void file_put(uid_t uid, const char *suffix, const char *text);
static int file_says(uid_t uid, const char *suffix, const char *text);
static void time_put(uid_t uid, long long seconds);
static long long time_read(uid_t uid);
static int try_pin(uid_t uid, int waits, int good);
static void check_refused_now(uid_t uid, const char *what);
static void check_password_account(void);
static void check_waiting(void);
static void check_undo(void);
static void check_bad_times(void);
static void check_damaged_count(void);
static void check_unwritable(void);

/* Runs the checks. */
int
main(
	void)
{
	/* The times are on the monotonic clock, so the test needs an uptime beyond one wait. */
	if (now_seconds() <= 2LL * PASSKEY_TRIES_WAIT_S) {
		printf("passkey-tries-wait-host-test: FAIL (the machine has just started)\n");
		return 1;
	}

	/* Each group of checks, each with accounts of its own. */
	check_password_account();
	check_waiting();
	check_undo();
	check_bad_times();
	check_damaged_count();
	check_unwritable();

	/* The result. */
	if (test_failures != 0) {
		printf("passkey-tries-wait-host-test: FAIL (%d of %d)\n", test_failures, test_checks);
		return 1;
	}

	/* Succeeded. */
	printf("passkey-tries-wait-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}

/* Counts one check. */
static void
check(
	int good,
	const char *what)
{
	test_checks++;
	if (!good) {
		test_failures++;
		printf("FAIL %s\n", what);
	}
}

/* Gives the monotonic clock in seconds. */
static long long
now_seconds(
	void)
{
	struct timespec now;

	/* The clock the time's file is written by. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec;
}

/* Writes the path of an account's file. */
static void
file_path(
	uid_t uid,
	const char *suffix,
	char *path,
	size_t size)
{
	snprintf(path, size, "%s/%u%s", PASSKEY_TRIES_DIRECTORY, (unsigned)uid, suffix);
}

/* Writes an account's file whole. */
static void
file_put(
	uid_t uid,
	const char *suffix,
	const char *text)
{
	char path[TEST_PATH_SIZE];
	FILE *file;

	/* The directory is made by the first try, so a test that writes first makes it. */
	(void)mkdir(PASSKEY_TRIES_DIRECTORY, 0700);
	file_path(uid, suffix, path, sizeof(path));
	file = fopen(path, "w");
	check(file != NULL, "open a test file");
	if (file == NULL)
		return;
	fputs(text, file);
	fclose(file);
}

/* Tells whether an account's file has exactly this text; a NULL text asks that there is no file. */
static int
file_says(
	uid_t uid,
	const char *suffix,
	const char *text)
{
	char path[TEST_PATH_SIZE];
	char read_back[TEST_TEXT_SIZE];
	size_t length;
	FILE *file;

	file_path(uid, suffix, path, sizeof(path));
	file = fopen(path, "r");
	if (file == NULL)
		return text == NULL;
	length = fread(read_back, 1U, sizeof(read_back) - 1U, file);
	fclose(file);
	read_back[length] = '\0';
	if (text == NULL)
		return 0;
	return strcmp(read_back, text) == 0;
}

/* Writes the time of an account's last look. */
static void
time_put(
	uid_t uid,
	long long seconds)
{
	char text[TEST_TEXT_SIZE];

	snprintf(text, sizeof(text), "%lld\n", seconds);
	file_put(uid, ".wait", text);
}

/* Reads the time of an account's last look, or -1. */
static long long
time_read(
	uid_t uid)
{
	char path[TEST_PATH_SIZE];
	long long seconds;
	FILE *file;

	file_path(uid, ".wait", path, sizeof(path));
	file = fopen(path, "r");
	if (file == NULL)
		return -1LL;
	if (fscanf(file, "%lld", &seconds) != 1)
		seconds = -1LL;
	fclose(file);
	return seconds;
}

/* One try from begin to end; gives what begin said. */
static int
try_pin(
	uid_t uid,
	int waits,
	int good)
{
	unsigned before;
	int descriptor;
	int error;

	before = 0U;
	error = passkey_tries_begin(uid, waits, &descriptor, &before);
	if (error != 0)
		return error;
	passkey_tries_end(descriptor, good);
	return 0;
}

/* The account is refused now, and its count stays at five. */
static void
check_refused_now(
	uid_t uid,
	const char *what)
{
	int error;

	error = try_pin(uid, 1, 0);
	check(error == EPERM, what);
	check(file_says(uid, "", "5\n"), what);
}

/* An account with a password: five wrong PINs turn it off, whatever the time says. */
static void
check_password_account(
	void)
{
	int index;
	int error;

	/* Five looks, then none, and no time is kept. */
	for (index = 0; index < PASSKEY_TRIES_MAX; index++)
		check(try_pin(3001, 0, 0) == 0, "a password account's five tries");
	check(file_says(3001, "", "5\n"), "the count is five");
	check(file_says(3001, ".wait", NULL), "a password account keeps no time");
	check(try_pin(3001, 0, 0) == EPERM, "the sixth is refused");

	/* A time long past changes nothing for it. */
	time_put(3001, now_seconds() - PASSKEY_TRIES_WAIT_S - 1);
	error = try_pin(3001, 0, 0);
	check(error == EPERM, "a password account never waits for a try");
	check(file_says(3001, "", "5\n"), "the count stays five");
}

/* An account without a password: after the fifth wrong PIN one look every wait. */
static void
check_waiting(
	void)
{
	unsigned before;
	long long first;
	long long last;
	long long then;
	int descriptor;
	int index;
	int error;

	/* The fifth wrong PIN starts the wait, its time taken with it. */
	for (index = 0; index < PASSKEY_TRIES_MAX - 1; index++)
		check(try_pin(3002, 1, 0) == 0, "the first four tries");
	check(file_says(3002, ".wait", NULL), "no time before the fifth");
	first = now_seconds();
	check(try_pin(3002, 1, 0) == 0, "the fifth try");
	last = now_seconds();
	then = time_read(3002);
	check(then >= first && then <= last, "the fifth try's time");
	check_refused_now(3002, "at once after the fifth");

	/* Tries during the wait do not move its start. */
	then = now_seconds() - 10;
	time_put(3002, then);
	for (index = 0; index < 3; index++)
		check_refused_now(3002, "during the wait");
	check(time_read(3002) == then, "the wait is not made longer");

	/* The wait over, one look: the time is taken before the PIN is, and the count is five. */
	time_put(3002, now_seconds() - PASSKEY_TRIES_WAIT_S - 1);
	first = now_seconds();
	before = 0U;
	error = passkey_tries_begin(3002, 1, &descriptor, &before);
	check(error == 0 && before == 5U, "one try after the wait");
	if (error != 0)
		return;
	check(time_read(3002) >= first, "the time of the try");
	check(file_says(3002, "", "5\n"), "the count is not six");
	passkey_tries_end(descriptor, 0);
	check_refused_now(3002, "after a wrong try after the wait");

	/* Exactly the wait is enough; a right PIN starts the count again. */
	time_put(3002, now_seconds() - PASSKEY_TRIES_WAIT_S);
	check(try_pin(3002, 1, 1) == 0, "a try at the end of the wait");
	check(file_says(3002, "", "0\n"), "a right PIN clears the count");
	check(try_pin(3002, 1, 0) == 0, "tries again");

	/* Another account is not held by this one. */
	check(try_pin(3003, 0, 0) == 0, "another account");

	/* A key or a password clears the count, and the next fifth wrong one takes its own time. */
	passkey_tries_clear(3002);
	check(file_says(3002, "", "0\n"), "cleared");
	time_put(3002, now_seconds() - 1000);
	first = now_seconds();
	for (index = 0; index < PASSKEY_TRIES_MAX; index++)
		check(try_pin(3002, 1, 0) == 0, "five more tries");
	check(time_read(3002) >= first, "an old time is replaced by the fifth try");
	check_refused_now(3002, "after the second fifth");
}

/* A try nobody judged puts the count back to what it was, and keeps the time of the look. */
static void
check_undo(
	void)
{
	unsigned before;
	int descriptor;
	int error;

	/* After the wait, a chip that did not judge leaves five, not four. */
	file_put(3004, "", "5\n");
	time_put(3004, now_seconds() - PASSKEY_TRIES_WAIT_S - 1);
	before = 0U;
	error = passkey_tries_begin(3004, 1, &descriptor, &before);
	check(error == 0 && before == 5U, "a waited try");
	if (error != 0)
		return;
	passkey_tries_undo(descriptor, before);
	check(file_says(3004, "", "5\n"), "a waited try given back stays five");
	check_refused_now(3004, "a try given back still waits");

	/* Before five the count goes back one. */
	file_put(3005, "", "4\n");
	before = 0U;
	error = passkey_tries_begin(3005, 1, &descriptor, &before);
	check(error == 0 && before == 4U, "the fifth try to give back");
	if (error != 0)
		return;
	passkey_tries_undo(descriptor, before);
	check(file_says(3005, "", "4\n"), "given back");
}

/* A time that is missing, from a boot before, or not a number starts a wait now. */
static void
check_bad_times(
	void)
{
	static const char *const texts[] = {
		"",
		"abc\n",
		"-5\n",
		"12 \n",
		"12",
		"99999999999999999999999\n",
	};
	char what[TEST_TEXT_SIZE];
	long long first;
	size_t index;

	/* No time at all. */
	file_put(3006, "", "5\n");
	first = now_seconds();
	check_refused_now(3006, "no time");
	check(time_read(3006) >= first, "a time is written for none");

	/* A time ahead of the clock, as one from before a restart. */
	time_put(3006, now_seconds() + 1000);
	first = now_seconds();
	check_refused_now(3006, "a time ahead");
	check(time_read(3006) >= first && time_read(3006) <= now_seconds(), "a time ahead is replaced");

	/* Texts that are no time. */
	for (index = 0U; index < sizeof(texts) / sizeof(texts[0]); index++) {
		snprintf(what, sizeof(what), "a time that is no number %zu", index);
		file_put(3006, ".wait", texts[index]);
		first = now_seconds();
		check_refused_now(3006, what);
		check(time_read(3006) >= first, what);
	}
}

/* A damaged count: an account with a password is off; one without reads it as five and repairs it. */
static void
check_damaged_count(
	void)
{
	unsigned before;
	int descriptor;
	int error;

	/* With a password it stays refused and unchanged. */
	file_put(3007, "", "x\n");
	check(try_pin(3007, 0, 0) == EPERM, "a damaged count of a password account");
	check(file_says(3007, "", "x\n"), "it is left as it was");

	/* Without one it waits first. */
	check(try_pin(3007, 1, 0) == EPERM, "a damaged count waits");
	check(time_read(3007) > 0, "its wait starts");

	/* After the wait it is looked at, and the count is written right. */
	time_put(3007, now_seconds() - PASSKEY_TRIES_WAIT_S - 1);
	before = 0U;
	error = passkey_tries_begin(3007, 1, &descriptor, &before);
	check(error == 0 && before == 5U, "a damaged count is five");
	if (error != 0)
		return;
	passkey_tries_end(descriptor, 0);
	check(file_says(3007, "", "5\n"), "the count is repaired");
}

/* A time that cannot be written gives no try; a fifth try whose time cannot be written is still a try. */
static void
check_unwritable(
	void)
{
	char path[TEST_PATH_SIZE];

	/* Root writes whatever the modes are, so these checks would mean nothing. */
	if (geteuid() == 0)
		return;

	/* The time's file is read-only: the wait is over, but the look cannot be recorded. */
	file_put(3008, "", "5\n");
	time_put(3008, now_seconds() - PASSKEY_TRIES_WAIT_S - 1);
	file_path(3008, ".wait", path, sizeof(path));
	check(chmod(path, 0400) == 0, "make the time read-only");
	check_refused_now(3008, "a time that cannot be written");
	check(chmod(path, 0600) == 0, "make the time writable");

	/* No new file can be made: the fifth try goes on, and the next one starts the wait. */
	file_put(3009, "", "4\n");
	check(chmod(PASSKEY_TRIES_DIRECTORY, 0500) == 0, "make the directory read-only");
	check(try_pin(3009, 1, 0) == 0, "a fifth try without its time");
	check(file_says(3009, "", "5\n"), "it is counted");
	check_refused_now(3009, "no try without a time");
	check(chmod(PASSKEY_TRIES_DIRECTORY, 0700) == 0, "make the directory writable");
}
