/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worker: the thread that carries one operation out.
 *
 * It checks that the relying party is the origin's (only this thread reads
 * the public suffix table), lists the keys again and again, has each new one
 * identified and asked about the credentials, waits for the dialog to allow
 * a touch, lets the user choose among several keys by touching one, asks for
 * the PIN when the key wants it, has the key do the operation, and lets the
 * user choose the account.  A key whose channel is busy is asked again after a
 * rest, with the dialog told to wait; a key that comes while another waits for
 * a touch joins the choice.  Every turn looks for a cancel and the deadline.
 * At the end it ends every key's thread, wipes the secrets, and tells DONE.
 */

#include "userland/desktop/wayland/backend/security-key/security-key-private.h"

#include "userland/desktop/website/webauthn-rules.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * What a step came to: go on, choose a key again, end telling nothing
 * (cancelled), or the operation's end (a KL_BACKEND_SECURITY_KEY_END_*).
 */
#define SK_GO			(-1)
#define SK_RESTART		(-2)
#define SK_SILENT		(-3)

/* The rest before a key is chosen again, so a key that keeps failing does not spin the worker. */
#define SK_AGAIN_NS		50000000L

static int sk_carry_out(struct kl_backend_security_key *operation);
static void sk_rest(struct kl_backend_security_key *operation, unsigned *seen);
static int sk_party_valid(struct kl_backend_security_key *operation);
static int sk_hash(const char *text, uint8_t *digest);
static int sk_tick(struct kl_backend_security_key *operation);
static void sk_advance(struct kl_backend_security_key *operation, struct sk_key *key);
static void sk_identified(struct kl_backend_security_key *operation, struct sk_key *key);
static void sk_probed(struct kl_backend_security_key *operation, struct sk_key *key);
static void sk_count_failure(struct sk_key *key);
static unsigned sk_eligible(const struct kl_backend_security_key *operation, const struct sk_key *key);
static int sk_has_es256(const struct kl_backend_security_key *operation);
static int sk_choose(struct kl_backend_security_key *operation, struct sk_key **chosen);
static int sk_candidates(struct kl_backend_security_key *operation, int shown, struct sk_key **candidates, size_t *count,
    unsigned *pending);
static int sk_newcomer(struct kl_backend_security_key *operation, int maybe);
static int sk_settle(struct kl_backend_security_key *operation, struct sk_key **keys, size_t count);
static int sk_busy_shown(const struct sk_key *key);
static int sk_next_batch(struct kl_backend_security_key *operation, struct sk_key *key);
static void sk_no_key(struct kl_backend_security_key *operation);
static int sk_race(struct kl_backend_security_key *operation, struct sk_key **candidates, size_t count, struct sk_key **chosen);
static int sk_race_done(struct kl_backend_security_key *operation, struct sk_key *key, enum sk_command command,
    struct sk_key **chosen);
static int sk_race_failure(struct kl_backend_security_key *operation, struct sk_key *key, enum sk_command command);
static enum sk_command sk_race_command(const struct sk_key *key);
static int sk_use(struct kl_backend_security_key *operation, struct sk_key *key);
static int sk_pin(struct kl_backend_security_key *operation, struct sk_key *key, int *wrong);
static int sk_hidden(struct kl_backend_security_key *operation, struct sk_key *key, int *wrong);
static int sk_hidden_exclusion(struct kl_backend_security_key *operation, struct sk_key *key, int *wrong);
static int sk_await(struct kl_backend_security_key *operation, struct sk_key *key, int touching);
static int sk_failure(struct kl_backend_security_key *operation, struct sk_key *key, int *wrong);
static int sk_status_failure(struct sk_key *key);
static int sk_pin_needed(const struct kl_backend_security_key *operation, const struct sk_key *key);
static void sk_drop_token(struct kl_backend_security_key *operation, struct sk_key *key);
static int sk_answer(struct kl_backend_security_key *operation, struct sk_key *key);
static int sk_answer_get(struct kl_backend_security_key *operation, struct sk_key *key);
static int sk_account(struct kl_backend_security_key *operation, const struct pk_assertion_reply *replies, size_t count, unsigned *index);
static void sk_finish(struct kl_backend_security_key *operation, int outcome);
static void sk_pause(void);

/*
 * The worker's thread: carries the operation out, then ends it.
 */
void *
sk_run(
	void *argument)
{
	struct kl_backend_security_key *operation;
	int outcome;

	/* The operation, to its end. */
	operation = argument;
	outcome = sk_carry_out(operation);
	sk_finish(operation, outcome);

	/* Succeeded: ended. */
	return NULL;
}

/* Carries the operation out: its end (an END_*), or SK_SILENT when cancelled. */
static int
sk_carry_out(
	struct kl_backend_security_key *operation)
{
	struct kl_backend_security_key_event event;
	struct sk_key *key;
	int valid;
	int outcome;

	/* The relying party must be the origin's before anything shows. */
	valid = sk_party_valid(operation);
	if (valid == 0)
		return KL_BACKEND_SECURITY_KEY_END_INVALID;
	if (valid < 0)
		return KL_BACKEND_SECURITY_KEY_END_FAILED;
	memset(&event, 0, sizeof(event));
	event.kind = KL_BACKEND_SECURITY_KEY_EVENT_CHECKED;
	sk_event_push(operation, &event);
	sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);

	/* A key chosen and used; a key that fails or leaves sends back to choosing. */
	for (;;) {
		key = NULL;
		outcome = sk_choose(operation, &key);
		if (outcome == SK_GO)
			outcome = sk_use(operation, key);
		if (outcome != SK_RESTART)
			break;
		sk_pause();
	}

	/* Succeeded: the end. */
	return outcome;
}

/* Checks the rp_id and the appid against the origin and hashes them: 1, 0 when not allowed, -1 on a failure. */
static int
sk_party_valid(
	struct kl_backend_security_key *operation)
{
	int allowed;
	int error;

	/* The rp_id is the origin's host or a registrable suffix of it. */
	allowed = webauthn_rp_id_valid(operation->rp_id, operation->origin_host);
	if (!allowed)
		return 0;

	/* The appid, for a sign-in only, is the origin's too. */
	if (operation->appid != NULL) {
		if (operation->operation != KL_BACKEND_SECURITY_KEY_GET)
			return 0;
		allowed = webauthn_appid_allowed(operation->appid, operation->origin_host, operation->rp_id);
		if (!allowed)
			return 0;
	}

	/* The application parameters of the answers. */
	error = sk_hash(operation->rp_id, operation->rp_hash);
	if (error != 0)
		return -1;
	if (operation->appid != NULL) {
		error = sk_hash(operation->appid, operation->appid_hash);
		if (error != 0)
			return -1;
	}

	/* Succeeded: allowed. */
	return 1;
}

/* The SHA-256 of a string: 0 or an errno value. */
static int
sk_hash(
	const char *text,
	uint8_t *digest)
{
	struct pk_crypto_part part;
	int error;

	/* One part. */
	part.data = (const uint8_t *)text;
	part.size = strlen(text);
	error = pk_crypto_sha256(&part, 1U, digest);

	/* Succeeded or not: the errno value. */
	return error;
}

