/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the security keys' operations (kl_backend_security_key_*),
 * shared by security-key.c (the interface, the events and the references),
 * security-key-run.c (the worker, which decides), security-key-keys.c (the
 * keys and their threads), security-key-command.c (the commands a key's
 * thread runs) and security-key-result.c (the answer).
 *
 * Threads.  Each operation has a worker thread (nobody joins it) and, for
 * each key it holds open, a thread for that key.  The worker lists and
 * opens the nodes; only the key's thread sends and receives reports, one
 * command at a time.  The worker writes what a command needs while the key
 * is idle, and reads what it answered only after it is done.  The event loop
 * only copies answers in (show, PIN, account), takes events and closes; it
 * never waits for a key.  The operation's lock guards what more than one of
 * them writes; the PIN and the PIN tokens live in one locked page.
 */

#ifndef KL_BACKEND_SECURITY_KEY_PRIVATE_H
#define KL_BACKEND_SECURITY_KEY_PRIVATE_H

#include "userland/desktop/wayland/backend/keiland-backend-security-key.h"
#include "userland/desktop/wayland/backend/backend-private.h"

#include "userland/base/libpasskey/crypto.h"
#include "userland/base/libpasskey/ctap2.h"
#include "userland/base/libpasskey/hid.h"
#include "userland/base/libpasskey/os.h"
#include "userland/base/libpasskey/u2f.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

/* The most keys one operation holds open, the events that wait, and the operations whose threads have not ended. */
#define SK_KEYS_MAX		8U
#define SK_EVENTS_MAX		16U
#define SK_LIVE_MAX		2U

/*
 * The times: how often the keys are listed again, how often a read looks at
 * the stop, how long an answer to CANCEL is waited for, a silent question, a
 * key's INIT, the rest before a command is sent again (the channel busy, or a
 * failure), how long a key's busy answers go on before the dialog says it
 * waits, the longest gap between two busy answers of one stretch (and how long
 * after its last one the key is taken as busy), and how long a node without
 * permission is waited for before it is told.  A command that
 * waits for a touch is given the operation's time left.
 */
#define SK_SCAN_MS		500U
#define SK_SLICE_MS		100U
#define SK_CANCEL_MS		300U
#define SK_PROBE_MS		5000U
#define SK_INIT_MS		2000U
#define SK_BUSY_MS		100U
#define SK_BUSY_SHOWN_MS	250U
#define SK_BUSY_GAP_MS		500U
#define SK_BLOCKED_MS		2000U

/* A key's failures after which it is left alone, and the times the key's own verification may fail. */
#define SK_FAILURES_MAX		3U

/* The longest PIN with its NUL, and the request's other limits. */
#define SK_PIN_MAX		64U
#define SK_RP_ID_MAX		253U
#define SK_APPID_MAX		1024U
#define SK_TEXT_MAX		256U
#define SK_USER_ID_MAX		64U

/* The CTAP2 statuses acted on besides ctap2.h's. */
#define SK_CTAP2_UNSUPPORTED_ALGORITHM	0x26U
#define SK_CTAP2_KEY_STORE_FULL		0x28U
#define SK_CTAP2_UP_REQUIRED		0x3bU

/* What a key's thread is asked to do. */
enum sk_command {
	SK_IDENTIFY = 1,
	SK_PROBE,
	SK_PIN_STATE,
	SK_PIN_TOKEN,
	SK_SELECT,
	SK_FINAL,
	SK_EXCLUDED,
	SK_QUIT
};

/* How far the worker is with a key: opened, being identified, being asked about the credentials, or known. */
#define SK_STAGE_NEW		0U
#define SK_STAGE_IDENTIFY	1U
#define SK_STAGE_PROBE		2U
#define SK_STAGE_READY		3U

/* The answer, with the bytes its view points at. */
struct sk_result {
	struct kl_backend_security_key_result view;
	uint8_t credential_id[PK_CREDENTIAL_ID_MAX];
	uint8_t auth_data[PK_AUTH_DATA_MAX];
	uint8_t signature[PK_SIGNATURE_MAX];
	uint8_t user_handle[PK_USER_HANDLE_MAX];
	char format[PK_FORMAT_MAX];
	uint8_t statement[PK_ATT_STMT_MAX];
};

