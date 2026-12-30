/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The session of an SMB connection: NEGOTIATE, the two SESSION_SETUPs with
 * NTLMv2 inside SPNEGO, the keys of the session, the trees, the check of the
 * negotiation, ECHO and LOGOFF (MS-SMB2 3.2.4.2, 3.2.5.2, 3.2.5.3, 3.2.5.5).
 * Every answer is checked in full before anything of it is kept.
 *
 * With 3.0 and 3.0.2, and with 2.1 when 3.x was offered, the NEGOTIATE was
 * not protected: the first tree is followed by a signed VALIDATE_NEGOTIATE_INFO
 * whose answer must repeat it, and the tree is not reported before that.
 *
 * A session without keys (anonymous, or let in as a guest) signs and
 * encrypts nothing and checks no signature; a guest is refused unless it was
 * asked for, so that a password is never silently turned into a guest.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libcrypto/cryc.h"
#include "userland/base/libntlm/ntlm.h"
#include "userland/base/libntlm/spnego.h"
#include "userland/base/libsmbclient/smb-client-private.h"
#include "userland/base/libsmbclient/smb-name.h"

/* The room of the NTLM NEGOTIATE wrapped in SPNEGO. */
#define INIT_ROOM		128U

/* The room of a NEGOTIATE body: the fixed part, the dialects and the contexts with the longest host. */
#define NEGOTIATE_ROOM		1200U

/* The most bytes of a security blob, and the most negotiate contexts, a server may give. */
#define BLOB_MAX		16384U
#define CONTEXTS_MAX		32U

/* The capabilities of NEGOTIATE (2.2.3): requests of several credits, and encryption. */
#define CAPABILITY_LARGE_MTU	0x00000004U
#define CAPABILITY_ENCRYPTION	0x00000040U

/* The security modes. */
#define SIGNING_ENABLED		0x0001U
#define SIGNING_REQUIRED	0x0002U

/* The negotiate contexts of 3.1.1 (2.2.3.1), and SHA-512 among the hashes. */
#define CONTEXT_PREAUTH		0x0001U
#define CONTEXT_ENCRYPTION	0x0002U
#define CONTEXT_NETNAME		0x0005U
#define CONTEXT_SIGNING		0x0008U
#define HASH_SHA512		0x0001U

/* The flags of the answer of a SESSION_SETUP (2.2.6). */
#define SESSION_IS_GUEST	0x0001U
#define SESSION_IS_NULL		0x0002U
#define SESSION_ENCRYPT_DATA	0x0004U

/* The longest name of a share, in bytes of UTF-8. */
#define SHARE_MAX		255U

/* The path of a tree, "\\host\share": its bytes of UTF-8 and of UTF-16. */
#define TREE_PATH_TEXT		(2U + 255U + 1U + SHARE_MAX + 1U)
#define TREE_PATH_ROOM		(2U * TREE_PATH_TEXT)

/* The share types and flags of the answer of a TREE_CONNECT (2.2.10). */
#define SHARE_TYPE_DISK		0x01U
#define SHARE_TYPE_PIPE		0x02U
#define SHARE_TYPE_PRINT	0x03U
#define SHAREFLAG_ENCRYPT_DATA	0x00008000U
#define SHARE_CAP_DFS		0x00000008U

/* The check of the negotiation (2.2.31.4): its code, the bytes of its answer and of its request without the dialects. */
#define FSCTL_VALIDATE		0x00140204U
#define VALIDATE_OUTPUT		24U
#define VALIDATE_INPUT_FIXED	24U

/* The fixed part of an IOCTL request (2.2.31), and the flag of a file system control. */
#define IOCTL_FIXED		56U
#define IOCTL_IS_FSCTL		0x00000001U

/* The fixed part of a SESSION_SETUP request, and where its blob starts in the message. */
#define SETUP_FIXED		24U
#define SETUP_BLOB_AT		(SMB_HEADER_SIZE + SETUP_FIXED)

static size_t negotiate_write(struct smb_client *client, uint8_t *body);
static size_t context_put(uint8_t *body, size_t at, uint16_t type, const uint8_t *data, size_t size);
static void send_own(struct smb_client *client, const struct smb_message *message);
static void protocol_fail(struct smb_client *client);
static void status_fail(struct smb_client *client, uint32_t status);
static void negotiate_take(struct smb_client *client, const struct smb_header *header, const uint8_t *message, size_t size);
static int contexts_read(struct smb_client *client, const uint8_t *message, size_t size, uint16_t count, uint32_t offset);
static void setup_send(struct smb_client *client, const uint8_t *blob, size_t blob_size);
static int setup_read(const uint8_t *message, size_t size, uint16_t *flags, const uint8_t **blob, size_t *blob_size);
static void challenge_take(struct smb_client *client, const struct smb_header *header, const uint8_t *message, size_t size);
static void authenticate_send(struct smb_client *client, const uint8_t *token, size_t token_size, uint8_t *work);
static void login_take(struct smb_client *client, const struct smb_header *header, uint8_t *message, size_t size);
static void keys_take(struct smb_client *client, const struct smb_header *header, uint8_t *message, size_t size,
    const uint8_t *blob, size_t blob_size);
static size_t dialects_put(const struct smb_client *client, uint8_t *out);
static int tree_answer(struct smb_client *client, struct smb_group *group, const struct smb_header *header,
    const uint8_t *message, size_t size);
static void tree_forget(struct smb_client *client, uint32_t id);
static void validate_send(struct smb_client *client);
static void validate_take(struct smb_client *client, const struct smb_header *header, const uint8_t *message, size_t size);
static int validate_check(const struct smb_client *client, const uint8_t *message, size_t size);

/*
 * Queues NEGOTIATE with every dialect of the range and, for 3.1.1, its
 * contexts.
 */
int
smb_session_start(
	struct smb_client *client)
{
	uint8_t body[NEGOTIATE_ROOM];
	struct smb_message message;
	size_t size;
	int error;

	/* Writes the request; 3.1.1 starts the hash over the negotiation. */
	size = negotiate_write(client, body);
	if (client->dialect_max == SMB_DIALECT_311)
		client->hashing = 1;

