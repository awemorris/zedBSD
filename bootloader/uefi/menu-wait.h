/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's waits for a key: the start hint's wait before a usual boot,
 * counted in turns of 20 ms.
 */

#ifndef KERN_BOOTLOADER_UEFI_MENU_WAIT_H
#define KERN_BOOTLOADER_UEFI_MENU_WAIT_H

#include "include/uefi.h"
#include "menu-keys.h"

/* The length of one turn of a wait, and the turns of a second. */
#define ZBL_UEFI_WAIT_TURN_MICROSECONDS 20000U
#define ZBL_UEFI_WAIT_TURNS_PER_SECOND 50U

/* What one turn of the wait saw. */
enum zbl_uefi_wait_event {
	ZBL_UEFI_WAIT_NOTHING = 0,
	ZBL_UEFI_WAIT_KEY,
	ZBL_UEFI_WAIT_SECOND
};

/* A wait that counts seconds between keys; the caller keeps it. */
struct zbl_uefi_wait {
	EFI_BOOT_SERVICES *boot;
	struct zbl_uefi_menu_keys *keys;
	unsigned turns;
};

void zbl_uefi_wait_open(struct zbl_uefi_wait *wait, EFI_BOOT_SERVICES *boot, struct zbl_uefi_menu_keys *keys);

/* Reads one key, or stalls 20 ms when there is none; every 50th stall is a second. */
enum zbl_uefi_wait_event zbl_uefi_wait_turn(struct zbl_uefi_wait *wait, struct zbl_menu_key *key);

/* Shows the start hint for the seconds, or only waits when shown is 0; returns whether a plain key was typed. */
int zbl_uefi_start_wait(struct zbl_uefi_wait *wait, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, unsigned seconds, int shown, int on_picture);

#endif
