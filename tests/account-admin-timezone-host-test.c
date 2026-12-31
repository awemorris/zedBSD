/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for account-admin's system-timezone operation
 * (userland/base/account-admin/edit.c and main.c compiled unchanged): the
 * request root gives, the rules of the zone's name, and the file that is
 * written -- one line, mode 0644, replaced as a whole -- and that a refused
 * request leaves the file as it was.  system-language is still read as
 * before.  The zone is written under the lock of the account files: it
 * waits for another holder, fails as a change of the accounts does when
 * the lock stays taken, and gives the lock back when the write fails.
 *
 * Build and run, from the top of the tree:
 *   sh tests/account-admin-timezone-host-test.sh
 *
 * The expected values are worked out by hand from the rule: a name is 1 to
 * 64 bytes of letters, digits and "/_+-", does not start with "/" or "-",
 * and holds no ".." and no "//".  The last line is "PASS" or "FAIL".
 */

#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/*
 * Where the test's zone file goes: a file in a directory the test owns,
 * which the include below uses in place of /etc/timezone.
 */
#define TEST_DIRECTORY	"build/tmp/account-admin-timezone-test"
static char test_zone_path[] = TEST_DIRECTORY "/timezone";
#define ADMIN_TIMEZONE_FILE	test_zone_path

/* The tool's own main is not the test's. */
#define main account_admin_main
#include "../userland/base/account-admin/main.c"
#undef main

/* The number of checks that failed, and of those that ran. */
static int failures;
static int checks;

static void check(int condition, const char *what);
static int parse(const char *text, int by_root, struct admin_request *request);
static int read_zone(char *text, size_t size, mode_t *mode);
static void write_zone(const char *text);
static void test_name_rule(void);
static void test_root_request(void);
static void test_refused_requests(void);
static void test_file(void);
static void test_language_unchanged(void);
static pid_t hold_lock(unsigned seconds);
static int holder_status(pid_t holder);
static void test_lock_released(void);
static void test_lock_kept(void);
static void test_failed_write(void);