/* The secrets, alone in one locked page: the PIN, and each key's PIN token. */
struct sk_secret {
	char pin[SK_PIN_MAX];
	uint8_t token[SK_KEYS_MAX][PK_PIN_TOKEN_MAX];
	size_t token_size[SK_KEYS_MAX];
};

/*
 * One key the operation holds open, in a slot.  The mailbox (command to
 * u2f_status) is under the operation's lock; stop_ms, resync and lost are the
 * key's thread's; the command's inputs are written by the worker only while
 * the key is idle, and its outputs read by the worker only after it is done.
 */
struct sk_key {
	struct kl_backend_security_key *operation;
	unsigned index;
	int used;
	char path[PK_OS_PATH_MAX];
	struct pk_os_hid handle;
	struct pk_hid_io node;
	struct pk_hid hid;
	struct pk_device device;
	struct pk_info info;
	int ctap2;
	int u2f;
	pthread_t thread;

	/* The mailbox. */
	enum sk_command command;
	int busy;
	int done;
	int stop;
	int exited;
	int error;
	unsigned failure;
	uint8_t status;
	uint16_t u2f_status;

	/* The key's thread's own: when CANCEL was sent, whether the channel is to be taken again, and whether the node is gone. */
	uint64_t stop_ms;
	int resync;
	int lost;

	/* The node's descriptor, for the worker's look at whether it is still there. */
	int poll_fd;

	/*
	 * The credentials of the list this key is asked about (those it can hold
	 * and one message can name), made once it has said what it is; whether
	 * they take more than one message.
	 */
	const uint8_t *list_ids[KL_BACKEND_SECURITY_KEY_CREDENTIALS_MAX];
	size_t list_sizes[KL_BACKEND_SECURITY_KEY_CREDENTIALS_MAX];
	size_t list_count;
	int list_long;

	/* What the next command is to do. */
	int probe_token;

	/* What a command found. */
	int probe_found;
	int probe_sure;
	int probe_appid;
	size_t match_first;
	size_t match_count;
	struct pk_pin_state pin_state;
	struct pk_assertion_reply *replies;
	size_t reply_count;
	struct pk_made_credential *made;
	int sent_resident;
	int pin_unanswered;

	/* Whether the key gave no answer in time to the last PIN, kept for the next PIN screen across the key being chosen again. */
	int pin_silent;

	/* The worker's: the command given, when to give it again, and since and until when the key answered busy. */
	enum sk_command issued;
	uint64_t retry_ms;
	uint64_t busy_since_ms;
	uint64_t busy_ms;

	/* The worker's: what it makes of the key. */
	unsigned stage;
	int leaving;
	unsigned failures;
	unsigned uv_failures;
	int bad;
	unsigned ineligible;
	int has_credential;
	int no_credential;
	int maybe;
	int excluded;
	int replug;
	int pin_required;
	int uv_blocked;
	int token_held;
	int token_retried;
	int race_refused;
	int seen;
	int uv_forced;
	int exclude_asked;
	unsigned required_count;
};

/* What a listing of the keys found. */
struct sk_listing {
	size_t listed;
	size_t busy;
	size_t blocked;
};

/*
 * An operation (pin_user is the slot, plus one, of the key whose thread
 * reads the PIN, or 0).  The request is copied at the start and never written again.
 * Two references keep it: the event loop's (close lets it go) and the
 * worker's; the last frees it.
 */
struct kl_backend_security_key {
	pthread_mutex_t lock;
	pthread_cond_t wake;
	unsigned signals;
	int references;

	/* The request. */
	unsigned operation;
	char *rp_id;
	char *origin_host;
	char *appid;
	char *user_name;
	char *user_display_name;
	uint8_t client_data_hash[PK_SHA256_SIZE];
	uint8_t rp_hash[PK_SHA256_SIZE];
	uint8_t appid_hash[PK_SHA256_SIZE];
	uint8_t *credential_data;
	struct kl_backend_security_key_credential *credentials;
	const uint8_t **credential_ids;
	size_t *credential_sizes;
	size_t credential_count;
	unsigned user_verification;
	unsigned resident_key;
	unsigned attachment;
	int keep_attestation;
	int32_t *algorithms;
	size_t algorithm_count;
	uint8_t user_id[SK_USER_ID_MAX];
	size_t user_id_size;
	uint64_t deadline_ms;

