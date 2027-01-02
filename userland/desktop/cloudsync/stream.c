/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stream socket (stream.h): the bytes of a file of a mount that are not on
 * this computer, taken from the service and handed over in memory.  Nothing is
 * written to the disk or the table, and no local file is opened for it.
 *
 * One thread listens and reads the requests of every connection (this file);
 * each connection has a thread of its own that asks the service and writes the
 * answers (stream-serve.c).  The listener never waits for the service: it
 * stops a call by setting the connection's cancel.  A connection holds the
 * account only during one call (cl_run_stream_begin), so that an account can
 * end while a program reads.
 *
 * At most two connections use the service at once, so that the sends and the
 * rounds are not held up; the others wait in the order they came
 * (cl_stream_enter).  A turn is taken before the account is held and given
 * back before the answer is written.  From its turn on, a request has
 * CL_STREAM_LIMIT_MS (stream-serve.c): the listener cancels it when that
 * passes.
 *
 * Only processes of the daemon's effective user may ask: the socket is 0600 in
 * a 0700 directory, and the peer's user is checked before a byte is read.
 * Only a file the tree of a mounted account shows can be asked for, by its
 * absolute path under the mount, so nothing is read here that the same process
 * could not read through the mount.
 */

#include "userland/desktop/cloudsync/stream.h"

#include "userland/desktop/cloudsync/stream-peer.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <syslog.h>
#include <unistd.h>

/* The times are the tests' to shorten. */
#ifndef CL_STREAM_REQUEST_MS
#define CL_STREAM_REQUEST_MS	10000		/* for the OPEN, and between the bytes of a request */
#endif
#ifndef CL_STREAM_IDLE_MS
#define CL_STREAM_IDLE_MS	300000		/* after an answer with nothing asked */
#endif

#define STREAM_PEERS		8		/* connections at once */
#define STREAM_FLOWS		2U		/* connections that use the service at once */
#define STREAM_ACCEPT_REST_MS	1000		/* the socket is left alone after accept failed for want of something */
#define STREAM_BURST		64		/* requests taken from one connection before the others have a turn */

static pthread_mutex_t stream_lock = PTHREAD_MUTEX_INITIALIZER;	/* begin and end; guards stream_started */
static int stream_started;			/* the listener runs */
static int stream_stopping;			/* atomic: the listener is to end */
static int stream_listen_fd = -1;		/* written while not started */
static int stream_wake_fds[2] = { -1, -1 };	/* a byte wakes the listener; written while not started */
static pthread_t stream_listener;
static char stream_socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];	/* removed at the end */
static char stream_home[PATH_MAX];		/* $HOME as the mounts are named; fixed while started */
static char stream_real_home[PATH_MAX];		/* the same without links, as a program's path begins */
static struct stream_peer *stream_peers[STREAM_PEERS];	/* the listener's own */
static int64_t stream_accept_after;		/* the listener's own: no accept before this */

/* The turns at the service.  stream_turn_lock is never held together with a connection's lock. */
static pthread_mutex_t stream_turn_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t stream_turn = PTHREAD_COND_INITIALIZER;
static unsigned stream_flows;			/* guarded by stream_turn_lock: how many use the service */
static uint64_t stream_next;			/* guarded by stream_turn_lock: the last number handed out */
static uint64_t stream_waiting[STREAM_PEERS];	/* guarded by stream_turn_lock: the numbers that wait; 0: free */

static int stream_start(void);
static int stream_socket_open(void);
static int stream_nonblocking(int fd);
static void *stream_run(void *argument);
static int stream_wait_ms(int64_t now);
static int64_t stream_deadline_locked(const struct stream_peer *peer);
static void stream_wake_drain(void);
static void stream_accept(void);
static void stream_refuse(int fd);
static int stream_peer_new(int fd, struct stream_peer **peer);
static void stream_peer_stop(struct stream_peer *peer);
static void stream_peer_free(struct stream_peer *peer);
static void stream_reap(void);
static int stream_receive(struct stream_peer *peer);
static int stream_head_good(const struct stream_peer *peer, const struct cl_stream_request *request);
static int stream_path_good(struct stream_peer *peer, size_t length);
static int stream_hand(struct stream_peer *peer, const struct cl_stream_request *request);
static void stream_cancel_locked(struct stream_peer *peer);
static void stream_limit_locked(struct stream_peer *peer, int64_t now);
static int stream_first_locked(uint64_t number);
static void stream_turns_wake(void);

