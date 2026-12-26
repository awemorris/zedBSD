/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the memory of an authentication (remember.c): which bytes are a
 * record that still holds, and which files and directories are used, written
 * and removed.  The directory, its owner, the clock and the log are this
 * test's.  The expected values are worked out from the rules.
 *
 *   sudo-remember-host-test WORKDIR
 *
 * Built by tests/sudo-remember-host-test.sh with a stand-in header.
 */

#include "userland/base/sudo/sudo.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)

#define TEST_SECOND	((uint64_t)1000000000U)
#define TEST_TIMEOUT	((uint64_t)300U * TEST_SECOND)

/* Where the records are and whose they must be, as remember.c is built. */
const char *sudo_test_memory;
uid_t sudo_test_owner;

static int checks;
static int failures;
static uint64_t test_now;		/* the monotonic clock */
static int test_clock_fails;
static int log_count;
static char log_line[512];
static const char *work;
static char memory[4096];
static struct remember_key key;

static void check(int good, int line, const char *text);
static const char *path_of(const char *name);
static void write_bytes(const char *path, const void *bytes, size_t size, mode_t mode);
static long size_of(const char *path);
static int exists(const char *path);
static const char *record_name(const struct remember_key *which);
static void empty_directory(void);
static void test_record(void);
static void test_kinds(void);
static void test_files(void);
static void test_bad_files(void);
static void test_bad_directory(void);
static void test_forget(void);
static void test_renew(void);

int
main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: sudo-remember-host-test WORKDIR\n");
		return 2;
	}
	work = argv[1];
	(void)snprintf(memory, sizeof(memory), "%s/memory", work);
	sudo_test_memory = memory;
	sudo_test_owner = getuid();
	(void)umask(077);
	key.uid = (uint32_t)getuid();
	key.kind = REMEMBER_TERMINAL;
	key.terminal = 0x8801U;
	key.process = 4242U;
	test_now = 1000U * TEST_SECOND;
	empty_directory();
	test_record();
	test_kinds();
	test_bad_directory();
	test_files();
	test_bad_files();
	test_renew();
	test_forget();
	empty_directory();
	printf("sudo-remember-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("sudo-remember-host-test: FAIL\n");
		return 1;
	}
	printf("sudo-remember-host-test: PASS\n");
	return 0;
}

static void
check(int good, int line, const char *text)
{
	checks++;
	if (!good) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* The path of a name in the directory of the records. */
static const char *
path_of(const char *name)
{
	static char paths[4][8192];
	static int turn;

	turn = (turn + 1) % 4;
	(void)snprintf(paths[turn], sizeof(paths[turn]), "%s/%s", memory, name);
	return paths[turn];
}

static void
write_bytes(const char *path, const void *bytes, size_t size, mode_t mode)
{
	int descriptor;

	(void)unlink(path);
	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (descriptor < 0 || write(descriptor, bytes, size) != (ssize_t)size || fchmod(descriptor, mode) != 0 ||
	    close(descriptor) != 0) {
		fprintf(stderr, "cannot write %s\n", path);
		exit(2);
	}
}

static long
size_of(const char *path)
{
	struct stat status;

	if (lstat(path, &status) != 0)
		return -1;
	return (long)status.st_size;
}

static int
exists(const char *path)
{
	struct stat status;

	return lstat(path, &status) == 0;
}

static const char *
record_name(const struct remember_key *which)
{
	static char name[64];
	char letter;

	letter = 'u';
	if (which->kind == REMEMBER_TERMINAL)
		letter = 't';
	else if (which->kind == REMEMBER_PARENT)
		letter = 'p';
	(void)snprintf(name, sizeof(name), "%u.%c.%u", which->uid, letter, which->process);
	return name;
}

/* Removes the directory of the records and what it holds. */
static void
empty_directory(void)
{
	struct dirent *entry;
	DIR *stream;

	(void)chmod(memory, 0700);
	stream = opendir(memory);
	if (stream != NULL) {
		while ((entry = readdir(stream)) != NULL) {
			if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0 &&
			    unlink(path_of(entry->d_name)) != 0)
				(void)rmdir(path_of(entry->d_name));
		}
		(void)closedir(stream);
	}
	if (rmdir(memory) != 0)
		(void)unlink(memory);
}

