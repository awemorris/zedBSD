/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Account list cache and synchronous token retrieval (accounts.h).
 *
 * One dedicated worker thread drives kl_online_accounts_wait and
 * kl_online_accounts_take, dispatching token replies to waiting threads via
 * a CLOCK_MONOTONIC condition variable, preserving the prior account snapshot
 * across LOST and failed LIST events, and invoking the caller's changed
 * callback outside internal locks only when the list actually changes.
 */

#include "userland/desktop/libonline/accounts.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <crypto/crypto.h>

/* Maximum wait for a single token request in milliseconds (40 seconds). */
#define ACCOUNTS_TOKEN_TIMEOUT_MS	40000

/* Poll interval in milliseconds for kl_online_accounts_wait and cancel checks. */
#define ACCOUNTS_WAIT_SLICE_MS		50U

/*
 * Stack-allocated waiter record linked into ol_accounts while a caller waits
 * for its token request to complete.
 */
struct accounts_waiter {
	uint32_t request;
	int done;
	unsigned result;
	uint32_t retry_after;
	struct ol_token *token;
	struct accounts_waiter *prev;
	struct accounts_waiter *next;
};

/*
 * Shared account-daemon client state protected by lock.
 *
 * Never hold lock while calling kl_online_accounts_* from the worker thread
 * or while invoking the user's changed callback.
 */
struct ol_accounts {
	struct kl_online_accounts *kl;
	void (*changed)(void *context);
	void *context;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_t thread;
	int thread_started;
	int closing;
	int known;
	struct ol_account *items;
	size_t count;
	uint64_t epoch;
	uint32_t pending_list_req;
	int need_relist;
	struct accounts_waiter *waiters_head;
	struct accounts_waiter *waiters_tail;
	size_t active_waiters;
};

static void accounts_copy_string(char *dst, size_t room, const char *src);
static int accounts_list_differs(const struct ol_account *left, size_t left_count, const struct ol_account *right, size_t right_count);
static void accounts_unlink_waiter(struct ol_accounts *accounts, struct accounts_waiter *waiter);
static void accounts_fail_all_waiters(struct ol_accounts *accounts, unsigned result);
static unsigned accounts_fill_token(const struct kl_online_answer *answer, struct ol_token *token);
static void accounts_handle_accounts(struct ol_accounts *accounts, const struct kl_online_answer *answer);
static void accounts_handle_token(struct ol_accounts *accounts, const struct kl_online_answer *answer);
static void accounts_dispatch_answer(struct ol_accounts *accounts, struct kl_online_answer *answer);
static void *accounts_worker(void *arg);
static void accounts_ms_to_timespec(int64_t monotonic_ms, struct timespec *ts);

/*
 * Opens an account-daemon client handle and starts its dedicated event thread.
 *
 * Returns 0 on success or an errno value on failure.
 */
int
ol_accounts_open(
	void (*changed)(void *context),
	void *context,
	struct ol_accounts **accounts)
{
	struct kl_online_accounts_options kl_opts;
	struct ol_accounts *made;
	pthread_condattr_t cond_attr;
	int error;
	int cond_attr_ready;

	/* Validates destination pointer before allocating resources. */
	if (accounts == NULL)
		return EINVAL;
	*accounts = NULL;

