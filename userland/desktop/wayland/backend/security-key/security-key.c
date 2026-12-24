/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interface of the security keys' operations
 * (kl_backend_security_key_*): the request copied into an operation, the
 * worker thread started on it, the answers the event loop copies in and the
 * events it takes, and the end of the operation.
 *
 * An operation is kept by two references, the event loop's and the worker's,
 * so close never waits.  Beside the operations, this file counts those whose
 * threads have not ended and the key nodes that closed operations still hold.
 */

#include "userland/desktop/wayland/backend/security-key/security-key-private.h"

#include "userland/desktop/portable.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* The counts of all operations, under their own lock; the wake is set up at the first start, on the monotonic clock. */
static pthread_mutex_t sk_counts_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sk_counts_wake;
static int sk_counts_ready;
static unsigned sk_live;
static unsigned sk_nodes;

static int sk_request_valid(const struct kl_backend_security_key_request *request);
static int sk_request_copy(struct kl_backend_security_key *operation, const struct kl_backend_security_key_request *request);
static int sk_credentials_copy(struct kl_backend_security_key *operation, const struct kl_backend_security_key_request *request);
static int sk_record_init(struct kl_backend_security_key *operation);
static int sk_secret_init(struct kl_backend_security_key *operation);
static int sk_cond_init(pthread_cond_t *condition);
static void sk_deadline(struct timespec *deadline, unsigned milliseconds);
static int sk_live_begin(void);
static int sk_worker_start(struct kl_backend_security_key *operation);
static void sk_push_locked(struct kl_backend_security_key *operation, const struct kl_backend_security_key_event *event);
static void sk_wake(const struct kl_backend_security_key *operation);
static void sk_free(struct kl_backend_security_key *operation);

/*
 * Starts an operation and returns at once.
 */
int
kl_backend_security_key_start(
	const struct kl_backend_security_key_request *request,
	struct kl_backend_security_key **operation)
{
	struct kl_backend_security_key *record;
	uint64_t now;
	int descriptor;
	int error;

	/* What is asked must make sense. */
	if (operation != NULL)
		*operation = NULL;
	if (request == NULL || operation == NULL)
		return EINVAL;
	error = sk_request_valid(request);
	if (error != 0)
		return error;

	/* The record, with its lock and wake. */
	record = calloc(1U, sizeof(*record));
	if (record == NULL)
		return ENOMEM;
	error = sk_record_init(record);
	if (error != 0) {
		free(record);
		return error;
	}

	/* The copy of the request, which the caller's pointers do not outlive, and the page of the secrets. */
	error = sk_request_copy(record, request);
	if (error != 0) {
		sk_free(record);
		return error;
	}
	error = sk_secret_init(record);
	if (error != 0) {
		sk_free(record);
		return error;
	}

	/* The compositor's threads, and a wake of this operation's own that outlives the backend's. */
	kl_backend_threads(&record->threads);
	if (record->threads.wake_descriptor >= 0) {
		descriptor = fcntl(record->threads.wake_descriptor, F_DUPFD_CLOEXEC, 0);
		if (descriptor < 0) {
			record->threads.wake_descriptor = -1;
			sk_free(record);
			return EAGAIN;
		}
		record->threads.wake_descriptor = descriptor;
	}

	/* The end of the operation's time. */
	now = sk_now_ms();
	record->deadline_ms = now + request->timeout_ms;

	/* A place among the operations whose threads have not ended. */
	error = sk_live_begin();
	if (error != 0) {
		sk_free(record);
		return error;
	}

	/* The event loop's reference and the worker's. */
	record->references = 2;
	error = sk_worker_start(record);
	if (error != 0) {
		sk_live_ended();
		sk_free(record);
		return EAGAIN;
	}

	/* Succeeded: the operation runs. */
	*operation = record;
	return 0;
}

/*
 * Lets the operation ask for a touch.
 */
void
kl_backend_security_key_show(
	struct kl_backend_security_key *operation)
{
	/* A record. */
	if (operation == NULL)
		return;

	/* The flag the worker waits for. */
	(void)pthread_mutex_lock(&operation->lock);

	if (!operation->show) {
		operation->show = 1;
		sk_signal_locked(operation);
	}

	(void)pthread_mutex_unlock(&operation->lock);
}

