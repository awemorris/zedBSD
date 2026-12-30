/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connection of server.h.  One thread, the connector, is the only one that
 * opens, checks, stops and closes a backend server.  Everything it shares with
 * the callers is guarded by one lock, which is never held while a backend
 * function or changed runs; wake is broadcast whenever something that a
 * sleeper waits for changes.
 */

#include "userland/desktop/remotefiles/server.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest the connector sleeps on a standing connection before it looks at it. */
#define SERVER_WATCH_MS		15000

/* A sleep of the connector this long means the machine was asleep. */
#define SERVER_SLEPT_MS		25000

/* How much further the wall clock must run ahead of the steady one to mean the same. */
#define SERVER_JUMP_MS		5000

/* This many calls in a row that ran out of time end the connection. */
#define SERVER_TIMEOUTS_MOST	3

/* The longest wait between tries, in first waits. */
#define SERVER_BACKOFF_MOST	30

/*
 * One connection and its keeper.  It is made by rf_server_open and freed by
 * rf_server_close; lock guards every member but the atomic ones and options,
 * which never change.
 */
struct rf_server {
	struct rf_server_options options;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	pthread_t connector;
	atomic_int given_up;		/* of the connector's own calls; set by rf_server_stop */
	int stopping;			/* no new call starts */
	int stop_done;			/* rf_server_stop has returned once */

	void *object;			/* the backend's server; NULL while there is none */
	uint64_t generation;		/* counts the connections */
	int connected_once;		/* abilities is filled */
	struct rf_abilities abilities;
	int64_t lost_ms;		/* when the connection was lost, or the first try began */

	enum rf_phase phase;
	int phase_error;
	char detail[256];
	enum rf_phase told_phase;	/* what changed was last told */
	int told_error;

	int retry;			/* try now, while there is no connection */
	int lost;			/* the connection is to be dropped */
	int probe_wanted;		/* look at the top after a sleep or a retry */
	int probing;			/* that look is under way */
	unsigned timeouts;		/* calls in a row that ran out of time */

	int silent;			/* the server did not answer in time */
	unsigned silent_mark;		/* heard_count when silence was seen; a change ends it */
	atomic_llong heard_ms;		/* when something last arrived */
	atomic_uint heard_count;

	int64_t offset_ms;		/* the wall clock less the steady one, as last seen */
	int64_t next_try_ms;
	int64_t wait_ms;		/* the wait after the next failed try */

	struct rf_turn *turns;		/* the calls under way */
	unsigned active;		/* how many they are */
	unsigned waiting;		/* enters that have not returned */
};

static int64_t server_now_ms(void);
static int64_t server_offset_ms(void);
static int64_t server_after_ms(int64_t now_ms, int64_t wait_ms);
static int server_make_wake(pthread_cond_t *wake);
static void server_wait_until(struct rf_server *server, int64_t until_ms);
static void *server_main(void *argument);
static void server_settle(struct rf_server *server);
static int server_tell(struct rf_server *server);
static void server_without(struct rf_server *server);
static void server_try(struct rf_server *server);
static void server_connected(struct rf_server *server, void *object, const struct rf_abilities *abilities);
static void server_failed(struct rf_server *server, int error, const char *detail);
static void server_drop(struct rf_server *server, void *object);
static void server_disconnect(struct rf_server *server);
static void server_probe(struct rf_server *server);
static void server_watch(struct rf_server *server);
static void server_watch_clock(struct rf_server *server);
static void server_note_heard(struct rf_server *server);
static int server_still_silent(struct rf_server *server);
static int server_silent_locked(struct rf_server *server, int64_t now_ms, int64_t *until_ms);

/*
 * Fills the options with the usual times and nothing else.
 */
void
rf_server_defaults(
	struct rf_server_options *options)
{
	memset(options, 0, sizeof(*options));
	options->open_ms = 60000;
	options->retry_ms = 1000;
	options->offline_ms = 600000;
	options->grace_ms = 10000;
	options->silence_ms = 5000;
	options->probe_ms = 20000;
	options->wake_ms = 3000;
}

/*
 * Makes the server and starts connecting.
 */
