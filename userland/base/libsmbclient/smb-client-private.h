/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the SMB client, read only by the sources of the engine.  The
 * connection keeps here its state, the keys of the session, the credits and
 * the messages on their way, the one frame being received and the bytes to
 * send (MS-SMB2 3.2).
 */

#ifndef LIBSMBCLIENT_SMB_CLIENT_PRIVATE_H
#define LIBSMBCLIENT_SMB_CLIENT_PRIVATE_H

#include "userland/base/libsmbclient/smb-client.h"
#include "userland/base/libsmbclient/smb-crypto.h"
#include "userland/base/libsmbclient/smb-wire.h"

#define SMB_ENGINE_TREES	32U
#define SMB_ENGINE_PARTS	4U			/* the most messages of one compound */
#define SMB_ENGINE_CREDITS	512U			/* how many the client tries to hold */
#define SMB_ENGINE_CREDITS_MAX	8192U			/* more than these are not counted */
#define SMB_ENGINE_UNSENT_MAX	(4U * 1024U * 1024U)
#define SMB_ENGINE_FRAME_EARLY	(128U * 1024U)		/* the largest frame before the login */
#define SMB_ENGINE_FRAME_MAX	(1024U * 1024U + 64U * 1024U)
#define SMB_ENGINE_CREDIT_BYTES	65536U			/* what one credit pays for */
#define SMB_ENGINE_OWN		0xffffffffU		/* the group of the engine's own requests */

enum smb_state {
	SMB_STATE_NEGOTIATE,	/* NEGOTIATE is on its way */
	SMB_STATE_CHALLENGE,	/* the first SESSION_SETUP is */
	SMB_STATE_LOGIN,	/* the second is */
	SMB_STATE_READY,
	SMB_STATE_LEAVING,	/* LOGOFF is queued */
	SMB_STATE_FAILED	/* error, failure say why */
};

/* The check of the negotiation of 3.0 and 3.0.2, and of 2.1 when 3.x was offered. */
enum smb_validate {
	SMB_VALIDATE_NONE,	/* not needed, or done */
	SMB_VALIDATE_NEEDED,	/* with the first tree */
	SMB_VALIDATE_WANTED,	/* a tree is there; waits for a credit */
	SMB_VALIDATE_SENT
};

/* One message to queue: its body is head, then tail.  length is the larger of what it sends and what it asks for, and decides its charge. */
struct smb_message {
	uint16_t command;
	uint32_t length;
	uint32_t want;			/* kept for the check of the answer */
	const uint8_t *head;
	size_t head_size;
	const uint8_t *tail;		/* may be NULL */
	size_t tail_size;
};

/* One message on its way.  used says that the place is taken. */
struct smb_pending {
	int used;
	uint64_t message_id;
	uint64_t async_id;		/* 0 until the answer that says "pending" */
	uint32_t group;			/* its place in groups, or SMB_ENGINE_OWN */
	uint16_t command;
	uint16_t charge;
	uint8_t part;
	uint8_t sealed;			/* sent encrypted: the answer must be too */
	uint32_t want;
};

/* One id the caller holds: one message, or a compound. */
struct smb_group {
	int used;
	uint8_t parts;
	uint8_t done;
	uint32_t tree;
	int opened;			/* a CREATE of it succeeded and no CLOSE of it has: handle is open at the server */
	struct smb_handle handle;
	int cancelled;			/* a CANCEL was sent */
	int abandoned;			/* its answer is not given out */
	struct smb_client_reply reply;	/* filled part by part; status is of the first part that failed */
};

struct smb_tree {
	int used;
	int leaving;			/* TREE_DISCONNECT is queued */
	uint32_t id;
	unsigned flags;			/* SMB_TREE_* */
};

struct smb_client {
	/* Where the connection is, and how it ended. */
	enum smb_state state;
	int error;
	struct smb_client_failure failure;
	struct smb_client_facts facts;

	/* What it was opened with.  nt_hash is secret and wiped after the login. */
	uint16_t dialect_min;
	uint16_t dialect_max;
	unsigned flags;
	uint64_t previous_session;
	uint64_t wall_time;		/* FILETIME */
	char host[256];
	char user[256];
	char domain[256];
	uint8_t nt_hash[16];
	uint8_t guid[16];

	/* Random bytes, all drawn by open, so that nothing after it can fail for want of them. */
	uint8_t salt[32];
	uint8_t client_challenge[8];
	uint8_t random_key[16];

	/* What the NEGOTIATE said, both ways; the check of the negotiation compares it. */
	uint16_t mode;
	uint32_t capabilities;
	uint16_t server_mode;
	uint32_t server_capabilities;
	uint8_t server_guid[16];
	uint64_t server_time;
	uint32_t transact_max;
	int large;			/* one request may pay several credits */

	/* The login. */
	uint8_t ntlm_negotiate[40];
	uint8_t session_key[16];	/* secret */
	uint32_t ntlm_flags;
	int hashing;			/* preauth still grows */
	uint8_t preauth[SMB_PREAUTH_SIZE];
	uint64_t session;

	/* The keys; keyed is set when the session has them, sealing when a cipher is agreed. */
	int keyed;
	int sealing;
	struct smb_signer signer;
	struct smb_sealer sending;
	struct smb_sealer receiving;

	/* The trees, and the reply of the first one, held until the negotiation is checked. */
	struct smb_tree trees[SMB_ENGINE_TREES];
	unsigned trees_coming;		/* TREE_CONNECT on their way */
	enum smb_validate validate;
	struct smb_client_reply held;