/*
 * One turn of the worker's waits: a cancel or the deadline ends it; the keys
 * are listed when due, the keys that left are freed, and each new key's
 * identification goes on.  The caller then looks and waits.
 */
static int
sk_tick(
	struct kl_backend_security_key *operation)
{
	uint64_t now;
	size_t index;
	int cancelled;
	int rescan;

	/* What the event loop asked. */
	(void)pthread_mutex_lock(&operation->lock);

	cancelled = operation->cancelled;
	rescan = operation->rescan;
	operation->rescan = 0;

	(void)pthread_mutex_unlock(&operation->lock);
	if (cancelled)
		return SK_SILENT;
	now = sk_now_ms();
	if (now >= operation->deadline_ms)
		return KL_BACKEND_SECURITY_KEY_END_TIMEOUT;

	/* The keys plugged in now. */
	if (rescan || operation->scan_ms == 0U || now >= operation->scan_ms + SK_SCAN_MS) {
		sk_keys_scan(operation);
		operation->scan_ms = now;
	}
	sk_keys_reap(operation);

	/* The new keys' questions, which need no touch. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		if (operation->keys[index].used && !operation->keys[index].leaving)
			sk_advance(operation, &operation->keys[index]);
	}

	/* Succeeded: go on. */
	return SK_GO;
}

/* Waits a slice for something to change. */
static void
sk_rest(
	struct kl_backend_security_key *operation,
	unsigned *seen)
{
	/* A key's answer or the event loop wakes it early. */
	sk_wait(operation, seen, SK_SLICE_MS);
}

/* Takes a new key's next step once its command has ended. */
static void
sk_advance(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	int waiting;
	int done;

	/* Only a key being identified or probed. */
	if (key->stage != SK_STAGE_IDENTIFY && key->stage != SK_STAGE_PROBE)
		return;
	waiting = sk_key_retry(key);
	if (waiting)
		return;
	done = sk_key_done(key);
	if (!done)
		return;

	/* A key unplugged under its command. */
	if (key->lost) {
		sk_key_leave(key);
		return;
	}

	/* A busy channel is no failure: asked again after a rest. */
	if (key->error == EBUSY) {
		sk_key_busy(key);
		return;
	}

	/* The step's answer. */
	if (key->stage == SK_STAGE_IDENTIFY)
		sk_identified(operation, key);
	else
		sk_probed(operation, key);
}

/* A key has said what it is: whether it can do the request, and whether it is to be asked about the list. */
static void
sk_identified(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	/* A key that did not answer is asked again, and left alone after a few. */
	if (key->error != 0) {
		sk_count_failure(key);
		if (key->bad) {
			key->stage = SK_STAGE_READY;
			return;
		}
		sk_key_later(key);
		return;
	}
	key->failures = 0U;

	/* Whether it can do what is asked. */
	key->ineligible = sk_eligible(operation, key);
	if (key->ineligible != 0U) {
		key->stage = SK_STAGE_READY;
		return;
	}

	/* A sign-in none of whose credentials this key can hold. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_GET && operation->credential_count != 0U && key->list_count == 0U) {
		key->no_credential = 1;
		key->stage = SK_STAGE_READY;
		return;
	}

	/* A list to ask about. */
	if (operation->credential_count != 0U) {
		key->probe_token = 0;
		key->stage = SK_STAGE_PROBE;
		sk_key_issue(key, SK_PROBE);
		return;
	}

	/* A sign-in without a list: a CTAP2 key may hold any credential of the relying party, a U2F key none. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_GET) {
		if (key->ctap2)
			key->has_credential = 1;
		else
			key->no_credential = 1;
	}
	key->stage = SK_STAGE_READY;
}

/* A key has answered about the list. */
static void
sk_probed(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	unsigned verifies;

	/* A key that did not answer is asked again, and left alone after a few. */
	if (key->error != 0) {
		sk_count_failure(key);
		if (key->bad) {
			key->stage = SK_STAGE_READY;
			return;
		}
		sk_key_later(key);
		return;
	}
	key->failures = 0U;
	key->stage = SK_STAGE_READY;

	/* A registration: whether it holds an excluded credential. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_CREATE) {
		key->excluded = key->probe_found;
		return;
	}

	/* A sign-in: it holds one, or may hold one it only shows after user verification, or none. */
	verifies = 0U;
	if (key->ctap2)
		verifies = key->info.options & (PK_OPTION_CLIENT_PIN_SET | PK_OPTION_UV);
	if (key->probe_found)
		key->has_credential = 1;
	else if (verifies != 0U)
		key->maybe = 1;
	else
		key->no_credential = 1;
}

/* Counts a key's failure in a row; after a few it is left alone. */
static void
sk_count_failure(
	struct sk_key *key)
{
	/* One more. */
	key->failures++;
	if (key->failures >= SK_FAILURES_MAX)
		key->bad = 1;
}

/* Why a key cannot do the request: 0 when it can, else the end when no key can. */
static unsigned
sk_eligible(
	const struct kl_backend_security_key *operation,
	const struct sk_key *key)
{
	int pin_set;
	int builtin;
	int es256;

	/* What the key can verify the user with. */
	pin_set = 0;
	builtin = 0;
	if (key->ctap2) {
		if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U)
			pin_set = 1;
		if ((key->info.options & PK_OPTION_UV) != 0U)
			builtin = 1;
	}

	/* A key on USB is not a platform authenticator. */
	if (operation->attachment == KL_BACKEND_SECURITY_KEY_PLATFORM)
		return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;

	/* A U2F key verifies no user, keeps no credential of its own, and signs ES256 only. */
	if (!key->ctap2) {
		if (operation->user_verification == KL_BACKEND_SECURITY_KEY_REQUIRED)
			return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;
		if (operation->operation == KL_BACKEND_SECURITY_KEY_CREATE) {
			if (operation->resident_key == KL_BACKEND_SECURITY_KEY_REQUIRED)
				return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;
			es256 = sk_has_es256(operation);
			if (!es256)
				return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;
		}
		return 0U;
	}

	/* A CTAP2 key: resident keys when required, and user verification when required. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_CREATE &&
	    operation->resident_key == KL_BACKEND_SECURITY_KEY_REQUIRED && (key->info.options & PK_OPTION_RK) == 0U)
		return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;
	if (operation->user_verification == KL_BACKEND_SECURITY_KEY_REQUIRED && !pin_set && !builtin) {
		if ((key->info.options & PK_OPTION_CLIENT_PIN) != 0U)
			return KL_BACKEND_SECURITY_KEY_END_NO_PIN;
		return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;
	}

	/* A key that wants a new PIN before it takes one, when the PIN is needed. */
	if (key->info.force_pin_change && pin_set && operation->user_verification != KL_BACKEND_SECURITY_KEY_DISCOURAGED)
		return KL_BACKEND_SECURITY_KEY_END_PIN_CHANGE;

	/* Succeeded: it can. */
	return 0U;
}

