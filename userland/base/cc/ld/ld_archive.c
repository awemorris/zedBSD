/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The archive reader of the linker: the archive format of the System V ABI
 * (the "!<arch>\n" magic, 60-byte member headers of printable ASCII,
 * members on even offsets, the "//" table of long names referred to as
 * "/offset"), plus the BSD long-name form "#1/length" (the name in the
 * first length bytes of the member) that the tree's own ar writes.
 *
 * The bytes are untrusted: every header field and size is checked before
 * use and the reader always ends.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "ld/ld.h"

/*
 * The archive magic and the member header layout.
 *
 * Values referenced: [GABI] 4.1, chapter 7 "Archive File", Figure 7-1 <ar.h>: ARMAG "!<arch>\n",
 * SARMAG 8, ARFMAG "`\n"; struct ar_hdr ar_name[16], ar_date[12], ar_uid[6], ar_gid[6],
 * ar_mode[8], ar_size[10], ar_fmag[2] (60 bytes).
 */
#define LK_AR_MAGIC		"!<arch>\n"
#define LK_AR_MAGIC_SIZE	8U
#define LK_AR_HEADER_SIZE	60U
#define LK_AR_NAME_OFFSET	0U
#define LK_AR_NAME_SIZE		16U
#define LK_AR_SIZE_OFFSET	48U
#define LK_AR_SIZE_SIZE		10U
#define LK_AR_FMAG_OFFSET	58U

static int ar_decimal(const unsigned char *field, size_t width, uint64_t *value);
static int ar_name_equals(const unsigned char *name_field, const char *text);
static int ar_is_bookkeeping(const unsigned char *name_field);
static const char *ar_short_name(struct zc_arena *arena, const unsigned char *name_field);
static const char *ar_table_name(struct zc_arena *arena, const unsigned char *names, size_t names_size, uint64_t offset);
static const char *ar_bsd_name(struct zc_arena *arena, const unsigned char *data, size_t length);

/*
 * Reads the members of an archive from its bytes.
 */
int
lk_ar_read(
	const unsigned char *bytes,
	size_t size,
	const char *path,
	struct zc_arena *arena,
	struct zc_vec *members,
	struct zc_diag *diag)
{
	struct lk_ar_member *member;
	const unsigned char *header;
	const unsigned char *member_data;
	const unsigned char *names;
	const char *name;
	size_t names_size;
	size_t position;
	size_t data_size;
	uint64_t member_size;
	uint64_t number;
	int status;
	int bookkeeping;

	/* The first eight bytes are the archive magic. */
	if (size < LK_AR_MAGIC_SIZE || memcmp(bytes, LK_AR_MAGIC, LK_AR_MAGIC_SIZE) != 0) {
		zc_error(diag, NULL, "%s: not an archive (the magic is missing)", path);
		return -1;
	}

