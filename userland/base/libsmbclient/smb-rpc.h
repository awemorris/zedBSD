/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of a server's shares, as DCE/RPC on the named pipe "srvsvc"
 * (MS-SRVS NetrShareEnum).  This codec is apart from the engine and does no
 * I/O: it writes the bytes of the two requests and reads the bytes of their
 * answers.
 *
 * The caller connects the share "IPC$", opens "srvsvc" for reading and
 * writing, sends the bind with smb_client_transact, gives what comes to
 * smb_rpc_answer_add (reading more of the pipe while it answers EAGAIN),
 * checks it with smb_rpc_bind_check, does the same with the list of shares
 * and takes them with smb_rpc_share.
 */

#ifndef LIBSMBCLIENT_SMB_RPC_H
#define LIBSMBCLIENT_SMB_RPC_H

#include <stddef.h>
#include <stdint.h>

struct smb_rpc_answer;			/* collects the fragments of one answer */

/* The bind of the srvsvc interface.  Returns 0 or EMSGSIZE. */
int smb_rpc_bind(uint8_t *out, size_t room, size_t *size);

/* NetrShareEnum at level 1, for every share.  Returns 0, EINVAL or EMSGSIZE. */
int smb_rpc_share_enum(const char *host, uint8_t *out, size_t room, size_t *size);

int smb_rpc_answer_open(struct smb_rpc_answer **answer);

/* Empties the answer for the next one. */
void smb_rpc_answer_clear(struct smb_rpc_answer *answer);

void smb_rpc_answer_close(struct smb_rpc_answer *answer);

/* Adds bytes read from the pipe.  Returns 0 when the answer is whole, EAGAIN when more must be read, EPROTO, EACCES (a fault that refuses), EIO (another fault) or ENOMEM. */
int smb_rpc_answer_add(struct smb_rpc_answer *answer, const uint8_t *bytes, size_t size);

/* Checks a whole answer to the bind.  Returns 0, EPROTO or EOPNOTSUPP. */
int smb_rpc_bind_check(const struct smb_rpc_answer *answer);

struct smb_rpc_share {
	char name[256];
	char comment[512];		/* cut at a character when it is longer */
	uint32_t type;			/* 0 disk, 1 printer, 2 device, 3 pipe */
	int hidden;			/* the special bit, or a name that ends in "$" */
};

/* Gives the share index of a whole answer.  Returns 0, ENOENT past the last, EPROTO, EACCES when the call was refused, or EIO when it failed otherwise. */
int smb_rpc_share(const struct smb_rpc_answer *answer, size_t index, struct smb_rpc_share *share);

#endif
