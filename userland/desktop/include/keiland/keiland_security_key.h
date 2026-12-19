/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The user's security keys, part of <keiland/keiland.h>.
 */

#ifndef KEILAND_SECURITY_KEY_H
#define KEILAND_SECURITY_KEY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * An operation with the security keys on USB (KL_VERSION 120): a sign-in
 * (an assertion for a credential of a relying party) or a registration (a
 * new credential), as WebAuthn asks for them, carried out with the keys
 * that are plugged in.
 *
 * The call is in process: the library opens the keys itself (zedBSD's
 * /dev/input/hidrawN, Linux's /dev/hidrawN) and speaks FIDO2 (CTAP2) and
 * U2F to them, so no compositor extension and no helper is involved.  The
 * work goes on in threads of the library and never in the caller's: a call
 * returns at once, and what the keys and the user do arrives as events,
 * which the caller takes from its own thread (its main loop) after the
 * wake it gave.
 *
 * With several keys plugged in the library asks the user to touch one: a
 * request that names credentials is first put to every key silently, and
 * only the keys that hold one are asked to be touched; a request that
 * names none is put to every key at once, and the first one touched is
 * used.  A key that needs a PIN makes a KL_SECURITY_KEY_EVENT_PIN event,
 * which the caller answers with kl_security_key_pin.
 *
 * What a program shows is its own: the library only tells what is needed
 * (a key, a touch, a PIN).  KL_SECURITY_KEY_PLATFORM_UI says the system
 * shows these itself; the program then shows nothing.
 *
 * Where the system has no keys to offer (Windows and Android today) the
 * calls return ENOTSUP and kl_security_key_capabilities answers 0.
 */

/* What kl_security_key_capabilities tells. */
#define KL_SECURITY_KEY_USB		0x1U	/* keys on USB are served by this library */
#define KL_SECURITY_KEY_PLATFORM_UI	0x2U	/* the system asks the user itself: a program shows nothing */

/* What an operation is for (struct kl_security_key_request's operation). */
#define KL_SECURITY_KEY_GET		1U	/* an assertion for a credential of the relying party */
#define KL_SECURITY_KEY_CREATE		2U	/* a new credential */

/* What the page asks of user verification and of a resident key (struct kl_security_key_request). */
#define KL_SECURITY_KEY_DISCOURAGED	0U
#define KL_SECURITY_KEY_PREFERRED	1U
#define KL_SECURITY_KEY_REQUIRED	2U

/* The kind of key asked for. */
#define KL_SECURITY_KEY_ATTACHMENT_ANY		0U
#define KL_SECURITY_KEY_ATTACHMENT_PLATFORM	1U
#define KL_SECURITY_KEY_ATTACHMENT_CROSS	2U

/* An option of CTAP2 the request sends or leaves out: false, not sent, true. */
#define KL_SECURITY_KEY_OPTION_FALSE	(-1)
#define KL_SECURITY_KEY_OPTION_UNSET	0
#define KL_SECURITY_KEY_OPTION_TRUE	1

/* The transports of a credential or of a key (bits). */
#define KL_SECURITY_KEY_TRANSPORT_USB		0x01U
#define KL_SECURITY_KEY_TRANSPORT_NFC		0x02U
#define KL_SECURITY_KEY_TRANSPORT_BLE		0x04U
#define KL_SECURITY_KEY_TRANSPORT_HYBRID	0x08U
#define KL_SECURITY_KEY_TRANSPORT_INTERNAL	0x10U

/* The most credentials, and the most algorithms, a request names. */
#define KL_SECURITY_KEY_CREDENTIALS_MAX	256U
#define KL_SECURITY_KEY_ALGORITHMS_MAX	32U

/* A credential the page names: its ID. */
struct kl_security_key_credential {
	const unsigned char *id;
	size_t id_length;
	unsigned transports;
};

struct kl_security_key;

/*
 * What an operation asks for.  kl_security_key_start copies everything the
 * pointers lead to.
 *
 * - operation: KL_SECURITY_KEY_GET or KL_SECURITY_KEY_CREATE.
 * - rp_id: the relying party's ID (an ASCII domain); appid (get): the
 *   page's appid, or NULL: a key that has no credential for rp_id is asked
 *   for it with the application ID appid (U2F's old credentials).
 * - client_data_hash: the SHA-256 of the client data, the challenge of CTAP.
 * - credentials: get: the credentials allowed (none: any credential the key
 *   keeps for the relying party); create: the credentials to exclude.
 * - user_verification, resident_key: the page's requirements
 *   (KL_SECURITY_KEY_DISCOURAGED to _REQUIRED).  user_verification_option
 *   and resident_key_option are the CTAP2 options to send (the library
 *   decides user verification itself by what the key has when it is
 *   OPTION_UNSET).
 * - attachment: the kind of key asked for; a key on USB is a cross-platform
 *   one.
 * - algorithms (create): the COSE algorithms in the page's order, never empty.
 * - user_id, user_name, user_display_name (create): the account.
 * - timeout_ms: how long the whole operation may take (0: 5 minutes).
 * - notify, context: told, from a thread of the library, that an event or
 *   the result is waiting for kl_security_key_take.  The function must
 *   only wake the caller (kl_app_post and the like): it does not call into
 *   the library, does not block, and takes no lock the caller holds while
 *   it calls kl_security_key_destroy.  NULL: the caller polls.
 */
struct kl_security_key_request {
	unsigned operation;
	const char *rp_id;
	const char *appid;
	unsigned char client_data_hash[32];
	const struct kl_security_key_credential *credentials;
	size_t credential_count;
	unsigned user_verification;
	unsigned resident_key;
	int user_verification_option;
	int resident_key_option;
	unsigned attachment;
	const int32_t *algorithms;
	size_t algorithm_count;
	const unsigned char *user_id;
	size_t user_id_length;
	const char *user_name;
	const char *user_display_name;
	uint32_t timeout_ms;
	void (*notify)(void *context);
	void *context;
};

/*
 * What an event tells (struct kl_security_key_event's kind).
 *
 * - NEED_KEY: no key is plugged in: the user is asked to plug one in.
 * - KEY_INSERTED, KEY_REMOVED: a key came or went; keys is how many are
 *   plugged in now.
 * - TOUCH: a key waits for the user to touch it.
 * - PIN: a key wants its PIN: the caller answers with kl_security_key_pin.
 *   pin_retries is how many wrong PINs the key still allows (0: it did not
 *   say); pin_wrong is 1 when the last PIN was wrong.
 * - NO_CREDENTIAL: the key that is plugged in (every one of them) holds no
 *   credential of the relying party; the operation goes on and waits for
 *   another key, until the caller cancels it or the time is over.
 * - DONE: the operation ended: error is KL_SECURITY_KEY_OK and
 *   kl_security_key_result has the answer, or the reason it failed.  No
 *   event follows.
 */
#define KL_SECURITY_KEY_EVENT_NEED_KEY		1U
#define KL_SECURITY_KEY_EVENT_KEY_INSERTED	2U
#define KL_SECURITY_KEY_EVENT_KEY_REMOVED	3U
#define KL_SECURITY_KEY_EVENT_TOUCH		4U
#define KL_SECURITY_KEY_EVENT_PIN		5U
#define KL_SECURITY_KEY_EVENT_NO_CREDENTIAL	6U
#define KL_SECURITY_KEY_EVENT_DONE		7U

/*
 * Why an operation ended (struct kl_security_key_event's error).
 *
 * - CANCELLED: kl_security_key_cancel, or the user refused the PIN.
 * - TIMEOUT: the time of the request ran out.
 * - DENIED: the user refused at the key.
 * - CREDENTIAL_EXCLUDED: create: a key holds a credential the page excluded.
 * - UNSUPPORTED_ALGORITHM: create: no key does an algorithm of the page's.
 * - RESIDENT_KEY: a resident key was required and no key makes one.
 * - NO_VERIFICATION: user verification was required and no key can do it
 *   (a key without a PIN, a key of U2F).
 * - NO_AUTHENTICATOR: no key is of the kind the page asked for (a platform
 *   authenticator).
 * - PIN_BLOCKED: the key's PIN is blocked, or the key must be plugged in
 *   again before it takes a PIN.
 * - IO: a key could not be talked to.
 * - OTHER: the key answered with an error the library has no word for.
 */
#define KL_SECURITY_KEY_OK			0U
#define KL_SECURITY_KEY_ERROR_CANCELLED		1U
#define KL_SECURITY_KEY_ERROR_TIMEOUT		2U
#define KL_SECURITY_KEY_ERROR_DENIED		3U
#define KL_SECURITY_KEY_ERROR_EXCLUDED		4U
#define KL_SECURITY_KEY_ERROR_ALGORITHM		5U
#define KL_SECURITY_KEY_ERROR_RESIDENT_KEY	6U
#define KL_SECURITY_KEY_ERROR_NO_VERIFICATION	7U
#define KL_SECURITY_KEY_ERROR_NO_AUTHENTICATOR	8U
#define KL_SECURITY_KEY_ERROR_PIN_BLOCKED	9U
#define KL_SECURITY_KEY_ERROR_IO		10U
#define KL_SECURITY_KEY_ERROR_OTHER		11U

/* What an event says: its kind, and the members its kind uses. */
struct kl_security_key_event {
	unsigned kind;
	unsigned keys;
	unsigned pin_retries;
	int pin_wrong;
	unsigned error;
};

/* The form of an answer. */
#define KL_SECURITY_KEY_FORM_CTAP2	0U
#define KL_SECURITY_KEY_FORM_U2F	1U

/*
 * An answer, valid until kl_security_key_destroy.
 *
 * - form CTAP2, get: credential_id (NULL when the key did not say: the
 *   one credential allowed), authenticator_data, signature, user_handle
 *   (NULL: none).
 * - form U2F, get: credential_id (the key handle), u2f_presence (bit 0:
 *   user present), u2f_counter, u2f_signature (DER).  The caller builds
 *   the authenticator data.
 * - form CTAP2, create: credential_id, authenticator_data,
 *   attestation_format ("none" when the key sent none),
 *   attestation_statement (the attStmt as CBOR; NULL for none).
 * - form U2F, create: u2f_public_key (65 bytes), credential_id (the key
 *   handle), u2f_certificate (X.509 DER), u2f_signature (DER).
 * - attachment: KL_SECURITY_KEY_ATTACHMENT_CROSS.  transports: USB.
 * - appid_used: get: the credential was found with the appid.
 * - resident_key: create: KL_SECURITY_KEY_OPTION_TRUE, _FALSE, or _UNSET
 *   when not known.
 */
struct kl_security_key_result {
	unsigned form;
	const unsigned char *credential_id;
	size_t credential_id_length;
	const unsigned char *authenticator_data;
	size_t authenticator_data_length;
	const unsigned char *signature;
	size_t signature_length;
	const unsigned char *user_handle;
	size_t user_handle_length;
	const char *attestation_format;
	const unsigned char *attestation_statement;
	size_t attestation_statement_length;
	unsigned transports;
	unsigned attachment;
	int appid_used;
	int resident_key;
	uint8_t u2f_presence;
	uint32_t u2f_counter;
	const unsigned char *u2f_signature;
	size_t u2f_signature_length;
	const unsigned char *u2f_public_key;
	const unsigned char *u2f_certificate;
	size_t u2f_certificate_length;
};

/*
 * Tells what this system serves (KL_SECURITY_KEY_USB, _PLATFORM_UI): 0
 * where it serves none, and the calls below then fail with ENOTSUP.
 */
unsigned kl_security_key_capabilities(void);

/*
 * Starts an operation and returns at once.  Returns 0 with *operation
 * set, EINVAL (a request that does not make sense), ENOTSUP, ENOMEM or
 * EAGAIN (no thread to be had).  The operation runs until its
 * KL_SECURITY_KEY_EVENT_DONE is taken; kl_security_key_destroy ends it
 * early.
 */
int kl_security_key_start(const struct kl_security_key_request *request, struct kl_security_key **operation);

/*
 * Takes the oldest event that waits: returns 1 with *event filled, or 0
 * when none waits.  Any thread may call it, one at a time.
 */
int kl_security_key_take(struct kl_security_key *operation, struct kl_security_key_event *event);

/*
 * Answers a KL_SECURITY_KEY_EVENT_PIN: the key's PIN in UTF-8, at most 63
 * bytes, copied and wiped after it is used.  NULL: the user declines, and
 * the operation ends with KL_SECURITY_KEY_ERROR_CANCELLED.  Returns 0, or
 * EINVAL (a PIN too long) or EAGAIN (no PIN is asked for).
 */
int kl_security_key_pin(struct kl_security_key *operation, const char *pin);

/*
 * The answer of an operation whose DONE event had no error: valid until
 * kl_security_key_destroy.  NULL before that.
 */
const struct kl_security_key_result *kl_security_key_result(const struct kl_security_key *operation);

/*
 * Asks the operation to end: it ends with KL_SECURITY_KEY_ERROR_CANCELLED
 * (the keys are told to stop waiting).  Returns at once.
 */
void kl_security_key_cancel(struct kl_security_key *operation);

/*
 * Ends the operation if it still runs and lets the caller's hold of it go;
 * no notify follows.  It returns at once and does not wait for the
 * library's threads: they finish on their own (a key that answers a
 * cancel makes it a matter of milliseconds) and the last of them frees the
 * operation.
 */
void kl_security_key_destroy(struct kl_security_key *operation);

#ifdef __cplusplus
}
#endif

#endif
