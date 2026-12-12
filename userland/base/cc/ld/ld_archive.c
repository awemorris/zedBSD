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

ZC_STUB_STATIC static int ar_decimal(const unsigned char *field, size_t width, uint64_t *value);
ZC_STUB_STATIC static int ar_is_bookkeeping(const unsigned char *name_field);
ZC_STUB_STATIC static const char *ar_short_name(struct zc_arena *arena, const unsigned char *name_field);
ZC_STUB_STATIC static const char *ar_table_name(struct zc_arena *arena, const unsigned char *names, size_t names_size, uint64_t offset);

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
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(members);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Reads a blank-padded decimal header field: 0, or -1 when it is not one. */
ZC_STUB_STATIC static int
ar_decimal(
	const unsigned char *field,
	size_t width,
	uint64_t *value)
{
	ZC_UNUSED_PARAMETER(field);
	ZC_UNUSED_PARAMETER(width);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return -1;
}

/* Tells whether a member is the symbol table, the long-name table or a BSD symbol table. */
ZC_STUB_STATIC static int
ar_is_bookkeeping(
	const unsigned char *name_field)
{
	ZC_UNUSED_PARAMETER(name_field);

	ZC_STUB();
	return 0;
}

/* Returns a name stored in the header, without its '/' and blanks. */
ZC_STUB_STATIC static const char *
ar_short_name(
	struct zc_arena *arena,
	const unsigned char *name_field)
{
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(name_field);

	ZC_STUB();
	return NULL;
}

/* Returns the "//" table name at offset, ended by "/\n", or NULL. */
ZC_STUB_STATIC static const char *
ar_table_name(
	struct zc_arena *arena,
	const unsigned char *names,
	size_t names_size,
	uint64_t offset)
{
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(names);
	ZC_UNUSED_PARAMETER(names_size);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return NULL;
}
