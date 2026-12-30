/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connection and the network thread of Remote Files (link.h).
 *
 * rf_link_dial looks a host up and connects on the calling thread.  A name is
 * looked up by a helper thread, at most four at once, and given fifteen
 * seconds: a resolver that does not answer is left to its thread, which frees
 * what it found when it ends.  The addresses are tried in their order, the
 * next one started 300 ms after the one before or as soon as one failed, and
 * the first to connect is kept.
 *
 * The network thread holds the link's lock except while it waits in poll and
 * reads the socket.  It gives the received bytes to the engine, takes its
 * events, sends its output (the socket does not block), gives it the time and
 * waits.  A pipe wakes it when a caller queued something.  Once the
 * connection ends the reason is kept, every waiter is woken and the thread
 * ends.
 */

#include "userland/desktop/remotefiles/link.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* The addresses of one host that are tried. */
#define LINK_ADDRESSES		8U

/* How long one address has before the next one is started beside it. */
#define LINK_STAGGER_MS		300

/* How long one address has when the caller gave no time. */
#define LINK_EACH_MS		10000

/* The longest a waiter or a connecting thread sleeps before it looks at its call again. */
#define LINK_STEP_MS		200

/* The longest the network thread sleeps when the engine has nothing to time. */
#define LINK_IDLE_MS		60000

/* The bytes read from the socket at once. */
#define LINK_BUFFER		(64U * 1024U)

/* The names being looked up at once, and how long one is waited for. */
#define LINK_LOOKUPS_MAX	4U
#define LINK_LOOKUP_MS		15000

/* The longest host name, with its NUL. */
#define LINK_HOST_MAX		256U

/*
 * A look up of a host's name, shared by the thread that asks and the helper
 * thread that looks: the name and the service, what was found and the
 * resolver's answer, whether it is done, and how many of the two threads
 * still hold it (the last one frees it and the addresses nobody took).
 * lookup_lock guards done, the result and holders.
 */
struct link_lookup {
	char host[LINK_HOST_MAX];
	char service[16];
	struct addrinfo *found;
	int status;
	int done;
	int holders;
	pthread_cond_t ready;
};

/*
 * The connections under way to a host's addresses, one slot per address.  A
 * slot's descriptor is -1 when no connection is under way there, and its
 * error says how it failed.
 */
struct link_attempts {
	const struct addrinfo *address[LINK_ADDRESSES];
	int descriptor[LINK_ADDRESSES];
	int64_t started_ms[LINK_ADDRESSES];
	int error[LINK_ADDRESSES];
	unsigned count;
	unsigned started;
};

/*
 * One connection and its thread.  lock guards everything but buffer, held and
 * offset, which only the thread touches.  error is 0 while the connection
 * works and is set once; polling says the thread may be asleep in poll and
 * woken that the pipe already has a byte for it.
 */
struct rf_link {
	pthread_mutex_t lock;
	pthread_t thread;
	int descriptor;
	int wake[2];
	struct rf_engine functions;
	void *engine;
	int error;
	int stopping;
	int polling;
	int woken;
	struct rf_wait *waits;
	size_t held;
	size_t offset;
	uint8_t buffer[LINK_BUFFER];
};

/*
 * The lock of the look ups and the number of helper threads running.  A
 * helper whose asker gave up still counts until it ends.
 */
static pthread_mutex_t lookup_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned lookups_running;

static void *link_thread(void *argument);
static int link_feed(struct rf_link *link);
static int link_send_output(struct rf_link *link);
static void link_read_end(struct rf_link *link, int error);
static void link_end(struct rf_link *link, int error);
static void link_wake_drain(struct rf_link *link);
static int link_pipe(int wake[2]);
static int link_nonblocking(int descriptor);
static int link_condition_begin(pthread_cond_t *condition);
static int64_t link_now_ms(void);
static void link_time(int64_t when_ms, struct timespec *when);
static int link_resolve(const char *host, unsigned port, struct rf_call *call, struct addrinfo **found);
static int link_lookup_place(struct rf_call *call, int64_t until_ms);
static void link_lookup_place_free(void);
static int link_lookup_wait(struct link_lookup *lookup, struct rf_call *call, int64_t until_ms, struct addrinfo **found);
static void *link_lookup_thread(void *argument);
static void link_lookup_release(struct link_lookup *lookup);
static int link_connect(const struct addrinfo *found, int64_t each_ms, struct rf_call *call, int *descriptor);
static int link_attempt_start(const struct addrinfo *address, int *descriptor, int *connected);
static int link_attempts_wait(struct link_attempts *attempts, int64_t each_ms, int64_t next_ms, int *winner);
static void link_attempts_close(struct link_attempts *attempts);
static void link_detail(struct rf_call *call, const char *what, const char *why);

