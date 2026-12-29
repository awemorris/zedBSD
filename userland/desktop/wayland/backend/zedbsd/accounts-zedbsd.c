/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The user's online accounts on zedBSD: accountd's list, read over its
 * protocol on /run/accountd.sock.  The connection sends LIST (all uses),
 * keeps the accounts of each answer, and sends LIST again after each
 * CHANGED (one at a time: a CHANGED that comes while a list is awaited is
 * answered by one more LIST after it).
 *
 * The connection is a thread's of its own (daemon-link-zedbsd.h).  It
 * connects without blocking, never waits in a read or a write, and reads
 * at most one block a step, so that the link's stop is seen at once.  A
 * connection that is not there, that closes, that sends what the protocol
 * does not allow or that fails a list is tried again after 1, 2, 4 and up
 * to 60 seconds; a list read brings the wait back to 1 second.  A lost
 * connection publishes nothing: the event loop keeps the last list read.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/wayland/backend/zedbsd/daemon-link-zedbsd.h"

#include "userland/desktop/accountd/protocol.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* accountd's socket (a host test builds with another path). */
#ifndef ACCOUNTS_SOCKET_PATH
#define ACCOUNTS_SOCKET_PATH	ACP_SOCKET_PATH
#endif

/* The first and the longest wait before connecting again, in milliseconds. */
#define ACCOUNTS_DELAY_FIRST_MS	1000U
#define ACCOUNTS_DELAY_MAX_MS	60000U

/* Room for a LIST frame: the header and one number. */
#define ACCOUNTS_LIST_FRAME	32U

/*
 * The thread's following of accountd: the connection (-1 while none), when
 * to connect again and how long to wait after the next failure, the number
 * of the last LIST and of the one still awaited (0: none), whether another
 * LIST is wanted once it is answered, the bytes of a frame not whole yet,
 * the accounts of the last list read and those being read, and whether a
 * list came since the last publication.
 *
 * Only the link's thread reads and writes it, from the link's start until
 * its stop; after the stop the record's close releases the connection.
 */
struct accounts_link {
	int socket;
	uint64_t retry_ms;
	uint64_t delay_ms;
	uint32_t number;
	uint32_t awaited;
	unsigned again;
	unsigned char input[ACP_FRAME_MAX];
	size_t used;
	struct kl_backend_online_account list[KL_BACKEND_ACCOUNTS_MAX];
	size_t count;
	struct kl_backend_online_account next[KL_BACKEND_ACCOUNTS_MAX];
	size_t next_count;
	unsigned fresh;
};

/* The accounts of one list, as the thread publishes and the event loop copies them. */
struct accounts_view {
	struct kl_backend_online_account list[KL_BACKEND_ACCOUNTS_MAX];
	size_t count;
};

/*
 * One following of accountd: the link (its thread and lock), the thread's
 * own record, the list the thread published with whether the event loop
 * has not taken it yet (both under the link's lock), and the event loop's
 * copy of it.
 *
 * It lives from kl_backend_online_accounts_open to
 * kl_backend_online_accounts_close.
 */
struct kl_backend_online_accounts {
	struct kl_daemon_link link;
	struct accounts_link inner;
	struct accounts_view published;
	unsigned published_changed;
	struct accounts_view view;
};

static void accounts_step(void *owner);
static size_t accounts_poll_fill(void *owner, struct pollfd *descriptors, size_t capacity, int *timeout);
static int accounts_publish(void *owner);

/* What accountd's connection does on its link's thread. */
static const struct kl_daemon_link_ops accounts_link_ops = {
	accounts_step,
	accounts_poll_fill,
	accounts_publish,
};

static int accounts_connect(struct accounts_link *accounts);
static void accounts_drop(struct accounts_link *accounts);
static void accounts_later(struct accounts_link *accounts);
static int accounts_ask(struct accounts_link *accounts);
static void accounts_read(struct accounts_link *accounts);
static int accounts_frame(struct accounts_link *accounts, const struct acp_header *header, const unsigned char *body);
static int accounts_list(struct accounts_link *accounts, const unsigned char *body, size_t length);
static int accounts_account(struct kl_backend_online_account *account, const unsigned char *body, size_t length);
static uint64_t accounts_milliseconds(void);

/*
 * Starts following accountd; the link's thread connects at once, and again
 * after each connection that failed.
 */
