/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security keys' operations (kl_security_key_*): the record of an
 * operation, of the keys it found and of the jobs that talk to them, shared
 * by security-key.c (the interface and the events), security-key-keys.c
 * (finding and asking the keys) and security-key-run.c (the thread that
 * carries an operation out).
 *
 * One thread (the worker) owns an operation's keys and decides; a thread
 * for each key it waits on (a job) does the one command that blocks for the
 * user's touch.  Only the event queue, the flags the caller sets (cancel,
 * PIN) and the jobs' finish are under the lock.
 */

#ifndef KEILAND_SECURITY_KEY_PRIVATE_H
#define KEILAND_SECURITY_KEY_PRIVATE_H

#include <keiland/keiland_security_key.h>
#include <keiland/keiland_thread.h>

#include "userland/base/libpasskey/crypto.h"
#include "userland/base/libpasskey/ctap2.h"
#include "userland/base/libpasskey/hid.h"
#include "userland/base/libpasskey/os.h"
#include "userland/base/libpasskey/u2f.h"

#include <stddef.h>
#include <stdint.h>

/* The most keys one operation holds open, and the most events that wait for the caller. */
#define SK_KEYS_MAX		8U
#define SK_EVENTS_MAX		32U

/* The longest PIN (with its NUL), and the time of an operation that names none. */
#define SK_PIN_MAX		64U
#define SK_TIMEOUT_DEFAULT_MS	300000U

/*
 * How often the plugged keys are listed again while an operation waits
 * (hot plug has no event a program can wait on), how long a key may take
 * for a question that needs no touch and for its INIT, and the longest a
 * key is asked to wait for a touch in one command (a key that does not
 * answer a cancel frees the operation after this).
 */
#define SK_SCAN_MS		500U
#define SK_PROBE_MS		5000U
#define SK_INIT_MS		2000U
#define SK_TOUCH_MS		30000U

/* A key's failures after which it is left alone. */
#define SK_FAILURES_MAX		3U

/* How often a cancel is sent again to a key whose command has not ended after it. */
#define SK_CANCEL_RETRY_MS	20U
/* How long the answer to the CANCEL of a command out of time is waited for. */
#define SK_CANCEL_MS		300U

/* The CTAP2 statuses the operation acts on besides ctap2.h's. */
#define SK_CTAP2_UNSUPPORTED_ALGORITHM	0x26U
#define SK_CTAP2_UP_REQUIRED		0x3bU

/* What a job does. */
#define SK_JOB_SELECT		1U	/* the key's touch only (authenticatorSelection) */
#define SK_JOB_FINAL		2U	/* the operation itself: the assertion or the new credential */

/* What the worker told the caller while it had nothing to do (the last of these is not told again). */
#define SK_IDLE_NONE		0U
#define SK_IDLE_NEED_KEY	1U
#define SK_IDLE_NO_CREDENTIAL	2U

/*
 * One key plugged in: its node, its channel, what it said of itself, and
 * what this operation found out about it.
 */
struct sk_key {
	int used;
	int gone;
	int bad;
	int busy;
	unsigned failures;
	char path[PK_OS_PATH_MAX];
	struct pk_os_hid handle;
	struct pk_hid hid;
	struct pk_device device;
	struct pk_info info;
	int ctap2;
	int u2f;
	int probed;
	int has_credential;
	int no_credential;
	int use_appid;
	int excluded;
	int force_pin;
	int pin_wrong;
	size_t match_first;
	size_t match_count;
	unsigned ineligible;
};

struct kl_security_key;

/*
 * One command on one key, on a thread of its own: what it is, its answer
 * (the errno value, the CTAP2 status, the U2F status) and the answer's
 * data.  The worker reads the answer after it joined the thread.
 */
struct sk_job {
	struct kl_security_key *operation;
	struct sk_key *key;
	struct kl_thread *thread;
	unsigned kind;
	int finished;
	int abort;
	int error;
	uint8_t status;
	uint16_t u2f_status;
	int send_resident;
	uint8_t token[PK_PIN_TOKEN_MAX];
	size_t token_size;
	unsigned protocol;
	int builtin_uv;
	struct pk_assertion_reply reply;
	struct pk_made_credential made;
	struct pk_u2f_authentication authentication;
	struct pk_u2f_registration registration;
};