	/* Allocates zero-initialized handle state. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->changed = changed;
	made->context = context;

	/* Initializes the mutex protecting cached accounts and waiters. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Configures the waiter condition variable on CLOCK_MONOTONIC. */
	cond_attr_ready = 0;
	error = pthread_condattr_init(&cond_attr);
	if (error == 0) {
		cond_attr_ready = 1;
		error = pthread_condattr_setclock(&cond_attr, CLOCK_MONOTONIC);
	}
	if (error == 0)
		error = pthread_cond_init(&made->cond, &cond_attr);
	if (cond_attr_ready != 0)
		(void)pthread_condattr_destroy(&cond_attr);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Opens the underlying keiland online accounts connection in wait mode. */
	memset(&kl_opts, 0, sizeof(kl_opts));
	kl_opts.size = sizeof(kl_opts);
	kl_opts.notify = NULL;
	kl_opts.context = NULL;
	error = kl_online_accounts_open(&kl_opts, &made->kl);
	if (error != 0) {
		(void)pthread_cond_destroy(&made->cond);
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Starts the single dedicated thread that drains answers from accountd. */
	error = pthread_create(&made->thread, NULL, accounts_worker, made);
	if (error != 0) {
		kl_online_accounts_close(made->kl);
		(void)pthread_cond_destroy(&made->cond);
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}
	made->thread_started = 1;

	/* Publishes the completed handle to the caller. */
	*accounts = made;
	return 0;
}

/*
 * Stops the dedicated event thread, wakes any pending token waiters, and frees
 * all cached account state.
 */
void
ol_accounts_close(
	struct ol_accounts *accounts)
{
	/* Ignores a NULL handle safely. */
	if (accounts == NULL)
		return;

	/* Signals closing and wakes all active waiters before tearing down. */
	(void)pthread_mutex_lock(&accounts->lock);

	accounts->closing = 1;
	(void)pthread_cond_broadcast(&accounts->cond);

	/* Waits for any in-flight ol_accounts_token callers to unlink their stack waiters. */
	while (accounts->active_waiters > 0U)
		(void)pthread_cond_wait(&accounts->cond, &accounts->lock);

	(void)pthread_mutex_unlock(&accounts->lock);

	/* Joins the dedicated worker thread before closing the underlying handle. */
	if (accounts->thread_started != 0)
		(void)pthread_join(accounts->thread, NULL);

