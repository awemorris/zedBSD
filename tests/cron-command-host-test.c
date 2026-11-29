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
 * that a spool others may write, or a link in its place, is refused.
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -Wno-format-truncation -I. \
 *      -fsanitize=address,undefined \
 *      tests/cron-command-host-test.c tests/cron-command-host-crontab.c \
 *      tests/cron-command-host-at.c -o build/tmp/cron-command-host-test
 *   build/tmp/cron-command-host-test build/tmp
 *
 * Run it from the top of the tree as an ordinary user.  It prints one line
 * a check and "cron-command-host-test: PASS" at the end.  The directories
 * it made are left under BASE.
 */

#define TEST_NO_REDIRECT
#include "cron-command-host-test.h"
#include "userland/base/common/allow.h"

#include <stdarg.h>

/* The caller's made-up name, which the lists are written with. */
#define TEST_USER "tuser"

/* The made-up user IDs, and the effective one the command has set. */
uid_t test_program_uid;
uid_t test_caller_uid;
gid_t test_caller_gid;
uid_t test_effective_uid;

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

/* The directory every case is made under, and the current case's. */
static char test_base[512];
static char test_case[600];

/* How many checks failed. */
static int test_failures;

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
static void test_allow_lists(void);
static void test_crontab_install(void);
static void test_crontab_refusals(void);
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
	char *made;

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

	/* Makes this run's own directory. */
	snprintf(pattern, sizeof(pattern), "%s/cron-command-host-test.XXXXXX", argv[1]);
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

/* Reports the made-up caller as the real user. */
uid_t
test_getuid(void)
{
	return test_caller_uid;
}

/* Reports the effective user ID the command last set. */
uid_t
test_geteuid(void)
{
	return test_effective_uid;
}

/* Reports the made-up caller's group as the real group. */
gid_t
test_getgid(void)
{
	return test_caller_gid;
}

/* Changes the made-up effective user ID as the kernel would let a set-user-ID root program. */
int
test_seteuid(
	uid_t uid)
{
	/* Refuses a user ID that is neither the caller's nor the program's. */
	if (uid != test_caller_uid && uid != test_program_uid) {
		errno = EPERM;
		return -1;
	}

	/* Takes the user ID. */
	test_effective_uid = uid;
	return 0;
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
	int saved;
	int caught;
	int status;

	/* Sends the standard output to a file of the case's. */
	snprintf(path, sizeof(path), "%s/output.%d", test_case, test_call_count);
	fflush(stdout);
	saved = dup(STDOUT_FILENO);
	caught = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	(void)dup2(caught, STDOUT_FILENO);
	(void)close(caught);

	/*
	 * Runs the command as the kernel starts a set-user-ID root program:
	 * the caller's real user ID and root's effective one, no calls recorded.
	 */
	test_effective_uid = test_program_uid;
	test_call_count = 0;
	status = command(argc, argv);

	/* Puts the standard output back and reads what was caught. */
	fflush(stdout);
	(void)dup2(saved, STDOUT_FILENO);
	(void)close(saved);
	output[0] = '\0';
	(void)read_file(path, output, size);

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

/* Checks that at queues, lists and removes jobs with root's rights only in the spool. */
static void
test_at_submit(void)
{
	static const char job[] = "echo hello\n";
	char input[700], path[700], name[256], prefix[64], text[4096], output[4096];
	char *submit[] = {"at", "-f", input, "now", "+", "5", "minutes", NULL};
	char *list[] = {"at", "-l", NULL};
	char *remove[] = {"at", "-r", name, NULL};
	struct stat status;
	char *dot;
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
	expect(error == 0 && strncmp(text, "# ", 2) == 0 && strstr(text, job) != NULL, "at-submit", "the job holds the header and the commands");
	error = stat(path, &status);
	expect(error == 0 && (status.st_mode & 07777) == 0600, "at-submit", "the job has mode 0600");
	expect(strstr(output, name) != NULL, "at-submit", "at reports the job's name");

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
