/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of a server's shares: the DCE/RPC of the srvsvc interface on its
 * named pipe, as bytes to send and bytes to read.  Nothing here does I/O.
 *
 * Only the bind of the interface and NetrShareEnum at level 1 are written, in
 * version 5.0 of the connection oriented protocol, little endian and without
 * authentication, since the session of SMB has authenticated already (C706
 * chapters 12 and 14, MS-RPCE 2.2.2, MS-SRVS 3.1.4.8).
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libsmbclient/smb-name.h"
#include "userland/base/libsmbclient/smb-rpc.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The common header of a PDU, and that of a request, a response and a fault. */
#define RPC_HEAD		16U
#define RPC_CALL_HEAD		24U

/* The version of the protocol, and the data representation: little endian, ASCII, IEEE. */
#define RPC_VERSION		5U
#define RPC_DATA		0x00000010U

/* The types of a PDU that are used here (C706 12.6.4). */
#define RPC_TYPE_REQUEST	0U
#define RPC_TYPE_RESPONSE	2U
#define RPC_TYPE_FAULT		3U
#define RPC_TYPE_BIND		11U
#define RPC_TYPE_BIND_ACK	12U
#define RPC_TYPE_BIND_NAK	13U

/* The flags of the first and of the last fragment of a PDU. */
#define RPC_FLAG_FIRST		0x01U
#define RPC_FLAG_LAST		0x02U

/* The largest fragment this client sends and takes, and the bytes of a bind. */
#define RPC_FRAGMENT		4280U
#define RPC_BIND_SIZE		72U

/* The call ids of the two requests, and the number of NetrShareEnum (MS-SRVS 3.1.4). */
#define RPC_CALL_BIND		1U
#define RPC_CALL_ENUM		2U
#define RPC_OPNUM_SHARE_ENUM	15U

/* The most bytes and fragments of one answer. */
#define RPC_ANSWER_MAX		(1024U * 1024U)
#define RPC_FRAGMENTS_MAX	1024U

/* The bytes of one result of the contexts of a bind_ack: the result, the reason and a transfer syntax. */
#define RPC_RESULT_SIZE		24U

/* The status of a fault that refuses the caller (nca_s_fault_access_denied). */
#define RPC_STATUS_DENIED	5U

/* The most units of a host's name. */
#define RPC_HOST_UNITS		255U

/* The referents of the pointers of the request: any value but 0. */
#define RPC_REFERENT_HOST	0x00020000U
#define RPC_REFERENT_CONTAINER	0x00020004U
#define RPC_REFERENT_RESUME	0x00020008U

/* The level of the list, and the length the server may answer with: all of it. */
#define RPC_LEVEL		1U
#define RPC_LENGTH_ALL		0xffffffffU

/* The fixed bytes of the stub of NetrShareEnum, besides the units of the server's name. */
#define RPC_ENUM_STUB_FIXED	48U

/* The srvsvc interface 4b324fc8-1670-01d3-1278-5a47bf6ee188, version 3.0, as it goes on the wire. */
static const uint8_t rpc_interface[16] = {
	0xc8, 0x4f, 0x32, 0x4b, 0x70, 0x16, 0xd3, 0x01, 0x12, 0x78, 0x5a, 0x47, 0xbf, 0x6e, 0xe1, 0x88
};

/* The NDR transfer syntax 8a885d04-1ceb-11c9-9fe8-08002b104860, version 2, as it goes on the wire. */
static const uint8_t rpc_transfer[16] = {
	0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11, 0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60
};

/*
 * One answer being collected from the pipe: the fragments taken so far, their
 * bodies joined, and what the whole of them says.  It lives from
 * smb_rpc_answer_open to smb_rpc_answer_close, or until it is cleared.
 */
struct smb_rpc_answer {
	/* The bodies of the fragments, without their headers, one after another. */
	uint8_t *stub;
	size_t size;
	size_t room;

	/* The header of the fragment being taken: what arrived of it, its length once the type is known, and the body still to come. */
	uint8_t head[RPC_CALL_HEAD];
	size_t have;
	size_t head_size;
	size_t left;

	/* The bytes and the fragments announced so far, and what every one of them repeats. */
	size_t total;
	size_t fragments;
	unsigned type;
	uint32_t call;

	/* The last flag of this fragment, the whole answer, and what ended it: error for good, verdict of a whole one. */
	int last;
	int whole;
	int error;
	int verdict;
};