/* Which bytes hold. */
static void
test_record(void)
{
	struct remember_record record;
	unsigned char bytes[40];

	CHECK(sizeof(record) == 32U);
	memset(&record, 0, sizeof(record));
	record.magic = 0x53554432U;
	record.uid = key.uid;
	record.kind = key.kind;
	record.terminal = key.terminal;
	record.process = key.process;
	record.when = 1000U * TEST_SECOND;
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 1);
	CHECK(remember_record_good(bytes, 32U, &key, record.when + TEST_TIMEOUT - 1U, TEST_TIMEOUT) == 1);
	CHECK(remember_record_good(bytes, 32U, &key, record.when + TEST_TIMEOUT, TEST_TIMEOUT) == 0);
	CHECK(remember_record_good(bytes, 32U, &key, record.when - 1U, TEST_TIMEOUT) == 0);
	CHECK(remember_record_good(bytes, 32U, &key, record.when, 0U) == 0);
	CHECK(remember_record_good(bytes, 0U, &key, record.when, TEST_TIMEOUT) == 0);
	CHECK(remember_record_good(bytes, 31U, &key, record.when, TEST_TIMEOUT) == 0);
	CHECK(remember_record_good(bytes, 33U, &key, record.when, TEST_TIMEOUT) == 0);

	/* Each field on its own. */
	record.magic ^= 1U;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 0);
	record.magic ^= 1U;
	record.uid++;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 0);
	record.uid--;
	record.terminal++;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 0);
	record.terminal--;
	record.process++;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 0);
	record.process--;
	record.kind = REMEMBER_PARENT;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 0);
	record.kind = REMEMBER_USER;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 0);
	record.kind = REMEMBER_TERMINAL;
	record.magic = 0x53554431U;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 0);
	record.magic = 0x53554432U;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &key, record.when, TEST_TIMEOUT) == 1);
}

/* A directory that is not private, a link or a file is not used; said once. */
static void
test_bad_directory(void)
{
	char elsewhere[4096];
	struct remember_record record;

	/* No directory, or no record in it: nothing to forget is not a failure. */
	empty_directory();
	CHECK(remember_forget(&key) == 0);
	CHECK(remember_forget_all((uid_t)key.uid) == 0);
	CHECK(!exists(memory));
	CHECK(mkdir(memory, 0700) == 0);
	CHECK(remember_forget(&key) == 0);
	CHECK(remember_forget_all((uid_t)key.uid) == 0);

	/* Open to others: not used, not written; -k still removes. */
	empty_directory();
	CHECK(mkdir(memory, 0755) == 0 && chmod(memory, 0755) == 0);
	memset(&record, 0, sizeof(record));
	record.magic = 0x53554432U;
	record.uid = key.uid;
	record.kind = key.kind;
	record.terminal = key.terminal;
	record.process = key.process;
	record.when = test_now;
	write_bytes(path_of(record_name(&key)), &record, sizeof(record), 0600);
	log_count = 0;
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	CHECK(log_count == 1 && strstr(log_line, "is not private; nothing is remembered") != NULL);
	test_now += TEST_SECOND;
	remember_store(&key, 1);
	CHECK(log_count == 1);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	CHECK(chmod(memory, 0700) == 0);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);
	CHECK(chmod(memory, 0755) == 0);
	CHECK(remember_forget(&key) == 0);
	CHECK(!exists(path_of(record_name(&key))));

	/* Group or others alone are enough. */
	CHECK(chmod(memory, 0710) == 0);
	remember_store(&key, 1);
	CHECK(!exists(path_of(record_name(&key))));
	CHECK(chmod(memory, 0701) == 0);
	remember_store(&key, 1);
	CHECK(!exists(path_of(record_name(&key))));

	/* A link to a private directory: nothing is read, written or removed through it. */
	empty_directory();
	(void)snprintf(elsewhere, sizeof(elsewhere), "%s/elsewhere", work);
	(void)mkdir(elsewhere, 0700);
	CHECK(symlink(elsewhere, memory) == 0);
	remember_store(&key, 1);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	{
		char through[8192];

		(void)snprintf(through, sizeof(through), "%s/%s", elsewhere, record_name(&key));
		CHECK(!exists(through));
		write_bytes(through, &record, sizeof(record), 0600);
		CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
		CHECK(remember_forget(&key) != 0);
		CHECK(remember_forget_all((uid_t)key.uid) != 0);
		CHECK(exists(through));
		(void)unlink(through);
	}

	/* A file in its place. */
	empty_directory();
	write_bytes(memory, "x", 1U, 0600);
	remember_store(&key, 1);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	CHECK(remember_forget(&key) != 0);
	CHECK(remember_forget_all((uid_t)key.uid) != 0);
	CHECK(size_of(memory) == 1);

	/* Another owner's. */
	empty_directory();
	CHECK(mkdir(memory, 0700) == 0);
	sudo_test_owner = getuid() + 1U;
	remember_store(&key, 1);
	CHECK(!exists(path_of(record_name(&key))));
	write_bytes(path_of(record_name(&key)), &record, sizeof(record), 0600);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	CHECK(remember_forget(&key) == EPERM);
	CHECK(remember_forget_all((uid_t)key.uid) == EPERM);
	CHECK(exists(path_of(record_name(&key))));
	sudo_test_owner = getuid();
	CHECK(unlink(path_of(record_name(&key))) == 0);
	CHECK(rmdir(memory) == 0);
	(void)rmdir(elsewhere);
}

