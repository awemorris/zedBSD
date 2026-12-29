/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's store (store.h): its clients.
 *
 * Who is at the other end of a connection is taken once, when it connects:
 * root and users from 1000 up are served, others are closed, and each request
 * works on that user's state alone.  One poll loop serves every client.  At
 * most one frame is read from each connection in a round, every socket is
 * non-blocking, and an answer a client does not take is kept for it until it
 * grows too large, so that no client makes the others wait.
 *
 * A client that sends a malformed frame is closed, and only its uid is logged.
 */

#include "store.h"
#include "ops.h"
#include "privsep.h"
#include "protocol.h"
#include "state.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* The first uid of people; the accounts below it, but root, are not served. */
#define AC_PEOPLE_UID		1000

/* Fixed poll entries before clients: listener socket and starting process life pipe. */
#define AC_STORE_FIXED_POLL	2U

static void set_flags(int descriptor);
static int peer_uid(int descriptor, uid_t *uid);
static int64_t timespec_ms(const struct timespec *now);
static int expire_frames(struct ac_store *store, const struct timespec *now);
static void accept_client(struct ac_store *store);
static void close_client(struct ac_store *store, struct ac_connection *connection);
static void close_broken(struct ac_store *store);
static void store_shutdown(struct ac_store *store);
static void read_client(struct ac_store *store, struct ac_connection *connection);
static void flush_client(struct ac_connection *connection);
static void refuse_frame(struct ac_connection *connection);

/*
 * Serves the clients of the listening socket until the process is told to
 * end or the starting process's life pipe closes.  channel leads to the parent
 * of the network workers, users is the directory of the users' files,
 * parent_life is the read end of the starting process's life pipe (-1: none),
 * and key the 32 bytes of the machine key, which the caller keeps while the
 * store runs.
 */
