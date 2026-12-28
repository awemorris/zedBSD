/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * External online accounts, part of <keiland/keiland.h>.
 */

#ifndef KEILAND_ONLINE_ACCOUNT_H
#define KEILAND_ONLINE_ACCOUNT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Access to the user's external online accounts (Microsoft, Google and Apple),
 * backed by the account daemon.
 *
 * Contracts:
 *
 * - A background thread inside the library reads the daemon's socket, queues
 *   incoming answers and invokes options->notify when the queue becomes
 *   non-empty.  notify may be called from any thread and must only wake the
 *   application (for example with kl_app_post); it must not block, take locks
 *   held across library calls or call back into kl_online_accounts_*.  A
 *   program without a window passes NULL for notify and waits with
 *   kl_online_accounts_wait (never on a thread that draws).
 * - Request functions queue the request and return immediately with 0,
 *   EINVAL, ENOMEM, ENOTSUP or EBUSY (at most 64 requests may be pending).
 *   After a list call, subsequent changes to the user's accounts produce a
 *   single KL_ONLINE_ANSWER_CHANGED event (coalesced until taken).
 * - kl_online_accounts_open returns ENOTSUP only when neither the account
 *   daemon nor its socket exists on the system.  Otherwise it returns 0 even
 *   before the connection is established and holds queued requests until the
 *   daemon answers; if no connection succeeds within 5 seconds, pending
 *   requests end with KL_ONLINE_FAILED while the library keeps trying to
 *   reconnect.  When a list ended that way, one KL_ONLINE_ANSWER_CHANGED is
 *   queued once a connection succeeds, and the application lists again.
 * - A failed kl_online_accounts_list or kl_online_accounts_token still
 *   delivers an answer of kind KL_ONLINE_ANSWER_ACCOUNTS or
 *   KL_ONLINE_ANSWER_TOKEN respectively, with a non-zero result,
 *   account_count 0 and secret NULL.
 * - When an established connection drops, one KL_ONLINE_ANSWER_LOST answer
 *   (request 0) is queued and every in-flight request is dropped.  The
 *   library reconnects with exponential backoff (1, 2, 4, ... up to 60
 *   seconds) and queues KL_ONLINE_ANSWER_CHANGED once reconnected if list
 *   was called; the application should start again from list.
 * - kl_online_accounts_set_uses leaves the account unchanged and ends with
 *   KL_ONLINE_SIGN_IN when the granted scopes do not cover the requested
 *   uses.  The caller then calls kl_online_accounts_sign_in with the
 *   account's id and the full desired uses; sign_in updates the account's
 *   uses only on success.
 * - Forward compatibility: structures supplied by the caller carry size;
 *   trailing members beyond size are treated as 0, and any trailing bytes
 *   beyond what the library knows must be 0.  Account lists are returned as
 *   an array of pointers so later versions may append fields to
 *   struct kl_online_account without breaking existing callers.  Answers are
 *   allocated by the library; kl_online_answer_free wipes secret material to
 *   zero before freeing.
 * - Handling secrets: applications must never write an access token or
 *   password to a file, environment variable, command-line argument or log,
 *   and must not pass it to child processes.  The library opens its daemon
 *   socket close-on-exec.
 *
 * Typical usage by mail, calendar and storage clients:
 *
 * - Before talking to the service, request a token with
 *   kl_online_accounts_token(accounts, id, use, 0, &request).  The returned
 *   token may be kept in memory while its valid lifetime remains.
 * - If the service rejects the token (HTTP 401 or authentication failure),
 *   call kl_online_accounts_token(accounts, id, use, serial, &request) once
 *   with the rejected token's serial.  If that token is also rejected, stop
 *   retrying and wait 5 minutes.
 * - On KL_ONLINE_SIGN_IN, show no dialog or notification of your own, stop
 *   synchronizing and wait for KL_ONLINE_ANSWER_CHANGED (the system notifies
 *   the user once).  On KL_ONLINE_OFFLINE, back off exponentially from 30
 *   seconds up to 30 minutes.  On KL_ONLINE_SERVER, wait retry_after seconds.
 */

#define KL_ONLINE_USE_MAIL	0x1U
#define KL_ONLINE_USE_CALENDAR	0x2U
#define KL_ONLINE_USE_STORAGE	0x4U

#define KL_ONLINE_SERVICE_MICROSOFT_WORK	1U
#define KL_ONLINE_SERVICE_MICROSOFT_PERSONAL	2U
#define KL_ONLINE_SERVICE_GOOGLE		3U
#define KL_ONLINE_SERVICE_APPLE			4U

/* How a request ended. */
#define KL_ONLINE_OK			0U
#define KL_ONLINE_USE_OFF		1U	/* the user does not use the account for this */
#define KL_ONLINE_SIGN_IN		2U	/* the user has to sign in again; the system has told them */
#define KL_ONLINE_OFFLINE		3U	/* the service could not be reached */
#define KL_ONLINE_SERVER		4U	/* the service failed or asks to wait: retry_after */
#define KL_ONLINE_GONE			5U	/* there is no such account */
#define KL_ONLINE_FAILED		6U	/* the system could not do it */
/* The ends of a sign-in, besides those above. */
#define KL_ONLINE_CANCELLED		20U
#define KL_ONLINE_DECLINED		21U	/* the user declined at the service */
#define KL_ONLINE_ADMIN			22U	/* an administrator of the organization has to approve */
#define KL_ONLINE_POLICY		23U	/* the organization's rules refuse this computer or program */
#define KL_ONLINE_OTHER_ACCOUNT		24U	/* another account was signed in than the one asked for */
#define KL_ONLINE_BAD_PASSWORD		25U
#define KL_ONLINE_NOT_SET_UP		26U	/* this system has no client ID for the service, or a wrong one */
#define KL_ONLINE_EXPIRED		27U	/* nobody finished it in time */
#define KL_ONLINE_FULL			28U

