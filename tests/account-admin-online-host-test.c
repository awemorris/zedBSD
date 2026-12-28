/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for account-admin's removal of accountd's files
 * (userland/base/account-admin/main.c compiled unchanged, the directory of
 * the users' files replaced by one of the test's): removing a user takes the
 * three files of the user's ID ("<uid>", "<uid>.new" and "<uid>.bad") and no
 * other, a file that cannot be removed stops the removal, and a password reset
 * keeps them all.
 *
 *   account-admin-online-host-test DIRECTORY
 *
 * DIRECTORY must be new and empty.  The account files of the test are in it
 * too.  The host must have no /etc/passkey, which the tool reads.  The last
 * line is "PASS" or "FAIL".
 */

#include <sys/stat.h>
#include <sys/types.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * The users' directory in the test's own, which the include below uses; short
 * enough that the tool's paths, built in ADMIN_PATH_MAX bytes, hold it.
 */
static char test_users[256];
#define ADMIN_ONLINE_DIRECTORY	test_users

/* The tool's own main is not the test's. */
#define main account_admin_main
#include "../userland/base/account-admin/main.c"
#undef main

/* The number of checks that failed. */
static int failures;

static void check(int condition, const char *what);
static void touch_file(const char *name);
static int there(const char *name);
static void make_files(void);
static void load_text(struct admin_text *text, const char *path, const char *content);
static void load(struct admin_files *files, const char *directory);
static void unload(struct admin_files *files);
static int passwd_has(const struct admin_files *files, const char *name);

