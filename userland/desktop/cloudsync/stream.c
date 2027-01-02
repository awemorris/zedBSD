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
 * One thread listens and reads the requests of every connection; each
 * connection has a thread of its own that asks the service and writes the
 * answers.  The listener never waits for the service: it stops a call by
 * setting the connection's cancel.  A connection holds the account only during
 * one call (cl_run_stream_begin), so that an account can end while a program
 * reads.
 *
 * Only processes of the daemon's effective user may ask: the socket is 0600 in
 * a 0700 directory, and the peer's user is checked before a byte is read.
 * Only a file the tree of a mounted account shows can be asked for, by its
 * absolute path under the mount, so nothing is read here that the same process
 * could not read through the mount.
 */

#include "userland/desktop/cloudsync/stream.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/control.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/run.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/stream-wire.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/tls.h"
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
#ifndef CL_STREAM_CHECK_MS
#define CL_STREAM_CHECK_MS	60000		/* how long a look at the item counts */
#endif
#ifndef CL_STREAM_REQUEST_MS
#define CL_STREAM_REQUEST_MS	10000		/* for the OPEN, and between the bytes of a request */
#endif
#ifndef CL_STREAM_IDLE_MS
#define CL_STREAM_IDLE_MS	300000		/* after an answer with nothing asked */
#endif
#ifndef CL_STREAM_WRITE_MS
#define CL_STREAM_WRITE_MS	30000		/* an answer of which not a byte goes out */
#endif

#define STREAM_PEERS		8		/* connections at once */
#define STREAM_BURST		64		/* requests taken from one connection before the others have a turn */
#define STREAM_WRITE_STEP_MS	1000		/* a blocked write looks for the end this often */

/* What a connection's thread has taken up. */
enum stream_work {
	STREAM_END,		/* the connection closes */
	STREAM_DROPPED,		/* a reading to be answered ECANCELED without being done */
	STREAM_REQUEST
};

/*
 * One connection.  The listener makes it, and frees it once its thread has
 * ended.
 */
struct stream_peer {
	int fd;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t wake;

	/* The listener's own. */
	unsigned char head[sizeof(struct cl_stream_request)];
	size_t headed;			/* bytes of head here */
	size_t pathed;			/* bytes of path here */
	int held;			/* a whole request waits until the thread takes one */
	int dead;			/* told to close: no more is read */

	/* Guarded by lock. */
	struct cl_stream_request next;	/* the request waiting; op 0: none */
	uint32_t dropped;		/* a reading to be answered ECANCELED without being done; 0: none */
	uint32_t serial;		/* of the reading under way; 0: none */
	int busy;			/* a request is being done or answered */
	int asked;			/* the cancel was set by this peer's wish since the request was taken */
	int opened;			/* an OPEN came: another is refused */
	int64_t since;			/* when the last bytes or answer were */
	int closing;
	int done;			/* the thread has ended: the listener joins it */

	/* Written before the thread is made. */
	struct ol_cancel *cancel;	/* the same as use.line.cancel, for the listener */

	/* The listener's until the OPEN is handed over, then the peer's thread's. */
	char path[CL_STREAM_PATH_MAX + 1U];

	/* The peer's thread's own. */
	struct cl_run_stream use;
	char account[33];
	char *object;
	char *opened_version;		/* the tree's at the OPEN */
	struct cl_item item;		/* the service's: size and version are this connection's */
	int have_item;
	int64_t looked;
	int stale;			/* ESTALE for every later reading */
};

/* What an OPEN finds in the tree of the account its path is under. */
struct stream_look {
	struct stream_peer *peer;
	int found;		/* the path is under a mount */
	int error;
	int local;		/* read through the file system */
	uint64_t size;		/* the tree's */
};

/* The bytes a READ receives from the service. */
struct stream_sink {
	unsigned char *bytes;
	uint64_t offset;	/* of the first byte */
	uint64_t length;	/* wanted */
	uint64_t received;
	int broken;		/* bytes came out of order or too many */
};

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

