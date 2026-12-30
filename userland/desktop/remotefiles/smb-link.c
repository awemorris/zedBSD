/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One SMB connection over a link (smb-link.h).
 *
 * The link's engine is the SMB client.  Why the connection ended is kept
 * here, as the link only keeps an errno.  A server that says nothing for 15
 * seconds gets an ECHO, and one that then says nothing for 30 seconds more
 * ends the connection; before the sign-in ends only the open's deadline
 * counts.  A handle nobody waits for is closed as soon as a request may be
 * queued again.
 */

#include "userland/desktop/remotefiles/smb-link.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Divides every time of the connection; a test build shortens them. */
#ifndef RF_TIME_DIV
#define RF_TIME_DIV		1LL
#endif

/* The silence after which an ECHO goes, and after which the connection is over. */
#define SMB_ECHO_AFTER_MS	(15000LL / RF_TIME_DIV)
#define SMB_ECHO_WAIT_MS	(30000LL / RF_TIME_DIV)

/* How soon an ECHO that could not be queued is tried again. */
#define SMB_ECHO_RETRY_MS	100

/* The longest reason kept, with its NUL: the size of call->detail. */
#define SMB_DETAIL_MAX		256U

/*
 * One caller waiting for room to queue a request.  Each has its own wait,
 * because a wait has one waiter; it lives on the caller's stack.
 */
struct smb_again_waiter {
	struct rf_wait wait;
	struct smb_again_waiter *next;
};

/* One handle that waits for room to be closed. */
struct smb_drop {
	struct smb_handle handle;
	struct smb_drop *next;
};

/*
 * One connection.  Everything is used with the link's lock held, except
 * client and link before the thread exists and after it is gone.  asks holds
 * the requests the server has not answered; signing is what the opening
 * thread waits on.  end_error is why the connection ended when the engine
 * told it, with end_detail.
 */
struct rf_smb {
	struct smb_client *client;
	struct rf_link *link;
	struct rf_smb_ask *asks;
	struct smb_again_waiter *again_waiters;
	struct smb_drop *drops;
	struct rf_wait signing;
	int ready;
	int progressed;		/* something was sent or answered since the waiters for room were woken */
	int heard;		/* bytes came since the last tick */
	int64_t heard_ms;
	uint32_t echo_id;	/* 0: no ECHO is unanswered */
	int64_t echo_ms;
	int silent;		/* the ECHO was never answered */
	int peer_closed;
	int end_error;
	char end_detail[SMB_DETAIL_MAX];
};

static int smb_input(void *engine, const uint8_t *bytes, size_t size, size_t *taken);
static const uint8_t *smb_output(void *engine, size_t *size);
static void smb_written(void *engine, size_t size);
static void smb_tick(void *engine, int64_t now_ms, int64_t *wake_ms);
static int smb_events(void *engine, struct rf_link *link);
static void smb_reply(struct rf_smb *smb, const struct smb_client_reply *reply);
static int smb_failed(struct rf_smb *smb, int error);
static void smb_end_note(struct rf_smb *smb, int error, const char *detail);
static struct rf_smb_ask *smb_take_ask(struct rf_smb *smb, uint32_t id);
static void smb_drops_send(struct rf_smb *smb);
static void smb_wake_again(struct rf_smb *smb);
static void smb_ask_free(struct rf_smb_ask *ask);

/* The link's view of a connection. */
static const struct rf_engine smb_engine = {
	smb_input,
	smb_output,
	smb_written,
	smb_tick,
	smb_events
};

/*
 * Starts a connection on a connected socket; the SMB client's first request
 * is sent at once.
 */
int
rf_smb_open(
	int descriptor,
	const struct smb_client_options *options,
	struct rf_smb **smb)
{
	struct rf_smb *made;
	int error;

	/* Nothing is made yet. */
	*smb = NULL;

	/* Allocates the connection. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* Makes the SMB client, which queues NEGOTIATE. */
	error = smb_client_open(options, &made->client);
	if (error != 0)
		goto failed;

	/* Makes what the opening thread waits on. */
	error = rf_wait_begin(&made->signing);
	if (error != 0)
		goto failed;

