/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Per-account, per-use HTTPS service session (session.h).
 *
 * Serializes callers through a FIFO gate enforcing shared wait_until backoff,
 * parallel concurrency bounds, and a 60-second leaky/token bucket capped at
 * 1/6 of the per-minute budget.  Handles token caching (never caching
 * passwords), single 401 refresh, host allowlist enforcement, outcome
 * classification, sanitized error detail extraction, and single-line syslog
 * emission via ol_log_call.
 */

#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <syslog.h>
#include <time.h>

#include <crypto/crypto.h>

/* Token-bucket sub-unit scale: 60,000 sub-units per cost unit so 1 ms refills by budget sub-units. */
#define SESSION_BUCKET_SCALE		60000LL
#define SESSION_BUCKET_CAP_DIV		6LL
#define SESSION_BUCKET_CAP_SCALE	10000LL

/* Backoff bounds in milliseconds. */
#define SESSION_WAIT_MIN_MS		5000LL
#define SESSION_WAIT_MAX_MS		900000LL
#define SESSION_OFFLINE_MIN_MS		30000LL
#define SESSION_OFFLINE_MAX_MS		1800000LL
#define SESSION_RETRY_AFTER_MAX_MS	86400000LL
#define SESSION_AUTH_WAIT_MS		300000LL
#define SESSION_TOKEN_MARGIN_MS		60000LL
#define SESSION_INTERNAL_RETRY_MAX_MS	60000LL
#define SESSION_INTERNAL_RETRIES_MAX	2U
#define SESSION_CANCEL_POLL_MS		50LL

/* Wait reasons recorded on the session so network changes clear only OFFLINE waits. */
#define SESSION_WAIT_NONE		0
#define SESSION_WAIT_SERVICE		1
#define SESSION_WAIT_OFFLINE		2

/*
 * Stack-allocated FIFO gate entry representing a thread waiting to enter.
 */
struct session_gate_waiter {
	int cancelled;
	struct session_gate_waiter *prev;
	struct session_gate_waiter *next;
};

/*
 * Stack-allocated active call record so ol_session_stop can trip caller cancel pipes.
 */
struct session_active_call {
	struct ol_cancel *caller_cancel;
	struct session_active_call *prev;
	struct session_active_call *next;
};

/*
 * Shared session state for one account and one use.
 */
struct ol_session {
	struct ol_accounts *accounts;
	char id[33];
	unsigned use;
	unsigned service_id;
	char *base;
	char **hosts;
	size_t host_count;
	char *ca_file;
	unsigned name_mode;
	unsigned parallel;
	unsigned budget;

	pthread_mutex_t lock;
	pthread_cond_t gate_cond;
	struct ol_cancel *stop_cancel;
	int stopped;

	struct session_gate_waiter *gate_head;
	struct session_gate_waiter *gate_tail;
	unsigned active_count;
	struct session_active_call *calls_head;
	struct session_active_call *calls_tail;

	int64_t wait_until;
	int wait_reason;
	unsigned wait_streak;
	unsigned offline_streak;

	int64_t bucket_sub;
	int64_t bucket_cap_sub;
	int64_t bucket_last_ms;

	struct ol_token cached_token;
	uint64_t cached_epoch;
	int has_token;

	uint64_t rng_state;
};

static char *session_strdup(const char *src);
static void session_free_hosts(char **hosts, size_t count);
static void session_ms_to_timespec(int64_t monotonic_ms, struct timespec *ts);
static int session_is_cancelled(const struct ol_session *session, const struct ol_cancel *caller_cancel);
static void session_gate_unlink(struct ol_session *session, struct session_gate_waiter *waiter);
static void session_refill_bucket(struct ol_session *session, int64_t now);
static int session_enter_gate(struct ol_session *session, unsigned cost, struct ol_cancel *caller_cancel);
static void session_leave_gate(struct ol_session *session);
static void session_register_call(struct ol_session *session, struct session_active_call *node, struct ol_cancel *caller_cancel);
static void session_unregister_call(struct ol_session *session, struct session_active_call *node);
static int session_copy_token(const struct ol_token *src, struct ol_token *dst);
static int session_account_address(struct ol_session *session, char address[321], int *use_active, int *sign_in_needed);
static void session_invalidate_token(struct ol_session *session);
static unsigned session_acquire_token(struct ol_session *session, struct ol_cancel *effective_cancel, struct ol_token *out_tok, int *from_cache, uint32_t *retry_after);
static unsigned session_refresh_token_after_401(struct ol_session *session, uint64_t rejected_serial, struct ol_cancel *effective_cancel, struct ol_token *out_tok, uint32_t *retry_after);
static int session_prepare_auth_request(struct ol_session *session, struct ol_request *req, const struct ol_token *tok, char address_buf[321]);
static int session_str_contains_ci(const char *haystack, const char *needle);
static int session_is_resync_word(const char *word);
static void session_extract_details(const struct ol_reply *reply, const struct ol_request *req, const struct ol_token *tok, int has_tok, struct ol_outcome *outcome);
static unsigned session_classify_accountd(unsigned acct_res);
static unsigned session_classify_http_err(int http_err, int is_write, const struct ol_reply *reply);
static unsigned session_classify_status(int status, int is_write, int is_mark, const char *word);
static int64_t session_apply_jitter(struct ol_session *session, int64_t base_ms);
static int64_t session_exp_backoff(int64_t min_ms, int64_t max_ms, unsigned streak);
static void session_record_outcome_wait(struct ol_session *session, unsigned kind, int double_401, int has_retry_after, uint32_t retry_after, int64_t *retry_at_out);
static const char *session_kind_name(unsigned kind);
static void ol_log_call(unsigned service_id, const char *method, int status, unsigned kind, const char *word, int64_t elapsed_ms, uint64_t bytes);

/*
 * Opens a shared session handle for one account and one use.
 *
 * Returns 0 on success or an errno value on failure.
 */
int
ol_session_open(
	const struct ol_session_options *options,
	struct ol_session **session)
{
	struct ol_session *made;
	pthread_condattr_t cond_attr;
	size_t i;
	int cond_attr_ready;
	int error;

	/* Validates required option pointers before allocating state. */
	if (session == NULL)
		return EINVAL;
	*session = NULL;
	if (options == NULL || options->accounts == NULL ||
	    options->id == NULL || options->service == NULL)
		return EINVAL;
	if (strlen(options->id) >= sizeof(made->id))
		return EINVAL;

