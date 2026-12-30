#include "menu-files.h"

EFI_STATUS
zbl_uefi_files_list(
	EFI_FILE_PROTOCOL *root,
	struct zbl_boot_list *list)
{
	(void)root;
	(void)list;
	return EFI_UNSUPPORTED;
}

enum zbl_boot_file_state
zbl_uefi_file_read(
	EFI_FILE_PROTOCOL *root,
	const CHAR16 *path,
	void *buffer,
	UINTN capacity,
	UINTN *size)
{
	(void)root;
	(void)path;
	(void)buffer;
	(void)capacity;
	(void)size;
	return ZBL_BOOT_FILE_UNREADABLE;
}

EFI_STATUS
zbl_uefi_trial_room(
	EFI_FILE_PROTOCOL *root,
	int *enough)
{
	(void)root;
	(void)enough;
	return EFI_UNSUPPORTED;
}

EFI_STATUS
zbl_uefi_trial_write(
	EFI_FILE_PROTOCOL *root,
	const void *bytes,
	UINTN size)
{
	(void)root;
	(void)bytes;
	(void)size;
	return EFI_UNSUPPORTED;
}

EFI_STATUS
zbl_uefi_trial_remove(
	EFI_FILE_PROTOCOL *root)
{
	(void)root;
	return EFI_UNSUPPORTED;
}
