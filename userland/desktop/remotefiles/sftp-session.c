/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One SFTP session over a link (sftp-session.h).
 *
 * The link's engine is the pair of the SSH engine and the SFTP client.  What
 * the SFTP client wants to send is moved into the session channel before the
 * SSH engine's output is taken, and the channel's data is given to the SFTP
 * client; the channel's window is given back only once all of a piece was
 * taken, so a slow reader stops the server.
 *
 * The sign-in's questions of the engine (the host key, a password, a
 * passphrase) and the server's version are passed to the opening thread one
 * at a time.  When the session ends before or after that, the reason is kept
 * and the link ends with the errno the caller should see.
 */

#include "userland/desktop/remotefiles/sftp-session.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/ssh/ssh-transport.h"

/* The server's silence after which a keepalive goes, in seconds, and how many may go unanswered. */
#define SFTP_ALIVE_INTERVAL	15U
#define SFTP_ALIVE_COUNT	2U

/* The most bytes of the server's error output kept, to say why the subsystem ended. */
#define SFTP_ERRORS_MAX		200U

/* The longest reason kept, with its NUL: the size of call->detail. */
#define SFTP_DETAIL_MAX		256U

/*
 * One caller waiting for the number of requests under way to drop.  Each has
 * its own wait, because a wait has one waiter.
 */
struct sftp_room_waiter {
	struct rf_wait wait;
	struct sftp_room_waiter *next;
};

/*
 * One session.  Everything is used with the link's lock held, except ssh and
 * client before the link exists and after it is closed.  asks holds the
 * requests the server has not answered; signing is what the opening thread
 * waits on for told.  ended says that the engine told why the connection
 * ended, with end_error and end_detail.
 */
struct rf_sftp {
	struct ssh_engine *ssh;
	struct sftp_client *client;
	struct rf_link *link;
	struct rf_sftp_ask *asks;
	struct sftp_room_waiter *room_waiters;
	struct rf_wait signing;
	struct rf_sftp_event_told told;
	int ready;
	int ended;
	int end_error;
	char end_detail[SFTP_DETAIL_MAX];
	uint8_t errors[SFTP_ERRORS_MAX];
	size_t errors_size;
};

static int sftp_input(void *engine, const uint8_t *bytes, size_t size, size_t *taken);
static const uint8_t *sftp_output(void *engine, size_t *size);
static void sftp_written(void *engine, size_t size);
static void sftp_tick(void *engine, int64_t now_ms, int64_t *wake_ms);
static int sftp_events(void *engine, struct rf_link *link);
static void sftp_tell(struct rf_sftp *sftp, enum rf_sftp_event told, const struct ssh_engine_event *event);
static int sftp_data(struct rf_sftp *sftp, const struct ssh_engine_event *event);
static int sftp_replies(struct rf_sftp *sftp, unsigned *handled);
static struct rf_sftp_ask *sftp_take_ask(struct rf_sftp *sftp, uint32_t id);
static void sftp_error_output(struct rf_sftp *sftp, const struct ssh_engine_event *event);
static int sftp_exit(struct rf_sftp *sftp, const struct ssh_engine_event *event);
static int sftp_closed(struct rf_sftp *sftp, const struct ssh_engine_event *event);
static int sftp_end(struct rf_sftp *sftp, int error, const char *prefix, const uint8_t *text, size_t size);
static void sftp_safe_text(char *out, size_t capacity, const uint8_t *text, size_t size);
static size_t sftp_utf8_length(const uint8_t *text, size_t size);
static void sftp_room_wake(struct rf_sftp *sftp);
static void sftp_ask_free(struct rf_sftp_ask *ask);
static uint64_t sftp_now_ms(void);

/* The link's view of a session. */
static const struct rf_engine sftp_engine = {
	sftp_input,
	sftp_output,
	sftp_written,
	sftp_tick,
	sftp_events
};

/*
 * Starts a session on a connected socket.
 */
