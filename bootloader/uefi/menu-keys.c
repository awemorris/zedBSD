#include "menu-keys.h"

void
zbl_uefi_menu_keys_open(
	struct zbl_uefi_menu_keys *keys,
	struct zbl_uefi_boot_keys *boot_keys,
	EFI_SYSTEM_TABLE *system)
{
	(void)boot_keys;
	(void)system;
	keys->boot_keys = 0;
	keys->plain = 0;
}

int
zbl_uefi_menu_keys_read(
	struct zbl_uefi_menu_keys *keys,
	struct zbl_menu_key *key)
{
	(void)keys;
	(void)key;
	return 0;
}
