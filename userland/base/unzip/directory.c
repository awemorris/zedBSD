/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the central directory of a ZIP archive (end.c finds it) with its
 * extra fields, and the local headers, which only say where each entry's
 * data begins.
 *
 * Nothing the archive says about sizes or counts is trusted: every position
 * is checked against the file before it is used, the entries are counted by
 * walking the directory, and entries whose data overlap make the whole
 * archive refused (the shape of a decompression bomb).
 */

#include "userland/base/unzip/unzip.h"
#include "userland/base/unzip/records.h"

#include <zlib/zlib.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

/* The descriptor behind an archive that was opened from a path. */
struct open_file {
	int fd;
};

static int read_descriptor(void *context, void *buffer, size_t size, off_t position);
static int unzip_read_at(int fd, void *buffer, size_t size, off_t position);
static int parse_directory(struct unzip_archive *archive, uint64_t shift);
static int parse_record(struct unzip_archive *archive, const unsigned char *record, struct unzip_entry *entry, uint64_t shift);
static int parse_extras(const unsigned char *record, struct unzip_entry *entry, uint64_t *unpacked, uint64_t *packed, uint64_t *local, unsigned int *disk);
static void parse_local(const struct unzip_archive *archive, struct unzip_entry *entry);
static int check_overlaps(const struct unzip_archive *archive);
static int compare_spans(const void *left, const void *right);
static time_t dos_time(unsigned int date, unsigned int clock);

/*
 * Opens an archive and reads its central directory.
 *
 * Returns an exit status; on success the archive must be closed with
 * unzip_close.  A message has been written when it is not success.
 */
int
unzip_open(
	struct unzip_archive *archive,
	const char *path)
{
	struct unzip_directory place;
	struct open_file *file;
	struct stat status;
	int descriptor;
	int found;
	int error;

	/* Starts with nothing held, so that unzip_close is safe on every way out. */
	memset(archive, 0, sizeof(*archive));
	memset(&place, 0, sizeof(place));

	/* Opens the file without waiting for a FIFO's writer. */
	descriptor = open(path, O_RDONLY | O_NONBLOCK);
	if (descriptor < 0) {
		unzip_report(path, strerror(errno));
		return UNZIP_NO_ARCHIVE;
	}

	/* Keeps the descriptor where unzip_close finds it. */
	file = malloc(sizeof(*file));
	if (file == NULL) {
		unzip_report(path, "out of memory");
		(void)close(descriptor);
		return UNZIP_FAILED;
	}
	file->fd = descriptor;
	archive->source = read_descriptor;
	archive->context = file;

	/* Only a regular file has a fixed length and can be read at any place. */
	error = fstat(file->fd, &status);
	if (error != 0) {
		unzip_report(path, strerror(errno));
		return UNZIP_NO_ARCHIVE;
	}

	/* Refuses a directory, a device or a pipe. */
	if (!S_ISREG(status.st_mode)) {
		unzip_report(path, "not a regular file");
		return UNZIP_NO_ARCHIVE;
	}
	archive->length = status.st_size;

	/* Finds the end record and from it the central directory. */
	found = unzip_find_directory(archive, &place);
	if (found == UNZIP_END_SPLIT) {
		unzip_report(path, "a split archive is not supported");
		return UNZIP_BROKEN;
	}
	if (found != UNZIP_END_FOUND) {
		unzip_report(path, "not a ZIP archive, or damaged");
		return UNZIP_BROKEN;
	}

	/* Refuses a directory that cannot be held in memory on this machine. */
	if (place.size > (uint64_t)(SIZE_MAX / (sizeof(struct unzip_entry) + 1U))) {
		unzip_report(path, "the central directory is too large");
		return UNZIP_FAILED;
	}

	/* Takes a copy of the central directory, one byte more so that it is never empty. */
	archive->directory_start = (off_t)place.start;
	archive->central_size = (size_t)place.size;
	archive->central = malloc(archive->central_size + 1U);
	if (archive->central == NULL) {
		unzip_report(path, "out of memory");
		return UNZIP_FAILED;
	}

	/* Reads it whole. */
	error = unzip_read(archive, archive->central, archive->central_size, archive->directory_start);
	if (error != 0) {
		unzip_report(path, "cannot read the central directory");
		return UNZIP_BROKEN;
	}

	/* Makes the entries from the records. */
	error = parse_directory(archive, place.shift);
	if (error == UNZIP_BROKEN) {
		unzip_report(path, "the central directory is damaged");
		return UNZIP_BROKEN;
	}
	if (error != UNZIP_SUCCESS) {
		unzip_report(path, "out of memory");
		return error;
	}

	/* Entries that share data are what a decompression bomb is made of. */
	error = check_overlaps(archive);
	if (error == UNZIP_BROKEN) {
		unzip_report(path, "entries overlap; the archive is refused");
		return UNZIP_BROKEN;
	}
	if (error != UNZIP_SUCCESS) {
		unzip_report(path, "out of memory");
		return error;
	}

	/* Succeeded: the entries are ready, their names still unconverted. */
	return UNZIP_SUCCESS;
}

