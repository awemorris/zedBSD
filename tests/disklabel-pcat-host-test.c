/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the choice between GPT and legacy MBR, and of the kind of
 * table each records on the disk.
 *
 * The real pcat.c, gpt.c and mbr.c read disks held in memory.  Each disk has
 * 32768 blocks of 512 bytes: the GPT is made of a protective MBR, the header
 * at block 1, its 128 entries from block 2 and the backup at the end.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/disklabel/disklabel.h>
#include <drivers/kapi/disk.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/partition.h>
#include <uapi/errno.h>

#define BLOCK 512U
#define BLOCKS 32768U
#define ENTRIES 128U
#define ENTRY_SIZE 128U
#define TABLE_BLOCKS 32U
#define CAPACITY 16U

/* The one disk of a case, and the block that cannot be read, if any. */
static uint8_t image[(size_t)BLOCKS * BLOCK];
static uint64_t unreadable;
static unsigned failures;

/* The kind of partition table the reader of the last scan recorded. */
static char recorded[8];

/* How many of the readers' messages told of partitions that are not used. */
static unsigned told_unused;

/* The kernel's block read, from the disk of the case. */
int
disk_read(
	struct disk *disk,
	uint64_t lba,
	uint32_t count,
	void *buffer)
{
	(void)disk;

	/* Refuses the block the case marks, and any block past the end. */
	if (lba + count > BLOCKS || (unreadable >= lba && unreadable < lba + count))
		return -1;

	/* Gives the blocks. */
	memcpy(buffer, image + lba * BLOCK, (size_t)count * BLOCK);
	return 0;
}

/* The kernel's record of a disk's partition table kind, kept for the case. */
void
disk_set_table(
	struct disk *disk,
	const char *table)
{
	(void)disk;
	snprintf(recorded, sizeof(recorded), "%s", table);
}

/* The kernel's memory, from the host. */
void *
kern_malloc(
	size_t bytes)
{
	return malloc(bytes);
}

/* The same, cleared. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/* Gives the memory back. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* Of the readers' messages, only the one about unused partitions is looked at. */
void
kern_logf(
	const char *format,
	...)
{
	char text[256];
	va_list arguments;
	const char *found;

	va_start(arguments, format);
	(void)vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	/* Counts it when it gives both numbers. */
	found = strstr(text, "has 17 partitions; only the first 16 are used");
	if (found != NULL)
		told_unused++;
}

/* Their diagnostic records are not looked at either. */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}

/* Stores a little-endian 32-bit value. */
static void
put32(
	uint8_t *bytes,
	uint32_t value)
{
	unsigned index;

	for (index = 0U; index < 4U; index++)
		bytes[index] = (uint8_t)(value >> (8U * index));
}

/* Stores a little-endian 64-bit value. */
static void
put64(
	uint8_t *bytes,
	uint64_t value)
{
	put32(bytes, (uint32_t)value);
	put32(bytes + 4U, (uint32_t)(value >> 32));
}