/*
 * Connects to a host.
 */
int
rf_link_dial(
	const char *host,
	unsigned port,
	int64_t each_ms,
	struct rf_call *call,
	int *descriptor)
{
	struct addrinfo *found;
	size_t length;
	int error;

	/* Nothing is connected yet. */
	*descriptor = -1;

	/* A name that cannot be a host's is refused before the resolver sees it. */
	length = strlen(host);
	if (length == 0 || length >= LINK_HOST_MAX || port == 0 || port > 65535U) {
		link_detail(call, "host", "not a host and a port");
		return EINVAL;
	}

	/* Takes the addresses of the host. */
	error = link_resolve(host, port, call, &found);
	if (error != 0)
		return error;

	/* Connects to the first of them that answers. */
	if (each_ms <= 0)
		each_ms = LINK_EACH_MS;
	error = link_connect(found, each_ms, call, descriptor);
	freeaddrinfo(found);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns a connected socket. */
	return 0;
}

/*
 * Starts the network thread of a connected socket.
 *
 * The descriptor is closed here when the thread cannot be made.
 */
int
rf_link_open(
	int descriptor,
	const struct rf_engine *functions,
	void *engine,
	struct rf_link **link)
{
	struct rf_link *made;
	int error;

	/* Nothing is made yet. */
	*link = NULL;

	/* Allocates the link, which holds the read buffer. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* Fills it; the functions are copied so that the caller's table may go. */
	made->descriptor = descriptor;
	made->wake[0] = -1;
	made->wake[1] = -1;
	made->functions = *functions;
	made->engine = engine;

	/* The thread never waits in send or recv. */
	error = link_nonblocking(descriptor);
	if (error != 0)
		goto failed;

	/* Makes the pipe that wakes the thread out of poll. */
	error = link_pipe(made->wake);
	if (error != 0)
		goto failed;

	/* Makes the lock of everything the thread and the callers share. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0)
		goto failed;

	/* Starts the thread. */
	error = pthread_create(&made->thread, NULL, link_thread, made);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		goto failed;
	}

	/* Succeeded: the caller owns a running link. */
	*link = made;
	return 0;

failed:
	/* Lets go of the socket, the pipe and the link. */
	(void)close(descriptor);
	if (made->wake[0] >= 0)
		(void)close(made->wake[0]);
	if (made->wake[1] >= 0)
		(void)close(made->wake[1]);
	free(made);

	/* Reports why no thread was made. */
	return error;
}

/*
 * Ends the connection so that everybody who waits returns.
 */
void
rf_link_stop(
	struct rf_link *link)
{
	/* Marks the link stopped once and wakes the thread to send what is left. */
	(void)pthread_mutex_lock(&link->lock);

	if (link->stopping == 0) {
		link->stopping = 1;
		link_end(link, ENOTCONN);
		rf_link_send(link);
	}

	(void)pthread_mutex_unlock(&link->lock);
}

/*
 * Stops the thread, waits for it and frees the link.
 */
void
rf_link_close(
	struct rf_link *link)
{
	/* A link that was never made has nothing to close. */
	if (link == NULL)
		return;

	/* Ends the connection and waits for the thread to leave. */
	rf_link_stop(link);
	(void)pthread_join(link->thread, NULL);

	/* Closes the socket and the pipe and frees the link. */
	(void)close(link->descriptor);
	(void)close(link->wake[0]);
	(void)close(link->wake[1]);
	(void)pthread_mutex_destroy(&link->lock);
	free(link);
}

/*
 * Tells why the connection ended.
 */
int
rf_link_state(
	struct rf_link *link)
{
	int error;

	/* Reads the reason, which the thread writes. */
	(void)pthread_mutex_lock(&link->lock);

	error = link->error;

	(void)pthread_mutex_unlock(&link->lock);

	/* Succeeded: 0 while the connection works. */
	return error;
}

/*
 * Takes the lock of a link.
 */
void
rf_link_lock(
	struct rf_link *link)
{
	/* The engine and the waits are the caller's until it unlocks. */
	(void)pthread_mutex_lock(&link->lock);
}

/*
 * Lets the lock of a link go.
 */
void
rf_link_unlock(
	struct rf_link *link)
{
	/* The thread may use the engine again. */
	(void)pthread_mutex_unlock(&link->lock);
}

/*
 * Makes a thing to wait for, not done.
 */