void
ac_store_run(
	int listener,
	int channel,
	int users,
	int parent_life,
	const unsigned char *key)
{
	static struct ac_store store;
	struct ac_connection *connection;
	struct pollfd watched[AC_CONNECTIONS_MAX + AC_JOBS_MAX + AC_STORE_FIXED_POLL];
	size_t owner[AC_CONNECTIONS_MAX + AC_STORE_FIXED_POLL];
	struct timespec now;
	char drained[64];
	ssize_t got;
	size_t client_count;
	size_t job_count;
	size_t count;
	size_t i;
	int timeout;
	int live_timeout;
	int status;
	int error;

	/* The store's state: no client and no user yet. */
	store.listener = listener;
	store.channel = channel;
	store.users = users;
	store.key = key;
	store.lives = NULL;
	store.jobs = NULL;
	store.live_generation = 0U;
	for (i = 0; i < AC_CONNECTIONS_MAX; i++)
		store.connections[i].descriptor = -1;
	set_flags(listener);
	set_flags(channel);
	(void)fcntl(users, F_SETFD, FD_CLOEXEC);

	/* Keeps the starting process's life pipe non-blocking and closed across exec when present. */
	if (parent_life >= 0)
		set_flags(parent_life);

	/* The serials start at random, so that a restart does not repeat them. */
	error = pk_crypto_random((uint8_t *)&store.serial, sizeof(store.serial));
	if (error != 0) {
		syslog(LOG_ERR, "the store has no random bytes");
		store_shutdown(&store);
		return;
	}

	/* One round for each event. */
	for (;;) {
		/* Closes timed-out partial frames, forgets idle users, and picks the soonest poll timeout. */
		status = clock_gettime(CLOCK_MONOTONIC, &now);
		timeout = -1;
		if (status == 0) {
			timeout = expire_frames(&store, &now);
			live_timeout = ac_live_expire(&store, &now);
			if (live_timeout >= 0 && (timeout < 0 || live_timeout < timeout))
				timeout = live_timeout;
		}

		/* Shortens poll when queued worker jobs are retrying submission. */
		timeout = ac_refresh_poll_timeout(&store, timeout);

		/* The listener, the starting process's pipe, every client, and every running worker job socket. */
		watched[0].fd = store.listener;
		watched[0].events = POLLIN;
		watched[0].revents = 0;
		watched[1].fd = parent_life;
		watched[1].events = POLLIN;
		watched[1].revents = 0;
		count = AC_STORE_FIXED_POLL;
		for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
			connection = &store.connections[i];
			if (connection->descriptor < 0)
				continue;
			watched[count].fd = connection->descriptor;
			watched[count].events = POLLIN;
			if (connection->queued != 0)
				watched[count].events |= POLLOUT;
			watched[count].revents = 0;
			owner[count] = i;
			count++;
		}
		client_count = count;
		job_count = ac_refresh_poll_fill(&store, watched + client_count, AC_JOBS_MAX);
		count += job_count;

		status = poll(watched, (nfds_t)count, timeout);
		if (status < 0) {
			if (errno == EINTR)
				continue;
			syslog(LOG_ERR, "the store could not wait: %m");
			break;
		}

		/* The starting process is gone: nothing is ever written to its pipe. */
		if (watched[1].revents != 0) {
			got = read(parent_life, drained, sizeof(drained));
			if (got == 0 ||
			    (got < 0 &&
			     errno != EAGAIN &&
			     errno != EWOULDBLOCK &&
			     errno != EINTR)) {
				syslog(LOG_ERR, "the starting process ended: store ending");
				break;
			}
		}

		/* Worker job sockets first so refreshed tokens are ready for waiting clients. */
		ac_refresh_poll_handle(&store, watched + client_count, job_count);

		/* The clients next: what they can take, then what they send. */
		for (i = AC_STORE_FIXED_POLL; i < client_count; i++) {
			connection = &store.connections[owner[i]];
			if ((watched[i].revents & POLLOUT) != 0 && !connection->broken)
				flush_client(connection);
			if ((watched[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0 && !connection->broken)
				read_client(&store, connection);
		}
		close_broken(&store);

		/* Then a new one, which may take a slot just freed. */
		if (watched[0].revents != 0)
			accept_client(&store);
	}

	/* Releases jobs, closes clients and wipes cached secrets before returning. */
	store_shutdown(&store);
}

/*
 * Sends a whole frame to a client, keeping what the socket does not take for
 * later.  A client whose answers would pass AC_OUTPUT_MAX, or whose socket
 * fails, is marked broken.
 */
void
ac_connection_send(
	struct ac_connection *connection,
	const void *frame,
	size_t length)
{
	const unsigned char *bytes;
	ssize_t sent;

	/* Nothing more goes to a client being closed. */
	if (connection->broken)
		return;

	/* While nothing waits, as much as the socket takes goes at once. */
	bytes = frame;
	if (connection->queued == 0) {
		sent = send(connection->descriptor, bytes, length, MSG_DONTWAIT | MSG_NOSIGNAL);
		if (sent < 0) {
			if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
				connection->broken = 1;
				return;
			}
			sent = 0;
		}
		bytes += sent;
		length -= (size_t)sent;
		if (length == 0)
			return;
	}

	/* The rest waits, up to the limit. */
	if (length > AC_OUTPUT_MAX - connection->queued) {
		connection->broken = 1;
		return;
	}
	if (connection->output == NULL) {
		connection->output = malloc(AC_OUTPUT_MAX);
		if (connection->output == NULL) {
			connection->broken = 1;
			return;
		}
	}
	memcpy(connection->output + connection->queued, bytes, length);
	connection->queued += length;
}

/*
 * Notes a request whose answer is to come.
 *
 * Returns 0, or EBUSY when the client has AC_WAITING_MAX waiting already.
 */
int
ac_connection_wait(
	struct ac_connection *connection,
	uint32_t request)
{
	/* Refuses one more than the room. */
	if (connection->waiting_count >= AC_WAITING_MAX)
		return EBUSY;

	/* Succeeded: the request waits. */
	connection->waiting[connection->waiting_count] = request;
	connection->waiting_count++;
	return 0;
}

/*
 * Forgets a waiting request.
 *
 * Returns 1 when the request was waiting, else 0.
 */
int
ac_connection_done(
	struct ac_connection *connection,
	uint32_t request)
{
	size_t i;

	/* The first one of the number, the last one taking its place. */
	for (i = 0; i < connection->waiting_count; i++) {
		if (connection->waiting[i] != request)
			continue;
		connection->waiting_count--;
		connection->waiting[i] = connection->waiting[connection->waiting_count];
		return 1;
	}

	/* Reports that nothing waited under the number. */
	return 0;
}

/* Makes a descriptor of the store non-blocking and closed across an exec. */
static void
set_flags(
	int descriptor)
{
	(void)fcntl(descriptor, F_SETFL, O_NONBLOCK);
	(void)fcntl(descriptor, F_SETFD, FD_CLOEXEC);
}

