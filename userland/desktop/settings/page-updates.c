/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Updates page (SE_PAGE_UPDATES): shows the installed base-system
 * version, checks for newer releases via sysinst-list, and installs
 * updates via sysinst-upgrade.
 */

#include "settings.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define UPDATES_VERSION_PATH	"/var/db/sysinst/version"
#define UPDATES_CHECK		1
#define UPDATES_INSTALL		2
#define UPDATES_REBOOT		3

static void
updates_read_version(struct se_updates *u)
{
	FILE *fp;
	char line[128];

	snprintf(u->current, sizeof(u->current), "%s", "unknown");
	fp = fopen(UPDATES_VERSION_PATH, "r");
	if (fp == NULL)
		return;
	while (fgets(line, (int)sizeof(line), fp) != NULL) {
		size_t len = strlen(line);
		while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r'))
			line[--len] = '\0';
		if (strncmp(line, "tag=", 4) == 0 && line[4] != '\0') {
			snprintf(u->current, sizeof(u->current), "%s", line + 4);
			break;
		}
	}
	fclose(fp);
}

static void
updates_ensure_loaded(struct se_app *app)
{
	struct se_updates *u = &app->updates;

	if (u->loaded)
		return;
	u->loaded = 1;
	u->state = SE_UPDATES_IDLE;
	updates_read_version(u);
	snprintf(u->status, sizeof(u->status), "%s", kl_tr("Not checked yet."));
}

static void
updates_start_action(struct se_app *app, const char *action, unsigned kind)
{
	const char *const list_argv[] = { "/sbin/sysinst", "list-upgrade", NULL };
	const char *const upgrade_argv[] = { "upgrade", NULL };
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
	char pkg[64];
	char cur[64];
	char next[64];

	if (sscanf(line, "%63s\t%63s\t%63s", pkg, cur, next) == 3 &&
	    strcmp(pkg, "base-system") == 0) {
		if (strcmp(next, "up") == 0) {
			u->state = SE_UPDATES_UP_TO_DATE;
			snprintf(u->status, sizeof(u->status), "%s", kl_tr("System is up to date."));
		} else {
			u->state = SE_UPDATES_AVAILABLE;
			snprintf(u->available, sizeof(u->available), "%s", next);
			kl_tr_format(u->status, sizeof(u->status), kl_tr("Update available: {1}"), next, (const char *)NULL);
		}
	}
}

static void
updates_handle_upgrade_line(struct se_updates *u, const char *line)
{
	if (strncmp(line, "STEP ", 5) == 0) {
		if (strcmp(line + 5, "checking") == 0)
			snprintf(u->status, sizeof(u->status), "%s", kl_tr("Checking release..."));
		else if (strncmp(line + 5, "downloading ", 12) == 0)
			kl_tr_format(u->status, sizeof(u->status), kl_tr("Downloading {1}..."), line + 17, (const char *)NULL);
		else if (strcmp(line + 5, "staging") == 0)
			snprintf(u->status, sizeof(u->status), "%s", kl_tr("Staging update..."));
		else if (strcmp(line + 5, "applying") == 0)
			snprintf(u->status, sizeof(u->status), "%s", kl_tr("Applying update..."));
		else
			snprintf(u->status, sizeof(u->status), "%s", line + 5);
	} else if (strcmp(line, "DONE up-to-date") == 0) {
		u->state = SE_UPDATES_UP_TO_DATE;
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("System is up to date."));
	} else if (strcmp(line, "DONE reboot-required") == 0) {
		u->state = SE_UPDATES_DONE;
		u->reboot_required = 1;
		updates_read_version(u);
		snprintf(u->status, sizeof(u->status), "%s", kl_tr("Update installed. Restart to finish."));
	}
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
				updates_handle_upgrade_line(u, line);
			app->dirty = 1;
		}
	}

	if ((ready & KL_PROCESS_READY_ERROR) != 0U) {
		while (kl_process_read_line(process, KL_PROCESS_ERROR, line, sizeof(line)) != 0) {
			if (line[0] != '\0')
				snprintf(u->error_line, sizeof(u->error_line), "%s", line);
			app->dirty = 1;
		}
	}

	if ((ready & KL_PROCESS_READY_EXIT) != 0U) {
		exit_kind = kl_process_exit(process, &exit_code);
		if (exit_kind != KL_PROCESS_EXITED || exit_code != 0) {
			u->state = SE_UPDATES_ERROR;
			if (exit_kind != KL_PROCESS_EXITED)
				snprintf(u->status, sizeof(u->status), "%s", kl_tr("Update action was cancelled or failed."));
			else
				snprintf(u->status, sizeof(u->status), "%s (%d)", kl_tr("Update action failed."), exit_code);
		} else if (u->proc_kind == 1U && u->state == SE_UPDATES_CHECKING) {
			u->state = SE_UPDATES_UP_TO_DATE;
			snprintf(u->status, sizeof(u->status), "%s", kl_tr("System is up to date."));
		} else if (u->proc_kind == 2U && u->state == SE_UPDATES_UPGRADING) {
			u->state = SE_UPDATES_DONE;
			u->reboot_required = 1;
			updates_read_version(u);
			snprintf(u->status, sizeof(u->status), "%s", kl_tr("Update installed. Restart to finish."));
		}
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

	rows = (u->state == SE_UPDATES_ERROR && u->error_line[0] != '\0') ? 4 : 3;
	height = se_card_height(rows, 1) + 50;

	y = se_card_begin(app, canvas, x, top, width, height,
	    kl_tr("System Update"),
	    kl_tr("Check for and install base-system updates."));
	y = se_row_value(app, canvas, x, y, width, kl_tr("Package"), "base-system", 0);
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
