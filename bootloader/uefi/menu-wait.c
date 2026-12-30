/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's waits for a key.
 */

#include "menu-wait.h"

void
zbl_uefi_wait_open(
	struct zbl_uefi_wait *wait,
	EFI_BOOT_SERVICES *boot,
	struct zbl_uefi_menu_keys *keys)
{
	wait->boot = boot;
	wait->keys = keys;
	wait->turns = 0U;
}

enum zbl_uefi_wait_event
zbl_uefi_wait_turn(
	struct zbl_uefi_wait *wait,
	struct zbl_menu_key *key)
{
	(void)wait;
	(void)key;
	return ZBL_UEFI_WAIT_NOTHING;
}

int
zbl_uefi_start_wait(
	struct zbl_uefi_wait *wait,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	unsigned seconds,
	int shown,
	int on_picture)
{
	(void)wait;
	(void)gop;
	(void)seconds;
	(void)shown;
	(void)on_picture;
	return 0;
}