struct kl_backend_online_accounts *
kl_backend_online_accounts_open(
	void)
{
	struct kl_backend_online_accounts *accounts;
	int error;

	/* The record, with no connection and no account. */
	accounts = calloc(1U, sizeof(*accounts));
	if (accounts == NULL)
		return NULL;
	accounts->inner.socket = -1;
	accounts->inner.delay_ms = ACCOUNTS_DELAY_FIRST_MS;

	/* The thread that connects, reads and writes. */
	error = kl_daemon_link_start(&accounts->link, "accountd", &accounts_link_ops, accounts);
	if (error != 0) {
		free(accounts);
		return NULL;
	}

	/* Succeeded. */
	return accounts;
}

/*
 * Stops following accountd: the link's thread ends, then the connection
 * closes.
 */
void
kl_backend_online_accounts_close(
	struct kl_backend_online_accounts *accounts)
{
	/* Nothing was opened. */
	if (accounts == NULL)
		return;

	/* The thread never waits outside its poll, which the stop wakes, so the join is short. */
	kl_daemon_link_stop(&accounts->link);
	if (accounts->inner.socket >= 0)
		(void)close(accounts->inner.socket);
	free(accounts);
}

/*
 * Takes the list the link's thread read since the last update.
 */
int
kl_backend_online_accounts_update(
	struct kl_backend_online_accounts *accounts,
	unsigned *changed)
{
	/* A record and somewhere to say what changed. */
	if (accounts == NULL || changed == NULL)
		return EINVAL;

	/* Copies the published list when it is a new one. */
	kl_daemon_link_lock(&accounts->link);

	if (accounts->published_changed != 0U)
		accounts->view = accounts->published;
	*changed = accounts->published_changed;
	accounts->published_changed = 0U;

	kl_daemon_link_unlock(&accounts->link);

	/* Succeeded. */
	return 0;
}

/*
 * Copies the accounts of the last list taken.
 */
size_t
kl_backend_online_accounts_get(
	const struct kl_backend_online_accounts *accounts,
	struct kl_backend_online_account *list,
	size_t capacity)
{
	size_t count;

	/* As many as fit. */
	if (accounts == NULL || list == NULL)
		return 0U;
	count = accounts->view.count;
	if (count > capacity)
		count = capacity;
	memcpy(list, accounts->view.list, count * sizeof(list[0]));

	/* Succeeded. */
	return count;
}

/* Steps the following on the link's thread: connects again when the wait is over, else reads what came. */
static void
accounts_step(
	void *owner)
{
	struct kl_backend_online_accounts *record;
	struct accounts_link *accounts;
	uint64_t now;
	int error;

	/* The thread's own part of the record. */
	record = owner;
	accounts = &record->inner;

	/* A connection is read. */
	if (accounts->socket >= 0) {
		accounts_read(accounts);
		return;
	}

	/* No connection: another try once the wait is over. */
	now = accounts_milliseconds();
	if (now < accounts->retry_ms)
		return;
	error = accounts_connect(accounts);
	if (error != 0)
		accounts_later(accounts);
}

/* Gives the connection to wait for, and while there is none the wait until the next try. */
static size_t
accounts_poll_fill(
	void *owner,
	struct pollfd *descriptors,
	size_t capacity,
	int *timeout)
{
	struct kl_backend_online_accounts *record;
	uint64_t now;

	/* The thread's own part of the record. */
	record = owner;

	/* No connection: the wait ends when the next try is due. */
	if (record->inner.socket < 0 || capacity == 0U) {
		now = accounts_milliseconds();
		if (record->inner.retry_ms <= now)
			*timeout = 0;
		else if (record->inner.retry_ms - now < (uint64_t)*timeout)
			*timeout = (int)(record->inner.retry_ms - now);
		return 0U;
	}

	/* Succeeded: accountd's frames wake the thread. */
	descriptors[0].fd = record->inner.socket;
	descriptors[0].events = POLLIN;
	descriptors[0].revents = 0;
	return 1U;
}

/* Publishes a new list to the event loop's side (under the link's lock); 1 when there is one. */
static int
accounts_publish(
	void *owner)
{
	struct kl_backend_online_accounts *record;
	struct accounts_link *accounts;

	/* The thread's own part of the record. */
	record = owner;
	accounts = &record->inner;

	/* No new list: no wake. */
	if (accounts->fresh == 0U)
		return 0;

	/* The list, for the event loop to take. */
	memcpy(record->published.list, accounts->list, accounts->count * sizeof(accounts->list[0]));
	record->published.count = accounts->count;
	record->published_changed = 1U;
	accounts->fresh = 0U;

	/* Succeeded: the event loop has something to take. */
	return 1;
}

