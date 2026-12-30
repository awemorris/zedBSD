/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One SFTP session: the SSH engine (userland/base/ssh) with the sftp
 * subsystem and the SFTP client, carried by a link (link.h).  It knows
 * nothing of files; it signs in step by step and matches each answer to the
 * request that asked for it.
 *
 * The thread that opens calls rf_sftp_next until it says RF_SFTP_READY,
 * answering what it is asked.  After that a caller takes the link's lock,
 * waits for room, makes a struct rf_sftp_ask, queues a request on the SFTP
 * client with it and waits for the answer.
 */

#ifndef REMOTEFILES_SFTP_SESSION_H
#define REMOTEFILES_SFTP_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "userland/base/ssh/sftp-client.h"
#include "userland/base/ssh/ssh-client-engine.h"
#include "userland/desktop/remotefiles/link.h"

/* The longest host key blob kept for the caller. */
#define RF_SFTP_KEY_MAX		256U

struct rf_sftp;

/*
 * One request.  On the heap: a caller that gives up leaves it, and it is freed
 * when its answer comes or the session closes.
 */
struct rf_sftp_ask {
	struct rf_wait wait;
	uint32_t id;
	int left;		/* the caller is gone: reply only cleans up after the server's answer */
	/* On the link's thread with the lock held; copies what it needs.  Its value is what the caller's wait gives. */
	int (*reply)(struct rf_sftp_ask *ask, const struct sftp_client_reply *reply);
	void (*release)(struct rf_sftp_ask *ask);	/* frees what the maker put behind it; may be NULL */
	struct rf_sftp *sftp;
	struct rf_sftp_ask *next;
};

/* What the session signs in with. */
struct rf_sftp_options {
	const char *user;
	const struct ssh_engine_identity *identities;
	unsigned identity_count;
	int pubkey;
	int password;
};

/* What the sign-in waits for. */
enum rf_sftp_event {
	RF_SFTP_NOTHING,
	RF_SFTP_HOST_KEY,	/* key and key_size */
	RF_SFTP_PASSWORD,	/* tries */
	RF_SFTP_PASSPHRASE,	/* identity, tries */
	RF_SFTP_READY		/* the server told its version */
};

/* One step of the sign-in, copied out of the engine's event. */
struct rf_sftp_event_told {
	enum rf_sftp_event event;
	uint8_t key[RF_SFTP_KEY_MAX];
	size_t key_size;	/* 0 when the key is longer than the buffer */
	unsigned tries;
	unsigned identity;
};

int rf_sftp_open(int descriptor, const struct rf_sftp_options *options, struct rf_sftp **sftp);	/* takes the descriptor */
void rf_sftp_stop(struct rf_sftp *sftp);
void rf_sftp_close(struct rf_sftp *sftp);
int rf_sftp_state(struct rf_sftp *sftp);
struct rf_link *rf_sftp_link(struct rf_sftp *sftp);
struct sftp_client *rf_sftp_client(struct rf_sftp *sftp);	/* to queue requests, with the link's lock held */

/*
 * The sign-in, from the thread that opens, without the lock.  When the
 * connection ends first, rf_sftp_next says why: EPERM (detail starts
 * "password: " or "method: "), EPROTONOSUPPORT, EOPNOTSUPP (no sftp
 * subsystem), ETIMEDOUT or ENOTCONN, with the reason in call->detail.
 */
int rf_sftp_next(struct rf_sftp *sftp, struct rf_call *call, struct rf_sftp_event_told *told);
int rf_sftp_host_answer(struct rf_sftp *sftp, int accept);
int rf_sftp_password(struct rf_sftp *sftp, const char *password);
int rf_sftp_passphrase(struct rf_sftp *sftp, unsigned identity, const char *passphrase);

/* Requests, with the link's lock held. */
int rf_sftp_ask_new(struct rf_sftp *sftp, size_t size, int (*reply)(struct rf_sftp_ask *, const struct sftp_client_reply *), struct rf_sftp_ask **ask);	/* size of the maker's struct, which starts with struct rf_sftp_ask; zeroed */
int rf_sftp_room(struct rf_sftp *sftp, struct rf_call *call);	/* waits until one more request may be queued */
void rf_sftp_ask_queued(struct rf_sftp_ask *ask);	/* after sftp_client_* gave ask->id */
int rf_sftp_ask_wait(struct rf_sftp_ask *ask, struct rf_call *call);
void rf_sftp_ask_leave(struct rf_sftp_ask *ask);	/* the caller is done with it, answered or not */

#endif
