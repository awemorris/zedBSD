/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the boot configuration's volume, through the firmware.
 *
 * Only the trial configuration is ever written.  It is written anew, not over
 * the old one, and read back and compared before the write counts, since a
 * firmware may report success for a write that did not happen.  A write that
 * fails anywhere removes the trial.  Nothing is renamed.
 *
 * The loader runs on one processor without interrupts, so the two buffers
 * below are used by one call at a time.
 */

#include "menu-files.h"

#include "bootloader/common/boot-files.h"

/* The size of each buffer the firmware reads into. */
#define MENU_BUFFER_SIZE 1024U

/* How many bytes of the trial are compared at a time. */
#define MENU_COMPARE_SIZE 512U

/* How many entries of the directory one list looks at. */
#define MENU_LIST_EXAMINED_MAX 4096U

/* The largest trial that can be written. */
#define MENU_TRIAL_SIZE_MAX 4096U

/* The room a save needs: the trial, the backup, the configuration and its copy. */
#define MENU_ROOM_FILES 4U

/* The layout the firmware gives the volume's information. */
_Static_assert(__builtin_offsetof(EFI_FILE_SYSTEM_INFO, VolumeSize) == 16, "EFI_FILE_SYSTEM_INFO.VolumeSize");
_Static_assert(__builtin_offsetof(EFI_FILE_SYSTEM_INFO, FreeSpace) == 24, "EFI_FILE_SYSTEM_INFO.FreeSpace");
_Static_assert(__builtin_offsetof(EFI_FILE_SYSTEM_INFO, BlockSize) == 32, "EFI_FILE_SYSTEM_INFO.BlockSize");

/* The path of the trial configuration, ZBL_BOOT_NAME_TRIAL at the volume's top. */
static const CHAR16 trial_path[] = {
	'\\', 'z', 'e', 'd', 't', 'r', 'y', '.', 'c', 'f', 'g', 0
};

_Static_assert(sizeof(trial_path) / sizeof(trial_path[0]) == sizeof(ZBL_BOOT_NAME_TRIAL) + 1U, "the trial's path differs from boot-files.h");

/*
 * The entry of a directory or the information of a file or a volume, as the
 * firmware writes it.  It holds nothing between two calls.
 */
static uint64_t information_buffer[MENU_BUFFER_SIZE / sizeof(uint64_t)];

/*
 * The pieces of the written trial as they are read back.  It holds nothing
 * between two calls.
 */
static uint64_t read_back_buffer[MENU_BUFFER_SIZE / sizeof(uint64_t)];

static int entry_item(const EFI_FILE_INFO *info, UINTN amount, struct zbl_boot_item *item);
static EFI_STATUS file_information(EFI_FILE_PROTOCOL *file, UINT64 *attribute, UINT64 *file_size);
static enum zbl_boot_file_state read_open_file(EFI_FILE_PROTOCOL *file, void *buffer, UINTN capacity, UINTN *size);
static EFI_STATUS create_trial(EFI_FILE_PROTOCOL *root, const void *bytes, UINTN size);
static EFI_STATUS write_all(EFI_FILE_PROTOCOL *file, const void *bytes, UINTN size);
static EFI_STATUS verify_trial(EFI_FILE_PROTOCOL *root, const void *bytes, UINTN size);
static EFI_STATUS compare_trial(EFI_FILE_PROTOCOL *file, const void *bytes, UINTN size);
static EFI_STATUS close_file(EFI_FILE_PROTOCOL *file);

/*
 * Adds the kernels and images the top of the volume holds to the list.
 *
 * Directories and names the list cannot store are passed over.  An error is
 * reported after the files read before it have been added.  The scan stops
 * after MENU_LIST_EXAMINED_MAX entries and marks the list truncated.
 */
EFI_STATUS
zbl_uefi_files_list(
	EFI_FILE_PROTOCOL *root,
	struct zbl_boot_list *list)
{
	struct zbl_boot_item item;
	const EFI_FILE_INFO *info;
	EFI_STATUS status;
	UINTN amount;
	unsigned examined;
	int listed;

	/* Refuses a call without its list. */
	if (list == 0)
		return EFI_INVALID_PARAMETER;

	/* Refuses a volume without the services. */
	if (root == 0 ||
	    root->Read == 0 ||
	    root->SetPosition == 0)
		return EFI_UNSUPPORTED;