/*
 * Answers the PIN the operation asks for.
 */
int
kl_backend_security_key_pin(
	struct kl_backend_security_key *operation,
	const char *pin)
{
	size_t length;

	/* A record and a PIN that fits, before the lock. */
	if (operation == NULL || pin == NULL)
		return EINVAL;
	length = strlen(pin);
	if (length == 0U || length >= SK_PIN_MAX)
		return EINVAL;

	/* Copied into the locked page, only while it is asked for. */
	(void)pthread_mutex_lock(&operation->lock);

	if (!operation->pin_wanted || operation->pin_given) {
		(void)pthread_mutex_unlock(&operation->lock);
		return EAGAIN;
	}

	/* A question the event loop has not taken yet was never shown: the PIN was typed for another. */
	if (operation->question_taken != operation->pin_question) {
		(void)pthread_mutex_unlock(&operation->lock);
		return EINVAL;
	}

	/* The worker takes it from the page. */
	memcpy(operation->secret->pin, pin, length + 1U);
	operation->pin_given = 1;
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);

	/* Succeeded: the worker has it. */
	return 0;
}

/*
 * Answers which account the sign-in is for.
 */
int
kl_backend_security_key_account(
	struct kl_backend_security_key *operation,
	unsigned index)
{
	/* A record. */
	if (operation == NULL)
		return EINVAL;

	/* The choice, only while it is asked for. */
	(void)pthread_mutex_lock(&operation->lock);

	if (!operation->account_wanted) {
		(void)pthread_mutex_unlock(&operation->lock);
		return EAGAIN;
	}
	if (index >= operation->account_count) {
		(void)pthread_mutex_unlock(&operation->lock);
		return EINVAL;
	}
	operation->account_index = index;
	operation->account_given = 1;
	operation->account_wanted = 0;
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);

	/* Succeeded: the worker has it. */
	return 0;
}

/*
 * Has the keys listed again at once.
 */
void
kl_backend_security_key_keys_changed(
	struct kl_backend_security_key *operation)
{
	/* A record. */
	if (operation == NULL)
		return;

	/* The worker looks at the flag at its next turn, which this wakes it for. */
	(void)pthread_mutex_lock(&operation->lock);

	operation->rescan = 1;
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);
}

/*
 * Takes the oldest event that waits.
 */
int
kl_backend_security_key_take(
	struct kl_backend_security_key *operation,
	struct kl_backend_security_key_event *event)
{
	/* A record and a place for the event. */
	if (operation == NULL || event == NULL)
		return 0;

	/* The oldest, if any waits. */
	(void)pthread_mutex_lock(&operation->lock);

	if (operation->event_count == 0U) {
		(void)pthread_mutex_unlock(&operation->lock);
		return 0;
	}
	*event = operation->events[operation->event_first];
	operation->event_first = (operation->event_first + 1U) % SK_EVENTS_MAX;
	operation->event_count--;

	/* The PIN asked for is now the one the person is shown. */
	if (event->kind == KL_BACKEND_SECURITY_KEY_EVENT_STATE && event->state == KL_BACKEND_SECURITY_KEY_STATE_PIN)
		operation->question_taken = event->question;

	(void)pthread_mutex_unlock(&operation->lock);

	/* The last one is taken: the answer may be read. */
	if (event->kind == KL_BACKEND_SECURITY_KEY_EVENT_DONE && event->end == KL_BACKEND_SECURITY_KEY_END_OK)
		operation->done_taken = 1;

	/* Succeeded: one event. */
	return 1;
}

/*
 * Reads one of the accounts the keys gave.
 */
int
kl_backend_security_key_account_read(
	struct kl_backend_security_key *operation,
	unsigned index,
	struct kl_backend_security_key_account *account)
{
	/* A record and a place for the account. */
	if (operation == NULL || account == NULL)
		return EINVAL;

	/* The accounts are there from STATE_ACCOUNT on. */
	(void)pthread_mutex_lock(&operation->lock);

	if (!operation->accounts_ready || index >= operation->account_count) {
		(void)pthread_mutex_unlock(&operation->lock);
		return EINVAL;
	}
	*account = operation->accounts[index];

	(void)pthread_mutex_unlock(&operation->lock);

	/* Succeeded: the account. */
	return 0;
}

/*
 * Gives the answer of an operation that ended well.
 */
