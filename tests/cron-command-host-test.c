/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the crontab and at commands (userland/base/crontab/main.c,
 * userland/base/at/main.c) and of their allow and deny lists
 * (userland/base/common/allow.c).
 *
 * The commands are set-user-ID root on the system.  Here the account the
 * test runs as stands for root and a made-up user ID for the caller
 * (cron-command-host-test.h), and each call on a file is recorded with
 * whether root's rights were in effect.  The cases check who the lists let
 * in, that a table and a job land in the spool under the caller's name with
 * mode 0600 and are given to the caller, that root's rights are taken only
 * for the lists and the spool and never for the caller's own input, and
 * that a spool others may write, or a link in its place, is refused.  The
 * cases of crontab -e run a real editor, a script, in a real child process
 * that gives up the made-up rights, and check that the table is installed or
 * kept, that the file the editor worked on is always removed, and that
 * the signals and the open files are as the caller left them.
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -Wno-format-truncation -I. \
 *      -fsanitize=address,undefined \
 *      tests/cron-command-host-test.c tests/cron-command-host-crontab.c \
 *      tests/cron-command-host-at.c userland/base/at/timespec.c \
 *      -o build/tmp/cron-command-host-test
 *   build/tmp/cron-command-host-test build/tmp
 *
 * Run it from the top of the tree as an ordinary user.  It prints one line
 * a check and "cron-command-host-test: PASS" at the end.  The directories
 * it made are left under BASE.
 */

#define TEST_NO_REDIRECT
#include "cron-command-host-test.h"
#include "userland/base/common/allow.h"

#include <limits.h>
#include <signal.h>
#include <stdarg.h>

/* The caller's made-up name, which the lists are written with. */
#define TEST_USER "tuser"

/* The made-up user IDs, and the effective one the command has set. */
uid_t test_program_uid;
uid_t test_caller_uid;
gid_t test_caller_gid;
uid_t test_effective_uid;
uid_t test_real_uid;
uid_t test_saved_uid;
gid_t test_real_gid;
gid_t test_effective_gid;
gid_t test_saved_gid;

/*
 * The file the editor's child writes the calls it recorded to, just before
 * it runs the program: the child's record is in the child's memory alone.
 */
char test_child_calls[512];

/* The calls the command made since the test last forgot them. */
struct test_call test_calls[TEST_CALL_MAX];
int test_call_count;

/* The spools and the lists of the case being run. */
char test_cron_spool[512];
char test_at_spool[512];
char test_cron_allow[512];
char test_cron_deny[512];
char test_at_allow[512];
char test_at_deny[512];
char test_tmp_fallback[512];

/* The directory every case is made under, and the current case's. */
static char test_base[512];
static char test_case[600];

/* How many checks failed. */
static int test_failures;

/* What the last command wrote to the standard error. */
static char test_error[4096];

/* How many commands have been run, which names the files of their captured output. */
static int test_run_count;

/* The directory the editor's files are made in, which the command is told by TMPDIR. */
static char test_tmp[700];

static void record(const char *operation, const char *path, uid_t owner, gid_t group);
static void case_begin(const char *name);
static void make_file(const char *path, const char *text, mode_t mode);
static int read_file(const char *path, char *text, size_t size);
static int exists(const char *path);
static void expect(int condition, const char *name, const char *what);
static int run_captured(int (*command)(int, char **), int argc, char **argv, char *output, size_t size);
static int call_raised(const char *operation, const char *path);
static int raised_only_where_needed(void);
static int find_job(const char *spool, char *name, size_t size);
static void format_call(const struct test_call *call, char *line, size_t size);
static void edit_case_begin(const char *name, const char *mode);
static int edit_run(char *output, size_t size);
static void table_path(char *path, size_t size);
static int table_is(const char *text);
static int same_signal(int number, void (*handler)(int));
static void test_allow_lists(void);
static void test_crontab_install(void);
static void test_crontab_refusals(void);
static void test_crontab_edit(void);
static void test_crontab_edit_refusals(void);
static void test_crontab_edit_signals(void);
static void test_crontab_edit_files(void);
static void test_at_submit(void);
static void test_at_refusals(void);

/*
 * Runs every case.
 */
int
main(
	int argc,
	char **argv)
{
	char pattern[512];
	char base[512];
	char *made;
	char *resolved;

	/* Refuses to run without a base directory, or as root. */
	if (argc != 2) {
		fprintf(stderr, "usage: cron-command-host-test BASE\n");
		return 2;
	}
	if (getuid() == 0) {
		fprintf(stderr, "cron-command-host-test: run it as an ordinary user\n");
		return 2;
	}

	/* Plays root with the test's own account, and the caller with another user ID. */
	test_program_uid = getuid();
	test_caller_uid = test_program_uid + 4242;
	test_caller_gid = (gid_t)(test_caller_uid + 1);
	test_real_uid = test_caller_uid;
	test_saved_uid = test_program_uid;
	test_real_gid = test_caller_gid;
	test_effective_gid = test_caller_gid;
	test_saved_gid = test_caller_gid;

	/* Names the base directory by an absolute path, which TMPDIR must be. */
	resolved = realpath(argv[1], base);
	if (resolved == NULL) {
		perror(argv[1]);
		return 1;
	}

	/* Makes this run's own directory. */
	snprintf(pattern, sizeof(pattern), "%s/cron-command-host-test.XXXXXX", base);
	made = mkdtemp(pattern);
	if (made == NULL) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(test_base, sizeof(test_base), "%s", made);

	/* Runs the cases. */
	test_allow_lists();
	test_crontab_install();
	test_crontab_refusals();
	test_crontab_edit();
	test_crontab_edit_refusals();
	test_crontab_edit_signals();
	test_crontab_edit_files();
	test_at_submit();
	test_at_refusals();

	/* Reports the outcome. */
	if (test_failures != 0) {
		printf("cron-command-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded. */
	printf("cron-command-host-test: PASS\n");
	return 0;
}

/* Reports the made-up real user ID. */
uid_t
test_getuid(void)
{
	return test_real_uid;
}

/* Reports the effective user ID the command last set. */
uid_t
test_geteuid(void)
{
	return test_effective_uid;
}

/* Reports the made-up real group ID. */
gid_t
test_getgid(void)
{
	return test_real_gid;
}

/* Reports the made-up effective group ID. */
gid_t
test_getegid(void)
{
	return test_effective_gid;
}

/* Reports the made-up real, effective and saved user IDs. */
int
test_getresuid(
	uid_t *real,
	uid_t *effective,
	uid_t *saved)
{
	*real = test_real_uid;
	*effective = test_effective_uid;
	*saved = test_saved_uid;
	return 0;
}

/* Reports the made-up real, effective and saved group IDs. */
int
test_getresgid(
	gid_t *real,
	gid_t *effective,
	gid_t *saved)
{
	*real = test_real_gid;
	*effective = test_effective_gid;
	*saved = test_saved_gid;
	return 0;
}

/*
 * Changes the made-up effective user ID as the kernel would: root may take
 * any, and others only the real or the saved one.  A change that is made is
 * recorded, with the state it was made in.
 */
int
test_seteuid(
	uid_t uid)
{
	/* Refuses a user ID the program may not take. */
	if (test_effective_uid != test_program_uid &&
	    uid != test_real_uid &&
	    uid != test_saved_uid) {
		errno = EPERM;
		return -1;
	}

	/* Takes the user ID. */
	record("seteuid", "", uid, (gid_t)-1);
	test_effective_uid = uid;
	return 0;
}

/*
 * Sets the made-up user IDs as the kernel would: root sets the real, the
 * effective and the saved one, and others only the effective one, to the
 * real or the saved one.
 */
int
test_setuid(
	uid_t uid)
{
	/* Root gives up everything at once. */
	if (test_effective_uid == test_program_uid) {
		record("setuid", "", uid, (gid_t)-1);
		test_real_uid = uid;
		test_effective_uid = uid;
		test_saved_uid = uid;
		return 0;
	}

	/* Another program may only move between the IDs it already has. */
	if (uid == test_real_uid || uid == test_saved_uid) {
		record("setuid", "", uid, (gid_t)-1);
		test_effective_uid = uid;
		return 0;
	}

	/* Refuses any other. */
	errno = EPERM;
	return -1;
}

/* Sets the made-up group IDs by the same rule as the user IDs. */
int
test_setgid(
	gid_t gid)
{
	/* Root gives up everything at once. */
	if (test_effective_uid == test_program_uid) {
		record("setgid", "", (uid_t)-1, gid);
		test_real_gid = gid;
		test_effective_gid = gid;
		test_saved_gid = gid;
		return 0;
	}

	/* Another program may only move between the IDs it already has. */
	if (gid == test_real_gid || gid == test_saved_gid) {
		record("setgid", "", (uid_t)-1, gid);
		test_effective_gid = gid;
		return 0;
	}

	/* Refuses any other. */
	errno = EPERM;
	return -1;
}

/* Names the made-up caller, and root. */
struct passwd *
test_getpwuid(
	uid_t uid)
{
	static struct passwd account;
	static char user[] = TEST_USER;
	static char root[] = "root";

	/* Names the caller. */
	memset(&account, 0, sizeof(account));
	account.pw_uid = uid;
	if (uid == test_caller_uid && uid != 0) {
		account.pw_name = user;
		return &account;
	}

	/* Names root. */
	if (uid == 0) {
		account.pw_name = root;
		return &account;
	}

	/* Knows nobody else. */
	return NULL;
}

/* Opens a file, recording the call. */
int
test_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;

	/* Takes the mode a new file is made with. */
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = (mode_t)va_arg(arguments, int);
		va_end(arguments);
	}

	record("open", path, (uid_t)-1, (gid_t)-1);
	return open(path, flags, mode);
}

