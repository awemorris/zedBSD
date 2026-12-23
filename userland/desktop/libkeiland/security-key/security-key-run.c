/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread that carries an operation out (the worker).
 *
 * It looks at the keys again and again; with no key it tells the caller to
 * plug one in; with keys it finds those that can do the request, lets the
 * user pick one by a touch when there are several, asks for the PIN when
 * the key wants it, and has the key do the operation.  The commands that
 * wait for a touch run on jobs (a thread each), so the worker stays free to
 * see a cancel, the time, and a key unplugged.
 */

#include "security-key-private.h"

#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What a round of the worker's loop came to. */
#define SK_ROUND_DONE	0	/* the operation has its answer (or, for a key chosen, goes on to the key) */
#define SK_ROUND_AGAIN	1	/* look at the keys again */
#define SK_ROUND_FATAL	2	/* the operation ends with the error given */

/* The stack of a job's thread, and the rest between two rounds that went wrong. */
#define SK_JOB_STACK	(512U * 1024U)
#define SK_AGAIN_MS	50U

static int sk_race(struct kl_security_key *operation, struct sk_key **candidates, size_t count, unsigned *fatal, struct sk_key **chosen);
static int sk_attempt(struct kl_security_key *operation, struct sk_key *key, unsigned *fatal);
static int sk_pin_step(struct kl_security_key *operation, struct sk_key *key, unsigned *fatal);
static int sk_pin_needed(const struct kl_security_key *operation, const struct sk_key *key);
static int sk_jobs_run(struct kl_security_key *operation, struct sk_job **jobs, size_t count);
static void sk_jobs_state(struct sk_job **jobs, size_t count, int *winner, int *all_done);
static struct sk_job *sk_job_new(struct kl_security_key *operation, struct sk_key *key, unsigned kind);
static void sk_job_abort(struct sk_job *job);
static void sk_job_main(void *argument);
static void sk_job_select(struct sk_job *job);
static void sk_job_get(struct sk_job *job);
static void sk_job_get_u2f(struct sk_job *job);
static void sk_job_create(struct sk_job *job);
static void sk_job_create_u2f(struct sk_job *job);
static void sk_keepalive(void *context, uint8_t status);
static int sk_job_cancelled(void *context);
static unsigned sk_job_timeout(const struct kl_security_key *operation);
static void sk_key_renew(struct sk_key *key);
static int sk_failure(struct kl_security_key *operation, struct sk_key *key, const struct sk_job *job, int sole, unsigned *fatal);
static int sk_failure_ctap2(struct kl_security_key *operation, struct sk_key *key, uint8_t status, int sole, unsigned *fatal);
static void sk_result_build(struct kl_security_key *operation, const struct sk_job *job);
static void sk_idle(struct kl_security_key *operation, unsigned state);
static void sk_finish(struct kl_security_key *operation, unsigned error);

/*
 * Carries an operation out, on the worker thread.
 */
void
sk_run(
	void *argument)
{
	struct kl_security_key *operation;
	struct sk_key *candidates[SK_KEYS_MAX];
	struct sk_key *key;
	size_t candidate_count;
	unsigned fatal;
	unsigned reason;
	int round;

	/* The operation this thread works for. */
	operation = argument;

	/* One round after another until the operation has its answer or an error. */
	fatal = 0U;
	for (;;) {
		/* A cancel or the end of the time. */
		reason = sk_stop_reason(operation);
		if (reason != 0U) {
			fatal = reason;
			break;
		}

		/* The keys plugged in now. */
		sk_scan(operation);
		if (sk_keys_present(operation) == 0U) {
			sk_idle(operation, SK_IDLE_NEED_KEY);
			sk_wait(operation, SK_SCAN_MS);
			continue;
		}

		/* The keys that can do the request. */
		sk_prepare(operation, candidates, &candidate_count, &fatal);
		if (fatal != 0U)
			break;
		if (candidate_count == 0U) {
			/* A sign-in no key holds a credential for: the caller is told, and another key may come. */
			if (operation->operation == KL_SECURITY_KEY_GET)
				sk_idle(operation, SK_IDLE_NO_CREDENTIAL);
			sk_wait(operation, SK_SCAN_MS);
			continue;
		}
		operation->idle = SK_IDLE_NONE;

		/* One key, or the one the user touches among several. */
		key = candidates[0];
		if (candidate_count > 1U) {
			round = sk_race(operation, candidates, candidate_count, &fatal, &key);
			if (round == SK_ROUND_FATAL)
				break;
			if (round == SK_ROUND_DONE && key == NULL) {
				/* A key that did the whole operation on its own touch. */
				fatal = 0U;
				break;
			}
			if (round == SK_ROUND_AGAIN) {
				sk_wait(operation, SK_AGAIN_MS);
				continue;
			}
		}

		/* The key: its PIN, and the operation itself. */
		round = sk_attempt(operation, key, &fatal);
		if (round == SK_ROUND_FATAL)
			break;
		if (round == SK_ROUND_DONE) {
			fatal = 0U;
			break;
		}

		/* Another look at the keys, after a short rest so a key that keeps failing does not spin the thread. */
		sk_wait(operation, SK_AGAIN_MS);
	}

	/* The end, told to the caller; the worker's reference goes with it. */
	sk_finish(operation, fatal);
	sk_release(operation);
}