int
rf_sftp_open(
	int descriptor,
	const struct rf_sftp_options *options,
	struct rf_sftp **sftp)
{
	struct ssh_engine_options engine_options;
	struct rf_sftp *made;
	int error;

	/* Nothing is made yet. */
	*sftp = NULL;

	/* Allocates the session. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* The sftp subsystem on a session without a terminal, with keepalives. */
	memset(&engine_options, 0, sizeof(engine_options));
	engine_options.user = options->user;
	engine_options.identities = options->identities;
	engine_options.identity_count = options->identity_count;
	engine_options.pubkey = options->pubkey;
	engine_options.password = options->password;
	engine_options.session = 1;
	engine_options.subsystem = 1;
	engine_options.command = (const uint8_t *)"sftp";
	engine_options.command_size = 4;
	engine_options.alive_interval = SFTP_ALIVE_INTERVAL;
	engine_options.alive_count = SFTP_ALIVE_COUNT;
	engine_options.now_ms = sftp_now_ms();

	/* Makes the SSH engine, which copies the options and the keys. */
	error = ssh_engine_open(&engine_options, &made->ssh);
	if (error != 0)
		goto failed;

	/* Makes the SFTP client, which queues its greeting. */
	error = sftp_client_open(&made->client);
	if (error != 0)
		goto failed;

	/* Makes what the opening thread waits on. */
	error = rf_wait_begin(&made->signing);
	if (error != 0)
		goto failed;

	/* The link takes the socket, also when it cannot be started. */
	error = rf_link_open(descriptor, &sftp_engine, made, &made->link);
	if (error != 0) {
		rf_wait_end(&made->signing);
		descriptor = -1;
		goto failed;
	}

	/* Succeeded: the caller signs in. */
	*sftp = made;
	return 0;

failed:
	/* Lets go of what was made. */
	if (descriptor >= 0)
		(void)close(descriptor);
	sftp_client_close(made->client);
	ssh_engine_close(made->ssh);
	free(made);

	/* Reports why there is no session. */
	return error;
}

/*
 * Ends the connection so that everybody who waits returns.
 */
void
rf_sftp_stop(
	struct rf_sftp *sftp)
{
	/* The link does the waking. */
	rf_link_stop(sftp->link);
}

/*
 * Says goodbye, stops the link and frees the session.
 */
void
rf_sftp_close(
	struct rf_sftp *sftp)
{
	struct rf_sftp_ask *ask;

	/* A session that was never made has nothing to close. */
	if (sftp == NULL)
		return;

	/* Queues the disconnect, which the link sends as it stops. */
	rf_link_lock(sftp->link);

	ssh_engine_disconnect(sftp->ssh, "closed");

	rf_link_unlock(sftp->link);

	/* Stops the thread; after this nothing but this thread uses the session. */
	rf_link_stop(sftp->link);
	rf_link_close(sftp->link);

	/* The requests nobody answered. */
	while (sftp->asks != NULL) {
		ask = sftp->asks;
		sftp->asks = ask->next;
		sftp_ask_free(ask);
	}

	/* The client, the engine, which wipes its secrets, and the session. */
	sftp_client_close(sftp->client);
	ssh_engine_close(sftp->ssh);
	rf_wait_end(&sftp->signing);
	free(sftp);
}

/*
 * Tells why the connection ended.
 */
int
rf_sftp_state(
	struct rf_sftp *sftp)
{
	/* The link keeps the reason. */
	return rf_link_state(sftp->link);
}

/*
 * Gives the link of a session.
 */
struct rf_link *
rf_sftp_link(
	struct rf_sftp *sftp)
{
	/* Succeeded: the caller locks it to use the client. */
	return sftp->link;
}

/*
 * Gives the SFTP client of a session.
 */
struct sftp_client *
rf_sftp_client(
	struct rf_sftp *sftp)
{
	/* Succeeded: it is used with the link's lock held. */
	return sftp->client;
}

/*
 * Waits for the next step of the sign-in.
 */
int
rf_sftp_next(
	struct rf_sftp *sftp,
	struct rf_call *call,
	struct rf_sftp_event_told *told)
{
	int error;

