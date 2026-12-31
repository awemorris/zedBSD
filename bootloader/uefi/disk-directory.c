/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directories of a partition.
 *
 * A partition the firmware puts a file system on, a FAT volume, is read
 * through its file protocol; any other is mounted with the loader's UFS
 * reader.  A path is written with slashes or backslashes, an empty one being
 * the top.  The dot names are passed over, a name's bytes that cannot be shown
 * are question marks, and a directory that does not end is cut off.  Nothing
 * is written.
 */

#include "disk-directory.h"
#include "bootloader/common/boot-list.h"

/* The names one directory gives at most, against a volume that never ends it. */
#define DIRECTORY_NAME_MAX		65536U

/* The room of the information of one FAT entry. */
#define DIRECTORY_INFO_SIZE		1024U

/* The minutes a time zone may be away from UTC; other values say no zone. */
#define DIRECTORY_ZONE_MAXIMUM		1440

/* The room of a path written for the reader: the text, a leading separator and the NUL. */
#define DIRECTORY_NORMAL_SIZE		(ZBL_UEFI_DIRECTORY_PATH_SIZE + 1U)

/* The inode's type bits, and the record type of a directory. */
#define UFS_TYPE_MASK			0170000U
#define UFS_TYPE_DIRECTORY		0040000U
#define UFS_RECORD_DIRECTORY		4U

/* The information of the FAT entry read last. */
static uint64_t directory_information[DIRECTORY_INFO_SIZE / sizeof(uint64_t)];

static int directory_normalize(struct zbl_ok_text path, char separator, char *normal);
static enum zbl_uefi_directory_result directory_open_fat(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *volume, struct zbl_ok_text path, struct zbl_uefi_directory *directory);
static enum zbl_uefi_directory_result directory_open_ufs(EFI_BOOT_SERVICES *boot, EFI_HANDLE partition, struct zbl_ok_text path, struct zbl_ufs_work *work, struct zbl_uefi_directory *directory);
static enum zbl_uefi_directory_result directory_next_fat(struct zbl_uefi_directory *directory, struct zbl_uefi_directory_item *item);
static enum zbl_uefi_directory_result directory_next_ufs(struct zbl_uefi_directory *directory, struct zbl_uefi_directory_item *item);
static int directory_fat_name(const EFI_FILE_INFO *info, UINTN amount, char *name);
static int directory_is_dot(const char *name);

/*
 * Opens a directory; work and cache are the storage the reader uses until the
 * close, work page aligned.
 */
enum zbl_uefi_directory_result
zbl_uefi_directory_open(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE partition,
	struct zbl_ok_text path,
	struct zbl_ufs_work *work,
	struct zbl_ufs_inode_cache *cache,
	struct zbl_uefi_directory *directory)
{
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *volume;
	EFI_STATUS status;
	size_t index;

	/* Nothing is open yet, and the reader's cache belongs to no volume. */
	directory->fat = 0;
	directory->cache = cache;
	directory->read = 0U;
	cache->fragment = 0U;

	/* A path of the wrong length or bytes names nothing. */
	directory->state = ZBL_UEFI_DIRECTORY_NOT_FOUND;
	if (path.length >= ZBL_UEFI_DIRECTORY_PATH_SIZE)
		return directory->state;
	/* Every byte must be one a path can hold. */
	for (index = 0U; index < path.length; index++) {
		if (path.bytes[index] < 0x21 || path.bytes[index] > 0x7e)
			return directory->state;
	}

	/* The firmware's file system is used when the partition has one, else the loader's UFS reader. */
	volume = 0;
	status = boot->HandleProtocol(partition, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, (void **)&volume);
	if (!EFI_ERROR(status) && volume != 0)
		directory->state = directory_open_fat(volume, path, directory);
	else
		directory->state = directory_open_ufs(boot, partition, path, work, directory);

	/* The result stays as the directory's state. */
	return directory->state;
}

/*
 * Reads the next name; after the end or an error it gives the same again.
 */
enum zbl_uefi_directory_result
zbl_uefi_directory_next(
	struct zbl_uefi_directory *directory,
	struct zbl_uefi_directory_item *item)
{
	enum zbl_uefi_directory_result result;

