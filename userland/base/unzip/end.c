/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Finds the central directory of a ZIP archive from the end of central
 * directory record at the end of the file, and from the Zip64 record and
 * locator when the archive has them.  Data put before the archive (a
 * self-extracting program) is found out from where the directory really is.
 */

#include "userland/base/unzip/unzip.h"
#include "userland/base/unzip/records.h"

#include <stdlib.h>
#include <string.h>

/* The longest comment the end record can carry. */
#define ZIP_COMMENT_MAX		65535U

static int examine_end(const struct unzip_archive *archive, const unsigned char *tail, off_t tail_start, size_t position, struct unzip_directory *found);
static int examine_end64(const struct unzip_archive *archive, uint64_t locator, uint64_t declared, uint64_t *record_at, unsigned char *record);

/*
 * Finds the end record from the end of the file backwards.
 *
 * Returns UNZIP_END_FOUND with the directory's place filled in,
 * UNZIP_END_SPLIT for an archive split over several files, or
 * UNZIP_END_NONE.
 */
int
unzip_find_directory(
	const struct unzip_archive *archive,
	struct unzip_directory *found)
{
	unsigned char *tail;
	size_t tail_size;
	off_t tail_start;
	size_t position;
	unsigned int comment;
	int split;
	int verdict;
	int error;

	/* The end record and the longest comment, and the Zip64 locator before them. */
	tail_size = ZIP_END_SIZE + ZIP_COMMENT_MAX + ZIP_LOCATOR_SIZE;
	if (archive->length < (off_t)tail_size)
		tail_size = (size_t)archive->length;
	if (tail_size < ZIP_END_SIZE)
		return UNZIP_END_NONE;
	tail_start = archive->length - (off_t)tail_size;

	/* Takes the tail of the file. */
	tail = malloc(tail_size);
	if (tail == NULL)
		return UNZIP_END_NONE;
	error = unzip_read_at(archive->fd, tail, tail_size, tail_start);
	if (error != 0) {
		free(tail);
		return UNZIP_END_NONE;
	}

	/*
	 * Tries every signature whose comment reaches exactly the end of the file,
	 * the last one first; one inside a comment does not describe a directory
	 * and is passed over.
	 */
	split = 0;
	verdict = UNZIP_END_NONE;
	position = tail_size - ZIP_END_SIZE + 1U;
	while (position > 0) {
		position--;
		if (unzip_get32(tail + position) != ZIP_END)
			continue;
		comment = unzip_get16(tail + position + 20);
		if (position + ZIP_END_SIZE + comment != tail_size)
			continue;
		verdict = examine_end(archive, tail, tail_start, position, found);
		if (verdict == UNZIP_END_FOUND)
			break;
		if (verdict == UNZIP_END_SPLIT)
			split = 1;
	}

	/* The tail is no longer needed. */
	free(tail);

	/* A good candidate is the answer. */
	if (verdict == UNZIP_END_FOUND)
		return UNZIP_END_FOUND;

	/* A split archive is told apart from a damaged one. */
	if (split != 0)
		return UNZIP_END_SPLIT;

	/* No end record describes a directory. */
	return UNZIP_END_NONE;
}

/* Checks that one end record describes a central directory in this file. */
static int
examine_end(
	const struct unzip_archive *archive,
	const unsigned char *tail,
	off_t tail_start,
	size_t position,
	struct unzip_directory *found)
{
	const unsigned char *end;
	unsigned char record[ZIP_END64_SIZE];
	unsigned char signature[4];
	uint64_t end_at;
	uint64_t record_at;
	uint64_t size;
	uint64_t offset;
	unsigned int disk;
	unsigned int directory_disk;
	int zip64;
	int error;

	/* The values of the classic record. */
	end = tail + position;
	end_at = (uint64_t)tail_start + position;
	disk = unzip_get16(end + 4);
	directory_disk = unzip_get16(end + 6);
	size = unzip_get32(end + 12);
	offset = unzip_get32(end + 16);

	/* A Zip64 locator just before it gives the record with the full values. */
	zip64 = 0;
	if (position >= ZIP_LOCATOR_SIZE && unzip_get32(end - ZIP_LOCATOR_SIZE) == ZIP_LOCATOR) {
		/* More than one disk in all is a split archive. */
		if (unzip_get32(end - ZIP_LOCATOR_SIZE + 16) > 1U)
			return UNZIP_END_SPLIT;
		zip64 = examine_end64(archive,
				      end_at - ZIP_LOCATOR_SIZE,
				      unzip_get64(end - ZIP_LOCATOR_SIZE + 8),
				      &record_at,
				      record);
	}

	/* The Zip64 record replaces the classic values and ends the directory. */
	if (zip64 != 0) {
		disk = unzip_get32(record + 16);
		directory_disk = unzip_get32(record + 20);
		size = unzip_get64(record + 40);
		offset = unzip_get64(record + 48);
		end_at = record_at;
	} else if (size == ZIP_FULL32 || offset == ZIP_FULL32) {
		return UNZIP_END_NONE;
	}

	/* A directory on another disk cannot be read from this file. */
	if (disk != 0 || directory_disk != 0)
		return UNZIP_END_SPLIT;

	/*
	 * The directory ends where the end record begins.  What the archive says
	 * of its place may be less by the length of data put before the archive
	 * (a self-extracting program), never more.
	 */
	if (size > end_at)
		return UNZIP_END_NONE;
	if (offset > end_at - size)
		return UNZIP_END_NONE;

	/* A directory that is not empty begins with a central record. */
	if (size != 0) {
		if (size < ZIP_CENTRAL_SIZE)
			return UNZIP_END_NONE;
		error = unzip_read_at(archive->fd, signature, sizeof(signature), (off_t)(end_at - size));
		if (error != 0)
			return UNZIP_END_NONE;
		if (unzip_get32(signature) != ZIP_CENTRAL)
			return UNZIP_END_NONE;
	}

	/* Reports the place. */
	found->start = end_at - size;
	found->size = size;
	found->shift = end_at - size - offset;

	/* Succeeded: this end record is the archive's. */
	return UNZIP_END_FOUND;
}

/* Reads the Zip64 end record a locator names; returns 1 when there is one. */
static int
examine_end64(
	const struct unzip_archive *archive,
	uint64_t locator,
	uint64_t declared,
	uint64_t *record_at,
	unsigned char *record)
{
	uint64_t places[2];
	int i;
	int error;

	/* The recorded place, and the usual one just before the locator when data precedes the archive. */
	places[0] = declared;
	places[1] = locator;
	if (locator >= ZIP_END64_SIZE)
		places[1] = locator - ZIP_END64_SIZE;

	/* The first of the two that holds the signature is the record. */
	for (i = 0; i < 2; i++) {
		if (locator < ZIP_END64_SIZE || places[i] > locator - ZIP_END64_SIZE)
			continue;
		error = unzip_read_at(archive->fd, record, ZIP_END64_SIZE, (off_t)places[i]);
		if (error != 0)
			continue;
		if (unzip_get32(record) != ZIP_END64)
			continue;
		*record_at = places[i];

		/* Succeeded: the full values are in record. */
		return 1;
	}

	/* No Zip64 record. */
	return 0;
}