/* Connects to accountd without blocking and asks for the list. */
static int
accounts_connect(
	struct accounts_link *accounts)
{
	struct sockaddr_un address;
	int descriptor;
	int status;
	int error;

	/* A socket that blocks no call and passes to no child. */
	descriptor = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (descriptor < 0)
		return errno;

	/* A local connection is made or refused at once. */
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", ACCOUNTS_SOCKET_PATH);
	status = connect(descriptor, (const struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* The first list is asked at once. */
	accounts->socket = descriptor;
	accounts->used = 0U;
	accounts->awaited = 0U;
	accounts->again = 0U;
	error = accounts_ask(accounts);
	if (error != 0) {
		(void)close(descriptor);
		accounts->socket = -1;
		return error;
	}

	/* Succeeded: connected, the list awaited. */
	return 0;
}

/* Gives up the connection; the next try waits. */
static void
accounts_drop(
	struct accounts_link *accounts)
{
	/* The socket and everything read of it. */
	(void)close(accounts->socket);
	accounts->socket = -1;
	accounts->used = 0U;
	accounts->awaited = 0U;
	accounts->again = 0U;

	/* The next try. */
	accounts_later(accounts);
}

/* Sets the time of the next try, twice as far off each time, up to a minute. */
static void
accounts_later(
	struct accounts_link *accounts)
{
	/* The wait this time. */
	accounts->retry_ms = accounts_milliseconds() + accounts->delay_ms;

	/* The next one. */
	accounts->delay_ms *= 2U;
	if (accounts->delay_ms > ACCOUNTS_DELAY_MAX_MS)
		accounts->delay_ms = ACCOUNTS_DELAY_MAX_MS;
}

/* Sends LIST for all the accounts, numbered; 0 or an errno value. */
static int
accounts_ask(
	struct accounts_link *accounts)
{
	unsigned char frame[ACCOUNTS_LIST_FRAME];
	struct acp_writer writer;
	uint32_t number;
	size_t length;
	ssize_t sent;

	/* The next number, never 0, which CHANGED carries. */
	number = accounts->number + 1U;
	if (number == 0U)
		number = 1U;

	/* The frame: LIST for no particular use. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_LIST, number);
	acp_put_u32(&writer, ACP_TAG_USES, 0U);
	length = acp_end(&writer);
	if (length == 0U)
		return EINVAL;

	/* A frame this small goes whole into a connection that reads; else the connection is broken. */
	sent = send(accounts->socket, frame, length, MSG_DONTWAIT | MSG_NOSIGNAL);
	if (sent != (ssize_t)length)
		return EPIPE;

	/* Succeeded: the answer is awaited. */
	accounts->number = number;
	accounts->awaited = number;
	return 0;
}

/* Reads one block of what accountd sent and takes each whole frame in it. */
static void
accounts_read(
	struct accounts_link *accounts)
{
	struct acp_header header;
	ssize_t got;
	size_t taken;
	int error;

	/* What has come; a whole frame always fits, so there is room left. */
	got = recv(accounts->socket, accounts->input + accounts->used, sizeof(accounts->input) - accounts->used, MSG_DONTWAIT);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
		return;
	if (got <= 0) {
		accounts_drop(accounts);
		return;
	}

	/* The block joins what came before it. */
	accounts->used += (size_t)got;

	/* Each frame that is whole. */
	for (;;) {
		if (accounts->used < ACP_HEADER_SIZE)
			return;
		error = acp_header_read(accounts->input, &header);
		if (error != 0) {
			accounts_drop(accounts);
			return;
		}

		taken = header.length;
		if (accounts->used < taken)
			return;
		error = accounts_frame(accounts, &header, accounts->input + ACP_HEADER_SIZE);
		if (error != 0) {
			accounts_drop(accounts);
			return;
		}

		/* The rest moves to the front. */
		memmove(accounts->input, accounts->input + taken, accounts->used - taken);
		accounts->used -= taken;
	}
}

/* Takes one frame; 0, or an errno value when the connection cannot go on. */
static int
accounts_frame(
	struct accounts_link *accounts,
	const struct acp_header *header,
	const unsigned char *body)
{
	size_t length;
	int error;

	/* The frame's items are what the protocol allows. */
	length = header->length - ACP_HEADER_SIZE;
	error = acp_check(header->op, body, length);
	if (error != 0)
		return error;

	/* The accounts changed: listed now, or once the list awaited has come. */
	if (header->op == ACP_OP_CHANGED) {
		if (accounts->awaited != 0U) {
			accounts->again = 1U;
			return 0;
		}

		error = accounts_ask(accounts);
		if (error != 0)
			return error;
		return 0;
	}

	/* Only the answer to the list awaited is taken. */
	if (accounts->awaited == 0U || header->request != accounts->awaited)
		return 0;

	/* A list that failed: the next connection asks again. */
	if (header->op == ACP_OP_END)
		return EIO;
	if (header->op != ACP_OP_ACCOUNTS)
		return EPROTO;

	/* The accounts. */
	error = accounts_list(accounts, body, length);
	if (error != 0)
		return error;

	/* A connection that answers is tried again soon once lost. */
	accounts->awaited = 0U;
	accounts->delay_ms = ACCOUNTS_DELAY_FIRST_MS;

	/* One more list for the changes that came meanwhile. */
	if (accounts->again == 0U)
		return 0;
	accounts->again = 0U;
	error = accounts_ask(accounts);
	if (error != 0)
		return error;

	/* Succeeded: the list is kept and the next awaited. */
	return 0;
}

/* Takes the accounts of an ACCOUNTS frame; 0, or an errno value for a list that failed. */
static int
accounts_list(
	struct accounts_link *accounts,
	const unsigned char *body,
	size_t length)
{
	struct acp_reader reader;
	struct acp_item item;
	uint32_t result;
	int found;
	int error;

	/* Each item: the result, and each account in turn. */
	accounts->next_count = 0U;
	result = KL_ONLINE_FAILED;
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found <= 0)
			break;
		if (item.tag == ACP_TAG_RESULT) {
			error = acp_u32(&item, &result);
			if (error != 0)
				return error;
			continue;
		}

		if (item.tag != ACP_TAG_ACCOUNT)
			continue;
		if (accounts->next_count >= KL_BACKEND_ACCOUNTS_MAX)
			return EPROTO;
		error = accounts_account(&accounts->next[accounts->next_count], item.data, item.length);
		if (error != 0)
			return error;
		accounts->next_count++;
	}