/*
 * Makes the stream socket and the thread that listens on it, once; any
 * account's thread may call it.
 */
int
cl_stream_begin(void)
{
	int error;

	(void)pthread_mutex_lock(&stream_lock);

	error = 0;
	if (stream_started == 0) {
		error = stream_start();
		if (error == 0)
			stream_started = 1;
		else
			syslog(LOG_WARNING, "the stream socket could not be made: error=%d", error);
	}

	(void)pthread_mutex_unlock(&stream_lock);
	if (error != 0)
		return error;

	/* Succeeded: programs can connect. */
	return 0;
}

/*
 * Closes every connection, ends the listener and removes the socket.
 */
void
cl_stream_end(void)
{
	(void)pthread_mutex_lock(&stream_lock);

	if (stream_started == 0) {
		(void)pthread_mutex_unlock(&stream_lock);

		return;
	}

	/* The listener stops every connection before it ends. */
	portable_atomic_store(&stream_stopping, 1, PORTABLE_RELEASE);
	cl_stream_wake_listener();
	(void)pthread_join(stream_listener, NULL);
	(void)close(stream_listen_fd);
	(void)unlink(stream_socket_path);
	(void)close(stream_wake_fds[0]);
	(void)close(stream_wake_fds[1]);
	stream_listen_fd = -1;
	portable_atomic_store(&stream_stopping, 0, PORTABLE_RELEASE);
	stream_started = 0;

	(void)pthread_mutex_unlock(&stream_lock);
}

/* Wakes the listener from its poll. */
void
cl_stream_wake_listener(void)
{
	ssize_t written;

	/* A full pipe already wakes it. */
	do {
		written = write(stream_wake_fds[1], "", 1U);
	} while (written < 0 && errno == EINTR);
}

/*
 * Waits until fewer than STREAM_FLOWS connections use the service and every
 * connection that came before has had its turn.  Ends with ECANCELED when
 * cancel is set while waiting; whoever sets it calls stream_turns_wake.
 */
int
cl_stream_enter(
	struct ol_cancel *cancel)
{
	uint64_t number;
	int canceled;
	int first;
	int error;
	int at;

	(void)pthread_mutex_lock(&stream_turn_lock);

	/* A number in the order of arrival; there is a place for every connection. */
	stream_next++;
	number = stream_next;
	for (at = 0; at < STREAM_PEERS; at++) {
		if (stream_waiting[at] == 0U)
			break;
	}
	if (at == STREAM_PEERS) {
		(void)pthread_mutex_unlock(&stream_turn_lock);

		return EAGAIN;
	}
	stream_waiting[at] = number;

	/* Until there is room and no one who came before waits. */
	for (;;) {
		canceled = ol_cancel_is_set(cancel);
		if (canceled != 0) {
			error = ECANCELED;
			break;
		}
		first = stream_first_locked(number);
		if (first != 0 && stream_flows < STREAM_FLOWS) {
			stream_flows++;
			error = 0;
			break;
		}
		(void)pthread_cond_wait(&stream_turn, &stream_turn_lock);
	}

	/* The next in line may have room too. */
	stream_waiting[at] = 0U;
	(void)pthread_cond_broadcast(&stream_turn);

	(void)pthread_mutex_unlock(&stream_turn_lock);
	if (error != 0)
		return error;

	/* Succeeded: one of the turns is held. */
	return 0;
}

/*
 * Gives back a turn cl_stream_enter gave.
 */
void
cl_stream_leave(void)
{
	(void)pthread_mutex_lock(&stream_turn_lock);

	stream_flows--;
	(void)pthread_cond_broadcast(&stream_turn);

	(void)pthread_mutex_unlock(&stream_turn_lock);
}