/* Opens a file in a directory, recording the call. */
int
test_openat(
	int directory,
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;

	/* Takes the mode a new file is made with. */
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = (mode_t)va_arg(arguments, int);
		va_end(arguments);
	}

	record("openat", path, (uid_t)-1, (gid_t)-1);
	return openat(directory, path, flags, mode);
}

/* Opens a stream, recording the call. */
FILE *
test_fopen(
	const char *path,
	const char *mode)
{
	record("fopen", path, (uid_t)-1, (gid_t)-1);
	return fopen(path, mode);
}

/* Makes a directory, recording the call. */
int
test_mkdir(
	const char *path,
	mode_t mode)
{
	record("mkdir", path, (uid_t)-1, (gid_t)-1);
	return mkdir(path, mode);
}

/* Renames a file, recording the call. */
int
test_renameat(
	int from_directory,
	const char *from,
	int to_directory,
	const char *to)
{
	record("renameat", to, (uid_t)-1, (gid_t)-1);
	return renameat(from_directory, from, to_directory, to);
}

/* Removes a file, recording the call. */
int
test_unlinkat(
	int directory,
	const char *path,
	int flags)
{
	record("unlinkat", path, (uid_t)-1, (gid_t)-1);
	return unlinkat(directory, path, flags);
}

/* Records a change of owner, which an ordinary account could not make, without making it. */
int
test_fchown(
	int descriptor,
	uid_t owner,
	gid_t group)
{
	struct stat status;
	int error;

	/* Refuses a descriptor that is not open, as the call would. */
	error = fstat(descriptor, &status);
	if (error != 0)
		return -1;

	record("fchown", "", owner, group);
	return 0;
}

/* Makes a temporary file, recording its name and the mode it was made with. */
int
test_mkstemp(
	char *template)
{
	struct stat status;
	int descriptor;
	int error;

	/* Makes the file for real, which the account may. */
	descriptor = mkstemp(template);
	if (descriptor < 0)
		return -1;

	/* Records the name made and its mode. */
	record("mkstemp", template, (uid_t)-1, (gid_t)-1);
	error = fstat(descriptor, &status);
	if (error == 0 && test_call_count > 0)
		test_calls[test_call_count - 1].mode = status.st_mode & 07777;

	/* Succeeded: the file is open. */
	return descriptor;
}

/* Removes a file, recording the call. */
int
test_unlink(
	const char *path)
{
	record("unlink", path, (uid_t)-1, (gid_t)-1);
	return unlink(path);
}

/*
 * Examines an open file.  The file the account made stands for root's when
 * root's rights are in effect, and for the caller's when they are not, which
 * is whose it would be on the system.
 */
int
test_fstat(
	int descriptor,
	struct stat *status)
{
	int error;

	/* Examines the file for real. */
	error = fstat(descriptor, status);
	if (error != 0)
		return -1;

	/* Gives the account's file to the effective user. */
	if (test_effective_uid != test_program_uid && status->st_uid == test_program_uid)
		status->st_uid = test_effective_uid;

	/* Succeeded: the file is described. */
	return 0;
}

/*
 * Runs a program in place of the caller's: writes the calls this process
 * recorded to the test's file for the test to read, then runs it for real.
 */
int
test_execl(
	const char *path,
	const char *argument,
	...)
{
	char *arguments[32];
	char line[1100];
	va_list list;
	FILE *stream;
	const char *next;
	int count;
	int index;

	/* Gathers the arguments, the first included, up to the end mark. */
	count = 0;
	arguments[count++] = (char *)argument;
	va_start(list, argument);
	for (;;) {
		next = va_arg(list, const char *);
		if (next == NULL || count >= 31)
			break;
		arguments[count++] = (char *)next;
	}
	va_end(list);
	arguments[count] = NULL;

	/* Records the program that is run, then writes everything recorded. */
	record("execl", path, (uid_t)-1, (gid_t)-1);
	stream = fopen(test_child_calls, "w");
	if (stream == NULL)
		return -1;
	for (index = 0; index < test_call_count; index++) {
		format_call(&test_calls[index], line, sizeof(line));
		fputs(line, stream);
	}
	fclose(stream);

	/* Runs the program. */
	return execv(path, arguments);
}

/* Writes one recorded call as a line the test can compare. */
static void
format_call(
	const struct test_call *call,
	char *line,
	size_t size)
{
	long owner;
	long group;

	/* Writes an ID that was not given as -1. */
	owner = -1;
	if (call->owner != (uid_t)-1)
		owner = (long)call->owner;
	group = -1;
	if (call->group != (gid_t)-1)
		group = (long)call->group;

	snprintf(line, size, "%s|%s|%d|%ld|%ld|%o\n", call->operation, call->path, call->raised,
		 owner, group, (unsigned)call->mode);
}