	/* Only an open directory reads more. */
	if (directory->state != ZBL_UEFI_DIRECTORY_OK)
		return directory->state;

	/* A directory that goes on past the bound is ended. */
	if (directory->read >= DIRECTORY_NAME_MAX) {
		directory->state = ZBL_UEFI_DIRECTORY_END;
		return directory->state;
	}

	/* Reads through whichever opened the directory. */
	if (directory->fat != 0)
		result = directory_next_fat(directory, item);
	else
		result = directory_next_ufs(directory, item);

	/* The end and an error stay. */
	if (result != ZBL_UEFI_DIRECTORY_OK) {
		directory->state = result;
		return result;
	}

	/* Succeeded: the item holds a name. */
	directory->read++;
	return ZBL_UEFI_DIRECTORY_OK;
}

/*
 * Closes the directory; a second close does nothing.
 */
void
zbl_uefi_directory_close(
	struct zbl_uefi_directory *directory)
{
	/* The firmware's file is given back once. */
	if (directory->fat != 0) {
		(void)directory->fat->Close(directory->fat);
		directory->fat = 0;
	}

	/* A closed directory has no more names. */
	directory->state = ZBL_UEFI_DIRECTORY_END;
}

/*
 * Writes a path as each component after one separator; returns 0 for the top,
 * whose normal form is empty.
 */
static int
directory_normalize(
	struct zbl_ok_text path,
	char separator,
	char *normal)
{
	size_t from;
	size_t to;
	int open;
	char byte;

	/* Writes a separator before each component and drops the others. */
	to = 0U;
	open = 0;
	for (from = 0U; from < path.length; from++) {
		byte = path.bytes[from];
		if (byte == '/' || byte == '\\') {
			open = 0;
			continue;
		}

		/* The first byte of a component takes its separator. */
		if (!open) {
			normal[to] = separator;
			to++;
			open = 1;
		}
		normal[to] = byte;
		to++;
	}

	/* Ends the text; the top has no component. */
	normal[to] = '\0';
	if (to == 0U)
		return 0;

	/* Succeeded: the path is below the top. */
	return 1;
}

/* Opens a directory of a FAT volume through the firmware. */
static enum zbl_uefi_directory_result
directory_open_fat(
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *volume,
	struct zbl_ok_text path,
	struct zbl_uefi_directory *directory)
{
	EFI_FILE_PROTOCOL *root;
	EFI_FILE_PROTOCOL *file;
	const EFI_FILE_INFO *info;
	CHAR16 wide[DIRECTORY_NORMAL_SIZE];
	char normal[DIRECTORY_NORMAL_SIZE];
	EFI_STATUS status;
	UINTN size;
	size_t index;
	int below;

	/* Opens the top. */
	root = 0;
	status = volume->OpenVolume(volume, &root);
	if (EFI_ERROR(status) || root == 0)
		return ZBL_UEFI_DIRECTORY_IO;

	/* A path below the top is opened in one step, written as the firmware takes it. */
	below = directory_normalize(path, '\\', normal);
	file = root;
	if (below) {
		/* Widens the path to the firmware's characters. */
		for (index = 0U; normal[index] != '\0'; index++)
			wide[index] = (CHAR16)(unsigned char)normal[index];
		wide[index] = 0U;
		file = 0;
		status = root->Open(root, &file, wide, EFI_FILE_MODE_READ, 0U);
		(void)root->Close(root);
		if (status == EFI_NOT_FOUND)
			return ZBL_UEFI_DIRECTORY_NOT_FOUND;
		if (EFI_ERROR(status) || file == 0)
			return ZBL_UEFI_DIRECTORY_IO;
	}

	/* Only a directory has names to read. */
	size = sizeof(directory_information);
	status = file->GetInfo(file, &EFI_FILE_INFO_ID, &size, directory_information);
	if (EFI_ERROR(status)) {
		(void)file->Close(file);
		return ZBL_UEFI_DIRECTORY_IO;
	}
	info = (const EFI_FILE_INFO *)directory_information;
	if ((info->Attribute & EFI_FILE_DIRECTORY) == 0U) {
		(void)file->Close(file);
		return ZBL_UEFI_DIRECTORY_NOT_DIRECTORY;
	}