int
rf_wait_begin(
	struct rf_wait *wait)
{
	int error;

	/* Clears the wait. */
	memset(wait, 0, sizeof(*wait));

	/* Makes its condition, which waits by the monotonic clock. */
	error = link_condition_begin(&wait->ready);
	if (error != 0)
		return error;

	/* Succeeded: the wait may be finished and waited on. */
	return 0;
}

/*
 * Lets go of a wait nobody waits on.
 */
void
rf_wait_end(
	struct rf_wait *wait)
{
	/* The condition has no waiter left. */
	(void)pthread_cond_destroy(&wait->ready);
}

/*
 * Says that what is waited for happened.
 */
void
rf_wait_finish(
	struct rf_wait *wait,
	int error)
{
	/* Records the answer and wakes whoever waits for it. */
	wait->error = error;
	wait->done = 1;
	(void)pthread_cond_broadcast(&wait->ready);
}

/*
 * Waits until a wait is done, the connection ends or the call ends.
 */
int
rf_link_wait(
	struct rf_link *link,
	struct rf_wait *wait,
	struct rf_call *call)
{
	struct timespec until;
	int64_t until_ms;
	int ended;
	int result;

	/* An answer that already came needs no wait, and a dead link gives none. */
	if (wait->done != 0)
		return wait->error;
	if (link->error != 0)
		return ENOTCONN;

	/* Puts the wait where the end of the connection finds it. */
	wait->previous = NULL;
	wait->next = link->waits;
	if (link->waits != NULL)
		link->waits->previous = wait;
	link->waits = wait;

	/* Sends the request the caller queued. */
	rf_link_send(link);

	/* Sleeps in short steps so that a given up call is noticed. */
	for (;;) {
		/* The answer came. */
		if (wait->done != 0) {
			result = wait->error;
			break;
		}

		/* The connection ended without an answer. */
		if (link->error != 0) {
			result = ENOTCONN;
			break;
		}

		/* The caller's time is up or it no longer waits. */
		ended = rf_call_ended(call);
		if (ended != 0) {
			result = ended;
			break;
		}

		/* The next look at the call, at the latest at its deadline. */
		until_ms = link_now_ms() + LINK_STEP_MS;
		if (call->deadline_ms < until_ms)
			until_ms = call->deadline_ms;
		link_time(until_ms, &until);
		(void)pthread_cond_timedwait(&wait->ready, &link->lock, &until);
	}

	/* Takes the wait out of the list again. */
	if (wait->previous != NULL)
		wait->previous->next = wait->next;
	else
		link->waits = wait->next;
	if (wait->next != NULL)
		wait->next->previous = wait->previous;
	wait->next = NULL;
	wait->previous = NULL;

	/* Succeeded or not: what the wait ended with. */
	return result;
}

/*
 * Wakes the thread so that it sends what the engine queued.
 */
void
rf_link_send(
	struct rf_link *link)
{
	char byte;

	/* A thread that is not asleep sees the output by itself, and one byte is enough to wake one. */
	if (link->polling == 0 || link->woken != 0)
		return;

	/* A pipe that is full already wakes it. */
	byte = 0;
	(void)write(link->wake[1], &byte, 1);
	link->woken = 1;
}

