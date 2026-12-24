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
 * An operation with the user's security keys: a sign-in (an assertion for a
 * credential of a relying party) or a registration (a new credential), as
 * WebAuthn asks for them.
 *
 * The system carries it out: it asks the user for the key, the touch, the
 * PIN and the account in its own dialog, over the program's window.  The
 * program shows nothing itself and is not given the PIN.  It starts the
 * operation, waits for its end, and takes the answer.
 *
 * Why an operation failed is told only as far as a web page may know it:
 * that no key holds a credential is not told apart from the user's refusal.
 * After an operation that did not succeed, the next is refused until the
 * user has used the window again.
 *
 * All calls are made on the thread that runs the application, and an
 * operation goes on only while that thread runs kl_app_dispatch.  Every
 * operation is destroyed before its application is; one whose window is
 * destroyed first ends with KL_SECURITY_KEY_ERROR_NOT_ALLOWED.
 */

/* What kl_security_key_capabilities tells. */
#define KL_SECURITY_KEY_AVAILABLE	0x1U	/* the calls below work */
#define KL_SECURITY_KEY_PLATFORM	0x2U	/* the system also offers its own authenticator and phones */

/* What an operation is for. */
#define KL_SECURITY_KEY_GET		1U
#define KL_SECURITY_KEY_CREATE		2U

/* What is asked of user verification and of a resident key. */
#define KL_SECURITY_KEY_DISCOURAGED	0U
#define KL_SECURITY_KEY_PREFERRED	1U
#define KL_SECURITY_KEY_REQUIRED	2U

/* The kind of authenticator. */
#define KL_SECURITY_KEY_ATTACHMENT_ANY		0U
#define KL_SECURITY_KEY_ATTACHMENT_PLATFORM	1U
#define KL_SECURITY_KEY_ATTACHMENT_CROSS	2U

/*
 * The attestation asked for.  NONE: the answer's format is "none", its
 * statement is empty and its model (the AAGUID) is zeros.  ENTERPRISE is
 * treated as INDIRECT.
 */
#define KL_SECURITY_KEY_ATTESTATION_NONE	0U
#define KL_SECURITY_KEY_ATTESTATION_INDIRECT	1U
#define KL_SECURITY_KEY_ATTESTATION_DIRECT	2U
#define KL_SECURITY_KEY_ATTESTATION_ENTERPRISE	3U

/* The transports of a credential or of an authenticator (bits).  Unknown bits are ignored. */
#define KL_SECURITY_KEY_TRANSPORT_USB		0x01U
#define KL_SECURITY_KEY_TRANSPORT_NFC		0x02U
#define KL_SECURITY_KEY_TRANSPORT_BLE		0x04U
#define KL_SECURITY_KEY_TRANSPORT_HYBRID	0x08U
#define KL_SECURITY_KEY_TRANSPORT_INTERNAL	0x10U

/* The limits of a request, and of the operations a program has at a time. */
#define KL_SECURITY_KEY_CREDENTIALS_MAX		256U
#define KL_SECURITY_KEY_CREDENTIAL_ID_MAX	1023U
#define KL_SECURITY_KEY_ALGORITHMS_MAX		32U
#define KL_SECURITY_KEY_CLIENT_DATA_MAX		32768U
#define KL_SECURITY_KEY_OPERATIONS_MAX		4U

/* How an operation ended (kl_security_key_finished's error). */
#define KL_SECURITY_KEY_OK			0U
#define KL_SECURITY_KEY_ERROR_NOT_ALLOWED	1U	/* declined, timed out, or no key or credential to use */
#define KL_SECURITY_KEY_ERROR_EXCLUDED		2U	/* create: the user confirmed a key that is already registered */
#define KL_SECURITY_KEY_ERROR_BUSY		3U	/* another operation is under way */
#define KL_SECURITY_KEY_ERROR_INVALID		4U	/* the relying party, the client data and the appid do not agree */
#define KL_SECURITY_KEY_ERROR_FAILED		5U	/* the system could not begin it; nothing was shown */

struct kl_app;
struct kl_window;
struct kl_security_key;

/* A credential the request names. */
struct kl_security_key_credential {
	const unsigned char *id;
	size_t id_length;
	unsigned transports;
};

