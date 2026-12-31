/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Updates page (SE_PAGE_UPDATES): shows the installed system version,
 * checks for newer releases and package versions with "sysinst -m list -u" (an
 * ordinary process: it needs no administrator), and installs updates with
 * the sysinst-upgrade action, which runs "sysinst -m upgrade" as an
 * administrator.  -m asks for the lines that other programs read; what the two
 * print is read in updates-check.c.
 */

#include "settings.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define UPDATES_CHECK		1
#define UPDATES_INSTALL		2
#define UPDATES_REBOOT		3

/* The exit status "sysinst upgrade" ends with when it put a kernel or a root file system down and a later step failed. */
#define UPDATES_EXIT_PARTIAL	3

static void updates_read_version(struct se_app *app);
static void updates_ensure_loaded(struct se_app *app);
static void updates_start_action(struct se_app *app, const char *action, unsigned kind);
static void updates_handle_list_line(struct se_updates *u, const char *line);
static void updates_handle_upgrade_line(struct se_app *app, const char *line);
static void updates_finish_check(struct se_updates *u, unsigned exit_kind, int exit_code);
static void updates_finish_upgrade(struct se_app *app, unsigned exit_kind, int exit_code);

static void
updates_read_version(
	struct se_app *app)
{
	struct se_updates *u;

	/* Copies the release tag held by the application, or "Unknown" when empty or not arrived yet. */
	u = &app->updates;
	if (app->install.release[0] != '\0')
		(void)snprintf(u->current, sizeof(u->current), "%s", app->install.release);
	else
		(void)snprintf(u->current, sizeof(u->current), "%s", kl_tr("Unknown"));
}

static void
updates_ensure_loaded(struct se_app *app)
{
	struct se_updates *u = &app->updates;

	if (u->loaded)
		return;
	u->loaded = 1;
	u->state = SE_UPDATES_IDLE;
	se_machine_want(app, KL_MACHINE_INSTALL);
	updates_read_version(app);
	snprintf(u->status, sizeof(u->status), "%s", kl_tr("Not checked yet."));
}

static void
updates_start_action(struct se_app *app, const char *action, unsigned kind)
{
	const char *const list_argv[] = { "/sbin/sysinst", "-m", "list", "-u", NULL };
	const char *const upgrade_argv[] = { "-m", "upgrade", NULL };
	struct se_updates *u = &app->updates;
	int err;

	if (u->proc != NULL || app->kl_app == NULL)
		return;

	if (kind == 1U) {
		struct kl_process_options proc_opts;

		memset(&proc_opts, 0, sizeof(proc_opts));
		proc_opts.argv = list_argv;
		proc_opts.streams = KL_PROCESS_OUTPUT | KL_PROCESS_ERROR;
		err = kl_process_start(app->kl_app, &proc_opts, &u->proc);
	} else {
		struct kl_admin_options opts;

		if (app->system == NULL)
			return;
		memset(&opts, 0, sizeof(opts));
		opts.action = action;
		opts.argv = upgrade_argv;
		opts.streams = KL_PROCESS_OUTPUT | KL_PROCESS_ERROR;
		opts.window = app->kl_window;
		err = kl_process_start_admin(app->kl_app, app->system, &opts, &u->proc);
	}
	if (err != 0) {
		u->state = SE_UPDATES_ERROR;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Could not start update action."));
		snprintf(u->error_line, sizeof(u->error_line), "%s", strerror(err));
		app->dirty = 1;
		return;
	}

	u->proc_kind = kind;
	u->available[0] = '\0';
	u->error_line[0] = '\0';
	u->reboot_required = 0;
	u->warned = 0;
	se_check_reset(&u->check);
	if (kind == 1U) {
		u->state = SE_UPDATES_CHECKING;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Checking for updates..."));
	} else {
		u->state = SE_UPDATES_UPGRADING;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Starting update..."));
	}
	app->dirty = 1;
}

static void
updates_handle_list_line(struct se_updates *u, const char *line)
{
	/* The row is kept; what it comes to is told when the command has ended. */
	se_check_line(&u->check, line);
}

