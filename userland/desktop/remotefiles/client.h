/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The model of the parent of Remote Files as the window and the command see it:
 * the registrations with what is known of them now, the questions that wait for
 * the user, and the requests with their results.  It follows the control socket
 * of the parent and asks for the parent to be started when it is needed
 * (docs/architecture/remote-files.md, "The command").
 *
 * One thread calls every function; notify is called from a thread of the
 * client's own and only wakes the caller, which then calls rf_client_step.
 * Times are CLOCK_MONOTONIC in milliseconds.
 */

#ifndef REMOTEFILES_CLIENT_H
#define REMOTEFILES_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/children.h"
#include "userland/desktop/remotefiles/servers.h"

/* What rf_client_step saw change. */
#define RF_CLIENT_CHANGED_STATE		1U
#define RF_CLIENT_CHANGED_SERVERS	2U	/* the list was read again, also when it did not differ */
#define RF_CLIENT_CHANGED_QUESTIONS	4U
#define RF_CLIENT_CHANGED_RESULTS	8U

/* A server as the windows and the command show it. */
struct rf_client_server {
	struct rf_registration entry;
	struct rf_child_view now;
};

/* A question of a connection that waits for the user. */
struct rf_client_question {
	uint32_t number;
	char id[RF_SERVER_ID_SIZE];	/* "" of a test */
	char name[256];
	enum rf_ask_kind kind;
	char subject[512];
	char detail[256];
	int again;
	int echo;
	int remember;
};

/* Where the parent stands, as far as the client needs it. */
enum rf_client_state {
	RF_CLIENT_OFF,			/* nothing registered and nothing asked for */
	RF_CLIENT_STARTING,
	RF_CLIENT_READY,
	RF_CLIENT_ABSENT		/* it did not start within 15 seconds */
};

struct rf_client;

/* answers: "" to answer the questions of every server, an id for those of one, NULL for none. */
int rf_client_open(const char *name, const char *answers, void (*notify)(void *context), void *context, struct rf_client **client);
void rf_client_close(struct rf_client *client);
int rf_client_answers(struct rf_client *client, const char *answers);	/* as at the open; 0 or EINVAL */
int rf_client_need(struct rf_client *client);		/* has the parent started; the state tells the rest */
unsigned rf_client_step(struct rf_client *client, int64_t now_ms, int64_t *wake_ms);	/* RF_CLIENT_CHANGED_*; *wake_ms is lowered to when the next step is wanted */
enum rf_client_state rf_client_state(const struct rf_client *client);
const struct rf_client_server *rf_client_servers(const struct rf_client *client, size_t *count);
const struct rf_client_question *rf_client_questions(const struct rf_client *client, size_t *count);
int rf_client_broken(const struct rf_client *client);	/* the list cannot be read */

/*
 * Each queues a request; *ticket names its answer.  Before the parent is there
 * it waits; when the parent does not start, the result is ETIMEDOUT.  0, or an
 * errno: EAGAIN when 16 requests wait already.  discard lets a removal lose the
 * changes that were not sent.
 */
int rf_client_save(struct rf_client *client, const struct rf_registration *entry, uint32_t *ticket);
int rf_client_test(struct rf_client *client, const struct rf_registration *entry, uint32_t *ticket);
int rf_client_remove(struct rf_client *client, const char *id, int discard, uint32_t *ticket);
int rf_client_connect(struct rf_client *client, const char *id, int guest, uint32_t *ticket);
int rf_client_disconnect(struct rf_client *client, const char *id, const char *how, uint32_t *ticket);

/*
 * Answer a question, or give it up; the secret is wiped from every copy of the
 * client's.  0, ENOENT (no such question), ENOTCONN, EILSEQ (not UTF-8) or
 * EMSGSIZE.
 */
int rf_client_answer(struct rf_client *client, uint32_t number, const char *user, const char *secret, int remember);
int rf_client_cancel(struct rf_client *client, uint32_t number);

/* One shared folder of a server, as the last test told. */
struct rf_client_share {
	char name[256];
	char note[128];			/* what the server says of it; may be cut */
};
/* The shared folders the last test told, valid until the next step or test; *more: the server has others.  NULL and 0 without any. */
const struct rf_client_share *rf_client_shares(struct rf_client *client, size_t *count, int *more);

/* What a request came to. */
struct rf_client_result {
	uint32_t ticket;
	int error;			/* 0, or an errno */
	char word[33];			/* of a test that failed (error is 0 then), or the field that is wrong */
	char detail[256];
	char id[RF_SERVER_ID_SIZE];	/* of the registration; of what was saved */
	char name[256];			/* of what was saved */
	uint32_t busy;			/* files open, when a disconnection was not made */
	uint32_t pending;		/* changes not sent */
};
int rf_client_take(struct rf_client *client, struct rf_client_result *result);	/* 1: one taken */

#endif
