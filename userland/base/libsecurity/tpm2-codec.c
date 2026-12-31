/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's reading and writing of a TPM 2.0's bytes (tpm2.h): bounded
 * writers and readers, the headers, and what a response code means.  Nothing
 * here touches a device.
 *
 * A writer never leaves its buffer and a reader never leaves the bytes it was
 * given.  Both keep their first failure, so a caller can write or read a
 * whole structure and look at the error once.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/*
 * The bit that marks a format-one code, and what is left of such a code
 * without the number and the kind of the parameter it names.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 6.6.3.
 */
#define CODE_FORMAT_ONE		0x00000080U
#define CODE_FORMAT_ONE_MASK	0x000000bfU

/*
 * The response codes this library tells apart.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 6.6.3.
 */
#define RC_SUCCESS		0x00000000U
#define RC_ASYMMETRIC		0x00000081U
#define RC_VALUE		0x00000084U
#define RC_HIERARCHY		0x00000085U
#define RC_AUTH_FAIL		0x0000008eU
#define RC_SYMMETRIC		0x00000096U
#define RC_INTEGRITY		0x0000009fU
#define RC_BAD_AUTH		0x000000a2U
#define RC_BINDING		0x000000a5U
#define RC_CURVE		0x000000a6U
#define RC_YIELDED		0x00000908U
#define RC_TESTING		0x0000090aU
#define RC_NV_RATE		0x00000920U
#define RC_LOCKOUT		0x00000921U
#define RC_RETRY		0x00000922U

static int writer_room(struct tpm2_writer *writer, size_t size);
static int reader_room(struct tpm2_reader *reader, size_t size);
static int code_is_unfit(uint32_t command, uint32_t base);

/*
 * Writes one byte.
 */
void
tpm2_write_u8(
	struct tpm2_writer *writer,
	uint8_t value)
{
	/* The byte, when it fits. */
	tpm2_write_bytes(writer, &value, 1U);
}

/*
 * Writes 2 bytes, big endian.
 */
void
tpm2_write_u16(
	struct tpm2_writer *writer,
	uint16_t value)
{
	uint8_t bytes[2];

	/* The most significant byte first. */
	bytes[0] = (uint8_t)(value >> 8);
	bytes[1] = (uint8_t)value;
	tpm2_write_bytes(writer, bytes, sizeof(bytes));
}

/*
 * Writes 4 bytes, big endian.
 */
void
tpm2_write_u32(
	struct tpm2_writer *writer,
	uint32_t value)
{
	uint8_t bytes[4];

	/* The most significant byte first. */
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
	tpm2_write_bytes(writer, bytes, sizeof(bytes));
}

/*
 * Writes bytes as they are.
 */
void
tpm2_write_bytes(
	struct tpm2_writer *writer,
	const uint8_t *bytes,
	size_t size)
{
	int fits;

	/* Refuses what does not fit, and everything after a failure. */
	fits = writer_room(writer, size);
	if (!fits)
		return;

	/* Nothing to copy, and no pointer to read. */
	if (size == 0U)
		return;

	/* The bytes behind what is written. */
	memcpy(writer->data + writer->size, bytes, size);
	writer->size += size;
}

/*
 * Writes a sized buffer: its length in 2 bytes and the bytes.
 */
void
tpm2_write_sized(
	struct tpm2_writer *writer,
	const uint8_t *bytes,
	size_t size)
{
	int fits;

	/* The length must fit its 2 bytes. */
	if (size > 0xffffU) {
		writer->error = EMSGSIZE;
		return;
	}

	/* The length and the bytes go in together or not at all. */
	fits = writer_room(writer, size + 2U);
	if (!fits)
		return;

	/* The length, then the bytes. */
	tpm2_write_u16(writer, (uint16_t)size);
	tpm2_write_bytes(writer, bytes, size);
}

/*
 * Starts a command in a buffer with its header.
 */
void
tpm2_command_begin(
	struct tpm2_writer *writer,
	uint8_t *data,
	size_t capacity,
	uint16_t tag,
	uint32_t command)
{
	/* An empty command in the caller's buffer. */
	writer->data = data;
	writer->capacity = capacity;
	writer->size = 0U;
	writer->error = 0;

	/* The tag, the size that tpm2_command_end() puts in, and the command. */
	tpm2_write_u16(writer, tag);
	tpm2_write_u32(writer, 0U);
	tpm2_write_u32(writer, command);
}

