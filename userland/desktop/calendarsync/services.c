/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The addresses calendarsync speaks to.  A test links another file in place of
 * this one.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

/* The hosts the credential may go to. */
static const char *const cs_graph_hosts[] = {
	"graph.microsoft.com"
};

static const char *const cs_google_hosts[] = {
	"www.googleapis.com"
};

static const char *const cs_caldav_hosts[] = {
	".icloud.com"
};

static const struct ol_service cs_table[] = {
	{ KL_ONLINE_SERVICE_MICROSOFT_WORK, "https://graph.microsoft.com/v1.0", cs_graph_hosts, 1U, NULL, OL_NAME_USER },
	{ KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "https://graph.microsoft.com/v1.0", cs_graph_hosts, 1U, NULL, OL_NAME_USER },
	{ KL_ONLINE_SERVICE_GOOGLE, "https://www.googleapis.com/calendar/v3", cs_google_hosts, 1U, NULL, OL_NAME_USER },
	{ KL_ONLINE_SERVICE_APPLE, "https://caldav.icloud.com/", cs_caldav_hosts, 1U, NULL, OL_NAME_ADDRESS }
};

/*
 * Gives the table of the services' addresses.
 */
const struct ol_service *
cs_services(
	size_t *count)
{
	/* Microsoft Graph, for both kinds of its accounts, Google Calendar and iCloud's CalDAV. */
	*count = sizeof(cs_table) / sizeof(cs_table[0]);
	return cs_table;
}
