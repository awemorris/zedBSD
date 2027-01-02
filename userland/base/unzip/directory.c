/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the central directory of a ZIP archive (end.c finds it) with its
 * extra fields, and the local headers, which only say where each entry's
 * data begins.  The local headers may be left to be read entry by entry.
 *
 * Nothing the archive says about sizes or counts is trusted: every position
 * is checked against the file before it is used, the entries are counted by
 * walking the directory, and entries whose data overlap make the whole
 * archive refused (the shape of a decompression bomb).
 */

#include "userland/base/unzip/unzip.h"
#include "userland/base/unzip/records.h"

#include <zlib/zlib.h>

#include <stdlib.h>
#include <string.h>

/* The extra fields that are read. */
#define ZIP_EXTRA_ZIP64		0x0001U
#define ZIP_EXTRA_NTFS		0x000aU
#define ZIP_EXTRA_TIMESTAMP	0x5455U
#define ZIP_EXTRA_UNICODE_PATH	0x7075U

/* The seconds from 1601 to 1970, the difference of the NTFS and Unix epochs. */
#define ZIP_NTFS_EPOCH		11644473600ULL

/* The span of one entry's header and data in the file. */
struct entry_span {
	off_t start;
	off_t end;
};

static int parse_directory(struct unzip_archive *archive, uint64_t shift);
static int parse_record(struct unzip_archive *archive, const unsigned char *record, struct unzip_entry *entry, uint64_t shift);
static int parse_extras(const unsigned char *record, struct unzip_entry *entry, uint64_t *unpacked, uint64_t *packed, uint64_t *local, unsigned int *disk);
static void place_record(const struct unzip_archive *archive, struct unzip_entry *entry);
static int mark_broken(struct unzip_entry *entry);
static int check_overlaps(const struct unzip_archive *archive);
static int compare_spans(const void *left, const void *right);
static time_t dos_time(unsigned int date, unsigned int clock);

/*
 * Reads the central directory of an archive and makes an entry from each of
 * its records.
 *
 * source, context, length, the bounds and later are set by the caller and the
 * rest is zero.
 *
 * Returns UNZIP_LOAD_OK, or why not.  unzip_unload releases what was made,
 * also after a failure.
 */
int
unzip_load(
	struct unzip_archive *archive)
{
	struct unzip_directory place;
	int found;
	int result;
	int error;

	/* Finds the end record and from it the central directory. */
	memset(&place, 0, sizeof(place));
	found = unzip_find_directory(archive, &place);
	if (found == UNZIP_END_SPLIT)
		return UNZIP_LOAD_SPLIT;
	if (found != UNZIP_END_FOUND)
		return UNZIP_LOAD_NONE;

	/* Refuses a directory that cannot be held in memory on this machine. */
	if (place.size > (uint64_t)(SIZE_MAX / (sizeof(struct unzip_entry) + 1U)))
		return UNZIP_LOAD_LARGE;

	/* Refuses one longer than the caller takes, before any memory is taken for it. */
	if (archive->central_max != 0 && place.size > (uint64_t)archive->central_max)
		return UNZIP_LOAD_LARGE;

	/* Takes a copy of the central directory, one byte more so that it is never empty. */
	archive->directory_start = (off_t)place.start;
	archive->central_size = (size_t)place.size;
	archive->central = malloc(archive->central_size + 1U);
	if (archive->central == NULL)
		return UNZIP_LOAD_MEMORY;

	/* Reads it whole. */
	error = unzip_read(archive, archive->central, archive->central_size, archive->directory_start);
	if (error != 0)
		return UNZIP_LOAD_READ;

	/* Makes the entries from the records. */
	result = parse_directory(archive, place.shift);
	if (result != UNZIP_LOAD_OK)
		return result;

	/* Entries that share data are what a decompression bomb is made of. */
	result = check_overlaps(archive);
	if (result != UNZIP_LOAD_OK)
		return result;

	/* Succeeded: the entries are ready, their names still unconverted. */
	return UNZIP_LOAD_OK;
}