	/* Nothing is told yet. */
	memset(told, 0, sizeof(*told));

	/* Waits for the engine to say what comes next. */
	rf_link_lock(sftp->link);

	error = rf_link_wait(sftp->link, &sftp->signing, call);
	if (error == 0) {
		*told = sftp->told;
		sftp->signing.done = 0;
	} else if (error == ENOTCONN && sftp->ended != 0) {
		error = sftp->end_error;
		(void)snprintf(call->detail, sizeof(call->detail), "%s", sftp->end_detail);
	} else if (error == ENOTCONN) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "connection lost");
	}

	rf_link_unlock(sftp->link);

	/* Succeeded or not: what the wait ended with. */
	return error;
}

/*
 * Accepts or refuses the server's host key.
 */
int
rf_sftp_host_answer(
	struct rf_sftp *sftp,
	int accept)
{
	int error;

	/* Answers and wakes the link, which sends what follows. */
	rf_link_lock(sftp->link);

	error = ssh_engine_host_answer(sftp->ssh, accept);
	rf_link_send(sftp->link);

	rf_link_unlock(sftp->link);

	/* Succeeded or not: what the engine said. */
	return error;
}

/*
 * Gives a password, or NULL to give up the passwords.
 */
int
rf_sftp_password(
	struct rf_sftp *sftp,
	const char *password)
{
	int error;

	/* Answers and wakes the link, which sends it. */
	rf_link_lock(sftp->link);

	error = ssh_engine_password(sftp->ssh, password);
	rf_link_send(sftp->link);

	rf_link_unlock(sftp->link);

	/* Succeeded or not: what the engine said. */
	return error;
}

/*
 * Gives the passphrase of a key file.
 */
int
rf_sftp_passphrase(
	struct rf_sftp *sftp,
	unsigned identity,
	const char *passphrase)
{
	int error;

	/* Answers and wakes the link, which takes what follows. */
	rf_link_lock(sftp->link);

	error = ssh_engine_passphrase(sftp->ssh, identity, passphrase);
	rf_link_send(sftp->link);

	rf_link_unlock(sftp->link);

	/* Succeeded or not: EACCES means the file did not open and is asked for again. */
	return error;
}

/*
 * Makes a request to queue.
 */
int
rf_sftp_ask_new(
	struct rf_sftp *sftp,
	size_t size,
	int (*reply)(struct rf_sftp_ask *, const struct sftp_client_reply *),
	struct rf_sftp_ask **ask)
{
	struct rf_sftp_ask *made;
	int error;

	/* Nothing is made yet. */
	*ask = NULL;

	/* Allocates the maker's struct, which starts with the request. */
	made = calloc(1, size);
	if (made == NULL)
		return ENOMEM;

	/* Makes what the caller waits on. */
	error = rf_wait_begin(&made->wait);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Fills it. */
	made->reply = reply;
	made->sftp = sftp;

	/* Succeeded: the caller queues a request with it. */
	*ask = made;
	return 0;
}

/*
 * Waits until one more request may be queued.
 */
int
rf_sftp_room(
	struct rf_sftp *sftp,
	struct rf_call *call)
{
	struct sftp_room_waiter waiter;
	struct sftp_room_waiter **slot;
	unsigned room;
	int error;

	/* Each answer makes room, and another caller may take it first. */
	for (;;) {
		room = sftp_client_room(sftp->client);
		if (room != 0)
			break;

		/* Waits for an answer. */
		error = rf_wait_begin(&waiter.wait);
		if (error != 0)
			return error;
		waiter.next = sftp->room_waiters;
		sftp->room_waiters = &waiter;
		error = rf_link_wait(sftp->link, &waiter.wait, call);

		/* Takes this waiter out of the list again. */
		for (slot = &sftp->room_waiters; *slot != NULL; slot = &(*slot)->next) {
			if (*slot == &waiter) {
				*slot = waiter.next;
				break;
			}
		}
		rf_wait_end(&waiter.wait);
		if (error != 0)
			return error;
	}