/* Tells whether the request's algorithms include ES256. */
static int
sk_has_es256(
	const struct kl_backend_security_key *operation)
{
	size_t index;

	/* Each algorithm. */
	for (index = 0U;
	     index < operation->algorithm_count;
	     index++) {
		if (operation->algorithms[index] == PK_COSE_ES256)
			return 1;
	}

	/* Succeeded: not among them. */
	return 0;
}

/*
 * Waits until there is a key to go on with and the dialog allows a touch:
 * SK_GO with *chosen, SK_RESTART, or an end.
 */
static int
sk_choose(
	struct kl_backend_security_key *operation,
	struct sk_key **chosen)
{
	struct sk_key *candidates[SK_KEYS_MAX];
	uint64_t ready_ms;
	uint64_t now;
	size_t count;
	size_t index;
	unsigned pending;
	unsigned seen;
	int shown;
	int outcome;

	/* Until a key can be chosen. */
	seen = 0U;
	ready_ms = 0U;
	for (;;) {
		outcome = sk_tick(operation);
		if (outcome != SK_GO)
			return outcome;

		/* Whether the dialog allows a touch yet. */
		(void)pthread_mutex_lock(&operation->lock);

		shown = operation->show;

		(void)pthread_mutex_unlock(&operation->lock);

		/* The keys that can be gone on with, or why none can. */
		count = 0U;
		pending = 0U;
		outcome = sk_candidates(operation, shown, candidates, &count, &pending);
		if (outcome >= 0)
			return outcome;
		if (count == 0U) {
			ready_ms = 0U;
			sk_rest(operation, &seen);
			continue;
		}

		/* A key still being asked is waited for a little. */
		now = sk_now_ms();
		if (pending != 0U) {
			if (ready_ms == 0U)
				ready_ms = now;
			if (now - ready_ms < SK_SCAN_MS) {
				sk_rest(operation, &seen);
				continue;
			}
		}

		/* The touch waits for the dialog. */
		if (!shown) {
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);
			sk_rest(operation, &seen);
			continue;
		}

		/* One key, or the one the user touches; a key that comes later is new to the choice. */
		for (index = 0U;
		     index < count;
		     index++)
			candidates[index]->seen = 1;
		if (count == 1U) {
			*chosen = candidates[0];
			return SK_GO;
		}
		outcome = sk_race(operation, candidates, count, chosen);
		return outcome;
	}
}

/*
 * Gives the keys to go on with.  With none and none still being asked, tells
 * why (the state), or, once the dialog is shown, ends the operation (the
 * END_* returned); SK_GO when it goes on.
 */
static int
sk_candidates(
	struct kl_backend_security_key *operation,
	int shown,
	struct sk_key **candidates,
	size_t *count,
	unsigned *pending)
{
	struct sk_key *maybe[SK_KEYS_MAX];
	struct sk_key *key;
	unsigned present;
	unsigned bad;
	unsigned ineligible;
	unsigned replug;
	unsigned none;
	unsigned reason;
	size_t maybe_count;
	size_t index;
	int shown_busy;
	int busy;
	int idle;

	/* Each key held. */
	*count = 0U;
	*pending = 0U;
	present = 0U;
	bad = 0U;
	ineligible = 0U;
	replug = 0U;
	none = 0U;
	reason = 0U;
	maybe_count = 0U;
	busy = 0;
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->leaving)
			continue;
		present++;
		shown_busy = sk_busy_shown(key);
		if (shown_busy)
			busy = 1;
		if (key->bad) {
			bad++;
			continue;
		}
		if (key->stage != SK_STAGE_READY) {
			(*pending)++;
			continue;
		}
		idle = sk_key_idle(key);
		if (!idle) {
			(*pending)++;
			continue;
		}
		if (key->ineligible != 0U) {
			ineligible++;
			if (reason == 0U)
				reason = key->ineligible;
			continue;
		}
		if (key->replug) {
			replug++;
			continue;
		}
		if (operation->operation == KL_BACKEND_SECURITY_KEY_GET && key->no_credential) {
			none++;
			continue;
		}
		if (operation->operation == KL_BACKEND_SECURITY_KEY_GET && key->maybe) {
			maybe[maybe_count] = key;
			maybe_count++;
			continue;
		}
		candidates[*count] = key;
		(*count)++;
	}

	/* A credential only user verification shows is looked for when no key shows one without it. */
	if (*count == 0U) {
		for (index = 0U;
		     index < maybe_count;
		     index++)
			candidates[index] = maybe[index];
		*count = maybe_count;
	}
	if (*count != 0U)
		return SK_GO;

	/* A key still asked: the dialog waits while its channel is busy. */
	if (*pending != 0U) {
		if (busy)
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);
		return SK_GO;
	}

	/* No key at all. */
	if (present == 0U) {
		sk_no_key(operation);
		return SK_GO;
	}

	/* Every key there is cannot do the request: told once the dialog is there to say so. */
	if (bad == present || (ineligible != 0U && ineligible + bad == present)) {
		if (!shown) {
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);
			return SK_GO;
		}
		if (bad == present)
			return KL_BACKEND_SECURITY_KEY_END_FAILED;
		return (int)reason;
	}

	/* A key to plug in again, or none holds a credential of the relying party. */
	if (replug != 0U)
		sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_REPLUG, 0U, 0U, 0, 0U);
	else if (none != 0U)
		sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WRONG_KEY, 0U, 0U, 0, 0U);
	else
		sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);

	/* Succeeded: it waits. */
	return SK_GO;
}

/* Tells what to do with no key held: plug one in, let the compositor have it, or wait for another program. */
static void
sk_no_key(
	struct kl_backend_security_key *operation)
{
	const struct sk_listing *listing;
	uint64_t now;

	/* A node kept from the compositor for want of permission, told once it has lasted. */
	listing = &operation->listing;
	now = sk_now_ms();
	if (listing->blocked != 0U) {
		if (operation->blocked_ms == 0U)
			operation->blocked_ms = now;
		if (now - operation->blocked_ms >= SK_BLOCKED_MS) {
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_NO_ACCESS, 0U, 0U, 0, 0U);
			return;
		}
	} else {
		operation->blocked_ms = 0U;
		/* Keys that another program holds are waited for. */
		if (listing->listed != 0U && listing->busy == listing->listed) {
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);
			return;
		}
	}

	/* None plugged in. */
	sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_INSERT, 0U, 0U, 0, 0U);
}

/*
 * Has the user touch one of several keys: SK_GO with the key to go on with,
 * SK_RESTART, or an end (a key that did the whole operation by the touch).
 */
static int
sk_race(
	struct kl_backend_security_key *operation,
	struct sk_key **candidates,
	size_t count,
	struct sk_key **chosen)
{
	enum sk_command commands[SK_KEYS_MAX];
	struct sk_key *key;
	struct sk_key *refused;
	size_t index;
	size_t other;
	size_t racing;
	size_t busy;
	size_t refusals;
	unsigned seen;
	int maybe;
	int waiting;
	int shown_busy;
	int newcomer;
	int done;
	int outcome;