	/* Queues it on the one credit a connection starts with. */
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_NEGOTIATE;
	message.head = body;
	message.head_size = size;
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_READY, 0U, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes an answer to one of the engine's own requests, in the order of the
 * login.
 */
void
smb_session_own(
	struct smb_client *client,
	const struct smb_pending *pending,
	const struct smb_header *header,
	uint8_t *message,
	size_t size)
{
	/* The CLOSE of a handle nobody waits for: whatever it says, the handle is done with. */
	if (pending->command == SMB_COMMAND_CLOSE)
		return;

	/* The answer of NEGOTIATE. */
	if (pending->command == SMB_COMMAND_NEGOTIATE && client->state == SMB_STATE_NEGOTIATE) {
		negotiate_take(client, header, message, size);
		return;
	}

	/* The CHALLENGE. */
	if (pending->command == SMB_COMMAND_SESSION_SETUP && client->state == SMB_STATE_CHALLENGE) {
		challenge_take(client, header, message, size);
		return;
	}

	/* The end of the login. */
	if (pending->command == SMB_COMMAND_SESSION_SETUP && client->state == SMB_STATE_LOGIN) {
		login_take(client, header, message, size);
		return;
	}

	/* The ECHO that asked for credits: a server that still gives too few for a compound is of no use. */
	if (pending->command == SMB_COMMAND_ECHO) {
		client->hungry = 0;
		if (client->state == SMB_STATE_READY && client->credits + client->flying < SMB_ENGINE_PARTS)
			protocol_fail(client);
		return;
	}

	/* The check of the negotiation, also when a LOGOFF was queued after it. */
	if (pending->command == SMB_COMMAND_IOCTL && client->validate == SMB_VALIDATE_SENT) {
		validate_take(client, header, message, size);
		return;
	}

	/* The engine asked nothing else. */
	protocol_fail(client);
}

/*
 * Fills the reply of a request of the session from its answer.
 */
int
smb_session_answer(
	struct smb_client *client,
	struct smb_group *group,
	const struct smb_header *header,
	const uint8_t *message,
	size_t size)
{
	const uint8_t *body;
	int error;

	/* A tree has more to keep than a status. */
	if (group->reply.type == SMB_REPLY_TREE) {
		error = tree_answer(client, group, header, message, size);
		return error;
	}

	/* A tree being left is gone, whatever the server answers. */
	if (group->reply.type == SMB_REPLY_TREE_END)
		tree_forget(client, group->tree);

	/* Nothing of the other answers is kept; only the form of a success is checked. */
	if (header->status == 0U) {
		error = smb_wire_body(message, size, 4U, 4U, &body);
		if (error != 0)
			return EPROTO;
	}

	/* Succeeded. */
	return 0;
}

/*
 * What is left to do after an answer was taken: the check of the negotiation
 * is sent when a tree waits for it and a credit is free.
 */
void
smb_session_poll(
	struct smb_client *client)
{
	/* Only a ready session has a tree waiting for it. */
	if (client->validate != SMB_VALIDATE_WANTED || client->state != SMB_STATE_READY)
		return;

	/* Without a credit it waits for the next answer. */
	if (client->credits == 0U)
		return;

