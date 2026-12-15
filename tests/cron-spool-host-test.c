/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of which spool entries cron trusts (userland/base/cron/main.c):
 * a cron table or an at job is run only when it is a regular file reached
 * without a link, has one name, is writable by its owner alone, and is owned
 * by the user its name gives.  A cron table is also run only while its user
 * may use cron by the allow and deny lists; an at job is not checked against
 * them again.  It also checks that the daemon makes its spools private when
 * it starts, and leaves a link in a spool's place alone.  The daemon's own
 * pass over each spool is run
 * on directories made under BASE, and a job is seen to run by the output
 * file the daemon opens for it.  Run it as an ordinary user, not root.
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -Wno-format-truncation \
 *      -fsanitize=address,undefined \
 *      -I. tests/cron-spool-host-test.c -o build/tmp/cron-spool-host-test
 *   build/tmp/cron-spool-host-test build/tmp
 *
 * It prints one line a case and "cron-spool-host-test: PASS" at the end.
 * The directories it made are left under BASE.
 */

#include <stdarg.h>
#include <stdio.h>
#include <syslog.h>

/* The spools of the case being run, filled in before each pass. */
static char test_cron_spool[512];
static char test_at_spool[512];
static char test_output_spool[512];

/* The allow and deny lists of the case being run, in the case's directory. */
static char test_cron_allow[512];
static char test_cron_deny[512];

/* What the daemon logged since the case started. */
static int test_logged;
static char test_last_log[1024];

static void test_syslog(int priority, const char *format, ...);

#define CRON_SPOOL test_cron_spool
#define AT_SPOOL test_at_spool
#define OUTPUT_SPOOL test_output_spool
#define CRON_ALLOW test_cron_allow
#define CRON_DENY test_cron_deny
#define syslog test_syslog
#define main cron_main
#include "../userland/base/cron/main.c"
#undef main
#undef syslog
#include "../userland/base/common/allow.c"

/* The directory every case's spools are made under. */
static char test_base[512];

/* How many checks failed. */
static int test_failures;

static void case_begin(const char *name);
static void make_file(const char *path, const char *text, mode_t mode);
static int exists(const char *path);
static void expect(int condition, const char *name, const char *what);
static void test_uid_names(void);
static void test_cron_tables(void);
static void test_cron_repeat(void);
static void test_cron_lists(void);
static void test_at_jobs(void);
static void test_spool_prepare(void);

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

	/* Refuses to run without a base directory, or as root, where every owner would pass. */
	if (argc != 2) {
		fprintf(stderr, "usage: cron-spool-host-test BASE\n");
		return 2;
	}
	if (geteuid() == 0) {
		fprintf(stderr, "cron-spool-host-test: run it as an ordinary user\n");
		return 2;
	}

	/* Makes this run's own directory. */
	snprintf(pattern, sizeof(pattern), "%s/cron-spool-host-test.XXXXXX", argv[1]);
	made = mkdtemp(pattern);
	if (made == NULL) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(test_base, sizeof(test_base), "%s", made);

	/* Runs the cases. */
	test_uid_names();
	test_cron_tables();
	test_cron_repeat();
	test_cron_lists();
	test_at_jobs();
	test_spool_prepare();

	/* Reports the outcome. */
	if (test_failures != 0) {
		printf("cron-spool-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded. */
	printf("cron-spool-host-test: PASS\n");
	return 0;
}

/* Records a message the daemon logged. */
static void
test_syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;

	(void)priority;

	/* Keeps the text of the latest message and counts it. */
	va_start(arguments, format);
	vsnprintf(test_last_log, sizeof(test_last_log), format, arguments);
	va_end(arguments);
	test_logged++;
	printf("  log: %s\n", test_last_log);
}

