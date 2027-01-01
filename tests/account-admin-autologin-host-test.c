/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for account-admin's automatic-login operation
 * (userland/base/account-admin/edit.c and main.c compiled unchanged): which
 * account the file of the automatic login names after each request, which
 * requests are refused and leave the file as it was, the file a removal
 * takes, and the caller's checks through the tool's own main.
 *
 * Build and run, from the top of the tree:
 *   sh tests/account-admin-autologin-host-test.sh
 *
 *   account-admin-autologin-host-test DIRECTORY
 *
 * DIRECTORY is new and empty; the automatic login's files are made in it.
 * The account files are those the build names.
 *
 * The expected values are worked out by hand from the rule: a person (user
 * ID 1000 to 59999) who can sign in -- a password hash or *passkey, not
 * locked, not expired -- may be turned on, and the file is then the name and
 * one line end, mode 0644; off empties the file only when it names the user.
 * The last line is "PASS" or "FAIL".
 */

#include <sys/stat.h>
#include <sys/types.h>

#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "userland/base/common/account.h"
#include "userland/base/login/verify.h"

/* Names of 63 and 64 bytes: sessiond reads 63 bytes of a name, no more. */
#define TEST_NAME_63	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define TEST_NAME_64	"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"

/*
 * Where the file of the automatic login goes: a variable, so that a case can
 * point it at a file never made or into a directory that is not there.
 */
static char test_autologin[512];
#define ADMIN_AUTOLOGIN_FILE	test_autologin

/* The run's own directory, given to main. */
static const char *test_directory;

/* Whether the caller of the next request through main is in wheel. */
static int test_administrator;

/* The caller of main: its account, and the password check that accepts "right". */
static struct passwd *test_getpwuid(uid_t uid);
static int test_verify(const char *name, char *password, struct passwd *account, char *buffer, size_t size);

#define getuid()		1000
#define geteuid()		0
#define getpwuid(uid)		test_getpwuid(uid)
#define account_in_wheel(name, gid)	((void)(gid), test_administrator)
#define login_verify(name, word, account, buffer, size)	test_verify((name), (word), (account), (buffer), (size))
#define sleep(seconds)		0U

/* The tool's own main is not the test's. */
#define main account_admin_main
#include "../userland/base/account-admin/main.c"
#undef main

/* The number of checks that failed, and of those that ran. */
static int failures;
static int checks;

static void check(int condition, const char *what);
static void write_file(const char *path, const char *text);
static void make_files(void);
static void point_autologin(const char *name);
static void set_autologin(const char *text);
static int autologin_is(const char *text);
static int autologin_gone(void);
static int apply(const char *text);
static int run_main(const char *text);
static void test_words(void);
static void test_on(void);
static void test_off(void);
static void test_refused_accounts(void);
static void test_refused_requests(void);
static void test_write_failure(void);
static void test_removal(void);
static void test_caller(void);

/* The caller's account: user, whose primary group is its own. */
static struct passwd *
test_getpwuid(
	uid_t uid)
{
	static char name[] = "user";
	static struct passwd account;

	/* The fields the tool reads. */
	account.pw_name = name;
	account.pw_uid = uid;
	account.pw_gid = 1000;

	/* Succeeded: the caller's account. */
	return &account;
}

/* The password check: "right" is the password, anything else is not. */
static int
test_verify(
	const char *name,
	char *password,
	struct passwd *account,
	char *buffer,
	size_t size)
{
	int same;

	(void)name;
	(void)account;
	(void)buffer;
	(void)size;

	/* Any other word than "right" is refused. */
	same = strcmp(password, "right");
	if (same != 0)
		return EACCES;

	/* Succeeded: the right password. */
	return 0;
}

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

/* Puts a text in a file, replacing it. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	/* The file, emptied first. */
	file = fopen(path, "w");
	check(file != NULL, "a test file could not be made");
	if (file != NULL) {
		(void)fputs(text, file);
		(void)fclose(file);
	}
}

