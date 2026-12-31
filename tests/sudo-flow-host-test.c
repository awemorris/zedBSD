/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the run of sudo from its command line to the exec of the
 * command: the order of its steps, the target, the finding of the command, the
 * caller's account and password, and the lines of the log.  The real main
 * (renamed sudo_main), authenticate, command, account core and password check
 * run; the account files, the clock of pauses, the terminal, the log, the
 * process (process.c), the security key (passkey.c) and the exec are this
 * file's, which note each step in
 * turn.  The expected values are worked out from the rules.
 *
 *   sudo-flow-host-test WORKDIR
 *
 * Built by tests/sudo-host-test.sh with tests' stand-in header.
 */

#include "userland/base/common/account.h"
#include "userland/base/login/verify.h"
#include "userland/base/sudo/sudo.h"

#include <crypt.h>
#include <dirent.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <readpassphrase.h>
#include <shadow.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)
#define CHECK_TEXT(actual, expected) check_text((actual), (expected), __LINE__)
#define RUN(...) run_sudo((char *)"sudo", __VA_ARGS__, (char *)NULL)

/* The most lines of the log, answers of the prompt and arguments kept of one run. */
#define TEST_LOGS	16
#define TEST_WORDS	64

int sudo_main(int argc, char **argv);

/* The group file groups_read reads, and where and whose the memory of authentications is. */
const char *sudo_test_group_file = "/nonexistent/group";
const char *sudo_test_memory = "/nonexistent/memory";
uid_t sudo_test_owner;

/* The file of rules (none, until a test writes one) and the program that may repair it. */
const char *sudo_test_sudoers = "/nonexistent/sudoers";
const char *sudo_test_repair = "/nonexistent/visudo";

static int checks;
static int failures;
static const char *work;

/* What the stand-ins answer. */
static uid_t test_uid;
static gid_t test_gid;
static int test_prepare_error;
static int test_passwd_error;
static int test_wheel_error;
static const char *test_shadow_hash;
static long test_shadow_expire;
static int test_shadow_present;
static int test_shadow_error;
static const char *test_answers[4];	/* NULL: the prompt is given up with test_answer_errno */
static int test_answer_errno;
static pid_t test_fork_result;
static int test_chdir_error;
static int test_setpgid_error;
static int test_become_error;
static uid_t test_effective;
static uint32_t test_terminal;
static pid_t test_session;		/* with a terminal, 0: nothing is remembered */
static pid_t test_parent;		/* without one, 0: nothing is remembered */
static long test_clock;			/* the monotonic clock, seconds */
static int test_clock_fails;
static int test_clock_reads;		/* how often the clock was read */
static int test_forget_at_read;		/* the read at which the session's record is removed, 0: none */
static int test_terminal_error;
static int test_wheel_empty;
static int test_passkey_result;	/* what passkey_authenticate comes to */
static int test_passkey_calls;
static int test_passkey_password;	/* what the last call said of the caller's password */
static int test_passkey_from_stdin;	/* and of standard input */
static char *test_environment_of_caller[] = { "TERM=xterm", "SECRET=1", "HOME=/home/caller", NULL };

/* What the run did. */
static char events[2048];
static char logs[TEST_LOGS][1024];
static int log_count;
static int answer_index;
static char prompt_seen[512];
static int prompt_flags;
static int prompt_ignored;
static char exec_path[4096];
static char exec_argv[2048];
static char exec_environment[8192];
static struct sudo_target became;
static gid_t became_groups[8];
static char output[8192];
static char errors[8192];

static char hash_of_secret[128];

static void check(int good, int line, const char *text);
static void check_text(const char *actual, const char *expected, int line);
static void event(const char *format, ...);
static int run_sudo(char *name, ...);
static void reset(void);
static void read_file(const char *path, char *text, size_t size);
static void write_file(const char *path, const char *text, size_t length, mode_t mode);
static const char *directory_of(const char *path);
static const char *expected_log(const char *format, ...);
static void test_success(void);
static void test_password(void);
static void test_account(void);
static void test_targets(void);
static void test_commands(void);
static void test_shells(void);
static void test_others(void);
static void test_hidden(void);
static void test_memory(void);
static void memory_clear(void);
static int memory_has(long session);
static int memory_has_name(const char *name);
static void test_memory_parent(void);
static void test_passkey(void);
static void test_passwordless(void);
static void test_rules_settings(void);
static void test_command_find(void);
static void test_account_core(void);
static void test_rules(void);
static void test_rules_password(void);
static void test_rules_broken(void);
static void rules_write(const char *text);
static void rules_remove(void);

int
main(int argc, char **argv)
{
	char path[4096];
	const char *group = "root:x:0:\nwheel:x:10:kei\nvideo:x:44:kei\nkei:x:1000:\n";
	const char *hash;

	if (argc != 2) {
		fprintf(stderr, "usage: sudo-flow-host-test WORKDIR\n");
		return 2;
	}
	work = argv[1];
	(void)snprintf(path, sizeof(path), "%s/flow-group", work);
	write_file(path, group, strlen(group), 0644);
	sudo_test_group_file = strdup(path);
	hash = crypt("secret", "$6$abcdefgh$");
	if (hash == NULL) {
		printf("sudo-flow-host-test: FAIL (no crypt)\n");
		return 2;
	}
	(void)snprintf(hash_of_secret, sizeof(hash_of_secret), "%s", hash);
	(void)snprintf(path, sizeof(path), "%s/flow-memory", work);
	sudo_test_memory = strdup(path);
	sudo_test_owner = getuid();
	memory_clear();
	test_success();
	test_password();
	test_account();
	test_targets();
	test_commands();
	test_shells();
	test_others();
	test_hidden();
	test_memory();
	test_memory_parent();
	test_passkey();
	test_passwordless();
	test_command_find();
	test_account_core();
	test_rules();
	test_rules_password();
	test_rules_settings();
	test_rules_broken();
	printf("sudo-flow-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("sudo-flow-host-test: FAIL\n");
		return 1;
	}
	printf("sudo-flow-host-test: PASS\n");
	return 0;
}

/* Counts a check, and says where it failed. */
static void
check(int good, int line, const char *text)
{
	checks++;
	if (!good) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
		printf("  events: %s\n  errors: %s\n", events, errors);
	}
}

/* Counts a comparison of texts, and shows both when they differ. */
static void
check_text(const char *actual, const char *expected, int line)
{
	checks++;
	if (actual == NULL || strcmp(actual, expected) != 0) {
		failures++;
		printf("FAIL line %d: got '%s', expected '%s'\n", line, actual == NULL ? "(null)" : actual, expected);
	}
}

/* Adds a step to the list of the run's, a ';' between. */
static void
event(const char *format, ...)
{
	va_list list;
	size_t used;

	used = strlen(events);
	if (used != 0U && used + 1U < sizeof(events)) {
		events[used++] = ';';
		events[used] = '\0';
	}
	va_start(list, format);
	(void)vsnprintf(events + used, sizeof(events) - used, format, list);
	va_end(list);
}

/* As kei with the right shadow line, and nothing done yet. */
static void
reset(void)
{
	test_uid = 1000;
	test_gid = 1000;
	test_prepare_error = 0;
	test_passwd_error = 0;
	test_wheel_error = 0;
	test_shadow_hash = hash_of_secret;
	test_shadow_expire = -1;
	test_shadow_present = 1;
	test_shadow_error = 0;
	test_answers[0] = "secret";
	test_answers[1] = "secret";
	test_answers[2] = "secret";
	test_answers[3] = NULL;
	test_answer_errno = EINTR;
	test_fork_result = 0;
	test_chdir_error = 0;
	test_setpgid_error = 0;
	test_become_error = 0;
	test_effective = 1000;
	test_terminal = 0x8801U;
	test_session = 0;
	test_parent = 0;
	test_clock = 1000;
	test_clock_fails = 0;
	test_clock_reads = 0;
	test_forget_at_read = 0;
	test_terminal_error = 0;
	test_wheel_empty = 0;
	test_passkey_result = PASSKEY_SIGNED;
	test_passkey_calls = 0;
	test_passkey_password = -1;
	test_passkey_from_stdin = -1;
}

/* Runs "sudo word..." (ended by NULL), keeping what it wrote and did. */
static int
run_sudo(char *name, ...)
{
	static char *arguments[TEST_WORDS];
	char out_path[4096];
	char error_path[4096];
	va_list list;
	char *word;
	int saved_out;
	int saved_error;
	int count;
	int status;

	events[0] = '\0';
	log_count = 0;
	answer_index = 0;
	prompt_seen[0] = '\0';
	exec_path[0] = '\0';
	exec_argv[0] = '\0';
	exec_environment[0] = '\0';
	memset(&became, 0, sizeof(became));
	arguments[0] = name;
	count = 1;
	va_start(list, name);
	while ((word = va_arg(list, char *)) != NULL)
		arguments[count++] = word;
	va_end(list);
	arguments[count] = NULL;

	(void)snprintf(out_path, sizeof(out_path), "%s/flow-out", work);
	(void)snprintf(error_path, sizeof(error_path), "%s/flow-error", work);
	(void)fflush(stdout);
	saved_out = dup(1);
	saved_error = dup(2);
	if (freopen(out_path, "w", stdout) == NULL || freopen(error_path, "w", stderr) == NULL)
		exit(2);
	status = sudo_main(count, arguments);
	(void)fflush(stdout);
	(void)fflush(stderr);
	(void)dup2(saved_out, 1);
	(void)dup2(saved_error, 2);
	(void)close(saved_out);
	(void)close(saved_error);
	read_file(out_path, output, sizeof(output));
	read_file(error_path, errors, sizeof(errors));
	return status;
}

static void
read_file(const char *path, char *text, size_t size)
{
	FILE *file;
	size_t length;

	text[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return;
	length = fread(text, 1U, size - 1U, file);
	text[length] = '\0';
	(void)fclose(file);
}

static void
write_file(const char *path, const char *text, size_t length, mode_t mode)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL || fwrite(text, 1U, length, file) != length || fclose(file) != 0 || chmod(path, mode) != 0) {
		fprintf(stderr, "cannot write %s\n", path);
		exit(2);
	}
}

/* The canonical directory of a path the system has, then its name. */
static const char *
directory_of(const char *path)
{
	static char result[4][4096];
	static int turn;
	char directory[4096];
	char resolved[4096];
	const char *name;

	turn = (turn + 1) % 4;
	name = strrchr(path, '/');
	(void)snprintf(directory, sizeof(directory), "%.*s", (int)(name - path), path);
	if (realpath(directory, resolved) == NULL)
		exit(2);
	(void)snprintf(result[turn], sizeof(result[turn]), "%s%s", resolved, name);
	return result[turn];
}

