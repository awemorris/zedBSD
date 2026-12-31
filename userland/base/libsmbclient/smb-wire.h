/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wire of SMB 2 and 3: the little endian integers, the 64 bytes in front
 * of every message, and the checks of the places the other side names.
 * Nothing here keeps state (MS-SMB2 2.2.1).
 */

#ifndef LIBSMBCLIENT_SMB_WIRE_H
#define LIBSMBCLIENT_SMB_WIRE_H

#include <stddef.h>
#include <stdint.h>

/* The sizes of the length in front of a message on TCP, of a message's header, and of the header of an encrypted frame. */
#define SMB_LENGTH_SIZE		4U
#define SMB_HEADER_SIZE		64U
#define SMB_TRANSFORM_SIZE	52U

/* The commands (MS-SMB2 2.2.1.2). */
#define SMB_COMMAND_NEGOTIATE		0x0000U
#define SMB_COMMAND_SESSION_SETUP	0x0001U
#define SMB_COMMAND_LOGOFF		0x0002U
#define SMB_COMMAND_TREE_CONNECT	0x0003U
#define SMB_COMMAND_TREE_DISCONNECT	0x0004U
#define SMB_COMMAND_CREATE		0x0005U
#define SMB_COMMAND_CLOSE		0x0006U
#define SMB_COMMAND_FLUSH		0x0007U
#define SMB_COMMAND_READ		0x0008U
#define SMB_COMMAND_WRITE		0x0009U
#define SMB_COMMAND_IOCTL		0x000bU
#define SMB_COMMAND_CANCEL		0x000cU
#define SMB_COMMAND_ECHO		0x000dU
#define SMB_COMMAND_QUERY_DIRECTORY	0x000eU
#define SMB_COMMAND_QUERY_INFO		0x0010U
#define SMB_COMMAND_SET_INFO		0x0011U

/* The flags of a header. */
#define SMB_HEADER_RESPONSE	0x00000001U
#define SMB_HEADER_ASYNC	0x00000002U
#define SMB_HEADER_RELATED	0x00000004U
#define SMB_HEADER_SIGNED	0x00000008U

/* The message id of what a server sends unasked. */
#define SMB_MESSAGE_UNASKED	(~(uint64_t)0)

/* The statuses the client acts on (MS-ERREF 2.3.1). */
#define SMB_STATUS_SUCCESS			0x00000000U
#define SMB_STATUS_PENDING			0x00000103U
#define SMB_STATUS_BUFFER_OVERFLOW		0x80000005U
#define SMB_STATUS_NO_MORE_FILES		0x80000006U
#define SMB_STATUS_NO_SUCH_FILE			0xc000000fU
#define SMB_STATUS_END_OF_FILE			0xc0000011U
#define SMB_STATUS_MORE_PROCESSING_REQUIRED	0xc0000016U
#define SMB_STATUS_ACCESS_DENIED		0xc0000022U
#define SMB_STATUS_NOT_SUPPORTED		0xc00000bbU
#define SMB_STATUS_USER_SESSION_DELETED		0xc0000203U
#define SMB_STATUS_NETWORK_SESSION_EXPIRED	0xc000035cU

/* One header, decoded.  async_id is used with SMB_HEADER_ASYNC, tree without it. */
struct smb_header {
	uint16_t charge;
	uint32_t status;
	uint16_t command;
	uint16_t credit;	/* asked for in a request, granted in an answer */
	uint32_t flags;
	uint32_t next;		/* from this header to the next one in the frame, or 0 */
	uint64_t message_id;
	uint64_t async_id;
	uint32_t tree;
	uint64_t session;
};

uint16_t smb_get16(const uint8_t *bytes);
uint32_t smb_get32(const uint8_t *bytes);
uint64_t smb_get64(const uint8_t *bytes);
void smb_put16(uint8_t *bytes, uint16_t value);
void smb_put32(uint8_t *bytes, uint32_t value);
void smb_put64(uint8_t *bytes, uint64_t value);

/* Writes SMB_HEADER_SIZE bytes, with a signature of zeros. */
void smb_header_write(uint8_t *message, const struct smb_header *header);

/* Reads the header of a message of size bytes.  Returns 0 or EPROTO. */
int smb_header_read(const uint8_t *message, size_t size, struct smb_header *header);

/*
 * Finds the body of a message: checks that its StructureSize is
 * structure_size and that fixed bytes of it are there.  Returns 0 or EPROTO.
 */
int smb_wire_body(const uint8_t *message, size_t size, uint16_t structure_size, size_t fixed, const uint8_t **body);

/*
 * Finds length bytes at offset, both told by the other side and counted from
 * the start of the message, which must not begin before minimum.  Every place
 * a server names goes through this.  With length 0 the offset is not looked
 * at and *bytes is NULL.  Returns 0 or EPROTO.
 */
int smb_wire_slice(const uint8_t *message, size_t size, uint64_t offset, uint64_t length, size_t minimum, const uint8_t **bytes);

#endif