	/* Only this race's refusals count. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++)
		operation->keys[index].race_refused = 0;

	/* Each key's own command, at once: a touch alone where there is one, else the operation itself. */
	maybe = candidates[0]->maybe;
	for (index = 0U;
	     index < count;
	     index++) {
		key = candidates[index];
		commands[index] = sk_race_command(key);
		sk_key_issue(key, commands[index]);
	}
	sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_TOUCH, (unsigned)count, 0U, 0, 0U);

	/* The first touch, or every key out. */
	seen = 0U;
	racing = count;
	while (racing != 0U) {
		outcome = sk_tick(operation);
		if (outcome != SK_GO)
			return outcome;
		for (index = 0U;
		     index < count;
		     index++) {
			key = candidates[index];
			if (key == NULL)
				continue;
			if (key->leaving) {
				candidates[index] = NULL;
				racing--;
				continue;
			}
			waiting = sk_key_retry(key);
			if (waiting)
				continue;
			done = sk_key_done(key);
			if (!done)
				continue;

			/* Touched: the other keys stop. */
			if (key->error == 0) {
				for (other = 0U;
				     other < count;
				     other++) {
					if (other != index && candidates[other] != NULL)
						sk_key_stop(candidates[other]);
				}
				outcome = sk_race_done(operation, key, commands[index], chosen);
				return outcome;
			}

			/* A busy channel is tried again after a rest. */
			if (key->error == EBUSY) {
				sk_key_busy(key);
				continue;
			}

			/* A key to be asked again (after a rest), or one out of the race. */
			outcome = sk_race_failure(operation, key, commands[index]);
			if (outcome == SK_GO) {
				sk_key_later(key);
				continue;
			}
			candidates[index] = NULL;
			racing--;
		}

		/* The dialog waits while every key left is busy. */
		busy = 0U;
		for (index = 0U;
		     index < count;
		     index++) {
			if (candidates[index] == NULL)
				continue;
			shown_busy = sk_busy_shown(candidates[index]);
			if (shown_busy)
				busy++;
		}
		if (racing != 0U && busy == racing)
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);
		else if (racing != 0U)
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_TOUCH, (unsigned)racing, 0U, 0, 0U);

		/* A key that came and can join: every key is asked again together. */
		newcomer = sk_newcomer(operation, maybe);
		if (newcomer) {
			outcome = sk_settle(operation, candidates, count);
			if (outcome != SK_GO)
				return outcome;

			/* A touch that crossed the stop is taken. */
			for (index = 0U;
			     index < count;
			     index++) {
				key = candidates[index];
				if (key != NULL && !key->leaving && key->error == 0) {
					outcome = sk_race_done(operation, key, commands[index], chosen);
					return outcome;
				}
			}
			return SK_RESTART;
		}
		sk_rest(operation, &seen);
	}

	/* A key that only wanted its PIN, alone of its kind, goes on; several of them cannot be told apart. */
	refused = NULL;
	refusals = 0U;
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (key->used && !key->leaving && key->race_refused) {
			refused = key;
			refusals++;
		}
	}
	if (refusals == 1U) {
		*chosen = refused;
		return SK_GO;
	}
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->leaving || !key->race_refused)
			continue;

		/* A key with a PIN that would not even be chosen by a touch is put aside. */
		if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U)
			key->bad = 1;
		else
			key->ineligible = KL_BACKEND_SECURITY_KEY_END_NO_PIN;
	}

	/* Succeeded: choose again. */
	return SK_RESTART;
}

/* The key of a race that was touched: chosen, or the operation's answer. */
static int
sk_race_done(
	struct kl_backend_security_key *operation,
	struct sk_key *key,
	enum sk_command command,
	struct sk_key **chosen)
{
	size_t index;
	int needed;
	int outcome;

	/*
	 * The keys held when the person chose do not join again; one plugged in later joins while the touch of the
	 * operation is waited for.
	 */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++)
		operation->keys[index].seen = 1;

	/* The touch of an excluded key. */
	if (command == SK_EXCLUDED)
		return KL_BACKEND_SECURITY_KEY_END_EXCLUDED;

	/* A selection, or an answer made without the PIN the request needs: the key is used next. */
	needed = sk_pin_needed(operation, key);
	if (command == SK_SELECT || needed) {
		sk_command_forget(key);
		*chosen = key;
		return SK_GO;
	}

	/* The operation is done. */
	outcome = sk_answer(operation, key);
	return outcome;
}

/* What a failure in a race means: SK_GO to ask the key again, or SK_RESTART when it leaves the race. */
static int
sk_race_failure(
	struct kl_backend_security_key *operation,
	struct sk_key *key,
	enum sk_command command)
{
	unsigned builtin;
	int next;

	/* Unplugged. */
	if (key->lost) {
		sk_key_leave(key);
		return SK_RESTART;
	}

	/* The command was stopped, or the key's own wait for the touch ended. */
	if (key->error == ECANCELED)
		return SK_GO;
	if (key->failure == PK_FAILURE_STATUS && (key->status == PK_CTAP2_USER_ACTION_TIMEOUT ||
	    key->status == PK_CTAP2_KEEPALIVE_CANCEL || key->status == SK_CTAP2_UP_REQUIRED))
		return SK_GO;

	/*
	 * A key quiet before the deadline (a command that waits for a touch is given all the time left) is
	 * counted and asked again, until left alone.
	 */
	if (key->error == ETIMEDOUT) {
		sk_count_failure(key);
		if (!key->bad)
			return SK_GO;
		return SK_RESTART;
	}

	/* An answer that does not match the request would be the same again: the key is put aside at once. */
	if (key->error == EBADMSG) {
		key->bad = 1;
		return SK_RESTART;
	}

	/* A key that will not wait for the touch without the PIN leaves the race, and goes on if it is left alone. */
	if (command == SK_SELECT && key->failure == PK_FAILURE_PIN_REQUIRED) {
		key->race_refused = 1;
		return SK_RESTART;
	}

	/* A key without a PIN that wants the user verified: its own verification once, else it wants a PIN. */
	if (command != SK_SELECT && key->failure == PK_FAILURE_PIN_REQUIRED) {
		builtin = key->info.options & PK_OPTION_UV;
		if (builtin != 0U && !key->uv_forced) {
			key->uv_forced = 1;
			return SK_GO;
		}
		key->pin_required = 1;
		key->race_refused = 1;
		return SK_RESTART;
	}

	/* No credential in the batch asked: the next, or none at all. */
	if (command == SK_FINAL && key->failure == PK_FAILURE_STATUS && key->status == PK_CTAP2_NO_CREDENTIALS) {
		next = sk_next_batch(operation, key);
		if (next)
			return SK_GO;
	}