	/* Reads the directory from its start. */
	status = root->SetPosition(root, 0U);
	if (EFI_ERROR(status))
		return status;

	/* Takes one entry at a time until the firmware reports the end. */
	info = (const EFI_FILE_INFO *)(const void *)information_buffer;
	for (examined = 0U;; examined++) {
		amount = sizeof(information_buffer);
		status = root->Read(root, &amount, information_buffer);
		if (EFI_ERROR(status))
			return status;

		/* The end of the directory. */
		if (amount == 0U)
			break;

		/* A firmware that read more than asked is not to be trusted. */
		if (amount > sizeof(information_buffer))
			return EFI_DEVICE_ERROR;

		/* Stops a list of an endless directory. */
		if (examined == MENU_LIST_EXAMINED_MAX) {
			list->truncated = 1;
			break;
		}

		/* An entry too short to hold a name is damaged. */
		if (amount < __builtin_offsetof(EFI_FILE_INFO, FileName) + sizeof(CHAR16))
			return EFI_DEVICE_ERROR;

		/* Adds a file whose name the list can store; the list judges the name. */
		listed = entry_item(info, amount, &item);
		if (listed)
			(void)zbl_boot_list_add(list, &item);
	}

	/* Succeeded: the list holds what the top of the volume holds. */
	return EFI_SUCCESS;
}

/*
 * Reads a configuration file of the volume whole.
 *
 * A file that is not there is ABSENT, one the firmware cannot read is
 * UNREADABLE, and a directory or a file larger than the buffer is REJECTED.
 * The bytes and the size are given for GOOD only; the caller judges them.
 */
enum zbl_boot_file_state
zbl_uefi_file_read(
	EFI_FILE_PROTOCOL *root,
	const CHAR16 *path,
	void *buffer,
	UINTN capacity,
	UINTN *size)
{
	EFI_FILE_PROTOCOL *file;
	EFI_STATUS status;
	enum zbl_boot_file_state state;

	/* Refuses a call without its objects or its service: nothing is known of the file. */
	if (root == 0 ||
	    root->Open == 0 ||
	    path == 0 ||
	    size == 0 ||
	    (buffer == 0 && capacity != 0U))
		return ZBL_BOOT_FILE_UNREADABLE;
	*size = 0U;

	/* Opens the file for reading only. */
	file = 0;
	status = root->Open(root, &file, path, EFI_FILE_MODE_READ, 0U);
	if (status == EFI_NOT_FOUND)
		return ZBL_BOOT_FILE_ABSENT;
	if (EFI_ERROR(status) || file == 0)
		return ZBL_BOOT_FILE_UNREADABLE;

	/* Reads it and gives it back closed; a failed close changes nothing that was read. */
	state = read_open_file(file, buffer, capacity, size);
	(void)close_file(file);

	/* Reports what the file was found to be. */
	return state;
}

/*
 * Reports whether the volume has room to save a trial and later make it the
 * usual configuration.
 *
 * Each of the files the two steps need takes at least one cluster, however
 * small it is.
 */
EFI_STATUS
zbl_uefi_trial_room(
	EFI_FILE_PROTOCOL *root,
	int *enough)
{
	const EFI_FILE_SYSTEM_INFO *info;
	EFI_STATUS status;
	UINTN amount;
	UINT64 cluster;
	UINT64 needed;

	/* Refuses a call without its objects or its service. */
	if (enough == 0)
		return EFI_INVALID_PARAMETER;
	*enough = 0;
	if (root == 0 || root->GetInfo == 0)
		return EFI_UNSUPPORTED;

	/* Asks the volume about itself. */
	amount = sizeof(information_buffer);
	status = root->GetInfo(root, &EFI_FILE_SYSTEM_INFO_ID, &amount, information_buffer);
	if (EFI_ERROR(status))
		return status;

	/* Refuses an answer that does not hold the fields. */
	if (amount < __builtin_offsetof(EFI_FILE_SYSTEM_INFO, VolumeLabel) || amount > sizeof(information_buffer))
		return EFI_DEVICE_ERROR;
	info = (const EFI_FILE_SYSTEM_INFO *)(const void *)information_buffer;
	cluster = info->BlockSize;
	if (cluster == 0U)
		return EFI_DEVICE_ERROR;

	/* Counts the clusters four files of the largest size take. */
	needed = (MENU_TRIAL_SIZE_MAX + cluster - 1U) / cluster;
	needed = needed * cluster * MENU_ROOM_FILES;

	/* A volume that cannot be written has no room. */
	if (!info->ReadOnly && info->FreeSpace >= needed)
		*enough = 1;

	/* Succeeded: the answer is in enough. */
	return EFI_SUCCESS;
}