	/* The link takes the socket, also when it cannot be started. */
	error = rf_link_open(descriptor, &smb_engine, made, &made->link);
	if (error != 0) {
		rf_wait_end(&made->signing);
		descriptor = -1;
		goto failed;
	}

	/* Succeeded: the caller waits for the sign-in. */
	*smb = made;
	return 0;

failed:
	/* Lets go of what was made. */
	if (descriptor >= 0)
		(void)close(descriptor);
	smb_client_close(made->client);
	free(made);

	/* Reports why there is no connection. */
	return error;
}

/*
 * Waits for the end of the sign-in.
 */
int
rf_smb_ready(
	struct rf_smb *smb,
	struct rf_call *call)
{
	int error;

	/* Waits for the engine to say the session is set up. */
	rf_link_lock(smb->link);

	error = rf_link_wait(smb->link, &smb->signing, call);
	if (error == ENOTCONN && smb->end_error != 0) {
		/* The engine told why. */
		error = smb->end_error;
		(void)snprintf(call->detail, sizeof(call->detail), "%s", smb->end_detail);
	} else if (error == ENOTCONN && smb->peer_closed != 0) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "the server closed the connection");
	} else if (error == ENOTCONN) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "connection lost");
	} else if (error == ETIMEDOUT) {
		(void)snprintf(call->detail, sizeof(call->detail), "%s", "the server does not answer");
	}

	rf_link_unlock(smb->link);

	/* Succeeded or not: whether the session is set up. */
	return error;
}

/*
 * Ends the connection so that everybody who waits returns.
 */
void
rf_smb_stop(
	struct rf_smb *smb)
{
	/* The link does the waking. */
	rf_link_stop(smb->link);
}

/*
 * Stops the link and frees the connection with what is left of its requests.
 */
void
rf_smb_close(
	struct rf_smb *smb)
{
	struct rf_smb_ask *ask;
	struct smb_drop *drop;

	/* A connection that was never made has nothing to close. */
	if (smb == NULL)
		return;

	/* Stops the thread; after this only this thread uses the connection. */
	rf_link_close(smb->link);

	/* The requests nobody answered. */
	while (smb->asks != NULL) {
		ask = smb->asks;
		smb->asks = ask->next;
		smb_ask_free(ask);
	}

	/* The handles never closed; the server closes them with the connection. */
	while (smb->drops != NULL) {
		drop = smb->drops;
		smb->drops = drop->next;
		free(drop);
	}

	/* The client, which wipes its secrets, and the connection. */
	smb_client_close(smb->client);
	rf_wait_end(&smb->signing);
	free(smb);
}

/*
 * Tells why the connection ended.
 */
int
rf_smb_state(
	struct rf_smb *smb)
{
	/* The link keeps the reason. */
	return rf_link_state(smb->link);
}

/*
 * Takes the lock of a connection.
 */
void
rf_smb_lock(
	struct rf_smb *smb)
{
	/* The client and the requests are the caller's until it unlocks. */
	rf_link_lock(smb->link);
}

/*
 * Lets the lock of a connection go.
 */
void
rf_smb_unlock(
	struct rf_smb *smb)
{
	/* The thread may use the client again. */
	rf_link_unlock(smb->link);
}

/*
 * Gives the SMB client of a connection.
 */
struct smb_client *
rf_smb_client(
	struct rf_smb *smb)
{
	/* Succeeded: it is used with the lock held. */
	return smb->client;
}

/*
 * Makes a request to queue.
 */
int
rf_smb_ask_new(
	struct rf_smb *smb,
	size_t size,
	int (*reply)(struct rf_smb_ask *, const struct smb_client_reply *),
	struct rf_smb_ask **ask)
{
	struct rf_smb_ask *made;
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
	made->smb = smb;

	/* Succeeded: the caller queues a request with it. */
	*ask = made;
	return 0;
}

/*
 * Waits until something was sent or answered, which may make room.
 */
int
rf_smb_again(
	struct rf_smb *smb,
	struct rf_call *call)
{
	struct smb_again_waiter waiter;
	struct smb_again_waiter **slot;
	int error;

