/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file "<number>.hash" of one change (edit-hash.h).  A header of 64 bytes
 * holds the magic "RFMARKS1", the change's number, RF_UNIT, RF_PIECE, the size
 * of the server's file, the size the writes under way leave it, zeros, and the
 * checksum of all of that in its last 8 bytes.  The entry of unit n begins at 64 + n * 80: the length
 * before and the length after, the two hashes of each, and the checksum of the
 * unit's number and those 72 bytes.  Numbers are little endian.
 *
 * The rule that keeps another's file safe is that doubt reads as not known: an
 * entry whose checksum is wrong, or that is not there, is not believed.  A
 * unit that begins at or after the size holds nothing now, so its before reads
 * as length 0, whatever an entry of an earlier size says.  The header is
 * written again when the server's size moves; it is within one sector.  The
 * header and the entries are written without a flush; the caller flushes
 * before the first write to the server.  A file that cannot be made or kept
 * true is taken away, so that nothing an older round wrote is read.
 */

#include "userland/desktop/remotefiles/edit-hash.h"
#include "userland/desktop/remotefiles/cache-internal.h"
#include "userland/base/libcrypto/cryc-sha2.h"

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The bytes of the header and of one entry. */
#define MARKS_HEADER		64U
#define MARKS_ENTRY		80U

/* Where the fields of the header begin; the checksum is over everything before it. */
#define MARKS_NUMBER		8U
#define MARKS_UNIT		16U
#define MARKS_PIECE		20U
#define MARKS_SIZE		24U
#define MARKS_TARGET		32U
#define MARKS_HEADER_SUM	56U

/* Where the fields of an entry begin; the checksum is over the unit's number and everything before it. */
#define MARKS_BEFORE_LENGTH	0U
#define MARKS_AFTER_LENGTH	4U
#define MARKS_BEFORE_PIECES	8U
#define MARKS_AFTER_PIECES	40U
#define MARKS_ENTRY_SUM		72U

/* The first bytes of the file, without a terminating NUL. */
static const char marks_magic[8] = { 'R', 'F', 'M', 'A', 'R', 'K', 'S', '1' };

/* One open file of marks: the descriptor, the change it belongs to and the two sizes of the header. */
struct rf_marks {
	int descriptor;
	uint64_t number;
	uint64_t size;			/* of the server's file */
	uint64_t target;		/* the size the writes under way leave it */
	char *directory;		/* whose name is made durable by rf_marks_sync */
	uint8_t batch[RF_MARKS_BATCH * MARKS_ENTRY];	/* the entries of one write */
};

static void marks_put(uint8_t *place, uint64_t value, unsigned bytes);
static uint64_t marks_get(const uint8_t *place, unsigned bytes);
static uint64_t marks_sum(uint64_t sum, const uint8_t *bytes, size_t length);
static uint64_t marks_entry_sum(uint64_t unit, const uint8_t *entry);
static int marks_write_at(int descriptor, const uint8_t *bytes, size_t length, uint64_t offset);
static int marks_read_at(int descriptor, uint8_t *bytes, size_t length, uint64_t offset, size_t *got);
static int marks_header_write(const struct rf_marks *marks);
static int marks_new(const char *directory, uint64_t number, char *name, struct rf_marks **marks);
static void marks_encode(uint64_t unit, const struct rf_unit_marks *marked, uint8_t *entry);
static int marks_decode(uint64_t unit, const uint8_t *entry, struct rf_unit_marks *marked);

/* Takes the hashes of the bytes of a unit, one for each piece begun. */
void
rf_unit_hash_take(
	const uint8_t *bytes,
	size_t size,
	struct rf_unit_hash *hash)
{
	struct cryc_sha256 state;
	uint8_t digest[CRYC_SHA256_SIZE];
	size_t piece;
	size_t length;

	/* The pieces past the end stay zero, so that equal units have equal hashes. */
	memset(hash, 0, sizeof(*hash));
	hash->length = (uint32_t)size;