/*
 * Releases what unzip_load and unzip_names made; the source stays.
 */
void
unzip_unload(
	struct unzip_archive *archive)
{
	size_t i;

	/* The converted names belong to the entries. */
	for (i = 0; i < archive->count; i++)
		free(archive->entries[i].name);

	/* The entries and the directory copy, so that a second call finds nothing. */
	free(archive->entries);
	free(archive->central);
	archive->entries = NULL;
	archive->count = 0;
	archive->central = NULL;
	archive->central_size = 0;
	archive->directory_start = 0;
}

/*
 * Reads the local header of an entry and learns where its data begins.
 *
 * Returns UNZIP_PLACE_OK with data filled in, UNZIP_PLACE_BROKEN with the
 * entry marked broken, or UNZIP_PLACE_UNREAD with nothing changed, so that
 * it can be asked again.  An entry whose place is known is not read again.
 */
int
unzip_entry_place(
	const struct unzip_archive *archive,
	struct unzip_entry *entry)
{
	unsigned char header[ZIP_LOCAL_SIZE];
	off_t skip;
	off_t data;
	int error;
	int result;

	/* A broken entry stays broken. */
	if (entry->broken != 0)
		return UNZIP_PLACE_BROKEN;

	/* A place that is known needs no reading. */
	if (entry->unplaced == 0)
		return UNZIP_PLACE_OK;

	/* The header, and the data after it, lie before the central directory. */
	if (entry->local > archive->directory_start - (off_t)ZIP_LOCAL_SIZE) {
		result = mark_broken(entry);
		return result;
	}

	/* A header that cannot be read says nothing of the entry. */
	error = unzip_read(archive, header, sizeof(header), entry->local);
	if (error != 0)
		return UNZIP_PLACE_UNREAD;

	/* What is there must be a local header. */
	if (unzip_get32(header) != ZIP_LOCAL) {
		result = mark_broken(entry);
		return result;
	}

	/* The local name and extra may differ in length from the central ones. */
	skip = (off_t)ZIP_LOCAL_SIZE + (off_t)unzip_get16(header + 26) + (off_t)unzip_get16(header + 28);
	if (skip > archive->directory_start - entry->local) {
		result = mark_broken(entry);
		return result;
	}

	/* The data, all of it, lies before the central directory too. */
	data = entry->local + skip;
	if (entry->packed > archive->directory_start - data) {
		result = mark_broken(entry);
		return result;
	}

	/* Succeeded: the entry lies where it says. */
	entry->data = data;
	entry->unplaced = 0;
	return UNZIP_PLACE_OK;
}

/*
 * Reads exactly size bytes of an archive at position from its source.
 *
 * Returns 0, or -1 when the source cannot give them.
 */
int
unzip_read(
	const struct unzip_archive *archive,
	void *buffer,
	size_t size,
	off_t position)
{
	int failed;

	/* Asks the source for exactly these bytes. */
	failed = archive->source(archive->context, buffer, size, position);
	if (failed != 0)
		return -1;

	/* Succeeded: the buffer is full. */
	return 0;
}

/*
 * Reads a 16-bit little-endian value.
 */
unsigned int
unzip_get16(
	const unsigned char *bytes)
{
	/* Low byte first. */
	return (unsigned int)bytes[0] | ((unsigned int)bytes[1] << 8);
}

/*
 * Reads a 32-bit little-endian value.
 */
uint32_t
unzip_get32(
	const unsigned char *bytes)
{
	/* Low half first. */
	return (uint32_t)unzip_get16(bytes) | ((uint32_t)unzip_get16(bytes + 2) << 16);
}

/*
 * Reads a 64-bit little-endian value.
 */
uint64_t
unzip_get64(
	const unsigned char *bytes)
{
	/* Low half first. */
	return (uint64_t)unzip_get32(bytes) | ((uint64_t)unzip_get32(bytes + 4) << 32);
}

