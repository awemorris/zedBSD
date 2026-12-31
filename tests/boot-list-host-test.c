/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot menu's list of kernels and system images
 * (bootloader/common/boot-list.c) and of the directory and inode reading
 * the loader's UFS reader gives it (bootloader/common/ufs-read.c), linked
 * as they are built.
 *
 * "tree DIR" writes a directory tree; the shell script turns it into a UFS
 * image with mk/tools/ufs_format.py; "check IMAGE" reads the image.  The
 * check patches the image in memory: the dates (the image writer stores
 * none), the order of the inode numbers in /boot, damaged directory
 * blocks, a damaged inode and a failing read.
 *
 * Expected values are worked out by hand from the rules of the list, not
 * taken from what the code answers.
 *
 * tests/boot-list-host-test.sh builds and runs it.  The last line is
 * "PASS" or "FAIL".
 */

#define _DEFAULT_SOURCE

#include "bootloader/common/boot-list.h"
#include "bootloader/common/ufs-read.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* The number of kernels with a version in their name that /boot holds. */
#define HEX_KERNELS 400

/* The names /boot holds: . and .., the special and the refused ones, and the versioned ones. */
#define BOOT_RECORDS (2 + 7 + HEX_KERNELS)

/* The date the versioned kernels are dated from. */
#define BASE_DATE INT64_C(1700000000)

/* The size of the files of the record limit, in 512 byte blocks. */
#define FULL_CHUNKS 512
#define MANY_CHUNKS 513

/* The medium of the test: the image in memory, its reads and its failures. */
struct medium {
	uint8_t *bytes;
	size_t length;
	unsigned long reads;
	long fail_after;
};

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

/*
 * The reader's storage and the list, which are too large for a stack.  The
 * storage stands on a page, as the loader's does, so that a device that asks
 * for page aligned buffers can be given every read's.
 */
static _Alignas(4096) struct zbl_ufs_work work;
static struct zbl_boot_list list;

static void expect(int condition, const char *what);
static void hex_name(int index, char *name, size_t capacity);
static int64_t hex_date(int index);
static void write_file(const char *root, const char *name, const void *bytes, size_t length);
static void make_directory(const char *root, const char *name);
static void write_records(const char *root, const char *name, size_t records);
static int tree_write(const char *root);
static int medium_read(void *context, uint64_t block, uint32_t count, void *buffer);
static uint32_t get32(const uint8_t *bytes);
static uint64_t get64(const uint8_t *bytes);
static void put16(uint8_t *bytes, uint16_t value);
static void put32(uint8_t *bytes, uint32_t value);
static void put64(uint8_t *bytes, uint64_t value);
static uint8_t *inode_of(struct medium *medium, uint32_t number);
static uint8_t *block_of(struct medium *medium, uint32_t number, unsigned index);
static uint32_t number_of(struct zbl_ufs_volume *volume, const char *directory, const char *name);
static int listed(const char *name);
static void test_directory(struct zbl_ufs_volume *volume, struct medium *medium);
static void shuffle_numbers(struct zbl_ufs_volume *volume, struct medium *medium);
static void date_files(struct zbl_ufs_volume *volume, struct medium *medium);
static void test_scan(struct zbl_ufs_volume *volume, struct medium *medium);
static enum zbl_ufs_result read_odd(struct zbl_ufs_volume *volume, char *names, size_t capacity);
static void record_put(uint8_t *block, uint32_t at, uint32_t number, uint16_t record_length, uint8_t name_length, const char *name);
static void test_damaged_directory(struct zbl_ufs_volume *volume, struct medium *medium);
static void test_names(void);
static void add_item(const char *name, int64_t modified, uint64_t size, uint16_t place);
static void test_add_rules(void);
static void test_order(void);
static void test_limit(void);
static void test_calendar(void);
static void test_failures(struct zbl_ufs_volume *volume, struct medium *medium);
static void test_record_limit(struct zbl_ufs_volume *volume, struct medium *medium);
static int check_image(const char *path);

int
main(int argc, char **argv)
{
	int status;

	/* Writes the tree, or checks the image made from it. */
	if (argc == 3 && strcmp(argv[1], "tree") == 0) {
		status = tree_write(argv[2]);
		return status;
	}
	if (argc == 3 && strcmp(argv[1], "check") == 0) {
		status = check_image(argv[2]);
		return status;
	}

	fprintf(stderr, "usage: %s tree DIR | check IMAGE\n", argv[0]);
	return 2;
}

/* Counts one check and reports it when it fails. */
static void
expect(
	int condition,
	const char *what)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("  failed: %s\n", what);
}

/* Names the versioned kernel of an index; the version is a 40-bit number. */
static void
hex_name(
	int index,
	char *name,
	size_t capacity)
{
	unsigned long long version;

	version = ((unsigned long long)index * 2654435761ULL + 1ULL) & 0xffffffffffULL;
	snprintf(name, capacity, "vmunix-%010llx", version);
}

/* Dates the versioned kernel of an index; 173 is coprime with 400. */
static int64_t
hex_date(
	int index)
{
	return BASE_DATE + (int64_t)((index * 173) % HEX_KERNELS) * 3600;
}

/* Writes one file of the tree. */
static void
write_file(
	const char *root,
	const char *name,
	const void *bytes,
	size_t length)
{
	char path[4096];
	FILE *file;
	size_t written;

	snprintf(path, sizeof(path), "%s/%s", root, name);
	file = fopen(path, "wb");
	if (file == NULL) {
		perror(path);
		exit(1);
	}
	written = fwrite(bytes, 1, length, file);
	if (written != length) {
		perror(path);
		exit(1);
	}
	fclose(file);
}