/*
 * Has the user touch one of several keys: the one touched is the key to go on with (*chosen),
 * or, for a key that did the whole operation by that touch, the operation is done (*chosen is NULL).
 */
static int
sk_race(
	struct kl_security_key *operation,
	struct sk_key **candidates,
	size_t count,
	unsigned *fatal,
	struct sk_key **chosen)
{
	struct sk_job *jobs[SK_KEYS_MAX];
	size_t index;
	unsigned kind;
	int winner;
	int round;

	/* A job for each key: the touch alone for a key of CTAP 2.1, the whole operation for another. */
	*chosen = NULL;
	for (index = 0U;
	     index < count;
	     index++) {
		kind = SK_JOB_FINAL;
		if (candidates[index]->ctap2 && (candidates[index]->info.versions & PK_INFO_FIDO_2_1) != 0U)
			kind = SK_JOB_SELECT;
		jobs[index] = sk_job_new(operation, candidates[index], kind);
		if (jobs[index] == NULL)
			break;
	}
	if (index != count) {
		while (index > 0U) {
			index--;
			pk_crypto_wipe(jobs[index], sizeof(*jobs[index]));
			free(jobs[index]);
		}
		*fatal = KL_SECURITY_KEY_ERROR_OTHER;
		return SK_ROUND_FATAL;
	}

	/* The first touch, or the end. */
	winner = sk_jobs_run(operation, jobs, count);

	/* A key touched: a selection chooses the key, an operation is the answer. */
	round = SK_ROUND_AGAIN;
	if (winner >= 0) {
		if (jobs[winner]->kind == SK_JOB_SELECT) {
			*chosen = jobs[winner]->key;
			round = SK_ROUND_DONE;
		} else {
			sk_result_build(operation, jobs[winner]);
			round = SK_ROUND_DONE;
		}
	}

	/* No touch: what each key said, for the keys it was no good with. */
	if (winner < 0) {
		for (index = 0U;
		     index < count;
		     index++)
			(void)sk_failure(operation, jobs[index]->key, jobs[index], 0, fatal);
	}

	/* The jobs go; the secrets in them are wiped. */
	for (index = 0U;
	     index < count;
	     index++) {
		pk_crypto_wipe(jobs[index], sizeof(*jobs[index]));
		free(jobs[index]);
	}

	/* Succeeded: what the round came to. */
	return round;
}

/*
 * Goes on with one key: asks for its PIN when it needs one, and has it do the operation.
 */
static int
sk_attempt(
	struct kl_security_key *operation,
	struct sk_key *key,
	unsigned *fatal)
{
	struct sk_job *job;
	int round;
	int winner;

	/* The PIN, and the token that carries it. */
	round = sk_pin_step(operation, key, fatal);
	if (round != SK_ROUND_DONE)
		return round;

	/* The job, with the token. */
	job = sk_job_new(operation, key, SK_JOB_FINAL);
	if (job == NULL) {
		*fatal = KL_SECURITY_KEY_ERROR_OTHER;
		return SK_ROUND_FATAL;
	}

	/* The operation, until the key is touched or something ends it. */
	winner = sk_jobs_run(operation, &job, 1U);

	/* The answer. */
	round = SK_ROUND_DONE;
	if (winner >= 0)
		sk_result_build(operation, job);
	else
		round = sk_failure(operation, key, job, 1, fatal);

	/* The job goes; the secrets in it are wiped. */
	pk_crypto_wipe(job, sizeof(*job));
	free(job);

	/* Succeeded: what the attempt came to. */
	return round;
}

/*
 * Asks the user for the key's PIN when the request needs it, and gets the PIN token from the key.
 */