	/* Hashes one piece after another. */
	for (piece = 0; piece * RF_PIECE < size; piece++) {
		length = size - piece * RF_PIECE;
		if (length > RF_PIECE)
			length = RF_PIECE;
		cryc_sha256_init(&state);
		cryc_sha256_update(&state, bytes + piece * RF_PIECE, length);
		cryc_sha256_final(&state, digest);
		memcpy(hash->pieces[piece], digest, RF_HASH_SIZE);
	}
}

/* Makes the empty file of marks of a change, over any older one. */
int
rf_marks_make(
	const char *directory,
	uint64_t number,
	uint64_t size,
	struct rf_marks **marks)
{
	struct rf_marks *made;
	char name[RF_CACHE_FILE_MOST];
	int error;

	/* Allocates it, with the name of its file. */
	error = marks_new(directory, number, name, &made);
	if (error != 0)
		return error;
	made->size = size;
	made->target = size;

	made->descriptor = open(name, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (made->descriptor < 0) {
		error = errno;
		rf_marks_close(made);
		return error;
	}

	/* The header says what the file is of. */
	error = marks_header_write(made);
	if (error != 0) {
		rf_marks_close(made);
		return error;
	}

	/* Succeeded: the marks are the caller's. */
	*marks = made;
	return 0;
}

/* Opens the file of marks of a change an earlier run made. */
int
rf_marks_open(
	const char *directory,
	uint64_t number,
	struct rf_marks **marks)
{
	struct rf_marks *made;
	uint8_t header[MARKS_HEADER];
	char name[RF_CACHE_FILE_MOST];
	uint64_t sum;
	size_t got;
	int compared;
	int good;
	int error;

	error = marks_new(directory, number, name, &made);
	if (error != 0)
		return error;

	made->descriptor = open(name, O_RDWR | O_CLOEXEC);
	if (made->descriptor < 0) {
		error = errno;
		rf_marks_close(made);
		return error;
	}

	/* A header that is short, of another format or damaged is not understood. */
	got = 0;
	error = marks_read_at(made->descriptor, header, sizeof(header), 0, &got);
	if (error != 0) {
		rf_marks_close(made);
		return error;
	}
	good = got == sizeof(header);
	if (good != 0) {
		compared = memcmp(header, marks_magic, sizeof(marks_magic));
		sum = marks_sum(UINT64_C(0xcbf29ce484222325), header, MARKS_HEADER_SUM);
		good = compared == 0 && marks_get(header + MARKS_HEADER_SUM, 8U) == sum;
	}
	if (good != 0) {
		good = marks_get(header + MARKS_NUMBER, 8U) == number &&
		       marks_get(header + MARKS_UNIT, 4U) == RF_UNIT &&
		       marks_get(header + MARKS_PIECE, 4U) == RF_PIECE;
	}
	if (good == 0) {
		rf_marks_close(made);
		return EINVAL;
	}
	made->size = marks_get(header + MARKS_SIZE, 8U);
	made->target = marks_get(header + MARKS_TARGET, 8U);

	/* Succeeded: the marks are the caller's. */
	*marks = made;
	return 0;
}

/* Closes a file of marks; NULL is allowed. */
void
rf_marks_close(
	struct rf_marks *marks)
{
	if (marks == NULL)
		return;

