/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One SMB connection over a link (link.h): the SMB client engine
 * (userland/base/libsmbclient) with the keepalive, the reason the
 * connection ended, and the matching of each answer to the request that
 * asked for it.  It knows nothing of files.
 *
 * The thread that opens calls rf_smb_ready, which waits for the sign-in.
 * After that a caller takes the lock, makes a struct rf_smb_ask, queues a
 * request on the SMB client with it, and waits for the answer.  When the
 * client says EAGAIN the caller waits with rf_smb_again and tries once more.
 */

#ifndef REMOTEFILES_SMB_LINK_H
#define REMOTEFILES_SMB_LINK_H

#include <stddef.h>
#include <stdint.h>

#include "userland/base/libsmbclient/smb-client.h"
#include "userland/desktop/remotefiles/link.h"

struct rf_smb;

/*
 * One request.  On the heap: the maker's struct starts with it.  A caller
 * that gives a request up leaves it; only a tree stays, because the server
 * still answers it.
 */
struct rf_smb_ask {
	struct rf_wait wait;
	uint32_t id;
	int queued;
	int left;		/* the caller is gone, and the answer still comes (a tree) */
	int tree;		/* the request is a tree's: smb_client_abandon cannot give it up */
	/* On the link's thread with the lock held; copies what it needs.  Its value is what the caller's wait gives. */
	int (*reply)(struct rf_smb_ask *ask, const struct smb_client_reply *reply);
	void (*release)(struct rf_smb_ask *ask);	/* frees what the maker put behind it; may be NULL */
	struct rf_smb *smb;
	struct rf_smb_ask *next;
};

int rf_smb_open(int descriptor, const struct smb_client_options *options, struct rf_smb **smb);	/* takes the descriptor, also when it fails */
int rf_smb_ready(struct rf_smb *smb, struct rf_call *call);	/* waits for the sign-in; why it failed is in call->detail */
void rf_smb_stop(struct rf_smb *smb);
void rf_smb_close(struct rf_smb *smb);
int rf_smb_state(struct rf_smb *smb);
void rf_smb_lock(struct rf_smb *smb);
void rf_smb_unlock(struct rf_smb *smb);
struct smb_client *rf_smb_client(struct rf_smb *smb);		/* with the lock held */

/* All with the lock held. */
int rf_smb_ask_new(struct rf_smb *smb, size_t size, int (*reply)(struct rf_smb_ask *, const struct smb_client_reply *), struct rf_smb_ask **ask);	/* zeroed; size of the maker's struct */
int rf_smb_again(struct rf_smb *smb, struct rf_call *call);	/* after EAGAIN: waits until something was sent or answered */
void rf_smb_ask_queued(struct rf_smb_ask *ask);			/* after smb_client_* gave ask->id */
int rf_smb_ask_wait(struct rf_smb_ask *ask, struct rf_call *call);
void rf_smb_ask_leave(struct rf_smb_ask *ask);			/* the caller is done with it, answered or not */
void rf_smb_drop(struct rf_smb *smb, const struct smb_handle *handle);	/* closes a handle without waiting; sent when there is room */

#endif