const struct kl_backend_security_key_result *
kl_backend_security_key_result(
	const struct kl_backend_security_key *operation)
{
	/* The answer was written before the DONE event the event loop took. */
	if (operation == NULL || !operation->done_taken)
		return NULL;
	if (!operation->result_ready)
		return NULL;

	/* Succeeded: the answer. */
	return &operation->result.view;
}

/*
 * Cancels the operation and lets it go without waiting.
 */
void
kl_backend_security_key_close(
	struct kl_backend_security_key *operation)
{
	/* A record. */
	if (operation == NULL)
		return;

	/* Its nodes count as held by a closed operation from now on. */
	(void)pthread_mutex_lock(&sk_counts_lock);

	operation->closed = 1;
	sk_nodes += operation->nodes;

	(void)pthread_mutex_unlock(&sk_counts_lock);

	/* The cancel; a PIN no key's thread is using is wiped here. */
	(void)pthread_mutex_lock(&operation->lock);

	operation->cancelled = 1;
	operation->pin_wanted = 0;
	operation->account_wanted = 0;
	if (operation->pin_user == 0U)
		pk_crypto_wipe(operation->secret->pin, sizeof(operation->secret->pin));
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);

	/* The event loop's reference. */
	sk_release(operation);
}

/*
 * Tells whether the closed operations' threads hold no key's node any more.
 */
int
kl_backend_security_key_released(
	void)
{
	int released;

	/* The count under its lock. */
	(void)pthread_mutex_lock(&sk_counts_lock);

	released = 1;
	if (sk_nodes != 0U)
		released = 0;

	(void)pthread_mutex_unlock(&sk_counts_lock);

	/* Succeeded: whether. */
	return released;
}

/*
 * Waits for the threads of every operation to end.
 */
int
kl_backend_security_key_finish(
	unsigned timeout_ms)
{
	struct timespec deadline;
	int error;
	int waited;

	/* No start has been made: nothing runs, and the wake is not set up. */
	(void)pthread_mutex_lock(&sk_counts_lock);

	if (!sk_counts_ready) {
		(void)pthread_mutex_unlock(&sk_counts_lock);
		return 0;
	}

	/* Until the last worker ended, or the time. */
	sk_deadline(&deadline, timeout_ms);
	waited = 0;
	while (sk_live != 0U) {
		error = pthread_cond_timedwait(&sk_counts_wake, &sk_counts_lock, &deadline);
		if (error == ETIMEDOUT) {
			waited = 1;
			break;
		}
	}
	if (waited && sk_live == 0U)
		waited = 0;

	(void)pthread_mutex_unlock(&sk_counts_lock);

	/* Threads still run. */
	if (waited)
		return ETIMEDOUT;

	/* Succeeded: all ended. */
	return 0;
}

/*
 * Reads the clock that only goes forward, in milliseconds.
 */