	/* The descriptor, the name and the structure. */
	if (marks->descriptor >= 0)
		(void)close(marks->descriptor);
	free(marks->directory);
	free(marks);
}

/*
 * Makes the file of marks of change to a copy of that of change from: the
 * header is written with to's number, and the entries as they are, their
 * checksums holding only the unit's number.  A copy that fails leaves none.
 */
int
rf_marks_copy(
	const char *directory,
	uint64_t from,
	uint64_t to)
{
	struct rf_marks *source;
	struct rf_marks *made;
	uint64_t offset;
	size_t got;
	int error;

	source = NULL;
	error = rf_marks_open(directory, from, &source);
	if (error != 0)
		return error;
	made = NULL;
	error = rf_marks_make(directory, to, source->size, &made);
	if (error != 0) {
		rf_marks_close(source);
		return error;
	}
	error = rf_marks_base(made, source->size, source->target);

	/* The entries, up to one write's worth at a time, to the end of the file. */
	for (offset = MARKS_HEADER; error == 0; offset += got) {
		got = 0;
		error = marks_read_at(source->descriptor, made->batch, sizeof(made->batch), offset, &got);
		if (error != 0 || got == 0)
			break;
		error = marks_write_at(made->descriptor, made->batch, got, offset);
	}
	if (error == 0)
		error = rf_marks_sync(made);
	rf_marks_close(source);
	rf_marks_close(made);
	if (error != 0) {
		(void)rf_marks_discard(directory, to);
		return error;
	}

	/* Succeeded: to has what from had. */
	return 0;
}

/* Takes away the file of marks of a change, and makes that durable. */
int
rf_marks_discard(
	const char *directory,
	uint64_t number)
{
	struct stat status;
	char name[RF_CACHE_FILE_MOST];
	size_t length;
	int looked;
	int removed;
	int error;

	/* The name of the file must fit. */
	length = strlen(directory);
	if (length + RF_CACHE_FILE_TAIL >= RF_CACHE_FILE_MOST)
		return ENAMETOOLONG;
	rf_cache_file(directory, number, ".hash", name);

	/* Nothing there, or a folder, holds nothing that was written as marks. */
	looked = lstat(name, &status);
	if (looked != 0 && errno == ENOENT)
		return 0;
	if (looked != 0)
		return errno;
	if (S_ISDIR(status.st_mode))
		return 0;

	removed = unlink(name);
	if (removed != 0 && errno != ENOENT)
		return errno;
	error = rf_cache_sync(directory);
	if (error != 0)
		return error;

	/* Succeeded: no file of marks of the change is left. */
	return 0;
}

/* Closes a file of marks that could not be kept true, and takes it away. */
int
rf_marks_drop(
	struct rf_marks *marks)
{
	int error;

	error = rf_marks_discard(marks->directory, marks->number);
	rf_marks_close(marks);
	if (error != 0)
		return error;

	/* Succeeded: the file is gone. */
	return 0;
}

/* Keeps the size the server's file is now, and the size the writes that follow leave it. */
int
rf_marks_base(
	struct rf_marks *marks,
	uint64_t size,
	uint64_t target)
{
	int error;

	marks->size = size;
	marks->target = target;
	error = marks_header_write(marks);
	if (error != 0)
		return error;

	/* Succeeded: the header says so. */
	return 0;
}

/* The size of the server's file, as the header says it. */
uint64_t
rf_marks_size(
	const struct rf_marks *marks)
{
	return marks->size;
}

/* The size the writes under way leave the server's file. */
uint64_t
rf_marks_target(
	const struct rf_marks *marks)
{
	return marks->target;
}

/* Reads the entries of count units from first; an entry that cannot be believed is not known. */
int
rf_marks_read(
	struct rf_marks *marks,
	uint64_t first,
	unsigned count,
	struct rf_unit_marks *units)
{
	uint8_t entry[MARKS_ENTRY];
	uint64_t unit;
	unsigned index;
	size_t got;
	int good;
	int error;

	/* One entry after another. */
	for (index = 0; index < count; index++) {
		unit = first + index;
		got = 0;
		error = marks_read_at(marks->descriptor, entry, sizeof(entry), MARKS_HEADER + unit * MARKS_ENTRY, &got);
		if (error != 0)
			return error;
		good = 0;
		if (got == sizeof(entry))
			good = marks_decode(unit, entry, &units[index]);

		/* Doubt is not known. */
		if (good == 0) {
			memset(&units[index], 0, sizeof(units[index]));
			units[index].before.length = RF_HASH_UNKNOWN;
			units[index].after.length = RF_HASH_UNKNOWN;
		}

		/* Past the size nothing is there now. */
		if (unit * RF_UNIT >= marks->size)
			memset(&units[index].before, 0, sizeof(units[index].before));
	}