/* Records one call and whether root's rights were in effect. */
static void
record(
	const char *operation,
	const char *path,
	uid_t owner,
	gid_t group)
{
	struct test_call *call;

	/* Drops a call there is no room for; the checks then see too few. */
	if (test_call_count >= TEST_CALL_MAX)
		return;

	call = &test_calls[test_call_count++];
	snprintf(call->operation, sizeof(call->operation), "%s", operation);
	snprintf(call->path, sizeof(call->path), "%s", path);
	call->raised = test_effective_uid == test_program_uid;
	call->owner = owner;
	call->group = group;
	call->mode = 0;
}

/* Makes a case's spools, names its lists and forgets the calls. */
static void
case_begin(
	const char *name)
{
	/* Makes the case's directory and its two spools, private as the image makes them. */
	snprintf(test_case, sizeof(test_case), "%s/%s", test_base, name);
	(void)mkdir(test_case, 0700);
	snprintf(test_cron_spool, sizeof(test_cron_spool), "%s/cron", test_case);
	snprintf(test_at_spool, sizeof(test_at_spool), "%s/at", test_case);
	(void)mkdir(test_cron_spool, 0700);
	(void)mkdir(test_at_spool, 0700);
	(void)chmod(test_cron_spool, 0700);
	(void)chmod(test_at_spool, 0700);

	/* Names the lists, which a case makes when it wants them. */
	snprintf(test_cron_allow, sizeof(test_cron_allow), "%s/cron.allow", test_case);
	snprintf(test_cron_deny, sizeof(test_cron_deny), "%s/cron.deny", test_case);
	snprintf(test_at_allow, sizeof(test_at_allow), "%s/at.allow", test_case);
	snprintf(test_at_deny, sizeof(test_at_deny), "%s/at.deny", test_case);

	/* Starts with no calls recorded. */
	test_effective_uid = test_caller_uid;
	test_call_count = 0;
	printf("case %s\n", name);
}

/* Writes a file with the given text and permissions. */
static void
make_file(
	const char *path,
	const char *text,
	mode_t mode)
{
	FILE *stream;

	/* Writes the text. */
	stream = fopen(path, "w");
	if (stream == NULL) {
		perror(path);
		test_failures++;
		return;
	}
	fputs(text, stream);
	fclose(stream);

	/* Sets the permissions whatever the umask is. */
	(void)chmod(path, mode);
}

/* Reads a whole small file as text; returns -1 when it cannot. */
static int
read_file(
	const char *path,
	char *text,
	size_t size)
{
	FILE *stream;
	size_t count;

	/* Reads what fits, and ends it. */
	stream = fopen(path, "r");
	if (stream == NULL)
		return -1;
	count = fread(text, 1, size - 1, stream);
	text[count] = '\0';
	fclose(stream);

	/* Read. */
	return 0;
}

/* Tells whether a path names anything, a dangling link included. */
static int
exists(
	const char *path)
{
	struct stat status;
	int error;

	/* Looks at the name itself. */
	error = lstat(path, &status);
	if (error != 0)
		return 0;

	/* Found. */
	return 1;
}

/* Reports one check. */
static void
expect(
	int condition,
	const char *name,
	const char *what)
{
	/* Counts a failed check. */
	if (!condition) {
		printf("  FAIL %s: %s\n", name, what);
		test_failures++;
		return;
	}

	/* Passed. */
	printf("  ok %s: %s\n", name, what);
}

/* Runs a command with its standard output caught in a file, and reports its status. */
static int
run_captured(
	int (*command)(int, char **),
	int argc,
	char **argv,
	char *output,
	size_t size)
{
	char path[700];
	char error_path[700];
	int saved;
	int saved_error;
	int caught;
	int status;

	/* Sends the standard output and the standard error to files of the case's. */
	test_run_count++;
	snprintf(path, sizeof(path), "%s/output.%d", test_case, test_run_count);
	snprintf(error_path, sizeof(error_path), "%s/error.%d", test_case, test_run_count);
	fflush(stdout);
	saved = dup(STDOUT_FILENO);
	caught = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	(void)dup2(caught, STDOUT_FILENO);
	(void)close(caught);
	saved_error = dup(STDERR_FILENO);
	caught = open(error_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	(void)dup2(caught, STDERR_FILENO);
	(void)close(caught);

	/*
	 * Runs the command as the kernel starts a set-user-ID root program:
	 * the caller's real user ID and root's effective one, no calls recorded.
	 */
	test_real_uid = test_caller_uid;
	test_effective_uid = test_program_uid;
	test_saved_uid = test_program_uid;
	test_real_gid = test_caller_gid;
	test_effective_gid = test_caller_gid;
	test_saved_gid = test_caller_gid;
	test_call_count = 0;
	optind = 0;
	status = command(argc, argv);

	/* Puts the standard output and the standard error back and reads what was caught. */
	fflush(stdout);
	(void)dup2(saved, STDOUT_FILENO);
	(void)close(saved);
	(void)dup2(saved_error, STDERR_FILENO);
	(void)close(saved_error);
	output[0] = '\0';
	(void)read_file(path, output, size);
	test_error[0] = '\0';
	(void)read_file(error_path, test_error, sizeof(test_error));

	/* Reports the command's status. */
	return status;
}

/*
 * Tells whether a call was made with root's rights: 1 when it was, 0 when it
 * was not, and -1 when no such call was made.  An empty path matches any.
 */
static int
call_raised(
	const char *operation,
	const char *path)
{
	int index;

	/* Finds the first call of the operation on the path. */
	for (index = 0; index < test_call_count; index++) {
		if (strcmp(test_calls[index].operation, operation) != 0)
			continue;
		if (path[0] != '\0' && strcmp(test_calls[index].path, path) != 0)
			continue;
		return test_calls[index].raised;
	}

	/* No such call. */
	return -1;
}

/*
 * Tells whether every call made with root's rights was on a spool or a list:
 * the spools and the lists by their paths, and the entries of a spool by
 * their names alone, through the spool's descriptor.
 */
static int
raised_only_where_needed(void)
{
	struct test_call *call;
	int index;

	/* Looks at each call made with root's rights. */
	for (index = 0; index < test_call_count; index++) {
		call = &test_calls[index];
		if (!call->raised)
			continue;

		/* A spool or a list, by its path. */
		if (strcmp(call->path, test_cron_spool) == 0 ||
		    strcmp(call->path, test_at_spool) == 0 ||
		    strcmp(call->path, test_cron_allow) == 0 ||
		    strcmp(call->path, test_cron_deny) == 0 ||
		    strcmp(call->path, test_at_allow) == 0 ||
		    strcmp(call->path, test_at_deny) == 0)
			continue;

		/* An entry of the spool, or the change of a spool file's owner. */
		if (strchr(call->path, '/') == NULL)
			continue;

		printf("  raised for %s %s\n", call->operation, call->path);
		return 0;
	}

	/* Every such call was needed. */
	return 1;
}

/* Finds the one entry of a spool that does not start with a dot; returns how many there are. */
static int
find_job(
	const char *spool,
	char *name,
	size_t size)
{
	DIR *directory;
	struct dirent *entry;
	int count;

	/* Counts the entries and keeps the name of the last one. */
	count = 0;
	name[0] = '\0';
	directory = opendir(spool);
	if (directory == NULL)
		return -1;
	while ((entry = readdir(directory)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		snprintf(name, size, "%s", entry->d_name);
		count++;
	}
	closedir(directory);

	/* Reports how many there were. */
	return count;
}

/* Checks who the allow and deny lists let use a command. */
static void
test_allow_lists(void)
{
	char allow[700], deny[700], line[400];
	uid_t uid;

	case_begin("allow-lists");
	snprintf(allow, sizeof(allow), "%s/list.allow", test_case);
	snprintf(deny, sizeof(deny), "%s/list.deny", test_case);
	uid = 1000;

	/* With neither list, only root. */
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "neither list: a user is refused");
	expect(allow_check(allow, deny, 0, "root"), "allow-lists", "neither list: root may");

	/* With an empty deny list alone, everyone. */
	make_file(deny, "", 0644);
	expect(allow_check(allow, deny, uid, TEST_USER), "allow-lists", "empty deny list: a user may");

	/* A deny list refuses the users it names, blanks around the name aside. */
	make_file(deny, "other\n" TEST_USER "\n", 0644);
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "deny list naming the user: refused");
	make_file(deny, "  " TEST_USER " \t\r\n", 0644);
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "deny list naming the user with blanks: refused");
	make_file(deny, "other\n" TEST_USER "x\n", 0644);
	expect(allow_check(allow, deny, uid, TEST_USER), "allow-lists", "deny list naming others: a user may");
	make_file(deny, TEST_USER, 0644);
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "deny list whose last line has no end: refused");
	expect(allow_check(allow, deny, 0, "root"), "allow-lists", "deny list: root may whatever it says");

	/* An allow list decides when it exists, the deny list aside. */
	make_file(allow, "", 0644);
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "empty allow list: a user is refused");
	make_file(allow, "other\n" TEST_USER "\n", 0644);
	expect(allow_check(allow, deny, uid, TEST_USER), "allow-lists", "allow list naming the user: may, though the deny list names it");
	make_file(allow, "other\n", 0644);
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "allow list naming others: refused");
	expect(allow_check(allow, deny, 0, "root"), "allow-lists", "allow list: root may whatever it says");

	/* A line too long to be a name names nobody, and the lines after it are still read. */
	memset(line, 'a', sizeof(line) - 1);
	line[sizeof(line) - 1] = '\0';
	memcpy(line, TEST_USER, strlen(TEST_USER));
	make_file(allow, line, 0644);
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "a long line starting with the name does not name the user");
	snprintf(line + 300, sizeof(line) - 300, "\n%s\n", TEST_USER);
	make_file(allow, line, 0644);
	expect(allow_check(allow, deny, uid, TEST_USER), "allow-lists", "the name after a long line is read");

	/* A user without a name cannot be listed. */
	expect(!allow_check(allow, deny, uid, NULL), "allow-lists", "a user without a name is refused");

	/* A list that cannot be read, here a directory, refuses. */
	snprintf(allow, sizeof(allow), "%s/missing.allow", test_case);
	snprintf(deny, sizeof(deny), "%s", test_case);
	expect(!allow_check(allow, deny, uid, TEST_USER), "allow-lists", "a deny list that cannot be read refuses");
}