	/* Walks the members: each is a 60-byte header and its bytes, the next header on an even offset. */
	names = NULL;
	names_size = 0;
	position = LK_AR_MAGIC_SIZE;
	while (position < size) {
		/* The header must lie inside the archive and end with the header magic. */
		if (size - position < LK_AR_HEADER_SIZE) {
			zc_error(diag, NULL, "%s: archive member header at offset %lu is cut short", path, (unsigned long)position);
			return -1;
		}
		header = bytes + position;
		if (header[LK_AR_FMAG_OFFSET] != '`' || header[LK_AR_FMAG_OFFSET + 1U] != '\n') {
			zc_error(diag, NULL, "%s: archive member header at offset %lu is damaged", path, (unsigned long)position);
			return -1;
		}

		/* The size field is a decimal number, and the member's bytes must lie inside the archive. */
		status = ar_decimal(header + LK_AR_SIZE_OFFSET, LK_AR_SIZE_SIZE, &member_size);
		if (status != 0) {
			zc_error(diag, NULL, "%s: archive member at offset %lu has a size that is not a number", path, (unsigned long)position);
			return -1;
		}
		if (member_size > (uint64_t)(size - position - LK_AR_HEADER_SIZE)) {
			zc_error(diag, NULL, "%s: archive member at offset %lu extends past the end of the file", path, (unsigned long)position);
			return -1;
		}
		member_data = header + LK_AR_HEADER_SIZE;
		data_size = (size_t)member_size;

		/* The next header follows the bytes, after one pad byte when their size is odd (a missing last pad is accepted). */
		position = position + LK_AR_HEADER_SIZE + data_size;
		if ((data_size & 1U) != 0 && position < size)
			position++;

		/* The symbol table and the long-name table are bookkeeping, not members; the table is kept for "/offset" names. */
		bookkeeping = ar_is_bookkeeping(header + LK_AR_NAME_OFFSET);
		if (bookkeeping != 0) {
			if (ar_name_equals(header + LK_AR_NAME_OFFSET, "//") != 0) {
				if (names != NULL) {
					zc_error(diag, NULL, "%s: archive has more than one table of long names", path);
					return -1;
				}
				names = member_data;
				names_size = data_size;
			}
			continue;
		}

		/* Finds the member's name in the form the header uses. */
		name = NULL;
		if (header[LK_AR_NAME_OFFSET] == '/') {
			/* "/offset": the name is in the table of long names. */
			status = ar_decimal(header + LK_AR_NAME_OFFSET + 1U, LK_AR_NAME_SIZE - 1U, &number);
			if (status != 0) {
				zc_error(diag, NULL, "%s: archive member has a name that is not valid", path);
				return -1;
			}
			if (names == NULL) {
				zc_error(diag, NULL, "%s: archive member names an entry of the long-name table, which is missing", path);
				return -1;
			}
			name = ar_table_name(arena, names, names_size, number);
			if (name == NULL) {
				zc_error(diag, NULL, "%s: archive member names a long name outside the long-name table", path);
				return -1;
			}
		} else if (header[LK_AR_NAME_OFFSET] == '#' && header[LK_AR_NAME_OFFSET + 1U] == '1' && header[LK_AR_NAME_OFFSET + 2U] == '/') {
			/* "#1/length": the name is the first length bytes of the member. */
			status = ar_decimal(header + LK_AR_NAME_OFFSET + 3U, LK_AR_NAME_SIZE - 3U, &number);
			if (status != 0) {
				zc_error(diag, NULL, "%s: archive member has a name length that is not a number", path);
				return -1;
			}
			if (number > (uint64_t)data_size) {
				zc_error(diag, NULL, "%s: archive member has a name longer than the member", path);
				return -1;
			}
			name = ar_bsd_name(arena, member_data, (size_t)number);
			member_data = member_data + (size_t)number;
			data_size = data_size - (size_t)number;

			/* The BSD symbol tables are named this way too. */
			if (strcmp(name, "__.SYMDEF") == 0 || strcmp(name, "__.SYMDEF SORTED") == 0)
				continue;
		} else {
			/* "name/": the name is in the header. */
			name = ar_short_name(arena, header + LK_AR_NAME_OFFSET);
		}

		/* A member needs a name to be told apart. */
		if (name[0] == '\0') {
			zc_error(diag, NULL, "%s: archive member has an empty name", path);
			return -1;
		}

		/* Records the member. */
		member = zc_vec_push(members);
		member->name = name;
		member->data = member_data;
		member->size = data_size;
	}

	/* Succeeded: every member was read in archive order. */
	return 0;
}

/* Reads a blank-padded decimal header field: 0, or -1 when it is not one. */
static int
ar_decimal(
	const unsigned char *field,
	size_t width,
	uint64_t *value)
{
	uint64_t result;
	uint64_t digit;
	size_t index;
	size_t digits;

	/* Reads the digits that start the field. */
	result = 0;
	digits = 0;
	index = 0;
	while (index < width && field[index] >= '0' && field[index] <= '9') {
		digit = (uint64_t)(field[index] - '0');

		/* A number that does not fit 64 bits is not a size or an offset of any archive. */
		if (result > (UINT64_MAX - digit) / 10U)
			return -1;

		result = result * 10U + digit;
		digits++;
		index++;
	}

	/* A field has at least one digit. */
	if (digits == 0)
		return -1;

	/* Only blanks may follow the digits. */
	while (index < width && field[index] == ' ')
		index++;
	if (index != width)
		return -1;

	/* Succeeded: the number the field holds. */
	*value = result;
	return 0;
}