static int
sk_pin_step(
	struct kl_security_key *operation,
	struct sk_key *key,
	unsigned *fatal)
{
	char pin[SK_PIN_MAX];
	unsigned retries;
	unsigned protocol;
	unsigned permissions;
	unsigned reason;
	const char *rp_id;
	int needed;
	int given;
	int declined;
	int wrong;
	int error;

	/* No PIN yet. */
	memset(pin, 0, sizeof(pin));

	/* Whether this request needs the PIN of this key. */
	needed = sk_pin_needed(operation, key);
	if (needed < 0) {
		*fatal = KL_SECURITY_KEY_ERROR_NO_VERIFICATION;
		return SK_ROUND_FATAL;
	}
	if (needed == 0)
		return SK_ROUND_DONE;

	/* A token that was made for this key still holds. */
	if (operation->token_valid && operation->token_key == key)
		return SK_ROUND_DONE;

	/* What the token is for: the operation, and the relying party it names. */
	protocol = pk_ctap2_choose_protocol(&key->info);
	permissions = PK_PERMISSION_GET_ASSERTION;
	if (operation->operation == KL_SECURITY_KEY_CREATE)
		permissions = PK_PERMISSION_MAKE_CREDENTIAL;
	rp_id = operation->rp_id;
	if (key->use_appid)
		rp_id = operation->appid;

	/* The PIN is asked again as long as the key says it was wrong. */
	wrong = key->pin_wrong;
	key->pin_wrong = 0;
	for (;;) {
		/* How many wrong PINs are left; a key that says none is blocked. */
		retries = 0U;
		key->device.keepalive = NULL;
		key->device.keepalive_context = NULL;
		key->device.timeout_ms = SK_PROBE_MS;
		error = pk_ctap2_pin_retries(&key->device, protocol, &retries);
		if (error != 0 && error != EPROTO)
			return SK_ROUND_AGAIN;
		if (error == 0 && retries == 0U) {
			*fatal = KL_SECURITY_KEY_ERROR_PIN_BLOCKED;
			return SK_ROUND_FATAL;
		}

		/* The caller is asked, and the next touch is told again after it. */
		kl_mutex_lock(&operation->lock);

		operation->pin_asked = 1;
		operation->pin_given = 0;
		operation->pin_declined = 0;
		operation->touch_told = 0;

		kl_mutex_unlock(&operation->lock);
		sk_event_push(operation, KL_SECURITY_KEY_EVENT_PIN, 0U, retries, wrong, 0U);

		/* The answer; the keys are looked at while it is waited for. */
		for (;;) {
			kl_mutex_lock(&operation->lock);

			given = operation->pin_given;
			declined = operation->pin_declined;
			if (!given && !declined && !operation->cancelled)
				(void)kl_cond_wait_for(&operation->wake, &operation->lock, SK_SCAN_MS);
			given = operation->pin_given;
			declined = operation->pin_declined;
			if (given) {
				memcpy(pin, operation->pin, sizeof(pin));
				pk_crypto_wipe(operation->pin, sizeof(operation->pin));
				operation->pin_given = 0;
			}
			if (given || declined)
				operation->pin_asked = 0;

			kl_mutex_unlock(&operation->lock);
			if (given || declined)
				break;

			/* The end of the time, or a cancel. */
			reason = sk_stop_reason(operation);
			if (reason != 0U) {
				kl_mutex_lock(&operation->lock);
				operation->pin_asked = 0;
				kl_mutex_unlock(&operation->lock);
				*fatal = reason;
				return SK_ROUND_FATAL;
			}

			/* The key unplugged while the PIN is asked for. */
			sk_scan(operation);
			if (key->gone) {
				kl_mutex_lock(&operation->lock);
				operation->pin_asked = 0;
				kl_mutex_unlock(&operation->lock);
				return SK_ROUND_AGAIN;
			}
		}

		/* The user declined to give a PIN. */
		if (declined) {
			*fatal = KL_SECURITY_KEY_ERROR_CANCELLED;
			return SK_ROUND_FATAL;
		}

		/* The key's token for the PIN; the PIN is wiped at once. */
		operation->token_size = 0U;
		key->device.timeout_ms = SK_PROBE_MS;
		error = pk_ctap2_pin_token(&key->device, &key->info, protocol, pin, permissions, rp_id, operation->token,
					   &operation->token_size);
		pk_crypto_wipe(pin, sizeof(pin));
		if (error == 0)
			break;

		/* A key that did not answer. */
		if (error != EPROTO)
			return SK_ROUND_AGAIN;

		/* A wrong PIN is asked for again. */
		if (key->device.last_status == PK_CTAP2_PIN_INVALID) {
			wrong = 1;
			continue;
		}

		/* A PIN the key will not take any more. */
		if (key->device.last_status == PK_CTAP2_PIN_BLOCKED || key->device.last_status == PK_CTAP2_PIN_AUTH_BLOCKED) {
			*fatal = KL_SECURITY_KEY_ERROR_PIN_BLOCKED;
			return SK_ROUND_FATAL;
		}

		/* The key has no PIN set. */
		if (key->device.last_status == PK_CTAP2_PIN_NOT_SET) {
			*fatal = KL_SECURITY_KEY_ERROR_NO_VERIFICATION;
			return SK_ROUND_FATAL;
		}

		/* Anything else the key says. */
		*fatal = KL_SECURITY_KEY_ERROR_OTHER;
		return SK_ROUND_FATAL;
	}

	/* The token is kept for this key until the key refuses it. */
	operation->token_valid = 1;
	operation->token_key = key;
	operation->token_protocol = protocol;

	/* Succeeded: the key's token. */
	return SK_ROUND_DONE;
}

/* Tells whether the request needs the key's PIN: 1, 0, or -1 when it needs one the key has not. */
static int
sk_pin_needed(
	const struct kl_security_key *operation,
	const struct sk_key *key)
{
	int pin_set;

	/* A key of U2F has no PIN. */
	if (!key->ctap2)
		return 0;
	pin_set = 0;
	if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U)
		pin_set = 1;

	/* A key that asked for user verification (a credential it protects, a resident key): its PIN, or none to give. */
	if (key->force_pin) {
		if (pin_set)
			return 1;
		return -1;
	}

	/* The page requires user verification: the PIN where there is one (a key's own check does without). */
	if (operation->user_verification == KL_SECURITY_KEY_REQUIRED) {
		if (pin_set)
			return 1;
		return 0;
	}

	/* The page prefers it: the PIN when the key has one. */
	if (operation->user_verification == KL_SECURITY_KEY_PREFERRED && pin_set)
		return 1;

	/* Succeeded: no PIN. */
	return 0;
}

/*
 * Starts the jobs, waits for the first that ends well (or for all to end, a cancel, or the time), stops
 * the others and joins every thread.  Returns the index of the job that ended well, or -1.
 */
