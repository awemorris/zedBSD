/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keyboard as the UEFI loader's boot menu reads it.
 */

#ifndef KERN_BOOTLOADER_UEFI_MENU_KEYS_H
#define KERN_BOOTLOADER_UEFI_MENU_KEYS_H

#include "include/uefi.h"
#include "boot-keys.h"
#include "bootloader/common/menu-key.h"

/* The keyboard as the menu reads it: the boot keys' input, or the plain console input. */
struct zbl_uefi_menu_keys {
	struct zbl_uefi_boot_keys *boot_keys;
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL *plain;
};

void zbl_uefi_menu_keys_open(struct zbl_uefi_menu_keys *keys, struct zbl_uefi_boot_keys *boot_keys, EFI_SYSTEM_TABLE *system);
int zbl_uefi_menu_keys_read(struct zbl_uefi_menu_keys *keys, struct zbl_menu_key *key);

/* Whether a key read is Control-C, with whatever else was held with it. */
int zbl_uefi_menu_key_control_c(const struct zbl_menu_key *key);

/* Whether a key read is Space with a modifier held, the tap that sends the boot keys. */
int zbl_uefi_menu_key_boot_tap(const struct zbl_menu_key *key);

#endif
