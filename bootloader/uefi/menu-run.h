/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The UEFI loader's running of the boot menu: the pictures it draws on, the
 * rows of the command line, the keys and seconds it takes, and what it does
 * on its own.  What reads the disks is the caller's.
 */

#ifndef KERN_BOOTLOADER_UEFI_MENU_RUN_H
#define KERN_BOOTLOADER_UEFI_MENU_RUN_H

#include "include/uefi.h"
#include "menu-wait.h"
#include "bootloader/common/boot-menu.h"
#include "bootloader/common/ok-screen.h"

/*
 * What the menu runs on; read_list fills the machine's list, sorted, and
 * returns whether it is whole.  read_disks reads the machine's table of disks
 * again, connecting a driver to every device first when probe says so.
 * read_directory opens the directory when none is open and gives its next
 * name, or why there are no more; close_directory does nothing when none is
 * open.  drawn is the caller's room for ZBL_OK_ROWS_MAX rows of the command
 * line as they are on the screen.
 */
struct zbl_uefi_menu_run {
	EFI_SYSTEM_TABLE *system;
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
	struct zbl_uefi_wait *wait;
	struct zbl_menu *menu;
	int (*read_list)(void *context);
	void (*read_disks)(void *context, int probe);
	void (*read_directory)(void *context, unsigned partition, struct zbl_ok_text path, struct zbl_menu_directory_item *item);
	void (*close_directory)(void *context);
	void *context;
	struct zbl_ok_view *drawn;
};

/*
 * Shows the menu until a start or a leave is asked for, beginning with an
 * action the caller still has to have done (DRAW for a new menu).  Every
 * page it took is given back.  Returns BOOT, SAVE_AND_BOOT or LEAVE, or NONE
 * when the menu could not be shown.
 */
enum zbl_menu_action zbl_uefi_menu_run(struct zbl_uefi_menu_run *run, enum zbl_menu_action first);

#endif
