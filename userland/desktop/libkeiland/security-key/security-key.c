/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interface of the security keys' operations (kl_security_key_*): a
 * request copied into a record, a worker thread started on it, and the
 * events and the answer the caller takes from its own thread.
 */

#include "security-key-private.h"

#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How big a stack the worker and its jobs have: the CTAP2 commands keep their messages on it. */
#define SK_STACK_SIZE	(512U * 1024U)

/* The longest user ID WebAuthn allows. */
#define SK_USER_ID_MAX	64U

static int sk_request_valid(const struct kl_security_key_request *request);
static int sk_request_copy(struct kl_security_key *operation, const struct kl_security_key_request *request);
static char *sk_string_copy(const char *text);
static void sk_free(struct kl_security_key *operation);
static void sk_push_locked(struct kl_security_key *operation, unsigned kind, unsigned keys, unsigned pin_retries, int pin_wrong, unsigned error);

/*
 * Tells what this system serves.
 */
unsigned
kl_security_key_capabilities(
	void)
{
	/* Keys on USB are served, and the program shows the prompts itself. */
	return KL_SECURITY_KEY_USB;
}

/*
 * Starts an operation and returns at once.
 */
int
kl_security_key_start(
	const struct kl_security_key_request *request,
	struct kl_security_key **operation)
{
	struct kl_security_key *record;
	struct kl_thread_options options;
	struct kl_thread *thread;
	struct pk_crypto_part part;
	int error;

	/* What is asked must make sense. */
	if (operation != NULL)
		*operation = NULL;
	if (request == NULL || operation == NULL)
		return EINVAL;
	error = sk_request_valid(request);
	if (error != 0)
		return error;

	/* The record, with its lock and its wake. */
	record = calloc(1U, sizeof(*record));
	if (record == NULL)
		return ENOMEM;
	error = kl_mutex_init(&record->lock);
	if (error != 0) {
		free(record);
		return error;
	}
	error = kl_cond_init(&record->wake);
	if (error != 0) {
		kl_mutex_destroy(&record->lock);
		free(record);
		return error;
	}

	/* The request's copy, which the pointers of the caller's do not outlive. */
	error = sk_request_copy(record, request);
	if (error != 0) {
		sk_free(record);
		return error;
	}

	/* The application parameters of U2F: the hashes of the relying party's ID and of the appid. */
	part.data = (const uint8_t *)record->rp_id;
	part.size = strlen(record->rp_id);
	error = pk_crypto_sha256(&part, 1U, record->rp_hash);
	if (error != 0) {
		sk_free(record);
		return error;
	}
	if (record->appid != NULL) {
		part.data = (const uint8_t *)record->appid;
		part.size = strlen(record->appid);
		error = pk_crypto_sha256(&part, 1U, record->appid_hash);
		if (error != 0) {
			sk_free(record);
			return error;
		}
	}

	/* The operation's end: the request's time, or five minutes. */
	record->deadline_ms = sk_now_ms();
	if (request->timeout_ms != 0U)
		record->deadline_ms += request->timeout_ms;
	else
		record->deadline_ms += SK_TIMEOUT_DEFAULT_MS;

	/* The caller's reference and the worker's. */
	record->references = 2;

	/* The worker, which the record outlives by its own reference (a thread nobody joins). */
	memset(&options, 0, sizeof(options));
	options.name = "keiland-sk";
	options.run = sk_run;
	options.argument = record;
	options.priority = KL_THREAD_PRIORITY_NORMAL;
	options.stack_size = SK_STACK_SIZE;
	error = kl_thread_start(&options, &thread);
	if (error != 0) {
		record->references = 1;
		sk_free(record);
		return error;
	}
	(void)kl_thread_detach(thread);

	/* Succeeded: the operation runs. */
	*operation = record;
	return 0;
}

/*
 * Takes the oldest event that waits.
 */
int
kl_security_key_take(
	struct kl_security_key *operation,
	struct kl_security_key_event *event)
{
	/* A record and a place for the event. */
	if (operation == NULL || event == NULL)
		return 0;

	/* The oldest event, if any waits. */
	kl_mutex_lock(&operation->lock);

	if (operation->event_count == 0U) {
		kl_mutex_unlock(&operation->lock);
		return 0;
	}
	*event = operation->events[operation->event_first];
	operation->event_first = (operation->event_first + 1U) % SK_EVENTS_MAX;
	operation->event_count--;

	kl_mutex_unlock(&operation->lock);