/*
 * Writes the trial configuration and checks what the volume holds.
 *
 * The bytes are at most 4096.  When any step fails the trial is removed and
 * the first error reported; only a removal that fails as well can leave a
 * part of it, which the next boot does not use.
 */
EFI_STATUS
zbl_uefi_trial_write(
	EFI_FILE_PROTOCOL *root,
	const void *bytes,
	UINTN size)
{
	EFI_STATUS status;

	/* Refuses a call without its objects or its service. */
	if (root == 0 || root->Open == 0)
		return EFI_UNSUPPORTED;

	/* Refuses bytes that are no trial configuration. */
	if (bytes == 0 ||
	    size == 0U ||
	    size > MENU_TRIAL_SIZE_MAX)
		return EFI_INVALID_PARAMETER;

	/* Removes the old trial, then writes the new one and reads it back. */
	status = zbl_uefi_trial_remove(root);
	if (!EFI_ERROR(status))
		status = create_trial(root, bytes, size);
	if (!EFI_ERROR(status))
		status = verify_trial(root, bytes, size);

	/* A trial that is not surely whole must not stay. */
	if (EFI_ERROR(status)) {
		(void)zbl_uefi_trial_remove(root);
		return status;
	}

	/* Succeeded: the volume holds the trial. */
	return EFI_SUCCESS;
}

/*
 * Removes the trial configuration.  One that is not there is removed already.
 */
EFI_STATUS
zbl_uefi_trial_remove(
	EFI_FILE_PROTOCOL *root)
{
	EFI_FILE_PROTOCOL *file;
	EFI_STATUS status;

	/* Refuses a call without its objects or its service. */
	if (root == 0 || root->Open == 0)
		return EFI_UNSUPPORTED;

	/* Opens the file for writing, which Delete needs. */
	file = 0;
	status = root->Open(root, &file, trial_path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0U);
	if (status == EFI_NOT_FOUND)
		return EFI_SUCCESS;
	if (EFI_ERROR(status))
		return status;
	if (file == 0)
		return EFI_DEVICE_ERROR;

	/* A firmware without Delete leaves the file, and the handle is closed. */
	if (file->Delete == 0) {
		(void)close_file(file);
		return EFI_UNSUPPORTED;
	}

	/* Deletes the file, which also closes it. */
	status = file->Delete(file);
	if (EFI_ERROR(status))
		return status;

	/* A warning says the file could not be deleted. */
	if (status != EFI_SUCCESS)
		return EFI_DEVICE_ERROR;

	/* Succeeded: there is no trial. */
	return EFI_SUCCESS;
}

/*
 * Makes the list's item of a directory entry.  Returns 0 for a directory and
 * for a name the list cannot store.
 */
static int
entry_item(
	const EFI_FILE_INFO *info,
	UINTN amount,
	struct zbl_boot_item *item)
{
	const EFI_TIME *time;
	const CHAR16 *name;
	UINTN characters;
	UINTN index;
	int64_t seconds;

	/* Only regular files are listed. */
	if ((info->Attribute & EFI_FILE_DIRECTORY) != 0U)
		return 0;

	/* Clears the item's name. */
	for (index = 0U; index < ZBL_BOOT_NAME_STORAGE; index++)
		item->name[index] = '\0';

	/* Copies an ASCII name of fewer characters than the item holds. */
	name = (const CHAR16 *)(const void *)((const uint8_t *)info + __builtin_offsetof(EFI_FILE_INFO, FileName));
	characters = (amount - __builtin_offsetof(EFI_FILE_INFO, FileName)) / sizeof(CHAR16);
	for (index = 0U; index < characters; index++) {
		if (name[index] == 0U)
			break;
		if (name[index] >= 0x80U || index >= ZBL_BOOT_NAME_STORAGE - 1U)
			return 0;
		item->name[index] = (char)name[index];
	}