	/* Closes the keiland handle and frees cached account memory. */
	if (accounts->kl != NULL)
		kl_online_accounts_close(accounts->kl);
	(void)pthread_cond_destroy(&accounts->cond);
	(void)pthread_mutex_destroy(&accounts->lock);
	if (accounts->items != NULL) {
		OPENSSL_cleanse(accounts->items, accounts->count * sizeof(*accounts->items));
		free(accounts->items);
	}
	free(accounts);
}

/*
 * Copies accounts enabled for use into list up to capacity, reporting the total
 * matching count and whether at least one LIST succeeded (*known).
 */
size_t
ol_accounts_copy(
	struct ol_accounts *accounts,
	unsigned use,
	struct ol_account *list,
	size_t capacity,
	int *known)
{
	size_t total;
	size_t i;

	/* Clears output indicators before checking handle validity. */
	if (known != NULL)
		*known = 0;
	if (accounts == NULL)
		return 0U;

	/* Copies matching cached accounts while holding the state lock. */
	(void)pthread_mutex_lock(&accounts->lock);

	if (known != NULL)
		*known = accounts->known;
	total = 0U;
	for (i = 0U; i < accounts->count; i++) {
		if (use != 0U && (accounts->items[i].uses & use) == 0U)
			continue;
		if (list != NULL && total < capacity)
			list[total] = accounts->items[i];
		total++;
	}

	(void)pthread_mutex_unlock(&accounts->lock);

	/* Returns the full number of matching accounts in the snapshot. */
	return total;
}

/*
 * Synchronously requests a token or password for one account use, returning a
 * KL_ONLINE_* status code.
 *
 * Waits up to 40 seconds on the monotonic condition variable, wakes immediately
 * with KL_ONLINE_FAILED on connection loss, and cancels via
 * kl_online_accounts_cancel if cancel is triggered or the timeout expires.
 */
unsigned
ol_accounts_token(
	struct ol_accounts *accounts,
	const char *id,
	unsigned use,
	uint64_t rejected,
	struct ol_cancel *cancel,
	struct ol_token *token,
	uint32_t *retry_after)
{
	struct accounts_waiter waiter;
	struct timespec ts;
	int64_t now;
	int64_t deadline;
	int64_t wake_ms;
	uint32_t req;
	int err;
	int cancelled;
	int timed_out;
	unsigned result;

	/* Clears caller outputs before validating inputs. */
	if (retry_after != NULL)
		*retry_after = 0U;
	if (token != NULL)
		memset(token, 0, sizeof(*token));
	if (accounts == NULL || id == NULL || token == NULL)
		return KL_ONLINE_FAILED;

	/* Fails fast when already cancelled before sending a request. */
	if (cancel != NULL && ol_cancel_is_set(cancel) != 0)
		return KL_ONLINE_CANCELLED;

	/* Initializes the stack waiter and registers the request under lock. */
	memset(&waiter, 0, sizeof(waiter));
	waiter.result = KL_ONLINE_FAILED;
	waiter.token = token;

	(void)pthread_mutex_lock(&accounts->lock);

	/* Refuses new requests once the handle is closing. */
	if (accounts->closing != 0) {
		(void)pthread_mutex_unlock(&accounts->lock);
		return KL_ONLINE_FAILED;
	}

	/* Queues the token request on the underlying accountd client. */
	req = 0U;
	err = kl_online_accounts_token(accounts->kl, id, use, rejected, &req);
	if (err != 0 || req == 0U) {
		(void)pthread_mutex_unlock(&accounts->lock);
		return KL_ONLINE_FAILED;
	}

	/* Links the waiter so the worker thread can match replies by request number. */
	waiter.request = req;
	waiter.prev = accounts->waiters_tail;
	waiter.next = NULL;
	if (accounts->waiters_tail != NULL) {
		accounts->waiters_tail->next = &waiter;
	} else {
		accounts->waiters_head = &waiter;
	}
	accounts->waiters_tail = &waiter;
	accounts->active_waiters++;

	/* Waits until the answer arrives, the handle closes, cancel fires, or 40s elapse. */
	deadline = ol_clock_ms() + (int64_t)ACCOUNTS_TOKEN_TIMEOUT_MS;
	cancelled = 0;
	timed_out = 0;
	while (waiter.done == 0) {
		if (accounts->closing != 0) {
			waiter.result = KL_ONLINE_FAILED;
			waiter.done = 1;
			break;
		}
		if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
			cancelled = 1;
			break;
		}
		now = ol_clock_ms();
		if (now >= deadline) {
			timed_out = 1;
			break;
		}
		wake_ms = deadline;
		if (cancel != NULL && now + (int64_t)ACCOUNTS_WAIT_SLICE_MS < wake_ms)
			wake_ms = now + (int64_t)ACCOUNTS_WAIT_SLICE_MS;
		accounts_ms_to_timespec(wake_ms, &ts);
		(void)pthread_cond_timedwait(&accounts->cond, &accounts->lock, &ts);
	}

	/* Unlinks the stack waiter before returning or issuing daemon cancellation. */
	accounts_unlink_waiter(accounts, &waiter);
	accounts->active_waiters--;
	if (accounts->closing != 0 && accounts->active_waiters == 0U)
		(void)pthread_cond_broadcast(&accounts->cond);

	result = waiter.result;
	if (retry_after != NULL)
		*retry_after = waiter.retry_after;

	(void)pthread_mutex_unlock(&accounts->lock);

	/* Cancels the in-flight daemon request if the waiter left due to cancel or timeout. */
	if (cancelled != 0) {
		(void)kl_online_accounts_cancel(accounts->kl, req);
		ol_token_clear(token);
		return KL_ONLINE_CANCELLED;
	}
	if (timed_out != 0) {
		(void)kl_online_accounts_cancel(accounts->kl, req);
		ol_token_clear(token);
		return KL_ONLINE_FAILED;
	}

	/* Returns the completed KL_ONLINE_* result from accountd. */
	return result;
}

/*
 * Wipes secret and user buffers inside token and releases their storage.
 */
