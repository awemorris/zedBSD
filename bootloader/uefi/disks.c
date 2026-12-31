/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the disks and partitions the firmware knows.
 *
 * A disk is a block device that is no logical partition; the loader's own
 * disk comes first, the others in the order of the bytes of their device
 * paths.  The partitions are the firmware's partition handles: a partition
 * table on the disk is read only to name their kind and label, so a broken
 * table hides no partition.  A GPT is taken from the primary copy and, when
 * that one is broken, from the backup at the last block.  Nothing is ever
 * written.
 */

#include "disks.h"
#include "disk-model.h"
#include "partitions.h"

/* The device path nodes that end a path, and the offset of the signature in an HD() node. */
#define DEVICE_PATH_END			0x7fU
#define DEVICE_PATH_END_ENTIRE		0xffU
#define DEVICE_PATH_NODE_HEADER		4U
#define PARTITION_SIGNATURE_OFFSET	24U

/*
 * The GPT header and its entries.
 *
 * Values referenced: UEFI Specification 2.10, GUID Partition Table (GPT)
 * Disk Layout.
 */
#define GPT_PRIMARY_LBA			1U
#define GPT_HEADER_MINIMUM		92U
#define GPT_HEADER_SIZE_OFFSET		12U
#define GPT_HEADER_CRC_OFFSET		16U
#define GPT_MY_LBA_OFFSET		24U
#define GPT_TABLE_LBA_OFFSET		72U
#define GPT_ENTRY_COUNT_OFFSET		80U
#define GPT_ENTRY_SIZE_OFFSET		84U
#define GPT_TABLE_CRC_OFFSET		88U
#define GPT_ENTRY_MINIMUM		128U
#define GPT_ENTRY_MAXIMUM		4096U
#define GPT_ENTRY_COUNT_MAXIMUM		1024U
#define GPT_FIRST_TABLE_LBA		2U
#define GPT_UNIQUE_OFFSET		16U
#define GPT_NAME_OFFSET			56U
#define GPT_NAME_UNITS			36U

/* The MBR's partition entries and its closing mark. */
#define MBR_ENTRY_OFFSET		0x1beU
#define MBR_ENTRY_SIZE			16U
#define MBR_TYPE_OFFSET			4U
#define MBR_PRIMARY_COUNT		4U
#define MBR_MARK_OFFSET			510U

/* The pages of one read of a table: one for a header or block 0, then the entries. */
#define TABLE_HEADER_PAGES		1U
#define TABLE_ENTRY_PAGES		32U
#define TABLE_PAGES			(TABLE_HEADER_PAGES + TABLE_ENTRY_PAGES)
#define TABLE_PAGE_SIZE			4096U
#define TABLE_ENTRY_BYTES		(TABLE_ENTRY_PAGES * TABLE_PAGE_SIZE)

/* A disk as it is found, with what of its medium was there then. */
struct disks_candidate {
	EFI_HANDLE handle;
	const uint8_t *path;
	size_t length;
	int own;
	EFI_BLOCK_IO_PROTOCOL *block;
	UINT32 media_id;
	UINT32 block_size;
	UINT32 io_align;
	UINT64 last_block;
	int removable;
	int read_only;
};

/* The workspace of one call: the disks found, and the disk and table style of each partition. */
static struct disks_candidate disks_candidates[ZBL_OK_DISK_MAX];
static unsigned disks_candidate_count;
static unsigned disks_owners[ZBL_OK_PARTITION_MAX];
static enum zbl_uefi_partition_style disks_styles[ZBL_OK_PARTITION_MAX];