/* Tells whether the name field, without its trailing blanks, is exactly text: 1 or 0. */
static int
ar_name_equals(
	const unsigned char *name_field,
	const char *text)
{
	size_t length;
	size_t text_length;

	/* Drops the blanks that pad the field to 16 bytes. */
	length = LK_AR_NAME_SIZE;
	while (length > 0 && name_field[length - 1U] == ' ')
		length--;

	/* The text must be as long as what is left, and the same bytes. */
	text_length = strlen(text);
	if (text_length != length)
		return 0;
	if (memcmp(name_field, text, length) != 0)
		return 0;

	/* The field names exactly this text. */
	return 1;
}

/* Tells whether a member is the symbol table, the long-name table or a BSD symbol table. */
static int
ar_is_bookkeeping(
	const unsigned char *name_field)
{
	/* The System V symbol table. */
	if (ar_name_equals(name_field, "/") != 0)
		return 1;

	/* The table of long names. */
	if (ar_name_equals(name_field, "//") != 0)
		return 1;

	/* The symbol table of an archive with 64-bit offsets. */
	if (ar_name_equals(name_field, "/SYM64/") != 0)
		return 1;

	/* The BSD symbol tables. */
	if (ar_name_equals(name_field, "__.SYMDEF") != 0)
		return 1;
	if (ar_name_equals(name_field, "__.SYMDEF SORTED") != 0)
		return 1;

	/* Any other name is a member. */
	return 0;
}

/* Returns a name stored in the header, without its '/' and blanks. */
static const char *
ar_short_name(
	struct zc_arena *arena,
	const unsigned char *name_field)
{
	const char *name;
	size_t length;

	/* The name ends at the first '/', or fills the field. */
	length = 0;
	while (length < LK_AR_NAME_SIZE && name_field[length] != '/')
		length++;

	/* A name written without '/' is padded with blanks. */
	while (length > 0 && name_field[length - 1U] == ' ')
		length--;

	/* Copies the name into the arena. */
	name = zc_arena_strndup(arena, (const char *)name_field, length);

	/* Succeeded: the name, ended by a NUL. */
	return name;
}

/* Returns the "//" table name at offset, ended by "/\n", or NULL. */
static const char *
ar_table_name(
	struct zc_arena *arena,
	const unsigned char *names,
	size_t names_size,
	uint64_t offset)
{
	const char *name;
	size_t start;
	size_t end;

	/* The offset must lie inside the table. */
	if (offset >= (uint64_t)names_size)
		return NULL;
	start = (size_t)offset;

	/* The entry ends at its newline (or at the end of the table). */
	end = start;
	while (end < names_size && names[end] != '\n' && names[end] != '\0')
		end++;

	/* Each entry ends with the '/' that precedes its newline. */
	if (end > start && names[end - 1U] == '/')
		end--;

	/* An entry has a name. */
	if (end == start)
		return NULL;

	/* Copies the name into the arena. */
	name = zc_arena_strndup(arena, (const char *)(names + start), end - start);

	/* Succeeded: the name, ended by a NUL. */
	return name;
}

/* Returns the BSD name stored in the first length bytes of a member, ended at the first NUL. */
static const char *
ar_bsd_name(
	struct zc_arena *arena,
	const unsigned char *data,
	size_t length)
{
	const char *name;
	size_t used;

	/* The name is padded with NUL bytes. */
	used = 0;
	while (used < length && data[used] != '\0')
		used++;

	/* Copies the name into the arena. */
	name = zc_arena_strndup(arena, (const char *)data, used);

	/* Succeeded: the name, ended by a NUL. */
	return name;
}
