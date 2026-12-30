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
#define RPC_TYPE_BIND		11U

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

static void rpc_header_write(uint8_t *out, unsigned type, size_t length, uint32_t call);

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