static void disks_examine_disk(EFI_BOOT_SERVICES *boot, EFI_HANDLE handle, const struct zbl_uefi_partition_path *own, struct zbl_uefi_disks *disks);
static void disks_path(EFI_BOOT_SERVICES *boot, EFI_HANDLE handle, struct disks_candidate *candidate);
static void disks_insert_disk(const struct disks_candidate *candidate, struct zbl_uefi_disks *disks);
static int disks_before(const struct disks_candidate *left, const struct disks_candidate *right);
static void disks_describe(EFI_BOOT_SERVICES *boot, struct zbl_uefi_disks *disks);
static void disks_drop_duplicate(struct zbl_uefi_disks *disks, unsigned index);
static void disks_examine_partition(EFI_BOOT_SERVICES *boot, EFI_HANDLE handle, struct zbl_uefi_disks *disks);
static int disks_disk_of(const struct zbl_uefi_partition_path *path, unsigned *disk);
static void disks_insert_partition(struct zbl_uefi_disks *disks, EFI_HANDLE handle, unsigned disk, const struct zbl_uefi_partition_path *path);
static void disks_runs(struct zbl_uefi_disks *disks);
static void disks_read_tables(EFI_BOOT_SERVICES *boot, struct zbl_uefi_disks *disks);
static void disks_read_disk(struct zbl_uefi_disks *disks, unsigned disk, uint8_t *header, uint8_t *table);
static int disks_gpt_copy(struct zbl_uefi_disks *disks, unsigned disk, uint64_t lba, uint8_t *header, uint8_t *table, uint32_t *count, uint32_t *entry_size);
static void disks_gpt_apply(struct zbl_uefi_disks *disks, unsigned disk, const uint8_t *table, uint32_t count, uint32_t entry_size);
static void disks_gpt_label(const uint8_t *name, char *label);
static void disks_mbr(struct zbl_uefi_disks *disks, unsigned disk, uint8_t *sector);
static int disks_read(struct zbl_uefi_disks *disks, unsigned disk, uint64_t lba, size_t bytes, void *buffer);
static void disks_mbr_uuid(const uint8_t *signature, uint32_t number, char *uuid);
static uint32_t disks_crc32(const uint8_t *bytes, size_t size);
static uint32_t disks_le32(const uint8_t *bytes);
static uint64_t disks_le64(const uint8_t *bytes);
static int disks_same(const void *left, const void *right, size_t size);
static void disks_copy(void *to, const void *from, size_t size);
static void disks_zero(void *bytes, size_t size);

/*
 * Reads all of it again; own is the loader's partition, or NULL.  Writes to no
 * disk.
 */
void
zbl_uefi_disks_find(
	EFI_BOOT_SERVICES *boot,
	const struct zbl_uefi_partition_path *own,
	struct zbl_uefi_disks *disks)
{
	EFI_HANDLE *handles;
	EFI_STATUS status;
	UINTN count;
	UINTN index;

	/* Nothing is found yet. */
	disks_zero(disks, sizeof(*disks));
	disks_candidate_count = 0U;

	/* Asks for every block device; without them the tables are not whole. */
	handles = 0;
	count = 0U;
	status = boot->LocateHandleBuffer(ByProtocol, &EFI_BLOCK_IO_PROTOCOL_GUID, 0, &count, &handles);
	if (EFI_ERROR(status) || handles == 0) {
		disks->devices.incomplete = 1;
		return;
	}

	/* Takes the whole disks first, in their order. */
	for (index = 0U; index < count; index++)
		disks_examine_disk(boot, handles[index], own, disks);

	/* Names each of them. */
	disks_describe(boot, disks);

	/* Puts the partitions under their disks. */
	for (index = 0U; index < count; index++)
		disks_examine_partition(boot, handles[index], disks);
	disks_runs(disks);

	/* Reads the partition tables for the kinds and labels. */
	disks_read_tables(boot, disks);

	/* Releases the list of block devices. */
	(void)boot->FreePool(handles);
}

/* Keeps a block device that is a whole disk with a medium the tables can name. */
static void
disks_examine_disk(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE handle,
	const struct zbl_uefi_partition_path *own,
	struct zbl_uefi_disks *disks)
{
	struct disks_candidate candidate;
	EFI_BLOCK_IO_PROTOCOL *block;
	EFI_BLOCK_IO_MEDIA *media;
	EFI_STATUS status;
	int same;

	/* A device that does not answer leaves the tables not whole. */
	block = 0;
	status = boot->HandleProtocol(handle, &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&block);
	if (EFI_ERROR(status) || block == 0 || block->Media == 0) {
		disks->devices.incomplete = 1;
		return;
	}