static int stream_start(void);
static int stream_socket_open(void);
static int stream_nonblocking(int fd);
static void *stream_run(void *argument);
static int stream_wait_ms(int64_t now);
static int64_t stream_deadline_locked(const struct stream_peer *peer);
static void stream_wake_listener(void);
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
static void *stream_serve(void *argument);
static enum stream_work stream_take(struct stream_peer *peer, struct cl_stream_request *request);
static int stream_open(struct stream_peer *peer);
static int stream_home_path(char *path);
static int stream_look_each(void *context, struct cl_run_view *view);
static int stream_look_file(struct cl_run_view *view, struct stream_look *look, const struct cl_seen *seen, const char *object);
static int stream_open_ask(struct stream_peer *peer, struct stream_look *look);
static uint64_t stream_version_mark(const char *version);
static int stream_read(struct stream_peer *peer, const struct cl_stream_request *request);
static int stream_read_tree(struct stream_peer *peer);
static int stream_read_check(struct stream_peer *peer);
static int stream_read_bytes(struct stream_peer *peer, uint64_t offset, uint64_t length, unsigned char *bytes);
static int stream_sink_bytes(void *context, uint64_t offset, const void *bytes, size_t length);
static int stream_ask_item(struct stream_peer *peer, struct cl_item *item);
static int stream_outcome(const struct ol_outcome *outcome);
static int stream_call_error(struct stream_peer *peer, int error);
static int stream_closing(struct stream_peer *peer);
static int stream_answer(struct stream_peer *peer, struct cl_stream_answer *answer, const unsigned char *bytes);
static int stream_write(struct stream_peer *peer, const void *bytes, size_t length);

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
	stream_wake_listener();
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

		/* The wake pipe, the socket, and every connection that is still read. */
		polled[0].fd = stream_wake_fds[0];
		polled[0].events = POLLIN;
		polled[1].fd = stream_listen_fd;
		polled[1].events = POLLIN;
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
		now = ol_clock_ms();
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