	/* Succeeded: units says what is known. */
	return 0;
}

/* Writes the entries of count units from first, without making them durable. */
int
rf_marks_write(
	struct rf_marks *marks,
	uint64_t first,
	unsigned count,
	const struct rf_unit_marks *units)
{
	uint64_t unit;
	unsigned done;
	unsigned here;
	unsigned index;
	int error;

	/* Up to RF_MARKS_BATCH entries in one write. */
	for (done = 0; done < count; done += here) {
		here = count - done;
		if (here > RF_MARKS_BATCH)
			here = RF_MARKS_BATCH;
		unit = first + done;
		for (index = 0; index < here; index++)
			marks_encode(unit + index, &units[done + index], marks->batch + (size_t)index * MARKS_ENTRY);
		error = marks_write_at(marks->descriptor, marks->batch, (size_t)here * MARKS_ENTRY, MARKS_HEADER + unit * MARKS_ENTRY);
		if (error != 0)
			return error;
	}

	/* Succeeded: the entries are in the file. */
	return 0;
}

/* Makes the entries and the name of the file durable. */
int
rf_marks_sync(
	struct rf_marks *marks)
{
	int flushed;
	int error;

	flushed = fsync(marks->descriptor);
	if (flushed != 0)
		return errno;
	error = rf_cache_sync(marks->directory);
	if (error != 0)
		return error;

	/* Succeeded: the marks are on the disk. */
	return 0;
}

/* Stores a number little endian, one byte at a time. */
static void
marks_put(
	uint8_t *place,
	uint64_t value,
	unsigned bytes)
{
	unsigned index;

	for (index = 0; index < bytes; index++)
		place[index] = (uint8_t)(value >> (8U * index));
}

/* Loads a little endian number. */
static uint64_t
marks_get(
	const uint8_t *place,
	unsigned bytes)
{
	uint64_t value;
	unsigned index;

	value = 0;
	for (index = 0; index < bytes; index++)
		value |= (uint64_t)place[index] << (8U * index);

	/* Succeeded: the number. */
	return value;
}

/* The FNV-1a checksum of bytes, going on from sum. */
static uint64_t
marks_sum(
	uint64_t sum,
	const uint8_t *bytes,
	size_t length)
{
	size_t index;

	/* Folds in one byte after another. */
	for (index = 0; index < length; index++) {
		sum ^= bytes[index];
		sum *= UINT64_C(0x100000001b3);
	}

	/* Succeeded: the checksum so far. */
	return sum;
}

/* The checksum of an entry, which holds its unit's number so that an entry read in another place is refused. */
static uint64_t
marks_entry_sum(
	uint64_t unit,
	const uint8_t *entry)
{
	uint8_t number[8];
	uint64_t sum;

	marks_put(number, unit, sizeof(number));
	sum = marks_sum(UINT64_C(0xcbf29ce484222325), number, sizeof(number));
	sum = marks_sum(sum, entry, MARKS_ENTRY_SUM);

	/* Succeeded: the checksum. */
	return sum;
}

/* Writes all of length bytes at offset. */
static int
marks_write_at(
	int descriptor,
	const uint8_t *bytes,
	size_t length,
	uint64_t offset)
{
	size_t done;
	ssize_t wrote;

	for (done = 0; done < length; done += (size_t)wrote) {
		wrote = pwrite(descriptor, bytes + done, length - done, (off_t)(offset + done));
		if (wrote < 0 && errno == EINTR) {
			wrote = 0;
			continue;
		}
		if (wrote < 0)
			return errno;
		if (wrote == 0)
			return EIO;
	}

	/* Succeeded: all of it is in the file. */
	return 0;
}

/* Reads up to length bytes at offset; *got is less than length only at the end of the file. */
static int
marks_read_at(
	int descriptor,
	uint8_t *bytes,
	size_t length,
	uint64_t offset,
	size_t *got)
{
	size_t done;
	ssize_t read_here;

	*got = 0;
	for (done = 0; done < length; done += (size_t)read_here) {
		read_here = pread(descriptor, bytes + done, length - done, (off_t)(offset + done));
		if (read_here < 0 && errno == EINTR) {
			read_here = 0;
			continue;
		}
		if (read_here < 0)
			return errno;
		if (read_here == 0)
			break;
	}
	*got = done;

	/* Succeeded: *got says how much there was. */
	return 0;
}

/* Writes the header of the file, with the sizes marks holds. */
static int
marks_header_write(
	const struct rf_marks *marks)
{
	uint8_t header[MARKS_HEADER];
	uint64_t sum;
	int error;

	memset(header, 0, sizeof(header));
	memcpy(header, marks_magic, sizeof(marks_magic));
	marks_put(header + MARKS_NUMBER, marks->number, 8U);
	marks_put(header + MARKS_UNIT, RF_UNIT, 4U);
	marks_put(header + MARKS_PIECE, RF_PIECE, 4U);
	marks_put(header + MARKS_SIZE, marks->size, 8U);
	marks_put(header + MARKS_TARGET, marks->target, 8U);
	sum = marks_sum(UINT64_C(0xcbf29ce484222325), header, MARKS_HEADER_SUM);
	marks_put(header + MARKS_HEADER_SUM, sum, 8U);

	error = marks_write_at(marks->descriptor, header, sizeof(header), 0);
	if (error != 0)
		return error;

	/* Succeeded: the header is in the file. */
	return 0;
}

/* Allocates a structure with no open file, and writes the name of the change's file into name. */
static int
marks_new(
	const char *directory,
	uint64_t number,
	char *name,
	struct rf_marks **marks)
{
	struct rf_marks *made;
	size_t length;