/* Checks that crontab installs, shows and removes the caller's table with root's rights only in the spool. */
static void
test_crontab_install(void)
{
	static const char table[] = "* * * * * echo hello\n0 0 * * * date\n";
	char input[700], path[700], name[32], text[4096], output[4096];
	char *install[] = {"crontab", input, NULL};
	char *list[] = {"crontab", "-l", NULL};
	char *remove[] = {"crontab", "-r", NULL};
	struct stat status;
	int index;
	int status_code;
	int error;
	int changed;

	case_begin("crontab-install");
	make_file(test_cron_deny, "", 0644);
	snprintf(input, sizeof(input), "%s/table", test_case);
	make_file(input, table, 0644);
	snprintf(name, sizeof(name), "%lu", (unsigned long)test_caller_uid);
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);

	/* Installs the table. */
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	expect(status_code == 0, "crontab-install", "crontab FILE succeeds");
	error = read_file(path, text, sizeof(text));
	expect(error == 0 && strcmp(text, table) == 0, "crontab-install", "the table is in the spool under the caller's user ID");
	error = stat(path, &status);
	expect(error == 0 && (status.st_mode & 07777) == 0600, "crontab-install", "the table has mode 0600");

	/* Checks which rights each step had. */
	expect(call_raised("fopen", input) == 0, "crontab-install", "the input is opened with the caller's rights");
	expect(call_raised("fopen", test_cron_deny) == 1, "crontab-install", "the deny list is read with root's rights");
	expect(call_raised("open", test_cron_spool) == 1, "crontab-install", "the spool is opened with root's rights");
	expect(call_raised("openat", "") == 1, "crontab-install", "the new file is made with root's rights");
	expect(call_raised("renameat", name) == 1, "crontab-install", "the table is renamed into place with root's rights");
	expect(call_raised("fchown", "") == 1, "crontab-install", "the file is given away with root's rights");
	expect(raised_only_where_needed(), "crontab-install", "root's rights are used only on the lists and the spool");
	expect(test_effective_uid == test_caller_uid, "crontab-install", "the command ends with the caller's rights");

	/* Checks that the table is given to the caller. */
	changed = 0;
	for (index = 0; index < test_call_count; index++) {
		if (strcmp(test_calls[index].operation, "fchown") == 0 &&
		    test_calls[index].owner == test_caller_uid &&
		    test_calls[index].group == test_caller_gid)
			changed = 1;
	}
	expect(changed, "crontab-install", "the table is given to the caller's user and group");

	/* Shows the table. */
	status_code = run_captured(crontab_main, 2, list, output, sizeof(output));
	expect(status_code == 0 && strcmp(output, table) == 0, "crontab-install", "crontab -l shows the table");
	expect(call_raised("openat", name) == 1, "crontab-install", "crontab -l opens the table with root's rights");
	expect(test_effective_uid == test_caller_uid, "crontab-install", "crontab -l ends with the caller's rights");

	/* Removes the table. */
	status_code = run_captured(crontab_main, 2, remove, output, sizeof(output));
	expect(status_code == 0 && !exists(path), "crontab-install", "crontab -r removes the table");
	expect(call_raised("unlinkat", name) == 1, "crontab-install", "crontab -r removes it with root's rights");
	expect(raised_only_where_needed(), "crontab-install", "crontab -r uses root's rights only in the spool");

	/* Reports a table that is not there. */
	status_code = run_captured(crontab_main, 2, list, output, sizeof(output));
	expect(status_code == 1, "crontab-install", "crontab -l without a table fails");
}