	/* Allocates zero-initialized session storage. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->accounts = options->accounts;
	(void)snprintf(made->id, sizeof(made->id), "%s", options->id);
	made->use = options->use;
	made->service_id = options->service->service;
	made->name_mode = options->service->name;
	made->parallel = options->parallel;
	made->budget = options->budget;

	/* Duplicates base URL, CA path and host allowlist for lifetime isolation. */
	if (options->service->base != NULL) {
		made->base = session_strdup(options->service->base);
		if (made->base == NULL) {
			ol_session_close(made);
			return ENOMEM;
		}
	}
	if (options->service->ca_file != NULL) {
		made->ca_file = session_strdup(options->service->ca_file);
		if (made->ca_file == NULL) {
			ol_session_close(made);
			return ENOMEM;
		}
	}
	if (options->service->hosts != NULL && options->service->host_count > 0U) {
		made->hosts = calloc(options->service->host_count, sizeof(*made->hosts));
		if (made->hosts == NULL) {
			ol_session_close(made);
			return ENOMEM;
		}
		made->host_count = options->service->host_count;
		for (i = 0U; i < made->host_count; i++) {
			if (options->service->hosts[i] == NULL)
				continue;
			made->hosts[i] = session_strdup(options->service->hosts[i]);
			if (made->hosts[i] == NULL) {
				ol_session_close(made);
				return ENOMEM;
			}
		}
	}

	/* Initializes the session mutex, monotonic gate condition and stop cancel pipe. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		ol_session_close(made);
		return error;
	}
	cond_attr_ready = 0;
	error = pthread_condattr_init(&cond_attr);
	if (error == 0) {
		cond_attr_ready = 1;
		error = pthread_condattr_setclock(&cond_attr, CLOCK_MONOTONIC);
	}
	if (error == 0)
		error = pthread_cond_init(&made->gate_cond, &cond_attr);
	if (cond_attr_ready != 0)
		(void)pthread_condattr_destroy(&cond_attr);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		ol_session_close(made);
		return error;
	}
	error = ol_cancel_new(&made->stop_cancel);
	if (error != 0) {
		(void)pthread_cond_destroy(&made->gate_cond);
		(void)pthread_mutex_destroy(&made->lock);
		ol_session_close(made);
		return error;
	}

	/* Starts with a full 1/6-minute token bucket and a non-zero jitter seed. */
	made->bucket_last_ms = ol_clock_ms();
	if (made->budget > 0U) {
		made->bucket_cap_sub = (int64_t)made->budget * SESSION_BUCKET_CAP_SCALE;
		made->bucket_sub = made->bucket_cap_sub;
	}
	made->rng_state = (uint64_t)made->bucket_last_ms ^ (uint64_t)(uintptr_t)made ^ 0x9e3779b97f4a7c15ULL;
	if (made->rng_state == 0U)
		made->rng_state = 1U;

	/* Publishes the initialized session to the caller. */
	*session = made;
	return 0;
}

/*
 * Executes one HTTPS service call through the shared session gate, acquiring
 * and refreshing credentials as needed and classifying the outcome.
 */
void
ol_session_call(
	struct ol_session *session,
	struct ol_http *http,
	struct ol_call *call,
	struct ol_outcome *outcome)
{
	struct ol_request req;
	struct ol_reply reply;
	struct ol_token tok;
	struct session_active_call active_node;
	struct ol_cancel *effective_cancel;
	char address_buf[321];
	const char *method_name;
	uint32_t acct_retry_after;
	unsigned acct_res;
	unsigned kind;
	unsigned retry_count;
	int64_t start_ms;
	int64_t now_ms;
	int64_t wait_ms;
	int is_write;
	int is_plain;
	int is_mark;
	int from_cache;
	int has_tok;
	int double_401;
	int entered_gate;
	int allowed;
	int http_err;
	uint64_t logged_bytes;

	/* Clears the outcome record before checking inputs. */
	if (outcome == NULL)
		return;
	memset(outcome, 0, sizeof(*outcome));
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;
	if (session == NULL || http == NULL || call == NULL ||
	    call->request.url == NULL || call->request.method == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}

	/* Initializes call flags and local token tracking. */
	is_write = ((call->flags & OL_CALL_WRITE) != 0U);
	is_plain = ((call->flags & OL_CALL_PLAIN) != 0U);
	is_mark = ((call->flags & OL_CALL_MARK) != 0U);
	method_name = call->request.method;
	effective_cancel = call->request.cancel;
	if (effective_cancel == NULL)
		effective_cancel = session->stop_cancel;
	start_ms = ol_clock_ms();

	/* Registers this call so ol_session_stop immediately signals caller_cancel too. */
	memset(&active_node, 0, sizeof(active_node));
	session_register_call(session, &active_node, call->request.cancel);