void
ol_token_clear(
	struct ol_token *token)
{
	/* Ignores a NULL token safely. */
	if (token == NULL)
		return;

	/* Wipes and frees the secret material. */
	if (token->secret != NULL) {
		OPENSSL_cleanse(token->secret, token->length + 1U);
		free(token->secret);
	}

	/* Wipes and frees the user string. */
	if (token->user != NULL) {
		OPENSSL_cleanse(token->user, strlen(token->user) + 1U);
		free(token->user);
	}

	/* Clears all scalar fields including serial and expiry. */
	OPENSSL_cleanse(token, sizeof(*token));
}

/*
 * Returns a monotonic epoch incremented whenever the account cache receives a
 * CHANGED notice or updated account list.
 */
uint64_t
ol_accounts_epoch(
	struct ol_accounts *accounts)
{
	uint64_t epoch;

	/* Treats a NULL handle as epoch zero. */
	if (accounts == NULL)
		return 0U;

	/* Reads the current epoch under lock. */
	(void)pthread_mutex_lock(&accounts->lock);

	epoch = accounts->epoch;

	(void)pthread_mutex_unlock(&accounts->lock);

	/* Returns the observed epoch. */
	return epoch;
}

/* Copies src into dst truncated safely to room - 1 bytes. */
static void
accounts_copy_string(
	char *dst,
	size_t room,
	const char *src)
{
	size_t len;

	if (room == 0U)
		return;
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	len = strlen(src);
	if (len >= room)
		len = room - 1U;
	memcpy(dst, src, len);
	dst[len] = '\0';
}

/* Returns 1 when two account snapshots differ in count or any public field. */
static int
accounts_list_differs(
	const struct ol_account *left,
	size_t left_count,
	const struct ol_account *right,
	size_t right_count)
{
	size_t i;

	if (left_count != right_count)
		return 1;
	for (i = 0U; i < left_count; i++) {
		if (strcmp(left[i].id, right[i].id) != 0)
			return 1;
		if (left[i].service != right[i].service)
			return 1;
		if (left[i].uses != right[i].uses)
			return 1;
		if (left[i].state != right[i].state)
			return 1;
		if (strcmp(left[i].address, right[i].address) != 0)
			return 1;
	}
	return 0;
}

/* Unlinks waiter from the handle's doubly linked waiter list (lock held). */
static void
accounts_unlink_waiter(
	struct ol_accounts *accounts,
	struct accounts_waiter *waiter)
{
	if (waiter->prev != NULL) {
		waiter->prev->next = waiter->next;
	} else {
		accounts->waiters_head = waiter->next;
	}
	if (waiter->next != NULL) {
		waiter->next->prev = waiter->prev;
	} else {
		accounts->waiters_tail = waiter->prev;
	}
	waiter->prev = NULL;
	waiter->next = NULL;
}

/* Wakes every waiting token caller with result when the connection is lost. */
static void
accounts_fail_all_waiters(
	struct ol_accounts *accounts,
	unsigned result)
{
	struct accounts_waiter *waiter;

	(void)pthread_mutex_lock(&accounts->lock);

	for (waiter = accounts->waiters_head;
	     waiter != NULL;
	     waiter = waiter->next) {
		if (waiter->done == 0) {
			waiter->result = result;
			waiter->done = 1;
		}
	}
	accounts->pending_list_req = 0U;
	accounts->need_relist = 0;
	(void)pthread_cond_broadcast(&accounts->cond);

	(void)pthread_mutex_unlock(&accounts->lock);
}

/* Populates token from a successful KL_ONLINE_ANSWER_TOKEN answer. */
static unsigned
accounts_fill_token(
	const struct kl_online_answer *answer,
	struct ol_token *token)
{
	size_t user_len;

	if (answer->secret == NULL)
		return KL_ONLINE_FAILED;