	/* A name without its end is damaged. */
	if (index == characters)
		return 0;

	/* The date of the last change, moved to UTC when the time zone is known. */
	time = &info->ModificationTime;
	seconds = zbl_boot_seconds(time->Year, time->Month, time->Day, time->Hour, time->Minute, time->Second);
	if (time->TimeZone >= -1440 && time->TimeZone <= 1440)
		seconds += (int64_t)time->TimeZone * 60;

	/* Fills the rest of the item. */
	item->size = info->FileSize;
	item->modified = seconds;
	item->number = 0U;
	item->place = ZBL_BOOT_PLACE_FAT;
	item->kind = ZBL_BOOT_ITEM_NONE;

	/* The entry is a file to give the list. */
	return 1;
}

/* Asks an open file what it is. */
static EFI_STATUS
file_information(
	EFI_FILE_PROTOCOL *file,
	UINT64 *attribute,
	UINT64 *file_size)
{
	const EFI_FILE_INFO *info;
	EFI_STATUS status;
	UINTN amount;

	/* Refuses a file without the service. */
	if (file->GetInfo == 0)
		return EFI_UNSUPPORTED;

	/* Asks for the information. */
	amount = sizeof(information_buffer);
	status = file->GetInfo(file, &EFI_FILE_INFO_ID, &amount, information_buffer);
	if (EFI_ERROR(status))
		return status;

	/* Refuses an answer that does not hold the fields. */
	if (amount < __builtin_offsetof(EFI_FILE_INFO, FileName) || amount > sizeof(information_buffer))
		return EFI_DEVICE_ERROR;

	/* Gives what the caller looks at. */
	info = (const EFI_FILE_INFO *)(const void *)information_buffer;
	*attribute = info->Attribute;
	*file_size = info->FileSize;

	/* Succeeded: the file was described. */
	return EFI_SUCCESS;
}

/* Reads an open configuration file whole into the buffer. */
static enum zbl_boot_file_state
read_open_file(
	EFI_FILE_PROTOCOL *file,
	void *buffer,
	UINTN capacity,
	UINTN *size)
{
	EFI_STATUS status;
	uint8_t *bytes;
	UINT64 attribute;
	UINT64 file_size;
	UINTN used;
	UINTN amount;

	/* Refuses a file without the service. */
	if (file->Read == 0)
		return ZBL_BOOT_FILE_UNREADABLE;

	/* A directory or a file that does not fit is not a configuration. */
	status = file_information(file, &attribute, &file_size);
	if (EFI_ERROR(status))
		return ZBL_BOOT_FILE_UNREADABLE;
	if ((attribute & EFI_FILE_DIRECTORY) != 0U)
		return ZBL_BOOT_FILE_REJECTED;
	if (file_size > capacity)
		return ZBL_BOOT_FILE_REJECTED;

	/* Reads until the end of the file or a full buffer. */
	bytes = buffer;
	used = 0U;
	while (used < capacity) {
		amount = capacity - used;
		status = file->Read(file, &amount, bytes + used);
		if (EFI_ERROR(status))
			return ZBL_BOOT_FILE_UNREADABLE;

		/* Refuses a firmware that read more than asked. */
		if (amount > capacity - used)
			return ZBL_BOOT_FILE_UNREADABLE;

		/* The end of the file. */
		if (amount == 0U)
			break;

		used += amount;
	}

	/* A file that did not give all its bytes was not read. */
	if (used != file_size)
		return ZBL_BOOT_FILE_UNREADABLE;

	/* The file was read whole. */
	*size = used;
	return ZBL_BOOT_FILE_GOOD;
}

/* Creates the trial, writes it and closes it. */
static EFI_STATUS
create_trial(
	EFI_FILE_PROTOCOL *root,
	const void *bytes,
	UINTN size)
{
	EFI_FILE_PROTOCOL *file;
	EFI_STATUS status;
	EFI_STATUS closed;

	/* Creates the file; the old one was removed just before. */
	file = 0;
	status = root->Open(root, &file, trial_path, EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0U);
	if (EFI_ERROR(status))
		return status;
	if (file == 0)
		return EFI_DEVICE_ERROR;

	/* Writes the bytes and sends them to the medium. */
	status = write_all(file, bytes, size);
	if (!EFI_ERROR(status)) {
		if (file->Flush == 0)
			status = EFI_UNSUPPORTED;
		else
			status = file->Flush(file);
	}

	/* Closes the file whatever happened, and reports the first error. */
	closed = close_file(file);
	if (EFI_ERROR(status))
		return status;
	if (EFI_ERROR(closed))
		return closed;

	/* Succeeded: the trial is written and closed. */
	return EFI_SUCCESS;
}