	/* Repeats internally only for READ calls facing <= 60s wait intervals (up to 2 retries). */
	retry_count = 0U;
	for (;;) {
		memset(&reply, 0, sizeof(reply));
		reply.content_start = -1;
		reply.content_total = -1;
		memset(&tok, 0, sizeof(tok));
		has_tok = 0;
		double_401 = 0;
		entered_gate = 0;
		logged_bytes = 0U;

		/* Resets outcome fields before each attempt. */
		memset(outcome, 0, sizeof(*outcome));
		outcome->reply.content_start = -1;
		outcome->reply.content_total = -1;

		/* Fails fast if the session was stopped or caller cancelled before the gate. */
		if (session_is_cancelled(session, call->request.cancel) != 0) {
			kind = OL_CANCELLED;
			break;
		}

		/* Waits in FIFO order for wait_until, parallel limit and token bucket. */
		if (session_enter_gate(session, call->cost, call->request.cancel) != 0) {
			kind = OL_CANCELLED;
			break;
		}
		entered_gate = 1;

		/* Prepares the outgoing request template from the caller's request and session defaults. */
		req = call->request;
		req.cancel = effective_cancel;
		if (req.hosts == NULL || req.host_count == 0U) {
			req.hosts = (const char *const *)session->hosts;
			req.host_count = session->host_count;
		}

		/* Authenticated calls refuse off-allowlist URLs without sending a byte or fetching a token. */
		if (is_plain == 0) {
			allowed = ol_http_host_allowed(req.url, req.hosts, req.host_count);
			if (allowed == 0) {
				kind = OL_BROKEN;
				break;
			}

			/* Acquires a cached or fresh token/password from accountd. */
			from_cache = 0;
			acct_retry_after = 0U;
			acct_res = session_acquire_token(session, effective_cancel, &tok, &from_cache, &acct_retry_after);
			if (acct_res != KL_ONLINE_OK) {
				kind = session_classify_accountd(acct_res);
				if (session_is_cancelled(session, call->request.cancel) != 0)
					kind = OL_CANCELLED;
				if (kind == OL_OFFLINE || kind == OL_SERVER)
					session_record_outcome_wait(session, kind, 0, acct_retry_after > 0U, acct_retry_after, &outcome->retry_at);
				if (is_write == 0 && retry_count < SESSION_INTERNAL_RETRIES_MAX &&
				    (kind == OL_WAIT || kind == OL_SERVER || kind == OL_OFFLINE)) {
					wait_ms = outcome->retry_at - ol_clock_ms();
					if (wait_ms <= SESSION_INTERNAL_RETRY_MAX_MS) {
						session_leave_gate(session);
						entered_gate = 0;
						retry_count++;
						continue;
					}
				}
				break;
			}
			has_tok = 1;

			/* Populates Bearer or Basic authentication fields for the request. */
			if (session_prepare_auth_request(session, &req, &tok, address_buf) != 0) {
				ol_token_clear(&tok);
				kind = OL_FAILED;
				break;
			}
		} else {
			req.auth = OL_AUTH_NONE;
			req.user = NULL;
			req.secret = NULL;
		}

		/* Executes the HTTPS/1.1 exchange. */
		http_err = ol_http_exchange(http, &req, &reply);

		/* Retries once with a fresh token on HTTP 401 for authenticated requests. */
		if (http_err == 0 && reply.status == 401 && is_plain == 0) {
			uint64_t rejected_serial;

			rejected_serial = tok.serial;
			ol_token_clear(&tok);
			has_tok = 0;
			session_invalidate_token(session);
			ol_reply_clear(&reply);
			memset(&reply, 0, sizeof(reply));
			reply.content_start = -1;
			reply.content_total = -1;

			acct_retry_after = 0U;
			acct_res = session_refresh_token_after_401(session, rejected_serial, effective_cancel, &tok, &acct_retry_after);
			if (acct_res != KL_ONLINE_OK) {
				kind = session_classify_accountd(acct_res);
				if (session_is_cancelled(session, call->request.cancel) != 0)
					kind = OL_CANCELLED;
				if (kind == OL_OFFLINE || kind == OL_SERVER)
					session_record_outcome_wait(session, kind, 0, acct_retry_after > 0U, acct_retry_after, &outcome->retry_at);
				if (is_write == 0 && retry_count < SESSION_INTERNAL_RETRIES_MAX &&
				    (kind == OL_WAIT || kind == OL_SERVER || kind == OL_OFFLINE)) {
					wait_ms = outcome->retry_at - ol_clock_ms();
					if (wait_ms <= SESSION_INTERNAL_RETRY_MAX_MS) {
						session_leave_gate(session);
						entered_gate = 0;
						retry_count++;
						continue;
					}
				}
				break;
			}
			has_tok = 1;
			if (session_prepare_auth_request(session, &req, &tok, address_buf) != 0) {
				ol_token_clear(&tok);
				kind = OL_FAILED;
				break;
			}
			http_err = ol_http_exchange(http, &req, &reply);
			if (http_err == 0 && reply.status == 401) {
				double_401 = 1;
				session_invalidate_token(session);
			}
		}

		/* Extracts sanitized error code, message text and request-id before wiping the token. */
		outcome->status = reply.status;
		session_extract_details(&reply, &req, &tok, has_tok, outcome);
		if (reply.status == 423)
			ol_detail_code("locked", outcome->word, sizeof(outcome->word));

		/* Immediately wipes local credential material and Basic username buffer. */
		if (has_tok != 0) {
			ol_token_clear(&tok);
			has_tok = 0;
		}
		OPENSSL_cleanse(address_buf, sizeof(address_buf));

		/* Classifies transport/local errors or HTTP status codes. */
		if (session_is_cancelled(session, call->request.cancel) != 0 || http_err == ECANCELED) {
			kind = OL_CANCELLED;
		} else if (http_err != 0) {
			kind = session_classify_http_err(http_err, is_write, &reply);
		} else if (double_401 != 0) {
			kind = OL_SERVER;
		} else if (reply.status == 401 && is_plain != 0) {
			kind = OL_REFUSED;
		} else {
			kind = session_classify_status(reply.status, is_write, is_mark, outcome->word);
		}

		/* Gives the caller's service-specific hook one final chance to adjust classification. */
		if (call->classify != NULL && kind != OL_CANCELLED) {
			unsigned hooked;

			hooked = call->classify(call, &reply, outcome->word, kind);
			if (hooked <= OL_FAILED)
				kind = hooked;
		}

		/* Updates shared session backoff or resets streaks on clean progress. */
		if (kind == OL_WAIT || kind == OL_SERVER || kind == OL_OFFLINE) {
			session_record_outcome_wait(session,
						    kind,
						    double_401,
						    reply.has_retry_after,
						    reply.retry_after,
						    &outcome->retry_at);
		} else if (kind == OL_DONE || kind == OL_MISSING ||
			   kind == OL_CONFLICT || kind == OL_MARK_GONE) {
			(void)pthread_mutex_lock(&session->lock);
			session->wait_streak = 0U;
			session->offline_streak = 0U;
			(void)pthread_mutex_unlock(&session->lock);
		}

		/* Computes transferred byte count for logging before transferring reply ownership. */
		logged_bytes = reply.received > 0U ? reply.received : (uint64_t)reply.length;

		/* Retries READ requests internally when the wait is at most 60 seconds. */
		if (is_write == 0 && retry_count < SESSION_INTERNAL_RETRIES_MAX &&
		    (kind == OL_WAIT || kind == OL_SERVER || kind == OL_OFFLINE)) {
			now_ms = ol_clock_ms();
			wait_ms = outcome->retry_at - now_ms;
			if (wait_ms <= SESSION_INTERNAL_RETRY_MAX_MS) {
				ol_reply_clear(&reply);
				session_leave_gate(session);
				entered_gate = 0;
				retry_count++;
				continue;
			}
		}

		/* Transfers ownership of reply buffers to outcome->reply and finishes. */
		outcome->reply = reply;
		break;
	}