/* The account files: the people of every kind the rule tells apart. */
static void
make_files(void)
{
	write_file(ACCOUNT_PASSWD_FILE,
	    "root:x:0:0:root:/root:/bin/sh\n"
	    "sys:x:500:500:sys:/:/bin/sh\n"
	    "user:x:1000:1000:User:/home/user:/bin/sh\n"
	    "kei:x:1001:1001:Kei:/home/kei:/bin/sh\n"
	    "key:x:1002:1002:Key:/home/key:/bin/sh\n"
	    "lok:x:1003:1003:Lok:/home/lok:/bin/sh\n"
	    "non:x:1004:1004:Non:/home/non:/bin/sh\n"
	    "old:x:1005:1005:Old:/home/old:/bin/sh\n"
	    TEST_NAME_63 ":x:1006:1006:Sixty-three:/home/a:/bin/sh\n"
	    TEST_NAME_64 ":x:1007:1007:Sixty-four:/home/b:/bin/sh\n");
	write_file(ACCOUNT_GROUP_FILE, "wheel:x:0:user\n");
	write_file(ACCOUNT_SHADOW_PATH,
	    "root:$6$x$y:0:0:99999:7:::\n"
	    "sys:$6$x$y:0:0:99999:7:::\n"
	    "user:$6$x$y:0:0:99999:7:::\n"
	    "kei:$6$x$y:0:0:99999:7:::\n"
	    "key:*passkey:0:0:99999:7:::\n"
	    "lok:!$6$x$y:0:0:99999:7:::\n"
	    "non::0:0:99999:7:::\n"
	    "old:$6$x$y:0:0:99999:7::1:\n"
	    TEST_NAME_63 ":$6$x$y:0:0:99999:7:::\n"
	    TEST_NAME_64 ":$6$x$y:0:0:99999:7:::\n");
}

/* Points the automatic login's file at a name in the run's directory. */
static void
point_autologin(
	const char *name)
{
	/* The path the next requests use. */
	(void)snprintf(test_autologin, sizeof(test_autologin), "%s/%s", test_directory, name);
}

/* Puts a text in the file of the automatic login. */
static void
set_autologin(
	const char *text)
{
	/* The usual file, with the text. */
	point_autologin("autologin");
	write_file(test_autologin, text);
}

/* Whether the file of the automatic login holds exactly a text. */
static int
autologin_is(
	const char *text)
{
	char read_text[256];
	FILE *file;
	size_t length;
	int same;

	/* The whole file. */
	file = fopen(test_autologin, "r");
	if (file == NULL)
		return 0;
	length = fread(read_text, 1, sizeof(read_text) - 1U, file);
	(void)fclose(file);
	read_text[length] = '\0';

	/* Compared. */
	same = strcmp(read_text, text);
	if (same != 0)
		return 0;

	/* Succeeded: the file holds the text. */
	return 1;
}

/* Whether the file of the automatic login is not there. */
static int
autologin_gone(void)
{
	struct stat status;
	int found;

	/* Nothing at the path. */
	found = stat(test_autologin, &status);
	if (found != 0 && errno == ENOENT)
		return 1;

	/* Something is there. */
	return 0;
}

/* Reads a Settings request and carries it out for the caller user, as main does after its checks. */
static int
apply(
	const char *text)
{
	static char copy[ADMIN_REQUEST_MAX + 1U];
	struct admin_request request;
	size_t length;
	int reason;

	/* The request read from a copy (the parser cuts its lines in place). */
	length = strlen(text);
	memcpy(copy, text, length + 1U);
	reason = admin_parse(copy, length, 0, &request);
	if (reason != ADMIN_OK)
		return reason;

	/* Carried out. */
	reason = admin_apply(&request, "user");

	/* Succeeded: the tool's answer. */
	return reason;
}

/* Runs the tool's own main with a request on standard input. */
static int
run_main(
	const char *text)
{
	int channel[2];
	int saved;
	int status;
	ssize_t moved;
	size_t length;

	/* The request, in a pipe. */
	status = pipe(channel);
	check(status == 0, "a pipe for the request");
	length = strlen(text);
	moved = write(channel[1], text, length);
	check(moved == (ssize_t)length, "the request is written to the pipe");
	(void)close(channel[1]);

	/* The pipe is descriptor 0 while main runs. */
	saved = dup(STDIN_FILENO);
	(void)dup2(channel[0], STDIN_FILENO);
	(void)close(channel[0]);
	(void)fflush(stdout);
	status = account_admin_main(1, NULL);
	(void)dup2(saved, STDIN_FILENO);
	(void)close(saved);

	/* Succeeded: main's exit status. */
	return status;
}

