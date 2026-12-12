/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A package file read into memory as a plain ustar archive.
 *
 * The file is gzip-compressed; the installer helper's inflate (shared with
 * sysinst, unpack.c) undoes that, and its ustar reader is what makes the
 * archive's entries.  That reader accepts only plain relative paths, and
 * an archive written by tar or pax may name its members "./usr/..." (and
 * the top directory "./"), so the inflated archive is first rewritten in
 * place with the leading "./" taken off each name and the entry for "./"
 * dropped.  Nothing else is changed: sizes, modes and contents stay as the
 * package has them.
 */

#include "pkg.h"

#include "../../desktop/installer/admin/unpack.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The ustar header's fields (POSIX.1, pax "ustar Interchange Format"). */
#define ARCHIVE_BLOCK		512U
#define ARCHIVE_NAME		0U
#define ARCHIVE_NAME_SIZE	100U
#define ARCHIVE_SIZE		124U
#define ARCHIVE_SIZE_SIZE	12U
#define ARCHIVE_CHECKSUM	148U
#define ARCHIVE_CHECKSUM_SIZE	8U
#define ARCHIVE_PREFIX		345U
#define ARCHIVE_PREFIX_SIZE	155U

static int archive_normalize(uint8_t *archive, size_t *length);
static int archive_entry_size(const uint8_t *header, uint64_t *size);
static void archive_strip_dot(uint8_t *field, size_t capacity);
static int archive_field_empty(const uint8_t *field, size_t capacity);
static void archive_set_checksum(uint8_t *header);

/*
 * Reads a package file into a plain ustar archive in memory.
 *
 * The caller frees the archive.  A file that is not gzip, is larger than
 * the limits, or holds an archive that is not ustar is refused with EINVAL
 * or EFBIG, after saying so.
 */
int
archive_load(
	const char *path,
	uint8_t **archive,
	size_t *length)
{
	uint8_t *packed;
	uint8_t *inflated;
	size_t packed_length;
	size_t inflated_length;
	char *text;
	int error;

	/* Clears the results until the archive is made. */
	*archive = NULL;
	*length = 0;

	/* Reads the compressed file. */
	error = pkg_read_file(path, PKG_PACKAGE_FILE_MAX, &text, &packed_length);
	if (error != 0)
		return error;
	packed = (uint8_t *)text;

	/* Undoes the gzip wrapper. */
	error = unpack_gunzip(packed, packed_length, PKG_ARCHIVE_MAX, &inflated, &inflated_length);
	free(packed);
	if (error != 0) {
		pkg_error("%s: not a package file (%s)", path, strerror(error));
		return error;
	}

	/* Takes the "./" off the names the archive gives. */
	error = archive_normalize(inflated, &inflated_length);
	if (error != 0) {
		pkg_error("%s: not a valid ustar archive", path);
		free(inflated);
		return error;
	}

	/* Hands the archive to the caller. */
	*archive = inflated;
	*length = inflated_length;

	/* Succeeded: the archive is in memory. */
	return 0;
}

/*
 * Rewrites an archive's names without their leading "./".
 *
 * The entries are copied down over the ones dropped, so the archive only
 * shrinks.  The archive ends at one zero block, which is what the reader
 * stops at.
 */