	/* Releases the concurrency slot if acquired on this final iteration. */
	if (entered_gate != 0)
		session_leave_gate(session);

	/* Unregisters from active stop-tracking and records final outcome kind. */
	session_unregister_call(session, &active_node);
	outcome->kind = kind;

	/* Emits exactly one sanitized log line per completed session call. */
	ol_log_call(session->service_id,
		    method_name,
		    outcome->status,
		    outcome->kind,
		    outcome->word,
		    ol_clock_ms() - start_ms,
		    logged_bytes);
}

/*
 * Wakes callers waiting on an OFFLINE backoff when system connectivity changes.
 */
void
ol_session_network_changed(
	struct ol_session *session)
{
	/* Ignores a NULL session safely. */
	if (session == NULL)
		return;

	/* Clears OFFLINE wait state without disturbing service Retry-After delays. */
	(void)pthread_mutex_lock(&session->lock);

	session->offline_streak = 0U;
	if (session->wait_reason == SESSION_WAIT_OFFLINE) {
		session->wait_until = 0;
		session->wait_reason = SESSION_WAIT_NONE;
		(void)pthread_cond_broadcast(&session->gate_cond);
	}

	(void)pthread_mutex_unlock(&session->lock);
}

/*
 * Stops the session so every waiting or in-flight call finishes as OL_CANCELLED
 * and wipes any cached access token from memory.
 */
void
ol_session_stop(
	struct ol_session *session)
{
	struct session_active_call *node;

	/* Ignores a NULL session safely. */
	if (session == NULL)
		return;

	/* Marks stopped, wipes cached credentials, and cancels all active call pipes. */
	(void)pthread_mutex_lock(&session->lock);

	session->stopped = 1;
	if (session->has_token != 0) {
		ol_token_clear(&session->cached_token);
		session->has_token = 0;
	}
	ol_cancel_set(session->stop_cancel);
	for (node = session->calls_head;
	     node != NULL;
	     node = node->next) {
		if (node->caller_cancel != NULL)
			ol_cancel_set(node->caller_cancel);
	}
	(void)pthread_cond_broadcast(&session->gate_cond);

	(void)pthread_mutex_unlock(&session->lock);
}

/*
 * Stops any remaining calls, wipes credentials, and frees the session handle.
 */
void
ol_session_close(
	struct ol_session *session)
{
	/* Ignores a NULL session safely. */
	if (session == NULL)
		return;

	/* Ensures active calls stop and drain before destroying synchronization objects. */
	if (session->stop_cancel != NULL) {
		ol_session_stop(session);
		(void)pthread_mutex_lock(&session->lock);
		while (session->calls_head != NULL || session->gate_head != NULL || session->active_count > 0U)
			(void)pthread_cond_wait(&session->gate_cond, &session->lock);
		(void)pthread_mutex_unlock(&session->lock);
		ol_cancel_free(session->stop_cancel);
		(void)pthread_cond_destroy(&session->gate_cond);
		(void)pthread_mutex_destroy(&session->lock);
	}

	/* Releases owned strings and wipes session storage. */
	session_free_hosts(session->hosts, session->host_count);
	free(session->base);
	free(session->ca_file);
	OPENSSL_cleanse(session, sizeof(*session));
	free(session);
}

/*
 * Wipes and releases all heap storage owned by outcome.
 */
void
ol_outcome_clear(
	struct ol_outcome *outcome)
{
	/* Ignores a NULL outcome safely. */
	if (outcome == NULL)
		return;

	/* Cleanses and frees nested reply buffers, then wipes the outcome struct. */
	ol_reply_clear(&outcome->reply);
	OPENSSL_cleanse(outcome, sizeof(*outcome));
}

/* Duplicates a NUL-terminated string using standard malloc. */
static char *
session_strdup(
	const char *src)
{
	size_t len;
	char *copy;

	len = strlen(src);
	copy = malloc(len + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, src, len + 1U);
	return copy;
}

/* Frees a duplicated host allowlist string array. */
static void
session_free_hosts(
	char **hosts,
	size_t count)
{
	size_t i;

	if (hosts == NULL)
		return;
	for (i = 0U; i < count; i++)
		free(hosts[i]);
	free(hosts);
}

/* Converts a monotonic millisecond timestamp into a struct timespec. */
static void
session_ms_to_timespec(
	int64_t monotonic_ms,
	struct timespec *ts)
{
	if (monotonic_ms <= 0) {
		ts->tv_sec = 0;
		ts->tv_nsec = 0;
		return;
	}
	ts->tv_sec = (time_t)(monotonic_ms / 1000);
	ts->tv_nsec = (long)((monotonic_ms % 1000) * 1000000);
}

/* Returns 1 when either the session stopped or caller_cancel has been set. */
static int
session_is_cancelled(
	const struct ol_session *session,
	const struct ol_cancel *caller_cancel)
{
	if (ol_cancel_is_set(session->stop_cancel) != 0)
		return 1;
	if (caller_cancel != NULL && ol_cancel_is_set(caller_cancel) != 0)
		return 1;
	return 0;
}

/* Unlinks waiter from the FIFO gate queue (session->lock held). */
static void
session_gate_unlink(
	struct ol_session *session,
	struct session_gate_waiter *waiter)
{
	if (waiter->prev != NULL) {
		waiter->prev->next = waiter->next;
	} else {
		session->gate_head = waiter->next;
	}
	if (waiter->next != NULL) {
		waiter->next->prev = waiter->prev;
	} else {
		session->gate_tail = waiter->prev;
	}
	waiter->prev = NULL;
	waiter->next = NULL;
}

/* Refills the per-minute token bucket up to 1/6 of budget (session->lock held). */
static void
session_refill_bucket(
	struct ol_session *session,
	int64_t now)
{
	int64_t dt;
	int64_t gain;

	if (session->budget == 0U)
		return;
	if (now <= session->bucket_last_ms)
		return;
	dt = now - session->bucket_last_ms;
	session->bucket_last_ms = now;
	if (dt >= SESSION_BUCKET_SCALE) {
		session->bucket_sub = session->bucket_cap_sub;
		return;
	}
	gain = dt * (int64_t)session->budget;
	if (gain > session->bucket_cap_sub - session->bucket_sub) {
		session->bucket_sub = session->bucket_cap_sub;
	} else {
		session->bucket_sub += gain;
	}
}

