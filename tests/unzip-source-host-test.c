/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of unzip_load and unzip_entry_place over a source in memory.
 * The arguments are archive files, damaged ones among them.  Every expected
 * value follows from the format (PKWARE's APPNOTE) and from what unzip.h
 * says.  The last line is "unzip-source: PASS" when every check passed.
 */

#include "userland/base/unzip/unzip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The lengths of the fixed parts of the records that are written here. */
#define TEST_LOCAL		30U
#define TEST_CENTRAL		46U
#define TEST_END		22U

/* The name and the data of every entry that is written here: "fNNNN" and four bytes. */
#define TEST_NAME		5U
#define TEST_DATA		4U

/* The largest archive, in entries and in bytes, whose readings are all failed in turn. */
#define TEST_SWEEP_MAX		1100U
#define TEST_SWEEP_BYTES	((size_t)1 << 20)

/* A source over bytes in memory that counts its readings and can fail one of them. */
struct memory {
	const unsigned char *bytes;
	size_t length;
	unsigned long reads;
	unsigned long fail_at;
};

/* The end of an archive of 4 GiB that is zeros but for what the opening looks at. */
struct sparse {
	unsigned char end[TEST_END];
	off_t length;
	off_t central;
};

/* The checks that failed, and the largest piece asked of malloc or calloc since it was set to 0. */
static unsigned int failures;
static size_t largest;

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);

static void check(int passed, const char *what);
static void put(unsigned char *into, uint64_t value, unsigned int bytes);
static unsigned char *build(unsigned int count, int signature, size_t *length);
static unsigned char *record(unsigned char *bytes, size_t length, unsigned int index);
static int memory_read(void *context, void *buffer, size_t size, off_t position);
static int sparse_read(void *context, void *buffer, size_t size, off_t position);
static int load(struct unzip_archive *archive, struct memory *memory, const unsigned char *bytes, size_t length, int later);
static void test_later(void);
static void test_unread(void);
static void test_ranges(void);
static void test_bounds(void);
static void test_file(const char *path);
static void sweep(const unsigned char *bytes, size_t length, int later);

/* Runs every check, then the archives named on the command line. */
int
main(
	int argc,
	char **argv)
{
	int i;

	/* The checks on archives written here. */
	test_later();
	test_unread();
	test_ranges();
	test_bounds();

	/* The archives of the unzip test; too few means they were not written. */
	for (i = 1; i < argc; i++)
		test_file(argv[i]);
	check(argc > 40, "the archives of the unzip test were given");

	/* The verdict. */
	if (failures != 0) {
		printf("unzip-source: FAIL (%u checks)\n", failures);
		return 1;
	}
	printf("unzip-source: PASS\n");

	/* Succeeded: every check passed. */
	return 0;
}

/* Notes the size of a malloc and passes it on. */
void *
__wrap_malloc(
	size_t size)
{
	void *piece;

	/* Keeps the largest size that was asked. */
	if (size > largest)
		largest = size;

	/* Succeeded or not, the caller sees what malloc says. */
	piece = __real_malloc(size);
	return piece;
}

/* Notes the size of a calloc and passes it on. */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *piece;

	/* Keeps the largest size that was asked. */
	if (count * size > largest)
		largest = count * size;

	/* Succeeded or not, the caller sees what calloc says. */
	piece = __real_calloc(count, size);
	return piece;
}