	/* Puts a waiter of its own on the list. */
	error = rf_wait_begin(&waiter.wait);
	if (error != 0)
		return error;
	waiter.next = smb->again_waiters;
	smb->again_waiters = &waiter;

	/* Sends what is queued and sleeps. */
	error = rf_link_wait(smb->link, &waiter.wait, call);

	/* Takes this waiter out of the list again. */
	for (slot = &smb->again_waiters; *slot != NULL; slot = &(*slot)->next) {
		if (*slot == &waiter) {
			*slot = waiter.next;
			break;
		}
	}

	rf_wait_end(&waiter.wait);
	if (error != 0)
		return error;

	/* Succeeded: the caller tries to queue once more. */
	return 0;
}

/*
 * Records a queued request and sends it.
 */
void
rf_smb_ask_queued(
	struct rf_smb_ask *ask)
{
	struct rf_smb *smb;

	/* The answer is matched by the id the client gave. */
	smb = ask->smb;
	ask->queued = 1;
	ask->next = smb->asks;
	smb->asks = ask;

	/* Sends it without waiting. */
	rf_link_send(smb->link);
}

/*
 * Waits for the answer of a request.
 */
int
rf_smb_ask_wait(
	struct rf_smb_ask *ask,
	struct rf_call *call)
{
	int error;

	/* The reply finishes the wait with its value. */
	error = rf_link_wait(ask->smb->link, &ask->wait, call);

	/* An answer that came as the time ran out counts: dropping it would leak a handle. */
	if (ask->wait.done != 0)
		error = ask->wait.error;

	/* Succeeded or not: the reply's value or why there is none. */
	return error;
}

/*
 * Lets go of a request the caller is done with.
 */
void
rf_smb_ask_leave(
	struct rf_smb_ask *ask)
{
	struct rf_smb *smb;
	struct rf_smb_ask *found;

	/* An unanswered request that was sent. */
	smb = ask->smb;
	if (ask->wait.done == 0 && ask->queued != 0) {
		/* A tree's answer still comes and is taken then. */
		if (ask->tree != 0) {
			ask->left = 1;
			return;
		}

		/* Another one is given up; the engine closes what it opens. */
		found = smb_take_ask(smb, ask->id);
		if (found != NULL) {
			smb_client_abandon(smb->client, ask->id);
			rf_link_send(smb->link);
		}
	}

	/* Answered, given up, or never queued. */
	smb_ask_free(ask);
}

/*
 * Closes a handle without waiting for the answer.
 */
void
rf_smb_drop(
	struct rf_smb *smb,
	const struct smb_handle *handle)
{
	struct smb_drop *drop;

	/* Without memory the handle stays open until the connection ends. */
	drop = calloc(1, sizeof(*drop));
	if (drop == NULL)
		return;

	/* Keeps it until there is room. */
	drop->handle = *handle;
	drop->next = smb->drops;
	smb->drops = drop;

	/* It may go at once. */
	smb_drops_send(smb);
}

/* Gives received bytes to the SMB client; size 0 is the connection's end. */
static int
smb_input(
	void *engine,
	const uint8_t *bytes,
	size_t size,
	size_t *taken)
{
	struct rf_smb *smb;

	/* The end is kept as a reason of its own; the client does not know it. */
	smb = engine;
	*taken = 0;
	if (size == 0) {
		smb->peer_closed = 1;
		return 0;
	}

	/* A failure is told by smb_client_next, after the answers that came before it. */
	(void)smb_client_input(smb->client, bytes, size, taken);
	smb->heard = 1;
	smb->progressed = 1;

	/* Succeeded: the events come next. */
	return 0;
}

/* Gives the client's bytes to send. */
static const uint8_t *
smb_output(
	void *engine,
	size_t *size)
{
	struct rf_smb *smb;

	/* Succeeded: what the socket should get. */
	smb = engine;
	return smb_client_output(smb->client, size);
}

/* Drops the bytes the socket took, which may make room. */
static void
smb_written(
	void *engine,
	size_t size)
{
	struct rf_smb *smb;

	/* The client keeps the rest; whoever waits for room looks again. */
	smb = engine;
	smb_client_written(smb->client, size);
	smb_wake_again(smb);
}