static void rpc_header_write(uint8_t *out, unsigned type, size_t length, uint32_t call);
static void rpc_answer_reset(struct smb_rpc_answer *answer);
static int rpc_answer_fail(struct smb_rpc_answer *answer, int error);
static int rpc_fragment_start(struct smb_rpc_answer *answer);
static int rpc_answer_keep(struct smb_rpc_answer *answer, const uint8_t *bytes, size_t size);
static int rpc_answer_finish(struct smb_rpc_answer *answer);

/*
 * Writes the bind of the srvsvc interface, with NDR as its transfer syntax.
 */
int
smb_rpc_bind(
	uint8_t *out,
	size_t room,
	size_t *size)
{
	uint8_t *body;

	/* The room for the whole PDU. */
	if (room < RPC_BIND_SIZE)
		return EMSGSIZE;

	/* The header. */
	memset(out, 0, RPC_BIND_SIZE);
	rpc_header_write(out, RPC_TYPE_BIND, RPC_BIND_SIZE, RPC_CALL_BIND);

	/* The largest fragments, no association group, and one context. */
	body = out + RPC_HEAD;
	smb_put16(body, (uint16_t)RPC_FRAGMENT);
	smb_put16(body + 2U, (uint16_t)RPC_FRAGMENT);
	body[8] = 1U;

	/* The context 0 offers one transfer syntax for the interface of version 3.0. */
	smb_put16(body + 12U, 0U);
	body[14] = 1U;
	memcpy(body + 16U, rpc_interface, sizeof(rpc_interface));
	smb_put16(body + 32U, 3U);
	smb_put16(body + 34U, 0U);
	memcpy(body + 36U, rpc_transfer, sizeof(rpc_transfer));
	smb_put32(body + 52U, 2U);

	/* Succeeded. */
	*size = RPC_BIND_SIZE;
	return 0;
}

/*
 * Writes NetrShareEnum at level 1 for every share of the host.
 */
int
smb_rpc_share_enum(
	const char *host,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	uint8_t units[RPC_HOST_UNITS * 2U];
	const char *separator;
	uint8_t *stub;
	uint8_t *at;
	size_t host_size;
	size_t count;
	size_t padded;
	size_t length;
	size_t stub_size;
	int error;

	/* A host that names no computer has no list. */
	if (host == NULL || host[0] == '\0')
		return EINVAL;

	/* A separator would put another path in the name of the server. */
	separator = strpbrk(host, "/\\");
	if (separator != NULL)
		return EINVAL;

	/* The host in UTF-16LE; one that is too long is no host either. */
	error = smb_name_text(host, units, sizeof(units), &host_size);
	if (error != 0)
		return EINVAL;

	/* The name "\\host" with its NUL, and the padding to 4 bytes after it. */
	count = 2U + host_size / 2U + 1U;
	padded = (count * 2U + 3U) & ~(size_t)3U;
	stub_size = RPC_ENUM_STUB_FIXED + padded;
	length = RPC_CALL_HEAD + stub_size;
	if (room < length)
		return EMSGSIZE;

	/* The header, then what a request adds: the length of the stub, context 0 and the number of the call. */
	memset(out, 0, length);
	rpc_header_write(out, RPC_TYPE_REQUEST, length, RPC_CALL_ENUM);
	smb_put32(out + RPC_HEAD, (uint32_t)stub_size);
	smb_put16(out + RPC_HEAD + 6U, (uint16_t)RPC_OPNUM_SHARE_ENUM);

	/* The server's name: a unique pointer to a string with its three counts. */
	stub = out + RPC_CALL_HEAD;
	smb_put32(stub, RPC_REFERENT_HOST);
	smb_put32(stub + 4U, (uint32_t)count);
	smb_put32(stub + 8U, 0U);
	smb_put32(stub + 12U, (uint32_t)count);
	smb_put16(stub + 16U, '\\');
	smb_put16(stub + 18U, '\\');
	memcpy(stub + 20U, units, host_size);

	/* The level and the tag of the union, then an empty container of level 1. */
	at = stub + 16U + padded;
	smb_put32(at, RPC_LEVEL);
	smb_put32(at + 4U, RPC_LEVEL);
	smb_put32(at + 8U, RPC_REFERENT_CONTAINER);
	smb_put32(at + 12U, 0U);
	smb_put32(at + 16U, 0U);

	/* All of the list at once, from its start. */
	smb_put32(at + 20U, RPC_LENGTH_ALL);
	smb_put32(at + 24U, RPC_REFERENT_RESUME);
	smb_put32(at + 28U, 0U);

	/* Succeeded. */
	*size = length;
	return 0;
}

/*
 * Makes an answer with nothing in it.
 */
int
smb_rpc_answer_open(
	struct smb_rpc_answer **answer)
{
	struct smb_rpc_answer *made;

