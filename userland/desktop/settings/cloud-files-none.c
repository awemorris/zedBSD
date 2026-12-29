/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files that could not be synced on a desktop without the sync daemons:
 * there are none, so the list stays empty and nothing is asked
 * (cloud-files.c does the rest where there are daemons).
 */

#include "settings.h"

/*
 * Keeps nothing: no daemon changes anything.
 */
void
se_cloud_files_changed(
	struct se_app *app)
{
	(void)app;
}

/*
 * Has nothing due.
 */
void
se_cloud_files_tick(
	struct se_app *app,
	uint64_t now)
{
	(void)app;
	(void)now;
}

/*
 * Waits for nothing.
 */
int
se_cloud_files_wait(
	const struct se_app *app,
	uint64_t now)
{
	(void)app;
	(void)now;

	/* No limit. */
	return -1;
}

/*
 * Takes no answer: no request is made.
 */
int
se_cloud_files_reply(
	struct se_app *app,
	unsigned part,
	uint32_t request,
	const char *json)
{
	(void)app;
	(void)part;
	(void)request;
	(void)json;

	/* Not one of these. */
	return 0;
}

/*
 * Sends nothing: there is no row.
 */
void
se_cloud_files_send(
	struct se_app *app,
	unsigned part,
	const struct se_cloud_file *file,
	const char *name)
{
	(void)app;
	(void)part;
	(void)file;
	(void)name;
}

/*
 * Sends nothing: there is no row.
 */
void
se_cloud_files_send_all(
	struct se_app *app)
{
	(void)app;
}

/*
 * Has no request waiting.
 */
unsigned
se_cloud_files_sent_for(
	const struct se_app *app,
	const struct se_cloud_file *file)
{
	(void)app;
	(void)file;

	/* None. */
	return 0U;
}

/*
 * Finds no row.
 */
struct se_cloud_file *
se_cloud_files_find(
	struct se_app *app,
	const char *account,
	const char *key)
{
	(void)app;
	(void)account;
	(void)key;

	/* None. */
	return NULL;
}

/*
 * Holds nothing to let go of.
 */
void
se_cloud_files_free(
	struct se_app *app)
{
	(void)app;
}
