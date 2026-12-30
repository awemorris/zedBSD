/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The addresses of cloudsync in its host tests, linked in place of
 * cloudsync/services.c: the bases and the certificate authority of the fake
 * services come from the environment.
 */

#include "userland/desktop/cloudsync/run.h"

#include <keiland/keiland_online_account.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The allowlist entry of a fake's base: the host with its port. */
static void
fake_host(
	const char *base,
	char *host,
	size_t room)
{
	const char *start;
	const char *end;

	start = strstr(base, "//");
	start = start != NULL ? start + 2 : base;
	end = strchr(start, '/');
	(void)snprintf(host, room, "%.*s", (int)(end != NULL ? (size_t)(end - start) : strlen(start)), start);
}

/* Gives the fake services for the three kinds of accounts. */
const struct ol_service *
cl_services(
	size_t *count)
{
	static struct ol_service services[3];
	static char graph_host[64];
	static char google_host[64];
	static const char *const graph_hosts[1] = { graph_host };
	static const char *const google_hosts[1] = { google_host };
	const char *graph;
	const char *google;
	const char *ca;
	size_t at;

	graph = getenv("CLOUDSYNC_GRAPH_BASE");
	google = getenv("CLOUDSYNC_GOOGLE_BASE");
	ca = getenv("CLOUDSYNC_CA");
	if (graph == NULL)
		graph = "https://127.0.0.1:1/v1.0";
	if (google == NULL)
		google = "https://127.0.0.1:1";

	fake_host(graph, graph_host, sizeof(graph_host));
	fake_host(google, google_host, sizeof(google_host));

	services[0].service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	services[0].base = graph;
	services[1].service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;
	services[1].base = graph;
	services[2].service = KL_ONLINE_SERVICE_GOOGLE;
	services[2].base = google;
	for (at = 0; at < 3U; at++) {
		services[at].hosts = at == 2U ? google_hosts : graph_hosts;
		services[at].host_count = 1U;
		services[at].ca_file = ca;
		services[at].name = OL_NAME_USER;
	}
	*count = 3U;

	/* Succeeded: the table of the fakes. */
	return services;
}