/* Makes an entry from each central record; returns UNZIP_LOAD_*. */
static int
parse_directory(
	struct unzip_archive *archive,
	uint64_t shift)
{
	const unsigned char *record;
	size_t position;
	size_t left;
	size_t length;
	size_t room;
	int error;

	/* Each record takes at least its fixed part, which bounds how many there are. */
	room = archive->central_size / ZIP_CENTRAL_SIZE + 1U;

	/* Never makes room for more entries than the caller takes. */
	if (archive->count_max != 0 && room > archive->count_max)
		room = archive->count_max;
	archive->entries = calloc(room, sizeof(*archive->entries));
	if (archive->entries == NULL)
		return UNZIP_LOAD_MEMORY;

	/* Walks the records to the end of the directory; the recorded count is not used. */
	position = 0;
	while (position < archive->central_size) {
		record = archive->central + position;
		left = archive->central_size - position;

		/* A digital signature may follow the last record. */
		if (left >= 4U && unzip_get32(record) == ZIP_SIGNED)
			break;

		/* A record begins with its signature and its fixed part. */
		if (left < ZIP_CENTRAL_SIZE)
			return UNZIP_LOAD_DAMAGED;
		if (unzip_get32(record) != ZIP_CENTRAL)
			return UNZIP_LOAD_DAMAGED;

		/* The name, the extra fields and the comment follow it, within the directory. */
		length = (size_t)ZIP_CENTRAL_SIZE + unzip_get16(record + 28) + unzip_get16(record + 30) + unzip_get16(record + 32);
		if (length > left)
			return UNZIP_LOAD_DAMAGED;

		/* A record past the last entry the caller takes refuses the archive. */
		if (archive->count_max != 0 && archive->count == archive->count_max)
			return UNZIP_LOAD_LARGE;

		/* Reads the record into the next entry. */
		error = parse_record(archive, record, &archive->entries[archive->count], shift);
		if (error != UNZIP_SUCCESS)
			return UNZIP_LOAD_DAMAGED;

		archive->count++;
		position += length;
	}

	/* Succeeded: every record has an entry. */
	return UNZIP_LOAD_OK;
}

/* Reads one central record; returns an exit status. */
static int
parse_record(
	struct unzip_archive *archive,
	const unsigned char *record,
	struct unzip_entry *entry,
	uint64_t shift)
{
	uint64_t unpacked;
	uint64_t packed;
	uint64_t local;
	unsigned int disk;
	int error;

	/* The fixed fields. */
	entry->host = (unsigned int)record[5];
	entry->flags = unzip_get16(record + 8);
	entry->method = unzip_get16(record + 10);
	entry->crc = unzip_get32(record + 16);
	packed = unzip_get32(record + 20);
	unpacked = unzip_get32(record + 24);
	disk = unzip_get16(record + 34);
	entry->external = unzip_get32(record + 38);
	local = unzip_get32(record + 42);

	/* The name as it is recorded. */
	entry->raw = record + ZIP_CENTRAL_SIZE;
	entry->raw_length = unzip_get16(record + 28);

	/* The time of the DOS fields, which the extra fields may improve on. */
	entry->mtime = dos_time(unzip_get16(record + 14), unzip_get16(record + 12));

	/* The extra fields: the large values, the better time and the UTF-8 name. */
	error = parse_extras(record, entry, &unpacked, &packed, &local, &disk);
	if (error != UNZIP_SUCCESS)
		return error;

	/* A split archive is not read. */
	if (disk != 0)
		return UNZIP_BROKEN;

	/* The claimed length is kept as it is; reading never passes it. */
	entry->size = unpacked;

	/* Sizes and positions past the end of the file mark the entry broken. */
	if (packed > (uint64_t)archive->length ||
	    local > (uint64_t)archive->length) {
		entry->broken = 1;
		return UNZIP_SUCCESS;
	}

	/* The local header's place, moved by the data before the archive. */
	entry->packed = (off_t)packed;
	if (local + shift > (uint64_t)archive->length) {
		entry->broken = 1;
		return UNZIP_SUCCESS;
	}
	entry->local = (off_t)(local + shift);

	/* The local header says where the data begins. */
	place_record(archive, entry);

	/* Succeeded: the entry is filled in. */
	return UNZIP_SUCCESS;
}