	/* A list that could not be read says nothing of the accounts. */
	if (result != KL_ONLINE_OK)
		return EIO;

	/* Succeeded: the list replaces the last one, to be published. */
	memcpy(accounts->list, accounts->next, accounts->next_count * sizeof(accounts->next[0]));
	accounts->count = accounts->next_count;
	accounts->fresh = 1U;
	return 0;
}

/* Takes one account's ID, address, enabled uses and state from its items. */
static int
accounts_account(
	struct kl_backend_online_account *account,
	const unsigned char *body,
	size_t length)
{
	struct acp_reader reader;
	struct acp_item item;
	uint32_t state;
	uint32_t uses;
	uint32_t service;
	int found;
	int error;

	/* Each item of the account. */
	memset(account, 0, sizeof(*account));
	state = KL_ONLINE_OK;
	uses = 0U;
	service = 0U;
	error = 0;
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found <= 0)
			break;
		if (item.tag == ACP_TAG_ID)
			error = acp_text(&item, account->id, sizeof(account->id));
		else if (item.tag == ACP_TAG_ADDRESS)
			error = acp_text(&item, account->address, sizeof(account->address));
		else if (item.tag == ACP_TAG_USES)
			error = acp_u32(&item, &uses);
		else if (item.tag == ACP_TAG_STATE)
			error = acp_u32(&item, &state);
		else if (item.tag == ACP_TAG_SERVICE)
			error = acp_u32(&item, &service);
		if (error != 0)
			return error;
	}

	/* Enabled use bits, service provider and whether the account waits for sign-in. */
	account->uses = (unsigned)uses;
	account->service = (unsigned)service;
	if (state == KL_ONLINE_SIGN_IN)
		account->sign_in = 1;

	/* Succeeded. */
	return 0;
}

/* Reads the monotonic clock in milliseconds. */
static uint64_t
accounts_milliseconds(
	void)
{
	struct timespec time_now;

	/* The clock that only goes forward. */
	(void)clock_gettime(CLOCK_MONOTONIC, &time_now);

	/* Its time in milliseconds. */
	return (uint64_t)time_now.tv_sec * 1000U + (uint64_t)time_now.tv_nsec / 1000000U;
}
