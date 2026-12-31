/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Per-account, per-use HTTPS service session for libonline.
 *
 * Coordinates shared throttling gates (wait_until, concurrency cap and
 * per-minute token-bucket budget in FIFO arrival order), token acquisition and
 * single 401 refresh, HTTP/transport/accountd outcome classification,
 * sanitized error detail extraction, and bounded single-line syslog reporting.
 */

#ifndef LIBONLINE_SESSION_H
#define LIBONLINE_SESSION_H

#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/http.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Outcome classification produced by ol_session_call for callers and queues.
 */
enum ol_kind {
	OL_DONE,
	OL_MISSING,
	OL_CONFLICT,
	OL_MARK_GONE,
	OL_WAIT,
	OL_SERVER,
	OL_OFFLINE,
	OL_SIGN_IN,
	OL_DENIED,
	OL_FULL,
	OL_REFUSED,
	OL_UNKNOWN,
	OL_BROKEN,
	OL_CANCELLED,
	OL_FAILED
};

/* Basic authentication user name selection modes for ol_service.name. */
#define OL_NAME_USER		0U	/* Basic with the user name accountd gives */
#define OL_NAME_ADDRESS		1U	/* Basic with the account's whole address (CalDAV) */

/* Flags controlling ol_session_call retry, auth and status interpretation. */
#define OL_CALL_WRITE		1U	/* may change something at the service */
#define OL_CALL_PLAIN		2U	/* no credential: an upload's own URL */
#define OL_CALL_MARK		4U	/* asks with a mark: 404 and 410 mean the mark is gone */

/*
 * Static descriptor for an external service endpoint and credential policy.
 */
struct ol_service {
	unsigned service;
	const char *base;
	const char *const *hosts;
	size_t host_count;
	const char *ca_file;
	unsigned name;
};

/*
 * Configuration passed to ol_session_open for one account and one use.
 */
struct ol_session_options {
	struct ol_accounts *accounts;
	const char *id;
	unsigned use;
	const struct ol_service *service;
	unsigned parallel;
	unsigned budget;
};

/*
 * Single service call descriptor and optional service-specific classifier hook.
 */
struct ol_call {
	struct ol_request request;
	unsigned flags;
	unsigned cost;
	unsigned (*classify)(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
};

/*
 * Classified outcome of one ol_session_call.
 *
 * text contains the sanitized service message for user display only and is
 * never logged.  Release owned reply storage with ol_outcome_clear.
 */
struct ol_outcome {
	unsigned kind;
	int status;
	char word[65];
	char text[501];
	char request[65];
	int64_t retry_at;
	struct ol_reply reply;
	int apart;	/* only changes of this op are held up (their own server is away), not the account */
};

/*
 * Shared synchronization session for one account and one use.
 */
struct ol_session;

int ol_session_open(const struct ol_session_options *options, struct ol_session **session);
void ol_session_call(struct ol_session *session, struct ol_http *http, struct ol_call *call, struct ol_outcome *outcome);
void ol_session_network_changed(struct ol_session *session);
void ol_session_stop(struct ol_session *session);	/* every call ends as OL_CANCELLED */
void ol_session_close(struct ol_session *session);
void ol_outcome_clear(struct ol_outcome *outcome);

#endif