	/* Succeeded: the file is the open directory. */
	directory->fat = file;
	return ZBL_UEFI_DIRECTORY_OK;
}

/* Mounts the partition's UFS volume and opens a directory of it. */
static enum zbl_uefi_directory_result
directory_open_ufs(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE partition,
	struct zbl_ok_text path,
	struct zbl_ufs_work *work,
	struct zbl_uefi_directory *directory)
{
	EFI_BLOCK_IO_PROTOCOL *block;
	char normal[DIRECTORY_NORMAL_SIZE];
	const char *named;
	enum zbl_ufs_result result;
	EFI_STATUS status;
	int below;
	int usable;

	/* A partition that no longer answers, as a pulled stick, cannot be read. */
	block = 0;
	status = boot->HandleProtocol(partition, &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&block);
	if (EFI_ERROR(status) || block == 0)
		return ZBL_UEFI_DIRECTORY_IO;

	/* A device the reader cannot take, or a volume that is not UFS, has no file system it reads. */
	usable = zbl_uefi_partition_usable(block);
	if (!usable)
		return ZBL_UEFI_DIRECTORY_NO_FILE_SYSTEM;
	result = zbl_uefi_partition_mount(block, &directory->device, work, &directory->volume);
	if (result == ZBL_UFS_IO)
		return ZBL_UEFI_DIRECTORY_IO;
	if (result != ZBL_UFS_OK)
		return ZBL_UEFI_DIRECTORY_NO_FILE_SYSTEM;

	/* The top is opened by its own name, the reader taking no empty component. */
	below = directory_normalize(path, '/', normal);
	named = normal;
	if (!below)
		named = "/.";
	result = zbl_ufs_directory_open(&directory->volume, named, &directory->ufs);
	if (result == ZBL_UFS_NOT_FOUND || result == ZBL_UFS_BAD_PATH)
		return ZBL_UEFI_DIRECTORY_NOT_FOUND;
	if (result == ZBL_UFS_NOT_DIRECTORY || result == ZBL_UFS_SYMLINK)
		return ZBL_UEFI_DIRECTORY_NOT_DIRECTORY;
	if (result != ZBL_UFS_OK)
		return ZBL_UEFI_DIRECTORY_IO;

	/* Succeeded: the directory is open. */
	return ZBL_UEFI_DIRECTORY_OK;
}

/* Reads the next name of a FAT directory. */
static enum zbl_uefi_directory_result
directory_next_fat(
	struct zbl_uefi_directory *directory,
	struct zbl_uefi_directory_item *item)
{
	const EFI_FILE_INFO *info;
	const EFI_TIME *time;
	EFI_STATUS status;
	UINTN amount;
	unsigned passed;
	int named;
	int dot;

	/* Reads past the entries without a name to show. */
	for (passed = 0U; passed < DIRECTORY_NAME_MAX; passed++) {
		amount = sizeof(directory_information);
		status = directory->fat->Read(directory->fat, &amount, directory_information);
		if (EFI_ERROR(status))
			return ZBL_UEFI_DIRECTORY_IO;
		if (amount == 0U)
			return ZBL_UEFI_DIRECTORY_END;

		/* An answer that does not hold the entry it claims is an error. */
		if (amount > sizeof(directory_information) || amount < offsetof(EFI_FILE_INFO, FileName) + sizeof(CHAR16))
			return ZBL_UEFI_DIRECTORY_IO;
		info = (const EFI_FILE_INFO *)directory_information;
		named = directory_fat_name(info, amount, item->name);
		if (!named)
			continue;
		dot = directory_is_dot(item->name);
		if (dot)
			continue;

		/* The entry is one to show. */
		break;
	}

	/* Too many entries without a name end the directory. */
	if (passed == DIRECTORY_NAME_MAX)
		return ZBL_UEFI_DIRECTORY_END;