	/* The answer itself; its bytes come with the first of the pipe. */
	*answer = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	rpc_answer_reset(made);

	/* Succeeded. */
	*answer = made;
	return 0;
}

/*
 * Empties an answer, so that it can collect the next one.
 */
void
smb_rpc_answer_clear(
	struct smb_rpc_answer *answer)
{
	/* What it holds goes, and it begins again. */
	free(answer->stub);
	rpc_answer_reset(answer);
}

/*
 * Frees an answer.  NULL is allowed.
 */
void
smb_rpc_answer_close(
	struct smb_rpc_answer *answer)
{
	/* Nothing to free. */
	if (answer == NULL)
		return;

	/* Its bytes, then itself. */
	free(answer->stub);
	free(answer);
}

/*
 * Adds bytes read from the pipe to an answer.
 *
 * The bytes may end anywhere, and may hold more than one fragment.
 */
int
smb_rpc_answer_add(
	struct smb_rpc_answer *answer,
	const uint8_t *bytes,
	size_t size)
{
	size_t at;
	size_t piece;
	int error;

	/* A broken answer stays broken. */
	if (answer->error != 0)
		return answer->error;

	/* Takes one fragment after another, until the bytes or the answer end. */
	at = 0;
	while (!answer->whole) {
		/* The header: its first bytes tell the type, and with it its length. */
		if (answer->have < answer->head_size) {
			if (at == size)
				break;
			piece = answer->head_size - answer->have;
			if (piece > size - at)
				piece = size - at;
			memcpy(answer->head + answer->have, bytes + at, piece);
			answer->have += piece;
			at += piece;

			/* The common header is there; it is checked once. */
			if (answer->have == RPC_HEAD && answer->head_size == RPC_HEAD) {
				error = rpc_fragment_start(answer);
				if (error != 0)
					return rpc_answer_fail(answer, error);
			}
			continue;
		}

		/* The body, as much of it as has arrived. */
		piece = answer->left;
		if (piece > size - at)
			piece = size - at;
		if (piece != 0) {
			error = rpc_answer_keep(answer, bytes + at, piece);
			if (error != 0)
				return rpc_answer_fail(answer, error);
		}
		at += piece;
		answer->left -= piece;

		/* The rest of the body comes with the next read. */
		if (answer->left != 0)
			break;

		/* The next fragment has a header of its own. */
		answer->have = 0;
		answer->head_size = RPC_HEAD;

		/* The last fragment makes the answer whole. */
		if (answer->last) {
			error = rpc_answer_finish(answer);
			if (error != 0)
				return rpc_answer_fail(answer, error);
		}
	}

	/* More of the pipe is wanted. */
	if (!answer->whole)
		return EAGAIN;

	/* Nothing belongs after the end of the answer. */
	if (at != size)
		return rpc_answer_fail(answer, EPROTO);

	/* Succeeded, or the call was refused. */
	return answer->verdict;
}

/*
 * Checks that the server accepted the bind.
 */
int
smb_rpc_bind_check(
	const struct smb_rpc_answer *answer)
{
	size_t address;
	size_t at;
	unsigned result;

	/* Only a whole answer to the bind. */
	if (answer->error != 0 || !answer->whole)
		return EPROTO;
	if (answer->call != RPC_CALL_BIND)
		return EPROTO;

	/* A server that refuses the whole bind says so with a bind_nak. */
	if (answer->type == RPC_TYPE_BIND_NAK)
		return EOPNOTSUPP;
	if (answer->type != RPC_TYPE_BIND_ACK)
		return EPROTO;

	/* The secondary address after the sizes and the association group. */
	if (answer->size < 10U)
		return EPROTO;
	address = smb_get16(answer->stub + 8U);

	/* The results begin at a multiple of 4 from the start of the PDU, whose header is one of 16 bytes. */
	at = (10U + address + 3U) & ~(size_t)3U;
	if (answer->size < at + 4U + RPC_RESULT_SIZE)
		return EPROTO;

	/* The one context that was offered has its result. */
	if (answer->stub[at] == 0)
		return EPROTO;

	/* A result other than acceptance leaves nothing to call. */
	result = smb_get16(answer->stub + at + 4U);
	if (result != 0)
		return EOPNOTSUPP;

	/* Succeeded. */
	return 0;
}

