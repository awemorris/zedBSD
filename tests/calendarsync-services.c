/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The addresses of calendarsync in its host tests, linked in place of
 * calendarsync/services.c: the base, the host and the certificate authority
 * of a fake service come from the environment.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include <stdlib.h>

/* Gives the fake service for both kinds of Microsoft accounts. */
const struct ol_service *
cs_services(
	size_t *count)
{
	static struct ol_service services[2];
	static const char *hosts[1];
	const char *base;
	const char *host;
	const char *ca;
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

	/* Succeeded: the table of the fake. */
	return services;
}