/* Reads the extra fields of a central record; returns an exit status. */
static int
parse_extras(
	const unsigned char *record,
	struct unzip_entry *entry,
	uint64_t *unpacked,
	uint64_t *packed,
	uint64_t *local,
	unsigned int *disk)
{
	const unsigned char *extra;
	const unsigned char *field;
	size_t left;
	size_t size;
	size_t at;
	uint64_t ticks;
	uint32_t seconds;
	unsigned int tag;
	int timestamp;
	int large_missing;
	uint32_t name_crc;

	/* The extra block lies between the name and the comment. */
	extra = record + ZIP_CENTRAL_SIZE + unzip_get16(record + 28);
	left = unzip_get16(record + 30);
	timestamp = 0;

	/* A value marked as large that no Zip64 field gives is unknown. */
	large_missing = 0;
	if (*unpacked == ZIP_FULL32 || *packed == ZIP_FULL32 || *local == ZIP_FULL32)
		large_missing = 1;

	/* Takes each field in turn; a field cut short ends the block. */
	while (left >= 4U) {
		tag = unzip_get16(extra);
		size = unzip_get16(extra + 2);
		if (size > left - 4U)
			break;
		field = extra + 4;

		/* Each field that is understood. */
		if (tag == ZIP_EXTRA_ZIP64) {
			/* Only the values marked as large are there, in this order. */
			at = 0;
			if (*unpacked == ZIP_FULL32) {
				if (size - at < 8U)
					return UNZIP_BROKEN;
				*unpacked = unzip_get64(field + at);
				at += 8U;
			}
			if (*packed == ZIP_FULL32) {
				if (size - at < 8U)
					return UNZIP_BROKEN;
				*packed = unzip_get64(field + at);
				at += 8U;
			}
			if (*local == ZIP_FULL32) {
				if (size - at < 8U)
					return UNZIP_BROKEN;
				*local = unzip_get64(field + at);
				at += 8U;
			}
			if (*disk == ZIP_FULL16 && size - at >= 4U)
				*disk = unzip_get32(field + at);
			large_missing = 0;
		} else if (tag == ZIP_EXTRA_TIMESTAMP && size >= 5U && (field[0] & 1U) != 0) {
			/* Unix seconds, which win over every other time. */
			seconds = unzip_get32(field + 1);
			entry->mtime = (time_t)(int32_t)seconds;
			timestamp = 1;
		} else if (tag == ZIP_EXTRA_NTFS && timestamp == 0 && size >= 32U &&
			   unzip_get16(field + 4) == 1U && unzip_get16(field + 6) >= 24U) {
			/* Ticks of 100 ns since 1601; times before 1970 are left to the DOS fields. */
			ticks = unzip_get64(field + 8) / 10000000U;
			if (ticks >= ZIP_NTFS_EPOCH)
				entry->mtime = (time_t)(ticks - ZIP_NTFS_EPOCH);
		} else if (tag == ZIP_EXTRA_UNICODE_PATH && size > 5U && field[0] == 1U) {
			/* The UTF-8 name counts only while the recorded name is unchanged. */
			name_crc = (uint32_t)crc32(crc32(0, Z_NULL, 0), entry->raw, (uInt)entry->raw_length);
			if (name_crc == unzip_get32(field + 1)) {
				entry->unicode = field + 5;
				entry->unicode_length = size - 5U;
			}
		}

		extra += 4U + size;
		left -= 4U + size;
	}

	/* A large value that was never given makes the record unusable. */
	if (large_missing != 0)
		return UNZIP_BROKEN;

	/* Succeeded: the fields have been taken. */
	return UNZIP_SUCCESS;
}

/* Places an entry as its record is read, or leaves it to be placed later with what the directory alone can check. */
static void
place_record(
	const struct unzip_archive *archive,
	struct unzip_entry *entry)
{
	int placed;

	/* Without later, the header is read now and one that cannot be read breaks the entry. */
	entry->unplaced = 1;
	if (archive->later == 0) {
		placed = unzip_entry_place(archive, entry);
		if (placed == UNZIP_PLACE_UNREAD)
			(void)mark_broken(entry);
		return;
	}