/* The record written and read back. */
static void
test_files(void)
{
	struct remember_record record;
	struct remember_key other;
	struct stat status;
	int descriptor;

	/* Removing makes no directory. */
	empty_directory();
	remember_forget(&key);
	remember_forget_all((uid_t)key.uid);
	CHECK(!exists(memory));

	/* Nothing there yet; the directory is made private. */
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	CHECK(lstat(memory, &status) == 0 && (status.st_mode & 0777) == 0700);

	/* Stored: 32 bytes, only root's to read, and the fields. */
	remember_store(&key, 1);
	CHECK(lstat(path_of(record_name(&key)), &status) == 0 && (status.st_mode & 0777) == 0600 && status.st_size == 32);
	memset(&record, 0, sizeof(record));
	descriptor = open(path_of(record_name(&key)), O_RDONLY);
	CHECK(descriptor >= 0 && read(descriptor, &record, sizeof(record)) == 32);
	(void)close(descriptor);
	CHECK(record.magic == 0x53554432U && record.uid == key.uid && record.kind == REMEMBER_TERMINAL &&
	    record.terminal == key.terminal && record.process == key.process && record.zero == 0U &&
	    record.when == test_now);

	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);
	test_now += TEST_TIMEOUT - 1U;
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);
	test_now += 1U;
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);

	/* Stored again, it holds again; a time before it does not. */
	remember_store(&key, 1);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);
	test_now -= 1U;
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	test_now += 1U;

	/* Another terminal, session, kind or user. */
	other = key;
	other.terminal++;
	CHECK(remember_valid(&other, TEST_TIMEOUT) == 0);
	other = key;
	other.process++;
	CHECK(remember_valid(&other, TEST_TIMEOUT) == 0);
	other = key;
	other.kind = REMEMBER_PARENT;
	other.terminal = 0U;
	CHECK(remember_valid(&other, TEST_TIMEOUT) == 0);
	other = key;
	other.kind = REMEMBER_USER;
	other.terminal = 0U;
	other.process = 0U;
	CHECK(remember_valid(&other, TEST_TIMEOUT) == 0);
	other = key;
	other.uid++;
	CHECK(remember_valid(&other, TEST_TIMEOUT) == 0);

	/* A clock that cannot be read asks, and writes nothing. */
	test_clock_fails = 1;
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	other = key;
	other.process = 7U;
	remember_store(&other, 1);
	CHECK(!exists(path_of(record_name(&other))));
	test_clock_fails = 0;

	/* Its own session's removal leaves another's. */
	other = key;
	other.process = 7U;
	remember_store(&other, 1);
	remember_forget(&key);
	CHECK(!exists(path_of(record_name(&key))) && exists(path_of(record_name(&other))));
}