/* Waits in FIFO arrival order for wait_until, parallel limit and token budget. */
static int
session_enter_gate(
	struct ol_session *session,
	unsigned cost,
	struct ol_cancel *caller_cancel)
{
	struct session_gate_waiter waiter;
	struct timespec ts;
	int64_t cost_sub;
	int64_t need_sub;
	int64_t now;
	int64_t wake_ms;
	int64_t bucket_wait;
	int64_t deficit;

	memset(&waiter, 0, sizeof(waiter));
	cost_sub = 0;
	if (session->budget > 0U && cost > 0U) {
		if (cost > 1000000U)
			cost = 1000000U;
		cost_sub = (int64_t)cost * SESSION_BUCKET_SCALE;
		need_sub = cost_sub;
		if (need_sub > session->bucket_cap_sub)
			need_sub = session->bucket_cap_sub;
	} else {
		need_sub = 0;
	}

	(void)pthread_mutex_lock(&session->lock);

	/* Joins the tail of the FIFO gate queue. */
	waiter.prev = session->gate_tail;
	waiter.next = NULL;
	if (session->gate_tail != NULL) {
		session->gate_tail->next = &waiter;
	} else {
		session->gate_head = &waiter;
	}
	session->gate_tail = &waiter;

	/* Waits until at the head of the queue and all session gates permit proceeding. */
	for (;;) {
		if (session->stopped != 0 ||
		    (caller_cancel != NULL && ol_cancel_is_set(caller_cancel) != 0)) {
			session_gate_unlink(session, &waiter);
			(void)pthread_cond_broadcast(&session->gate_cond);
			(void)pthread_mutex_unlock(&session->lock);
			return ECANCELED;
		}

		now = ol_clock_ms();
		session_refill_bucket(session, now);

		if (session->gate_head == &waiter &&
		    (session->parallel == 0U || session->active_count < session->parallel) &&
		    now >= session->wait_until &&
		    (need_sub == 0 || session->bucket_sub >= need_sub)) {
			session->active_count++;
			if (cost_sub > 0)
				session->bucket_sub -= cost_sub;
			session_gate_unlink(session, &waiter);
			(void)pthread_cond_broadcast(&session->gate_cond);
			(void)pthread_mutex_unlock(&session->lock);
			return 0;
		}

		/* Computes earliest wakeup from wait_until, bucket refill, or cancel polling. */
		wake_ms = 0;
		if (session->gate_head == &waiter) {
			if (now < session->wait_until)
				wake_ms = session->wait_until;
			if (need_sub > 0 && session->bucket_sub < need_sub) {
				deficit = need_sub - session->bucket_sub;
				bucket_wait = (deficit + (int64_t)session->budget - 1) / (int64_t)session->budget;
				if (bucket_wait < 1)
					bucket_wait = 1;
				if (wake_ms == 0 || now + bucket_wait > wake_ms)
					wake_ms = now + bucket_wait;
			}
		}

		if (caller_cancel != NULL) {
			if (wake_ms == 0 || now + SESSION_CANCEL_POLL_MS < wake_ms)
				wake_ms = now + SESSION_CANCEL_POLL_MS;
		}

		if (wake_ms > 0) {
			session_ms_to_timespec(wake_ms, &ts);
			(void)pthread_cond_timedwait(&session->gate_cond, &session->lock, &ts);
		} else {
			(void)pthread_cond_wait(&session->gate_cond, &session->lock);
		}
	}
}

/* Releases one active concurrency slot and wakes waiting gate entries. */
static void
session_leave_gate(
	struct ol_session *session)
{
	(void)pthread_mutex_lock(&session->lock);

	if (session->active_count > 0U)
		session->active_count--;
	(void)pthread_cond_broadcast(&session->gate_cond);

	(void)pthread_mutex_unlock(&session->lock);
}

/* Registers an active call so ol_session_stop can trip caller_cancel under lock. */
static void
session_register_call(
	struct ol_session *session,
	struct session_active_call *node,
	struct ol_cancel *caller_cancel)
{
	(void)pthread_mutex_lock(&session->lock);

	node->caller_cancel = caller_cancel;
	node->prev = session->calls_tail;
	node->next = NULL;
	if (session->calls_tail != NULL) {
		session->calls_tail->next = node;
	} else {
		session->calls_head = node;
	}
	session->calls_tail = node;
	if (session->stopped != 0 && caller_cancel != NULL)
		ol_cancel_set(caller_cancel);

	(void)pthread_mutex_unlock(&session->lock);
}

/* Unregisters an active call and wakes ol_session_close if draining. */
static void
session_unregister_call(
	struct ol_session *session,
	struct session_active_call *node)
{
	(void)pthread_mutex_lock(&session->lock);

	if (node->prev != NULL) {
		node->prev->next = node->next;
	} else {
		session->calls_head = node->next;
	}
	if (node->next != NULL) {
		node->next->prev = node->prev;
	} else {
		session->calls_tail = node->prev;
	}
	node->prev = NULL;
	node->next = NULL;
	if (session->stopped != 0)
		(void)pthread_cond_broadcast(&session->gate_cond);

	(void)pthread_mutex_unlock(&session->lock);
}

/* Makes an owned copy of an ol_token structure. */
static int
session_copy_token(
	const struct ol_token *src,
	struct ol_token *dst)
{
	memset(dst, 0, sizeof(*dst));
	if (src->secret == NULL)
		return EINVAL;
	dst->secret = malloc(src->length + 1U);
	if (dst->secret == NULL)
		return ENOMEM;
	if (src->length > 0U)
		memcpy(dst->secret, src->secret, src->length);
	dst->secret[src->length] = '\0';
	dst->length = src->length;
	dst->password = src->password;
	dst->serial = src->serial;
	dst->until = src->until;
	if (src->user != NULL) {
		dst->user = session_strdup(src->user);
		if (dst->user == NULL) {
			ol_token_clear(dst);
			return ENOMEM;
		}
	}
	return 0;
}

/* Looks up the session account's address and whether the use is currently enabled. */
static int
session_account_address(
	struct ol_session *session,
	char address[321],
	int *use_active,
	int *sign_in_needed)
{
	struct ol_account list[16];
	size_t count;
	size_t i;
	int known;

	address[0] = '\0';
	*use_active = 1;
	*sign_in_needed = 0;
	known = 0;
	count = ol_accounts_copy(session->accounts, 0U, list, 16U, &known);
	if (known == 0)
		return 0;
	if (count > 16U)
		count = 16U;
	for (i = 0U; i < count; i++) {
		if (strcmp(list[i].id, session->id) == 0) {
			(void)snprintf(address, 321U, "%s", list[i].address);
			if ((list[i].uses & session->use) == 0U)
				*use_active = 0;
			if (list[i].state == KL_ONLINE_SIGN_IN)
				*sign_in_needed = 1;
			OPENSSL_cleanse(list, sizeof(list));
			return 1;
		}
	}
	*use_active = 0;
	OPENSSL_cleanse(list, sizeof(list));
	return 0;
}