int
rf_server_open(
	const struct rf_server_options *options,
	struct rf_server **server)
{
	struct rf_server *made;
	int64_t now_ms;
	int error;

	/* There must be a backend to call. */
	if (options->backend == NULL)
		return EINVAL;

	/* A time of 0 where one is needed would make the connector spin. */
	if (options->open_ms <= 0 ||
	    options->retry_ms <= 0 ||
	    options->silence_ms <= 0)
		return EINVAL;

	/* So would a probe or a wake with no time. */
	if (options->probe_ms <= 0 || options->wake_ms <= 0)
		return EINVAL;

	/* The offline and grace times may be 0, but never less. */
	if (options->offline_ms < 0 || options->grace_ms < 0)
		return EINVAL;

	/* Makes the server, not connected yet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	now_ms = server_now_ms();
	made->options = *options;
	made->phase = RF_PHASE_CONNECTING;
	made->told_phase = RF_PHASE_CONNECTING;
	made->lost_ms = now_ms;
	made->next_try_ms = now_ms;
	made->wait_ms = options->retry_ms;
	made->offset_ms = server_offset_ms();
	atomic_init(&made->given_up, 0);
	atomic_init(&made->heard_ms, (long long)now_ms);
	atomic_init(&made->heard_count, 0U);

	/* Makes the lock. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Makes the condition the connector and the enters sleep on. */
	error = server_make_wake(&made->wake);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Starts the connector, which tries at once. */
	error = pthread_create(&made->connector, NULL, server_main, made);
	if (error != 0) {
		(void)pthread_cond_destroy(&made->wake);
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	*server = made;

	/* Succeeded: the connector works for the caller from now on. */
	return 0;
}

/*
 * Ends the connection and every call under way.
 */
void
rf_server_stop(
	struct rf_server *server)
{
	struct rf_turn *turn;

	(void)pthread_mutex_lock(&server->lock);

	/* A second stop only waits for the first to finish. */
	if (server->stopping != 0) {
		while (server->stop_done == 0)
			(void)pthread_cond_wait(&server->wake, &server->lock);

		(void)pthread_mutex_unlock(&server->lock);
		return;
	}

	/* From here on no call starts, and those under way are given up. */
	server->stopping = 1;
	atomic_store(&server->given_up, 1);
	for (turn = server->turns; turn != NULL; turn = turn->next)
		atomic_store(&turn->given_up, 1);

	/* Wakes everybody who waits, to see the stop. */
	(void)pthread_cond_broadcast(&server->wake);

	(void)pthread_mutex_unlock(&server->lock);

	/* The connector stops and closes the backend server on its way out. */
	(void)pthread_join(server->connector, NULL);

	/* Waits for the calls and the enters still in this file. */
	(void)pthread_mutex_lock(&server->lock);

	while (server->active > 0 || server->waiting > 0)
		(void)pthread_cond_wait(&server->wake, &server->lock);

	server->stop_done = 1;
	(void)pthread_cond_broadcast(&server->wake);