static int
sk_jobs_run(
	struct kl_security_key *operation,
	struct sk_job **jobs,
	size_t count)
{
	struct kl_thread_options options;
	size_t index;
	unsigned reason;
	int winner;
	int all_done;
	int stop;
	int error;

	/* A wait for a touch is told once for these jobs. */
	sk_touch_reset(operation);

	/* Each job's thread. */
	memset(&options, 0, sizeof(options));
	options.name = "keiland-skjob";
	options.run = sk_job_main;
	options.priority = KL_THREAD_PRIORITY_NORMAL;
	options.stack_size = SK_JOB_STACK;
	for (index = 0U;
	     index < count;
	     index++) {
		jobs[index]->key->busy = 1;
		options.argument = jobs[index];
		error = kl_thread_start(&options, &jobs[index]->thread);
		if (error != 0) {
			/* The job did not start: it ended with the error. */
			jobs[index]->thread = NULL;
			jobs[index]->error = error;
			jobs[index]->finished = 1;
		}
	}

	/* The first job that ends well, a cancel, or the time; the keys are looked at while it waits. */
	winner = -1;
	for (;;) {
		kl_mutex_lock(&operation->lock);

		sk_jobs_state(jobs, count, &winner, &all_done);
		stop = operation->cancelled;
		if (winner < 0 && !all_done && !stop) {
			(void)kl_cond_wait_for(&operation->wake, &operation->lock, SK_SCAN_MS);
			sk_jobs_state(jobs, count, &winner, &all_done);
		}

		kl_mutex_unlock(&operation->lock);
		if (winner >= 0 || all_done)
			break;
		reason = sk_stop_reason(operation);
		if (reason != 0U)
			break;

		/* A key unplugged while its job waits: the job is stopped. */
		sk_scan(operation);
		for (index = 0U;
		     index < count;
		     index++) {
			if (jobs[index]->key->gone)
				sk_job_abort(jobs[index]);
		}
	}

	/* Every job that is still waiting is told to stop. */
	for (index = 0U;
	     index < count;
	     index++) {
		if (!portable_atomic_load(&jobs[index]->finished, PORTABLE_ACQUIRE))
			sk_job_abort(jobs[index]);
	}

	/*
	 * A job whose cancel came before its command was sent would wait for a
	 * touch the full time: the cancel is sent again until the job ended.
	 */
	for (index = 0U;
	     index < count;
	     index++) {
		while (!portable_atomic_load(&jobs[index]->finished, PORTABLE_ACQUIRE)) {
			if (jobs[index]->key->ctap2)
				(void)pk_hid_cancel(&jobs[index]->key->hid);
			kl_mutex_lock(&operation->lock);
			if (!jobs[index]->finished)
				(void)kl_cond_wait_for(&operation->wake, &operation->lock, SK_CANCEL_RETRY_MS);
			kl_mutex_unlock(&operation->lock);
		}
	}

	/* The threads are joined, so what the jobs wrote can be read, and the keys are free. */
	for (index = 0U;
	     index < count;
	     index++) {
		if (jobs[index]->thread != NULL)
			(void)kl_thread_join(jobs[index]->thread);
		jobs[index]->thread = NULL;
		jobs[index]->key->busy = 0;
	}

	/*
	 * A command that ran out of time is still under way on its key: it is
	 * cancelled and the channel taken again, so that its late answer is
	 * never read as the next command's.
	 */
	for (index = 0U;
	     index < count;
	     index++) {
		if (jobs[index]->error == ETIMEDOUT && jobs[index]->key->ctap2 && !jobs[index]->key->gone)
			sk_key_renew(jobs[index]->key);
	}

	/* The winner is the first job that ended well, now that all ended. */
	winner = -1;
	for (index = 0U;
	     index < count;
	     index++) {
		if (jobs[index]->error == 0 && !jobs[index]->abort) {
			winner = (int)index;
			break;
		}
	}

	/* Succeeded: the job that did it, or none. */
	return winner;
}

/* Reads which job ended well and whether all ended, with the lock held. */
static void
sk_jobs_state(
	struct sk_job **jobs,
	size_t count,
	int *winner,
	int *all_done)
{
	size_t index;

	/* Each job's end. */
	*winner = -1;
	*all_done = 1;
	for (index = 0U;
	     index < count;
	     index++) {
		if (!jobs[index]->finished) {
			*all_done = 0;
			continue;
		}
		if (jobs[index]->error == 0 && *winner < 0)
			*winner = (int)index;
	}
}

