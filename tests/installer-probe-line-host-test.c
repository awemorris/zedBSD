/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for the installer's probe records (system and account) and
 * the user-name lookup against the probe's account table.
 */

#include "userland/desktop/installer/flow.c"

#include <stdio.h>
#include <string.h>

/* Count of failed assertions reported by the run. */
static int test_failures;

static void test_check(int condition, const char *what);
static void test_probe_line(void);
static void test_flow_system_user(void);

/*
 * Stubs for installer symbols outside flow.c and disk.c.
 */
void
inst_log(
	const char *format,
	...)
{
	/* Discards log output during the host test. */
	(void)format;
}

int
inst_helper_probe(
	struct inst_app *app)
{
	/* Pretends the helper started a probe. */
	(void)app;
	return 0;
}

int
inst_helper_releases(
	struct inst_app *app)
{
	/* Pretends the helper started a release listing. */
	(void)app;
	return 0;
}

int
inst_helper_download(
	struct inst_app *app,
	const char *tag)
{
	/* Pretends the helper started a download. */
	(void)app;
	(void)tag;
	return 0;
}

void
inst_helper_stop(
	struct inst_app *app)
{
	/* Nothing to stop in the host test. */
	(void)app;
}

int
inst_helper_request(
	struct inst_app *app,
	uint32_t disk,
	enum inst_job job,
	const char *request)
{
	/* Pretends a helper request succeeded. */
	(void)app;
	(void)disk;
	(void)job;
	(void)request;
	return 0;
}

int
inst_helper_passkey(
	struct inst_app *app,
	const char *request)
{
	/* No security chip is asked in this test. */
	(void)app;
	(void)request;
	return 0;
}

void
inst_helper_end_session(
	struct inst_app *app)
{
	/* No session runs in the host test. */
	(void)app;
}

int
inst_helper_busy(
	const struct inst_app *app)
{
	/* The stub helper is never busy. */
	(void)app;
	return 0;
}

int
inst_catalog_read(
	struct inst_catalog *catalog)
{
	/* Pretends the catalog could not be read. */
	(void)catalog;
	return -1;
}

void
inst_catalog_choose(
	struct inst_catalog *catalog)
{
	/* Nothing to close over in the host test. */
	(void)catalog;
}

int
inst_item_by_dependency(
	const struct inst_catalog *catalog,
	unsigned item)
{
	/* No item depends on another in the host test. */
	(void)catalog;
	(void)item;
	return 0;
}

int
inst_catalog_unit_find(
	const struct inst_catalog *catalog,
	const char *name)
{
	/* No unit exists in the host test's empty catalog. */
	(void)catalog;
	(void)name;
	return -1;
}

int
inst_catalog_has(
	const struct inst_catalog *catalog,
	const char *unit)
{
	/* No unit is selected in the host test. */
	(void)catalog;
	(void)unit;
	return 0;
}

void
inst_packages_read(
	struct inst_app *app)
{
	/* Leaves the package list empty in the host test. */
	(void)app;
}

const char *
kl_tr(
	const char *english)
{
	/* Returns the English string unchanged. */
	return english;
}

int
kl_tr_format(
	char *out,
	size_t size,
	const char *pattern,
	...)
{
	/* The reasons with places are not looked at here. */
	(void)snprintf(out, size, "%s", pattern);
	return 0;
}

uint64_t
kl_clock_us(void)
{
	/* Returns a constant timestamp. */
	return 0ULL;
}

void
kl_scroll_move_to(
	struct kl_scroll *scroll,
	double x,
	double y,
	int glide,
	uint64_t now_us)
{
	/* No UI scroller exists in the host test. */
	(void)scroll;
	(void)x;
	(void)y;
	(void)glide;
	(void)now_us;
}

void
kl_ui_clear_focus(
	struct kl_ui *ui)
{
	/* No UI focus exists in the host test. */
	(void)ui;
}

void
kl_field_set(
	struct kl_field *field,
	const char *text)
{
	/* Stores the initial text in the host test's field struct. */
	(void)snprintf(field->text, sizeof(field->text), "%s", text);
	field->length = strlen(field->text);
}

void
kl_field_set_limit(
	struct kl_field *field,
	size_t limit)
{
	/* Records the field length limit. */
	field->limit = limit;
}

struct kl_system *
kl_app_system(
	struct kl_app *app)
{
	/* No system object exists in the host test. */
	(void)app;
	return NULL;
}

int
kl_system_power_action(
	struct kl_system *system,
	unsigned action,
	uint32_t *request)
{
	/* Power actions are unsupported in the host test. */
	(void)system;
	(void)action;
	(void)request;
	return ENOTSUP;
}