/* The longest answer pieces the result keeps. */
#define SK_RESULT_CERTIFICATE_MAX	PK_U2F_CERTIFICATE_MAX

/*
 * An operation: the request as it was copied, the events for the caller,
 * the keys the worker found, and the answer.  Two references keep it: the
 * caller's (kl_security_key_destroy lets it go) and the worker's (it lets
 * it go when it ends); the last frees it.
 */
struct kl_security_key {
	/* The lock that guards the fields below it up to "the worker's own", and the wake of the worker. */
	struct kl_mutex lock;
	struct kl_cond wake;
	int references;

	/* The request, copied. */
	unsigned operation;
	char *rp_id;
	char *appid;
	char *user_name;
	char *user_display_name;
	uint8_t client_data_hash[PK_SHA256_SIZE];
	uint8_t rp_hash[PK_SHA256_SIZE];
	uint8_t appid_hash[PK_SHA256_SIZE];
	uint8_t *credential_data;
	const uint8_t **credential_ids;
	size_t *credential_sizes;
	size_t credential_count;
	unsigned user_verification;
	unsigned resident_key;
	int user_verification_option;
	int resident_key_option;
	unsigned attachment;
	int32_t *algorithms;
	size_t algorithm_count;
	uint8_t *user_id;
	size_t user_id_length;
	uint64_t deadline_ms;

	/* The caller's wake. */
	void (*notify)(void *context);
	void *context;

	/* The events that wait, and what the caller sets. */
	struct kl_security_key_event events[SK_EVENTS_MAX];
	size_t event_first;
	size_t event_count;
	int cancelled;
	int finished;
	int touch_told;
	int pin_asked;
	int pin_given;
	int pin_declined;
	char pin[SK_PIN_MAX];

	/* The worker's own: the keys, the jobs, what it told last, the PIN token. */
	struct kl_thread *thread;
	struct sk_key keys[SK_KEYS_MAX];
	struct sk_job *jobs[SK_KEYS_MAX];
	size_t job_count;
	unsigned idle;
	uint8_t token[PK_PIN_TOKEN_MAX];
	size_t token_size;
	unsigned token_protocol;
	int token_valid;
	struct sk_key *token_key;

	/* The answer, kept here until the operation is freed. */
	struct kl_security_key_result result;
	int result_ready;
	uint8_t result_credential_id[PK_CREDENTIAL_ID_MAX];
	uint8_t result_auth_data[PK_AUTH_DATA_MAX];
	uint8_t result_signature[PK_SIGNATURE_MAX];
	uint8_t result_user_handle[PK_USER_HANDLE_MAX];
	char result_format[PK_FORMAT_MAX];
	uint8_t result_statement[PK_ATT_STMT_MAX];
	uint8_t result_public_key[PK_U2F_PUBLIC_KEY_SIZE];
	uint8_t result_certificate[SK_RESULT_CERTIFICATE_MAX];
};

/* security-key.c: the clock, the events, the waits, and the end. */
uint64_t sk_now_ms(void);
void sk_event_push(struct kl_security_key *operation, unsigned kind, unsigned keys, unsigned pin_retries, int pin_wrong, unsigned error);
void sk_touch_tell(struct kl_security_key *operation);
void sk_touch_reset(struct kl_security_key *operation);
void sk_wait(struct kl_security_key *operation, unsigned milliseconds);
unsigned sk_stop_reason(struct kl_security_key *operation);
void sk_release(struct kl_security_key *operation);

/* security-key-keys.c: the keys. */
unsigned sk_keys_present(const struct kl_security_key *operation);
void sk_scan(struct kl_security_key *operation);
void sk_keys_close(struct kl_security_key *operation);
int sk_prepare(struct kl_security_key *operation, struct sk_key **candidates, size_t *candidate_count, unsigned *fatal);

/* security-key-run.c: the worker's thread. */
void sk_run(void *argument);

#endif