/* Makes the record of a job for a key, with the PIN token and the options the key's operation takes. */
static struct sk_job *
sk_job_new(
	struct kl_security_key *operation,
	struct sk_key *key,
	unsigned kind)
{
	struct sk_job *job;

	/* The record. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL)
		return NULL;
	job->operation = operation;
	job->key = key;
	job->kind = kind;

	/* The token of this key's PIN, when the operation has one. */
	if (kind == SK_JOB_FINAL && operation->token_valid && operation->token_key == key) {
		memcpy(job->token, operation->token, sizeof(job->token));
		job->token_size = operation->token_size;
		job->protocol = operation->token_protocol;
	}

	/* A key's own user verification, when the page wants one and there is no PIN to give. */
	if (key->ctap2 && job->token_size == 0U && operation->user_verification != KL_SECURITY_KEY_DISCOURAGED) {
		if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) == 0U && (key->info.options & PK_OPTION_UV) != 0U)
			job->builtin_uv = 1;
	}

	/* A resident key: when the page requires one, and when it prefers one and the key keeps them. */
	if (operation->operation == KL_SECURITY_KEY_CREATE && key->ctap2) {
		if (operation->resident_key == KL_SECURITY_KEY_REQUIRED || operation->resident_key_option == KL_SECURITY_KEY_OPTION_TRUE)
			job->send_resident = 1;
		else if (operation->resident_key == KL_SECURITY_KEY_PREFERRED && (key->info.options & PK_OPTION_RK) != 0U)
			job->send_resident = 1;
	}

	/* The key tells the jobs' keepalives to this job. */
	key->device.keepalive = sk_keepalive;
	key->device.keepalive_context = job;
	key->device.timeout_ms = sk_job_timeout(operation);

	/* Succeeded: the job. */
	return job;
}

/* Tells a job to stop: the key is asked to cancel its command, and a wait of U2F's looks at the flag. */
static void
sk_job_abort(
	struct sk_job *job)
{
	/* The flag, once. */
	if (portable_atomic_exchange(&job->abort, 1, PORTABLE_ACQ_REL))
		return;

	/* A key of CTAP2 answers CANCEL by ending its command at once. */
	if (job->key->ctap2)
		(void)pk_hid_cancel(&job->key->hid);
}

/* The thread of a job: its command, then the end told to the worker. */
static void
sk_job_main(
	void *argument)
{
	struct sk_job *job;
	struct kl_security_key *operation;

	/* The command for the job's kind and the key's. */
	job = argument;
	operation = job->operation;
	if (portable_atomic_load(&job->abort, PORTABLE_ACQUIRE))
		job->error = ECANCELED;
	else if (job->kind == SK_JOB_SELECT)
		sk_job_select(job);
	else if (operation->operation == KL_SECURITY_KEY_GET && job->key->ctap2)
		sk_job_get(job);
	else if (operation->operation == KL_SECURITY_KEY_GET)
		sk_job_get_u2f(job);
	else if (job->key->ctap2)
		sk_job_create(job);
	else
		sk_job_create_u2f(job);

	/* The end, under the lock the worker waits under. */
	kl_mutex_lock(&operation->lock);

	portable_atomic_store(&job->finished, 1, PORTABLE_RELEASE);
	kl_cond_broadcast(&operation->wake);

	kl_mutex_unlock(&operation->lock);
}

/* The key's touch alone. */
static void
sk_job_select(
	struct sk_job *job)
{
	/* authenticatorSelection: the key answers when the user touches it. */
	job->error = pk_ctap2_selection(&job->key->device);
	job->status = job->key->device.last_status;
}

/* An assertion from a key of CTAP2. */
static void
sk_job_get(
	struct sk_job *job)
{
	struct pk_assertion_request request;
	struct kl_security_key *operation;
	struct sk_key *key;

	/* The request: the relying party (or the appid the credential was made for), the hash, the credentials the key holds. */
	operation = job->operation;
	key = job->key;
	memset(&request, 0, sizeof(request));
	request.rp_id = operation->rp_id;
	if (key->use_appid)
		request.rp_id = operation->appid;
	request.presence = 1;
	memcpy(request.client_data_hash, operation->client_data_hash, sizeof(request.client_data_hash));
	if (operation->credential_count != 0U) {
		request.allow_ids = &operation->credential_ids[key->match_first];
		request.allow_sizes = &operation->credential_sizes[key->match_first];
		request.allow_count = key->match_count;
	}

	/* The user verification: the PIN token, or the key's own. */
	if (job->token_size != 0U) {
		request.pin_token = job->token;
		request.pin_token_size = job->token_size;
		request.pin_protocol = job->protocol;
	} else if (job->builtin_uv) {
		request.uv = PK_REQ_TRUE;
	}

	/* The key answers when the user touches it. */
	job->error = pk_ctap2_get_assertion(&key->device, &request, &job->reply);
	job->status = key->device.last_status;
}

/* An assertion from a key of U2F. */
static void
sk_job_get_u2f(
	struct sk_job *job)
{
	struct pk_u2f_wait wait;
	struct kl_security_key *operation;
	struct sk_key *key;
	const uint8_t *application;

	/* The application parameter: the relying party's hash, or the appid's. */
	operation = job->operation;
	key = job->key;
	application = operation->rp_hash;
	if (key->use_appid)
		application = operation->appid_hash;

	/* The wait for the touch: told while it lasts, ended by an abort. */
	memset(&wait, 0, sizeof(wait));
	wait.timeout_ms = sk_job_timeout(operation);
	wait.keepalive = sk_keepalive;
	wait.keepalive_context = job;
	wait.cancelled = sk_job_cancelled;
	wait.cancelled_context = job;

	/* The key handle the probe found, signed for with a touch. */
	job->error = pk_u2f_authenticate(&key->hid, PK_U2F_ENFORCE, operation->client_data_hash, application,
					 operation->credential_ids[key->match_first], operation->credential_sizes[key->match_first],
					 &wait, &job->authentication);
	job->u2f_status = job->authentication.status;
}

/* A new credential on a key of CTAP2. */
static void
sk_job_create(
	struct sk_job *job)
{
	struct pk_make_request request;
	struct kl_security_key *operation;
	struct sk_key *key;
	size_t exclude_count;

