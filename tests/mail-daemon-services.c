/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The services of mailsync for its host test: linked instead of
 * mailsync/services.c, with the address, the host and the certificate of the
 * fake service taken from the environment.  Gmail is served only when its
 * fake's address is given too.
 */

#include "userland/desktop/mailsync/round.h"

#include "userland/desktop/mailsync/fetch.h"
#include "userland/desktop/mailsync/gmail.h"
#include "userland/desktop/mailsync/graph.h"

#include <keiland/keiland_online_account.h>

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_SERVICES	3U

static const char *test_hosts[1];
static const char *test_gmail_hosts[1];
static size_t test_count;
static struct ol_service test_services[TEST_SERVICES];
static struct mail_remote test_graph;	/* Graph, whose close is told to the test */
static pthread_once_t test_once = PTHREAD_ONCE_INIT;

void mail_fetch_test_hook(const char *point);

static void test_make(void);
static void test_close(void *state);

/*
 * Gives the tables of the services, on the fake service's address.
 */
const struct ol_service *
mail_services(
	size_t *count)
{
	(void)pthread_once(&test_once, test_make);

	/* Succeeded: the table lives as long as the program. */
	*count = test_count;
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

	(void)pthread_once(&test_once, test_make);
	if (service == KL_ONLINE_SERVICE_GOOGLE && test_count == TEST_SERVICES) {
		remote = gm_remote();
		return remote;
	}
	if (service != KL_ONLINE_SERVICE_MICROSOFT_WORK && service != KL_ONLINE_SERVICE_MICROSOFT_PERSONAL)
		return NULL;

	/* Succeeded: both Microsoft services speak Graph. */
	return &test_graph;
}

/* Fills the tables from the environment. */
static void
test_make(void)
{
	const char *base;
	const char *host;
	const char *ca;
	const char *gmail;
	size_t at;

	base = getenv("MAIL_TEST_BASE");
	ca = getenv("MAIL_TEST_CA");
	host = getenv("MAIL_TEST_HOST");
	test_hosts[0] = host;
	for (at = 0U; at < TEST_SERVICES; at++) {
		/* Gmail's address and host are set below. */
		test_services[at].base = base;
		test_services[at].hosts = test_hosts;
		test_services[at].host_count = 1U;
		test_services[at].ca_file = ca;
		test_services[at].name = OL_NAME_USER;
	}
	test_services[0].service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	test_services[1].service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;
	test_count = TEST_SERVICES - 1U;
	gmail = getenv("MAIL_TEST_GMAIL_BASE");
	if (gmail != NULL) {
		test_gmail_hosts[0] = getenv("MAIL_TEST_GMAIL_HOST");
		test_services[2].service = KL_ONLINE_SERVICE_GOOGLE;
		test_services[2].base = gmail;
		test_services[2].hosts = test_gmail_hosts;
		test_count = TEST_SERVICES;
	}
	test_graph = *mg_remote();
	test_graph.close = test_close;

	/* Power and network as the test says, since no compositor tells them. */
	if (getenv("MAIL_TEST_MAINS") != NULL)
		mail_fetch_mains(1);
	if (getenv("MAIL_TEST_OFFLINE") != NULL)
		mail_fetch_network(0);
}

/* An account's end closes its adapter: the test counts these lines in the log. */
static void
test_close(
	void *state)
{
	fputs("mail-test: closed\n", stderr);
	mg_remote()->close(state);
}

/* Kills the daemon at the step of a body MAIL_TEST_KILL names. */
void
mail_fetch_test_hook(
	const char *point)
{
	const char *kill_at;

	kill_at = getenv("MAIL_TEST_KILL");
	if (kill_at != NULL && strcmp(kill_at, point) == 0)
		(void)raise(SIGKILL);
}
