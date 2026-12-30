/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wire of SMB 2 and 3 (MS-SMB2 2.2.1): the little endian integers, the
 * header in front of every message, and the checks of the places the other
 * side names.  Every length and offset of a server goes through smb_wire_body
 * or smb_wire_slice, so that nothing reads past a message.
 */

#include <errno.h>
#include <string.h>

#include "smb-wire.h"

/* Where each field of the header is (MS-SMB2 2.2.1.1 and 2.2.1.2). */
#define SMB_HEADER_AT_MARK		0U
#define SMB_HEADER_AT_STRUCTURE_SIZE	4U
#define SMB_HEADER_AT_CHARGE		6U
#define SMB_HEADER_AT_STATUS		8U
#define SMB_HEADER_AT_COMMAND		12U
#define SMB_HEADER_AT_CREDIT		14U
#define SMB_HEADER_AT_FLAGS		16U
#define SMB_HEADER_AT_NEXT		20U
#define SMB_HEADER_AT_MESSAGE_ID	24U
#define SMB_HEADER_AT_ASYNC_ID		32U
#define SMB_HEADER_AT_TREE		36U
#define SMB_HEADER_AT_SESSION		40U

/* The mark a message of SMB 2 begins with. */
static const uint8_t smb_header_mark[4] = { 0xfeU, 'S', 'M', 'B' };

/*
 * Reads a little endian 16 bit integer.
 */
uint16_t
smb_get16(
	const uint8_t *bytes)
{
	uint16_t value;

	/* The low byte comes first. */
	value = (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));

	return value;
}

/*
 * Reads a little endian 32 bit integer.
 */
uint32_t
smb_get32(
	const uint8_t *bytes)
{
	uint32_t low;
	uint32_t high;

	/* The two halves, the low one first. */
	low = smb_get16(bytes);
	high = smb_get16(bytes + 2);

	return low | (high << 16);
}

/*
 * Reads a little endian 64 bit integer.
 */
uint64_t
smb_get64(
	const uint8_t *bytes)
{
	uint64_t low;
	uint64_t high;

	/* The two halves, the low one first. */
	low = smb_get32(bytes);
	high = smb_get32(bytes + 4);

	return low | (high << 32);
}

/*
 * Writes a little endian 16 bit integer.
 */