	/* The request: the relying party, the user, the hash and the algorithms. */
	operation = job->operation;
	key = job->key;
	memset(&request, 0, sizeof(request));
	request.rp_id = operation->rp_id;
	request.user_id = operation->user_id;
	request.user_id_size = operation->user_id_length;
	request.user_name = operation->user_name;
	request.user_display_name = operation->user_display_name;
	memcpy(request.client_data_hash, operation->client_data_hash, sizeof(request.client_data_hash));
	request.algs = operation->algorithms;
	request.alg_count = operation->algorithm_count;

	/* The credentials to exclude, as many as the key takes (the others were asked for without a touch). */
	exclude_count = operation->credential_count;
	if (key->info.max_credential_count != 0U && exclude_count > key->info.max_credential_count)
		exclude_count = key->info.max_credential_count;
	if (exclude_count != 0U) {
		request.exclude_ids = operation->credential_ids;
		request.exclude_sizes = operation->credential_sizes;
		request.exclude_count = exclude_count;
	}

	/* A resident key, and the user verification: the PIN token, or the key's own. */
	if (job->send_resident)
		request.rk = PK_REQ_TRUE;
	if (job->token_size != 0U) {
		request.pin_token = job->token;
		request.pin_token_size = job->token_size;
		request.pin_protocol = job->protocol;
	} else if (job->builtin_uv) {
		request.uv = PK_REQ_TRUE;
	}

	/* The key answers when the user touches it. */
	job->error = pk_ctap2_make_credential(&key->device, &request, &job->made);
	job->status = key->device.last_status;
}

/* A new credential on a key of U2F. */
static void
sk_job_create_u2f(
	struct sk_job *job)
{
	struct pk_u2f_wait wait;
	struct kl_security_key *operation;
	struct sk_key *key;

	/* The wait for the touch: told while it lasts, ended by an abort. */
	operation = job->operation;
	key = job->key;
	memset(&wait, 0, sizeof(wait));
	wait.timeout_ms = sk_job_timeout(operation);
	wait.keepalive = sk_keepalive;
	wait.keepalive_context = job;
	wait.cancelled = sk_job_cancelled;
	wait.cancelled_context = job;

	/* The registration, with a touch. */
	job->error = pk_u2f_register(&key->hid, operation->client_data_hash, operation->rp_hash, &wait, &job->registration);
	job->u2f_status = job->registration.status;
}

/* A key waits for a touch: the caller is told once. */
static void
sk_keepalive(
	void *context,
	uint8_t status)
{
	struct sk_job *job;

	/* Only the wait for the user's touch is of interest. */
	job = context;
	if (status != PK_HID_KEEPALIVE_UP_NEEDED)
		return;
	sk_touch_tell(job->operation);
}

/* Tells a wait of U2F's whether the job was told to stop. */
static int
sk_job_cancelled(
	void *context)
{
	struct sk_job *job;

	/* The flag the worker sets. */
	job = context;

	/* Succeeded: the flag. */
	return portable_atomic_load(&job->abort, PORTABLE_ACQUIRE);
}

/* The time one command of a job may take: what the operation has left, but not more than a touch's wait. */
static unsigned
sk_job_timeout(
	const struct kl_security_key *operation)
{
	uint64_t now;
	uint64_t left;

	/* The time left. */
	now = sk_now_ms();
	left = 0U;
	if (operation->deadline_ms > now)
		left = operation->deadline_ms - now;
	if (left < 1000U)
		left = 1000U;
	if (left > SK_TOUCH_MS)
		left = SK_TOUCH_MS;

	/* Succeeded: the time. */
	return (unsigned)left;
}

/* Cancels a command a key is still at, drops its late answer, and takes a new channel. */
static void
sk_key_renew(
	struct sk_key *key)
{
	struct pk_hid_io io;
	uint8_t report[PK_HID_REPORT];
	uint32_t channel;
	uint64_t now;
	uint64_t end;
	int error;

	/* CANCEL, then the channel's reports until its answer (or a while). */
	(void)pk_hid_cancel(&key->hid);
	io = key->hid.io;
	now = sk_now_ms();
	end = now + SK_CANCEL_MS;
	for (;;) {
		now = sk_now_ms();
		if (now >= end)
			break;
		error = io.read(io.context, report, sizeof(report), (unsigned)(end - now));
		if (error != 0)
			break;
		channel = ((uint32_t)report[0] << 24) | ((uint32_t)report[1] << 16) | ((uint32_t)report[2] << 8) | report[3];
		if (channel == key->hid.channel && (report[4] & 0x80U) != 0U && report[4] != PK_HID_KEEPALIVE)
			break;
	}

	/* A new channel; a key that does not give one fails its next command. */
	error = pk_hid_open(&key->hid, &io, SK_INIT_MS);
	if (error != 0) {
		key->failures++;
		if (key->failures >= SK_FAILURES_MAX)
			key->bad = 1;
	}
}

/*
 * Works out what a job that did not end well means: look again, or end the operation (*fatal) when
 * the job was the only one.  A key of a race that failed is only put aside.
 */
