/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the prompt of login (userland/base/login/main.c, unchanged):
 * an empty line, or one of control characters alone, asks for the name again
 * and does not end login, and the end of the terminal ends it.
 *
 * The password check is a stand-in that notes the name and refuses, so no
 * account is looked up and no shell is started.
 *
 * Build and run with tests/login-prompt-host-test.sh.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define main login_main
#define geteuid test_geteuid
static uid_t test_geteuid(void);
#include "userland/base/login/main.c"
#undef main

/* The name and password of the last check, and how many checks were made. */
static char checked_name[64];
static char checked_password[64];
static int checked;

/* How many cases failed. */
static int failures;

static void run_case(const char *typed, int checks, const char *name, const char *password);

/* Stands in for the superuser. */
static uid_t
test_geteuid(
	void)
{
	return 0;
}

/* Notes what was to be checked, and refuses. */
int
login_verify(
	const char *name,
	char *password,
	struct passwd *account,
	char *buffer,
	size_t size)
{
	(void)account;
	(void)buffer;
	(void)size;
	snprintf(checked_name, sizeof(checked_name), "%s", name);
	snprintf(checked_password, sizeof(checked_password), "%s", password);
	checked++;
	return -1;
}

/* Every name here has a password: the Secure PIN's path is login-passkey-host-test's. */
int
login_without_password(
	const char *name)
{
	(void)name;
	return 0;
}

/* Never asked for such a name; refuses. */
int
login_passkey_check(
	const char *name,
	uid_t uid,
	char *secret,
	const char **said)
{
	(void)name;
	(void)uid;
	(void)secret;
	*said = NULL;
	return 1;
}

/* Runs login on what was typed, and compares what reached the password check. */
static void
run_case(
	const char *typed,
	int checks,
	const char *name,
	const char *password)
{
	char program[] = "login";
	char *arguments[2];
	int ends[2];
	int differs;
	int status;

	checked_name[0] = '\0';
	checked_password[0] = '\0';
	checked = 0;
	arguments[0] = program;
	arguments[1] = NULL;

	/* The typed text becomes the standard input, which then ends. */
	if (pipe(ends) != 0 || write(ends[1], typed, strlen(typed)) != (ssize_t)strlen(typed)) {
		failures++;
		return;
	}
	(void)close(ends[1]);
	(void)dup2(ends[0], STDIN_FILENO);
	(void)close(ends[0]);

	status = login_main(1, arguments);
	differs = strcmp(checked_name, name) != 0 || strcmp(checked_password, password) != 0;
	if (status != 1 || checked != checks || differs) {
		fprintf(stderr, "FAIL: status %d, %d checks, name \"%s\", not \"%s\"\n", status, checked, checked_name, name);
		failures++;
	}
}

/* Runs the cases. */
int
main(
	void)
{
	run_case("bob\nsecret\n", 1, "bob", "secret");
	run_case("\n\n\n\n\n\n\n\nbob\nsecret\n", 1, "bob", "secret");
	run_case("\f\n\f\f\nbob\nsecret\n", 1, "bob", "secret");
	run_case("\fb\177ob\nse\fcret\n", 1, "bob", "se\fcret");
	run_case("\303\251ve\nsecret\n", 1, "\303\251ve", "secret");
	run_case("", 0, "", "");
	run_case("\n\n", 0, "", "");

	/* The result. */
	if (failures != 0) {
		fprintf(stderr, "login-prompt-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	fprintf(stderr, "login-prompt-host-test: PASS (7 cases)\n");
	return 0;
}
