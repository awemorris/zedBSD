/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A client of the daemon of Remote Files for the window's tests on the host:
 * the test puts in the servers, the questions, the shares and the results, and
 * reads back what the window asked for.  It takes the place of client.c.
 */

#ifndef REMOTEFILES_CLIENT_FAKE_H
#define REMOTEFILES_CLIENT_FAKE_H

#include "userland/desktop/remotefiles/client.h"

#include <stddef.h>
#include <stdint.h>

#define FAKE_QUESTIONS		8U
#define FAKE_SHARES		256U
#define FAKE_RESULTS		16U
#define FAKE_REQUESTS		64U
#define FAKE_ANSWERS		16U

/* What the client tells, and what it was asked. */
struct fake_client {
	enum rf_client_state state;
	int broken;
	struct rf_client_server servers[RF_SERVERS_MOST];
	size_t server_count;
	struct rf_client_question questions[FAKE_QUESTIONS];
	size_t question_count;
	struct rf_client_share shares[FAKE_SHARES];
	size_t share_count;
	int shares_more;
	struct rf_client_result results[FAKE_RESULTS];
	size_t result_count;
	unsigned changed;		/* returned by the next step, once */
	int64_t wake_ms;		/* when the next step is wanted, INT64_MAX for never */
	int request_error;		/* what the requests return */
	unsigned opened;
	unsigned closed;

	/* What was asked, one line each, and the last registration saved or tested. */
	char requests[FAKE_REQUESTS][192];
	size_t request_count;
	struct rf_registration saved;
	uint32_t next_ticket;

	/* The secrets answered, apart from the requests so that none is printed; no_secret for a NULL one. */
	uint32_t answer_numbers[FAKE_ANSWERS];
	char answer_secrets[FAKE_ANSWERS][64];
	int answer_no_secret[FAKE_ANSWERS];
	size_t answer_count;
};

extern struct fake_client fake_client;

void fake_reset(void);						/* empty, ready, nothing wanted */
struct rf_client *fake_rf_client(void);				/* the one client, for the view's calls */
struct rf_client_server *fake_server(const char *id, const char *name, const char *phase, const char *error);	/* adds one; SFTP at host "host" */
void fake_server_drop(const char *id);
int fake_asked(const char *request);				/* how many requests are this line */
int fake_answered(uint32_t number, const char *secret);		/* how many answers gave this; NULL: no secret */

#endif