/* Counts and reports a failed check. */
static void
check(
	int condition,
	const char *what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Makes an empty file in the users' directory. */
static void
touch_file(
	const char *name)
{
	char path[1100];
	FILE *file;

	(void)snprintf(path, sizeof(path), "%s/%s", test_users, name);
	file = fopen(path, "w");
	check(file != NULL, "a test file could not be made");
	if (file != NULL)
		(void)fclose(file);
}

/* Whether a name is in the users' directory. */
static int
there(
	const char *name)
{
	struct stat status;
	char path[1100];

	(void)snprintf(path, sizeof(path), "%s/%s", test_users, name);
	return stat(path, &status) == 0;
}

/* The files of user 1001, and files of others whose names are near. */
static void
make_files(
	void)
{
	touch_file("1001");
	touch_file("1001.new");
	touch_file("1001.bad");
	touch_file("1002");
	touch_file("10010");
	touch_file("100.bad");
}

/* Fills one account file of the request, on disk too. */
static void
load_text(
	struct admin_text *text,
	const char *path,
	const char *content)
{
	FILE *file;
	size_t length;

	length = strlen(content);
	text->path = strdup(path);
	text->mode = 0644;
	text->original = malloc(ADMIN_OUTPUT_MAX);
	text->text = malloc(ADMIN_OUTPUT_MAX);
	memcpy(text->original, content, length);
	memcpy(text->text, content, length);
	text->original_length = length;
	text->length = length;
	file = fopen(path, "w");
	check(file != NULL, "an account file could not be made");
	if (file != NULL) {
		(void)fwrite(content, 1, length, file);
		(void)fclose(file);
	}
}

/* The three account files with root and alice, who is user 1001. */
static void
load(
	struct admin_files *files,
	const char *directory)
{
	char path[1100];

	memset(files, 0, sizeof(*files));
	(void)snprintf(path, sizeof(path), "%s/passwd", directory);
	load_text(&files->texts[ADMIN_FILE_PASSWD], path,
	    "root:x:0:0:root:/root:/bin/sh\nalice:x:1001:1001:Alice:/home/alice:/bin/sh\n");
	(void)snprintf(path, sizeof(path), "%s/group", directory);
	load_text(&files->texts[ADMIN_FILE_GROUP], path, "wheel:x:0:root\nalice:x:1001:\n");
	(void)snprintf(path, sizeof(path), "%s/shadow", directory);
	load_text(&files->texts[ADMIN_FILE_SHADOW], path, "root:*:0:0:99999:7:::\nalice:*:0:0:99999:7:::\n");
	files->scratch = malloc(ADMIN_OUTPUT_MAX);
	files->day = 20000;
}

/* Frees the texts of the request. */
static void
unload(
	struct admin_files *files)
{
	int i;

	for (i = 0; i < ADMIN_FILE_COUNT; i++) {
		free((char *)files->texts[i].path);
		free(files->texts[i].original);
		free(files->texts[i].text);
	}
	free(files->scratch);
}

/* Whether the passwd file on disk has a line of a name. */
static int
passwd_has(
	const struct admin_files *files,
	const char *name)
{
	const struct admin_text *passwd;
	char text[4096];
	FILE *file;
	size_t length;

	passwd = &files->texts[ADMIN_FILE_PASSWD];
	file = fopen(passwd->path, "r");
	if (file == NULL) {
		check(0, "the passwd file could not be read");
		return 0;
	}
	length = fread(text, 1, sizeof(text), file);
	(void)fclose(file);
	return admin_number_field(text, length, name, 2U) >= 0;
}

/* Runs the tests in a directory. */
int
main(
	int argc,
	char **argv)
{
	struct admin_files files;
	struct admin_request request;
	struct admin_after after;
	struct stat status;
	char path[1100];
	int result;

	if (argc != 2)
		return 2;
	if (stat("/etc/passkey", &status) == 0) {
		printf("FAIL: this host has /etc/passkey, which the tool would read\n");
		return 1;
	}
	(void)snprintf(test_users, sizeof(test_users), "%s/users", argv[1]);

	/* Before the directory is there, there is nothing to take. */
	check(admin_online_forget(1001) == 0, "a missing directory is not an error");
	check(mkdir(test_users, 0700) == 0, "the users' directory could not be made");
	check(admin_online_forget(1001) == 0, "no file is not an error");

	/* The three files of the user, and no other. */
	make_files();
	check(admin_online_forget(1001) == 0, "the files are removed");
	check(!there("1001") && !there("1001.new") && !there("1001.bad"), "the user's three files are gone");
	check(there("1002") && there("10010") && there("100.bad"), "the others' files stay");

	/* A password reset keeps them. */
	make_files();
	load(&files, argv[1]);
	memset(&request, 0, sizeof(request));
	request.name = "alice";
	request.fresh = "Long-enough-password-9";
	request.operation = ADMIN_RESET_PASSWORD;
	result = admin_reset(&files, &request);
	check(result == ADMIN_OK, "the password is reset");
	check(there("1001") && there("1001.new") && there("1001.bad"), "a reset keeps the files");
	unload(&files);

	/* A removal takes them, and the account with them. */
	load(&files, argv[1]);
	memset(&request, 0, sizeof(request));
	memset(&after, 0, sizeof(after));
	request.name = "alice";
	request.operation = ADMIN_USER_REMOVE;
	request.by_root = 1;
	request.force = 1;
	result = admin_remove(&files, &request, "root", &after);
	check(result == ADMIN_OK, "the user is removed");
	check(!passwd_has(&files, "alice"), "alice has no passwd line");
	check(!there("1001") && !there("1001.new") && !there("1001.bad"), "the removal takes the files");
	check(there("1002") && there("10010") && there("100.bad"), "the removal leaves the others' files");
	unload(&files);

	/* One that cannot be removed (a directory in its place) stops the removal. */
	(void)snprintf(path, sizeof(path), "%s/1001.new", test_users);
	check(mkdir(path, 0700) == 0, "the obstacle could not be made");
	load(&files, argv[1]);
	memset(&request, 0, sizeof(request));
	memset(&after, 0, sizeof(after));
	request.name = "alice";
	request.operation = ADMIN_USER_REMOVE;
	request.by_root = 1;
	request.force = 1;
	result = admin_remove(&files, &request, "root", &after);
	check(result == ADMIN_FAILED, "the removal is stopped");
	check(passwd_has(&files, "alice"), "alice stays");
	unload(&files);

	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