/* Makes a case's spools and forgets what was logged. */
static void
case_begin(
	const char *name)
{
	char directory[512];

	/* Makes the case's directory and its three spools. */
	snprintf(directory, sizeof(directory), "%s/%s", test_base, name);
	(void)mkdir(directory, 0700);
	snprintf(test_cron_spool, sizeof(test_cron_spool), "%s/cron", directory);
	snprintf(test_at_spool, sizeof(test_at_spool), "%s/at", directory);
	snprintf(test_output_spool, sizeof(test_output_spool), "%s/output", directory);
	(void)mkdir(test_cron_spool, 0700);
	(void)mkdir(test_at_spool, 0700);
	(void)mkdir(test_output_spool, 0700);

	/*
	 * Names the case's lists and makes an empty deny list, which lets every
	 * user use cron; with neither list only root may.  The allow list is
	 * not made until a case asks for one.
	 */
	snprintf(test_cron_allow, sizeof(test_cron_allow), "%s/allow", directory);
	snprintf(test_cron_deny, sizeof(test_cron_deny), "%s/deny", directory);
	make_file(test_cron_deny, "", 0600);

	/* Starts the log afresh. */
	test_logged = 0;
	test_last_log[0] = '\0';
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

/* Checks which names are read as user IDs. */
static void
test_uid_names(void)
{
	static const struct {
		const char *text;
		int parsed;
		unsigned long uid;
	} cases[] = {
		{"0", 1, 0},
		{"1000", 1, 1000},
		{"4294967295", 1, 4294967295UL},
		{"4294967296", 0, 0},
		{"00", 0, 0},
		{"01000", 0, 0},
		{"+0", 0, 0},
		{"-0", 0, 0},
		{" 0", 0, 0},
		{"", 0, 0},
		{"x", 0, 0},
	};
	const char *end;
	uid_t uid;
	size_t index;
	int parsed;
	char what[128];

	printf("case uid-names\n");

	/* Reads each name. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		uid = 12345;
		parsed = spool_uid_parse(cases[index].text, &end, &uid);
		snprintf(what, sizeof(what), "\"%s\" parsed=%d", cases[index].text, parsed);
		if (cases[index].parsed) {
			expect(parsed && *end == '\0' && (unsigned long)uid == cases[index].uid, "uid-names", what);
		} else {
			expect(!parsed, "uid-names", what);
		}
	}
}

/* Checks which cron tables run. */
static void
test_cron_tables(void)
{
	char path[600], other[600], output[600], name[32];
	unsigned long me;
	time_t now;

	me = (unsigned long)getuid();
	snprintf(name, sizeof(name), "%lu", me);
	now = time(NULL);

	/* A table its user owns, private to the user, runs. */
	case_begin("cron-own");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	expect(exists(output), "cron-own", "the job ran");
	expect(test_logged == 0, "cron-own", "nothing was logged");

	/* A table readable by others but writable only by its owner runs. */
	case_begin("cron-own-0644");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0644);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	expect(exists(output), "cron-own-0644", "the job ran");

	/* A table named for root but owned by this user does not run. */
	case_begin("cron-wrong-owner");
	snprintf(path, sizeof(path), "%s/0", test_cron_spool);
	make_file(path, "* * * * * true\n", 0600);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.0.1", test_output_spool);
	expect(!exists(output), "cron-wrong-owner", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "not owned") != NULL, "cron-wrong-owner", "the refusal was logged");

	/* A link to the user's own table does not run. */
	case_begin("cron-symlink");
	snprintf(other, sizeof(other), "%s/../table", test_cron_spool);
	make_file(other, "* * * * * true\n", 0600);
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	(void)symlink(other, path);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	expect(!exists(output), "cron-symlink", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "not a regular") != NULL, "cron-symlink", "the refusal was logged");

	/* A table its group may write does not run. */
	case_begin("cron-group-writable");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0620);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	expect(!exists(output), "cron-group-writable", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "writable") != NULL, "cron-group-writable", "the refusal was logged");

	/* A table anyone may write does not run. */
	case_begin("cron-other-writable");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0602);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	expect(!exists(output), "cron-other-writable", "the job did not run");
	expect(test_logged == 1, "cron-other-writable", "the refusal was logged");

	/* A table with a second name does not run. */
	case_begin("cron-hard-link");
	snprintf(other, sizeof(other), "%s/../table", test_cron_spool);
	make_file(other, "* * * * * true\n", 0600);
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	(void)link(other, path);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	expect(!exists(output), "cron-hard-link", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "more than one link") != NULL, "cron-hard-link", "the refusal was logged");

	/* A pipe under a table's name is not opened, so the pass does not wait. */
	case_begin("cron-fifo");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	(void)mkfifo(path, 0600);
	run_periodic(now);
	expect(test_logged == 1 && strstr(test_last_log, "not a regular") != NULL, "cron-fifo", "the refusal was logged");

	/* A directory under a table's name is refused. */
	case_begin("cron-directory");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	(void)mkdir(path, 0700);
	run_periodic(now);
	expect(test_logged == 1, "cron-directory", "the refusal was logged");

	/* Names that only look like the user's ID are not read at all. */
	case_begin("cron-alias-names");
	snprintf(path, sizeof(path), "%s/0%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(path, sizeof(path), "%s/00", test_cron_spool);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(path, sizeof(path), "%s/+%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(path, sizeof(path), "%s/%s.tmp.1", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	run_periodic(now);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	expect(!exists(output), "cron-alias-names", "no job ran");
	snprintf(output, sizeof(output), "%s/cron.0.1", test_output_spool);
	expect(!exists(output), "cron-alias-names", "no job ran as root");
	expect(test_logged == 0, "cron-alias-names", "nothing was logged");
}

/* Checks that a refused table is logged once until it changes. */
static void
test_cron_repeat(void)
{
	char path[600];
	time_t now;

	now = time(NULL);

	/* Refuses the same table on three passes, then once more after a change. */
	case_begin("cron-repeat");
	snprintf(path, sizeof(path), "%s/0", test_cron_spool);
	make_file(path, "* * * * * true\n", 0600);
	run_periodic(now);
	run_periodic(now);
	run_periodic(now);
	expect(test_logged == 1, "cron-repeat", "logged once over three passes");
	sleep(1);
	(void)chmod(path, 0400);
	run_periodic(now);
	expect(test_logged == 2, "cron-repeat", "logged again after the file changed");
}

/* Checks that the allow and deny lists decide whether a table runs. */
static void
test_cron_lists(void)
{
	char path[600], output[600], name[32], line[64];
	struct passwd *account;
	unsigned long me;
	FILE *probe;
	time_t now;

	me = (unsigned long)getuid();
	snprintf(name, sizeof(name), "%lu", me);
	account = getpwuid(getuid());
	if (account == NULL) {
		printf("  FAIL cron-lists: the test user has no account\n");
		test_failures++;
		return;
	}
	now = time(NULL);

	/* A table whose user the deny list names does not run, and is logged once. */
	case_begin("cron-deny-self");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	snprintf(line, sizeof(line), "%s\n", account->pw_name);
	make_file(test_cron_deny, line, 0600);
	run_periodic(now);
	expect(!exists(output), "cron-deny-self", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "may not use cron") != NULL, "cron-deny-self", "the refusal was logged");
	run_periodic(now);
	expect(test_logged == 1, "cron-deny-self", "the next pass did not log it again");

	/* Emptying the deny list lets the same table run again. */
	make_file(test_cron_deny, "", 0600);
	run_periodic(now);
	expect(exists(output), "cron-deny-self", "the job ran once the deny list was emptied");

	/* An allow list that does not name the user keeps the table from running. */
	case_begin("cron-allow-other");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	make_file(test_cron_allow, "nobody-at-all\n", 0600);
	run_periodic(now);
	expect(!exists(output), "cron-allow-other", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "may not use cron") != NULL, "cron-allow-other", "the refusal was logged");

	/* An allow list that names the user lets the table run. */
	case_begin("cron-allow-self");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	snprintf(line, sizeof(line), "%s\n", account->pw_name);
	make_file(test_cron_allow, line, 0600);
	run_periodic(now);
	expect(exists(output), "cron-allow-self", "the job ran");
	expect(test_logged == 0, "cron-allow-self", "nothing was logged");

	/* With neither list only root may use cron. */
	case_begin("cron-no-lists");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	snprintf(test_cron_deny, sizeof(test_cron_deny), "%s/absent", test_base);
	run_periodic(now);
	expect(!exists(output), "cron-no-lists", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "may not use cron") != NULL, "cron-no-lists", "the refusal was logged");

	/* A deny list that cannot be read keeps the table from running. */
	case_begin("cron-deny-unreadable");
	snprintf(path, sizeof(path), "%s/%s", test_cron_spool, name);
	make_file(path, "* * * * * true\n", 0600);
	snprintf(output, sizeof(output), "%s/cron.%s.1", test_output_spool, name);
	(void)chmod(test_cron_deny, 0000);
	probe = fopen(test_cron_deny, "r");
	if (probe != NULL) {
		/* Whoever can read it whatever its mode (root) cannot show the case. */
		fclose(probe);
		printf("  skip cron-deny-unreadable: the list is readable\n");
		return;
	}
	run_periodic(now);
	expect(!exists(output), "cron-deny-unreadable", "the job did not run");
	expect(test_logged == 1, "cron-deny-unreadable", "the refusal was logged");
}

