/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The records of the ZIP format (PKWARE's APPNOTE), shared by end.c, which
 * finds the central directory, and directory.c, which reads it.
 */

#ifndef USERLAND_UNZIP_RECORDS_H
#define USERLAND_UNZIP_RECORDS_H

#include <stdint.h>

/* The record signatures, as they read in little-endian order. */
#define ZIP_LOCAL		0x04034b50U
#define ZIP_CENTRAL		0x02014b50U
#define ZIP_SIGNED		0x05054b50U
#define ZIP_END			0x06054b50U
#define ZIP_END64		0x06064b50U
#define ZIP_LOCATOR		0x07064b50U

/* The fixed lengths of the records. */
#define ZIP_LOCAL_SIZE		30U
#define ZIP_CENTRAL_SIZE	46U
#define ZIP_END_SIZE		22U
#define ZIP_END64_SIZE		56U
#define ZIP_LOCATOR_SIZE	20U

/* A field this large says that the Zip64 record or field has the value. */
#define ZIP_FULL32		0xffffffffU
#define ZIP_FULL16		0xffffU

/* What unzip_find_directory reports. */
#define UNZIP_END_FOUND		0
#define UNZIP_END_NONE		1
#define UNZIP_END_SPLIT		2

struct unzip_archive;

/* Where the central directory lies and how far every recorded position is off. */
struct unzip_directory {
	uint64_t start;
	uint64_t size;
	uint64_t shift;
};

int unzip_find_directory(const struct unzip_archive *archive, struct unzip_directory *found);

unsigned int unzip_get16(const unsigned char *bytes);
uint32_t unzip_get32(const unsigned char *bytes);
uint64_t unzip_get64(const unsigned char *bytes);

#endif