/* What an answer is. */
#define KL_ONLINE_ANSWER_ACCOUNTS	1U	/* to kl_online_accounts_list */
#define KL_ONLINE_ANSWER_TOKEN		2U	/* to kl_online_accounts_token */
#define KL_ONLINE_ANSWER_OPEN		3U	/* a sign-in's page to open; the end follows */
#define KL_ONLINE_ANSWER_END		4U	/* the end of any other request */
#define KL_ONLINE_ANSWER_CHANGED	5U	/* request 0: what a list gave has changed */
#define KL_ONLINE_ANSWER_LOST		6U	/* request 0: the connection ended; every request open is lost */

struct kl_online_accounts;

/* Options for kl_online_accounts_open; clear the structure and set size. */
struct kl_online_accounts_options {
	size_t size;
	void (*notify)(void *context);	/* from any thread; only wakes the program (kl_app_post). NULL: kl_online_accounts_wait */
	void *context;
};

/* One configured online account of the current user. */
struct kl_online_account {
	const char *id;			/* names the account for good on this computer */
	unsigned service;
	unsigned uses;			/* what the user uses it for */
	unsigned offered;		/* what the service can be used for */
	unsigned state;			/* KL_ONLINE_OK or KL_ONLINE_SIGN_IN */
	const char *address;
	const char *name;
	int64_t used;			/* when the service last accepted it (seconds since 1970, 0: never) */
};

/* One answer or asynchronous notice taken with kl_online_accounts_take. */
struct kl_online_answer {
	uint32_t request;
	unsigned kind;
	unsigned result;
	const struct kl_online_account *const *accounts;	/* ACCOUNTS: account_count pointers, for later versions add members */
	size_t account_count;
	unsigned services;		/* ACCOUNTS: bits (1 << service) that can be added on this system */
	const char *secret;		/* TOKEN: the access token, or the password (password is 1) */
	size_t secret_length;
	int password;
	const char *user;		/* TOKEN with a password: the name for IMAP; SMTP takes the account's address */
	uint64_t serial;		/* TOKEN: names this secret */
	uint32_t valid;			/* TOKEN: seconds it is still good for (a password: 0) */
	uint32_t retry_after;		/* SERVER: seconds */
	const char *url;		/* OPEN: the page to open in the browser */
	const char *admin_url;		/* OPEN, END with ADMIN: the page an administrator approves on, or NULL */
	const char *detail;		/* END: the service's own code, to show and copy */
	const char *id;			/* END of a sign-in: the account */
};

/* Parameters for kl_online_accounts_sign_in; clear the structure and set size. */
struct kl_online_sign_in {
	size_t size;
	unsigned service;
	const char *id;			/* the account to sign in again, or NULL for a new one */
	unsigned uses;
	const char *page;		/* what the page in the browser says at the end (UTF-8, 200 bytes at most) */
	const char *address;		/* a service with a password */
	const char *password;
};

/* Opens a client handle to the user's online accounts. */
int kl_online_accounts_open(const struct kl_online_accounts_options *options, struct kl_online_accounts **accounts);

/* Stops the worker thread, wipes queued answers and frees the handle. */
void kl_online_accounts_close(struct kl_online_accounts *accounts);

/* Lists the accounts used for any of uses (0: all). */
int kl_online_accounts_list(struct kl_online_accounts *accounts, unsigned uses, uint32_t *request);

/*
 * Requests a token for one use of an account, which may be good for the
 * account's other uses too.  rejected is 0, or the serial of the token the
 * service has just refused, which is then not given again.
 */
int kl_online_accounts_token(struct kl_online_accounts *accounts, const char *id, unsigned use, uint64_t rejected, uint32_t *request);

/* Takes the next answer: 1 with *answer set, or 0 if none is ready.  kl_online_answer_free wipes and frees it. */
int kl_online_accounts_take(struct kl_online_accounts *accounts, struct kl_online_answer **answer);

/* Wipes secret bytes in answer and frees it; safe with NULL. */
void kl_online_answer_free(struct kl_online_answer *answer);

/* Waits until an answer can be taken (for a program without a window): 0 or ETIMEDOUT.  Not on the thread that draws. */
int kl_online_accounts_wait(struct kl_online_accounts *accounts, uint32_t timeout_ms);

/* Starts adding a new account or signing in again to an existing one. */
int kl_online_accounts_sign_in(struct kl_online_accounts *accounts, const struct kl_online_sign_in *sign_in, uint32_t *request);

/* Asks the daemon to cancel an in-flight request. */
int kl_online_accounts_cancel(struct kl_online_accounts *accounts, uint32_t request);

/* Changes which uses are enabled for an account. */
int kl_online_accounts_set_uses(struct kl_online_accounts *accounts, const char *id, unsigned uses, uint32_t *request);

/* Removes an account and its locally stored credentials. */
int kl_online_accounts_remove(struct kl_online_accounts *accounts, const char *id, uint32_t *request);

#ifdef __cplusplus
}
#endif

#endif