/* Checks what crontab refuses. */
static void
test_crontab_refusals(void)
{
	char input[700], path[700], link[700], target[700], output[4096];
	char long_line[2100];
	char *install[] = {"crontab", input, NULL};
	int status_code;

	case_begin("crontab-refusals");
	snprintf(input, sizeof(input), "%s/table", test_case);
	make_file(input, "* * * * * true\n", 0644);
	snprintf(path, sizeof(path), "%s/%lu", test_cron_spool, (unsigned long)test_caller_uid);

	/* Refuses a user the deny list names, before the spool is touched. */
	make_file(test_cron_deny, TEST_USER "\n", 0644);
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	expect(status_code == 1 && !exists(path), "crontab-refusals", "a user the deny list names is refused");
	expect(call_raised("open", test_cron_spool) == -1, "crontab-refusals", "the spool is not opened for a refused user");
	expect(call_raised("fopen", input) == -1, "crontab-refusals", "the input is not opened for a refused user");

	/* Refuses everyone but root when neither list exists. */
	snprintf(test_cron_deny, sizeof(test_cron_deny), "%s/no.deny", test_case);
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	expect(status_code == 1 && !exists(path), "crontab-refusals", "without the lists a user is refused");

	/* Refuses a line too long, before the spool is touched. */
	make_file(test_cron_deny, "", 0644);
	memset(long_line, 'x', sizeof(long_line) - 2);
	long_line[sizeof(long_line) - 2] = '\n';
	long_line[sizeof(long_line) - 1] = '\0';
	make_file(input, long_line, 0644);
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	expect(status_code == 1 && !exists(path), "crontab-refusals", "a line too long is refused");
	expect(call_raised("open", test_cron_spool) == -1, "crontab-refusals", "the spool is not opened for a refused table");

	/* Refuses an input that is not there. */
	snprintf(input, sizeof(input), "%s/missing", test_case);
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	expect(status_code == 1, "crontab-refusals", "a missing input is refused");
	snprintf(input, sizeof(input), "%s/table", test_case);
	make_file(input, "* * * * * true\n", 0644);

	/* Refuses a spool others may write. */
	(void)chmod(test_cron_spool, 0770);
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	expect(status_code == 1 && !exists(path), "crontab-refusals", "a spool the group may write is refused");
	(void)chmod(test_cron_spool, 01777);
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	expect(status_code == 1 && !exists(path), "crontab-refusals", "a spool everyone may write is refused");
	(void)chmod(test_cron_spool, 0700);

	/* Refuses a link in the spool's place. */
	snprintf(target, sizeof(target), "%s/elsewhere", test_case);
	snprintf(link, sizeof(link), "%s/link", test_case);
	(void)mkdir(target, 0700);
	(void)symlink(target, link);
	snprintf(test_cron_spool, sizeof(test_cron_spool), "%s", link);
	status_code = run_captured(crontab_main, 2, install, output, sizeof(output));
	snprintf(path, sizeof(path), "%s/%lu", target, (unsigned long)test_caller_uid);
	expect(status_code == 1 && !exists(path), "crontab-refusals", "a link in the spool's place is refused");
	expect(test_effective_uid == test_caller_uid, "crontab-refusals", "a refusal ends with the caller's rights");
}

/*
 * The script the editor cases run as the editor.  ED_MODE says what it does
 * to the file it is given as its last argument.
 */
static const char test_editor_script[] =
	"#!/bin/sh\n"
	"umask 022\n"
	"for last; do :; done\n"
	"case \"$ED_MODE\" in\n"
	"append) echo '0 * * * * true' >> \"$last\" ;;\n"
	"fail) exit 1 ;;\n"
	"rename) echo '0 * * * * renamed' > \"$last.new\"; mv \"$last.new\" \"$last\" ;;\n"
	"big) yes '# xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx' | head -c 307200 >> \"$last\" ;;\n"
	"kill) kill -INT $$ ;;\n"
	"fds) ls -l /proc/$$/fd > \"$ED_OUT\"; echo '0 * * * * fds' >> \"$last\" ;;\n"
	"symlink) ln -sf \"$ED_TARGET\" \"$last\" ;;\n"
	"mode) chmod 0666 \"$last\"; echo '0 * * * * mode' >> \"$last\" ;;\n"
	"args) echo \"# a1=$1 a2=$2 n=$#\" >> \"$last\" ;;\n"
	"esac\n";

/* The program named vi that the editor cases find through PATH. */
static const char test_vi_script[] =
	"#!/bin/sh\n"
	"for last; do :; done\n"
	"echo '# vi' >> \"$last\"\n";

/* The made-up table the cases that need an old one install first. */
static const char test_old_table[] = "30 1 * * * old\n";

/* Makes a case for crontab -e: its lists, the editor, a directory for the editor's files, and the environment. */
static void
edit_case_begin(
	const char *name,
	const char *mode)
{
	char path[700];

	/* Makes the case's directories and files. */
	case_begin(name);
	make_file(test_cron_deny, "", 0644);
	snprintf(test_tmp, sizeof(test_tmp), "%s/tmp", test_case);
	(void)mkdir(test_tmp, 0700);
	snprintf(path, sizeof(path), "%s/bin", test_case);
	(void)mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/bin/vi", test_case);
	make_file(path, test_vi_script, 0755);
	snprintf(path, sizeof(path), "%s/ed.sh", test_case);
	make_file(path, test_editor_script, 0755);
	snprintf(test_tmp_fallback, sizeof(test_tmp_fallback), "%s/fallback", test_case);
	(void)mkdir(test_tmp_fallback, 0700);
	snprintf(test_child_calls, sizeof(test_child_calls), "%s/child-calls", test_case);

	/* Tells the editor, and the command, what to do. */
	(void)setenv("EDITOR", path, 1);
	(void)setenv("TMPDIR", test_tmp, 1);
	(void)setenv("ED_MODE", mode, 1);
	snprintf(path, sizeof(path), "%s/fds", test_case);
	(void)setenv("ED_OUT", path, 1);
	snprintf(path, sizeof(path), "%s/target", test_case);
	(void)setenv("ED_TARGET", path, 1);
}

/* Runs crontab -e. */
static int
edit_run(
	char *output,
	size_t size)
{
	char *edit[] = {"crontab", "-e", NULL};

	return run_captured(crontab_main, 2, edit, output, size);
}

/* Writes the path of the caller's table in the spool. */
static void
table_path(
	char *path,
	size_t size)
{
	snprintf(path, size, "%s/%lu", test_cron_spool, (unsigned long)test_caller_uid);
}

/* Tells whether the caller's table in the spool holds exactly the text. */
static int
table_is(
	const char *text)
{
	char path[700], found[4096];
	int error;

	/* Reads the table. */
	table_path(path, sizeof(path));
	error = read_file(path, found, sizeof(found));
	if (error != 0)
		return 0;

	/* Compares it. */
	if (strcmp(found, text) != 0)
		return 0;

	/* The same. */
	return 1;
}

/* Tells whether a signal is set to the handler. */
static int
same_signal(
	int number,
	void (*handler)(int))
{
	struct sigaction action;
	int error;

	/* Reads the signal's handling. */
	error = sigaction(number, NULL, &action);
	if (error != 0)
		return 0;
	if (action.sa_handler != handler)
		return 0;

	/* The same. */
	return 1;
}