	/* The compositor's threads, with a wake descriptor of the operation's own. */
	struct kl_backend_threads threads;

	/* The page of the secrets. */
	struct sk_secret *secret;
	size_t secret_size;

	/* Under the lock: what the event loop asks, and the events. */
	int cancelled;
	int show;
	int rescan;
	int pin_wanted;
	int pin_given;
	unsigned pin_user;
	unsigned pin_question;		/* numbers each time a PIN is asked for */
	unsigned question_taken;	/* the number of the last one the event loop took */
	int account_wanted;
	int account_given;
	unsigned account_index;
	int accounts_ready;
	struct kl_backend_security_key_account *accounts;
	unsigned account_count;
	struct kl_backend_security_key_event events[SK_EVENTS_MAX];
	size_t event_first;
	size_t event_count;
	struct kl_backend_security_key_event last_state;
	int state_told;
	int result_ready;

	/* The event loop's own: the DONE it took. */
	int done_taken;

	/* Under the lock of security-key.c's counts: the nodes held, and whether closed. */
	unsigned nodes;
	int closed;

	/* The worker's: the keys, and the answer (read by the event loop after DONE). */
	struct sk_key keys[SK_KEYS_MAX];
	uint64_t scan_ms;
	uint64_t blocked_ms;
	struct sk_listing listing;
	struct sk_result result;
};

/* security-key.c: the clock, the waits, the events, the counts and the references. */
uint64_t sk_now_ms(void);
void sk_signal_locked(struct kl_backend_security_key *operation);
void sk_wait(struct kl_backend_security_key *operation, unsigned *seen, unsigned milliseconds);
void sk_event_push(struct kl_backend_security_key *operation, const struct kl_backend_security_key_event *event);
void sk_state_push(struct kl_backend_security_key *operation, unsigned state, unsigned keys, unsigned retries, int wrong, unsigned accounts);
int sk_node_opening(struct kl_backend_security_key *operation);
void sk_node_closed(struct kl_backend_security_key *operation);
void sk_live_ended(void);
void sk_release(struct kl_backend_security_key *operation);

/* security-key-keys.c: the keys and their threads. */
void sk_keys_scan(struct kl_backend_security_key *operation);
void sk_keys_reap(struct kl_backend_security_key *operation);
void sk_keys_end(struct kl_backend_security_key *operation);
void sk_key_issue(struct sk_key *key, enum sk_command command);
void sk_key_later(struct sk_key *key);
void sk_key_busy(struct sk_key *key);
int sk_key_retry(struct sk_key *key);
int sk_key_done(struct sk_key *key);
int sk_key_idle(struct sk_key *key);
void sk_key_stop(struct sk_key *key);
void sk_key_leave(struct sk_key *key);
int sk_key_stopped(struct sk_key *key);
void sk_key_io(struct sk_key *key, struct pk_hid_io *io);

/* security-key-command.c: on the key's thread. */
int sk_command_run(struct sk_key *key, enum sk_command command);
void sk_command_forget(struct sk_key *key);
int sk_command_next_batch(struct sk_key *key);

/* security-key-result.c: the answer's shape; application is the SHA-256 of the rp_id, or of the appid when it was used. */
int sk_result_from_get(struct sk_result *result, const struct pk_assertion_reply *reply,
    const struct kl_backend_security_key_credential *credentials, size_t credential_count, const uint8_t *application,
    int require_uv);
int sk_result_from_create(struct sk_result *result, const struct pk_made_credential *made, const uint8_t *application,
    int keep_attestation, int resident_key, int require_uv);
int sk_u2f_presence_valid(uint8_t presence);

/* security-key-run.c: the worker's thread. */
void *sk_run(void *argument);

#endif