/* Checks which at jobs run, and that every due one is removed. */
static void
test_at_jobs(void)
{
	char path[600], other[600], output[600], name[128], future[128];
	unsigned long me;
	time_t now;
	struct stat status;
	int error;

	me = (unsigned long)getuid();
	now = time(NULL);

	/* A due job its submitter owns runs and is removed. */
	case_begin("at-own");
	snprintf(name, sizeof(name), "%lld.%lu.1.a", (long long)now - 10, me);
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, name);
	make_file(path, "# at job\ntrue\n", 0600);
	run_at_jobs(now);
	snprintf(output, sizeof(output), "%s/%s", test_output_spool, name);
	expect(exists(output), "at-own", "the job ran");
	expect(!exists(path), "at-own", "the job was removed");
	snprintf(path, sizeof(path), "%s/%s.run", test_at_spool, name);
	expect(!exists(path), "at-own", "no claimed job was left");
	expect(test_logged == 0, "at-own", "nothing was logged");

	/* A job not yet due stays and does not run. */
	case_begin("at-future");
	snprintf(future, sizeof(future), "%lld.%lu.1.a", (long long)now + 3600, me);
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, future);
	make_file(path, "true\n", 0600);
	run_at_jobs(now);
	snprintf(output, sizeof(output), "%s/%s", test_output_spool, future);
	expect(!exists(output), "at-future", "the job did not run");
	expect(exists(path), "at-future", "the job stays");

	/* A job named for root but owned by this user does not run, and is removed. */
	case_begin("at-wrong-owner");
	snprintf(name, sizeof(name), "%lld.0.1.a", (long long)now - 10);
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, name);
	make_file(path, "true\n", 0600);
	run_at_jobs(now);
	snprintf(output, sizeof(output), "%s/%s", test_output_spool, name);
	expect(!exists(output), "at-wrong-owner", "the job did not run");
	expect(!exists(path), "at-wrong-owner", "the job was removed");
	expect(test_logged == 1 && strstr(test_last_log, "not owned") != NULL, "at-wrong-owner", "the refusal was logged");

	/* A link to a file does not run, and only the link is removed. */
	case_begin("at-symlink");
	snprintf(other, sizeof(other), "%s/../job", test_at_spool);
	make_file(other, "true\n", 0600);
	snprintf(name, sizeof(name), "%lld.%lu.1.a", (long long)now - 10, me);
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, name);
	(void)symlink(other, path);
	run_at_jobs(now);
	snprintf(output, sizeof(output), "%s/%s", test_output_spool, name);
	expect(!exists(output), "at-symlink", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "not a regular") != NULL, "at-symlink", "the refusal was logged");
	expect(exists(other), "at-symlink", "the linked file stays");

	/* A job with a second name does not run, and the other name keeps the file. */
	case_begin("at-hard-link");
	snprintf(other, sizeof(other), "%s/../job", test_at_spool);
	make_file(other, "true\n", 0600);
	snprintf(name, sizeof(name), "%lld.%lu.1.a", (long long)now - 10, me);
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, name);
	(void)link(other, path);
	run_at_jobs(now);
	snprintf(output, sizeof(output), "%s/%s", test_output_spool, name);
	expect(!exists(output), "at-hard-link", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "more than one link") != NULL, "at-hard-link", "the refusal was logged");
	error = stat(other, &status);
	expect(error == 0 && status.st_nlink == 1, "at-hard-link", "the other name keeps the file");

	/* A job its group may write does not run. */
	case_begin("at-group-writable");
	snprintf(name, sizeof(name), "%lld.%lu.1.a", (long long)now - 10, me);
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, name);
	make_file(path, "true\n", 0660);
	run_at_jobs(now);
	snprintf(output, sizeof(output), "%s/%s", test_output_spool, name);
	expect(!exists(output), "at-group-writable", "the job did not run");
	expect(test_logged == 1 && strstr(test_last_log, "writable") != NULL, "at-group-writable", "the refusal was logged");

	/* Names that are not a job's are left alone, a claimed one included. */
	case_begin("at-not-jobs");
	snprintf(name, sizeof(name), "%lld.%lu.1.a.run", (long long)now - 10, me);
	snprintf(path, sizeof(path), "%s/%s", test_at_spool, name);
	make_file(path, "true\n", 0600);
	snprintf(other, sizeof(other), "%s/%lld.%lu.1.ab", test_at_spool, (long long)now - 10, me);
	make_file(other, "true\n", 0600);
	run_at_jobs(now);
	expect(exists(path), "at-not-jobs", "a claimed job stays");
	expect(exists(other), "at-not-jobs", "a name with a long queue stays");
	expect(test_logged == 0, "at-not-jobs", "nothing was logged");
}

