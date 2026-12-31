/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's text screen on the display, through the firmware's Blt: the
 * screen is white, and one row at a time is drawn into a picture of the row's
 * size and copied to its place.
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
};

/* Makes the screen white and takes the storage of one row; returns 0, changing nothing, when it cannot. */
int zbl_uefi_text_view_open(struct zbl_uefi_text_view *view, EFI_BOOT_SERVICES *boot, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);

/* Draws one row; a row outside the grid is not drawn. */
void zbl_uefi_text_view_row(struct zbl_uefi_text_view *view, unsigned row, const char *text, size_t length, int cursor, int mark_row);

/* Gives the storage back; the screen stays as it is. */
void zbl_uefi_text_view_close(struct zbl_uefi_text_view *view);

#endif