/* Writes a program's path with $HOME as the mounts are named, when it begins with the home without links. */
int
cl_stream_home_path(
	char *path)
{
	char made[CL_STREAM_PATH_MAX + 1U];
	size_t length;
	int differs;
	int written;

	length = strlen(stream_real_home);
	differs = strncmp(path, stream_real_home, length);
	if (differs != 0 || path[length] != '/')
		return 0;
	written = snprintf(made, sizeof(made), "%s/%s", stream_home, path + length + 1U);
	if (written < 0 || (size_t)written >= sizeof(made))
		return ENOENT;
	memcpy(path, made, (size_t)written + 1U);

	/* Succeeded: the path as the mounts are named. */
	return 0;
}

/* Takes the home's names, makes the socket and starts the listener with every signal blocked. */
static int
stream_start(void)
{
	const char *home;
	const char *real;
	sigset_t block;
	sigset_t before;
	int status;
	int written;
	int error;

	/* The mounts are under $HOME as it is written; a program's path comes without links. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return EINVAL;
	written = snprintf(stream_home, sizeof(stream_home), "%s", home);
	if (written < 0 || (size_t)written >= sizeof(stream_home))
		return ENAMETOOLONG;
	real = realpath(stream_home, stream_real_home);
	if (real == NULL)
		return errno;

	/* The socket, and the pipe that wakes the listener. */
	error = stream_socket_open();
	if (error != 0)
		return error;
	status = pipe(stream_wake_fds);
	if (status != 0) {
		error = errno;
		(void)close(stream_listen_fd);
		(void)unlink(stream_socket_path);
		return error;
	}
	(void)stream_nonblocking(stream_wake_fds[0]);
	(void)stream_nonblocking(stream_wake_fds[1]);

	/* The threads of the stream take no signal; the daemon's thread of each account keeps its mask. */
	(void)sigfillset(&block);
	(void)pthread_sigmask(SIG_BLOCK, &block, &before);
	error = pthread_create(&stream_listener, NULL, stream_run, NULL);
	(void)pthread_sigmask(SIG_SETMASK, &before, NULL);
	if (error != 0) {
		(void)close(stream_wake_fds[0]);
		(void)close(stream_wake_fds[1]);
		(void)close(stream_listen_fd);
		(void)unlink(stream_socket_path);
		return error;
	}

	/* Succeeded: the listener runs. */
	return 0;
}

