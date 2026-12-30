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
 * Not implemented yet.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>

/*
 * Writes one byte.
 */
void
tpm2_write_u8(
	struct tpm2_writer *writer,
	uint8_t value)
{
	(void)writer;
	(void)value;
}

/*
 * Writes 2 bytes, big endian.
 */
void
tpm2_write_u16(
	struct tpm2_writer *writer,
	uint16_t value)
{
	(void)writer;
	(void)value;
}

/*
 * Writes 4 bytes, big endian.
 */
void
tpm2_write_u32(
	struct tpm2_writer *writer,
	uint32_t value)
{
	(void)writer;
	(void)value;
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
	(void)writer;
	(void)bytes;
	(void)size;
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
	(void)writer;
	(void)bytes;
	(void)size;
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
	(void)writer;
	(void)data;
	(void)capacity;
	(void)tag;
	(void)command;
}

/*
 * Puts the command's size into its header.
 */
int
tpm2_command_end(
	struct tpm2_writer *writer)
{
	(void)writer;

	/* Not implemented yet. */
	return ENOSYS;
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
	(void)reader;
	(void)data;
	(void)size;
	(void)tag;
	(void)code;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reads one byte.
 */
uint8_t
tpm2_read_u8(
	struct tpm2_reader *reader)
{
	(void)reader;

	/* Not implemented yet. */
	return 0U;
}

/*
 * Reads 2 bytes, big endian.
 */
uint16_t
tpm2_read_u16(
	struct tpm2_reader *reader)
{
	(void)reader;

	/* Not implemented yet. */
	return 0U;
}

/*
 * Reads 4 bytes, big endian.
 */
uint32_t
tpm2_read_u32(
	struct tpm2_reader *reader)
{
	(void)reader;

	/* Not implemented yet. */
	return 0U;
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
	(void)reader;
	(void)bytes;
	(void)size;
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
	(void)reader;
	(void)limit;
	(void)size;

	/* Not implemented yet. */
	return NULL;
}

/*
 * Tells what a response code means for the command it answered.
 */
int
tpm2_code_result(
	uint32_t command,
	uint32_t code)
{
	(void)command;
	(void)code;

	/* Not implemented yet. */
	return TPM2_RESULT_DEVICE;
}
