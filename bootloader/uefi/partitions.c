/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The zedBSD partitions of the boot disk, as the UEFI loader's boot menu
 * offers them.
 *
 * A partition counts when it is a GPT partition of the boot disk and its
 * blocks hold a UFS volume the loader can mount; the firmware puts no file
 * system on UFS, so the partitions are found by their block devices.  The
 * table keeps them in the order of their numbers.  A partition that cannot be
 * read leaves the table marked incomplete and hides no other.
 */

#include "partitions.h"

/* The offset of the signature, the PARTUUID, in a path's HD() node. */
#define PARTITION_SIGNATURE_OFFSET	24U

/* The partition numbers the menu can name; 0xffff is the boot volume's place. */
#define PARTITION_NUMBER_MAX		0xfffeU

/* The messaging nodes of a device path that name the kind of disk. */
#define DEVICE_PATH_END			0x7fU
#define DEVICE_PATH_MESSAGING		3U
#define MESSAGING_USB			0x05U
#define MESSAGING_SATA			0x12U
#define MESSAGING_NVME			0x17U
#define MESSAGING_SD			0x1aU
#define MESSAGING_EMMC			0x1dU

/* The block device one mount reads. */
struct partition_device {
	EFI_BLOCK_IO_PROTOCOL *block;
	UINT32 media_id;
	UINT32 block_size;
};

static void partition_examine(EFI_BOOT_SERVICES *boot, EFI_HANDLE handle, const struct zbl_uefi_partition_path *disk, struct zbl_ufs_work *work, struct zbl_uefi_partitions *partitions);
static int partition_media_usable(const EFI_BLOCK_IO_PROTOCOL *block);
static enum zbl_ufs_result partition_mount(EFI_BLOCK_IO_PROTOCOL *block, struct partition_device *reader, struct zbl_ufs_work *work, struct zbl_ufs_volume *volume);
static int partition_read(void *context, uint64_t block, uint32_t count, void *buffer);
static void partition_insert(struct zbl_uefi_partitions *partitions, uint16_t number, EFI_BLOCK_IO_PROTOCOL *block, const uint8_t *signature);

/*
 * Finds them; work is the storage a mount uses, page aligned, and is free
 * again after the call.
 */
void
zbl_uefi_partitions_find(
	EFI_BOOT_SERVICES *boot,
	const struct zbl_uefi_partition_path *disk,
	struct zbl_ufs_work *work,
	struct zbl_uefi_partitions *partitions)
{
	EFI_HANDLE *handles;
	EFI_STATUS status;
	UINTN count;
	UINTN index;

	/* Nothing is found yet. */
	partitions->count = 0U;
	partitions->incomplete = 0;

	/* Asks for every block device; without them the list is not whole. */
	handles = 0;
	count = 0U;
	status = boot->LocateHandleBuffer(ByProtocol, &EFI_BLOCK_IO_PROTOCOL_GUID, 0, &count, &handles);
	if (EFI_ERROR(status) || handles == 0) {
		partitions->incomplete = 1;
		return;
	}

	/* Takes each that is a zedBSD partition of the boot disk. */
	for (index = 0U; index < count; index++)
		partition_examine(boot, handles[index], disk, work, partitions);

	/* Releases the list of block devices. */
	(void)boot->FreePool(handles);
}

/*
 * Adds the kernels of every partition's /boot to a list; returns 0 when some
 * could not be read.
 */
int
zbl_uefi_partitions_list(
	const struct zbl_uefi_partitions *partitions,
	struct zbl_ufs_work *work,
	struct zbl_boot_list *list)
{
	struct partition_device reader;
	struct zbl_ufs_volume volume;
	enum zbl_ufs_result result;
	unsigned index;
	int whole;

	/* Reads one partition after another through the same work storage. */
	whole = 1;
	for (index = 0U; index < partitions->count; index++) {
		/* A partition that no longer mounts leaves the list not whole. */
		result = partition_mount(partitions->blocks[index], &reader, work, &volume);
		if (result != ZBL_UFS_OK) {
			whole = 0;
			continue;
		}

		/* A partition without /boot has no kernel, which is no error. */
		result = zbl_boot_list_scan(list, &volume, "/boot", partitions->table[index].number);
		if (result != ZBL_UFS_OK && result != ZBL_UFS_NOT_FOUND)
			whole = 0;
	}

	/* Reports whether every partition was read. */
	return whole;
}

