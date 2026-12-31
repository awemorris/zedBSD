/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's text screen on the display, through the firmware's Blt: the
 * screen is white, and one row at a time is drawn into a picture of the row's
 * size and copied to its place.  What the display shows is kept as characters,
 * so that the kernel can be told what it goes on writing under; whatever else
 * draws on the display says so with zbl_uefi_text_view_forget().
 */

#ifndef KERN_BOOTLOADER_UEFI_TEXT_VIEW_H
#define KERN_BOOTLOADER_UEFI_TEXT_VIEW_H

#include "bootloader/common/text-screen.h"
#include "include/uefi.h"

/* The text screen on the display; the caller keeps it. */
struct zbl_uefi_text_view {
	EFI_BOOT_SERVICES *boot;
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
	struct zbl_text_layout layout;
	uint32_t *strip;

	/* Where zbl_uefi_text_view_write() puts the next character; a row past the grid scrolls it first. */
	unsigned write_row;
	unsigned write_column;
};

/* What the display shows while only the text screen has drawn on it. */
struct zbl_uefi_text_screen {
	uint32_t width;		/* of the screen the grid is laid on */
	uint32_t height;
	struct zbl_text_layout layout;
	int cursor_row;		/* -1 without a cursor */
	unsigned cursor_column;
	int mark_rows[ZBL_TEXT_ROWS];	/* the row's number for the mark, or ZBL_TEXT_NO_MARK */
	uint8_t text[ZBL_TEXT_ROWS][ZBL_TEXT_COLUMNS];	/* 0x20 to 0x7e */
};

/* Makes the screen white and takes the storage of one row; returns 0, changing nothing, when it cannot. */
int zbl_uefi_text_view_open(struct zbl_uefi_text_view *view, EFI_BOOT_SERVICES *boot, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);

/* Draws one row; a row outside the grid is not drawn. */
void zbl_uefi_text_view_row(struct zbl_uefi_text_view *view, unsigned row, const char *text, size_t length, int cursor, int mark_row);

/*
 * Takes the storage of one row over the screen as it is, to write text under
 * the last row in use; returns 0 when what the display shows is not known or
 * there is no storage.
 */
int zbl_uefi_text_view_console(struct zbl_uefi_text_view *view, EFI_BOOT_SERVICES *boot, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);

/* Writes text there, scrolling at the bottom; returns 0 when the display is not the text screen's. */
int zbl_uefi_text_view_write(struct zbl_uefi_text_view *view, const char *string);

/*
 * Ends a line still open and moves the rows up when the next character would
 * stand below the grid, so that a row is free for whoever writes next; returns
 * 0 when the display is not the text screen's.
 */
int zbl_uefi_text_view_line_end(struct zbl_uefi_text_view *view);

/* Gives the storage back; the screen stays as it is. */
void zbl_uefi_text_view_close(struct zbl_uefi_text_view *view);

/* What the display shows, or a null pointer when something else may have drawn on it. */
const struct zbl_uefi_text_screen *zbl_uefi_text_view_screen(void);

/* Says that something other than the text screen drew on the display. */
void zbl_uefi_text_view_forget(void);

/* Draws the cursor's row again without the cursor; returns 0 when it cannot. */
int zbl_uefi_text_view_cursor_hide(EFI_BOOT_SERVICES *boot, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);

#endif