	/* Succeeded: one event taken. */
	return 1;
}

/*
 * Answers a PIN the key asked for.
 */
int
kl_security_key_pin(
	struct kl_security_key *operation,
	const char *pin)
{
	size_t length;

	/* A record. */
	if (operation == NULL)
		return EINVAL;

	/* A PIN that fits, before the lock. */
	length = 0U;
	if (pin != NULL) {
		length = strlen(pin);
		if (length >= SK_PIN_MAX)
			return EINVAL;
	}

	/* The answer, for the worker that waits for it. */
	kl_mutex_lock(&operation->lock);

	if (!operation->pin_asked) {
		kl_mutex_unlock(&operation->lock);
		return EAGAIN;
	}
	if (pin == NULL) {
		/* The user declined: the worker ends the operation. */
		operation->pin_declined = 1;
	} else {
		memcpy(operation->pin, pin, length + 1U);
		operation->pin_given = 1;
	}
	kl_cond_broadcast(&operation->wake);

	kl_mutex_unlock(&operation->lock);

	/* Succeeded: the worker has its answer. */
	return 0;
}

/*
 * Gives the answer of an operation that ended well.
 */
const struct kl_security_key_result *
kl_security_key_result(
	const struct kl_security_key *operation)
{
	/* A record whose answer is ready (it is written before the DONE event is queued). */
	if (operation == NULL)
		return NULL;
	if (!operation->result_ready)
		return NULL;

	/* Succeeded: the answer. */
	return &operation->result;
}

/*
 * Asks the operation to end.
 */
void
kl_security_key_cancel(
	struct kl_security_key *operation)
{
	/* A record. */
	if (operation == NULL)
		return;

	/* The flag the worker looks at, and the wake. */
	kl_mutex_lock(&operation->lock);

	operation->cancelled = 1;
	kl_cond_broadcast(&operation->wake);

	kl_mutex_unlock(&operation->lock);
}

/*
 * Ends the operation and lets the caller's reference go.
 */
void
kl_security_key_destroy(
	struct kl_security_key *operation)
{
	/* A record. */
	if (operation == NULL)
		return;

	/*
	 * The worker is told to stop and the caller's wake is dropped under
	 * the lock the wake is called under, so no wake is under way, or
	 * follows, once this returns.
	 */
	kl_mutex_lock(&operation->lock);

	operation->cancelled = 1;
	operation->notify = NULL;
	operation->context = NULL;
	kl_cond_broadcast(&operation->wake);

	kl_mutex_unlock(&operation->lock);

	/* The caller's reference; the worker's frees the record when it has ended. */
	sk_release(operation);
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
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/*
 * Queues an event for the caller and wakes it.
 */
void
sk_event_push(
	struct kl_security_key *operation,
	unsigned kind,
	unsigned keys,
	unsigned pin_retries,
	int pin_wrong,
	unsigned error)
{
	/* The event, under the lock the caller's wake is called under. */
	kl_mutex_lock(&operation->lock);

	sk_push_locked(operation, kind, keys, pin_retries, pin_wrong, error);

	kl_mutex_unlock(&operation->lock);
}

/*
 * Tells the caller of a touch the key waits for, once until the next job starts.
 */
void
sk_touch_tell(
	struct kl_security_key *operation)
{
	/* Once for each wait. */
	kl_mutex_lock(&operation->lock);

	if (!operation->touch_told) {
		operation->touch_told = 1;
		sk_push_locked(operation, KL_SECURITY_KEY_EVENT_TOUCH, 0U, 0U, 0, 0U);
	}

	kl_mutex_unlock(&operation->lock);
}

/*
 * Lets the next wait for a touch be told again (a job starts, or a PIN was asked).
 */
void
sk_touch_reset(
	struct kl_security_key *operation)
{
	/* The flag the jobs' keepalives look at. */
	kl_mutex_lock(&operation->lock);

	operation->touch_told = 0;

	kl_mutex_unlock(&operation->lock);
}

/*
 * Sleeps up to a time, ended early by a cancel or a job's end.
 */
void
sk_wait(
	struct kl_security_key *operation,
	unsigned milliseconds)
{
	/* The wake, unless the operation was cancelled already. */
	kl_mutex_lock(&operation->lock);

	if (!operation->cancelled)
		(void)kl_cond_wait_for(&operation->wake, &operation->lock, milliseconds);

	kl_mutex_unlock(&operation->lock);
}

/*
 * Tells why the operation has to end now: cancelled, out of time, or not.
 */
unsigned
sk_stop_reason(
	struct kl_security_key *operation)
{
	uint64_t now;
	int cancelled;

