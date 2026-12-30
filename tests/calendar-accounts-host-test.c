/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the entries of Calendar's menu for the online accounts: Add
 * Online Account and the view's row that adds one launch Settings on their
 * page, a launch that fails is told, Sync Now asks the daemon, and every other
 * action goes to the view.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define main calendar_app_main
#include "userland/desktop/calendar/main.c"
#undef main

static void test_check(int passed, const char *what);

static unsigned test_failures;

/* What was launched, and the error to give. */
static unsigned launch_calls;
static char launched[256];
static struct kl_window *launch_from;
static int launch_error;

/* How often the daemon was asked to synchronize. */
static unsigned sync_calls;

/* The last action given to the view, and the last notice. */
static unsigned view_action;
static const char *view_notice;

/* Remembers what is launched, the arguments joined with a space. */
int
kl_launch(
	struct kl_app *app,
	const struct kl_launch_options *options)
{
	size_t length;
	size_t index;

	UNUSED_PARAMETER(app);
	launch_calls++;
	launch_from = options->from;
	launched[0] = '\0';
	for (index = 0U; options->argv[index] != NULL; index++) {
		length = strlen(launched);
		(void)snprintf(launched + length, sizeof(launched) - length, "%s%s", index == 0U ? "" : " ", options->argv[index]);
	}
	return launch_error;
}

void
cf_sync(
	struct cf_feed *feed)
{
	UNUSED_PARAMETER(feed);
	sync_calls++;
}

uint64_t
kl_clock_us(void)
{
	return 1U;
}

const char *
kl_tr(
	const char *text)
{
	return text;
}

void
cal_view_action(
	struct cal_view *view,
	unsigned action,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(now_us);
	view_action = action;
}

void
cal_view_notice(
	struct cal_view *view,
	const char *message,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(now_us);
	view_notice = message;
}

/* Counts and tells a check that failed. */
static void
test_check(
	int passed,
	const char *what)
{
	if (passed)
		return;
	test_failures++;
	printf("FAILED: %s\n", what);
}

/* Runs the checks. */
int
main(void)
{
	static struct cal_window calendar;
	const struct kl_menu_entry *online;
	size_t index;

	/* The entry is in the menu. */
	calendar.window = (struct kl_window *)(void *)&calendar;
	online = NULL;
	for (index = 0U; index < sizeof(cal_menu) / sizeof(cal_menu[0]); index++) {
		if (strcmp(cal_menu[index].label, "Add Online Account") == 0)
			online = &cal_menu[index];
	}
	test_check(online != NULL, "the entry is in the menu");
	if (online == NULL) {
		printf("calendar-accounts: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* It launches Settings on the accounts' page from this window, and the view hears nothing. */
	cal_action(&calendar, online->action);
	test_check(launch_calls == 1U && strcmp(launched, "/usr/bin/settings cloud") == 0, "Settings opens on the accounts' page");
	test_check(launch_from == calendar.window, "the launch is from the window");
	test_check(view_action == 0U && view_notice == NULL, "the view hears nothing");

	/* A launch that fails is told. */
	launch_error = ENOENT;
	cal_action(&calendar, online->action);
	test_check(view_notice != NULL && strcmp(view_notice, "Settings could not be opened.") == 0, "a failure is told");

	/* The view's row that adds an account opens Settings too; Sync Now asks the daemon and launches nothing. */
	launch_error = 0;
	cal_action(&calendar, CAL_ACTION_ACCOUNTS);
	test_check(launch_calls == 3U && strcmp(launched, "/usr/bin/settings cloud") == 0, "the view's row opens Settings");
	cal_action(&calendar, CAL_ACTION_SYNC);
	test_check(sync_calls == 1U && launch_calls == 3U && view_action == 0U, "Sync Now asks the daemon");

	/* The other actions stay the view's. */
	cal_action(&calendar, CAL_ACTION_TODAY);
	test_check(view_action == CAL_ACTION_TODAY && launch_calls == 3U, "Today goes to the view");

	if (test_failures != 0U) {
		printf("calendar-accounts: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("calendar-accounts: PASS\n");
	return 0;
}