	/* A key without the credential is noted for a sign-in. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_GET &&
	    ((key->failure == PK_FAILURE_STATUS && key->status == PK_CTAP2_NO_CREDENTIALS) ||
	    (key->error == EPROTO && key->u2f_status == PK_U2F_SW_WRONG_DATA))) {
		key->no_credential = 1;
		return SK_RESTART;
	}

	/* A key that did not answer is counted and asked again, until left alone; a refusal puts the key aside. */
	if (key->failure == PK_FAILURE_DEVICE && key->u2f_status == 0U) {
		sk_count_failure(key);
		if (!key->bad)
			return SK_GO;
		return SK_RESTART;
	}
	key->bad = 1;

	/* Succeeded: out of the race. */
	return SK_RESTART;
}

/*
 * Whether a key that came after the choice can join it (a key that only may
 * hold the credential does not join one that does).
 */
static int
sk_newcomer(
	struct kl_backend_security_key *operation,
	int maybe)
{
	struct sk_key *key;
	size_t index;
	int idle;

	/* Each key not yet part of a choice. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->leaving || key->seen || key->bad || key->stage != SK_STAGE_READY ||
		    key->ineligible != 0U || key->replug)
			continue;
		if (operation->operation == KL_BACKEND_SECURITY_KEY_GET && (key->no_credential || (key->maybe && !maybe)))
			continue;
		idle = sk_key_idle(key);
		if (idle)
			return 1;
	}

	/* Succeeded: none. */
	return 0;
}

/*
 * Stops the keys' commands and waits for each to end, so an answer that
 * crossed the stop can still be read: SK_GO, or an outcome.  A key that left
 * is dropped from keys (NULL), since its slot may take another key.
 */
static int
sk_settle(
	struct kl_backend_security_key *operation,
	struct sk_key **keys,
	size_t count)
{
	size_t index;
	unsigned seen;
	int waiting;
	int done;
	int outcome;

	/* The stop. */
	for (index = 0U;
	     index < count;
	     index++) {
		if (keys[index] != NULL)
			sk_key_stop(keys[index]);
	}

	/* Until each ended; a key that left is dropped, so another one in its slot is never read as it. */
	seen = 0U;
	for (;;) {
		waiting = 0;
		for (index = 0U;
		     index < count;
		     index++) {
			if (keys[index] == NULL)
				continue;
			if (keys[index]->leaving) {
				keys[index] = NULL;
				continue;
			}
			done = sk_key_done(keys[index]);
			if (!done)
				waiting = 1;
		}
		if (!waiting)
			break;
		outcome = sk_tick(operation);
		if (outcome != SK_GO)
			return outcome;
		sk_rest(operation, &seen);
	}

	/* Succeeded: all ended. */
	return SK_GO;
}

/* Whether the dialog shows the key as busy. */
static int
sk_busy_shown(
	const struct sk_key *key)
{
	uint64_t now;

	/* Its busy answers went on for a while, and the last was a moment ago. */
	if (key->busy_ms == 0U)
		return 0;
	now = sk_now_ms();
	if (now >= key->busy_ms + SK_BUSY_GAP_MS || key->busy_ms < key->busy_since_ms + SK_BUSY_SHOWN_MS)
		return 0;

	/* Succeeded: busy. */
	return 1;
}

/*
 * After a sign-in's NO_CREDENTIALS: moves to the next batch when the silent
 * question did not say which one holds the credential.  1 when there is one.
 */
static int
sk_next_batch(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	int moved;

	/* Only a list whose holding batch is not known. */
	if (operation->operation != KL_BACKEND_SECURITY_KEY_GET || operation->credential_count == 0U || !key->ctap2 ||
	    key->probe_sure)
		return 0;
	moved = sk_command_next_batch(key);

	/* Succeeded or not: whether it moved. */
	return moved;
}

/* The command a key runs in a race. */
static enum sk_command
sk_race_command(
	const struct sk_key *key)
{
	/*
	 * A CTAP 2.1 key is asked for its touch alone, and so is a key with a
	 * PIN before 2.1 (which could not do the operation without it).
	 */
	if (key->ctap2 && (key->info.versions & PK_INFO_FIDO_2_1) != 0U)
		return SK_SELECT;
	if (key->ctap2 && (key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U)
		return SK_SELECT;
	if (key->excluded)
		return SK_EXCLUDED;

	/* Succeeded: the operation itself. */
	return SK_FINAL;
}

/*
 * Has the one chosen key do the operation, with its PIN when needed: an end,
 * SK_RESTART to choose again, or SK_SILENT.
 */
static int
sk_use(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	enum sk_command command;
	int needed;
	int wrong;
	int next;
	int outcome;

	/* Until the key answers, or its failure ends or restarts the operation. */
	wrong = 0;
	for (;;) {
		if (key->leaving)
			return SK_RESTART;

		/* The PIN's token, when needed and not held. */
		needed = sk_pin_needed(operation, key);
		if (needed && !key->token_held) {
			outcome = sk_pin(operation, key, &wrong);
			if (outcome != SK_GO)
				return outcome;
		}

		/* A credential that only shows with user verification is looked for with the token. */
		if (key->maybe && key->token_held) {
			outcome = sk_hidden(operation, key, &wrong);
			if (outcome == SK_GO && key->maybe)
				continue;
			if (outcome != SK_GO)
				return outcome;
		}

		/* A registration whose list took several messages: which the key holds, asked with the token. */
		if (operation->operation == KL_BACKEND_SECURITY_KEY_CREATE && key->token_held && key->list_long &&
		    !key->excluded && !key->exclude_asked) {
			outcome = sk_hidden_exclusion(operation, key, &wrong);
			if (outcome != SK_GO)
				return outcome;
			continue;
		}

		/* The operation, waiting for the touch. */
		command = SK_FINAL;
		if (key->excluded)
			command = SK_EXCLUDED;
		sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_TOUCH, 1U, 0U, 0, 0U);
		sk_key_issue(key, command);
		outcome = sk_await(operation, key, 1);
		if (outcome != SK_GO)
			return outcome;
		if (key->error == 0) {
			if (command == SK_EXCLUDED)
				return KL_BACKEND_SECURITY_KEY_END_EXCLUDED;
			outcome = sk_answer(operation, key);
			return outcome;
		}

		/* No credential in the batch asked: the next batch, asked for a touch again. */
		if (command == SK_FINAL && key->failure == PK_FAILURE_STATUS && key->status == PK_CTAP2_NO_CREDENTIALS) {
			next = sk_next_batch(operation, key);
			if (next)
				continue;
		}

		/* What the failure means. */
		outcome = sk_failure(operation, key, &wrong);
		if (outcome != SK_GO)
			return outcome;
	}
}