/*
 * Names the kind of disk a partition's device path goes through.
 */
const char *
zbl_uefi_disk_name(
	const EFI_DEVICE_PATH_PROTOCOL *path,
	size_t size)
{
	const char *kind;

	/* A disk of another kind is only a disk. */
	kind = zbl_uefi_disk_kind(path, size);
	if (kind == 0)
		return "Disk";

	/* Reports the kind the path says. */
	return kind;
}

/*
 * Names the bus a device path says its disk is on, or returns NULL when it
 * says none.
 */
const char *
zbl_uefi_disk_kind(
	const EFI_DEVICE_PATH_PROTOCOL *path,
	size_t size)
{
	const uint8_t *bytes;
	size_t offset;
	size_t length;

	/* Looks at each node until the path ends or a node is broken. */
	bytes = (const uint8_t *)path;
	offset = 0U;
	while (offset + sizeof(*path) <= size) {
		if (bytes[offset] == DEVICE_PATH_END)
			break;

		/* A messaging node says which bus the disk is on. */
		if (bytes[offset] == DEVICE_PATH_MESSAGING) {
			if (bytes[offset + 1U] == MESSAGING_NVME)
				return "NVMe disk";
			if (bytes[offset + 1U] == MESSAGING_SATA)
				return "SATA disk";
			if (bytes[offset + 1U] == MESSAGING_USB)
				return "USB disk";
			if (bytes[offset + 1U] == MESSAGING_SD)
				return "SD card";
			if (bytes[offset + 1U] == MESSAGING_EMMC)
				return "eMMC";
		}

		/* A node shorter than its header ends the walk. */
		length = (size_t)bytes[offset + 2U] | ((size_t)bytes[offset + 3U] << 8);
		if (length < sizeof(*path))
			break;
		offset += length;
	}

	/* The path says no kind. */
	return 0;
}

/*
 * Writes the PARTUUID of a GPT partition's signature, as rootpart=PARTUUID=
 * takes it: the first three fields are little endian.
 */
void
zbl_uefi_partuuid_text(
	const uint8_t signature[16],
	char text[ZBL_UEFI_PARTUUID_SIZE])
{
	static const unsigned char order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const char digits[] = "0123456789abcdef";
	unsigned index;
	unsigned at;
	uint8_t byte;

	/* Writes two digits a byte, with a dash after the fourth, sixth, eighth and tenth. */
	at = 0U;
	for (index = 0U; index < 16U; index++) {
		if (index == 4U || index == 6U || index == 8U || index == 10U) {
			text[at] = '-';
			at++;
		}

		/* The high digit comes first. */
		byte = signature[order[index]];
		text[at] = digits[byte >> 4];
		text[at + 1U] = digits[byte & 0xfU];
		at += 2U;
	}

	/* Ends the text. */
	text[at] = '\0';
}

/* Adds a block device's partition when it is a zedBSD partition of the boot disk. */
static void
partition_examine(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE handle,
	const struct zbl_uefi_partition_path *disk,
	struct zbl_ufs_work *work,
	struct zbl_uefi_partitions *partitions)
{
	struct zbl_uefi_partition_path path;
	struct partition_device reader;
	struct zbl_ufs_volume volume;
	EFI_DEVICE_PATH_PROTOCOL *device_path;
	EFI_BLOCK_IO_PROTOCOL *block;
	enum zbl_uefi_device_path_result parsed;
	enum zbl_ufs_result mounted;
	EFI_STATUS status;
	int same_disk;
	int usable;

	/* A handle whose path names no partition is passed over. */
	device_path = 0;
	status = boot->HandleProtocol(handle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&device_path);
	if (EFI_ERROR(status) || device_path == 0)
		return;
	parsed = zbl_uefi_partition_path_parse(device_path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &path);
	if (parsed != ZBL_UEFI_DEVICE_PATH_OK)
		return;

	/* Only a GPT partition of the boot disk, with a number the menu can name. */
	if (path.style != ZBL_UEFI_PARTITION_GPT || path.partition_number > PARTITION_NUMBER_MAX)
		return;
	same_disk = zbl_uefi_partition_paths_same_disk(disk, &path);
	if (!same_disk)
		return;

	/* A block device the reader cannot take is no partition of zedBSD. */
	block = 0;
	status = boot->HandleProtocol(handle, &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&block);
	if (EFI_ERROR(status))
		return;
	usable = partition_media_usable(block);
	if (!usable)
		return;