/* Checks that crontab -e installs what the editor leaves, and runs the child as the caller alone. */
static void
test_crontab_edit(void)
{
	char output[4096], path[700], expected[1100], text[8192], found[8192];
	char *list[] = {"crontab", "-l", NULL};
	char *lines[256];
	struct test_call want;
	char *cursor;
	char *next;
	int status_code;
	int index;
	int made;
	int count;
	int error;

	/* Runs with no table yet, the editor adds a line. */
	edit_case_begin("crontab-edit-new", "append");
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 0, "crontab-edit", "no table: crontab -e succeeds");
	expect(table_is("0 * * * * true\n"), "crontab-edit", "no table: the table is the editor's line");
	expect(find_job(test_tmp, path, sizeof(path)) == 0, "crontab-edit", "no table: no temporary file is left");
	table_path(path, sizeof(path));
	expect(call_raised("renameat", strrchr(path, '/') + 1) == 1, "crontab-edit", "no table: the table is renamed into place with root's rights");
	expect(test_effective_uid == test_caller_uid, "crontab-edit", "no table: the command ends with the caller's rights");

	/* Checks that the temporary file is made, opened again and removed with the caller's rights. */
	made = -1;
	path[0] = '\0';
	for (index = 0; index < test_call_count; index++) {
		if (strcmp(test_calls[index].operation, "mkstemp") == 0) {
			made = index;
			snprintf(path, sizeof(path), "%s", test_calls[index].path);
		}
	}
	snprintf(expected, sizeof(expected), "%s/crontab.", test_tmp);
	expect(made >= 0 && strncmp(path, expected, strlen(expected)) == 0, "crontab-edit", "the temporary file is made in TMPDIR");
	expect(made >= 0 && test_calls[made].raised == 0, "crontab-edit", "the temporary file is made with the caller's rights");
	expect(made >= 0 && test_calls[made].mode == 0600, "crontab-edit", "the temporary file is made with mode 0600");
	expect(call_raised("open", path) == 0, "crontab-edit", "the temporary file is opened again with the caller's rights");
	expect(call_raised("unlink", path) == 0, "crontab-edit", "the temporary file is removed with the caller's rights");

	/* Checks the last four calls of the child: it took root, gave up the group and the user, and ran the shell. */
	error = read_file(test_child_calls, text, sizeof(text));
	expect(error == 0, "crontab-edit", "the child wrote its calls down");
	count = 0;
	cursor = text;
	for (;;) {
		next = strchr(cursor, '\n');
		if (next == NULL || count >= 256)
			break;
		*next = '\0';
		lines[count] = cursor;
		count++;
		cursor = next + 1;
	}
	expect(count >= 4, "crontab-edit", "the child recorded at least four calls");
	for (index = 0; index < 4; index++) {
		memset(&want, 0, sizeof(want));
		want.owner = (uid_t)-1;
		want.group = (gid_t)-1;
		if (index == 0) {
			snprintf(want.operation, sizeof(want.operation), "seteuid");
			want.owner = test_program_uid;
		} else if (index == 1) {
			snprintf(want.operation, sizeof(want.operation), "setgid");
			want.group = test_caller_gid;
			want.raised = 1;
		} else if (index == 2) {
			snprintf(want.operation, sizeof(want.operation), "setuid");
			want.owner = test_caller_uid;
			want.raised = 1;
		} else {
			snprintf(want.operation, sizeof(want.operation), "execl");
			snprintf(want.path, sizeof(want.path), "/bin/sh");
		}
		format_call(&want, expected, sizeof(expected));
		expected[strlen(expected) - 1] = '\0';
		expect(count >= 4 && strcmp(lines[count - 4 + index], expected) == 0, "crontab-edit", expected);
	}

	/* Runs with an old table, the editor adds a line to it. */
	edit_case_begin("crontab-edit-old", "append");
	table_path(path, sizeof(path));
	make_file(path, test_old_table, 0600);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 0, "crontab-edit", "old table: crontab -e succeeds");
	expect(table_is("30 1 * * * old\n0 * * * * true\n"), "crontab-edit", "old table: the old line and the new one");
	status_code = run_captured(crontab_main, 2, list, output, sizeof(output));
	expect(status_code == 0 && strcmp(output, "30 1 * * * old\n0 * * * * true\n") == 0, "crontab-edit", "old table: crontab -l shows both");

	/* Runs vi when EDITOR is unset, and when it is empty. */
	edit_case_begin("crontab-edit-vi", "append");
	snprintf(path, sizeof(path), "%s/bin:%s", test_case, getenv("PATH"));
	(void)setenv("PATH", path, 1);
	(void)unsetenv("EDITOR");
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 0 && table_is("# vi\n"), "crontab-edit", "EDITOR unset: vi is run");
	(void)setenv("EDITOR", "", 1);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 0 && table_is("# vi\n# vi\n"), "crontab-edit", "EDITOR empty: vi is run");
	expect(find_job(test_tmp, path, sizeof(path)) == 0, "crontab-edit", "vi: no temporary file is left");

	/* Splits the editor's name into words, with the file as the last argument. */
	edit_case_begin("crontab-edit-args", "args");
	snprintf(path, sizeof(path), "%s/ed.sh -x", test_case);
	(void)setenv("EDITOR", path, 1);
	status_code = edit_run(output, sizeof(output));
	snprintf(expected, sizeof(expected), "# a1=-x a2=%s/crontab.", test_tmp);
	table_path(path, sizeof(path));
	error = read_file(path, found, sizeof(found));
	expect(status_code == 0 && error == 0, "crontab-edit", "EDITOR with an option: succeeds");
	expect(error == 0 && strncmp(found, expected, strlen(expected)) == 0, "crontab-edit", "EDITOR with an option: it is the first argument, the file the second");
	expect(error == 0 && strstr(found, " n=2\n") != NULL, "crontab-edit", "EDITOR with an option: two arguments");

	/* Checks that a replacement of the file by rename is read. */
	edit_case_begin("crontab-edit-rename", "rename");
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 0 && table_is("0 * * * * renamed\n"), "crontab-edit", "a file renamed over the copy is read");
	expect(find_job(test_tmp, path, sizeof(path)) == 0, "crontab-edit", "rename: no temporary file is left");
}

/* Checks what crontab -e refuses, and that the old table and the directory of the copy stay as they were. */
static void
test_crontab_edit_refusals(void)
{
	char output[4096], path[700], link[700];
	char *both[] = {"crontab", "-e", "-l", NULL};
	char *file[] = {"crontab", "-e", path, NULL};
	char *unknown[] = {"crontab", "-x", NULL};
	char *twice[] = {"crontab", "-r", "-e", NULL};
	int status_code;

	/* Exits 1 when the editor does, and leaves the table. */
	edit_case_begin("crontab-edit-fail", "fail");
	table_path(path, sizeof(path));
	make_file(path, test_old_table, 0600);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 1, "crontab-edit-refusals", "an editor that fails: exit 1");
	expect(strstr(test_error, "editor exited with status 1") != NULL, "crontab-edit-refusals", "an editor that fails: it is said");
	expect(table_is(test_old_table), "crontab-edit-refusals", "an editor that fails: the table is as it was");
	expect(find_job(test_tmp, link, sizeof(link)) == 0, "crontab-edit-refusals", "an editor that fails: no temporary file is left");

	/* Refuses a usage that is not one: two operations, an operation and a file, an unknown option. */
	status_code = run_captured(crontab_main, 3, both, output, sizeof(output));
	expect(status_code == 2 && strstr(test_error, "usage: crontab [file]") != NULL, "crontab-edit-refusals", "-e -l is a usage error");
	status_code = run_captured(crontab_main, 3, twice, output, sizeof(output));
	expect(status_code == 2, "crontab-edit-refusals", "-r -e is a usage error");
	status_code = run_captured(crontab_main, 3, file, output, sizeof(output));
	expect(status_code == 2, "crontab-edit-refusals", "-e FILE is a usage error");
	status_code = run_captured(crontab_main, 2, unknown, output, sizeof(output));
	expect(status_code == 2 && strstr(test_error, "usage: crontab [file]") != NULL, "crontab-edit-refusals", "-x is a usage error");
	expect(call_raised("open", test_cron_spool) == -1, "crontab-edit-refusals", "a usage error leaves the spool alone");
	expect(table_is(test_old_table), "crontab-edit-refusals", "a usage error leaves the table alone");

	/* Refuses a table that is too large, and keeps the old one. */
	edit_case_begin("crontab-edit-big", "big");
	table_path(path, sizeof(path));
	make_file(path, test_old_table, 0600);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 1, "crontab-edit-refusals", "300 KiB: exit 1");
	expect(strstr(test_error, "table too large") != NULL, "crontab-edit-refusals", "300 KiB: it is said");
	expect(table_is(test_old_table), "crontab-edit-refusals", "300 KiB: the table is as it was");
	expect(find_job(test_tmp, link, sizeof(link)) == 0, "crontab-edit-refusals", "300 KiB: no temporary file is left");

	/* Refuses a copy the editor replaced by a link, and one that others may write. */
	edit_case_begin("crontab-edit-link", "symlink");
	table_path(path, sizeof(path));
	make_file(path, test_old_table, 0600);
	snprintf(link, sizeof(link), "%s/target", test_case);
	make_file(link, "0 * * * * evil\n", 0600);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 1 && strstr(test_error, "table not changed") != NULL, "crontab-edit-refusals", "a link: refused");
	expect(table_is(test_old_table), "crontab-edit-refusals", "a link: the table is as it was");
	expect(find_job(test_tmp, path, sizeof(path)) == 0, "crontab-edit-refusals", "a link: no temporary file is left");
	expect(exists(link), "crontab-edit-refusals", "a link: its target is untouched");
	(void)setenv("ED_MODE", "mode", 1);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 1 && strstr(test_error, "not a private regular file") != NULL, "crontab-edit-refusals", "mode 0666: refused");
	expect(table_is(test_old_table), "crontab-edit-refusals", "mode 0666: the table is as it was");
	expect(find_job(test_tmp, path, sizeof(path)) == 0, "crontab-edit-refusals", "mode 0666: no temporary file is left");
}