/* Makes one directory of the tree. */
static void
make_directory(
	const char *root,
	const char *name)
{
	char path[4096];
	int status;

	snprintf(path, sizeof(path), "%s/%s", root, name);
	status = mkdir(path, 0755);
	if (status != 0) {
		perror(path);
		exit(1);
	}
}

/*
 * Writes a file holding directory records of 16 bytes, 32 to a 512 byte
 * block, so that the inode of the file, once it says directory, is one.
 * The records name "q", which no rule lists.  A last block of one record
 * stretches it to the block's end.
 */
static void
write_records(
	const char *root,
	const char *name,
	size_t records)
{
	uint8_t *bytes;
	size_t length;
	size_t index;
	size_t at;
	uint16_t record;

	length = (records + 31) / 32 * 512;
	bytes = calloc(1, length);
	if (bytes == NULL)
		exit(1);
	at = 0;
	for (index = 0; index < records; index++) {
		record = 16;
		if (index + 1 == records)
			record = (uint16_t)(512 - at % 512);
		put32(bytes + at, 2);
		put16(bytes + at + 4, record);
		bytes[at + 6] = 4;
		bytes[at + 7] = 1;
		bytes[at + 8] = 'q';
		at += record;
	}
	write_file(root, name, bytes, length);
	free(bytes);
}

/* Writes the tree the image is made from. */
static int
tree_write(
	const char *root)
{
	char name[128];
	char path[4096];
	char content[64];
	int index;
	int status;

	status = mkdir(root, 0755);
	if (status != 0) {
		perror(root);
		return 1;
	}
	make_directory(root, "boot");
	make_directory(root, "boot/vmunix-dir");
	make_directory(root, "odd");

	write_file(root, "boot/vmunix", "current", 7);
	write_file(root, "boot/vmunix.old", "previous", 8);
	write_file(root, "boot/vmunix.new", "half written", 12);
	write_file(root, "boot/logo.ppm", "P6", 2);
	write_file(root, "boot/vmunix-empty", "", 0);
	snprintf(path, sizeof(path), "%s/boot/vmunix-link", root);
	status = symlink("vmunix", path);
	if (status != 0) {
		perror(path);
		return 1;
	}

	/* Each versioned kernel holds its own name, so that its size is known. */
	for (index = 0; index < HEX_KERNELS; index++) {
		hex_name(index, name, sizeof(name));
		snprintf(content, sizeof(content), "boot/%s", name);
		write_file(root, content, name, strlen(name));
	}

	write_file(root, "odd/entry", "x", 1);
	write_records(root, "full", FULL_CHUNKS * 32);
	write_records(root, "many", FULL_CHUNKS * 32 + 1);
	return 0;
}

/*
 * Reads blocks of 512 bytes from the image in memory, counting and failing as
 * asked.  It refuses a buffer off a page boundary, as a device with a large
 * IoAlign would.
 */
static int
medium_read(
	void *context,
	uint64_t block,
	uint32_t count,
	void *buffer)
{
	struct medium *medium;

	medium = context;
	if (((uintptr_t)buffer & 4095U) != 0)
		return -1;
	if (medium->fail_after >= 0 && medium->reads >= (unsigned long)medium->fail_after)
		return -1;
	medium->reads++;
	if ((block + count) * 512 > medium->length)
		return -1;
	memcpy(buffer, medium->bytes + block * 512, (size_t)count * 512);
	return 0;
}