/* Carries the bytes of one connection until it ends or is stopped. */
static void *
link_thread(
	void *argument)
{
	struct rf_link *link;
	struct pollfd polls[2];
	const uint8_t *bytes;
	size_t size;
	int64_t now_ms;
	int64_t wake_ms;
	int64_t wait_ms;
	ssize_t got;
	int ready;
	int ended;
	int end_error;
	int error;

	/* Takes the lock, which is let go of only around poll and recv. */
	link = argument;
	(void)pthread_mutex_lock(&link->lock);

	/* Turns until the connection ends or is stopped. */
	for (;;) {
		/* A stopped link takes nothing more. */
		if (link->stopping != 0)
			break;

		/* Gives the engine what is left of the last read and takes its events. */
		error = link_feed(link);
		if (error != 0) {
			link_end(link, error);
			break;
		}

		/* Sends what the engine has; a broken socket still has what arrived before. */
		error = link_send_output(link);
		if (error != 0) {
			link_read_end(link, error);
			break;
		}

		/* Gives the engine the time and learns when it wants it again. */
		now_ms = link_now_ms();
		wake_ms = now_ms + LINK_IDLE_MS;
		link->functions.tick(link->engine, now_ms, &wake_ms);

		/* The time may have ended the connection or finished a request. */
		error = link->functions.events(link->engine, link);
		if (error != 0) {
			link_end(link, error);
			break;
		}

		/* Sleeps until the engine's time, never less than a millisecond or more than the idle limit. */
		wait_ms = wake_ms - now_ms;
		if (wait_ms < 1)
			wait_ms = 1;
		if (wait_ms > LINK_IDLE_MS)
			wait_ms = LINK_IDLE_MS;

		/* Reads only when the engine took everything; a closed socket would otherwise wake it for ever. */
		polls[0].fd = link->descriptor;
		polls[0].events = 0;
		polls[0].revents = 0;
		if (link->held == 0)
			polls[0].events |= POLLIN;
		bytes = link->functions.output(link->engine, &size);
		if (bytes != NULL && size != 0)
			polls[0].events |= POLLOUT;
		if (polls[0].events == 0)
			polls[0].fd = -1;
		polls[1].fd = link->wake[0];
		polls[1].events = POLLIN;
		polls[1].revents = 0;

		/* Waits without the lock and reads what arrived. */
		link->polling = 1;

		(void)pthread_mutex_unlock(&link->lock);

		ended = 0;
		end_error = 0;
		got = 0;
		ready = poll(polls, 2, (int)wait_ms);
		if (ready > 0 && link->held == 0 && (polls[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
			/* A hang up may still have bytes to give before its end. */
			got = recv(link->descriptor, link->buffer, LINK_BUFFER, 0);
			if (got == 0) {
				ended = 1;
				end_error = ECONNRESET;
			} else if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
				ended = 1;
				end_error = errno;
			}
		}

		(void)pthread_mutex_lock(&link->lock);

		link->polling = 0;
		link_wake_drain(link);

		/* Keeps the bytes for the next turn. */
		if (got > 0) {
			link->held = (size_t)got;
			link->offset = 0;
		}

		/* The other end is gone. */
		if (ended != 0 && link->stopping == 0) {
			link_read_end(link, end_error);
			break;
		}
	}

	/* An ended engine may still have a goodbye to say; a broken socket just refuses it. */
	(void)link_send_output(link);

	(void)pthread_mutex_unlock(&link->lock);

	return NULL;
}

/*
 * Gives the engine the bytes still held, events in between, until it takes no
 * more, then takes the events once more.
 */
static int
link_feed(
	struct rf_link *link)
{
	size_t taken;
	unsigned refused;
	int error;

	/* The engine may take a part; it takes more once its events were taken. */
	refused = 0;
	while (link->held > 0 && refused < 2U) {
		taken = 0;
		error = link->functions.input(link->engine, link->buffer + link->offset, link->held, &taken);
		if (error != 0)
			return error;

		/* Takes the events, which may make room. */
		link->offset += taken;
		link->held -= taken;
		error = link->functions.events(link->engine, link);
		if (error != 0)
			return error;

		/* Twice nothing means the engine waits for somebody. */
		if (taken == 0) {
			refused++;
		} else {
			refused = 0;
		}
	}

	/* Takes what was finished without new input, such as after an answer. */
	error = link->functions.events(link->engine, link);
	if (error != 0)
		return error;

	/* Succeeded: the engine has had what it takes. */
	return 0;
}

/* Sends the engine's output until it has none or the socket takes no more; 0 or the socket's errno. */
static int
link_send_output(
	struct rf_link *link)
{
	const uint8_t *bytes;
	size_t size;
	ssize_t sent;

	/* Sends what the engine has, a piece at a time. */
	for (;;) {
		size = 0;
		bytes = link->functions.output(link->engine, &size);
		if (bytes == NULL || size == 0)
			break;

		/* A peer that is gone is an errno, never a signal. */
		sent = send(link->descriptor, bytes, size, MSG_NOSIGNAL);
		if (sent < 0 && errno == EINTR)
			continue;
		if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			break;
		if (sent < 0)
			return errno;

		/* The engine drops what went. */
		link->functions.written(link->engine, (size_t)sent);
	}

	/* Succeeded: the rest, if any, goes when the socket takes it. */
	return 0;
}

/*
 * Ends a connection that the socket ended: the engine first gets what had
 * arrived, then the end, and its own reason counts before the socket's.
 */
static void
link_read_end(
	struct rf_link *link,
	int error)
{
	size_t taken;
	ssize_t got;
	int engine_error;

	/* Reads on while the socket has bytes and the engine takes them. */
	for (;;) {
		if (link->held == 0) {
			got = recv(link->descriptor, link->buffer, LINK_BUFFER, 0);
			if (got < 0 && errno == EINTR)
				continue;
			if (got <= 0)
				break;
			link->held = (size_t)got;
			link->offset = 0;
		}

		/* The engine may end the connection for a reason of its own. */
		engine_error = link_feed(link);
		if (engine_error != 0) {
			link_end(link, engine_error);
			return;
		}

		/* An engine that takes no more gets the end. */
		if (link->held != 0)
			break;
	}

	/* Tells the engine the connection's end and takes what it says about it. */
	taken = 0;
	engine_error = link->functions.input(link->engine, NULL, 0, &taken);
	if (engine_error == 0)
		engine_error = link->functions.events(link->engine, link);
	if (engine_error != 0)
		error = engine_error;

	/* Ends the link with the engine's reason, else the socket's. */
	link_end(link, error);
}

/* Keeps the first reason the connection ended and wakes every waiter. */
static void
link_end(
	struct rf_link *link,
	int error)
{
	struct rf_wait *wait;

	/* A connection ends once. */
	if (link->error != 0)
		return;
	link->error = error;

	/* Wakes everybody, each on its own condition. */
	for (wait = link->waits; wait != NULL; wait = wait->next)
		(void)pthread_cond_broadcast(&wait->ready);
}

/* Empties the pipe after the thread woke, so that the next byte wakes it again. */
static void
link_wake_drain(
	struct rf_link *link)
{
	char bytes[64];
	ssize_t got;

	/* A pipe nobody wrote to is not read. */
	if (link->woken == 0)
		return;

	/* Reads until it is empty. */
	for (;;) {
		got = read(link->wake[0], bytes, sizeof(bytes));
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
	}

	/* The next request writes again. */
	link->woken = 0;
}

/* Makes a pipe neither of whose ends waits or survives exec; 0 or an errno. */
static int
link_pipe(
	int wake[2])
{
	int status;
	int error;
	int end;

	/* Makes the pipe. */
	status = pipe(wake);
	if (status != 0)
		return errno;

	/* Sets both ends the same way. */
	for (end = 0; end < 2; end++) {
		error = link_nonblocking(wake[end]);
		if (error != 0) {
			(void)close(wake[0]);
			(void)close(wake[1]);
			wake[0] = -1;
			wake[1] = -1;
			return error;
		}
	}

	/* Succeeded: the pipe is ready. */
	return 0;
}

/* Makes a descriptor neither wait nor survive exec; 0 or an errno. */
static int
link_nonblocking(
	int descriptor)
{
	int flags;
	int status;

	/* Reads the flags, then adds O_NONBLOCK. */
	flags = fcntl(descriptor, F_GETFL);
	if (flags < 0)
		return errno;
	status = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (status != 0)
		return errno;

	/* A child process gets no copy. */
	status = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (status != 0)
		return errno;

	/* Succeeded: the descriptor is ready. */
	return 0;
}

/* Makes a condition that waits by the monotonic clock; 0 or an errno. */
static int
link_condition_begin(
	pthread_cond_t *condition)
{
	pthread_condattr_t attributes;
	int error;

	/* A change of the wall clock must not move a deadline. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(condition, &attributes);
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the condition is made. */
	return 0;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
link_now_ms(
	void)
{
	struct timespec now;
	int64_t now_ms;
	int status;

	/* Reads the clock that never goes back. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Counts in 64 bits, so that a narrow time_t cannot overflow. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}

/* Writes a time in milliseconds of the monotonic clock as a timespec. */
static void
link_time(
	int64_t when_ms,
	struct timespec *when)
{
	/* The seconds, then the rest in nanoseconds. */
	when->tv_sec = (time_t)(when_ms / 1000);
	when->tv_nsec = (long)(when_ms % 1000) * 1000000L;
}

/*
 * Finds a host's addresses: one written as numbers at once, a name by a
 * helper thread within LINK_LOOKUP_MS (waiting for one of the places counts in
 * it).  Returns 0 with the addresses, which the caller frees, or an errno.
 */
static int
link_resolve(
	const char *host,
	unsigned port,
	struct rf_call *call,
	struct addrinfo **found)
{
	struct addrinfo hints;
	struct link_lookup *lookup;
	pthread_t thread;
	char service[16];
	int64_t until_ms;
	int status;
	int error;

	/* An address written as numbers needs no resolver. */
	(void)snprintf(service, sizeof(service), "%u", port);
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_NUMERICHOST;
	*found = NULL;
	status = getaddrinfo(host, service, &hints, found);
	if (status == 0)
		return 0;

	/* Takes a place among the look ups. */
	until_ms = link_now_ms() + LINK_LOOKUP_MS;
	error = link_lookup_place(call, until_ms);
	if (error != 0) {
		link_detail(call, "name", "no answer from the name server in time");
		return error;
	}

	/* Allocates the look up, shared with its helper. */
	lookup = calloc(1, sizeof(*lookup));
	if (lookup == NULL) {
		link_lookup_place_free();
		return ENOMEM;
	}

	/* Fills it; both threads hold it. */
	(void)snprintf(lookup->host, sizeof(lookup->host), "%s", host);
	(void)snprintf(lookup->service, sizeof(lookup->service), "%s", service);
	lookup->holders = 2;
	error = link_condition_begin(&lookup->ready);
	if (error != 0) {
		free(lookup);
		link_lookup_place_free();
		return error;
	}

	/* The helper looks and ends by itself. */
	error = pthread_create(&thread, NULL, link_lookup_thread, lookup);
	if (error != 0) {
		(void)pthread_cond_destroy(&lookup->ready);
		free(lookup);
		link_lookup_place_free();
		return error;
	}

	/* Nobody joins it. */
	(void)pthread_detach(thread);

	/* Waits for its answer, then lets the look up go; the last holder frees it. */
	error = link_lookup_wait(lookup, call, until_ms, found);
	link_lookup_release(lookup);
	if (error != 0)
		return error;

	/* Succeeded: the addresses of the name. */
	return 0;
}

/* Waits for one of the places of a look up; 0 with the place taken, or an errno. */
static int
link_lookup_place(
	struct rf_call *call,
	int64_t until_ms)
{
	int ended;
	int taken;

	/* Looks again every few milliseconds until a helper ends. */
	for (;;) {
		(void)pthread_mutex_lock(&lookup_lock);

		taken = 0;
		if (lookups_running < LINK_LOOKUPS_MAX) {
			lookups_running++;
			taken = 1;
		}

		(void)pthread_mutex_unlock(&lookup_lock);

		/* Succeeded: the caller holds a place. */
		if (taken != 0)
			return 0;

		/* The caller no longer waits. */
		ended = rf_call_ended(call);
		if (ended != 0)
			return ended;

		/* The resolver has had its time. */
		if (link_now_ms() >= until_ms)
			return ETIMEDOUT;

		/* Sleeps without taking any lock. */
		(void)poll(NULL, 0, 50);
	}
}

/* Gives a place back when no helper thread was made. */
static void
link_lookup_place_free(
	void)
{
	/* One helper less. */
	(void)pthread_mutex_lock(&lookup_lock);

	lookups_running--;

	(void)pthread_mutex_unlock(&lookup_lock);
}

/* Waits for a helper's answer and takes the addresses; 0 or an errno. */
static int
link_lookup_wait(
	struct link_lookup *lookup,
	struct rf_call *call,
	int64_t until_ms,
	struct addrinfo **found)
{
	struct timespec until;
	int64_t step_ms;
	int ended;
	int error;
	int status;
	int done;

	/* Sleeps in short steps so that a given up call is noticed. */
	(void)pthread_mutex_lock(&lookup_lock);

	error = 0;
	while (lookup->done == 0) {
		/* The caller no longer waits. */
		ended = rf_call_ended(call);
		if (ended != 0) {
			error = ended;
			break;
		}

		/* The resolver has had its time. */
		if (link_now_ms() >= until_ms) {
			error = ETIMEDOUT;
			break;
		}

		/* The next look, at the latest when the time is over. */
		step_ms = link_now_ms() + LINK_STEP_MS;
		if (step_ms > until_ms)
			step_ms = until_ms;
		link_time(step_ms, &until);
		(void)pthread_cond_timedwait(&lookup->ready, &lookup_lock, &until);
	}

	/* Takes what was found, which is then the caller's. */
	done = lookup->done;
	status = lookup->status;
	if (done != 0 && status == 0) {
		*found = lookup->found;
		lookup->found = NULL;
	}

	(void)pthread_mutex_unlock(&lookup_lock);

	/* No answer in time, or the call ended first. */
	if (done == 0) {
		if (error == ETIMEDOUT) {
			link_detail(call, "name", "no answer from the name server in time");
		} else {
			link_detail(call, "name", "given up");
		}
		return error;
	}

	/* The name has no address. */
	if (status != 0) {
		link_detail(call, "name", gai_strerror(status));
		return EADDRNOTAVAIL;
	}

	/* Succeeded: the addresses. */
	return 0;
}

/* A look up's helper: asks the resolver, gives the answer and its place up. */
static void *
link_lookup_thread(
	void *argument)
{
	struct link_lookup *lookup;
	struct addrinfo hints;
	struct addrinfo *found;
	int status;

	/* Asks the resolver, which may take long. */
	lookup = argument;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	found = NULL;
	status = getaddrinfo(lookup->host, lookup->service, &hints, &found);

	/* Gives the answer and the place among the look ups. */
	(void)pthread_mutex_lock(&lookup_lock);

	lookup->status = status;
	lookup->found = found;
	lookup->done = 1;
	lookups_running--;
	(void)pthread_cond_signal(&lookup->ready);

	(void)pthread_mutex_unlock(&lookup_lock);

	/* This thread lets the look up go. */
	link_lookup_release(lookup);
	return NULL;
}

/* Lets a look up go; the last of its two threads frees it and what nobody took. */
static void
link_lookup_release(
	struct link_lookup *lookup)
{
	int last;

	/* One holder less. */
	(void)pthread_mutex_lock(&lookup_lock);

	lookup->holders--;
	last = 0;
	if (lookup->holders == 0)
		last = 1;

	(void)pthread_mutex_unlock(&lookup_lock);

	/* Others hold it still. */
	if (last == 0)
		return;

	/* The last: the addresses nobody took, then the look up. */
	if (lookup->found != NULL)
		freeaddrinfo(lookup->found);
	(void)pthread_cond_destroy(&lookup->ready);
	free(lookup);
}

/* Connects to the first address that answers; 0 with the socket, or an errno. */
static int
link_connect(
	const struct addrinfo *found,
	int64_t each_ms,
	struct rf_call *call,
	int *descriptor)
{
	struct link_attempts attempts;
	const struct addrinfo *address;
	int64_t now_ms;
	int64_t next_ms;
	unsigned slot;
	unsigned pending;
	int connected;
	int winner;
	int socket_made;
	int nodelay;
	int ended;
	int error;

	/* Lists the addresses to try, in the resolver's order. */
	memset(&attempts, 0, sizeof(attempts));
	for (address = found; address != NULL && attempts.count < LINK_ADDRESSES; address = address->ai_next) {
		attempts.address[attempts.count] = address;
		attempts.descriptor[attempts.count] = -1;
		attempts.count++;
	}

	/* A host without any address cannot be reached. */
	if (attempts.count == 0) {
		link_detail(call, "connect", "no address");
		return EADDRNOTAVAIL;
	}

	/* Starts the addresses one after another and waits for the first to connect. */
	next_ms = 0;
	winner = -1;
	while (winner < 0) {
		/* The caller no longer waits. */
		ended = rf_call_ended(call);
		if (ended != 0) {
			link_attempts_close(&attempts);
			link_detail(call, "connect", "given up");
			return ended;
		}

		/* Counts the connections under way. */
		pending = 0;
		for (slot = 0; slot < attempts.started; slot++) {
			if (attempts.descriptor[slot] >= 0)
				pending++;
		}

		/* Starts the next address beside the others when its turn came, or at once when none is under way. */
		now_ms = link_now_ms();
		if (attempts.started < attempts.count && (pending == 0 || now_ms >= next_ms)) {
			slot = attempts.started;
			attempts.started++;
			connected = 0;
			socket_made = -1;
			error = link_attempt_start(attempts.address[slot], &socket_made, &connected);
			if (error != 0) {
				attempts.error[slot] = error;
				next_ms = now_ms;
				continue;
			}

			/* A connection that is already there wins at once. */
			attempts.descriptor[slot] = socket_made;
			attempts.started_ms[slot] = now_ms;
			next_ms = now_ms + LINK_STAGGER_MS;
			if (connected != 0)
				winner = (int)slot;
			continue;
		}

		/* Every address failed. */
		if (pending == 0)
			break;

		/* Waits for one to end, or for the next one's turn. */
		if (attempts.started >= attempts.count)
			next_ms = INT64_MAX;
		error = link_attempts_wait(&attempts, each_ms, next_ms, &winner);
		if (error != 0) {
			next_ms = link_now_ms();
		}
	}

	/* The winner leaves the list, and the rest are closed. */
	if (winner >= 0) {
		socket_made = attempts.descriptor[winner];
		attempts.descriptor[winner] = -1;
		link_attempts_close(&attempts);

		/* Small requests go at once; a connection without it is only slower. */
		nodelay = 1;
		(void)setsockopt(socket_made, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

		/* Succeeded: the socket is the caller's. */
		*descriptor = socket_made;
		return 0;
	}

	/* A refusal says more than the first address's trouble. */
	error = attempts.error[0];
	for (slot = 0; slot < attempts.count; slot++) {
		if (attempts.error[slot] == ECONNREFUSED)
			error = ECONNREFUSED;
	}

	/* Reports why no address answered. */
	link_detail(call, "connect", strerror(error));
	return error;
}

/*
 * Starts a connection to one address on a socket that does not block.
 * Returns 0 with the socket (connected says it is already there) or an errno.
 */
static int
link_attempt_start(
	const struct addrinfo *address,
	int *descriptor,
	int *connected)
{
	int made;
	int status;
	int error;

	/* A socket of the address's family. */
	made = socket(address->ai_family, address->ai_socktype | SOCK_CLOEXEC, address->ai_protocol);
	if (made < 0)
		return errno;

	/* Connecting must not stop the thread. */
	error = link_nonblocking(made);
	if (error != 0) {
		(void)close(made);
		return error;
	}

	/* Starts the connection. */
	status = connect(made, address->ai_addr, address->ai_addrlen);
	if (status != 0 && errno != EINPROGRESS && errno != EINTR) {
		error = errno;
		(void)close(made);
		return error;
	}

	/* Succeeded: under way or there. */
	*descriptor = made;
	*connected = 0;
	if (status == 0)
		*connected = 1;
	return 0;
}

/*
 * Waits for one of the connections under way, at most until the next one's
 * turn.  Sets *winner to a connected slot.  Returns 0, or an errno when a slot
 * failed or ran out of time, which lets the next address start at once.
 */
static int
link_attempts_wait(
	struct link_attempts *attempts,
	int64_t each_ms,
	int64_t next_ms,
	int *winner)
{
	struct pollfd polls[LINK_ADDRESSES];
	unsigned slots[LINK_ADDRESSES];
	socklen_t length;
	int64_t now_ms;
	int64_t wait_ms;
	int64_t left_ms;
	unsigned count;
	unsigned index;
	unsigned slot;
	int failed;
	int ready;
	int status;
	int error;

	/* Watches each connection for its end, and finds the earliest time that matters. */
	now_ms = link_now_ms();
	wait_ms = LINK_STEP_MS;
	if (next_ms - now_ms < wait_ms)
		wait_ms = next_ms - now_ms;
	count = 0;
	for (slot = 0; slot < attempts->started; slot++) {
		if (attempts->descriptor[slot] < 0)
			continue;

		/* The time this address still has. */
		left_ms = attempts->started_ms[slot] + each_ms - now_ms;
		if (left_ms < wait_ms)
			wait_ms = left_ms;

		polls[count].fd = attempts->descriptor[slot];
		polls[count].events = POLLOUT;
		polls[count].revents = 0;
		slots[count] = slot;
		count++;
	}

	/* Sleeps. */
	if (wait_ms < 0)
		wait_ms = 0;
	ready = poll(polls, count, (int)wait_ms);

	/* Reads how each connection that ended did. */
	failed = 0;
	now_ms = link_now_ms();
	for (index = 0; index < count; index++) {
		slot = slots[index];
		if (ready > 0 && polls[index].revents != 0) {
			error = 0;
			length = sizeof(error);
			status = getsockopt(attempts->descriptor[slot], SOL_SOCKET, SO_ERROR, &error, &length);
			if (status != 0)
				error = errno;

			/* The first connection that is there wins. */
			if (error == 0) {
				*winner = (int)slot;
				return 0;
			}
		} else if (now_ms - attempts->started_ms[slot] >= each_ms) {
			/* This address had all its time. */
			error = ETIMEDOUT;
		} else {
			continue;
		}

		/* Lets the address go and remembers why. */
		(void)close(attempts->descriptor[slot]);
		attempts->descriptor[slot] = -1;
		attempts->error[slot] = error;
		failed = error;
	}

	/* Succeeded when nothing failed, else the failure lets the next address start. */
	return failed;
}

/* Closes every connection still under way. */
static void
link_attempts_close(
	struct link_attempts *attempts)
{
	unsigned slot;

	/* A slot with no connection is left alone. */
	for (slot = 0; slot < attempts->started; slot++) {
		if (attempts->descriptor[slot] >= 0) {
			(void)close(attempts->descriptor[slot]);
			attempts->descriptor[slot] = -1;
		}
	}
}

/* Writes why a connection failed into the call, for the app's details. */
static void
link_detail(
	struct rf_call *call,
	const char *what,
	const char *why)
{
	/* The words of the system are short and in ASCII, so a cut cannot split a character. */
	(void)snprintf(call->detail, sizeof(call->detail), "%s: %s", what, why);
}
