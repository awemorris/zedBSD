/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The services mailsync serves: the address of each and the adapter that
 * speaks to it.  The host test links its own in this file's place.
 */

#include "userland/desktop/mailsync/round.h"

#include "userland/desktop/mailsync/gmail.h"
#include "userland/desktop/mailsync/graph.h"

#include <keiland/keiland_online_account.h>

#define SERVICES_GRAPH_BASE	"https://graph.microsoft.com/v1.0"
#define SERVICES_GMAIL_BASE	"https://gmail.googleapis.com"

static const char *const services_graph_hosts[] = { "graph.microsoft.com" };
static const char *const services_gmail_hosts[] = { "gmail.googleapis.com" };

static const struct ol_service services_table[] = {
	{ KL_ONLINE_SERVICE_MICROSOFT_WORK, SERVICES_GRAPH_BASE, services_graph_hosts, 1U, NULL, OL_NAME_USER },
	{ KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, SERVICES_GRAPH_BASE, services_graph_hosts, 1U, NULL, OL_NAME_USER },
	{ KL_ONLINE_SERVICE_GOOGLE, SERVICES_GMAIL_BASE, services_gmail_hosts, 1U, NULL, OL_NAME_USER }
};

/*
 * Gives the tables of the services.
 */
const struct ol_service *
mail_services(
	size_t *count)
{
	/* Succeeded: the table of the program. */
	*count = sizeof(services_table) / sizeof(services_table[0]);
	return services_table;
}

/*
 * Gives the adapter of a service; NULL for one mailsync does not serve.
 */
const struct mail_remote *
mail_remote_of(
	unsigned service)
{
	const struct mail_remote *remote;

	/* Google speaks Gmail. */
	if (service == KL_ONLINE_SERVICE_GOOGLE) {
		remote = gm_remote();
		return remote;
	}

	if (service != KL_ONLINE_SERVICE_MICROSOFT_WORK && service != KL_ONLINE_SERVICE_MICROSOFT_PERSONAL)
		return NULL;

	/* Succeeded: both Microsoft services speak Graph. */
	remote = mg_remote();
	return remote;
}