/* Checks that crontab -e leaves the signals as the caller had them, and that the editor can be interrupted. */
static void
test_crontab_edit_signals(void)
{
	struct sigaction ignore, default_action, old_child, old_interrupt, old_quit;
	char output[4096], path[700];
	int status_code;

	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	memset(&default_action, 0, sizeof(default_action));
	default_action.sa_handler = SIG_DFL;
	sigemptyset(&default_action.sa_mask);

	/* Runs with the caller ignoring the end of a child, as a caller may. */
	edit_case_begin("crontab-edit-chld", "append");
	(void)sigaction(SIGCHLD, &ignore, &old_child);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 0 && table_is("0 * * * * true\n"), "crontab-edit-signals", "SIGCHLD ignored by the caller: the table is installed");
	expect(same_signal(SIGCHLD, SIG_IGN), "crontab-edit-signals", "SIGCHLD ignored by the caller: it is ignored again after");
	(void)sigaction(SIGCHLD, &old_child, NULL);
	expect(find_job(test_tmp, path, sizeof(path)) == 0, "crontab-edit-signals", "SIGCHLD ignored by the caller: no temporary file is left");

	/* Runs an editor that kills itself with SIGINT. */
	edit_case_begin("crontab-edit-int", "kill");
	table_path(path, sizeof(path));
	make_file(path, test_old_table, 0600);
	(void)sigaction(SIGINT, &default_action, &old_interrupt);
	(void)sigaction(SIGQUIT, &ignore, &old_quit);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 1 && strstr(test_error, "editor killed by signal 2") != NULL, "crontab-edit-signals", "an editor killed by SIGINT: it is said, exit 1");
	expect(table_is(test_old_table), "crontab-edit-signals", "an editor killed by SIGINT: the table is as it was");
	expect(find_job(test_tmp, path, sizeof(path)) == 0, "crontab-edit-signals", "an editor killed by SIGINT: no temporary file is left");
	expect(same_signal(SIGINT, SIG_DFL), "crontab-edit-signals", "SIGINT is the caller's again after");
	expect(same_signal(SIGQUIT, SIG_IGN), "crontab-edit-signals", "SIGQUIT is the caller's again after");
	(void)sigaction(SIGINT, &old_interrupt, NULL);
	(void)sigaction(SIGQUIT, &old_quit, NULL);

	/* Runs with the caller ignoring SIGINT, as a command put in the background does. */
	edit_case_begin("crontab-edit-ign", "append");
	(void)sigaction(SIGINT, &ignore, &old_interrupt);
	status_code = edit_run(output, sizeof(output));
	expect(status_code == 0 && table_is("0 * * * * true\n"), "crontab-edit-signals", "SIGINT ignored by the caller: the table is installed");
	expect(same_signal(SIGINT, SIG_IGN), "crontab-edit-signals", "SIGINT ignored by the caller: it is ignored again after");
	(void)sigaction(SIGINT, &old_interrupt, NULL);
}

/* Checks which files the editor can reach, and where the copy is made. */
static void
test_crontab_edit_files(void)
{
	char output[4096], path[700], expected[1100], found[8192], long_directory[2100];
	int status_code;
	int error;
	int index;
	int made;
	int removed;

	/* Lists the files the editor holds open, and looks for the program's. */
	edit_case_begin("crontab-edit-fds", "fds");
	status_code = edit_run(output, sizeof(output));
	snprintf(path, sizeof(path), "%s/fds", test_case);
	error = read_file(path, found, sizeof(found));
	expect(status_code == 0 && error == 0 && strstr(found, "->") != NULL, "crontab-edit-files", "the editor listed its open files");
	snprintf(expected, sizeof(expected), "%s/cron", test_case);
	expect(error == 0 && strstr(found, expected) == NULL, "crontab-edit-files", "the editor holds no spool, allow list or deny list");
	snprintf(expected, sizeof(expected), "%s/crontab.", test_tmp);
	expect(error == 0 && strstr(found, expected) == NULL, "crontab-edit-files", "the editor holds no temporary file");

	/* Makes the copy in the fallback directory when TMPDIR is not an absolute path. */
	edit_case_begin("crontab-edit-reltmp", "append");
	(void)setenv("TMPDIR", "relative/directory", 1);
	status_code = edit_run(output, sizeof(output));
	snprintf(expected, sizeof(expected), "%s/crontab.", test_tmp_fallback);
	made = -1;
	removed = -1;
	for (index = 0; index < test_call_count; index++) {
		if (strcmp(test_calls[index].operation, "mkstemp") == 0)
			made = index;
	}
	expect(status_code == 0 && made >= 0 && strncmp(test_calls[made].path, expected, strlen(expected)) == 0, "crontab-edit-files", "a relative TMPDIR: the copy is in the fallback directory");
	if (made >= 0)
		removed = call_raised("unlink", test_calls[made].path);
	expect(removed == 0, "crontab-edit-files", "a relative TMPDIR: the copy is removed");

	/* Makes the copy in the fallback directory when TMPDIR is too long. */
	edit_case_begin("crontab-edit-longtmp", "append");
	memset(long_directory, 'a', sizeof(long_directory) - 1);
	long_directory[0] = '/';
	long_directory[2000] = '\0';
	(void)setenv("TMPDIR", long_directory, 1);
	status_code = edit_run(output, sizeof(output));
	snprintf(expected, sizeof(expected), "%s/crontab.", test_tmp_fallback);
	made = -1;
	removed = -1;
	for (index = 0; index < test_call_count; index++) {
		if (strcmp(test_calls[index].operation, "mkstemp") == 0)
			made = index;
	}
	expect(status_code == 0 && made >= 0 && strncmp(test_calls[made].path, expected, strlen(expected)) == 0, "crontab-edit-files", "a TMPDIR of 2000 bytes: the copy is in the fallback directory");
	if (made >= 0)
		removed = call_raised("unlink", test_calls[made].path);
	expect(removed == 0, "crontab-edit-files", "a TMPDIR of 2000 bytes: the copy is removed");
}

