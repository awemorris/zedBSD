/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's store process: the clients' socket, the users' files and the
 * machine key.  The clients speak the protocol of protocol.h.  The users'
 * states are kept by state.c, and each request is carried out by ops.c.
 */

#ifndef ACCOUNTD_STORE_H
#define ACCOUNTD_STORE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The most clients served at once, in all and of one user. */
#define AC_CONNECTIONS_MAX	64U
#define AC_CONNECTIONS_USER_MAX	16U

/* The most bytes of answers that wait for a client to take them. */
#define AC_OUTPUT_MAX		(256U * 1024U)

/* The most requests of one client that wait for their answers. */
#define AC_WAITING_MAX		64U

/* How long an incomplete frame may wait for its remaining bytes, in milliseconds. */
#ifndef AC_FRAME_MS
#define AC_FRAME_MS		30000
#endif

struct ac_live;
struct ac_jobs;

/*
 * One client: its socket, who is at its other end, the frame being received
 * and the answers it has not taken yet.  The slot is free while descriptor is
 * -1.  input and output hold secrets, and are wiped as they are used up and
 * when the client is closed.
 */
struct ac_connection {
	int descriptor;
	uid_t uid;			/* the peer's, taken when it connected */
	unsigned char *input;		/* ACP_FRAME_MAX bytes */
	size_t have;			/* the bytes of the frame in input */
	int64_t frame_started;		/* monotonic ms of the first byte of the current frame */
	unsigned char *output;		/* AC_OUTPUT_MAX bytes, or NULL while nothing has waited */
	size_t queued;			/* the bytes of output still to be sent, at its start */
	uint32_t waiting[AC_WAITING_MAX];	/* the requests whose answers are still to come */
	size_t waiting_count;
	int listed;			/* the client has asked for a list */
	int told;			/* a CHANGED has been sent since that list */
	int broken;			/* to be closed once the current events are handled */
};

/*
 * The store's side of the daemon: the descriptors it keeps, its clients and
 * the states of the users it serves.
 */
struct ac_store {
	int listener;
	int channel;
	int users;
	const unsigned char *key;
	struct ac_connection connections[AC_CONNECTIONS_MAX];
	struct ac_live *lives;		/* one for each user being served (state.h) */
	struct ac_jobs *jobs;		/* running and queued worker jobs (refresh.c) */
	uint64_t serial;		/* the last serial given to a token */
	uint64_t live_generation;	/* increased each time a user's state is loaded */
};

/*
 * Serves the clients of the listening socket until the process is told to
 * end or the starting process's life pipe closes.  channel leads to the parent
 * of the network workers, users is the directory of the users' files,
 * parent_life is the read end of the starting process's life pipe (-1: none),
 * and key the 32 bytes of the machine key, which the caller keeps while the
 * store runs.
 */
void ac_store_run(int listener, int channel, int users, int parent_life, const unsigned char *key);

/* Sends a whole frame to a client, or keeps what it does not take yet; a client that takes too little is marked broken. */
void ac_connection_send(struct ac_connection *connection, const void *frame, size_t length);

/* Notes a request whose answer is to come: 0, or EBUSY when AC_WAITING_MAX wait already. */
int ac_connection_wait(struct ac_connection *connection, uint32_t request);

/* Forgets a waiting request: 1 when it was waiting, else 0. */
int ac_connection_done(struct ac_connection *connection, uint32_t request);

#ifdef __cplusplus
}
#endif

#endif
