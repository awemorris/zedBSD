/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security keys' operations of the compositor's backend: a sign-in (get)
 * or a registration (create) on a key on USB, run on threads of the
 * backend's own while the event loop shows the dialog and answers it.
 *
 * An operation is started from a copy of the request.  The event loop takes
 * its events (kl_backend_security_key_take) after the compositor's wake, and
 * answers what a state asks for: show (touching a key is allowed from then
 * on), the PIN, the account.  The last event is DONE; an operation that was
 * closed before tells nothing more.  Every function here is called on the
 * event loop's thread only, and none waits for a key.
 */

#ifndef KL_BACKEND_SECURITY_KEY_H
#define KL_BACKEND_SECURITY_KEY_H

#include <stddef.h>
#include <stdint.h>

/* What an operation does. */
#define KL_BACKEND_SECURITY_KEY_GET		1U
#define KL_BACKEND_SECURITY_KEY_CREATE		2U

/* user_verification and resident_key */
#define KL_BACKEND_SECURITY_KEY_DISCOURAGED	0U
#define KL_BACKEND_SECURITY_KEY_PREFERRED	1U
#define KL_BACKEND_SECURITY_KEY_REQUIRED	2U

/* attachment */
#define KL_BACKEND_SECURITY_KEY_ANY		0U
#define KL_BACKEND_SECURITY_KEY_PLATFORM	1U
#define KL_BACKEND_SECURITY_KEY_CROSS		2U

/* The limits of a request; start answers EINVAL past them. */
#define KL_BACKEND_SECURITY_KEY_CREDENTIALS_MAX	256U
#define KL_BACKEND_SECURITY_KEY_ID_MAX		1023U
#define KL_BACKEND_SECURITY_KEY_ALGORITHMS_MAX	32U
#define KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX	32U
#define KL_BACKEND_SECURITY_KEY_NAME_MAX	65U	/* with the NUL */

/* A credential the request names (allowed for get, excluded for create). */
struct kl_backend_security_key_credential {
	const uint8_t *id;
	size_t size;
};

/* The request: what the page asked, after the compositor checked its form. */
struct kl_backend_security_key_request {
	unsigned operation;
	const char *rp_id;		/* at most 253 bytes */
	const char *origin_host;	/* the client data's origin, its host */
	const char *appid;		/* NULL: none; get only, at most 1024 bytes */
	uint8_t client_data_hash[32];
	const struct kl_backend_security_key_credential *credentials;
	size_t credential_count;
	unsigned user_verification;
	unsigned resident_key;
	unsigned attachment;
	int keep_attestation;		/* 0: format none, no statement, no model */
	const int32_t *algorithms;	/* create */
	size_t algorithm_count;
	const uint8_t *user_id;		/* create, 1 to 64 bytes */
	size_t user_id_size;
	const char *user_name;
	const char *user_display_name;
	uint32_t timeout_ms;		/* already clamped, not 0 */
};

/* What take gives. */
#define KL_BACKEND_SECURITY_KEY_EVENT_CHECKED	1U	/* the relying party is the origin's: the dialog may show */
#define KL_BACKEND_SECURITY_KEY_EVENT_STATE	2U
#define KL_BACKEND_SECURITY_KEY_EVENT_DONE	3U	/* the last */

/* EVENT_STATE's state. */
#define KL_BACKEND_SECURITY_KEY_STATE_WAIT	1U
#define KL_BACKEND_SECURITY_KEY_STATE_INSERT	2U
#define KL_BACKEND_SECURITY_KEY_STATE_NO_ACCESS	3U
#define KL_BACKEND_SECURITY_KEY_STATE_TOUCH	4U	/* keys: how many wait for the touch */
#define KL_BACKEND_SECURITY_KEY_STATE_PIN	5U	/* retries, wrong; pin() is taken now */
#define KL_BACKEND_SECURITY_KEY_STATE_CHECKING	6U
#define KL_BACKEND_SECURITY_KEY_STATE_REPLUG	7U
#define KL_BACKEND_SECURITY_KEY_STATE_WRONG_KEY	8U
#define KL_BACKEND_SECURITY_KEY_STATE_ACCOUNT	9U	/* accounts; account() is taken now */