/* Binds and listens on stream.sock in the kind's directory, for the user alone. */
static int
stream_socket_open(void)
{
	struct sockaddr_un address;
	char directory[PATH_MAX];
	int written;
	int status;
	int fd;
	int error;

	/* The kind's directory is made for the user alone. */
	error = ol_kind_directory("cloud", directory, sizeof(directory));
	if (error != 0)
		return error;
	written = snprintf(stream_socket_path, sizeof(stream_socket_path), "%s/%s", directory, CL_STREAM_SOCKET);
	if (written < 0 || (size_t)written >= sizeof(stream_socket_path))
		return ENAMETOOLONG;

	/* A socket left by a daemon before goes. */
	status = unlink(stream_socket_path);
	if (status != 0 && errno != ENOENT)
		return errno;

	/* The socket, never blocking, its mode set before anyone can connect. */
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return errno;
	error = stream_nonblocking(fd);
	if (error != 0) {
		(void)close(fd);
		return error;
	}
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path, stream_socket_path, (size_t)written + 1U);
	status = bind(fd, (const struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	status = chmod(stream_socket_path, 0600);
	if (status == 0)
		status = listen(fd, STREAM_PEERS);
	if (status != 0) {
		error = errno;
		(void)close(fd);
		(void)unlink(stream_socket_path);
		return error;
	}
	stream_listen_fd = fd;

	/* Succeeded: listening. */
	return 0;
}

/* Makes a descriptor never block and close on exec. */
static int
stream_nonblocking(
	int fd)
{
	int flags;
	int status;

	flags = fcntl(fd, F_GETFL);
	if (flags < 0)
		return errno;
	status = fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	if (status != 0)
		return errno;
	status = fcntl(fd, F_SETFD, FD_CLOEXEC);
	if (status != 0)
		return errno;

	/* Succeeded: set. */
	return 0;
}

/* The listener: takes connections and their requests until the end. */
static void *
stream_run(
	void *argument)
{
	struct pollfd polled[2 + STREAM_PEERS];
	struct stream_peer *peer;
	int64_t now;
	int64_t deadline;
	int stopping;
	int goes_on;
	int taken;
	int timeout;
	int ready;
	int at;

	(void)argument;
	for (;;) {
		stopping = portable_atomic_load(&stream_stopping, PORTABLE_ACQUIRE);
		if (stopping != 0)
			break;

		/* The wake pipe, the socket unless accept is resting, and every connection still read. */
		now = ol_clock_ms();
		polled[0].fd = stream_wake_fds[0];
		polled[0].events = POLLIN;
		polled[1].fd = stream_listen_fd;
		polled[1].events = POLLIN;
		polled[1].revents = 0;
		if (now < stream_accept_after)
			polled[1].fd = -1;
		for (at = 0; at < STREAM_PEERS; at++) {
			peer = stream_peers[at];
			polled[2 + at].fd = -1;
			polled[2 + at].events = 0;
			polled[2 + at].revents = 0;
			if (peer == NULL || peer->dead != 0)
				continue;
			polled[2 + at].fd = peer->fd;
			if (peer->held == 0)
				polled[2 + at].events = POLLIN;
		}
		timeout = stream_wait_ms(now);
		ready = poll(polled, 2 + STREAM_PEERS, timeout);
		if (ready < 0)
			continue;
		stream_wake_drain();

		/* What came, and what a held request or the time now allows. */
		now = ol_clock_ms();
		for (at = 0; at < STREAM_PEERS; at++) {
			peer = stream_peers[at];
			if (peer == NULL || peer->dead != 0)
				continue;
			goes_on = 1;
			if (peer->held != 0) {
				if ((polled[2 + at].revents & (POLLHUP | POLLERR)) != 0) {
					goes_on = 0;
				} else {
					struct cl_stream_request request;

					memcpy(&request, peer->head, sizeof(request));
					taken = stream_hand(peer, &request);
					if (taken != 0) {
						peer->held = 0;
						peer->headed = 0U;
						peer->pathed = 0U;
					}
				}
			} else if (polled[2 + at].revents != 0) {
				goes_on = stream_receive(peer);
			}
			if (goes_on != 0) {
				(void)pthread_mutex_lock(&peer->lock);

				/* A request past its limit is cancelled before the connection's own time is looked at. */
				stream_limit_locked(peer, now);
				deadline = stream_deadline_locked(peer);
				(void)pthread_mutex_unlock(&peer->lock);
				if (deadline != 0 && now >= deadline)
					goes_on = 0;
			}
			if (goes_on == 0)
				stream_peer_stop(peer);
		}

		/* Ended connections free their places before new ones are taken. */
		stream_reap();
		if ((polled[1].revents & POLLIN) != 0)
			stream_accept();
	}

	/* Every connection is stopped and its thread waited for. */
	for (at = 0; at < STREAM_PEERS; at++) {
		if (stream_peers[at] != NULL)
			stream_peer_stop(stream_peers[at]);
	}
	for (at = 0; at < STREAM_PEERS; at++) {
		peer = stream_peers[at];
		if (peer == NULL)
			continue;
		(void)pthread_join(peer->thread, NULL);
		stream_peer_free(peer);
		stream_peers[at] = NULL;
	}

	return NULL;
}

/* Reports how long the listener may sleep: to the earliest deadline or limit, -1 without one. */
static int
stream_wait_ms(
	int64_t now)
{
	struct stream_peer *peer;
	int64_t earliest;
	int64_t deadline;
	int at;

	/* The socket again once accept has rested. */
	earliest = 0;
	if (now < stream_accept_after)
		earliest = stream_accept_after;

	for (at = 0; at < STREAM_PEERS; at++) {
		peer = stream_peers[at];
		if (peer == NULL || peer->dead != 0)
			continue;
		(void)pthread_mutex_lock(&peer->lock);
		deadline = stream_deadline_locked(peer);
		if (peer->due != 0 &&
		    (deadline == 0 || peer->due < deadline))
			deadline = peer->due;
		(void)pthread_mutex_unlock(&peer->lock);
		if (deadline != 0 && (earliest == 0 || deadline < earliest))
			earliest = deadline;
	}
	if (earliest == 0)
		return -1;
	if (earliest <= now)
		return 0;

	/* The time left, never longer than the idle limit. */
	return (int)(earliest - now);
}

/* Reports when a connection is closed unless more comes; 0 while it works or waits for the service.  Its lock is held. */
static int64_t
stream_deadline_locked(
	const struct stream_peer *peer)
{
	if (peer->done != 0 || peer->busy != 0)
		return 0;
	if (peer->next.op != 0U || peer->dropped != 0U)
		return 0;
	if (peer->headed != 0U || peer->opened == 0)
		return peer->since + CL_STREAM_REQUEST_MS;

	/* Nothing asked since the last answer. */
	return peer->since + CL_STREAM_IDLE_MS;
}

/* Empties the wake pipe. */
static void
stream_wake_drain(void)
{
	char bytes[64];
	ssize_t got;

	do {
		got = read(stream_wake_fds[0], bytes, sizeof(bytes));
	} while (got > 0 || (got < 0 && errno == EINTR));
}

/* Takes the connections that wait: another user's is closed unread, one too many is told so. */
static void
stream_accept(void)
{
	struct stream_peer *peer;
	uid_t user;
	uid_t own;
	gid_t group;
	int status;
	int error;
	int fd;
	int at;

	/* The daemon's own user, the only one a peer may be. */
	own = geteuid();
	for (;;) {
		fd = accept(stream_listen_fd, NULL, NULL);
		if (fd < 0) {
			/* Out of descriptors or memory: the socket stays readable, so it is left alone a while. */
			error = errno;
			if (error != EAGAIN &&
			    error != EWOULDBLOCK &&
			    error != EINTR &&
			    error != ECONNABORTED)
				stream_accept_after = ol_clock_ms() + STREAM_ACCEPT_REST_MS;
			break;
		}

		/* Only the daemon's own user; nothing of another's is read. */
		status = getpeereid(fd, &user, &group);
		if (status != 0 || user != own) {
			(void)close(fd);
			continue;
		}
		error = stream_nonblocking(fd);
		if (error != 0) {
			(void)close(fd);
			continue;
		}

		/* A free place, else the answer that there is none. */
		for (at = 0; at < STREAM_PEERS; at++) {
			if (stream_peers[at] == NULL)
				break;
		}
		if (at == STREAM_PEERS) {
			stream_refuse(fd);
			(void)close(fd);
			continue;
		}
		peer = NULL;
		error = stream_peer_new(fd, &peer);
		if (error != 0) {
			(void)close(fd);
			continue;
		}
		stream_peers[at] = peer;
	}
}

/* Answers a connection there is no place for; a fresh socket takes the whole answer at once. */
static void
stream_refuse(
	int fd)
{
	struct cl_stream_answer answer;
	ssize_t written;

	memset(&answer, 0, sizeof(answer));
	answer.magic = CL_STREAM_MAGIC;
	answer.error = EMFILE;
	written = write(fd, &answer, sizeof(answer));
	(void)written;
}

/* Makes a connection: its cancel, lock and thread, so that the first request can already be cancelled. */
static int
stream_peer_new(
	int fd,
	struct stream_peer **peer)
{
	struct stream_peer *made;
	int error;

	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->fd = fd;
	made->since = ol_clock_ms();
	error = ol_cancel_new(&made->cancel);
	if (error != 0) {
		free(made);
		return error;
	}
	made->use.line.cancel = made->cancel;
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		ol_cancel_free(made->cancel);
		free(made);
		return error;
	}
	error = pthread_cond_init(&made->wake, NULL);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		ol_cancel_free(made->cancel);
		free(made);
		return error;
	}
	error = pthread_create(&made->thread, NULL, cl_stream_serve, made);
	if (error != 0) {
		(void)pthread_cond_destroy(&made->wake);
		(void)pthread_mutex_destroy(&made->lock);
		ol_cancel_free(made->cancel);
		free(made);
		return error;
	}
	*peer = made;

	/* Succeeded: its thread waits for the first request. */
	return 0;
}