	/* Succeeded: a request may be queued while the lock is held. */
	return 0;
}

/*
 * Records a queued request and sends it.
 */
void
rf_sftp_ask_queued(
	struct rf_sftp_ask *ask)
{
	struct rf_sftp *sftp;

	/* The answer is matched by the id the client gave. */
	sftp = ask->sftp;
	ask->next = sftp->asks;
	sftp->asks = ask;

	/* Sends it without waiting. */
	rf_link_send(sftp->link);
}

/*
 * Waits for the answer of a request.
 */
int
rf_sftp_ask_wait(
	struct rf_sftp_ask *ask,
	struct rf_call *call)
{
	int error;

	/* The reply finishes the wait with its value. */
	error = rf_link_wait(ask->sftp->link, &ask->wait, call);

	/* Succeeded or not: the reply's value or why there is none. */
	return error;
}

/*
 * Lets go of a request the caller is done with.
 */
void
rf_sftp_ask_leave(
	struct rf_sftp_ask *ask)
{
	struct rf_sftp_ask *queued;

	/* An unanswered request that was sent stays until the server answers it. */
	if (ask->wait.done == 0) {
		for (queued = ask->sftp->asks; queued != NULL; queued = queued->next) {
			if (queued == ask) {
				ask->left = 1;
				return;
			}
		}
	}

	/* Answered, or never queued. */
	sftp_ask_free(ask);
}

/* Gives received bytes to the SSH engine. */
static int
sftp_input(
	void *engine,
	const uint8_t *bytes,
	size_t size,
	size_t *taken)
{
	struct rf_sftp *sftp;
	int error;

	/* The engine says how many it took. */
	sftp = engine;
	error = ssh_engine_input(sftp->ssh, bytes, size, taken);
	if (error != 0)
		return error;

	/* Succeeded: the events come next. */
	return 0;
}

/* Moves the SFTP client's requests into the channel and gives the engine's output. */
static const uint8_t *
sftp_output(
	void *engine,
	size_t *size)
{
	struct rf_sftp *sftp;
	const uint8_t *bytes;
	size_t pending;
	size_t written;
	int error;

	/* As much as the server's window and the engine's output take. */
	sftp = engine;
	for (;;) {
		bytes = sftp_client_output(sftp->client, &pending);
		if (bytes == NULL || pending == 0)
			break;
		written = 0;
		error = ssh_engine_write(sftp->ssh, bytes, pending, &written);
		if (error != 0 || written == 0)
			break;
		sftp_client_written(sftp->client, written);
	}

	/* Succeeded: what the socket should get. */
	return ssh_engine_output(sftp->ssh, size);
}

/* Drops the bytes the socket took. */
static void
sftp_written(
	void *engine,
	size_t size)
{
	struct rf_sftp *sftp;

	/* The engine keeps the rest. */
	sftp = engine;
	ssh_engine_written(sftp->ssh, size);
}

/* Gives the engine the time, which sends keepalives and re-exchanges. */
static void
sftp_tick(
	void *engine,
	int64_t now_ms,
	int64_t *wake_ms)
{
	struct rf_sftp *sftp;
	uint64_t wake;

	/* The engine names the latest time to call again. */
	sftp = engine;
	wake = (uint64_t)*wake_ms;
	(void)ssh_engine_tick(sftp->ssh, (uint64_t)now_ms, &wake);
	*wake_ms = (int64_t)wake;
}

/* Takes the engine's events; an errno says that the session is over. */
static int
sftp_events(
	void *engine,
	struct rf_link *link)
{
	struct rf_sftp *sftp;
	struct ssh_engine_event event;
	int error;

	/* The sftp session needs nothing of the link: the waits are finished here. */
	(void)link;
	sftp = engine;

