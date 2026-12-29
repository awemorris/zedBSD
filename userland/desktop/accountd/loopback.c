/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loopback listener of a sign-in (loopback.h).
 *
 * Only 127.0.0.1 and ::1 are listened on.  Several connections are read at
 * once so that a silent one cannot keep the browser out; when all places are
 * taken the oldest is dropped.  A request is taken only when its method, path,
 * Host and state are those of this sign-in, and nothing of it is logged.
 */

#include "loopback.h"
#include "https.h"
#include "userland/base/libpasskey/crypto.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define AC_LOOPBACK_CLIENTS	8U		/* connections read at once */
#define AC_LOOPBACK_HEAD	16384U		/* the longest request head */
#define AC_LOOPBACK_HEAD_MS	10000		/* how long a head may take */
#define AC_LOOPBACK_DRAIN_MS	1000		/* how long the browser has to take the page */
#define AC_LOOPBACK_TRIES	3U		/* ports tried until ::1 has the same one */
#define AC_LOOPBACK_PATH	64U		/* the longest path waited for, with its NUL */
#define AC_LOOPBACK_STATE	128U		/* the longest state taken */

/* The text of the page when the caller gives none. */
#define AC_LOOPBACK_PAGE	"You are done in the browser. Close this page."

/* The answer to every request that is not the one. */
#define AC_LOOPBACK_REFUSAL	"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"

/* One connection being read: the request head collected so far. */
struct ac_loopback_client {
	int descriptor;			/* -1 when the place is free */
	int64_t since;			/* when it was accepted */
	size_t have;			/* bytes in head */
	char head[AC_LOOPBACK_HEAD + 1U];
};

/*
 * One sign-in's listening port and the connections made to it, alive from
 * ac_loopback_open until ac_loopback_close.
 */
struct ac_loopback {
	int listeners[2];		/* 127.0.0.1 and ::1; -1 when not open */
	unsigned port;
	char path[AC_LOOPBACK_PATH];
	struct ac_loopback_client clients[AC_LOOPBACK_CLIENTS];
};

/* The query values being taken from a request. */
struct ac_loopback_query {
	const char *name;
	char *value;
	size_t room;			/* the longest value, without the NUL */
	int seen;
};

static int listen_four(int *descriptor, unsigned *port);
static int listen_six(int *descriptor, unsigned port);
static int descriptor_prepare(int descriptor);
static void listener_close(int *descriptor);
static int wait_step(struct ac_loopback *loopback, const char *state, int cancel, int64_t until_ms, struct ac_redirect *redirect, int *accepted);
static void listener_accept(struct ac_loopback *loopback, int listener);
static struct ac_loopback_client *client_place(struct ac_loopback *loopback);
static struct ac_loopback_client *client_oldest(struct ac_loopback *loopback);
static void client_close(struct ac_loopback_client *client);
static void client_refuse(struct ac_loopback_client *client);
static int client_receive(struct ac_loopback *loopback, struct ac_loopback_client *client, const char *state, struct ac_redirect *redirect);
static size_t head_length(const char *head, size_t have);
static int request_accepted(const struct ac_loopback *loopback, char *head, const char *state, struct ac_redirect *redirect);
static int request_target(char *line, char **target);
static int hosts_accepted(const struct ac_loopback *loopback, char *lines);
static int host_accepted(const struct ac_loopback *loopback, char *value);
static int query_read(char *query, const char *state, struct ac_redirect *redirect);
static int value_decode(const char *text, char *value, size_t room);
static int hex_value(int character);
static int text_equal_ci(const char *left, const char *right);
static void page_answer(int descriptor, const char *page);
static char *page_escape(const char *page);
static void send_by(int descriptor, const char *bytes, size_t length, int64_t until_ms);
static void drain_by(int descriptor, int64_t until_ms);

/*
 * Listens at one free port of 127.0.0.1, and of ::1 when it can.
 *
 * path is the path the browser is sent back to; "" means "/".  Returns 0 with
 * the listener, or an errno value.
 */
