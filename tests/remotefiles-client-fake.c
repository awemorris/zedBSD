/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake client of the daemon of Remote Files (remotefiles-client-fake.h).
 */

#include "tests/remotefiles-client-fake.h"

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The one client's handle. */
struct rf_client {
	int unused;
};

struct fake_client fake_client;
static struct rf_client fake_handle;

static int fake_request(uint32_t *ticket, const char *format, ...);

void
fake_reset(void)
{
	memset(&fake_client, 0, sizeof(fake_client));
	fake_client.state = RF_CLIENT_READY;
	fake_client.wake_ms = INT64_MAX;
	fake_client.next_ticket = 1U;
}

struct rf_client *
fake_rf_client(void)
{
	return &fake_handle;
}

struct rf_client_server *
fake_server(const char *id, const char *name, const char *phase, const char *error)
{
	struct rf_client_server *server;

	assert(fake_client.server_count < RF_SERVERS_MOST);
	server = &fake_client.servers[fake_client.server_count++];
	memset(server, 0, sizeof(*server));
	(void)snprintf(server->entry.id, sizeof(server->entry.id), "%s", id);
	(void)snprintf(server->entry.name, sizeof(server->entry.name), "%s", name);
	(void)snprintf(server->entry.place.scheme, sizeof(server->entry.place.scheme), "sftp");
	(void)snprintf(server->entry.place.host, sizeof(server->entry.place.host), "host");
	(void)snprintf(server->now.phase, sizeof(server->now.phase), "%s", phase);
	(void)snprintf(server->now.error, sizeof(server->now.error), "%s", error);
	return server;
}

void
fake_server_drop(const char *id)
{
	size_t index;

	for (index = 0U; index < fake_client.server_count; index++) {
		if (strcmp(fake_client.servers[index].entry.id, id) != 0)
			continue;
		memmove(&fake_client.servers[index], &fake_client.servers[index + 1U], (fake_client.server_count - index - 1U) * sizeof(fake_client.servers[0]));
		fake_client.server_count--;
		return;
	}
}

int
fake_asked(const char *request)
{
	size_t index;
	int count;

	count = 0;
	for (index = 0U; index < fake_client.request_count; index++) {
		if (strcmp(fake_client.requests[index], request) == 0)
			count++;
	}
	return count;
}

int
fake_answered(uint32_t number, const char *secret)
{
	size_t index;
	int count;

	count = 0;
	for (index = 0U; index < fake_client.answer_count; index++) {
		if (fake_client.answer_numbers[index] != number)
			continue;
		if (secret == NULL && fake_client.answer_no_secret[index])
			count++;
		if (secret != NULL && !fake_client.answer_no_secret[index] && strcmp(fake_client.answer_secrets[index], secret) == 0)
			count++;
	}
	return count;
}

int
rf_client_open(const char *name, const char *answers, void (*notify)(void *context), void *context, struct rf_client **client)
{
	(void)name;
	(void)answers;
	(void)notify;
	(void)context;
	fake_client.opened++;
	*client = &fake_handle;
	return 0;
}

void
rf_client_close(struct rf_client *client)
{
	if (client != NULL)
		fake_client.closed++;
}

int
rf_client_answers(struct rf_client *client, const char *answers)
{
	(void)client;
	(void)answers;
	return 0;
}

int
rf_client_need(struct rf_client *client)
{
	(void)client;
	return fake_request(NULL, "need");
}

unsigned
rf_client_step(struct rf_client *client, int64_t now_ms, int64_t *wake_ms)
{
	unsigned changed;

	(void)client;
	(void)now_ms;
	changed = fake_client.changed;
	fake_client.changed = 0U;
	if (fake_client.wake_ms < *wake_ms)
		*wake_ms = fake_client.wake_ms;
	return changed;
}

enum rf_client_state
rf_client_state(const struct rf_client *client)
{
	(void)client;
	return fake_client.state;
}

const struct rf_client_server *
rf_client_servers(const struct rf_client *client, size_t *count)
{
	(void)client;
	*count = fake_client.server_count;
	return fake_client.servers;
}

const struct rf_client_question *
rf_client_questions(const struct rf_client *client, size_t *count)
{
	(void)client;
	*count = fake_client.question_count;
	return fake_client.questions;
}

int
rf_client_broken(const struct rf_client *client)
{
	(void)client;
	return fake_client.broken;
}

int
rf_client_save(struct rf_client *client, const struct rf_registration *entry, uint32_t *ticket)
{
	(void)client;
	fake_client.saved = *entry;
	return fake_request(ticket, "save %s auto=%d remember=%d", entry->id, entry->automatic, entry->remember);
}

int
rf_client_test(struct rf_client *client, const struct rf_registration *entry, uint32_t *ticket)
{
	(void)client;
	fake_client.saved = *entry;
	return fake_request(ticket, "test %s", entry->id);
}

int
rf_client_remove(struct rf_client *client, const char *id, int discard, uint32_t *ticket)
{
	(void)client;
	return fake_request(ticket, "remove %s %d", id, discard);
}

int
rf_client_connect(struct rf_client *client, const char *id, int guest, uint32_t *ticket)
{
	(void)client;
	return fake_request(ticket, "connect %s %d", id, guest);
}

int
rf_client_disconnect(struct rf_client *client, const char *id, const char *how, uint32_t *ticket)
{
	(void)client;
	return fake_request(ticket, "disconnect %s %s", id, how);
}

int
rf_client_answer(struct rf_client *client, uint32_t number, const char *user, const char *secret, int remember)
{
	(void)client;
	(void)user;
	if (fake_client.answer_count < FAKE_ANSWERS) {
		fake_client.answer_numbers[fake_client.answer_count] = number;
		if (secret == NULL)
			fake_client.answer_no_secret[fake_client.answer_count] = 1;
		else
			(void)snprintf(fake_client.answer_secrets[fake_client.answer_count], sizeof(fake_client.answer_secrets[0]), "%s", secret);
		fake_client.answer_count++;
	}
	return fake_request(NULL, "answer %u remember=%d", (unsigned)number, remember);
}

int
rf_client_cancel(struct rf_client *client, uint32_t number)
{
	(void)client;
	return fake_request(NULL, "cancel %u", (unsigned)number);
}

const struct rf_client_share *
rf_client_shares(struct rf_client *client, size_t *count, int *more)
{
	(void)client;
	*count = fake_client.share_count;
	*more = fake_client.shares_more;
	if (fake_client.share_count == 0U)
		return NULL;
	return fake_client.shares;
}

int
rf_client_take(struct rf_client *client, struct rf_client_result *result)
{
	(void)client;
	if (fake_client.result_count == 0U)
		return 0;
	*result = fake_client.results[0];
	fake_client.result_count--;
	memmove(&fake_client.results[0], &fake_client.results[1], fake_client.result_count * sizeof(fake_client.results[0]));
	return 1;
}

/* Records a request and gives it a ticket, unless the requests are to fail. */
static int
fake_request(uint32_t *ticket, const char *format, ...)
{
	va_list arguments;

	if (fake_client.request_error != 0)
		return fake_client.request_error;
	assert(fake_client.request_count < FAKE_REQUESTS);
	va_start(arguments, format);
	(void)vsnprintf(fake_client.requests[fake_client.request_count], sizeof(fake_client.requests[0]), format, arguments);
	va_end(arguments);
	fake_client.request_count++;
	if (ticket != NULL) {
		*ticket = fake_client.next_ticket;
		fake_client.next_ticket++;
	}
	return 0;
}
