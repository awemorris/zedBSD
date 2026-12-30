#include "menu-firmware.h"

EFI_STATUS
zbl_uefi_try_variable_set(
	EFI_SYSTEM_TABLE *system,
	uint64_t hash)
{
	(void)system;
	(void)hash;
	return EFI_UNSUPPORTED;
}

EFI_STATUS
zbl_uefi_try_variable_clear(
	EFI_SYSTEM_TABLE *system)
{
	(void)system;
	return EFI_UNSUPPORTED;
}

int
zbl_uefi_settings_supported(
	EFI_SYSTEM_TABLE *system)
{
	(void)system;
	return 0;
}

EFI_STATUS
zbl_uefi_settings_request(
	EFI_SYSTEM_TABLE *system)
{
	(void)system;
	return EFI_UNSUPPORTED;
}

void
zbl_uefi_reset_system(
	EFI_SYSTEM_TABLE *system,
	enum zbl_uefi_reset kind)
{
	(void)system;
	(void)kind;
}

void
zbl_uefi_watchdog_off(
	EFI_SYSTEM_TABLE *system)
{
	(void)system;
}