	(void)pthread_mutex_unlock(&server->lock);
}

/*
 * Frees a stopped server.
 */
void
rf_server_close(
	struct rf_server *server)
{
	(void)pthread_cond_destroy(&server->wake);
	(void)pthread_mutex_destroy(&server->lock);
	free(server);
}

/*
 * Gives the backend the server was opened with.
 */
const struct rf_backend *
rf_server_backend(
	const struct rf_server *server)
{
	/* The options never change after the server is opened. */
	return server->options.backend;
}

/*
 * Waits for a connection while the grace lasts, and starts a call on it.
 */
int
rf_server_enter(
	struct rf_server *server,
	struct rf_turn *turn,
	int64_t timeout_ms,
	int64_t patience_ms,
	int patient)
{
	int64_t now_ms;
	int64_t deadline_ms;
	int64_t grace_end_ms;
	int64_t until_ms;
	int error;

	(void)pthread_mutex_lock(&server->lock);

	/* The time waited here counts against the call's. */
	now_ms = server_now_ms();
	deadline_ms = server_after_ms(now_ms, timeout_ms);
	server_watch_clock(server);

	/* Waits while a connection may still come, then starts the call. */
	server->waiting++;
	for (;;) {
		/* A stopped server makes no more calls. */
		if (server->stopping != 0) {
			error = ECANCELED;
			break;
		}

		/* A connection that stands and is not being checked takes the call. */
		if (server->object != NULL &&
		    server->lost == 0 &&
		    server->probe_wanted == 0 &&
		    server->probing == 0) {
			error = 0;
			break;
		}

		/* A connection being checked or dropped is waited for. */
		until_ms = deadline_ms;
		if (server->object == NULL) {
			grace_end_ms = server_after_ms(server->lost_ms, server->options.grace_ms);
			if (server->phase != RF_PHASE_CONNECTING || now_ms >= grace_end_ms) {
				error = ENETUNREACH;
				break;
			}

			/* The grace may end before the caller's time does. */
			if (grace_end_ms < until_ms)
				until_ms = grace_end_ms;
		}

		/* The caller's own time is up. */
		if (now_ms >= deadline_ms) {
			error = ETIMEDOUT;
			break;
		}

		/* Sleeps until something changes or one of the ends is reached. */
		server_wait_until(server, until_ms);
		now_ms = server_now_ms();
	}

	server->waiting--;

	/* The call joins those under way, on the connection that stands now. */
	if (error == 0) {
		turn->object = server->object;
		turn->generation = server->generation;
		turn->patient = patient;
		turn->started_ms = now_ms;
		atomic_init(&turn->given_up, 0);
		turn->previous = NULL;
		turn->next = server->turns;
		if (server->turns != NULL)
			server->turns->previous = turn;

		/* The call is under way from here. */
		server->turns = turn;
		server->active++;
		rf_call_begin(&turn->call, &turn->given_up, deadline_ms - now_ms, patience_ms);
	}

	/* A stop waits for the last enter to be gone. */
	if (server->stopping != 0)
		(void)pthread_cond_broadcast(&server->wake);

	(void)pthread_mutex_unlock(&server->lock);

	/* Reports why no call may be made. */
	if (error != 0)
		return error;

	/* Succeeded: rf_server_leave must follow. */
	return 0;
}

/*
 * Ends a call and learns from what the backend answered.
 */
void
rf_server_leave(
	struct rf_server *server,
	struct rf_turn *turn,
	int error)
{
	(void)pthread_mutex_lock(&server->lock);

	/* Takes the call out of those under way. */
	if (turn->previous != NULL)
		turn->previous->next = turn->next;
	else
		server->turns = turn->next;

	/* The next one points back past it. */
	if (turn->next != NULL)
		turn->next->previous = turn->previous;

	/* One call fewer is under way. */
	server->active--;

	/* Only what a call on the standing connection answered tells about it. */
	if (server->object != NULL && turn->generation == server->generation) {
		if (error == ENOTCONN) {
			server->lost = 1;
			(void)pthread_cond_broadcast(&server->wake);
		} else if (error == ETIMEDOUT) {
			server->timeouts++;
			if (server->timeouts >= SERVER_TIMEOUTS_MOST) {
				server->lost = 1;
				(void)pthread_cond_broadcast(&server->wake);
			}
		} else if (error != ECANCELED) {
			/* Any other answer shows the server is there. */
			server->timeouts = 0;
			server->silent = 0;
			server_note_heard(server);
		}
	}

	/* A drop or a stop waits for the last call, and a silent server is probed then. */
	if (server->active == 0)
		(void)pthread_cond_broadcast(&server->wake);

	(void)pthread_mutex_unlock(&server->lock);
}

/*
 * Makes the call of a turn end soon.
 */
void
rf_server_give_up(
	struct rf_server *server,
	struct rf_turn *turn)
{
	(void)server;