	/* The caller's flag. */
	kl_mutex_lock(&operation->lock);

	cancelled = operation->cancelled;

	kl_mutex_unlock(&operation->lock);

	/* A cancel, before the time. */
	if (cancelled)
		return KL_SECURITY_KEY_ERROR_CANCELLED;

	/* The request's time. */
	now = sk_now_ms();
	if (now >= operation->deadline_ms)
		return KL_SECURITY_KEY_ERROR_TIMEOUT;

	/* Succeeded: no reason to stop. */
	return 0U;
}

/*
 * Lets a reference of the record go, and frees it with the last.
 */
void
sk_release(
	struct kl_security_key *operation)
{
	int left;

	/* The count, which the caller and the worker change from their own threads. */
	left = portable_atomic_sub_fetch(&operation->references, 1, PORTABLE_ACQ_REL);
	if (left != 0)
		return;

	/* The last reference: the record goes. */
	sk_free(operation);
}

/* Queues an event with the lock held, dropping the oldest when the queue is full. */
static void
sk_push_locked(
	struct kl_security_key *operation,
	unsigned kind,
	unsigned keys,
	unsigned pin_retries,
	int pin_wrong,
	unsigned error)
{
	struct kl_security_key_event *event;
	size_t slot;

	/* Nothing follows the DONE event. */
	if (operation->finished)
		return;

	/* The oldest event gives way when the caller does not take them. */
	if (operation->event_count == SK_EVENTS_MAX) {
		operation->event_first = (operation->event_first + 1U) % SK_EVENTS_MAX;
		operation->event_count--;
	}

	/* The new event, at the end. */
	slot = (operation->event_first + operation->event_count) % SK_EVENTS_MAX;
	event = &operation->events[slot];
	memset(event, 0, sizeof(*event));
	event->kind = kind;
	event->keys = keys;
	event->pin_retries = pin_retries;
	event->pin_wrong = pin_wrong;
	event->error = error;
	operation->event_count++;

	/* The end is the last event. */
	if (kind == KL_SECURITY_KEY_EVENT_DONE)
		operation->finished = 1;

	/* The caller's wake (it only wakes: no call back into the library, no wait). */
	if (operation->notify != NULL)
		operation->notify(operation->context);
}

/* Tells whether a request makes sense: what is named is there, and not too much. */
static int
sk_request_valid(
	const struct kl_security_key_request *request)
{
	size_t index;

	/* The operation, and the relying party it is for. */
	if (request->operation != KL_SECURITY_KEY_GET && request->operation != KL_SECURITY_KEY_CREATE)
		return EINVAL;
	if (request->rp_id == NULL || request->rp_id[0] == '\0')
		return EINVAL;

	/* The requirements, in their range. */
	if (request->user_verification > KL_SECURITY_KEY_REQUIRED)
		return EINVAL;
	if (request->resident_key > KL_SECURITY_KEY_REQUIRED)
		return EINVAL;
	if (request->attachment > KL_SECURITY_KEY_ATTACHMENT_CROSS)
		return EINVAL;

	/* The credentials: each has an ID that fits. */
	if (request->credential_count > KL_SECURITY_KEY_CREDENTIALS_MAX)
		return EINVAL;
	if (request->credential_count != 0U && request->credentials == NULL)
		return EINVAL;

	/* Each credential's ID. */
	for (index = 0U;
	     index < request->credential_count;
	     index++) {
		if (request->credentials[index].id == NULL)
			return EINVAL;
		if (request->credentials[index].id_length == 0U)
			return EINVAL;
		if (request->credentials[index].id_length > PK_CREDENTIAL_ID_MAX)
			return EINVAL;
	}

	/* A new credential needs algorithms and a user. */
	if (request->operation == KL_SECURITY_KEY_CREATE) {
		if (request->algorithms == NULL || request->algorithm_count == 0U)
			return EINVAL;
		if (request->algorithm_count > KL_SECURITY_KEY_ALGORITHMS_MAX)
			return EINVAL;
		if (request->user_id == NULL || request->user_id_length == 0U)
			return EINVAL;
		if (request->user_id_length > SK_USER_ID_MAX)
			return EINVAL;
		if (request->user_name == NULL)
			return EINVAL;
	}

	/* Succeeded: a request to carry out. */
	return 0;
}

/* Copies what a request points to into the record. */
static int
sk_request_copy(
	struct kl_security_key *operation,
	const struct kl_security_key_request *request)
{
	size_t total;
	size_t offset;
	size_t index;

	/* The plain members. */
	operation->operation = request->operation;
	memcpy(operation->client_data_hash, request->client_data_hash, sizeof(operation->client_data_hash));
	operation->user_verification = request->user_verification;
	operation->resident_key = request->resident_key;
	operation->user_verification_option = request->user_verification_option;
	operation->resident_key_option = request->resident_key_option;
	operation->attachment = request->attachment;
	operation->notify = request->notify;
	operation->context = request->context;

	/* The texts. */
	operation->rp_id = sk_string_copy(request->rp_id);
	if (operation->rp_id == NULL)
		return ENOMEM;
	if (request->appid != NULL && request->appid[0] != '\0') {
		operation->appid = sk_string_copy(request->appid);
		if (operation->appid == NULL)
			return ENOMEM;
	}
	if (request->user_name != NULL) {
		operation->user_name = sk_string_copy(request->user_name);
		if (operation->user_name == NULL)
			return ENOMEM;
	}
	if (request->user_display_name != NULL) {
		operation->user_display_name = sk_string_copy(request->user_display_name);
		if (operation->user_display_name == NULL)
			return ENOMEM;
	}

	/* The credentials' IDs, in one block with the tables that point into it. */
	if (request->credential_count != 0U) {
		total = 0U;
		for (index = 0U;
		     index < request->credential_count;
		     index++)
			total += request->credentials[index].id_length;
		operation->credential_data = malloc(total);
		if (operation->credential_data == NULL)
			return ENOMEM;
		operation->credential_ids = calloc(request->credential_count, sizeof(*operation->credential_ids));
		if (operation->credential_ids == NULL)
			return ENOMEM;
		operation->credential_sizes = calloc(request->credential_count, sizeof(*operation->credential_sizes));
		if (operation->credential_sizes == NULL)
			return ENOMEM;

		/* Each ID, after the one before. */
		offset = 0U;
		for (index = 0U;
		     index < request->credential_count;
		     index++) {
			memcpy(operation->credential_data + offset, request->credentials[index].id, request->credentials[index].id_length);
			operation->credential_ids[index] = operation->credential_data + offset;
			operation->credential_sizes[index] = request->credentials[index].id_length;
			offset += request->credentials[index].id_length;
		}
		operation->credential_count = request->credential_count;
	}

	/* The algorithms. */
	if (request->algorithm_count != 0U && request->algorithms != NULL) {
		operation->algorithms = calloc(request->algorithm_count, sizeof(*operation->algorithms));
		if (operation->algorithms == NULL)
			return ENOMEM;
		memcpy(operation->algorithms, request->algorithms, request->algorithm_count * sizeof(*operation->algorithms));
		operation->algorithm_count = request->algorithm_count;
	}

	/* The user's ID. */
	if (request->user_id != NULL && request->user_id_length != 0U) {
		operation->user_id = malloc(request->user_id_length);
		if (operation->user_id == NULL)
			return ENOMEM;
		memcpy(operation->user_id, request->user_id, request->user_id_length);
		operation->user_id_length = request->user_id_length;
	}

	/* Succeeded: the request is the record's own. */
	return 0;
}

/* Copies a text. */
static char *
sk_string_copy(
	const char *text)
{
	char *copy;
	size_t length;

	/* The text and its NUL. */
	length = strlen(text);
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length + 1U);

	/* Succeeded: the copy. */
	return copy;
}

/* Frees the record and what it holds, after wiping the secrets. */
static void
sk_free(
	struct kl_security_key *operation)
{
	/* The PIN and the token are wiped before the memory goes back. */
	pk_crypto_wipe(operation->pin, sizeof(operation->pin));
	pk_crypto_wipe(operation->token, sizeof(operation->token));

	/* What the copy of the request holds. */
	free(operation->rp_id);
	free(operation->appid);
	free(operation->user_name);
	free(operation->user_display_name);
	free(operation->credential_data);
	free(operation->credential_ids);
	free(operation->credential_sizes);
	free(operation->algorithms);
	free(operation->user_id);

	/* The lock and the wake, and the record. */
	kl_cond_destroy(&operation->wake);
	kl_mutex_destroy(&operation->lock);
	free(operation);
}