	/* Another file system is passed over; a partition that cannot be read is told. */
	mounted = partition_mount(block, &reader, work, &volume);
	if (mounted == ZBL_UFS_IO)
		partitions->incomplete = 1;
	if (mounted != ZBL_UFS_OK)
		return;

	/* The partition is one of the disk's. */
	partition_insert(partitions,
			 (uint16_t)path.partition_number,
			 block,
			 path.bytes + path.partition_offset + PARTITION_SIGNATURE_OFFSET);
}

/* Reports whether a block device holds a partition the UFS reader can take. */
static int
partition_media_usable(
	const EFI_BLOCK_IO_PROTOCOL *block)
{
	const EFI_BLOCK_IO_MEDIA *media;

	/* A device without a medium or a read service holds nothing. */
	if (block == 0 || block->Media == 0 || block->ReadBlocks == 0)
		return 0;
	media = block->Media;
	if (!media->MediaPresent || !media->LogicalPartition)
		return 0;

	/* The reader takes blocks of 512 or 4096 bytes, and the work storage is page aligned. */
	if (media->BlockSize != 512U && media->BlockSize != 4096U)
		return 0;
	if (media->IoAlign > 4096U)
		return 0;

	/* The block count must be countable. */
	if (media->LastBlock == UINT64_MAX)
		return 0;

	/* The device is usable. */
	return 1;
}

/* Mounts the UFS volume on a usable block device. */
static enum zbl_ufs_result
partition_mount(
	EFI_BLOCK_IO_PROTOCOL *block,
	struct partition_device *reader,
	struct zbl_ufs_work *work,
	struct zbl_ufs_volume *volume)
{
	struct zbl_ufs_device device;
	enum zbl_ufs_result mounted;

	/* The reads go to the medium present now. */
	reader->block = block;
	reader->media_id = block->Media->MediaId;
	reader->block_size = block->Media->BlockSize;
	device.context = reader;
	device.block_size = block->Media->BlockSize;
	device.block_count = block->Media->LastBlock + 1U;
	device.read = partition_read;

	/* Checks the volume. */
	mounted = zbl_ufs_mount(volume, &device, work);
	return mounted;
}

/* Reads blocks of a partition for the UFS reader. */
static int
partition_read(
	void *context,
	uint64_t block,
	uint32_t count,
	void *buffer)
{
	struct partition_device *reader;
	EFI_STATUS status;

	/* Reads with the medium the partition was opened on. */
	reader = context;
	status = reader->block->ReadBlocks(reader->block, reader->media_id, block, (UINTN)count * reader->block_size, buffer);
	if (EFI_ERROR(status))
		return 1;

	/* Succeeded: the buffer holds the blocks. */
	return 0;
}

/*
 * Puts a partition into the table in the order of the numbers; when the table
 * is full the largest number is left out and the table is not whole.
 */
static void
partition_insert(
	struct zbl_uefi_partitions *partitions,
	uint16_t number,
	EFI_BLOCK_IO_PROTOCOL *block,
	const uint8_t *signature)
{
	struct zbl_menu_partition *entry;
	struct zbl_menu_partition *before;
	unsigned at;
	unsigned index;
	unsigned letter;

	/* A full table keeps the smallest numbers. */
	if (partitions->count == ZBL_MENU_PARTITION_MAX) {
		partitions->incomplete = 1;
		if (number >= partitions->table[ZBL_MENU_PARTITION_MAX - 1U].number)
			return;
		partitions->count--;
	}

	/* Finds where the number goes. */
	for (at = 0U; at < partitions->count; at++) {
		if (partitions->table[at].number > number)
			break;
	}

	/* Moves the later ones up one place, a field at a time. */
	for (index = partitions->count; index > at; index--) {
		entry = &partitions->table[index];
		before = &partitions->table[index - 1U];
		entry->size = before->size;
		entry->number = before->number;
		for (letter = 0U; letter < sizeof(entry->partuuid); letter++)
			entry->partuuid[letter] = before->partuuid[letter];
		partitions->blocks[index] = partitions->blocks[index - 1U];
	}

	/* Writes the new one. */
	entry = &partitions->table[at];
	entry->size = (block->Media->LastBlock + 1U) * (uint64_t)block->Media->BlockSize;
	entry->number = number;
	zbl_uefi_partuuid_text(signature, entry->partuuid);
	partitions->blocks[at] = block;
	partitions->count++;
}
