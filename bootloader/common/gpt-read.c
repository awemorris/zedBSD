/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot loaders' read-only reader of a GUID partition table.
 *
 * Block 0 holds the protective MBR, block 1 the primary header, its table
 * follows, and the backup header and table lie at the end of the disk.  The
 * primary is taken when it passes every check.  Otherwise the backup is looked
 * for at the block the primary header names, when that header itself is good,
 * and then at the last block the protective entry names.
 *
 * Every number taken from the disk is checked before it is used, with the
 * sums and differences written so that no value can overflow.  A table is read
 * once, a block at a time, and its checksum and its entries are checked on the
 * way, so the reads of one call are bounded by three tables of 1 MiB.
 */

#include "bootloader/common/gpt-read.h"

/* The boot signature that ends the MBR. */
#define MBR_SIGNATURE_OFFSET 510U

/*
 * The MBR partition table: where it starts and the shape of one entry, and the
 * type that marks a disk partitioned by a GPT.
 *
 * Values referenced: UEFI Specification 2.10, section 5.2.3 (the protective
 * MBR).
 */
#define MBR_TABLE_OFFSET 446U
#define MBR_ENTRY_SIZE 16U
#define MBR_ENTRY_COUNT 4U
#define MBR_ENTRY_BOOT 0U
#define MBR_ENTRY_TYPE 4U
#define MBR_ENTRY_START 8U
#define MBR_ENTRY_BLOCKS 12U
#define MBR_TYPE_PROTECTIVE 0xeeU
#define MBR_BLOCKS_UNKNOWN 0xffffffffU

/*
 * The GPT header's fields by their byte offsets, its version and the sizes it
 * may have.
 *
 * Values referenced: UEFI Specification 2.10, section 5.3.2 (the GPT header).
 */
#define GPT_HEADER_REVISION 8U
#define GPT_HEADER_SIZE 12U
#define GPT_HEADER_CRC 16U
#define GPT_HEADER_RESERVED 20U
#define GPT_HEADER_SELF 24U
#define GPT_HEADER_ALTERNATE 32U
#define GPT_HEADER_FIRST_USABLE 40U
#define GPT_HEADER_LAST_USABLE 48U
#define GPT_HEADER_DISK_GUID 56U
#define GPT_HEADER_TABLE 72U
#define GPT_HEADER_ENTRY_COUNT 80U
#define GPT_HEADER_ENTRY_BYTES 84U
#define GPT_HEADER_TABLE_CRC 88U
#define GPT_HEADER_MIN_BYTES 92U
#define GPT_REVISION 0x00010000U

/*
 * A partition entry's fields by their byte offsets, and the attribute bits
 * that must be zero (3 to 47).
 *
 * Values referenced: UEFI Specification 2.10, section 5.3.3 (the GPT partition
 * entry array).
 */
#define GPT_ENTRY_TYPE 0U
#define GPT_ENTRY_GUID 16U
#define GPT_ENTRY_FIRST 32U
#define GPT_ENTRY_LAST 40U
#define GPT_ENTRY_ATTRIBUTES 48U
#define GPT_ENTRY_NAME 56U
#define GPT_ENTRY_NAME_UNITS 36U
#define GPT_ENTRY_RESERVED_ATTRIBUTES UINT64_C(0x0000fffffffffff8)
#define GPT_GUID_BYTES 16U

/*
 * The shapes of a table the loader takes.  An entry is 128 bytes times a power
 * of two, and the table is at most 1 MiB, which bounds the time it takes.  The
 * header's table must leave room for 32 blocks of entries before the usable
 * blocks (the primary) or before the header (the backup), as the kernel asks.
 */
#define GPT_ENTRY_MIN_BYTES 128U
#define GPT_ENTRY_MAX_BYTES 4096U
#define GPT_ENTRY_MAX_COUNT 4096U
#define GPT_TABLE_MAX_BYTES 1048576U
#define GPT_TABLE_MIN_ROOM 32U