int
ac_loopback_open(
	const char *path,
	struct ac_loopback **loopback)
{
	struct ac_loopback *made;
	const char *waited;
	size_t length;
	unsigned attempt;
	unsigned index;
	int error;

	/* Refuses a path that does not fit. */
	*loopback = NULL;
	length = strlen(path);
	if (length >= AC_LOOPBACK_PATH)
		return EINVAL;

	/* Allocates the listener with every descriptor closed. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->listeners[0] = -1;
	made->listeners[1] = -1;
	for (index = 0U; index < AC_LOOPBACK_CLIENTS; index++)
		made->clients[index].descriptor = -1;
	waited = path;
	if (waited[0] == '\0')
		waited = "/";
	(void)snprintf(made->path, sizeof(made->path), "%s", waited);

	/* Takes a port of IPv4 that IPv6 also has, trying again when it does not. */
	for (attempt = 0U; attempt < AC_LOOPBACK_TRIES; attempt++) {
		error = listen_four(&made->listeners[0], &made->port);
		if (error != 0) {
			ac_loopback_close(made);
			return error;
		}
		error = listen_six(&made->listeners[1], made->port);
		if (error != EADDRINUSE || attempt + 1U == AC_LOOPBACK_TRIES)
			break;
		listener_close(&made->listeners[0]);
	}
	*loopback = made;

	/* Succeeded: the port is open. */
	return 0;
}

/*
 * Returns the port listened on.
 */
unsigned
ac_loopback_port(
	const struct ac_loopback *loopback)
{
	/* The number given out in the redirect address. */
	return loopback->port;
}

/*
 * Waits for the one request that carries state and answers it with page.
 *
 * Returns 0 with redirect filled, ETIMEDOUT at until_ms, ECANCELED when cancel
 * has data or has ended, or another errno value.  redirect is all zero unless 0
 * is returned.
 */
int
ac_loopback_wait(
	struct ac_loopback *loopback,
	const char *state,
	const char *page,
	int cancel,
	int64_t until_ms,
	struct ac_redirect *redirect)
{
	struct ac_loopback_client *client;
	unsigned index;
	int accepted;
	int descriptor;
	int error;

	/* Starts with an empty answer. */
	memset(redirect, 0, sizeof(*redirect));

	/* Serves connections until one carries the state. */
	accepted = -1;
	while (accepted < 0) {
		error = wait_step(loopback, state, cancel, until_ms, redirect, &accepted);
		if (error != 0) {
			pk_crypto_wipe(redirect, sizeof(*redirect));
			return error;
		}
	}

	/* Stops listening and drops the other connections before answering. */
	listener_close(&loopback->listeners[0]);
	listener_close(&loopback->listeners[1]);
	client = &loopback->clients[accepted];
	descriptor = client->descriptor;
	client->descriptor = -1;
	for (index = 0U; index < AC_LOOPBACK_CLIENTS; index++)
		client_close(&loopback->clients[index]);

	/* Gives the browser its page and closes. */
	page_answer(descriptor, page);
	(void)close(descriptor);

	/* Succeeded: redirect holds what came back. */
	return 0;
}

/*
 * Closes what is still open and frees the listener.
 */
void
ac_loopback_close(
	struct ac_loopback *loopback)
{
	unsigned index;

	/* Ignores a listener never opened. */
	if (loopback == NULL)
		return;

	/* Closes the port and each connection, then wipes the requests read. */
	listener_close(&loopback->listeners[0]);
	listener_close(&loopback->listeners[1]);
	for (index = 0U; index < AC_LOOPBACK_CLIENTS; index++)
		client_close(&loopback->clients[index]);
	pk_crypto_wipe(loopback, sizeof(*loopback));
	free(loopback);
}

