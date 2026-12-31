/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where each service of cloudsync is: the address its calls go to and the
 * hosts they may go to.  The host tests link another table in place of this
 * file.
 */

#include "userland/desktop/cloudsync/run.h"

#include "userland/desktop/cloudsync/gdrive.h"

#include <keiland/keiland_online_account.h>

static const char *const microsoft_hosts[] = { "graph.microsoft.com" };
static const char *const google_hosts[] = { "www.googleapis.com" };

static const struct ol_service cloud_services[] = {
	{
		KL_ONLINE_SERVICE_MICROSOFT_WORK,
		"https://graph.microsoft.com/v1.0",
		microsoft_hosts,
		1U,
		NULL,
		OL_NAME_USER
	},
	{
		KL_ONLINE_SERVICE_MICROSOFT_PERSONAL,
		"https://graph.microsoft.com/v1.0",
		microsoft_hosts,
		1U,
		NULL,
		OL_NAME_USER
	},
	{
		KL_ONLINE_SERVICE_GOOGLE,
		CL_GDRIVE_BASE,
		google_hosts,
		1U,
		NULL,
		OL_NAME_USER
	}
};

/*
 * Returns the table of the services cloudsync serves.
 */
const struct ol_service *
cl_services(
	size_t *count)
{
	*count = sizeof(cloud_services) / sizeof(cloud_services[0]);

	/* Succeeded: the table. */
	return cloud_services;
}