/* Counts one check, and reports it when it failed. */
static void
check(
	int condition,
	const char *what)
{
	/* One more check ran. */
	checks++;

	/* A failed check is printed and counted. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Reads a request from a copy of a text (the parser cuts its lines in place). */
static int
parse(
	const char *text,
	int by_root,
	struct admin_request *request)
{
	static char copy[ADMIN_REQUEST_MAX + 1U];
	size_t length;
	int reason;

	/* The copy, and the request read from it. */
	length = strlen(text);
	memcpy(copy, text, length + 1U);
	memset(request, 0, sizeof(*request));
	reason = admin_parse(copy, length, by_root, request);

	/* Succeeded: the parser's answer. */
	return reason;
}

/* Reads the zone file's text and mode; returns 0, or -1 when it is not there. */
static int
read_zone(
	char *text,
	size_t size,
	mode_t *mode)
{
	struct stat status;
	FILE *file;
	size_t got;
	int found;

	/* The file's mode. */
	found = stat(test_zone_path, &status);
	if (found != 0)
		return -1;
	*mode = status.st_mode & 0777;

	/* Its text. */
	file = fopen(test_zone_path, "r");
	if (file == NULL)
		return -1;
	got = fread(text, 1, size - 1U, file);
	text[got] = '\0';
	fclose(file);

	/* Succeeded: the file was read. */
	return 0;
}

/* Puts a text in the zone file as it was before a request. */
static void
write_zone(
	const char *text)
{
	FILE *file;

	/* The directory, made when this is the first run. */
	(void)mkdir("build/tmp", 0755);
	(void)mkdir(TEST_DIRECTORY, 0755);

	/* The text. */
	file = fopen(test_zone_path, "w");
	if (file == NULL) {
		printf("FAIL: the test's zone file could not be made\n");
		failures++;
		return;
	}
	fputs(text, file);
	fclose(file);
}

/* The rule of the name, by hand. */
static void
test_name_rule(void)
{
	char sixty_four[66];
	char sixty_five[67];

	/* Names the list and the zone database use. */
	check(admin_timezone_valid("Asia/Tokyo") == 1, "Asia/Tokyo valid");
	check(admin_timezone_valid("UTC") == 1, "UTC valid");
	check(admin_timezone_valid("America/Argentina/Buenos_Aires") == 1, "a name of three components valid");
	check(admin_timezone_valid("Etc/GMT+9") == 1, "a plus sign valid");
	check(admin_timezone_valid("Etc/GMT-14") == 1, "a minus sign valid");

	/* An empty name, an absolute path, an option. */
	check(admin_timezone_valid("") == 0, "empty refused");
	check(admin_timezone_valid("/etc/passwd") == 0, "an absolute path refused");
	check(admin_timezone_valid("-x") == 0, "a leading minus refused");

	/* Parent steps and empty components. */
	check(admin_timezone_valid("../x") == 0, "a parent step refused");
	check(admin_timezone_valid("a..b") == 0, "two dots inside refused");
	check(admin_timezone_valid("Asia//Tokyo") == 0, "an empty component refused");

	/* Bytes outside the four marks. */
	check(admin_timezone_valid("Asia Tokyo") == 0, "a space refused");
	check(admin_timezone_valid("Asia/Tokyo ") == 0, "a trailing space refused");
	check(admin_timezone_valid("Asia/Tok\tyo") == 0, "a tab refused");
	check(admin_timezone_valid("Asia/Tokyo\n") == 0, "a line end refused");
	check(admin_timezone_valid("Asia/T\xc3\xb6ky\xc3\xb6") == 0, "a byte above 127 refused");
	check(admin_timezone_valid("Asia:Tokyo") == 0, "a colon refused");

	/* 64 bytes are taken and 65 are not. */
	memset(sixty_four, 'a', 64U);
	sixty_four[64] = '\0';
	check(admin_timezone_valid(sixty_four) == 1, "64 bytes valid");
	memset(sixty_five, 'a', 65U);
	sixty_five[65] = '\0';
	check(admin_timezone_valid(sixty_five) == 0, "65 bytes refused");
}

/* The request root gives. */
static void
test_root_request(void)
{
	struct admin_request request;
	int reason;

	/* Read as the operation, with the name as its value. */
	reason = parse("system-timezone\nAsia/Tokyo\n", 1, &request);
	check(reason == ADMIN_OK, "root's request read");
	check(request.operation == ADMIN_SYSTEM_TIMEZONE, "the operation");
	check(request.name != NULL && strcmp(request.name, "Asia/Tokyo") == 0, "the name");
	check(strcmp(admin_operation_word(ADMIN_SYSTEM_TIMEZONE), "system-timezone") == 0, "the operation's word");

	/* The last line may have no end. */
	reason = parse("system-timezone\nUTC", 1, &request);
	check(reason == ADMIN_OK && strcmp(request.name, "UTC") == 0, "UTC without a last line end");
}

/* Requests that are refused. */
static void
test_refused_requests(void)
{
	struct admin_request request;
	int reason;

	/* Names the rule refuses. */
	reason = parse("system-timezone\n\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "an empty name refused");
	reason = parse("system-timezone\n/etc/passwd\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "/etc/passwd refused");
	reason = parse("system-timezone\n../x\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "../x refused");
	reason = parse("system-timezone\na..b\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "a..b refused");
	reason = parse("system-timezone\nAsia//Tokyo\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "Asia//Tokyo refused");
	reason = parse("system-timezone\n-x\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "-x refused");
	reason = parse("system-timezone\nAsia/To kyo\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "a name with a space refused");
	reason = parse("system-timezone\naaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "65 bytes refused");

	/* No name, and two names. */
	reason = parse("system-timezone\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "no name refused");
	reason = parse("system-timezone\nAsia/Tokyo\nEurope/Paris\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "two names refused");

	/* Not root's form: Settings' form has no such operation. */
	reason = parse("secret\nsystem-timezone\nAsia/Tokyo\n", 0, &request);
	check(reason == ADMIN_BAD_REQUEST, "a caller who is not root cannot ask");
}

/* The file that is written. */
static void
test_file(void)
{
	struct admin_request request;
	char text[128];
	mode_t mode;
	int reason;
	int got;

	/* A zone written over a file the process's umask would have made 0600. */
	umask(077);
	write_zone("UTC\n");
	reason = parse("system-timezone\nAsia/Tokyo\n", 1, &request);
	check(reason == ADMIN_OK, "the request to write is read");
	reason = admin_apply(&request, "root");
	check(reason == ADMIN_OK, "the zone is written");
	got = read_zone(text, sizeof(text), &mode);
	check(got == 0, "the file is there");
	check(strcmp(text, "Asia/Tokyo\n") == 0, "the file is the name and one line end");
	check(mode == 0644, "the file's mode is 0644");

	/* Written again, the file is replaced as a whole: no part of the old name is left. */
	reason = parse("system-timezone\nUTC\n", 1, &request);
	reason = admin_apply(&request, "root");
	check(reason == ADMIN_OK, "the zone is written again");
	got = read_zone(text, sizeof(text), &mode);
	check(got == 0 && strcmp(text, "UTC\n") == 0, "the shorter name replaced the longer one");

	/* A refused request is never applied, and the file is as it was. */
	write_zone("Europe/Paris\n");
	reason = parse("system-timezone\n../../etc/passwd\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "a path is refused before any write");
	got = read_zone(text, sizeof(text), &mode);
	check(got == 0 && strcmp(text, "Europe/Paris\n") == 0, "the file is unchanged by a refused request");
}

/* system-language is read as before. */
static void
test_language_unchanged(void)
{
	struct admin_request request;
	int reason;

	/* Root's form. */
	reason = parse("system-language\nja\n", 1, &request);
	check(reason == ADMIN_OK && request.operation == ADMIN_SYSTEM_LANGUAGE, "root's system-language read");
	check(strcmp(request.name, "ja") == 0, "root's language");

	/* Settings' form. */
	reason = parse("secret\nsystem-language\nja\n", 0, &request);
	check(reason == ADMIN_OK && request.operation == ADMIN_SYSTEM_LANGUAGE, "Settings' system-language read");
	reason = parse("system-language\nxx\n", 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "an unknown language refused");

	/* The operations before the new one keep their words. */
	check(strcmp(admin_operation_word(ADMIN_SYSTEM_LANGUAGE), "system-language") == 0, "the language's word");
	check(strcmp(admin_operation_word(ADMIN_USER_REMOVE), "user-remove") == 0, "user-remove's word");
	reason = parse("user-remove\nname kei\n", 1, &request);
	check(reason == ADMIN_OK && request.operation == ADMIN_USER_REMOVE, "user-remove still read");
}

/*
 * Starts another process that takes the lock of the account files, keeps it
 * for a time and gives it back.  Returns once it holds the lock.  The
 * process ends with 0 when the zone file still held "UTC" just before it
 * gave the lock back, and with 1 otherwise.
 */
static pid_t
hold_lock(
	unsigned seconds)
{
	char text[128];
	char ready;
	int channel[2];
	int descriptor;
	int taken;
	int got;
	mode_t mode;
	ssize_t moved;
	pid_t holder;

	/* The pipe the holder says on that it has the lock. */
	got = pipe(channel);
	if (got != 0)
		return -1;

	/* Nothing buffered may be written twice. */
	fflush(stdout);
	holder = fork();
	if (holder < 0)
		return -1;

	/* The holder. */
	if (holder == 0) {
		/* The same lock file, taken as another program would. */
		descriptor = open(ACCOUNT_SHADOW_LOCK, O_RDWR | O_CREAT, 0600);
		if (descriptor < 0)
			_exit(2);
		taken = flock(descriptor, LOCK_EX);
		if (taken != 0)
			_exit(2);

		/* The test may go on. */
		moved = write(channel[1], "r", 1);
		if (moved != 1)
			_exit(2);

		/* Held for the time asked, then the file is looked at. */
		(void)sleep(seconds);
		got = read_zone(text, sizeof(text), &mode);
		if (got != 0 || strcmp(text, "UTC\n") != 0)
			_exit(1);
		_exit(0);
	}

	/* The test waits until the lock is held. */
	(void)close(channel[1]);
	moved = read(channel[0], &ready, 1);
	(void)close(channel[0]);
	if (moved != 1)
		return -1;

	/* Succeeded: the holder has the lock. */
	return holder;
}

/* Waits for the holder of the lock; returns its exit status, or -1. */
static int
holder_status(
	pid_t holder)
{
	pid_t ended;
	int status;

	/* The holder's end. */
	ended = waitpid(holder, &status, 0);
	if (ended != holder || !WIFEXITED(status))
		return -1;

	/* Succeeded: what it saw. */
	return WEXITSTATUS(status);
}

/* A holder that gives the lock back within the wait: the zone is written after it. */
static void
test_lock_released(void)
{
	struct admin_request request;
	char text[128];
	mode_t mode;
	pid_t holder;
	int reason;
	int status;
	int got;

	/* Another program holds the lock for one second. */
	write_zone("UTC\n");
	reason = parse("system-timezone\nAsia/Tokyo\n", 1, &request);
	holder = hold_lock(1U);
	check(holder > 0, "another process holds the lock");
	if (holder <= 0)
		return;

	/* The request waits for it and then goes through. */
	reason = admin_apply(&request, "root");
	check(reason == ADMIN_OK, "the zone is written once the lock is given back");
	status = holder_status(holder);
	check(status == 0, "the file was not changed while another held the lock");
	got = read_zone(text, sizeof(text), &mode);
	check(got == 0 && strcmp(text, "Asia/Tokyo\n") == 0, "the new zone after the wait");
}

/* A holder that keeps the lock past the wait: the request fails as a change of the accounts does. */
static void
test_lock_kept(void)
{
	struct admin_request request;
	char text[128];
	mode_t mode;
	pid_t holder;
	int reason;
	int status;
	int got;

	/* Held for eight seconds; the wait is five. */
	write_zone("UTC\n");
	reason = parse("system-timezone\nAsia/Tokyo\n", 1, &request);
	holder = hold_lock(8U);
	check(holder > 0, "another process keeps the lock");
	if (holder <= 0)
		return;

	/* Refused, with the file as it was. */
	reason = admin_apply(&request, "root");
	check(reason == ADMIN_FAILED, "a lock that stays taken is a failure");
	status = holder_status(holder);
	check(status == 0, "the file is unchanged when the lock stays taken");
	got = read_zone(text, sizeof(text), &mode);
	check(got == 0 && strcmp(text, "UTC\n") == 0, "no write after the refusal");
}

/* A write that fails gives the lock back: the next change goes through. */
static void
test_failed_write(void)
{
	struct admin_request request;
	char saved[sizeof(test_zone_path)];
	char text[128];
	mode_t mode;
	int reason;
	int got;

	/* The zone file in a directory that is not there, so nothing can be made beside it. */
	write_zone("UTC\n");
	memcpy(saved, test_zone_path, sizeof(saved));
	(void)snprintf(test_zone_path, sizeof(test_zone_path), "build/tmp/no-such/tz");
	reason = parse("system-timezone\nAsia/Tokyo\n", 1, &request);
	reason = admin_apply(&request, "root");
	check(reason == ADMIN_FAILED, "a write that cannot be made is a failure");

	/* The path again: the next request is not held up by the failed one. */
	memcpy(test_zone_path, saved, sizeof(saved));
	reason = parse("system-timezone\nAsia/Tokyo\n", 1, &request);
	reason = admin_apply(&request, "root");
	check(reason == ADMIN_OK, "the change after a failed one goes through");
	got = read_zone(text, sizeof(text), &mode);
	check(got == 0 && strcmp(text, "Asia/Tokyo\n") == 0, "the zone of the change after a failed one");
}

/* Runs every case. */
int
main(void)
{
	/* Every group of checks. */
	test_name_rule();
	test_root_request();
	test_refused_requests();
	test_file();
	test_language_unchanged();
	test_lock_released();
	test_lock_kept();
	test_failed_write();

	/* The result. */
	if (failures != 0) {
		printf("account-admin-timezone-host-test: %d of %d checks FAILED\n", failures, checks);
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("account-admin-timezone-host-test: %d checks\n", checks);
	printf("PASS\n");
	return 0;
}