	/* Takes every event there is. */
	for (;;) {
		error = ssh_engine_next(sftp->ssh, &event);
		if (error == EAGAIN)
			break;
		if (error != 0)
			return error;

		/* Acts on what happened. */
		switch (event.kind) {
		case SSH_ENGINE_HOST_KEY:
			sftp_tell(sftp, RF_SFTP_HOST_KEY, &event);
			break;
		case SSH_ENGINE_PASSWORD:
			sftp_tell(sftp, RF_SFTP_PASSWORD, &event);
			break;
		case SSH_ENGINE_PASSPHRASE:
			sftp_tell(sftp, RF_SFTP_PASSPHRASE, &event);
			break;
		case SSH_ENGINE_DATA:
			/* The output is SFTP; the error output says why the server program failed. */
			if (event.stream != 0) {
				sftp_error_output(sftp, &event);
				break;
			}
			error = sftp_data(sftp, &event);
			if (error != 0)
				return error;
			break;
		case SSH_ENGINE_EXIT:
			error = sftp_exit(sftp, &event);
			return error;
		case SSH_ENGINE_CLOSED:
			error = sftp_closed(sftp, &event);
			return error;
		default:
			/* The banner, the login and the start of the subsystem need nothing. */
			break;
		}
	}

	/* Succeeded: the session goes on. */
	return 0;
}

/* Passes a question of the engine to the opening thread. */
static void
sftp_tell(
	struct rf_sftp *sftp,
	enum rf_sftp_event told,
	const struct ssh_engine_event *event)
{
	/* Copies what the answer needs. */
	memset(&sftp->told, 0, sizeof(sftp->told));
	sftp->told.event = told;
	sftp->told.tries = event->tries;
	sftp->told.identity = event->identity;
	if (event->bytes != NULL && event->size <= sizeof(sftp->told.key)) {
		memcpy(sftp->told.key, event->bytes, event->size);
		sftp->told.key_size = event->size;
	}

	/* Wakes the opening thread. */
	rf_wait_finish(&sftp->signing, 0);
}

/* Gives the channel's data to the SFTP client and takes the answers. */
static int
sftp_data(
	struct rf_sftp *sftp,
	const struct ssh_engine_event *event)
{
	size_t offset;
	size_t taken;
	unsigned handled;
	int error;

	/* The client takes a piece when its input has room, which taking answers makes. */
	offset = 0;
	while (offset < event->size) {
		taken = 0;
		error = sftp_client_input(sftp->client, event->bytes + offset, event->size - offset, &taken);
		if (error != 0)
			return sftp_end(sftp, ENOTCONN, "sftp: out of memory", NULL, 0);
		offset += taken;

		/* Takes every whole answer. */
		handled = 0;
		error = sftp_replies(sftp, &handled);
		if (error != 0)
			return sftp_end(sftp, ENOTCONN, "sftp: the server broke the protocol", NULL, 0);

		/* No room and no answer would loop for ever. */
		if (taken == 0 && handled == 0)
			return sftp_end(sftp, ENOTCONN, "sftp: the server broke the protocol", NULL, 0);
	}

	/* The server may send as much again. */
	ssh_engine_consumed(sftp->ssh, event->size);

	/* Succeeded: every byte was taken. */
	return 0;
}

/* Matches each whole answer to its request; 0, or EPROTO when the stream is broken. */
static int
sftp_replies(
	struct rf_sftp *sftp,
	unsigned *handled)
{
	struct sftp_client_reply reply;
	struct rf_sftp_ask *ask;
	int value;
	int error;

	/* Takes answers until only part of one is left. */
	for (;;) {
		error = sftp_client_next(sftp->client, &reply);
		if (error == EAGAIN)
			break;
		if (error != 0)
			return EPROTO;
		(*handled)++;

		/* The server's version ends the sign-in. */
		if (reply.type == SSH_FXP_VERSION) {
			sftp->ready = 1;
			memset(&sftp->told, 0, sizeof(sftp->told));
			sftp->told.event = RF_SFTP_READY;
			rf_wait_finish(&sftp->signing, 0);
			continue;
		}

		/* An answer to nothing cannot be trusted. */
		ask = sftp_take_ask(sftp, reply.id);
		if (ask == NULL)
			return EPROTO;

		/* The reply copies what it needs; a request nobody waits for is let go. */
		value = ask->reply(ask, &reply);
		if (ask->left != 0) {
			sftp_ask_free(ask);
		} else {
			rf_wait_finish(&ask->wait, value);
		}

		/* One fewer is under way. */
		sftp_room_wake(sftp);
	}

	/* Succeeded: what is left is not a whole answer yet. */
	return 0;
}