/* Listens at a free port of 127.0.0.1 and reports it. */
static int
listen_four(
	int *descriptor,
	unsigned *port)
{
	struct sockaddr_in address;
	socklen_t length;
	int made;
	int status;
	int error;

	/* Opens the socket. */
	made = socket(AF_INET, SOCK_STREAM, 0);
	if (made < 0)
		return errno;
	error = descriptor_prepare(made);
	if (error != 0)
		goto failed;

	/* Binds it to a port the system chooses. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	status = bind(made, (struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		error = errno;
		goto failed;
	}
	length = sizeof(address);
	status = getsockname(made, (struct sockaddr *)&address, &length);
	if (status != 0) {
		error = errno;
		goto failed;
	}

	/* Listens. */
	status = listen(made, (int)AC_LOOPBACK_CLIENTS);
	if (status != 0) {
		error = errno;
		goto failed;
	}
	*descriptor = made;
	*port = ntohs(address.sin_port);

	/* Succeeded: listening. */
	return 0;

failed:
	/* Keeps nothing half open. */
	(void)close(made);
	return error;
}

/* Listens at the same port of ::1; descriptor stays -1 when it cannot. */
static int
listen_six(
	int *descriptor,
	unsigned port)
{
	struct sockaddr_in6 address;
	int made;
	int only;
	int status;
	int error;

	/* Opens the socket; a machine without IPv6 fails here. */
	made = socket(AF_INET6, SOCK_STREAM, 0);
	if (made < 0)
		return errno;
	error = descriptor_prepare(made);
	if (error != 0)
		goto failed;

	/* Keeps the socket to IPv6 so IPv4 keeps its own. */
	only = 1;
	status = setsockopt(made, IPPROTO_IPV6, IPV6_V6ONLY, &only, sizeof(only));
	if (status != 0) {
		error = errno;
		goto failed;
	}

	/* Binds the loopback address and the same port, and listens. */
	memset(&address, 0, sizeof(address));
	address.sin6_family = AF_INET6;
	address.sin6_port = htons((uint16_t)port);
	address.sin6_addr = in6addr_loopback;
	status = bind(made, (struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		error = errno;
		goto failed;
	}
	status = listen(made, (int)AC_LOOPBACK_CLIENTS);
	if (status != 0) {
		error = errno;
		goto failed;
	}
	*descriptor = made;

	/* Succeeded: listening on both. */
	return 0;

failed:
	/* Leaves IPv6 closed. */
	(void)close(made);
	return error;
}

/* Sets close-on-exec and non-blocking mode. */
static int
descriptor_prepare(
	int descriptor)
{
	int flags;
	int status;

	/* The descriptor must not pass to a program run later. */
	status = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (status < 0)
		return errno;

	/* Nothing on it may block the wait. */
	flags = fcntl(descriptor, F_GETFL);
	if (flags < 0)
		return errno;
	status = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (status < 0)
		return errno;

	/* Succeeded: the flags are set. */
	return 0;
}

/* Closes a listening socket once. */
static void
listener_close(
	int *descriptor)
{
	/* A listener never opened has nothing to close. */
	if (*descriptor < 0)
		return;
	(void)close(*descriptor);
	*descriptor = -1;
}

/*
 * Waits once and serves what is ready; accepted is set to the place of the
 * connection whose request was taken.
 */
static int
wait_step(
	struct ac_loopback *loopback,
	const char *state,
	int cancel,
	int64_t until_ms,
	struct ac_redirect *redirect,
	int *accepted)
{
	struct pollfd entries[1U + 2U + AC_LOOPBACK_CLIENTS];
	unsigned places[1U + 2U + AC_LOOPBACK_CLIENTS];
	int listeners[2];
	struct ac_loopback_client *client;
	int64_t now;
	int64_t left;
	int64_t age;
	nfds_t count;
	nfds_t first_client;
	nfds_t index;
	unsigned place;
	int ready;
	int taken;

	/* Ends the wait at its time. */
	now = ac_clock_now_ms();
	left = until_ms - now;
	if (left <= 0)
		return ETIMEDOUT;

	/* Watches the cancel, the listeners and each connection. */
	entries[0].fd = cancel;
	entries[0].events = POLLIN;
	entries[0].revents = 0;
	count = 1U;
	for (place = 0U; place < 2U; place++) {
		listeners[place] = -1;
		if (loopback->listeners[place] < 0)
			continue;
		entries[count].fd = loopback->listeners[place];
		entries[count].events = POLLIN;
		entries[count].revents = 0;
		listeners[place] = (int)count;
		count++;
	}
	first_client = count;
	for (place = 0U; place < AC_LOOPBACK_CLIENTS; place++) {
		client = &loopback->clients[place];
		if (client->descriptor < 0)
			continue;
		entries[count].fd = client->descriptor;
		entries[count].events = POLLIN;
		entries[count].revents = 0;
		places[count] = place;
		count++;

		/* Wakes in time to drop a connection that takes too long. */
		age = client->since + AC_LOOPBACK_HEAD_MS - now;
		if (age < left)
			left = age;
	}
	if (left < 0)
		left = 0;

	/* Sleeps until something happens. */
	ready = poll(entries, count, (int)left);
	if (ready < 0) {
		if (errno == EINTR)
			return 0;
		return errno;
	}

	/* The cancel is heard before anything else. */
	if ((entries[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0)
		return ECANCELED;

	/* Reads each connection that has something. */
	for (index = first_client; index < count; index++) {
		if (entries[index].revents == 0)
			continue;
		client = &loopback->clients[places[index]];
		taken = client_receive(loopback, client, state, redirect);
		if (taken != 0) {
			*accepted = (int)places[index];
			return 0;
		}
	}

	/* Drops connections that took too long for their head. */
	now = ac_clock_now_ms();
	for (place = 0U; place < AC_LOOPBACK_CLIENTS; place++) {
		client = &loopback->clients[place];
		if (client->descriptor >= 0 && now - client->since >= AC_LOOPBACK_HEAD_MS)
			client_close(client);
	}

	/* Accepts after reading so a reused place is not read with old events. */
	for (place = 0U; place < 2U; place++) {
		if (listeners[place] < 0)
			continue;
		if (entries[listeners[place]].revents == 0)
			continue;
		listener_accept(loopback, loopback->listeners[place]);
	}

	/* Succeeded: the wait goes on. */
	return 0;
}

/* Accepts one connection, dropping the oldest when there is no room. */
static void
listener_accept(
	struct ac_loopback *loopback,
	int listener)
{
	struct ac_loopback_client *client;
	int descriptor;
	int error;

	/* Takes the connection. */
	descriptor = accept(listener, NULL, NULL);
	if (descriptor < 0) {
		if (errno == EAGAIN || errno == ECONNABORTED || errno == EINTR)
			return;

		/* Out of descriptors or memory: dropping one makes room. */
		client = client_oldest(loopback);
		if (client != NULL)
			client_close(client);
		return;
	}
	error = descriptor_prepare(descriptor);
	if (error != 0) {
		(void)close(descriptor);
		return;
	}

	/* Gives it a place, dropping the oldest connection when all are taken. */
	client = client_place(loopback);
	if (client == NULL) {
		client = client_oldest(loopback);
		client_close(client);
	}
	client->descriptor = descriptor;
	client->since = ac_clock_now_ms();
	client->have = 0U;
}

/* Returns a free place, or NULL. */
static struct ac_loopback_client *
client_place(
	struct ac_loopback *loopback)
{
	unsigned place;

	/* The first place with no connection. */
	for (place = 0U; place < AC_LOOPBACK_CLIENTS; place++) {
		if (loopback->clients[place].descriptor < 0)
			return &loopback->clients[place];
	}

	/* All are taken. */
	return NULL;
}

/* Returns the connection accepted first, or NULL when there is none. */
static struct ac_loopback_client *
client_oldest(
	struct ac_loopback *loopback)
{
	struct ac_loopback_client *oldest;
	unsigned place;

	/* Compares when each was accepted. */
	oldest = NULL;
	for (place = 0U; place < AC_LOOPBACK_CLIENTS; place++) {
		if (loopback->clients[place].descriptor < 0)
			continue;
		if (oldest == NULL || loopback->clients[place].since < oldest->since)
			oldest = &loopback->clients[place];
	}

	/* Succeeded: the oldest, if any. */
	return oldest;
}

/* Closes a connection and wipes what it sent. */
static void
client_close(
	struct ac_loopback_client *client)
{
	/* A free place has nothing to close. */
	if (client->descriptor < 0)
		return;
	(void)close(client->descriptor);
	client->descriptor = -1;
	pk_crypto_wipe(client->head, sizeof(client->head));
	client->have = 0U;
}

/* Answers 404 without waiting and closes. */
static void
client_refuse(
	struct ac_loopback_client *client)
{
	/* The refusal is short; a browser that will not take it loses it. */
	(void)send(client->descriptor, AC_LOOPBACK_REFUSAL, strlen(AC_LOOPBACK_REFUSAL), MSG_NOSIGNAL);
	client_close(client);
}

/* Reads what a connection has; 1 when its request is the one waited for. */
static int
client_receive(
	struct ac_loopback *loopback,
	struct ac_loopback_client *client,
	const char *state,
	struct ac_redirect *redirect)
{
	size_t length;
	ssize_t got;
	const void *nul_byte;
	int accepted;

	/* Appends to the head. */
	got = read(client->descriptor, client->head + client->have, AC_LOOPBACK_HEAD - client->have);
	if (got < 0 && (errno == EAGAIN || errno == EINTR))
		return 0;
	if (got <= 0) {
		client_close(client);
		return 0;
	}
	client->have += (size_t)got;
	client->head[client->have] = '\0';

	/* Waits for the end of the head, up to its limit. */
	length = head_length(client->head, client->have);
	if (length == 0U) {
		if (client->have >= AC_LOOPBACK_HEAD)
			client_close(client);
		return 0;
	}

	/* Judges the request; a NUL byte in it is never right. */
	accepted = 0;
	nul_byte = memchr(client->head, '\0', length);
	if (nul_byte == NULL) {
		client->head[length] = '\0';
		accepted = request_accepted(loopback, client->head, state, redirect);
	}
	if (accepted == 0) {
		client_refuse(client);
		return 0;
	}

	/* Succeeded: this is the one. */
	return 1;
}

/* Returns the length of the head through its empty line, or 0 when not there. */
static size_t
head_length(
	const char *head,
	size_t have)
{
	size_t index;
	int differs;

	/* Looks for CR LF CR LF. */
	for (index = 0U; index + 4U <= have; index++) {
		differs = memcmp(head + index, "\r\n\r\n", 4U);
		if (differs == 0)
			return index + 4U;
	}

	/* The end has not come yet. */
	return 0U;
}

/* Judges one request head; 1 when it is this sign-in's, with redirect filled. */
static int
request_accepted(
	const struct ac_loopback *loopback,
	char *head,
	const char *state,
	struct ac_redirect *redirect)
{
	char *lines;
	char *target;
	char *query;
	char *end;
	char *fragment;
	int differs;
	int accepted;
	int good;

	/* Splits the request line from the header lines. */
	end = strstr(head, "\r\n");
	if (end == NULL)
		return 0;
	*end = '\0';
	lines = end + 2;

	/* Takes the target of a GET. */
	target = NULL;
	good = request_target(head, &target);
	if (good == 0)
		return 0;
	if (target[0] != '/')
		return 0;
	fragment = strchr(target, '#');
	if (fragment != NULL)
		return 0;

	/* Splits off the query and compares the path as written. */
	query = strchr(target, '?');
	if (query == NULL)
		return 0;
	*query = '\0';
	query++;
	differs = strcmp(target, loopback->path);
	if (differs != 0)
		return 0;

	/* The Host must be this port by one of its names. */
	good = hosts_accepted(loopback, lines);
	if (good == 0)
		return 0;

	/* The query must carry the state and one of a code or an error. */
	accepted = query_read(query, state, redirect);
	if (accepted == 0) {
		pk_crypto_wipe(redirect, sizeof(*redirect));
		return 0;
	}

	/* Succeeded: the request is this sign-in's. */
	return 1;
}

/* Splits "GET target HTTP/1.x" and reports the target; 1 when the line has that shape. */
static int
request_target(
	char *line,
	char **target)
{
	char *first;
	char *second;
	char *third;
	int differs;

	/* Two single spaces make three words. */
	first = strchr(line, ' ');
	if (first == NULL)
		return 0;
	*first = '\0';
	second = strchr(first + 1, ' ');
	if (second == NULL)
		return 0;
	*second = '\0';
	third = strchr(second + 1, ' ');
	if (third != NULL)
		return 0;

	/* Only GET, and only HTTP/1.1 or HTTP/1.0. */
	differs = strcmp(line, "GET");
	if (differs != 0)
		return 0;
	differs = strcmp(second + 1, "HTTP/1.1");
	if (differs != 0)
		differs = strcmp(second + 1, "HTTP/1.0");
	if (differs != 0)
		return 0;
	*target = first + 1;

	/* Succeeded: the target is found. */
	return 1;
}

/* Finds the one Host header and checks its value; 1 when it is right. */
static int
hosts_accepted(
	const struct ac_loopback *loopback,
	char *lines)
{
	char *line;
	char *end;
	char *value;
	size_t length;
	unsigned found;
	int named;
	int good;

	/* Walks the header lines. */
	found = 0U;
	value = NULL;
	for (line = lines; line != NULL && line[0] != '\0'; line = end) {
		end = strstr(line, "\r\n");
		if (end != NULL) {
			*end = '\0';
			end += 2;
		}

		/* Counts the Host lines, whatever the case of the name. */
		named = 0;
		length = strlen(line);
		if (length >= 5U && line[4] == ':') {
			line[4] = '\0';
			named = text_equal_ci(line, "Host");
			line[4] = ':';
		}
		if (named != 0) {
			found++;
			value = line + 5;
		}
	}

	/* Exactly one is allowed. */
	if (found != 1U)
		return 0;
	good = host_accepted(loopback, value);
	if (good == 0)
		return 0;

	/* Succeeded: the request is for this port. */
	return 1;
}

/* Compares a Host value, without surrounding blanks, with this port's names. */
static int
host_accepted(
	const struct ac_loopback *loopback,
	char *value)
{
	static const char *const names[] = { "localhost", "127.0.0.1", "[::1]" };
	char expected[64];
	size_t length;
	unsigned index;
	int same;

	/* Trims blanks on both sides. */
	while (*value == ' ' || *value == '\t')
		value++;
	length = strlen(value);
	while (length > 0U && (value[length - 1U] == ' ' || value[length - 1U] == '\t'))
		length--;
	value[length] = '\0';

	/* Compares with each name and the port. */
	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
		(void)snprintf(expected, sizeof(expected), "%s:%u", names[index], loopback->port);
		same = text_equal_ci(value, expected);
		if (same != 0)
			return 1;
	}

	/* Some other host: a page that rebound a name to this address. */
	return 0;
}

/* Takes code, state, error and description from a query; 1 when they are this sign-in's. */
static int
query_read(
	char *query,
	const char *state,
	struct ac_redirect *redirect)
{
	char taken_state[AC_LOOPBACK_STATE + 1U];
	struct ac_loopback_query wanted[4];
	char *pair;
	char *next;
	char *equals;
	const char *value;
	size_t expected;
	size_t length;
	unsigned index;
	int differs;
	int good;
	int same;
	int has_code;
	int has_error;
	int taken;

	/* Names what is taken and where it goes. */
	memset(taken_state, 0, sizeof(taken_state));
	wanted[0].name = "code";
	wanted[0].value = redirect->code;
	wanted[0].room = AC_CODE_MAX;
	wanted[1].name = "state";
	wanted[1].value = taken_state;
	wanted[1].room = AC_LOOPBACK_STATE;
	wanted[2].name = "error";
	wanted[2].value = redirect->error;
	wanted[2].room = sizeof(redirect->error) - 1U;
	wanted[3].name = "error_description";
	wanted[3].value = redirect->description;
	wanted[3].room = AC_DESCRIPTION_MAX;
	for (index = 0U; index < 4U; index++)
		wanted[index].seen = 0;

	/* Splits at '&' and then at the first '=', before decoding. */
	taken = 0;
	for (pair = query; pair != NULL; pair = next) {
		next = strchr(pair, '&');
		if (next != NULL) {
			*next = '\0';
			next++;
		}
		value = "";
		equals = strchr(pair, '=');
		if (equals != NULL) {
			*equals = '\0';
			value = equals + 1;
		}

		/* Decodes the values taken once each; other names are passed over. */
		for (index = 0U; index < 4U; index++) {
			differs = strcmp(pair, wanted[index].name);
			if (differs != 0)
				continue;
			if (wanted[index].seen != 0)
				goto done;
			wanted[index].seen = 1;
			good = value_decode(value, wanted[index].value, wanted[index].room);
			if (good == 0)
				goto done;
		}
	}

	/* The state must be this sign-in's, compared in constant time. */
	if (wanted[1].seen == 0)
		goto done;
	expected = strlen(state);
	length = strlen(taken_state);
	if (length != expected)
		goto done;
	same = pk_crypto_equal((const uint8_t *)taken_state, (const uint8_t *)state, length);
	if (same != 1)
		goto done;

	/* Exactly one of a code and an error is there and not empty. */
	has_code = 0;
	if (redirect->code[0] != '\0')
		has_code = 1;
	has_error = 0;
	if (redirect->error[0] != '\0')
		has_error = 1;
	if (has_code == has_error)
		goto done;
	taken = 1;

done:
	/* The state read from the request is wiped whatever the outcome. */
	pk_crypto_wipe(taken_state, sizeof(taken_state));
	if (taken == 0)
		return 0;

	/* Succeeded: redirect holds what came back. */
	return 1;
}

/* Decodes '+' and %XX once into value; 0 for a bad escape, a NUL or too long. */
static int
value_decode(
	const char *text,
	char *value,
	size_t room)
{
	size_t used;
	int high;
	int low;
	int byte;

	/* Copies each byte, turning escapes into their bytes. */
	used = 0U;
	while (*text != '\0') {
		byte = (unsigned char)*text;
		text++;
		if (byte == '+')
			byte = ' ';
		if (byte == '%') {
			high = hex_value((unsigned char)text[0]);
			if (high < 0)
				return 0;
			low = hex_value((unsigned char)text[1]);
			if (low < 0)
				return 0;
			byte = high * 16 + low;
			if (byte == 0)
				return 0;
			text += 2;
		}
		if (used >= room)
			return 0;
		value[used++] = (char)byte;
	}
	value[used] = '\0';

	/* Succeeded: the value is decoded. */
	return 1;
}

/* Returns the value of a hexadecimal digit, or -1. */
static int
hex_value(
	int character)
{
	/* The digits and both cases of the letters. */
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Compares two ASCII texts without case: 1 or 0. */
static int
text_equal_ci(
	const char *left,
	const char *right)
{
	size_t index;
	int left_character;
	int right_character;

	/* Walks both until either ends. */
	for (index = 0U; left[index] != '\0' && right[index] != '\0'; index++) {
		left_character = (unsigned char)left[index];
		right_character = (unsigned char)right[index];
		if (left_character >= 'A' && left_character <= 'Z')
			left_character += 'a' - 'A';
		if (right_character >= 'A' && right_character <= 'Z')
			right_character += 'a' - 'A';
		if (left_character != right_character)
			return 0;
	}
	if (left[index] != '\0' || right[index] != '\0')
		return 0;

	/* Succeeded: the same. */
	return 1;
}

/* Sends the page to the browser and waits briefly for it to take it. */
static void
page_answer(
	int descriptor,
	const char *page)
{
	static const char opening[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body><p>";
	static const char closing[] = "</p></body></html>";
	const char *words;
	char *escaped;
	char *reply;
	size_t room;
	int64_t until;
	int written;

	/* Uses the listener's own words when the caller has none. */
	words = page;
	if (words == NULL || words[0] == '\0')
		words = AC_LOOPBACK_PAGE;
	escaped = page_escape(words);
	if (escaped == NULL)
		return;

	/* Writes the head and the body as one reply. */
	room = strlen(escaped) + sizeof(opening) + sizeof(closing) + 320U;
	reply = malloc(room);
	if (reply == NULL) {
		free(escaped);
		return;
	}
	written = snprintf(reply,
			   room,
			   "HTTP/1.1 200 OK\r\n"
			   "Content-Type: text/html; charset=utf-8\r\n"
			   "Content-Length: %zu\r\n"
			   "Cache-Control: no-store\r\n"
			   "Content-Security-Policy: default-src 'none'\r\n"
			   "Referrer-Policy: no-referrer\r\n"
			   "Connection: close\r\n"
			   "\r\n"
			   "%s%s%s",
			   strlen(opening) + strlen(escaped) + strlen(closing),
			   opening,
			   escaped,
			   closing);
	free(escaped);

	/* Sends it, then lets the browser close before this end does. */
	if (written > 0 && (size_t)written < room) {
		until = ac_clock_now_ms() + AC_LOOPBACK_DRAIN_MS;
		send_by(descriptor, reply, (size_t)written, until);
		(void)shutdown(descriptor, SHUT_WR);
		drain_by(descriptor, until);
	}
	free(reply);
}

/* Returns a malloc'd copy of page with the markup characters escaped, or NULL. */
static char *
page_escape(
	const char *page)
{
	const char *piece;
	char *escaped;
	char plain[2];
	size_t length;
	size_t used;
	size_t index;

	/* The longest escape is six bytes for one. */
	length = strlen(page);
	escaped = malloc(length * 6U + 1U);
	if (escaped == NULL)
		return NULL;

	/* Writes each character or its escape. */
	used = 0U;
	for (index = 0U; index < length; index++) {
		plain[0] = page[index];
		plain[1] = '\0';
		piece = plain;
		if (page[index] == '&')
			piece = "&amp;";
		else if (page[index] == '<')
			piece = "&lt;";
		else if (page[index] == '>')
			piece = "&gt;";
		else if (page[index] == '"')
			piece = "&quot;";
		else if (page[index] == '\'')
			piece = "&#39;";
		memcpy(escaped + used, piece, strlen(piece));
		used += strlen(piece);
	}
	escaped[used] = '\0';

	/* Succeeded: the text is safe in the page. */
	return escaped;
}

/* Sends every byte, waiting for room until until_ms. */
static void
send_by(
	int descriptor,
	const char *bytes,
	size_t length,
	int64_t until_ms)
{
	struct pollfd entry;
	size_t done;
	ssize_t sent;
	int64_t left;
	int ready;

	/* Sends what the socket takes and waits for more room. */
	done = 0U;
	while (done < length) {
		sent = send(descriptor, bytes + done, length - done, MSG_NOSIGNAL);
		if (sent > 0) {
			done += (size_t)sent;
			continue;
		}
		if (sent < 0 && errno != EAGAIN && errno != EINTR)
			return;
		left = until_ms - ac_clock_now_ms();
		if (left <= 0)
			return;
		entry.fd = descriptor;
		entry.events = POLLOUT;
		entry.revents = 0;
		ready = poll(&entry, 1U, (int)left);
		if (ready < 0 && errno != EINTR)
			return;
	}
}

/* Reads and discards until the other end closes or until_ms. */
static void
drain_by(
	int descriptor,
	int64_t until_ms)
{
	struct pollfd entry;
	char scratch[512];
	ssize_t got;
	int64_t left;
	int ready;

	/* Waits for data or the end, discarding what comes. */
	for (;;) {
		left = until_ms - ac_clock_now_ms();
		if (left <= 0)
			return;
		entry.fd = descriptor;
		entry.events = POLLIN;
		entry.revents = 0;
		ready = poll(&entry, 1U, (int)left);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			return;
		got = read(descriptor, scratch, sizeof(scratch));
		if (got > 0)
			continue;
		if (got < 0 && (errno == EAGAIN || errno == EINTR))
			continue;
		return;
	}
}