/* "NAME : ... ; TTY=/dev/pts/7 ; PWD=CWD ; " then the rest, from format "%s" of who and refusal. */
static const char *
expected_log(const char *format, ...)
{
	static char result[4][2048];
	static int turn;
	char cwd[1024];
	char rest[1024];
	const char *bar;
	va_list list;

	turn = (turn + 1) % 4;
	va_start(list, format);
	(void)vsnprintf(rest, sizeof(rest), format, list);
	va_end(list);
	if (getcwd(cwd, sizeof(cwd)) == NULL)
		exit(2);

	/* The format is "HEAD|TAIL": the fixed middle goes between. */
	bar = strchr(rest, '|');
	(void)snprintf(result[turn], sizeof(result[turn]), "%.*sTTY=/dev/pts/7 ; PWD=%s ; %s", (int)(bar - rest), rest, cwd, bar + 1);
	return result[turn];
}

/* A run that goes through. */
static void
test_success(void)
{
	const char *truth;
	char expected[4096];

	truth = directory_of("/bin/true");
	reset();
	CHECK(RUN("-S", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;become;closelog;before;exec");
	CHECK(log_count == 1);
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=password ; COMMAND=%s", truth));
	CHECK_TEXT(prompt_seen, "[sudo] password for kei: ");
	CHECK(prompt_flags == (RPP_ECHO_OFF | RPP_STDIN));
	CHECK(prompt_ignored == 1);
	CHECK_TEXT(exec_path, truth);
	CHECK_TEXT(exec_argv, "true");
	(void)snprintf(expected, sizeof(expected),
	    "TERM=xterm\nHOME=/root\nSHELL=/bin/sh\nUSER=root\nLOGNAME=root\nPATH=%s\n"
	    "SUDO_USER=kei\nSUDO_UID=1000\nSUDO_GID=1000\nSUDO_COMMAND=%s\n", ACCOUNT_SECURE_PATH, truth);
	CHECK_TEXT(exec_environment, expected);
	CHECK(became.uid == 0 && became.gid == 0 && became.group_count == 1U && became_groups[0] == 0);

	/* The signals of the prompt are as before after it. */
	{
		struct sigaction now;

		(void)sigaction(SIGINT, NULL, &now);
		CHECK(now.sa_handler == SIG_DFL);
	}

	/* -p, its sequences; an empty prompt is no prompt. */
	CHECK(RUN("-p", "%u@%h:%U %H>", "true") == 1);
	CHECK_TEXT(prompt_seen, "kei@host1:root host1.example.org>");
	CHECK(prompt_flags == (RPP_ECHO_OFF | RPP_REQUIRE_TTY));
	CHECK(RUN("-p", "", "true") == 1);
	CHECK_TEXT(prompt_seen, "");

	/* root is not asked and reads no shadow line. */
	test_uid = 0;
	test_gid = 0;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;log;become;closelog;before;exec");
	CHECK_TEXT(logs[0], expected_log("root : |USER=root ; METHOD=none ; COMMAND=%s", truth));
}

/* Passwords. */
static void
test_password(void)
{
	const char *truth;
	const char *wrong;
	const char *none;

	truth = directory_of("/bin/true");
	wrong = expected_log("kei : refused (wrong password) ; |USER=root ; COMMAND=%s", truth);
	none = expected_log("kei : refused (no password given) ; |USER=root ; COMMAND=%s", truth);

	/* Three wrong ones on the terminal, each logged before its pause; nothing runs. */
	reset();
	test_answers[0] = "a";
	test_answers[1] = "b";
	test_answers[2] = "c";
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;sleep 2;prompt;shadow;log;sleep 2;prompt;shadow;log;sleep 2");
	CHECK(log_count == 3);
	CHECK_TEXT(logs[0], wrong);
	CHECK_TEXT(logs[2], wrong);
	CHECK_TEXT(errors, "Sorry, try again.\nSorry, try again.\nsudo: authentication failed\n");

	/* The second is right. */
	test_answers[1] = "secret";
	CHECK(RUN("true") == 1);
	CHECK(log_count == 2 && strstr(logs[1], "METHOD=password") != NULL);

	/* -S tries once. */
	test_answers[0] = "a";
	CHECK(RUN("-S", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;sleep 2");
	CHECK_TEXT(errors, "sudo: authentication failed\n");

	/* An empty answer (or the end of the input) is no password. */
	test_answers[0] = "";
	CHECK(RUN("-S", "true") == 1);
	CHECK(log_count == 1);
	CHECK_TEXT(logs[0], none);

	/* Given up with a signal: once, logged, no more tries. */
	test_answers[0] = NULL;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;log");
	CHECK_TEXT(logs[0], none);

	/* No terminal. */
	test_answer_errno = ENOTTY;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(errors, "sudo: a terminal is required to read the password; use -S to read it from standard input\n");
	CHECK_TEXT(logs[0], none);

	/* -n asks nothing. */
	reset();
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK_TEXT(logs[0], expected_log("kei : refused (password required) ; |USER=root ; COMMAND=%s", truth));
	CHECK_TEXT(errors, "sudo: a password is required\n");

	/* An empty stored password takes the empty one. */
	test_shadow_hash = "";
	test_answers[0] = "";
	CHECK(RUN("-S", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);
}

/* The caller's account. */
static void
test_account(void)
{
	const char *truth;
	const char *refused;
	long today;

	truth = directory_of("/bin/true");
	refused = expected_log("kei : refused (account locked or expired) ; |USER=root ; COMMAND=%s", truth);
	today = (long)(time(NULL) / 86400);

	/* Expired today or before, locked, or without a line: refused before any prompt. */
	reset();
	test_shadow_expire = today;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK_TEXT(logs[0], refused);
	CHECK_TEXT(errors, "sudo: the account is locked or has expired\n");
	test_shadow_expire = -1;
	test_shadow_hash = "!$6$x";
	CHECK(RUN("true") == 1);
	CHECK_TEXT(logs[0], refused);
	test_shadow_hash = "*";
	CHECK(RUN("true") == 1);
	CHECK_TEXT(logs[0], refused);
	reset();
	test_shadow_present = 0;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK_TEXT(logs[0], refused);

	/* Tomorrow is not yet. */
	reset();
	test_shadow_expire = today + 1;
	CHECK(RUN("true") == 1);
	CHECK(strstr(events, "exec") != NULL);

	/* A shadow file that cannot be read refuses, and says so. */
	reset();
	test_shadow_error = EIO;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK(strstr(logs[0], "refused (account files unreadable: Input/output error)") != NULL);
	CHECK_TEXT(errors, "sudo: cannot read the account files: Input/output error\n");

	/* So does a passwd file, and the wheel group. */
	reset();
	test_passwd_error = EIO;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;log");
	CHECK(strncmp(logs[0], "#1000 : refused (account files unreadable: ", 43) == 0);
	reset();
	test_wheel_error = EMFILE;
	CHECK(RUN("true") == 1);
	CHECK(strstr(logs[0], "refused (account files unreadable: ") != NULL && strstr(events, "prompt") == NULL);

	/* Not in wheel: the log before the pause, and no password. */
	reset();
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	CHECK_TEXT(logs[0], expected_log("guest : refused (not in wheel) ; |USER=root ; COMMAND=%s", truth));
	CHECK_TEXT(errors, "sudo: guest is not in the wheel group; this is logged\n");

	/* A user ID nobody has. */
	reset();
	test_uid = 7777;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(errors, "sudo: who are you?\n");
}

/* -u and -g. */
static void
test_targets(void)
{
	static const char *const unknown[] = { "nobody-x", "#4294967295", "#4294967296", "#", "#-1", "#+1", "# 1", "#1 ",
		"#99999999999999999999", "" };
	char expected[256];
	char file_path[4096];
	char *big;
	size_t index;
	const char *truth;

	truth = directory_of("/bin/true");

	/* Unknown users: told before any password, USER=? in the log. */
	for (index = 0; index < sizeof(unknown) / sizeof(unknown[0]); index++) {
		reset();
		CHECK(RUN("-u", (char *)unknown[index], "true") == 1);
		CHECK_TEXT(events, "prepare;openlog;shadow;log");
		CHECK_TEXT(logs[0], expected_log("kei : refused (unknown target user) ; |USER=?"));
		(void)snprintf(expected, sizeof(expected), "sudo: unknown user %s\n", unknown[index]);
		CHECK_TEXT(errors, expected);
	}
	reset();
	CHECK(RUN("-u", "a\nb", "true") == 1);
	CHECK_TEXT(errors, "sudo: unknown user a\\012b\n");

	/* "#UID" up to 4294967294, leading zeros allowed. */
	reset();
	CHECK(RUN("-u", "#4294967294", "true") == 1);
	CHECK(became.uid == (uid_t)4294967294U && became.gid == 2000);
	reset();
	CHECK(RUN("-u", "#0001000", "true") == 1);
	CHECK(became.uid == 1000);
	CHECK(became.group_count == 3U && became_groups[0] == 1000 && became_groups[1] == 10 && became_groups[2] == 44);
	CHECK(strstr(exec_environment, "HOME=/home/kei\n") != NULL);

	/* -g alone keeps the caller; the group becomes the primary, the own one stays among the others. */
	reset();
	CHECK(RUN("-g", "video", "true") == 1);
	CHECK(became.uid == 1000 && became.gid == 44);
	CHECK(became.group_count == 3U && became_groups[0] == 1000);
	CHECK_TEXT(logs[0], expected_log("kei : |USER=kei ; GROUP=video ; METHOD=password ; COMMAND=%s", truth));
	reset();
	CHECK(RUN("-g", "#44", "-u", "root", "true") == 1);
	CHECK(became.uid == 0 && became.gid == 44);
	CHECK(strstr(logs[0], "USER=root ; GROUP=video ; ") != NULL);
	reset();
	CHECK(RUN("-g", "nogroup", "true") == 1);
	CHECK_TEXT(errors, "sudo: unknown group nogroup\n");
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK(log_count == 1);
	CHECK_TEXT(logs[0], expected_log("kei : refused (unknown target group) ; |USER=kei"));
	CHECK(RUN("-u", "root", "-g", "#4294967295", "true") == 1);
	CHECK_TEXT(errors, "sudo: unknown group #4294967295\n");
	CHECK_TEXT(logs[0], expected_log("kei : refused (unknown target group) ; |USER=root"));

	/* A group file too large to read whole refuses. */
	big = malloc(SUDO_GROUPS_FILE_MAX);
	if (big == NULL)
		exit(2);
	memset(big, '#', SUDO_GROUPS_FILE_MAX);
	(void)snprintf(file_path, sizeof(file_path), "%s/flow-group-large", work);
	write_file(file_path, big, SUDO_GROUPS_FILE_MAX, 0644);
	free(big);
	{
		const char *saved = sudo_test_group_file;

		reset();
		sudo_test_group_file = file_path;
		CHECK(RUN("true") == 1);
		CHECK_TEXT(events, "prepare;openlog;log");
		CHECK_TEXT(errors, "sudo: cannot read the account files: /etc/group is larger than 64 KiB\n");
		sudo_test_group_file = saved;
	}
}

/* Commands. */
static void
test_commands(void)
{
	const char *truth;
	char expected[4096];

	truth = directory_of("/bin/true");

	/* Not found: logged as a refusal, then said; no password and no pause. */
	reset();
	CHECK(RUN("no-such-command-here", "x") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK_TEXT(errors, "sudo: no-such-command-here: command not found\n");
	CHECK(log_count == 1);
	CHECK_TEXT(logs[0], expected_log("kei : refused (command not found) ; |USER=root ; COMMAND=no-such-command-here x"));

	/* The typed word is argv[0]; the path found is run and logged, its arguments escaped. */
	reset();
	CHECK(RUN("true", "a b", "", "x;y") == 1);
	CHECK_TEXT(exec_argv, "true\na b\n\nx;y");
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=password ; COMMAND=%s a\\040b '' x;y", truth));
	(void)snprintf(expected, sizeof(expected), "SUDO_COMMAND=%s a b  x;y\n", truth);
	CHECK(strstr(exec_environment, expected) != NULL);

	/* Variables: their names in the log; any may be set. */
	reset();
	CHECK(RUN("A=1", "B=x y", "true") == 1);
	CHECK(strstr(exec_environment, "A=1\nB=x y\nSUDO_USER=kei\n") != NULL);
	CHECK(strstr(logs[0], "USER=root ; ENV=A B ; METHOD=password ; COMMAND=") != NULL);
	reset();
	CHECK(RUN("LD_PRELOAD=x", "true") == 1);
	CHECK(strstr(exec_environment, "LD_PRELOAD=x\nSUDO_USER=kei\n") != NULL);
	CHECK(strstr(logs[0], "ENV=LD_PRELOAD ;") != NULL);

	/* -E keeps the caller's, home too; -H asks for the target's home and -i for a new start. */
	reset();
	CHECK(RUN("-E", "true") == 1);
	CHECK(strstr(exec_environment, "SECRET=1\n") != NULL && strstr(exec_environment, "HOME=/home/caller\n") != NULL);
	reset();
	CHECK(RUN("-E", "-H", "true") == 1);
	CHECK(strstr(exec_environment, "SECRET=1\n") != NULL && strstr(exec_environment, "HOME=/root\n") != NULL);
	reset();
	CHECK(RUN("-E", "-i", "true") == 1);
	CHECK(strstr(exec_environment, "SECRET=1\n") == NULL && strstr(exec_environment, "HOME=/root\n") != NULL);

	/* -l tells and runs nothing: the rule, or the command as it would be run. */
	reset();
	CHECK(RUN("-l") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow");
	CHECK_TEXT(output, "User kei may run the following commands on host1.example.org:\n    (ALL : ALL) ALL\n");
	reset();
	CHECK(RUN("-l", "true", "a\033", "b c") == 0);
	(void)snprintf(expected, sizeof(expected), "%s a\\033 b c\n", truth);
	CHECK_TEXT(output, expected);
	reset();
	CHECK(RUN("-l", "-n") == 1);
	CHECK_TEXT(errors, "sudo: a password is required\n");

	/* -b: the parent is done; the child runs. */
	reset();
	test_fork_result = 100;
	CHECK(RUN("-b", "true") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;fork");
	test_fork_result = 0;
	CHECK(RUN("-b", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;fork;setpgid;become;closelog;before;exec");
	test_setpgid_error = EPERM;
	CHECK(RUN("-b", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;fork;setpgid");
	CHECK_TEXT(errors, "sudo: cannot run in the background: Operation not permitted\n");

	/* A change of identity that fails runs nothing. */
	reset();
	test_become_error = EPERM;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;become");
	CHECK_TEXT(errors, "sudo: cannot become the target user: Operation not permitted\n");
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("-i") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;become");
}

/* -s and -i. */
static void
test_shells(void)
{
	/* The target's shell, without a command. */
	reset();
	CHECK(RUN("-s") == 1);
	CHECK_TEXT(exec_path, "/bin/sh");
	CHECK_TEXT(exec_argv, "sh");
	CHECK(strstr(logs[0], "COMMAND=/bin/sh") != NULL);

	/* A login shell in the home, or in "/". */
	CHECK(RUN("-i") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;become;chdir /root;closelog;before;exec");
	CHECK_TEXT(exec_argv, "-sh");
	test_chdir_error = 1;
	CHECK(RUN("-i") == 1);
	CHECK(strstr(events, "chdir /root;chdir /;") != NULL);

	/* A command given to the shell with -c, quoted. */
	reset();
	CHECK(RUN("-s", "echo", "a b") == 1);
	CHECK_TEXT(exec_argv, "sh\n-c\necho a\\ b");
	CHECK(strstr(logs[0], "COMMAND=/bin/sh -c echo\\040a\\134\\040b") != NULL);
	CHECK(strstr(exec_environment, "SUDO_COMMAND=/bin/sh -c echo a\\ b\n") != NULL);
	CHECK(RUN("-i", "pwd") == 1);
	CHECK_TEXT(exec_argv, "-sh\n-c\npwd");

	/* A user's empty shell is /bin/sh; a relative one is refused. */
	reset();
	CHECK(RUN("-u", "guest", "-s") == 1);
	CHECK_TEXT(exec_path, "/bin/sh");
	CHECK(RUN("-u", "rel", "-s") == 1);
	CHECK_TEXT(errors, "sudo: the shell of rel is not an absolute path\n");
	CHECK(log_count == 1 && strstr(logs[0], "kei : refused (the shell of rel is not an absolute path) ; ") != NULL);
	CHECK(strstr(logs[0], "USER=rel ; COMMAND=sh") != NULL);
}

/* What needs no run. */
static void
test_others(void)
{
	reset();
	CHECK(RUN("-h") == 0);
	CHECK(strncmp(output, "usage: sudo ", 12) == 0 && errors[0] == '\0');
	CHECK(RUN("-V") == 0);
	CHECK(strncmp(output, "sudo (zedBSD) ", 14) == 0);
	CHECK(RUN("-A") == 2);
	CHECK(strncmp(errors, "sudo: unknown option -- A\nusage: sudo ", 38) == 0);
	CHECK(RUN("-K", "true") == 2);
	CHECK(strncmp(errors, "sudo: -K and a command cannot be used together\nusage: sudo ", 56) == 0);
	CHECK(RUN("-b") == 2);
	CHECK(strncmp(errors, "usage: sudo ", 12) == 0);
	CHECK(log_count == 0);
	test_prepare_error = EPERM;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(errors, "sudo: not installed set-user-ID root\n");
	CHECK_TEXT(events, "prepare");
	test_effective = 0;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(errors, "sudo: cannot set up a safe environment: Operation not permitted\n");
	test_prepare_error = EINVAL;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(errors, "sudo: cannot set up a safe environment: Invalid argument\n");
}

/* Someone outside wheel cannot tell whether a command is there: the same words, log, pause and status. */
static void
test_hidden(void)
{
	char directory[4096];
	char tool[4096];
	char absent[4096];
	const char *words[5];
	const char *refusal = "sudo: guest is not in the wheel group; this is logged\n";
	const char *steps = "prepare;openlog;shadow;log;sleep 2";
	size_t index;

	/* A command in a directory only root may search, and names that are not there. */
	(void)snprintf(directory, sizeof(directory), "%s/hidden", work);
	(void)mkdir(directory, 0755);
	(void)snprintf(tool, sizeof(tool), "%s/hidden/tool", work);
	(void)chmod(directory, 0755);
	write_file(tool, "x", 1U, 0755);
	(void)chmod(directory, 0);
	(void)snprintf(absent, sizeof(absent), "%s/absent-directory/tool", work);
	words[0] = "true";
	words[1] = "no-such-command-here";
	words[2] = tool;
	words[3] = absent;
	words[4] = "./relative/nothing";

	/* Each of them, run and asked about. */
	for (index = 0; index < sizeof(words) / sizeof(words[0]); index++) {
		reset();
		test_uid = 1001;
		test_gid = 1001;
		CHECK(RUN((char *)words[index]) == 1);
		CHECK_TEXT(errors, refusal);
		CHECK_TEXT(events, steps);
		CHECK(output[0] == '\0');
		CHECK(log_count == 1 && strstr(logs[0], "guest : refused (not in wheel) ; ") != NULL);
		CHECK(RUN("-l", (char *)words[index]) == 1);
		CHECK_TEXT(errors, refusal);
		CHECK_TEXT(events, steps);
		CHECK(output[0] == '\0');
		CHECK(RUN("-n", (char *)words[index]) == 1);
		CHECK_TEXT(errors, refusal);
		CHECK_TEXT(events, steps);
	}

	/* The log keeps a command that was not found as it was typed. */
	reset();
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("no-such-command-here", "a b") == 1);
	CHECK_TEXT(logs[0], expected_log("guest : refused (not in wheel) ; |USER=root ; COMMAND=no-such-command-here a\\040b"));

	/* A relative shell of the target is told only to those the rule allows. */
	CHECK(RUN("-u", "rel", "-s") == 1);
	CHECK_TEXT(errors, refusal);
	CHECK_TEXT(events, steps);
	CHECK(RUN("-u", "rel", "-i", "pwd") == 1);
	CHECK_TEXT(errors, refusal);
	CHECK_TEXT(events, steps);

	/* A member of wheel is told, before any password. */
	reset();
	CHECK(RUN(tool) == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK(strncmp(errors, "sudo: cannot look for the command: ", 35) == 0 || geteuid() == 0);
	CHECK(strstr(logs[0], "kei : refused (cannot look for the command: ") != NULL || geteuid() == 0);
	(void)chmod(directory, 0755);
}

/* The finding of a command. */
static void
test_command_find(void)
{
	struct sudo_command command;
	char base[4096];
	char search[16384];
	char path[4096];
	char link[4096];
	char real[4096];
	char expected[8192];

	(void)snprintf(base, sizeof(base), "%s/find", work);
	(void)mkdir(base, 0755);
	(void)snprintf(path, sizeof(path), "%s/find/plain", work);
	(void)mkdir(path, 0755);
	(void)snprintf(path, sizeof(path), "%s/find/plain/tool", work);
	write_file(path, "x", 1U, 0644);
	(void)snprintf(path, sizeof(path), "%s/find/dir", work);
	(void)mkdir(path, 0755);
	(void)snprintf(path, sizeof(path), "%s/find/dir/tool", work);
	(void)mkdir(path, 0755);
	(void)snprintf(path, sizeof(path), "%s/find/good", work);
	(void)mkdir(path, 0755);
	(void)snprintf(path, sizeof(path), "%s/find/good/tool", work);
	write_file(path, "x", 1U, 0755);
	(void)snprintf(link, sizeof(link), "%s/find/through", work);
	(void)symlink("good", link);
	(void)snprintf(link, sizeof(link), "%s/find/loop", work);
	(void)symlink("loop", link);
	if (realpath(path, real) == NULL)
		exit(2);

	/* The first directory that has an executable regular file; an empty or relative element is passed over. */
	(void)snprintf(search, sizeof(search), ":relative:%s/find/plain:%s/find/dir:%s/find/loop:%s/find/none::%s/find/through",
	    work, work, work, work, work);
	CHECK(command_find("tool", search, &command) == 0);
	CHECK_TEXT(command.path, real);
	CHECK_TEXT(command.word, "tool");

	/* Nothing found, and an empty word. */
	CHECK(command_find("tool", "relative::", &command) == ENOENT);
	CHECK(command_find("absent", search, &command) == ENOENT);
	CHECK(command_find("", search, &command) == ENOENT);

	/* A path: only itself, canonical up to its own name; relative from the current directory. */
	(void)snprintf(path, sizeof(path), "%s/find/through/tool", work);
	CHECK(command_find(path, "", &command) == 0);
	CHECK_TEXT(command.path, real);
	(void)snprintf(path, sizeof(path), "%s/find/plain/tool", work);
	CHECK(command_find(path, search, &command) == ENOENT);
	(void)snprintf(path, sizeof(path), "%s/find/loop/tool", work);
	CHECK(command_find(path, search, &command) == ENOENT);
	if (chdir(base) != 0)
		exit(2);
	CHECK(command_find("good/tool", "", &command) == 0);
	(void)snprintf(expected, sizeof(expected), "%s", real);
	CHECK_TEXT(command.path, expected);
	if (chdir("good") != 0)
		exit(2);
	CHECK(command_find("./tool", "", &command) == 0);
	CHECK_TEXT(command.path, real);
	if (chdir("/") != 0)
		exit(2);
	CHECK(command_find("/tool-not-there", "", &command) == ENOENT);
}

/* The account state, login's password check and su's environment. */
static void
test_account_core(void)
{
	static char *caller[] = { "TERM=vt", "LANG=C", "LC_ALL=C", "TZ=UTC", "COLORTERM=x", "SECRET=1", "PATH=/x", NULL };
	struct account_environment_input input;
	struct spwd shadow;
	struct passwd account;
	char *variables[ACCOUNT_ENVIRONMENT_MAX];
	char storage[4096];
	char password[16];
	char buffer[LOGIN_VERIFY_BUFFER];
	char joined[4096];
	char expected[4096];
	long today;
	size_t count;
	size_t index;
	int state;

	reset();
	today = (long)(time(NULL) / 86400);
	memset(&shadow, 0, sizeof(shadow));
	shadow.sp_pwdp = "$6$x";
	shadow.sp_expire = -1;
	CHECK(account_state_of(NULL) == ACCOUNT_STATE_NO_PASSWORD);
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_GOOD);
	shadow.sp_pwdp = "";
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_GOOD);
	shadow.sp_pwdp = "!";
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_NO_PASSWORD);
	shadow.sp_pwdp = "*";
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_NO_PASSWORD);

	/* No password at all: *passkey alone, not a lock, and not a longer field. */
	shadow.sp_pwdp = "*passkey";
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_PASSKEY);
	shadow.sp_pwdp = "!*passkey";
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_NO_PASSWORD);
	shadow.sp_pwdp = "*passkeyx";
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_NO_PASSWORD);
	shadow.sp_pwdp = "*passkey";
	shadow.sp_expire = today;
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_REFUSED);
	shadow.sp_expire = -1;
	shadow.sp_pwdp = "*";
	shadow.sp_expire = today - 1;
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_REFUSED);
	shadow.sp_pwdp = "$6$x";
	shadow.sp_expire = today;
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_REFUSED);
	shadow.sp_expire = today + 1;
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_GOOD);
	shadow.sp_expire = 0;
	CHECK(account_state_of(&shadow) == ACCOUNT_STATE_GOOD);
	test_shadow_error = EACCES;
	CHECK(account_state("kei", &state) == EACCES && state == ACCOUNT_STATE_REFUSED);
	test_shadow_error = 0;
	test_shadow_present = 0;
	CHECK(account_state("kei", &state) == 0 && state == ACCOUNT_STATE_NO_PASSWORD);

	/* The empty stored password: the password given is erased whether it matches or not. */
	reset();
	test_shadow_hash = "";
	(void)snprintf(password, sizeof(password), "abc");
	CHECK(login_verify("kei", password, &account, buffer, sizeof(buffer)) == -1);
	CHECK(password[0] == '\0' && password[1] == '\0' && password[2] == '\0');
	password[0] = '\0';
	CHECK(login_verify("kei", password, &account, buffer, sizeof(buffer)) == 0);

	/* su's environment: the terminal's and the locale's variables, the target's, and nothing of sudo's. */
	memset(&input, 0, sizeof(input));
	input.caller = caller;
	input.home = "/root";
	input.shell = "/bin/sh";
	input.user = "root";
	count = account_environment(&input, storage, sizeof(storage), variables, ACCOUNT_ENVIRONMENT_MAX);
	joined[0] = '\0';
	for (index = 0; index < count; index++)
		(void)snprintf(joined + strlen(joined), sizeof(joined) - strlen(joined), "%s\n", variables[index]);
	(void)snprintf(expected, sizeof(expected),
	    "TERM=vt\nLANG=C\nLC_ALL=C\nTZ=UTC\nCOLORTERM=x\nHOME=/root\nSHELL=/bin/sh\nUSER=root\nLOGNAME=root\nPATH=%s\n",
	    ACCOUNT_SECURE_PATH);
	CHECK_TEXT(joined, expected);
}

/* A session's memory: who is not asked, and who still is. */
static void
test_memory(void)
{
	char path[4096];
	char told[256];
	char bytes[64];
	const char *truth;
	const char *asked = "prepare;openlog;shadow;prompt;shadow;log;become;closelog;before;exec";
	const char *unasked = "prepare;openlog;shadow;log;become;closelog;before;exec";
	const char *required = "sudo: a password is required\n";
	FILE *file;
	size_t size;

	truth = directory_of("/bin/true");

	/* The first run asks; the next one of the session does not. */
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(memory_has(4242));
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(prompt_seen[0] == '\0');
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=remembered ; COMMAND=%s", truth));
	CHECK(RUN("-l") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow");

	/* A -k between the reading and the renewing: what it removed is not made again. */
	test_clock_reads = 0;
	test_forget_at_read = 2;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(!memory_has(4242));
	test_forget_at_read = 0;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);

	/* The record is 32 bytes and has no password in it. */
	(void)snprintf(path, sizeof(path), "%s/1000.t.4242", sudo_test_memory);
	file = fopen(path, "r");
	size = file == NULL ? 0U : fread(bytes, 1U, sizeof(bytes), file);
	if (file != NULL)
		(void)fclose(file);
	CHECK(size == 32U && memmem(bytes, size, "secret", 6U) == NULL);

	/* -S reads the password all the same; -S -n cannot, so it is refused. */
	CHECK(RUN("-S", "true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(RUN("-S", "-n", "true") == 1);
	CHECK_TEXT(errors, required);
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(events, unasked);

	/* Another terminal or session is asked; -n writes nothing. */
	test_terminal = 0x8802U;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	test_terminal = 0x8801U;
	test_session = 4243;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	test_session = 4242;
	CHECK(RUN("-n", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);

	/* Five minutes from the last use, on a clock the date does not move. */
	test_clock += 299;
	CHECK(RUN("-n", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);
	test_clock += 299;
	CHECK(RUN("-n", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);
	test_clock += 300;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	CHECK(RUN("true") == 1);
	test_clock -= 1;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	test_clock += 1;

	/* -k with a command asks, and neither refreshes nor writes. */
	test_clock += 200;
	CHECK(RUN("-k", "true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(strstr(logs[0], "METHOD=password") != NULL);
	test_clock += 150;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	memory_clear();
	CHECK(RUN("-k", "true") == 1);
	CHECK(!memory_has(4242));
	CHECK(RUN("-k", "-s") == 1);
	CHECK(!memory_has(4242));
	CHECK(RUN("-k", "-l") == 0);
	CHECK(!memory_has(4242));

	/* -k alone forgets this session, reads nothing and says nothing; -K all of them. */
	CHECK(RUN("true") == 1);
	test_session = 4243;
	CHECK(RUN("true") == 1);
	test_session = 4242;
	CHECK(RUN("-k") == 0);
	CHECK_TEXT(events, "prepare;openlog");
	CHECK(log_count == 0 && errors[0] == '\0' && output[0] == '\0');
	CHECK(!memory_has(4242) && memory_has(4243));
	CHECK(RUN("true") == 1);
	CHECK(RUN("-K") == 0);
	CHECK_TEXT(events, "prepare;openlog");
	CHECK(log_count == 0);
	CHECK(!memory_has(4242) && !memory_has(4243));
	test_terminal = 0;
	CHECK(RUN("-k") == 0);
	CHECK_TEXT(events, "prepare;openlog");
	test_terminal = 0x8801U;

	/* A terminal the kernel will not tell of: -k says so; -K needs none; a run asks. */
	test_terminal_error = EIO;
	(void)snprintf(told, sizeof(told), "sudo: cannot forget the memory: the terminal is not known: %s\n", strerror(EIO));
	CHECK(RUN("-k") == 1);
	CHECK_TEXT(errors, told);
	CHECK(RUN("-K") == 0);
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	test_terminal_error = 0;

	/* Nothing to forget is not a failure. */
	memory_clear();
	CHECK(RUN("-k") == 0);
	CHECK(RUN("-K") == 0);
	CHECK(errors[0] == '\0');

	/* What cannot be removed is told, after the rest are gone. */
	CHECK(RUN("true") == 1);
	test_session = 4243;
	CHECK(RUN("true") == 1);
	test_session = 4242;
	(void)snprintf(path, sizeof(path), "%s/1000.t.4242", sudo_test_memory);
	CHECK(unlink(path) == 0 && mkdir(path, 0700) == 0);
	(void)snprintf(told, sizeof(told), "sudo: cannot forget the memory in /run/sudo: %s\n", strerror(EISDIR));
	CHECK(RUN("-k") == 1);
	CHECK_TEXT(errors, told);
	CHECK(RUN("-K") == 1);
	CHECK_TEXT(errors, told);
	CHECK(!memory_has(4243));
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);

	/* -k with a command removes nothing, so it has nothing to fail at. */
	CHECK(RUN("-k", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);

	/* -v asks and remembers, and runs nothing. */
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("-v") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow");
	CHECK(log_count == 0);
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(events, unasked);
	test_clock += 299;
	CHECK(RUN("-v") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow");
	test_clock += 299;
	CHECK(RUN("-n", "-v") == 0);
	CHECK(RUN("-v", "-S") == 0);
	CHECK(strstr(events, "prompt") != NULL);
	memory_clear();
	CHECK(RUN("-k", "-v") == 0);
	CHECK(strstr(events, "prompt") != NULL && !memory_has(4242));
	CHECK(RUN("-n", "-v") == 1);
	CHECK_TEXT(errors, required);
	CHECK_TEXT(logs[0], expected_log("kei : refused (password required) ; |USER=root"));
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("-v") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	CHECK_TEXT(logs[0], expected_log("guest : refused (not in wheel) ; |USER=root"));

	/* A memory never lets a locked, expired or removed account through. */
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	test_shadow_hash = "!$6$x";
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK(strstr(logs[0], "refused (account locked or expired)") != NULL);
	CHECK(RUN("-v") == 1);
	CHECK(strstr(events, "exec") == NULL);
	test_shadow_hash = hash_of_secret;
	test_shadow_expire = (long)(time(NULL) / 86400);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	test_shadow_expire = -1;
	test_shadow_present = 0;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	test_shadow_present = 1;
	test_shadow_error = EIO;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	test_shadow_error = 0;
	test_wheel_empty = 1;
	test_gid = 1000;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	test_wheel_empty = 0;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(events, unasked);

	/* With a terminal and no session, without both, or without a clock nothing is remembered. */
	reset();
	memory_clear();
	CHECK(RUN("true") == 1);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	test_session = 4242;
	test_terminal = 0;
	CHECK(RUN("true") == 1);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(!memory_has(4242) && !memory_has(0));
	test_terminal = 0x8801U;
	test_clock_fails = 1;
	CHECK(RUN("true") == 1);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	test_clock_fails = 0;

	/* root is not asked and nothing is written, not even the directory. */
	memory_clear();
	test_uid = 0;
	test_gid = 0;
	CHECK(RUN("-v") == 0);
	CHECK(access(sudo_test_memory, F_OK) != 0);

	/* A directory others can reach: asked every time, and said. */
	reset();
	memory_clear();
	test_session = 4242;
	(void)mkdir(sudo_test_memory, 0755);
	(void)chmod(sudo_test_memory, 0755);
	CHECK(RUN("true") == 1);
	CHECK(log_count == 2 && strstr(logs[0], "is not private; nothing is remembered") != NULL);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(!memory_has(4242));
	memory_clear();

	/* A directory that is a link: not used, and -k and -K cannot say it is forgotten. */
	CHECK(symlink(work, sudo_test_memory) == 0);
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	CHECK(RUN("-k") == 1);
	CHECK(strncmp(errors, "sudo: cannot forget the memory in /run/sudo: ", 45) == 0);
	CHECK(RUN("-K") == 1);
	CHECK(unlink(sudo_test_memory) == 0);
}

/* Removes the memory's directory. */
static void
memory_clear(void)
{
	char path[8192];
	struct dirent *entry;
	DIR *stream;

	(void)chmod(sudo_test_memory, 0700);
	stream = opendir(sudo_test_memory);
	if (stream != NULL) {
		while ((entry = readdir(stream)) != NULL) {
			(void)snprintf(path, sizeof(path), "%s/%s", sudo_test_memory, entry->d_name);
			if (unlink(path) != 0)
				(void)rmdir(path);
		}
		(void)closedir(stream);
	}
	(void)rmdir(sudo_test_memory);
}

/* Whether the record of kei's session on a terminal is there. */
static int
memory_has(long session)
{
	char name[64];

	(void)snprintf(name, sizeof(name), "1000.t.%ld", session);
	return memory_has_name(name);
}

/* Whether a file of the memory is there. */
static int
memory_has_name(const char *name)
{
	char path[8192];

	(void)snprintf(path, sizeof(path), "%s/%s", sudo_test_memory, name);
	return access(path, F_OK) == 0;
}

/* --passkey: the security key in place of a password that is needed, and no other time. */
static void
test_passkey(void)
{
	const char *truth;
	const char *keyed = "prepare;openlog;shadow;passkey kei 1000;log;become;closelog;before;exec";
	const char *fell_back = "prepare;openlog;shadow;passkey kei 1000;prompt;shadow;log;become;closelog;before;exec";
	const char *unasked = "prepare;openlog;shadow;log;become;closelog;before;exec";
	const char *required = "sudo: a password is required\n";

	truth = directory_of("/bin/true");

	/* Signed in by the key: no password, the log says so, and the memory is written. */
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("--passkey", "true") == 1);
	CHECK_TEXT(events, keyed);
	CHECK(prompt_seen[0] == '\0');
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=security-key ; COMMAND=%s", truth));
	CHECK(memory_has(4242));
	CHECK(test_passkey_password == 1 && test_passkey_from_stdin == 0);

	/* A memory stands for the key too; -k asks the key again and leaves the memory alone. */
	CHECK(RUN("--passkey", "true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(test_passkey_calls == 1);
	CHECK(RUN("-n", "--passkey", "true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(RUN("-k", "--passkey", "true") == 1);
	CHECK_TEXT(events, keyed);

	/* -k with the key signs in and writes no memory, for a command and for -v. */
	memory_clear();
	CHECK(RUN("-k", "--passkey", "true") == 1);
	CHECK_TEXT(events, keyed);
	CHECK(!memory_has(4242));
	CHECK(RUN("-k", "-v", "--passkey") == 0);
	CHECK(!memory_has(4242));

	/* -n asks neither. */
	memory_clear();
	test_passkey_calls = 0;
	CHECK(RUN("-n", "--passkey", "true") == 1);
	CHECK_TEXT(errors, required);
	CHECK(test_passkey_calls == 0);

	/* No key: the password, logged and remembered as a password. */
	test_passkey_result = PASSKEY_USE_PASSWORD;
	CHECK(RUN("--passkey", "true") == 1);
	CHECK_TEXT(events, fell_back);
	CHECK_TEXT(prompt_seen, "[sudo] password for kei: ");
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=password ; COMMAND=%s", truth));
	CHECK(memory_has(4242));

	/* A PIN prompt given up: nothing runs, nothing is remembered. */
	memory_clear();
	test_passkey_result = PASSKEY_GIVEN_UP;
	CHECK(RUN("--passkey", "true") == 1);
	CHECK_TEXT(errors, "sudo: authentication failed\n");
	CHECK(strstr(events, "prompt") == NULL);
	CHECK(strstr(events, "exec") == NULL);
	CHECK(!memory_has(4242));

	/* -v and -l ask the key too. */
	test_passkey_result = PASSKEY_SIGNED;
	test_passkey_calls = 0;
	CHECK(RUN("-v", "--passkey") == 0);
	CHECK(test_passkey_calls == 1);
	CHECK(memory_has(4242));
	memory_clear();
	CHECK(RUN("-l", "--passkey") == 0);
	CHECK(test_passkey_calls == 2);

	/* Without --passkey no key. */
	memory_clear();
	test_passkey_calls = 0;
	CHECK(RUN("true") == 1);
	CHECK(test_passkey_calls == 0);

	/* root is asked nothing. */
	memory_clear();
	test_uid = 0;
	CHECK(RUN("--passkey", "true") == 1);
	CHECK(test_passkey_calls == 0);

	/* A rule with NOPASSWD: asks nothing. */
	reset();
	memory_clear();
	test_session = 4242;
	rules_write("kei ALL=NOPASSWD: /bin/true\n");
	CHECK(RUN("--passkey", "true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(test_passkey_calls == 0);
	rules_remove();
	memory_clear();
}

/* An account without a password: the PIN or a security key is asked, --passkey or not, and nothing else. */
static void
test_passwordless(void)
{
	const char *truth;
	const char *keyed = "prepare;openlog;shadow;passkey kei 1000;log;become;closelog;before;exec";
	const char *refused = "prepare;openlog;shadow;passkey kei 1000;log";
	const char *unasked = "prepare;openlog;shadow;log;become;closelog;before;exec";
	const char *locked[] = { "!*passkey", "*passkeyx", "*", "!" };
	const char *required = "sudo: a PIN or a security key is required\n";
	long today;
	size_t index;

	truth = directory_of("/bin/true");
	today = (long)(time(NULL) / 86400);

	/* The PIN signs in, without --passkey and with it alike: no password, the memory written. */
	reset();
	memory_clear();
	test_session = 4242;
	test_shadow_hash = "*passkey";
	test_passkey_result = PASSKEY_SIGNED_PIN;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, keyed);
	CHECK(prompt_seen[0] == '\0');
	CHECK(test_passkey_password == 0 && test_passkey_from_stdin == 0);
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=pin ; COMMAND=%s", truth));
	CHECK(memory_has(4242));
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(test_passkey_calls == 1);
	memory_clear();
	CHECK(RUN("--passkey", "true") == 1);
	CHECK_TEXT(events, keyed);
	CHECK(prompt_seen[0] == '\0');
	CHECK(test_passkey_password == 0 && test_passkey_from_stdin == 0);
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=pin ; COMMAND=%s", truth));
	CHECK(memory_has(4242));

	/* A security key signs in the same way. */
	memory_clear();
	test_passkey_result = PASSKEY_SIGNED;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, keyed);
	CHECK_TEXT(logs[0], expected_log("kei : |USER=root ; METHOD=security-key ; COMMAND=%s", truth));

	/* Neither: no password is asked, the failure is logged once, nothing runs. */
	memory_clear();
	test_passkey_result = PASSKEY_USE_PASSWORD;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, refused);
	CHECK(prompt_seen[0] == '\0');
	CHECK_TEXT(logs[0], expected_log("kei : refused (not authenticated) ; |USER=root ; COMMAND=%s", truth));
	CHECK_TEXT(errors, "sudo: authentication failed\n");
	CHECK(exec_path[0] == '\0');
	CHECK(!memory_has(4242));
	CHECK(RUN("--passkey", "true") == 1);
	CHECK_TEXT(events, refused);
	CHECK_TEXT(errors, "sudo: authentication failed\n");

	/* A PIN prompt given up: as before, nothing more said or logged. */
	test_passkey_result = PASSKEY_GIVEN_UP;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;passkey kei 1000");
	CHECK_TEXT(errors, "sudo: authentication failed\n");
	CHECK(exec_path[0] == '\0');

	/* -S takes the PIN from standard input, and never goes by the memory. */
	test_passkey_result = PASSKEY_SIGNED_PIN;
	CHECK(RUN("true") == 1);
	CHECK(memory_has(4242));
	CHECK(RUN("-S", "true") == 1);
	CHECK_TEXT(events, keyed);
	CHECK(prompt_seen[0] == '\0');
	CHECK(test_passkey_password == 0 && test_passkey_from_stdin == 1);

	/* -n asks nothing. */
	memory_clear();
	test_passkey_calls = 0;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK_TEXT(errors, required);
	CHECK_TEXT(logs[0], expected_log("kei : refused (password required) ; |USER=root ; COMMAND=%s", truth));
	CHECK(RUN("-n", "--passkey", "true") == 1);
	CHECK_TEXT(errors, required);
	CHECK(test_passkey_calls == 0);

	/* -v and -l ask it too, and -k asks again without a memory. */
	CHECK(RUN("-v") == 0);
	CHECK(test_passkey_calls == 1);
	CHECK(memory_has(4242));
	memory_clear();
	CHECK(RUN("-l") == 0);
	CHECK(test_passkey_calls == 2);
	memory_clear();
	CHECK(RUN("-k", "true") == 1);
	CHECK_TEXT(events, keyed);
	CHECK(!memory_has(4242));
	CHECK(RUN("true") == 1);
	CHECK(memory_has(4242));
	CHECK(RUN("-k") == 0);
	CHECK(!memory_has(4242));

	/* A rule with NOPASSWD: asks nothing. */
	rules_write("kei ALL=NOPASSWD: /bin/true\n");
	test_passkey_calls = 0;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(test_passkey_calls == 0);
	rules_remove();
	memory_clear();

	/* A locked or expired account stays refused, *passkey or not. */
	for (index = 0U; index < sizeof(locked) / sizeof(locked[0]); index++) {
		test_shadow_hash = locked[index];
		CHECK(RUN("true") == 1);
		CHECK_TEXT(events, "prepare;openlog;shadow;log");
		CHECK_TEXT(logs[0], expected_log("kei : refused (account locked or expired) ; |USER=root ; COMMAND=%s", truth));
		CHECK_TEXT(errors, "sudo: the account is locked or has expired\n");
	}
	test_shadow_hash = "*passkey";
	test_shadow_expire = today;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK_TEXT(errors, "sudo: the account is locked or has expired\n");
	CHECK(test_passkey_calls == 0);
	memory_clear();
}

/* Without a terminal the parent process is remembered, apart from a terminal's record of the same number. */
static void
test_memory_parent(void)
{
	const char *asked = "prepare;openlog;shadow;prompt;shadow;log;become;closelog;before;exec";
	const char *unasked = "prepare;openlog;shadow;log;become;closelog;before;exec";
	const char *required = "sudo: a password is required\n";

	/* A terminal's record does not stand for a parent of the same number. */
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	CHECK(memory_has(4242));
	test_terminal = 0;
	test_parent = 4242;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);

	/* The parent is asked once, whatever the session; another parent is asked. */
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(memory_has_name("1000.p.4242") && memory_has(4242));
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(strstr(logs[0], "METHOD=remembered") != NULL);
	test_session = 77;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	test_parent = 4343;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	test_parent = 4242;

	/* -S reads the password all the same. */
	CHECK(RUN("-S", "true") == 1);
	CHECK_TEXT(events, asked);

	/* -k alone removes this parent's alone; -K every kind. */
	test_parent = 4343;
	CHECK(RUN("true") == 1);
	test_parent = 4242;
	CHECK(RUN("-k") == 0);
	CHECK_TEXT(events, "prepare;openlog");
	CHECK(!memory_has_name("1000.p.4242") && memory_has_name("1000.p.4343") && memory_has(4242));
	CHECK(RUN("-K") == 0);
	CHECK(!memory_has_name("1000.p.4343") && !memory_has(4242));

	/* No parent known, or a kernel that would not say: nothing is remembered. */
	test_parent = 0;
	CHECK(RUN("true") == 1);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	test_parent = 4242;
	test_terminal_error = EIO;
	CHECK(RUN("true") == 1);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(!memory_has_name("1000.p.4242"));
	memory_clear();
}

/* Makes the file of rules this text, mode 0440. */
static void
rules_write(const char *text)
{
	static char path[4096];

	(void)snprintf(path, sizeof(path), "%s/flow-sudoers", work);
	(void)unlink(path);
	write_file(path, text, strlen(text), 0440);
	sudo_test_sudoers = path;
}

/* No file of rules again. */
static void
rules_remove(void)
{
	sudo_test_sudoers = "/nonexistent/sudoers";
}

/* A file of rules: who may run what, the refusals, -l, -v, the shell and the settings. */
static void
test_rules(void)
{
	const char *truth;
	const char *falsity;
	char text[8192];
	char expected[8192];
	char directory[4096];
	char tool[8192];

	truth = directory_of("/bin/true");
	falsity = directory_of("/bin/false");
	memory_clear();

	/* The file alone says who: guest may, kei of wheel may not. */
	rules_write("root ALL=ALL\nguest ALL=(root) /bin/true\n");
	reset();
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;become;closelog;before;exec");
	CHECK_TEXT(exec_path, truth);
	CHECK(became.uid == 0);
	CHECK(RUN("false") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	(void)snprintf(expected, sizeof(expected), "sudo: guest may not run %s as root on host1.example.org; this is logged\n",
	    falsity);
	CHECK_TEXT(errors, expected);
	CHECK_TEXT(logs[0], expected_log("guest : refused (not allowed) ; |USER=root ; COMMAND=%s", falsity));
	CHECK(RUN("-u", "kei", "true") == 1);
	CHECK(exec_path[0] == '\0' && strstr(logs[0], "guest : refused (not allowed) ; ") != NULL);
	reset();
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	CHECK(exec_path[0] == '\0');

	/* A command not found is said so to everyone, without a pause, under a rule of theirs or not. */
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("no-such-command-here") == 1);
	CHECK_TEXT(errors, "sudo: no-such-command-here: command not found\n");
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK(log_count == 1);
	CHECK_TEXT(logs[0], expected_log("guest : refused (command not found) ; |USER=root ; COMMAND=no-such-command-here"));
	reset();
	CHECK(RUN("-n", "no-such-command-here") == 1);
	CHECK_TEXT(errors, "sudo: no-such-command-here: command not found\n");
	CHECK(RUN("-l", "no-such-command-here") == 1);
	CHECK_TEXT(errors, "sudo: no-such-command-here: command not found\n");
	CHECK(output[0] == '\0');
	CHECK(log_count == 1 && strstr(logs[0], "kei : refused (command not found) ; ") != NULL);
	rules_write("kei ALL=ALL\n");
	CHECK(RUN("no-such-command-here") == 1);
	CHECK_TEXT(errors, "sudo: no-such-command-here: command not found\n");

	/* A command that is there is still refused to one without a rule for it. */
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("true") == 1);
	CHECK(strstr(errors, "guest may not run ") != NULL);

	/* Another reason is told only to those who may run any: a relative shell of the target. */
	rules_write("kei ALL=(rel) /bin/true\n");
	reset();
	CHECK(RUN("-u", "rel", "-s") == 1);
	CHECK(strstr(errors, "kei may not run ") != NULL && strstr(errors, "is not an absolute path") == NULL);
	rules_write("kei ALL=(rel) ALL\n");
	CHECK(RUN("-u", "rel", "-s") == 1);
	CHECK_TEXT(errors, "sudo: the shell of rel is not an absolute path\n");
	CHECK(log_count == 1 && strstr(logs[0], "kei : refused (the shell of rel is not an absolute path) ; ") != NULL);

	/* -v and -l need a rule that names the caller. */
	rules_write("guest ALL=(root) /bin/true\n");
	reset();
	CHECK(RUN("-v") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	CHECK_TEXT(errors, "sudo: kei may not run sudo on host1.example.org; this is logged\n");
	CHECK(RUN("-l") == 1);
	CHECK(output[0] == '\0');
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("-v") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow");
	CHECK(RUN("-l") == 0);
	CHECK_TEXT(output, "User guest may run the following commands on host1.example.org:\n    (root) /bin/true\n");
	CHECK(RUN("-l", "true") == 0);
	(void)snprintf(expected, sizeof(expected), "%s\n", truth);
	CHECK_TEXT(output, expected);
	CHECK(RUN("-l", "false") == 1);
	CHECK(output[0] == '\0' && errors[0] == '\0');
	CHECK(strstr(logs[0], "guest : refused (not allowed) ; ") != NULL);

	/* The variables are the caller's to choose only under a rule for ALL. */
	rules_write("guest ALL=(root) /bin/true\nkei ALL=ALL\n");
	reset();
	CHECK(RUN("LD_X=1", "true") == 1);
	CHECK(strstr(exec_environment, "\nLD_X=1\n") != NULL);
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("LANG=C", "true") == 1);
	CHECK(strstr(exec_environment, "\nLANG=C\n") != NULL);
	CHECK(RUN("LD_X=1", "true") == 1);
	CHECK_TEXT(errors, "sudo: may not set LD_X\n");
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("-E", "true") == 1);
	CHECK_TEXT(errors, "sudo: you may not preserve the environment\n");
	CHECK(exec_path[0] == '\0');

	/* The shell is matched as a command, and -g by its own run-as list. */
	rules_write("guest ALL=/bin/sh\nkei ALL=(:video) /bin/true\n");
	CHECK(RUN("-s") == 1);
	CHECK_TEXT(exec_path, directory_of("/bin/sh"));
	reset();
	CHECK(RUN("-g", "video", "true") == 1);
	CHECK(became.uid == 1000 && became.gid == 44);
	CHECK(RUN("true") == 1);
	CHECK(exec_path[0] == '\0');

	/* secure_path is where commands are looked for, and the PATH of the command. */
	(void)snprintf(directory, sizeof(directory), "%s/rules-bin", work);
	(void)mkdir(directory, 0755);
	(void)snprintf(tool, sizeof(tool), "%s/rules-tool", directory);
	write_file(tool, "x", 1U, 0755);
	(void)snprintf(text, sizeof(text), "Defaults secure_path=\"%s\"\nkei ALL=ALL\n", directory);
	rules_write(text);
	reset();
	CHECK(RUN("rules-tool") == 1);
	CHECK_TEXT(exec_path, directory_of(tool));
	(void)snprintf(expected, sizeof(expected), "\nPATH=%s\n", directory);
	CHECK(strstr(exec_environment, expected) != NULL);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(errors, "sudo: true: command not found\n");

	/* A lookup that fails refuses, whatever another line allows. */
	rules_write("%broken ALL=!ALL\nkei ALL=ALL\n");
	reset();
	CHECK(RUN("true") == 1);
	(void)snprintf(expected, sizeof(expected), "sudo: cannot apply %s: %s\n", sudo_test_sudoers, strerror(EMFILE));
	CHECK_TEXT(errors, expected);
	CHECK(strstr(events, "prompt") == NULL && strstr(events, "exec") == NULL);
	rules_remove();
}

/* NOPASSWD: asks nothing and writes no memory, and the settings of the memory's time. */
static void
test_rules_password(void)
{
	const char *unasked = "prepare;openlog;shadow;log;become;closelog;before;exec";
	const char *asked = "prepare;openlog;shadow;prompt;shadow;log;become;closelog;before;exec";
	const char *required = "sudo: a password is required\n";

	/* A run by NOPASSWD: is not asked, and leaves no memory. */
	rules_write("kei ALL=NOPASSWD: /bin/true, PASSWD: /bin/false\n");
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(strstr(logs[0], "METHOD=none") != NULL);
	CHECK(!memory_has(4242));
	CHECK(RUN("-n", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);
	CHECK(RUN("-S", "true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(RUN("-k", "true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(RUN("-n", "false") == 1);
	CHECK_TEXT(errors, required);

	/* Nor does it make an older one last longer. */
	CHECK(RUN("false") == 1);
	CHECK_TEXT(events, asked);
	test_clock += 200;
	CHECK(RUN("true") == 1);
	test_clock += 200;
	CHECK(RUN("-n", "false") == 1);
	CHECK_TEXT(errors, required);

	/* -l asks nothing when one spec has NOPASSWD:, -v only when all of them have it. */
	memory_clear();
	CHECK(RUN("-l") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow");
	CHECK_TEXT(output,
	    "User kei may run the following commands on host1.example.org:\n"
	    "    (root) NOPASSWD: /bin/true\n"
	    "    (root) /bin/false\n");
	CHECK(RUN("-n", "-v") == 1);
	CHECK_TEXT(errors, required);
	rules_write("kei ALL=NOPASSWD: /bin/true, /bin/false\n");
	CHECK(RUN("-v") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow");
	CHECK(!memory_has(4242));

	/* It lets a locked account through, never an expired one. */
	test_shadow_hash = "!";
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	test_shadow_expire = 1;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log");
	CHECK(exec_path[0] == '\0');

	/* timestamp_timeout: 0 asks every time, 1 is a minute. */
	rules_write("Defaults timestamp_timeout=0\nkei ALL=ALL\n");
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(!memory_has(4242));
	rules_write("Defaults timestamp_timeout=-1\nkei ALL=ALL\n");
	CHECK(RUN("true") == 1);
	test_clock += 1000000;
	CHECK(RUN("-n", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);
	memory_clear();
	rules_write("Defaults timestamp_timeout=1\nkei ALL=ALL\n");
	CHECK(RUN("true") == 1);
	test_clock += 59;
	CHECK(RUN("-n", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);
	test_clock += 60;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	memory_clear();
	rules_remove();
}

/* The settings of authentication and of the places of the memory, and a file of rules that is a link. */
static void
test_rules_settings(void)
{
	const char *unasked = "prepare;openlog;shadow;log;become;closelog;before;exec";
	const char *asked = "prepare;openlog;shadow;prompt;shadow;log;become;closelog;before;exec";
	const char *required = "sudo: a password is required\n";
	static char link[4096];
	static char nothing[4096];
	static char absent[4096];
	char told[8192];

	/* !authenticate makes a command without a tag ask nothing, wherever the line stands; PASSWD: still asks. */
	rules_write("kei ALL=/bin/true, PASSWD: /bin/false\nDefaults !authenticate\n");
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	CHECK(strstr(logs[0], "METHOD=none") != NULL);
	CHECK(!memory_has(4242));
	CHECK(RUN("-n", "false") == 1);
	CHECK_TEXT(errors, required);

	/* -v asks nothing when every command is without a password; a later authenticate asks again. */
	rules_write("Defaults !authenticate\nkei ALL=ALL\n");
	CHECK(RUN("-v") == 0);
	CHECK_TEXT(events, "prepare;openlog;shadow");
	CHECK(!memory_has(4242));
	rules_write("Defaults !authenticate\nDefaults authenticate\nkei ALL=ALL\n");
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);

	/* !timestamp_timeout asks every time. */
	rules_write("Defaults !timestamp_timeout\nkei ALL=ALL\n");
	CHECK(RUN("true") == 1);
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(!memory_has(4242));

	/* !tty_tickets: one memory for the user, from any terminal or none. */
	rules_write("Defaults !tty_tickets\nkei ALL=ALL\n");
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, asked);
	CHECK(memory_has_name("1000.u.0") && !memory_has(4242));
	test_terminal = 0x8802U;
	test_session = 4243;
	CHECK(RUN("-n", "true") == 1);
	CHECK(strstr(events, "exec") != NULL);
	test_terminal = 0;
	test_parent = 77;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, unasked);
	test_terminal_error = EIO;
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	test_terminal_error = 0;
	CHECK(RUN("-k") == 0);
	CHECK(!memory_has_name("1000.u.0"));
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);

	/* Without !tty_tickets, or after a later tty_tickets, the user's one is not used. */
	CHECK(RUN("true") == 1);
	CHECK(memory_has_name("1000.u.0"));
	test_terminal = 0x8801U;
	rules_write("kei ALL=ALL\n");
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);
	rules_write("Defaults !tty_tickets\nDefaults tty_tickets\nkei ALL=ALL\n");
	CHECK(RUN("-n", "true") == 1);
	CHECK_TEXT(errors, required);

	/* A link to a good file is followed; a link to nothing is wrong, not the absent file's rule. */
	rules_write("guest ALL=(root) /bin/true\n");
	(void)snprintf(link, sizeof(link), "%s/flow-sudoers-link", work);
	(void)unlink(link);
	CHECK(symlink(sudo_test_sudoers, link) == 0);
	sudo_test_sudoers = link;
	reset();
	memory_clear();
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("true") == 1);
	CHECK(strstr(events, "exec") != NULL);
	(void)unlink(link);
	(void)snprintf(absent, sizeof(absent), "%s/flow-sudoers-absent", work);
	CHECK(symlink(absent, link) == 0);
	(void)snprintf(nothing, sizeof(nothing), "%s/flow-sudoers-link", work);
	sudo_test_sudoers = nothing;
	reset();
	CHECK(RUN("true") == 1);
	(void)snprintf(told, sizeof(told),
	    "sudo: %s: it is a link to a file that is not there\n"
	    "sudo: no command is allowed until it is corrected; run \"sudo visudo\"\n", nothing);
	CHECK_TEXT(errors, told);
	CHECK(exec_path[0] == '\0');
	(void)unlink(link);
	rules_remove();
	memory_clear();
}

/* A wrong file of rules permits visudo to wheel and nothing else; one that cannot be read, nothing. */
static void
test_rules_broken(void)
{
	const char *truth;
	const char *repair;
	static char directory[4096];
	static char program[8192];
	char told[8192];
	char expected[16384];
	char reason[16384];

	truth = directory_of("/bin/true");
	(void)snprintf(directory, sizeof(directory), "%s/rules-repair", work);
	(void)mkdir(directory, 0755);
	(void)snprintf(program, sizeof(program), "%s/visudo", directory);
	write_file(program, "x", 1U, 0755);
	sudo_test_repair = program;
	repair = directory_of(program);

	/* A memory from before the file was broken. */
	reset();
	memory_clear();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	CHECK(memory_has(4242));
	rules_write("kei ALL=ALL\nkei ALL=reboot\n");
	(void)snprintf(told, sizeof(told), "%s:2: expected a command: ALL or an absolute path", sudo_test_sudoers);
	(void)snprintf(reason, sizeof(reason), "sudoers broken: %s", told);

	/* Not of wheel: refused, the repair too. */
	test_uid = 1001;
	test_gid = 1001;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;log;sleep 2");
	(void)snprintf(expected, sizeof(expected), "sudo: %s\nsudo: no command is allowed until it is corrected\n", told);
	CHECK_TEXT(errors, expected);
	CHECK_TEXT(logs[0], expected_log("guest : refused (%s) ; |USER=root ; COMMAND=%s", reason, truth));
	CHECK(RUN(program) == 1);
	CHECK(exec_path[0] == '\0');

	/* Of wheel: told how to mend it, and visudo alone runs, after the password, the memory left alone. */
	reset();
	test_session = 4242;
	CHECK(RUN("true") == 1);
	(void)snprintf(expected, sizeof(expected),
	    "sudo: %s\nsudo: no command is allowed until it is corrected; run \"sudo visudo\"\n", told);
	CHECK_TEXT(errors, expected);
	CHECK(RUN(program) == 1);
	CHECK_TEXT(events, "prepare;openlog;shadow;prompt;shadow;log;become;closelog;before;exec");
	CHECK_TEXT(exec_path, repair);
	(void)snprintf(expected, sizeof(expected), "sudo: %s\n", told);
	CHECK(strncmp(errors, expected, strlen(expected)) == 0 && strstr(errors, "no command is allowed") == NULL);
	CHECK(strstr(logs[0], "METHOD=password") != NULL);
	memory_clear();
	CHECK(RUN(program) == 1);
	CHECK(!memory_has(4242));
	CHECK(RUN("-n", program) == 1);
	CHECK(exec_path[0] == '\0');

	/* Nothing added to it. */
	CHECK(RUN(program, "-c") == 1);
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("-u", "guest", program) == 1);
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("-g", "video", program) == 1);
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("A=1", program) == 1);
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("-E", program) == 1);
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("-s", program) == 1);
	CHECK(exec_path[0] == '\0');
	CHECK(RUN("-l") == 1);
	CHECK(output[0] == '\0');
	CHECK(RUN("-v") == 1);
	CHECK(strstr(events, "prompt") == NULL);

	/* root goes on as ever. */
	test_uid = 0;
	test_gid = 0;
	CHECK(RUN("true") == 1);
	CHECK_TEXT(exec_path, truth);

	/* A file that cannot be read: nothing for anyone but root, the repair neither. */
	if (geteuid() != 0) {
		rules_write("kei ALL=ALL\n");
		(void)chmod(sudo_test_sudoers, 0);
		reset();
		CHECK(RUN(program) == 1);
		CHECK_TEXT(events, "prepare;openlog;shadow;log");
		(void)snprintf(expected, sizeof(expected), "sudo: cannot read %s: %s\n", sudo_test_sudoers, strerror(EACCES));
		CHECK_TEXT(errors, expected);
		CHECK(exec_path[0] == '\0');
		test_uid = 0;
		test_gid = 0;
		CHECK(RUN("true") == 1);
		CHECK_TEXT(exec_path, truth);
		(void)chmod(sudo_test_sudoers, 0440);
	}
	rules_remove();
	sudo_test_repair = "/nonexistent/visudo";
	memory_clear();
}

/* The stand-ins. */

int
process_prepare(struct sudo_caller *caller)
{
	event("prepare");
	memset(caller, 0, sizeof(*caller));
	caller->uid = test_uid;
	caller->gid = test_gid;
	caller->terminal = test_terminal;
	caller->session = test_session;
	caller->parent = test_parent;
	if (test_terminal_error != 0) {
		caller->terminal = 0;
		caller->session = 0;
		caller->terminal_error = test_terminal_error;
	}
	caller->environment = test_environment_of_caller;
	return test_prepare_error;
}

int
process_become(const struct sudo_caller *caller, const struct sudo_target *target)
{
	size_t index;

	(void)caller;
	event("become");
	if (test_become_error != 0)
		return test_become_error;
	became = *target;
	for (index = 0; index < target->group_count && index < 8U; index++)
		became_groups[index] = target->groups[index];
	return 0;
}

void
process_before_exec(const struct sudo_caller *caller)
{
	(void)caller;
	event("before");
}

void
process_terminal_name(const struct sudo_caller *caller, char *name, size_t size)
{
	(void)caller;
	(void)snprintf(name, size, "/dev/pts/7");
}

/* The accounts: root, kei (in wheel), guest (not, without a shell), rel (a relative shell) and a large ID. */
static int
fill_passwd(const char *name, uid_t uid, int by_name, struct passwd *entry, struct passwd **result)
{
	static const struct {
		const char *name;
		uid_t uid;
		gid_t gid;
		const char *home;
		const char *shell;
	} accounts[] = {
		{ "root", 0, 0, "/root", "/bin/sh" },
		{ "kei", 1000, 1000, "/home/kei", "/bin/sh" },
		{ "guest", 1001, 1001, "/home/guest", "" },
		{ "rel", 1002, 1002, "/home/rel", "sh" },
		{ "huge", 4294967294U, 2000, "/", "/bin/sh" }
	};
	size_t index;

	*result = NULL;
	if (test_passwd_error != 0)
		return test_passwd_error;
	for (index = 0; index < sizeof(accounts) / sizeof(accounts[0]); index++) {
		if (by_name ? strcmp(accounts[index].name, name) != 0 : accounts[index].uid != uid)
			continue;
		memset(entry, 0, sizeof(*entry));
		entry->pw_name = (char *)accounts[index].name;
		entry->pw_uid = accounts[index].uid;
		entry->pw_gid = accounts[index].gid;
		entry->pw_dir = (char *)accounts[index].home;
		entry->pw_shell = (char *)accounts[index].shell;
		*result = entry;
		break;
	}
	return 0;
}

int
test_getpwnam_r(const char *name, struct passwd *entry, char *buffer, size_t size, struct passwd **result)
{
	(void)buffer;
	(void)size;
	return fill_passwd(name, 0, 1, entry, result);
}

int
test_getpwuid_r(uid_t uid, struct passwd *entry, char *buffer, size_t size, struct passwd **result)
{
	(void)buffer;
	(void)size;
	return fill_passwd(NULL, uid, 0, entry, result);
}

static int
fill_group(const char *name, gid_t gid, int by_name, struct group *entry, struct group **result)
{
	static const struct {
		const char *name;
		gid_t gid;
	} groups[] = { { "root", 0 }, { "wheel", 10 }, { "video", 44 }, { "kei", 1000 } };
	static char *members[] = { NULL };
	size_t index;

	*result = NULL;
	for (index = 0; index < sizeof(groups) / sizeof(groups[0]); index++) {
		if (by_name ? strcmp(groups[index].name, name) != 0 : groups[index].gid != gid)
			continue;
		memset(entry, 0, sizeof(*entry));
		entry->gr_name = (char *)groups[index].name;
		entry->gr_gid = groups[index].gid;
		entry->gr_mem = members;
		*result = entry;
		break;
	}
	return 0;
}

int
test_getgrnam_r(const char *name, struct group *entry, char *buffer, size_t size, struct group **result)
{
	(void)buffer;
	(void)size;

	/* A group whose lookup fails. */
	*result = NULL;
	if (strcmp(name, "broken") == 0)
		return EMFILE;
	return fill_group(name, 0, 1, entry, result);
}

int
test_getgrgid_r(gid_t gid, struct group *entry, char *buffer, size_t size, struct group **result)
{
	(void)buffer;
	(void)size;
	return fill_group(NULL, gid, 0, entry, result);
}

/*
 * The security key (passkey.c): notes whose key is asked and how, with a log
 * record that has no method and no refusal yet, and comes to what the test
 * says.
 */
int
passkey_authenticate(const struct passkey_who *who, struct sudo_record *record)
{
	test_passkey_calls++;
	test_passkey_password = who->password;
	test_passkey_from_stdin = who->from_stdin;
	event("passkey %s %u", who->name, (unsigned)who->uid);
	CHECK(record->method == NULL && record->refused == NULL);
	return test_passkey_result;
}

/* The wheel group, with kei in it. */
struct group *
test_getgrnam(const char *name)
{
	static char *members[] = { "kei", NULL };
	static char *nobody[] = { NULL };
	static struct group wheel;

	if (test_wheel_error != 0) {
		errno = test_wheel_error;
		return NULL;
	}
	if (strcmp(name, "wheel") != 0)
		return NULL;
	wheel.gr_name = "wheel";
	wheel.gr_gid = 10;
	wheel.gr_mem = test_wheel_empty ? nobody : members;
	return &wheel;
}

int
test_getspnam_r(const char *name, struct spwd *entry, char *buffer, size_t size, struct spwd **result)
{
	static char hash[256];

	(void)buffer;
	(void)size;
	event("shadow");
	*result = NULL;
	if (test_shadow_error != 0)
		return test_shadow_error;
	if (!test_shadow_present)
		return 0;
	memset(entry, 0, sizeof(*entry));
	entry->sp_namp = (char *)name;
	(void)snprintf(hash, sizeof(hash), "%s", test_shadow_hash);
	entry->sp_pwdp = hash;
	entry->sp_expire = test_shadow_expire;
	*result = entry;
	return 0;
}

char *
readpassphrase(const char *prompt, char *buffer, size_t size, int flags)
{
	struct sigaction now;
	const char *answer;

	event("prompt");
	(void)snprintf(prompt_seen, sizeof(prompt_seen), "%s", prompt);
	prompt_flags = flags;
	(void)sigaction(SIGINT, NULL, &now);
	prompt_ignored = now.sa_handler == SIG_IGN;
	answer = test_answers[answer_index];
	if (answer_index < 3)
		answer_index++;
	if (answer == NULL) {
		errno = test_answer_errno;
		return NULL;
	}
	(void)snprintf(buffer, size, "%s", answer);
	return buffer;
}

void
test_syslog(int priority, const char *format, ...)
{
	va_list list;
	char line[1024];

	va_start(list, format);
	(void)vsnprintf(line, sizeof(line), format, list);
	va_end(list);

	/* Only sudo's own lines; login's line about an expired account is another. */
	if (priority != LOG_NOTICE)
		return;
	event("log");
	if (log_count < TEST_LOGS)
		(void)snprintf(logs[log_count++], sizeof(logs[0]), "%s", line);
}

void
test_openlog(const char *identity, int options, int facility)
{
	(void)options;
	CHECK(strcmp(identity, "sudo") == 0 && facility == LOG_AUTH);
	event("openlog");
}

void
test_closelog(void)
{
	event("closelog");
}

unsigned int
test_sleep(unsigned int seconds)
{
	event("sleep %u", seconds);
	return 0;
}

pid_t
test_fork(void)
{
	event("fork");
	return test_fork_result;
}

int
test_setpgid(pid_t pid, pid_t group)
{
	CHECK(pid == 0 && group == 0);
	event("setpgid");
	if (test_setpgid_error != 0) {
		errno = test_setpgid_error;
		return -1;
	}
	return 0;
}

int
test_chdir(const char *path)
{
	event("chdir %s", path);
	if (test_chdir_error && strcmp(path, "/") != 0)
		return -1;
	return 0;
}

int
test_execve(const char *path, char *const argv[], char *const envp[])
{
	size_t index;

	event("exec");
	(void)snprintf(exec_path, sizeof(exec_path), "%s", path);
	for (index = 0; argv[index] != NULL; index++)
		(void)snprintf(exec_argv + strlen(exec_argv), sizeof(exec_argv) - strlen(exec_argv), "%s%s",
		    index == 0U ? "" : "\n", argv[index]);
	for (index = 0; envp[index] != NULL; index++)
		(void)snprintf(exec_environment + strlen(exec_environment), sizeof(exec_environment) - strlen(exec_environment),
		    "%s\n", envp[index]);
	errno = ENOEXEC;
	return -1;
}

int
test_clock_gettime(clockid_t clock, struct timespec *time)
{
	char path[8192];

	CHECK(clock == CLOCK_MONOTONIC);
	test_clock_reads++;
	if (test_clock_reads == test_forget_at_read) {
		(void)snprintf(path, sizeof(path), "%s/1000.t.%ld", sudo_test_memory, (long)test_session);
		CHECK(unlink(path) == 0);
	}
	if (test_clock_fails) {
		errno = EINVAL;
		return -1;
	}
	time->tv_sec = (time_t)test_clock;
	time->tv_nsec = 0;
	return 0;
}

uid_t
test_geteuid(void)
{
	return test_effective;
}

int
test_gethostname(char *name, size_t size)
{
	(void)snprintf(name, size, "host1.example.org");
	return 0;
}