/* Records one assertion outcome. */
static void
test_check(
	int condition,
	const char *what)
{
	/* Prints ok or FAIL and counts failures. */
	if (condition) {
		printf("ok %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	test_failures++;
}

/* Tests inst_probe_line on valid, overflowing, long, bad-uid and short lines. */
static void
test_probe_line(void)
{
	struct inst_probe probe;
	char line[256];
	char long_name[INST_NAME_MAX + 8U];
	unsigned i;
	int result;

	/* Accepts valid system and account records. */
	memset(&probe, 0, sizeof(probe));
	(void)snprintf(line, sizeof(line), "system\tTestBSD");
	result = inst_probe_line(&probe, line);
	test_check(result == 0 && strcmp(probe.system_name, "TestBSD") == 0, "valid system record");

	(void)snprintf(line, sizeof(line), "account\troot\t0");
	result = inst_probe_line(&probe, line);
	test_check(result == 0 && probe.account_count == 1U &&
		   strcmp(probe.account[0].name, "root") == 0 && probe.account[0].uid == 0L,
		   "valid account record");

	/* Discards the 129th account record and still returns 0. */
	for (i = 1U; i < INST_ACCOUNTS_MAX; i++) {
		(void)snprintf(line, sizeof(line), "account\tu%u\t%u", i, 2000U + i);
		result = inst_probe_line(&probe, line);
		if (result != 0)
			break;
	}
	test_check(i == INST_ACCOUNTS_MAX && probe.account_count == INST_ACCOUNTS_MAX, "128 accounts stored");

	(void)snprintf(line, sizeof(line), "account\textra\t9999");
	result = inst_probe_line(&probe, line);
	test_check(result == 0 && probe.account_count == INST_ACCOUNTS_MAX &&
		   strcmp(probe.account[INST_ACCOUNTS_MAX - 1U].name, "u127") == 0,
		   "129th account is discarded with 0");

	/* Rejects an account name that reaches INST_NAME_MAX bytes. */
	memset(long_name, 'a', INST_NAME_MAX);
	long_name[INST_NAME_MAX] = '\0';
	(void)snprintf(line, sizeof(line), "account\t%s\t500", long_name);
	result = inst_probe_line(&probe, line);
	test_check(result == -1 && probe.account_count == INST_ACCOUNTS_MAX, "long account name returns -1");

	/* Rejects non-decimal uids. */
	memset(&probe, 0, sizeof(probe));
	(void)snprintf(line, sizeof(line), "account\tbadtext\tabc");
	result = inst_probe_line(&probe, line);
	test_check(result == -1 && probe.account_count == 0U, "non-decimal uid returns -1");

	(void)snprintf(line, sizeof(line), "account\tbadsuffix\t100x");
	result = inst_probe_line(&probe, line);
	test_check(result == -1 && probe.account_count == 0U, "trailing non-digit uid returns -1");

	(void)snprintf(line, sizeof(line), "account\tbadneg\t-1");
	result = inst_probe_line(&probe, line);
	test_check(result == -1 && probe.account_count == 0U, "negative uid returns -1");

	/* Rejects lines with missing fields or empty account names. */
	(void)snprintf(line, sizeof(line), "account\t\t0");
	result = inst_probe_line(&probe, line);
	test_check(result == -1, "empty account name returns -1");

	(void)snprintf(line, sizeof(line), "system");
	result = inst_probe_line(&probe, line);
	test_check(result == -1, "system without name returns -1");

	(void)snprintf(line, sizeof(line), "account\troot");
	result = inst_probe_line(&probe, line);
	test_check(result == -1, "account without uid returns -1");
}

/* Tests flow_system_user and system name propagation from probe records. */
static void
test_flow_system_user(void)
{
	static struct inst_app app;
	char line[128];
	int refused;

	/* Starts with ZEDBSD_OS_NAME and updates only when system_name is non-empty. */
	memset(&app, 0, sizeof(app));
	inst_flow_start(&app);
	test_check(strcmp(app.os_name, ZEDBSD_OS_NAME) == 0, "initial os_name is ZEDBSD_OS_NAME");

	(void)snprintf(line, sizeof(line), "end");
	flow_probe_line(&app, line);
	test_check(strcmp(app.os_name, ZEDBSD_OS_NAME) == 0, "empty system_name keeps ZEDBSD_OS_NAME");

	memset(&app.incoming, 0, sizeof(app.incoming));
	(void)snprintf(line, sizeof(line), "system\tProbeOS");
	flow_probe_line(&app, line);
	(void)snprintf(line, sizeof(line), "account\troot\t0");
	flow_probe_line(&app, line);
	(void)snprintf(line, sizeof(line), "account\tliveuser\t1000");
	flow_probe_line(&app, line);
	(void)snprintf(line, sizeof(line), "end");
	flow_probe_line(&app, line);
	test_check(strcmp(app.os_name, "ProbeOS") == 0, "non-empty system_name updates os_name");

	/* Refuses uid 0 (root), allows uid 1000, and allows an absent name. */
	refused = flow_system_user(&app, "root");
	test_check(refused == 1, "root (uid 0) is refused");

	refused = flow_system_user(&app, "liveuser");
	test_check(refused == 0, "uid 1000 account is not refused");

	refused = flow_system_user(&app, "absent");
	test_check(refused == 0, "absent account name is not refused");

	/* Does not refuse from an empty account table. */
	app.probe.account_count = 0U;
	refused = flow_system_user(&app, "root");
	test_check(refused == 0, "empty account table does not refuse");
}

/*
 * Runs the probe-line and system-user host checks.
 */
int
main(void)
{
	/* Runs both test suites and summarizes the result. */
	test_probe_line();
	test_flow_system_user();
	printf("installer-probe-line-host-test: %s (%d failures)\n",
	       test_failures == 0 ? "PASS" : "FAIL",
	       test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}