static void
updates_handle_upgrade_line(struct se_app *app, const char *line)
{
	struct se_updates *u;
	const char *argument;
	unsigned kind;

	u = &app->updates;

	/* Tells what the line says. */
	argument = "";
	kind = se_upgrade_line(line, &argument);

	/* Shows the step, or notes how the run ended. */
	switch (kind) {
	case SE_LINE_UPDATE:
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Checking release..."));
		break;
	case SE_LINE_DOWNLOAD:
		kl_tr_format(u->status, sizeof(u->status), kl_tr("Downloading {1}..."), argument, (const char *)NULL);
		break;
	case SE_LINE_STAGING:
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Staging update..."));
		break;
	case SE_LINE_APPLYING:
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Applying update..."));
		break;
	case SE_LINE_KERNEL:
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Installing kernel..."));
		break;
	case SE_LINE_PRUNING:
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Removing old files..."));
		break;
	case SE_LINE_DEFAULTS:
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Installing default packages..."));
		break;
	case SE_LINE_PACKAGES:
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Updating packages..."));
		break;
	case SE_LINE_STEP_OTHER:
		snprintf(u->status, sizeof(u->status), "%s", argument);
		break;
	case SE_LINE_WARN:
		/* A step failed and the run goes on; the warning is what the page shows as the details. */
		snprintf(u->error_line, sizeof(u->error_line), "%s", argument);
		u->warned = 1;
		break;
	case SE_LINE_DONE_CURRENT:
		u->state = SE_UPDATES_UP_TO_DATE;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("System is up to date."));
		break;
	case SE_LINE_DONE_UPGRADED:
		/* Only packages changed: nothing has to be restarted. */
		u->state = SE_UPDATES_DONE;
		u->reboot_required = 0;
		(void)se_machine_ask_now(app, KL_MACHINE_INSTALL);
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Updated."));
		break;
	case SE_LINE_DONE_REBOOT:
		u->state = SE_UPDATES_DONE;
		u->reboot_required = 1;
		(void)se_machine_ask_now(app, KL_MACHINE_INSTALL);
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Update installed. Restart to finish."));
		break;
	default:
		break;
	}
}

static void
updates_finish_check(struct se_updates *u, unsigned exit_kind, int exit_code)
{
	char tag[SE_CHECK_TEXT];
	char number[16];
	char packages_text[64];
	char summary[160];
	unsigned packages;
	unsigned result;

	/* A check that failed, or that could not tell, is not an answer about the updates. */
	if (exit_kind != KL_PROCESS_EXITED || exit_code != 0) {
		u->state = SE_UPDATES_ERROR;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Could not check for updates."));
		return;
	}
	result = se_check_result(&u->check, tag, sizeof(tag), &packages);
	if (result == SE_CHECK_UNKNOWN) {
		u->state = SE_UPDATES_ERROR;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Could not check for updates."));
		return;
	}

	/* Nothing is newer. */
	if (result == SE_CHECK_CURRENT) {
		u->state = SE_UPDATES_UP_TO_DATE;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("System is up to date."));
		return;
	}

	/* How many packages, in words. */
	packages_text[0] = '\0';
	if (packages != 0U) {
		snprintf(number, sizeof(number), "%u", packages);
		kl_tr_format(packages_text, sizeof(packages_text), kl_trn("{1} package", "{1} packages", (unsigned long)packages), number, (const char *)NULL);
	}

	/* What is to be installed: the release, the packages, or both. */
	if (tag[0] != '\0' && packages != 0U)
		kl_tr_format(summary, sizeof(summary), kl_tr("{1} and {2}"), tag, packages_text, (const char *)NULL);
	else if (tag[0] != '\0')
		snprintf(summary, sizeof(summary), "%s", tag);
	else
		snprintf(summary, sizeof(summary), "%s", packages_text);

	/* The page offers the update. */
	u->state = SE_UPDATES_AVAILABLE;
	snprintf(u->available, sizeof(u->available), "%s", summary);
	kl_tr_format(u->status, sizeof(u->status), kl_tr("Update available: {1}"), summary, (const char *)NULL);
}

static void
updates_finish_upgrade(struct se_app *app, unsigned exit_kind, int exit_code)
{
	struct se_updates *u;

	u = &app->updates;

	/* An update that was cancelled or killed. */
	if (exit_kind != KL_PROCESS_EXITED) {
		u->state = SE_UPDATES_ERROR;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Update action was cancelled or failed."));
		return;
	}

	/* A kernel or a root file system was put down and a later step failed: it takes a restart, with the warnings shown. */
	if (exit_code == UPDATES_EXIT_PARTIAL) {
		u->state = SE_UPDATES_DONE;
		u->reboot_required = 1;
		(void)se_machine_ask_now(app, KL_MACHINE_INSTALL);
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Update installed with warnings. Restart to finish."));
		return;
	}

	/* Any other failure. */
	if (exit_code != 0) {
		u->state = SE_UPDATES_ERROR;
		snprintf(u->status, sizeof(u->status), "%s (%d)", kl_tr("Update action failed."), exit_code);
		return;
	}

	/* Ended without a line that says how: the system was changed and has to be restarted. */
	if (u->state == SE_UPDATES_UPGRADING) {
		u->state = SE_UPDATES_DONE;
		u->reboot_required = 1;
		(void)se_machine_ask_now(app, KL_MACHINE_INSTALL);
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Update installed. Restart to finish."));
	}
}

/*
 * Replaces the installed version shown by the Updates page from the latest
 * install state answered by the desktop.
 */
void
se_updates_copy(
	struct se_app *app)
{
	struct se_updates *u;
	char previous[64];