/* The pieces of 128 bytes a block is walked in. */
#define GPT_PIECES_PER_BLOCK (ZBL_FAT32_SECTOR_SIZE / GPT_ENTRY_MIN_BYTES)

/* The last block number that fits the 32 bits of an SD command. */
#define GPT_LBA_32_MAX UINT64_C(0xffffffff)

/*
 * What a header says of its table, kept while the header's block is reused
 * for the entries.
 */
struct gpt_layout {
	uint64_t alternate;
	uint64_t first_usable;
	uint64_t last_usable;
	uint64_t table_lba;
	uint32_t entry_count;
	uint32_t entry_bytes;
	uint32_t table_crc;
};

/*
 * The remainder of each four-bit value for the reflected polynomial
 * 0xEDB88320, for the CRC-32 the GPT uses.  It is constant for the life of the
 * program.
 */
static const uint32_t gpt_crc_table[16] = {
	0x00000000U, 0x1db71064U, 0x3b6e20c8U, 0x26d930acU,
	0x76dc4190U, 0x6b6b51f4U, 0x4db26158U, 0x5005713cU,
	0xedb88320U, 0xf00f9344U, 0xd6d6a3e8U, 0xcb61b38cU,
	0x9b64c2b0U, 0x86d3d2d4U, 0xa00ae278U, 0xbdbdf21cU
};

/*
 * The partition types a FAT32 volume may have: Microsoft basic data
 * (EBD0A0A2-B9E5-4433-87C0-68B6B72699C7) and EFI System
 * (C12A7328-F81F-11D2-BA4B-00A0C93EC93B), as the table stores them, the first
 * three fields little endian.  Constant for the life of the program.
 */
static const uint8_t gpt_type_basic_data[GPT_GUID_BYTES] = {
	0xa2U, 0xa0U, 0xd0U, 0xebU, 0xe5U, 0xb9U, 0x33U, 0x44U,
	0x87U, 0xc0U, 0x68U, 0xb6U, 0xb7U, 0x26U, 0x99U, 0xc7U
};

static const uint8_t gpt_type_efi_system[GPT_GUID_BYTES] = {
	0x28U, 0x73U, 0x2aU, 0xc1U, 0x1fU, 0xf8U, 0xd2U, 0x11U,
	0xbaU, 0x4bU, 0x00U, 0xa0U, 0xc9U, 0x3eU, 0xc9U, 0x3bU
};

static uint32_t get32(const uint8_t *bytes);
static uint64_t get64(const uint8_t *bytes);
static int all_zero(const uint8_t *bytes, uint32_t count);
static int same_bytes(const uint8_t *left, const uint8_t *right, uint32_t count);
static uint32_t crc_add(uint32_t crc, const uint8_t *data, uint32_t bytes);
static int signature_present(const uint8_t *sector);
static int protective_mbr(const uint8_t *sector, uint32_t *advertised);
static enum zbl_fat32_result check_copy(struct zbl_gpt *gpt, uint64_t lba, int backup, struct gpt_layout *layout, int *ranged);
static int take_header(uint8_t *block, uint64_t lba, int backup, struct gpt_layout *layout);
static int check_range(uint64_t lba, int backup, const struct gpt_layout *layout);
static enum zbl_fat32_result check_table(struct zbl_gpt *gpt, const struct gpt_layout *layout);
static int take_entry(struct zbl_gpt *gpt, const struct gpt_layout *layout, const uint8_t *entry);
static int name_valid(const uint8_t *name);
static int type_may_be_fat(const uint8_t *type);

/*
 * Reports whether block 0 says that the disk has a GPT.
 *
 * The kernel chooses the same way: the boot signature and any entry of the
 * protective type, whatever other blocks hold.
 */