/*
 * Puts the command's size into its header.
 */
int
tpm2_command_end(
	struct tpm2_writer *writer)
{
	uint32_t size;

	/* Something did not fit. */
	if (writer->error != 0)
		return EMSGSIZE;

	/* The size field sits behind the tag, big endian. */
	size = (uint32_t)writer->size;
	writer->data[2] = (uint8_t)(size >> 24);
	writer->data[3] = (uint8_t)(size >> 16);
	writer->data[4] = (uint8_t)(size >> 8);
	writer->data[5] = (uint8_t)size;

	/* Succeeded: the command is whole. */
	return 0;
}

/*
 * Reads a response's header.
 */
int
tpm2_response_open(
	struct tpm2_reader *reader,
	const uint8_t *data,
	size_t size,
	uint16_t *tag,
	uint32_t *code)
{
	uint16_t found_tag;
	uint32_t found_size;
	uint32_t found_code;

	/* A reader over the whole response, and nothing given out yet. */
	reader->data = data;
	reader->size = size;
	reader->offset = 0U;
	reader->error = 0;
	*tag = 0U;
	*code = 0U;

	/* The header: tag, size, response code. */
	found_tag = tpm2_read_u16(reader);
	found_size = tpm2_read_u32(reader);
	found_code = tpm2_read_u32(reader);
	if (reader->error != 0)
		return EBADMSG;

	/* The size the chip says must be the size that arrived. */
	if ((size_t)found_size != size) {
		reader->error = EBADMSG;
		return EBADMSG;
	}

	/* The tag says whether the response has a session area. */
	if (found_tag != TPM2_ST_NO_SESSIONS && found_tag != TPM2_ST_SESSIONS) {
		reader->error = EBADMSG;
		return EBADMSG;
	}

	/* Succeeded: the reader stands behind the header. */
	*tag = found_tag;
	*code = found_code;
	return 0;
}

/*
 * Reads one byte.
 */
uint8_t
tpm2_read_u8(
	struct tpm2_reader *reader)
{
	uint8_t byte;

	/* Zero when there is nothing to read. */
	tpm2_read_bytes(reader, &byte, 1U);

	return byte;
}

/*
 * Reads 2 bytes, big endian.
 */
uint16_t
tpm2_read_u16(
	struct tpm2_reader *reader)
{
	uint8_t bytes[2];
	uint16_t value;

	/* Zeros when the bytes are not all there. */
	tpm2_read_bytes(reader, bytes, sizeof(bytes));

	/* The most significant byte first. */
	value = (uint16_t)(((uint16_t)bytes[0] << 8) | (uint16_t)bytes[1]);

	return value;
}

/*
 * Reads 4 bytes, big endian.
 */
uint32_t
tpm2_read_u32(
	struct tpm2_reader *reader)
{
	uint8_t bytes[4];
	uint32_t value;

	/* Zeros when the bytes are not all there. */
	tpm2_read_bytes(reader, bytes, sizeof(bytes));

	/* The most significant byte first. */
	value = (uint32_t)bytes[0] << 24;
	value |= (uint32_t)bytes[1] << 16;
	value |= (uint32_t)bytes[2] << 8;
	value |= (uint32_t)bytes[3];

	return value;
}

/*
 * Reads bytes into the caller's place.
 */
void
tpm2_read_bytes(
	struct tpm2_reader *reader,
	uint8_t *bytes,
	size_t size)
{
	int there;

	/* Nothing to copy, and no pointer to write. */
	if (size == 0U)
		return;

	/* A read past the end gives zeros, as does every read after it. */
	there = reader_room(reader, size);
	if (!there) {
		memset(bytes, 0, size);
		return;
	}

	/* The bytes where the reader stands. */
	memcpy(bytes, reader->data + reader->offset, size);
	reader->offset += size;
}

/*
 * Reads a sized buffer and gives its place inside the response.
 */