	/* Allocates an owned NUL-terminated copy of the secret bytes. */
	token->secret = malloc(answer->secret_length + 1U);
	if (token->secret == NULL)
		return KL_ONLINE_FAILED;
	if (answer->secret_length > 0U)
		memcpy(token->secret, answer->secret, answer->secret_length);
	token->secret[answer->secret_length] = '\0';
	token->length = answer->secret_length;
	token->password = answer->password;
	token->serial = answer->serial;

	/* Copies the optional IMAP user name when provided by accountd. */
	if (answer->user != NULL) {
		user_len = strlen(answer->user);
		token->user = malloc(user_len + 1U);
		if (token->user == NULL) {
			ol_token_clear(token);
			return KL_ONLINE_FAILED;
		}
		memcpy(token->user, answer->user, user_len + 1U);
	}

	/* Passwords are never retained across calls (until == 0). */
	if (answer->password != 0 || answer->valid == 0U) {
		token->until = 0;
	} else {
		token->until = ol_clock_ms() + (int64_t)answer->valid * 1000;
	}

	return KL_ONLINE_OK;
}

/* Applies a KL_ONLINE_ANSWER_ACCOUNTS reply without clearing prior data on failure. */
static void
accounts_handle_accounts(
	struct ol_accounts *accounts,
	const struct kl_online_answer *answer)
{
	struct ol_account *next_items;
	struct ol_account *old_items;
	size_t old_count;
	size_t i;
	int notify_changed;

	/* Clears pending LIST tracking when this reply matches it. */
	(void)pthread_mutex_lock(&accounts->lock);

	if (answer->request == accounts->pending_list_req)
		accounts->pending_list_req = 0U;

	/* Preserves the previous snapshot if LIST failed or was cancelled. */
	if (answer->result != KL_ONLINE_OK) {
		(void)pthread_mutex_unlock(&accounts->lock);
		return;
	}

	(void)pthread_mutex_unlock(&accounts->lock);

	/* Builds the new account array outside the lock. */
	next_items = NULL;
	if (answer->account_count > 0U) {
		next_items = calloc(answer->account_count, sizeof(*next_items));
		if (next_items == NULL)
			return;
		for (i = 0U; i < answer->account_count; i++) {
			const struct kl_online_account *src;

			src = answer->accounts[i];
			if (src == NULL)
				continue;
			accounts_copy_string(next_items[i].id, sizeof(next_items[i].id), src->id);
			next_items[i].service = src->service;
			next_items[i].uses = src->uses;
			next_items[i].state = src->state;
			accounts_copy_string(next_items[i].address, sizeof(next_items[i].address), src->address);
		}
	}

	/* Swaps the new snapshot in and checks whether the list actually changed. */
	(void)pthread_mutex_lock(&accounts->lock);

	old_items = accounts->items;
	old_count = accounts->count;
	notify_changed = 0;
	if (accounts->known == 0 ||
	    accounts_list_differs(old_items, old_count, next_items, answer->account_count) != 0)
		notify_changed = 1;
	accounts->items = next_items;
	accounts->count = answer->account_count;
	accounts->known = 1;
	accounts->epoch++;

	(void)pthread_mutex_unlock(&accounts->lock);

	/* Frees the replaced snapshot and invokes the user callback outside locks. */
	if (old_items != NULL) {
		OPENSSL_cleanse(old_items, old_count * sizeof(*old_items));
		free(old_items);
	}
	if (notify_changed != 0 && accounts->changed != NULL)
		accounts->changed(accounts->context);
}

/* Matches a KL_ONLINE_ANSWER_TOKEN reply to its waiting caller by request number. */
static void
accounts_handle_token(
	struct ol_accounts *accounts,
	const struct kl_online_answer *answer)
{
	struct accounts_waiter *waiter;
	unsigned result;

	(void)pthread_mutex_lock(&accounts->lock);

	/* Finds the waiter matching this request number. */
	for (waiter = accounts->waiters_head;
	     waiter != NULL;
	     waiter = waiter->next) {
		if (waiter->request == answer->request && waiter->done == 0)
			break;
	}
	if (waiter != NULL) {
		if (answer->result == KL_ONLINE_OK) {
			result = accounts_fill_token(answer, waiter->token);
		} else {
			result = answer->result;
			waiter->retry_after = answer->retry_after;
		}
		waiter->result = result;
		waiter->done = 1;
		(void)pthread_cond_broadcast(&accounts->cond);
	}

	(void)pthread_mutex_unlock(&accounts->lock);
}