/* EVENT_DONE's end. */
#define KL_BACKEND_SECURITY_KEY_END_OK		0U
#define KL_BACKEND_SECURITY_KEY_END_INVALID	1U	/* before CHECKED only */
#define KL_BACKEND_SECURITY_KEY_END_EXCLUDED	2U	/* the person touched a key that is registered already */
#define KL_BACKEND_SECURITY_KEY_END_NO_PIN	3U
#define KL_BACKEND_SECURITY_KEY_END_PIN_CHANGE	4U
#define KL_BACKEND_SECURITY_KEY_END_LOCKED	5U
#define KL_BACKEND_SECURITY_KEY_END_UNUSABLE	6U
#define KL_BACKEND_SECURITY_KEY_END_FULL	7U
#define KL_BACKEND_SECURITY_KEY_END_REFUSED	8U	/* refused on the key itself */
#define KL_BACKEND_SECURITY_KEY_END_TIMEOUT	9U
#define KL_BACKEND_SECURITY_KEY_END_FAILED	10U

/* What became of the PIN before, when the PIN is asked again (an event's wrong). */
#define KL_BACKEND_SECURITY_KEY_PIN_WRONG	1	/* the key says it is not its */
#define KL_BACKEND_SECURITY_KEY_PIN_UNANSWERED	2	/* the key gave no answer to it */

/* One event. */
struct kl_backend_security_key_event {
	unsigned kind;
	unsigned state;
	unsigned keys;
	unsigned retries;	/* 0: the key did not say */
	int wrong;		/* STATE_PIN: KL_BACKEND_SECURITY_KEY_PIN_*, or 0 */
	unsigned accounts;
	unsigned end;
	unsigned question;	/* STATE_PIN: the engine's own number of this time of asking */
};

/* One account a key holds for a sign-in. */
struct kl_backend_security_key_account {
	char name[KL_BACKEND_SECURITY_KEY_NAME_MAX];		/* as the key gave it: never trusted */
	char display_name[KL_BACKEND_SECURITY_KEY_NAME_MAX];
};

/* The answer, in CTAP2's form whatever the key speaks; good until close. */
struct kl_backend_security_key_result {
	const uint8_t *credential_id;
	size_t credential_id_size;
	const uint8_t *authenticator_data;
	size_t authenticator_data_size;
	const uint8_t *signature;
	size_t signature_size;
	const uint8_t *user_handle;
	size_t user_handle_size;	/* 0: none */
	const char *format;
	const uint8_t *statement;	/* CBOR; an empty map is one byte */
	size_t statement_size;
	int resident_key;		/* -1 no, 0 not known, 1 yes */
	int appid_used;
};

struct kl_backend_security_key;

/*
 * Starts an operation: the request is copied whole.  0, EINVAL (a limit, a
 * value or a required field), ENOMEM, EAGAIN (no thread), or EBUSY (two
 * operations' threads have not ended yet).
 */
int kl_backend_security_key_start(const struct kl_backend_security_key_request *request, struct kl_backend_security_key **operation);

/* Lets the operation ask for a touch (the dialog is shown); a second call does nothing. */
void kl_backend_security_key_show(struct kl_backend_security_key *operation);

/*
 * Answers STATE_PIN with 1 to 63 bytes: 0, EINVAL (also when the PIN now asked for is another than the last
 * STATE_PIN taken, so that what was typed for one key reaches no other), or EAGAIN (not asked now).  The
 * caller wipes its own copy.
 */
int kl_backend_security_key_pin(struct kl_backend_security_key *operation, const char *pin);

/* Answers STATE_ACCOUNT: 0, EINVAL (no such account), or EAGAIN (not asked now). */
int kl_backend_security_key_account(struct kl_backend_security_key *operation, unsigned index);

/* Lists the keys again at once (a device came or went). */
void kl_backend_security_key_keys_changed(struct kl_backend_security_key *operation);

/* Takes the oldest event: 1, or 0 when none waits. */
int kl_backend_security_key_take(struct kl_backend_security_key *operation, struct kl_backend_security_key_event *event);

/* Reads an account after STATE_ACCOUNT: 0 or EINVAL. */
int kl_backend_security_key_account_read(struct kl_backend_security_key *operation, unsigned index, struct kl_backend_security_key_account *account);

/* The answer, after DONE with END_OK was taken; NULL otherwise. */
const struct kl_backend_security_key_result *kl_backend_security_key_result(const struct kl_backend_security_key *operation);

/* Cancels and lets the operation go, without waiting; NULL does nothing.  The pointer is not used again. */
void kl_backend_security_key_close(struct kl_backend_security_key *operation);

/* 1 when no closed operation's thread holds a key's node any more. */
int kl_backend_security_key_released(void);

/* Waits for every operation's threads to end: 0, or ETIMEDOUT. */
int kl_backend_security_key_finish(unsigned timeout_ms);

#endif