	/* The backend sees the flag between its steps. */
	atomic_store(&turn->given_up, 1);
}

/*
 * Notes that bytes arrived in the middle of a call.
 */
void
rf_server_heard(
	struct rf_server *server)
{
	/* The count ends a silence that was seen, without taking the lock. */
	server_note_heard(server);
}

/*
 * Tells whether a call may be made now.
 */
int
rf_server_ready(
	struct rf_server *server,
	int *connected)
{
	int64_t now_ms;
	int64_t grace_end_ms;
	int64_t until_ms;
	int silent;
	int error;

	/* Says whether a call may be made now. */
	(void)pthread_mutex_lock(&server->lock);

	server_watch_clock(server);
	now_ms = server_now_ms();
	*connected = 0;
	error = 0;
	if (server->stopping != 0) {
		error = ENETUNREACH;
	} else if (server->object != NULL) {
		/* A connection being checked or dropped counts as not standing. */
		if (server->lost == 0) {
			silent = server_silent_locked(server, now_ms, &until_ms);
			if (silent != 0) {
				*connected = 1;
				error = ETIMEDOUT;
			} else if (server->probe_wanted == 0 && server->probing == 0) {
				*connected = 1;
			}
		}
	} else {
		/* Without a connection only the grace lets a call wait. */
		grace_end_ms = server_after_ms(server->lost_ms, server->options.grace_ms);
		if (server->phase != RF_PHASE_CONNECTING || now_ms >= grace_end_ms)
			error = ENETUNREACH;
	}

	(void)pthread_mutex_unlock(&server->lock);

	/* Reports why a call would only fail. */
	if (error != 0)
		return error;

	/* Succeeded: *connected says whether the cache may be trusted. */
	return 0;
}

/*
 * Tells whether, or when, the calls under way are a silence.
 */
int
rf_server_silent(
	struct rf_server *server,
	int64_t now_ms,
	int64_t *until_ms)
{
	int silent;

	(void)pthread_mutex_lock(&server->lock);

	silent = server_silent_locked(server, now_ms, until_ms);

	(void)pthread_mutex_unlock(&server->lock);

	/* Tells whether it is silent now; *until_ms says when it would be. */
	return silent;
}

/*
 * Tries to connect now, or checks a connection that stands.
 */
void
rf_server_retry(
	struct rf_server *server)
{
	(void)pthread_mutex_lock(&server->lock);

	/* A connection that stands is looked at; without one a try is made now. */
	if (server->object != NULL)
		server->probe_wanted = 1;
	else
		server->retry = 1;

	/* Wakes the connector. */
	(void)pthread_cond_broadcast(&server->wake);

	(void)pthread_mutex_unlock(&server->lock);
}

/*
 * Gives what the server said it can do.
 */
int
rf_server_abilities(
	struct rf_server *server,
	struct rf_abilities *abilities)
{
	int connected_once;

	/* Copies the last abilities the server told. */
	(void)pthread_mutex_lock(&server->lock);

	connected_once = server->connected_once;
	if (connected_once != 0)
		*abilities = server->abilities;

	(void)pthread_mutex_unlock(&server->lock);

	/* Nothing is known before the first connection. */
	if (connected_once == 0)
		return ENOTCONN;

	/* Succeeded: the abilities of the last connection. */
	return 0;
}

/*
 * Gives where the connection is.
 */
enum rf_phase
rf_server_phase(
	struct rf_server *server)
{
	enum rf_phase phase;

	(void)pthread_mutex_lock(&server->lock);

	phase = server->phase;

	(void)pthread_mutex_unlock(&server->lock);