/* Asks the user for the key's PIN and gets the key's token: SK_GO with the token held, or an outcome. */
static int
sk_pin(
	struct kl_backend_security_key *operation,
	struct sk_key *key,
	int *wrong)
{
	unsigned retries;
	unsigned failures;
	unsigned seen;
	unsigned user;
	int given;
	int outcome;

	/* A key that wants a new PIN takes none. */
	if (key->info.force_pin_change)
		return KL_BACKEND_SECURITY_KEY_END_PIN_CHANGE;

	/* Until a token, or a failure that is not a wrong PIN. */
	seen = 0U;
	for (;;) {
		/* How the PIN stands; every failure to say counts, so a broken key is not asked for ever. */
		sk_key_issue(key, SK_PIN_STATE);
		outcome = sk_await(operation, key, 0);
		if (outcome != SK_GO)
			return outcome;
		if (key->error != 0) {
			failures = key->failures;
			outcome = sk_failure(operation, key, wrong);
			if (key->failures == failures)
				sk_count_failure(key);
			if (outcome == SK_GO && key->bad)
				outcome = SK_RESTART;
			if (outcome != SK_GO)
				return outcome;
			sk_pause();
			continue;
		}
		if (key->pin_state.power_cycle) {
			key->replug = 1;
			return SK_RESTART;
		}
		retries = 0U;
		if (key->pin_state.retries_given) {
			retries = key->pin_state.retries;
			if (retries == 0U)
				return KL_BACKEND_SECURITY_KEY_END_LOCKED;
		}

		/* The PIN before is wiped by the key's thread before a new one is taken. */
		for (;;) {
			(void)pthread_mutex_lock(&operation->lock);

			user = operation->pin_user;
			if (user == 0U) {
				operation->pin_question++;
				operation->pin_wanted = 1;
				operation->pin_given = 0;
			}

			(void)pthread_mutex_unlock(&operation->lock);
			if (user == 0U)
				break;
			outcome = sk_tick(operation);
			if (outcome != SK_GO)
				return outcome;
			if (key->leaving)
				return SK_RESTART;
			sk_rest(operation, &seen);
		}

		/* The person is told when the key gave no answer to the PIN before, though the key was chosen again since. */
		if (*wrong == 0 && key->pin_silent)
			*wrong = KL_BACKEND_SECURITY_KEY_PIN_UNANSWERED;

		/* The PIN is asked, with what became of the one before. */
		sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_PIN, 0U, retries, *wrong, 0U);

		/* The answer; the keys are looked at while it is waited for. */
		for (;;) {
			(void)pthread_mutex_lock(&operation->lock);

			given = operation->pin_given;
			if (given) {
				operation->pin_wanted = 0;
				operation->pin_user = key->index + 1U;
			}

			(void)pthread_mutex_unlock(&operation->lock);
			if (given)
				break;
			outcome = sk_tick(operation);
			if (outcome == SK_GO && key->leaving)
				outcome = SK_RESTART;
			if (outcome != SK_GO) {
				(void)pthread_mutex_lock(&operation->lock);

				operation->pin_wanted = 0;
				pk_crypto_wipe(operation->secret->pin, sizeof(operation->secret->pin));

				(void)pthread_mutex_unlock(&operation->lock);

				/*
				 * The key asked is gone or another is chosen: the screen starts over, so that what was
				 * typed for this key reaches no other.
				 */
				if (outcome == SK_RESTART)
					sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);

				/* Lets the key rest before it is tried again. */
				return outcome;
			}
			sk_rest(operation, &seen);
		}

		/* The token; the key's thread wipes the PIN. */
		sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_CHECKING, 0U, 0U, 0, 0U);
		sk_key_issue(key, SK_PIN_TOKEN);
		outcome = sk_await(operation, key, 0);
		if (outcome != SK_GO)
			return outcome;
		if (key->error == 0) {
			key->token_held = 1;
			key->failures = 0U;
			*wrong = 0;
			return SK_GO;
		}

		/* The key gave no answer to the PIN: the person enters it again. */
		if (key->pin_unanswered) {
			*wrong = KL_BACKEND_SECURITY_KEY_PIN_UNANSWERED;
			continue;
		}
		outcome = sk_failure(operation, key, wrong);
		if (outcome != SK_GO)
			return outcome;
	}
}

/* Asks, with the token, for a credential the key hides without user verification. */
static int
sk_hidden(
	struct kl_backend_security_key *operation,
	struct sk_key *key,
	int *wrong)
{
	int outcome;

	/* The silent question again. */
	key->probe_token = 1;
	sk_key_issue(key, SK_PROBE);
	outcome = sk_await(operation, key, 0);
	if (outcome != SK_GO)
		return outcome;
	key->probe_token = 0;

	/* Its failure; a token to be had again leaves it maybe, and the PIN is asked again. */
	if (key->error != 0) {
		outcome = sk_failure(operation, key, wrong);
		return outcome;
	}

	/* Found, or the key has none after all. */
	key->maybe = 0;
	if (key->probe_found) {
		key->has_credential = 1;
		return SK_GO;
	}
	key->no_credential = 1;

	/* Succeeded: choose again. */
	return SK_RESTART;
}

/* Asks, with the token, whether the key holds a credential the registration excludes: SK_GO, or an outcome. */
static int
sk_hidden_exclusion(
	struct kl_backend_security_key *operation,
	struct sk_key *key,
	int *wrong)
{
	int outcome;

	/* The silent question over every batch. */
	key->probe_token = 1;
	sk_key_issue(key, SK_PROBE);
	outcome = sk_await(operation, key, 0);
	if (outcome != SK_GO)
		return outcome;
	key->probe_token = 0;

	/* Its failure (a token to be had again asks the PIN, then this again). */
	if (key->error != 0) {
		outcome = sk_failure(operation, key, wrong);
		return outcome;
	}
	key->exclude_asked = 1;
	key->excluded = key->probe_found;

	/* Succeeded: known. */
	return SK_GO;
}

/*
 * Waits for the key's command: SK_GO when it ended, SK_RESTART when the key
 * left (or, while it waits for a touch, a new key can join the choice), or an
 * outcome.  A busy channel is tried again, with the dialog told to wait.
 */
static int
sk_await(
	struct kl_backend_security_key *operation,
	struct sk_key *key,
	int touching)
{
	struct kl_backend_security_key_event before;
	struct sk_key *settled;
	unsigned seen;
	int told_busy;
	int shown_busy;
	int newcomer;
	int waiting;
	int done;
	int outcome;

	/* The state to go back to after a busy channel. */
	(void)pthread_mutex_lock(&operation->lock);

	before = operation->last_state;

	(void)pthread_mutex_unlock(&operation->lock);

	/* The keys are looked at while it is waited for. */
	seen = 0U;
	told_busy = 0;
	for (;;) {
		waiting = sk_key_retry(key);
		if (!waiting) {
			done = sk_key_done(key);
			if (done && key->error != EBUSY)
				break;
			if (done)
				sk_key_busy(key);
		}
		outcome = sk_tick(operation);
		if (outcome != SK_GO)
			return outcome;
		if (key->leaving)
			return SK_RESTART;

		/* The dialog waits while the channel is busy. */
		shown_busy = sk_busy_shown(key);
		if (shown_busy && !told_busy) {
			sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_WAIT, 0U, 0U, 0, 0U);
			told_busy = 1;
		} else if (!shown_busy && told_busy) {
			sk_state_push(operation, before.state, before.keys, before.retries, before.wrong, before.accounts);
			told_busy = 0;
		}

		/* A key that came before the touch joins the choice. */
		if (touching && !shown_busy) {
			newcomer = sk_newcomer(operation, key->maybe);
			if (newcomer) {
				settled = key;
				outcome = sk_settle(operation, &settled, 1U);
				if (outcome != SK_GO)
					return outcome;

				/* A touch that crossed the stop is taken. */
				if (settled != NULL && settled->error == 0)
					return SK_GO;
				return SK_RESTART;
			}
		}
		sk_rest(operation, &seen);
	}

	/* Succeeded: ended. */
	return SK_GO;
}

