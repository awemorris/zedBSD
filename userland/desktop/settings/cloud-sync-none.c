/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Cloud page on a desktop without the sync daemons (Keiland on Linux
 * and FreeBSD): no daemon is followed, so no account has a sync line or a
 * sync button (cloud-sync.c is the one that follows them).
 */

#include "settings.h"

#include <errno.h>

/*
 * Follows nothing: there is no daemon to ask.
 */
void
se_cloud_sync_open(
	struct se_app *app)
{
	(void)app;
}

/*
 * Has nothing to take.
 */
void
se_cloud_sync_poll(
	struct se_app *app)
{
	(void)app;
}

/*
 * Has nothing to stop.
 */
void
se_cloud_sync_close(
	struct se_app *app)
{
	(void)app;
}

/*
 * Has no daemon to ask to sync.
 */
void
se_cloud_sync_now(
	struct se_app *app,
	unsigned index)
{
	(void)app;
	(void)index;
}

/*
 * Has no daemon to stop or start.
 */
void
se_cloud_sync_pause(
	struct se_app *app,
	unsigned index)
{
	(void)app;
	(void)index;
}

/*
 * No daemon runs.
 */
int
se_cloud_sync_running(
	const struct se_app *app,
	const struct se_cloud_account *account)
{
	(void)app;
	(void)account;

	/* Not one. */
	return 0;
}

/*
 * No daemon has stopped anything.
 */
int
se_cloud_sync_paused(
	const struct se_app *app,
	const struct se_cloud_account *account)
{
	(void)app;
	(void)account;

	/* Not one. */
	return 0;
}

/*
 * Says nothing of any use.
 */
int
se_cloud_sync_line(
	const struct se_cloud_account *account,
	unsigned part,
	const struct ol_status *status,
	int64_t now,
	char *text,
	size_t size)
{
	(void)account;
	(void)part;
	(void)status;
	(void)now;

	/* An empty line. */
	if (size != 0U)
		text[0] = '\0';
	return SE_CLOUD_LINE_NONE;
}

/*
 * Sends nothing: there is no daemon here.
 */
int
se_cloud_sync_ask(
	struct se_app *app,
	unsigned part,
	unsigned op,
	const char *json,
	uint32_t *request)
{
	(void)app;
	(void)part;
	(void)op;
	(void)json;
	(void)request;

	/* Not connected. */
	return ENOTCONN;
}