/* Tells a connection to close: its call is cancelled and its socket shut; its thread ends on its own. */
static void
stream_peer_stop(
	struct stream_peer *peer)
{
	(void)pthread_mutex_lock(&peer->lock);

	peer->closing = 1;
	stream_cancel_locked(peer);
	(void)pthread_cond_signal(&peer->wake);

	(void)pthread_mutex_unlock(&peer->lock);

	/* Its reading may be waiting for a turn. */
	stream_turns_wake();
	(void)shutdown(peer->fd, SHUT_RDWR);
	peer->dead = 1;
}

/* Frees a connection whose thread has ended and was joined. */
static void
stream_peer_free(
	struct stream_peer *peer)
{
	(void)close(peer->fd);
	ol_cancel_free(peer->cancel);
	(void)pthread_cond_destroy(&peer->wake);
	(void)pthread_mutex_destroy(&peer->lock);
	if (peer->have_item != 0)
		cl_item_clear(&peer->item);
	free(peer->object);
	free(peer->opened_version);
	free(peer);
}

/* Joins and frees the connections whose threads have ended. */
static void
stream_reap(void)
{
	struct stream_peer *peer;
	int done;
	int at;

	for (at = 0; at < STREAM_PEERS; at++) {
		peer = stream_peers[at];
		if (peer == NULL)
			continue;
		(void)pthread_mutex_lock(&peer->lock);
		done = peer->done;
		(void)pthread_mutex_unlock(&peer->lock);
		if (done == 0)
			continue;
		(void)pthread_join(peer->thread, NULL);
		stream_peer_free(peer);
		stream_peers[at] = NULL;
	}
}