int
zbl_gpt_present(
	const uint8_t sector[512])
{
	uint32_t entry;
	uint8_t type;
	int signed_sector;

	/* A block without the signature is no MBR at all. */
	signed_sector = signature_present(sector);
	if (!signed_sector)
		return 0;

	/* Looks for the protective type in any of the four entries. */
	for (entry = 0U; entry < MBR_ENTRY_COUNT; entry++) {
		/* Reports the first protective entry found. */
		type = sector[MBR_TABLE_OFFSET + entry * MBR_ENTRY_SIZE + MBR_ENTRY_TYPE];
		if (type == MBR_TYPE_PROTECTIVE)
			return 1;
	}

	/* The table names no GPT. */
	return 0;
}

/*
 * Checks a disk's GPT and keeps which table is to be read.
 *
 * On success the partitions are taken with zbl_gpt_next_fat().  On failure the
 * result says what became of the primary table: ZBL_FAT32_IO when its header
 * or table could not be read, ZBL_FAT32_BAD_GPT when it was read and is not
 * good, or when the protective MBR is not.
 */
enum zbl_fat32_result
zbl_gpt_open(
	struct zbl_gpt *gpt,
	const uint8_t sector[512],
	int (*read)(void *context, uint64_t lba, uint32_t blocks, void *buffer),
	void *context)
{
	struct gpt_layout primary;
	struct gpt_layout backup;
	enum zbl_fat32_result primary_result;
	enum zbl_fat32_result result;
	uint64_t tried;
	uint32_t advertised;
	int ranged;
	int backup_ranged;
	int protective;

	/* Refuses a call without its objects. */
	if (gpt == 0 || sector == 0 || read == 0)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Keeps the way to the disk, with nothing gone through. */
	gpt->read = read;
	gpt->context = context;
	gpt->cached = 0U;
	gpt->entry_count = 0U;
	gpt->next = 0U;
	gpt->backup = 0U;
	gpt->used_count = 0U;

	/* Refuses a block 0 that does not protect a GPT in the one way. */
	protective = protective_mbr(sector, &advertised);
	if (!protective)
		return ZBL_FAT32_BAD_GPT;

	/* Takes the primary table when it passes every check. */
	primary_result = check_copy(gpt, 1U, 0, &primary, &ranged);
	if (primary_result == ZBL_FAT32_OK)
		return ZBL_FAT32_OK;

	/*
	 * Looks first where a good primary header names the backup, when that
	 * block can be read at all.
	 */
	tried = 0U;
	if (ranged && primary.alternate <= GPT_LBA_32_MAX) {
		tried = primary.alternate;
		result = check_copy(gpt, tried, 1, &backup, &backup_ranged);
		if (result == ZBL_FAT32_OK) {
			gpt->backup = 1U;
			return ZBL_FAT32_OK;
		}
	}

	/* Then at the last block the protective entry names, unless it was just tried. */
	if (advertised != MBR_BLOCKS_UNKNOWN && advertised > 1U && advertised != tried) {
		result = check_copy(gpt, advertised, 1, &backup, &backup_ranged);
		if (result == ZBL_FAT32_OK) {
			gpt->backup = 1U;
			return ZBL_FAT32_OK;
		}
	}

	/* Reports why the primary could not be used; that is what has to be repaired. */
	return primary_result;
}

/*
 * Finds the next partition whose type a FAT32 volume may have.
 *
 * Partitions that do not lie in the usable blocks, or that end past the block
 * numbers of an SD command, are passed over.
 */