	/* Partitions come later; a disk with no medium or no size is no disk. */
	media = block->Media;
	if (media->LogicalPartition || !media->MediaPresent)
		return;
	candidate.block_size = media->BlockSize;
	candidate.last_block = media->LastBlock;
	if (candidate.block_size == 0U || candidate.last_block == UINT64_MAX)
		return;
	if (candidate.last_block + 1U > UINT64_MAX / candidate.block_size)
		return;

	/* Keeps what of the medium was there, as it can change. */
	candidate.handle = handle;
	candidate.block = block;
	candidate.media_id = media->MediaId;
	candidate.io_align = media->IoAlign;
	candidate.removable = 0;
	if (media->RemovableMedia)
		candidate.removable = 1;
	candidate.read_only = 0;
	if (media->ReadOnly)
		candidate.read_only = 1;

	/* The loader's disk is the one its partition's path starts with. */
	disks_path(boot, handle, &candidate);
	candidate.own = 0;
	if (own != 0 && candidate.length != 0U && own->disk_prefix_size == candidate.length) {
		same = disks_same(own->bytes, candidate.path, candidate.length);
		if (same)
			candidate.own = 1;
	}

	/* Puts it in its place. */
	disks_insert_disk(&candidate, disks);
}

/* Reads a disk's device path without its end node; a disk without one has a length of 0. */
static void
disks_path(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE handle,
	struct disks_candidate *candidate)
{
	EFI_DEVICE_PATH_PROTOCOL *found;
	const uint8_t *path;
	EFI_STATUS status;
	size_t offset;
	size_t node;

	/* Says there is none until the end of one is met. */
	candidate->path = 0;
	candidate->length = 0U;

	/* Asks for the path. */
	found = 0;
	status = boot->HandleProtocol(handle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&found);
	if (EFI_ERROR(status) || found == 0)
		return;

	/* Walks the nodes to the end of the whole path; a broken path is none. */
	path = (const uint8_t *)found;
	offset = 0U;
	while (offset + DEVICE_PATH_NODE_HEADER <= ZBL_UEFI_DEVICE_PATH_MAX_BYTES) {
		if (path[offset] == DEVICE_PATH_END) {
			if (path[offset + 1U] != DEVICE_PATH_END_ENTIRE)
				return;
			candidate->path = path;
			candidate->length = offset;
			return;
		}

		/* A node shorter than its header, or past the bound, breaks the path. */
		node = (size_t)path[offset + 2U] | ((size_t)path[offset + 3U] << 8);
		if (node < DEVICE_PATH_NODE_HEADER || node > ZBL_UEFI_DEVICE_PATH_MAX_BYTES - offset)
			return;
		offset += node;
	}
}

/* Puts a disk into the workspace in its order; past the room the last one is left out. */
static void
disks_insert_disk(
	const struct disks_candidate *candidate,
	struct zbl_uefi_disks *disks)
{
	unsigned at;
	unsigned index;
	int before;

	/* Finds where the disk goes. */
	for (at = 0U; at < disks_candidate_count; at++) {
		before = disks_before(candidate, &disks_candidates[at]);
		if (before)
			break;
	}

	/* A full workspace keeps the first ones. */
	if (disks_candidate_count == ZBL_OK_DISK_MAX) {
		disks->devices.cut = 1;
		if (at == ZBL_OK_DISK_MAX)
			return;
		disks_candidate_count--;
	}

	/* Moves the later ones up one place and writes the new one. */
	for (index = disks_candidate_count; index > at; index--)
		disks_copy(&disks_candidates[index], &disks_candidates[index - 1U], sizeof(disks_candidates[0]));
	disks_copy(&disks_candidates[at], candidate, sizeof(*candidate));
	disks_candidate_count++;
}

/* Reports whether one disk comes before another. */
static int
disks_before(
	const struct disks_candidate *left,
	const struct disks_candidate *right)
{
	size_t index;
	size_t shorter;

	/* The loader's own disk comes first. */
	if (left->own != right->own)
		return left->own;

	/* Finds the first byte in which the paths differ. */
	shorter = left->length;
	if (right->length < shorter)
		shorter = right->length;
	for (index = 0U; index < shorter; index++) {
		if (left->path[index] != right->path[index])
			break;
	}

	/* That byte decides; else a path that starts another comes before it. */
	if (index < shorter) {
		if (left->path[index] < right->path[index])
			return 1;
		return 0;
	}
	if (left->length < right->length)
		return 1;

	/* The other one comes first, or neither. */
	return 0;
}