/* Reads a connection's requests and hands the whole ones over; 0 when it is to close. */
static int
stream_receive(
	struct stream_peer *peer)
{
	struct cl_stream_request request;
	ssize_t got;
	size_t want;
	int good;
	int taken;
	int count;

	for (count = 0; count < STREAM_BURST; count++) {
		/* The head of the request, then the path of an OPEN. */
		if (peer->headed < sizeof(peer->head)) {
			want = sizeof(peer->head) - peer->headed;
			got = recv(peer->fd, peer->head + peer->headed, want, 0);
		} else {
			memcpy(&request, peer->head, sizeof(request));
			want = request.length - peer->pathed;
			got = recv(peer->fd, peer->path + peer->pathed, want, 0);
		}
		if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
			return 1;
		if (got <= 0)
			return 0;
		(void)pthread_mutex_lock(&peer->lock);
		peer->since = ol_clock_ms();
		(void)pthread_mutex_unlock(&peer->lock);

		/* A whole head is checked at once, a whole path when it is here. */
		if (peer->headed < sizeof(peer->head)) {
			peer->headed += (size_t)got;
			if (peer->headed < sizeof(peer->head))
				continue;
			memcpy(&request, peer->head, sizeof(request));
			good = stream_head_good(peer, &request);
			if (good == 0)
				return 0;
			if (request.op == CL_STREAM_OPEN)
				continue;
		} else {
			peer->pathed += (size_t)got;
			if (peer->pathed < request.length)
				continue;
			good = stream_path_good(peer, request.length);
			if (good == 0)
				return 0;
		}

		/* Handed to the connection's thread, or kept until it takes one. */
		taken = stream_hand(peer, &request);
		if (taken == 0) {
			peer->held = 1;
			return 1;
		}
		peer->headed = 0U;
		peer->pathed = 0U;
	}

	/* The rest waits for the next turn. */
	return 1;
}

/* Reports whether a request's head makes sense: a known magic and operation, in its order. */
static int
stream_head_good(
	const struct stream_peer *peer,
	const struct cl_stream_request *request)
{
	if (request->magic != CL_STREAM_MAGIC)
		return 0;

	/* One OPEN with a path; READ and LOOK only after it; CANCEL any time. */
	switch (request->op) {
	case CL_STREAM_OPEN:
		if (peer->opened != 0 || request->length == 0U || request->length > CL_STREAM_PATH_MAX)
			return 0;
		return 1;
	case CL_STREAM_READ:
	case CL_STREAM_LOOK:
		if (peer->opened == 0)
			return 0;
		return 1;
	case CL_STREAM_CANCEL:
		return 1;
	default:
		break;
	}

	return 0;
}