/* The operation's word and the new reason's word. */
static void
test_words(void)
{
	check(strcmp(admin_operation_word(ADMIN_AUTOMATIC_LOGIN), "automatic-login") == 0, "the operation's word");
	check(strcmp(admin_reason_word(ADMIN_CANNOT_LOG_IN), "cannot-log-in") == 0, "the reason's word");

	/* The words around the new ones keep their places. */
	check(strcmp(admin_operation_word(ADMIN_SYSTEM_LANGUAGE), "system-language") == 0, "system-language's word");
	check(strcmp(admin_operation_word(ADMIN_USER_ADD), "user-add") == 0, "user-add's word");
	check(strcmp(admin_operation_word(ADMIN_USER_REMOVE), "user-remove") == 0, "user-remove's word");
	check(strcmp(admin_operation_word(ADMIN_SYSTEM_TIMEZONE), "system-timezone") == 0, "system-timezone's word");
	check(strcmp(admin_reason_word(ADMIN_BAD_PIN), "bad-pin") == 0, "bad-pin's word");
}

/* On for each account that can sign in. */
static void
test_on(void)
{
	struct stat status;
	int reason;
	int found;

	/* A file the umask would have made 0600 is 0644. */
	(void)umask(077);
	point_autologin("autologin");
	reason = apply("secret\nautomatic-login\nkei\non\n");
	check(reason == ADMIN_OK, "kei on");
	check(autologin_is("kei\n"), "the file is kei and one line end");
	found = stat(test_autologin, &status);
	check(found == 0 && (status.st_mode & 0777) == 0644, "the file's mode is 0644");

	/* Another name replaces it; one may choose oneself. */
	reason = apply("secret\nautomatic-login\nuser\non\n");
	check(reason == ADMIN_OK, "user on");
	check(autologin_is("user\n"), "the file names user only");

	/* A person without a password, with a PIN or a key only. */
	reason = apply("secret\nautomatic-login\nkey\non\n");
	check(reason == ADMIN_OK, "key on");
	check(autologin_is("key\n"), "the file names key");

	/* The longest name sessiond reads, and one byte more. */
	reason = apply("secret\nautomatic-login\n" TEST_NAME_63 "\non\n");
	check(reason == ADMIN_OK, "a name of 63 bytes on");
	check(autologin_is(TEST_NAME_63 "\n"), "the file holds the 63 bytes");
	reason = apply("secret\nautomatic-login\n" TEST_NAME_64 "\non\n");
	check(reason == ADMIN_BAD_NAME, "a name of 64 bytes is refused");
	check(autologin_is(TEST_NAME_63 "\n"), "and the file is as it was");
}

/* Off only empties the file that names the user. */
static void
test_off(void)
{
	struct stat status;
	int reason;
	int found;

	/* Somebody else is named: nothing changes. */
	set_autologin("key\n");
	reason = apply("secret\nautomatic-login\nkei\noff\n");
	check(reason == ADMIN_OK, "kei off while key is named");
	check(autologin_is("key\n"), "the file still names key");

	/* The one named: the file is emptied, not removed. */
	reason = apply("secret\nautomatic-login\nkey\noff\n");
	check(reason == ADMIN_OK, "key off");
	found = stat(test_autologin, &status);
	check(found == 0 && status.st_size == 0, "the file is there and empty");
	check(found == 0 && (status.st_mode & 0777) == 0644, "the emptied file's mode is 0644");

	/* Off again, and an empty file names nobody. */
	reason = apply("secret\nautomatic-login\nkei\noff\n");
	check(reason == ADMIN_OK && autologin_is(""), "kei off with an empty file");

	/* No file: none is made. */
	point_autologin("absent");
	reason = apply("secret\nautomatic-login\nkei\noff\n");
	check(reason == ADMIN_OK, "kei off without a file");
	check(autologin_gone(), "no file is made");

	/* An account that cannot sign in can still be turned off. */
	set_autologin("lok\n");
	reason = apply("secret\nautomatic-login\nlok\noff\n");
	check(reason == ADMIN_OK && autologin_is(""), "lok off empties the file");
}