/* Writes the disk table from the workspace: sizes, paths and models. */
static void
disks_describe(
	EFI_BOOT_SERVICES *boot,
	struct zbl_uefi_disks *disks)
{
	const struct disks_candidate *candidate;
	struct zbl_ok_disk *disk;
	unsigned index;

	/* Writes each disk in the workspace's order. */
	for (index = 0U; index < disks_candidate_count; index++) {
		candidate = &disks_candidates[index];
		disk = &disks->devices.disks[index];
		disks->disk_handles[index] = candidate->handle;
		disk->size = (candidate->last_block + 1U) * (uint64_t)candidate->block_size;
		disk->block_size = candidate->block_size;
		disk->removable = candidate->removable;
		disk->read_only = candidate->read_only;

		/* A disk without a path has no text. */
		if (candidate->length != 0U)
			(void)zbl_ok_disk_path_make(candidate->path, candidate->length, &disk->path);
		disks_drop_duplicate(disks, index);

		/* Asks the disk what it is. */
		zbl_uefi_disk_model(boot, candidate->handle, disk->model);
	}

	/* The table holds them all. */
	disks->devices.disk_count = disks_candidate_count;
}

/* Empties a disk's path when an earlier disk has the same text, so a name means one disk. */
static void
disks_drop_duplicate(
	struct zbl_uefi_disks *disks,
	unsigned index)
{
	struct zbl_ok_disk_path *path;
	unsigned earlier;
	size_t length;
	int same;

	/* A path without a text names nothing already. */
	path = &disks->devices.disks[index].path;
	if (path->text[0] == '\0')
		return;
	length = 0U;
	while (path->text[length] != '\0')
		length++;

	/* Looks for the same text among the earlier disks, its end included. */
	for (earlier = 0U; earlier < index; earlier++) {
		same = disks_same(disks->devices.disks[earlier].path.text, path->text, length + 1U);
		if (same) {
			disks_zero(path, sizeof(*path));
			return;
		}
	}
}

/* Puts a partition handle under its disk. */
static void
disks_examine_partition(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE handle,
	struct zbl_uefi_disks *disks)
{
	struct zbl_uefi_partition_path path;
	EFI_DEVICE_PATH_PROTOCOL *device_path;
	enum zbl_uefi_device_path_result parsed;
	EFI_STATUS status;
	unsigned disk;
	int found;

	/* A handle whose path names no partition is no partition. */
	device_path = 0;
	status = boot->HandleProtocol(handle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&device_path);
	if (EFI_ERROR(status) || device_path == 0)
		return;
	parsed = zbl_uefi_partition_path_parse(device_path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &path);
	if (parsed != ZBL_UEFI_DEVICE_PATH_OK)
		return;

	/* A partition of a disk that is not listed is left out with it. */
	found = disks_disk_of(&path, &disk);
	if (!found)
		return;

	/* Puts it in its place. */
	disks_insert_partition(disks, handle, disk, &path);
}

/* Finds the disk whose path a partition's path starts with. */
static int
disks_disk_of(
	const struct zbl_uefi_partition_path *path,
	unsigned *disk)
{
	const struct disks_candidate *candidate;
	unsigned index;
	int same;

	/* The disk's whole path is the partition's before the HD() node. */
	for (index = 0U; index < disks_candidate_count; index++) {
		candidate = &disks_candidates[index];
		if (candidate->length == 0U || candidate->length != path->disk_prefix_size)
			continue;
		same = disks_same(candidate->path, path->bytes, candidate->length);
		if (same)
			break;
	}

	/* No listed disk holds it. */
	if (index == disks_candidate_count)
		return 0;

	/* Succeeded: the disk is found. */
	*disk = index;
	return 1;
}

/*
 * Puts a partition into the table in the order of the disks and then the
 * numbers; past the room the last one is left out and the table is cut.
 */
