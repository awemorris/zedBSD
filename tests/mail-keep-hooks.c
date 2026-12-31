/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test hooks of mailsync's build for tests/mail-keep-host-test.c:
 * the environment says where the daemon kills or stops itself while it keeps
 * or removes an account, and which write of the keeping fails.
 */

#include <signal.h>
#include <stdlib.h>
#include <string.h>

void mail_keep_test_point(const char *point);
int ol_keep_test_fail_hook(const char *point);
void ol_leave_test_stop_hook(const char *tag);

/* Whether the environment's variable names this point. */
static int
hook_at(
	const char *variable,
	const char *point)
{
	const char *wanted;

	wanted = getenv(variable);
	return wanted != NULL && strcmp(wanted, point) == 0;
}

/* Kills the daemon at MAIL_KEEP_KILL, or stops it once at MAIL_KEEP_STOP. */
void
mail_keep_test_point(
	const char *point)
{
	static int stopped;
	int here;

	here = hook_at("MAIL_KEEP_KILL", point);
	if (here)
		(void)raise(SIGKILL);
	here = hook_at("MAIL_KEEP_STOP", point);
	if (here && !stopped) {
		stopped = 1;
		(void)raise(SIGSTOP);
	}
}

/* Fails the step of the keeping MAIL_KEEP_FULL names, as a full disk. */
int
ol_keep_test_fail_hook(
	const char *point)
{
	return hook_at("MAIL_KEEP_FULL", point);
}

/* Kills the daemon at the step of the removal MAIL_LEAVE_KILL names. */
void
ol_leave_test_stop_hook(
	const char *tag)
{
	int here;

	here = hook_at("MAIL_LEAVE_KILL", tag);
	if (here)
		(void)raise(SIGKILL);
}