	/* The size, the kind and the date, which the zone moves to UTC. */
	item->size = info->FileSize;
	item->is_directory = 0;
	if ((info->Attribute & EFI_FILE_DIRECTORY) != 0U)
		item->is_directory = 1;
	time = &info->ModificationTime;
	item->modified = zbl_boot_seconds(time->Year, time->Month, time->Day, time->Hour, time->Minute, time->Second);
	if (time->TimeZone >= -DIRECTORY_ZONE_MAXIMUM && time->TimeZone <= DIRECTORY_ZONE_MAXIMUM)
		item->modified += (int64_t)time->TimeZone * 60;

	/* Succeeded: the item holds the entry. */
	return ZBL_UEFI_DIRECTORY_OK;
}

/* Reads the next name of a UFS directory. */
static enum zbl_uefi_directory_result
directory_next_ufs(
	struct zbl_uefi_directory *directory,
	struct zbl_uefi_directory_item *item)
{
	struct zbl_ufs_information information;
	struct zbl_ufs_entry entry;
	enum zbl_ufs_result result;
	unsigned index;
	int dot;

	/* Reads past the dot names; the reader bounds the records by the directory's size. */
	for (;;) {
		result = zbl_ufs_directory_next(&directory->volume, &directory->ufs, &entry);
		if (result == ZBL_UFS_NOT_FOUND)
			return ZBL_UEFI_DIRECTORY_END;
		if (result != ZBL_UFS_OK)
			return ZBL_UEFI_DIRECTORY_IO;
		dot = directory_is_dot(entry.name);
		if (!dot)
			break;
	}

	/* The name, with the bytes that cannot be shown as question marks. */
	for (index = 0U; index < entry.name_length; index++) {
		item->name[index] = entry.name[index];
		if (entry.name[index] < 0x20 || entry.name[index] > 0x7e)
			item->name[index] = '?';
	}
	item->name[index] = '\0';

	/* A broken inode loses its size and date, not its name. */
	result = zbl_ufs_inode_information(&directory->volume, directory->cache, entry.number, &information);
	if (result == ZBL_UFS_IO)
		return ZBL_UEFI_DIRECTORY_IO;
	if (result != ZBL_UFS_OK) {
		item->size = 0U;
		item->modified = 0;
		item->is_directory = 0;
		if (entry.type == UFS_RECORD_DIRECTORY)
			item->is_directory = 1;
		return ZBL_UEFI_DIRECTORY_OK;
	}

	/* Succeeded: the item holds the inode's size, date and kind. */
	item->size = information.size;
	item->modified = information.modified;
	item->is_directory = 0;
	if ((information.mode & UFS_TYPE_MASK) == UFS_TYPE_DIRECTORY)
		item->is_directory = 1;
	return ZBL_UEFI_DIRECTORY_OK;
}

/* Writes a FAT entry's name in ASCII; returns 0 for an empty one or one without its end. */
static int
directory_fat_name(
	const EFI_FILE_INFO *info,
	UINTN amount,
	char *name)
{
	const CHAR16 *units;
	size_t room;
	size_t length;
	size_t index;

	/* The name lies after the fixed fields, as far as the answer goes. */
	units = (const CHAR16 *)(const void *)((const uint8_t *)info + offsetof(EFI_FILE_INFO, FileName));
	room = (amount - offsetof(EFI_FILE_INFO, FileName)) / sizeof(CHAR16);
	length = 0U;
	while (length < room && units[length] != 0U)
		length++;
	if (length == 0U || length == room)
		return 0;

	/* Keeps as much as the item holds. */
	if (length > ZBL_UEFI_DIRECTORY_NAME_SIZE - 1U)
		length = ZBL_UEFI_DIRECTORY_NAME_SIZE - 1U;
	for (index = 0U; index < length; index++) {
		name[index] = '?';
		if (units[index] >= 0x20U && units[index] <= 0x7eU)
			name[index] = (char)units[index];
	}
	name[length] = '\0';

	/* Succeeded: the name is written. */
	return 1;
}

/* Reports whether a name is "." or "..". */
static int
directory_is_dot(
	const char *name)
{
	/* Only one or two dots. */
	if (name[0] != '.')
		return 0;
	if (name[1] == '\0')
		return 1;

	/* A second dot must end it. */
	if (name[1] != '.' || name[2] != '\0')
		return 0;

	/* It is "..". */
	return 1;
}
