/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The addresses of calendarsync in its host tests, linked in place of
 * calendarsync/services.c: the base, the host and the certificate authority
 * of a fake service come from the environment.  A fake Google Calendar is
 * served when CALENDARSYNC_GOOGLE_BASE names it, and a fake CalDAV service
 * for Apple accounts when CALENDARSYNC_CALDAV_BASE does.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Gives the fake services: Microsoft Graph for both kinds of its accounts, Google Calendar and CalDAV. */
const struct ol_service *
cs_services(
	size_t *count)
{
	static struct ol_service services[4];
	static const char *hosts[1];
	static const char *google_hosts[1];
	static char google_host[64];
	static const char *caldav_hosts[1];
	static char caldav_host[64];
	const char *base;
	const char *host;
	const char *ca;
	const char *google;
	const char *caldav;
	const char *authority;
	size_t length;
	size_t at;

	base = getenv("CALENDARSYNC_BASE");
	host = getenv("CALENDARSYNC_HOST");
	ca = getenv("CALENDARSYNC_CA");
	if (base == NULL)
		base = "https://127.0.0.1:1/v1.0";
	if (host == NULL)
		host = "127.0.0.1";
	hosts[0] = host;

	services[0].service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	services[1].service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;
	for (at = 0; at < 2U; at++) {
		services[at].base = base;
		services[at].hosts = hosts;
		services[at].host_count = 1U;
		services[at].ca_file = ca;
		services[at].name = OL_NAME_USER;
	}
	*count = 2U;

	/* Google Calendar's fake, whose host is the one of its base. */
	google = getenv("CALENDARSYNC_GOOGLE_BASE");
	if (google != NULL && strncmp(google, "https://", 8U) == 0) {
		authority = google + 8;
		length = strcspn(authority, "/");
		(void)snprintf(google_host, sizeof(google_host), "%.*s", (int)length, authority);
		google_hosts[0] = google_host;
		services[2] = services[0];
		services[2].service = KL_ONLINE_SERVICE_GOOGLE;
		services[2].base = google;
		services[2].hosts = google_hosts;
		*count = 3U;
	}

	/* The fake CalDAV service's, for an Apple account. */
	caldav = getenv("CALENDARSYNC_CALDAV_BASE");
	if (caldav != NULL && strncmp(caldav, "https://", 8U) == 0) {
		authority = caldav + 8;
		length = strcspn(authority, "/");
		(void)snprintf(caldav_host, sizeof(caldav_host), "%.*s", (int)length, authority);
		caldav_hosts[0] = caldav_host;
		services[*count] = services[0];
		services[*count].service = KL_ONLINE_SERVICE_APPLE;
		services[*count].base = caldav;
		services[*count].hosts = caldav_hosts;
		services[*count].name = OL_NAME_ADDRESS;
		(*count)++;
	}

	/* Succeeded: the table of the fake. */
	return services;
}