/* Wipes the session's cached token under lock. */
static void
session_invalidate_token(
	struct ol_session *session)
{
	(void)pthread_mutex_lock(&session->lock);

	if (session->has_token != 0) {
		ol_token_clear(&session->cached_token);
		session->has_token = 0;
	}

	(void)pthread_mutex_unlock(&session->lock);
}

/* Acquires a usable token from the session cache or accountd. */
static unsigned
session_acquire_token(
	struct ol_session *session,
	struct ol_cancel *effective_cancel,
	struct ol_token *out_tok,
	int *from_cache,
	uint32_t *retry_after)
{
	char address_buf[321];
	uint64_t cur_epoch;
	int64_t now;
	int use_active;
	int sign_in_needed;
	int found_acct;
	unsigned acct_res;

	*from_cache = 0;
	if (retry_after != NULL)
		*retry_after = 0U;

	/* Checks whether accountd's list already marks this account off or needing sign-in. */
	cur_epoch = ol_accounts_epoch(session->accounts);
	found_acct = session_account_address(session, address_buf, &use_active, &sign_in_needed);
	OPENSSL_cleanse(address_buf, sizeof(address_buf));

	/* Checks and returns the cached token if epoch, expiry and account state allow. */
	(void)pthread_mutex_lock(&session->lock);

	if (session->stopped != 0) {
		if (session->has_token != 0) {
			ol_token_clear(&session->cached_token);
			session->has_token = 0;
		}
		(void)pthread_mutex_unlock(&session->lock);
		return KL_ONLINE_CANCELLED;
	}

	if (session->has_token != 0) {
		now = ol_clock_ms();
		if (session->cached_epoch != cur_epoch ||
		    session->cached_token.password != 0 ||
		    session->cached_token.until <= now + SESSION_TOKEN_MARGIN_MS ||
		    (found_acct != 0 && (use_active == 0 || sign_in_needed != 0)) ||
		    (use_active == 0)) {
			ol_token_clear(&session->cached_token);
			session->has_token = 0;
		} else if (session_copy_token(&session->cached_token, out_tok) == 0) {
			*from_cache = 1;
			(void)pthread_mutex_unlock(&session->lock);
			return KL_ONLINE_OK;
		}
	}

	(void)pthread_mutex_unlock(&session->lock);

	/* Fetches a fresh token or password from accountd without holding session->lock. */
	acct_res = ol_accounts_token(session->accounts,
				     session->id,
				     session->use,
				     0U,
				     effective_cancel,
				     out_tok,
				     retry_after);
	if (acct_res != KL_ONLINE_OK)
		return acct_res;

	/* Caches only non-password tokens with more than 60 seconds remaining. */
	if (out_tok->password == 0 && out_tok->until > ol_clock_ms() + SESSION_TOKEN_MARGIN_MS) {
		(void)pthread_mutex_lock(&session->lock);
		if (session->stopped == 0) {
			if (session->has_token != 0) {
				ol_token_clear(&session->cached_token);
				session->has_token = 0;
			}
			if (session_copy_token(out_tok, &session->cached_token) == 0) {
				session->cached_epoch = cur_epoch;
				session->has_token = 1;
			}
		}
		(void)pthread_mutex_unlock(&session->lock);
	}

	return KL_ONLINE_OK;
}

/* Requests a replacement token from accountd after HTTP 401 rejected rejected_serial. */
static unsigned
session_refresh_token_after_401(
	struct ol_session *session,
	uint64_t rejected_serial,
	struct ol_cancel *effective_cancel,
	struct ol_token *out_tok,
	uint32_t *retry_after)
{
	uint64_t cur_epoch;
	unsigned acct_res;

	if (retry_after != NULL)
		*retry_after = 0U;

	acct_res = ol_accounts_token(session->accounts,
				     session->id,
				     session->use,
				     rejected_serial,
				     effective_cancel,
				     out_tok,
				     retry_after);
	if (acct_res != KL_ONLINE_OK)
		return acct_res;

	cur_epoch = ol_accounts_epoch(session->accounts);
	if (out_tok->password == 0 && out_tok->until > ol_clock_ms() + SESSION_TOKEN_MARGIN_MS) {
		(void)pthread_mutex_lock(&session->lock);
		if (session->stopped == 0) {
			if (session->has_token != 0) {
				ol_token_clear(&session->cached_token);
				session->has_token = 0;
			}
			if (session_copy_token(out_tok, &session->cached_token) == 0) {
				session->cached_epoch = cur_epoch;
				session->has_token = 1;
			}
		}
		(void)pthread_mutex_unlock(&session->lock);
	}

	return KL_ONLINE_OK;
}

/* Fills auth, user and secret fields on req according to tok and service.name. */
static int
session_prepare_auth_request(
	struct ol_session *session,
	struct ol_request *req,
	const struct ol_token *tok,
	char address_buf[321])
{
	int dummy_use;
	int dummy_signin;

	address_buf[0] = '\0';
	req->secret = tok->secret;
	if (tok->password == 0) {
		req->auth = OL_AUTH_BEARER;
		req->user = NULL;
		return 0;
	}

	req->auth = OL_AUTH_BASIC;
	if (session->name_mode == OL_NAME_ADDRESS) {
		(void)session_account_address(session, address_buf, &dummy_use, &dummy_signin);
		if (address_buf[0] != '\0') {
			req->user = address_buf;
			return 0;
		}
	}
	if (tok->user != NULL && tok->user[0] != '\0') {
		req->user = tok->user;
		return 0;
	}
	(void)session_account_address(session, address_buf, &dummy_use, &dummy_signin);
	req->user = address_buf;
	return 0;
}