	/* The header's fixed part lies before the central directory. */
	if (entry->local > archive->directory_start - (off_t)ZIP_LOCAL_SIZE) {
		(void)mark_broken(entry);
		return;
	}

	/* So does the data, which begins after that part; checked second, so that the difference is not negative. */
	if (entry->packed > archive->directory_start - entry->local - (off_t)ZIP_LOCAL_SIZE)
		(void)mark_broken(entry);
}

/* Marks an entry that does not lie where the directory says; returns UNZIP_PLACE_BROKEN. */
static int
mark_broken(
	struct unzip_entry *entry)
{
	/* A broken entry has no place left to learn. */
	entry->broken = 1;
	entry->unplaced = 0;

	/* What unzip_entry_place reports for it. */
	return UNZIP_PLACE_BROKEN;
}

/* Refuses entries whose header and data overlap another's; returns UNZIP_LOAD_*. */
static int
check_overlaps(
	const struct unzip_archive *archive)
{
	struct entry_span *spans;
	size_t count;
	size_t i;
	int overlap;

	/* Gathers the spans of the entries that lie in the file. */
	spans = calloc(archive->count + 1U, sizeof(*spans));
	if (spans == NULL)
		return UNZIP_LOAD_MEMORY;
	count = 0;
	for (i = 0; i < archive->count; i++) {
		if (archive->entries[i].broken != 0)
			continue;
		spans[count].start = archive->entries[i].local;

		/*
		 * An entry whose header is not read yet is taken to have data
		 * right after the header's fixed part.  That misses the length of
		 * the local name and extra, but still finds entries that point at
		 * the same data again and again.
		 */
		if (archive->entries[i].unplaced != 0)
			spans[count].end = archive->entries[i].local + (off_t)ZIP_LOCAL_SIZE + archive->entries[i].packed;
		else
			spans[count].end = archive->entries[i].data + archive->entries[i].packed;
		count++;
	}

	/* In the order of the file, each must begin after the one before ends. */
	qsort(spans, count, sizeof(*spans), compare_spans);
	overlap = 0;
	for (i = 1; i < count; i++) {
		if (spans[i].start < spans[i - 1U].end)
			overlap = 1;
	}

	/* The spans are no longer needed. */
	free(spans);

	/* Reports a bomb's shape. */
	if (overlap != 0)
		return UNZIP_LOAD_OVERLAP;

	/* Succeeded: no two entries share a byte. */
	return UNZIP_LOAD_OK;
}

/* Orders two spans by where they begin. */
static int
compare_spans(
	const void *left,
	const void *right)
{
	const struct entry_span *a;
	const struct entry_span *b;

	a = left;
	b = right;

	/* The earlier one first. */
	if (a->start < b->start)
		return -1;
	if (a->start > b->start)
		return 1;

	/* Two entries at one place. */
	return 0;
}

/* The time of the DOS date and time fields, which are local time. */
static time_t
dos_time(
	unsigned int date,
	unsigned int clock)
{
	struct tm parts;
	time_t when;

	/* Takes the fields apart; a zero month or day is made the first. */
	memset(&parts, 0, sizeof(parts));
	parts.tm_year = (int)((date >> 9) & 0x7fU) + 80;
	parts.tm_mon = (int)((date >> 5) & 0x0fU) - 1;
	if (parts.tm_mon < 0)
		parts.tm_mon = 0;
	parts.tm_mday = (int)(date & 0x1fU);
	if (parts.tm_mday == 0)
		parts.tm_mday = 1;
	parts.tm_hour = (int)(clock >> 11);
	parts.tm_min = (int)((clock >> 5) & 0x3fU);
	parts.tm_sec = (int)((clock & 0x1fU) * 2U);
	parts.tm_isdst = -1;

	/* Reads them as local time. */
	when = mktime(&parts);
	if (when == (time_t)-1)
		return 0;

	/* Succeeded. */
	return when;
}