enum zbl_fat32_result
zbl_gpt_next_fat(
	struct zbl_gpt *gpt,
	uint32_t *first,
	uint32_t *blocks)
{
	const uint8_t *entry;
	uint64_t offset;
	uint64_t lba;
	uint64_t start;
	uint64_t end;
	int read_error;
	int fat;

	/* Refuses a call without its objects. */
	if (gpt == 0 || first == 0 || blocks == 0)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Goes on through the table from where the last call stopped. */
	while (gpt->next < gpt->entry_count) {
		/* Reads the block the entry lies in, unless it is the one held. */
		offset = (uint64_t)gpt->next * gpt->entry_bytes;
		lba = gpt->table_lba + offset / ZBL_FAT32_SECTOR_SIZE;
		if (lba != gpt->cached) {
			gpt->cached = 0U;
			read_error = gpt->read(gpt->context, lba, 1U, gpt->words);
			if (read_error != 0)
				return ZBL_FAT32_IO;

			gpt->cached = lba;
		}

		/* The first 56 bytes of an entry never cross a block, so they are all here. */
		entry = (const uint8_t *)gpt->words + offset % ZBL_FAT32_SECTOR_SIZE;
		gpt->next++;

		/* Passes over an entry of another type, unused ones among them. */
		fat = type_may_be_fat(entry + GPT_ENTRY_TYPE);
		if (!fat)
			continue;

		/* Passes over a partition that is not where the table allows it. */
		start = get64(entry + GPT_ENTRY_FIRST);
		end = get64(entry + GPT_ENTRY_LAST);
		if (start > end)
			continue;
		if (start < gpt->first_usable)
			continue;
		if (end > gpt->last_usable)
			continue;

		/* Passes over one that ends past the block numbers of an SD command. */
		if (end > GPT_LBA_32_MAX)
			continue;

		/* Succeeded: the partition is reported. */
		*first = (uint32_t)start;
		*blocks = (uint32_t)(end - start + 1U);
		return ZBL_FAT32_OK;
	}

	/* Reports that the table has no further candidate. */
	return ZBL_FAT32_NO_PARTITION;
}

