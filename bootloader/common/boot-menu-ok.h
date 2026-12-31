/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state of the boot menu's command line: the interpreter, the typed line,
 * the rows of output and what of an answer is still to be shown.
 */

#ifndef KERN_BOOTLOADER_BOOT_MENU_OK_H
#define KERN_BOOTLOADER_BOOT_MENU_OK_H

#include <stddef.h>

#include "bootloader/common/boot-menu.h"
#include "bootloader/common/ok-forth.h"
#include "bootloader/common/ok-line.h"
#include "bootloader/common/ok-screen.h"

/* What the command line is doing. */
enum zbl_ok_mode {
	ZBL_OK_MODE_PROMPT = 0,
	ZBL_OK_MODE_BUSY,
	ZBL_OK_MODE_PAUSED
};

/* An output made row by row, so that it can stop at the end of a page. */
enum zbl_ok_job {
	ZBL_OK_JOB_NONE = 0,
	ZBL_OK_JOB_HELP,
	ZBL_OK_JOB_WORDS,
	ZBL_OK_JOB_SETTINGS,
	ZBL_OK_JOB_FILES
};

/* The room of the output that is not on the screen yet. */
#define ZBL_OK_WAITING_SIZE 1024U

/*
 * The command line.
 *
 * It is too large for the loader's file, so the loader takes pages for it
 * the first time a menu is opened.  Only boot-menu*.c look inside it.
 * after is the action that is given back once all of the output is shown.
 * columns and rows are the size the loader gave, and 0 before it gave one.
 * holding is 1 while a command runs, whose output is shown after it.
 * The kept fields are the settings as they were before a boot command.
 */
struct zbl_ok {
	struct zbl_ok_forth forth;
	struct zbl_ok_line line;
	struct zbl_ok_screen screen;
	unsigned columns;
	unsigned rows;
	int holding;
	enum zbl_ok_mode mode;
	enum zbl_ok_job job;
	unsigned job_row;
	char job_part[ZBL_OK_LINE_MAX + 1U];
	char out[ZBL_OK_WAITING_SIZE];
	size_t out_length;
	size_t out_shown;
	enum zbl_menu_action after;
	struct zbl_menu_choice kept_choice;
	char kept_edits[ZBL_MENU_EDITS_SIZE];
	size_t kept_edits_length;
};

#endif