/* Tells the effective user at the other end of a connection; 0 or an errno value. */
static int
peer_uid(
	int descriptor,
	uid_t *uid)
{
#ifdef __linux__
	struct ucred credentials;
	socklen_t size;
	int status;

	/* Linux (the host tests): SO_PEERCRED. */
	size = sizeof(credentials);
	status = getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &size);
	if (status != 0)
		return errno;
	*uid = credentials.uid;
	return 0;
#else
	gid_t gid;
	int status;

	/* The peer's effective user, as the kernel recorded it. */
	status = getpeereid(descriptor, uid, &gid);
	if (status != 0)
		return errno;

	/* Succeeded: the user. */
	return 0;
#endif
}

/* Converts a CLOCK_MONOTONIC timestamp to milliseconds. */
static int64_t
timespec_ms(
	const struct timespec *now)
{
	/* Combines whole seconds and whole milliseconds. */
	return (int64_t)now->tv_sec * 1000 + (int64_t)(now->tv_nsec / 1000000L);
}

/*
 * Closes clients whose incomplete frame exceeded AC_FRAME_MS, and returns the
 * milliseconds until the next partial frame expires, or -1 when none is open.
 */
static int
expire_frames(
	struct ac_store *store,
	const struct timespec *now)
{
	struct ac_connection *connection;
	int64_t now_ms;
	int64_t elapsed;
	int64_t left;
	int next;
	size_t i;

	/* Scans every connected client currently holding an incomplete frame. */
	now_ms = timespec_ms(now);
	next = -1;
	for (i = 0U; i < AC_CONNECTIONS_MAX; i++) {
		connection = &store->connections[i];
		if (connection->descriptor < 0 || connection->have == 0U || connection->frame_started < 0)
			continue;

		/* Closes the connection silently once its incomplete frame exceeds the limit. */
		elapsed = now_ms - connection->frame_started;
		if (elapsed < 0)
			elapsed = 0;
		if (elapsed >= (int64_t)AC_FRAME_MS) {
			close_client(store, connection);
			continue;
		}

		/* Tracks the soonest remaining deadline across all open partial frames. */
		left = (int64_t)AC_FRAME_MS - elapsed;
		if (left > (int64_t)INT_MAX)
			left = (int64_t)INT_MAX;
		if (next < 0 || (int)left < next)
			next = (int)left;
	}

	/* Succeeded: returns the soonest remaining wait, or -1 when none is active. */
	return next;
}

/* Takes one new client into a free slot, or closes it at once. */
static void
accept_client(
	struct ac_store *store)
{
	struct ac_connection *connection;
	unsigned same;
	uid_t uid;
	int descriptor;
	int status;
	int error;
	size_t i;

	/* The client that waits. */
	descriptor = accept(store->listener, NULL, NULL);
	if (descriptor < 0)
		return;

	/* Root and people are served; services' accounts are not. */
	error = peer_uid(descriptor, &uid);
	if (error != 0 || (uid != 0 && uid < AC_PEOPLE_UID)) {
		(void)close(descriptor);
		return;
	}

	/* A free slot, within the user's share; a full table turns the client away. */
	connection = NULL;
	same = 0;
	for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
		if (store->connections[i].descriptor < 0) {
			if (connection == NULL)
				connection = &store->connections[i];
		} else if (store->connections[i].uid == uid) {
			same++;
		}
	}
	if (connection == NULL || same >= AC_CONNECTIONS_USER_MAX) {
		(void)close(descriptor);
		return;
	}

	/* The room of its frames. */
	memset(connection, 0, sizeof(*connection));
	connection->descriptor = -1;
	connection->input = malloc(ACP_FRAME_MAX);
	if (connection->input == NULL) {
		(void)close(descriptor);
		return;
	}

	/* No client makes the store wait, and no child inherits it. */
	status = fcntl(descriptor, F_SETFL, O_NONBLOCK);
	if (status == 0)
		status = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (status != 0) {
		free(connection->input);
		connection->input = NULL;
		(void)close(descriptor);
		return;
	}

	/* The client is served from the next round. */
	connection->uid = uid;
	connection->descriptor = descriptor;
}

/* Closes a client, forgets its waiting requests and wipes what went to and from it. */
static void
close_client(
	struct ac_store *store,
	struct ac_connection *connection)
{
	/* Detaches waiting requests from any running refresh jobs (jobs keep running). */
	ac_refresh_drop_connection(store, connection);