static void
disks_insert_partition(
	struct zbl_uefi_disks *disks,
	EFI_HANDLE handle,
	unsigned disk,
	const struct zbl_uefi_partition_path *path)
{
	struct zbl_ok_partition *entry;
	const uint8_t *signature;
	uint64_t block_size;
	unsigned count;
	unsigned at;
	unsigned index;

	/* A partition whose bytes do not fit 64 bits cannot be shown. */
	block_size = disks_candidates[disk].block_size;
	if (path->partition_start > UINT64_MAX / block_size || path->partition_size > UINT64_MAX / block_size)
		return;

	/* Finds where the partition goes. */
	count = disks->devices.partition_count;
	for (at = 0U; at < count; at++) {
		if (disks_owners[at] > disk)
			break;
		if (disks_owners[at] == disk && disks->devices.partitions[at].number > path->partition_number)
			break;
	}

	/* A full table keeps the first ones. */
	if (count == ZBL_OK_PARTITION_MAX) {
		disks->devices.cut = 1;
		if (at == ZBL_OK_PARTITION_MAX)
			return;
		count--;
	}

	/* Moves the later ones up one place. */
	for (index = count; index > at; index--) {
		disks_copy(&disks->devices.partitions[index], &disks->devices.partitions[index - 1U], sizeof(disks->devices.partitions[0]));
		disks->partition_handles[index] = disks->partition_handles[index - 1U];
		disks_owners[index] = disks_owners[index - 1U];
		disks_styles[index] = disks_styles[index - 1U];
	}

	/* Writes the new one; its kind and label come from the disk's table. */
	entry = &disks->devices.partitions[at];
	disks_zero(entry, sizeof(*entry));
	entry->start = path->partition_start * block_size;
	entry->size = path->partition_size * block_size;
	entry->number = path->partition_number;
	entry->type = ZBL_OK_PARTITION_UNKNOWN;

	/* The signature in the path is the PARTUUID of a GPT partition and the disk's of an MBR one. */
	signature = path->bytes + path->partition_offset + PARTITION_SIGNATURE_OFFSET;
	if (path->style == ZBL_UEFI_PARTITION_GPT)
		zbl_uefi_partuuid_text(signature, entry->uuid);
	else
		disks_mbr_uuid(signature, path->partition_number, entry->uuid);

	/* Keeps the handle and the style of its table. */
	disks->partition_handles[at] = handle;
	disks_owners[at] = disk;
	disks_styles[at] = path->style;
	disks->devices.partition_count = count + 1U;
}

/* Writes where each disk's run of partitions starts and how long it is. */
static void
disks_runs(
	struct zbl_uefi_disks *disks)
{
	unsigned disk;
	unsigned at;

	/* The table holds the runs one after another, in the disks' order. */
	at = 0U;
	for (disk = 0U; disk < disks->devices.disk_count; disk++) {
		disks->devices.disks[disk].partition_first = at;
		while (at < disks->devices.partition_count && disks_owners[at] == disk)
			at++;
		disks->devices.disks[disk].partition_count = at - disks->devices.disks[disk].partition_first;
	}
}

/* Reads the partition table of every disk that has partitions. */
static void
disks_read_tables(
	EFI_BOOT_SERVICES *boot,
	struct zbl_uefi_disks *disks)
{
	EFI_PHYSICAL_ADDRESS address;
	EFI_STATUS status;
	uint8_t *header;
	uint8_t *table;
	unsigned index;

	/* Without partitions no table is read. */
	if (disks->devices.partition_count == 0U)
		return;

	/* One buffer serves every disk; without it the kinds stay unknown. */
	address = 0U;
	status = boot->AllocatePages(AllocateAnyPages, EfiLoaderData, TABLE_PAGES, &address);
	if (EFI_ERROR(status)) {
		disks->devices.incomplete = 1;
		return;
	}
	header = (uint8_t *)(uintptr_t)address;
	table = header + TABLE_HEADER_PAGES * TABLE_PAGE_SIZE;