/* Decodes a little-endian 32-bit field. */
static uint32_t
get32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
	    (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/* Decodes a little-endian 64-bit field. */
static uint64_t
get64(
	const uint8_t *bytes)
{
	return (uint64_t)get32(bytes) | (uint64_t)get32(bytes + 4) << 32;
}

/* Encodes a little-endian 16-bit field. */
static void
put16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Encodes a little-endian 32-bit field. */
static void
put32(
	uint8_t *bytes,
	uint32_t value)
{
	put16(bytes, (uint16_t)value);
	put16(bytes + 2, (uint16_t)(value >> 16));
}

/* Encodes a little-endian 64-bit field. */
static void
put64(
	uint8_t *bytes,
	uint64_t value)
{
	put32(bytes, (uint32_t)value);
	put32(bytes + 4, (uint32_t)(value >> 32));
}

/* Finds an inode in the image, from the superblock's geometry. */
static uint8_t *
inode_of(
	struct medium *medium,
	uint32_t number)
{
	const uint8_t *super;
	uint32_t iblkno;
	uint32_t fsize;
	uint32_t ipg;
	uint32_t fpg;
	uint64_t offset;

	super = medium->bytes + 65536;
	iblkno = get32(super + 16);
	fsize = get32(super + 52);
	ipg = get32(super + 184);
	fpg = get32(super + 188);
	offset = ((uint64_t)(number / ipg) * fpg + iblkno) * fsize + (uint64_t)(number % ipg) * 256;
	return medium->bytes + offset;
}

/* Finds a direct block of an inode in the image. */
static uint8_t *
block_of(
	struct medium *medium,
	uint32_t number,
	unsigned index)
{
	uint32_t fsize;
	uint64_t fragment;

	fsize = get32(medium->bytes + 65536 + 52);
	fragment = get64(inode_of(medium, number) + 112 + index * 8);
	return medium->bytes + fragment * fsize;
}

/* Finds the inode number a directory gives a name, or 0. */
static uint32_t
number_of(
	struct zbl_ufs_volume *volume,
	const char *directory,
	const char *name)
{
	struct zbl_ufs_directory open;
	struct zbl_ufs_entry entry;
	enum zbl_ufs_result result;

	result = zbl_ufs_directory_open(volume, directory, &open);
	if (result != ZBL_UFS_OK)
		return 0;
	for (;;) {
		result = zbl_ufs_directory_next(volume, &open, &entry);
		if (result != ZBL_UFS_OK)
			return 0;
		if (strcmp(entry.name, name) == 0)
			return entry.number;
	}
}

/* Reports whether the list holds a name. */
static int
listed(
	const char *name)
{
	uint32_t index;

	for (index = 0; index < list.count; index++) {
		if (strcmp(list.items[index].name, name) == 0)
			return 1;
	}
	return 0;
}

/* (a) Every name of /boot is read once, and the paths are refused as they should be. */
static void
test_directory(
	struct zbl_ufs_volume *volume,
	struct medium *medium)
{
	static int seen_hex[HEX_KERNELS];
	static const char *const others[] = {
		".", "..", "vmunix", "vmunix.old", "vmunix.new", "logo.ppm", "vmunix-empty", "vmunix-link", "vmunix-dir"
	};
	int seen_others[9];
	struct zbl_ufs_directory directory;
	struct zbl_ufs_entry entry;
	struct zbl_ufs_information information;
	struct zbl_ufs_file file;
	static struct zbl_ufs_inode_cache cache;
	enum zbl_ufs_result result;
	char name[128];
	int total;
	int known;
	int index;
	uint32_t number;

	memset(seen_others, 0, sizeof(seen_others));
	result = zbl_ufs_directory_open(volume, "/boot", &directory);
	expect(result == ZBL_UFS_OK, "/boot opens");
	total = 0;
	for (;;) {
		result = zbl_ufs_directory_next(volume, &directory, &entry);
		if (result != ZBL_UFS_OK)
			break;
		total++;
		expect(strlen(entry.name) == entry.name_length, "a name is as long as its record says");
		known = 0;
		for (index = 0; index < 9; index++) {
			if (strcmp(entry.name, others[index]) == 0) {
				seen_others[index]++;
				known = 1;
			}
		}
		for (index = 0; !known && index < HEX_KERNELS; index++) {
			hex_name(index, name, sizeof(name));
			if (strcmp(entry.name, name) == 0) {
				seen_hex[index]++;
				known = 1;
			}
		}
		expect(known, "a name of /boot is one the tree made");
	}
	expect(result == ZBL_UFS_NOT_FOUND, "the end of a directory is NOT_FOUND");
	expect(total == BOOT_RECORDS, "/boot has as many records as the tree made");
	for (index = 0; index < 9; index++)
		expect(seen_others[index] == 1, others[index]);
	for (index = 0; index < HEX_KERNELS; index++)
		expect(seen_hex[index] == 1, "each versioned kernel is read once");

	/* Asking again after the end still reports the end. */
	result = zbl_ufs_directory_next(volume, &directory, &entry);
	expect(result == ZBL_UFS_NOT_FOUND, "the end stays the end");

	result = zbl_ufs_directory_open(volume, "/boot/vmunix", &directory);
	expect(result == ZBL_UFS_NOT_DIRECTORY, "a regular file is not a directory");
	result = zbl_ufs_directory_open(volume, "/boot/nothing", &directory);
	expect(result == ZBL_UFS_NOT_FOUND, "a missing directory is not found");
	result = zbl_ufs_directory_open(volume, "/boot/vmunix-link", &directory);
	expect(result == ZBL_UFS_SYMLINK, "a symbolic link is not followed");
	result = zbl_ufs_directory_open(volume, "boot", &directory);
	expect(result == ZBL_UFS_BAD_PATH, "a relative path is refused");

	/* The lookup answers as before. */
	result = zbl_ufs_lookup(volume, "/boot", &file);
	expect(result == ZBL_UFS_NOT_REGULAR, "lookup of a directory is NOT_REGULAR");
	result = zbl_ufs_lookup(volume, "/boot/vmunix", &file);
	expect(result == ZBL_UFS_OK && file.size == 7, "lookup of a file");
	result = zbl_ufs_lookup(volume, "/boot/vmunix-link", &file);
	expect(result == ZBL_UFS_SYMLINK, "lookup of a link is SYMLINK");
	result = zbl_ufs_lookup(volume, "/boot/vmunix/x", &file);
	expect(result == ZBL_UFS_NOT_DIRECTORY, "lookup through a file is NOT_DIRECTORY");
	result = zbl_ufs_lookup(volume, "/", &file);
	expect(result == ZBL_UFS_BAD_PATH, "lookup of the root is BAD_PATH");

	/* The inode's information, without opening. */
	cache.fragment = 0;
	result = zbl_ufs_inode_information(volume, &cache, number_of(volume, "/boot", "vmunix.old"), &information);
	expect(result == ZBL_UFS_OK, "information of a file");
	expect((information.mode & 0170000) == 0100000 && information.size == 8, "its type and size");
	number = number_of(volume, "/boot", "vmunix.old");
	medium->reads = 0;
	result = zbl_ufs_inode_information(volume, &cache, number, &information);
	expect(result == ZBL_UFS_OK && medium->reads == 0, "an inode of the block held is not read again");
	result = zbl_ufs_inode_information(volume, &cache, 0, &information);
	expect(result == ZBL_UFS_BAD_INODE, "inode 0 is bad");
	result = zbl_ufs_inode_information(volume, &cache, 1000000, &information);
	expect(result == ZBL_UFS_BAD_INODE, "a number past the inodes is bad");
}

/*
 * Permutes the inode numbers among the versioned kernels of /boot, so that
 * the order of the directory is not the order of the inodes.
 */
static void
shuffle_numbers(
	struct zbl_ufs_volume *volume,
	struct medium *medium)
{
	static uint8_t *fields[HEX_KERNELS];
	struct zbl_ufs_directory directory;
	enum zbl_ufs_result result;
	uint8_t *block;
	uint8_t *record;
	uint32_t number;
	uint32_t value;
	uint32_t size;
	uint32_t at;
	uint32_t state;
	int count;
	int index;
	int other;

	result = zbl_ufs_directory_open(volume, "/boot", &directory);
	expect(result == ZBL_UFS_OK, "/boot opens for the shuffle");
	number = directory.file.number;
	size = (uint32_t)directory.file.size;
	count = 0;
	for (at = 0; at < size;) {
		block = block_of(medium, number, at / 8192);
		record = block + at % 8192;
		if (get32(record) != 0 && record[7] == 17 && memcmp(record + 8, "vmunix-", 7) == 0 && count < HEX_KERNELS) {
			fields[count] = record;
			count++;
		}
		at += (uint32_t)record[4] | (uint32_t)record[5] << 8;
	}
	expect(count == HEX_KERNELS, "the versioned records are found");

	/* A fixed generator, so that a run repeats. */
	state = 12345;
	for (index = count - 1; index > 0; index--) {
		state = state * 1103515245U + 12345U;
		other = (int)((state >> 8) % (uint32_t)(index + 1));
		value = get32(fields[index]);
		put32(fields[index], get32(fields[other]));
		put32(fields[other], value);
	}
}

/* Writes the dates the image writer leaves at zero. */
static void
date_files(
	struct zbl_ufs_volume *volume,
	struct medium *medium)
{
	char name[128];
	uint32_t number;
	int index;

	for (index = 0; index < HEX_KERNELS; index++) {
		hex_name(index, name, sizeof(name));
		number = number_of(volume, "/boot", name);
		expect(number != 0, "a versioned kernel has an inode");
		put64(inode_of(medium, number) + 40, (uint64_t)hex_date(index));
	}

	/* The current and the previous kernel are the oldest of all. */
	put64(inode_of(medium, number_of(volume, "/boot", "vmunix")) + 40, 100);
	put64(inode_of(medium, number_of(volume, "/boot", "vmunix.old")) + 40, 50);
	put64(inode_of(medium, number_of(volume, "/boot", "vmunix.new")) + 40, (uint64_t)BASE_DATE * 2);
	put64(inode_of(medium, number_of(volume, "/boot", "vmunix-empty")) + 40, (uint64_t)BASE_DATE * 2);
}

/* (b) and (c): the scan of /boot, its order and the reads it costs. */
static void
test_scan(
	struct zbl_ufs_volume *volume,
	struct medium *medium)
{
	const struct zbl_boot_item *item;
	const char *version;
	char name[128];
	enum zbl_ufs_result result;
	uint32_t position;
	int rank;
	int index;
	size_t length;

	zbl_boot_list_init(&list);
	medium->reads = 0;
	result = zbl_boot_list_scan(&list, volume, "/boot", 3);
	printf("reads of the scan: %lu\n", medium->reads);
	expect(result == ZBL_UFS_OK, "the scan of /boot succeeds");
	expect(medium->reads <= 100, "400 kernels are scanned with at most 100 reads");
	expect(list.count == 2 + HEX_KERNELS, "the list holds vmunix, vmunix.old and the versioned ones");
	expect(list.truncated == 0, "nothing was left out");
	expect(!listed("vmunix.new"), "a .new is not listed");
	expect(!listed("logo.ppm"), "another file is not listed");
	expect(!listed("vmunix-empty"), "an empty file is not listed");
	expect(!listed("vmunix-link"), "a symbolic link is not listed");
	expect(!listed("vmunix-dir"), "a directory is not listed");

	zbl_boot_list_sort(&list);
	item = &list.items[list.order[0]];
	expect(strcmp(item->name, "vmunix") == 0 && item->modified == 100 && item->size == 7, "vmunix comes first");
	item = &list.items[list.order[1]];
	expect(strcmp(item->name, "vmunix.old") == 0 && item->modified == 50 && item->size == 8, "vmunix.old comes second");
	for (position = 2; position < list.count; position++) {
		/* The newest comes first: the one of date rank 399, then 398 and on. */
		rank = HEX_KERNELS - 1 - (int)(position - 2);
		for (index = 0; index < HEX_KERNELS; index++) {
			if ((index * 173) % HEX_KERNELS == rank)
				break;
		}
		hex_name(index, name, sizeof(name));
		item = &list.items[list.order[position]];
		expect(strcmp(item->name, name) == 0, "the versioned kernels are in the order of their dates");
		expect(item->modified == hex_date(index), "with their date");
		expect(item->size == strlen(name), "and their size");
		expect(item->kind == ZBL_BOOT_ITEM_KERNEL && item->place == 3, "as kernels of this place");
		expect(item->number == number_of(volume, "/boot", name), "and their inode");
		length = zbl_boot_name_version(item->name, &version);
		expect(length == 10 && memcmp(version, name + 7, 10) == 0, "and their version");
	}
}

/* Writes one directory block into /odd and reads it through. */
static enum zbl_ufs_result
read_odd(
	struct zbl_ufs_volume *volume,
	char *names,
	size_t capacity)
{
	struct zbl_ufs_directory directory;
	struct zbl_ufs_entry entry;
	enum zbl_ufs_result result;
	size_t used;

	names[0] = '\0';
	used = 0;
	result = zbl_ufs_directory_open(volume, "/odd", &directory);
	if (result != ZBL_UFS_OK)
		return result;
	for (;;) {
		result = zbl_ufs_directory_next(volume, &directory, &entry);
		if (result != ZBL_UFS_OK)
			return result;
		used += (size_t)snprintf(names + used, capacity - used, "%s=%u,%u;", entry.name,
		    (unsigned)entry.number, (unsigned)entry.type);
	}
}

/* Fills one record of a directory block. */
static void
record_put(
	uint8_t *block,
	uint32_t at,
	uint32_t number,
	uint16_t record_length,
	uint8_t name_length,
	const char *name)
{
	put32(block + at, number);
	put16(block + at + 4, record_length);
	block[at + 6] = 8;
	block[at + 7] = name_length;
	if (name != NULL)
		memcpy(block + at + 8, name, strlen(name));
}

/* (d) Damaged directory blocks are refused one at a time. */
static void
test_damaged_directory(
	struct zbl_ufs_volume *volume,
	struct medium *medium)
{
	struct zbl_ufs_directory directory;
	uint8_t *block;
	uint8_t *inode;
	char names[256];
	enum zbl_ufs_result result;
	uint32_t number;

	result = zbl_ufs_directory_open(volume, "/odd", &directory);
	expect(result == ZBL_UFS_OK, "/odd opens");
	number = directory.file.number;
	block = block_of(medium, number, 0);
	inode = inode_of(medium, number);

	/* A deleted record is skipped, and a last record stretches to the end. */
	memset(block, 0, 512);
	record_put(block, 0, 5, 16, 1, "a");
	record_put(block, 16, 0, 16, 4, "gone");
	record_put(block, 32, 6, 480, 1, "z");
	result = read_odd(volume, names, sizeof(names));
	expect(result == ZBL_UFS_NOT_FOUND, "a good block ends with NOT_FOUND");
	expect(strcmp(names, "a=5,8;z=6,8;") == 0, "a deleted record is skipped");

	/* A record of length 0. */
	memset(block, 0, 512);
	record_put(block, 0, 5, 0, 1, "a");
	result = read_odd(volume, names, sizeof(names));
	expect(result == ZBL_UFS_BAD_DIRECTORY, "a record of length 0");

	/* A record length that is no multiple of 4. */
	memset(block, 0, 512);
	record_put(block, 0, 5, 10, 1, "a");
	result = read_odd(volume, names, sizeof(names));
	expect(result == ZBL_UFS_BAD_DIRECTORY, "a length that is no multiple of 4");

	/* A record crossing the 512 byte block. */
	memset(block, 0, 512);
	record_put(block, 0, 5, 16, 1, "a");
	record_put(block, 16, 6, 512, 1, "z");
	result = read_odd(volume, names, sizeof(names));
	expect(result == ZBL_UFS_BAD_DIRECTORY, "a record that crosses the block");
	expect(strcmp(names, "a=5,8;") == 0, "after the record before it");

	/* A name longer than its record. */
	memset(block, 0, 512);
	record_put(block, 0, 5, 16, 20, NULL);
	record_put(block, 16, 0, 496, 0, NULL);
	result = read_odd(volume, names, sizeof(names));
	expect(result == ZBL_UFS_BAD_DIRECTORY, "a name longer than its record");

	/* A tail of 4 bytes, too short for a record's header. */
	memset(block, 0, 512);
	record_put(block, 0, 5, 508, 1, "a");
	result = read_odd(volume, names, sizeof(names));
	expect(result == ZBL_UFS_BAD_DIRECTORY, "a header that crosses the block");

	/* A size that is no multiple of 512, and one over 16 MiB. */
	put64(inode + 16, 500);
	result = zbl_ufs_directory_open(volume, "/odd", &directory);
	expect(result == ZBL_UFS_BAD_DIRECTORY, "a size that is no multiple of 512");
	put64(inode + 16, 16 * 1024 * 1024 + 512);
	result = zbl_ufs_directory_open(volume, "/odd", &directory);
	expect(result == ZBL_UFS_BAD_DIRECTORY, "a directory over 16 MiB");
	put64(inode + 16, 512);
}

/* (e) The rules of the names, the pairs and the matching. */
static void
test_names(void)
{
	static const struct {
		const char *name;
		enum zbl_boot_item_kind kind;
		const char *version;
	} table[] = {
		{ "vmunix", ZBL_BOOT_ITEM_KERNEL, "" },
		{ "vmunix.old", ZBL_BOOT_ITEM_KERNEL, "" },
		{ "vmunix-a", ZBL_BOOT_ITEM_KERNEL, "a" },
		{ "VMUNIX-UAT-35", ZBL_BOOT_ITEM_KERNEL, "UAT-35" },
		{ "vmunix-1.2_b+c", ZBL_BOOT_ITEM_KERNEL, "1.2_b+c" },
		{ "vmunix-", ZBL_BOOT_ITEM_KERNEL, "" },
		{ "vmunix-0123456789012345678901234567890", ZBL_BOOT_ITEM_KERNEL, "0123456789012345678901234567890" },
		{ "vmunix-01234567890123456789012345678901", ZBL_BOOT_ITEM_KERNEL, "" },
		{ "vmunix-a~b", ZBL_BOOT_ITEM_KERNEL, "" },
		{ "vmunix.pre-x", ZBL_BOOT_ITEM_KERNEL, "" },
		{ "vmunix-012345678901234567890123456789012345678901234567890123456", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmunix-01234567890123456789012345678901234567890123456789012345", ZBL_BOOT_ITEM_KERNEL, "" },
		{ "vmunix.new", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmunix.NEW", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmunix-1.tmp", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmunix.swap", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmuni", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmunix a", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmunix-\x7f", ZBL_BOOT_ITEM_NONE, "" },
		{ "vmunix-\xc3\xa9", ZBL_BOOT_ITEM_NONE, "" },
		{ "rootfs.img", ZBL_BOOT_ITEM_SYSTEM, "" },
		{ "ROOTFS.IMG", ZBL_BOOT_ITEM_SYSTEM, "" },
		{ "rootfs-UAT-35.img", ZBL_BOOT_ITEM_SYSTEM, "UAT-35" },
		{ "Rootfs-1.IMG", ZBL_BOOT_ITEM_SYSTEM, "1" },
		{ "rootfs-.img", ZBL_BOOT_ITEM_SYSTEM, "" },
		{ "rootfs-a b.img", ZBL_BOOT_ITEM_NONE, "" },
		{ "rootfs.img.new", ZBL_BOOT_ITEM_NONE, "" },
		{ "rootfs-a.iso", ZBL_BOOT_ITEM_NONE, "" },
		{ "rootfs2.img", ZBL_BOOT_ITEM_NONE, "" },
		{ "rootfs", ZBL_BOOT_ITEM_NONE, "" },
		{ "data.img", ZBL_BOOT_ITEM_DATA, "" },
		{ "data-home.img", ZBL_BOOT_ITEM_DATA, "" },
		{ "datax.img", ZBL_BOOT_ITEM_NONE, "" },
		{ "logo.ppm", ZBL_BOOT_ITEM_NONE, "" },
		{ "", ZBL_BOOT_ITEM_NONE, "" }
	};
	static const struct {
		const char *kernel;
		const char *system;
		int pair;
	} pairs[] = {
		{ "vmunix-a", "rootfs-a.img", 1 },
		{ "vmunix-UAT-35", "rootfs-uat-35.img", 1 },
		{ "vmunix", "rootfs.img", 1 },
		{ "VMUNIX", "ROOTFS.IMG", 1 },
		{ "vmunix.old", "rootfs.img", 0 },
		{ "vmunix-a", "rootfs-b.img", 0 },
		{ "vmunix-ab", "rootfs-a.img", 0 },
		{ "vmunix-a", "rootfs.img", 0 },
		{ "vmunix", "rootfs-a.img", 0 },
		{ "vmunix-a", "data-a.img", 0 },
		{ "rootfs-a.img", "vmunix-a", 0 }
	};
	static const struct {
		const char *name;
		const char *part;
		int matches;
	} matching[] = {
		{ "vmunix-UAT-35", "uat", 1 },
		{ "vmunix-UAT-35", "-35", 1 },
		{ "vmunix", "", 1 },
		{ "vmunix", "VMUNIX", 1 },
		{ "vmunix", "vmunixx", 0 },
		{ "vmunix-abc", "C", 1 },
		{ "vmunix-abc", "ba", 0 },
		{ "", "a", 0 }
	};
	const char *version;
	enum zbl_boot_item_kind kind;
	size_t length;
	size_t index;
	int answer;

	for (index = 0; index < sizeof(table) / sizeof(table[0]); index++) {
		kind = zbl_boot_name_kind(table[index].name);
		expect(kind == table[index].kind, table[index].name);
		version = "unset";
		length = zbl_boot_name_version(table[index].name, &version);
		expect(length == strlen(table[index].version), table[index].name);
		if (length != 0)
			expect(memcmp(version, table[index].version, length) == 0, table[index].name);
	}
	for (index = 0; index < sizeof(pairs) / sizeof(pairs[0]); index++) {
		answer = zbl_boot_names_pair(pairs[index].kernel, pairs[index].system);
		expect(answer == pairs[index].pair, pairs[index].kernel);
	}
	for (index = 0; index < sizeof(matching) / sizeof(matching[0]); index++) {
		answer = zbl_boot_name_matches(matching[index].name, matching[index].part);
		expect(answer == matching[index].matches, matching[index].part);
	}
}

/* Adds one item of a name, date, size and place to the list. */
static void
add_item(
	const char *name,
	int64_t modified,
	uint64_t size,
	uint16_t place)
{
	struct zbl_boot_item item;
	int added;

	memset(&item, 0, sizeof(item));
	snprintf(item.name, sizeof(item.name), "%s", name);
	item.modified = modified;
	item.size = size;
	item.place = place;
	added = zbl_boot_list_add(&list, &item);
	expect(added == 1, name);
}

/* The rules add checks by itself. */
static void
test_add_rules(void)
{
	struct zbl_boot_item item;
	int added;

	zbl_boot_list_init(&list);
	memset(&item, 0, sizeof(item));
	snprintf(item.name, sizeof(item.name), "vmunix");
	added = zbl_boot_list_add(&list, &item);
	expect(added == 0, "an empty file is not added");
	item.size = 0x04000000;
	added = zbl_boot_list_add(&list, &item);
	expect(added == 1, "a kernel of 64 MiB is added");
	item.size = 0x04000001;
	added = zbl_boot_list_add(&list, &item);
	expect(added == 0, "a kernel over 64 MiB is not");
	snprintf(item.name, sizeof(item.name), "rootfs.img");
	item.size = UINT64_C(8) * 1024 * 1024 * 1024;
	added = zbl_boot_list_add(&list, &item);
	expect(added == 1, "a system image of 8 GiB is added");
	expect(list.items[1].kind == ZBL_BOOT_ITEM_SYSTEM, "with the kind of its name");
	snprintf(item.name, sizeof(item.name), "logo.ppm");
	item.size = 1;
	added = zbl_boot_list_add(&list, &item);
	expect(added == 0, "another name is not added");
	memset(item.name, 'a', sizeof(item.name));
	memcpy(item.name, "vmunix-", 7);
	added = zbl_boot_list_add(&list, &item);
	expect(added == 0, "a name with no end is not added");
	expect(list.count == 2 && list.truncated == 0, "a refused item does not count as left out");
}

/* The order of the list: kind, place, the current kernels, date, name. */
static void
test_order(void)
{
	static const struct {
		const char *name;
		uint16_t place;
	} expected[] = {
		{ "vmunix", 1 },
		{ "vmunix.old", 1 },
		{ "vmunix-new", 1 },
		{ "vmunix-A", 1 },
		{ "vmunix-a", 1 },
		{ "vmunix-B", 1 },
		{ "vmunix-old", 1 },
		{ "vmunix", 4 },
		{ "vmunix-x", ZBL_BOOT_PLACE_FAT },
		{ "rootfs-x.img", 1 },
		{ "rootfs.img", 1 },
		{ "rootfs.img", ZBL_BOOT_PLACE_FAT },
		{ "data.img", ZBL_BOOT_PLACE_FAT }
	};
	const struct zbl_boot_item *item;
	uint32_t index;

	zbl_boot_list_init(&list);
	add_item("data.img", 900, 1, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-x", 800, 1, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs.img", 700, 1, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs.img", 100, 1, 1);
	add_item("vmunix-B", 500, 1, 1);
	add_item("vmunix-a", 500, 1, 1);
	add_item("rootfs-x.img", 600, 1, 1);
	add_item("vmunix", 1, 1, 4);
	add_item("vmunix-old", -5, 1, 1);
	add_item("vmunix-A", 500, 1, 1);
	add_item("vmunix.old", 2, 1, 1);
	add_item("vmunix-new", INT64_C(1) << 60, 1, 1);
	add_item("vmunix", 1, 1, 1);
	zbl_boot_list_sort(&list);
	expect(list.count == 13, "thirteen items");
	for (index = 0; index < list.count; index++) {
		item = &list.items[list.order[index]];
		expect(strcmp(item->name, expected[index].name) == 0 && item->place == expected[index].place,
		    expected[index].name);
	}

	/* An empty list sorts. */
	zbl_boot_list_init(&list);
	zbl_boot_list_sort(&list);
	expect(list.count == 0, "an empty list");
}

/* (f) The limit keeps the newest 1024 and always the current kernels. */
static void
test_limit(void)
{
	struct zbl_boot_item item;
	char name[64];
	int64_t newest;
	uint32_t index;
	uint32_t position;
	int added;
	int count;

	zbl_boot_list_init(&list);
	add_item("vmunix", 1, 1, 1);
	for (count = 0; count < 1023; count++) {
		snprintf(name, sizeof(name), "vmunix-%04d", count);
		add_item(name, 1000 + (count * 1001) % 1500, 1, 1);
	}
	expect(list.count == ZBL_BOOT_LIST_MAX && list.truncated == 0, "1024 items are not truncated");
	for (count = 1023; count < 1500; count++) {
		snprintf(name, sizeof(name), "vmunix-%04d", count);
		memset(&item, 0, sizeof(item));
		snprintf(item.name, sizeof(item.name), "%s", name);
		item.modified = 1000 + (count * 1001) % 1500;
		item.size = 1;
		item.place = 1;
		(void)zbl_boot_list_add(&list, &item);
		if (count == 1400) {
			add_item("vmunix.old", 2, 1, 1);
		}
	}
	expect(list.count == ZBL_BOOT_LIST_MAX, "the list stays at 1024");
	expect(list.truncated == 1, "and says it left some out");
	expect(listed("vmunix") && listed("vmunix.old"), "the current kernels stay, though the oldest");

	/*
	 * The 1022 others are the newest of the 1500: the dates are 1000 to
	 * 2499, so the oldest of them is 2499 - 1021 = 1478.
	 */
	newest = 0;
	for (index = 0; index < list.count; index++) {
		if (strcmp(list.items[index].name, "vmunix") == 0 || strcmp(list.items[index].name, "vmunix.old") == 0)
			continue;
		expect(list.items[index].modified >= 1478, "only the newest stay");
		if (list.items[index].modified > newest)
			newest = list.items[index].modified;
	}
	expect(newest == 2499, "the newest stays");

	/* One older than all of them is dropped. */
	memset(&item, 0, sizeof(item));
	snprintf(item.name, sizeof(item.name), "vmunix-older");
	item.modified = 3;
	item.size = 1;
	item.place = 1;
	added = zbl_boot_list_add(&list, &item);
	expect(added == 0 && !listed("vmunix-older"), "an older one is not added");

	zbl_boot_list_sort(&list);
	expect(strcmp(list.items[list.order[0]].name, "vmunix") == 0, "vmunix first");
	expect(strcmp(list.items[list.order[1]].name, "vmunix.old") == 0, "vmunix.old second");
	for (position = 3; position < list.count; position++) {
		expect(list.items[list.order[position - 1]].modified > list.items[list.order[position]].modified,
		    "the rest newest first");
	}
}

/* (g) The dates both ways, against the host's gmtime(). */
static void
test_calendar(void)
{
	static const struct {
		unsigned year, month, day, hour, minute;
		int64_t seconds;
	} table[] = {
		{ 1970, 1, 1, 0, 0, INT64_C(0) },
		{ 2000, 2, 29, 0, 0, INT64_C(951782400) },
		{ 2026, 12, 31, 3, 20, INT64_C(1798687200) },
		{ 2100, 3, 1, 0, 0, INT64_C(4107542400) },
		{ 9999, 12, 31, 23, 59, INT64_C(253402300740) }
	};
	unsigned year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;
	int64_t seconds;
	uint64_t state;
	time_t host_time;
	struct tm host;
	size_t index;
	int count;

	for (index = 0; index < sizeof(table) / sizeof(table[0]); index++) {
		seconds = zbl_boot_seconds(table[index].year, table[index].month, table[index].day,
		    table[index].hour, table[index].minute, 0);
		expect(seconds == table[index].seconds, "a date to seconds");
		zbl_boot_calendar(table[index].seconds, &year, &month, &day, &hour, &minute);
		expect(year == table[index].year && month == table[index].month && day == table[index].day &&
		    hour == table[index].hour && minute == table[index].minute, "seconds to a date");
	}

	state = 1;
	for (count = 0; count < 1000; count++) {
		state = state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
		seconds = (int64_t)((state >> 16) % UINT64_C(253402300800));
		if (count % 2 == 0)
			seconds %= INT64_C(4294967296);
		host_time = (time_t)seconds;
		gmtime_r(&host_time, &host);
		zbl_boot_calendar(seconds, &year, &month, &day, &hour, &minute);
		expect((int)year == host.tm_year + 1900 && (int)month == host.tm_mon + 1 && (int)day == host.tm_mday &&
		    (int)hour == host.tm_hour && (int)minute == host.tm_min, "as gmtime has it");
		expect(zbl_boot_seconds(year, month, day, hour, minute, (unsigned)host.tm_sec) == seconds, "and back");
	}

	/* Outside 1970 to 9999 the ends are given. */
	zbl_boot_calendar(-1, &year, &month, &day, &hour, &minute);
	expect(year == 1970 && month == 1 && day == 1 && hour == 0 && minute == 0, "before 1970");
	zbl_boot_calendar(INT64_MIN, &year, &month, &day, &hour, &minute);
	expect(year == 1970 && month == 1 && day == 1, "far before 1970");
	zbl_boot_calendar(INT64_MAX, &year, &month, &day, &hour, &minute);
	expect(year == 9999 && month == 12 && day == 31 && hour == 23 && minute == 59, "after 9999");
}

/* (h) One damaged inode costs one name; a failing read keeps what was found. */
static void
test_failures(
	struct zbl_ufs_volume *volume,
	struct medium *medium)
{
	char name[128];
	enum zbl_ufs_result result;
	uint8_t *inode;
	unsigned long reads;
	uint16_t mode;
	uint32_t index;

	hex_name(77, name, sizeof(name));
	inode = inode_of(medium, number_of(volume, "/boot", name));
	mode = (uint16_t)(inode[0] | inode[1] << 8);
	put16(inode, 0);
	zbl_boot_list_init(&list);
	medium->reads = 0;
	result = zbl_boot_list_scan(&list, volume, "/boot", 3);
	reads = medium->reads;
	expect(result == ZBL_UFS_OK, "a damaged inode does not stop the scan");
	expect(list.count == 2 + HEX_KERNELS - 1, "all the others are listed");
	expect(!listed(name), "the damaged one is not");
	put16(inode, mode);

	/* Fails the reads from the middle of the scan on. */
	zbl_boot_list_init(&list);
	medium->reads = 0;
	medium->fail_after = (long)(reads / 2);
	result = zbl_boot_list_scan(&list, volume, "/boot", 3);
	medium->fail_after = -1;
	expect(result == ZBL_UFS_IO, "a failing read is IO");
	expect(list.count > 0 && list.count < 2 + HEX_KERNELS, "what was read before stays");
	for (index = 0; index < list.count; index++) {
		expect(list.items[index].size != 0 && list.items[index].kind == ZBL_BOOT_ITEM_KERNEL,
		    "with what its inode said");
	}

	/* A path that is not there, and one that is no directory. */
	zbl_boot_list_init(&list);
	result = zbl_boot_list_scan(&list, volume, "/nothing", 3);
	expect(result == ZBL_UFS_NOT_FOUND && list.count == 0, "a missing directory");
	result = zbl_boot_list_scan(&list, volume, "/boot/vmunix", 3);
	expect(result == ZBL_UFS_NOT_DIRECTORY, "a file for a directory");
}

/* (i) A scan looks at 16384 names at the most. */
static void
test_record_limit(
	struct zbl_ufs_volume *volume,
	struct medium *medium)
{
	enum zbl_ufs_result result;
	struct zbl_ufs_file file;
	uint32_t full;
	uint32_t many;

	/* The two files of directory records become directories. */
	result = zbl_ufs_lookup(volume, "/full", &file);
	expect(result == ZBL_UFS_OK && file.size == FULL_CHUNKS * 512, "/full is there");
	full = file.number;
	result = zbl_ufs_lookup(volume, "/many", &file);
	expect(result == ZBL_UFS_OK && file.size == MANY_CHUNKS * 512, "/many is there");
	many = file.number;
	put16(inode_of(medium, full), 0040755);
	put16(inode_of(medium, many), 0040755);

	/* 16384 records are all looked at; one more stops the scan. */
	zbl_boot_list_init(&list);
	result = zbl_boot_list_scan(&list, volume, "/full", 1);
	expect(result == ZBL_UFS_OK && list.count == 0 && list.truncated == 0, "16384 records are looked at");
	zbl_boot_list_init(&list);
	result = zbl_boot_list_scan(&list, volume, "/many", 1);
	expect(result == ZBL_UFS_OK && list.count == 0 && list.truncated == 1, "the 16385th stops the scan");
}

/* Reads the image and runs every group of checks. */
static int
check_image(
	const char *path)
{
	struct medium medium;
	struct zbl_ufs_device device;
	struct zbl_ufs_volume volume;
	enum zbl_ufs_result result;
	FILE *file;
	size_t read_bytes;
	long size;

	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		return 1;
	}
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);
	medium.bytes = malloc((size_t)size);
	if (medium.bytes == NULL)
		return 1;
	read_bytes = fread(medium.bytes, 1, (size_t)size, file);
	fclose(file);
	if (read_bytes != (size_t)size)
		return 1;
	medium.length = (size_t)size;
	medium.reads = 0;
	medium.fail_after = -1;

	device.context = &medium;
	device.block_size = 512;
	device.block_count = medium.length / 512;
	device.read = medium_read;
	result = zbl_ufs_mount(&volume, &device, &work);
	expect(result == ZBL_UFS_OK, "the image mounts");
	if (result == ZBL_UFS_OK) {
		test_directory(&volume, &medium);
		shuffle_numbers(&volume, &medium);
		date_files(&volume, &medium);
		test_scan(&volume, &medium);
		test_damaged_directory(&volume, &medium);
		test_failures(&volume, &medium);
		test_record_limit(&volume, &medium);
	}
	test_names();
	test_add_rules();
	test_order();
	test_limit();
	test_calendar();
	free(medium.bytes);

	printf("%d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		puts("FAIL");
		return 1;
	}
	puts("PASS");
	return 0;
}