	/* Reports the phase of this moment. */
	return phase;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
server_now_ms(
	void)
{
	struct timespec now;
	int read_clock;
	int64_t now_ms;

	/* Reads the clock that never goes back. */
	read_clock = clock_gettime(CLOCK_MONOTONIC, &now);
	if (read_clock != 0)
		return 0;

	/* Counts in 64 bits, so that a narrow time_t cannot overflow. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}

/* How far the wall clock runs ahead of the steady one, in milliseconds. */
static int64_t
server_offset_ms(
	void)
{
	struct timespec wall;
	int64_t wall_ms;
	int64_t now_ms;
	int read_clock;

	/* Reads the wall clock, which runs on while the machine sleeps. */
	read_clock = clock_gettime(CLOCK_REALTIME, &wall);
	if (read_clock != 0)
		return 0;

	wall_ms = (int64_t)wall.tv_sec * 1000;
	wall_ms += (int64_t)(wall.tv_nsec / 1000000);
	now_ms = server_now_ms();

	/* Succeeded: the difference of the two clocks. */
	return wall_ms - now_ms;
}

/* Adds a wait to a time, stopping at the largest time there is. */
static int64_t
server_after_ms(
	int64_t now_ms,
	int64_t wait_ms)
{
	/* A wait past the end of the range means no end that will be reached. */
	if (wait_ms > INT64_MAX - now_ms)
		return INT64_MAX;

	/* Succeeded: the later time. */
	return now_ms + wait_ms;
}

/* Makes a condition that waits on the monotonic clock. */
static int
server_make_wake(
	pthread_cond_t *wake)
{
	pthread_condattr_t attributes;
	int error;

	/* Makes the attributes that choose the clock. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;

	/* Chooses the clock that never jumps, then makes the condition. */
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(wake, &attributes);

	/* The condition keeps nothing of the attributes. */
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the condition is ready. */
	return 0;
}

/* Sleeps on wake until a change or the time until_ms; the lock is held. */
static void
server_wait_until(
	struct rf_server *server,
	int64_t until_ms)
{
	struct timespec until;

	/* A wait with no end needs no time. */
	if (until_ms == INT64_MAX) {
		(void)pthread_cond_wait(&server->wake, &server->lock);
		return;
	}

	until.tv_sec = (time_t)(until_ms / 1000);
	until.tv_nsec = (long)(until_ms % 1000) * 1000000L;
	(void)pthread_cond_timedwait(&server->wake, &server->lock, &until);
}

/* Runs the connection until the server is stopped. */
static void *
server_main(
	void *argument)
{
	struct rf_server *server;
	void *object;
	int told;
	int silent;

	server = argument;

	/* Connects and watches until told to stop. */
	(void)pthread_mutex_lock(&server->lock);

	for (;;) {
		/* A stop ends the connector. */
		if (server->stopping != 0)
			break;

		/* Brings the phase up to date, and tells a change before doing anything. */
		server_settle(server);
		told = server_tell(server);
		if (told != 0)
			continue;

		/* Without a connection it tries, or waits for the next try. */
		if (server->object == NULL) {
			server_without(server);
			continue;
		}

		/* A connection that ended is dropped. */
		if (server->lost != 0) {
			server_disconnect(server);
			continue;
		}

		/* A sleep, a retry or a silence with nothing under way asks for a look. */
		silent = server_still_silent(server);
		if (server->probe_wanted != 0 || (silent != 0 && server->active == 0)) {
			server_probe(server);
			continue;
		}

		server_watch(server);
	}

	/* Lets go of the connection, once its calls, given up by the stop, are over. */
	object = server->object;
	if (object != NULL) {
		server->object = NULL;
		server_drop(server, object);
	}

	(void)pthread_mutex_unlock(&server->lock);

	/* The thread has nothing to report. */
	return NULL;
}

/* Takes a retry into account and lets an old loss turn into being offline; the lock is held. */
static void
server_settle(
	struct rf_server *server)
{
	int64_t now_ms;
	int64_t offline_at_ms;

	/* A standing connection has no phase to settle. */
	if (server->object != NULL)
		return;

	/* A retry tries at once and starts the waits over. */
	now_ms = server_now_ms();
	if (server->retry != 0) {
		server->retry = 0;
		server->next_try_ms = now_ms;
		server->wait_ms = server->options.retry_ms;

		/* A retry gets a server that was refused or waited for trying again. */
		if (server->phase == RF_PHASE_FAILED || server->phase == RF_PHASE_QUESTION) {
			server->phase = RF_PHASE_CONNECTING;
			server->phase_error = 0;
			server->detail[0] = '\0';
		}

		/* Tells the waiters of the new try. */
		(void)pthread_cond_broadcast(&server->wake);
	}

	/* A connection gone too long is offline, though the tries go on. */
	offline_at_ms = server_after_ms(server->lost_ms, server->options.offline_ms);
	if (server->connected_once != 0 &&
	    server->phase == RF_PHASE_CONNECTING &&
	    now_ms >= offline_at_ms) {
		server->phase = RF_PHASE_OFFLINE;
		(void)pthread_cond_broadcast(&server->wake);
	}
}

/* Calls changed when the phase or its error is new; returns 1 when the lock was let go of. */
static int
server_tell(
	struct rf_server *server)
{
	enum rf_phase phase;
	int error;
	char detail[256];

	/* Only a new phase or error is told. */
	if (server->phase == server->told_phase && server->phase_error == server->told_error)
		return 0;

	phase = server->phase;
	error = server->phase_error;
	memcpy(detail, server->detail, sizeof(detail));
	server->told_phase = phase;
	server->told_error = error;

	/* Nobody may want to hear. */
	if (server->options.changed == NULL)
		return 0;

	/* The callback runs without the lock and may ask the server things. */
	(void)pthread_mutex_unlock(&server->lock);

	server->options.changed(server->options.context, phase, error, detail);

	(void)pthread_mutex_lock(&server->lock);

	/* Succeeded: the state may have changed while the lock was away. */
	return 1;
}

/* Waits out the time between tries, or tries; the lock is held. */
static void
server_without(
	struct rf_server *server)
{
	int64_t now_ms;
	int64_t until_ms;
	int64_t offline_at_ms;

	/* A server that was refused or waits for an answer is only retried when asked. */
	if (server->phase == RF_PHASE_FAILED || server->phase == RF_PHASE_QUESTION) {
		(void)pthread_cond_wait(&server->wake, &server->lock);
		return;
	}

	/* Waits for the time of the next try. */
	now_ms = server_now_ms();
	if (now_ms < server->next_try_ms) {
		/* Wakes early to turn a long loss into being offline. */
		until_ms = server->next_try_ms;
		offline_at_ms = server_after_ms(server->lost_ms, server->options.offline_ms);
		if (server->connected_once != 0 &&
		    server->phase == RF_PHASE_CONNECTING &&
		    offline_at_ms < until_ms)
			until_ms = offline_at_ms;
		server_wait_until(server, until_ms);
		return;
	}

	server_try(server);
}

/* Makes one try to connect; the lock is held before and after, not during it. */
static void
server_try(
	struct rf_server *server)
{
	struct rf_call call;
	struct rf_abilities abilities;
	void *object;
	int error;

	(void)pthread_mutex_unlock(&server->lock);

	/* Connects and signs in; this may take as long as a question's answer. */
	object = NULL;
	rf_call_begin(&call, &server->given_up, server->options.open_ms, 0);
	error = server->options.backend->open(&server->options.target, &server->options.asker, &call, &object);

	/* Learns what the new server can do while it is still the connector's alone. */
	if (error == 0) {
		memset(&abilities, 0, sizeof(abilities));
		server->options.backend->abilities(object, &abilities);
	}

	(void)pthread_mutex_lock(&server->lock);

	/* A stop during the try lets go of what it made. */
	if (server->stopping != 0) {
		if (error == 0)
			server_drop(server, object);

		/* A stopping server keeps nothing. */
		return;
	}

	/* Puts the new connection in place. */
	if (error == 0) {
		server_connected(server, object, &abilities);
		return;
	}

	/* Records why and when to try again. */
	server_failed(server, error, call.detail);
}

/* Puts a new connection in place; the lock is held. */
static void
server_connected(
	struct rf_server *server,
	void *object,
	const struct rf_abilities *abilities)
{
	/* Publishes the connection under a new generation. */
	server->object = object;
	server->generation++;
	server->abilities = *abilities;
	server->connected_once = 1;
	server->phase = RF_PHASE_CONNECTED;
	server->phase_error = 0;
	server->detail[0] = '\0';

	/* Forgets what was asked of or seen on the last one. */
	server->retry = 0;
	server->lost = 0;
	server->probe_wanted = 0;
	server->silent = 0;
	server->timeouts = 0;
	server_note_heard(server);
	server->offset_ms = server_offset_ms();
	(void)pthread_cond_broadcast(&server->wake);
}

/* Sorts out why a try failed and when the next one is; the lock is held. */
static void
server_failed(
	struct rf_server *server,
	int error,
	const char *detail)
{
	int64_t now_ms;
	int64_t offline_at_ms;
	int64_t longest_ms;

	server->phase_error = error;
	(void)strncpy(server->detail, detail, sizeof(server->detail) - 1);
	server->detail[sizeof(server->detail) - 1] = '\0';

	/* Sorts the errno: refused, waiting for an answer, or worth another try. */
	switch (error) {
	case EPERM:
	case EPROTONOSUPPORT:
	case ENOENT:
	case ENOTDIR:
	case EACCES:
	case EINVAL:
	case EOPNOTSUPP:
	case ECANCELED:
		/* The same try would fail or ask again, so it waits for a retry. */
		server->phase = RF_PHASE_FAILED;
		break;
	case EAGAIN:
		server->phase = RF_PHASE_QUESTION;
		break;
	default:
		now_ms = server_now_ms();
		offline_at_ms = server_after_ms(server->lost_ms, server->options.offline_ms);

		/* A server never reached is offline at once; a lost one after a while. */
		if (server->connected_once == 0 || now_ms >= offline_at_ms)
			server->phase = RF_PHASE_OFFLINE;
		else
			server->phase = RF_PHASE_CONNECTING;

		/* The waits double up to thirty times the first. */
		server->next_try_ms = server_after_ms(now_ms, server->wait_ms);
		longest_ms = server->options.retry_ms * SERVER_BACKOFF_MOST;
		server->wait_ms = server->wait_ms * 2;
		if (server->wait_ms > longest_ms)
			server->wait_ms = longest_ms;

		/* The next try waits longer. */
		break;
	}

	/* A phase that is not connecting ends the enters that wait. */
	(void)pthread_cond_broadcast(&server->wake);
}

/* Stops a backend server, waits for its calls and closes it; the lock is held before and after. */
static void
server_drop(
	struct rf_server *server,
	void *object)
{
	(void)pthread_mutex_unlock(&server->lock);

	server->options.backend->stop(object);

	/* Waits until no call uses the server. */
	(void)pthread_mutex_lock(&server->lock);

	while (server->active > 0)
		(void)pthread_cond_wait(&server->wake, &server->lock);

	(void)pthread_mutex_unlock(&server->lock);

	server->options.backend->close(object);

	(void)pthread_mutex_lock(&server->lock);
}

/* Drops the lost connection and goes on to try again at once; the lock is held. */
static void
server_disconnect(
	struct rf_server *server)
{
	void *object;
	int64_t now_ms;

	/* No new call gets this connection from here on. */
	object = server->object;
	server->object = NULL;
	now_ms = server_now_ms();
	server->lost_ms = now_ms;
	server->phase = RF_PHASE_CONNECTING;
	server->phase_error = ENOTCONN;
	server->detail[0] = '\0';
	server->lost = 0;
	server->probe_wanted = 0;
	server->silent = 0;
	server->timeouts = 0;
	(void)pthread_cond_broadcast(&server->wake);

	/* Tells of the loss before the calls are waited for, which may take a while. */
	(void)server_tell(server);

	server_drop(server, object);

	/* The first try follows at once, then the waits start over. */
	server->next_try_ms = server_now_ms();
	server->wait_ms = server->options.retry_ms;
}

/* Looks at the top of a connection that is in doubt; the lock is held. */
static void
server_probe(
	struct rf_server *server)
{
	struct rf_call call;
	struct rf_info info;
	int64_t timeout_ms;
	void *object;
	int error;

	/* After a sleep a short time is enough; after a silence a slow disk may need longer. */
	timeout_ms = server->options.probe_ms;
	if (server->probe_wanted != 0)
		timeout_ms = server->options.wake_ms;

	server->probe_wanted = 0;
	server->probing = 1;
	object = server->object;

	(void)pthread_mutex_unlock(&server->lock);

	rf_call_begin(&call, &server->given_up, timeout_ms, 0);
	error = server->options.backend->look(object, &call, "", 1, &info);

	(void)pthread_mutex_lock(&server->lock);

	server->probing = 0;

	/* Any answer but no answer shows that the server is there. */
	if (error == ENOTCONN ||
	    error == ETIMEDOUT ||
	    error == ECANCELED) {
		server->lost = 1;
	} else {
		server->silent = 0;
		server->timeouts = 0;
		server_note_heard(server);
	}

	/* Wakes those who wait for a call to end. */
	(void)pthread_cond_broadcast(&server->wake);
}

/* Sleeps on a standing connection, then looks at it and at the clocks; the lock is held. */
static void
server_watch(
	struct rf_server *server)
{
	int64_t before_ms;
	int64_t after_ms;
	void *object;
	int state;

	/* Waits a while, or until woken. */
	before_ms = server_now_ms();
	server_wait_until(server, server_after_ms(before_ms, SERVER_WATCH_MS));
	if (server->stopping != 0)
		return;

	/* A sleep far longer than asked for, or a jump of the wall clock, was the machine's sleep. */
	after_ms = server_now_ms();
	if (after_ms - before_ms > SERVER_SLEPT_MS)
		server->probe_wanted = 1;

	/* Looks for a jump of the clock too. */
	server_watch_clock(server);
	if (server->probe_wanted != 0 || server->lost != 0)
		return;

	/* Asks the backend whether the connection still works. */
	object = server->object;

	(void)pthread_mutex_unlock(&server->lock);

	state = server->options.backend->state(object);

	(void)pthread_mutex_lock(&server->lock);

	/* Any reason the backend gives ends the connection. */
	if (state != 0)
		server->lost = 1;
}

/* Asks for a look at a connection when the wall clock jumped ahead; the lock is held. */
static void
server_watch_clock(
	struct rf_server *server)
{
	int64_t offset_ms;

	/* A wall clock that ran ahead of the monotonic one was asleep. */
	offset_ms = server_offset_ms();
	if (offset_ms - server->offset_ms > SERVER_JUMP_MS && server->object != NULL) {
		server->probe_wanted = 1;
		(void)pthread_cond_broadcast(&server->wake);
	}

	/* Remembers what was seen. */
	server->offset_ms = offset_ms;
}

/* Records that something arrived from the server. */
static void
server_note_heard(
	struct rf_server *server)
{
	int64_t now_ms;

	/* The time goes first, so that who sees the new count sees the new time. */
	now_ms = server_now_ms();
	atomic_store(&server->heard_ms, (long long)now_ms);
	(void)atomic_fetch_add(&server->heard_count, 1U);
}

/* Tells whether a silence that was seen still holds; the lock is held. */
static int
server_still_silent(
	struct rf_server *server)
{
	unsigned count;

	/* No silence was seen. */
	if (server->silent == 0)
		return 0;

	/* Anything heard since ends the silence. */
	count = atomic_load(&server->heard_count);
	if (count != server->silent_mark) {
		server->silent = 0;
		return 0;
	}

	/* Succeeded: still nothing heard. */
	return 1;
}

/* rf_server_silent with the lock held. */
static int
server_silent_locked(
	struct rf_server *server,
	int64_t now_ms,
	int64_t *until_ms)
{
	struct rf_turn *turn;
	unsigned count;
	int64_t oldest_ms;
	int64_t since_ms;
	int64_t end_ms;
	int silent;

	/* Only a standing connection that is not being dropped can be silent. */
	*until_ms = INT64_MAX;
	if (server->stopping != 0 || server->object == NULL || server->lost != 0)
		return 0;

	/* A silence that was seen holds until something arrives. */
	silent = server_still_silent(server);
	if (silent != 0)
		return 1;

	/* The oldest call that is not a change is what is waited for. */
	oldest_ms = INT64_MAX;
	for (turn = server->turns; turn != NULL; turn = turn->next) {
		if (turn->generation != server->generation || turn->patient != 0)
			continue;

		/* Keeps the oldest call. */
		if (turn->started_ms < oldest_ms)
			oldest_ms = turn->started_ms;
	}

	/* Nothing waited for is nothing to be silent about. */
	if (oldest_ms == INT64_MAX)
		return 0;

	/* The count is read before the time, so that news in between ends the silence. */
	count = atomic_load(&server->heard_count);
	since_ms = (int64_t)atomic_load(&server->heard_ms);
	if (oldest_ms > since_ms)
		since_ms = oldest_ms;

	/* A silence begins that long after the last word. */
	end_ms = server_after_ms(since_ms, server->options.silence_ms);

	/* Not silent yet: tells when it will be. */
	if (now_ms < end_ms) {
		*until_ms = end_ms;
		return 0;
	}

	server->silent = 1;
	server->silent_mark = count;

	/* Succeeded: the server is silent. */
	return 1;
}