	pk_crypto_wipe(connection->input, ACP_FRAME_MAX);
	free(connection->input);
	connection->input = NULL;
	if (connection->output != NULL) {
		pk_crypto_wipe(connection->output, AC_OUTPUT_MAX);
		free(connection->output);
		connection->output = NULL;
	}
	(void)close(connection->descriptor);
	connection->descriptor = -1;
	connection->have = 0;
	connection->frame_started = 0;
	connection->queued = 0;
	connection->waiting_count = 0;
	connection->listed = 0;
	connection->told = 0;
	connection->broken = 0;
}

/* Closes the clients marked broken. */
static void
close_broken(
	struct ac_store *store)
{
	size_t i;

	/* Every client in use. */
	for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
		if (store->connections[i].descriptor >= 0 && store->connections[i].broken)
			close_client(store, &store->connections[i]);
	}
}

/* Closes running jobs and clients, drops all user states and wipes store memory. */
static void
store_shutdown(
	struct ac_store *store)
{
	size_t i;

	/* Releases running and queued worker jobs first. */
	ac_refresh_shutdown(store);

	/* Closes every connected client and wipes its buffers. */
	for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
		if (store->connections[i].descriptor >= 0)
			close_client(store, &store->connections[i]);
	}

	/* Wipes and drops every loaded user state, token and secret. */
	while (store->lives != NULL)
		ac_live_drop(store, store->lives->user.uid);

	/* Clears the remaining store fields before returning to the caller. */
	pk_crypto_wipe(store, sizeof(*store));
}

/* Receives from a client up to the end of its current frame, and runs a whole one. */
static void
read_client(
	struct ac_store *store,
	struct ac_connection *connection)
{
	struct acp_header header;
	struct timespec started;
	size_t wanted;
	ssize_t got;
	int was_empty;
	int clock_status;
	int error;

	/* The header first, then the rest of the frame it announces. */
	wanted = ACP_HEADER_SIZE;
	if (connection->have >= ACP_HEADER_SIZE) {
		error = acp_header_read(connection->input, &header);
		if (error != 0) {
			refuse_frame(connection);
			return;
		}
		wanted = header.length;
	}

	/* Reads the next bytes of the current frame and notes whether it just started. */
	was_empty = 0;
	if (connection->have == 0U)
		was_empty = 1;
	got = read(connection->descriptor, connection->input + connection->have, wanted - connection->have);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
		return;
	if (got <= 0) {
		connection->broken = 1;
		return;
	}
	connection->have += (size_t)got;

	/* Notes when the first byte of this frame arrived; unreadable clock leaves it untimed. */
	if (was_empty != 0) {
		clock_status = clock_gettime(CLOCK_MONOTONIC, &started);
		if (clock_status == 0)
			connection->frame_started = timespec_ms(&started);
		else
			connection->frame_started = -1;
	}

	/* Waits until the whole header has arrived. */
	if (connection->have < ACP_HEADER_SIZE)
		return;

	/* A header that breaks the protocol closes the client. */
	error = acp_header_read(connection->input, &header);
	if (error != 0) {
		refuse_frame(connection);
		return;
	}
	if (connection->have < header.length)
		return;

	/* A whole frame: checked, run, wiped, and the next one starts. */
	error = acp_check(header.op, connection->input + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	if (error != 0) {
		refuse_frame(connection);
		return;
	}
	op_run(store, connection, &header, connection->input + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	pk_crypto_wipe(connection->input, header.length);
	connection->have = 0;
	connection->frame_started = 0;
}

/* Sends what waits for a client, as much as the socket takes. */
static void
flush_client(
	struct ac_connection *connection)
{
	ssize_t sent;
	size_t left;

	/* Nothing waits. */
	if (connection->queued == 0)
		return;

	/* As much as there is room for now. */
	sent = send(connection->descriptor, connection->output, connection->queued, MSG_DONTWAIT | MSG_NOSIGNAL);
	if (sent < 0) {
		if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
			connection->broken = 1;
		return;
	}

	/* The rest moves to the front, and what went is wiped. */
	left = connection->queued - (size_t)sent;
	memmove(connection->output, connection->output + sent, left);
	pk_crypto_wipe(connection->output + left, (size_t)sent);
	connection->queued = left;
}

/* Closes a client whose frame broke the protocol, saying only whose it was. */
static void
refuse_frame(
	struct ac_connection *connection)
{
	syslog(LOG_WARNING, "a request of user %lu broke the protocol", (unsigned long)connection->uid);
	connection->broken = 1;
}