/* Takes the request with an id out of the list of those under way. */
static struct rf_sftp_ask *
sftp_take_ask(
	struct rf_sftp *sftp,
	uint32_t id)
{
	struct rf_sftp_ask **slot;
	struct rf_sftp_ask *ask;

	/* There are at most as many as the client lets be in flight. */
	for (slot = &sftp->asks; *slot != NULL; slot = &(*slot)->next) {
		if ((*slot)->id == id) {
			ask = *slot;
			*slot = ask->next;
			ask->next = NULL;
			return ask;
		}
	}

	/* Nobody asked. */
	return NULL;
}

/* Keeps the last bytes of the server program's error output. */
static void
sftp_error_output(
	struct rf_sftp *sftp,
	const struct ssh_engine_event *event)
{
	size_t keep;
	size_t drop;

	/* Only the end of a long output fits. */
	keep = event->size;
	if (keep > sizeof(sftp->errors))
		keep = sizeof(sftp->errors);
	if (sftp->errors_size + keep > sizeof(sftp->errors)) {
		drop = sftp->errors_size + keep - sizeof(sftp->errors);
		memmove(sftp->errors, sftp->errors + drop, sftp->errors_size - drop);
		sftp->errors_size -= drop;
	}
	memcpy(sftp->errors + sftp->errors_size, event->bytes + event->size - keep, keep);
	sftp->errors_size += keep;

	/* The window is given back for all of it. */
	ssh_engine_consumed(sftp->ssh, event->size);
}

/* Records why the session channel ended: a missing subsystem before the version, else the end of the connection. */
static int
sftp_exit(
	struct rf_sftp *sftp,
	const struct ssh_engine_event *event)
{
	const uint8_t *text;
	size_t size;
	int error;

	/* Before the version the server has no sftp to offer. */
	error = EOPNOTSUPP;
	if (sftp->ready != 0)
		error = ENOTCONN;

	/* The engine's reason, else the server program's own words. */
	text = (const uint8_t *)event->reason;
	size = strlen(event->reason);
	if (size == 0) {
		text = sftp->errors;
		size = sftp->errors_size;
	}
	if (size == 0) {
		text = (const uint8_t *)"the server ended the sftp session";
		size = strlen("the server ended the sftp session");
	}

	/* Succeeded: the errno the link ends with. */
	return sftp_end(sftp, error, "", text, size);
}

/* Records why the connection ended and gives the errno the caller sees. */
static int
sftp_closed(
	struct rf_sftp *sftp,
	const struct ssh_engine_event *event)
{
	const char *prefix;
	int error;

	/* What the engine's end means for the caller. */
	prefix = "";
	error = ENOTCONN;
	if (event->error == EACCES) {
		/* Nothing let the user in; a refused password says so. */
		error = EPERM;
		prefix = "method: ";
		if (event->tries != 0)
			prefix = "password: ";
	} else if (event->code == SSH_DISCONNECT_KEY_EXCHANGE_FAILED ||
		   event->code == SSH_DISCONNECT_PROTOCOL_VERSION_NOT_SUPPORTED) {
		error = EPROTONOSUPPORT;
	} else if (event->error == ECONNREFUSED) {
		error = EOPNOTSUPP;
	} else if (event->error == ETIMEDOUT) {
		error = ETIMEDOUT;
	}

	/* Succeeded: the errno the link ends with. */
	return sftp_end(sftp, error, prefix, (const uint8_t *)event->reason, strlen(event->reason));
}