/* Sends an ECHO to a silent server and gives up on one that does not answer it. */
static void
smb_tick(
	void *engine,
	int64_t now_ms,
	int64_t *wake_ms)
{
	struct rf_smb *smb;
	int64_t due_ms;
	uint32_t id;
	int error;

	/* Records when the server was last heard. */
	smb = engine;
	if (smb->heard != 0 || smb->heard_ms == 0) {
		smb->heard = 0;
		smb->heard_ms = now_ms;
	}

	/* Before the session the open's deadline counts. */
	if (smb->ready == 0)
		return;

	/* One ECHO at a time: unanswered, it decides; else it goes after the silence. */
	if (smb->echo_id != 0) {
		due_ms = smb->echo_ms;
		if (smb->heard_ms > due_ms)
			due_ms = smb->heard_ms;
		due_ms += SMB_ECHO_WAIT_MS;
		if (now_ms >= due_ms) {
			smb->silent = 1;
			return;
		}
	} else {
		due_ms = smb->heard_ms + SMB_ECHO_AFTER_MS;
		if (now_ms >= due_ms) {
			id = 0;
			error = smb_client_echo(smb->client, &id);
			if (error == 0) {
				smb->echo_id = id;
				smb->echo_ms = now_ms;
				due_ms = now_ms + SMB_ECHO_WAIT_MS;
			} else {
				due_ms = now_ms + SMB_ECHO_RETRY_MS;
			}
		}
	}

	/* Asks to be called again at the next deadline. */
	if (due_ms < *wake_ms)
		*wake_ms = due_ms;
}

/* Takes the client's answers; an errno says that the connection is over. */
static int
smb_events(
	void *engine,
	struct rf_link *link)
{
	struct rf_smb *smb;
	struct smb_client_reply reply;
	int error;

	/* The waits are finished here, so the link is not needed. */
	(void)link;
	smb = engine;

	/* A server that stopped answering ends the connection. */
	if (smb->silent != 0) {
		smb_end_note(smb, ETIMEDOUT, "the server does not answer");
		return ETIMEDOUT;
	}

	/* Takes every answer there is. */
	for (;;) {
		error = smb_client_next(smb->client, &reply);
		if (error == EAGAIN)
			break;
		if (error != 0)
			return smb_failed(smb, error);

		/* Gives the answer to whoever asked. */
		smb->progressed = 1;
		smb_reply(smb, &reply);
	}

	/* Closes what nobody waits for, then wakes who waits for room. */
	smb_drops_send(smb);
	if (smb->progressed != 0) {
		smb->progressed = 0;
		smb_wake_again(smb);
	}

	/* Succeeded: the connection goes on. */
	return 0;
}

/* Gives one answer to whoever it is for. */
static void
smb_reply(
	struct rf_smb *smb,
	const struct smb_client_reply *reply)
{
	struct rf_smb_ask *ask;
	int value;

	/* The end of the sign-in. */
	if (reply->type == SMB_REPLY_READY) {
		smb->ready = 1;
		rf_wait_finish(&smb->signing, 0);
		return;
	}

	/* The keepalive's answer. */
	if (reply->type == SMB_REPLY_ECHO && reply->id == smb->echo_id) {
		smb->echo_id = 0;
		return;
	}

	/* A request nobody waits for: what it opened is closed. */
	ask = smb_take_ask(smb, reply->id);
	if (ask == NULL) {
		if (reply->has_handle != 0)
			rf_smb_drop(smb, &reply->handle);
		return;
	}

	/* The reply copies what it needs; a request left behind is let go. */
	value = ask->reply(ask, reply);
	if (ask->left != 0) {
		smb_ask_free(ask);
	} else {
		rf_wait_finish(&ask->wait, value);
	}
}