const uint8_t *
tpm2_read_sized(
	struct tpm2_reader *reader,
	size_t limit,
	size_t *size)
{
	const uint8_t *place;
	size_t length;
	int there;

	/* Nothing given out until the whole buffer is there. */
	*size = 0U;

	/* The length in 2 bytes. */
	length = tpm2_read_u16(reader);
	if (reader->error != 0)
		return NULL;

	/* Longer than the caller takes. */
	if (length > limit) {
		reader->error = EBADMSG;
		return NULL;
	}

	/* Longer than the rest of the response. */
	there = reader_room(reader, length);
	if (!there)
		return NULL;

	/* Succeeded: the bytes where they are. */
	place = reader->data + reader->offset;
	reader->offset += length;
	*size = length;
	return place;
}

/*
 * Tells what a response code means for the command it answered.
 */
int
tpm2_code_result(
	uint32_t command,
	uint32_t code)
{
	uint32_t base;
	int unfit;

	/* The command was carried out. */
	if (code == RC_SUCCESS)
		return TPM2_RESULT_OK;

	/* A format-one code without the number and kind of what it names. */
	base = code;
	if ((code & CODE_FORMAT_ONE) != 0U)
		base = code & CODE_FORMAT_ONE_MASK;

	/* The chip asks for the same bytes again later. */
	if (base == RC_RETRY || base == RC_YIELDED || base == RC_TESTING || base == RC_NV_RATE)
		return TPM2_RESULT_AGAIN;

	/*
	 * The defence against guessing.  After the secret left, the answer may
	 * be a forged one in the place of a wrong secret's, so it is unsure.
	 */
	if (base == RC_LOCKOUT) {
		if (command == TPM2_CC_SIGN)
			return TPM2_RESULT_UNSURE;
		return TPM2_RESULT_LOCKED;
	}

	/* The key's secret is wrong. */
	if (command == TPM2_CC_SIGN) {
		if (base == RC_AUTH_FAIL || base == RC_BAD_AUTH)
			return TPM2_RESULT_WRONG;
	}

	/* The owner's authorization is held by another system. */
	if (command == TPM2_CC_CREATE_PRIMARY) {
		if (base == RC_BAD_AUTH || base == RC_HIERARCHY)
			return TPM2_RESULT_OWNED;
	}

	/* The stored key does not open under this parent. */
	if (command == TPM2_CC_LOAD) {
		if (base == RC_INTEGRITY || base == RC_BINDING)
			return TPM2_RESULT_GONE;
	}

	/* The chip lacks an algorithm or a curve. */
	unfit = code_is_unfit(command, base);
	if (unfit)
		return TPM2_RESULT_UNFIT;

	/* Anything else: the chip does not work as it should. */
	return TPM2_RESULT_DEVICE;
}

/* Tells whether size more bytes fit, keeping the first failure. */
static int
writer_room(
	struct tpm2_writer *writer,
	size_t size)
{
	/* A writer that failed writes nothing more. */
	if (writer->error != 0)
		return 0;

	/* The rest of the buffer is too small. */
	if (size > writer->capacity - writer->size) {
		writer->error = EMSGSIZE;
		return 0;
	}

	/* The bytes fit. */
	return 1;
}

/* Tells whether size more bytes can be read, keeping the first failure. */
static int
reader_room(
	struct tpm2_reader *reader,
	size_t size)
{
	/* A reader that failed reads nothing more. */
	if (reader->error != 0)
		return 0;

	/* The rest of the bytes is too short. */
	if (size > reader->size - reader->offset) {
		reader->error = EBADMSG;
		return 0;
	}

	/* The bytes are there. */
	return 1;
}

/* Tells whether a code of a command that sets up keys says that an algorithm is missing. */
static int
code_is_unfit(
	uint32_t command,
	uint32_t base)
{
	/* Only the commands that choose the algorithms say so. */
	if (command != TPM2_CC_CREATE_PRIMARY &&
	    command != TPM2_CC_START_AUTH_SESSION &&
	    command != TPM2_CC_CREATE)
		return 0;

	/* The symmetric cipher, the curve, the key's algorithm, or a value of them. */
	if (base == RC_SYMMETRIC)
		return 1;
	else if (base == RC_CURVE)
		return 1;
	else if (base == RC_ASYMMETRIC)
		return 1;
	else if (base == RC_VALUE)
		return 1;

	/* Another failure of the command. */
	return 0;
}