	/* Updates the version string and marks the page dirty when shown and changed. */
	u = &app->updates;
	(void)snprintf(previous, sizeof(previous), "%s", u->current);
	updates_read_version(app);
	if (u->loaded && strcmp(previous, u->current) != 0)
		app->dirty = 1;
}

void
se_updates_process_event(
	struct se_app *app,
	struct kl_process *process,
	unsigned ready)
{
	struct se_updates *u = &app->updates;
	char line[256];
	unsigned exit_kind;
	int exit_code = 0;

	if (u->proc == NULL || process != u->proc)
		return;

	if ((ready & KL_PROCESS_READY_OUTPUT) != 0U) {
		while (kl_process_read_line(process, KL_PROCESS_OUTPUT, line, sizeof(line)) != 0) {
			if (u->proc_kind == 1U)
				updates_handle_list_line(u, line);
			else if (u->proc_kind == 2U)
				updates_handle_upgrade_line(app, line);
			app->dirty = 1;
		}
	}

	if ((ready & KL_PROCESS_READY_ERROR) != 0U) {
		while (kl_process_read_line(process, KL_PROCESS_ERROR, line, sizeof(line)) != 0) {
			/* A warning of the update stays as the details over what the command says on its error output. */
			if (line[0] != '\0' && !u->warned)
				snprintf(u->error_line, sizeof(u->error_line), "%s", line);
			app->dirty = 1;
		}
	}

	if ((ready & KL_PROCESS_READY_EXIT) != 0U) {
		exit_kind = kl_process_exit(process, &exit_code);
		if (u->proc_kind == 1U)
			updates_finish_check(u, exit_kind, exit_code);
		else
			updates_finish_upgrade(app, exit_kind, exit_code);
		kl_process_close(u->proc);
		u->proc = NULL;
		u->proc_kind = 0U;
		app->dirty = 1;
	}
}

void
se_updates_close(struct se_app *app)
{
	struct se_updates *u = &app->updates;

	if (u->proc != NULL) {
		kl_process_close(u->proc);
		u->proc = NULL;
		u->proc_kind = 0U;
	}
}

int
se_updates_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct se_updates *u = &app->updates;
	int rows;
	int height;
	int y;
	int right;
	int busy;
	int check_w;
	int install_w;
	int reboot_w;

	updates_ensure_loaded(app);

	rows = 3;
	if (u->error_line[0] != '\0' && (u->state == SE_UPDATES_ERROR || (u->state == SE_UPDATES_DONE && u->warned)))
		rows = 4;
	height = se_card_height(rows, 1) + 50;

	y = se_card_begin(app, canvas, x, top, width, height,
	    kl_tr("System Update"),
	    kl_tr("Check for and install system and package updates."));
	y = se_row_value(app, canvas, x, y, width, kl_tr("Package"), "zedBSD", 0);
	y = se_row_value(app, canvas, x, y, width, kl_tr("Installed"), u->current, 0);
	y = se_row_value(app, canvas, x, y, width, kl_tr("Status"), u->status, rows == 3);
	if (rows == 4)
		y = se_row_value(app, canvas, x, y, width, kl_tr("Details"), u->error_line, 1);

	right = x + width - 20;
	busy = (u->state == SE_UPDATES_CHECKING || u->state == SE_UPDATES_UPGRADING);
	if (u->state == SE_UPDATES_DONE && u->reboot_required) {
		reboot_w = se_button_width(app, kl_tr("Restart Now"));
		(void)se_button_draw(app, canvas, right - reboot_w, y + 8,
		    kl_tr("Restart Now"), 1, 1, UPDATES_REBOOT);
	} else if (u->state == SE_UPDATES_AVAILABLE) {
		install_w = se_button_width(app, kl_tr("Install Update"));
		check_w = se_button_width(app, kl_tr("Check for Updates"));
		(void)se_button_draw(app, canvas, right - install_w, y + 8,
		    kl_tr("Install Update"), 1, 1, UPDATES_INSTALL);
		(void)se_button_draw(app, canvas, right - install_w - 8 - check_w, y + 8,
		    kl_tr("Check for Updates"), 0, 1, UPDATES_CHECK);
	} else {
		check_w = se_button_width(app, kl_tr("Check for Updates"));
		(void)se_button_draw(app, canvas, right - check_w, y + 8,
		    kl_tr("Check for Updates"), 1, !busy, UPDATES_CHECK);
	}

	return top + height;
}

void
se_updates_press(
	struct se_app *app,
	int index)
{
	uint32_t req = 0U;

	if (index == UPDATES_CHECK) {
		updates_start_action(app, "sysinst-list", 1U);
	} else if (index == UPDATES_INSTALL) {
		updates_start_action(app, "sysinst-upgrade", 2U);
	} else if (index == UPDATES_REBOOT && app->system != NULL) {
		(void)kl_system_power_action(app->system, KL_POWER_REBOOT, &req);
	}
}