/* The reflected CRC-32 of the GPT. */
static uint32_t
checksum(
	const uint8_t *bytes,
	size_t size)
{
	uint32_t crc = 0xffffffffU;
	unsigned bit;

	while (size-- != 0U) {
		crc ^= *bytes++;
		for (bit = 0U; bit < 8U; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
	}

	return ~crc;
}

/* Writes one MBR entry. */
static void
mbr_entry(
	unsigned slot,
	uint8_t type,
	uint32_t start,
	uint32_t count)
{
	uint8_t *entry = image + 446U + 16U * slot;

	memset(entry, 0, 16U);
	entry[4] = type;
	put32(entry + 8U, start);
	put32(entry + 12U, count);
	image[510] = 0x55U;
	image[511] = 0xaaU;
}

/* Writes one of the two GPT headers. */
static void
gpt_header(
	uint64_t at,
	uint64_t alternate,
	uint64_t table)
{
	uint8_t *header = image + at * BLOCK;

	memset(header, 0, BLOCK);
	memcpy(header, "EFI PART", 8U);
	put32(header + 8U, 0x00010000U);
	put32(header + 12U, 92U);
	put64(header + 24U, at);
	put64(header + 32U, alternate);
	put64(header + 40U, 2U + TABLE_BLOCKS);
	put64(header + 48U, BLOCKS - TABLE_BLOCKS - 2U);
	memset(header + 56U, 0x5a, 16U);
	put64(header + 72U, table);
	put32(header + 80U, ENTRIES);
	put32(header + 84U, ENTRY_SIZE);
	put32(header + 88U, checksum(image + table * BLOCK, (size_t)ENTRIES * ENTRY_SIZE));
	put32(header + 16U, checksum(header, 92U));
}

/* Makes a GPT disk with one partition, blocks 2048 to 6143. */
static void
make_gpt(void)
{
	uint8_t *entry = image + 2U * BLOCK;

	memset(image, 0, sizeof(image));
	unreadable = UINT64_MAX;
	mbr_entry(0U, 0xeeU, 1U, BLOCKS - 1U);
	memset(entry, 0x11, 16U);
	memset(entry + 16U, 0x22, 16U);
	put64(entry + 32U, 2048U);
	put64(entry + 40U, 6143U);
	memcpy(image + (size_t)(BLOCKS - 1U - TABLE_BLOCKS) * BLOCK, entry, (size_t)ENTRIES * ENTRY_SIZE);
	gpt_header(1U, BLOCKS - 1U, 2U);
	gpt_header(BLOCKS - 1U, 1U, BLOCKS - 1U - TABLE_BLOCKS);
}

/*
 * Makes a GPT disk whose first count entries are partitions of 8 blocks that
 * follow each other from block 2048.
 */
static void
make_gpt_of(
	unsigned count)
{
	uint8_t *entry;
	unsigned index;

	/* Begins with the table of one partition, and writes its entries again. */
	make_gpt();
	for (index = 0U; index < count; index++) {
		entry = image + 2U * BLOCK + (size_t)index * ENTRY_SIZE;
		memset(entry, 0x11, 16U);
		memset(entry + 16U, (int)(0x22U + index), 16U);
		put64(entry + 32U, 2048U + 8U * index);
		put64(entry + 40U, 2055U + 8U * index);
	}

	/* The backup holds the same, and both headers their checksums. */
	memcpy(image + (size_t)(BLOCKS - 1U - TABLE_BLOCKS) * BLOCK, image + 2U * BLOCK, (size_t)ENTRIES * ENTRY_SIZE);
	gpt_header(1U, BLOCKS - 1U, 2U);
	gpt_header(BLOCKS - 1U, 1U, BLOCKS - 1U - TABLE_BLOCKS);
}

/* Writes an MBR with two partitions over the start of the disk. */
static void
make_mbr(void)
{
	/* What a new image writes: blocks 0 to 33 are its own, here zero. */
	memset(image, 0, (size_t)(2U + TABLE_BLOCKS) * BLOCK);
	unreadable = UINT64_MAX;
	mbr_entry(0U, 0x0cU, 2048U, 4096U);
	mbr_entry(1U, 0x83U, 6144U, 2048U);
}

/*
 * Scans the disk and compares the result and the partitions with blocks, to
 * "start count start count ..." of the entries that hold blocks, and the
 * recorded kind of table with table.
 */
static void
expect(
	const char *name,
	int result,
	const char *blocks,
	const char *table)
{
	struct partition entries[CAPACITY];
	struct disk disk;
	char found[512];
	size_t length = 0U;
	unsigned index;
	int count;

	memset(&disk, 0, sizeof(disk));
	disk.d_block_size = BLOCK;
	disk.d_block_count = BLOCKS;
	memset(entries, 0, sizeof(entries));
	found[0] = '\0';
	recorded[0] = '\0';

	count = drv_partition_scheme_pcat_auto.scan(&drv_partition_scheme_pcat_auto, &disk, entries, CAPACITY);
	for (index = 0U; count > 0 && index < (unsigned)count; index++) {
		if (entries[index].p_block_count == 0U)
			continue;
		length += (size_t)snprintf(found + length, sizeof(found) - length, "%s%llu %llu",
		    length == 0U ? "" : " ", (unsigned long long)entries[index].p_start_block,
		    (unsigned long long)entries[index].p_block_count);
	}

	if (count != result || strcmp(found, blocks) != 0) {
		printf("FAIL %s: result %d \"%s\", not %d \"%s\"\n", name, count, found, result, blocks);
		failures++;
		return;
	}

	if (strcmp(recorded, table) != 0) {
		printf("FAIL %s: table \"%s\", not \"%s\"\n", name, recorded, table);
		failures++;
		return;
	}

	printf("ok %s\n", name);
}

/* Runs the cases and reports the failures. */
int
main(void)
{
	/* The MBR reader reports its four entries; two of them hold blocks. */
	const char *mbr_blocks = "2048 4096 6144 2048";

	/* The first sixteen partitions of make_gpt_of(). */
	const char *first_blocks =
	    "2048 8 2056 8 2064 8 2072 8 2080 8 2088 8 2096 8 2104 8 "
	    "2112 8 2120 8 2128 8 2136 8 2144 8 2152 8 2160 8 2168 8";
	uint8_t *last;

	/* A disk that held a GPT: its backup header is still in the last block. */
	make_gpt();
	make_mbr();
	expect("MBR over an old GPT", 4, mbr_blocks, "dos");

	/* The last block of an MBR disk cannot be read. */
	memset(image, 0, sizeof(image));
	make_mbr();
	unreadable = BLOCKS - 1U;
	expect("MBR with an unreadable last block", 4, mbr_blocks, "dos");

	/* A plain MBR disk. */
	memset(image, 0, sizeof(image));
	make_mbr();
	expect("MBR", 4, mbr_blocks, "dos");

	/* A plain GPT disk. */
	make_gpt();
	expect("GPT", 1, "2048 4096", "gpt");

	/* A damaged primary header behind the EE entry: the backup is used. */
	make_gpt();
	image[BLOCK + 40U] ^= 0xffU;
	expect("GPT with a damaged primary header", 1, "2048 4096", "gpt");

	/* The same when the primary header cannot be read. */
	make_gpt();
	unreadable = 1U;
	expect("GPT with an unreadable primary header", 1, "2048 4096", "gpt");

	/* A new MBR in block 0 alone: the old header and entries stay behind it. */
	make_gpt();
	memset(image, 0, BLOCK);
	mbr_entry(0U, 0x0cU, 2048U, 4096U);
	mbr_entry(1U, 0x83U, 6144U, 2048U);
	expect("MBR over an old GPT header at block 1", 4, mbr_blocks, "dos");

	/* A signature with no usable entry, as a FAT volume without a table has, names no table. */
	memset(image, 0, sizeof(image));
	unreadable = UINT64_MAX;
	image[510] = 0x55U;
	image[511] = 0xaaU;
	expect("a signature without partitions", 4, "", "");

	/* As many partitions as the caller takes. */
	make_gpt_of(CAPACITY);
	expect("GPT with sixteen partitions", 16, first_blocks, "gpt");
	if (told_unused != 0U) {
		printf("FAIL sixteen partitions: told of unused ones\n");
		failures++;
	}

	/* One more: the first sixteen are reported, and the rest is told of. */
	make_gpt_of(CAPACITY + 1U);
	expect("GPT with seventeen partitions", 16, first_blocks, "gpt");
	if (told_unused != 1U) {
		printf("FAIL seventeen partitions: told %u times of the unused one\n", told_unused);
		failures++;
	}

	/* The same from the backup copy. */
	make_gpt_of(CAPACITY + 1U);
	image[BLOCK + 40U] ^= 0xffU;
	expect("GPT with seventeen partitions and a damaged primary header", 16, first_blocks, "gpt");

	/* A seventeenth that overlaps the first still refuses the table. */
	make_gpt_of(CAPACITY + 1U);
	last = image + 2U * BLOCK + (size_t)CAPACITY * ENTRY_SIZE;
	put64(last + 32U, 2048U);
	memcpy(image + (size_t)(BLOCKS - 1U - TABLE_BLOCKS) * BLOCK, image + 2U * BLOCK, (size_t)ENTRIES * ENTRY_SIZE);
	gpt_header(1U, BLOCKS - 1U, 2U);
	gpt_header(BLOCKS - 1U, 1U, BLOCKS - 1U - TABLE_BLOCKS);
	expect("GPT whose seventeenth partition overlaps the first", -EINVAL, "", "");

	if (failures != 0U) {
		printf("disklabel-pcat: FAIL (%u)\n", failures);
		return 1;
	}

	printf("disklabel-pcat: PASS\n");
	return 0;
}