/* Case-insensitive ASCII substring search. */
static int
session_str_contains_ci(
	const char *haystack,
	const char *needle)
{
	size_t hlen;
	size_t nlen;
	size_t i;

	if (haystack == NULL || needle == NULL)
		return 0;
	nlen = strlen(needle);
	if (nlen == 0U)
		return 1;
	hlen = strlen(haystack);
	if (nlen > hlen)
		return 0;
	for (i = 0U; i <= hlen - nlen; i++) {
		if (strncasecmp(haystack + i, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

/* Returns 1 if word begins with "resync" (case-insensitive). */
static int
session_is_resync_word(
	const char *word)
{
	if (word == NULL)
		return 0;
	if (strncasecmp(word, "resync", 6U) == 0)
		return 1;
	return 0;
}

/* Extracts error word, cleaned message text and request id from reply. */
static void
session_extract_details(
	const struct ol_reply *reply,
	const struct ol_request *req,
	const struct ol_token *tok,
	int has_tok,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	struct mj_value *err_obj;
	struct mj_value *inner_obj;
	struct mj_value *errors_arr;
	const char *raw_word;
	const char *raw_msg;
	const char *secrets[3];
	const char *qmark;
	size_t secret_count;
	int try_json;
	int try_xml;
	size_t i;

	/* Copies the request identifier safely into outcome->request. */
	ol_detail_code(reply->request, outcome->request, sizeof(outcome->request));
	outcome->word[0] = '\0';
	outcome->text[0] = '\0';

	if (reply->body == NULL || reply->length == 0U)
		return;

	/* Detects JSON or XML responses by Content-Type or leading delimiter. */
	try_json = session_str_contains_ci(reply->type, "json");
	try_xml = session_str_contains_ci(reply->type, "xml");
	if (try_json == 0 && try_xml == 0) {
		for (i = 0U; i < reply->length; i++) {
			unsigned char ch;

			ch = (unsigned char)reply->body[i];
			if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
				continue;
			if (ch == '{')
				try_json = 1;
			else if (ch == '<')
				try_xml = 1;
			break;
		}
	}

	if (try_xml != 0) {
		if (strstr(reply->body, "valid-sync-token") != NULL)
			ol_detail_code("valid-sync-token", outcome->word, sizeof(outcome->word));
		return;
	}

	if (try_json == 0)
		return;

	root = NULL;
	if (ol_json_parse(reply->body, reply->length, &root) != 0)
		return;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return;
	}

	raw_word = NULL;
	raw_msg = NULL;
	err_obj = ol_json_object(root, "error");
	if (err_obj != NULL) {
		inner_obj = ol_json_object(err_obj, "innerError");
		if (inner_obj != NULL)
			raw_word = ol_json_text(inner_obj, "code");
		if (raw_word == NULL || raw_word[0] == '\0')
			raw_word = ol_json_text(err_obj, "code");
		if (raw_word == NULL || raw_word[0] == '\0') {
			errors_arr = ol_json_array(err_obj, "errors");
			if (errors_arr != NULL && errors_arr->child != NULL &&
			    errors_arr->child->type == MJ_OBJECT)
				raw_word = ol_json_text(errors_arr->child, "reason");
		}
		if (raw_word == NULL || raw_word[0] == '\0')
			raw_word = ol_json_text(err_obj, "status");
		raw_msg = ol_json_text(err_obj, "message");
	} else {
		raw_word = ol_json_text(root, "error");
		raw_msg = ol_json_text(root, "message");
	}

	if (raw_word != NULL)
		ol_detail_code(raw_word, outcome->word, sizeof(outcome->word));

	/* Cleans error.message against sent secrets, full URL and query string. */
	if (raw_msg != NULL && raw_msg[0] != '\0') {
		secret_count = 0U;
		if (has_tok != 0 && tok->secret != NULL && tok->secret[0] != '\0')
			secrets[secret_count++] = tok->secret;
		if (req->url != NULL && req->url[0] != '\0') {
			secrets[secret_count++] = req->url;
			qmark = strchr(req->url, '?');
			if (qmark != NULL && qmark[1] != '\0')
				secrets[secret_count++] = qmark + 1;
		}
		ol_detail_clean(raw_msg, secrets, secret_count, outcome->text, sizeof(outcome->text));
	}

	mj_free(root);
}

/* Maps an accountd KL_ONLINE_* failure to an ol_kind classification. */
static unsigned
session_classify_accountd(
	unsigned acct_res)
{
	switch (acct_res) {
	case KL_ONLINE_SIGN_IN:
		return OL_SIGN_IN;
	case KL_ONLINE_OFFLINE:
		return OL_OFFLINE;
	case KL_ONLINE_SERVER:
		return OL_SERVER;
	case KL_ONLINE_USE_OFF:
	case KL_ONLINE_DECLINED:
	case KL_ONLINE_ADMIN:
	case KL_ONLINE_POLICY:
		return OL_DENIED;
	case KL_ONLINE_FULL:
		return OL_FULL;
	case KL_ONLINE_CANCELLED:
		return OL_CANCELLED;
	default:
		return OL_FAILED;
	}
}

/* Classifies a non-zero return value from ol_http_exchange. */
static unsigned
session_classify_http_err(
	int http_err,
	int is_write,
	const struct ol_reply *reply)
{
	/* Distinguishes local programmer/memory/disk errors from protocol and network failures. */
	if (http_err == ECANCELED)
		return OL_CANCELLED;
	if (http_err == EINVAL || http_err == ENOMEM ||
	    http_err == ENOSPC || http_err == EROFS ||
	    http_err == EFBIG || http_err == EBADF ||
	    http_err == EACCES || http_err == EPERM)
		return OL_FAILED;

	/* On writes, any 2xx truncated/oversized body or any sent=1 failure is ambiguous. */
	if (is_write != 0 && reply->sent != 0)
		return OL_UNKNOWN;

	/* Protocol framing/limit violations map to OL_BROKEN. */
	if (http_err == EMSGSIZE || http_err == EPROTO || http_err == ESPIPE)
		return OL_BROKEN;

	/* Unsent failures (DNS, connect, TLS refusal) are OFFLINE; sent==0 EIO is FAILED. */
	if (http_err == EIO && reply->sent == 0)
		return OL_FAILED;
	if (reply->sent == 0)
		return OL_OFFLINE;

	return OL_OFFLINE;
}

/* Classifies an HTTP status code and extracted error word per the service table. */
static unsigned
session_classify_status(
	int status,
	int is_write,
	int is_mark,
	const char *word)
{
	if (status >= 200 && status <= 299)
		return OL_DONE;
	if (status == 304)
		return OL_DONE;

	/* Mark-specific sync state invalidation words override generic 4xx codes. */
	if (strcmp(word, "valid-sync-token") == 0 ||
	    strcasecmp(word, "syncStateNotFound") == 0 ||
	    strcasecmp(word, "fullSyncRequired") == 0 ||
	    session_is_resync_word(word) != 0)
		return OL_MARK_GONE;

	if (status == 404) {
		if (is_mark != 0)
			return OL_MARK_GONE;
		return OL_MISSING;
	}

	if (status == 410) {
		if (is_mark != 0)
			return OL_MARK_GONE;
		if (strcasecmp(word, "deleted") == 0)
			return OL_MISSING;
		return OL_MARK_GONE;
	}

	if (status == 409 || status == 412)
		return OL_CONFLICT;

	if (status == 408 || status == 425 || status == 429 ||
	    status == 503 || status == 509)
		return OL_WAIT;

	if (status == 507)
		return OL_FULL;

	if (status == 403) {
		if (strcasecmp(word, "rateLimitExceeded") == 0 ||
		    strcasecmp(word, "userRateLimitExceeded") == 0)
			return OL_WAIT;
		if (strcasecmp(word, "storageQuotaExceeded") == 0 ||
		    strcasecmp(word, "quotaExceeded") == 0)
			return OL_FULL;
		return OL_DENIED;
	}

	if (status == 423)
		return OL_REFUSED;

	if (status >= 400 && status <= 499) {
		if (strcasecmp(word, "rateLimitExceeded") == 0 ||
		    strcasecmp(word, "userRateLimitExceeded") == 0)
			return OL_WAIT;
		if (strcasecmp(word, "storageQuotaExceeded") == 0 ||
		    strcasecmp(word, "quotaExceeded") == 0)
			return OL_FULL;
		return OL_REFUSED;
	}

	if (status == 0 || (status >= 500 && status <= 599)) {
		if (is_write != 0)
			return OL_UNKNOWN;
		return OL_SERVER;
	}

	return OL_REFUSED;
}

/* Adds 0..20% jitter to base_ms using session's mutex-protected xorshift64 PRNG. */
static int64_t
session_apply_jitter(
	struct ol_session *session,
	int64_t base_ms)
{
	uint64_t x;
	int64_t jitter;

	if (base_ms <= 0)
		return 0;
	x = session->rng_state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	session->rng_state = x;
	jitter = ((base_ms / 5) * (int64_t)(x % 1001U)) / 1000;
	return base_ms + jitter;
}

/* Computes exponential backoff in [min_ms, max_ms] for streak (0-based). */
static int64_t
session_exp_backoff(
	int64_t min_ms,
	int64_t max_ms,
	unsigned streak)
{
	int64_t delay;
	unsigned i;

	delay = min_ms;
	for (i = 0U; i < streak; i++) {
		if (delay >= max_ms)
			return max_ms;
		delay *= 2;
		if (delay > max_ms)
			return max_ms;
	}
	return delay;
}

/* Updates shared session wait_until and reports retry_at in monotonic ms. */
static void
session_record_outcome_wait(
	struct ol_session *session,
	unsigned kind,
	int double_401,
	int has_retry_after,
	uint32_t retry_after,
	int64_t *retry_at_out)
{
	int64_t base_ms;
	int64_t delay_ms;
	int64_t until_ms;
	int reason;

	(void)pthread_mutex_lock(&session->lock);

	if (kind == OL_OFFLINE) {
		base_ms = session_exp_backoff(SESSION_OFFLINE_MIN_MS,
					      SESSION_OFFLINE_MAX_MS,
					      session->offline_streak);
		session->offline_streak++;
		reason = SESSION_WAIT_OFFLINE;
	} else if (double_401 != 0) {
		base_ms = SESSION_AUTH_WAIT_MS;
		reason = SESSION_WAIT_SERVICE;
	} else if (has_retry_after != 0) {
		base_ms = (int64_t)retry_after * 1000;
		if (base_ms > SESSION_RETRY_AFTER_MAX_MS)
			base_ms = SESSION_RETRY_AFTER_MAX_MS;
		reason = SESSION_WAIT_SERVICE;
	} else {
		base_ms = session_exp_backoff(SESSION_WAIT_MIN_MS,
					      SESSION_WAIT_MAX_MS,
					      session->wait_streak);
		session->wait_streak++;
		reason = SESSION_WAIT_SERVICE;
	}

	delay_ms = session_apply_jitter(session, base_ms);
	until_ms = ol_clock_ms() + delay_ms;
	if (until_ms > session->wait_until) {
		session->wait_until = until_ms;
		session->wait_reason = reason;
		(void)pthread_cond_broadcast(&session->gate_cond);
	}
	*retry_at_out = session->wait_until;

	(void)pthread_mutex_unlock(&session->lock);
}

/* Maps an enum ol_kind value to a fixed lowercase log string. */
static const char *
session_kind_name(
	unsigned kind)
{
	switch (kind) {
	case OL_DONE:
		return "done";
	case OL_MISSING:
		return "missing";
	case OL_CONFLICT:
		return "conflict";
	case OL_MARK_GONE:
		return "mark_gone";
	case OL_WAIT:
		return "wait";
	case OL_SERVER:
		return "server";
	case OL_OFFLINE:
		return "offline";
	case OL_SIGN_IN:
		return "sign_in";
	case OL_DENIED:
		return "denied";
	case OL_FULL:
		return "full";
	case OL_REFUSED:
		return "refused";
	case OL_UNKNOWN:
		return "unknown";
	case OL_BROKEN:
		return "broken";
	case OL_CANCELLED:
		return "cancelled";
	case OL_FAILED:
		return "failed";
	default:
		return "unknown";
	}
}

/* Emits the single permitted summary log line without URL, address, token or body. */
static void
ol_log_call(
	unsigned service_id,
	const char *method,
	int status,
	unsigned kind,
	const char *word,
	int64_t elapsed_ms,
	uint64_t bytes)
{
	const char *safe_word;
	int level;

	safe_word = (word != NULL && word[0] != '\0') ? word : "-";
	level = (kind == OL_DONE || kind == OL_MISSING) ? LOG_INFO : LOG_WARNING;
	syslog(level,
	       "online service=%u method=%s status=%d kind=%s word=%s ms=%lld bytes=%llu",
	       service_id,
	       method != NULL ? method : "-",
	       status,
	       session_kind_name(kind),
	       safe_word,
	       (long long)elapsed_ms,
	       (unsigned long long)bytes);
}