	/* Reads one disk after another. */
	for (index = 0U; index < disks->devices.disk_count; index++) {
		if (disks->devices.disks[index].partition_count != 0U)
			disks_read_disk(disks, index, header, table);
	}

	/* Gives the buffer back. */
	(void)boot->FreePages(address, TABLE_PAGES);
}

/* Reads one disk's table in the style of its first partition. */
static void
disks_read_disk(
	struct zbl_uefi_disks *disks,
	unsigned disk,
	uint8_t *header,
	uint8_t *table)
{
	const struct disks_candidate *candidate;
	uint32_t count;
	uint32_t entry_size;
	unsigned first;
	int good;

	/* A disk that asks for a stricter alignment than a page is not read. */
	candidate = &disks_candidates[disk];
	if (candidate->block->ReadBlocks == 0 || candidate->io_align > TABLE_PAGE_SIZE) {
		disks->devices.incomplete = 1;
		return;
	}

	/* An MBR disk is named by block 0. */
	first = disks->devices.disks[disk].partition_first;
	if (disks_styles[first] == ZBL_UEFI_PARTITION_MBR) {
		disks_mbr(disks, disk, header);
		return;
	}

	/* The GPT is read on the block sizes it is used with. */
	if (candidate->block_size != 512U && candidate->block_size != 4096U)
		return;

	/* The primary copy, or else the backup at the last block. */
	good = disks_gpt_copy(disks, disk, GPT_PRIMARY_LBA, header, table, &count, &entry_size);
	if (!good)
		good = disks_gpt_copy(disks, disk, candidate->last_block, header, table, &count, &entry_size);
	if (good)
		disks_gpt_apply(disks, disk, table, count, entry_size);
}

/* Reads one copy of a GPT and reports whether all of it holds. */
static int
disks_gpt_copy(
	struct zbl_uefi_disks *disks,
	unsigned disk,
	uint64_t lba,
	uint8_t *header,
	uint8_t *table,
	uint32_t *count,
	uint32_t *entry_size)
{
	const struct disks_candidate *candidate;
	uint64_t table_lba;
	uint64_t table_bytes;
	uint64_t table_blocks;
	uint32_t header_size;
	uint32_t stored;
	uint32_t computed;
	uint64_t my_lba;
	int read;
	int same;

	/* Reads the header's block. */
	candidate = &disks_candidates[disk];
	if (lba > candidate->last_block)
		return 0;
	read = disks_read(disks, disk, lba, candidate->block_size, header);
	if (!read)
		return 0;

	/* The signature, the size and the header's own CRC. */
	same = disks_same(header, "EFI PART", 8U);
	if (!same)
		return 0;
	header_size = disks_le32(header + GPT_HEADER_SIZE_OFFSET);
	if (header_size < GPT_HEADER_MINIMUM || header_size > candidate->block_size)
		return 0;
	stored = disks_le32(header + GPT_HEADER_CRC_OFFSET);
	disks_zero(header + GPT_HEADER_CRC_OFFSET, 4U);
	computed = disks_crc32(header, header_size);
	if (computed != stored)
		return 0;

	/* The header must be the one of the block that was read. */
	my_lba = disks_le64(header + GPT_MY_LBA_OFFSET);
	if (my_lba != lba)
		return 0;

	/* The entries must be of a size and a number the loader takes. */
	*entry_size = disks_le32(header + GPT_ENTRY_SIZE_OFFSET);
	*count = disks_le32(header + GPT_ENTRY_COUNT_OFFSET);
	if (*entry_size < GPT_ENTRY_MINIMUM || *entry_size > GPT_ENTRY_MAXIMUM || *entry_size % GPT_ENTRY_MINIMUM != 0U)
		return 0;
	if (*count == 0U || *count > GPT_ENTRY_COUNT_MAXIMUM)
		return 0;
	table_bytes = (uint64_t)*count * *entry_size;
	if (table_bytes > TABLE_ENTRY_BYTES)
		return 0;

	/* The table lies after the header's blocks and inside the disk. */
	table_lba = disks_le64(header + GPT_TABLE_LBA_OFFSET);
	table_blocks = (table_bytes + candidate->block_size - 1U) / candidate->block_size;
	if (table_lba < GPT_FIRST_TABLE_LBA || table_lba > candidate->last_block)
		return 0;
	if (table_blocks > candidate->last_block - table_lba + 1U)
		return 0;

	/* Reads the table and checks its CRC. */
	read = disks_read(disks, disk, table_lba, (size_t)(table_blocks * candidate->block_size), table);
	if (!read)
		return 0;
	computed = disks_crc32(table, (size_t)table_bytes);
	stored = disks_le32(header + GPT_TABLE_CRC_OFFSET);
	if (computed != stored)
		return 0;

	/* Succeeded: the copy can be trusted. */
	return 1;
}