/* Keeps why the client ended the connection and gives the errno the caller sees. */
static int
smb_failed(
	struct rf_smb *smb,
	int error)
{
	struct smb_client_failure failure;
	char number[16];
	char words[SMB_DETAIL_MAX];
	const char *name;
	const char *text;
	int ended;

	/* The status of the failure, by its name or its number. */
	smb_client_failure(smb->client, &failure);
	name = smb_status_name(failure.status);
	if (name == NULL || failure.status == 0) {
		(void)snprintf(number, sizeof(number), "%08x", (unsigned)failure.status);
		name = number;
	}

	/* What the caller sees for each reason. */
	switch (failure.reason) {
	case SMB_FAILURE_LOGIN:
		ended = EPERM;
		text = "password: ";
		break;
	case SMB_FAILURE_GUEST:
		ended = EPERM;
		text = "guest: the server gives only guest access";
		break;
	case SMB_FAILURE_DIALECT:
		ended = EPROTONOSUPPORT;
		text = "no SMB version in common with the server";
		break;
	case SMB_FAILURE_MECHANISM:
		ended = EPROTONOSUPPORT;
		text = "the server does not accept NTLM sign-in";
		break;
	case SMB_FAILURE_ENCRYPTION:
		ended = EPROTONOSUPPORT;
		text = "encryption cannot be agreed with the server";
		break;
	case SMB_FAILURE_PROTOCOL:
		ended = EPROTO;
		text = "the server broke the protocol";
		break;
	case SMB_FAILURE_SIGNATURE:
		ended = EPROTO;
		text = "a signature from the server is wrong";
		break;
	case SMB_FAILURE_DOWNGRADE:
		ended = EPROTO;
		text = "the negotiation was changed on the way";
		break;
	case SMB_FAILURE_MEMORY:
		ended = ENOMEM;
		text = "out of memory";
		break;
	case SMB_FAILURE_ENDED:
		ended = ENOTCONN;
		text = "";
		break;
	default:
		ended = error;
		text = "the connection ended";
		break;
	}

	/* The words, with the status after a sign-in refusal or an end by the server. */
	if (failure.reason == SMB_FAILURE_LOGIN) {
		(void)snprintf(words, sizeof(words), "%s%s", text, name);
		smb_end_note(smb, ended, words);
	} else if (failure.reason == SMB_FAILURE_ENDED) {
		smb_end_note(smb, ended, name);
	} else {
		smb_end_note(smb, ended, text);
	}

	/* Succeeded: the errno the link ends with. */
	return smb->end_error;
}

/* Keeps the first reason the connection ended. */
static void
smb_end_note(
	struct rf_smb *smb,
	int error,
	const char *detail)
{
	/* A connection ends once. */
	if (smb->end_error != 0)
		return;

	/* The errno and the words for it. */
	smb->end_error = error;
	(void)snprintf(smb->end_detail, sizeof(smb->end_detail), "%s", detail);
}

/* Takes the request with an id out of the list of those under way. */
static struct rf_smb_ask *
smb_take_ask(
	struct rf_smb *smb,
	uint32_t id)
{
	struct rf_smb_ask **slot;
	struct rf_smb_ask *ask;

	/* There are at most as many as the client lets be in flight. */
	for (slot = &smb->asks; *slot != NULL; slot = &(*slot)->next) {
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

/* Queues the CLOSEs of the dropped handles as far as there is room. */
static void
smb_drops_send(
	struct rf_smb *smb)
{
	struct smb_drop *drop;
	uint32_t id;
	int sent;
	int error;

	/* Stops at the first one there is no room for; any other answer lets the handle go. */
	sent = 0;
	while (smb->drops != NULL) {
		drop = smb->drops;
		error = smb_client_close_handle(smb->client, &drop->handle, &id);
		if (error == EAGAIN)
			break;
		smb->drops = drop->next;
		free(drop);
		sent = 1;
	}

	/* The link sends what was queued. */
	if (sent != 0)
		rf_link_send(smb->link);
}

/* Wakes everybody who waits for room; each tries again. */
static void
smb_wake_again(
	struct rf_smb *smb)
{
	struct smb_again_waiter *waiter;

	/* Each removes itself once it wakes. */
	for (waiter = smb->again_waiters; waiter != NULL; waiter = waiter->next)
		rf_wait_finish(&waiter->wait, 0);
}

/* Frees a request and what its maker put behind it. */
static void
smb_ask_free(
	struct rf_smb_ask *ask)
{
	/* The maker's own things first. */
	if (ask->release != NULL)
		ask->release(ask);
	rf_wait_end(&ask->wait);
	free(ask);
}