/* Files that are not sudo's records are neither used nor written through. */
static void
test_bad_files(void)
{
	struct remember_record record;
	unsigned char bytes[33];
	char target[4096];
	char second[8192];
	const char *path;

	empty_directory();
	CHECK(mkdir(memory, 0700) == 0);
	path = path_of(record_name(&key));
	memset(&record, 0, sizeof(record));
	record.magic = 0x53554432U;
	record.uid = key.uid;
	record.kind = key.kind;
	record.terminal = key.terminal;
	record.process = key.process;
	record.when = test_now;
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, &record, sizeof(record));
	write_bytes(path, bytes, 32U, 0600);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);

	/* Reachable by the group or others: not used, not written. */
	write_bytes(path, bytes, 32U, 0640);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	test_now += TEST_SECOND;
	remember_store(&key, 1);
	test_now -= TEST_SECOND;
	CHECK(size_of(path) == 32);
	CHECK(chmod(path, 0600) == 0);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);
	write_bytes(path, bytes, 32U, 0604);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);

	/* Of another size. */
	write_bytes(path, bytes, 31U, 0600);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	write_bytes(path, bytes, 33U, 0600);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);

	/* With another name too. */
	write_bytes(path, bytes, 32U, 0600);
	(void)snprintf(second, sizeof(second), "%s/second", memory);
	CHECK(link(path, second) == 0);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	CHECK(unlink(second) == 0);

	/* Another owner's. */
	sudo_test_owner = getuid() + 1U;
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	sudo_test_owner = getuid();

	/* A link to a good record, or to a file that must not be written. */
	(void)snprintf(target, sizeof(target), "%s/target", work);
	write_bytes(target, bytes, 32U, 0600);
	CHECK(unlink(path) == 0 && symlink(target, path) == 0);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	write_bytes(target, "abc", 3U, 0600);
	remember_store(&key, 1);
	CHECK(size_of(target) == 3);
	CHECK(unlink(target) == 0);
	remember_store(&key, 1);
	CHECK(!exists(target));

	/* A pipe does not make sudo wait. */
	CHECK(unlink(path) == 0 && mkfifo(path, 0600) == 0);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	remember_store(&key, 1);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
}

/* Renewing writes into a record that is there and makes none, so what -k removed stays removed. */
static void
test_renew(void)
{
	/* Read as holding, removed, renewed: no file. */
	empty_directory();
	remember_store(&key, 1);
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);
	CHECK(remember_forget(&key) == 0);
	remember_store(&key, 0);
	CHECK(!exists(path_of(record_name(&key))));
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);

	/* One that is there is renewed. */
	remember_store(&key, 1);
	test_now += 200U * TEST_SECOND;
	remember_store(&key, 0);
	test_now += 200U * TEST_SECOND;
	CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);

	/* No directory is made for it. */
	empty_directory();
	remember_store(&key, 0);
	CHECK(!exists(memory));
}

/* -K takes a user's records, of every kind, and nothing else. */
static void
test_forget(void)
{
	static const char *const kept[] = { "visudo.lock", "x", "other" };
	static const char letters[] = { 't', 'p', 'u' };
	static const char *const tails[] = { "x", "", "1", "t", "t.", "t.x", "q.1", "tt1", "t-1" };
	char name[64];
	char others[10][64];
	size_t count;
	size_t index;
	int number;

	empty_directory();
	CHECK(mkdir(memory, 0700) == 0);
	for (number = 1; number <= 40; number++) {
		(void)snprintf(name, sizeof(name), "%u.%c.%d", key.uid, letters[number % 3], number);
		write_bytes(path_of(name), "x", 1U, 0600);
	}
	count = sizeof(tails) / sizeof(tails[0]);
	for (index = 0; index < count; index++)
		(void)snprintf(others[index], sizeof(others[index]), "%u.%s", key.uid, tails[index]);
	(void)snprintf(others[count], sizeof(others[count]), "%u.t.1", key.uid * 10U + 1U);
	for (index = 0; index <= count; index++)
		write_bytes(path_of(others[index]), "x", 1U, 0600);
	for (index = 0; index < 3U; index++)
		write_bytes(path_of(kept[index]), "x", 1U, 0600);
	CHECK(remember_forget_all((uid_t)key.uid) == 0);
	for (number = 1; number <= 40; number++) {
		(void)snprintf(name, sizeof(name), "%u.%c.%d", key.uid, letters[number % 3], number);
		CHECK(!exists(path_of(name)));
	}
	for (index = 0; index <= count; index++)
		CHECK(exists(path_of(others[index])));
	for (index = 0; index < 3U; index++)
		CHECK(exists(path_of(kept[index])));

	/* One that cannot be removed (a directory of its name): the rest still go, and it is told. */
	empty_directory();
	CHECK(mkdir(memory, 0700) == 0);
	CHECK(mkdir(path_of(record_name(&key)), 0700) == 0);
	for (number = 1; number <= 20; number++) {
		(void)snprintf(name, sizeof(name), "%u.p.%d", key.uid, number);
		write_bytes(path_of(name), "x", 1U, 0600);
	}
	CHECK(remember_forget(&key) != 0);
	CHECK(remember_forget_all((uid_t)key.uid) != 0);
	for (number = 1; number <= 20; number++) {
		(void)snprintf(name, sizeof(name), "%u.p.%d", key.uid, number);
		CHECK(!exists(path_of(name)));
	}
	CHECK(exists(path_of(record_name(&key))));

	/* A record that cannot be removed goes on holding, so it has to be told (not as root, whom no mode stops). */
	if (getuid() != 0) {
		empty_directory();
		remember_store(&key, 1);
		CHECK(chmod(memory, 0500) == 0);
		CHECK(remember_forget(&key) == EACCES);
		CHECK(remember_forget_all((uid_t)key.uid) == EACCES);
		CHECK(remember_valid(&key, TEST_TIMEOUT) == 1);
		CHECK(chmod(memory, 0700) == 0);
		CHECK(remember_forget(&key) == 0);
		CHECK(remember_valid(&key, TEST_TIMEOUT) == 0);
	}
}