uint64_t
sk_now_ms(
	void)
{
	struct timespec now;

	/* The monotonic clock. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/*
 * Wakes every thread that waits on the operation; the caller holds the lock.
 */
void
sk_signal_locked(
	struct kl_backend_security_key *operation)
{
	/* A waiter that looked before this change sees the count moved and does not sleep. */
	operation->signals++;
	(void)pthread_cond_broadcast(&operation->wake);
}

/*
 * Sleeps until something changed since the count *seen, or a time.
 */
void
sk_wait(
	struct kl_backend_security_key *operation,
	unsigned *seen,
	unsigned milliseconds)
{
	struct timespec deadline;
	int error;

	/* The wake, unless a change came since the caller last looked. */
	sk_deadline(&deadline, milliseconds);
	(void)pthread_mutex_lock(&operation->lock);

	while (operation->signals == *seen) {
		error = pthread_cond_timedwait(&operation->wake, &operation->lock, &deadline);
		if (error == ETIMEDOUT)
			break;
	}
	*seen = operation->signals;

	(void)pthread_mutex_unlock(&operation->lock);
}

/*
 * Queues an event and wakes the compositor.
 */
void
sk_event_push(
	struct kl_backend_security_key *operation,
	const struct kl_backend_security_key_event *event)
{
	/* The queue under the lock. */
	(void)pthread_mutex_lock(&operation->lock);

	sk_push_locked(operation, event);

	(void)pthread_mutex_unlock(&operation->lock);

	/* The event loop takes it at its next turn. */
	sk_wake(operation);
}

/*
 * Queues a state, unless it is the one told last.
 */
void
sk_state_push(
	struct kl_backend_security_key *operation,
	unsigned state,
	unsigned keys,
	unsigned retries,
	int wrong,
	unsigned accounts)
{
	struct kl_backend_security_key_event event;
	const struct kl_backend_security_key_event *last;

	/* The state as an event. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_BACKEND_SECURITY_KEY_EVENT_STATE;
	event.state = state;
	event.keys = keys;
	event.retries = retries;
	event.wrong = wrong;
	event.accounts = accounts;

	/* Told and remembered under the operation's lock. */
	(void)pthread_mutex_lock(&operation->lock);

	/* A PIN asked for again is another question, told even with the same numbers. */
	if (state == KL_BACKEND_SECURITY_KEY_STATE_PIN)
		event.question = operation->pin_question;

	/* The same state with the same numbers is not told twice. */
	last = &operation->last_state;
	if (operation->state_told && last->state == state && last->keys == keys && last->retries == retries &&
	    last->wrong == wrong && last->accounts == accounts && last->question == event.question) {
		(void)pthread_mutex_unlock(&operation->lock);
		return;
	}
	operation->last_state = event;
	operation->state_told = 1;
	sk_push_locked(operation, &event);

	(void)pthread_mutex_unlock(&operation->lock);

	/* The event loop takes it at its next turn. */
	sk_wake(operation);
}

/*
 * Counts a node about to be opened: 0, or ECANCELED once the operation is
 * closed, which opens no more (released() has told the compositor the keys
 * are free).
 */
int
sk_node_opening(
	struct kl_backend_security_key *operation)
{
	int error;

	/* Counted before the node is opened. */
	error = 0;
	(void)pthread_mutex_lock(&sk_counts_lock);

	if (operation->closed)
		error = ECANCELED;
	else
		operation->nodes++;

	(void)pthread_mutex_unlock(&sk_counts_lock);

	/* Succeeded or not: the errno value. */
	return error;
}

/*
 * Counts a node closed (or not opened after all), and wakes the compositor when no closed operation holds one.
 */
void
sk_node_closed(
	struct kl_backend_security_key *operation)
{
	int last;

	/* The counts. */
	last = 0;
	(void)pthread_mutex_lock(&sk_counts_lock);

	operation->nodes--;
	if (operation->closed) {
		sk_nodes--;
		if (sk_nodes == 0U)
			last = 1;
	}

	(void)pthread_mutex_unlock(&sk_counts_lock);

	/* The compositor may look at released again. */
	if (last)
		sk_wake(operation);
}

/*
 * Counts an operation's threads ended.
 */
void
sk_live_ended(
	void)
{
	/* The count, and whoever waits for it. */
	(void)pthread_mutex_lock(&sk_counts_lock);

	sk_live--;
	(void)pthread_cond_broadcast(&sk_counts_wake);

	(void)pthread_mutex_unlock(&sk_counts_lock);
}

/*
 * Lets a reference go, and frees the operation with the last.
 */
void
sk_release(
	struct kl_backend_security_key *operation)
{
	int left;

	/* Counted without the lock: the last one destroys it. */
	left = portable_atomic_sub_fetch(&operation->references, 1, PORTABLE_ACQ_REL);
	if (left != 0)
		return;

	/* The last reference. */
	sk_free(operation);
}

/* Tells whether the request's values and limits are right: 0 or EINVAL. */
static int
sk_request_valid(
	const struct kl_backend_security_key_request *request)
{
	const struct kl_backend_security_key_credential *credential;
	size_t length;
	size_t index;

	/* What it does, and the values of the fields that name a choice. */
	if (request->operation != KL_BACKEND_SECURITY_KEY_GET && request->operation != KL_BACKEND_SECURITY_KEY_CREATE)
		return EINVAL;
	if (request->user_verification > KL_BACKEND_SECURITY_KEY_REQUIRED ||
	    request->resident_key > KL_BACKEND_SECURITY_KEY_REQUIRED ||
	    request->attachment > KL_BACKEND_SECURITY_KEY_CROSS)
		return EINVAL;
	if (request->timeout_ms == 0U)
		return EINVAL;

	/* The relying party, the origin's host and the appid. */
	if (request->rp_id == NULL || request->origin_host == NULL)
		return EINVAL;
	length = strlen(request->rp_id);
	if (length == 0U || length > SK_RP_ID_MAX)
		return EINVAL;
	length = strlen(request->origin_host);
	if (length > SK_RP_ID_MAX)
		return EINVAL;
	if (request->appid != NULL) {
		length = strlen(request->appid);
		if (length > SK_APPID_MAX)
			return EINVAL;
	}

	/* The credentials named. */
	if (request->credential_count > KL_BACKEND_SECURITY_KEY_CREDENTIALS_MAX)
		return EINVAL;
	if (request->credential_count != 0U && request->credentials == NULL)
		return EINVAL;
	for (index = 0U;
	     index < request->credential_count;
	     index++) {
		credential = &request->credentials[index];
		if (credential->id == NULL || credential->size == 0U || credential->size > KL_BACKEND_SECURITY_KEY_ID_MAX)
			return EINVAL;
	}

	/* The algorithms. */
	if (request->algorithm_count > KL_BACKEND_SECURITY_KEY_ALGORITHMS_MAX)
		return EINVAL;
	if (request->algorithm_count != 0U && request->algorithms == NULL)
		return EINVAL;

	/* A registration names the user and at least one algorithm. */
	if (request->operation == KL_BACKEND_SECURITY_KEY_CREATE) {
		if (request->algorithm_count == 0U)
			return EINVAL;
		if (request->user_id == NULL || request->user_id_size == 0U || request->user_id_size > SK_USER_ID_MAX)
			return EINVAL;
		if (request->user_name == NULL)
			return EINVAL;
		length = strlen(request->user_name);
		if (length > SK_TEXT_MAX)
			return EINVAL;
		if (request->user_display_name != NULL) {
			length = strlen(request->user_display_name);
			if (length > SK_TEXT_MAX)
				return EINVAL;
		}
	}

	/* Succeeded: the request is well formed. */
	return 0;
}

/* Copies the request into the operation: 0 or ENOMEM. */
static int
sk_request_copy(
	struct kl_backend_security_key *operation,
	const struct kl_backend_security_key_request *request)
{
	int error;

	/* The plain values. */
	operation->operation = request->operation;
	memcpy(operation->client_data_hash, request->client_data_hash, sizeof(operation->client_data_hash));
	operation->user_verification = request->user_verification;
	operation->resident_key = request->resident_key;
	operation->attachment = request->attachment;
	operation->keep_attestation = request->keep_attestation;

	/* The strings of the relying party. */
	operation->rp_id = strdup(request->rp_id);
	if (operation->rp_id == NULL)
		return ENOMEM;
	operation->origin_host = strdup(request->origin_host);
	if (operation->origin_host == NULL)
		return ENOMEM;
	if (request->appid != NULL) {
		operation->appid = strdup(request->appid);
		if (operation->appid == NULL)
			return ENOMEM;
	}

	/* The credentials. */
	error = sk_credentials_copy(operation, request);
	if (error != 0)
		return error;

	/* The algorithms. */
	if (request->algorithm_count != 0U) {
		operation->algorithms = calloc(request->algorithm_count, sizeof(*operation->algorithms));
		if (operation->algorithms == NULL)
			return ENOMEM;
		memcpy(operation->algorithms, request->algorithms, request->algorithm_count * sizeof(*operation->algorithms));
		operation->algorithm_count = request->algorithm_count;
	}

	/* The user of a registration. */
	if (request->operation == KL_BACKEND_SECURITY_KEY_CREATE) {
		memcpy(operation->user_id, request->user_id, request->user_id_size);
		operation->user_id_size = request->user_id_size;
		operation->user_name = strdup(request->user_name);
		if (operation->user_name == NULL)
			return ENOMEM;
		if (request->user_display_name != NULL) {
			operation->user_display_name = strdup(request->user_display_name);
			if (operation->user_display_name == NULL)
				return ENOMEM;
		}
	}

	/* Succeeded: the operation holds all of the request. */
	return 0;
}

/* Copies the credentials into one block, with the arrays libpasskey takes: 0 or ENOMEM. */
static int
sk_credentials_copy(
	struct kl_backend_security_key *operation,
	const struct kl_backend_security_key_request *request)
{
	size_t total;
	size_t offset;
	size_t index;

	/* None. */
	if (request->credential_count == 0U)
		return 0;

	/* One block for every ID, and the three arrays. */
	total = 0U;
	for (index = 0U;
	     index < request->credential_count;
	     index++)
		total += request->credentials[index].size;
	operation->credential_data = calloc(1U, total);
	operation->credentials = calloc(request->credential_count, sizeof(*operation->credentials));
	operation->credential_ids = calloc(request->credential_count, sizeof(*operation->credential_ids));
	operation->credential_sizes = calloc(request->credential_count, sizeof(*operation->credential_sizes));
	if (operation->credential_data == NULL || operation->credentials == NULL || operation->credential_ids == NULL ||
	    operation->credential_sizes == NULL)
		return ENOMEM;

	/* Each ID, after the one before. */
	offset = 0U;
	for (index = 0U;
	     index < request->credential_count;
	     index++) {
		memcpy(operation->credential_data + offset, request->credentials[index].id, request->credentials[index].size);
		operation->credentials[index].id = operation->credential_data + offset;
		operation->credentials[index].size = request->credentials[index].size;
		operation->credential_ids[index] = operation->credential_data + offset;
		operation->credential_sizes[index] = request->credentials[index].size;
		offset += request->credentials[index].size;
	}
	operation->credential_count = request->credential_count;

	/* Succeeded: copied. */
	return 0;
}

/* Sets up the lock and the wake of a new operation: 0 or an errno value. */
static int
sk_record_init(
	struct kl_backend_security_key *operation)
{
	int error;

	/* No wake descriptor and no nodes yet. */
	operation->threads.wake_descriptor = -1;

	/* The lock, and the wake on the monotonic clock. */
	error = pthread_mutex_init(&operation->lock, NULL);
	if (error != 0)
		return error;
	error = sk_cond_init(&operation->wake);
	if (error != 0) {
		(void)pthread_mutex_destroy(&operation->lock);
		return error;
	}

	/* Succeeded: set up. */
	return 0;
}

/* Takes the page of the secrets and locks it in memory: 0 or ENOMEM. */
static int
sk_secret_init(
	struct kl_backend_security_key *operation)
{
	long page;
	size_t size;
	void *memory;
	int result;

	/* Whole pages that hold the record. */
	page = sysconf(_SC_PAGESIZE);
	if (page <= 0)
		page = 4096;
	size = sizeof(*operation->secret);
	size = (size + (size_t)page - 1U) / (size_t)page * (size_t)page;
	memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (memory == MAP_FAILED)
		return ENOMEM;
	operation->secret = memory;
	operation->secret_size = size;

	/* Kept out of swap; without that the operation still runs: refusing would stop the sign-in, and the PIN is zeroed right after its use. */
	result = mlock(memory, size);
	if (result != 0)
		printf("KL SECURITY-KEY the PIN's page is not locked errno=%d\n", errno);

	/* Succeeded: the page. */
	return 0;
}

/* Sets up a condition variable that waits on the monotonic clock: 0 or an errno value. */
static int
sk_cond_init(
	pthread_cond_t *condition)
{
	pthread_condattr_t attributes;
	int error;

	/* The clock is chosen by the attributes. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(condition, &attributes);
	(void)pthread_condattr_destroy(&attributes);

	/* Succeeded or not: the errno value. */
	return error;
}

/* Gives the time on the monotonic clock some milliseconds from now. */
static void
sk_deadline(
	struct timespec *deadline,
	unsigned milliseconds)
{
	/* Now, moved on. */
	(void)clock_gettime(CLOCK_MONOTONIC, deadline);
	deadline->tv_sec += (time_t)(milliseconds / 1000U);
	deadline->tv_nsec += (long)(milliseconds % 1000U) * 1000000L;
	if (deadline->tv_nsec >= 1000000000L) {
		deadline->tv_sec++;
		deadline->tv_nsec -= 1000000000L;
	}
}

/* Takes a place among the operations whose threads have not ended: 0, EBUSY, or an errno value. */
static int
sk_live_begin(
	void)
{
	int error;

	/* The counts' wake is set up at the first start. */
	(void)pthread_mutex_lock(&sk_counts_lock);

	if (!sk_counts_ready) {
		error = sk_cond_init(&sk_counts_wake);
		if (error != 0) {
			(void)pthread_mutex_unlock(&sk_counts_lock);
			return EAGAIN;
		}
		sk_counts_ready = 1;
	}

	/* A closed operation whose keys are stuck still counts. */
	if (sk_live >= SK_LIVE_MAX) {
		(void)pthread_mutex_unlock(&sk_counts_lock);
		return EBUSY;
	}
	sk_live++;

	(void)pthread_mutex_unlock(&sk_counts_lock);

	/* Succeeded: a place. */
	return 0;
}

/* Starts the worker, a thread nobody joins: 0 or an errno value. */
static int
sk_worker_start(
	struct kl_backend_security_key *operation)
{
	pthread_attr_t attributes;
	pthread_t thread;
	sigset_t all;
	sigset_t previous;
	int error;

	/* Lent by the compositor. */
	if (operation->threads.start_detached != NULL) {
		error = operation->threads.start_detached("security-key", sk_run, operation);
		return error;
	}

	/* Without it, a detached thread of its own, with every signal blocked. */
	error = pthread_attr_init(&attributes);
	if (error != 0)
		return error;
	(void)pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	(void)sigfillset(&all);
	(void)pthread_sigmask(SIG_SETMASK, &all, &previous);
	error = pthread_create(&thread, &attributes, sk_run, operation);
	(void)pthread_sigmask(SIG_SETMASK, &previous, NULL);
	(void)pthread_attr_destroy(&attributes);

	/* Succeeded or not: the errno value. */
	return error;
}

/* Puts an event at the end of the queue, keeping a place for CHECKED and DONE; the caller holds the lock. */
static void
sk_push_locked(
	struct kl_backend_security_key *operation,
	const struct kl_backend_security_key_event *event)
{
	size_t last;
	size_t next;

	/* A state on a queue nearly full takes the place of the state before it. */
	if (event->kind == KL_BACKEND_SECURITY_KEY_EVENT_STATE && operation->event_count >= SK_EVENTS_MAX - 2U) {
		last = (operation->event_first + operation->event_count - 1U) % SK_EVENTS_MAX;
		if (operation->events[last].kind == KL_BACKEND_SECURITY_KEY_EVENT_STATE) {
			operation->events[last] = *event;
			return;
		}
	}

	/* The end of the queue. */
	if (operation->event_count >= SK_EVENTS_MAX)
		return;
	next = (operation->event_first + operation->event_count) % SK_EVENTS_MAX;
	operation->events[next] = *event;
	operation->event_count++;
}

/* Writes the byte that wakes the compositor's event loop; a full or closed pipe is let be. */
static void
sk_wake(
	const struct kl_backend_security_key *operation)
{
	static const uint8_t byte = 1U;
	ssize_t written;

	/* No wake: the compositor takes the events on its own turns. */
	if (operation->threads.wake_descriptor < 0)
		return;
	written = write(operation->threads.wake_descriptor, &byte, 1U);
	(void)written;
}

/* Wipes and frees an operation. */
static void
sk_free(
	struct kl_backend_security_key *operation)
{
	/* The secrets' page. */
	if (operation->secret != NULL) {
		pk_crypto_wipe(operation->secret, operation->secret_size);
		(void)munmap(operation->secret, operation->secret_size);
		operation->secret = NULL;
	}

	/* The wake of its own. */
	if (operation->threads.wake_descriptor >= 0)
		(void)close(operation->threads.wake_descriptor);

	/* The request's copy and the accounts. */
	free(operation->rp_id);
	free(operation->origin_host);
	free(operation->appid);
	free(operation->user_name);
	free(operation->user_display_name);
	free(operation->credential_data);
	free(operation->credentials);
	free(operation->credential_ids);
	free(operation->credential_sizes);
	free(operation->algorithms);
	if (operation->accounts != NULL) {
		pk_crypto_wipe(operation->accounts, operation->account_count * sizeof(*operation->accounts));
		free(operation->accounts);
	}

	/* The record, with the answer in it. */
	(void)pthread_cond_destroy(&operation->wake);
	(void)pthread_mutex_destroy(&operation->lock);
	pk_crypto_wipe(operation, sizeof(*operation));
	free(operation);
}
