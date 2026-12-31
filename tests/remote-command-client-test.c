/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * When the client of Remote Files (userland/desktop/remotefiles/client.c)
 * reads the list again by itself.  The watch of the control socket is this
 * test's: it counts the LIST requests and gives the answers, and the test
 * says what time it is.
 *
 *   remote-command-client-test directory
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/remotefiles/client.h"
#include "userland/desktop/remotefiles/requests.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The watch: what was asked of it, and the answer it has to give. */
struct ol_watch {
	int told;			/* the status was said to have changed */
	uint32_t next_request;
	uint32_t list_request;		/* of the last LIST */
	unsigned lists;			/* LIST requests sent */
	const char *phase;		/* of the server in the answer that waits; NULL: none waits */
};

static struct ol_watch watch;
static int failures;

static void expect(const char *what, int good);
static void step(struct rf_client *client, int64_t now_ms, int64_t *wake_ms);
static void answer(struct rf_client *client, const char *phase, int64_t now_ms, int64_t *wake_ms);
static void woken(void *context);

int
main(
	int argc,
	char **argv)
{
	struct rf_client *client;
	int64_t wake;
	int error;

	if (argc != 2) {
		fprintf(stderr, "usage: %s directory\n", argv[0]);
		return 2;
	}
	setenv("HOME", argv[1], 1);
	setenv("XDG_RUNTIME_DIR", argv[1], 1);
	error = rf_client_open("test", NULL, woken, NULL, &client);
	if (error != 0) {
		fprintf(stderr, "rf_client_open: %s\n", strerror(error));
		return 1;
	}
	(void)rf_client_need(client);

	/* A parent that came is asked for its list once. */
	step(client, 1000, &wake);
	expect("the list is asked for", watch.lists == 1U);

	/* With nothing on its way no time is waited for. */
	answer(client, "off", 1100, &wake);
	expect("off: no wake", wake == INT64_MAX);
	step(client, 60000, &wake);
	expect("off: not read again", watch.lists == 1U);

	/* A server that connects is read again a second later, and not before. */
	watch.told = 0;
	step(client, 61000, &wake);
	expect("a change is read", watch.lists == 2U);
	answer(client, "connecting", 61100, &wake);
	expect("connecting: wake in a second", wake == 62100);
	step(client, 62099, &wake);
	expect("connecting: not before", watch.lists == 2U);
	step(client, 62100, &wake);
	expect("connecting: read again", watch.lists == 3U);

	/* And again while it asks. */
	answer(client, "question", 62200, &wake);
	expect("asking: wake", wake == 63100);
	step(client, 63100, &wake);
	expect("asking: read again", watch.lists == 4U);

	/* Once it has arrived nothing more is read. */
	answer(client, "failed", 63200, &wake);
	expect("failed: no wake", wake == INT64_MAX);
	step(client, 70000, &wake);
	step(client, 200000, &wake);
	expect("failed: not read again", watch.lists == 4U);

	rf_client_close(client);
	if (failures != 0) {
		fprintf(stderr, "%d checks failed\n", failures);
		return 1;
	}

	return 0;
}

static void
expect(
	const char *what,
	int good)
{
	if (good)
		return;
	fprintf(stderr, "FAIL: %s\n", what);
	failures++;
}

/* One step of the client at a time, and the time it wants the next one at. */
static void
step(
	struct rf_client *client,
	int64_t now_ms,
	int64_t *wake_ms)
{
	*wake_ms = INT64_MAX;
	(void)rf_client_step(client, now_ms, wake_ms);
}

/* The parent answers the last LIST with one server in a phase. */
static void
answer(
	struct rf_client *client,
	const char *phase,
	int64_t now_ms,
	int64_t *wake_ms)
{
	const struct rf_client_server *servers;
	size_t count;

	watch.phase = phase;
	step(client, now_ms, wake_ms);
	servers = rf_client_servers(client, &count);
	expect("the answer was taken", count == 1U && strcmp(servers[0].now.phase, phase) == 0);
}

static void
woken(
	void *context)
{
	(void)context;
}

/* What client.c asks of libonline. */

int
ol_kind_directory(
	const char *kind,
	char *path,
	size_t room)
{
	int written;

	written = snprintf(path, room, "%s/%s", getenv("HOME"), kind);
	if (written < 0 || (size_t)written >= room)
		return ENAMETOOLONG;
	(void)mkdir(path, 0700);
	return 0;
}

int
ol_watch_open(
	const char *const *kinds,
	size_t count,
	const char *name,
	void (*notify)(void *context),
	void *context,
	struct ol_watch **opened)
{
	(void)kinds;
	(void)count;
	(void)name;
	(void)notify;
	(void)context;
	*opened = &watch;
	return 0;
}

/* The parent runs; it says so once, and again when told is put back to 0. */
int
ol_watch_get(
	struct ol_watch *opened,
	size_t kind,
	struct ol_status *status)
{
	(void)kind;
	memset(status, 0, sizeof(*status));
	status->running = 1;
	if (opened->told)
		return 0;
	opened->told = 1;
	return 1;
}

int
ol_watch_store_changed(
	struct ol_watch *opened,
	size_t kind,
	char account[33])
{
	(void)opened;
	(void)kind;
	(void)account;
	return 0;
}

int
ol_watch_send(
	struct ol_watch *opened,
	size_t kind,
	unsigned op,
	const char *json,
	uint32_t *request)
{
	(void)kind;
	(void)json;
	*request = ++opened->next_request;
	if (op == RF_OP_LIST) {
		opened->list_request = *request;
		opened->lists++;
	}
	return 0;
}

int
ol_watch_answer(
	struct ol_watch *opened,
	size_t *kind,
	uint32_t *request,
	char **json)
{
	char text[512];

	if (opened->phase == NULL)
		return 0;
	snprintf(text,
		 sizeof(text),
		 "{\"servers\":[{\"id\":\"0123456789abcdef\",\"name\":\"s\",\"scheme\":\"sftp\",\"host\":\"h\",\"port\":22,"
		 "\"user\":\"u\",\"now\":{\"phase\":\"%s\"}}],\"more\":false,\"broken\":false}",
		 opened->phase);
	opened->phase = NULL;
	*kind = 0U;
	*request = opened->list_request;
	*json = strdup(text);
	return *json != NULL;
}

void
ol_watch_close(
	struct ol_watch *opened)
{
	(void)opened;
}