/* Each kind is its own file, and a record of one kind never stands for another. */
static void
test_kinds(void)
{
	struct remember_key terminal;
	struct remember_key parent;
	struct remember_key user;
	struct remember_record record;
	unsigned char bytes[32];

	/* The same number as a session, a parent and the user's. */
	terminal = key;
	terminal.process = 0U;
	parent = terminal;
	parent.kind = REMEMBER_PARENT;
	user = terminal;
	user.kind = REMEMBER_USER;

	/* A record of each kind, with the other fields the same: only its own kind takes it. */
	memset(&record, 0, sizeof(record));
	record.magic = 0x53554432U;
	record.uid = key.uid;
	record.terminal = key.terminal;
	record.when = 1000U * TEST_SECOND;
	record.kind = REMEMBER_PARENT;
	memcpy(bytes, &record, sizeof(record));
	CHECK(remember_record_good(bytes, 32U, &parent, record.when, TEST_TIMEOUT) == 1);
	CHECK(remember_record_good(bytes, 32U, &terminal, record.when, TEST_TIMEOUT) == 0);
	CHECK(remember_record_good(bytes, 32U, &user, record.when, TEST_TIMEOUT) == 0);

	/* Stored under one kind, read under the others: the names differ too. */
	empty_directory();
	terminal.process = 4242U;
	parent = terminal;
	parent.kind = REMEMBER_PARENT;
	parent.terminal = 0U;
	user = parent;
	user.kind = REMEMBER_USER;
	user.process = 0U;
	remember_store(&parent, 1);
	CHECK(exists(path_of(record_name(&parent))) && !exists(path_of(record_name(&terminal))));
	CHECK(remember_valid(&parent, TEST_TIMEOUT) == 1);
	CHECK(remember_valid(&terminal, TEST_TIMEOUT) == 0);
	CHECK(remember_valid(&user, TEST_TIMEOUT) == 0);
	remember_store(&user, 1);
	CHECK(remember_valid(&user, TEST_TIMEOUT) == 1);
	CHECK(remember_forget(&user) == 0);
	CHECK(remember_valid(&parent, TEST_TIMEOUT) == 1);
}

/* The stand-ins. */

int
test_clock_gettime(clockid_t clock, struct timespec *time)
{
	CHECK(clock == CLOCK_MONOTONIC);
	if (test_clock_fails) {
		errno = EINVAL;
		return -1;
	}
	time->tv_sec = (time_t)(test_now / TEST_SECOND);
	time->tv_nsec = (long)(test_now % TEST_SECOND);
	return 0;
}

void
test_syslog(int priority, const char *format, ...)
{
	va_list list;

	(void)priority;
	va_start(list, format);
	(void)vsnprintf(log_line, sizeof(log_line), format, list);
	va_end(list);
	log_count++;
}
