/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's waits for a key: the first screen's wait before a usual boot,
 * counted in turns of 20 ms.
 */

#ifndef KERN_BOOTLOADER_UEFI_MENU_WAIT_H
#define KERN_BOOTLOADER_UEFI_MENU_WAIT_H

#include "include/uefi.h"
#include "menu-keys.h"
#include "text-view.h"

/* The length of one turn of a wait, and the turns of a second. */
#define ZBL_UEFI_WAIT_TURN_MICROSECONDS 20000U
#define ZBL_UEFI_WAIT_TURNS_PER_SECOND 50U

/* What one turn of the wait saw. */
enum zbl_uefi_wait_event {
	ZBL_UEFI_WAIT_NOTHING = 0,
	ZBL_UEFI_WAIT_KEY,
	ZBL_UEFI_WAIT_SECOND
};

/* How the first screen's wait ended. */
enum zbl_uefi_start_end {
	ZBL_UEFI_START_TIME = 0,
	ZBL_UEFI_START_NOW,
	ZBL_UEFI_START_COMMAND_LINE
};

/* A wait that counts seconds between keys; the caller keeps it. */
struct zbl_uefi_wait {
	EFI_BOOT_SERVICES *boot;
	struct zbl_uefi_menu_keys *keys;
	unsigned turns;
};

/* How many dots the first screen's wait has shown, on a row of the columns. */
unsigned zbl_uefi_start_dots(const struct zbl_uefi_wait *wait, unsigned columns);

void zbl_uefi_wait_open(struct zbl_uefi_wait *wait, EFI_BOOT_SERVICES *boot, struct zbl_uefi_menu_keys *keys);

/* Reads one key, or stalls 20 ms when there is none; every 50th stall is a second. */
enum zbl_uefi_wait_event zbl_uefi_wait_turn(struct zbl_uefi_wait *wait, struct zbl_menu_key *key);

/* Waits the seconds for Return or Control-C, adding a dot to the row every 0.2 seconds; view may be NULL, which shows nothing. */
enum zbl_uefi_start_end zbl_uefi_start_wait(struct zbl_uefi_wait *wait, struct zbl_uefi_text_view *view, unsigned row, unsigned seconds);

#endif
