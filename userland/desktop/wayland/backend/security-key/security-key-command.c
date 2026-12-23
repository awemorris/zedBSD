/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands a key's thread runs, one at a time: taking the key's channel
 * and asking what it is, the silent questions about the credentials, the PIN
 * and its token, the touch that chooses a key, and the sign-in or
 * registration itself, in CTAP2 or (converted to CTAP2's form) in U2F.
 *
 * The request of the operation is never written after the start; what the
 * worker found about the key (the batch of credentials, the appid, the
 * token) was written while the key was idle.
 *
 * A command that runs out of time is still under way on the key, so it is
 * cancelled, its late answer dropped and the channel taken again.
 */

#include "userland/desktop/wayland/backend/security-key/security-key-private.h"

#include "userland/base/libpasskey/ctap2-private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * The bytes a request is kept within when the key names none, the most
 * libpasskey writes, what the parts that are not the list take (the hash, the
 * options, the PIN token's MAC and the headers), what a registration's user
 * takes besides its texts, what each algorithm takes, and what one
 * credential adds besides its ID.
 */
#define SK_MESSAGE_DEFAULT	1024U
#define SK_MESSAGE_LIBRARY	2048U
#define SK_MESSAGE_FIXED	128U
#define SK_MESSAGE_USER		40U
#define SK_MESSAGE_ALGORITHM	28U
#define SK_MESSAGE_ENTRY	24U

/* The challenge and application of the registration that only asks for a touch of an excluded U2F key. */
#define SK_DUMMY_CHALLENGE	0x41
#define SK_DUMMY_APPLICATION	0x42

static int sk_channel_open(struct sk_key *key);
static void sk_channel_give_up(struct sk_key *key);
static void sk_channel_drain(struct sk_key *key);
static unsigned sk_touch_ms(const struct sk_key *key);
static void sk_list_build(struct sk_key *key);
static size_t sk_room(const struct sk_key *key);
static int sk_identify(struct sk_key *key);
static int sk_probe(struct sk_key *key);
static int sk_probe_list(struct sk_key *key, int use_appid, int *found);
static int sk_probe_ctap2(struct sk_key *key, const char *rp_id, size_t first, size_t count, int *found);
static int sk_probe_u2f(struct sk_key *key, const uint8_t *application, size_t index, int *found);
static size_t sk_batch(const struct sk_key *key, size_t start);
static int sk_pin_state(struct sk_key *key);
static int sk_pin_token(struct sk_key *key);
static int sk_pin_uncounted(struct sk_key *key, unsigned protocol, const struct timespec *interval);
static void sk_pin_used(struct kl_backend_security_key *operation);
static int sk_select(struct sk_key *key);
static int sk_final(struct sk_key *key);
static int sk_get(struct sk_key *key);
static int sk_get_others(struct sk_key *key);
static int sk_get_u2f(struct sk_key *key);
static int sk_create(struct sk_key *key);
static int sk_create_u2f(struct sk_key *key);
static int sk_excluded(struct sk_key *key);
static void sk_make_request(const struct sk_key *key, struct pk_make_request *request);
static const char *sk_rp_id(const struct sk_key *key, int use_appid);
static void sk_wait_u2f(struct sk_key *key, unsigned timeout_ms, struct pk_u2f_wait *wait);
static int sk_u2f_cancelled(void *context);

/*
 * Runs one command on the key, on the key's thread: 0 or an errno value.
 */
int
sk_command_run(
	struct sk_key *key,
	enum sk_command command)
{
	int error;

	/* No status of an earlier command is left to be read as this one's. */
	key->device.last_status = PK_CTAP2_OK;
	key->u2f_status = 0U;

	/* A channel given up is taken again, so a late answer on the old one is never read. */
	if (key->resync && command != SK_IDENTIFY) {
		error = sk_channel_open(key);
		if (error != 0)
			return error;
	}

	/* The command. */
	switch (command) {
	case SK_IDENTIFY:
		error = sk_identify(key);
		break;
	case SK_PROBE:
		error = sk_probe(key);
		break;
	case SK_PIN_STATE:
		error = sk_pin_state(key);
		break;
	case SK_PIN_TOKEN:
		error = sk_pin_token(key);
		break;
	case SK_SELECT:
		error = sk_select(key);
		break;
	case SK_FINAL:
		error = sk_final(key);
		break;
	case SK_EXCLUDED:
		error = sk_excluded(key);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* A command out of time is still under way on the key. */
	if (error == ETIMEDOUT)
		sk_channel_give_up(key);

	/* Succeeded or not: the errno value. */
	return error;
}

/*
 * Moves a sign-in to the next batch of the list, then to the appid's, when
 * the silent question could not tell which batch holds the key's credential:
 * 1, or 0 when every batch was asked.  The key is idle.
 */
int
sk_command_next_batch(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	size_t first;
	size_t count;

	/* The batch asked last (the first, when none was named). */
	if (key->list_count == 0U)
		return 0;
	operation = key->operation;
	first = key->match_first;
	count = key->match_count;
	if (count == 0U)
		count = sk_batch(key, first);

	/* The next one, or the appid's first. */
	first += count;
	if (first >= key->list_count) {
		if (operation->appid == NULL || key->probe_appid)
			return 0;
		key->probe_appid = 1;
		first = 0U;
	}
	key->match_first = first;
	key->match_count = sk_batch(key, first);

	/* Succeeded: a batch not asked yet. */
	return 1;
}

/*
 * Wipes and frees the answers a key's commands left.
 */
void
sk_command_forget(
	struct sk_key *key)
{
	/* The assertions of a sign-in. */
	if (key->replies != NULL) {
		pk_crypto_wipe(key->replies, key->reply_count * sizeof(*key->replies));
		free(key->replies);
		key->replies = NULL;
		key->reply_count = 0U;
	}

	/* The new credential of a registration. */
	if (key->made != NULL) {
		pk_crypto_wipe(key->made, sizeof(*key->made));
		free(key->made);
		key->made = NULL;
	}
}

/* Takes a new channel on the node. */
static int
sk_channel_open(
	struct sk_key *key)
{
	struct pk_hid_io io;
	int error;

	/* INIT through the reads and writes that stop. */
	sk_key_io(key, &io);
	error = pk_hid_open(&key->hid, &io, SK_INIT_MS);
	if (error != 0)
		return error;

	/* Succeeded: a channel. */
	key->resync = 0;
	return 0;
}

/* Cancels the command a key is still at, drops its answer, and has the channel taken again before the next. */
static void
sk_channel_give_up(
	struct sk_key *key)
{
	/* A key of U2F has nothing to cancel; before INIT there is nothing to drop. */
	if (key->ctap2 && key->hid.channel != 0U) {
		(void)pk_hid_cancel(&key->hid);
		sk_channel_drain(key);
	}

	/* A new channel, so a late answer is never read as the next command's. */
	key->resync = 1;
}

/* Reads the channel's reports until the cancelled command's answer, or a while. */
static void
sk_channel_drain(
	struct sk_key *key)
{
	uint8_t report[PK_HID_REPORT];
	uint32_t channel;
	uint64_t now;
	uint64_t end;
	int error;

	/* The node's own reads: the channel is being given up. */
	now = sk_now_ms();
	end = now + SK_CANCEL_MS;
	for (;;) {
		now = sk_now_ms();
		if (now >= end)
			break;
		error = key->node.read(key->node.context, report, sizeof(report), (unsigned)(end - now));
		if (error == ETIMEDOUT)
			continue;
		if (error != 0) {
			if (error == ENODEV || error == EIO)
				key->lost = 1;
			break;
		}
		channel = ((uint32_t)report[0] << 24) | ((uint32_t)report[1] << 16) | ((uint32_t)report[2] << 8) | report[3];
		if (channel == key->hid.channel && (report[4] & 0x80U) != 0U && report[4] != PK_HID_KEEPALIVE)
			break;
	}
}

/* The time a command that waits for a touch may take: what the operation has left (at least SK_CANCEL_MS). */
static unsigned
sk_touch_ms(
	const struct sk_key *key)
{
	uint64_t now;
	uint64_t deadline;

	/* Up to the deadline, after which the stop ends the command. */
	now = sk_now_ms();
	deadline = key->operation->deadline_ms;
	if (deadline <= now + SK_CANCEL_MS)
		return SK_CANCEL_MS;

	/* Succeeded: the time left. */
	return (unsigned)(deadline - now);
}

/* Takes the key's channel and asks what it speaks. */
static int
sk_identify(
	struct sk_key *key)
{
	struct pk_transport transport;
	int error;

	/* The channel. */
	key->ctap2 = 0;
	key->u2f = 0;
	error = sk_channel_open(key);
	if (error != 0)
		return error;

	/* The CTAP2 commands over it. */
	(void)pk_hid_transport(&transport, &key->hid);
	pk_device_init(&key->device, &transport, SK_PROBE_MS);

	/* CTAP2 when INIT says so (it then tells what it is), U2F when it takes CTAPHID_MSG. */
	if ((key->hid.capabilities & PK_HID_CAPABILITY_CBOR) != 0U) {
		key->ctap2 = 1;
		error = pk_ctap2_get_info(&key->device, &key->info);
		if (error != 0)
			return error;
	}
	if ((key->hid.capabilities & PK_HID_CAPABILITY_NMSG) == 0U) {
		if (!key->ctap2 || (key->info.versions & PK_INFO_U2F_V2) != 0U)
			key->u2f = 1;
	}
	if (!key->ctap2 && !key->u2f)
		return ENOTSUP;

	/* The list it is to be asked about. */
	sk_list_build(key);

	/* Succeeded: known. */
	return 0;
}

/* Asks, without a touch, whether the key holds a credential of the list (for get, also one made for the appid). */
static int
sk_probe(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	int found;
	int error;

	/* Nothing found yet. */
	operation = key->operation;
	key->probe_found = 0;
	key->probe_sure = 0;
	key->probe_appid = 0;
	key->match_first = 0U;
	key->match_count = 0U;
	key->device.timeout_ms = SK_PROBE_MS;

	/* The relying party's ID first. */
	error = sk_probe_list(key, 0, &found);
	if (error != 0)
		return error;

	/*
	 * Then the appid, for the credentials of the old U2F sites.  A token is
	 * bound to the rp_id, and a credential it uncovers is never one of those.
	 */
	if (!found && !key->probe_token && operation->operation == KL_BACKEND_SECURITY_KEY_GET && operation->appid != NULL) {
		error = sk_probe_list(key, 1, &found);
		if (error != 0)
			return error;
		if (found)
			key->probe_appid = 1;
	}
	key->probe_found = found;

	/* Succeeded: known. */
	return 0;
}

/* Asks the silent question about the whole list, a batch at a time, until the key holds one. */
static int
sk_probe_list(
	struct sk_key *key,
	int use_appid,
	int *found)
{
	const struct kl_backend_security_key *operation;
	const uint8_t *application;
	const char *rp_id;
	size_t start;
	size_t take;
	int error;

	/* Who is asked for. */
	operation = key->operation;
	rp_id = sk_rp_id(key, use_appid);
	application = operation->rp_hash;
	if (use_appid)
		application = operation->appid_hash;

	/* Each batch. */
	*found = 0;
	for (start = 0U;
	     start < key->list_count;
	     start += take) {
		take = sk_batch(key, start);
		if (key->ctap2)
			error = sk_probe_ctap2(key, rp_id, start, take, found);
		else
			error = sk_probe_u2f(key, application, start, found);
		if (error != 0)
			return error;
		if (*found) {
			key->match_first = start;
			key->match_count = take;
			break;
		}
	}

	/* Succeeded: the key answered each question. */
	return 0;
}

/* Asks a CTAP2 key for an assertion without presence over one batch (with the token, for a credential it hides). */
static int
sk_probe_ctap2(
	struct sk_key *key,
	const char *rp_id,
	size_t first,
	size_t count,
	int *found)
{
	const struct kl_backend_security_key *operation;
	struct pk_assertion_request request;
	struct pk_assertion_reply *reply;
	const struct sk_secret *secret;
	unsigned failure;
	int error;

	/* The answer's record. */
	*found = 0;
	operation = key->operation;
	reply = calloc(1U, sizeof(*reply));
	if (reply == NULL)
		return ENOMEM;

	/* The question, without presence. */
	memset(&request, 0, sizeof(request));
	request.rp_id = rp_id;
	request.presence = 0;
	memcpy(request.client_data_hash, operation->client_data_hash, sizeof(request.client_data_hash));
	request.allow_ids = &key->list_ids[first];
	request.allow_sizes = &key->list_sizes[first];
	request.allow_count = count;
	if (key->probe_token) {
		secret = operation->secret;
		request.pin_token = secret->token[key->index];
		request.pin_token_size = secret->token_size[key->index];
		request.pin_protocol = pk_ctap2_choose_protocol(&key->info);
	}
	error = pk_ctap2_get_assertion(&key->device, &request, reply);
	pk_crypto_wipe(reply, sizeof(*reply));
	free(reply);

	/* The key holds one. */
	if (error == 0) {
		*found = 1;
		key->probe_sure = 1;
		return 0;
	}

	/* The key holds none. */
	if (error == EPROTO && key->device.last_status == PK_CTAP2_NO_CREDENTIALS)
		return 0;

	/*
	 * Without a token, a key that wants the PIN first shows nothing (it is
	 * asked again with the token); another refusal of a sign-in leaves it to
	 * the touch to tell which batch, of a registration finds none.
	 */
	if (error == EPROTO && !key->probe_token && key->device.last_status != PK_CTAP2_OK) {
		if (operation->operation == KL_BACKEND_SECURITY_KEY_GET && key->device.last_status != PK_CTAP2_PIN_REQUIRED)
			*found = 1;
		return 0;
	}

	/* With the token, a registration only has the token's own refusal to act on; the rest finds none. */
	failure = pk_ctap2_failure(&key->device, error);
	if (operation->operation == KL_BACKEND_SECURITY_KEY_CREATE && error == EPROTO && failure != PK_FAILURE_PIN_TOKEN)
		return 0;

	/* Succeeded or not: the error (with the token, the status says what is wrong). */
	return error;
}

/* Asks a U2F key whether one key handle is its own, without a touch. */
static int
sk_probe_u2f(
	struct sk_key *key,
	const uint8_t *application,
	size_t index,
	int *found)
{
	const struct kl_backend_security_key *operation;
	struct pk_u2f_authentication authentication;
	struct pk_u2f_wait wait;
	int error;

	/* The check-only question, answered at once. */
	*found = 0;
	operation = key->operation;
	sk_wait_u2f(key, SK_PROBE_MS, &wait);
	memset(&authentication, 0, sizeof(authentication));
	error = pk_u2f_authenticate(&key->hid, PK_U2F_CHECK_ONLY, operation->client_data_hash, application,
	    key->list_ids[index], key->list_sizes[index], &wait, &authentication);
	key->u2f_status = authentication.status;
	pk_crypto_wipe(&authentication, sizeof(authentication));

	/* The key knows the handle, or does not. */
	if (error == 0) {
		*found = 1;
		key->probe_sure = 1;
		return 0;
	}
	if (error == EPROTO)
		return 0;

	/* Succeeded or not: the key did not answer. */
	return error;
}

/*
 * Keeps the credentials of the list the key is asked about: none longer than
 * its IDs, than one message can name, or (U2F) than a key handle.
 */
static void
sk_list_build(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	size_t index;
	size_t size;
	size_t room;
	size_t batch;

	/* Each credential that fits. */
	operation = key->operation;
	room = sk_room(key);
	key->list_count = 0U;
	for (index = 0U;
	     index < operation->credential_count;
	     index++) {
		size = operation->credential_sizes[index];
		if (!key->ctap2 && size > PK_U2F_KEY_HANDLE_MAX)
			continue;
		if (key->ctap2 && key->info.max_credential_id_length != 0U && size > key->info.max_credential_id_length)
			continue;
		if (key->ctap2 && size + SK_MESSAGE_ENTRY > room)
			continue;
		key->list_ids[key->list_count] = operation->credential_ids[index];
		key->list_sizes[key->list_count] = size;
		key->list_count++;
	}

	/* Whether they take more than one message. */
	batch = sk_batch(key, 0U);
	key->list_long = 0;
	if (batch < key->list_count)
		key->list_long = 1;
}

/* The bytes one message of the request leaves the list. */
static size_t
sk_room(
	const struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	size_t message;
	size_t overhead;
	size_t appid;

	/* The key's largest message, as far as libpasskey writes. */
	operation = key->operation;
	message = SK_MESSAGE_DEFAULT;
	if (key->ctap2 && key->info.max_message != 0U)
		message = key->info.max_message;
	if (message > SK_MESSAGE_LIBRARY)
		message = SK_MESSAGE_LIBRARY;

	/* The relying party's name (the longer of the two), and for a registration the user and the algorithms. */
	overhead = strlen(operation->rp_id);
	if (operation->appid != NULL) {
		appid = strlen(operation->appid);
		if (appid > overhead)
			overhead = appid;
	}
	overhead += SK_MESSAGE_FIXED;
	if (operation->operation == KL_BACKEND_SECURITY_KEY_CREATE) {
		overhead += SK_MESSAGE_USER + operation->user_id_size + strlen(operation->user_name);
		if (operation->user_display_name != NULL)
			overhead += strlen(operation->user_display_name);
		overhead += operation->algorithm_count * SK_MESSAGE_ALGORITHM;
	}
	if (message <= overhead)
		return 0U;

	/* Succeeded: what is left. */
	return message - overhead;
}

/* How many of the key's list from start one question names: the key's count and message limits, at least one. */
static size_t
sk_batch(
	const struct sk_key *key,
	size_t start)
{
	size_t limit;
	size_t room;
	size_t used;
	size_t cost;
	size_t take;

	/* A U2F key takes one handle at a time. */
	limit = 1U;
	if (key->ctap2 && key->info.max_credential_count > 1U)
		limit = key->info.max_credential_count;

	/* The credentials that fit (each fits alone: the list keeps no other). */
	room = sk_room(key);
	used = 0U;
	for (take = 0U;
	     take < limit && start + take < key->list_count;
	     take++) {
		cost = key->list_sizes[start + take] + SK_MESSAGE_ENTRY;
		if (take != 0U && used + cost > room)
			break;
		used += cost;
	}

	/* Succeeded: how many. */
	return take;
}

/* Asks how the key's PIN stands. */
static int
sk_pin_state(
	struct sk_key *key)
{
	unsigned protocol;
	int error;

	/* getPINRetries. */
	key->device.timeout_ms = SK_PROBE_MS;
	protocol = pk_ctap2_choose_protocol(&key->info);
	error = pk_ctap2_pin_state(&key->device, protocol, &key->pin_state);

	/* Succeeded or not: the errno value. */
	return error;
}

/* Gets the key's token for the PIN; the PIN is wiped at once. */
static int
sk_pin_token(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	struct sk_secret *secret;
	struct timespec interval;
	const char *rp_id;
	unsigned protocol;
	unsigned permissions;
	int stopped;
	int error;

	/*
	 * What the token is for: this operation, and the relying party it names.
	 * A registration whose list takes several messages also asks, with the
	 * token, which the key holds.
	 */
	operation = key->operation;
	permissions = PK_PERMISSION_GET_ASSERTION;
	if (operation->operation == KL_BACKEND_SECURITY_KEY_CREATE) {
		permissions = PK_PERMISSION_MAKE_CREDENTIAL;
		if (key->list_long)
			permissions |= PK_PERMISSION_GET_ASSERTION;
	}
	rp_id = sk_rp_id(key, key->probe_appid);
	protocol = pk_ctap2_choose_protocol(&key->info);

	/* From the page of secrets to the page of secrets. */
	secret = operation->secret;
	secret->token_size[key->index] = 0U;
	key->device.timeout_ms = SK_PROBE_MS;
	for (;;) {
		error = pk_ctap2_pin_token(&key->device, &key->info, protocol, secret->pin, permissions, rp_id,
		    secret->token[key->index], &secret->token_size[key->index]);
		if (error != EBUSY)
			break;

		/* A busy channel is tried again while the PIN is still held. */
		stopped = sk_key_stopped(key);
		if (stopped)
			break;
		interval.tv_sec = 0;
		interval.tv_nsec = (long)SK_BUSY_MS * 1000000L;
		(void)nanosleep(&interval, NULL);

		/* Sent again only to a key that says the PIN did not count. */
		error = sk_pin_uncounted(key, protocol, &interval);
		if (error != 0)
			break;
	}
	sk_pin_used(key->operation);

	/* Succeeded or not: the errno value. */
	return error;
}

/*
 * After a busy answer: asks the key how many tries are left, and gives 0 only
 * when they are as many as when the PIN was asked for.  EIO when they differ
 * or are not told, so that a PIN that may have counted is not sent again.
 */
static int
sk_pin_uncounted(
	struct sk_key *key,
	unsigned protocol,
	const struct timespec *interval)
{
	struct pk_pin_state state;
	int stopped;
	int error;

	/* Asks until the key answers, or the operation stops. */
	for (;;) {
		error = pk_ctap2_pin_state(&key->device, protocol, &state);
		if (error != EBUSY)
			break;

		/* Waits out the busy channel. */
		stopped = sk_key_stopped(key);
		if (stopped)
			break;

		/* A rest before it is asked again. */
		(void)nanosleep(interval, NULL);
	}

	/* No answer: nothing is sent. */
	if (error != 0)
		return error;

	/* The same count as when the PIN was asked for. */
	if (!state.retries_given || !key->pin_state.retries_given || state.retries != key->pin_state.retries)
		return EIO;

	/* Succeeded: the PIN did not count. */
	return 0;
}

/* Wipes the PIN the token was asked with, and lets it be typed again. */
static void
sk_pin_used(
	struct kl_backend_security_key *operation)
{
	/* The page, then the flag that kept the event loop from wiping it. */
	pk_crypto_wipe(operation->secret->pin, sizeof(operation->secret->pin));
	(void)pthread_mutex_lock(&operation->lock);

	operation->pin_user = 0U;
	sk_signal_locked(operation);

	(void)pthread_mutex_unlock(&operation->lock);
}

/* Waits for the touch that chooses this key among several. */
static int
sk_select(
	struct sk_key *key)
{
	unsigned protocol;
	uint8_t status;
	int error;

	/* CTAP 2.1 has a command for the touch alone. */
	key->device.timeout_ms = sk_touch_ms(key);
	if ((key->info.versions & PK_INFO_FIDO_2_1) != 0U) {
		error = pk_ctap2_selection(&key->device);
		return error;
	}

	/* Before it, a registration with a PIN MAC of no bytes waits for the touch and says only that the PIN is wrong. */
	protocol = pk_ctap2_choose_protocol(&key->info);
	if (protocol == 0U)
		protocol = 1U;
	error = pk_ctap2_select_by_pin(&key->device, protocol);
	status = key->device.last_status;
	if (error == EPROTO && (status == PK_CTAP2_PIN_INVALID || status == PK_CTAP2_PIN_AUTH_INVALID ||
	    status == PK_CTAP2_PIN_NOT_SET)) {
		key->device.last_status = PK_CTAP2_OK;
		return 0;
	}

	/* Succeeded or not: the errno value. */
	return error;
}

/* The operation itself on the key. */
static int
sk_final(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	int error;

	/* No answer of an earlier attempt is kept. */
	sk_command_forget(key);
	operation = key->operation;
	key->device.timeout_ms = sk_touch_ms(key);

	/* A sign-in or a registration, in the key's protocol. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_GET && key->ctap2)
		error = sk_get(key);
	else if (operation->operation == KL_BACKEND_SECURITY_KEY_GET)
		error = sk_get_u2f(key);
	else if (key->ctap2)
		error = sk_create(key);
	else
		error = sk_create_u2f(key);

	/* Succeeded or not: the errno value. */
	return error;
}

/* An assertion from a CTAP2 key, and every account's when the key holds several. */
static int
sk_get(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	struct pk_assertion_request request;
	const struct sk_secret *secret;
	size_t first;
	size_t count;
	int error;

	/* The request: the relying party (or the appid), the hash, the batch the key holds. */
	operation = key->operation;
	memset(&request, 0, sizeof(request));
	request.rp_id = sk_rp_id(key, key->probe_appid);
	request.presence = 1;
	memcpy(request.client_data_hash, operation->client_data_hash, sizeof(request.client_data_hash));
	if (operation->credential_count != 0U) {
		/* A credential hidden until the key's own verification was not found: the first batch is asked. */
		if (key->match_count == 0U) {
			key->match_first = 0U;
			key->match_count = sk_batch(key, 0U);
		}
		first = key->match_first;
		count = key->match_count;
		request.allow_ids = &key->list_ids[first];
		request.allow_sizes = &key->list_sizes[first];
		request.allow_count = count;
	}

	/* The user verification: the PIN's token, or the key's own. */
	if (key->token_held) {
		secret = operation->secret;
		request.pin_token = secret->token[key->index];
		request.pin_token_size = secret->token_size[key->index];
		request.pin_protocol = pk_ctap2_choose_protocol(&key->info);
	} else if ((key->info.options & PK_OPTION_UV) != 0U && (key->info.options & PK_OPTION_CLIENT_PIN_SET) == 0U &&
	    (operation->user_verification != KL_BACKEND_SECURITY_KEY_DISCOURAGED || key->maybe || key->uv_forced)) {
		request.uv = PK_REQ_TRUE;
	}

	/* The key answers when the user touches it. */
	key->replies = calloc(1U, sizeof(*key->replies));
	if (key->replies == NULL)
		return ENOMEM;
	key->reply_count = 1U;
	error = pk_ctap2_get_assertion(&key->device, &request, &key->replies[0]);
	if (error != 0)
		return error;

	/* The rest needs no touch: a key that goes quiet is not waited for as one. */
	key->device.timeout_ms = SK_PROBE_MS;

	/* The other accounts, asked for while the key still holds them. */
	error = sk_get_others(key);

	/* Succeeded or not: the errno value. */
	return error;
}

/* Reads the other assertions of a key that holds several accounts, at most 32 in all. */
static int
sk_get_others(
	struct sk_key *key)
{
	struct pk_assertion_reply *replies;
	size_t total;
	size_t index;
	int error;

	/* One, unless the first answer says more. */
	total = key->replies[0].number_of_credentials;
	if (total > KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX)
		total = KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX;
	if (total < 2U)
		return 0;

	/* A record for each, the first moved there. */
	replies = calloc(total, sizeof(*replies));
	if (replies == NULL)
		return ENOMEM;
	replies[0] = key->replies[0];
	pk_crypto_wipe(key->replies, sizeof(*key->replies));
	free(key->replies);
	key->replies = replies;
	key->reply_count = total;

	/* Each next assertion, in the key's order (the newest first). */
	for (index = 1U;
	     index < total;
	     index++) {
		error = pk_ctap2_get_next_assertion(&key->device, &key->replies[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: every account's assertion. */
	return 0;
}

/* An assertion from a U2F key, converted to CTAP2's form. */
static int
sk_get_u2f(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	struct pk_u2f_authentication authentication;
	struct pk_u2f_wait wait;
	const uint8_t *application;
	unsigned timeout;
	int valid;
	int error;

	/* The application: the relying party's hash, or the appid's. */
	operation = key->operation;
	application = operation->rp_hash;
	if (key->probe_appid)
		application = operation->appid_hash;

	/* The key handle the probe found, signed for with a touch. */
	timeout = sk_touch_ms(key);
	sk_wait_u2f(key, timeout, &wait);
	memset(&authentication, 0, sizeof(authentication));
	error = pk_u2f_authenticate(&key->hid, PK_U2F_ENFORCE, operation->client_data_hash, application,
	    key->list_ids[key->match_first], key->list_sizes[key->match_first], &wait, &authentication);
	key->u2f_status = authentication.status;
	if (error != 0)
		return error;

	/* An answer without the user's presence, or with a bit the signature would not match, is refused. */
	valid = sk_u2f_presence_valid(authentication.presence);
	if (!valid)
		return EBADMSG;

	/* The same answer in CTAP2's form. */
	key->replies = calloc(1U, sizeof(*key->replies));
	if (key->replies == NULL)
		return ENOMEM;
	key->reply_count = 1U;
	error = pk_u2f_assertion(application, key->list_ids[key->match_first],
	    key->list_sizes[key->match_first], &authentication, &key->replies[0]);
	pk_crypto_wipe(&authentication, sizeof(authentication));

	/* Succeeded or not: the errno value. */
	return error;
}

/* A new credential on a CTAP2 key. */
static int
sk_create(
	struct sk_key *key)
{
	struct pk_make_request request;
	size_t exclude;
	int error;

	/* The request; the excluded credentials named are the first batch (the rest were asked for silently). */
	sk_make_request(key, &request);
	if (key->list_count != 0U) {
		exclude = sk_batch(key, 0U);
		request.exclude_ids = key->list_ids;
		request.exclude_sizes = key->list_sizes;
		request.exclude_count = exclude;
	}
	key->sent_resident = 0;
	if (request.rk == PK_REQ_TRUE)
		key->sent_resident = 1;

	/* The key answers when the user touches it. */
	key->made = calloc(1U, sizeof(*key->made));
	if (key->made == NULL)
		return ENOMEM;
	error = pk_ctap2_make_credential(&key->device, &request, key->made);

	/* Succeeded or not: the errno value. */
	return error;
}

/* A new credential on a U2F key, converted to CTAP2's form. */
static int
sk_create_u2f(
	struct sk_key *key)
{
	const struct kl_backend_security_key *operation;
	struct pk_u2f_registration *registration;
	struct pk_u2f_wait wait;
	unsigned timeout;
	int error;

	/* The records. */
	operation = key->operation;
	key->sent_resident = 0;
	registration = calloc(1U, sizeof(*registration));
	if (registration == NULL)
		return ENOMEM;
	key->made = calloc(1U, sizeof(*key->made));
	if (key->made == NULL) {
		free(registration);
		return ENOMEM;
	}

	/* The registration, with a touch, then checked and converted. */
	timeout = sk_touch_ms(key);
	sk_wait_u2f(key, timeout, &wait);
	error = pk_u2f_register(&key->hid, operation->client_data_hash, operation->rp_hash, &wait, registration);
	key->u2f_status = registration->status;
	if (error == 0)
		error = pk_u2f_credential(operation->rp_hash, registration, key->made);
	pk_crypto_wipe(registration, sizeof(*registration));
	free(registration);

	/* Succeeded or not: the errno value. */
	return error;
}

/*
 * The touch of a key that holds an excluded credential: a CTAP2 key is asked
 * to register with only that batch excluded (it refuses with
 * CREDENTIAL_EXCLUDED once touched), a U2F key to register something that is
 * thrown away.  0 when the key was touched.
 */
static int
sk_excluded(
	struct sk_key *key)
{
	struct pk_make_request request;
	struct pk_made_credential *made;
	struct pk_u2f_registration *registration;
	struct pk_u2f_wait wait;
	uint8_t challenge[PK_U2F_PARAMETER_SIZE];
	uint8_t application[PK_U2F_PARAMETER_SIZE];
	unsigned timeout;
	int error;

	/* A U2F key: a registration of nothing, only for the touch. */
	timeout = sk_touch_ms(key);
	key->device.timeout_ms = timeout;
	if (!key->ctap2) {
		registration = calloc(1U, sizeof(*registration));
		if (registration == NULL)
			return ENOMEM;
		memset(challenge, SK_DUMMY_CHALLENGE, sizeof(challenge));
		memset(application, SK_DUMMY_APPLICATION, sizeof(application));
		sk_wait_u2f(key, timeout, &wait);
		error = pk_u2f_register(&key->hid, challenge, application, &wait, registration);
		key->u2f_status = registration->status;
		pk_crypto_wipe(registration, sizeof(*registration));
		free(registration);
		return error;
	}

	/* A CTAP2 key: the real request with only the batch it holds excluded. */
	sk_make_request(key, &request);
	request.exclude_ids = &key->list_ids[key->match_first];
	request.exclude_sizes = &key->list_sizes[key->match_first];
	request.exclude_count = key->match_count;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	error = pk_ctap2_make_credential(&key->device, &request, made);
	pk_crypto_wipe(made, sizeof(*made));
	free(made);

	/* The refusal that says the user touched it. */
	if (error == EPROTO && key->device.last_status == PK_CTAP2_CREDENTIAL_EXCLUDED) {
		key->device.last_status = PK_CTAP2_OK;
		return 0;
	}

	/* A credential made after all is not a registration to give out. */
	if (error == 0)
		return EBADMSG;

	/* Succeeded or not: the errno value. */
	return error;
}

/* Builds a CTAP2 registration from the operation: the user, the algorithms, rk, and the user verification. */
static void
sk_make_request(
	const struct sk_key *key,
	struct pk_make_request *request)
{
	const struct kl_backend_security_key *operation;
	const struct sk_secret *secret;

	/* The relying party, the user, the hash and the algorithms. */
	operation = key->operation;
	memset(request, 0, sizeof(*request));
	request->rp_id = operation->rp_id;
	request->user_id = operation->user_id;
	request->user_id_size = operation->user_id_size;
	request->user_name = operation->user_name;
	request->user_display_name = operation->user_display_name;
	memcpy(request->client_data_hash, operation->client_data_hash, sizeof(request->client_data_hash));
	request->algs = operation->algorithms;
	request->alg_count = operation->algorithm_count;

	/* A resident key when required, or preferred and the key keeps them. */
	if (operation->resident_key == KL_BACKEND_SECURITY_KEY_REQUIRED)
		request->rk = PK_REQ_TRUE;
	else if (operation->resident_key == KL_BACKEND_SECURITY_KEY_PREFERRED && (key->info.options & PK_OPTION_RK) != 0U)
		request->rk = PK_REQ_TRUE;

	/* The user verification: the PIN's token, or the key's own. */
	if (key->token_held) {
		secret = operation->secret;
		request->pin_token = secret->token[key->index];
		request->pin_token_size = secret->token_size[key->index];
		request->pin_protocol = pk_ctap2_choose_protocol(&key->info);
	} else if ((key->info.options & PK_OPTION_UV) != 0U && (key->info.options & PK_OPTION_CLIENT_PIN_SET) == 0U &&
	    (operation->user_verification != KL_BACKEND_SECURITY_KEY_DISCOURAGED || key->uv_forced)) {
		request->uv = PK_REQ_TRUE;
	}
}

/* The relying party a request names: the rp_id, or the appid. */
static const char *
sk_rp_id(
	const struct sk_key *key,
	int use_appid)
{
	/* The appid only when the credential was found under it. */
	if (use_appid)
		return key->operation->appid;

	/* Succeeded: the rp_id. */
	return key->operation->rp_id;
}

/* Sets up a U2F wait that ends when the key is stopped. */
static void
sk_wait_u2f(
	struct sk_key *key,
	unsigned timeout_ms,
	struct pk_u2f_wait *wait)
{
	/* The time, and the stop. */
	memset(wait, 0, sizeof(*wait));
	wait->timeout_ms = timeout_ms;
	wait->cancelled = sk_u2f_cancelled;
	wait->cancelled_context = key;
}

/* Tells a U2F wait whether the key is stopped. */
static int
sk_u2f_cancelled(
	void *context)
{
	struct sk_key *key;
	int stopped;

	/* The key's stop. */
	key = context;
	stopped = sk_key_stopped(key);

	/* Succeeded: whether. */
	return stopped;
}