	/* The name of the file must fit. */
	length = strlen(directory);
	if (length + RF_CACHE_FILE_TAIL >= RF_CACHE_FILE_MOST)
		return ENAMETOOLONG;

	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	made->directory = strdup(directory);
	if (made->directory == NULL) {
		free(made);
		return ENOMEM;
	}
	made->descriptor = -1;
	made->number = number;
	rf_cache_file(directory, number, ".hash", name);

	/* Succeeded: the structure is the caller's. */
	*marks = made;
	return 0;
}

/* Writes one entry in the form of the file. */
static void
marks_encode(
	uint64_t unit,
	const struct rf_unit_marks *marked,
	uint8_t *entry)
{
	uint64_t sum;

	memset(entry, 0, MARKS_ENTRY);
	marks_put(entry + MARKS_BEFORE_LENGTH, marked->before.length, 4U);
	marks_put(entry + MARKS_AFTER_LENGTH, marked->after.length, 4U);
	memcpy(entry + MARKS_BEFORE_PIECES, marked->before.pieces, sizeof(marked->before.pieces));
	memcpy(entry + MARKS_AFTER_PIECES, marked->after.pieces, sizeof(marked->after.pieces));
	sum = marks_entry_sum(unit, entry);
	marks_put(entry + MARKS_ENTRY_SUM, sum, 8U);
}

/* Reads one entry; 0 when it cannot be believed. */
static int
marks_decode(
	uint64_t unit,
	const uint8_t *entry,
	struct rf_unit_marks *marked)
{
	uint64_t sum;

	/* A damaged or never written entry has a wrong checksum. */
	sum = marks_entry_sum(unit, entry);
	if (marks_get(entry + MARKS_ENTRY_SUM, 8U) != sum)
		return 0;

	memset(marked, 0, sizeof(*marked));
	marked->before.length = (uint32_t)marks_get(entry + MARKS_BEFORE_LENGTH, 4U);
	marked->after.length = (uint32_t)marks_get(entry + MARKS_AFTER_LENGTH, 4U);
	memcpy(marked->before.pieces, entry + MARKS_BEFORE_PIECES, sizeof(marked->before.pieces));
	memcpy(marked->after.pieces, entry + MARKS_AFTER_PIECES, sizeof(marked->after.pieces));

	/* A length no unit can have is not believed either. */
	if (marked->before.length > RF_UNIT && marked->before.length != RF_HASH_UNKNOWN)
		return 0;
	if (marked->after.length > RF_UNIT && marked->after.length != RF_HASH_UNKNOWN)
		return 0;

	/* Succeeded: marked says what the entry does. */
	return 1;
}