static int
sk_failure(
	struct kl_security_key *operation,
	struct sk_key *key,
	const struct sk_job *job,
	int sole,
	unsigned *fatal)
{
	/* A job that was told to stop, or that never ran, says nothing of the key. */
	if (job->abort || job->error == 0)
		return SK_ROUND_AGAIN;

	/* The key answered with an error of CTAP2. */
	if (job->error == EPROTO && key->ctap2)
		return sk_failure_ctap2(operation, key, job->status, sole, fatal);

	/* A key of U2F that does not know the key handle holds no credential; any other answer puts it aside. */
	if (job->error == EPROTO) {
		if (job->u2f_status == PK_U2F_SW_WRONG_DATA)
			key->no_credential = 1;
		else
			key->bad = 1;
		return SK_ROUND_AGAIN;
	}

	/* The time of the command, or a stop: the loop looks at the clock and the cancel. */
	if (job->error == ETIMEDOUT || job->error == ECANCELED)
		return SK_ROUND_AGAIN;

	/* The key did not answer (it may be unplugged): a few of these put it aside. */
	key->failures++;
	if (key->failures >= SK_FAILURES_MAX)
		key->bad = 1;

	/* Succeeded: look again. */
	return SK_ROUND_AGAIN;
}

/* Works out what a key of CTAP2's error status means. */
static int
sk_failure_ctap2(
	struct kl_security_key *operation,
	struct sk_key *key,
	uint8_t status,
	int sole,
	unsigned *fatal)
{
	/* What the status says. */
	switch (status) {
	case PK_CTAP2_NO_CREDENTIALS:
		/* The key holds none for this: the others are tried, and another key may come. */
		key->no_credential = 1;
		return SK_ROUND_AGAIN;

	case PK_CTAP2_CREDENTIAL_EXCLUDED:
		/* A registration the key already has. */
		key->excluded = 1;
		return SK_ROUND_AGAIN;

	case SK_CTAP2_UNSUPPORTED_ALGORITHM:
		/* No algorithm of the page's: the key is of no use for this request. */
		key->ineligible = KL_SECURITY_KEY_ERROR_ALGORITHM;
		return SK_ROUND_AGAIN;

	case PK_CTAP2_OPERATION_DENIED:
		/* The user refused at the key. */
		if (sole) {
			*fatal = KL_SECURITY_KEY_ERROR_DENIED;
			return SK_ROUND_FATAL;
		}
		key->bad = 1;
		return SK_ROUND_AGAIN;

	case PK_CTAP2_PIN_BLOCKED:
	case PK_CTAP2_PIN_AUTH_BLOCKED:
		/* The key takes no PIN until it is plugged in again or its PIN is reset. */
		if (sole) {
			*fatal = KL_SECURITY_KEY_ERROR_PIN_BLOCKED;
			return SK_ROUND_FATAL;
		}
		key->bad = 1;
		return SK_ROUND_AGAIN;

	case PK_CTAP2_PIN_INVALID:
	case PK_CTAP2_PIN_AUTH_INVALID:
		/* The token was not good: the PIN is asked for again. */
		key->force_pin = 1;
		key->pin_wrong = 1;
		operation->token_valid = 0;
		pk_crypto_wipe(operation->token, sizeof(operation->token));
		return SK_ROUND_AGAIN;

	case PK_CTAP2_PIN_REQUIRED:
		/* The key wants user verification (a credential it protects, a resident key): its PIN, if it has one. */
		key->force_pin = 1;
		operation->token_valid = 0;
		return SK_ROUND_AGAIN;

	case PK_CTAP2_PIN_NOT_SET:
		/* User verification is wanted and the key has no PIN. */
		key->ineligible = KL_SECURITY_KEY_ERROR_NO_VERIFICATION;
		return SK_ROUND_AGAIN;

	case PK_CTAP2_USER_ACTION_TIMEOUT:
	case PK_CTAP2_KEEPALIVE_CANCEL:
	case SK_CTAP2_UP_REQUIRED:
		/* The key's own wait for the touch ended (or it stopped): the request is made again. */
		return SK_ROUND_AGAIN;

	default:
		/* Another answer: the key is of no use for this request. */
		if (sole) {
			key->failures++;
			if (key->failures >= SK_FAILURES_MAX)
				key->bad = 1;
		} else {
			key->bad = 1;
		}
		return SK_ROUND_AGAIN;
	}
}