/* Checks that the spools are made private, and that a link in their place is not followed. */
static void
test_spool_prepare(void)
{
	char missing[600], link[600], target[600];
	struct stat status;
	int error;

	case_begin("spool-prepare");

	/* Closes a spool left open to everyone. */
	(void)chmod(test_cron_spool, 01777);
	spool_prepare(test_cron_spool);
	error = stat(test_cron_spool, &status);
	expect(error == 0 && (status.st_mode & 07777) == 0700, "spool-prepare", "a 1777 spool becomes 0700");
	expect(error == 0 && status.st_uid == geteuid(), "spool-prepare", "the spool is the daemon's");
	expect(test_logged == 0, "spool-prepare", "nothing was logged");

	/* Makes a spool that is missing. */
	snprintf(missing, sizeof(missing), "%s/spool-prepare/missing", test_base);
	spool_prepare(missing);
	error = stat(missing, &status);
	expect(error == 0 && S_ISDIR(status.st_mode) && (status.st_mode & 07777) == 0700, "spool-prepare", "a missing spool is made 0700");

	/* Leaves a link in the spool's place, and what it points at, alone. */
	snprintf(target, sizeof(target), "%s/spool-prepare/elsewhere", test_base);
	snprintf(link, sizeof(link), "%s/spool-prepare/link", test_base);
	(void)mkdir(target, 0755);
	(void)chmod(target, 0755);
	(void)symlink(target, link);
	spool_prepare(link);
	error = stat(target, &status);
	expect(error == 0 && (status.st_mode & 07777) == 0755, "spool-prepare", "a link's target keeps its mode");
	expect(test_logged == 1, "spool-prepare", "the link is logged once");
}