/* Names the kind and label of each partition of a disk from a good table. */
static void
disks_gpt_apply(
	struct zbl_uefi_disks *disks,
	unsigned disk,
	const uint8_t *table,
	uint32_t count,
	uint32_t entry_size)
{
	struct zbl_ok_partition *partition;
	const uint8_t *entry;
	char unique[ZBL_UEFI_PARTUUID_SIZE];
	unsigned first;
	unsigned last;
	unsigned index;
	int same;

	/* Takes the rows of the disk's partitions. */
	first = disks->devices.disks[disk].partition_first;
	last = first + disks->devices.disks[disk].partition_count;
	for (index = first; index < last; index++) {
		partition = &disks->devices.partitions[index];
		if (partition->number > count)
			continue;
		entry = table + (size_t)(partition->number - 1U) * entry_size;

		/* A row of another unique GUID is not this partition's. */
		zbl_uefi_partuuid_text(entry + GPT_UNIQUE_OFFSET, unique);
		same = disks_same(unique, partition->uuid, ZBL_UEFI_PARTUUID_SIZE);
		if (!same)
			continue;

		/* The row names the kind and the label. */
		partition->type = zbl_ok_partition_type_of(entry);
		disks_gpt_label(entry + GPT_NAME_OFFSET, partition->label);
	}
}

/* Writes a GPT name, UTF-16 that need not be aligned, in ASCII without its trailing spaces. */
static void
disks_gpt_label(
	const uint8_t *name,
	char *label)
{
	unsigned index;
	unsigned length;
	uint16_t unit;

	/* Takes the units up to the first 0. */
	length = 0U;
	for (index = 0U; index < GPT_NAME_UNITS; index++) {
		unit = (uint16_t)((uint16_t)name[2U * index] | (uint16_t)((uint16_t)name[2U * index + 1U] << 8));
		if (unit == 0U)
			break;

		/* Only the printable ASCII letters can be shown. */
		label[length] = '?';
		if (unit >= 0x20U && unit <= 0x7eU)
			label[length] = (char)unit;
		length++;
	}

	/* Drops the spaces at the end. */
	while (length > 0U && label[length - 1U] == ' ')
		length--;
	label[length] = '\0';
}

/* Names the kind of an MBR disk's primary partitions from block 0. */
static void
disks_mbr(
	struct zbl_uefi_disks *disks,
	unsigned disk,
	uint8_t *sector)
{
	const struct disks_candidate *candidate;
	struct zbl_ok_partition *partition;
	unsigned first;
	unsigned last;
	unsigned index;
	int read;

	/* Block 0 holds the table on blocks of 512 bytes and more. */
	candidate = &disks_candidates[disk];
	if (candidate->block_size < 512U || candidate->block_size > TABLE_PAGE_SIZE)
		return;
	read = disks_read(disks, disk, 0U, candidate->block_size, sector);
	if (!read)
		return;

	/* A block without the mark is no MBR. */
	if (sector[MBR_MARK_OFFSET] != 0x55U || sector[MBR_MARK_OFFSET + 1U] != 0xaaU)
		return;

	/* The four primary partitions have their type there. */
	first = disks->devices.disks[disk].partition_first;
	last = first + disks->devices.disks[disk].partition_count;
	for (index = first; index < last; index++) {
		partition = &disks->devices.partitions[index];
		if (partition->number > MBR_PRIMARY_COUNT)
			continue;
		partition->type = ZBL_OK_PARTITION_MBR;
		partition->mbr_type = sector[MBR_ENTRY_OFFSET + MBR_ENTRY_SIZE * (partition->number - 1U) + MBR_TYPE_OFFSET];
	}
}