	/* Credits: free ones, those of the messages on their way, and the next message id. */
	uint32_t credits;
	uint32_t flying;
	uint64_t next_message;
	unsigned pending_count;
	unsigned group_count;
	uint32_t last_id;
	struct smb_pending pending[SMB_CLIENT_REQUESTS];
	struct smb_group groups[SMB_CLIENT_REQUESTS];

	/* The handles nobody waits for any more, to be closed when a credit is free. */
	unsigned closing_count;
	struct smb_handle closing[SMB_CLIENT_REQUESTS];

	/* An ECHO of the engine's own asks for the credits a compound needs. */
	int hungry;

	/* The one answer that waits for smb_client_next. */
	int reported;
	struct smb_client_reply report;

	/* The one frame that is received: its length, then its bytes; whole when all are there. */
	uint8_t length[SMB_LENGTH_SIZE];
	size_t length_have;
	uint8_t *frame;
	size_t frame_room;
	size_t frame_size;
	size_t frame_have;
	int frame_whole;
	int frame_opened;		/* the encryption was looked at; position is set */
	int frame_sealed;
	size_t frame_position;		/* of the next message in it */

	/* The bytes to send are output[output_start .. output_end). */
	uint8_t *output;
	size_t output_room;
	size_t output_start;
	size_t output_end;
};

/* smb-client.c */

/* What a function that queues a request answers first: 0, EAGAIN (not ready) or the errno the connection ended with. */
int smb_engine_ready(const struct smb_client *client);

/*
 * Queues one request: count messages in one frame, all in tree (0 for none).
 * The only place that spends credits, takes a place in the tables and writes
 * to the output; nothing has changed unless it returns 0.  With id NULL the
 * request is the engine's own (count 1): it is not limited by the unsent
 * bytes, and its answer goes to smb_session_own.  Returns 0, EAGAIN, EINVAL
 * (too long for the server) or ENOMEM.  A compound the free credits cannot
 * pay while nothing is on its way makes the engine ask for more with an ECHO
 * (still EAGAIN).
 */
int smb_engine_send(struct smb_client *client, const struct smb_message *messages, size_t count, enum smb_reply_type type, uint32_t tree, uint32_t *id);

/* Ends the connection; the first reason stays. */
void smb_engine_fail(struct smb_client *client, int error, enum smb_failure_reason reason, uint32_t status);

/* The connected tree with that id, or NULL. */
struct smb_tree *smb_engine_tree(struct smb_client *client, uint32_t id);

/* Writes one CANCEL for a request on its way.  It takes no message id and no credit, and has no answer.  Returns 0 or ENOMEM (ENOTCONN when nothing more can be encrypted, which ends the connection). */
int smb_engine_cancel(struct smb_client *client, const struct smb_pending *pending);

/* smb-session.c */

/* Queues NEGOTIATE.  Returns 0 or ENOMEM. */
int smb_session_start(struct smb_client *client);

/* Takes an answer to one of the engine's own requests; ends the connection when it is bad. */
void smb_session_own(struct smb_client *client, const struct smb_pending *pending, const struct smb_header *header, uint8_t *message, size_t size);

/* Fills the reply of a TREE, TREE_END, ECHO or LOGOFF from its answer.  Returns 0 or EPROTO (only this request fails). */
int smb_session_answer(struct smb_client *client, struct smb_group *group, const struct smb_header *header, const uint8_t *message, size_t size);

/* What is left to do after an answer was taken: sends the check of the negotiation when it is wanted and a credit is free. */
void smb_session_poll(struct smb_client *client);

/* smb-path.c */

/* Takes one answer of a request that names a path, or of a listing, into its reply; as smb_file_answer. */
int smb_path_answer(struct smb_client *client, struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size, uint32_t *status);

/* smb-file.c */

/*
 * Takes one answer of a request on files into its reply.  *status is that of
 * the message; what counts as a success (the end of a file, an answer cut to
 * the room asked for) becomes 0.  Returns 0, or EPROTO when a success does
 * not have the form of one.
 */
int smb_file_answer(struct smb_client *client, struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size, uint32_t *status);

/* Puts an open handle on the list of those the engine closes itself. */
void smb_file_drop(struct smb_client *client, const struct smb_handle *handle);

/* Sends the CLOSEs of that list, as far as there are credits. */
void smb_file_poll(struct smb_client *client);

/* The parts of a request on files, for the compounds.  Each writes one body; file_id NULL is "the handle of the message before". */
#define SMB_CREATE_HEAD		56U
#define SMB_SET_HEAD		32U
#define SMB_CLOSE_BODY		24U
void smb_file_create_head(uint8_t *head, uint32_t access, uint32_t attributes, uint32_t disposition, uint32_t options, size_t name_size);
void smb_file_set_head(uint8_t *head, uint8_t type, uint8_t class_, size_t data_size, const uint8_t *file_id);
void smb_file_close_body(uint8_t *body, const uint8_t *file_id);

/* The path as it goes on the wire, allocated, at least 2 bytes long (zeros for ""); *size is that of the name.  Returns 0, EINVAL, ENAMETOOLONG or ENOMEM. */
int smb_file_name(const char *path, uint8_t **name, size_t *size);

/* The 40 bytes of FileBasicInformation for a change; what it does not set is 0, which leaves it. */
void smb_file_basic(uint8_t *data, const struct smb_change *change);

/* Whether a change can be sent.  Returns 0 or EINVAL. */
int smb_file_change_check(const struct smb_change *change);

/* What a name is, from its attributes and, when tagged is set, its reparse tag. */
enum smb_kind smb_file_kind(uint32_t attributes, int tagged, uint32_t tag);

#endif