/* Writes the common header of a PDU of length bytes, one fragment, first and last. */
static void
rpc_header_write(
	uint8_t *out,
	unsigned type,
	size_t length,
	uint32_t call)
{
	/* The version, the type, the flags and the data representation. */
	out[0] = (uint8_t)RPC_VERSION;
	out[1] = 0U;
	out[2] = (uint8_t)type;
	out[3] = (uint8_t)(RPC_FLAG_FIRST | RPC_FLAG_LAST);
	smb_put32(out + 4U, RPC_DATA);

	/* The lengths of the fragment and of no authentication, and the call. */
	smb_put16(out + 8U, (uint16_t)length);
	smb_put16(out + 10U, 0U);
	smb_put32(out + 12U, call);
}

/* Puts an answer in the state of a new one; its bytes must have been freed. */
static void
rpc_answer_reset(
	struct smb_rpc_answer *answer)
{
	/* Everything empty, and a header of the common length to come first. */
	memset(answer, 0, sizeof(*answer));
	answer->head_size = RPC_HEAD;
}

/* Ends an answer for good with an error. */
static int
rpc_answer_fail(
	struct smb_rpc_answer *answer,
	int error)
{
	/* Every later add says the same. */
	answer->error = error;
	return error;
}

/* Checks the common header of a fragment, and takes what it says of the fragment and of the answer. */
static int
rpc_fragment_start(
	struct smb_rpc_answer *answer)
{
	const uint8_t *head;
	uint32_t data;
	uint32_t call;
	unsigned type;
	unsigned flags;
	size_t length;
	size_t authentication;

	/* The version 5.0 and the data representation this client reads. */
	head = answer->head;
	if (head[0] != RPC_VERSION || head[1] != 0)
		return EPROTO;
	data = smb_get32(head + 4U);
	if (data != RPC_DATA)
		return EPROTO;

	/* No authentication was asked for, so none may come. */
	authentication = smb_get16(head + 10U);
	if (authentication != 0)
		return EPROTO;

	/* A response and a fault have 8 more bytes of header, which the fragment must hold. */
	type = head[2];
	answer->head_size = RPC_HEAD;
	if (type == RPC_TYPE_RESPONSE || type == RPC_TYPE_FAULT)
		answer->head_size = RPC_CALL_HEAD;
	length = smb_get16(head + 8U);
	if (length < answer->head_size)
		return EPROTO;

	/* The first fragment has the first flag and tells the type and the call; the others repeat them. */
	flags = head[3];
	call = smb_get32(head + 12U);
	if (answer->fragments == 0) {
		if ((flags & RPC_FLAG_FIRST) == 0)
			return EPROTO;
		answer->type = type;
		answer->call = call;
	} else if ((flags & RPC_FLAG_FIRST) != 0) {
		/* A second first fragment. */
		return EPROTO;
	} else if (type != answer->type || call != answer->call) {
		/* A fragment of something else. */
		return EPROTO;
	}

	/* The answer stays within its limits, told before any room is made for it. */
	answer->fragments++;
	if (answer->fragments > RPC_FRAGMENTS_MAX)
		return EPROTO;
	answer->total += length;
	if (answer->total > RPC_ANSWER_MAX)
		return EPROTO;

	/* The body to take, and whether it is the last. */
	answer->left = length - answer->head_size;
	answer->last = 0;
	if ((flags & RPC_FLAG_LAST) != 0)
		answer->last = 1;

	/* Succeeded. */
	return 0;
}

/* Keeps bytes of a body; the room grows to twice what has arrived, never to what was announced. */
static int
rpc_answer_keep(
	struct smb_rpc_answer *answer,
	const uint8_t *bytes,
	size_t size)
{
	uint8_t *grown;
	size_t needed;

	/* Makes the room. */
	needed = answer->size + size;
	if (needed > answer->room) {
		grown = realloc(answer->stub, needed * 2U);
		if (grown == NULL)
			return ENOMEM;
		answer->stub = grown;
		answer->room = needed * 2U;
	}

	/* Adds the bytes. */
	memcpy(answer->stub + answer->size, bytes, size);
	answer->size = needed;

	/* Succeeded. */
	return 0;
}

/* Judges a whole answer: a fault refuses or fails the call. */
static int
rpc_answer_finish(
	struct smb_rpc_answer *answer)
{
	uint32_t status;

	/* The answer is whole. */
	answer->whole = 1;
	answer->verdict = 0;
	if (answer->type != RPC_TYPE_FAULT)
		return 0;

	/* The status of a fault follows its header. */
	if (answer->size < 4U)
		return EPROTO;
	status = smb_get32(answer->stub);
	answer->verdict = EIO;
	if (status == RPC_STATUS_DENIED)
		answer->verdict = EACCES;

	/* Succeeded: the verdict is what smb_rpc_answer_add reports. */
	return 0;
}