/* Writes the answer of a job that ended well into the operation's result. */
static void
sk_result_build(
	struct kl_security_key *operation,
	const struct sk_job *job)
{
	struct kl_security_key_result *result;
	const struct sk_key *key;
	size_t size;

	/* The result's fixed parts: a key on USB is a cross-platform one. */
	key = job->key;
	result = &operation->result;
	memset(result, 0, sizeof(*result));
	result->transports = KL_SECURITY_KEY_TRANSPORT_USB;
	result->attachment = KL_SECURITY_KEY_ATTACHMENT_CROSS;
	result->resident_key = KL_SECURITY_KEY_OPTION_UNSET;
	result->form = KL_SECURITY_KEY_FORM_CTAP2;
	if (!key->ctap2)
		result->form = KL_SECURITY_KEY_FORM_U2F;

	/* A sign-in from a key of CTAP2: its credential (when it says), data, signature, and the account. */
	if (operation->operation == KL_SECURITY_KEY_GET && key->ctap2) {
		result->appid_used = key->use_appid;
		if (job->reply.credential_id_size != 0U) {
			memcpy(operation->result_credential_id, job->reply.credential_id, job->reply.credential_id_size);
			result->credential_id = operation->result_credential_id;
			result->credential_id_length = job->reply.credential_id_size;
		}
		memcpy(operation->result_auth_data, job->reply.auth_data, job->reply.auth_data_size);
		result->authenticator_data = operation->result_auth_data;
		result->authenticator_data_length = job->reply.auth_data_size;
		memcpy(operation->result_signature, job->reply.signature, job->reply.signature_size);
		result->signature = operation->result_signature;
		result->signature_length = job->reply.signature_size;
		if (job->reply.user_handle_size != 0U) {
			memcpy(operation->result_user_handle, job->reply.user_handle, job->reply.user_handle_size);
			result->user_handle = operation->result_user_handle;
			result->user_handle_length = job->reply.user_handle_size;
		}
	}

	/* A sign-in from a key of U2F: the key handle, the presence and counter, and the signature. */
	if (operation->operation == KL_SECURITY_KEY_GET && !key->ctap2) {
		result->appid_used = key->use_appid;
		size = operation->credential_sizes[key->match_first];
		memcpy(operation->result_credential_id, operation->credential_ids[key->match_first], size);
		result->credential_id = operation->result_credential_id;
		result->credential_id_length = size;
		result->u2f_presence = job->authentication.presence;
		result->u2f_counter = job->authentication.counter;
		memcpy(operation->result_signature, job->authentication.signature, job->authentication.signature_size);
		result->u2f_signature = operation->result_signature;
		result->u2f_signature_length = job->authentication.signature_size;
	}

	/* A new credential from a key of CTAP2: its ID, the data, and the attestation as the key gave it. */
	if (operation->operation == KL_SECURITY_KEY_CREATE && key->ctap2) {
		memcpy(operation->result_credential_id, job->made.id, job->made.id_size);
		result->credential_id = operation->result_credential_id;
		result->credential_id_length = job->made.id_size;
		memcpy(operation->result_auth_data, job->made.auth_data, job->made.auth_data_size);
		result->authenticator_data = operation->result_auth_data;
		result->authenticator_data_length = job->made.auth_data_size;
		if (job->made.fmt[0] != '\0')
			memcpy(operation->result_format, job->made.fmt, sizeof(operation->result_format));
		else
			memcpy(operation->result_format, "none", sizeof("none"));
		result->attestation_format = operation->result_format;
		if (job->made.att_stmt_size != 0U) {
			memcpy(operation->result_statement, job->made.att_stmt, job->made.att_stmt_size);
			result->attestation_statement = operation->result_statement;
			result->attestation_statement_length = job->made.att_stmt_size;
		}
		if (job->send_resident)
			result->resident_key = KL_SECURITY_KEY_OPTION_TRUE;
		else if (operation->resident_key == KL_SECURITY_KEY_DISCOURAGED)
			result->resident_key = KL_SECURITY_KEY_OPTION_FALSE;
	}

	/* A new credential from a key of U2F: the public key, the key handle, the certificate, and the signature. */
	if (operation->operation == KL_SECURITY_KEY_CREATE && !key->ctap2) {
		memcpy(operation->result_public_key, job->registration.public_key, sizeof(operation->result_public_key));
		result->u2f_public_key = operation->result_public_key;
		memcpy(operation->result_credential_id, job->registration.key_handle, job->registration.key_handle_size);
		result->credential_id = operation->result_credential_id;
		result->credential_id_length = job->registration.key_handle_size;
		memcpy(operation->result_certificate, job->registration.certificate, job->registration.certificate_size);
		result->u2f_certificate = operation->result_certificate;
		result->u2f_certificate_length = job->registration.certificate_size;
		memcpy(operation->result_signature, job->registration.signature, job->registration.signature_size);
		result->u2f_signature = operation->result_signature;
		result->u2f_signature_length = job->registration.signature_size;
		result->resident_key = KL_SECURITY_KEY_OPTION_FALSE;
	}

	/* The answer is ready before the DONE event that tells of it. */
	operation->result_ready = 1;
}

/* Tells the caller what the worker waits for (no key, no credential), once. */
static void
sk_idle(
	struct kl_security_key *operation,
	unsigned state)
{
	unsigned kind;

	/* Once for each state. */
	if (operation->idle == state)
		return;
	operation->idle = state;

	/* The event of the state. */
	kind = KL_SECURITY_KEY_EVENT_NEED_KEY;
	if (state == SK_IDLE_NO_CREDENTIAL)
		kind = KL_SECURITY_KEY_EVENT_NO_CREDENTIAL;
	sk_event_push(operation, kind, sk_keys_present(operation), 0U, 0, 0U);
}

/* Ends the operation: the keys are let go first, so the next operation can have them, and the caller is told. */
static void
sk_finish(
	struct kl_security_key *operation,
	unsigned error)
{
	/* The keys' nodes, the token. */
	sk_keys_close(operation);
	pk_crypto_wipe(operation->token, sizeof(operation->token));
	operation->token_valid = 0;

	/* An answer only when it came. */
	if (error != 0U)
		operation->result_ready = 0;

	/* The last event. */
	sk_event_push(operation, KL_SECURITY_KEY_EVENT_DONE, 0U, 0U, 0, error);
}