	validate_send(client);
}

/*
 * Queues TREE_CONNECT to a share of the host.
 */
int
smb_client_tree(
	struct smb_client *client,
	const char *share,
	uint32_t *id)
{
	char text[TREE_PATH_TEXT];
	uint8_t path[TREE_PATH_ROOM];
	uint8_t body[8];
	struct smb_message message;
	const char *separator;
	size_t path_size;
	size_t length;
	unsigned used;
	unsigned index;
	int error;

	/* The caller gives a share and takes the id. */
	if (share == NULL || id == NULL)
		return EINVAL;

	/* Only a ready connection takes requests. */
	error = smb_engine_ready(client);
	if (error != 0)
		return error;

	/* A share's name is 1 to 255 bytes and no path. */
	length = strlen(share);
	separator = strpbrk(share, "/\\");
	if (length == 0U || length > SHARE_MAX || separator != NULL)
		return EINVAL;

	/* The path "\\host\share", which must be UTF-8. */
	memcpy(text, "\\\\", 2U);
	memcpy(text + 2U, client->host, strlen(client->host));
	path_size = 2U + strlen(client->host);
	text[path_size] = '\\';
	memcpy(text + path_size + 1U, share, length + 1U);
	error = smb_name_text(text, path, sizeof(path), &path_size);
	if (error != 0)
		return error;

	/* While the negotiation is not checked, trees go one at a time. */
	if ((client->trees_coming != 0U && client->validate != SMB_VALIDATE_NONE) ||
	    client->validate == SMB_VALIDATE_WANTED || client->validate == SMB_VALIDATE_SENT)
		return EAGAIN;

	/* A place in the table for it, besides the trees on their way. */
	used = client->trees_coming;
	for (index = 0U; index < SMB_ENGINE_TREES; index++) {
		if (client->trees[index].used)
			used++;
	}

	/* The table has no room for one more. */
	if (used >= SMB_ENGINE_TREES)
		return ENOMEM;

	/* The request (2.2.9): the path follows the fixed part. */
	memset(body, 0, sizeof(body));
	smb_put16(body, 9U);
	smb_put16(body + 4, (uint16_t)(SMB_HEADER_SIZE + sizeof(body)));
	smb_put16(body + 6, (uint16_t)path_size);
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_TREE_CONNECT;
	message.head = body;
	message.head_size = sizeof(body);
	message.tail = path;
	message.tail_size = path_size;
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_TREE, 0U, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	client->trees_coming++;
	return 0;
}

/*
 * Queues TREE_DISCONNECT; the tree takes no more requests.
 */
int
smb_client_tree_end(
	struct smb_client *client,
	uint32_t tree,
	uint32_t *id)
{
	static const uint8_t body[4] = { 4U, 0U, 0U, 0U };
	struct smb_message message;
	struct smb_tree *connected;
	int error;

	/* The caller takes the id. */
	if (id == NULL)
		return EINVAL;

	/* Only a ready connection takes requests. */
	error = smb_engine_ready(client);
	if (error != 0)
		return error;

	/* A tree that is connected and not already being left. */
	connected = smb_engine_tree(client, tree);
	if (connected == NULL)
		return EINVAL;

	/* The request is sent in the tree, encrypted when the tree asks. */
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_TREE_DISCONNECT;
	message.head = body;
	message.head_size = sizeof(body);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_TREE_END, tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	connected->leaving = 1;
	return 0;
}

/*
 * Queues LOGOFF; after its answer the connection ends.
 */
int
smb_client_logoff(
	struct smb_client *client,
	uint32_t *id)
{
	static const uint8_t body[4] = { 4U, 0U, 0U, 0U };
	struct smb_message message;
	int error;

	/* The caller takes the id. */
	if (id == NULL)
		return EINVAL;

	/* A request of a fixed body in no tree. */
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_LOGOFF;
	message.head = body;
	message.head_size = sizeof(body);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_LOGOFF, 0U, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	client->state = SMB_STATE_LEAVING;
	return 0;
}

/*
 * Queues an ECHO.
 */
int
smb_client_echo(
	struct smb_client *client,
	uint32_t *id)
{
	static const uint8_t body[4] = { 4U, 0U, 0U, 0U };
	struct smb_message message;
	int error;

	/* The caller needs the id to know its answer. */
	if (id == NULL)
		return EINVAL;

	/* A request of a fixed body in no tree. */
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_ECHO;
	message.head = body;
	message.head_size = sizeof(body);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_ECHO, 0U, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes the body of NEGOTIATE (2.2.3) and keeps what it says, for its check. */
static size_t
negotiate_write(
	struct smb_client *client,
	uint8_t *body)
{
	uint8_t data[2U * SMB_NAME_PART_UNITS + 2U];
	size_t host_size;
	size_t count;
	size_t at;
	int error;

	/* A guest or anonymous login cannot require signing. */
	client->mode = SIGNING_REQUIRED;
	if ((client->flags & (SMB_CLIENT_ANONYMOUS | SMB_CLIENT_GUEST)) != 0U)
		client->mode = SIGNING_ENABLED;

	/* Only 3.x has capabilities the client offers. */
	client->capabilities = 0U;
	if (client->dialect_max >= SMB_DIALECT_300)
		client->capabilities = CAPABILITY_LARGE_MTU | CAPABILITY_ENCRYPTION;

	/* The dialects of the range, oldest first. */
	memset(body, 0, NEGOTIATE_ROOM);
	count = dialects_put(client, body + 36U);

	/* The fixed part. */
	smb_put16(body, 36U);
	smb_put16(body + 2, (uint16_t)count);
	smb_put16(body + 4, client->mode);
	smb_put32(body + 8, client->capabilities);
	memcpy(body + 12, client->guid, sizeof(client->guid));
	at = 36U + 2U * count;

	/* Only 3.1.1 has contexts. */
	if (client->dialect_max != SMB_DIALECT_311)
		return at;

	/* The contexts of 3.1.1, each on a multiple of 8. */
	at = (at + 7U) & ~(size_t)7U;
	smb_put32(body + 28, (uint32_t)(SMB_HEADER_SIZE + at));
	smb_put16(body + 32, 4U);

	/* The hash over the negotiation: SHA-512 with a salt. */
	smb_put16(data, 1U);
	smb_put16(data + 2, (uint16_t)sizeof(client->salt));
	smb_put16(data + 4, HASH_SHA512);
	memcpy(data + 6, client->salt, sizeof(client->salt));
	at = context_put(body, at, CONTEXT_PREAUTH, data, 6U + sizeof(client->salt));

	/* The ciphers, the preferred first. */
	smb_put16(data, 4U);
	smb_put16(data + 2, SMB_CIPHER_AES128_GCM);
	smb_put16(data + 4, SMB_CIPHER_AES256_GCM);
	smb_put16(data + 6, SMB_CIPHER_AES128_CCM);
	smb_put16(data + 8, SMB_CIPHER_AES256_CCM);
	at = context_put(body, at, CONTEXT_ENCRYPTION, data, 10U);

	/* The ways to sign, the preferred first. */
	smb_put16(data, 3U);
	smb_put16(data + 2, SMB_SIGNING_AES_GMAC);
	smb_put16(data + 4, SMB_SIGNING_AES_CMAC);
	smb_put16(data + 6, SMB_SIGNING_HMAC_SHA256);
	at = context_put(body, at, CONTEXT_SIGNING, data, 8U);

	/* The host as the client named it; open refused one that is not UTF-8 or too long. */
	error = smb_name_text(client->host, data, sizeof(data), &host_size);
	if (error != 0)
		host_size = 0U;
	at = context_put(body, at, CONTEXT_NETNAME, data, host_size);

	/* Succeeded. */
	return at;
}

/* Writes one context at the next multiple of 8 and returns where it ends. */
static size_t
context_put(
	uint8_t *body,
	size_t at,
	uint16_t type,
	const uint8_t *data,
	size_t size)
{
	/* The header of the context, then its data. */
	at = (at + 7U) & ~(size_t)7U;
	smb_put16(body + at, type);
	smb_put16(body + at + 2U, (uint16_t)size);
	smb_put32(body + at + 4U, 0U);
	if (size != 0U)
		memcpy(body + at + 8U, data, size);

	/* Succeeded. */
	return at + 8U + size;
}

/* Queues one of the engine's own requests; without room or credit the connection cannot go on. */
static void
send_own(
	struct smb_client *client,
	const struct smb_message *message)
{
	int error;

	/* Queues it. */
	error = smb_engine_send(client, message, 1U, SMB_REPLY_READY, 0U, NULL);
	if (error == ENOMEM) {
		smb_engine_fail(client, ENOMEM, SMB_FAILURE_MEMORY, 0U);
		return;
	} else if (error != 0 && client->state != SMB_STATE_FAILED) {
		protocol_fail(client);
	}
}

/* Ends a connection whose server makes no sense. */
static void
protocol_fail(
	struct smb_client *client)
{
	/* No status says it. */
	smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
}

/* Ends a connection whose login the server refused. */
static void
status_fail(
	struct smb_client *client,
	uint32_t status)
{
	int error;

	/* A refused account is told apart from a server that would not go on. */
	error = smb_status_errno(status);
	if (error == EPERM || error == EACCES) {
		smb_engine_fail(client, EPERM, SMB_FAILURE_LOGIN, status);
		return;
	}

	/* The server ends the login for another reason. */
	smb_engine_fail(client, ENOTCONN, SMB_FAILURE_ENDED, status);
}

/* Takes the answer of NEGOTIATE (3.2.5.2) and queues the first SESSION_SETUP. */
static void
negotiate_take(
	struct smb_client *client,
	const struct smb_header *header,
	const uint8_t *message,
	size_t size)
{
	uint8_t token[INIT_ROOM];
	const uint8_t *body;
	const uint8_t *blob;
	uint32_t transact;
	uint32_t read_max;
	uint32_t write_max;
	uint32_t largest;
	uint16_t dialect;
	uint16_t count;
	uint16_t blob_offset;
	uint16_t blob_size;
	size_t token_size;
	int has_ntlm;
	int error;

	/* A server that speaks none of the dialects says it does not support the request. */
	if (header->status == SMB_STATUS_NOT_SUPPORTED) {
		smb_engine_fail(client, EPROTONOSUPPORT, SMB_FAILURE_DIALECT, header->status);
		return;
	}

	/* Another error: the server ends the connection, or makes no sense. */
	if (header->status != 0U) {
		error = smb_status_errno(header->status);
		if (error == ENOTCONN || error == EIO) {
			smb_engine_fail(client, ENOTCONN, SMB_FAILURE_ENDED, header->status);
			return;
		}

		smb_engine_fail(client, EPROTO, SMB_FAILURE_PROTOCOL, header->status);
		return;
	}

	/* The answer goes into the hash. */
	if (client->hashing)
		smb_preauth_add(client->preauth, message, size);

	/* The fixed part. */
	error = smb_wire_body(message, size, 65U, 64U, &body);
	if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* A dialect of the range. */
	dialect = smb_get16(body + 4);
	if ((dialect != SMB_DIALECT_210 && dialect != SMB_DIALECT_300 && dialect != SMB_DIALECT_302 &&
	    dialect != SMB_DIALECT_311) || dialect < client->dialect_min || dialect > client->dialect_max) {
		protocol_fail(client);
		return;
	}

	/* Only 3.1.1 keeps the hash. */
	if (dialect != SMB_DIALECT_311)
		client->hashing = 0;

	/* What the server is: kept for the check of the negotiation. */
	client->server_mode = smb_get16(body + 2);
	memcpy(client->server_guid, body + 8, sizeof(client->server_guid));
	client->server_capabilities = smb_get32(body + 24);
	transact = smb_get32(body + 28);
	read_max = smb_get32(body + 32);
	write_max = smb_get32(body + 36);
	client->server_time = smb_get64(body + 40);

	/* Each size is at least one unit. */
	if (transact < SMB_ENGINE_CREDIT_BYTES || read_max < SMB_ENGINE_CREDIT_BYTES ||
	    write_max < SMB_ENGINE_CREDIT_BYTES) {
		protocol_fail(client);
		return;
	}

	/* The sizes a request may have: several credits only when the server takes them. */
	client->large = (client->server_capabilities & CAPABILITY_LARGE_MTU) != 0U;
	largest = SMB_CLIENT_IO_MAX;
	if (!client->large)
		largest = SMB_ENGINE_CREDIT_BYTES;

	/* The most of a transaction. */
	client->transact_max = transact;
	if (client->transact_max > largest)
		client->transact_max = largest;

	/* The most of a read. */
	client->facts.read_max = read_max;
	if (client->facts.read_max > largest)
		client->facts.read_max = largest;

	/* The most of a write. */
	client->facts.write_max = write_max;
	if (client->facts.write_max > largest)
		client->facts.write_max = largest;

	/* The way to sign by dialect; 3.1.1 may choose another in its contexts. */
	client->facts.dialect = dialect;
	client->facts.cipher = 0U;
	client->facts.signing = SMB_SIGNING_AES_CMAC;
	if (dialect == SMB_DIALECT_210)
		client->facts.signing = SMB_SIGNING_HMAC_SHA256;

	/* 3.0 and 3.0.2 have one cipher, offered by a capability. */
	if ((dialect == SMB_DIALECT_300 || dialect == SMB_DIALECT_302) &&
	    (client->server_capabilities & CAPABILITY_ENCRYPTION) != 0U)
		client->facts.cipher = SMB_CIPHER_AES128_CCM;

	/* 3.1.1 says the cipher and the way to sign in its contexts. */
	if (dialect == SMB_DIALECT_311) {
		count = smb_get16(body + 6);
		error = contexts_read(client, message, size, count, smb_get32(body + 60));
		if (error != 0) {
			protocol_fail(client);
			return;
		}
	}

	/* The server's list of mechanisms lies after the fixed part. */
	blob_offset = smb_get16(body + 56);
	blob_size = smb_get16(body + 58);
	error = smb_wire_slice(message, size, blob_offset, blob_size, SMB_HEADER_SIZE + 64U, &blob);
	if (error != 0 || blob_size > BLOB_MAX) {
		protocol_fail(client);
		return;
	}

	/* A list that can be read must have NTLM; one that cannot is left alone. */
	if (blob_size != 0U) {
		error = spnego_read_init(blob, blob_size, &has_ntlm);
		if (error == 0 && !has_ntlm) {
			smb_engine_fail(client, EPROTONOSUPPORT, SMB_FAILURE_MECHANISM, 0U);
			return;
		}
	}

	/* Nothing may go unencrypted and there is no cipher: the password is not used. */
	if ((client->flags & SMB_CLIENT_ENCRYPT) != 0U && client->facts.cipher == 0U) {
		smb_engine_fail(client, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);
		return;
	}

	/* The NTLM NEGOTIATE in SPNEGO, the same for an anonymous login. */
	ntlm_negotiate(NTLM_CLIENT_FLAGS, client->ntlm_negotiate);
	error = spnego_write_init(client->ntlm_negotiate, sizeof(client->ntlm_negotiate), token, sizeof(token), &token_size);
	if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* Sends it. */
	client->state = SMB_STATE_CHALLENGE;
	setup_send(client, token, token_size);
}

/* Reads the contexts of a 3.1.1 answer (2.2.4.1): one hash, at most one cipher and one way to sign. */
static int
contexts_read(
	struct smb_client *client,
	const uint8_t *message,
	size_t size,
	uint16_t count,
	uint32_t offset)
{
	const uint8_t *head;
	const uint8_t *data;
	uint64_t at;
	uint16_t type;
	uint16_t length;
	uint16_t chosen;
	uint16_t number;
	uint16_t salt_length;
	unsigned preauths;
	unsigned ciphers;
	unsigned signings;
	unsigned index;
	int error;

	/* The server says how many there are. */
	if (count > CONTEXTS_MAX)
		return EPROTO;

	/* The contexts follow the fixed part, each on a multiple of 8. */
	preauths = 0U;
	ciphers = 0U;
	signings = 0U;
	at = offset;
	for (index = 0U; index < count; index++) {
		/* The header of the context. */
		at = (at + 7U) & ~(uint64_t)7U;
		error = smb_wire_slice(message, size, at, 8U, SMB_HEADER_SIZE + 64U, &head);
		if (error != 0)
			return EPROTO;

		/* Its data. */
		type = smb_get16(head);
		length = smb_get16(head + 2);
		error = smb_wire_slice(message, size, at + 8U, length, SMB_HEADER_SIZE + 64U, &data);
		if (error != 0)
			return EPROTO;
		at += 8U + (uint64_t)length;

		/* The hash: exactly SHA-512. */
		if (type == CONTEXT_PREAUTH) {
			if (length < 6U)
				return EPROTO;

			/* One algorithm, with its salt inside the data. */
			number = smb_get16(data);
			salt_length = smb_get16(data + 2);
			chosen = smb_get16(data + 4);
			if (number != 1U || chosen != HASH_SHA512 || (size_t)length < 6U + (size_t)salt_length)
				return EPROTO;
			preauths++;
			continue;
		}

		/* A context the client did not ask about is read past. */
		if (type != CONTEXT_ENCRYPTION && type != CONTEXT_SIGNING)
			continue;

		/* The cipher or the way to sign: one value. */
		if (length < 4U)
			return EPROTO;
		number = smb_get16(data);
		chosen = smb_get16(data + 2);
		if (number != 1U)
			return EPROTO;

		/* It is one of those offered, or no cipher. */
		if (type == CONTEXT_ENCRYPTION) {
			if (chosen > SMB_CIPHER_AES256_GCM)
				return EPROTO;
			client->facts.cipher = chosen;
			ciphers++;
		} else {
			if (chosen > SMB_SIGNING_AES_GMAC)
				return EPROTO;
			client->facts.signing = chosen;
			signings++;
		}
	}

	/* One hash, and at most one of each choice. */
	if (preauths != 1U || ciphers > 1U || signings > 1U)
		return EPROTO;

	/* Succeeded. */
	return 0;
}

/* Queues a SESSION_SETUP that carries a token (2.2.5). */
static void
setup_send(
	struct smb_client *client,
	const uint8_t *blob,
	size_t blob_size)
{
	uint8_t body[SETUP_FIXED];
	struct smb_message message;

	/* No flags and no capabilities; the session this one replaces ends at once. */
	memset(body, 0, sizeof(body));
	smb_put16(body, 25U);
	body[3] = (uint8_t)client->mode;
	smb_put16(body + 12, SETUP_BLOB_AT);
	smb_put16(body + 14, (uint16_t)blob_size);
	smb_put64(body + 16, client->previous_session);

	/* Queues it, the token after the fixed part. */
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_SESSION_SETUP;
	message.head = body;
	message.head_size = sizeof(body);
	message.tail = blob;
	message.tail_size = blob_size;
	send_own(client, &message);
}

/* Finds the flags and the token of the answer of a SESSION_SETUP (2.2.6). */
static int
setup_read(
	const uint8_t *message,
	size_t size,
	uint16_t *flags,
	const uint8_t **blob,
	size_t *blob_size)
{
	const uint8_t *body;
	uint16_t offset;
	uint16_t length;
	int error;

	/* The fixed part. */
	error = smb_wire_body(message, size, 9U, 8U, &body);
	if (error != 0)
		return EPROTO;

	/* The token lies after it, inside the message. */
	*flags = smb_get16(body + 2);
	offset = smb_get16(body + 4);
	length = smb_get16(body + 6);
	if (length > BLOB_MAX)
		return EPROTO;
	error = smb_wire_slice(message, size, offset, length, SMB_HEADER_SIZE + 8U, blob);
	if (error != 0)
		return EPROTO;

	/* Succeeded. */
	*blob_size = length;
	return 0;
}

/* Takes the CHALLENGE (3.2.5.3) and answers it with the AUTHENTICATE. */
static void
challenge_take(
	struct smb_client *client,
	const struct smb_header *header,
	const uint8_t *message,
	size_t size)
{
	struct spnego_response response;
	const uint8_t *blob;
	uint8_t *work;
	uint16_t flags;
	size_t blob_size;
	int error;

	/* A login that ends before it began is not one. */
	if (header->status == 0U) {
		protocol_fail(client);
		return;
	}

	/* Any other status refuses the login. */
	if (header->status != SMB_STATUS_MORE_PROCESSING_REQUIRED) {
		status_fail(client, header->status);
		return;
	}

	/* This answer goes into the hash. */
	if (client->hashing)
		smb_preauth_add(client->preauth, message, size);

	/* The session's id, which is never 0. */
	if (header->session == 0U) {
		protocol_fail(client);
		return;
	}

	/* Every later message names it. */
	client->session = header->session;

	/* The token with the CHALLENGE. */
	error = setup_read(message, size, &flags, &blob, &blob_size);
	if (error != 0 || blob_size == 0U) {
		protocol_fail(client);
		return;
	}

	/* The SPNEGO answer. */
	error = spnego_read_response(blob, blob_size, &response);
	if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* The server chose another mechanism. */
	if (response.other_mechanism) {
		smb_engine_fail(client, EPROTONOSUPPORT, SMB_FAILURE_MECHANISM, 0U);
		return;
	}

	/* It gives no CHALLENGE. */
	if (response.token == NULL) {
		protocol_fail(client);
		return;
	}

	/* Room for the AUTHENTICATE and for it wrapped. */
	work = malloc(2U * NTLM_AUTHENTICATE_MAX + 64U);
	if (work == NULL) {
		smb_engine_fail(client, ENOMEM, SMB_FAILURE_MEMORY, 0U);
		return;
	}

	/* Answers, then wipes what was written. */
	authenticate_send(client, response.token, response.token_size, work);
	cryc_wipe(work, 2U * NTLM_AUTHENTICATE_MAX + 64U);
	free(work);
}

/* Writes the AUTHENTICATE of the CHALLENGE token and queues it; the hash and the random bytes are wiped. */
static void
authenticate_send(
	struct smb_client *client,
	const uint8_t *token,
	size_t token_size,
	uint8_t *work)
{
	struct ntlm_challenge challenge;
	struct ntlm_identity identity;
	struct ntlm_exchange exchange;
	struct ntlm_signer signer;
	char target[sizeof(client->host) + 5U];
	uint8_t mic[NTLM_SIGNATURE_SIZE];
	const uint8_t *sent_mic;
	uint8_t *wrapped;
	size_t mic_size;
	size_t authenticate_size;
	size_t wrapped_size;
	int anonymous;
	int error;

	/* Reads the CHALLENGE. */
	error = ntlm_challenge_read(token, token_size, &challenge);
	if (error == EPROTONOSUPPORT) {
		smb_engine_fail(client, EPROTONOSUPPORT, SMB_FAILURE_MECHANISM, 0U);
		return;
	} else if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* The flags of the exchange, for the signatures of SPNEGO. */
	client->ntlm_flags = challenge.flags;

	/* Who logs in. */
	anonymous = (client->flags & SMB_CLIENT_ANONYMOUS) != 0U;
	memset(&identity, 0, sizeof(identity));
	identity.user = client->user;
	identity.domain = client->domain;
	identity.workstation = "";
	identity.nt_hash = client->nt_hash;
	identity.anonymous = anonymous;

	/* To the file service of the host. */
	memcpy(target, "cifs/", 5U);
	memcpy(target + 5U, client->host, strlen(client->host) + 1U);

	/* What the answer is made from; the server's time is preferred. */
	memset(&exchange, 0, sizeof(exchange));
	exchange.negotiate = client->ntlm_negotiate;
	exchange.negotiate_size = sizeof(client->ntlm_negotiate);
	exchange.challenge_message = token;
	exchange.challenge_message_size = token_size;
	exchange.challenge = &challenge;
	exchange.target_name = target;
	exchange.time = client->server_time;
	if (exchange.time == 0U)
		exchange.time = client->wall_time;
	exchange.client_challenge = client->client_challenge;
	exchange.session_key = client->random_key;

	/* Writes the AUTHENTICATE and gives the session key. */
	error = ntlm_authenticate(&identity, &exchange, work, NTLM_AUTHENTICATE_MAX, &authenticate_size, client->session_key);
	if (error == ENOMEM) {
		smb_engine_fail(client, ENOMEM, SMB_FAILURE_MEMORY, 0U);
		return;
	} else if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* The list of mechanisms is signed, so that no one in between can change it. */
	sent_mic = NULL;
	mic_size = 0U;
	if (!anonymous && (challenge.flags & NTLM_FLAG_SIGN) != 0U) {
		ntlm_signer_init(&signer, client->session_key, NTLM_TO_SERVER, challenge.flags);
		ntlm_sign(&signer, spnego_mechanisms, sizeof(spnego_mechanisms), mic);
		ntlm_signer_clear(&signer);
		sent_mic = mic;
		mic_size = sizeof(mic);
	}

	/* Wraps it in SPNEGO, after the AUTHENTICATE in the same room. */
	wrapped = work + NTLM_AUTHENTICATE_MAX;
	error = spnego_write_response(SPNEGO_INCOMPLETE, work, authenticate_size, sent_mic, mic_size,
	    wrapped, NTLM_AUTHENTICATE_MAX + 64U, &wrapped_size);
	if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* The password's hash and the random bytes are not needed again. */
	cryc_wipe(client->nt_hash, sizeof(client->nt_hash));
	cryc_wipe(client->client_challenge, sizeof(client->client_challenge));
	cryc_wipe(client->random_key, sizeof(client->random_key));

	/* Sends it. */
	client->state = SMB_STATE_LOGIN;
	setup_send(client, wrapped, wrapped_size);
}

/* Takes the last answer of the login (3.2.5.3.1) and makes the session ready. */
static void
login_take(
	struct smb_client *client,
	const struct smb_header *header,
	uint8_t *message,
	size_t size)
{
	const uint8_t *blob;
	uint16_t flags;
	size_t blob_size;
	int anonymous;
	int keyless;
	int error;

	/* NTLM takes two rounds only. */
	if (header->status == SMB_STATUS_MORE_PROCESSING_REQUIRED) {
		protocol_fail(client);
		return;
	}

	/* The server refused the login. */
	if (header->status != 0U) {
		status_fail(client, header->status);
		return;
	}

	/* The session it sets up is the one it began. */
	if (header->session != client->session) {
		protocol_fail(client);
		return;
	}

	/* The flags and the last token. */
	error = setup_read(message, size, &flags, &blob, &blob_size);
	if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* An anonymous or guest session has no keys: the flags are looked at before any signature. */
	anonymous = (client->flags & SMB_CLIENT_ANONYMOUS) != 0U;
	keyless = anonymous || (flags & (SESSION_IS_GUEST | SESSION_IS_NULL)) != 0U;
	if (keyless) {
		/* One who gave a password is not turned into a guest unasked. */
		if (!anonymous && (client->flags & SMB_CLIENT_GUEST) == 0U) {
			smb_engine_fail(client, EPERM, SMB_FAILURE_GUEST, 0U);
			return;
		}

		/* Without keys nothing can be encrypted. */
		if ((flags & SESSION_ENCRYPT_DATA) != 0U || (client->flags & SMB_CLIENT_ENCRYPT) != 0U) {
			smb_engine_fail(client, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);
			return;
		}

		/* The session key is not used. */
		cryc_wipe(client->session_key, sizeof(client->session_key));
		client->facts.anonymous = anonymous;
		client->facts.guest = !anonymous;
	} else {
		keys_take(client, header, message, size, blob, blob_size);
		if (client->state == SMB_STATE_FAILED)
			return;

		/* 3.x can encrypt the whole session, when the server or the client wants it. */
		if (client->facts.dialect != SMB_DIALECT_210 &&
		    ((flags & SESSION_ENCRYPT_DATA) != 0U || (client->flags & SMB_CLIENT_ENCRYPT) != 0U)) {
			/* It needs a cipher. */
			if (client->facts.cipher == 0U) {
				smb_engine_fail(client, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);
				return;
			}

			client->facts.encrypted = 1;
		}
	}

	/* 3.0 and 3.0.2, and 2.1 when 3.x was offered, check the negotiation later. */
	client->hashing = 0;
	client->validate = SMB_VALIDATE_NONE;
	if (client->keyed && client->dialect_max >= SMB_DIALECT_300 && client->facts.dialect != SMB_DIALECT_311)
		client->validate = SMB_VALIDATE_NEEDED;

	/* The session is ready. */
	client->facts.session = client->session;
	client->state = SMB_STATE_READY;
	memset(&client->report, 0, sizeof(client->report));
	client->report.type = SMB_REPLY_READY;
	client->reported = 1;
}

/* Makes the keys of the session and checks the signature and the mechanism list of the last answer. */
static void
keys_take(
	struct smb_client *client,
	const struct smb_header *header,
	uint8_t *message,
	size_t size,
	const uint8_t *blob,
	size_t blob_size)
{
	struct spnego_response response;
	struct ntlm_signer signer;
	struct smb_keys keys;
	uint16_t cipher;
	int error;

	/* The keys from the session key and, with 3.1.1, the hash over the negotiation. */
	cipher = client->facts.cipher;
	error = smb_keys_make(client->facts.dialect, cipher, client->session_key, client->preauth, &keys);
	if (error == 0)
		error = smb_signer_init(&client->signer, client->facts.signing, keys.signing);
	if (error == 0 && cipher != 0U)
		error = smb_sealer_init(&client->sending, cipher, keys.sending);
	if (error == 0 && cipher != 0U)
		error = smb_sealer_init(&client->receiving, cipher, keys.receiving);
	smb_keys_clear(&keys);

	/* A dialect or a choice the keys cannot be made for. */
	if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* 3.x signs this answer; 2.1 is checked when it says it signed it. */
	if (client->facts.dialect != SMB_DIALECT_210 || (header->flags & SMB_HEADER_SIGNED) != 0U) {
		error = smb_sign_check(&client->signer, message, size);
		if (error != 0) {
			smb_engine_fail(client, EPROTO, SMB_FAILURE_SIGNATURE, 0U);
			return;
		}
	}

	/* The server's signature of the list of mechanisms, when it gives one. */
	if (blob_size != 0U) {
		/* Reads the last token. */
		error = spnego_read_response(blob, blob_size, &response);
		if (error != 0) {
			protocol_fail(client);
			return;
		}

		/* Checks it under the key of the server's side. */
		if (response.mic != NULL) {
			error = EBADMSG;
			if (response.mic_size == NTLM_SIGNATURE_SIZE) {
				ntlm_signer_init(&signer, client->session_key, NTLM_TO_CLIENT, client->ntlm_flags);
				error = ntlm_verify(&signer, spnego_mechanisms, sizeof(spnego_mechanisms), response.mic);
				ntlm_signer_clear(&signer);
			}

			/* A wrong one ends the connection. */
			if (error != 0) {
				smb_engine_fail(client, EPROTO, SMB_FAILURE_SIGNATURE, 0U);
				return;
			}
		}
	}

	/* The keys are made; the session key is not needed again. */
	cryc_wipe(client->session_key, sizeof(client->session_key));
	client->keyed = 1;
	client->sealing = cipher != 0U;
}

/* Writes the dialects of the range, oldest first, and returns how many they are. */
static size_t
dialects_put(
	const struct smb_client *client,
	uint8_t *out)
{
	static const uint16_t dialects[4] = { SMB_DIALECT_210, SMB_DIALECT_300, SMB_DIALECT_302, SMB_DIALECT_311 };
	size_t index;
	size_t count;

	/* Those between the ends. */
	count = 0U;
	for (index = 0U; index < 4U; index++) {
		if (dialects[index] >= client->dialect_min && dialects[index] <= client->dialect_max) {
			smb_put16(out + 2U * count, dialects[index]);
			count++;
		}
	}

	/* Succeeded. */
	return count;
}

/* Takes the answer of a TREE_CONNECT (3.2.5.5) into the table and the reply. */
static int
tree_answer(
	struct smb_client *client,
	struct smb_group *group,
	const struct smb_header *header,
	const uint8_t *message,
	size_t size)
{
	const uint8_t *body;
	struct smb_tree *tree;
	uint32_t share_flags;
	uint32_t capabilities;
	unsigned flags;
	unsigned index;
	uint8_t type;
	int error;

	/* It is no longer on its way, whatever it says. */
	client->trees_coming--;
	if (header->status != 0U)
		return 0;

	/*
	 * The header of an asynchronous answer has the AsyncId where TreeId
	 * would be (MS-SMB2 2.2.1.1), so a tree answered that way has no id
	 * and only this request fails.
	 */
	if ((header->flags & SMB_HEADER_ASYNC) != 0U)
		return EPROTO;

	/* The fixed body. */
	error = smb_wire_body(message, size, 16U, 16U, &body);
	if (error != 0)
		return EPROTO;

	/* A disk, a pipe or a printer. */
	type = body[2];
	flags = 0U;
	if (type == SHARE_TYPE_DISK)
		flags = SMB_TREE_DISK;
	else if (type == SHARE_TYPE_PIPE)
		flags = SMB_TREE_PIPE;
	else if (type != SHARE_TYPE_PRINT)
		return EPROTO;

	/* Whether it asks for encryption, and whether it is part of DFS. */
	share_flags = smb_get32(body + 4);
	if ((share_flags & SHAREFLAG_ENCRYPT_DATA) != 0U)
		flags |= SMB_TREE_ENCRYPTED;
	capabilities = smb_get32(body + 8);
	if ((capabilities & SHARE_CAP_DFS) != 0U)
		flags |= SMB_TREE_DFS;

	/* A tree id the server gives twice makes no sense. */
	for (index = 0U; index < SMB_ENGINE_TREES; index++) {
		if (client->trees[index].used && client->trees[index].id == header->tree) {
			protocol_fail(client);
			return 0;
		}
	}

	/* A share that must be encrypted cannot be used without a key and a cipher. */
	if ((flags & SMB_TREE_ENCRYPTED) != 0U && (!client->keyed || !client->sealing)) {
		group->reply.status = SMB_STATUS_ACCESS_DENIED;
		return 0;
	}

	/* A free place, which the request made sure of. */
	tree = NULL;
	for (index = 0U; index < SMB_ENGINE_TREES && tree == NULL; index++) {
		if (!client->trees[index].used)
			tree = &client->trees[index];
	}

	/* None left means the server answered more trees than were asked for. */
	if (tree == NULL) {
		protocol_fail(client);
		return 0;
	}

	/* Keeps it, with whatever id the server chose, and tells the caller. */
	tree->used = 1;
	tree->leaving = 0;
	tree->id = header->tree;
	tree->flags = flags;
	group->reply.tree = header->tree;
	group->reply.tree_flags = flags;
	group->reply.maximal_access = smb_get32(body + 12);

	/* Succeeded. */
	return 0;
}

/* Takes a tree being left out of the table. */
static void
tree_forget(
	struct smb_client *client,
	uint32_t id)
{
	unsigned index;

	/* Only one being left has that answer. */
	for (index = 0U; index < SMB_ENGINE_TREES; index++) {
		if (client->trees[index].used && client->trees[index].leaving && client->trees[index].id == id)
			client->trees[index].used = 0;
	}
}

/* Queues the signed VALIDATE_NEGOTIATE_INFO in the tree that waits (3.2.5.5). */
static void
validate_send(
	struct smb_client *client)
{
	uint8_t body[IOCTL_FIXED];
	uint8_t input[VALIDATE_INPUT_FIXED + 2U * 4U];
	struct smb_message message;
	size_t count;
	size_t size;
	int error;

	/* What the client sent in NEGOTIATE (2.2.31.4). */
	memset(input, 0, sizeof(input));
	smb_put32(input, client->capabilities);
	memcpy(input + 4, client->guid, sizeof(client->guid));
	smb_put16(input + 20, client->mode);
	count = dialects_put(client, input + VALIDATE_INPUT_FIXED);
	smb_put16(input + 22, (uint16_t)count);
	size = VALIDATE_INPUT_FIXED + 2U * count;

	/* A file system control on no file, whose answer holds the server's side. */
	memset(body, 0, sizeof(body));
	smb_put16(body, 57U);
	smb_put32(body + 4, FSCTL_VALIDATE);
	memset(body + 8, 0xff, 16U);
	smb_put32(body + 24, (uint32_t)(SMB_HEADER_SIZE + IOCTL_FIXED));
	smb_put32(body + 28, (uint32_t)size);
	smb_put32(body + 44, VALIDATE_OUTPUT);
	smb_put32(body + 48, IOCTL_IS_FSCTL);

	/* Queues it as the engine's own; without room it waits for the next answer. */
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_IOCTL;
	message.length = (uint32_t)size;
	message.head = body;
	message.head_size = sizeof(body);
	message.tail = input;
	message.tail_size = size;
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_TREE, client->held.tree, NULL);
	if (error == EAGAIN) {
		return;
	} else if (error == ENOMEM) {
		smb_engine_fail(client, ENOMEM, SMB_FAILURE_MEMORY, 0U);
		return;
	} else if (error != 0) {
		protocol_fail(client);
		return;
	}

	/* The held tree waits for the answer. */
	client->validate = SMB_VALIDATE_SENT;
}

/* Takes the answer of the check of the negotiation and gives the tree that waited. */
static void
validate_take(
	struct smb_client *client,
	const struct smb_header *header,
	const uint8_t *message,
	size_t size)
{
	int error;

	/* A server that refuses the check was not the one that negotiated; one that does not know it is believed. */
	error = 0;
	if (header->status == SMB_STATUS_ACCESS_DENIED)
		error = EPROTO;
	else if (header->status == 0U)
		error = validate_check(client, message, size);

	/* The negotiation was changed on the way. */
	if (error != 0) {
		smb_engine_fail(client, EPROTO, SMB_FAILURE_DOWNGRADE, header->status);
		return;
	}

	/* The tree is reported now. */
	client->validate = SMB_VALIDATE_NONE;
	client->report = client->held;
	client->reported = 1;
}

/* Whether the answer of VALIDATE_NEGOTIATE_INFO repeats the NEGOTIATE.  Returns 0 or EPROTO. */
static int
validate_check(
	const struct smb_client *client,
	const uint8_t *message,
	size_t size)
{
	const uint8_t *body;
	const uint8_t *output;
	uint32_t code;
	uint32_t offset;
	uint32_t length;
	uint32_t capabilities;
	uint16_t mode;
	uint16_t dialect;
	int differs;
	int error;

	/* The answer of an IOCTL (2.2.32), of the same control. */
	error = smb_wire_body(message, size, 49U, 48U, &body);
	if (error != 0)
		return EPROTO;
	code = smb_get32(body + 4);
	offset = smb_get32(body + 32);
	length = smb_get32(body + 36);
	if (code != FSCTL_VALIDATE || length != VALIDATE_OUTPUT)
		return EPROTO;
	error = smb_wire_slice(message, size, offset, length, SMB_HEADER_SIZE + 48U, &output);
	if (error != 0)
		return EPROTO;

	/* The server's capabilities, id, mode and dialect, as NEGOTIATE told them. */
	capabilities = smb_get32(output);
	differs = memcmp(output + 4, client->server_guid, sizeof(client->server_guid));
	mode = smb_get16(output + 20);
	dialect = smb_get16(output + 22);
	if (capabilities != client->server_capabilities || differs != 0 || mode != client->server_mode ||
	    dialect != client->facts.dialect)
		return EPROTO;

	/* Succeeded. */
	return 0;
}