/* What a failure of the one key means: SK_GO to try again, SK_RESTART to choose again, or an end. */
static int
sk_failure(
	struct kl_backend_security_key *operation,
	struct sk_key *key,
	int *wrong)
{
	int pin_set;
	int builtin;
	int outcome;

	/* Whether the key has a PIN to ask for. */
	pin_set = 0;
	if (key->ctap2 && (key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U)
		pin_set = 1;

	/* What the status says about the PIN and the user verification. */
	switch (key->failure) {
	case PK_FAILURE_PIN_WRONG:
		/* A key without a PIN cannot have been given a wrong one: counted as any refusal. */
		if (!pin_set) {
			sk_count_failure(key);
			return SK_RESTART;
		}

		/* The key wants the PIN, which was wrong. */
		sk_drop_token(operation, key);
		key->pin_required = 1;
		*wrong = KL_BACKEND_SECURITY_KEY_PIN_WRONG;
		return SK_GO;
	case PK_FAILURE_PIN_TOKEN:
		if (key->token_retried)
			return KL_BACKEND_SECURITY_KEY_END_FAILED;
		key->token_retried = 1;
		sk_drop_token(operation, key);
		*wrong = 0;
		return SK_GO;
	case PK_FAILURE_PIN_REPLUG:
		sk_drop_token(operation, key);
		key->replug = 1;
		return SK_RESTART;
	case PK_FAILURE_PIN_LOCKED:
		return KL_BACKEND_SECURITY_KEY_END_LOCKED;
	case PK_FAILURE_PIN_NOT_SET:
		return KL_BACKEND_SECURITY_KEY_END_NO_PIN;
	case PK_FAILURE_PIN_REQUIRED:
		/* Without a PIN, the key's own verification once. */
		builtin = 0;
		if (key->ctap2 && (key->info.options & PK_OPTION_UV) != 0U)
			builtin = 1;
		if (!pin_set && builtin && !key->uv_forced) {
			key->uv_forced = 1;
			return SK_GO;
		}
		if (!pin_set)
			return KL_BACKEND_SECURITY_KEY_END_NO_PIN;

		/* A key that asks again for the PIN it was given ends the operation the second time. */
		if (key->token_held) {
			key->required_count++;
			if (key->required_count >= 2U)
				return KL_BACKEND_SECURITY_KEY_END_FAILED;
		}
		sk_drop_token(operation, key);
		key->pin_required = 1;
		return SK_GO;
	case PK_FAILURE_PIN_POLICY:
		return KL_BACKEND_SECURITY_KEY_END_PIN_CHANGE;
	case PK_FAILURE_UV_FAILED:
		key->uv_failures++;
		if (key->uv_failures >= SK_FAILURES_MAX)
			return KL_BACKEND_SECURITY_KEY_END_FAILED;
		return SK_GO;
	case PK_FAILURE_UV_BLOCKED:
		if (!pin_set)
			return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;

		/*
		 * With the PIN's token already held, the PIN is not the way out:
		 * the answer is counted as any refusal, so a key that keeps giving
		 * it is left alone instead of being asked without end.
		 */
		if (key->token_held) {
			sk_count_failure(key);
			return SK_RESTART;
		}

		/* What the key itself said. */
		key->uv_blocked = 1;
		return SK_GO;
	case PK_FAILURE_STATUS:
		outcome = sk_status_failure(key);
		return outcome;
	default:
		break;
	}

	/* No status from the key: unplugged, stopped, a U2F answer, or no answer (quiet before the deadline counts). */
	if (key->lost) {
		sk_key_leave(key);
		return SK_RESTART;
	}
	if (key->error == ECANCELED)
		return SK_RESTART;
	if (key->error == EBADMSG) {
		key->bad = 1;
		return SK_RESTART;
	}

	/* For a sign-in only: a registration has no credential to be missing, and counts it. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_GET && key->error == EPROTO &&
	    key->u2f_status == PK_U2F_SW_WRONG_DATA) {
		key->no_credential = 1;
		return SK_RESTART;
	}
	sk_count_failure(key);

	/* Succeeded: choose again. */
	return SK_RESTART;
}

/* What a CTAP2 status that is not about the PIN means for the one key. */
static int
sk_status_failure(
	struct sk_key *key)
{
	/* The status. */
	switch (key->status) {
	case PK_CTAP2_NO_CREDENTIALS:
		/* For a registration it is no answer a key can give: counted with the rest. */
		if (key->operation->operation != KL_BACKEND_SECURITY_KEY_GET)
			break;

		/* Counts it with the rest. */
		key->no_credential = 1;
		key->has_credential = 0;
		key->maybe = 0;
		return SK_RESTART;
	case PK_CTAP2_CREDENTIAL_EXCLUDED:
		return KL_BACKEND_SECURITY_KEY_END_EXCLUDED;
	case SK_CTAP2_UNSUPPORTED_ALGORITHM:
		return KL_BACKEND_SECURITY_KEY_END_UNUSABLE;
	case SK_CTAP2_KEY_STORE_FULL:
		return KL_BACKEND_SECURITY_KEY_END_FULL;
	case PK_CTAP2_OPERATION_DENIED:
		return KL_BACKEND_SECURITY_KEY_END_REFUSED;
	case PK_CTAP2_USER_ACTION_TIMEOUT:
	case PK_CTAP2_KEEPALIVE_CANCEL:
	case SK_CTAP2_UP_REQUIRED:
		return SK_RESTART;
	default:
		break;
	}
	sk_count_failure(key);

	/* Succeeded: choose again. */
	return SK_RESTART;
}

/* Whether the request needs the key's PIN. */
static int
sk_pin_needed(
	const struct kl_backend_security_key *operation,
	const struct sk_key *key)
{
	/* Only a CTAP2 key with a PIN set has one to ask for. */
	if (!key->ctap2 || (key->info.options & PK_OPTION_CLIENT_PIN_SET) == 0U)
		return 0;

	/* The key asked for it, the credential may be hidden without it, or the page wants the user verified. */
	if (key->uv_blocked || key->pin_required || key->maybe)
		return 1;
	if (operation->user_verification != KL_BACKEND_SECURITY_KEY_DISCOURAGED)
		return 1;

	/* Succeeded: no PIN. */
	return 0;
}

/* Forgets the key's token. */
static void
sk_drop_token(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	struct sk_secret *secret;

	/* The key is idle: its token may be wiped. */
	secret = operation->secret;
	pk_crypto_wipe(secret->token[key->index], sizeof(secret->token[key->index]));
	secret->token_size[key->index] = 0U;
	key->token_held = 0;
}

/* Shapes the answer of a key that did the operation: END_OK, SK_RESTART for an answer refused, or an outcome. */
static int
sk_answer(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	int resident;
	int require_uv;
	int outcome;
	int error;

	/* A sign-in, with the choice of account. */
	if (operation->operation == KL_BACKEND_SECURITY_KEY_GET) {
		outcome = sk_answer_get(operation, key);
		return outcome;
	}

	/* A registration: kept by the key or not, as far as known. */
	resident = 0;
	if (!key->ctap2)
		resident = -1;
	else if (key->sent_resident)
		resident = 1;
	require_uv = 0;
	if (operation->user_verification == KL_BACKEND_SECURITY_KEY_REQUIRED)
		require_uv = 1;
	error = sk_result_from_create(&operation->result, key->made, operation->rp_hash, operation->keep_attestation, resident,
	    require_uv);
	if (error != 0) {
		/* The same request would be answered the same: the key is put aside. */
		key->bad = 1;
		return SK_RESTART;
	}

	/* Succeeded: the answer. */
	return KL_BACKEND_SECURITY_KEY_END_OK;
}

/* Shapes a sign-in's answer, after the user chose among several accounts. */
static int
sk_answer_get(
	struct kl_backend_security_key *operation,
	struct sk_key *key)
{
	struct pk_assertion_reply *replies;
	const uint8_t *application;
	size_t count;
	size_t i;
	unsigned index;
	int appid_used;
	int require_uv;
	int outcome;
	int error;

	/* The application the key signed for. */
	appid_used = key->probe_appid;
	application = operation->rp_hash;
	if (appid_used)
		application = operation->appid_hash;

	/* The answers are taken from the key, so a key unplugged now loses nothing. */
	replies = key->replies;
	count = key->reply_count;
	key->replies = NULL;
	key->reply_count = 0U;

	/* Every account's answer must be good before the user chooses one. */
	require_uv = 0;
	if (operation->user_verification == KL_BACKEND_SECURITY_KEY_REQUIRED)
		require_uv = 1;
	error = 0;
	for (i = 0U;
	     i < count && error == 0;
	     i++)
		error = sk_result_from_get(&operation->result, &replies[i], operation->credentials, operation->credential_count,
		    application, require_uv);
	outcome = KL_BACKEND_SECURITY_KEY_END_OK;
	index = 0U;
	if (error != 0) {
		key->bad = 1;
		outcome = SK_RESTART;
	} else if (count >= 2U) {
		outcome = sk_account(operation, replies, count, &index);
	}

	/* The one chosen. */
	if (outcome == KL_BACKEND_SECURITY_KEY_END_OK) {
		(void)sk_result_from_get(&operation->result, &replies[index], operation->credentials, operation->credential_count,
		    application, require_uv);
		operation->result.view.appid_used = appid_used;
	}

	/* The answers go. */
	pk_crypto_wipe(replies, count * sizeof(*replies));
	free(replies);

	/* Succeeded: what it came to. */
	return outcome;
}

/* Shows the accounts and waits for the choice: END_OK with *index, or an outcome. */
static int
sk_account(
	struct kl_backend_security_key *operation,
	const struct pk_assertion_reply *replies,
	size_t count,
	unsigned *index)
{
	struct kl_backend_security_key_account *accounts;
	unsigned seen;
	size_t i;
	int given;
	int outcome;

	/* The names, as the key gave them. */
	accounts = calloc(count, sizeof(*accounts));
	if (accounts == NULL)
		return KL_BACKEND_SECURITY_KEY_END_FAILED;
	for (i = 0U;
	     i < count;
	     i++) {
		memcpy(accounts[i].name, replies[i].user_name, sizeof(accounts[i].name) - 1U);
		memcpy(accounts[i].display_name, replies[i].user_display_name, sizeof(accounts[i].display_name) - 1U);
	}

	/* Asked for. */
	(void)pthread_mutex_lock(&operation->lock);

	operation->accounts = accounts;
	operation->account_count = (unsigned)count;
	operation->accounts_ready = 1;
	operation->account_wanted = 1;
	operation->account_given = 0;

	(void)pthread_mutex_unlock(&operation->lock);
	sk_state_push(operation, KL_BACKEND_SECURITY_KEY_STATE_ACCOUNT, 0U, 0U, 0, (unsigned)count);

	/* The choice. */
	seen = 0U;
	for (;;) {
		(void)pthread_mutex_lock(&operation->lock);

		given = operation->account_given;
		*index = operation->account_index;

		(void)pthread_mutex_unlock(&operation->lock);
		if (given)
			break;
		outcome = sk_tick(operation);
		if (outcome != SK_GO)
			return outcome;
		sk_rest(operation, &seen);
	}

	/* Succeeded: chosen. */
	return KL_BACKEND_SECURITY_KEY_END_OK;
}

/* Ends the operation: every key's thread ends, the secrets go, DONE is told, and the worker's reference goes. */
static void
sk_finish(
	struct kl_backend_security_key *operation,
	int outcome)
{
	struct kl_backend_security_key_event event;
	void (*ended)(const char *name);
	int lent;

	/* The keys, their threads and nodes. */
	sk_keys_end(operation);

	/* No answer is asked for any more; then the secrets are wiped. */
	(void)pthread_mutex_lock(&operation->lock);

	operation->pin_wanted = 0;
	operation->account_wanted = 0;
	operation->pin_user = 0U;
	pk_crypto_wipe(operation->secret, operation->secret_size);

	(void)pthread_mutex_unlock(&operation->lock);

	/* The last event, unless the event loop cancelled. */
	if (outcome != SK_SILENT) {
		if (outcome == KL_BACKEND_SECURITY_KEY_END_OK) {
			(void)pthread_mutex_lock(&operation->lock);

			operation->result_ready = 1;

			(void)pthread_mutex_unlock(&operation->lock);
		}
		memset(&event, 0, sizeof(event));
		event.kind = KL_BACKEND_SECURITY_KEY_EVENT_DONE;
		event.end = (unsigned)outcome;
		sk_event_push(operation, &event);
	}
	sk_live_ended();

	/* What is needed after the reference goes is copied first. */
	lent = operation->threads.start_detached != NULL;
	ended = operation->threads.ended;
	sk_release(operation);
	if (lent && ended != NULL)
		ended("security-key");
}

/* Rests a moment before a key is chosen again. */
static void
sk_pause(
	void)
{
	struct timespec pause;

	/* A short sleep; a cancel is seen at the next turn. */
	pause.tv_sec = 0;
	pause.tv_nsec = SK_AGAIN_NS;
	(void)nanosleep(&pause, NULL);
}