/* Reports whether the path of an OPEN is absolute and without a NUL, and ends it. */
static int
stream_path_good(
	struct stream_peer *peer,
	size_t length)
{
	const char *nul;

	if (peer->path[0] != '/')
		return 0;
	nul = memchr(peer->path, '\0', length);
	if (nul != NULL)
		return 0;
	peer->path[length] = '\0';

	/* Good: a path. */
	return 1;
}

/*
 * Gives a whole request to the connection's thread; 0 when there is no room
 * for it until the thread takes one.  READ and LOOK are the readings here: a
 * new one or a CANCEL stops the reading before it.
 */
static int
stream_hand(
	struct stream_peer *peer,
	const struct cl_stream_request *request)
{
	int waiting;
	int taken;

	(void)pthread_mutex_lock(&peer->lock);

	taken = 1;
	waiting = 0;
	if (peer->next.op == CL_STREAM_READ || peer->next.op == CL_STREAM_LOOK)
		waiting = 1;
	if (request->op == CL_STREAM_OPEN) {
		peer->opened = 1;
		peer->next = *request;
	} else if (request->op == CL_STREAM_READ || request->op == CL_STREAM_LOOK) {
		/* A reading still waiting is dropped, if there is room to answer it; the OPEN is never. */
		if (peer->next.op == CL_STREAM_OPEN) {
			taken = 0;
		} else if (waiting != 0 && (peer->dropped != 0U || peer->next.serial == 0U)) {
			taken = 0;
		} else {
			if (waiting != 0)
				peer->dropped = peer->next.serial;
			peer->next = *request;
			if (peer->busy != 0 && peer->serial != 0U)
				stream_cancel_locked(peer);
		}
	} else if (request->serial != 0U) {
		/* CANCEL: of the reading under way, or of the one waiting. */
		if (peer->busy != 0 && peer->serial == request->serial) {
			stream_cancel_locked(peer);
		} else if (waiting != 0 && peer->next.serial == request->serial) {
			if (peer->dropped != 0U) {
				taken = 0;
			} else {
				peer->dropped = request->serial;
				peer->next.op = 0U;
			}
		}
	}
	if (taken != 0)
		(void)pthread_cond_signal(&peer->wake);

	(void)pthread_mutex_unlock(&peer->lock);

	/* A reading cancelled above may be waiting for its turn. */
	if (taken != 0)
		stream_turns_wake();

	/* Reports whether the request was taken. */
	return taken;
}

/* Cancels the connection's call, by its own wish; its lock is held. */
static void
stream_cancel_locked(
	struct stream_peer *peer)
{
	peer->asked = 1;
	ol_cancel_set(peer->cancel);
}

/* Gives up the request being done once its limit has passed; the connection's lock is held. */
static void
stream_limit_locked(
	struct stream_peer *peer,
	int64_t now)
{
	if (peer->due == 0 || now < peer->due)
		return;

	/* Cancelled by the limit, not by the program: it is answered ETIMEDOUT. */
	peer->due = 0;
	peer->late = 1;
	ol_cancel_set(peer->cancel);
}

/* Reports whether no number smaller than this one waits; stream_turn_lock is held. */
static int
stream_first_locked(
	uint64_t number)
{
	int at;

	for (at = 0; at < STREAM_PEERS; at++) {
		if (stream_waiting[at] != 0U && stream_waiting[at] < number)
			return 0;
	}

	/* The earliest of those that wait. */
	return 1;
}

/* Wakes the connections that wait for a turn, so that a cancelled one leaves; no connection's lock is held. */
static void
stream_turns_wake(void)
{
	(void)pthread_mutex_lock(&stream_turn_lock);

	(void)pthread_cond_broadcast(&stream_turn);

	(void)pthread_mutex_unlock(&stream_turn_lock);
}