/* Writes all the bytes, in as many writes as the firmware takes. */
static EFI_STATUS
write_all(
	EFI_FILE_PROTOCOL *file,
	const void *bytes,
	UINTN size)
{
	EFI_STATUS status;
	uint8_t *from;
	UINTN written;
	UINTN amount;

	/* Refuses a file without the service. */
	if (file->Write == 0)
		return EFI_UNSUPPORTED;

	/* The firmware only reads the buffer, though its type does not say so. */
	from = (uint8_t *)(uintptr_t)bytes;
	written = 0U;
	while (written < size) {
		amount = size - written;
		status = file->Write(file, &amount, from + written);
		if (EFI_ERROR(status))
			return status;

		/* A write that moves nothing would never end. */
		if (amount == 0U || amount > size - written)
			return EFI_DEVICE_ERROR;

		written += amount;
	}

	/* Succeeded: every byte was taken. */
	return EFI_SUCCESS;
}

/* Opens the written trial for reading and compares it. */
static EFI_STATUS
verify_trial(
	EFI_FILE_PROTOCOL *root,
	const void *bytes,
	UINTN size)
{
	EFI_FILE_PROTOCOL *file;
	EFI_STATUS status;
	EFI_STATUS closed;

	/* Opens the file again, for reading only. */
	file = 0;
	status = root->Open(root, &file, trial_path, EFI_FILE_MODE_READ, 0U);
	if (EFI_ERROR(status))
		return status;
	if (file == 0)
		return EFI_DEVICE_ERROR;

	/* Compares it, then closes it whatever the comparison found. */
	status = compare_trial(file, bytes, size);
	closed = close_file(file);
	if (EFI_ERROR(status))
		return status;
	if (EFI_ERROR(closed))
		return closed;

	/* Succeeded: the volume holds what was written. */
	return EFI_SUCCESS;
}

/* Compares an open file's size and every byte with what was written. */
static EFI_STATUS
compare_trial(
	EFI_FILE_PROTOCOL *file,
	const void *bytes,
	UINTN size)
{
	const uint8_t *wanted;
	const uint8_t *got;
	EFI_STATUS status;
	UINT64 attribute;
	UINT64 file_size;
	UINTN used;
	UINTN asked;
	UINTN amount;
	UINTN index;

	/* Refuses a file without the service. */
	if (file->Read == 0)
		return EFI_UNSUPPORTED;

	/* The file must be exactly as long as what was written. */
	status = file_information(file, &attribute, &file_size);
	if (EFI_ERROR(status))
		return status;
	if (file_size != size)
		return EFI_DEVICE_ERROR;

	/* Reads it a piece at a time and compares each piece. */
	wanted = bytes;
	got = (const uint8_t *)read_back_buffer;
	used = 0U;
	while (used < size) {
		asked = size - used;
		if (asked > MENU_COMPARE_SIZE)
			asked = MENU_COMPARE_SIZE;
		amount = asked;
		status = file->Read(file, &amount, read_back_buffer);
		if (EFI_ERROR(status))
			return status;

		/* A short end and a longer read both mean the file is not what was written. */
		if (amount == 0U || amount > asked)
			return EFI_DEVICE_ERROR;

		/* Compares the piece. */
		for (index = 0U; index < amount; index++) {
			if (got[index] != wanted[used + index])
				return EFI_DEVICE_ERROR;
		}
		used += amount;
	}

	/* Succeeded: every byte is the one written. */
	return EFI_SUCCESS;
}

/* Closes an open file. */
static EFI_STATUS
close_file(
	EFI_FILE_PROTOCOL *file)
{
	EFI_STATUS status;

	/* A firmware without Close has nothing to report. */
	if (file->Close == 0)
		return EFI_UNSUPPORTED;

	/* Asks the firmware to close it. */
	status = file->Close(file);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the handle is gone. */
	return EFI_SUCCESS;
}