/* Accounts that are refused; the file stays as it was. */
static void
test_refused_accounts(void)
{
	int reason;

	set_autologin("user\n");
	reason = apply("secret\nautomatic-login\nlok\non\n");
	check(reason == ADMIN_CANNOT_LOG_IN, "a locked account");
	reason = apply("secret\nautomatic-login\nnon\non\n");
	check(reason == ADMIN_CANNOT_LOG_IN, "an empty password");
	reason = apply("secret\nautomatic-login\nold\non\n");
	check(reason == ADMIN_CANNOT_LOG_IN, "an expired account");
	reason = apply("secret\nautomatic-login\nsys\non\n");
	check(reason == ADMIN_ROOT, "a system account");
	reason = apply("secret\nautomatic-login\nroot\non\n");
	check(reason == ADMIN_ROOT, "root");
	reason = apply("secret\nautomatic-login\nroot\noff\n");
	check(reason == ADMIN_ROOT, "root off");
	reason = apply("secret\nautomatic-login\nnobody9\non\n");
	check(reason == ADMIN_NO_SUCH_USER, "no such user");
	reason = apply("secret\nautomatic-login\nnobody9\noff\n");
	check(reason == ADMIN_NO_SUCH_USER, "no such user off");
	check(autologin_is("user\n"), "the file is unchanged by the refusals");

	/* An account without a shadow line cannot sign in. */
	write_file(ACCOUNT_SHADOW_PATH, "user:$6$x$y:0:0:99999:7:::\n");
	reason = apply("secret\nautomatic-login\nkei\non\n");
	check(reason == ADMIN_CANNOT_LOG_IN, "no shadow line");
	check(autologin_is("user\n"), "the file is unchanged without a shadow line");
	make_files();
}

/* Requests that are not understood. */
static void
test_refused_requests(void)
{
	struct admin_request request;
	char copy[64];
	int reason;

	set_autologin("user\n");
	reason = apply("secret\nautomatic-login\nkei\nmaybe\n");
	check(reason == ADMIN_BAD_REQUEST, "neither on nor off");
	reason = apply("secret\nautomatic-login\nkei\n");
	check(reason == ADMIN_BAD_REQUEST, "one argument");
	reason = apply("secret\nautomatic-login\nkei\non\nmore\n");
	check(reason == ADMIN_BAD_REQUEST, "three arguments");

	/* Root's form, without a password, has no such operation. */
	(void)snprintf(copy, sizeof(copy), "automatic-login\nkei\non\n");
	memset(&request, 0, sizeof(request));
	reason = admin_parse(copy, strlen(copy), 1, &request);
	check(reason == ADMIN_BAD_REQUEST, "root's form");
	check(autologin_is("user\n"), "the file is unchanged by the bad requests");
}

/* A file that cannot be written: a failure, and the old file stays. */
static void
test_write_failure(void)
{
	int reason;

	/* The file in a directory that is not there, so nothing can be made beside it. */
	set_autologin("user\n");
	point_autologin("no-such/autologin");
	reason = apply("secret\nautomatic-login\nkei\non\n");
	check(reason == ADMIN_FAILED, "a write that cannot be made is a failure");
	point_autologin("autologin");
	check(autologin_is("user\n"), "the old file stays");

	/* The failure gave the lock back. */
	reason = apply("secret\nautomatic-login\nkei\non\n");
	check(reason == ADMIN_OK && autologin_is("kei\n"), "the change after a failed one goes through");
}

/* A removal takes the file that names the user, and no other. */
static void
test_removal(void)
{
	set_autologin("kei\n");
	admin_autologin_forget("kei");
	check(autologin_gone(), "the removed user's automatic login goes");
	set_autologin("user\n");
	admin_autologin_forget("kei");
	check(autologin_is("user\n"), "another's stays");
	point_autologin("absent");
	admin_autologin_forget("kei");
	check(autologin_gone(), "no file stays no file");
}

/* The caller's checks, through main. */
static void
test_caller(void)
{
	int status;

	set_autologin("user\n");
	test_administrator = 1;
	status = run_main("wrong\nautomatic-login\nkei\non\n");
	check(status == 1, "a wrong password is refused");
	check(autologin_is("user\n"), "a wrong password changes nothing");

	test_administrator = 0;
	status = run_main("right\nautomatic-login\nkei\non\n");
	check(status == 1, "a caller who is not an administrator is refused");
	check(autologin_is("user\n"), "it changes nothing");

	test_administrator = 1;
	status = run_main("right\nautomatic-login\nkei\non\n");
	check(status == 0, "an administrator with the right password");
	check(autologin_is("kei\n"), "the file names kei");
}

/* Runs every case. */
int
main(
	int argc,
	char **argv)
{
	/* The run's directory. */
	if (argc != 2)
		return 2;
	test_directory = argv[1];

	/* The account files every case starts from. */
	make_files();

	/* Every group of checks. */
	test_words();
	test_on();
	test_off();
	test_refused_accounts();
	test_refused_requests();
	test_write_failure();
	test_removal();
	test_caller();

	/* The result. */
	if (failures != 0) {
		printf("account-admin-autologin-host-test: %d of %d checks FAILED\n", failures, checks);
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("account-admin-autologin-host-test: %d checks\n", checks);
	printf("PASS\n");
	return 0;
}