void
smb_put16(
	uint8_t *bytes,
	uint16_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/*
 * Writes a little endian 32 bit integer.
 */
void
smb_put32(
	uint8_t *bytes,
	uint32_t value)
{
	/* The two halves, the low one first. */
	smb_put16(bytes, (uint16_t)value);
	smb_put16(bytes + 2, (uint16_t)(value >> 16));
}

/*
 * Writes a little endian 64 bit integer.
 */
void
smb_put64(
	uint8_t *bytes,
	uint64_t value)
{
	/* The two halves, the low one first. */
	smb_put32(bytes, (uint32_t)value);
	smb_put32(bytes + 4, (uint32_t)(value >> 32));
}

/*
 * Writes the header of a message.
 *
 * The signature is left as zeros for the signing to fill.
 */
void
smb_header_write(
	uint8_t *message,
	const struct smb_header *header)
{
	/* Clears the signature and the reserved words. */
	memset(message, 0, SMB_HEADER_SIZE);

	/* The mark and the fixed size of the header. */
	memcpy(message + SMB_HEADER_AT_MARK, smb_header_mark, sizeof(smb_header_mark));
	smb_put16(message + SMB_HEADER_AT_STRUCTURE_SIZE, SMB_HEADER_SIZE);

	/* What the message is and what it asks or grants. */
	smb_put16(message + SMB_HEADER_AT_CHARGE, header->charge);
	smb_put32(message + SMB_HEADER_AT_STATUS, header->status);
	smb_put16(message + SMB_HEADER_AT_COMMAND, header->command);
	smb_put16(message + SMB_HEADER_AT_CREDIT, header->credit);
	smb_put32(message + SMB_HEADER_AT_FLAGS, header->flags);
	smb_put32(message + SMB_HEADER_AT_NEXT, header->next);
	smb_put64(message + SMB_HEADER_AT_MESSAGE_ID, header->message_id);

	/* An asynchronous message carries its id where the tree id would be. */
	if ((header->flags & SMB_HEADER_ASYNC) != 0) {
		smb_put64(message + SMB_HEADER_AT_ASYNC_ID, header->async_id);
	} else {
		smb_put32(message + SMB_HEADER_AT_TREE, header->tree);
	}

	/* The session the message belongs to. */
	smb_put64(message + SMB_HEADER_AT_SESSION, header->session);
}

/*
 * Reads the header of a message of size bytes.
 *
 * Returns 0, or EPROTO when the message is too short or is not SMB 2.
 */
int
smb_header_read(
	const uint8_t *message,
	size_t size,
	struct smb_header *header)
{
	uint16_t structure_size;
	int order;

	/* Refuses a message that cannot hold a header. */
	if (size < SMB_HEADER_SIZE)
		return EPROTO;

	/* Refuses what does not begin with the mark of SMB 2. */
	order = memcmp(message + SMB_HEADER_AT_MARK, smb_header_mark, sizeof(smb_header_mark));
	if (order != 0)
		return EPROTO;

	/* Refuses a header of another size. */
	structure_size = smb_get16(message + SMB_HEADER_AT_STRUCTURE_SIZE);
	if (structure_size != SMB_HEADER_SIZE)
		return EPROTO;

	/* The fields, with the one the flags do not select left at zero. */
	memset(header, 0, sizeof(*header));
	header->charge = smb_get16(message + SMB_HEADER_AT_CHARGE);
	header->status = smb_get32(message + SMB_HEADER_AT_STATUS);
	header->command = smb_get16(message + SMB_HEADER_AT_COMMAND);
	header->credit = smb_get16(message + SMB_HEADER_AT_CREDIT);
	header->flags = smb_get32(message + SMB_HEADER_AT_FLAGS);
	header->next = smb_get32(message + SMB_HEADER_AT_NEXT);
	header->message_id = smb_get64(message + SMB_HEADER_AT_MESSAGE_ID);
	if ((header->flags & SMB_HEADER_ASYNC) != 0) {
		header->async_id = smb_get64(message + SMB_HEADER_AT_ASYNC_ID);
	} else {
		header->tree = smb_get32(message + SMB_HEADER_AT_TREE);
	}
	header->session = smb_get64(message + SMB_HEADER_AT_SESSION);

	/* Succeeded. */
	return 0;
}

/*
 * Finds the body of a message and checks its form.
 *
 * Returns 0, or EPROTO when the StructureSize is another one or fixed bytes
 * of the body are not there.
 */
int
smb_wire_body(
	const uint8_t *message,
	size_t size,
	uint16_t structure_size,
	size_t fixed,
	const uint8_t **body)
{
	size_t available;
	uint16_t told;

	/* Gives no body on a failure. */
	*body = NULL;

	/* Refuses a message without the header and the StructureSize. */
	if (size < SMB_HEADER_SIZE + 2U)
		return EPROTO;

	/* Refuses a body shorter than its fixed part. */
	available = size - SMB_HEADER_SIZE;
	if (available < fixed)
		return EPROTO;

	/* Refuses another StructureSize. */
	told = smb_get16(message + SMB_HEADER_SIZE);
	if (told != structure_size)
		return EPROTO;

	/* Succeeded: the body begins after the header. */
	*body = message + SMB_HEADER_SIZE;
	return 0;
}

/*
 * Finds length bytes at offset of a message.
 *
 * Returns 0, or EPROTO when they are not all inside the message from minimum
 * on.  With length 0 nothing is looked at and *bytes is NULL.
 */
int
smb_wire_slice(
	const uint8_t *message,
	size_t size,
	uint64_t offset,
	uint64_t length,
	size_t minimum,
	const uint8_t **bytes)
{
	/* Gives nothing for nothing, and nothing on a failure. */
	*bytes = NULL;
	if (length == 0)
		return 0;

	/* Refuses a place inside what comes before it. */
	if (offset < minimum)
		return EPROTO;

	/* Refuses a start past the end; no sum is formed, so none can wrap. */
	if (offset > size)
		return EPROTO;

	/* Refuses an end past the end. */
	if (length > size - offset)
		return EPROTO;

	/* Succeeded. */
	*bytes = message + (size_t)offset;
	return 0;
}