/*
 * What an operation asks for.  The caller clears the structure and sets
 * size; kl_security_key_start copies everything the pointers lead to.
 *
 * - size: sizeof(struct kl_security_key_request).  The members past it are
 *   taken as 0; a larger one than the library knows is taken only when the
 *   members it does not know are 0.
 * - window: the window the user works in; the dialog is for it.
 * - rp_id: the relying party's ID (an ASCII domain).  rp_name: its name, or
 *   NULL.  appid (get): the application ID of old U2F credentials, or NULL.
 * - client_data: the client data as WebAuthn serializes it (JSON, UTF-8);
 *   the system hashes it, shows its origin, and refuses one whose origin is
 *   not the relying party's.
 *   A create with an appid ends with KL_SECURITY_KEY_ERROR_INVALID.
 * - credentials: get: those allowed (none: any the key keeps); create:
 *   those excluded.
 * - algorithms (create): COSE algorithms in order of preference.
 * - user_id, user_name, user_display_name (create): the account.
 * - rp_name, user_name and user_display_name may be of any length; what is
 *   past 256 bytes is cut at a character.  The other limits: rp_id 253 bytes,
 *   appid 1024, user_id 1 to 64; a request past them fails with EINVAL.
 * - timeout_ms: for the whole operation (0: 5 minutes); the system keeps it
 *   within 10 seconds and 10 minutes.
 * - notify, context: told when the operation ended.  It may come from any
 *   thread and must only wake the program (kl_app_post): it calls nothing of
 *   kl_security_key_*, does not block and takes no lock.  NULL: the caller
 *   polls kl_security_key_finished.
 */
struct kl_security_key_request {
	size_t size;
	struct kl_window *window;
	unsigned operation;
	const char *rp_id;
	const char *rp_name;
	const char *appid;
	const unsigned char *client_data;
	size_t client_data_length;
	const struct kl_security_key_credential *credentials;
	size_t credential_count;
	unsigned user_verification;
	unsigned resident_key;
	unsigned attachment;
	unsigned attestation;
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
 * An answer, made by the library and valid until kl_security_key_destroy.
 * Later versions add members at its end.
 *
 * - get: credential_id, authenticator_data, signature, user_handle (NULL:
 *   none), appid_used.
 * - create: credential_id, authenticator_data, attestation_format,
 *   attestation_statement (attStmt in CBOR), attestation_object (the whole
 *   object in CBOR), resident_key (-1 no, 0 not known, 1 yes).
 * - both: attachment, transports (of the authenticator that answered).
 *
 * credential_id is always there.  An old U2F key's answer has this form too.
 */
struct kl_security_key_result {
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
	const unsigned char *attestation_object;
	size_t attestation_object_length;
	unsigned transports;
	unsigned attachment;
	int appid_used;
	int resident_key;
};

/* Tells what this system serves: 0 where the calls below fail with ENOTSUP. */
unsigned kl_security_key_capabilities(struct kl_app *app);

/*
 * Starts an operation and returns at once: 0 with *operation set, EINVAL (a
 * request that does not make sense), ENOTSUP, ENOMEM, EAGAIN (no thread to
 * be had) or EBUSY (KL_SECURITY_KEY_OPERATIONS_MAX are not destroyed yet).
 */
int kl_security_key_start(const struct kl_security_key_request *request, struct kl_security_key **operation);

/* Returns 1 with *error set (KL_SECURITY_KEY_OK or _ERROR_*) once the operation ended, 0 while it runs. */
int kl_security_key_finished(struct kl_security_key *operation, unsigned *error);

/* The answer of an operation that ended with KL_SECURITY_KEY_OK; NULL otherwise. */
const struct kl_security_key_result *kl_security_key_result(const struct kl_security_key *operation);

/* Asks the operation to end; it ends with KL_SECURITY_KEY_ERROR_NOT_ALLOWED unless it had ended. */
void kl_security_key_cancel(struct kl_security_key *operation);

/* Ends the operation if it runs and frees it.  It does not wait, and no notify follows. */
void kl_security_key_destroy(struct kl_security_key *operation);

#ifdef __cplusplus
}
#endif

#endif