/* Reports one check when it failed. */
static void
check(
	int passed,
	const char *what)
{
	/* Only failures are written, and counted. */
	if (passed == 0) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Writes a little-endian value of a number of bytes. */
static void
put(
	unsigned char *into,
	uint64_t value,
	unsigned int bytes)
{
	unsigned int i;

	/* Low byte first. */
	for (i = 0; i < bytes; i++)
		into[i] = (unsigned char)(value >> (8U * i));
}

/* Writes an archive of stored entries, with a digital signature after the last record when asked. */
static unsigned char *
build(
	unsigned int count,
	int signature,
	size_t *length)
{
	unsigned char *bytes;
	unsigned char *at;
	char name[16];
	size_t step;
	size_t central;
	size_t size;
	unsigned int i;

	/* Room for the local parts, the records, the signature and the end record. */
	step = TEST_LOCAL + TEST_NAME + TEST_DATA;
	central = count * step;
	size = count * (size_t)(TEST_CENTRAL + TEST_NAME);
	if (signature != 0)
		size += 6U;
	*length = central + size + TEST_END;
	bytes = calloc(*length, 1);
	if (bytes == NULL)
		exit(1);

	/* Each entry's local header, name and data, and its central record. */
	for (i = 0; i < count; i++) {
		(void)snprintf(name, sizeof(name), "f%04u", i);
		at = bytes + i * step;
		put(at, 0x04034b50U, 4);
		put(at + 18, TEST_DATA, 4);
		put(at + 22, TEST_DATA, 4);
		put(at + 26, TEST_NAME, 2);
		memcpy(at + TEST_LOCAL, name, TEST_NAME);

		at = bytes + central + i * (size_t)(TEST_CENTRAL + TEST_NAME);
		put(at, 0x02014b50U, 4);
		put(at + 20, TEST_DATA, 4);
		put(at + 24, TEST_DATA, 4);
		put(at + 28, TEST_NAME, 2);
		put(at + 42, i * step, 4);
		memcpy(at + TEST_CENTRAL, name, TEST_NAME);
	}

	/* The signature record holds no bytes of its own. */
	if (signature != 0)
		put(bytes + central + size - 6U, 0x05054b50U, 4);

	/* The end record. */
	at = bytes + central + size;
	put(at, 0x06054b50U, 4);
	put(at + 8, count, 2);
	put(at + 10, count, 2);
	put(at + 12, size, 4);
	put(at + 16, central, 4);

	/* Succeeded: the archive is written. */
	return bytes;
}

/* The central record of one entry of an archive that build wrote without a signature. */
static unsigned char *
record(
	unsigned char *bytes,
	size_t length,
	unsigned int index)
{
	const unsigned char *end;
	size_t central;

	/* The end record says where the directory starts. */
	end = bytes + length - TEST_END;
	central = (size_t)end[16] | ((size_t)end[17] << 8) | ((size_t)end[18] << 16) | ((size_t)end[19] << 24);

	/* The records are all as long as each other. */
	return bytes + central + index * (size_t)(TEST_CENTRAL + TEST_NAME);
}

/* The source over memory. */
static int
memory_read(
	void *context,
	void *buffer,
	size_t size,
	off_t position)
{
	struct memory *memory;

	/* The reading that is to fail does, once. */
	memory = context;
	memory->reads++;
	if (memory->reads == memory->fail_at)
		return -1;

	/* A reading past the end cannot be given. */
	if (position < 0 || (size_t)position > memory->length || size > memory->length - (size_t)position)
		return -1;
	memcpy(buffer, memory->bytes + position, size);

	/* Succeeded: the buffer is full. */
	return 0;
}

/* The source of the sparse archive: zeros, the first central signature and the end record. */
static int
sparse_read(
	void *context,
	void *buffer,
	size_t size,
	off_t position)
{
	const struct sparse *sparse;
	unsigned char *into;
	off_t at;
	size_t i;

	sparse = context;
	into = buffer;

	/* Only the signature and the end record are not zero. */
	memset(buffer, 0, size);
	if (position == sparse->central && size == 4U)
		put(into, 0x02014b50U, 4);
	for (i = 0; i < size; i++) {
		at = position + (off_t)i;
		if (at >= sparse->length - (off_t)TEST_END)
			into[i] = sparse->end[at - (sparse->length - (off_t)TEST_END)];
	}

	/* Succeeded: the buffer is full. */
	return 0;
}

/* Loads an archive held in memory; the failing reading of memory is kept. */
static int
load(
	struct unzip_archive *archive,
	struct memory *memory,
	const unsigned char *bytes,
	size_t length,
	int later)
{
	int result;

	/* The source starts counting again. */
	memory->bytes = bytes;
	memory->length = length;
	memory->reads = 0;
	memset(archive, 0, sizeof(*archive));
	archive->source = memory_read;
	archive->context = memory;
	archive->length = (off_t)length;
	archive->later = later;
	result = unzip_load(archive);

	/* What unzip_load said. */
	return result;
}

/* With later, three readings open an archive, and placing gives what reading at once gives. */
static void
test_later(void)
{
	struct unzip_archive archive;
	struct unzip_archive at_once;
	struct memory memory;
	struct memory other;
	unsigned char *bytes;
	size_t length;
	size_t i;
	int result;
	int same;

	/* The end of the file, the first signature of the directory and the directory. */
	bytes = build(1000, 0, &length);
	memset(&memory, 0, sizeof(memory));
	memset(&other, 0, sizeof(other));
	result = load(&archive, &memory, bytes, length, 1);
	check(result == UNZIP_LOAD_OK && archive.count == 1000U, "later: 1000 entries load");
	check(memory.reads == 3UL, "later: three readings");
	result = load(&at_once, &other, bytes, length, 0);
	check(result == UNZIP_LOAD_OK && other.reads == 1003UL, "at once: a reading for every entry");

	/* Every entry is still to be placed, then lies where reading at once found it. */
	same = 1;
	for (i = 0; i < archive.count; i++) {
		if (archive.entries[i].unplaced != 1 || archive.entries[i].broken != 0)
			same = 0;
		result = unzip_entry_place(&archive, &archive.entries[i]);
		if (result != UNZIP_PLACE_OK || archive.entries[i].unplaced != 0)
			same = 0;
		if (archive.entries[i].data != at_once.entries[i].data || at_once.entries[i].unplaced != 0)
			same = 0;
		if (archive.entries[i].data != (off_t)(i * (TEST_LOCAL + TEST_NAME + TEST_DATA) + TEST_LOCAL + TEST_NAME))
			same = 0;
	}
	check(same, "later: every entry is placed as when read at once");

	/* A place that is known is not read again. */
	result = unzip_entry_place(&archive, &archive.entries[0]);
	check(result == UNZIP_PLACE_OK && memory.reads == 1003UL, "later: the second asking reads nothing");

	/* A second unload finds nothing, and the source stays. */
	unzip_unload(&archive);
	unzip_unload(&archive);
	check(archive.entries == NULL && archive.count == 0U && archive.source == memory_read, "unload twice");
	unzip_unload(&at_once);

	/* Every reading of both ways fails in turn. */
	sweep(bytes, length, 0);
	sweep(bytes, length, 1);
	free(bytes);
}

/* A header that cannot be read leaves the entry as it was, and can be asked again. */
static void
test_unread(void)
{
	struct unzip_archive archive;
	struct memory memory;
	unsigned char *bytes;
	size_t length;
	int result;

	/* The fourth reading is the first entry's header. */
	bytes = build(2, 0, &length);
	memset(&memory, 0, sizeof(memory));
	result = load(&archive, &memory, bytes, length, 1);
	check(result == UNZIP_LOAD_OK, "unread: loads");
	memory.fail_at = 4;
	result = unzip_entry_place(&archive, &archive.entries[0]);
	check(result == UNZIP_PLACE_UNREAD, "unread: the first asking says so");
	check(archive.entries[0].broken == 0 && archive.entries[0].unplaced == 1 && archive.entries[0].data == 0, "unread: nothing changed");
	result = unzip_entry_place(&archive, &archive.entries[0]);
	check(result == UNZIP_PLACE_OK && archive.entries[0].data == (off_t)(TEST_LOCAL + TEST_NAME), "unread: the second asking places it");
	unzip_unload(&archive);

	/* Read with the directory, as the unzip command reads it, such an entry is broken. */
	result = load(&archive, &memory, bytes, length, 0);
	check(result == UNZIP_LOAD_OK && archive.entries[0].broken == 1 && archive.entries[0].unplaced == 0, "unread at once: broken");
	check(archive.entries[1].broken == 0, "unread at once: the next entry is whole");
	unzip_unload(&archive);

	/* A directory that cannot be read is told apart from a damaged one. */
	memory.fail_at = 3;
	result = load(&archive, &memory, bytes, length, 1);
	check(result == UNZIP_LOAD_READ, "unread: the directory");
	unzip_unload(&archive);
	free(bytes);
}

/* What the directory alone shows to lie outside is broken as soon as it is loaded. */
static void
test_ranges(void)
{
	static const char *const what[] = {
		"ranges: a header inside the directory",
		"ranges: data reaching into the directory",
		"ranges: a name that pushes the data into the directory",
		"ranges: no local header there"
	};
	struct unzip_archive archive;
	struct memory memory;
	struct unzip_entry *entry;
	unsigned char *bytes;
	unsigned char *second;
	size_t length;
	uint64_t central;
	uint64_t local;
	int result;
	int which;

	/* The second of two entries is made wrong in one way at a time. */
	for (which = 0; which < 4; which++) {
		bytes = build(2, 0, &length);
		second = record(bytes, length, 1);
		central = (uint64_t)(record(bytes, length, 0) - bytes);
		local = TEST_LOCAL + TEST_NAME + TEST_DATA;
		if (which == 0)
			put(second + 42, central - TEST_LOCAL + 1U, 4);
		else if (which == 1)
			put(second + 20, central - local - TEST_LOCAL + 1U, 4);
		else if (which == 2)
			put(second + 20, central - local - TEST_LOCAL, 4);
		else
			put(second + 42, local + 1U, 4);

		/* The first two show in the directory; the others only in the header. */
		memset(&memory, 0, sizeof(memory));
		result = load(&archive, &memory, bytes, length, 1);
		check(result == UNZIP_LOAD_OK, what[which]);
		entry = &archive.entries[1];
		if (which < 2)
			check(entry->broken == 1 && entry->unplaced == 0, what[which]);
		else
			check(entry->broken == 0 && entry->unplaced == 1, what[which]);
		result = unzip_entry_place(&archive, entry);
		check(result == UNZIP_PLACE_BROKEN && entry->broken == 1 && entry->unplaced == 0, what[which]);
		if (which < 2)
			check(memory.reads == 3UL, what[which]);
		result = unzip_entry_place(&archive, entry);
		check(result == UNZIP_PLACE_BROKEN, what[which]);
		unzip_unload(&archive);
		free(bytes);
	}

	/* Two entries at the same data are refused before any header is read. */
	bytes = build(2, 0, &length);
	put(record(bytes, length, 1) + 42, 0, 4);
	memset(&memory, 0, sizeof(memory));
	result = load(&archive, &memory, bytes, length, 1);
	check(result == UNZIP_LOAD_OVERLAP && memory.reads == 3UL, "ranges: the same data twice");
	unzip_unload(&archive);

	/* Nor may one begin before the other's header and data can have ended. */
	put(record(bytes, length, 1) + 42, TEST_LOCAL + TEST_DATA - 1U, 4);
	result = load(&archive, &memory, bytes, length, 1);
	check(result == UNZIP_LOAD_OVERLAP, "ranges: one beginning within the other");
	unzip_unload(&archive);
	free(bytes);
}

/* The bounds refuse an archive before memory is taken for what passes them. */
static void
test_bounds(void)
{
	struct unzip_archive archive;
	struct memory memory;
	struct sparse sparse;
	unsigned char *bytes;
	size_t length;
	uint64_t size;
	int result;

	/* A directory claimed to be 3 GiB in a file of 4 GiB, with 64 MiB taken at most. */
	memset(&sparse, 0, sizeof(sparse));
	size = (uint64_t)3 << 30;
	sparse.length = (off_t)((uint64_t)4 << 30);
	sparse.central = sparse.length - (off_t)TEST_END - (off_t)size;
	put(sparse.end, 0x06054b50U, 4);
	put(sparse.end + 8, 1, 2);
	put(sparse.end + 10, 1, 2);
	put(sparse.end + 12, size, 4);
	put(sparse.end + 16, (uint64_t)sparse.central, 4);
	memset(&archive, 0, sizeof(archive));
	archive.source = sparse_read;
	archive.context = &sparse;
	archive.length = sparse.length;
	archive.central_max = (size_t)64 << 20;
	archive.later = 1;
	largest = 0;
	result = unzip_load(&archive);
	check(result == UNZIP_LOAD_LARGE, "bounds: a directory of 3 GiB is too large");
	check(largest < ((size_t)1 << 20), "bounds: no memory was taken for it");
	unzip_unload(&archive);

	/* The bound on the directory is the most that is taken. */
	bytes = build(1001, 0, &length);
	memset(&memory, 0, sizeof(memory));
	size = 1001U * (TEST_CENTRAL + TEST_NAME);
	result = load(&archive, &memory, bytes, length, 1);
	unzip_unload(&archive);
	archive.central_max = (size_t)size;
	result = unzip_load(&archive);
	check(result == UNZIP_LOAD_OK, "bounds: a directory of the bound's length");
	unzip_unload(&archive);
	archive.central_max = (size_t)size - 1U;
	result = unzip_load(&archive);
	check(result == UNZIP_LOAD_LARGE, "bounds: a directory one byte longer");
	unzip_unload(&archive);

	/* One entry more than the bound, and no table larger than the bound. */
	archive.central_max = 0;
	archive.count_max = 1000;
	largest = 0;
	result = unzip_load(&archive);
	check(result == UNZIP_LOAD_LARGE, "bounds: 1001 entries, 1000 taken");
	check(largest <= 1000U * sizeof(struct unzip_entry), "bounds: the table is of the bound");
	unzip_unload(&archive);
	free(bytes);

	/* Exactly the bound, also with a signature after the last record. */
	bytes = build(1000, 0, &length);
	memory.bytes = bytes;
	memory.length = length;
	archive.length = (off_t)length;
	result = unzip_load(&archive);
	check(result == UNZIP_LOAD_OK && archive.count == 1000U, "bounds: 1000 entries, 1000 taken");
	unzip_unload(&archive);
	free(bytes);
	bytes = build(1000, 1, &length);
	memory.bytes = bytes;
	memory.length = length;
	archive.length = (off_t)length;
	result = unzip_load(&archive);
	check(result == UNZIP_LOAD_OK && archive.count == 1000U, "bounds: a signature is no entry");
	unzip_unload(&archive);
	free(bytes);
}

/* One archive of the unzip test: both ways of loading agree, and failing readings do no harm. */
static void
test_file(
	const char *path)
{
	struct unzip_archive archive;
	struct unzip_archive at_once;
	struct memory memory;
	struct memory other;
	unsigned char *bytes;
	FILE *file;
	long length;
	size_t got;
	size_t count;
	size_t i;
	int result;
	int first;
	int same;
	int error;

	/* Finds the length of the file. */
	file = fopen(path, "rb");
	if (file == NULL)
		exit(1);
	error = fseek(file, 0, SEEK_END);
	if (error != 0)
		exit(1);
	length = ftell(file);
	if (length < 0)
		exit(1);
	error = fseek(file, 0, SEEK_SET);
	if (error != 0)
		exit(1);

	/* Takes the whole file; one byte more so that an empty one has a buffer. */
	bytes = malloc((size_t)length + 1U);
	if (bytes == NULL)
		exit(1);
	got = fread(bytes, 1, (size_t)length, file);
	if (got != (size_t)length)
		exit(1);
	(void)fclose(file);

	/* Loads both ways; the names are converted as a library would. */
	memset(&memory, 0, sizeof(memory));
	memset(&other, 0, sizeof(other));
	result = load(&archive, &memory, bytes, (size_t)length, 1);
	first = load(&at_once, &other, bytes, (size_t)length, 0);
	if (result == UNZIP_LOAD_OK)
		(void)unzip_names(&archive, UNZIP_CHARSET_AUTO);

	/* An archive that loads at once loads later too, and its entries are placed the same. */
	if (first == UNZIP_LOAD_OK) {
		check(result == UNZIP_LOAD_OK && archive.count == at_once.count, path);
		same = 1;
		for (i = 0; result == UNZIP_LOAD_OK && i < archive.count; i++) {
			(void)unzip_entry_place(&archive, &archive.entries[i]);
			if (archive.entries[i].broken != at_once.entries[i].broken)
				same = 0;
			if (archive.entries[i].broken == 0 && archive.entries[i].data != at_once.entries[i].data)
				same = 0;
		}
		check(same, path);
	}
	count = at_once.count;
	unzip_unload(&archive);
	unzip_unload(&at_once);

	/* Every reading fails in turn, for archives small enough to try them all. */
	if (count <= TEST_SWEEP_MAX && (size_t)length <= TEST_SWEEP_BYTES) {
		sweep(bytes, (size_t)length, 0);
		sweep(bytes, (size_t)length, 1);
	}
	free(bytes);
}

/* Fails each reading of loading and placing in turn; nothing crashes or leaks, and asking again reads. */
static void
sweep(
	const unsigned char *bytes,
	size_t length,
	int later)
{
	struct unzip_archive archive;
	struct memory memory;
	unsigned long n;
	size_t i;
	int result;
	int placed;
	int again;

	/* Goes on until a run in which the failing reading is never reached. */
	memset(&memory, 0, sizeof(memory));
	for (n = 1;; n++) {
		memory.fail_at = n;
		result = load(&archive, &memory, bytes, length, later);
		again = 1;
		for (i = 0; result == UNZIP_LOAD_OK && i < archive.count; i++) {
			placed = unzip_entry_place(&archive, &archive.entries[i]);
			if (placed == UNZIP_PLACE_UNREAD)
				placed = unzip_entry_place(&archive, &archive.entries[i]);
			if (placed == UNZIP_PLACE_UNREAD)
				again = 0;
		}
		check(again, "sweep: the asking after a failed one reads");
		unzip_unload(&archive);
		if (memory.reads < n)
			break;
	}
}