/* Reads whole blocks of a disk; a failed read leaves the tables not whole. */
static int
disks_read(
	struct zbl_uefi_disks *disks,
	unsigned disk,
	uint64_t lba,
	size_t bytes,
	void *buffer)
{
	const struct disks_candidate *candidate;
	EFI_STATUS status;

	/* Reads with the medium that was there when the disk was found. */
	candidate = &disks_candidates[disk];
	status = candidate->block->ReadBlocks(candidate->block, candidate->media_id, lba, bytes, buffer);
	if (EFI_ERROR(status)) {
		disks->devices.incomplete = 1;
		return 0;
	}

	/* Succeeded: the buffer holds the blocks. */
	return 1;
}

/* Writes an MBR partition's PARTUUID, the disk signature and the number; a signature of 0 gives none. */
static void
disks_mbr_uuid(
	const uint8_t *signature,
	uint32_t number,
	char *uuid)
{
	static const char digits[] = "0123456789abcdef";
	uint32_t value;
	unsigned width;
	unsigned at;
	unsigned index;

	/* A disk without a signature names no partition. */
	value = disks_le32(signature);
	if (value == 0U) {
		uuid[0] = '\0';
		return;
	}

	/* The signature in eight hex digits, then a dash. */
	at = 0U;
	for (index = 8U; index > 0U; index--) {
		uuid[at] = digits[(value >> (4U * (index - 1U))) & 0xfU];
		at++;
	}
	uuid[at] = '-';
	at++;

	/* The number in two hex digits, or more when it needs them. */
	width = 2U;
	while (width < 8U && (number >> (4U * width)) != 0U)
		width++;

	/* Writes its digits, the highest first. */
	for (index = width; index > 0U; index--) {
		uuid[at] = digits[(number >> (4U * (index - 1U))) & 0xfU];
		at++;
	}
	uuid[at] = '\0';
}

/*
 * The CRC-32 of the GPT (polynomial 0xedb88320 reflected, started and ended
 * inverted), a bit at a time; a table is at most 128 KiB.
 */
static uint32_t
disks_crc32(
	const uint8_t *bytes,
	size_t size)
{
	uint32_t crc;
	size_t index;
	unsigned bit;

	/* Takes one byte after another, lowest bit first. */
	crc = 0xffffffffU;
	for (index = 0U; index < size; index++) {
		crc ^= bytes[index];
		for (bit = 0U; bit < 8U; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
	}

	/* The result is inverted. */
	return ~crc;
}

/* Reads a little endian 32-bit value that need not be aligned. */
static uint32_t
disks_le32(
	const uint8_t *bytes)
{
	/* Puts the bytes together. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Reads a little endian 64-bit value that need not be aligned. */
static uint64_t
disks_le64(
	const uint8_t *bytes)
{
	uint64_t low;
	uint64_t high;

	/* Puts the two halves together. */
	low = disks_le32(bytes);
	high = disks_le32(bytes + 4);
	return low | (high << 32);
}

/* Reports whether two runs of bytes are the same. */
static int
disks_same(
	const void *left,
	const void *right,
	size_t size)
{
	const uint8_t *first;
	const uint8_t *second;
	size_t index;

	/* One byte that differs tells them apart. */
	first = left;
	second = right;
	for (index = 0U; index < size; index++) {
		if (first[index] != second[index])
			return 0;
	}

	/* They are the same. */
	return 1;
}

/* Copies bytes, padding included; the loader has no memcpy of its own. */
static void
disks_copy(
	void *to,
	const void *from,
	size_t size)
{
	uint8_t *out;
	const uint8_t *in;
	size_t index;

	/* One byte after another. */
	out = to;
	in = from;
	for (index = 0U; index < size; index++)
		out[index] = in[index];
}

/* Fills bytes with 0. */
static void
disks_zero(
	void *bytes,
	size_t size)
{
	uint8_t *out;
	size_t index;

	/* One byte after another. */
	out = bytes;
	for (index = 0U; index < size; index++)
		out[index] = 0U;
}