/* Processes one answer taken by the dedicated worker thread. */
static void
accounts_dispatch_answer(
	struct ol_accounts *accounts,
	struct kl_online_answer *answer)
{
	switch (answer->kind) {
	case KL_ONLINE_ANSWER_ACCOUNTS:
		accounts_handle_accounts(accounts, answer);
		break;
	case KL_ONLINE_ANSWER_TOKEN:
		accounts_handle_token(accounts, answer);
		break;
	case KL_ONLINE_ANSWER_CHANGED:
		(void)pthread_mutex_lock(&accounts->lock);
		accounts->epoch++;
		accounts->need_relist = 1;
		(void)pthread_mutex_unlock(&accounts->lock);
		break;
	case KL_ONLINE_ANSWER_LOST:
		accounts_fail_all_waiters(accounts, KL_ONLINE_FAILED);
		break;
	default:
		break;
	}
}

/* Dedicated worker loop driving kl_online_accounts_wait and take. */
static void *
accounts_worker(
	void *arg)
{
	struct ol_accounts *accounts;
	struct kl_online_answer *answer;
	uint32_t list_req;
	int need_list;
	int closing;
	int error;

	accounts = arg;

	/* Requests the initial full account snapshot at startup. */
	list_req = 0U;
	error = kl_online_accounts_list(accounts->kl, 0U, &list_req);
	if (error == 0) {
		(void)pthread_mutex_lock(&accounts->lock);
		accounts->pending_list_req = list_req;
		(void)pthread_mutex_unlock(&accounts->lock);
	}

	/* Drains answers until ol_accounts_close sets closing. */
	for (;;) {
		(void)pthread_mutex_lock(&accounts->lock);
		closing = accounts->closing;
		(void)pthread_mutex_unlock(&accounts->lock);
		if (closing != 0)
			break;

		/* Waits briefly for incoming daemon answers so close finishes promptly. */
		(void)kl_online_accounts_wait(accounts->kl, ACCOUNTS_WAIT_SLICE_MS);

		/* Takes and dispatches every queued answer on this thread only. */
		while (kl_online_accounts_take(accounts->kl, &answer) > 0) {
			accounts_dispatch_answer(accounts, answer);
			kl_online_answer_free(answer);
		}

		/* Issues a follow-up LIST if CHANGED arrived and no LIST is in flight. */
		(void)pthread_mutex_lock(&accounts->lock);
		need_list = 0;
		if (accounts->closing == 0 &&
		    accounts->need_relist != 0 &&
		    accounts->pending_list_req == 0U) {
			need_list = 1;
			accounts->need_relist = 0;
		}
		(void)pthread_mutex_unlock(&accounts->lock);

		if (need_list != 0) {
			list_req = 0U;
			error = kl_online_accounts_list(accounts->kl, 0U, &list_req);
			if (error == 0) {
				(void)pthread_mutex_lock(&accounts->lock);
				accounts->pending_list_req = list_req;
				(void)pthread_mutex_unlock(&accounts->lock);
			} else {
				(void)pthread_mutex_lock(&accounts->lock);
				accounts->need_relist = 1;
				(void)pthread_mutex_unlock(&accounts->lock);
			}
		}
	}

	/* Wakes any straggling waiters when shutting down. */
	accounts_fail_all_waiters(accounts, KL_ONLINE_FAILED);
	return NULL;
}

/* Converts a monotonic millisecond timestamp into a struct timespec. */
static void
accounts_ms_to_timespec(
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