/*
 * Releases everything an archive holds.
 */
void
unzip_close(
	struct unzip_archive *archive)
{
	struct open_file *file;
	size_t i;

	/* The converted names belong to the entries. */
	for (i = 0; i < archive->count; i++)
		free(archive->entries[i].name);

	/* The entries, the directory copy and the descriptor. */
	free(archive->entries);
	free(archive->central);
	file = archive->context;
	if (file != NULL) {
		(void)close(file->fd);
		free(file);
	}

	memset(archive, 0, sizeof(*archive));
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

/* The source of an archive opened from a path: reads its descriptor. */
static int
read_descriptor(
	void *context,
	void *buffer,
	size_t size,
	off_t position)
{
	const struct open_file *file;
	int failed;

	/* Reads at the place from the file behind the context. */
	file = context;
	failed = unzip_read_at(file->fd, buffer, size, position);
	if (failed != 0)
		return -1;

	/* Succeeded: the buffer is full. */
	return 0;
}

/* Reads exactly size bytes of a file at position; returns 0, or -1 when it ends early or cannot be read. */
static int
unzip_read_at(
	int fd,
	void *buffer,
	size_t size,
	off_t position)
{
	unsigned char *into;
	size_t done;
	ssize_t got;

	/* Reads until all of it arrived. */
	into = buffer;
	done = 0;
	while (done < size) {
		got = pread(fd, into + done, size - done, position + (off_t)done);
		if (got < 0 && errno == EINTR)
			continue;

		/* A file that ends early does not have what was promised. */
		if (got <= 0)
			return -1;

		done += (size_t)got;
	}

	/* Succeeded: the buffer is full. */
	return 0;
}

/* Makes an entry from each central record; returns an exit status. */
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
	archive->entries = calloc(room, sizeof(*archive->entries));
	if (archive->entries == NULL)
		return UNZIP_FAILED;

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
			return UNZIP_BROKEN;
		if (unzip_get32(record) != ZIP_CENTRAL)
			return UNZIP_BROKEN;

		/* The name, the extra fields and the comment follow it, within the directory. */
		length = (size_t)ZIP_CENTRAL_SIZE + unzip_get16(record + 28) + unzip_get16(record + 30) + unzip_get16(record + 32);
		if (length > left)
			return UNZIP_BROKEN;

		/* Reads the record into the next entry. */
		error = parse_record(archive, record, &archive->entries[archive->count], shift);
		if (error != UNZIP_SUCCESS)
			return error;

		archive->count++;
		position += length;
	}

	/* Succeeded: every record has an entry. */
	return UNZIP_SUCCESS;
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
	parse_local(archive, entry);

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

/* Reads the local header for the data's place; marks the entry broken when it does not fit. */
static void
parse_local(
	const struct unzip_archive *archive,
	struct unzip_entry *entry)
{
	unsigned char header[ZIP_LOCAL_SIZE];
	off_t skip;
	int error;

	/* The header, and the data after it, lie before the central directory. */
	entry->broken = 1;
	if (entry->local > archive->directory_start - (off_t)ZIP_LOCAL_SIZE)
		return;
	error = unzip_read(archive, header, sizeof(header), entry->local);
	if (error != 0)
		return;
	if (unzip_get32(header) != ZIP_LOCAL)
		return;

	/* The local name and extra may differ in length from the central ones. */
	skip = (off_t)ZIP_LOCAL_SIZE + (off_t)unzip_get16(header + 26) + (off_t)unzip_get16(header + 28);
	if (skip > archive->directory_start - entry->local)
		return;
	entry->data = entry->local + skip;
	if (entry->packed > archive->directory_start - entry->data)
		return;

	/* The entry lies where it says. */
	entry->broken = 0;
}

/* Refuses entries whose header and data overlap another's; returns an exit status. */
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
		return UNZIP_FAILED;
	count = 0;
	for (i = 0; i < archive->count; i++) {
		if (archive->entries[i].broken != 0)
			continue;
		spans[count].start = archive->entries[i].local;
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
		return UNZIP_BROKEN;

	/* Succeeded: no two entries share a byte. */
	return UNZIP_SUCCESS;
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