/* Reports how long the listener may sleep: to the earliest deadline of a connection, -1 without one. */
static int
stream_wait_ms(
	int64_t now)
{
	struct stream_peer *peer;
	int64_t earliest;
	int64_t deadline;
	int at;

	earliest = 0;
	for (at = 0; at < STREAM_PEERS; at++) {
		peer = stream_peers[at];
		if (peer == NULL || peer->dead != 0)
			continue;
		(void)pthread_mutex_lock(&peer->lock);
		deadline = stream_deadline_locked(peer);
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

/* Wakes the listener from its poll. */
static void
stream_wake_listener(void)
{
	ssize_t written;

	/* A full pipe already wakes it. */
	do {
		written = write(stream_wake_fds[1], "", 1U);
	} while (written < 0 && errno == EINTR);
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
	gid_t group;
	int status;
	int error;
	int fd;
	int at;

	for (;;) {
		fd = accept(stream_listen_fd, NULL, NULL);
		if (fd < 0)
			break;

		/* Only the daemon's own user; nothing of another's is read. */
		status = getpeereid(fd, &user, &group);
		if (status != 0 || user != geteuid()) {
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
	error = pthread_create(&made->thread, NULL, stream_serve, made);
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

	/* One OPEN with a path; READ only after it; CANCEL any time. */
	switch (request->op) {
	case CL_STREAM_OPEN:
		if (peer->opened != 0 || request->length == 0U || request->length > CL_STREAM_PATH_MAX)
			return 0;
		return 1;
	case CL_STREAM_READ:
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
 * for it until the thread takes one.  A new READ or a CANCEL stops the reading
 * before it.
 */
static int
stream_hand(
	struct stream_peer *peer,
	const struct cl_stream_request *request)
{
	int taken;

	(void)pthread_mutex_lock(&peer->lock);

	taken = 1;
	if (request->op == CL_STREAM_OPEN) {
		peer->opened = 1;
		peer->next = *request;
	} else if (request->op == CL_STREAM_READ) {
		/* A reading still waiting is dropped, if there is room to answer it; the OPEN is never. */
		if (peer->next.op == CL_STREAM_OPEN) {
			taken = 0;
		} else if (peer->next.op == CL_STREAM_READ && (peer->dropped != 0U || peer->next.serial == 0U)) {
			taken = 0;
		} else {
			if (peer->next.op == CL_STREAM_READ)
				peer->dropped = peer->next.serial;
			peer->next = *request;
			if (peer->busy != 0 && peer->serial != 0U)
				stream_cancel_locked(peer);
		}
	} else if (request->serial != 0U) {
		/* CANCEL: of the reading under way, or of the one waiting. */
		if (peer->busy != 0 && peer->serial == request->serial) {
			stream_cancel_locked(peer);
		} else if (peer->next.op == CL_STREAM_READ && peer->next.serial == request->serial) {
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

/* The thread of one connection: does one request after another until the connection closes. */
static void *
stream_serve(
	void *argument)
{
	struct stream_peer *peer;
	struct cl_stream_request request;
	struct cl_stream_answer answer;
	enum stream_work work;
	int goes_on;

	peer = argument;
	for (;;) {
		work = stream_take(peer, &request);
		if (work == STREAM_END)
			break;

		/* The request, and its answer. */
		if (work == STREAM_DROPPED) {
			memset(&answer, 0, sizeof(answer));
			answer.error = ECANCELED;
			answer.serial = request.serial;
			goes_on = stream_answer(peer, &answer, NULL);
		} else if (request.op == CL_STREAM_OPEN) {
			goes_on = stream_open(peer);
		} else {
			goes_on = stream_read(peer, &request);
		}

		/* The idle time counts from the answer. */
		(void)pthread_mutex_lock(&peer->lock);
		peer->busy = 0;
		peer->serial = 0U;
		peer->since = ol_clock_ms();
		(void)pthread_mutex_unlock(&peer->lock);
		stream_wake_listener();
		if (goes_on == 0)
			break;
	}

	/* The listener joins and frees. */
	cl_run_stream_close(&peer->use);
	(void)pthread_mutex_lock(&peer->lock);
	peer->done = 1;
	(void)pthread_mutex_unlock(&peer->lock);
	stream_wake_listener();

	return NULL;
}

/* Waits for the next thing to do: a dropped reading is answered before the request waiting. */
static enum stream_work
stream_take(
	struct stream_peer *peer,
	struct cl_stream_request *request)
{
	enum stream_work work;

	(void)pthread_mutex_lock(&peer->lock);

	while (peer->closing == 0 && peer->dropped == 0U && peer->next.op == 0U)
		(void)pthread_cond_wait(&peer->wake, &peer->lock);
	memset(request, 0, sizeof(*request));
	if (peer->closing != 0) {
		work = STREAM_END;
	} else if (peer->dropped != 0U) {
		work = STREAM_DROPPED;
		request->serial = peer->dropped;
		peer->dropped = 0U;
		peer->busy = 1;
	} else {
		/* A cancel of before is gone; one from now on is this request's. */
		work = STREAM_REQUEST;
		*request = peer->next;
		peer->next.op = 0U;
		ol_cancel_reset(peer->cancel);
		peer->asked = 0;
		peer->busy = 1;
		if (request->op == CL_STREAM_READ)
			peer->serial = request->serial;
	}

	(void)pthread_mutex_unlock(&peer->lock);
	stream_wake_listener();

	return work;
}

/*
 * Answers an OPEN: LOCAL when the file is read through the file system, REMOTE
 * with the service's size and version, or the reason it cannot be read.  1
 * when readings follow.
 */
static int
stream_open(
	struct stream_peer *peer)
{
	struct cl_stream_answer answer;
	struct stream_look look;
	int closing;
	int error;
	int goes_on;

	/* What the path names in a mounted account. */
	memset(&look, 0, sizeof(look));
	look.peer = peer;
	error = stream_home_path(peer->path);
	if (error == 0) {
		(void)cl_run_each(stream_look_each, &look);
		error = look.error;
		if (look.found == 0)
			error = ENOENT;
	}

	/* The service's version, for a file not on this computer. */
	if (error == 0 && look.local == 0)
		error = stream_open_ask(peer, &look);
	closing = stream_closing(peer);
	if (closing != 0)
		return 0;

	/* The answer; only REMOTE keeps the connection. */
	memset(&answer, 0, sizeof(answer));
	answer.error = error;
	if (error == 0 && look.local != 0) {
		answer.how = CL_STREAM_LOCAL;
	} else if (error == 0) {
		answer.how = CL_STREAM_REMOTE;
		answer.size = peer->item.size;
		answer.modified = peer->item.modified;
		answer.version = stream_version_mark(peer->item.version);
	}
	goes_on = stream_answer(peer, &answer, NULL);
	if (error != 0 || look.local != 0)
		return 0;

	return goes_on;
}

/* Writes a program's path with $HOME as the mounts are named, when it begins with the home without links. */
static int
stream_home_path(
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

/* Looks the path up in one account, when it is under its mount. */
static int
stream_look_each(
	void *context,
	struct cl_run_view *view)
{
	struct stream_look *look;
	struct cl_seen seen;
	char object[CL_ID_MAX + 1U];
	int error;

	look = context;
	cl_account_lock(view->account);

	error = cl_control_resolve(view, look->peer->path, &seen, object, sizeof(object));
	if (error == EINVAL) {
		cl_account_unlock(view->account);

		return 0;
	}
	look->found = 1;
	if (error == 0)
		error = stream_look_file(view, look, &seen, object);
	else if (error == ENAMETOOLONG)
		error = ENOENT;

	cl_account_unlock(view->account);
	look->error = error;

	/* Found: no other account is asked. */
	return 1;
}

/*
 * Decides for a file of the tree whether it is read through the file system or
 * from the service, and keeps what the service is asked about; the account is
 * locked.
 */
static int
stream_look_file(
	struct cl_run_view *view,
	struct stream_look *look,
	const struct cl_seen *seen,
	const char *object)
{
	struct cl_write write;
	struct stream_peer *peer;
	int differs;
	int present;
	int error;

	if (seen->kind == CL_FOLDER)
		return EISDIR;

	/*
	 * Read here: what has no bytes to fetch, what is not at the service yet
	 * or is being written (the user's bytes must be the ones read), and what
	 * has no version to check against.
	 */
	differs = strncmp(object, "new-", 4U);
	if (seen->kind != CL_FILE ||
	    seen->size == 0U ||
	    seen->waiting != 0U ||
	    differs == 0 ||
	    seen->version == NULL ||
	    seen->version[0] == '\0') {
		look->local = 1;
		return 0;
	}
	error = cl_store_write_of(view->store, object, &write);
	if (error == 0) {
		cl_write_clear(&write);
		look->local = 1;
		return 0;
	}
	if (error != ENOENT)
		return error;

	/* The whole of this version is here already, and read without the network. */
	present = cl_control_present(view, object, seen->version, seen->size);
	if (present != 0) {
		look->local = 1;
		return 0;
	}

	/* The service is asked once the account's lock is given back. */
	peer = look->peer;
	peer->object = strdup(object);
	if (peer->object == NULL)
		return ENOMEM;
	peer->opened_version = strdup(seen->version);
	if (peer->opened_version == NULL)
		return ENOMEM;
	(void)snprintf(peer->account, sizeof(peer->account), "%s", view->id);
	look->size = seen->size;

	/* Succeeded: to be asked of the service. */
	return 0;
}

/*
 * Asks the service for the item of an OPEN; its size and version are the
 * connection's from now on, and a round is woken when the tree has another.
 */
static int
stream_open_ask(
	struct stream_peer *peer,
	struct stream_look *look)
{
	struct cl_item fresh;
	int same;
	int error;

	error = cl_run_stream_begin(&peer->use, peer->account);
	if (error != 0)
		return error;

	/* What the service has now. */
	memset(&fresh, 0, sizeof(fresh));
	error = stream_ask_item(peer, &fresh);
	if (error == 0 && fresh.kind != CL_FILE) {
		error = ESTALE;
	} else if (error == 0 && fresh.unsafe != 0) {
		error = EACCES;
	} else if (error == 0 && (fresh.version == NULL || fresh.version[0] == '\0')) {
		/* Nothing to tell one version from another by. */
		look->local = 1;
	} else if (error == 0) {
		peer->item = fresh;
		peer->have_item = 1;
		peer->looked = ol_clock_ms();
		memset(&fresh, 0, sizeof(fresh));
		same = cl_item_same(&peer->item, peer->opened_version);
		if (same == 0 || peer->item.size != look->size)
			cl_run_stream_changed(&peer->use);
	}
	if (error == ESTALE)
		cl_run_stream_changed(&peer->use);
	cl_item_clear(&fresh);
	cl_run_stream_end(&peer->use);

	error = stream_call_error(peer, error);
	return error;
}

/* Reports the 64-bit FNV-1a of a version's text, which is compared but never handed out. */
static uint64_t
stream_version_mark(
	const char *version)
{
	const unsigned char *at;
	uint64_t mark;

	mark = 14695981039346656037ULL;
	for (at = (const unsigned char *)version; *at != '\0'; at++)
		mark = (mark ^ *at) * 1099511628211ULL;

	return mark;
}

/* Answers a READ; the account is held only while the bytes are fetched, not while they are written. */
static int
stream_read(
	struct stream_peer *peer,
	const struct cl_stream_request *request)
{
	struct cl_stream_answer answer;
	unsigned char *bytes;
	uint64_t size;
	int closing;
	int error;
	int goes_on;

	/* A range inside the file, not longer than one answer may be. */
	bytes = NULL;
	size = peer->item.size;
	error = 0;
	if (request->serial == 0U ||
	    request->length == 0U ||
	    request->length > CL_STREAM_READ_MAX ||
	    request->offset > size ||
	    request->length > size - request->offset)
		error = EINVAL;
	else if (peer->stale != 0)
		error = ESTALE;

	/* The bytes, if the file is still the one opened. */
	if (error == 0) {
		bytes = malloc(request->length);
		if (bytes == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		error = cl_run_stream_begin(&peer->use, peer->account);
		if (error == 0) {
			error = stream_read_tree(peer);
			if (error == 0)
				error = stream_read_check(peer);
			if (error == 0)
				error = stream_read_bytes(peer, request->offset, request->length, bytes);
			cl_run_stream_end(&peer->use);
			error = stream_call_error(peer, error);
		}
		if (error == ESTALE)
			peer->stale = 1;
	}
	closing = stream_closing(peer);
	if (closing != 0) {
		free(bytes);
		return 0;
	}

	/* The answer and, when there is no error, the bytes. */
	memset(&answer, 0, sizeof(answer));
	answer.error = error;
	answer.serial = request->serial;
	if (error == 0)
		answer.length = request->length;
	goes_on = stream_answer(peer, &answer, bytes);
	free(bytes);

	return goes_on;
}

/* Refuses a file the tree shows another version of, or none; no network. */
static int
stream_read_tree(
	struct stream_peer *peer)
{
	struct cl_account *account;
	struct cl_seen seen;
	const char *version;
	int differs;
	int same;
	int error;

	account = peer->use.view.account;
	cl_account_lock(account);

	error = cl_tree_get(account->tree, peer->object, &seen);
	if (error == ENOENT) {
		error = ESTALE;
	} else if (error == 0 && seen.waiting != 0U) {
		error = ESTALE;
	} else if (error == 0) {
		/* The tree's version of the OPEN, or the service's once a round took it. */
		version = seen.version != NULL ? seen.version : "";
		differs = strcmp(version, peer->opened_version);
		same = cl_item_same(&peer->item, version);
		if (differs != 0 && same == 0)
			error = ESTALE;
	}

	cl_account_unlock(account);
	if (error != 0)
		return error;

	/* Succeeded: still the file opened. */
	return 0;
}

/* Asks the service again once the last look is old, and refuses another version. */
static int
stream_read_check(
	struct stream_peer *peer)
{
	struct cl_item fresh;
	int64_t now;
	int same;
	int error;

	now = ol_clock_ms();
	if (now - peer->looked < CL_STREAM_CHECK_MS)
		return 0;
	memset(&fresh, 0, sizeof(fresh));
	error = stream_ask_item(peer, &fresh);
	if (error == 0 && fresh.kind != CL_FILE) {
		error = ESTALE;
	} else if (error == 0 && fresh.unsafe != 0) {
		error = EACCES;
	} else if (error == 0) {
		same = cl_item_same(&fresh, peer->item.version);
		if (same == 0 || fresh.size != peer->item.size)
			error = ESTALE;
		else
			peer->looked = now;
	}
	cl_item_clear(&fresh);
	if (error == ESTALE)
		cl_run_stream_changed(&peer->use);
	if (error != 0)
		return error;

	/* Succeeded: the service still has this version. */
	return 0;
}

/* Fetches a range of the connection's version into memory. */
static int
stream_read_bytes(
	struct stream_peer *peer,
	uint64_t offset,
	uint64_t length,
	unsigned char *bytes)
{
	struct cl_account *account;
	struct ol_outcome outcome;
	struct stream_sink sink;
	int error;

	account = peer->use.view.account;
	memset(&sink, 0, sizeof(sink));
	sink.bytes = bytes;
	sink.offset = offset;
	sink.length = length;
	memset(&outcome, 0, sizeof(outcome));
	account->remote->read(account->remote_ctx, &peer->use.line, peer->object, &peer->item, offset, length,
			      stream_sink_bytes, &sink, &outcome);
	error = stream_outcome(&outcome);
	ol_outcome_clear(&outcome);
	if (error != 0)
		return error;

	/* Fewer or other bytes than asked are not this version. */
	if (sink.broken != 0 || sink.received != length)
		return EIO;

	/* Succeeded: the bytes are in memory. */
	return 0;
}

/* Takes the bytes of a transfer in order. */
static int
stream_sink_bytes(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	struct stream_sink *sink;

	sink = context;
	if (offset != sink->offset + sink->received || (uint64_t)length > sink->length - sink->received) {
		sink->broken = 1;
		return 1;
	}
	memcpy(sink->bytes + sink->received, bytes, length);
	sink->received += (uint64_t)length;

	/* Taken: go on. */
	return 0;
}

/* Asks the service for the connection's object; ESTALE when it has it no more.  Between begin and end. */
static int
stream_ask_item(
	struct stream_peer *peer,
	struct cl_item *item)
{
	struct cl_account *account;
	struct ol_outcome outcome;
	int error;

	account = peer->use.view.account;
	memset(&outcome, 0, sizeof(outcome));
	account->remote->item(account->remote_ctx, &peer->use.line, peer->object, item, &outcome);
	error = stream_outcome(&outcome);
	if (outcome.kind == OL_MISSING)
		error = ESTALE;
	ol_outcome_clear(&outcome);
	if (error != 0)
		return error;

	/* Succeeded: the item as the service has it. */
	return 0;
}

/* Reports the errno value of a call of the service. */
static int
stream_outcome(
	const struct ol_outcome *outcome)
{
	switch (outcome->kind) {
	case OL_DONE:
		return 0;
	case OL_OFFLINE:
		return ENETUNREACH;
	case OL_SIGN_IN:
	case OL_DENIED:
		return EACCES;
	case OL_WAIT:
	case OL_SERVER:
		return EBUSY;
	case OL_CANCELLED:
		return ECANCELED;
	default:
		break;
	}

	/* Anything else. */
	return EIO;
}

/*
 * Reports what a call of one account is answered with, after its end: a call
 * cancelled that the connection did not ask to cancel was cancelled by the
 * account's end (its session stops before its threads), not by the program.
 */
static int
stream_call_error(
	struct stream_peer *peer,
	int error)
{
	int asked;

	(void)pthread_mutex_lock(&peer->lock);
	asked = peer->asked;
	(void)pthread_mutex_unlock(&peer->lock);
	if (peer->use.ended != 0)
		return ENETDOWN;
	if (error == ECANCELED && asked == 0)
		return ENETDOWN;

	return error;
}

/* Reports whether the connection is closing, so that nothing is answered. */
static int
stream_closing(
	struct stream_peer *peer)
{
	int closing;

	(void)pthread_mutex_lock(&peer->lock);
	closing = peer->closing;
	(void)pthread_mutex_unlock(&peer->lock);

	return closing;
}

/* Writes an answer and the bytes it says follow; 0 when the connection is of no more use. */
static int
stream_answer(
	struct stream_peer *peer,
	struct cl_stream_answer *answer,
	const unsigned char *bytes)
{
	int error;

	answer->magic = CL_STREAM_MAGIC;
	error = stream_write(peer, answer, sizeof(*answer));
	if (error == 0 && answer->length != 0U)
		error = stream_write(peer, bytes, answer->length);
	if (error != 0)
		return 0;

	/* Written: the connection goes on. */
	return 1;
}

/* Writes all of some bytes, giving up when the connection closes or takes nothing for too long. */
static int
stream_write(
	struct stream_peer *peer,
	const void *bytes,
	size_t length)
{
	struct pollfd polled;
	const unsigned char *at;
	int64_t progress;
	size_t sent;
	ssize_t written;
	int closing;

	at = bytes;
	sent = 0U;
	progress = ol_clock_ms();
	while (sent < length) {
		closing = stream_closing(peer);
		if (closing != 0)
			return ECANCELED;
		written = write(peer->fd, at + sent, length - sent);
		if (written > 0) {
			sent += (size_t)written;
			progress = ol_clock_ms();
			continue;
		}
		if (written < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
			return errno;
		if (ol_clock_ms() - progress >= CL_STREAM_WRITE_MS)
			return ETIMEDOUT;
		polled.fd = peer->fd;
		polled.events = POLLOUT;
		polled.revents = 0;
		(void)poll(&polled, 1U, STREAM_WRITE_STEP_MS);
	}

	/* Succeeded: all is written. */
	return 0;
}