static int
archive_normalize(
	uint8_t *archive,
	size_t *length)
{
	uint8_t *header;
	uint64_t size;
	size_t read_offset;
	size_t write_offset;
	size_t padded;
	size_t total;
	size_t i;
	int drop;
	int name_empty;
	int prefix_empty;
	int error;

	/* Walks the entries until the first zero block. */
	read_offset = 0;
	write_offset = 0;
	for (;;) {
		if (*length - read_offset < ARCHIVE_BLOCK)
			return EINVAL;
		header = archive + read_offset;

		/* The zero block that ends the archive. */
		for (i = 0; i < ARCHIVE_BLOCK; i++) {
			if (header[i] != 0U)
				break;
		}
		if (i == ARCHIVE_BLOCK)
			break;

		/* How much data follows the header, padded to whole blocks. */
		error = archive_entry_size(header, &size);
		if (error != 0)
			return error;
		if (size > (uint64_t)(*length - read_offset - ARCHIVE_BLOCK))
			return EINVAL;
		padded = ((size_t)size + ARCHIVE_BLOCK - 1U) / ARCHIVE_BLOCK * ARCHIVE_BLOCK;
		total = ARCHIVE_BLOCK + padded;
		if (total > *length - read_offset)
			return EINVAL;

		/* Takes the "./" off the prefix and the name. */
		drop = 0;
		archive_strip_dot(header + ARCHIVE_PREFIX, ARCHIVE_PREFIX_SIZE);
		archive_strip_dot(header + ARCHIVE_NAME, ARCHIVE_NAME_SIZE);

		/* An entry left with no name was the "./" directory itself. */
		name_empty = archive_field_empty(header + ARCHIVE_NAME, ARCHIVE_NAME_SIZE);
		prefix_empty = archive_field_empty(header + ARCHIVE_PREFIX, ARCHIVE_PREFIX_SIZE);
		if (name_empty) {
			if (!prefix_empty)
				return EINVAL;
			drop = 1;
		}

		/* Keeps the entry, moved down over what was dropped before it. */
		if (!drop) {
			archive_set_checksum(header);
			if (write_offset != read_offset)
				memmove(archive + write_offset, header, total);
			write_offset += total;
		}
		read_offset += total;
	}

	/* Ends the archive with one zero block (the room is there: it only shrank). */
	memset(archive + write_offset, 0, ARCHIVE_BLOCK);
	*length = write_offset + ARCHIVE_BLOCK;

	/* Succeeded: the archive has plain names. */
	return 0;
}

/* Reads the size field of a header, in octal. */
static int
archive_entry_size(
	const uint8_t *header,
	uint64_t *size)
{
	const uint8_t *field;
	uint64_t value;
	size_t i;

	/* Skips the spaces before the digits. */
	field = header + ARCHIVE_SIZE;
	i = 0;
	while (i < ARCHIVE_SIZE_SIZE && field[i] == ' ')
		i++;
	if (i == ARCHIVE_SIZE_SIZE ||
	    field[i] < '0' ||
	    field[i] > '7')
		return EINVAL;

	/* Adds each digit, refusing a value past 64 bits. */
	value = 0;
	while (i < ARCHIVE_SIZE_SIZE &&
	       field[i] >= '0' &&
	       field[i] <= '7') {
		if (value > (UINT64_MAX >> 3))
			return EINVAL;
		value = value << 3 | (uint64_t)(field[i] - '0');
		i++;
	}

	/* Only spaces and NULs may follow. */
	while (i < ARCHIVE_SIZE_SIZE) {
		if (field[i] != ' ' && field[i] != '\0')
			return EINVAL;
		i++;
	}

	/* Reports the size. */
	*size = value;

	/* Succeeded: the size is read. */
	return 0;
}

/*
 * Takes each leading "./" (and a lone ".") off a name field.
 *
 * The rest of the field moves down and its end is filled with NULs.
 */
static void
archive_strip_dot(
	uint8_t *field,
	size_t capacity)
{
	size_t length;

	/* Measures the text in the field, which need not end in a NUL. */
	length = 0;
	while (length < capacity && field[length] != 0U)
		length++;

	/* Takes off each leading "./". */
	while (length >= 2U &&
	       field[0] == '.' &&
	       field[1] == '/') {
		memmove(field, field + 2, length - 2U);
		memset(field + length - 2U, 0, capacity - (length - 2U));
		length -= 2U;
	}

	/* A lone "." names the directory itself. */
	if (length == 1U && field[0] == '.')
		field[0] = '\0';
}

/* Tells whether a name field holds no text. */
static int
archive_field_empty(
	const uint8_t *field,
	size_t capacity)
{
	/* A field with nothing before its first NUL is empty. */
	if (capacity == 0U || field[0] == 0U)
		return 1;

	/* The field holds text. */
	return 0;
}

/* Writes the header's checksum: the sum of its bytes with the field as spaces, six octal digits, a NUL and a space. */
static void
archive_set_checksum(
	uint8_t *header)
{
	unsigned sum;
	size_t i;

	/* Counts the checksum field's bytes as spaces. */
	memset(header + ARCHIVE_CHECKSUM, ' ', ARCHIVE_CHECKSUM_SIZE);
	sum = 0;
	for (i = 0; i < ARCHIVE_BLOCK; i++)
		sum += header[i];

	/* Writes the sum as six octal digits, a NUL and a space. */
	for (i = 0; i < 6U; i++)
		header[ARCHIVE_CHECKSUM + 5U - i] = (uint8_t)('0' + ((sum >> (3U * i)) & 7U));
	header[ARCHIVE_CHECKSUM + 6U] = '\0';
	header[ARCHIVE_CHECKSUM + 7U] = ' ';
}
