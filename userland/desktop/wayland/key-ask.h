/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the compositor's security key requests share: the record
 * of a request and the calls between the request objects
 * (key-ask-request.c), their progress with the engine (key-ask.c) and the
 * dialog (key-ask-view.c).  Only those files include this header; the rest
 * of the compositor calls the functions kwl.h declares.  Everything here
 * runs on the event loop's thread.
 */

#ifndef KWL_KEY_ASK_H
#define KWL_KEY_ASK_H

#include "kwl.h"
#include "userland/desktop/paths.h"

#include "userland/desktop/wayland/backend/keiland-backend-security-key.h"
#include "userland/desktop/wayland/key-client-data.h"

#include <stddef.h>
#include <stdint.h>

/* The base browser's program: every other program's dialog warns that it is not the web browser. */
#define KWL_KEY_ASK_BROWSER	KEILAND_BINDIR "/browser"

/* The room for the name of the program that asks, as the dialog shows it. */
#define KWL_KEY_ASK_NAME_SIZE	128U

/* Where a request is. */
enum key_ask_stage {
	/* Made and described by its client, not started. */
	KEY_ASK_DESCRIBED,
	/* Started: waits for its window to be in front. */
	KEY_ASK_FRONT,
	/* The engine looks at the relying party; nothing shows yet. */
	KEY_ASK_CHECKING,
	/* The dialog shows. */
	KEY_ASK_SHOWN,
	/* done or failed was sent, or nobody is left to tell. */
	KEY_ASK_ENDED
};

/*
 * One kl_security_key_request_v1 object's request, kept from the object's
 * making to its going.  It owns every copy it holds.
 */
struct key_ask_request {
	struct key_ask_request *next;
	struct kwl_server *server;
	struct kwl_object *object;

	/* The window it is for; NULL with surface_gone set once it went. */
	struct kwl_object *surface;
	unsigned surface_gone;

	/* What is asked, and how far the request has gone. */
	unsigned operation;
	enum key_ask_stage stage;

	/* A copy could not be made: the start fails. */
	unsigned no_memory;

	/* What the client told; client_data holds what was read of it, client_data_bad that it was not client data. */
	char *rp_id;
	unsigned client_data_given;
	unsigned client_data_bad;
	struct kwl_key_client_data client_data;
	uint8_t client_data_hash[32];
	char *appid;
	uint8_t user_id[64];
	size_t user_id_size;
	char *user_name;
	char *user_display_name;

	/* The options, as the wire numbers them (user verification preferred until set). */
	unsigned user_verification;
	unsigned resident_key;
	unsigned attachment;
	unsigned attestation;
	uint32_t timeout_ms;

	int32_t algorithms[32];
	unsigned algorithm_count;

	/* The credentials named; each id is its own allocation. */
	struct kl_backend_security_key_credential *credentials;
	size_t credential_count;

	/* The end of the request's whole time, and of the wait of FRONT or CHECKING (kwl_milliseconds' clock). */
	uint64_t due_ms;
	uint64_t wait_ms;

	/* The engine's operation of CHECKING and SHOWN; NULL when there is none. */
	struct kl_backend_security_key *operation_engine;
};

/* The records of the request objects (key-ask.c). */
void kwl_key_ask_add(struct key_ask_request *request);
struct key_ask_request *kwl_key_ask_find(const struct kwl_object *object);
unsigned kwl_key_ask_count(const struct kwl_client *client);

/* Starts a described request, and the window of a surface (key-ask.c). */
void kwl_key_ask_start(struct key_ask_request *request);
struct kwl_object *kwl_key_ask_root(struct kwl_object *surface);

/*
 * The dialog (key-ask-view.c): opened once the relying party is checked (0
 * or an errno value), told the keys' states, the last answer's screens and
 * the accounts, and closed by every end of its request.
 */
int kwl_key_view_open(struct kwl_server *server, const struct key_ask_request *request);
void kwl_key_view_close(struct kwl_server *server);
void kwl_key_view_drain(void);
int kwl_key_view_draining(struct kwl_server *server);
int kwl_key_view_typing(void);
void kwl_key_view_state(struct kwl_server *server, unsigned state, unsigned notice, unsigned keys, unsigned retries, int wrong, unsigned accounts);
void kwl_key_view_account(unsigned index, const struct kl_backend_security_key_account *account);
unsigned kwl_key_view_state_now(void);
uint64_t kwl_key_view_first_ms(void);
uint64_t kwl_key_view_due_ms(void);

/* What the person did in the dialog (key-ask.c); each acts on the request whose dialog shows. */
void kwl_key_ask_pin(struct kwl_server *server);
void kwl_key_ask_account(struct kwl_server *server, unsigned index);
void kwl_key_ask_confirm(struct kwl_server *server);

/* The request's events and its copies (key-ask-request.c); each answer ends it. */
void kwl_key_ask_emit_failed(struct key_ask_request *request, uint32_t reason);
void kwl_key_ask_emit_asking(struct key_ask_request *request);
void kwl_key_ask_emit_result(struct key_ask_request *request, const struct kl_backend_security_key_result *result);
void kwl_key_ask_free(struct key_ask_request *request);

#endif
