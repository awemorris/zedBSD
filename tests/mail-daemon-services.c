/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The services of mailsync for its host test: linked instead of
 * mailsync/services.c, with the address, the host and the certificate of the
 * fake service taken from the environment.
 */

#include "userland/desktop/mailsync/round.h"

#include "userland/desktop/mailsync/graph.h"

#include <keiland/keiland_online_account.h>

#include <stdlib.h>

#define TEST_SERVICES	2U

static const char *test_hosts[1];
static struct ol_service test_services[TEST_SERVICES];

/*
 * Gives the tables of the services, on the fake service's address.
 */
const struct ol_service *
mail_services(
	size_t *count)
{
	const char *base;
	const char *host;
	const char *ca;
	size_t at;

	base = getenv("MAIL_TEST_BASE");
	ca = getenv("MAIL_TEST_CA");
	host = getenv("MAIL_TEST_HOST");
	test_hosts[0] = host;
	for (at = 0U; at < TEST_SERVICES; at++) {
		test_services[at].base = base;
		test_services[at].hosts = test_hosts;
		test_services[at].host_count = 1U;
		test_services[at].ca_file = ca;
		test_services[at].name = OL_NAME_USER;
	}
	test_services[0].service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	test_services[1].service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;

	/* Succeeded: the table lives as long as the program. */
	*count = TEST_SERVICES;
	return test_services;
}

/*
 * Gives the adapter of a service; NULL for one mailsync does not serve.
 */
const struct mail_remote *
mail_remote_of(
	unsigned service)
{
	const struct mail_remote *remote;

	if (service != KL_ONLINE_SERVICE_MICROSOFT_WORK && service != KL_ONLINE_SERVICE_MICROSOFT_PERSONAL)
		return NULL;

	/* Succeeded: both Microsoft services speak Graph. */
	remote = mg_remote();
	return remote;
}