/* Reads a little-endian 32-bit value. */
static uint32_t
get32(
	const uint8_t *bytes)
{
	/* Combines the four bytes, low one first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8U) | ((uint32_t)bytes[2] << 16U) | ((uint32_t)bytes[3] << 24U);
}

/* Reads a little-endian 64-bit value. */
static uint64_t
get64(
	const uint8_t *bytes)
{
	/* Combines the two halves, low one first. */
	return (uint64_t)get32(bytes) | ((uint64_t)get32(bytes + 4U) << 32U);
}

/* Reports whether a run of bytes is all zero. */
static int
all_zero(
	const uint8_t *bytes,
	uint32_t count)
{
	uint32_t index;

	/* Stops at the first byte that is not zero. */
	for (index = 0U; index < count; index++) {
		if (bytes[index] != 0U)
			return 0;
	}

	/* Succeeded: every byte is zero. */
	return 1;
}

/* Reports whether two runs of bytes are the same. */
static int
same_bytes(
	const uint8_t *left,
	const uint8_t *right,
	uint32_t count)
{
	uint32_t index;

	/* Stops at the first byte that differs. */
	for (index = 0U; index < count; index++) {
		if (left[index] != right[index])
			return 0;
	}

	/* Succeeded: the runs are equal. */
	return 1;
}

/*
 * Folds more bytes into a running CRC-32, which starts at all ones and is
 * complemented at the end.
 */
static uint32_t
crc_add(
	uint32_t crc,
	const uint8_t *data,
	uint32_t bytes)
{
	uint32_t index;

	/* Folds each byte in as two four-bit steps, low half first. */
	for (index = 0U; index < bytes; index++) {
		crc ^= data[index];
		crc = gpt_crc_table[crc & 15U] ^ (crc >> 4U);
		crc = gpt_crc_table[crc & 15U] ^ (crc >> 4U);
	}

	/* The remainder so far. */
	return crc;
}

/* Reports whether a sector ends with the boot signature. */
static int
signature_present(
	const uint8_t *sector)
{
	/* Refuses a wrong first byte of the signature. */
	if (sector[MBR_SIGNATURE_OFFSET] != 0x55U)
		return 0;

	/* Refuses a wrong second byte. */
	if (sector[MBR_SIGNATURE_OFFSET + 1U] != 0xaaU)
		return 0;

	/* Succeeded: the signature is there. */
	return 1;
}

/*
 * Checks the protective MBR: one entry of the protective type, not bootable,
 * from block 1, with a size; gives that size, which names the disk's last
 * block.  Entries of other types are left alone.
 */
static int
protective_mbr(
	const uint8_t *sector,
	uint32_t *advertised)
{
	const uint8_t *record;
	uint32_t entry;
	uint32_t start;
	uint32_t size;
	uint32_t count;
	int signed_sector;

	/* Refuses a sector that is not an MBR. */
	signed_sector = signature_present(sector);
	if (!signed_sector)
		return 0;

	/* Checks every protective entry and counts them. */
	count = 0U;
	for (entry = 0U; entry < MBR_ENTRY_COUNT; entry++) {
		/* Passes over an entry of another type. */
		record = sector + MBR_TABLE_OFFSET + entry * MBR_ENTRY_SIZE;
		if (record[MBR_ENTRY_TYPE] != MBR_TYPE_PROTECTIVE)
			continue;

		/* A protective entry is not bootable. */
		if (record[MBR_ENTRY_BOOT] != 0U)
			return 0;

		/* It starts at the block after the MBR. */
		start = get32(record + MBR_ENTRY_START);
		if (start != 1U)
			return 0;

		/* It covers something. */
		size = get32(record + MBR_ENTRY_BLOCKS);
		if (size == 0U)
			return 0;

		*advertised = size;
		count++;
	}

	/* Refuses none, and more than one. */
	if (count != 1U)
		return 0;

	/* Succeeded: the disk is protected in the one way. */
	return 1;
}

/*
 * Checks one of the two copies: the header at lba, then its ranges, then its
 * table.  ranged reports that the header and the ranges passed, so that the
 * header's alternate block may be believed.  On success the copy's table is
 * the one to read.
 */
static enum zbl_fat32_result
check_copy(
	struct zbl_gpt *gpt,
	uint64_t lba,
	int backup,
	struct gpt_layout *layout,
	int *ranged)
{
	enum zbl_fat32_result result;
	int read_error;
	int valid;

	/* Nothing is believed of the header until it has passed. */
	*ranged = 0;

	/* Reads the header's block. */
	read_error = gpt->read(gpt->context, lba, 1U, gpt->words);
	if (read_error != 0)
		return ZBL_FAT32_IO;

	/* Checks the header and takes what it says of its table. */
	valid = take_header((uint8_t *)gpt->words, lba, backup, layout);
	if (!valid)
		return ZBL_FAT32_BAD_GPT;

	/* Checks where the table and the usable blocks lie. */
	valid = check_range(lba, backup, layout);
	if (!valid)
		return ZBL_FAT32_BAD_GPT;

	/* The header's alternate block may be believed from here on. */
	*ranged = 1;

	/* Reads the table, checking its checksum and entries. */
	result = check_table(gpt, layout);
	if (result != ZBL_FAT32_OK)
		return result;

	/* Keeps the table for the walk over its partitions. */
	gpt->first_usable = layout->first_usable;
	gpt->last_usable = layout->last_usable;
	gpt->table_lba = layout->table_lba;
	gpt->entry_count = layout->entry_count;
	gpt->entry_bytes = layout->entry_bytes;
	gpt->cached = 0U;

	/* Succeeded: the copy is good. */
	return ZBL_FAT32_OK;
}

/*
 * Checks a header block: its signature, version, size, reserved bytes,
 * checksum, its own block number and disk GUID, and for a backup the block of
 * the primary.  The checksum field is cleared for the checksum.
 */
static int
take_header(
	uint8_t *block,
	uint64_t lba,
	int backup,
	struct gpt_layout *layout)
{
	static const uint8_t signature[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
	uint64_t self;
	uint32_t revision;
	uint32_t size;
	uint32_t reserved;
	uint32_t expected;
	uint32_t crc;
	int same;
	int zero;

	/* Refuses a block that is not a GPT header of version 1.0. */
	same = same_bytes(block, signature, (uint32_t)sizeof(signature));
	if (!same)
		return 0;
	revision = get32(block + GPT_HEADER_REVISION);
	if (revision != GPT_REVISION)
		return 0;

	/* The header's size holds the fields and fits the block. */
	size = get32(block + GPT_HEADER_SIZE);
	if (size < GPT_HEADER_MIN_BYTES || size > ZBL_FAT32_SECTOR_SIZE)
		return 0;

	/* The reserved field, and all the block past the fields, are zero. */
	reserved = get32(block + GPT_HEADER_RESERVED);
	if (reserved != 0U)
		return 0;
	zero = all_zero(block + GPT_HEADER_MIN_BYTES, ZBL_FAT32_SECTOR_SIZE - GPT_HEADER_MIN_BYTES);
	if (!zero)
		return 0;

	/* The checksum covers the header's size, with its own field zero. */
	expected = get32(block + GPT_HEADER_CRC);
	block[GPT_HEADER_CRC] = 0U;
	block[GPT_HEADER_CRC + 1U] = 0U;
	block[GPT_HEADER_CRC + 2U] = 0U;
	block[GPT_HEADER_CRC + 3U] = 0U;
	crc = ~crc_add(0xffffffffU, block, size);
	if (crc != expected)
		return 0;

	/* A header names the block it lies in. */
	self = get64(block + GPT_HEADER_SELF);
	if (self != lba)
		return 0;

	/* The disk has a GUID. */
	zero = all_zero(block + GPT_HEADER_DISK_GUID, GPT_GUID_BYTES);
	if (zero)
		return 0;

	/* Keeps what the header says of the table. */
	layout->alternate = get64(block + GPT_HEADER_ALTERNATE);
	layout->first_usable = get64(block + GPT_HEADER_FIRST_USABLE);
	layout->last_usable = get64(block + GPT_HEADER_LAST_USABLE);
	layout->table_lba = get64(block + GPT_HEADER_TABLE);
	layout->entry_count = get32(block + GPT_HEADER_ENTRY_COUNT);
	layout->entry_bytes = get32(block + GPT_HEADER_ENTRY_BYTES);
	layout->table_crc = get32(block + GPT_HEADER_TABLE_CRC);

	/* A backup names the primary's block, which is block 1. */
	if (backup && layout->alternate != 1U)
		return 0;

	/* Succeeded: the header is good. */
	return 1;
}

/*
 * Checks the shape of the table and where it lies against the usable blocks.
 * Only the blocks that are read must have 32-bit numbers; the usable range and
 * the alternate block of the primary may be larger.
 */
static int
check_range(
	uint64_t lba,
	int backup,
	const struct gpt_layout *layout)
{
	uint64_t bytes;
	uint64_t blocks;

	/* An entry is 128 bytes times a power of two, at most 4096. */
	if (layout->entry_bytes < GPT_ENTRY_MIN_BYTES || layout->entry_bytes > GPT_ENTRY_MAX_BYTES)
		return 0;
	if ((layout->entry_bytes & (layout->entry_bytes - 1U)) != 0U)
		return 0;

	/* The count of entries, and the size of the whole table, have limits. */
	if (layout->entry_count == 0U || layout->entry_count > GPT_ENTRY_MAX_COUNT)
		return 0;
	bytes = (uint64_t)layout->entry_count * layout->entry_bytes;
	if (bytes > GPT_TABLE_MAX_BYTES)
		return 0;
	blocks = (bytes + ZBL_FAT32_SECTOR_SIZE - 1U) / ZBL_FAT32_SECTOR_SIZE;

	/* The usable blocks come after the two headers' places. */
	if (layout->first_usable < 2U || layout->first_usable > layout->last_usable)
		return 0;

	/* A primary table lies between its header and the usable blocks. */
	if (!backup) {
		if (layout->table_lba < 2U || layout->table_lba > layout->first_usable)
			return 0;
		if (layout->first_usable - layout->table_lba < blocks)
			return 0;
		if (layout->first_usable - layout->table_lba < GPT_TABLE_MIN_ROOM)
			return 0;

		/* The backup lies after the usable blocks. */
		if (layout->alternate <= layout->last_usable)
			return 0;

		/* The table's blocks can be asked for. */
		if (layout->table_lba > GPT_LBA_32_MAX + 1U - blocks)
			return 0;

		/* Succeeded: the primary's ranges are good. */
		return 1;
	}

	/* A backup table lies between the usable blocks and its header. */
	if (layout->table_lba <= layout->last_usable || layout->table_lba > lba)
		return 0;
	if (lba - layout->table_lba < blocks)
		return 0;
	if (lba - layout->table_lba < GPT_TABLE_MIN_ROOM)
		return 0;

	/* Succeeded: the backup's ranges are good. */
	return 1;
}

/*
 * Reads a table once, a block at a time, taking it in pieces of 128 bytes:
 * the first piece of an entry is checked as an entry, the rest of a larger
 * entry must be zero.  The whole table is read even after a bad entry, so
 * that a block that cannot be read is told apart from a bad table.
 */
static enum zbl_fat32_result
check_table(
	struct zbl_gpt *gpt,
	const struct gpt_layout *layout)
{
	const uint8_t *bytes;
	uint32_t pieces_per_entry;
	uint32_t pieces;
	uint32_t piece;
	uint32_t crc;
	int read_error;
	int valid;

	/* The table's size is a multiple of 128 bytes, so it divides into pieces. */
	pieces_per_entry = layout->entry_bytes / GPT_ENTRY_MIN_BYTES;
	pieces = layout->entry_count * pieces_per_entry;

	/* Nothing has been compared yet. */
	gpt->used_count = 0U;

	/* Goes through the table's pieces, reading each block at its first one. */
	crc = 0xffffffffU;
	valid = 1;
	for (piece = 0U; piece < pieces; piece++) {
		if (piece % GPT_PIECES_PER_BLOCK == 0U) {
			read_error = gpt->read(gpt->context, layout->table_lba + piece / GPT_PIECES_PER_BLOCK, 1U, gpt->words);
			if (read_error != 0)
				return ZBL_FAT32_IO;
		}

		/* Folds the piece into the table's checksum. */
		bytes = (const uint8_t *)gpt->words + (piece % GPT_PIECES_PER_BLOCK) * GPT_ENTRY_MIN_BYTES;
		crc = crc_add(crc, bytes, GPT_ENTRY_MIN_BYTES);

		/* A table already found bad is only read and summed. */
		if (!valid)
			continue;

		/* Checks the piece as an entry's start or its empty tail. */
		if (piece % pieces_per_entry == 0U)
			valid = take_entry(gpt, layout, bytes);
		else
			valid = all_zero(bytes, GPT_ENTRY_MIN_BYTES);
	}

	/* Refuses a table that does not sum to what its header says. */
	if (~crc != layout->table_crc)
		return ZBL_FAT32_BAD_GPT;

	/* Refuses a table with a bad entry. */
	if (!valid)
		return ZBL_FAT32_BAD_GPT;

	/* Succeeded: the table is good. */
	return ZBL_FAT32_OK;
}

/*
 * Checks the first 128 bytes of an entry, and, for a used one, that it does
 * not overlap or share its GUID with an earlier one.  Unused entries pass.
 */
static int
take_entry(
	struct zbl_gpt *gpt,
	const struct gpt_layout *layout,
	const uint8_t *entry)
{
	struct zbl_gpt_used *used;
	uint64_t first;
	uint64_t last;
	uint64_t attributes;
	uint32_t index;
	uint32_t byte;
	int unused;
	int zero;
	int same;
	int named;

	/* An entry with no type is not in use. */
	unused = all_zero(entry + GPT_ENTRY_TYPE, GPT_GUID_BYTES);
	if (unused)
		return 1;

	/* A used entry has a GUID and no reserved attribute. */
	zero = all_zero(entry + GPT_ENTRY_GUID, GPT_GUID_BYTES);
	if (zero)
		return 0;
	attributes = get64(entry + GPT_ENTRY_ATTRIBUTES);
	if ((attributes & GPT_ENTRY_RESERVED_ATTRIBUTES) != 0U)
		return 0;

	/* It lies in the usable blocks, and does not end before it starts. */
	first = get64(entry + GPT_ENTRY_FIRST);
	last = get64(entry + GPT_ENTRY_LAST);
	if (first < layout->first_usable || last > layout->last_usable || first > last)
		return 0;

	/* Its name is well formed UTF-16. */
	named = name_valid(entry + GPT_ENTRY_NAME);
	if (!named)
		return 0;

	/* The kernel takes no more partitions of one disk than this. */
	if (gpt->used_count == ZBL_GPT_USED_MAX)
		return 0;

	/* Compares it with every used entry before it. */
	for (index = 0U; index < gpt->used_count; index++) {
		used = &gpt->used[index];
		same = same_bytes(used->guid, entry + GPT_ENTRY_GUID, GPT_GUID_BYTES);
		if (same)
			return 0;

		/* Two partitions that share a block are a damaged table. */
		if (first <= used->last && used->first <= last)
			return 0;
	}

	/* Keeps it for the later ones. */
	used = &gpt->used[gpt->used_count];
	used->first = first;
	used->last = last;
	for (byte = 0U; byte < GPT_GUID_BYTES; byte++)
		used->guid[byte] = entry[GPT_ENTRY_GUID + byte];
	gpt->used_count++;

	/* Succeeded: the entry is good. */
	return 1;
}

/*
 * Checks a partition name of 36 UTF-16 units, up to its first zero: every high
 * surrogate is followed by a low one, and no low one stands alone.
 */
static int
name_valid(
	const uint8_t *name)
{
	uint32_t unit;
	uint32_t code;

	/* Goes through the units until the zero that ends the name. */
	unit = 0U;
	while (unit < GPT_ENTRY_NAME_UNITS) {
		code = (uint32_t)name[unit * 2U] | ((uint32_t)name[unit * 2U + 1U] << 8U);
		unit++;
		if (code == 0U)
			break;

		/* A low surrogate that starts a character is damage. */
		if (code >= 0xdc00U && code <= 0xdfffU)
			return 0;

		/* Only a high surrogate needs a second unit. */
		if (code < 0xd800U || code > 0xdbffU)
			continue;

		/* The second unit must be there and be a low surrogate. */
		if (unit == GPT_ENTRY_NAME_UNITS)
			return 0;
		code = (uint32_t)name[unit * 2U] | ((uint32_t)name[unit * 2U + 1U] << 8U);
		if (code < 0xdc00U || code > 0xdfffU)
			return 0;
		unit++;
	}

	/* Succeeded: the name is well formed. */
	return 1;
}

/* Reports whether a partition type is one a FAT32 volume may have. */
static int
type_may_be_fat(
	const uint8_t *type)
{
	int same;

	/* Microsoft basic data, which most tools give a FAT32 partition. */
	same = same_bytes(type, gpt_type_basic_data, GPT_GUID_BYTES);
	if (same)
		return 1;

	/* The EFI system partition. */
	same = same_bytes(type, gpt_type_efi_system, GPT_GUID_BYTES);
	if (same)
		return 1;

	/* Any other type holds something else. */
	return 0;
}