/* Checks that at queues, lists and removes jobs with root's rights only in the spool. */
static void
test_at_submit(void)
{
	static const char job[] = "echo hello\n";
	static char text[262144];
	char input[700], path[700], name[256], prefix[64], output[4096], line[300];
	char *submit[] = {"at", "-f", input, "now", "+", "5", "minutes", NULL};
	char *list[] = {"at", "-l", NULL};
	char *remove[] = {"at", "-r", name, NULL};
	struct stat status;
	char *dot;
	size_t length;
	int status_code;
	int count;
	int error;

	case_begin("at-submit");
	make_file(test_at_deny, "", 0644);
	snprintf(input, sizeof(input), "%s/job", test_case);
	make_file(input, job, 0644);

	/* Queues the job. */
	status_code = run_captured(at_main, 7, submit, output, sizeof(output));
	expect(status_code == 0, "at-submit", "at -f FILE now + 5 minutes succeeds");
	count = find_job(test_at_spool, name, sizeof(name));
	expect(count == 1, "at-submit", "one job is in the spool and nothing else is left");
	snprintf(prefix, sizeof(prefix), ".%lu.%ld.a", (unsigned long)test_caller_uid, (long)getpid());
	dot = strchr(name, '.');
	expect(dot != NULL && strcmp(dot, prefix) == 0, "at-submit", "the job is named by the time, the caller's user ID, the process and the queue");
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, name);
	error = read_file(path, text, sizeof(text));
	expect(error == 0 && strncmp(text, "#!/bin/sh\n# ", 12) == 0 && strstr(text, "\n# at-mail: no\n") != NULL && strstr(text, "\n# at-user: ") != NULL && (length = strlen(text)) > strlen(job) && strcmp(text + length - strlen(job), job) == 0, "at-submit", "the job holds the header and the commands");
	error = stat(path, &status);
	expect(error == 0 && (status.st_mode & 07777) == 0600, "at-submit", "the job has mode 0600");
	snprintf(line, sizeof(line), "job %s at ", name);
	expect(strstr(test_error, line) != NULL, "at-submit", "at reports the job's name and time on the standard error");
	expect(output[0] == '\0', "at-submit", "at writes nothing to the standard output when it queues a job");

	/* Checks which rights each step had. */
	expect(call_raised("fopen", input) == 0, "at-submit", "the input is opened with the caller's rights");
	expect(call_raised("fopen", test_at_deny) == 1, "at-submit", "the deny list is read with root's rights");
	expect(call_raised("open", test_at_spool) == 1, "at-submit", "the spool is opened with root's rights");
	expect(call_raised("openat", "") == 1, "at-submit", "the new file is made with root's rights");
	expect(call_raised("renameat", name) == 1, "at-submit", "the job is renamed into place with root's rights");
	expect(call_raised("fchown", "") == 1, "at-submit", "the job is given away with root's rights");
	expect(raised_only_where_needed(), "at-submit", "root's rights are used only on the lists and the spool");
	expect(test_effective_uid == test_caller_uid, "at-submit", "the command ends with the caller's rights");

	/*
	 * The job is the test account's file, which stands for root's here, so
	 * the caller does not see it or remove it; root sees and removes it.
	 */
	status_code = run_captured(at_main, 2, list, output, sizeof(output));
	expect(status_code == 0 && strstr(output, name) == NULL, "at-submit", "at -l does not show another user's job");
	status_code = run_captured(at_main, 3, remove, output, sizeof(output));
	expect(status_code == 1 && exists(path), "at-submit", "at -r does not remove another user's job");
	expect(call_raised("unlinkat", "") == -1, "at-submit", "at -r removes nothing of another user's");

	/* Lets root see and remove every job. */
	test_caller_uid = 0;
	status_code = run_captured(at_main, 2, list, output, sizeof(output));
	expect(status_code == 0 && strstr(output, name) != NULL, "at-submit", "at -l shows root every job");
	status_code = run_captured(at_main, 3, remove, output, sizeof(output));
	expect(status_code == 0 && !exists(path), "at-submit", "at -r removes a job for root");
	expect(call_raised("unlinkat", name) == 1, "at-submit", "at -r removes it with root's rights");
	test_caller_uid = test_program_uid + 4242;
}

/* Checks what at refuses. */
static void
test_at_refusals(void)
{
	char input[700], name[256], output[4096];
	char *submit[] = {"at", "-f", input, "now", NULL};
	char *escape[] = {"at", "-r", "../cron", NULL};
	int status_code;
	int count;

	case_begin("at-refusals");
	snprintf(input, sizeof(input), "%s/job", test_case);
	make_file(input, "true\n", 0644);

	/* Refuses a user the deny list names, before the spool is touched. */
	make_file(test_at_deny, "other\n" TEST_USER "\n", 0644);
	status_code = run_captured(at_main, 4, submit, output, sizeof(output));
	count = find_job(test_at_spool, name, sizeof(name));
	expect(status_code == 1 && count == 0, "at-refusals", "a user the deny list names is refused");
	expect(call_raised("open", test_at_spool) == -1, "at-refusals", "the spool is not opened for a refused user");

	/* Refuses a user the allow list does not name. */
	make_file(test_at_deny, "", 0644);
	make_file(test_at_allow, "other\n", 0644);
	status_code = run_captured(at_main, 4, submit, output, sizeof(output));
	count = find_job(test_at_spool, name, sizeof(name));
	expect(status_code == 1 && count == 0, "at-refusals", "a user the allow list does not name is refused");

	/* Lets in a user the allow list names. */
	make_file(test_at_allow, TEST_USER "\n", 0644);
	status_code = run_captured(at_main, 4, submit, output, sizeof(output));
	count = find_job(test_at_spool, name, sizeof(name));
	expect(status_code == 0 && count == 1, "at-refusals", "a user the allow list names may");

	/* Refuses a spool others may write. */
	(void)chmod(test_at_spool, 0777);
	status_code = run_captured(at_main, 4, submit, output, sizeof(output));
	count = find_job(test_at_spool, name, sizeof(name));
	expect(status_code == 1 && count == 1, "at-refusals", "a spool everyone may write is refused");
	(void)chmod(test_at_spool, 0700);

	/* Refuses a job name that leaves the spool. */
	status_code = run_captured(at_main, 3, escape, output, sizeof(output));
	expect(status_code == 1 && exists(test_cron_spool), "at-refusals", "at -r ../cron is refused");
	expect(test_effective_uid == test_caller_uid, "at-refusals", "a refusal ends with the caller's rights");
}

/*
 * The allow and deny lists, read through the test's record of calls so that
 * the cases see which rights reading them had.
 */
#undef TEST_NO_REDIRECT
#define fopen test_fopen
#include "../userland/base/common/allow.c"
