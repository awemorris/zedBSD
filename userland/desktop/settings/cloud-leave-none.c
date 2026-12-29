/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The removals on a desktop without the sync daemons: no copy is kept, so an
 * account is removed and a use turned off directly (cloud-leave.c does the
 * rest where there are daemons).
 */

#include "settings.h"

/*
 * Keeps no copy of any account.
 */
unsigned
se_cloud_leave_found(
	const char *id)
{
	(void)id;

	/* None. */
	return 0U;
}

/*
 * Starts no removal: there is no copy to ask about.
 */
void
se_cloud_leave_begin(
	struct se_app *app,
	unsigned mode,
	const char *id,
	const char *address,
	unsigned service,
	unsigned parts,
	unsigned use)
{
	(void)app;
	(void)mode;
	(void)id;
	(void)address;
	(void)service;
	(void)parts;
	(void)use;
}

/*
 * Awaits no daemon.
 */
int
se_cloud_leave_reply(
	struct se_app *app,
	unsigned part,
	uint32_t request,
	const char *json)
{
	(void)app;
	(void)part;
	(void)request;
	(void)json;

	/* Not one. */
	return 0;
}

/*
 * Awaits nothing of the account service.
 */
int
se_cloud_leave_online(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	(void)app;
	(void)answer;

	/* Not one. */
	return 0;
}

/*
 * Follows no lost connection.
 */
void
se_cloud_leave_lost(
	struct se_app *app)
{
	(void)app;
}

/*
 * Has no copy left behind to show.
 */
void
se_cloud_leave_refresh(
	struct se_app *app)
{
	(void)app;
}

/*
 * Has no removal to give up.
 */
void
se_cloud_leave_end(
	struct se_app *app)
{
	(void)app;
}

/*
 * No use has a copy left.
 */
unsigned
se_cloud_leave_copies(
	const struct se_app *app,
	const struct se_cloud_account *account)
{
	(void)app;
	(void)account;

	/* None. */
	return 0U;
}