/* Keeps the first reason the session ended, with a prefix for the app, and returns the errno. */
static int
sftp_end(
	struct rf_sftp *sftp,
	int error,
	const char *prefix,
	const uint8_t *text,
	size_t size)
{
	size_t length;

	/* A session ends once. */
	if (sftp->ended != 0)
		return sftp->end_error;

	/* The prefix, then the words made safe to show. */
	(void)snprintf(sftp->end_detail, sizeof(sftp->end_detail), "%s", prefix);
	length = strlen(sftp->end_detail);
	if (text != NULL)
		sftp_safe_text(sftp->end_detail + length, sizeof(sftp->end_detail) - length, text, size);
	sftp->end_error = error;
	sftp->ended = 1;

	/* Succeeded: the errno. */
	return error;
}

/*
 * Copies server text as UTF-8 that fits: whole characters only, control
 * characters as a space and bytes that are not UTF-8 as '?'.
 */
static void
sftp_safe_text(
	char *out,
	size_t capacity,
	const uint8_t *text,
	size_t size)
{
	size_t offset;
	size_t used;
	size_t length;

	/* Copies a character at a time while the whole of it fits with the NUL. */
	offset = 0;
	used = 0;
	while (offset < size) {
		length = sftp_utf8_length(text + offset, size - offset);
		if (length == 0) {
			if (used + 1 >= capacity)
				break;
			out[used] = '?';
			used++;
			offset++;
			continue;
		}
		if (used + length >= capacity)
			break;
		memcpy(out + used, text + offset, length);
		if (length == 1 && (text[offset] < 0x20U || text[offset] == 0x7fU))
			out[used] = ' ';
		used += length;
		offset += length;
	}
	out[used] = '\0';
}

/* Gives the length of the UTF-8 character at the start of text, 0 when it is not one. */
static size_t
sftp_utf8_length(
	const uint8_t *text,
	size_t size)
{
	size_t length;
	size_t index;
	uint8_t first;

	/* The first byte says how many follow. */
	first = text[0];
	if (first < 0x80U)
		return 1;
	if (first >= 0xc2U && first <= 0xdfU) {
		length = 2;
	} else if (first >= 0xe0U && first <= 0xefU) {
		length = 3;
	} else if (first >= 0xf0U && first <= 0xf4U) {
		length = 4;
	} else {
		return 0;
	}
	if (length > size)
		return 0;

	/* Each following byte is 10xxxxxx. */
	for (index = 1; index < length; index++) {
		if ((text[index] & 0xc0U) != 0x80U)
			return 0;
	}

	/* The forms that are too long, a surrogate or past the last character are refused. */
	if (first == 0xe0U && text[1] < 0xa0U)
		return 0;
	if (first == 0xedU && text[1] > 0x9fU)
		return 0;
	if (first == 0xf0U && text[1] < 0x90U)
		return 0;
	if (first == 0xf4U && text[1] > 0x8fU)
		return 0;

	/* Succeeded: a whole character. */
	return length;
}

/* Wakes everybody who waits for room; each looks again. */
static void
sftp_room_wake(
	struct rf_sftp *sftp)
{
	struct sftp_room_waiter *waiter;

	/* Each removes itself once it wakes. */
	for (waiter = sftp->room_waiters; waiter != NULL; waiter = waiter->next)
		rf_wait_finish(&waiter->wait, 0);
}

/* Frees a request and what its maker put behind it. */
static void
sftp_ask_free(
	struct rf_sftp_ask *ask)
{
	/* The maker's own things first. */
	if (ask->release != NULL)
		ask->release(ask);
	rf_wait_end(&ask->wait);
	free(ask);
}

/* Reads the monotonic clock in milliseconds. */
static uint64_t
sftp_now_ms(
	void)
{
	struct timespec now;
	uint64_t now_ms;
	int status;

	/* Reads the clock that never goes back, the one the link's time comes from. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Counts in 64 bits. */
	now_ms = (uint64_t)now.tv_sec * 1000U;
	now_ms += (uint64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}
